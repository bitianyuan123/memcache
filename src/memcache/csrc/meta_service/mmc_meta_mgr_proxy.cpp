/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025-2025. All rights reserved.
 * MemCache_Hybrid is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
*/
#include "mmc_meta_mgr_proxy.h"
#include "mmc_ptracer.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <future>
#include <utility>

namespace {

std::string ToLower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) { return std::tolower(ch); });
    return value;
}

std::string BuildSegmentId(uint32_t rank, const std::string &medium)
{
    return std::string("rank-") + std::to_string(rank) + "-" + ToLower(medium);
}

} // namespace

namespace ock {
namespace mmc {

// Fill a query-info entry for a value that only exists in the storage tier: it has no DRAM
// address (gva = 0) and is marked MEDIA_SSD/READABLE, served by the rank that answered the stat.
// Used by both the single-key Query and BatchQuery storage fallbacks.
static void FillStorageQueryInfo(MemObjQueryInfo &queryInfo, uint32_t storageRank, uint64_t storageSize)
{
    queryInfo.blobs_.clear();
    queryInfo.blobs_.emplace_back(storageRank, 0, storageSize, MEDIA_SSD, READABLE);
    queryInfo.numBlobs_ = static_cast<uint8_t>(queryInfo.blobs_.size());
    queryInfo.size_ = storageSize;
    queryInfo.prot_ = 0;
    queryInfo.valid_ = true;
}

static bool HasUnapprovedSsdBlob(const MmcMemMetaDesc &objMeta, const std::string &key, const char *caller,
                                 const MmcMetaManager *metaMgr = nullptr, bool targetIsHbm = false,
                                 uint8_t readerSlot = 0)
{
    for (const auto &blob : objMeta.blobs_) {
        uint8_t ownerSlot = 0;
        if (static_cast<MediaType>(blob.mediaType_) == MEDIA_SSD &&
            !(targetIsHbm && metaMgr != nullptr && metaMgr->SelectDirectStorage(blob.rank_, readerSlot, ownerSlot) &&
              ownerSlot == objMeta.fileSlot)) {
            MMC_LOG_WARN(caller << " returned SSD blob for key " << key << ", rank=" << blob.rank_
                                << ", gva=" << blob.gva_);
            return true;
        }
    }
    return false;
}

Result MmcMetaMgrProxy::Alloc(const AllocRequest &req, AllocResponse &resp)
{
    MMC_RETURN_ERROR(req.options_.preparationResult_, "Prepare allocation options failed.");
    // Extract the first preferred rank for per-rank metrics tracking.
    // UINT32_MAX means no preference — caller didn't specify a target rank.
    const uint32_t rank = req.options_.preferredRank_.empty() ? UINT32_MAX : req.options_.preferredRank_[0];
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::ALLOC, rank);
    metaMangerPtr_->CheckAndEvict(static_cast<MediaType>(req.options_.mediaType_),
                                  req.options_.blobSize_ * req.options_.numBlobs_);
    MmcMemMetaDesc objMeta;
    auto ret = metaMangerPtr_->Alloc(req.key_, req.options_, req.operateId_, 0, objMeta);
    IncrementResultCounter(metricManager, RestMetricType::ALLOC, ret, rank);
    if (ret != MMC_OK) {
        if (ret != MMC_DUPLICATED_OBJECT) {
            MMC_RETURN_ERROR(ret, "Meta Alloc Fail, key  " << req.key_);
        } else {
            return ret;
        }
    }
    resp.numBlobs_ = objMeta.numBlobs_;
    resp.prot_ = objMeta.prot_;
    resp.priority_ = objMeta.priority_;
    resp.blobs_ = objMeta.blobs_;
    return MMC_OK;
}

void MmcMetaMgrProxy::CheckBatchAllocWatermarks(const BatchAllocRequest &req)
{
    // Watermark checks are batch-level: doing them once per key serializes every
    // BatchAlloc through the global allocator lock and walks all rank allocators
    // thousands of times per request.
    // MEDIA_NONE means the default (top layer) media and is what clients send when no media is
    // specified, so keep one extra slot for it; otherwise the default path would skip eviction.
    std::array<uint64_t, MEDIA_NONE + 1> wantSize{};
    for (const auto &option : req.options_) {
        const int media = static_cast<int>(option.mediaType_);
        if (option.preparationResult_ == MMC_OK && media >= 0 && media <= MEDIA_NONE) {
            wantSize[media] += option.blobSize_ * option.numBlobs_;
        }
    }
    for (int media = 0; media <= MEDIA_NONE; ++media) {
        if (wantSize[media] > 0) {
            metaMangerPtr_->CheckAndEvict(static_cast<MediaType>(media), wantSize[media]);
        }
    }
}

Result MmcMetaMgrProxy::BatchAlloc(const BatchAllocRequest &req, BatchAllocResponse &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::BATCH_ALLOC, UINT32_MAX);
    resp.results_.resize(req.keys_.size());
    resp.blobs_.resize(req.keys_.size());
    if (req.keys_.size() != req.options_.size()) {
        metricManager.IncrementFailureCounter(RestMetricType::BATCH_ALLOC);
        MMC_LOG_ERROR("BatchAlloc input size mismatch, key count: " << req.keys_.size()
                                                                    << ", option count: " << req.options_.size());
        return MMC_ERROR;
    }
    CheckBatchAllocWatermarks(req);
    for (size_t i = 0; i < req.keys_.size(); ++i) {
        // per-rank tracking: UINT32_MAX if no preferred rank specified
        const uint32_t rank = req.options_[i].preferredRank_.empty() ? UINT32_MAX : req.options_[i].preferredRank_[0];
        MmcMemMetaDesc objMeta{};
        TP_TRACE_BEGIN(TP_MMC_META_MGR_ALLOC);
        metricManager.IncrementRequestCounter(RestMetricType::ALLOC, rank);
        Result ret = req.options_[i].preparationResult_;
        if (ret == MMC_OK) {
            ret = metaMangerPtr_->Alloc(req.keys_[i], req.options_[i], req.operateId_, req.leaseTtlMs_, objMeta);
        }
        TP_TRACE_END(TP_MMC_META_MGR_ALLOC, ret);
        IncrementResultCounter(metricManager, RestMetricType::ALLOC, ret, rank);
        if (ret != MMC_OK) {
            if (ret != MMC_DUPLICATED_OBJECT) {
                MMC_LOG_ERROR("Allocation failed for key: " << req.keys_[i] << ", error: " << ret);
            }
            resp.numBlobs_.push_back(0);
            resp.prots_.push_back(0);
            resp.priorities_.push_back(0);
            resp.leases_.push_back(0);
            resp.blobs_[i] = {};
        } else {
            resp.numBlobs_.push_back(objMeta.numBlobs_);
            resp.prots_.push_back(objMeta.prot_);
            resp.priorities_.push_back(objMeta.priority_);
            resp.leases_.push_back(objMeta.blobs_.empty() ? 0 : objMeta.blobs_[0].leaseTimeoutTtlMs_);
            resp.blobs_[i] = objMeta.blobs_;
        }
        resp.results_[i] = ret;
    }
    IncrementBatchResultCounter(metricManager, RestMetricType::BATCH_ALLOC, resp.results_);
    return MMC_OK;
}

Result MmcMetaMgrProxy::UpdateState(const UpdateRequest &req, Response &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::UPDATE_STATE, req.rank_);
    MmcLocation loc{req.rank_, static_cast<MediaType>(req.mediaType_)};
    Result ret = metaMangerPtr_->UpdateState(req.key_, loc, req.actionResult_, req.operateId_);
    resp.ret_ = ret;
    IncrementResultCounter(metricManager, RestMetricType::UPDATE_STATE, ret, req.rank_);
    return MMC_OK;
}

Result MmcMetaMgrProxy::BatchUpdateState(const BatchUpdateRequest &req, BatchUpdateResponse &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::BATCH_UPDATE_STATE, UINT32_MAX);
    const size_t keyCount = req.keys_.size();
    MMC_LOG_DEBUG("BatchUpdateState enter, keysCnt=" << keyCount << ", operateIdCnt=" << req.operateIds_.size());
    if (keyCount != req.ranks_.size() || keyCount != req.mediaTypes_.size() || keyCount != req.actionResults_.size() ||
        keyCount != req.operateIds_.size()) {
        metricManager.IncrementFailureCounter(RestMetricType::BATCH_UPDATE_STATE);
        MMC_LOG_ERROR("BatchUpdateState: Input vectors size mismatch {keyNum:"
                      << req.keys_.size() << ", rankNum:" << req.ranks_.size()
                      << ", mediaNum:" << req.mediaTypes_.size() << ", actionResultNum:" << req.actionResults_.size()
                      << ", operateIdNum:" << req.operateIds_.size() << "}");
        return MMC_ERROR;
    }

    for (size_t i = 0; i < keyCount; ++i) {
        MmcLocation loc{req.ranks_[i], static_cast<MediaType>(req.mediaTypes_[i])};
        BlobActionResult action = req.actionResults_[i];
        metricManager.IncrementRequestCounter(RestMetricType::UPDATE_STATE, req.ranks_[i]);
        Result ret = metaMangerPtr_->UpdateState(req.keys_[i], loc, action, req.operateIds_[i]);
        IncrementResultCounter(metricManager, RestMetricType::UPDATE_STATE, ret, req.ranks_[i]);
        if (ret != MMC_OK && ret != MMC_UNMATCHED_KEY) {
            MMC_LOG_ERROR("BatchUpdateState key[" << i << "]=" << req.keys_[i] << " failed, loc=" << loc
                                                  << ", action=" << static_cast<uint32_t>(action) << ", ret=" << ret);
        }
        resp.results_.push_back(ret);
    }

    // 汇总失败数
    size_t failCnt = 0;
    for (auto r : resp.results_) {
        if (r != MMC_OK)
            failCnt++;
    }
    MMC_LOG_DEBUG("BatchUpdateState exit, keysCnt=" << keyCount << ", failCnt=" << failCnt);
    IncrementBatchResultCounter(metricManager, RestMetricType::BATCH_UPDATE_STATE, resp.results_);
    return MMC_OK;
}

void MmcMetaMgrProxy::AddBatchLeases(const BatchUpdateLeaseRequest &req, BatchUpdateLeaseResponse &resp)
{
    resp.batchQueryInfos_.resize(req.keys_.size());
    constexpr size_t singleBlobCount = 1U;
    for (size_t i = 0; i < req.keys_.size(); ++i) {
        const auto &key = req.keys_[i];
        MemObjQueryInfo queryInfo;
        TP_TRACE_BEGIN(TP_MMC_META_ADD_LEASE);
        Result ret = metaMangerPtr_->AddLease(key, req.operateIds_[i], req.leaseTtlMs_, queryInfo);
        TP_TRACE_END(TP_MMC_META_ADD_LEASE, ret);
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("BatchUpdateLease add lease failed for key:" << key << ", ret:" << ret);
            resp.results_[i] = ret;
            continue;
        }

        if (!queryInfo.valid_ || queryInfo.numBlobs_ != singleBlobCount || queryInfo.blobs_.size() != singleBlobCount) {
            MMC_LOG_ERROR("BatchUpdateLease got invalid query info for key:"
                          << key << ", valid=" << queryInfo.valid_
                          << ", numBlobs=" << static_cast<uint32_t>(queryInfo.numBlobs_)
                          << ", blobsSize=" << queryInfo.blobs_.size() << ", singleBlobCount=" << singleBlobCount);
            resp.results_[i] = MMC_ERROR;
            continue;
        }
        resp.results_[i] = MMC_OK;
        resp.batchQueryInfos_[i] = std::move(queryInfo);
    }
}

Result MmcMetaMgrProxy::BatchUpdateLease(const BatchUpdateLeaseRequest &req, BatchUpdateLeaseResponse &resp)
{
    resp.ret_ = MMC_OK;
    resp.results_.clear();
    resp.batchQueryInfos_.clear();
    if (req.keys_.empty()) {
        MMC_LOG_ERROR("BatchUpdateLease invalid input, key count:" << req.keys_.size());
        resp.ret_ = MMC_INVALID_PARAM;
        return MMC_OK;
    }
    if (req.operateIds_.size() != req.keys_.size()) {
        MMC_LOG_ERROR("BatchUpdateLease invalid operateId count, key count:" << req.keys_.size() << ", operateId count:"
                                                                             << req.operateIds_.size());
        resp.ret_ = MMC_INVALID_PARAM;
        return MMC_OK;
    }

    if (req.flag_ != 0 && req.flag_ != 1) {
        MMC_LOG_ERROR("BatchUpdateLease invalid flag:" << req.flag_);
        resp.ret_ = MMC_INVALID_PARAM;
        return MMC_OK;
    }

    resp.results_.resize(req.keys_.size(), MMC_ERROR);
    if (req.flag_ == 1) {
        for (size_t i = 0; i < req.keys_.size(); ++i) {
            const auto &key = req.keys_[i];
            TP_TRACE_BEGIN(TP_MMC_META_REMOVE_LEASE);
            Result ret = metaMangerPtr_->RemoveLease(key, req.operateIds_[i]);
            TP_TRACE_END(TP_MMC_META_REMOVE_LEASE, ret);
            if (ret != MMC_OK) {
                MMC_LOG_ERROR("BatchUpdateLease remove lease failed for key:" << key << ", ret:" << ret);
                resp.results_[i] = ret;
                continue;
            }
            resp.results_[i] = MMC_OK;
        }
        return MMC_OK;
    }

    AddBatchLeases(req, resp);
    return MMC_OK;
}

Result MmcMetaMgrProxy::Get(const GetRequest &req, AllocResponse &resp)
{
    const uint32_t rank = req.rankId_;
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::GET, rank);
    MmcMemMetaDesc objMeta;
    MmcBlobFilterPtr filterPtr = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, MEDIA_NONE, NONE);
    Result ret = metaMangerPtr_->Get(req.key_, req.operateId_, filterPtr, objMeta);
    if (ret == MMC_UNMATCHED_KEY && metaMangerPtr_->IsSsdMetadataSeparated()) {
        std::vector<MmcMemMetaDesc> rewarmMetas;
        ret = metaMangerPtr_->GetByRank({req.key_}, req.operateId_, rewarmMetas);
        if (ret == MMC_OK) {
            objMeta = std::move(rewarmMetas.front());
            if (objMeta.numBlobs_ == 0 || objMeta.blobs_.empty()) {
                ret = MMC_UNMATCHED_KEY;
            }
        }
    }
    if (ret != MMC_OK) {
        IncrementResultCounter(metricManager, RestMetricType::GET, ret, rank);
        MMC_LOG_ERROR("failed to get objMeta for key " << req.key_ << ", ret=" << ret);
        return ret;
    }
    if (objMeta.numBlobs_ == 0 || objMeta.blobs_.empty()) {
        metricManager.IncrementFailureCounter(RestMetricType::GET, rank);
        MMC_LOG_ERROR("key " << req.key_ << " already released ");
        return MMC_ERROR;
    }

    if (HasUnapprovedSsdBlob(objMeta, req.key_, "Get")) {
        IncrementResultCounter(metricManager, RestMetricType::GET, MMC_ERROR, rank);
        return MMC_ERROR;
    }

    metricManager.IncrementSuccessCounter(RestMetricType::GET, rank);
    resp.blobs_ = objMeta.blobs_;
    resp.numBlobs_ = objMeta.blobs_.size();
    resp.prot_ = objMeta.prot_;
    resp.priority_ = objMeta.priority_;
    return MMC_OK;
}

Result MmcMetaMgrProxy::GetAllKeys(std::vector<std::string> &keys)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::GET_ALL_KEYS, UINT32_MAX);
    Result ret = metaMangerPtr_->GetAllKeys(keys);
    IncrementResultCounter(metricManager, RestMetricType::GET_ALL_KEYS, ret, UINT32_MAX);
    return ret;
}

Result MmcMetaMgrProxy::GetAllSegmentInfo(nlohmann::json &result)
{
    result = metaMangerPtr_->GetAllSegmentInfo();
    if (!result.is_array()) {
        return MMC_ERROR;
    }

    for (size_t i = 0; i < result.size(); ++i) {
        if (!result.at(i).is_object()) {
            MMC_LOG_ERROR("Segment info item is not an object, index=" << i);
            return MMC_ERROR;
        }
    }
    return MMC_OK;
}

Result MmcMetaMgrProxy::QuerySegment(const std::string &segmentId, nlohmann::json &segment)
{
    nlohmann::json segmentInfo = metaMangerPtr_->GetAllSegmentInfo();
    if (!segmentInfo.is_array()) {
        return MMC_ERROR;
    }

    for (size_t i = 0; i < segmentInfo.size(); ++i) {
        const nlohmann::json &item = segmentInfo.at(i);
        if (!item.is_object()) {
            MMC_LOG_ERROR("Segment info item is not an object, index=" << i);
            return MMC_ERROR;
        }

        const uint32_t rank = item.value("rank", UINT32_MAX);
        const std::string medium = item.value("medium", std::string("unknown"));
        if (segmentId == BuildSegmentId(rank, medium)) {
            segment = item;
            return MMC_OK;
        }
    }

    return MMC_UNMATCHED_KEY;
}

void MmcMetaMgrProxy::FillBatchGetEntry(const BatchGetRequest &req, size_t i, MmcMemMetaDesc &objMeta,
                                        BatchAllocResponse &resp)
{
    const bool invalidSsdRoute = HasUnapprovedSsdBlob(objMeta, req.keys_[i], "BatchGet", metaMangerPtr_.Get(),
                                                      req.targetMediaType_ == MEDIA_HBM, req.slot_);
    if (objMeta.numBlobs_ == 0 || objMeta.blobs_.empty() || invalidSsdRoute) {
        MMC_LOG_WARN("BatchGet key: " << req.keys_[i]
                                      << " no blob found, numBlobs: " << static_cast<unsigned int>(objMeta.numBlobs_)
                                      << ", blobs.size: " << objMeta.blobs_.size());
        resp.numBlobs_[i] = 0;
        resp.blobs_[i] = {};
        resp.prots_[i] = 0;
        resp.priorities_[i] = 0;
        resp.results_[i] = objMeta.ssdRouteUnavailable || invalidSsdRoute ? MMC_SSD_NOT_AVAILABLE : MMC_UNMATCHED_KEY;
    } else {
        resp.numBlobs_[i] = objMeta.numBlobs_;
        resp.blobs_[i] = std::move(objMeta.blobs_);
        if (objMeta.fileSlot != 0 && resp.blobs_[i].front().mediaType_ == MEDIA_SSD) {
            if (resp.fileSlots_.empty()) {
                resp.fileSlots_.resize(req.keys_.size());
            }
            resp.fileSlots_[i] = objMeta.fileSlot;
        }
        resp.prots_[i] = objMeta.prot_;
        resp.priorities_[i] = objMeta.priority_;
        resp.results_[i] = MMC_OK;
    }
}

Result MmcMetaMgrProxy::BatchGet(const BatchGetRequest &req, BatchAllocResponse &resp)
{
    const uint32_t rank = req.rankId_;
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::BATCH_GET, rank);
    const size_t keyCount = req.keys_.size();
    resp.numBlobs_.resize(keyCount, 0);
    resp.prots_.resize(keyCount, 0);
    resp.priorities_.resize(keyCount, 0);
    resp.leases_.resize(keyCount, 0);
    resp.blobs_.resize(keyCount);
    resp.results_.resize(keyCount);

    std::vector<MmcMemMetaDesc> objMetas;
    TP_TRACE_BEGIN(TP_MMC_META_BATCH_GET_BY_RANK);
    Result getRet =
        metaMangerPtr_->GetByRank(req.keys_, req.operateId_, objMetas, {}, true, req.targetMediaType_, req.slot_);
    TP_TRACE_END(TP_MMC_META_BATCH_GET_BY_RANK, getRet);
    if (getRet != MMC_OK) {
        MMC_LOG_WARN("BatchGet GetByRank failed, ret=" << getRet << ", key count=" << keyCount);
    }

    for (size_t i = 0; i < keyCount; ++i) {
        metricManager.IncrementRequestCounter(RestMetricType::GET, rank);
        FillBatchGetEntry(req, i, objMetas[i], resp);
        IncrementResultCounter(metricManager, RestMetricType::GET, resp.results_[i], rank);
    }
    IncrementBatchResultCounter(metricManager, RestMetricType::BATCH_GET, resp.results_, rank);
    return MMC_OK;
}

Result MmcMetaMgrProxy::ExistKey(const IsExistRequest &req, IsExistResponse &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::EXIST_KEY, UINT32_MAX);
    resp.ret_ = metaMangerPtr_->ExistKey(req.key_);
    if (resp.ret_ == MMC_UNMATCHED_KEY && metaMangerPtr_->IsSsdMetadataSeparated()) {
        // 分离模式下 Meta miss 可能只是 SSD-only；BatchStat 同时返回存在性和预取所需长度。
        std::vector<Result> storageResults;
        std::vector<uint64_t> storageSizes;
        Result storageRet = metaMangerPtr_->BatchLookupStorage({req.key_}, storageResults, storageSizes, UINT32_MAX);
        resp.ret_ = storageRet == MMC_OK ? storageResults.front() : storageRet;
        if (storageRet != MMC_OK) {
            MMC_LOG_WARN("Storage stat failed for key=" << req.key_ << ", ret=" << storageRet);
        }
    }
    IncrementResultCounter(metricManager, RestMetricType::EXIST_KEY, resp.ret_, UINT32_MAX);
    return resp.ret_;
}

void MmcMetaMgrProxy::LookupMissingKeys(const BatchIsExistRequest &req, BatchIsExistResponse &resp)
{
    std::vector<size_t> missingIndexes;
    std::vector<std::string> missingKeys;
    missingIndexes.reserve(req.keys_.size());
    missingKeys.reserve(req.keys_.size());
    for (size_t i = 0; i < resp.results_.size(); ++i) {
        if (resp.results_[i] == MMC_UNMATCHED_KEY) {
            missingIndexes.push_back(i);
            missingKeys.push_back(req.keys_[i]);
        }
    }

    if (!missingKeys.empty()) {
        std::vector<Result> storageResults;
        std::vector<uint64_t> storageSizes;
        Result storageRet = metaMangerPtr_->BatchLookupStorage(missingKeys, storageResults, storageSizes, UINT32_MAX);
        if (storageRet != MMC_OK) {
            MMC_LOG_WARN("Batch storage stat failed, ret=" << storageRet);
            for (size_t index : missingIndexes) {
                resp.results_[index] = storageRet;
            }
        } else {
            for (size_t index = 0; index < missingIndexes.size(); ++index) {
                resp.results_[missingIndexes[index]] = storageResults[index];
            }
        }
    }
}

Result MmcMetaMgrProxy::BatchExistKey(const BatchIsExistRequest &req, BatchIsExistResponse &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::BATCH_EXIST_KEY, UINT32_MAX);
    // 聚合预取：批量交由 MmcMetaManager::BatchExist 一次异步按 rank 回温，避免逐 key 单条预取
    auto ret = metaMangerPtr_->BatchExist(req.keys_, resp.results_);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("batch exist failed, ret: " << ret);
    }

    if (metaMangerPtr_->IsSsdMetadataSeparated()) {
        LookupMissingKeys(req, resp);
    }

    for (size_t i = 0; i < resp.results_.size(); ++i) {
        metricManager.IncrementRequestCounter(RestMetricType::EXIST_KEY, UINT32_MAX);
        if (resp.results_[i] != MMC_OK && resp.results_[i] != MMC_UNMATCHED_KEY) {
            MMC_LOG_ERROR("get key: " << req.keys_[i] << " unexpected result: " << resp.results_[i]);
        }
        IncrementResultCounter(metricManager, RestMetricType::EXIST_KEY, resp.results_[i], UINT32_MAX);
    }
    IncrementBatchResultCounter(metricManager, RestMetricType::BATCH_EXIST_KEY, resp.results_, UINT32_MAX);
    return MMC_OK;
}

Result MmcMetaMgrProxy::BatchPromote(const BatchPromoteRequest &req, BatchPromoteResponse &resp)
{
    resp.results_.reserve(req.keys_.size());
    for (size_t i = 0; i < req.keys_.size(); ++i) {
        auto ret = metaMangerPtr_->PromoteKey(req.keys_[i]);
        resp.results_.emplace_back(ret);
    }
    return MMC_OK;
}

Result MmcMetaMgrProxy::QueryStorage(const QueryRequest &req, QueryResponse &resp)
{
    std::vector<Result> storageResults;
    std::vector<StorageObjectInfo> storageInfos;
    uint32_t storageRank = UINT32_MAX;
    Result storageRet =
        metaMangerPtr_->BatchStorageStatRpc(BatchStorageStatRequest({req.key_}, false), storageResults, storageInfos,
                                            static_cast<uint32_t>(GetRankIdByOperateId(req.operateId_)), &storageRank);
    if (storageRet != MMC_OK) {
        MMC_LOG_WARN("Query storage stat failed, key=" << req.key_ << ", ret=" << storageRet);
        return storageRet;
    }
    if (storageResults.empty()) {
        return MMC_UNMATCHED_KEY;
    }
    if (storageResults.front() == MMC_OK) {
        const uint64_t storageSize = storageInfos.empty() ? 0 : storageInfos[0].size;
        FillStorageQueryInfo(resp.queryInfo_, storageRank, storageSize);
    }
    return storageResults.front();
}

Result MmcMetaMgrProxy::Query(const QueryRequest &req, QueryResponse &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::QUERY, UINT32_MAX);
    if ((req.flag_ & GET_KEY_INFO_FOR_LAYER_WISE) != 0) {
        Result prefetchRet = metaMangerPtr_->PrefetchKeys({req.key_});
        if (prefetchRet != MMC_OK) {
            MMC_LOG_WARN("Query prefetch failed, key=" << req.key_ << ", ret=" << prefetchRet);
        }
    }
    // 预取结果不影响查询，最终以 Query 返回的 Blob/GVA 和结果为准。
    Result metaRet = metaMangerPtr_->Query(req.key_, req.operateId_, req.flag_, resp.queryInfo_);
    // Separated mode keeps SSD-only keys out of the meta container: on a miss, ask storage exactly once
    // (layer-wise queries rely on prefetch and must not get a storage-only descriptor).
    if (metaRet == MMC_UNMATCHED_KEY && metaMangerPtr_->IsSsdMetadataSeparated() &&
        (req.flag_ & GET_KEY_INFO_FOR_LAYER_WISE) == 0) {
        metaRet = QueryStorage(req, resp);
    }
    if (metaRet == MMC_OK && resp.queryInfo_.valid_) {
        metricManager.IncrementQueryHitKeysCounter();
    }
    IncrementResultCounter(metricManager, RestMetricType::QUERY, metaRet, UINT32_MAX);
    return metaRet;
}

void MmcMetaMgrProxy::BatchQueryStorage(const BatchQueryRequest &req, const std::vector<size_t> &missingIndexes,
                                        std::vector<Result> &results, std::vector<MemObjQueryInfo> &queryInfos)
{
    if (missingIndexes.empty()) {
        return;
    }

    std::vector<std::string> missingKeys;
    missingKeys.reserve(missingIndexes.size());
    for (size_t index : missingIndexes) {
        missingKeys.push_back(req.keys_[index]);
    }

    std::vector<Result> storageResults;
    std::vector<StorageObjectInfo> storageInfos;
    uint32_t storageRank = UINT32_MAX;
    Result storageRet = metaMangerPtr_->BatchStorageStatRpc(
        BatchStorageStatRequest(std::move(missingKeys), false), storageResults, storageInfos,
        static_cast<uint32_t>(GetRankIdByOperateId(req.operateId_)), &storageRank);
    if (storageRet != MMC_OK) {
        MMC_LOG_WARN("BatchQuery storage stat failed, key count=" << missingIndexes.size() << ", ret=" << storageRet);
        for (size_t index : missingIndexes) {
            results[index] = storageRet;
        }
    } else {
        for (size_t i = 0; i < missingIndexes.size(); ++i) {
            const size_t index = missingIndexes[i];
            if (i >= storageResults.size() || i >= storageInfos.size()) {
                results[index] = MMC_ERROR;
                continue;
            }
            if (storageResults[i] != MMC_OK) {
                results[index] = storageResults[i];
                continue;
            }
            FillStorageQueryInfo(queryInfos[index], storageRank, storageInfos[i].size);
            results[index] = MMC_OK;
        }
    }
}

Result MmcMetaMgrProxy::BatchQuery(const BatchQueryRequest &req, BatchQueryResponse &resp)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::BATCH_QUERY, UINT32_MAX);
    std::vector<Result> results(req.keys_.size(), MMC_OK);
    if ((req.flag_ & GET_KEY_INFO_FOR_LAYER_WISE) != 0) {
        Result prefetchRet = metaMangerPtr_->PrefetchKeys(req.keys_);
        if (prefetchRet != MMC_OK) {
            MMC_LOG_WARN("BatchQuery prefetch failed, ret=" << prefetchRet);
        }
    }
    resp.batchQueryInfos_.clear();
    resp.batchQueryInfos_.reserve(req.keys_.size());
    std::vector<MemObjQueryInfo> queryInfos(req.keys_.size());
    std::vector<size_t> missingIndexes;
    missingIndexes.reserve(req.keys_.size());
    const bool queryStorageOnMiss =
        metaMangerPtr_->IsSsdMetadataSeparated() && (req.flag_ & GET_KEY_INFO_FOR_LAYER_WISE) == 0;
    for (size_t index = 0; index < req.keys_.size(); ++index) {
        metricManager.IncrementRequestCounter(RestMetricType::QUERY, UINT32_MAX);
        results[index] = metaMangerPtr_->Query(req.keys_[index], req.operateId_, req.flag_, queryInfos[index]);
        if (results[index] == MMC_UNMATCHED_KEY && queryStorageOnMiss) {
            missingIndexes.push_back(index);
        }
    }

    BatchQueryStorage(req, missingIndexes, results, queryInfos);

    for (size_t index = 0; index < req.keys_.size(); ++index) {
        if (results[index] == MMC_OK && queryInfos[index].valid_) {
            metricManager.IncrementQueryHitKeysCounter();
        }
        resp.batchQueryInfos_.push_back(std::move(queryInfos[index]));
        IncrementResultCounter(metricManager, RestMetricType::QUERY, results[index], UINT32_MAX);
    }
    IncrementBatchResultCounter(metricManager, RestMetricType::BATCH_QUERY, results, UINT32_MAX);
    return MMC_OK;
}

Result MmcMetaMgrProxy::HandleUbsIoMetaDelete(const UbsIoMetaDeleteRequest &req)
{
    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.IncrementRequestCounter(RestMetricType::UBSIO_META_DELETE, req.rank_);
    for (const auto &key : req.keys_) {
        Result ret = metaMangerPtr_->RemoveSsdBlob(key, req.rank_);
        IncrementResultCounter(metricManager, RestMetricType::UBSIO_META_DELETE, ret, req.rank_);
    }
    return MMC_OK;
}

} // namespace mmc
} // namespace ock
