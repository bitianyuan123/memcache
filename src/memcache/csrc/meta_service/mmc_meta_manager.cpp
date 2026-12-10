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

#include "mmc_meta_manager.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <atomic>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "mmc_functions.h"
#include "mmc_logger.h"
#include "mmc_meta_metric_manager.h"
#include "mmc_msg_client_meta.h"
#include "mmc_types.h"
#include "mmc_ptracer.h"
#include "mmc_defrag_evict.h"
#include "mmc_config_const.h"
#include "mmc_meta_backup_mgr_factory.h"

namespace ock {
namespace mmc {

extern thread_local std::mt19937 gExpandRanksRng;

constexpr int TIMEOUT_SECOND = 60;
constexpr int BATCH_STORAGE_STAT_RPC_TIMEOUT_SECOND = 1;

namespace {
constexpr size_t kSingleBlobCount = 1U;
constexpr size_t kSsdRewarmBlobCount = 2U;
constexpr uint32_t K_BACKUP_LEASE_RANK_ID = UINT32_MAX;
thread_local std::mt19937 g_storageRankRng{std::random_device{}()};

/* 强制淘汰策略：从 LRU 尾部直接强制释放 5% 的 key，有租约等不可释放的 key 跳过后向后延伸一次 */
constexpr uint64_t FORCE_EVICT_RELEASE_PERCENT = 5U;
constexpr uint64_t FORCE_EVICT_PERCENT_DENOM = 100U;
/* 候选取数倍率：目标数量外预留一倍余量，用于租约跳过后的一次向后延伸 */
constexpr uint64_t FORCE_EVICT_FETCH_MULTIPLIER = 2U;

/* 碎片整理释放策略：单次释放上限 5% */
constexpr uint64_t DEFRAG_EVICT_RELEASE_PERCENT = 5U;
constexpr uint64_t DEFRAG_EVICT_CANDIDATE_PERCENT = 20U;
/* 单次分配调用内强制淘汰的最大重试次数：首次失败后最多再重试一次，仍失败则终止，
   避免逐轮清空整个介质缓存造成无意义的数据丢失（如超过任一 rank 的总容量） */
constexpr uint64_t FORCE_EVICT_MAX_RETRY_COUNT = 1U;

/* drain 目标选择：每个任务随机挑目标 rank；目标空间不足时重新随机选择并重试。
   最多尝试 10 次（含首次），单目标也可在 LRU 等并发操作释放空间后重试成功 */
constexpr uint32_t kDrainDstMaxAttempts = 10U;
constexpr long double kDrainInitialWindowRatio = 0.1L;
constexpr long double kDrainOomHeadroomRatio = 0.05L;

/* drain 目标 rank 的随机源；thread_local 避免跨线程竞争 */
thread_local std::mt19937 g_drainDstRng{std::random_device{}()};

bool IsGvaReadableMedia(MediaType mediaType)
{
    return mediaType == MEDIA_HBM || mediaType == MEDIA_DRAM;
}

Result SelectReadableGvaBlob(const std::vector<MmcMemBlobPtr> &blobs, MmcMemBlobPtr &selectedBlob)
{
    selectedBlob = nullptr;
    if (blobs.size() != kSingleBlobCount && blobs.size() != kSsdRewarmBlobCount) {
        return MMC_UNMATCHED_STATE;
    }

    size_t gvaReadableBlobCount = 0;
    for (const auto &blob : blobs) {
        if (blob == nullptr) {
            return MMC_UNMATCHED_STATE;
        }

        MediaType mediaType = static_cast<MediaType>(blob->Type());
        if (mediaType == MEDIA_SSD) {
            continue;
        }

        if (!IsGvaReadableMedia(mediaType)) {
            return MMC_UNMATCHED_STATE;
        }
        ++gvaReadableBlobCount;
        selectedBlob = blob;
    }

    if (gvaReadableBlobCount != kSingleBlobCount || selectedBlob->State() != READABLE) {
        return MMC_UNMATCHED_STATE;
    }
    return MMC_OK;
}

void FillSingleBlobQueryInfo(const MmcMemObjMetaPtr &objMeta, const MmcMemBlobPtr &blob, MemObjQueryInfo &queryInfo)
{
    queryInfo.blobs_.clear();
    queryInfo.blobs_.reserve(kSingleBlobCount);
    queryInfo.blobs_.push_back(blob->GetDesc());
    queryInfo.numBlobs_ = static_cast<uint8_t>(queryInfo.blobs_.size());
    queryInfo.size_ = objMeta->Size();
    queryInfo.prot_ = objMeta->Prot();
    queryInfo.valid_ = true;
}

} // namespace

Result MmcMetaManager::Get(const std::string &key, uint64_t operateId, MmcBlobFilterPtr filterPtr,
                           MmcMemMetaDesc &objMeta)
{
    MmcMemObjMetaPtr memObj;
    TP_TRACE_BEGIN(TP_MMC_META_GET_LOOKUP_MAP);
    auto ret = metaContainer_->Get(key, memObj);
    TP_TRACE_END(TP_MMC_META_GET_LOOKUP_MAP, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("Get key: " << key << " failed. ErrCode: " << ret);
        return ret;
    }

    TP_TRACE_BEGIN(TP_MMC_META_GET_PROMOTE_LRU);
    ret = metaContainer_->Promote(key);
    TP_TRACE_END(TP_MMC_META_GET_PROMOTE_LRU, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("Get key: " << key << " Promote failed. ErrCode: " << ret);
        return ret;
    }

    TP_TRACE_BEGIN(TP_MMC_META_GET_FILL_METAOBJ);
    ret = ResolveAndFillMetaDesc(key, operateId, filterPtr, memObj, objMeta);
    TP_TRACE_END(TP_MMC_META_GET_FILL_METAOBJ, ret);
    return ret;
}

struct BlobClassification {
    MmcMemBlobPtr upperBlob;
    MmcMemBlobPtr lowerBlob;
    MmcMemBlobPtr pendingBlob;
};

static void ClassifyBlob(const MmcMemBlobPtr &blob, BlobClassification &result)
{
    MediaType type = static_cast<MediaType>(blob->Type());
    bool isLowestTier = (MoveDown(type) == MEDIA_NONE);
    if (isLowestTier) {
        if (blob->State() == READABLE && result.lowerBlob == nullptr) {
            result.lowerBlob = blob;
        }
    } else if (type != MEDIA_NONE) {
        const auto state = blob->State();
        if (state == READABLE) {
            result.upperBlob = blob;
            return;
        }
        if (state == ALLOCATED && result.pendingBlob == nullptr) {
            result.pendingBlob = blob;
        }
    }
}

static BlobClassification ClassifyBlobs(const MmcMemObjMetaPtr &objMeta, MmcBlobFilterPtr filter = nullptr,
                                        const std::function<bool(uint32_t)> &skipRank = nullptr)
{
    BlobClassification result{};
    for (auto &blob : objMeta->GetBlobs(filter)) {
        if (blob == nullptr) {
            continue;
        }
        if (skipRank != nullptr && skipRank(blob->Rank())) {
            continue; // drain/卸载中的 rank 不再对外提供读
        }
        ClassifyBlob(blob, result);
        if (result.upperBlob != nullptr) {
            break;
        }
    }
    return result;
}

static Result WaitPendingRewarm(const std::string &key, const MmcMemObjMetaPtr &memObj, MmcBlobFilterPtr filterPtr,
                                MmcMemBlobPtr &selectedBlob, BlobClassification &classified,
                                std::unique_lock<std::mutex> &guard, const MmcMetaExtConfig &extConfig)
{
    auto timeout = std::chrono::milliseconds(extConfig.pendingWaitTimeoutMs);
    MMC_LOG_DEBUG("rewarm in progress for key " << key << ", waiting " << timeout.count() << "ms");
    TP_TRACE_BEGIN(TP_MMC_META_GET_WAIT_REWARM);
    bool waitOk = memObj->WaitUntil(guard, timeout, [&classified, &memObj, &filterPtr]() {
        classified = ClassifyBlobs(memObj, filterPtr);
        return classified.upperBlob != nullptr || classified.pendingBlob == nullptr;
    });
    TP_TRACE_END(TP_MMC_META_GET_WAIT_REWARM, waitOk ? MMC_OK : MMC_TIMEOUT);
    if (!waitOk || classified.upperBlob == nullptr) {
        MMC_LOG_ERROR("rewarm wait failed for key " << key << ", waitOk=" << waitOk
                                                    << ", timeoutMs=" << timeout.count());
        return waitOk ? MMC_ERROR : MMC_TIMEOUT;
    }
    selectedBlob = classified.upperBlob;
    return MMC_OK;
}

Result MmcMetaManager::TryRewarmForGet(const std::string &key, uint64_t operateId, const MmcMemObjMetaPtr &memObj,
                                       MmcMemBlobPtr &lowerBlob, std::unique_lock<std::mutex> &guard,
                                       MmcMemBlobPtr &selectedBlob)
{
    MediaType srcMedia = static_cast<MediaType>(lowerBlob->Type());
    MediaType dstMedia = MoveUp(srcMedia);
    if (dstMedia == MEDIA_HBM || dstMedia == MEDIA_NONE) {
        MMC_LOG_WARN("Get: skip rewarm, src=" << srcMedia << ", dst=" << dstMedia << ", key=" << key);
        selectedBlob = lowerBlob;
        return MMC_OK;
    }

    uint32_t opRankId = GetRankIdByOperateId(operateId);
    uint32_t opSeq = GetSequenceByOperateId(operateId);
    auto ret = lowerBlob->UpdateState(key, opRankId, opSeq, MMC_READ_START);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("lowerBlob UpdateState MMC_READ_START failed, key=" << key << ", ret=" << ret);
        return ret;
    }

    MmcMemBlobPtr dstBlob = nullptr;
    TP_TRACE_BEGIN(TP_MMC_META_REWARM);
    auto rewarmRet = RewarmBlob(key, memObj, guard, lowerBlob->GetDesc(), dstMedia, dstBlob);
    TP_TRACE_END(TP_MMC_META_REWARM, rewarmRet);
    auto finishRet = lowerBlob->UpdateState(key, opRankId, opSeq, MMC_READ_FINISH);
    if (finishRet != MMC_OK) {
        MMC_LOG_WARN("Failed to release SSD read lease after rewarm, key=" << key << ", ret=" << finishRet);
    }
    MMC_LOG_DEBUG("Get: rewarm try for key " << key << ", src=" << srcMedia << ", dst=" << dstMedia
                                             << ", ret=" << rewarmRet);
    if (rewarmRet != MMC_OK || dstBlob == nullptr) {
        MMC_LOG_ERROR("rewarm failed for key " << key << ", ret=" << rewarmRet);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(lowerBlob->GetDesc().rank_);
        return MMC_ERROR;
    }
    selectedBlob = dstBlob;
    return MMC_OK;
}

static bool IsStorageHit(const BlobClassification &blobs)
{
    return blobs.upperBlob == nullptr && ((blobs.lowerBlob != nullptr && blobs.lowerBlob->Type() == MEDIA_SSD) ||
                                          (blobs.pendingBlob != nullptr && blobs.pendingBlob->IsRewarmOrigin()));
}

static bool ShouldWaitForRewarm(const BlobClassification &blobs, bool separated)
{
    return blobs.upperBlob == nullptr && blobs.pendingBlob != nullptr &&
           (blobs.lowerBlob != nullptr || (separated && blobs.pendingBlob->IsRewarmOrigin()));
}

static void FillObjectAttributes(const MmcMemObjMetaPtr &memObj, MmcMemMetaDesc &objMeta)
{
    objMeta.prot_ = memObj->Prot();
    objMeta.priority_ = memObj->Priority();
    objMeta.size_ = memObj->Size();
}

static void RecordGetHit(const MmcMemBlobPtr &selectedBlob, const MmcMemBlobPtr &lowerBlob, bool storageHit)
{
    if (storageHit) {
        const uint32_t rank = lowerBlob != nullptr ? lowerBlob->GetDesc().rank_ : selectedBlob->GetDesc().rank_;
        MmcMetaMetricManager::GetInstance().IncrementGetHitSsdCounter(rank);
        MmcMetaMetricManager::GetInstance().IncrementRewarmBytes(selectedBlob->Size(), rank);
    } else {
        MmcMetaMetricManager::GetInstance().IncrementGetHitDramCounter(selectedBlob->GetDesc().rank_);
    }
}

static Result FillReadableBlob(const std::string &key, uint64_t operateId, const MmcMemBlobPtr &selectedBlob,
                               MmcMemMetaDesc &objMeta)
{
    uint32_t opRankId = GetRankIdByOperateId(operateId);
    uint32_t opSeq = GetSequenceByOperateId(operateId);
    auto ret = selectedBlob->UpdateState(key, opRankId, opSeq, MMC_READ_START);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("update key " << key << " blob state failed with error: " << ret);
        return ret;
    }
    objMeta.blobs_.push_back(selectedBlob->GetDesc());
    objMeta.numBlobs_ = objMeta.blobs_.size();
    return MMC_OK;
}

static void DiscardUnavailableBlob(MmcMemBlobPtr &blob, const MmcGlobalAllocatorPtr &allocator)
{
    if (blob != nullptr && allocator->IsUnavailable(blob->Rank())) {
        blob = nullptr;
    }
}

Result MmcMetaManager::ResolveAndFillMetaDesc(const std::string &key, uint64_t operateId, MmcBlobFilterPtr filterPtr,
                                              const MmcMemObjMetaPtr &memObj, MmcMemMetaDesc &objMeta)
{
    MMC_LOG_DEBUG("ResolveAndFillMetaDesc key=" << key);

    std::unique_lock<std::mutex> guard(memObj->Mutex());
    auto classified =
        ClassifyBlobs(memObj, filterPtr, [this](uint32_t rank) { return globalAllocator_->IsUnavailable(rank); });
    DiscardUnavailableBlob(classified.upperBlob, globalAllocator_);
    DiscardUnavailableBlob(classified.lowerBlob, globalAllocator_);
    auto selectedBlob = classified.upperBlob;
    auto lowerBlob = classified.lowerBlob;
    auto pendingBlob = classified.pendingBlob;
    // 按本次查询路径分类；历史上从 SSD 回温的 READABLE Blob 仍属于内存命中。
    const bool storageHit = IsStorageHit(classified);
    if (ShouldWaitForRewarm(classified, IsSsdMetadataSeparated())) {
        auto waitRet = WaitPendingRewarm(key, memObj, filterPtr, selectedBlob, classified, guard, extConfig_);
        if (waitRet != MMC_OK) {
            return waitRet;
        }
    }

    if (selectedBlob == nullptr && pendingBlob != nullptr) {
        MMC_LOG_WARN("key " << key << " has ALLOCATED blob without lower tier companion, write in progress");
        FillObjectAttributes(memObj, objMeta);
        objMeta.numBlobs_ = 0;
        return MMC_OK;
    }

    if (selectedBlob == nullptr && lowerBlob != nullptr) {
        auto ret = TryRewarmForGet(key, operateId, memObj, lowerBlob, guard, selectedBlob);
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("rewarm failed for key=" << key << ", ret=" << ret);
            return ret;
        }
    }
    FillObjectAttributes(memObj, objMeta);
    if (selectedBlob == nullptr) {
        MMC_LOG_WARN("Get: no blob available for key " << key);
        objMeta.numBlobs_ = 0;
        return MMC_OK;
    }
    const auto ret = FillReadableBlob(key, operateId, selectedBlob, objMeta);
    if (ret == MMC_OK) {
        RecordGetHit(selectedBlob, lowerBlob, storageHit);
    }
    return ret;
}

std::vector<std::future<void>> MmcMetaManager::SubmitRewarmGroups(GetByRankContext &context, bool attachReadLease)
{
    // 只把实际回温任务提交到回温线程池。pending wait 会阻塞等待条件变量，若也占用该线程池，
    // 并发 BatchGet 会让等待者排在生产者前面，导致真正的回温任务无法运行。
    std::vector<std::future<void>> rewarmFutures;
    for (auto &[rank, group] : context.rankGroups) {
        RewarmGroupContext rewarmContext{context.opRankId, context.opSeq, context.keys, context.objs, context.objMetas};
        auto future = rewarmThreadPool_->Enqueue([this, rank, &group, rewarmContext, attachReadLease]() {
            RewarmRankGroup(rank, group, rewarmContext, attachReadLease);
        });
        if (!future.valid()) {
            MMC_LOG_ERROR("submit rewarm task failed, rollback pending entries, rank=" << rank);
            for (auto index : group) {
                RollbackPendingRewarm(context.keys[index], context.objs[index], context.opRankId, context.opSeq);
            }
            continue;
        }
        rewarmFutures.emplace_back(std::move(future));
    }
    return rewarmFutures;
}

Result MmcMetaManager::GetByRank(const std::vector<std::string> &keys, uint64_t operateId,
                                 std::vector<MmcMemMetaDesc> &objMetas, const std::vector<uint64_t> &sizes,
                                 bool attachReadLease, uint16_t targetMediaType, uint8_t readerSlot)
{
    const size_t keyCount = keys.size();
    objMetas.resize(keyCount);

    if (keyCount == 0) {
        return MMC_OK;
    }
    if (!sizes.empty() && sizes.size() != keyCount) {
        MMC_LOG_ERROR("GetByRank storage size mismatch, keys=" << keyCount << ", sizes=" << sizes.size());
        return MMC_INVALID_PARAM;
    }
    CheckAndEvict(MEDIA_DRAM, 0);
    GetByRankContext context(keys, operateId, objMetas, sizes);
    context.targetMediaType = targetMediaType;
    context.slot = readerSlot;
    TP_TRACE_BEGIN(TP_MMC_META_BATCH_GET_CLASSIFY);
    ClassifyAndGroupMetaKeys(context);
    Result classifyRet = MMC_OK;
    if (IsSsdMetadataSeparated()) {
        classifyRet = ClassifyStorageMisses(context);
    }
    TP_TRACE_END(TP_MMC_META_BATCH_GET_CLASSIFY, classifyRet);
    auto rewarmFutures = SubmitRewarmGroups(context, attachReadLease);
    if (attachReadLease) {
        AttachReadLocks(context);
    }

    // pending key 在当前请求线程内等待，并共享同一个截止时间。这样既不会占用回暖 worker，
    // 也不会让包含多个 pending key 的 BatchGet 把 300ms 超时逐 key 串行累加。
    const auto pendingDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(extConfig_.pendingWaitTimeoutMs);
    for (auto index : context.pendingWaitList) {
        PendingWaitAndFill(context.keys, context.objs, context.opRankId, context.opSeq, context.objMetas, index,
                           attachReadLease, pendingDeadline);
    }

    for (auto &f : rewarmFutures) {
        try {
            f.get();
        } catch (const std::exception &e) {
            MMC_LOG_WARN("GetByRank future failed: " << e.what());
        }
    }
    return classifyRet;
}

bool MmcMetaManager::ClassifyExistingRewarm(size_t index, GetByRankContext &context)
{
    MmcMemObjMetaPtr existingMeta;
    if (metaContainer_->Get(context.keys[index], existingMeta) != MMC_OK || existingMeta == nullptr) {
        return false;
    }
    ClassifyAndGroupMetaKey(index, existingMeta, context);
    return true;
}

void MmcMetaManager::PublishPendingRewarm(size_t index, const MmcMemObjMetaPtr &memObj,
                                          std::vector<MmcMemBlobPtr> &newBlobs, GetByRankContext &context)
{
    const auto &key = context.keys[index];
    const auto pendingBlob = newBlobs.front();
    const auto blobRank = pendingBlob->GetDesc().rank_;
    auto ret = metaContainer_->Insert(memObj->Key(), memObj);
    if (ret != MMC_OK) {
        // 同 Alloc 插入失败路径：先统一出入口摘除 blob，避免 meta↔blob 双向强引用 泄漏
        {
            std::unique_lock<std::mutex> detachGuard(memObj->Mutex());
            memObj->DetachBlobs(nullptr);
        }
        pendingBlob->UpdateState(key, blobRank, 0, MMC_WRITE_FAIL);
        globalAllocator_->Free(newBlobs);
        if (!ClassifyExistingRewarm(index, context)) {
            MMC_LOG_WARN("Separated rewarm meta insert failed, key=" << key << ", ret=" << ret);
            MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(blobRank);
        }
        return;
    }
    // 发布成功：补挂索引；rank 已 stop 时拒绝挂链并回滚容器条目与空间
    ret = memObj->AttachLinkedBlobs();
    if (ret != MMC_OK) {
        (void)metaContainer_->EraseIfMatch(memObj->Key(), memObj);
        pendingBlob->UpdateState(key, blobRank, 0, MMC_WRITE_FAIL);
        globalAllocator_->Free(newBlobs);
        MMC_LOG_WARN("Separated rewarm rollback: rank stopped before index attach, key=" << key);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(blobRank);
        return;
    }

    context.objs[index] = memObj;
    MmcMetaMetricManager::GetInstance().IncrementRewarmBytesCurrent(pendingBlob->Size(), pendingBlob->GetDesc().rank_);
    context.rankGroups[blobRank].push_back(index);
}

void MmcMetaManager::PrepareBatchRewarmBlob(size_t index, const StorageObjectInfo &info, const AllocOptions &allocOpt,
                                            GetByRankContext &context)
{
    const std::string &key = context.keys[index];
    MmcMemMetaDesc &objMeta = context.objMetas[index];
    if (objMeta.numBlobs_ != 0 && !objMeta.blobs_.empty()) {
        return;
    }
    if (ClassifyExistingRewarm(index, context)) {
        return;
    }

    if (allocOpt.preparationResult_ != MMC_OK) {
        MMC_LOG_WARN("Prepare storage Session allocation failed, ret:" << allocOpt.preparationResult_ << ".");
        return;
    }
    auto memObj = NewMemObjMeta(key);
    if (memObj == nullptr) {
        MMC_LOG_WARN("Separated rewarm failed to create meta, key=" << key << ".");
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(context.opRankId);
        return;
    }
    memObj->SetSessionId(info.sessionId);
    const uint64_t storageSize = info.size;
    // 先由 allocator 决定 DRAM Blob 的实际归属，再使用 Blob 自带的 rank 调用同 rank 的 UBSIO。
    std::vector<MmcMemBlobPtr> newBlobs;
    Result ret = AllocWithNodeFallback(allocOpt, newBlobs);
    if (ret != MMC_OK || newBlobs.empty()) {
        MMC_LOG_WARN("Separated rewarm DRAM alloc failed for key=" << key << ", size=" << storageSize
                                                                   << ", ret=" << ret);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(context.opRankId);
        return;
    }

    auto pendingBlob = newBlobs.front();
    const uint32_t blobRank = pendingBlob->GetDesc().rank_;
    pendingBlob->SetRewarmOrigin();
    ret = pendingBlob->UpdateState(key, blobRank, 0, MMC_ALLOCATED_OK);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("Separated rewarm ALLOCATED_OK failed for key=" << key << ", ret=" << ret);
        globalAllocator_->Free(newBlobs);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(blobRank);
        return;
    }

    // attachToIndex=false：未发布的在途对象不入索引链，发布成功后补挂（见 AttachLinkedBlobs）
    if (memObj->AddBlob(pendingBlob, false) != MMC_OK) {
        pendingBlob->UpdateState(key, blobRank, 0, MMC_WRITE_FAIL);
        globalAllocator_->Free(newBlobs);
        MMC_LOG_WARN("Separated rewarm failed to add blob, key=" << key << ".");
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(blobRank);
        return;
    }
    PublishPendingRewarm(index, memObj, newBlobs, context);
}

void MmcMetaManager::PrepareRewarmTask(const std::string &key, size_t index, const MmcMemObjMetaPtr &memObj,
                                       const MmcMemBlobPtr &srcBlob, GetByRankContext &context)
{
    auto readRet = srcBlob->UpdateState(key, context.opRankId, context.opSeq, MMC_READ_START);
    if (readRet != MMC_OK) {
        MMC_LOG_WARN("key: " << key << " srcBlob READ_START failed (rewarm), ret=" << readRet);
        return;
    }

    MediaType dstMedia = MoveUp(static_cast<MediaType>(srcBlob->Type()));
    AllocOptions allocOpt(srcBlob->Size(), 1, static_cast<uint16_t>(dstMedia), {srcBlob->GetDesc().rank_},
                          ALLOC_FORCE_BY_RANK);
    std::vector<MmcMemBlobPtr> newBlobs;
    auto allocRet = globalAllocator_->Alloc(allocOpt, newBlobs);
    if (allocRet != MMC_OK || newBlobs.empty()) {
        MMC_LOG_WARN("key: " << key << " rewarm alloc failed, ret=" << allocRet);
        (void)srcBlob->UpdateState(key, context.opRankId, context.opSeq, MMC_READ_FINISH);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(srcBlob->GetDesc().rank_);
        return;
    }

    newBlobs[0]->SetRewarmOrigin();
    auto statusRet = newBlobs[0]->UpdateState(key, srcBlob->GetDesc().rank_, 0, MMC_ALLOCATED_OK);
    if (statusRet != MMC_OK) {
        MMC_LOG_WARN("key: " << key << " rewarm ALLOCATED_OK failed, ret=" << statusRet);
        globalAllocator_->Free(newBlobs);
        (void)srcBlob->UpdateState(key, context.opRankId, context.opSeq, MMC_READ_FINISH);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(srcBlob->GetDesc().rank_);
        return;
    }

    auto addRet = memObj->AddBlob(newBlobs[0]);
    if (addRet != MMC_OK) {
        MMC_LOG_WARN("key: " << key << " rewarm AddBlob failed, ret=" << addRet);
        globalAllocator_->Free(newBlobs);
        (void)srcBlob->UpdateState(key, context.opRankId, context.opSeq, MMC_READ_FINISH);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(srcBlob->GetDesc().rank_);
        return;
    }

    MmcMetaMetricManager::GetInstance().IncrementRewarmBytesCurrent(newBlobs[0]->Size(), newBlobs[0]->GetDesc().rank_);
    context.rankGroups[srcBlob->GetDesc().rank_].push_back(index);
}

bool MmcMetaManager::CanDirectRead(uint32_t readerRank, uint32_t owner, uint8_t readerSlot, uint8_t &slot) const
{
    return readerSlot != 0 && metaNetServer_ != nullptr && metaNetServer_->IsSameNode(readerRank, owner) &&
           SelectDirectStorage(owner, readerSlot, slot);
}

void MmcMetaManager::ClassifyAndGroupMetaKey(size_t index, const MmcMemObjMetaPtr &memObj, GetByRankContext &context)
{
    const std::string &key = context.keys[index];
    context.objs[index] = memObj;
    metaContainer_->Promote(key);

    std::unique_lock<std::mutex> guard(memObj->Mutex());
    MmcBlobFilterPtr filterPtr = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, MEDIA_NONE, NONE);
    auto blobs = memObj->GetBlobs(filterPtr);
    if (blobs.empty()) {
        MMC_LOG_WARN("key " << key << " exists but has no blob, respond as unmatched");
        return;
    }

    auto classified =
        ClassifyBlobs(memObj, filterPtr, [this](uint32_t rank) { return globalAllocator_->IsUnavailable(rank); });
    auto &selectedBlob = classified.upperBlob;
    auto &pendingBlob = classified.pendingBlob;
    auto &lowerBlob = classified.lowerBlob;

    if (selectedBlob != nullptr) {
        context.objMetas[index].FillFrom(memObj, selectedBlob);
        context.deferredLockList.push_back(index);
        return;
    } else if (pendingBlob != nullptr) {
        // rewarm already in progress by another thread, wait concurrently
        context.pendingWaitList.push_back(index);
        return;
    } else if (lowerBlob == nullptr) {
        return;
    }

    MediaType srcMedia = static_cast<MediaType>(lowerBlob->Type());
    MediaType dstMedia = MoveUp(srcMedia);
    if (dstMedia == MEDIA_HBM || dstMedia == MEDIA_NONE) {
        context.objMetas[index].FillFrom(memObj, lowerBlob);
        context.deferredLockList.push_back(index);
        return;
    }

    if (srcMedia == MEDIA_SSD && static_cast<MediaType>(context.targetMediaType) == MEDIA_HBM &&
        CanDirectRead(context.opRankId, lowerBlob->GetDesc().rank_, context.slot, context.objMetas[index].fileSlot)) {
        context.objMetas[index].FillFrom(memObj, lowerBlob);
        context.deferredLockList.push_back(index);
        return;
    }

    PrepareRewarmTask(key, index, memObj, lowerBlob, context);
}

void MmcMetaManager::ClassifyAndGroupMetaKeys(GetByRankContext &context)
{
    for (size_t index = 0; index < context.keys.size(); ++index) {
        MmcMemObjMetaPtr memObj;
        auto ret = metaContainer_->Get(context.keys[index], memObj);
        if (ret != MMC_OK) {
            if (IsSsdMetadataSeparated()) {
                // 分离模式下 SSD-only key 不在 Meta 中，记录后统一查询 UBSIO。
                context.missingIndexes.push_back(index);
            } else {
                MMC_LOG_DEBUG("key: " << context.keys[index] << " not found in container, ret: " << ret);
            }
            continue;
        }
        ClassifyAndGroupMetaKey(index, memObj, context);
    }
}

Result MmcMetaManager::ClassifyStorageMisses(GetByRankContext &context)
{
    if (context.missingIndexes.empty()) {
        return MMC_OK;
    }

    std::vector<std::string> missingKeys;
    missingKeys.reserve(context.missingIndexes.size());
    for (size_t index : context.missingIndexes) {
        missingKeys.push_back(context.keys[index]);
    }
    std::vector<Result> results(missingKeys.size(), MMC_OK);
    std::vector<StorageObjectInfo> infos;
    if (context.storageInfos.empty()) {
        const auto result =
            BatchStorageStatRpc(BatchStorageStatRequest(std::move(missingKeys)), results, infos, context.opRankId);
        if (result != MMC_OK) {
            return result;
        }
    } else {
        infos.reserve(context.missingIndexes.size());
        for (size_t index : context.missingIndexes) {
            infos.push_back(context.storageInfos[index]);
        }
    }
    const auto options = PrepareStorageAllocations(infos);
    for (size_t index = 0; index < context.missingIndexes.size(); ++index) {
        const size_t keyIndex = context.missingIndexes[index];
        if (results[index] != MMC_OK) {
            continue;
        }
        if (!context.sizes.empty() && context.sizes[keyIndex] != infos[index].size) {
            MMC_LOG_WARN("Storage object size changed before rewarm, item:" << keyIndex << ".");
            continue;
        }
        PrepareBatchRewarmBlob(keyIndex, infos[index], options[index], context);
    }
    return MMC_OK;
}

Result MmcMetaManager::SendBatchRpc(uint32_t rank, BatchRpcData &batch, std::vector<bool> &copyOk)
{
    if (batch.keys.empty()) {
        return MMC_OK;
    }
    if (metaNetServer_.Get() == nullptr) {
        MMC_LOG_ERROR("metaNetServer_ is null, rank=" << rank);
        return MMC_ERROR;
    }

    // move 前先拷出 groupIndices，用于回填逐 key 结果
    std::vector<size_t> groupIndices = batch.groupIndices;
    BatchBlobCopyRequest request(std::move(batch.keys), std::move(batch.srcBlobs), std::move(batch.dstBlobs));
    BatchBlobCopyResponse batchResp;
    auto ret = metaNetServer_->SyncCall(rank, request, batchResp, TIMEOUT_SECOND);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("batch RPC to rank " << rank << " failed, ret=" << ret);
        return ret;
    }
    if (batchResp.results_.size() != groupIndices.size()) {
        MMC_LOG_ERROR("batch RPC resp size mismatch, rank=" << rank << ", expect=" << groupIndices.size()
                                                            << ", got=" << batchResp.results_.size());
        return MMC_ERROR;
    }
    // 逐 key 回填：批量整体成功不代表每个 key 都成功
    for (size_t bi = 0; bi < groupIndices.size(); ++bi) {
        if (batchResp.results_[bi] == MMC_OK) {
            copyOk[groupIndices[bi]] = true;
        } else {
            MMC_LOG_WARN("copy failed for groupIndex=" << groupIndices[bi] << ", rank=" << rank
                                                       << ", ret=" << batchResp.results_[bi]);
        }
    }
    return MMC_OK;
}

void MmcMetaManager::FinalizeRolledBackBlobs(const std::string &key, const MmcMemObjMetaPtr &memObj,
                                             std::vector<MmcMemBlobPtr> &blobs, std::unique_lock<std::mutex> &guard)
{
    guard.unlock();
    memObj->FinalizeBlobs(key, globalAllocator_, blobs, false);
    metaContainer_->EraseIfEmpty(key, [&memObj, &guard](const MmcMemObjMetaPtr &current) {
        if (current.Get() != memObj.Get()) {
            return false;
        }
        guard.lock();
        return current->NumBlobs() == 0;
    });
    if (!guard.owns_lock()) {
        guard.lock();
    }
}

void MmcMetaManager::RollbackEntry(const std::string &key, const MmcMemObjMetaPtr &memObj, const MmcMemBlobPtr &srcBlob,
                                   const MmcMemBlobPtr &dstBlob, uint32_t opRankId, uint32_t opSeq)
{
    if (memObj == nullptr) {
        MMC_LOG_ERROR("rewarm rollback: memObj is null, key=" << key);
        return;
    }
    std::unique_lock<std::mutex> guard(memObj->Mutex(), std::adopt_lock);
    if (dstBlob != nullptr && dstBlob->State() == ALLOCATED) {
        const uint32_t failRank = srcBlob != nullptr ? srcBlob->GetDesc().rank_ : dstBlob->GetDesc().rank_;
        Result failRet = dstBlob->UpdateState(key, failRank, 0, MMC_WRITE_FAIL);
        if (failRet != MMC_OK) {
            MMC_LOG_WARN("Failed to abort pending rewarm blob for key=" << key << ", ret=" << failRet);
        }
    }
    MmcBlobFilterPtr rbFilter =
        dstBlob != nullptr
            ? MmcMakeRef<MmcBlobFilter>(dstBlob->GetDesc().rank_, static_cast<MediaType>(dstBlob->Type()), NONE)
            : nullptr;
    auto blobs = rbFilter != nullptr ? memObj->DetachBlobs(rbFilter) : std::vector<MmcMemBlobPtr>{};
    FinalizeRolledBackBlobs(key, memObj, blobs, guard);
    memObj->NotifyReadable();

    if (srcBlob != nullptr) {
        auto finishRet = srcBlob->UpdateState(key, opRankId, opSeq, MMC_READ_FINISH);
        if (finishRet != MMC_OK) {
            MMC_LOG_WARN("Failed to release SSD read lease during rewarm rollback, key=" << key
                                                                                         << ", ret=" << finishRet);
        }
    }

    MMC_LOG_DEBUG("rollback failed rewarm for key=" << key);
    guard.release();
}

void MmcMetaManager::RollbackPendingRewarm(const std::string &key, const MmcMemObjMetaPtr &memObj, uint32_t opRankId,
                                           uint32_t opSeq)
{
    if (memObj == nullptr) {
        MMC_LOG_ERROR("rollback pending rewarm failed, memObj is null, key=" << key);
        return;
    }

    std::unique_lock<std::mutex> guard(memObj->Mutex());
    auto classified = ClassifyBlobs(memObj);
    RollbackEntry(key, memObj, classified.lowerBlob, classified.pendingBlob, opRankId, opSeq);
    if (classified.lowerBlob != nullptr) {
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(classified.lowerBlob->GetDesc().rank_);
    } else if (classified.pendingBlob != nullptr) {
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(classified.pendingBlob->GetDesc().rank_);
    }
}

static void ReleaseRewarmReadLease(const MmcMemBlobPtr &srcBlob, const std::string &key, const RewarmCtx &ctx,
                                   const char *context)
{
    if (srcBlob != nullptr) {
        auto finishRet = srcBlob->UpdateState(key, ctx.opRankId, ctx.opSeq, MMC_READ_FINISH);
        if (finishRet != MMC_OK) {
            MMC_LOG_WARN("Failed to release SSD read lease " << context << ", key=" << key << ", ret=" << finishRet);
        }
    }
}

Result MmcMetaManager::ApplyRewarm(const std::string &key, const MmcMemObjMetaPtr &memObj, const MmcMemBlobPtr &srcBlob,
                                   const MmcMemBlobDesc &srcDesc, const MmcMemBlobPtr &dstBlob, const RewarmCtx &ctx,
                                   MmcMemMetaDesc &objMeta, bool attachReadLease)
{
    if (memObj == nullptr || dstBlob == nullptr || (srcBlob == nullptr && !IsSsdMetadataSeparated())) {
        MMC_LOG_ERROR("rewarm apply: memObj or dstBlob is null, key=" << key);
        return MMC_ERROR;
    }
    std::unique_lock<std::mutex> guard(memObj->Mutex(), std::adopt_lock);
    Result ret = dstBlob->UpdateState(key, srcDesc.rank_, 0, MMC_WRITE_OK);
    const char *failure = nullptr;
    if (ret != MMC_OK) {
        MMC_LOG_WARN("WRITE_OK failed for key=" << key << ", ret=" << ret);
        failure = "after WRITE_OK failed";
    } else {
        memObj->NotifyReadable();
        if (attachReadLease) {
            ret = dstBlob->UpdateState(key, ctx.opRankId, ctx.opSeq, MMC_READ_START);
            if (ret != MMC_OK) {
                MMC_LOG_WARN("READ_START failed after WRITE_OK for key=" << key << ", ret=" << ret);
                failure = "after READ_START failed";
            }
        }
    }
    if (failure != nullptr) {
        auto rbFilter = MmcMakeRef<MmcBlobFilter>(dstBlob->GetDesc().rank_, ctx.dstMedia, NONE);
        auto blobs = memObj->DetachBlobs(rbFilter);
        FinalizeRolledBackBlobs(key, memObj, blobs, guard);
        ReleaseRewarmReadLease(srcBlob, key, ctx, failure);
        memObj->NotifyReadable();
        guard.release();
        return ret;
    }
    ReleaseRewarmReadLease(srcBlob, key, ctx, "after rewarm");
    // 保留源 SSD blob 作为冗余副本，若 DRAM 被淘汰则无需重复 CopyBlob
    objMeta.FillFromMeta(memObj, {dstBlob->GetDesc()});

    metaContainer_->InsertLru(key, ctx.dstMedia);
    MmcMetaMetricManager::GetInstance().IncrementRewarmCounter(srcDesc.rank_);
    if (attachReadLease) {
        MmcMetaMetricManager::GetInstance().IncrementGetHitSsdCounter(srcDesc.rank_);
    }
    MmcMetaMetricManager::GetInstance().IncrementRewarmBytes(srcDesc.size_, srcDesc.rank_);
    guard.release();
    return MMC_OK;
}

bool MmcMetaManager::PrepareRankRewarm(uint32_t rank, size_t index, const RewarmGroupContext &context,
                                       PreparedRewarm &item)
{
    auto &memObj = context.objs[index];
    if (memObj == nullptr) {
        MMC_LOG_WARN("rewarm: memObj lost for key=" << context.keys[index] << ", rank=" << rank);
        return false;
    }

    std::unique_lock<std::mutex> guard(memObj->Mutex());
    auto classified = ClassifyBlobs(memObj);
    if (classified.lowerBlob == nullptr && !IsSsdMetadataSeparated()) {
        MMC_LOG_WARN("rewarm: source blob lost for key=" << context.keys[index] << ", rank=" << rank);
        RollbackEntry(context.keys[index], memObj, nullptr, classified.pendingBlob, context.opRankId, context.opSeq);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(rank);
        return false;
    }
    if (classified.pendingBlob == nullptr) {
        MMC_LOG_WARN("rewarm: pending blob lost for key=" << context.keys[index] << ", rank=" << rank);
        return false;
    }

    item.src = classified.lowerBlob;
    item.dst = classified.pendingBlob;
    item.srcDesc = item.src != nullptr
                       ? item.src->GetDesc()
                       : MmcMemBlobDesc(item.dst->GetDesc().rank_, UINT64_MAX, item.dst->Size(), MEDIA_SSD, READABLE);
    item.dstDesc = item.dst->GetDesc();
    return true;
}

void MmcMetaManager::FinishRankRewarm(size_t index, const RewarmGroupContext &context, const PreparedRewarm &item,
                                      const RewarmCtx &ctx, bool attachReadLease)
{
    auto &memObj = context.objs[index];
    std::unique_lock<std::mutex> guard(memObj->Mutex());
    auto classified = ClassifyBlobs(memObj);
    const bool srcChanged =
        classified.lowerBlob == nullptr ? !IsSsdMetadataSeparated() : classified.lowerBlob->GetDesc() != item.srcDesc;
    const bool dstChanged = classified.pendingBlob == nullptr || classified.pendingBlob->GetDesc() != item.dstDesc;
    if (srcChanged || dstChanged) {
        MMC_LOG_ERROR("rewarm finalize: blobs changed for key=" << context.keys[index] << ", srcChanged=" << srcChanged
                                                                << ", dstChanged=" << dstChanged);
        if (dstChanged && item.src != nullptr) {
            (void)item.src->UpdateState(context.keys[index], context.opRankId, context.opSeq, MMC_READ_FINISH);
        } else if (!dstChanged) {
            RollbackEntry(context.keys[index], memObj, item.src, item.dst, context.opRankId, context.opSeq);
        }
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(item.srcDesc.rank_);
        return;
    }

    if (!item.copied) {
        RollbackEntry(context.keys[index], memObj, classified.lowerBlob, classified.pendingBlob, context.opRankId,
                      context.opSeq);
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(item.srcDesc.rank_);
        return;
    }

    Result ret = ApplyRewarm(context.keys[index], memObj, classified.lowerBlob, item.srcDesc, classified.pendingBlob,
                             ctx, context.objMetas[index], attachReadLease);
    if (ret != MMC_OK) {
        MmcMetaMetricManager::GetInstance().IncrementRewarmFailCounter(item.srcDesc.rank_);
    }
}

void MmcMetaManager::RewarmRankGroup(uint32_t rank, const std::vector<size_t> &indices,
                                     const RewarmGroupContext &context, bool attachReadLease)
{
    size_t groupSize = indices.size();
    if (groupSize == 0) {
        return;
    }
    std::vector<PreparedRewarm> items(groupSize);
    BatchRpcData batch;
    batch.keys.reserve(groupSize);
    batch.srcBlobs.reserve(groupSize);
    batch.dstBlobs.reserve(groupSize);
    batch.groupIndices.reserve(groupSize);
    for (size_t j = 0; j < groupSize; ++j) {
        auto &item = items[j];
        if (PrepareRankRewarm(rank, indices[j], context, item)) {
            batch.keys.push_back(context.keys[indices[j]]);
            batch.srcBlobs.push_back(item.srcDesc);
            batch.dstBlobs.push_back(item.dstDesc);
            batch.groupIndices.push_back(j);
        }
    }
    std::vector<bool> copyOk(groupSize, false);
    TP_TRACE_BEGIN(TP_MMC_META_BATCH_GET_REWARM_RPC);
    Result rpcRet = SendBatchRpc(rank, batch, copyOk);
    TP_TRACE_END(TP_MMC_META_BATCH_GET_REWARM_RPC, rpcRet);

    const auto srcMedia = static_cast<MediaType>(items.front().srcDesc.mediaType_);
    RewarmCtx ctx{context.opRankId, context.opSeq, srcMedia, MoveUp(srcMedia)};

    if (rpcRet != MMC_OK) {
        MMC_LOG_ERROR("batch RPC failed for rank=" << rank << ", ret=" << rpcRet);
    }

    TP_TRACE_BEGIN(TP_MMC_META_BATCH_GET_REWARM_FINALIZE);
    for (const auto j : batch.groupIndices) {
        items[j].copied = rpcRet == MMC_OK && copyOk[j];
        FinishRankRewarm(indices[j], context, items[j], ctx, attachReadLease);
    }
    TP_TRACE_END(TP_MMC_META_BATCH_GET_REWARM_FINALIZE, MMC_OK);
}

void MmcMetaManager::AttachReadLocks(GetByRankContext &context)
{
    TP_TRACE_BEGIN(TP_MMC_META_BATCH_GET_READ_START);
    for (auto index : context.deferredLockList) {
        const auto &key = context.keys[index];
        const auto &memObj = context.objs[index];
        auto &objMeta = context.objMetas[index];
        // 清除分组阶段填写的元数据，取得读租约后再生成返回结果。
        objMeta.blobs_.clear();
        objMeta.numBlobs_ = 0;
        objMeta.fileSlot = 0;
        objMeta.ssdRouteUnavailable = false;
        if (memObj == nullptr) {
            MMC_LOG_WARN("GetByRank: deferred memObj lost for key=" << key);
            continue;
        }

        // 持对象锁重新选择可读副本，优先使用上层介质。
        std::unique_lock<std::mutex> guard(memObj->Mutex());
        auto classified = ClassifyBlobs(memObj);
        auto &blob = classified.upperBlob != nullptr ? classified.upperBlob : classified.lowerBlob;
        if (blob == nullptr) {
            MMC_LOG_WARN("GetByRank: no readable blob for deferred key=" << key);
            continue;
        }

        const auto rank = blob->Rank();
        const bool isSsd = blob->Type() == MEDIA_SSD;
        uint8_t fileSlot = 0;
        // 分组后 DRAM 副本可能被淘汰。
        // 若只剩 SSD，仅在目标为 HBM 且同节点 slot 路由有效时直读。
        if (isSsd &&
            (context.targetMediaType != MEDIA_HBM || !CanDirectRead(context.opRankId, rank, context.slot, fileSlot))) {
            objMeta.ssdRouteUnavailable = true;
            MMC_LOG_DEBUG("SSD direct route unavailable, key=" << key << ", owner=" << rank
                                                               << ", reader=" << context.opRankId
                                                               << ", readerSlot=" << static_cast<uint32_t>(context.slot)
                                                               << ", targetMedia=" << context.targetMediaType);
            continue;
        }
        auto ret = blob->UpdateState(key, context.opRankId, context.opSeq, MMC_READ_START);
        if (ret != MMC_OK) {
            MMC_LOG_WARN("GetByRank: deferred READ_START failed for key=" << key << ", ret=" << ret);
            continue;
        }

        objMeta.FillFrom(memObj, blob);
        objMeta.fileSlot = fileSlot;
        auto &metrics = MmcMetaMetricManager::GetInstance();
        if (isSsd) {
            metrics.IncrementGetHitSsdCounter(rank);
        } else {
            metrics.IncrementGetHitDramCounter(rank);
        }
    }
    TP_TRACE_END(TP_MMC_META_BATCH_GET_READ_START, MMC_OK);
}

void MmcMetaManager::PendingWaitAndFill(const std::vector<std::string> &keys, const std::vector<MmcMemObjMetaPtr> &objs,
                                        uint32_t opRankId, uint32_t opSeq, std::vector<MmcMemMetaDesc> &objMetas,
                                        size_t index, bool attachReadLease,
                                        const std::chrono::steady_clock::time_point &deadline)
{
    auto &memObj = objs[index];
    if (memObj == nullptr) {
        MMC_LOG_ERROR("pending wait: memObj is null, key=" << keys[index]);
        return;
    }
    std::unique_lock<std::mutex> guard(memObj->Mutex());
    auto classified = ClassifyBlobs(memObj);
    if (classified.upperBlob == nullptr) {
        const auto now = std::chrono::steady_clock::now();
        if (now < deadline) {
            memObj->WaitUntil(guard, deadline - now, [&classified, &memObj]() {
                classified = ClassifyBlobs(memObj);
                return classified.upperBlob != nullptr || classified.pendingBlob == nullptr;
            });
        }
    }

    if (classified.upperBlob != nullptr) {
        if (attachReadLease) {
            auto readRet = classified.upperBlob->UpdateState(keys[index], opRankId, opSeq, MMC_READ_START);
            if (readRet != MMC_OK) {
                MMC_LOG_WARN("key: " << keys[index] << " pending rewarm READ_START failed, ret=" << readRet);
                return;
            }
            const uint32_t rank = classified.upperBlob->GetDesc().rank_;
            MmcMetaMetricManager::GetInstance().IncrementGetHitDramCounter(rank);
        }
        objMetas[index].FillFromMeta(memObj, {classified.upperBlob->GetDesc()});
    } else {
        MMC_LOG_WARN("key: " << keys[index] << " pending rewarm timeout or no readable blob, pendingState="
                             << (classified.pendingBlob != nullptr ? static_cast<int>(classified.pendingBlob->State())
                                                                   : static_cast<int>(REMOVING)));
    }
}

Result MmcMetaManager::ExistKeyCore(const std::string &key, MmcMemObjMetaPtr &memObj, MmcMemBlobPtr &upperBlob,
                                    MmcMemBlobPtr &lowerBlob)
{
    auto ret = metaContainer_->Get(key, memObj);
    if (ret != MMC_OK) {
        if (ret == MMC_UNMATCHED_KEY) {
            MMC_LOG_DEBUG("Not exist, key:" << key << " ret:" << ret);
        } else {
            MMC_LOG_ERROR("Failed to get key:" << key << " ret:" << ret);
        }
        return ret;
    }

    // 不在此处逐 key Promote：exist 冷热调整统一由调用方处理（单 key 走 ExistKey 的 Promote、
    // 批量走 BatchExist 的 BatchPromote），避免批量查询逐 key 拿写锁。此处仅保留只读 Get + ClassifyBlobs。

    // 在持有锁的单次遍历内完成分类并返回上层/低层可读 blob，
    // 调用方据此判断预取资格，无需再次加锁或再次读 blobs。
    std::unique_lock<std::mutex> guard(memObj->Mutex());
    auto classified = ClassifyBlobs(memObj);
    upperBlob = classified.upperBlob;
    lowerBlob = classified.lowerBlob;
    if (upperBlob == nullptr && lowerBlob == nullptr) {
        MMC_LOG_DEBUG("Key is exist but do not have readable blob key:" << key);
        return MMC_UNMATCHED_KEY;
    }
    return MMC_OK;
}

Result MmcMetaManager::ExistKey(const std::string &key)
{
    MmcMemObjMetaPtr memObj;
    MmcMemBlobPtr upperBlob;
    MmcMemBlobPtr lowerBlob;
    auto ret = ExistKeyCore(key, memObj, upperBlob, lowerBlob);
    if (ret != MMC_OK) {
        return ret;
    }

    // 单 key 查询保留冷热调整：exist 命中大概率紧接着 get，提前 Promote 有助于降低 get 前被淘汰的概率
    metaContainer_->Promote(key);

    // 预取：如果 key 仅存在于低层介质，无上层 READABLE blob 则触发预取
    if (extConfig_.prefetchEnabled && upperBlob == nullptr && lowerBlob != nullptr) {
        MMC_LOG_DEBUG("ExistKey triggering prefetch for key " << key);
        Result prefetchRet = AsyncPrefetchKeys({key});
        if (prefetchRet != MMC_OK) {
            MMC_LOG_WARN("Failed to submit prefetch for key " << key << ", ret: " << prefetchRet);
        }
    }

    return MMC_OK;
}

Result MmcMetaManager::BatchExist(const std::vector<std::string> &keys, std::vector<Result> &results)
{
    results.assign(keys.size(), MMC_UNMATCHED_KEY);
    std::vector<std::string> prefetchCandidates;
    std::vector<std::string> existKeys;
    for (size_t i = 0; i < keys.size(); ++i) {
        MmcMemObjMetaPtr memObj;
        MmcMemBlobPtr upperBlob;
        MmcMemBlobPtr lowerBlob;
        Result ret = ExistKeyCore(keys[i], memObj, upperBlob, lowerBlob);
        results[i] = ret;
        if (ret == MMC_OK) {
            existKeys.push_back(keys[i]);
            if (extConfig_.prefetchEnabled && upperBlob == nullptr && lowerBlob != nullptr) {
                prefetchCandidates.push_back(keys[i]);
            }
        }
    }

    // 批量提升冷热：一次持锁处理所有命中 key，替代逐 key Promote 的 O(N) 次锁申请/释放
    if (!existKeys.empty()) {
        // 容器 key 为非拥有视图：此处 view 指向 existKeys 内的字符串，仅在本调用期间使用
        std::vector<std::string_view> existKeyViews;
        existKeyViews.reserve(existKeys.size());
        for (const auto &existKey : existKeys) {
            existKeyViews.emplace_back(existKey);
        }
        metaContainer_->BatchPromote(existKeyViews);
    }

    // 聚合预取：命中的低层介质 key 由同一后台任务按 rank 批量回温。
    if (!prefetchCandidates.empty()) {
        Result prefetchRet = AsyncPrefetchKeys(prefetchCandidates);
        if (prefetchRet != MMC_OK) {
            MMC_LOG_WARN("Failed to submit batch prefetch, key count=" << prefetchCandidates.size()
                                                                       << ", ret: " << prefetchRet);
        }
    }
    return MMC_OK;
}

Result MmcMetaManager::PromoteKey(const std::string &key)
{
    return metaContainer_->Promote(key);
}

void MmcMetaManager::CheckAndEvict(MediaType media, uint64_t wantAllocSize)
{
    auto evictWatermarks = GetEvictWatermark();
    std::vector<uint16_t> nowMemoryThresholds;
    const auto needEvictList =
        globalAllocator_->GetNeedEvictList(evictWatermarks, nowMemoryThresholds, media, wantAllocSize);
    if (needEvictList.empty()) {
        return;
    }
    bool expected = false;
    // 与碎片强制淘汰（AllocWithForceEvict）互斥：共用 evictCheck_ 单飞行，强制淘汰进行中时跳过本轮
    if (!evictCheck_.compare_exchange_strong(expected, true)) {
        return;
    }
    auto moveFunc = [this](std::string_view key, const MmcMemObjMetaPtr &objMeta,
                           MediaType srcMediaType) -> EvictResult {
        return this->EvictCallBackFunction(std::string(key), objMeta, srcMediaType);
    };

    auto evictFuture = threadPool_->Enqueue(
        [&](const std::vector<std::pair<uint16_t, uint16_t>> &evictWatermarksL,
            const std::vector<MediaType> &needEvictListL, const std::vector<uint16_t> &nowMemoryThresholds,
            const std::function<EvictResult(const std::string_view &key, const MmcMemObjMetaPtr &objMeta, MediaType)>
                &moveFuncL) {
            metaContainer_->MultiLevelElimination(evictWatermarksL, needEvictListL, nowMemoryThresholds, moveFuncL,
                                                  evictYieldInterval_, evictYieldDurationUs_);
            bool expected = true;
            evictCheck_.compare_exchange_strong(expected, false);
        },
        evictWatermarks, needEvictList, nowMemoryThresholds, moveFunc);
    if (!evictFuture.valid()) {
        MMC_LOG_ERROR("submit evict task failed");
        evictCheck_.store(false);
    }
}

Result MmcMetaManager::AllocWithForceEvict(const AllocOptions &allocOpt, MediaType media,
                                           const std::vector<uint32_t> &fragmentedRanks, Result originRet,
                                           std::vector<MmcMemBlobPtr> &blobs)
{
    // 与 CheckAndEvict 互斥（共用 evictCheck_ 单飞行）：同一时刻仅一个淘汰在执行，
    // 常规淘汰进行中时本次直接返回原始失败，调用方重试即可
    bool expected = false;
    if (!evictCheck_.compare_exchange_strong(expected, true)) {
        return originRet;
    }
    // RAII 保证任何退出路径（含异常）都恢复单飞行标志，避免标志卡死后所有淘汰失效
    struct EvictFlagGuard {
        std::atomic<bool> &flag_;
        ~EvictFlagGuard()
        {
            flag_.store(false);
        }
    } flagGuard{evictCheck_};

    Result ret = originRet;
    // 同步强制淘汰后重试分配：失败后最多再重试一次，仍失败则终止，
    // 避免逐轮清空整个介质缓存造成无意义的数据丢失（如超过任一 rank 的总容量）
    for (uint64_t retry = 0; retry <= FORCE_EVICT_MAX_RETRY_COUNT; ++retry) {
        // 同步 force evict 释放耗时：从上一次分配失败到本次释放结束（下一次分配开始前）
        TP_TRACE_BEGIN(TP_MMC_META_FORCE_EVICT_RELEASE);
        const size_t releasedCount = ForceEvictForFragmentation(media, fragmentedRanks, allocOpt.blobSize_);
        TP_TRACE_END(TP_MMC_META_FORCE_EVICT_RELEASE, MMC_OK);
        // 无可释放的 key 时终止重试
        if (releasedCount == 0) {
            break;
        }
        ret = AllocWithNodeFallback(allocOpt, blobs);
        if (ret == MMC_OK) {
            break;
        }
        MMC_LOG_WARN("AllocWithForceEvict times" << retry << ", media: " << media
                                                 << ", blobSize: " << allocOpt.blobSize_);
    }
    return ret;
}

size_t MmcMetaManager::ForceEvictForFragmentation(MediaType media, const std::vector<uint32_t> &fragmentedRanks,
                                                  uint64_t wantAllocSize)
{
    if (media == MEDIA_NONE || media == MEDIA_SSD) {
        MMC_LOG_WARN("ForceEvictForFragmentation skip, invalid media: " << media);
        return 0;
    }
    if (fragmentedRanks.empty()) {
        MMC_LOG_WARN("ForceEvictForFragmentation skip, no fragmented rank on media: " << media);
        return 0;
    }
    // drain 期间源 rank 冻结：既不为它腾空间，也不释放它上面的副本
    std::vector<uint32_t> candidateRanks;
    const auto drainingRanks = globalAllocator_->GetDrainingRanks();
    std::copy_if(fragmentedRanks.begin(), fragmentedRanks.end(), std::back_inserter(candidateRanks),
                 [&drainingRanks](uint32_t rank) { return drainingRanks.count(rank) == 0; });
    if (candidateRanks.empty()) {
        MMC_LOG_DEBUG("ForceEvictForFragmentation skip, all fragmented ranks are draining, media: " << media);
        return 0;
    }

    size_t totalKeys = metaContainer_->GetKeyCount(media);
    if (totalKeys == 0) {
        MMC_LOG_WARN("ForceEvictForFragmentation skip, no keys on media: " << media);
        return 0;
    }
    const size_t releaseTarget =
        std::max(totalKeys * FORCE_EVICT_RELEASE_PERCENT / FORCE_EVICT_PERCENT_DENOM, static_cast<size_t>(1));

    // 从 LRU 尾部直接强制释放 5% 的 key；有活跃租约等不可释放的 key 跳过后，
    // 向后延伸一次补足目标（候选预留一倍余量），遍历完候选即结束，不再继续延伸
    const size_t fetchCount = std::min(releaseTarget * FORCE_EVICT_FETCH_MULTIPLIER, totalKeys);
    const auto candidateKeys = metaContainer_->GetEvictCandidateKeys(media, fetchCount);

    size_t releasedCount = 0;
    for (const auto &key : candidateKeys) {
        if (releasedCount >= releaseTarget) {
            break;
        }
        // 同步释放：move-down 或直接删除，跳过有活跃租约的 key；仅释放碎片化 rank 上的 blob在 ForceReleaseKey 内部完成
        if (ForceReleaseKey(key, media, candidateRanks)) {
            ++releasedCount;
        }
    }

    MMC_LOG_INFO("ForceEvictForFragmentation media: " << media << ", wantAllocSize: " << wantAllocSize
                                                      << ", totalKeys: " << totalKeys << ", releaseTarget: "
                                                      << releaseTarget << ", released: " << releasedCount
                                                      << ", fragmentedRanks.size: " << candidateRanks.size());
    return releasedCount;
}

static uint32_t SelectEvictRank(const MmcMemObjMetaPtr &objMeta, const MmcBlobFilterPtr &filter,
                                const std::vector<uint32_t> &targetRanks)
{
    // 选取首个命中 targetRanks 的 READABLE blob
    std::vector<MmcMemBlobDesc> evictBlobs;
    objMeta->GetBlobsDesc(evictBlobs, filter);
    for (const auto &desc : evictBlobs) {
        if (std::find(targetRanks.begin(), targetRanks.end(), desc.rank_) != targetRanks.end()) {
            return desc.rank_;
        }
    }
    return UINT32_MAX;
}

static bool HasBlobOnMedia(const MmcMemObjMetaPtr &objMeta, MediaType media)
{
    MmcBlobFilterPtr anyStateFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, media, NONE);
    return (anyStateFilter != nullptr) && !objMeta->GetBlobs(anyStateFilter).empty();
}

bool MmcMetaManager::ForceReleaseKey(const std::string &key, MediaType media, const std::vector<uint32_t> &targetRanks)
{
    // 与 EvictCallBackFunction 同构但同步执行：双写已保证数据在目标层有副本，
    // 直接同步删除源层 blob 无需 move-down；有活跃租约时跳过（LRU 不动）。
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        return false;
    }

    MmcBlobFilterPtr mediaFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, media, READABLE);
    if (mediaFilter == nullptr) {
        MMC_LOG_ERROR("ForceReleaseKey create filter failed, key=" << key);
        return false;
    }

    bool shouldErase = false;
    bool hasSameMediaBlob = false;
    {
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        const auto evictRank = SelectEvictRank(objMeta, mediaFilter, targetRanks);
        // 目标 rank 无可释放的 READABLE blob，LRU 不动
        if (evictRank == UINT32_MAX) {
            return false;
        }
        MmcBlobFilterPtr srcFilter = MmcMakeRef<MmcBlobFilter>(evictRank, media, READABLE);
        if (srcFilter == nullptr) {
            MMC_LOG_ERROR("ForceReleaseKey create src filter failed, key=" << key);
            return false;
        }
        if (CheckActiveLease(key, objMeta, srcFilter)) {
            return false;
        }
        MmcMetaMetricManager::GetInstance().IncrementEvictCounter(evictRank);
        // 同步删除：DetachBlobs + FinalizeBlobs，内存立即归还分配器
        DoRemoveBlobs(key, objMeta, srcFilter, false);
        shouldErase = (objMeta->NumBlobs() == 0);
        if (!shouldErase) {
            hasSameMediaBlob = HasBlobOnMedia(objMeta, media);
        }
    }
    // 重新判空（锁序：容器锁 → objMeta 锁，与 EvictDefragTargets 一致）
    if (shouldErase) {
        metaContainer_->EraseIfEmpty(key, [](const MmcMemObjMetaPtr &meta) {
            std::unique_lock<std::mutex> guard(meta->Mutex());
            return meta->NumBlobs() == 0;
        });
    } else if (!hasSameMediaBlob) {
        metaContainer_->InsertLru(key, MEDIA_NONE);
    }
    return true;
}

void MmcMetaManager::DefragEvict()
{
    // defragCheck_ 防止碎片整理定时任务自身并发
    bool expected = false;
    if (!defragCheck_.compare_exchange_strong(expected, true)) {
        MMC_LOG_WARN("DefragEvict skip: previous defrag task still running");
        return;
    }
    MMC_LOG_DEBUG("DefragEvict begin: regular/force eviction in progress");
    // 投递异步任务前同步检测：仅当存在碎片化（多段空闲且不可用空闲占比超阈值）的
    // (media, loc) 时才执行异步整理，无碎片时不空转线程池
    std::vector<std::pair<MediaType, std::vector<MmcLocation>>> defragLocs = DetectDefragLocs();
    if (defragLocs.empty()) {
        MMC_LOG_DEBUG("DefragEvict skip: no fragmented address space");
        defragCheck_.store(false);
        return;
    }

    // 实际释放前与水位淘汰（CheckAndEvict）/强制淘汰（AllocWithForceEvict）互斥：
    // 共用 evictCheck_ 单飞行；检测阶段仅读全局分配器无需互斥，进入释放环节才争用
    bool evictExpected = false;
    if (!evictCheck_.compare_exchange_strong(evictExpected, true)) {
        MMC_LOG_WARN("DefragEvict skip: regular/force eviction in progress");
        defragCheck_.store(false);
        return;
    }

    size_t totalFragmentedLocs = 0;
    for (const auto &defragLoc : defragLocs) {
        totalFragmentedLocs += defragLoc.second.size();
    }
    MMC_LOG_INFO("DefragEvict start: fragmented media groups: " << defragLocs.size()
                                                                << ", fragmented locs: " << totalFragmentedLocs);

    auto future = threadPool_->Enqueue([this, defragLocs = std::move(defragLocs)]() {
        // 碎片化的 (media, loc) 已同步检测得出，media 与 loc 作为入参逐组整理
        for (const auto &defragLoc : defragLocs) {
            DefragEvictForMedia(defragLoc.first, defragLoc.second);
        }
        defragCheck_.store(false);
        evictCheck_.store(false);
    });
    if (!future.valid()) {
        MMC_LOG_ERROR("submit defrag evict task failed");
        defragCheck_.store(false);
        evictCheck_.store(false);
    }
}

std::vector<std::pair<MediaType, std::vector<MmcLocation>>> MmcMetaManager::DetectDefragLocs()
{
    // 同步碎片检测：逐介质枚举已挂载 location，取空闲段快照按碎片浪费率判断
    // （不可用空闲占比超阈值且至少两段空闲才值得整理），结果按介质分组，无碎片时为空
    const uint64_t maxAlignedSize = globalAllocator_->GetMaxAlignedSize();
    const uint64_t minUsableBlockSize = maxAlignedSize != 0 ? maxAlignedSize : DEFRAG_EVICT_MIN_USABLE_BLOCK_SIZE;
    MMC_LOG_DEBUG("DetectDefragLocs: maxAlignedSize: " << maxAlignedSize
                                                       << ", minUsableBlockSize: " << minUsableBlockSize);
    std::vector<std::pair<MediaType, std::vector<MmcLocation>>> defragLocs;
    for (MediaType media = MEDIA_HBM; media != MEDIA_NONE; media = MoveDown(media)) {
        if (media == MEDIA_SSD) {
            continue;
        }
        std::vector<MmcLocation> fragmentedLocs;
        for (const auto &loc : globalAllocator_->GetMediaLocations(media)) {
            const auto freeSegments = globalAllocator_->GetFreeSegments(loc);
            uint64_t fragmentedRate = 0;
            if (IsDefragWorthy(freeSegments, fragmentedRate, defragEvictThreshold_.load(std::memory_order_relaxed),
                               minUsableBlockSize)) {
                fragmentedLocs.push_back(loc);
            }
            MMC_LOG_DEBUG("DetectDefragLocs: fragmented loc, media: " << media << ", rank: " << loc.rank_
                                                                      << ", freeSegments: " << freeSegments.size()
                                                                      << ", fragmentedRate: " << fragmentedRate << "%");
        }
        if (!fragmentedLocs.empty()) {
            defragLocs.emplace_back(media, std::move(fragmentedLocs));
        }
    }
    return defragLocs;
}

void MmcMetaManager::DefragEvictForMedia(MediaType media, const std::vector<MmcLocation> &locs)
{
    if (media == MEDIA_NONE || media == MEDIA_SSD) {
        return;
    }

    // 冷 key 候选池与 5% 释放目标按介质计算（rank 循环外只取一次），复用容器现有 LRU 原语
    std::unordered_set<std::string> coldKeys;
    size_t releaseTarget = 0;
    if (!GetDefragColdKeys(media, coldKeys, releaseTarget)) {
        return;
    }

    MMC_LOG_INFO("DefragEvictForMedia start: media: " << media << ", fragmented locs: " << locs.size() << ", coldKeys: "
                                                      << coldKeys.size() << ", releaseTarget: " << releaseTarget);

    // 逐 (rank, media) 分配器整理：不同 rank 的 gva 地址空间独立，不可跨 rank 归并。
    // locs 为同步检测判碎片化的地址空间
    const auto drainingRanks = globalAllocator_->GetDrainingRanks();
    for (const auto &loc : locs) {
        // 排空中的 rank 马上要下线，没必要再整理它的碎片；同时也避免与 drain 抢 key
        if (drainingRanks.find(loc.rank_) != drainingRanks.end()) {
            MMC_LOG_DEBUG("DefragEvictForMedia skip draining rank: " << loc.rank_ << ", media: " << media);
            continue;
        }
        DefragEvictForRank(media, loc, coldKeys, releaseTarget);
    }
}

bool MmcMetaManager::GetDefragColdKeys(MediaType media, std::unordered_set<std::string> &coldKeys,
                                       size_t &releaseTarget)
{
    const size_t totalKeys = metaContainer_->GetKeyCount(media);
    const size_t coldCount =
        std::max(totalKeys * DEFRAG_EVICT_CANDIDATE_PERCENT / DEFRAG_EVICT_PERCENT_DENOM, static_cast<size_t>(1));
    const auto coldKeyVec = metaContainer_->GetEvictCandidateKeys(media, coldCount);
    coldKeys.insert(coldKeyVec.begin(), coldKeyVec.end());
    if (coldKeys.empty()) {
        MMC_LOG_DEBUG("DefragEvictForMedia skip: no cold key, media: " << media);
        return false;
    }
    releaseTarget =
        std::max(totalKeys * DEFRAG_EVICT_RELEASE_PERCENT / DEFRAG_EVICT_PERCENT_DENOM, static_cast<size_t>(1));
    MMC_LOG_INFO("GetDefragColdKeys media: " << media << ", totalKeys: " << totalKeys << ", coldCount: " << coldCount
                                             << ", releaseTarget: " << releaseTarget);
    return true;
}

static bool MatchesDefragLocation(const MmcMemBlobPtr &blob, MediaType media, uint32_t rank)
{
    return blob != nullptr && static_cast<MediaType>(blob->Type()) == media && blob->Rank() == rank;
}

static bool HasDefragLocation(const MmcMemObjMetaPtr &objMeta, MediaType media, uint32_t rank)
{
    if (objMeta == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> objGuard(objMeta->Mutex());
    for (const auto &blob : objMeta->GetBlobs()) {
        if (MatchesDefragLocation(blob, media, rank)) {
            return true;
        }
    }
    return false;
}

bool MmcMetaManager::BuildDefragBlobIndex(MediaType media, uint32_t rank,
                                          const std::unordered_set<std::string> &coldKeys,
                                          std::vector<DefragBlobEntry> &blobIdx,
                                          std::unordered_map<uint32_t, std::string> &coldKeyCopies)
{
    // 两阶段构建，避免并行遍历时对共享容器加锁：
    //   阶段 1（可并行）：只读筛选出「在该 (media, rank) 地址空间有 blob」的 key，
    //     结果由容器按 shard 并行收集、单线程合并，谓词内部不写任何共享状态；
    //   阶段 2（单线程）：为命中的 key 分配编号、登记 coldKeyCopies、填充 blobIdx。
    // 冷 key 的 key 字符串必须在阶段 1 的读锁内被 copy 出来（matched 持有 key 副本），
    // 否则 IterateIf 返回后锁已释放，再解引用容器内的 key 会悬垂。
    std::map<std::string, MmcMemObjMetaPtr> matched;
    metaContainer_->IterateIf(
        [media, rank](std::string_view, const MmcMemObjMetaPtr &objMeta) {
            return HasDefragLocation(objMeta, media, rank);
        },
        matched);
    uint32_t keyCount = 0;
    for (const auto &item : matched) {
        const std::string &key = item.first;
        const MmcMemObjMetaPtr &objMeta = item.second;
        const bool isCold = coldKeys.count(key) > 0;
        std::vector<DefragBlobEntry> entries;
        {
            std::lock_guard<std::mutex> objGuard(objMeta->Mutex());
            for (const auto &blob : objMeta->GetBlobs()) {
                if (MatchesDefragLocation(blob, media, rank)) {
                    entries.push_back({blob->Gva(), MmcBlobAllocator::AllocSizeAlignUp(blob->Size()), keyCount,
                                       isCold && blob->State() == READABLE});
                }
            }
        }
        if (entries.empty()) {
            continue; // 阶段 1 已筛过，理论上不会发生；防御 blob 在两步之间被移除
        }
        if (isCold) {
            coldKeyCopies.emplace(keyCount, key);
        }
        blobIdx.insert(blobIdx.end(), entries.begin(), entries.end());
        ++keyCount;
    }

    // metaMap_ 为 unordered_map，遍历序任意：PickDefragWindow 契约要求 blobIdx 按 gva 升序
    std::sort(blobIdx.begin(), blobIdx.end(),
              [](const DefragBlobEntry &l, const DefragBlobEntry &r) { return l.gva_ < r.gva_; });
    if (blobIdx.empty()) {
        MMC_LOG_DEBUG("DefragEvictForMedia skip: no blob in address space, media: " << media << ", rank: " << rank);
        return false;
    }
    return true;
}

void MmcMetaManager::DefragEvictForRank(MediaType media, MmcLocation loc,
                                        const std::unordered_set<std::string> &coldKeys, size_t releaseTarget)
{
    // 检测与投递之间存在时滞，重新预判碎片状态：已消除（单段连续或不可用空闲
    // 占比已降至阈值以下）则跳过该地址空间
    // 可用块阈值优先取分配器历史上出现过的最大对齐分配块（字节），无历史记录（0）时回退默认 3MB
    const uint64_t maxAlignedSize = globalAllocator_->GetMaxAlignedSize();
    const uint64_t minUsableBlockSize = maxAlignedSize != 0 ? maxAlignedSize : DEFRAG_EVICT_MIN_USABLE_BLOCK_SIZE;
    MMC_LOG_INFO("DefragEvictForRank: media: " << media << ", rank: " << loc.rank_ << ", maxAlignedSize: "
                                               << maxAlignedSize << ", minUsableBlockSize: " << minUsableBlockSize);
    const auto freeSegments = globalAllocator_->GetFreeSegments(loc);
    uint64_t beforeFragmentedRate = 0;
    if (!IsDefragWorthy(freeSegments, beforeFragmentedRate, defragEvictThreshold_.load(std::memory_order_relaxed),
                        minUsableBlockSize)) {
        MMC_LOG_DEBUG("DefragEvictForRank skip: no longer fragmented, media: " << media << ", rank: " << loc.rank_);
        return;
    }

    // blob 索引构建在 manager 层完成（此处 Value=MmcMemObjMetaPtr，可安全解引用 GetBlobs()/Mutex()）
    std::vector<DefragBlobEntry> blobIdx;
    std::unordered_map<uint32_t, std::string> coldKeyCopies;
    if (!BuildDefragBlobIndex(media, loc.rank_, coldKeys, blobIdx, coldKeyCopies)) {
        return;
    }

    const auto bestKeyIdx = PickDefragWindow(freeSegments, blobIdx, releaseTarget);
    if (bestKeyIdx.empty()) {
        MMC_LOG_DEBUG("DefragEvictForMedia: no releasable consecutive window, media: "
                      << media << ", rank: " << loc.rank_ << ", coldKeys: " << coldKeys.size()
                      << ", blobs: " << blobIdx.size());
        return;
    }

    std::vector<std::string_view> targets;
    targets.reserve(bestKeyIdx.size());
    // coldKeyCopies 持有 key，直到本次同步淘汰结束。同一 key 可被多个窗口选中。
    for (const uint32_t idx : bestKeyIdx) {
        targets.emplace_back(coldKeyCopies.at(idx));
    }

    MMC_LOG_INFO("DefragEvict media: " << media << ", rank: " << loc.rank_ << ", freeSegments: " << freeSegments.size()
                                       << ", fragmentedRate: " << beforeFragmentedRate << "%"
                                       << ", coldKeys: " << coldKeys.size() << ", blobs: " << blobIdx.size()
                                       << ", releaseTarget: " << releaseTarget
                                       << ", selected consecutive keys: " << targets.size());

    // 与 CheckAndEvict 同构：复用 EvictCallBackFunction 做 move-down
    auto moveFunc = [this](std::string_view key, const MmcMemObjMetaPtr &objMeta,
                           MediaType srcMediaType) -> EvictResult {
        return this->EvictCallBackFunction(std::string(key), objMeta, srcMediaType);
    };
    const size_t evicted =
        metaContainer_->EvictDefragTargets(targets, moveFunc, media, evictYieldInterval_, evictYieldDurationUs_);
    const auto freeSegmentsAfter = globalAllocator_->GetFreeSegments(loc);
    const uint64_t afterFragmentedRate = GetDefragWastePercent(freeSegmentsAfter, minUsableBlockSize);
    MMC_LOG_INFO("DefragEvict done: media: " << media << ", rank: " << loc.rank_ << ", targets: " << targets.size()
                                             << ", evicted: " << evicted << ", fragmentedRate: " << afterFragmentedRate
                                             << "%");
}

// session亲和做节点的延迟打散，每次只打散一个节点的ranks，减少多节点shuffle带来的性能影响
Result MmcMetaManager::AllocWithNodeFallback(const AllocOptions &options, std::vector<MmcMemBlobPtr> &blobs)
{
    if (options.sessionNodeEnds_.empty()) {
        return globalAllocator_->Alloc(options, blobs);
    }

    AllocOptions attempt{options.blobSize_, options.numBlobs_, options.mediaType_, {}, options.flags_};
    attempt.sessionId_ = options.sessionId_;
    for (size_t nodeEnd : options.sessionNodeEnds_) {
        const size_t offset = attempt.preferredRank_.size();
        attempt.preferredRank_.insert(attempt.preferredRank_.end(), options.preferredRank_.begin() + offset,
                                      options.preferredRank_.begin() + nodeEnd);
        if (offset != 0) {
            std::shuffle(attempt.preferredRank_.begin() + offset, attempt.preferredRank_.end(), gExpandRanksRng);
        }
        // Retain earlier nodes so replicas can span nodes; only the final exhaustion logs a warning.
        attempt.sessionNodeProbe_ = nodeEnd != options.preferredRank_.size();
        const auto ret = globalAllocator_->Alloc(attempt, blobs);
        if (ret != MMC_ERROR) {
            return ret;
        }
    }

    return MMC_ERROR;
}

Result MmcMetaManager::RetryFragmentedAlloc(const std::string &key, const AllocOptions &allocOpt, Result ret,
                                            std::vector<MmcMemBlobPtr> &blobs)
{
    // 内存碎片场景：水位线正常，但申请大小超过当前系统中最大的单个连续空闲块，
    // 同步执行强制淘汰并在本次调用内重试分配，确保清理完成后即可分配成功
    MediaType media = static_cast<MediaType>(allocOpt.mediaType_);
    if (media == MEDIA_NONE) {
        media = globalAllocator_->GetTopLayerMediumType();
    }
    if (media != MEDIA_NONE && media != MEDIA_SSD && globalAllocator_->IsFragmentation(media, allocOpt.blobSize_)) {
        // 逐 rank 检测碎片：Alloc 经 ArrangeLocality/RandomAssign 可能在任意 rank 上失败，
        // preferredRank_ 不能反映实际失败的 rank，须检查该介质所有已挂载 rank
        auto fragmentedRanks = globalAllocator_->GetFragmentedRanks(media, allocOpt.blobSize_);
        if (!fragmentedRanks.empty()) {
            MMC_LOG_WARN("Alloc failed by fragmentation, media: "
                         << media << ", wantSize: " << allocOpt.blobSize_
                         << ", maxContiguousFree: " << globalAllocator_->GetMaxContiguousFreeSize(media)
                         << ", fragmentedRanks: " << fragmentedRanks.size() << ", trigger force evict");
            ret = AllocWithForceEvict(allocOpt, media, fragmentedRanks, ret, blobs);
            if (ret == MMC_OK) {
                MMC_LOG_INFO("Alloc succeed after force evict, key=" << key);
            }
        }
    }
    return ret;
}

Result MmcMetaManager::GrantAllocLeases(const MmcMemObjMetaPtr &tempMetaObj, const std::vector<MmcMemBlobPtr> &blobs,
                                        uint64_t operateId, uint64_t leaseTtlMs)
{
    const auto &key = tempMetaObj->Key();
    const uint64_t actualLeaseTtlMs = leaseTtlMs == 0 ? defaultTtlMs_.load(std::memory_order_relaxed) : leaseTtlMs;
    MMC_LOG_DEBUG("Alloc key=" << key << ", leaseTtlMs=" << leaseTtlMs
                               << ", defaultTtlMs_=" << defaultTtlMs_.load(std::memory_order_relaxed)
                               << ", actualLeaseTtlMs=" << actualLeaseTtlMs);
    const uint32_t opRankId = GetRankIdByOperateId(operateId);
    const uint32_t opSeq = GetSequenceByOperateId(operateId);
    for (auto &blob : blobs) {
        blob->SetDefaultLeaseTtlMs(actualLeaseTtlMs);
        MMC_LOG_DEBUG("Blob allocated, key=" << key << ", size=" << blob->Size() << ", rank=" << blob->Rank());
        // attachToIndex=false：Insert 前未发布，不入索引链（P1 结构性规避，见 AttachLinkedBlobs）
        tempMetaObj->AddBlob(blob, false);
        // Establish the write lease before publishing the object to the eviction container.
        auto leaseRet = blob->UpdateState(key, opRankId, opSeq, MMC_ALLOCATED_OK);
        if (leaseRet != MMC_OK) {
            MMC_LOG_WARN("Alloc: grant write lease failed, key=" << key << ", ret=" << leaseRet);
            return leaseRet;
        }
    }
    return MMC_OK;
}

Result MmcMetaManager::PublishAllocatedBlobs(const MmcMemObjMetaPtr &tempMetaObj, std::vector<MmcMemBlobPtr> &blobs)
{
    const auto &key = tempMetaObj->Key();
    // 发布前二次检查：lease 建立期间 rank 可能刚被标记不可用
    for (const auto &blob : blobs) {
        if (blob != nullptr && globalAllocator_->IsUnavailable(blob->Rank())) {
            MMC_LOG_WARN("Alloc rejected before publish: rank " << blob->Rank() << " is unavailable, key=" << key);
            {
                std::unique_lock<std::mutex> detachGuard(tempMetaObj->Mutex());
                tempMetaObj->DetachBlobs(nullptr);
            }
            globalAllocator_->Free(blobs);
            return static_cast<Result>(MMC_NOT_ENOUGH_MEMORY);
        }
    }
    auto ret = metaContainer_->Insert(tempMetaObj->Key(), tempMetaObj);
    if (ret != MMC_OK) {
        // 插入失败：必须经统一出入口摘除已挂接 blob（释放反向索引与 blob->owner 引用），
        // 否则 meta↔blob 双向强引用 无法析构；摘除后再归还空间
        {
            std::unique_lock<std::mutex> detachGuard(tempMetaObj->Mutex());
            tempMetaObj->DetachBlobs(nullptr);
        }
        globalAllocator_->Free(blobs);
        if (ret != MMC_DUPLICATED_OBJECT) {
            MMC_LOG_ERROR("Fail to insert " << key << " into MmcMetaContainer. ret:" << ret);
        }
    } else {
        // 发布成功：补挂索引链。Attach 前会检查 blob 所属 rank 是否已 stop；
        // 已 stop 时拒绝挂链，这里撤回容器条目并归还空间，避免返回已卸载内存段。
        ret = tempMetaObj->AttachLinkedBlobs();
        if (ret != MMC_OK) {
            (void)metaContainer_->EraseIfMatch(tempMetaObj->Key(), tempMetaObj);
            globalAllocator_->Free(blobs);
            MMC_LOG_ERROR("Alloc rollback: rank stopped before index attach, key=" << key);
        }
    }
    return ret;
}

static void FillAllocatedMeta(const MmcMemObjMetaPtr &tempMetaObj, uint64_t operateId, bool repeated,
                              MmcMemMetaDesc &objMeta)
{
    const auto &key = tempMetaObj->Key();
    const auto opRankId = GetRankIdByOperateId(operateId);
    const auto opSeq = GetSequenceByOperateId(operateId);
    std::unique_lock<std::mutex> guard(tempMetaObj->Mutex());
    for (auto &blob : tempMetaObj->GetBlobs()) {
        if (blob != nullptr && repeated && blob->Type() != MEDIA_SSD) {
            auto leaseRet = blob->UpdateState(key, opRankId, opSeq, MMC_REPEAT_ALLOC);
            if (leaseRet != MMC_OK) {
                MMC_LOG_WARN("Alloc: grant write lease failed, key=" << key << ", ret=" << leaseRet);
            }
        }
    }
    FillObjectAttributes(tempMetaObj, objMeta);
    tempMetaObj->GetBlobsDesc(objMeta.blobs_);
    objMeta.numBlobs_ = objMeta.blobs_.size();
}

Result MmcMetaManager::AllocateWritableBlobs(const std::string &key, const AllocOptions &allocOpt,
                                             std::vector<MmcMemBlobPtr> &blobs)
{
    MMC_LOG_DEBUG("Blob allocating key=" << key << ", " << allocOpt);
    Result ret = AllocWithNodeFallback(allocOpt, blobs);
    if (ret != MMC_OK) {
        globalAllocator_->Free(blobs);
        ret = RetryFragmentedAlloc(key, allocOpt, ret, blobs);
        if (ret != MMC_OK) {
            if (ret == MMC_NOT_ENOUGH_MEMORY) {
                // drain/容量不足是可重试的常规路径，入口已有 WARN，这里不重复打 ERROR
                MMC_LOG_DEBUG("Alloc " << allocOpt.blobSize_ << " failed, ret:" << ret);
            } else {
                MMC_LOG_ERROR("Alloc " << allocOpt.blobSize_ << " failed, ret:" << ret);
            }
            return ret;
        }
    }

    // drain/卸载已开始：拒绝在不可用 rank 上发布，已占用的空间立即归还，
    // 避免"索引 drain 完又有在途 Alloc 挂进来"，从而不再需要全表兜底扫描。
    for (const auto &blob : blobs) {
        if (blob != nullptr && globalAllocator_->IsUnavailable(blob->Rank())) {
            MMC_LOG_WARN("Alloc rejected: rank " << blob->Rank() << " is unavailable, key=" << key);
            globalAllocator_->Free(blobs);
            return static_cast<Result>(MMC_NOT_ENOUGH_MEMORY);
        }
    }
    return MMC_OK;
}

Result MmcMetaManager::Alloc(const std::string &key, const AllocOptions &allocOpt, uint64_t operateId,
                             uint64_t leaseTtlMs, MmcMemMetaDesc &objMeta)
{
    MmcMemObjMetaPtr tempMetaObj = NewMemObjMeta(key, allocOpt.sessionId_);
    if (tempMetaObj == nullptr) {
        MMC_LOG_ERROR("Fail to malloc tempMetaObj");
        return MMC_MALLOC_FAILED;
    }

    std::vector<MmcMemBlobPtr> blobs;
    auto ret = AllocateWritableBlobs(key, allocOpt, blobs);
    if (ret != MMC_OK) {
        return ret;
    }

    ret = GrantAllocLeases(tempMetaObj, blobs, operateId, leaseTtlMs);
    if (ret != MMC_OK) {
        globalAllocator_->Free(blobs);
        return ret;
    }

    ret = PublishAllocatedBlobs(tempMetaObj, blobs);
    const bool repeated = ret == MMC_DUPLICATED_OBJECT && (allocOpt.flags_ & ALLOC_FLAGS_GVA_MALLOC_MASK);
    if (repeated) {
        tempMetaObj = nullptr;
        auto repRet = metaContainer_->Get(key, tempMetaObj);
        if (repRet != MMC_OK || tempMetaObj == nullptr) {
            MMC_LOG_ERROR("Unexcept error! key: " << key << " not find in MmcMetaContainer. ret:" << repRet);
            return MMC_ERROR;
        }
    } else if (ret != MMC_OK) {
        return ret;
    }

    FillAllocatedMeta(tempMetaObj, operateId, repeated, objMeta);
    return MMC_OK;
}

static Result UpdateBlobState(const std::string &key, const MmcMemBlobPtr &blob, uint32_t opRankId, uint32_t opSeq,
                              BlobActionResult actRet)
{
    MMC_LOG_DEBUG("UpdateState: updating blob, key=" << key << ", gva=" << blob->Gva()
                                                     << ", curState=" << static_cast<uint32_t>(blob->State())
                                                     << ", newState=" << static_cast<uint32_t>(actRet));
    auto ret = blob->UpdateState(key, opRankId, opSeq, actRet);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("UpdateState: blob UpdateState failed, key="
                      << key << ", gva=" << blob->Gva() << ", rank=" << opRankId << ", seq=" << opSeq
                      << ", curState=" << static_cast<uint32_t>(blob->State())
                      << ", action=" << static_cast<uint32_t>(actRet) << ", ret=" << ret);
    }
    return ret;
}

Result MmcMetaManager::RemoveFailedWrite(const std::string &key, const MmcLocation &loc)
{
    MMC_LOG_DEBUG("UpdateState: WRITE_FAIL for key=" << key << ", loc=" << loc << ", removing key");
    const auto ret = Remove(key);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("UpdateState: Failed remove key " << key << ", ret: " << ret);
    }
    return ret;
}

Result MmcMetaManager::UpdateState(const std::string &key, const MmcLocation &loc, const BlobActionResult &actRet,
                                   uint64_t operateId)
{
    uint32_t opRankId = GetRankIdByOperateId(operateId);
    uint32_t opSeq = GetSequenceByOperateId(operateId);
    MMC_LOG_DEBUG("UpdateState enter, key=" << key << ", loc=" << loc << ", action=" << static_cast<uint32_t>(actRet)
                                            << ", opRank=" << opRankId << ", opSeq=" << opSeq);

    if (actRet == MMC_WRITE_FAIL) {
        return RemoveFailedWrite(key, loc);
    }

    MmcMemObjMetaPtr metaObj;
    // when update state, do not update the lru
    Result result = MMC_OK;
    auto ret = metaContainer_->Get(key, metaObj);
    if (ret != MMC_OK || metaObj == nullptr) {
        MMC_LOG_DEBUG("UpdateState: Cannot find " << key << " memObjMeta! ret:" << ret
                                                  << ", action:" << static_cast<uint32_t>(actRet) << ", loc=" << loc);
        return MMC_UNMATCHED_KEY;
    }
    MmcBlobFilterPtr filter = MmcMakeRef<MmcBlobFilter>(loc.rank_, loc.mediaType_, NONE);
    std::vector<std::pair<uint32_t, uint16_t>> storedBlobs;
    {
        std::unique_lock<std::mutex> guard(metaObj->Mutex());

        std::vector<MmcMemBlobPtr> blobs = metaObj->GetBlobs(filter);

        if (blobs.empty()) {
            MMC_LOG_WARN("UpdateState: no matching blobs for key=" << key << ", loc=" << loc
                                                                   << ", action=" << static_cast<uint32_t>(actRet));
        }

        for (auto blob : blobs) {
            if (UpdateBlobState(key, blob, opRankId, opSeq, actRet) != MMC_OK) {
                result = MMC_ERROR;
                continue;
            }
            if (blob->State() == READABLE) {
                metaObj->NotifyReadable();
            }
            if (actRet == MMC_WRITE_OK) {
                storedBlobs.emplace_back(blob->Rank(), blob->Type());
            }
        }
    }
    // 回调在 metaObj 锁外发布，避免持锁调用外部回调
    for (const auto &b : storedBlobs) {
        KvEventStored(key, b.first, b.second);
    }
    MMC_LOG_DEBUG("UpdateState exit, key=" << key << ", loc=" << loc << ", action=" << static_cast<uint32_t>(actRet)
                                           << ", result=" << result);
    return result;
}

bool MmcMetaManager::CheckActiveLease(const std::string &key, const MmcMemObjMetaPtr &meta,
                                      const MmcBlobFilterPtr &filter)
{
    // 契约：调用方必须已持有 meta->Mutex()，因此 GetBlobs 遍历是安全的
    bool hasActiveLease = false;
    uint32_t leaseUseCount = 0;
    uint64_t leaseRemainTtlMs = 0;
    const char *leaseType = "read";
    for (const auto &blob : meta->GetBlobs(filter)) {
        if (blob != nullptr && blob->UseCount() > 0) {
            hasActiveLease = true;
            leaseUseCount = blob->UseCount();
            leaseRemainTtlMs = blob->LeaseTimeoutTtlMs();
            leaseType = (blob->State() == ALLOCATED) ? "write" : "read";
            break;
        }
    }
    if (hasActiveLease) {
        MMC_LOG_WARN("Remove key=" << key << " with active " << leaseType << " lease, useCount=" << leaseUseCount
                                   << ", remainTtlMs=" << leaseRemainTtlMs);
    }
    return hasActiveLease;
}

void MmcMetaManager::PushRemoveList(const std::string &key, const MmcMemObjMetaPtr &meta,
                                    const MmcBlobFilterPtr &filter, bool triggerSsdPreFree)
{
    bool hasActiveLease = CheckActiveLease(key, meta, filter);

    TP_TRACE_RECORD(TP_MMC_META_EVICT_DELETE_COUNT, 1000ULL, hasActiveLease ? -1 : 0);
    const MmcThreadPoolPtr &pool = hasActiveLease ? removeThreadPool_ : threadPool_;

    auto future = pool->Enqueue(
        [this](const std::string keyL, const MmcMemObjMetaPtr metaL, MmcBlobFilterPtr filterL,
               bool triggerSsdPreFreeL) {
            std::unique_lock<std::mutex> guard(metaL->Mutex());
            DoRemoveBlobs(keyL, metaL, filterL, triggerSsdPreFreeL);
            return MMC_OK;
        },
        key, meta, filter, triggerSsdPreFree);
    if (!future.valid()) {
        // 异步入队失败（线程池已停止）：调用方已持锁，直接同步执行
        DoRemoveBlobs(key, meta, filter, triggerSsdPreFree);
    }
}

void MmcMetaManager::DoRemoveBlobs(const std::string &key, const MmcMemObjMetaPtr &meta, const MmcBlobFilterPtr &filter,
                                   bool triggerSsdPreFree)
{
    // 契约：调用方必须已持有 meta->Mutex()（异步 lambda 内自行加锁，同步兜底由调用方持锁）
    auto blobs = meta->DetachBlobs(filter);
    std::unique_lock<std::mutex> adoptGuard(meta->Mutex(), std::adopt_lock);
    adoptGuard.unlock();
    meta->FinalizeBlobs(key, globalAllocator_, blobs, true, triggerSsdPreFree);
    adoptGuard.lock();
    adoptGuard.release();
    for (const auto &blob : blobs) {
        KvEventRemoved(key, blob->Rank(), blob->Type());
    }
    // 不在此处 Erase：容器层删除由各调用方负责（evict 外层/Remove/RemoveAll 已完成容器删除），
    // 异步重复 Erase 既有 ABA 风险（可能删掉并发重建的新对象），
    // 也会与 evict 外层/EraseAll 持有的容器写锁形成自死锁，此处只需释放 blob
}

Result MmcMetaManager::BlobDeleteRpc(const std::string &key, const MmcMemBlobDesc &blob)
{
    if (metaNetServer_.Get() == nullptr) {
        MMC_LOG_WARN("metaNetServer_ is null, skip BlobDelete RPC for key: " << key);
        return MMC_ERROR;
    }
    BlobDeleteRequest req(key, blob.rank_, blob);
    BlobDeleteResponse resp;
    Result ret = metaNetServer_->SyncCall(blob.rank_, req, resp, TIMEOUT_SECOND);
    if (ret != MMC_OK || resp.ret_ != MMC_OK) {
        MMC_LOG_ERROR("failed to delete blob by RPC for key: " << key << ", rank: " << blob.rank_ << ", ret: " << ret
                                                               << ", resp: " << resp.ret_);
        return MMC_ERROR;
    }
    MMC_LOG_DEBUG("Deleted blob via RPC successfully, key=" << key << ", rank=" << blob.rank_);
    return MMC_OK;
}

Result MmcMetaManager::RemoveSsdBlob(const std::string &key, uint32_t rank)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("RemoveSsdBlob: key=" << key << " not found");
        return MMC_UNMATCHED_KEY;
    }
    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    MmcBlobFilterPtr ssdFilter = MmcMakeRef<MmcBlobFilter>(rank, MEDIA_SSD, NONE);
    if (ssdFilter == nullptr) {
        MMC_LOG_ERROR("RemoveSsdBlob: create filter failed for key=" << key);
        return MMC_MALLOC_FAILED;
    }
    auto blobs = objMeta->DetachBlobs(ssdFilter);
    guard.unlock();
    objMeta->FinalizeBlobs(key, globalAllocator_, blobs, false);
    for (const auto &blob : blobs) {
        KvEventRemoved(key, blob->Rank(), blob->Type());
    }
    guard.lock();
    MMC_LOG_DEBUG("RemoveSsdBlob: key=" << key << ", rank=" << rank);
    if (objMeta->NumBlobs() == 0) {
        guard.unlock();
        metaContainer_->Erase(key);
        MMC_LOG_DEBUG("RemoveSsdBlob: key=" << key << " fully removed (no remaining blobs)");
    }
    return MMC_OK;
}

std::string MmcMetaManager::GetObjectSessionId(const std::string &key, const MmcMemBlobDesc &source)
{
    MmcMemObjMetaPtr object;
    if (metaContainer_->Get(key, object) != MMC_OK || object == nullptr) {
        return {};
    }
    std::lock_guard<std::mutex> guard(object->Mutex());
    for (const auto &blob : object->GetBlobs()) {
        if (blob->GetDesc() == source) {
            return object->SessionId();
        }
    }
    return {};
}

Result MmcMetaManager::AcquireBackupReadLease(const std::string &key, const MmcMemBlobDesc &source,
                                              BackupReadLease &lease)
{
    if (source.mediaType_ != MEDIA_DRAM) {
        return MMC_INVALID_PARAM;
    }
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        return MMC_UNMATCHED_KEY;
    }
    std::lock_guard<std::mutex> guard(objMeta->Mutex());
    for (const auto &blob : objMeta->GetBlobs()) {
        if (blob->GetDesc() != source || blob->State() != READABLE) {
            continue;
        }
        // Use an internal rank and the existing sequence generator to avoid sharing client lease IDs.
        const uint32_t sequence = GetSequenceByOperateId(GenerateOperateId(K_BACKUP_LEASE_RANK_ID));
        BackupReadLease acquiredLease{key, objMeta, sequence};
        Result ret = blob->UpdateState(key, K_BACKUP_LEASE_RANK_ID, sequence, MMC_READ_START);
        if (ret == MMC_OK) {
            lease = std::move(acquiredLease);
        }
        return ret;
    }
    return MMC_UNMATCHED_STATE;
}

void MmcMetaManager::ReleaseBackupReadLease(const BackupReadLease &lease)
{
    if (lease.object == nullptr) {
        return;
    }
    // Release through the original object even if the key was removed or recreated.
    std::lock_guard<std::mutex> guard(lease.object->Mutex());
    for (const auto &blob : lease.object->GetBlobs()) {
        // Only release this operation's lease from a readable blob still owned by the object.
        if (blob->Type() != MEDIA_DRAM || blob->State() != READABLE ||
            !blob->HasLease(K_BACKUP_LEASE_RANK_ID, lease.sequence)) {
            continue;
        }
        Result ret = blob->UpdateState(lease.key, K_BACKUP_LEASE_RANK_ID, lease.sequence, MMC_READ_FINISH);
        if (ret != MMC_OK) {
            MMC_LOG_WARN("Release backup read lease failed, key=" << lease.key << ", ret=" << ret);
        }
        return;
    }
}

Result MmcMetaManager::AddSsdBlob(const std::string &key, const MmcMemBlobDesc &desc)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("Key not found for adding SSD blob, key=" << key);
        return MMC_UNMATCHED_KEY;
    }
    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    // SSD 副本不走 allocator 释放，无切块语义，allocSize 显式置 0
    auto ssdBlob = MmcMakeRef<MmcMemBlob>(desc.rank_, 0, desc.size_, MEDIA_SSD, READABLE, 0,
                                          defaultTtlMs_.load(std::memory_order_relaxed));
    if (ssdBlob == nullptr) {
        MMC_LOG_ERROR("Failed to create SSD blob, key=" << key);
        return MMC_MALLOC_FAILED;
    }
    Result ret = objMeta->AddBlob(ssdBlob);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("Failed to add SSD blob to meta object, key=" << key << ", ret=" << ret);
        return ret;
    }
    guard.unlock();
    KvEventStored(key, desc.rank_, ssdBlob->Type());
    MMC_LOG_DEBUG("Added SSD blob, key=" << key << ", rank=" << desc.rank_ << ", size=" << desc.size_);
    return MMC_OK;
}

bool MmcMetaManager::TryLazyRemove(const std::string &key, Result &ret, bool keepSsdOnEvict)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("LazyRemove: key=" << key << " not found");
        ret = MMC_UNMATCHED_KEY;
        return true;
    }
    // 先置位淘汰行为再标记懒删除，避免淘汰线程在两者之间把 SSD 副本一并删除；
    // Demote 失败时回滚，交给后续路径决定按普通删除还是立即 KEEP_SSD 处理
    if (keepSsdOnEvict) {
        objMeta->SetKeepSsdOnEvict(true);
    }
    // 身份校验版本：Get 之后 key 可能已被删除并同名重建，不能把新对象标成懒删除
    Result demoteRet = metaContainer_->DemoteIfMatch(key, objMeta);
    if (demoteRet == MMC_OK) {
        MMC_LOG_DEBUG("LazyRemove: key=" << key << " marked lazy, FIFO eviction order, keepSsd=" << keepSsdOnEvict);
        ret = MMC_OK;
        return true;
    }
    if (keepSsdOnEvict) {
        objMeta->SetKeepSsdOnEvict(false);
    }
    if (demoteRet == MMC_SKIPPED) {
        // key 不在内存层 LRU（SSD-only 停泊或迁移中）：自然淘汰不会触及，退化为立即全量删除，
        // 避免返回成功却永不释放
        MMC_LOG_DEBUG("LazyRemove: key=" << key << " has no memory-tier LRU entry, fallback to immediate remove");
        return false;
    }
    if (demoteRet == MMC_UNMATCHED_KEY) {
        // Get 与 Demote 之间被并发删除或同名重建：目标对象已不在容器中，按未命中返回，
        // 既不再走立即删除（可能删掉重建后的新对象），也不改动新对象的淘汰状态
        MMC_LOG_DEBUG("LazyRemove: key=" << key << " was removed or replaced concurrently");
        ret = MMC_UNMATCHED_KEY;
        return true;
    }
    MMC_LOG_WARN("LazyRemove: Demote failed for key=" << key << ", ret=" << demoteRet
                                                      << ", falling back to immediate remove");
    return false;
}

bool MmcMetaManager::TryKeepSsdRemove(const std::string &key, Result &ret, RemoveOutcome *outcome,
                                      MmcMemObjMetaPtr &examinedObj)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("KeepSsdRemove: key=" << key << " not found");
        ret = MMC_UNMATCHED_KEY;
        return true;
    }
    examinedObj = objMeta;
    MmcBlobFilterPtr ssdFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, MEDIA_SSD, NONE);
    if (ssdFilter == nullptr) {
        MMC_LOG_ERROR("KeepSsdRemove: create filter failed for key=" << key);
        ret = MMC_MALLOC_FAILED;
        return true;
    }
    // 先完成可能失败的资源准备，再提交 LRU 状态变更：否则分配失败时内存 blob 仍在，
    // 而 key 已被移出内存层 LRU，后续内存压力无法再选中它
    MmcBlobFilterPtr memFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, MEDIA_SSD, NONE, true);
    if (memFilter == nullptr) {
        MMC_LOG_ERROR("KeepSsdRemove: create mem filter failed for key=" << key);
        ret = MMC_MALLOC_FAILED;
        return true;
    }
    bool hasSsdBlob = false;
    bool hasMemBlob = false;
    {
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        hasSsdBlob = !objMeta->GetBlobs(ssdFilter).empty();
        hasMemBlob = !objMeta->GetBlobs(memFilter).empty();
    }
    if (!hasSsdBlob) {
        // 无 SSD 副本：退化为普通删除。删除必须绑定本次判定的对象版本（examinedObj），
        // 否则 Get 之后该 key 被删除并同名重建时，会按 key 删掉新对象及其 SSD 副本
        MMC_LOG_DEBUG("KeepSsdRemove: key=" << key << " has no SSD blob, fallback to full remove");
        return false;
    }
    // 保留 SSD 元数据：key 移出内存层 LRU（SSD 停泊态），仅异步释放非 SSD blob。
    // 用身份校验版本：Get 之后 key 可能已被删除并同名重建，停泊不能作用到新对象上
    const Result lruRet = metaContainer_->InsertLruIfMatch(key, objMeta, MEDIA_SSD);
    if (lruRet != MMC_OK) {
        // 并发 Erase 或同名重建：目标对象已不在容器中，直接返回，不再用过期 objMeta 释放 blob，
        // 也不改动新对象的 LRU 状态
        MMC_LOG_WARN("KeepSsdRemove: InsertLru failed for key=" << key << ", ret=" << lruRet);
        ret = lruRet;
        return true;
    }
    {
        // PushRemoveList 契约要求调用方持有对象锁：CheckActiveLease 需无锁竞争地遍历 blobs，
        // 入队失败时 DoRemoveBlobs 也会接管该锁同步执行
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        PushRemoveList(key, objMeta, memFilter, false);
    }
    if (!hasMemBlob && outcome != nullptr) {
        // 已无内存层数据可释放（典型为 SSD-only key）：本请求不产生实际变化
        *outcome = RemoveOutcome::kNoop;
    }
    MMC_LOG_DEBUG("KeepSsdRemove: key=" << key << " demoted to SSD-only");
    ret = MMC_OK;
    return true;
}

Result MmcMetaManager::EraseAndRemove(const std::string &key)
{
    MmcMemObjMetaPtr objMeta;
    auto ret = metaContainer_->Erase(key, objMeta);
    if (ret != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("Erase returned null objMeta for key: " << key);
        return ret;
    }
    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    PushRemoveList(key, objMeta, nullptr, true);
    return MMC_OK;
}

Result MmcMetaManager::EraseAndRemoveIfMatch(const std::string &key, const MmcMemObjMetaPtr &expected)
{
    if (expected == nullptr) {
        MMC_LOG_DEBUG("EraseAndRemoveIfMatch: null expected object for key: " << key);
        return MMC_UNMATCHED_KEY;
    }
    auto ret = metaContainer_->EraseIfMatch(key, expected);
    if (ret != MMC_OK) {
        // Get 之后 key 已被删除或同名重建：目标对象已不在容器中，不能按 key 删除新对象
        MMC_LOG_DEBUG("EraseIfMatch failed for key: " << key << ", ret=" << ret);
        return ret;
    }
    std::unique_lock<std::mutex> guard(expected->Mutex());
    PushRemoveList(key, expected, nullptr, true);
    return MMC_OK;
}

Result MmcMetaManager::Remove(const std::string &key, uint32_t flags, RemoveOutcome *outcome)
{
    if (outcome != nullptr) {
        *outcome = RemoveOutcome::kRemoved;
    }
    constexpr uint32_t knownRemoveFlags = MMC_REMOVE_FLAG_LAZY | MMC_REMOVE_FLAG_KEEP_SSD;
    if ((flags & ~knownRemoveFlags) != 0) {
        MMC_LOG_ERROR("Remove: unknown flags=" << flags << " for key=" << key);
        return MMC_INVALID_PARAM;
    }
    Result ret = MMC_ERROR;
    const bool lazyFlag = (flags & MMC_REMOVE_FLAG_LAZY) != 0;
    const bool keepSsdFlag = (flags & MMC_REMOVE_FLAG_KEEP_SSD) != 0;
    if (lazyFlag && TryLazyRemove(key, ret, keepSsdFlag)) {
        if (ret == MMC_OK && outcome != nullptr) {
            *outcome = RemoveOutcome::kMarkedLazy;
        }
        return ret;
    }
    if (keepSsdFlag) {
        MmcMemObjMetaPtr examinedObj;
        if (TryKeepSsdRemove(key, ret, outcome, examinedObj)) {
            return ret;
        }
        // 无 SSD 副本：退化为普通删除（不涉及 SSD 数据），且必须绑定判定时的对象版本
        return EraseAndRemoveIfMatch(key, examinedObj);
    }
    return EraseAndRemove(key);
}

Result MmcMetaManager::RemoveAll()
{
    auto removeFunc = [this](std::string_view key, const MmcMemObjMetaPtr &objMeta) -> void {
        if (objMeta == nullptr) {
            MMC_LOG_ERROR("objMeta is null in RemoveAll for key: " << key);
            return;
        }
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        this->PushRemoveList(std::string(key), objMeta, nullptr, true);
    };

    MMC_RETURN_ERROR(metaContainer_->EraseAll(removeFunc), "RemoveAll: Fail to erase all from container!");

    MMC_LOG_INFO("Removed all keys");
    return MMC_OK;
}

Result MmcMetaManager::Mount(const MmcLocation &loc, const MmcLocalMemlInitInfo &localMemInitInfo,
                             std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList, bool enableMaxValueMode,
                             const SessionRebuildHints &sessionIds)
{
    Result ret = globalAllocator_->Mount(loc, localMemInitInfo, enableMaxValueMode);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("allocator mount failed, loc rank: " << loc.rank_ << " mediaType_: " << loc.mediaType_);
        return ret;
    }

    if (blobList.empty()) {
        ret = globalAllocator_->Start(loc);
        if (ret == MMC_OK) {
            globalAllocator_->ClearUnavailable(loc.rank_);
        }
        return ret;
    }
    ret = globalAllocator_->BuildFromBlobs(loc, blobList);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("build from blobs failed, loc rank: " << loc.rank_ << " mediaType_: " << loc.mediaType_);
        return ret;
    }

    if (!blobList.empty()) {
        ret = RebuildMeta(blobList, sessionIds);
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("rebuild meta failed, loc rank: " << loc.rank_ << " mediaType_: " << loc.mediaType_);
            return ret;
        }
    }
    globalAllocator_->ClearUnavailable(loc.rank_);
    return MMC_OK;
}

bool MmcMetaManager::ShouldRestoreSessions(const StorageOptions &storageOptions) const
{
    // A storage rank reports its mode before Mount publishes it. A memory-only rank can reconnect first.
    return storageOptions.storageEnabled
               ? storageOptions.ssdMetadataSeparated
               : !ssdMetadataSeparationResolved_.load(std::memory_order_acquire) || IsSsdMetadataSeparated();
}

void MmcMetaManager::RollbackMountedLocations(const std::vector<MmcLocation> &locs, size_t mounted)
{
    MMC_LOG_WARN("Unable to mount locs partially, unmounting mounted locs...");
    for (auto i = mounted; i > 0; --i) {
        auto unmountRet = Unmount(locs[i - 1]);
        if (unmountRet != MMC_OK) {
            MMC_LOG_ERROR("Unmount failed ret:" << unmountRet << " loc rank:" << locs[i - 1].rank_
                                                << " mediaType_: " << locs[i - 1].mediaType_);
        }
    }
}

Result MmcMetaManager::Mount(const std::vector<MmcLocation> &locs,
                             const std::vector<MmcLocalMemlInitInfo> &localMemInitInfos,
                             std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList,
                             const StorageOptions &storageOptions, bool enableMaxValueMode,
                             const SessionRebuildHints &sessionIds)
{
    if (locs.size() != localMemInitInfos.size()) {
        MMC_LOG_ERROR("Mount: loc size:" << locs.size() << " != localMemInitInfo size:" << localMemInitInfos.size());
        return MMC_INVALID_PARAM;
    }
    if (storageOptions.storageEnabled && storageOptions.ssdMetadataSeparated) {
        // separated 模式只重建内存层元数据，SSD 文件及其生命周期由 UBSIO 管理。
        blobList.erase(std::remove_if(blobList.begin(), blobList.end(),
                                      [](const auto &entry) {
                                          return static_cast<MediaType>(entry.second.mediaType_) == MEDIA_SSD;
                                      }),
                       blobList.end());
    }
    const bool keepSessions = ShouldRestoreSessions(storageOptions);
    const SessionRebuildHints emptySessions;
    const auto &rebuildSessions = keepSessions ? sessionIds : emptySessions;
    Result ret = MMC_OK;
    uint32_t i = 0;
    for (; i < locs.size(); i++) {
        ret = Mount(locs[i], localMemInitInfos[i], blobList, enableMaxValueMode, rebuildSessions);
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("Mount failed ret:" << ret << " loc rank:" << locs[i].rank_
                                              << " mediaType_: " << locs[i].mediaType_);
            break;
        }
    }
    if (ret != MMC_OK) {
        RollbackMountedLocations(locs, i);
    } else if (storageOptions.storageEnabled && !locs.empty()) {
        ssdMetadataSeparated_.store(storageOptions.ssdMetadataSeparated, std::memory_order_release);
        ssdMetadataSeparationResolved_.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> guard(ssdMutex_);
        storageRanks_.insert_or_assign(locs.front().rank_, storageOptions.slot);
        MMC_LOG_TRACE("Storage enabled for rank=" << locs.front().rank_
                                                  << ", separated=" << storageOptions.ssdMetadataSeparated);
    }
    return ret;
}

MmcMemObjMetaPtr MmcMetaManager::NewMemObjMeta(const std::string &key, const std::string &sessionId)
{
    auto objMeta = MmcMakeRef<MmcMemObjMeta>();
    if (objMeta != nullptr) {
        objMeta->SetRankBlobIndex(&blobIndex_);
        objMeta->SetKey(key);
        if (!sessionId.empty() && IsSsdMetadataSeparated()) {
            objMeta->SetSessionId(sessionId);
        }
    }
    return objMeta;
}

bool MmcMetaManager::MergeRebuiltBlob(const std::string &key, const MmcMemBlobPtr &blobPtr)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK) {
        return false;
    }
    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    if (objMeta->AddBlob(blobPtr) != MMC_OK) {
        globalAllocator_->Free(blobPtr);
    }
    return true;
}

Result MmcMetaManager::RebuildBlob(const std::string &key, const MmcMemBlobDesc &desc,
                                   const SessionRebuildHints &sessionIds)
{
    BlobState state = (desc.state_ == NONE ? READABLE : desc.state_);
    MmcMemBlobPtr blobPtr =
        MmcMakeRef<MmcMemBlob>(desc.rank_, desc.gva_, desc.size_, static_cast<MediaType>(desc.mediaType_), state,
                               desc.allocSize_, defaultTtlMs_.load(std::memory_order_relaxed));
    if (blobPtr == nullptr) {
        MMC_LOG_ERROR("Failed to create blob while rebuilding meta, key: " << key);
        return MMC_MALLOC_FAILED;
    }
    if (MergeRebuiltBlob(key, blobPtr)) {
        return MMC_OK;
    }
    MmcMemObjMetaPtr newMeta = NewMemObjMeta(key);
    if (newMeta != nullptr) {
        const auto session = sessionIds.find(key);
        if (session != sessionIds.end()) {
            newMeta->SetSessionId(session->second);
        }
        auto ret = newMeta->AddBlob(blobPtr, false); // attachToIndex=false：发布后再补挂，见 AttachLinkedBlobs
        if (ret != MMC_OK) {
            globalAllocator_->Free(blobPtr);
            MMC_LOG_ERROR("Failed to add blob while rebuilding meta, key: " << key << ", ret: " << ret);
            return ret;
        }
        ret = metaContainer_->Insert(newMeta->Key(), newMeta);
        if (ret == MMC_OK) {
            ret = newMeta->AttachLinkedBlobs();
            if (ret != MMC_OK) {
                (void)metaContainer_->EraseIfMatch(newMeta->Key(), newMeta);
                globalAllocator_->Free(blobPtr);
                return ret;
            }
            return MMC_OK;
        }
        // 插入竞态失败：先统一出入口摘除 blob（释放反向索引与 blob->owner 双向强引用），
        // 使 newMeta 可正常析构，blobPtr 保持未挂接以便走下方合并路径
        {
            std::unique_lock<std::mutex> detachGuard(newMeta->Mutex());
            newMeta->DetachBlobs(nullptr);
        }
    }
    if (!MergeRebuiltBlob(key, blobPtr)) {
        globalAllocator_->Free(blobPtr);
    }
    return MMC_OK;
}

Result MmcMetaManager::RebuildMeta(std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList,
                                   const SessionRebuildHints &sessionIds)
{
    for (const auto &[key, desc] : blobList) {
        const auto ret = RebuildBlob(key, desc, sessionIds);
        if (ret != MMC_OK) {
            return ret;
        }
    }
    return MMC_OK;
}

Result MmcMetaManager::RemoveBlobs(uint32_t rank, MediaType mediaType)
{
    // 该 (rank, media) 已无任何已分配 blob 时直接返回：EraseIf 是全表扫描，
    // 0G/空 rank 断链不应为此付出秒级开销。SSD 不走 allocator，由 CleanSsdBlobs 自己短路。
    if (mediaType != MEDIA_SSD && !globalAllocator_->HasAllocatedBlobs(rank, mediaType)) {
        MMC_LOG_DEBUG("RemoveBlobs skip, rank=" << rank << " media=" << static_cast<int>(mediaType)
                                                << " has no allocated blob");
        return MMC_OK;
    }
    MmcBlobFilterPtr filter = MmcMakeRef<MmcBlobFilter>(rank, mediaType, NONE);
    if (filter == nullptr) {
        MMC_LOG_ERROR("Failed to create blob filter for rank=" << rank << ", media=" << static_cast<int>(mediaType));
        return MMC_MALLOC_FAILED;
    }

    std::atomic<uint64_t> freedBlobs{0};
    std::atomic<uint64_t> erasedKeys{0};

    // 沿 (rank, media) 反向索引链 drain，代价 O(该 rank 的 blob 数)，不再 EraseIf 全表扫描
    DrainRankBlobIndex(rank, mediaType, filter, true, freedBlobs, erasedKeys);

    // 不做全表兜底扫描：rank 已在 drain 入口标记不可用——新 Alloc 入口拒绝，在途 Alloc 发布前回滚。
    // 若仍有极少数已越过发布检查的 blob，对索引做有界重试（O(该 rank blob)），而不是 O(全表)。
    constexpr uint32_t kResidualRetryTimes = 100;
    constexpr auto kResidualRetryInterval = std::chrono::milliseconds(10);
    if (mediaType != MEDIA_SSD) {
        for (uint32_t i = 0; i < kResidualRetryTimes && globalAllocator_->HasAllocatedBlobs(rank, mediaType); ++i) {
            std::this_thread::sleep_for(kResidualRetryInterval);
            DrainRankBlobIndex(rank, mediaType, filter, true, freedBlobs, erasedKeys);
        }
        if (globalAllocator_->HasAllocatedBlobs(rank, mediaType)) {
            MMC_LOG_ERROR("RemoveBlobs: residual allocator space after drain, rank="
                          << rank << ", media=" << static_cast<int>(mediaType)
                          << ", in-flight alloc should have been rejected; no full scan performed");
        }
    }

    KvEventCleared(rank, mediaType);
    MMC_LOG_TRACE("Remove blobs for rank=" << rank << ", media=" << static_cast<int>(mediaType) << " done, freedBlobs="
                                           << freedBlobs.load() << ", erasedKeys=" << erasedKeys.load());
    return MMC_OK;
}

void MmcMetaManager::DrainOneBlobOwner(const MmcMemObjMetaPtr &owner, const MmcBlobFilterPtr &filter, bool returnSpace,
                                       std::atomic<uint64_t> &handledBlobs, std::vector<std::string> &emptyKeys)
{
    std::unique_lock<std::mutex> guard(owner->Mutex());
    // 认领已在 loc 锁内完成，DetachBlobs 内的 Unhook 为幂等 no-op；
    // 若其它路径已先摘走 blobs_，这里取到空集合，不会二次释放
    std::vector<MmcMemBlobPtr> detached = owner->DetachBlobs(filter);
    const bool metaEmpty = (owner->NumBlobs() == 0);
    const std::string key = owner->Key();
    guard.unlock();

    if (!detached.empty()) {
        handledBlobs += detached.size();
        if (returnSpace) {
            owner->FinalizeBlobs(key, globalAllocator_, detached, false);
        } else {
            // 死节点：不迁移状态机、不摘备份、不归还分配器（整段随 ForceUnmount 丢弃）
            detached.clear();
        }
    }
    if (metaEmpty && !key.empty()) {
        emptyKeys.push_back(key);
    }
}

void MmcMetaManager::FlushEmptyMetaKeys(std::vector<std::string> &emptyKeys, std::atomic<uint64_t> &erasedKeys)
{
    if (emptyKeys.empty()) {
        return;
    }
    // 谓词按 shard->obj 锁序取对象锁，与容器内 EraseIf 一致；写锁内二次判空，
    // 避免窗口期新挂载的 blob 被连坐删除
    const auto isEmpty = [](const MmcMemObjMetaPtr &current) -> bool {
        if (current == nullptr) {
            return true;
        }
        std::unique_lock<std::mutex> innerGuard(current->Mutex());
        return current->NumBlobs() == 0;
    };
    erasedKeys += metaContainer_->EraseIfEmptyBatch(emptyKeys, isEmpty);
    emptyKeys.clear();
}

void MmcMetaManager::DrainRankBlobIndex(uint32_t rank, MediaType mediaType, const MmcBlobFilterPtr &filter,
                                        bool returnSpace, std::atomic<uint64_t> &handledBlobs,
                                        std::atomic<uint64_t> &erasedKeys)
{
    // 批量认领 + 批量删空壳：原实现每 blob 一次 PeekHead/Unhook（loc 锁）+ 一次 EraseIfEmpty
    // （容器写锁），25k blob 即 25k 次容器写锁。改为按 chunk 一次 loc 锁摘链、按批一次容器写锁删空壳。
    constexpr size_t kDrainChunkSize = 1024;
    std::vector<MmcMemBlobPtr> blobs;
    std::vector<MmcMemObjMetaPtr> owners;
    std::vector<std::string> emptyKeys;
    blobs.reserve(kDrainChunkSize);
    owners.reserve(kDrainChunkSize);
    emptyKeys.reserve(kDrainChunkSize);

    while (true) {
        const size_t claimed = blobIndex_.DetachChunk(rank, mediaType, kDrainChunkSize, blobs, owners);
        if (claimed == 0) {
            break;
        }
        for (size_t i = 0; i < claimed; ++i) {
            if (owners[i] == nullptr) {
                // 防御：链上 blob 必持 owner 强引用，出现 null 说明链上约束被破坏，残余交兜底扫描定位
                MMC_LOG_ERROR("DrainRankBlobIndex: linked blob has null owner, rank=" << rank);
                continue;
            }
            DrainOneBlobOwner(owners[i], filter, returnSpace, handledBlobs, emptyKeys);
            if (emptyKeys.size() >= kDrainChunkSize) {
                FlushEmptyMetaKeys(emptyKeys, erasedKeys);
            }
        }
        FlushEmptyMetaKeys(emptyKeys, erasedKeys);
    }
    FlushEmptyMetaKeys(emptyKeys, erasedKeys);
}

void MmcMetaManager::RemoveBlobsScanFallback(const MmcBlobFilterPtr &filter, std::atomic<uint64_t> &freedBlobs,
                                             std::atomic<uint64_t> &erasedKeys)
{
    auto matchFunc = [this, &filter, &freedBlobs, &erasedKeys](std::string_view key,
                                                               const MmcMemObjMetaPtr &objMeta) -> bool {
        if (objMeta == nullptr) {
            MMC_LOG_ERROR("objMeta is null for key:" << key);
            return false;
        }
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        auto blobs = objMeta->DetachBlobs(filter);
        guard.unlock();
        objMeta->FinalizeBlobs(std::string(key), globalAllocator_, blobs, false);
        guard.lock();
        freedBlobs += blobs.size();
        const bool shouldErase = (objMeta->NumBlobs() == 0);
        if (shouldErase) {
            ++erasedKeys;
        }
        return shouldErase;
    };

    TP_TRACE_BEGIN(TP_MMC_META_REMOVE_BLOBS);
    metaContainer_->EraseIf(matchFunc);
    TP_TRACE_END(TP_MMC_META_REMOVE_BLOBS, MMC_OK);
}

Result MmcMetaManager::RemoveBlobsForDeadRank(uint32_t rank, MediaType mediaType)
{
    if (mediaType != MEDIA_SSD && !globalAllocator_->HasAllocatedBlobs(rank, mediaType)) {
        MMC_LOG_DEBUG("RemoveBlobsForDeadRank skip, rank=" << rank);
        return MMC_OK;
    }
    MmcBlobFilterPtr filter = MmcMakeRef<MmcBlobFilter>(rank, mediaType, NONE);
    if (filter == nullptr) {
        MMC_LOG_ERROR("Failed to create blob filter for rank=" << rank << ", media=" << static_cast<int>(mediaType));
        return MMC_MALLOC_FAILED;
    }

    std::atomic<uint64_t> droppedBlobs{0};
    std::atomic<uint64_t> erasedKeys{0};

    // 与正常断链清理同策略：先沿 (rank, media) 反向索引链 drain，代价 O(该 rank 的 blob 数)。
    // 死节点不迁移状态机、不摘备份、不归还分配器（整段随 ForceUnmount 丢弃），由 returnSpace=false 保证
    DrainRankBlobIndex(rank, mediaType, filter, false, droppedBlobs, erasedKeys);

    // 不做全表兜底扫描：死节点只走索引链 drain；若仍有残余（并发发布越过检查），
    // 对索引做有界重试。残余空间随 ForceUnmount 丢弃，不会泄漏到下次 Mount。
    constexpr uint32_t kDeadResidueRetryTimes = 100;
    constexpr auto kDeadResidueRetryInterval = std::chrono::milliseconds(10);
    for (uint32_t i = 0; i < kDeadResidueRetryTimes && blobIndex_.Count(rank, mediaType) != 0; ++i) {
        std::this_thread::sleep_for(kDeadResidueRetryInterval);
        DrainRankBlobIndex(rank, mediaType, filter, false, droppedBlobs, erasedKeys);
    }
    const uint64_t drainResidue = blobIndex_.Count(rank, mediaType);
    if (drainResidue != 0) {
        MMC_LOG_ERROR("RemoveBlobsForDeadRank: index residue after drain, rank="
                      << rank << ", media=" << static_cast<int>(mediaType) << ", residue=" << drainResidue
                      << "; space will be discarded by ForceUnmount, no full scan performed");
    }

    KvEventCleared(rank, mediaType);
    MMC_LOG_TRACE("Remove blobs for dead rank=" << rank << ", media=" << static_cast<int>(mediaType)
                                                << " done, droppedBlobs=" << droppedBlobs.load()
                                                << ", erasedKeys=" << erasedKeys.load());
    return MMC_OK;
}

Result MmcMetaManager::Unmount(const MmcLocation &loc, bool deadRank)
{
    // 先置为不可读写：此后到达的 Alloc 在入口即被拒绝，已分配未发布的在途 Alloc
    // 在发布前二次检查并回滚，保证 drain 收尾时不会再有新 blob 挂入索引。
    const bool markedByThis = globalAllocator_->MarkUnavailable(loc.rank_);
    Result ret = globalAllocator_->Stop(loc);
    if (ret != MMC_OK) {
        // Stop 失败（如目标介质未挂载）时恢复本次标记，避免同 rank 其它介质被误屏蔽
        if (markedByThis) {
            globalAllocator_->ClearUnavailable(loc.rank_);
        }
        return ret;
    }
    ret = deadRank ? RemoveBlobsForDeadRank(loc.rank_, loc.mediaType_) : RemoveBlobs(loc.rank_, loc.mediaType_);
    const Result removeBlobsRet = ret;
    if (removeBlobsRet != MMC_OK) {
        MMC_LOG_ERROR("Remove blobs failed for loc " << loc << ", ret=" << removeBlobsRet);
    }
    const uint64_t indexResidue = blobIndex_.Count(loc.rank_, loc.mediaType_);
    if (indexResidue != 0) {
        MMC_LOG_ERROR("Rank blob index residue after RemoveBlobs, loc " << loc << ", residue=" << indexResidue);
    }
    ret = deadRank ? globalAllocator_->ForceUnmount(loc) : globalAllocator_->Unmount(loc);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("global allocator unmount failed for loc " << loc << ", ret=" << ret);
        return ret;
    }
    if (removeBlobsRet != MMC_OK) {
        return removeBlobsRet;
    }
    std::lock_guard<std::mutex> guard(ssdMutex_);
    storageRanks_.erase(loc.rank_);
    return MMC_OK;
}

Result MmcMetaManager::GetRandomStorageRank(uint32_t preferredRank, uint32_t &storageRank) const noexcept
{
    if (!IsSsdMetadataSeparated()) {
        return MMC_INVALID_PARAM;
    }
    std::lock_guard<std::mutex> guard(ssdMutex_);
    if (storageRanks_.empty()) {
        return MMC_SSD_NOT_AVAILABLE;
    }
    const auto preferred = storageRanks_.find(preferredRank);
    if (preferred != storageRanks_.end()) {
        storageRank = preferred->first;
        return MMC_OK;
    }

    std::uniform_int_distribution<size_t> distribution(0, storageRanks_.size() - 1U);
    storageRank = std::next(storageRanks_.cbegin(), distribution(g_storageRankRng))->first;
    return MMC_OK;
}

static Result DecodeStorageStat(BatchStorageStatResponse &response, size_t count, std::vector<Result> &results,
                                std::vector<StorageObjectInfo> &infos)
{
    if (response.msgId != LM_BATCH_STORAGE_STAT_RESP || response.results_.size() != count ||
        response.sizes_.size() != count || response.sessionIds_.size() != count) {
        MMC_LOG_ERROR("Storage object response shape mismatch, count:" << count << ".");
        return MMC_ERROR;
    }
    results = std::move(response.results_);
    for (size_t index = 0; index < count; ++index) {
        if (results[index] == MMC_OK) {
            infos[index] = {response.sizes_[index], std::move(response.sessionIds_[index])};
        }
    }
    return MMC_OK;
}

Result MmcMetaManager::BatchStorageStatRpc(const BatchStorageStatRequest &request, std::vector<Result> &results,
                                           std::vector<StorageObjectInfo> &infos, uint32_t requestRank,
                                           uint32_t *storageRank)
{
    const auto &keys = request.keys_;
    results.assign(keys.size(), MMC_UNMATCHED_KEY);
    infos.assign(keys.size(), {});
    if (keys.empty()) {
        return MMC_OK;
    }
    if (metaNetServer_ == nullptr) {
        return MMC_NOT_INITIALIZED;
    }

    uint32_t statRank = UINT32_MAX;
    Result ret = GetRandomStorageRank(requestRank, statRank);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("No storage-enabled rank available for batch stat, request rank=" << requestRank << ", key count="
                                                                                       << keys.size());
        return ret;
    }
    if (storageRank != nullptr) {
        *storageRank = statRank;
    }

    BatchStorageStatResponse response;
    TP_TRACE_BEGIN(TP_MMC_META_BATCH_STORAGE_STAT);
    const auto result = metaNetServer_->SyncCall(statRank, request, response, BATCH_STORAGE_STAT_RPC_TIMEOUT_SECOND);
    TP_TRACE_END(TP_MMC_META_BATCH_STORAGE_STAT, result);
    if (result != MMC_OK) {
        return result;
    }
    return DecodeStorageStat(response, keys.size(), results, infos);
}

std::vector<AllocOptions> MmcMetaManager::PrepareStorageAllocations(const std::vector<StorageObjectInfo> &infos)
{
    std::vector<AllocOptions> options;
    options.reserve(infos.size());
    std::vector<AllocOptions> sessionOptions;
    std::vector<size_t> sessionIndexes;
    for (size_t index = 0; index < infos.size(); ++index) {
        options.emplace_back(infos[index].size, kSingleBlobCount, MEDIA_DRAM, std::vector<uint32_t>{}, 0);
        if (!infos[index].sessionId.empty()) {
            sessionIndexes.push_back(index);
            sessionOptions.push_back(options.back());
            sessionOptions.back().sessionId_ = infos[index].sessionId;
        }
    }
    if (sessionOptions.empty()) {
        return options;
    }
    if (prepareStorageAllocations_) {
        prepareStorageAllocations_(sessionOptions);
    } else {
        for (auto &option : sessionOptions) {
            option.preparationResult_ = MMC_NOT_INITIALIZED;
        }
    }
    for (size_t index = 0; index < sessionIndexes.size(); ++index) {
        options[sessionIndexes[index]] = std::move(sessionOptions[index]);
    }
    return options;
}

std::vector<MmcLocation> MmcMetaManager::GetSessionAllocationLocations(uint16_t media)
{
    auto locations = GetAllocationLocations(media);
    if (!IsSsdMetadataSeparated()) {
        return locations;
    }
    std::lock_guard<std::mutex> guard(ssdMutex_);
    if (storageRanks_.empty()) {
        return locations;
    }
    locations.erase(std::remove_if(locations.begin(), locations.end(),
                                   [this](const MmcLocation &location) {
                                       return storageRanks_.find(location.rank_) == storageRanks_.end();
                                   }),
                    locations.end());
    return locations;
}

Result MmcMetaManager::BatchLookupStorage(const std::vector<std::string> &keys, std::vector<Result> &results,
                                          std::vector<uint64_t> &sizes, uint32_t requestRank)
{
    std::vector<StorageObjectInfo> infos;
    const BatchStorageStatRequest request(keys, extConfig_.prefetchEnabled);
    const auto result = BatchStorageStatRpc(request, results, infos, requestRank);
    sizes.assign(keys.size(), 0);
    if (result != MMC_OK) {
        return result;
    }
    for (size_t index = 0; index < infos.size(); ++index) {
        sizes[index] = infos[index].size;
    }
    if (!extConfig_.prefetchEnabled) {
        return MMC_OK;
    }

    std::vector<std::string> prefetchKeys;
    std::vector<uint64_t> prefetchSizes;
    std::vector<StorageObjectInfo> prefetchInfos;
    for (size_t index = 0; index < keys.size(); ++index) {
        if (results[index] == MMC_OK) {
            prefetchKeys.push_back(keys[index]);
            prefetchSizes.push_back(infos[index].size);
            prefetchInfos.push_back(std::move(infos[index]));
        }
    }
    const auto prefetchResult = AsyncPrefetchKeys(prefetchKeys, prefetchSizes, prefetchInfos);
    if (prefetchResult != MMC_OK) {
        MMC_LOG_WARN("Storage lookup prefetch submission failed, ret:" << prefetchResult << ".");
    }
    return MMC_OK;
}

Result MmcMetaManager::CleanSsdBlobs(uint32_t rank, bool deadRank)
{
    // 仅对已注册 SSD 的 rank 清理其反向索引中的 blob。
    if (!IsSsdAvailable(rank)) {
        MMC_LOG_DEBUG("CleanSsdBlobs skip, rank=" << rank << " has no SSD registered");
        return MMC_OK;
    }
    return deadRank ? RemoveBlobsForDeadRank(rank, MEDIA_SSD) : RemoveBlobs(rank, MEDIA_SSD);
}

nlohmann::json MmcMetaManager::GetAllSegmentInfo() const
{
    return globalAllocator_->GetAllSegmentInfo();
}

std::pair<uint64_t, uint64_t> MmcMetaManager::AuditRankBlobIndex()
{
    std::atomic<uint64_t> containerBlobs{0};
    std::map<std::string, MmcMemObjMetaPtr> collected; // 计数在 matchFunc 内完成，恒返回 false 不收集
    metaContainer_->IterateIf(
        [&containerBlobs](std::string_view key, const MmcMemObjMetaPtr &objMeta) -> bool {
            if (objMeta == nullptr) {
                MMC_LOG_ERROR("AuditRankBlobIndex: null objMeta for key:" << key);
                return false;
            }
            // 与 BuildDefragBlobIndex 同约定：容器读锁内触碰 meta 字段须持对象锁（shard→obj 锁序）
            std::lock_guard<std::mutex> objGuard(objMeta->Mutex());
            containerBlobs.fetch_add(objMeta->NumBlobs(), std::memory_order_relaxed);
            return false;
        },
        collected);
    const uint64_t indexBlobs = blobIndex_.TotalCount();
    const uint64_t containerCount = containerBlobs.load(std::memory_order_relaxed);
    if (containerCount != indexBlobs) {
        MMC_LOG_WARN("AuditRankBlobIndex mismatch, containerBlobs="
                     << containerCount << ", indexBlobs=" << indexBlobs
                     << " (transient diffs may come from not-yet-inserted temp metas)");
    }
    return {containerCount, indexBlobs};
}

Result MmcMetaManager::PrefetchKeys(const std::vector<std::string> &keys, MediaType srcMedia, MediaType dstMedia,
                                    uint32_t flags)
{
    (void)flags;
    MMC_LOG_DEBUG("PrefetchKeys called, keys size: " << keys.size());
    if (keys.empty()) {
        MMC_LOG_INFO("PrefetchKeys: keys is empty, silently passing the function");
        return MMC_OK;
    }
    if (srcMedia != MEDIA_SSD || dstMedia != MEDIA_DRAM) {
        MMC_LOG_ERROR("PrefetchKeys: only SSD->DRAM is supported currently, srcMedia: " << srcMedia
                                                                                        << ", dstMedia: " << dstMedia);
        return MMC_INVALID_PARAM;
    }
    if (!IsAnySsdEnabled()) {
        MMC_LOG_DEBUG("PrefetchKeys: no SSD enabled, skipping prefetch");
        return MMC_OK;
    }
    std::vector<MmcMemMetaDesc> objMetas;
    Result ret = GetByRank(keys, GenerateOperateId(UINT32_MAX), objMetas, {}, false);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("Batch prefetch rewarm failed, key count=" << keys.size() << ", ret=" << ret);
        return ret;
    }
    return MMC_OK;
}

void MmcMetaManager::RunQueuedPrefetch(const std::vector<std::string> &keys, const std::vector<uint64_t> &sizes,
                                       const std::vector<StorageObjectInfo> &storageInfos)
{
    auto ownedKeys = std::make_shared<std::vector<std::string>>(keys);
    auto ownedMetas = std::make_shared<std::vector<MmcMemMetaDesc>>(keys.size());
    CheckAndEvict(MEDIA_DRAM, 0);
    auto context = std::make_shared<GetByRankContext>(*ownedKeys, GenerateOperateId(UINT32_MAX), *ownedMetas, sizes);
    context->storageInfos = storageInfos;
    ClassifyAndGroupMetaKeys(*context);
    Result ret = MMC_OK;
    if (IsSsdMetadataSeparated()) {
        ret = ClassifyStorageMisses(*context);
    }
    if (ret != MMC_OK) {
        MMC_LOG_WARN("Async prefetch classification failed, key count=" << keys.size() << ", ret=" << ret);
    }
    for (auto &[rank, group] : context->rankGroups) {
        RewarmGroupContext rewarmContext{context->opRankId, context->opSeq, context->keys, context->objs,
                                         context->objMetas};
        rewarmThreadPool_->Enqueue([this, rank, &group, context, rewarmContext, ownedKeys, ownedMetas]() mutable {
            RewarmRankGroup(rank, group, rewarmContext, false);
        });
    }
}

Result MmcMetaManager::AsyncPrefetchKeys(const std::vector<std::string> &keys, const std::vector<uint64_t> &sizes,
                                         const std::vector<StorageObjectInfo> &storageInfos)
{
    if (keys.empty()) {
        MMC_LOG_INFO("AsyncPrefetchKeys: keys is empty, silently passing the function");
        return MMC_OK;
    }
    if (!IsAnySsdEnabled()) {
        MMC_LOG_DEBUG("PrefetchKeysAsync: no SSD enabled, skipping prefetch");
        return MMC_OK;
    }
    if (!sizes.empty() && keys.size() != sizes.size()) {
        MMC_LOG_WARN("Storage prefetch input size mismatch, keys=" << keys.size() << ", sizes=" << sizes.size());
        return MMC_INVALID_PARAM;
    }
    if (!storageInfos.empty() && storageInfos.size() != keys.size()) {
        MMC_LOG_ERROR("Storage prefetch metadata count mismatch, count:" << storageInfos.size() << ".");
        return MMC_INVALID_PARAM;
    }
    auto future =
        threadPool_->Enqueue([this, keys, sizes, storageInfos]() { RunQueuedPrefetch(keys, sizes, storageInfos); });
    if (!future.valid()) {
        MMC_LOG_WARN("Failed to submit storage prefetch, key count=" << keys.size());
        return MMC_ERROR;
    }
    return MMC_OK;
}

Result MmcMetaManager::EvictKeys(std::vector<std::string> keys, MediaType srcMedia, MediaType dstMedia, uint32_t flags)
{
    (void)flags;
    MMC_LOG_DEBUG("EvictKeys called, keys size: " << keys.size());
    if (keys.empty()) {
        MMC_LOG_INFO("EvictKeys called with empty keys");
        return MMC_INVALID_PARAM;
    }
    if (srcMedia != MEDIA_DRAM || dstMedia != MEDIA_SSD) {
        MMC_LOG_ERROR("EvictKeys: only DRAM->SSD is supported currently, srcMedia: " << srcMedia
                                                                                     << ", dstMedia: " << dstMedia);
        return MMC_INVALID_PARAM;
    }
    // 容器 Key 为 string_view：把本函数持有的 string 转成 view（生命周期覆盖整次调用），
    // 回调按 string_view 适配后内部仍复用 EvictCallBackFunction。
    std::vector<std::string_view> keyViews;
    keyViews.reserve(keys.size());
    for (const auto &key : keys) {
        keyViews.emplace_back(key);
    }
    auto moveFunc = [this](std::string_view key, const MmcMemObjMetaPtr &objMeta, MediaType mediaType) -> EvictResult {
        return this->EvictCallBackFunction(std::string(key), objMeta, mediaType);
    };
    // 在容器锁内应用驱逐结果，最后一个 blob 被驱逐时同时移除 key。
    metaContainer_->EvictDefragTargets(keyViews, moveFunc, srcMedia);
    return MMC_OK;
}

static bool IsLayerWiseReadable(const MmcMemBlobDesc &blob)
{
    return blob.mediaType_ != MEDIA_NONE && blob.mediaType_ != MEDIA_SSD && blob.state_ == READABLE;
}

Result MmcMetaManager::Query(const std::string &key, uint64_t operateId, uint32_t flags, MemObjQueryInfo &queryInfo)
{
    (void)operateId;
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        // Separated mode keeps SSD-only keys out of the container; the caller (MetaMgrProxy) owns the
        // single storage lookup so that a batch query still costs one RPC instead of one per key.
        MMC_LOG_DEBUG("Cannot find MmcMemObjMeta with key : " << key);
        return MMC_UNMATCHED_KEY;
    }

    TP_TRACE_BEGIN(TP_MMC_META_QUERY_PROMOTE_LRU);
    auto ret = metaContainer_->Promote(key);
    TP_TRACE_END(TP_MMC_META_QUERY_PROMOTE_LRU, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("Query key: " << key << " Promote failed. ErrCode: " << ret);
        return ret;
    }

    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    std::vector<MmcMemBlobDesc> blobs;
    objMeta->GetBlobsDesc(blobs);
    queryInfo.blobs_.clear();
    queryInfo.blobs_.reserve(std::min(blobs.size(), static_cast<size_t>(MAX_BLOB_COPIES)));
    for (const auto &blob : blobs) {
        if (queryInfo.blobs_.size() >= MAX_BLOB_COPIES) {
            MMC_LOG_WARN("Query blob count reached MAX_BLOB_COPIES cap: " << MAX_BLOB_COPIES << ", truncating");
            break;
        }
        if ((flags & GET_KEY_INFO_FOR_LAYER_WISE) != 0 && !IsLayerWiseReadable(blob)) {
            MMC_LOG_DEBUG("Skip blob, key : " << key << ", blob type : " << blob.mediaType_
                                              << ", state : " << blob.state_);
            continue;
        }
        queryInfo.blobs_.push_back(blob);
    }
    queryInfo.numBlobs_ = static_cast<uint8_t>(queryInfo.blobs_.size());
    queryInfo.size_ = queryInfo.blobs_.size() == 0 ? 0 : objMeta->Size();
    queryInfo.prot_ = objMeta->Prot();
    queryInfo.valid_ = !queryInfo.blobs_.empty();
    return MMC_OK;
}

Result MmcMetaManager::AddLease(const std::string &key, uint64_t operateId, uint64_t leaseTtlMs,
                                MemObjQueryInfo &queryInfo)
{
    const uint64_t actualLeaseTtlMs = leaseTtlMs == 0 ? defaultTtlMs_.load(std::memory_order_relaxed) : leaseTtlMs;
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("Cannot find MmcMemObjMeta with key : " << key);
        return MMC_UNMATCHED_KEY;
    }

    TP_TRACE_BEGIN(TP_MMC_META_ADD_LEASE_PROMOTE_LRU);
    auto ret = metaContainer_->Promote(key);
    TP_TRACE_END(TP_MMC_META_ADD_LEASE_PROMOTE_LRU, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("AddLease key: " << key << " Promote failed. ErrCode: " << ret);
        return ret;
    }

    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    std::vector<MmcMemBlobPtr> blobs = objMeta->GetBlobs();
    MmcMemBlobPtr selectedBlob = nullptr;
    ret = SelectReadableGvaBlob(blobs, selectedBlob);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("AddLease requires one readable GVA blob, optionally with one SSD blob, key:"
                      << key << ", blobNum:" << blobs.size());
        return ret;
    }

    uint32_t opRankId = GetRankIdByOperateId(operateId);
    uint32_t opSeq = GetSequenceByOperateId(operateId);
    ret = selectedBlob->ExtendLease(opRankId, opSeq, actualLeaseTtlMs);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("AddLease failed for key:" << key << ", ret:" << ret << ", leaseTtlMs:" << actualLeaseTtlMs);
        return ret;
    }

    FillSingleBlobQueryInfo(objMeta, selectedBlob, queryInfo);
    return MMC_OK;
}

Result MmcMetaManager::RemoveLease(const std::string &key, uint64_t operateId)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta == nullptr) {
        MMC_LOG_DEBUG("Cannot find MmcMemObjMeta with key : " << key);
        return MMC_UNMATCHED_KEY;
    }

    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    std::vector<MmcMemBlobPtr> blobs = objMeta->GetBlobs();
    MmcMemBlobPtr selectedBlob = nullptr;
    Result ret = SelectReadableGvaBlob(blobs, selectedBlob);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("RemoveLease requires one readable GVA blob, optionally with one SSD blob, key:"
                      << key << ", blobNum:" << blobs.size());
        return ret;
    }

    uint32_t opRankId = GetRankIdByOperateId(operateId);
    uint32_t opSeq = GetSequenceByOperateId(operateId);
    ret = selectedBlob->UpdateState(key, opRankId, opSeq, MMC_READ_FINISH);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("RemoveLease failed for key:" << key << ", ret:" << ret);
        return ret;
    }
    return MMC_OK;
}

Result MmcMetaManager::GetAllKeys(std::vector<std::string> &keys)
{
    MMC_VALIDATE_RETURN(metaContainer_ != nullptr, "meta container not initialized! ", MMC_NOT_INITIALIZED);

    metaContainer_->GetAllKeys(keys);
    return MMC_OK;
}

Result MmcMetaManager::GetKeyCount(size_t &count)
{
    MMC_VALIDATE_RETURN(metaContainer_ != nullptr, "meta container not initialized! ", MMC_NOT_INITIALIZED);

    count = metaContainer_->GetKeyCount();
    return MMC_OK;
}

Result MmcMetaManager::AllocCopyDestination(const std::string &key, const MmcMemBlobDesc &srcBlob,
                                            const MmcLocation &dstLoc, MmcMemBlobPtr &blob)
{
    std::vector<MmcMemBlobPtr> blobs;
    AllocOptions allocOpt{};
    allocOpt.blobSize_ = srcBlob.size_;
    allocOpt.numBlobs_ = 1;
    allocOpt.mediaType_ = dstLoc.mediaType_;
    allocOpt.preferredRank_.clear();
    allocOpt.preferredRank_.push_back(dstLoc.rank_);
    allocOpt.flags_ = dstLoc.rank_ == UINT32_MAX ? 0 : ALLOC_FORCE_BY_RANK;

    TP_TRACE_BEGIN(TP_MMC_META_MOVEBLOB_ALLOC);
    Result ret = globalAllocator_->Alloc(allocOpt, blobs);
    TP_TRACE_END(TP_MMC_META_MOVEBLOB_ALLOC, ret);
    if (ret != MMC_OK || blobs.empty()) {
        MMC_LOG_WARN("alloc failed, ret=" << ret << ", key=" << key << ", dst=" << dstLoc);
        // 保留原始错误码：drain 依赖 MMC_NOT_ENOUGH_MEMORY(-3016) 判断"换个目标重试"
        return ret != MMC_OK ? ret : static_cast<Result>(MMC_MALLOC_FAILED);
    }
    blob = blobs.front();
    return MMC_OK;
}

Result MmcMetaManager::CopyBlob(const std::string &key, const MmcMemObjMetaPtr &objMeta, const MmcMemBlobDesc &srcBlob,
                                const MmcLocation &dstLoc)
{
    if (objMeta == nullptr) {
        MMC_LOG_ERROR("objMeta is null");
        return MMC_INVALID_PARAM;
    }
    MmcMemBlobPtr blob;
    auto ret = AllocCopyDestination(key, srcBlob, dstLoc, blob);
    if (ret != MMC_OK) {
        return ret;
    }
    MmcMemBlobDesc blobDesc = blob->GetDesc();

    if (metaNetServer_.Get() == nullptr) {
        MMC_LOG_ERROR("metaNetServer_ is null, key=" << key);
        globalAllocator_->Free(blob);
        return MMC_ERROR;
    }

    BlobCopyRequest request{key, srcBlob, blobDesc};
    Response response;
    TP_TRACE_BEGIN(TP_MMC_META_MOVEBLOB_RPC);
    ret = metaNetServer_->SyncCall(request.dstBlob_.rank_, request, response, TIMEOUT_SECOND);
    TP_TRACE_END(TP_MMC_META_MOVEBLOB_RPC, ret);

    if (ret != MMC_OK || response.ret_ != MMC_OK) {
        MMC_LOG_ERROR("RPC failed, key=" << key << ", srcRank=" << request.srcBlob_.rank_ << ", dstRank="
                                         << request.dstBlob_.rank_ << ", ret=" << ret << ", resp=" << response.ret_);
        globalAllocator_->Free(blob);
        return MMC_ERROR;
    }

    ret = blob->UpdateState(key, dstLoc.rank_, 0, MMC_WRITE_OK);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("UpdateState WRITE_OK failed, key=" << key << ", ret=" << ret);
        globalAllocator_->Free(blob);
        return MMC_ERROR;
    }

    ret = objMeta->AddBlob(blob);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("AddBlob failed, key=" << key << ", ret=" << ret);
        globalAllocator_->Free(blob);
        return MMC_ERROR;
    }

    if (!objMeta->SessionId().empty()) {
        const auto backupResult = blob->Backup(key);
        if (backupResult != MMC_OK) {
            MMC_LOG_WARN("Backup Session memory copy failed, ret:" << backupResult << ".");
        }
    }
    // 事件由调用方在释放 objMeta 锁之后发布（publisher 队列满时 Enqueue 会阻塞）
    MMC_LOG_DEBUG("copy ok, key=" << key << ", dstRank=" << blobDesc.rank_ << ", size=" << blobDesc.size_);
    return MMC_OK;
}

namespace {

Result GetMoveBlobSrcDesc(const std::string &key, const MmcMemObjMetaPtr &objMeta, const MmcLocation &src,
                          MmcMemBlobDesc &outDesc)
{
    MmcBlobFilterPtr filter = MmcMakeRef<MmcBlobFilter>(src.rank_, src.mediaType_, READABLE);
    if (filter == nullptr) {
        MMC_LOG_ERROR("Fail to malloc filter");
        return MMC_MALLOC_FAILED;
    }
    std::vector<MmcMemBlobDesc> blobsDesc;
    objMeta->GetBlobsDesc(blobsDesc, filter);
    if (blobsDesc.empty()) {
        MMC_LOG_WARN("blob for " << src << " is empty with key : " << key << "," << objMeta);
        return MMC_UNMATCHED_KEY;
    }
    outDesc = blobsDesc[0];
    return MMC_OK;
}

} // namespace

Result MmcMetaManager::MoveBlob(const std::string &key, const MmcLocation &src, const MmcLocation &dst, bool updateLru)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK) {
        MMC_LOG_WARN("Cannot find MmcMemObjMeta with key : " << key);
        return MMC_UNMATCHED_KEY;
    }

    TP_TRACE_BEGIN(TP_MMC_META_MOVEBLOB);
    {
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        MmcMemBlobDesc srcDesc;
        Result ret = GetMoveBlobSrcDesc(key, objMeta, src, srcDesc);
        if (ret != MMC_OK) {
            TP_TRACE_END(TP_MMC_META_MOVEBLOB, ret);
            return ret;
        }

        TP_TRACE_BEGIN(TP_MMC_META_MOVEBLOB_COPY);
        ret = CopyBlob(key, objMeta, srcDesc, dst);
        TP_TRACE_END(TP_MMC_META_MOVEBLOB_COPY, ret);

        if (ret != MMC_OK) {
            MMC_LOG_WARN("key: " << key << " copy blob failed, ret " << ret);

            TP_TRACE_END(TP_MMC_META_MOVEBLOB, ret);
            return ret;
        }

        MmcBlobFilterPtr filter = MmcMakeRef<MmcBlobFilter>(src.rank_, src.mediaType_, NONE);
        if (filter == nullptr) {
            MMC_LOG_ERROR("Fail to malloc filter");
            TP_TRACE_END(TP_MMC_META_MOVEBLOB, MMC_MALLOC_FAILED);
            return MMC_MALLOC_FAILED;
        }

        auto blobs = objMeta->DetachBlobs(filter);
        guard.unlock();
        objMeta->FinalizeBlobs(key, globalAllocator_, blobs);
        guard.lock();
        MMC_LOG_TRACE("move " << key << " from " << src << " to " << dst << " " << srcDesc << ", " << objMeta);
        guard.unlock();
        for (const auto &blob : blobs) {
            if (blob != nullptr) {
                KvEventRemoved(key, blob->Rank(), blob->Type());
            }
        }
        KvEventStored(key, dst.rank_, dst.mediaType_);
    }
    if (updateLru) {
        metaContainer_->InsertLru(key, dst.mediaType_);
    }
    TP_TRACE_END(TP_MMC_META_MOVEBLOB, MMC_OK);
    return MMC_OK;
}

namespace {
struct DrainEvictionGuard {
    std::atomic<bool> &flag;
    ~DrainEvictionGuard()
    {
        flag.store(false);
    }
};

/* drain 只迁移内存层：HBM / DRAM；SSD 按设计第一阶段不迁移 */
inline bool IsDrainMigratableMedia(MediaType mediaType)
{
    return mediaType == MEDIA_HBM || mediaType == MEDIA_DRAM;
}
} // namespace

std::vector<uint32_t> MmcMetaManager::GetDrainingRanks() const
{
    if (globalAllocator_ == nullptr) {
        return {};
    }
    const auto draining = globalAllocator_->GetDrainingRanks();
    std::vector<uint32_t> ranks(draining.begin(), draining.end());
    std::sort(ranks.begin(), ranks.end());
    return ranks;
}

static bool GetDrainReleaseSize(const std::vector<MmcMemBlobPtr> &blobs, const MmcBlobFilterPtr &filter,
                                uint64_t &releasedBytes)
{
    for (const auto &blob : blobs) {
        if (!blob->MatchFilter(filter)) {
            continue;
        }
        if (blob->UseCount() > 0 && blob->LeaseTimeoutTtlMs() > 0) {
            return false;
        }
        releasedBytes += MmcBlobAllocator::AllocSizeAlignUp(std::max(blob->Size(), blob->AllocSize()));
    }
    return true;
}

static bool IsReadableOnDrainRank(const MmcMemBlobPtr &blob, MediaType media, const std::unordered_set<uint32_t> &ranks)
{
    return blob->Type() == media && blob->State() == READABLE && ranks.count(blob->Rank()) != 0;
}

std::pair<uint64_t, bool> MmcMetaManager::ReleaseKeyForDrain(const std::string &key, MediaType media,
                                                             const std::unordered_set<uint32_t> &ranks)
{
    MmcMemObjMetaPtr obj;
    if (metaContainer_->Get(key, obj) != MMC_OK || obj == nullptr) {
        return {};
    }

    std::unique_lock<std::mutex> guard(obj->Mutex());
    const auto blobs = obj->GetBlobs();
    const auto first = std::find_if(blobs.begin(), blobs.end(), [&](const MmcMemBlobPtr &blob) {
        return IsReadableOnDrainRank(blob, media, ranks);
    });
    if (first == blobs.end()) {
        return {};
    }
    // 每个冷 key 只释放一个 rank 上的可读副本，其他 rank 上的副本保留。
    const auto rank = (*first)->Rank();
    auto filter = MmcMakeRef<MmcBlobFilter>(rank, media, READABLE);
    if (filter == nullptr) {
        MMC_LOG_ERROR("Drain failed to create eviction filter, key=" << key);
        return {};
    }
    uint64_t releasedBytes = 0;
    if (!GetDrainReleaseSize(blobs, filter, releasedBytes)) {
        return {};
    }
    MmcMetaMetricManager::GetInstance().IncrementEvictCounter(rank);
    DoRemoveBlobs(key, obj, filter, false);

    const auto remaining = obj->GetBlobs();
    guard.unlock();
    // 回到容器前先释放 key 锁，遵循容器锁在前的锁序。
    if (remaining.empty()) {
        const auto ret = metaContainer_->EraseIfEmpty(key, [&](const MmcMemObjMetaPtr &current) {
            std::lock_guard<std::mutex> lock(current->Mutex());
            return current == obj && current->NumBlobs() == 0;
        });
        return {releasedBytes, ret == MMC_OK};
    }
    if (std::none_of(remaining.begin(), remaining.end(),
                     [media](const MmcMemBlobPtr &blob) { return blob->Type() == media; })) {
        metaContainer_->RemoveFromLru(key, media);
    }
    return {releasedBytes, false};
}

void MmcMetaManager::ReleaseDrainCandidate(const std::string &key, MediaType media,
                                           const std::unordered_set<uint32_t> &ranks,
                                           std::unordered_set<std::string> &releasedKeys, DrainEvictionResult &released)
{
    if (releasedKeys.count(key) != 0) {
        return;
    }
    const auto [bytes, removed] = ReleaseKeyForDrain(key, media, ranks);
    if (bytes == 0) {
        return;
    }
    releasedKeys.insert(key);
    released.RecordRelease(key, bytes, removed);
}

DrainEvictionResult MmcMetaManager::ForceEvictForDrain(MediaType media, const std::vector<uint32_t> &dstRanks,
                                                       uint64_t targetBytes, const MmcDrainStats &stats)
{
    auto ranks = globalAllocator_->GetDrainingRanks();
    // 冷的源副本可以直接淘汰。所有目标都已冻结时，继续释放副本也无法迁移。
    const auto frozen = [&ranks](uint32_t rank) { return ranks.count(rank) != 0; };
    if (targetBytes == 0 || std::all_of(dstRanks.begin(), dstRanks.end(), frozen)) {
        return {};
    }
    ranks.insert(dstRanks.begin(), dstRanks.end());

    const size_t totalKeys = metaContainer_->GetKeyCount(media);
    const size_t initialWindow = std::max<size_t>(1, static_cast<size_t>(totalKeys * kDrainInitialWindowRatio));
    size_t window = std::min(totalKeys, initialWindow);
    std::unordered_set<std::string> releasedKeys;
    DrainEvictionResult released;
    while (window > 0 && !stats.cancelRequested.load()) {
        const auto coldKeys = metaContainer_->GetEvictCandidateKeys(media, window);
        for (const auto &key : coldKeys) {
            if (stats.cancelRequested.load()) {
                return released;
            }
            // 扩大窗口后可能再次看到多副本 key，同一轮只释放它在一个 rank 上的副本。
            ReleaseDrainCandidate(key, media, ranks, releasedKeys, released);
            if (released.bytes >= targetBytes) {
                return released;
            }
        }
        if (released.keys == 0) {
            MMC_LOG_INFO("drain: no releasable candidate, drainId=" << stats.id << ", media=" << media << ", totalKeys="
                                                                    << totalKeys << ", window=" << window
                                                                    << ", candidates=" << coldKeys.size());
        }
        if (window == totalKeys) {
            break;
        }
        window += std::min(window, totalKeys - window);
    }
    return released;
}

Result MmcMetaManager::PrepareDrainSourceRanks(const std::vector<uint32_t> &srcRanks,
                                               const std::vector<uint32_t> &dstRanks,
                                               std::unordered_set<uint32_t> &effectiveSrcSet)
{
    if (srcRanks.empty()) {
        MMC_LOG_ERROR("drain: empty source ranks");
        return MMC_INVALID_PARAM;
    }
    if (globalAllocator_.Get() == nullptr || metaContainer_ == nullptr) {
        MMC_LOG_ERROR("drain: allocator or container is null");
        return MMC_ERROR;
    }

    const std::unordered_set<uint32_t> srcSet(srcRanks.begin(), srcRanks.end());
    for (const auto rank : dstRanks) {
        if (srcSet.find(rank) != srcSet.end()) {
            MMC_LOG_WARN("drain: dst rank " << rank << " is also a source rank");
            return MMC_INVALID_PARAM;
        }
    }

    /* 并发 drain 的入口收敛：drainingRanks_ 归 allocator 所有，用它提供的原子"领取"语义
     * 完成 check-then-act —— 同一个 rank 只会被一个 Drain 领到，已在 draining 集合里的直接跳过，
     * 避免两个请求同时看到"无人 draining"后重复迁移同一批副本。
     * 注意：dst 命中 draining 不在这里拒绝——迁移时 Alloc 会因该 rank draining 而失败，
     * worker 换目标重试即可，逻辑自洽。 */
    const auto effectiveSrc = globalAllocator_->TryStartDraining(srcRanks);
    effectiveSrcSet = std::unordered_set<uint32_t>(effectiveSrc.begin(), effectiveSrc.end());
    if (effectiveSrc.empty()) {
        MMC_LOG_INFO("drain: all source ranks are already draining by another drain, nothing to do");
        return MMC_OK;
    }

    /* 冻结向源 rank 的异步元数据备份：LS 本地 blobMap_ 保存用于重连重建的元数据。
     *    清空待发送队列并等待在途任务，后续不再向该 rank 发送备份 ADD/REMOVE。
     *    同时避免迁移后发送 META_BACKUP_REMOVE 导致 LS 报 "backup remove key not found"。 */
    const auto backupMgr = MMCMetaBackUpMgrFactory::GetInstance();
    if (backupMgr != nullptr) {
        for (const auto rank : effectiveSrc) {
            if (!backupMgr->DrainRank(rank)) {
                MMC_LOG_WARN("Drain: wait backup drain timeout, rank=" << rank);
            }
        }
    }

    /* 水位对账：draining rank 已从"可分配池"里剔除，占用率可能瞬间越线。
     *    主动踢一次异步淘汰（CheckAndEvict 内部先判水位，未越线直接返回；
     *    越线只 Enqueue 一个淘汰任务，与 evict_check 周期任务共用单飞行），
     *    避免迁移期间第一批目标分配就撞 -3016、只能干等 5s 后台 tick 或业务流量顺带触发。 */
    CheckAndEvict(MEDIA_NONE, 0);
    return MMC_OK;
}

static bool IsDrainSourceBlob(const MmcMemBlobPtr &blob, const std::unordered_set<uint32_t> &srcRanks)
{
    return blob != nullptr && srcRanks.count(blob->Rank()) != 0 &&
           IsDrainMigratableMedia(static_cast<MediaType>(blob->Type()));
}

static std::vector<MmcMemBlobPtr> SnapshotDrainBlobs(const MmcMemObjMetaPtr &obj)
{
    if (obj == nullptr) {
        return {};
    }
    std::lock_guard<std::mutex> guard(obj->Mutex());
    return obj->GetBlobs();
}

std::vector<DrainBlobTask> MmcMetaManager::CollectDrainTasks(const std::unordered_set<uint32_t> &srcRanks,
                                                             MmcDrainStats &stats)
{
    std::map<std::string, MmcMemObjMetaPtr> matched;
    metaContainer_->IterateIf(
        [&srcRanks](std::string_view, const MmcMemObjMetaPtr &obj) {
            const auto blobs = SnapshotDrainBlobs(obj);
            return std::any_of(blobs.begin(), blobs.end(),
                               [&srcRanks](const MmcMemBlobPtr &blob) { return IsDrainSourceBlob(blob, srcRanks); });
        },
        matched);

    std::vector<DrainBlobTask> blobTasks;
    uint32_t keyIdx = 0;
    for (const auto &entry : matched) {
        const uint32_t curKeyIdx = keyIdx++;
        for (const auto &blob : SnapshotDrainBlobs(entry.second)) {
            if (!IsDrainSourceBlob(blob, srcRanks)) {
                // SSD 副本不在本特性的迁移范围内，也不属于"计划迁移的 key"统计口径：直接忽略
                continue;
            }
            blobTasks.push_back(DrainBlobTask{
                entry.first, MmcLocation(blob->Rank(), static_cast<MediaType>(blob->Type())), blob->Size(), curKeyIdx});
        }
    }
    stats.totalKeys = static_cast<uint64_t>(matched.size());
    stats.totalBlobs = static_cast<uint64_t>(blobTasks.size());
    return blobTasks;
}

DrainTargetsByMedia MmcMetaManager::PrepareDrainTargetRanks(const std::unordered_set<uint32_t> &srcRanks,
                                                            const std::vector<uint32_t> &dstRanks)
{
    DrainTargetsByMedia dstByMedia;
    const std::unordered_set<uint32_t> dstSet(dstRanks.begin(), dstRanks.end());
    const auto drainingRanks = globalAllocator_->GetDrainingRanks();
    for (const auto media : {MEDIA_HBM, MEDIA_DRAM}) {
        std::vector<uint32_t> candidates;
        const auto locations = globalAllocator_->GetMediaLocations(media);
        for (const auto &loc : locations) {
            if (srcRanks.find(loc.rank_) != srcRanks.end()) {
                // 本次要排空的源 rank 不能作为目标，避免数据搬回源节点。
                continue;
            }
            if (drainingRanks.find(loc.rank_) != drainingRanks.end()) {
                // 已处于 draining 状态的 rank 不再接收新分配，不能承接迁移数据。
                continue;
            }
            if (!dstSet.empty() && dstSet.find(loc.rank_) == dstSet.end()) {
                // 显式指定目标时，只允许迁移到指定集合内的 rank。
                continue;
            }
            candidates.push_back(loc.rank_);
        }
        dstByMedia[static_cast<uint16_t>(media)] = std::move(candidates);
    }
    return dstByMedia;
}

static DrainKeyOutcome GetDrainMoveOutcome(const DrainBlobTask &blobTask, Result ret, uint32_t dstRank,
                                           uint32_t attempts)
{
    if (ret == MMC_OK) {
        return DRAIN_KEY_SUCCESS;
    }
    if (ret == MMC_UNMATCHED_KEY) {
        return DRAIN_KEY_SKIPPED;
    }
    if (ret == MMC_NOT_ENOUGH_MEMORY) {
        MMC_LOG_WARN("drain: destination allocation retries exhausted, key="
                     << blobTask.key << ", src=" << blobTask.src.rank_ << ", lastDst=" << dstRank
                     << ", attempts=" << attempts);
        return DRAIN_KEY_OOM;
    }
    MMC_LOG_WARN("drain: move failed, key=" << blobTask.key << ", src=" << blobTask.src.rank_ << ", dst=" << dstRank
                                            << ", ret=" << ret << ", attempts=" << attempts);
    return DRAIN_KEY_FAILED;
}

DrainKeyOutcome MmcMetaManager::DoDrainBlobTask(const DrainBlobTask &blobTask, std::vector<uint32_t> &candidates)
{
    Result ret = MMC_TARGET_DRAINING;
    uint32_t dstRank = UINT32_MAX;
    uint32_t attempts = 0;
    while (!candidates.empty() && attempts < kDrainDstMaxAttempts) {
        const size_t dstIndex = std::uniform_int_distribution<size_t>(0, candidates.size() - 1)(g_drainDstRng);
        dstRank = candidates[dstIndex];
        ret = MMC_TARGET_DRAINING;
        if (!globalAllocator_->IsDraining(dstRank)) {
            ret = MoveBlob(blobTask.key, blobTask.src, MmcLocation(dstRank, blobTask.src.mediaType_),
                           /*updateLru=*/false);
        }
        // 预检后到分配前目标也可能被冻结，此时定向分配返回空间不足。
        if (ret == MMC_TARGET_DRAINING || (ret == MMC_NOT_ENOUGH_MEMORY && globalAllocator_->IsDraining(dstRank))) {
            candidates[dstIndex] = candidates.back();
            candidates.pop_back();
            ret = MMC_TARGET_DRAINING;
            continue;
        }
        ++attempts;
        if (ret != MMC_NOT_ENOUGH_MEMORY) {
            break;
        }
        MMC_LOG_WARN("drain: dst rank " << dstRank << " has no space, attempt " << attempts << "/"
                                        << kDrainDstMaxAttempts << ", key=" << blobTask.key);
    }
    return GetDrainMoveOutcome(blobTask, ret, dstRank, attempts);
}

void MmcMetaManager::DrainWorker(const std::vector<DrainBlobTask *> &pending, std::atomic<uint64_t> &cursor,
                                 DrainTargetsByMedia workerDstByMedia, MmcDrainStats &stats)
{
    // 每个 worker 独立剔除已冻结的目标，后续 key 直接从剩余 rank 中选择。
    for (;;) {
        // cancel 只在 blob 边界生效：不打断进行中的 MoveBlob，避免留下半迁移状态
        if (stats.cancelRequested.load(std::memory_order_relaxed)) {
            return;
        }
        const uint64_t index = cursor.fetch_add(1);
        if (index >= pending.size()) {
            return;
        }
        auto &blobTask = *pending[index];
        const auto mediaKey = static_cast<uint16_t>(blobTask.src.mediaType_);
        auto iter = workerDstByMedia.find(mediaKey);
        if (iter == workerDstByMedia.end() || iter->second.empty()) {
            blobTask.outcome = DRAIN_KEY_FAILED;
            MMC_LOG_WARN("drain: no destination for media " << mediaKey << ", key=" << blobTask.key);
            continue;
        }
        blobTask.outcome = DoDrainBlobTask(blobTask, iter->second);
        if (blobTask.outcome == DRAIN_KEY_SUCCESS) {
            stats.movedBlobs++;
            stats.movedBytes += blobTask.size;
        }
    }
}

Result MmcMetaManager::RunDrainRoundInParallel(const std::vector<DrainBlobTask *> &pending,
                                               const DrainTargetsByMedia &dstByMedia, uint32_t concurrency,
                                               MmcDrainStats &stats)
{
    std::atomic<uint64_t> cursor{0};
    const size_t workers = std::min({static_cast<size_t>(std::max(1U, concurrency)), pending.size(), DRAIN_POOL_BASE});
    std::vector<std::future<void>> futures;
    for (size_t i = 0; i < workers; ++i) {
        auto future = drainThreadPool_->Enqueue([&]() { DrainWorker(pending, cursor, dstByMedia, stats); });
        if (!future.valid()) {
            break;
        }
        futures.emplace_back(std::move(future));
    }
    for (auto &future : futures) {
        future.get();
    }
    if (futures.size() != workers) {
        MMC_LOG_ERROR("Drain worker submission failed, drainId=" << stats.id);
        return MMC_ERROR;
    }
    return MMC_OK;
}

void MmcMetaManager::SummarizeDrainKeys(const std::vector<DrainBlobTask> &blobTasks, MmcDrainStats &stats)
{
    // 每个 Blob 只用最终结果参与汇总。快照后消失、没有 Blob 任务的 key 计 skipped。
    std::vector<DrainKeyOutcome> keyOutcome(stats.totalKeys.load(), DRAIN_KEY_PLANNED);
    for (const auto &task : blobTasks) {
        const auto outcome = task.outcome == DRAIN_KEY_PLANNED ? DRAIN_KEY_CANCELLED : task.outcome;
        keyOutcome[task.keyIdx] = std::max(keyOutcome[task.keyIdx], outcome);
    }

    /* key 级汇总：successful/evicted/skipped/failed/oom/cancelled 构成 totalKeys 的一次划分
       （多副本已按"最严重一档"收敛到 keyOutcome，因此这里每个 key 只计一次） */
    std::array<uint64_t, DRAIN_KEY_CANCELLED + 1> counts{};
    for (auto outcome : keyOutcome) {
        ++counts[outcome];
    }
    stats.successfulKeys.store(counts[DRAIN_KEY_SUCCESS]);
    stats.evictedKeys.store(counts[DRAIN_KEY_EVICTED]);
    stats.skippedKeys.store(counts[DRAIN_KEY_PLANNED] + counts[DRAIN_KEY_SKIPPED]);
    stats.failedKeys.store(counts[DRAIN_KEY_FAILED]);
    stats.oomKeys.store(counts[DRAIN_KEY_OOM]);
    stats.cancelledKeys.store(counts[DRAIN_KEY_CANCELLED]);
}

bool MmcMetaManager::TryAcquireDrainEviction(const MmcDrainStats &stats)
{
    // 水位淘汰可能正在线程池排队。限时等待单飞标志，避免 Drain 占住线程无限等待。
    constexpr auto waitLimit = std::chrono::seconds(1);
    constexpr auto pollInterval = std::chrono::milliseconds(20);
    const auto deadline = std::chrono::steady_clock::now() + waitLimit;
    while (!stats.cancelRequested.load() && std::chrono::steady_clock::now() < deadline) {
        bool expected = false;
        if (evictCheck_.compare_exchange_strong(expected, true)) {
            return true;
        }
        std::this_thread::sleep_for(pollInterval);
    }
    return false;
}

std::unordered_set<std::string> MmcMetaManager::EvictForDrainRetry(const std::vector<DrainBlobTask *> &pending,
                                                                   const DrainTargetsByMedia &dstByMedia,
                                                                   const MmcDrainStats &stats, size_t round,
                                                                   std::array<bool, MEDIA_NONE> &finalRetry)
{
    if (!TryAcquireDrainEviction(stats)) {
        if (stats.cancelRequested.load()) {
            return {};
        }
        MMC_LOG_INFO("drain: force eviction busy, last retry, drainId=" << stats.id << ", round=" << round);
        finalRetry[MEDIA_HBM] = finalRetry[MEDIA_DRAM] = true;
        return {};
    }
    std::unordered_set<std::string> removedKeys;
    DrainEvictionGuard flagGuard{evictCheck_};
    for (const auto media : {MEDIA_HBM, MEDIA_DRAM}) {
        uint64_t oomBytes = 0;
        for (const auto *task : pending) {
            if (task->src.mediaType_ == media) {
                oomBytes += task->size;
            }
        }
        if (oomBytes == 0 || stats.cancelRequested.load()) {
            continue;
        }
        const uint64_t headroom = static_cast<uint64_t>(std::ceil(oomBytes * kDrainOomHeadroomRatio));
        const uint64_t targetBytes = oomBytes + std::min(headroom, UINT64_MAX - oomBytes);
        auto released = ForceEvictForDrain(media, dstByMedia.at(media), targetBytes, stats);
        MMC_LOG_INFO("drain: drainId=" << stats.id << ", round=" << round << ", media=" << media
                                       << ", oomBytes=" << oomBytes << ", targetBytes=" << targetBytes
                                       << ", releasedKeys=" << released.keys << ", releasedBytes=" << released.bytes);
        finalRetry[media] = (released.keys == 0);
        removedKeys.merge(released.removedKeys);
    }
    return removedKeys;
}

void MmcMetaManager::MarkEvictedDrainKeys(std::vector<DrainBlobTask> &blobTasks,
                                          const std::unordered_set<std::string> &removedKeys)
{
    if (removedKeys.empty()) {
        return;
    }
    for (auto &task : blobTasks) {
        if (task.outcome == DRAIN_KEY_SUCCESS && removedKeys.count(task.key) != 0) {
            task.outcome = DRAIN_KEY_EVICTED;
        }
    }
}

Result MmcMetaManager::RunDrainRounds(std::vector<DrainBlobTask> &blobTasks, const DrainTargetsByMedia &dstByMedia,
                                      uint32_t concurrency, MmcDrainStats &stats)
{
    std::vector<DrainBlobTask *> pending;
    pending.reserve(blobTasks.size());
    for (auto &task : blobTasks) {
        pending.push_back(&task);
    }
    // 首轮并发迁移快照中的所有 Blob。每轮结束后只保留 OOM 的 Blob，按介质在目标 rank 和
    // draining rank 上做一次全局 LRU 淘汰，再重试这些 Blob。某个介质没有释放出空间时，
    // 该介质只再试一轮；等待其他淘汰超时时，所有待重试 Blob 都只再试一轮。任务取消或队列清空即结束。
    std::array<bool, MEDIA_NONE> finalRetry{};
    for (size_t round = 1; !pending.empty() && !stats.cancelRequested.load(); ++round) {
        const auto movedBefore = stats.movedBlobs.load();
        if (RunDrainRoundInParallel(pending, dstByMedia, concurrency, stats) != MMC_OK) {
            return MMC_ERROR;
        }
        const auto attempted = pending.size();
        pending.erase(std::remove_if(pending.begin(), pending.end(),
                                     [](const DrainBlobTask *task) { return task->outcome != DRAIN_KEY_OOM; }),
                      pending.end());
        MMC_LOG_INFO("drain: drainId=" << stats.id << ", round=" << round << ", scheduledBlobs=" << attempted
                                       << ", movedBlobs=" << stats.movedBlobs.load() - movedBefore
                                       << ", oomBlobs=" << pending.size());
        // 释放量为零时仍重试一次：并发淘汰可能已腾出空间，或已经删除源副本。
        pending.erase(std::remove_if(pending.begin(), pending.end(),
                                     [&](const DrainBlobTask *task) { return finalRetry[task->src.mediaType_]; }),
                      pending.end());
        // 剩余副本仍待重试；取消阻止下一次尝试时，最终结果计为取消。
        for (auto *task : pending) {
            task->outcome = DRAIN_KEY_PLANNED;
        }
        if (pending.empty() || stats.cancelRequested.load()) {
            break;
        }
        const auto removedKeys = EvictForDrainRetry(pending, dstByMedia, stats, round, finalRetry);
        MarkEvictedDrainKeys(blobTasks, removedKeys);
    }
    return MMC_OK;
}

static void FinishDrain(MmcDrainStats &stats)
{
    const bool cancelled = stats.cancelRequested.load(std::memory_order_relaxed);
    if (cancelled) {
        // 取消只是让 worker 提前停止（未迁移的源副本保持不动，已迁移的不回滚），
        // 统计口径与正常结束一致，仍然打印完整收尾日志，只是状态记为 CANCELLED
        MMC_LOG_INFO("drain: cancelled by request, remaining tasks are left on source ranks");
    }
    MMC_LOG_INFO(
        "drain: done, keys=" << stats.totalKeys.load() << "(successful=" << stats.successfulKeys.load()
                             << ", evicted=" << stats.evictedKeys.load() << ", skipped=" << stats.skippedKeys.load()
                             << ", failed=" << stats.failedKeys.load() << ", oom=" << stats.oomKeys.load()
                             << "), blobs=" << stats.totalBlobs.load() << ", movedBlobs=" << stats.movedBlobs.load()
                             << ", bytes=" << stats.movedBytes.load() << ", cancelled=" << (cancelled ? 1 : 0));
    // 迁移"跑完"即成功：失败/跳过数由 stats 带回（failed_keys/oom_keys），不把 HTTP 层变成错误响应，
    // 否则调用方拿不到统计，无法判断是容量不足还是结构性错误
    stats.status.store(cancelled ? MmcDrainStats::CANCELLED : MmcDrainStats::DONE);
}

Result MmcMetaManager::Drain(const std::vector<uint32_t> &dstRanks, const std::vector<uint32_t> &srcRanks,
                             uint32_t concurrency, const std::shared_ptr<MmcDrainStats> &stats)
{
    if (stats->cancelRequested.load()) {
        stats->status.store(MmcDrainStats::CANCELLED);
        return MMC_OK;
    }
    std::unordered_set<uint32_t> effectiveSrcSet;
    const Result ret = PrepareDrainSourceRanks(srcRanks, dstRanks, effectiveSrcSet);
    if (ret != MMC_OK) {
        stats->status.store(MmcDrainStats::FAILED);
        return ret;
    }
    if (effectiveSrcSet.empty()) {
        stats->status.store(MmcDrainStats::DONE);
        return MMC_OK;
    }

    auto blobTasks = CollectDrainTasks(effectiveSrcSet, *stats);
    MMC_LOG_INFO("drain: snapshot keys=" << stats->totalKeys.load() << ", blobs=" << stats->totalBlobs.load()
                                         << ", srcRanks=" << effectiveSrcSet.size());
    if (blobTasks.empty()) {
        // 命中的 key 在构建任务前都已消失：全部计 skipped（不迁移任何东西，也不是失败）
        stats->skippedKeys.store(stats->totalKeys.load());
        stats->status.store(MmcDrainStats::DONE);
        return MMC_OK;
    }

    const auto dstByMedia = PrepareDrainTargetRanks(effectiveSrcSet, dstRanks);
    if (dstByMedia.at(MEDIA_HBM).empty() && dstByMedia.at(MEDIA_DRAM).empty()) {
        MMC_LOG_WARN("drain: no available destination rank");
        stats->status.store(MmcDrainStats::FAILED);
        return MMC_ERROR;
    }

    if (RunDrainRounds(blobTasks, dstByMedia, concurrency, *stats) != MMC_OK) {
        stats->status.store(MmcDrainStats::FAILED);
        return MMC_ERROR;
    }
    SummarizeDrainKeys(blobTasks, *stats);
    FinishDrain(*stats);
    return MMC_OK;
}

Result MmcMetaManager::SubmitDrain(const std::vector<uint32_t> &dstRanks, const std::vector<uint32_t> &srcRanks,
                                   uint32_t concurrency, std::string &drainId)
{
    auto stats = std::make_shared<MmcDrainStats>();
    stats->id = GenerateUUID();
    std::lock_guard<std::mutex> guard(drainStatsMutex_);
    if (!acceptingDrainJobs_) {
        return MMC_NOT_INITIALIZED;
    }
    drainStats_.push_back(stats);
    auto future = threadPool_->Enqueue(
        [this, dstRanks, srcRanks, concurrency, stats]() { (void)Drain(dstRanks, srcRanks, concurrency, stats); });
    if (future.valid()) {
        drainId = stats->id;
        return MMC_OK;
    }
    drainStats_.pop_back();
    return MMC_ERROR;
}

std::vector<std::shared_ptr<MmcDrainStats>> MmcMetaManager::GetDrainStats() const
{
    std::lock_guard<std::mutex> statsGuard(drainStatsMutex_);
    return drainStats_;
}

std::shared_ptr<MmcDrainStats> MmcMetaManager::GetDrainStats(const std::string &drainId) const
{
    std::lock_guard<std::mutex> statsGuard(drainStatsMutex_);
    for (const auto &stats : drainStats_) {
        if (stats != nullptr && stats->id == drainId) {
            return stats;
        }
    }
    return nullptr;
}

Result MmcMetaManager::CancelDrain(const std::string &drainId)
{
    const auto stats = GetDrainStats(drainId);
    if (stats == nullptr) {
        MMC_LOG_WARN("CancelDrain: drain job not found, drainId=" << drainId);
        return MMC_UNMATCHED_KEY;
    }
    const auto current = stats->status.load(std::memory_order_relaxed);
    if (current == MmcDrainStats::DONE || current == MmcDrainStats::FAILED || current == MmcDrainStats::CANCELLED) {
        MMC_LOG_WARN("CancelDrain: job already finished, drainId=" << drainId << ", status=" << current);
        return MMC_ERROR;
    }
    stats->cancelRequested.store(true, std::memory_order_relaxed);
    MMC_LOG_INFO("CancelDrain: cancel requested, drainId=" << drainId);
    return MMC_OK;
}

Result MmcMetaManager::ReplicateBlob(const std::string &key, const MmcLocation &loc)
{
    MmcMemObjMetaPtr objMeta;
    if (metaContainer_->Get(key, objMeta) != MMC_OK || objMeta.Get() == nullptr) {
        MMC_LOG_ERROR("Cannot find MmcMemObjMeta with key : " << key);
        return MMC_UNMATCHED_KEY;
    }
    Result ret = MMC_OK;
    {
        std::unique_lock<std::mutex> guard(objMeta->Mutex());
        std::vector<MmcMemBlobDesc> blobsDesc;
        MmcBlobFilterPtr filter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, MEDIA_NONE, READABLE);
        objMeta->GetBlobsDesc(blobsDesc, filter);
        if (blobsDesc.empty()) {
            MMC_LOG_ERROR("blob is empty with key : " << key);
            return MMC_UNMATCHED_KEY;
        }
        ret = CopyBlob(key, objMeta, blobsDesc[0], loc);
    }
    if (ret == MMC_OK) {
        KvEventStored(key, loc.rank_, loc.mediaType_);
    }
    return ret;
}

namespace {

bool HasRemainingBlobsAfterEvict(const MmcMemObjMetaPtr &objMeta, const MmcBlobFilterPtr &srcFilter, MediaType dstMedia)
{
    // filter 为 nullptr 时 MatchFilter 恒命中，即全部 blob 都会被释放，对应无剩余（REMOVE）
    auto blobs = objMeta->GetBlobs();

    for (auto &blob : blobs) {
        if (blob == nullptr) {
            continue;
        }
        // 与异步 FreeBlobs 使用同一过滤语义：命中的 blob 才会被释放，其余视为保留
        if (blob->MatchFilter(srcFilter)) {
            continue;
        }

        MMC_LOG_DEBUG("HasRemainingBlobsAfterEvict remaining blob media="
                      << static_cast<int>(blob->Type()) << " rank=" << blob->Rank() << " srcMedia="
                      << static_cast<int>(srcFilter->mediaType_) << " dstMedia=" << static_cast<int>(dstMedia));
        return true;
    }
    return false;
}

} // namespace

EvictResult MmcMetaManager::EvictRemoveSrc(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                                           const MmcBlobFilterPtr &srcFilter, MediaType dstMedium)
{
    PushRemoveList(key, objMeta, srcFilter, false);
    return HasRemainingBlobsAfterEvict(objMeta, srcFilter, dstMedium) ? EvictResult::MOVE_DOWN : EvictResult::REMOVE;
}

EvictResult MmcMetaManager::EvictRemoveSrc(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                                           MediaType srcMediaType, MediaType dstMedium)
{
    MmcBlobFilterPtr srcFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, srcMediaType, NONE);
    if (srcFilter == nullptr) {
        MMC_LOG_ERROR("Evict skip key=" << key << " from " << srcMediaType << ", create filter failed");
        return EvictResult::FAIL;
    }
    return EvictRemoveSrc(key, objMeta, srcFilter, dstMedium);
}

EvictResult MmcMetaManager::DispatchMoveBlob(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                                             const MmcBlobFilterPtr &srcFilter, const MmcLocation &src,
                                             const MmcLocation &dst, MediaType srcMediaType, MediaType dstMedium)
{
    auto future = threadPool_->Enqueue(
        [this, objMeta, srcFilter](const std::string keyL, const MmcLocation srcL, const MmcLocation dstL) {
            auto ret = MoveBlob(keyL, srcL, dstL);
            if (ret != MMC_OK) {
                // 池线程内未持有 memObj 锁，fallback 需自行加锁
                std::unique_lock<std::mutex> guard(objMeta->Mutex());
                PushRemoveList(keyL, objMeta, srcFilter, false);
                MMC_LOG_WARN("key: " << keyL << " move blob from " << srcL << " to " << dstL
                                     << " not successful: " << ret << ", remove src blob");
            }
            return ret;
        },
        key, src, dst);
    if (!future.valid()) {
        MMC_LOG_WARN("key: " << key << " move blob from " << src << " to " << dst << " not successful");
        return EvictRemoveSrc(key, objMeta, srcFilter, dstMedium);
    }
    return EvictResult::MOVE_DOWN;
}

static bool HasActiveEvictionLease(const MmcMemObjMetaPtr &objMeta, MediaType srcMediaType)
{
    // Lease state and the eviction decision share the object lock with Alloc/UpdateState.
    // Released or expired leases do not protect blobs from reclamation.
    for (const auto &blob : objMeta->GetBlobs()) {
        if (blob != nullptr && blob->Type() == srcMediaType && blob->UseCount() > 0 && blob->LeaseTimeoutTtlMs() > 0) {
            return true;
        }
    }
    return false;
}

EvictResult MmcMetaManager::EvictCallBackFunction(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                                                  MediaType srcMediaType)
{
    if (objMeta == nullptr) {
        MMC_LOG_ERROR("objMeta is null");
        return EvictResult::FAIL;
    }

    TP_TRACE_BEGIN(TP_MMC_META_EVICT);

    std::unique_lock<std::mutex> guard(objMeta->Mutex());
    if (HasActiveEvictionLease(objMeta, srcMediaType)) {
        MMC_LOG_DEBUG("Evict skip key=" << key << " from " << srcMediaType << ", active lease");
        TP_TRACE_END(TP_MMC_META_EVICT, MMC_OK);
        return EvictResult::FAIL;
    }

    MediaType dstMedium = MoveDown(srcMediaType);
    if (objMeta->KeepSsdOnEvict()) {
        // LAZY|KEEP_SSD：懒删除意图已兑现。只释放非 SSD 副本，SSD 副本原样保留，
        // 不再向 SSD 搬运一份新副本；无 SSD 副本时全部释放，容器侧按 REMOVE 处理
        MmcBlobFilterPtr memFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, MEDIA_SSD, NONE, true);
        if (memFilter == nullptr) {
            MMC_LOG_ERROR("Evict keep-ssd key=" << key << ", create filter failed");
            TP_TRACE_END(TP_MMC_META_EVICT, MMC_MALLOC_FAILED);
            return EvictResult::FAIL;
        }
        objMeta->SetKeepSsdOnEvict(false);
        EvictResult res = EvictRemoveSrc(key, objMeta, memFilter, dstMedium);
        MMC_LOG_DEBUG("Evict keep-ssd key=" << key << " from " << srcMediaType << ", free memory only, ssd kept");
        TP_TRACE_END(TP_MMC_META_EVICT, MMC_OK);
        return res;
    }
    MmcBlobFilterPtr srcFilter = MmcMakeRef<MmcBlobFilter>(UINT32_MAX, srcMediaType, READABLE);

    std::vector<MmcMemBlobDesc> evictBlobs;
    objMeta->GetBlobsDesc(evictBlobs, srcFilter);
    if (evictBlobs.empty()) {
        // ALLOCATED-only blobs (write not finished or WRITE_OK lost) cannot be evicted through the
        // READABLE path; skipping would block LRU eviction for every key.
        MMC_LOG_WARN("Evict ALLOCATED-only key=" << key << " from " << srcMediaType << ", remove unreadable blob");
        TP_TRACE_END(TP_MMC_META_EVICT, MMC_OK);
        return EvictRemoveSrc(key, objMeta, srcMediaType, dstMedium);
    }
    MmcMetaMetricManager::GetInstance().IncrementEvictCounter(evictBlobs.front().rank_);

    uint64_t freeSize = globalAllocator_->GetFreeSpace(dstMedium);
    if (freeSize < objMeta->Size()) {
        MMC_LOG_DEBUG("Evict REMOVE key=" << key << " from " << srcMediaType
                                          << " reason=no_space, freeSize=" << freeSize << ", need=" << objMeta->Size());
        TP_TRACE_END(TP_MMC_META_EVICT, MMC_OK);
        return EvictRemoveSrc(key, objMeta, srcFilter, dstMedium);
    }

    MmcLocation src{UINT32_MAX, srcMediaType};
    MmcLocation dst{UINT32_MAX, dstMedium};
    TP_TRACE_END(TP_MMC_META_EVICT, MMC_OK);
    return DispatchMoveBlob(key, objMeta, srcFilter, src, dst, srcMediaType, dstMedium);
}

Result MmcMetaManager::RewarmAllocBlob(const std::string &key, const MmcMemBlobDesc &srcDesc, MediaType dstMediaType,
                                       const MmcMemObjMetaPtr &objMeta, MmcMemBlobPtr &outBlob, MmcMemBlobDesc &outDesc)
{
    AllocOptions allocOpt{};
    allocOpt.blobSize_ = srcDesc.size_;
    allocOpt.numBlobs_ = 1;
    allocOpt.mediaType_ = dstMediaType;
    allocOpt.flags_ = (dstMediaType == MEDIA_HBM) ? 0 : ALLOC_FORCE_BY_RANK;
    if (dstMediaType != MEDIA_HBM) {
        allocOpt.preferredRank_.push_back(srcDesc.rank_);
    }

    std::vector<MmcMemBlobPtr> newBlobs;
    CheckAndEvict(dstMediaType, srcDesc.size_);
    TP_TRACE_BEGIN(TP_MMC_META_REWARM_ALLOC_BLOB);
    auto ret = globalAllocator_->Alloc(allocOpt, newBlobs);
    TP_TRACE_END(TP_MMC_META_REWARM_ALLOC_BLOB, ret);
    if (ret != MMC_OK || newBlobs.empty()) {
        MMC_LOG_ERROR("alloc failed for rewarm, dstMedia=" << dstMediaType << ", key=" << key << ", ret=" << ret);
        return MMC_MALLOC_FAILED;
    }

    ret = objMeta->AddBlob(newBlobs[0]);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("AddBlob failed for rewarm, key=" << key << ", ret=" << ret);
        globalAllocator_->Free(newBlobs);
        return MMC_ERROR;
    }
    newBlobs[0]->SetRewarmOrigin();
    outBlob = newBlobs[0];
    outDesc = newBlobs[0]->GetDesc();
    MmcMetaMetricManager::GetInstance().IncrementRewarmBytesCurrent(newBlobs[0]->Size(), outDesc.rank_);
    return MMC_OK;
}

void MmcMetaManager::RewarmFinalize(const std::string &key, const MmcMemBlobPtr &blob, MediaType dstMediaType,
                                    uint32_t srcRank)
{
    metaContainer_->InsertLru(key, dstMediaType);
    MmcMetaMetricManager::GetInstance().IncrementRewarmCounter(srcRank);
    MMC_LOG_TRACE("rewarmed key=" << key << " to " << dstMediaType << ", size=" << blob->Size());
}

Result MmcMetaManager::RewarmBlob(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                                  std::unique_lock<std::mutex> &guard, const MmcMemBlobDesc &srcDesc,
                                  MediaType dstMediaType, MmcMemBlobPtr &dstBlob)
{
    if (!IsSsdAvailable(srcDesc.rank_)) {
        return MMC_SSD_NOT_AVAILABLE;
    }
    MmcMemBlobPtr newBlob;
    MmcMemBlobDesc dstDesc;
    auto ret = RewarmAllocBlob(key, srcDesc, dstMediaType, objMeta, newBlob, dstDesc);
    if (ret != MMC_OK) {
        return ret;
    }
    auto rollback = [&](uint32_t rollbackRank) {
        MmcBlobFilterPtr rbFilter = MmcMakeRef<MmcBlobFilter>(rollbackRank, dstMediaType, NONE);
        auto blobs = objMeta->DetachBlobs(rbFilter);
        guard.unlock();
        objMeta->FinalizeBlobs(key, globalAllocator_, blobs, false);
        guard.lock();
        objMeta->NotifyReadable();
    };

    if (metaNetServer_.Get() == nullptr) {
        MMC_LOG_WARN("metaNetServer_ is null, cannot copy blob for rewarm, key=" << key);
        MMC_LOG_WARN("rolling back rewarm, key=" << key);
        rollback(dstDesc.rank_);
        return MMC_ERROR;
    }

    BatchBlobCopyRequest request{{key}, {srcDesc}, {dstDesc}};
    BatchBlobCopyResponse response;
    TP_TRACE_BEGIN(TP_MMC_META_REWARM_COPY_BLOB);
    ret = metaNetServer_->SyncCall(dstDesc.rank_, request, response, TIMEOUT_SECOND);
    TP_TRACE_END(TP_MMC_META_REWARM_COPY_BLOB, ret);
    if (ret != MMC_OK || response.results_.size() != kSingleBlobCount || response.results_[0] != MMC_OK) {
        MMC_LOG_ERROR("batch copy RPC failed for rewarm, key=" << key << ", ret=" << ret);
        MMC_LOG_WARN("rolling back rewarm, key=" << key);
        rollback(dstDesc.rank_);
        return MMC_ERROR;
    }

    ret = newBlob->UpdateState(key, srcDesc.rank_, 0, MMC_WRITE_OK);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("Unable to UpdateState WRITE_OK for rewarm, key=" << key << ", ret=" << ret);
        rollback(newBlob->GetDesc().rank_);
        return MMC_ERROR;
    }
    // key 级：回温目标 blob 已 READABLE，唤醒等待本 key 的并发 Get()
    objMeta->NotifyReadable();
    dstBlob = newBlob;

    RewarmFinalize(key, newBlob, dstMediaType, srcDesc.rank_);

    return MMC_OK;
}

// ---------------------------------------------------------------------------
// rank registry
// ---------------------------------------------------------------------------
void MmcMetaManager::RemoveBackendRankLocked(const std::string &backendId, uint32_t rank)
{
    auto oldIt = backendIdRankMap_.find(backendId);
    if (oldIt != backendIdRankMap_.end()) {
        oldIt->second.erase(rank);
        if (oldIt->second.empty()) {
            backendIdRankMap_.erase(oldIt);
            backendIdRoleMap_.erase(backendId);
        }
    }
}

void MmcMetaManager::AddBackendRankLocked(const std::string &backendId, const std::string &role, uint32_t rank)
{
    if (backendId.empty()) {
        return;
    }
    backendIdRankMap_[backendId].insert(rank);
    if (role.empty()) {
        return;
    }
    // 同一 backendId 的 role 必须一致；后到者不覆盖，冲突只告警，
    // 避免默认 writer 的 client 静默把整台 memory 节点翻成 writer。
    auto ins = backendIdRoleMap_.emplace(backendId, role);
    if (!ins.second && ins.first->second != role) {
        MMC_LOG_WARN("ALLOC_LOCAL_FIRST: backendId[" << backendId << "] role conflict: keep [" << ins.first->second
                                                     << "], ignore [" << role << "] from rank " << rank);
    }
}

Result MmcMetaManager::RegisterRank(uint32_t rank, const std::string &nodeLabel, const std::string &backendId,
                                    const std::vector<uint16_t> &mediaTypes, bool storageEnabled,
                                    const std::string &role)
{
    if (rank == UINT32_MAX) {
        MMC_LOG_ERROR("RegisterRank invalid rank: " << rank);
        return MMC_INVALID_PARAM;
    }
    if (rank >= rankCapacity_) {
        MMC_LOG_ERROR("RegisterRank rejected: rank " << rank << " exceeds rank state table capacity " << rankCapacity_);
        return MMC_INVALID_PARAM;
    }
    std::unique_lock<std::shared_mutex> guard(rankRegistryMutex_);
    auto &info = rankRegistry_[rank];
    const std::string oldBackendId = info.backendId;
    info.rank = rank;
    info.nodeLabel = nodeLabel;
    info.backendId = backendId;
    info.role = role;
    info.mediaTypes.clear();
    for (const auto media : mediaTypes) {
        if (static_cast<int>(media) < MEDIA_NONE) {
            info.mediaTypes.insert(media);
        }
    }
    info.storageEnabled = storageEnabled;

    // 双向表：rank 换 backendId（换 IP/改配置/重连）时先把旧反向映射摘掉，
    // 否则同一 rank 会挂在两个 backendId 上，分布表重复计权、写流量持续偏到旧 backendId。
    if (!oldBackendId.empty() && oldBackendId != backendId) {
        RemoveBackendRankLocked(oldBackendId, rank);
    }
    AddBackendRankLocked(backendId, role, rank);
    RebuildWriteDistributionTable();

    MMC_LOG_TRACE("RegisterRank rank=" << rank << ", node_label=" << nodeLabel << ", backend_id=" << backendId
                                       << ", role=" << role << ", media_count=" << info.mediaTypes.size()
                                       << ", storage_enabled=" << storageEnabled);
    return MMC_OK;
}

Result MmcMetaManager::UnregisterRank(uint32_t rank)
{
    std::unique_lock<std::shared_mutex> guard(rankRegistryMutex_);
    auto it = rankRegistry_.find(rank);
    if (it == rankRegistry_.end()) {
        return MMC_OK;
    }
    // 冻结跟随整个 rank 的注册周期。0G writer 没有介质可以 Unmount，也必须在号码复用前解冻。
    if (globalAllocator_ != nullptr) {
        globalAllocator_->StopDraining({rank});
        globalAllocator_->ClearUnavailable(rank);
    }
    MMC_LOG_TRACE("UnregisterRank rank=" << rank << ", node_label=" << it->second.nodeLabel);
    const std::string backendId = it->second.backendId;
    rankRegistry_.erase(it);
    if (!backendId.empty()) {
        RemoveBackendRankLocked(backendId, rank);
    }
    RebuildWriteDistributionTable();
    return MMC_OK;
}

std::string MmcMetaManager::GetBackendId(uint32_t rank) const
{
    std::shared_lock<std::shared_mutex> guard(rankRegistryMutex_);
    auto it = rankRegistry_.find(rank);
    return it == rankRegistry_.end() ? std::string() : it->second.backendId;
}

Result MmcMetaManager::ResolveRanksByNodeLabel(const std::string &nodeLabel, std::vector<uint32_t> &ranks) const
{
    ranks.clear();
    if (nodeLabel.empty()) {
        return MMC_INVALID_PARAM;
    }
    {
        std::shared_lock<std::shared_mutex> guard(rankRegistryMutex_);
        for (const auto &[rank, info] : rankRegistry_) {
            if (!info.nodeLabel.empty() && info.nodeLabel == nodeLabel) {
                ranks.push_back(rank);
            }
        }
    }
    std::sort(ranks.begin(), ranks.end());
    return ranks.empty() ? MMC_OBJECT_NOT_EXISTS : MMC_OK;
}

Result MmcMetaManager::GetRegisteredRanks(std::vector<uint32_t> &ranks) const
{
    ranks.clear();
    std::shared_lock<std::shared_mutex> guard(rankRegistryMutex_);
    ranks.reserve(rankRegistry_.size());
    for (const auto &[rank, info] : rankRegistry_) {
        (void)info;
        ranks.push_back(rank);
    }
    std::sort(ranks.begin(), ranks.end());
    return MMC_OK;
}

// ---------------------------------------------------------------------------
// kv_event
// ---------------------------------------------------------------------------
void MmcMetaManager::SetKvEventPublishActive(bool active)
{
    std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
    kvEvents_.SetPublishActive(active);
}

bool MmcMetaManager::KvEventsEnabled() const
{
    std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
    return kvEvents_.Enabled();
}

kv_event::KvEventStats MmcMetaManager::GetKvEventStats() const
{
    std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
    return kvEvents_.GetStats();
}

void MmcMetaManager::PublishClearedForAllRanks()
{
    std::vector<uint32_t> ranks;
    (void)GetRegisteredRanks(ranks);
    std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
    for (const auto rank : ranks) {
        kvEvents_.PublishCleared(rank);
    }
    MMC_LOG_TRACE("Published kv_event cleared for " << ranks.size() << " ranks");
}

Result MmcMetaManager::UpdateConfig(uint64_t leaseTtlMs, uint16_t evictThresholdHigh, uint16_t evictThresholdLow)
{
    const uint64_t newLeaseTtlMs = leaseTtlMs == 0 ? MMC_DATA_TTL_MS : leaseTtlMs;
    if (evictThresholdHigh <= evictThresholdLow) {
        MMC_LOG_ERROR("invalid evict thresholds, high=" << evictThresholdHigh << ", low=" << evictThresholdLow
                                                        << ", high must be greater than low");
        return MMC_INVALID_PARAM;
    }
    if (newLeaseTtlMs == 0) {
        MMC_LOG_ERROR("invalid leaseTtlMs, must be greater than 0, got " << leaseTtlMs);
        return MMC_INVALID_PARAM;
    }

    if (defaultTtlMs_.load(std::memory_order_relaxed) != newLeaseTtlMs) {
        MMC_LOG_TRACE("meta leaseTtlMs hot-reloaded from " << defaultTtlMs_.load(std::memory_order_relaxed) << " to "
                                                           << newLeaseTtlMs);
        defaultTtlMs_.store(newLeaseTtlMs, std::memory_order_relaxed);
    }
    const auto newThresholds = PackEvictThresholds(evictThresholdHigh, evictThresholdLow);
    const auto oldThresholds = evictThresholds_.load(std::memory_order_relaxed);
    if (oldThresholds != newThresholds) {
        MMC_LOG_TRACE("meta evict thresholds hot-reloaded from " << (oldThresholds >> kEvictThresholdShift) << "/"
                                                                 << static_cast<uint16_t>(oldThresholds) << " to "
                                                                 << evictThresholdHigh << "/" << evictThresholdLow);
        evictThresholds_.store(newThresholds, std::memory_order_relaxed);
    }
    return MMC_OK;
}

Result MmcMetaManager::UpdateDefragEvictThreshold(uint16_t defragEvictThreshold)
{
    if (defragEvictThreshold < MIN_DEFRAG_EVICT_THRESHOLD || defragEvictThreshold > MAX_DEFRAG_EVICT_THRESHOLD) {
        MMC_LOG_ERROR("invalid defrag evict waste percent threshold, value=" << defragEvictThreshold << ", must be in ["
                                                                             << MIN_DEFRAG_EVICT_THRESHOLD << ", "
                                                                             << MAX_DEFRAG_EVICT_THRESHOLD << "]");
        return MMC_INVALID_PARAM;
    }
    if (defragEvictThreshold_.load(std::memory_order_relaxed) != defragEvictThreshold) {
        MMC_LOG_TRACE("meta defragEvictThreshold hot-reloaded from "
                      << defragEvictThreshold_.load(std::memory_order_relaxed) << " to " << defragEvictThreshold);
        defragEvictThreshold_.store(defragEvictThreshold, std::memory_order_relaxed);
    }
    return MMC_OK;
}

std::string MmcMetaManager::GetBackendRole(const std::string &backendId) const
{
    std::shared_lock<std::shared_mutex> guard(rankRegistryMutex_);
    auto it = backendIdRoleMap_.find(backendId);
    return (it != backendIdRoleMap_.end()) ? it->second : std::string();
}

std::vector<uint32_t> MmcMetaManager::GetRanksForBackendId(const std::string &backendId) const
{
    std::shared_lock<std::shared_mutex> guard(rankRegistryMutex_);
    std::vector<uint32_t> ranks;
    auto it = backendIdRankMap_.find(backendId);
    if (it != backendIdRankMap_.end()) {
        ranks.assign(it->second.begin(), it->second.end());
    }
    return ranks;
}

void MmcMetaManager::RebuildWriteDistributionTable()
{
    // 调用方需持有 rankRegistryMutex_ 写锁
    TP_TRACE_BEGIN(TP_MMC_META_BUILD_DIST_TABLE);
    std::vector<std::string> writeBackendIds;
    std::vector<std::string> memoryBackendIds;
    for (const auto &entry : backendIdRoleMap_) {
        if (entry.second == "writer") {
            writeBackendIds.push_back(entry.first);
        } else if (entry.second == "memory") {
            memoryBackendIds.push_back(entry.first);
        } else {
            MMC_LOG_WARN("ALLOC_LOCAL_FIRST: unrecognized role [" << entry.second << "] for backendId [" << entry.first
                                                                  << "], fall back to writer");
            writeBackendIds.push_back(entry.first);
        }
    }
    std::sort(writeBackendIds.begin(), writeBackendIds.end());
    std::sort(memoryBackendIds.begin(), memoryBackendIds.end());
    std::vector<std::string> allBackendIds = writeBackendIds;
    allBackendIds.insert(allBackendIds.end(), memoryBackendIds.begin(), memoryBackendIds.end());
    writeDistributionTable_ = BuildBackendDistribution(allBackendIds, writeBackendIds, memoryBackendIds);
    MMC_LOG_DEBUG("ALLOC_LOCAL_FIRST: rebuilt write distribution table, writers="
                  << writeBackendIds.size() << ", memorys=" << memoryBackendIds.size());
    TP_TRACE_END(TP_MMC_META_BUILD_DIST_TABLE, MMC_OK);
}

std::string MmcMetaManager::SelectTargetBackendForRank(uint32_t callerRank)
{
    static thread_local std::mt19937 targetBackendRng(std::random_device{}());
    std::string callerBackendId;
    {
        std::shared_lock<std::shared_mutex> guard(rankRegistryMutex_);
        auto it = rankRegistry_.find(callerRank);
        if (it == rankRegistry_.end() || it->second.backendId.empty()) {
            MMC_LOG_DEBUG("ALLOC_LOCAL_FIRST: caller rank " << callerRank << " has no backendId");
            return std::string();
        }
        callerBackendId = it->second.backendId;
        auto roleIt = backendIdRoleMap_.find(callerBackendId);
        if (roleIt != backendIdRoleMap_.end() && roleIt->second != "writer") {
            MMC_LOG_DEBUG("ALLOC_LOCAL_FIRST: caller backendId " << callerBackendId << " is not writer");
            return std::string();
        }
        for (const auto &dist : writeDistributionTable_) {
            if (dist.writerBackendId_ == callerBackendId) {
                const BackendTarget *target = PickTargetByWeight(dist, targetBackendRng);
                return (target == nullptr) ? std::string() : target->backendId_;
            }
        }
    }
    return std::string();
}

void MmcMetaManager::ExpandLocalFirstRanks(AllocOptions &options, uint32_t callerRank)
{
    if ((options.flags_ & 0xFF) != ALLOC_LOCAL_FIRST) {
        return;
    }
    static thread_local std::mt19937 expandRanksRng(std::random_device{}());
    TP_TRACE_BEGIN(TP_MMC_META_LOCAL_FIRST_EXPAND_RANK);
    const std::string targetBackendId = SelectTargetBackendForRank(callerRank);
    // 填充本地 debug 字段（fallback 日志用），不参与网络序列化
    options.callerRank_ = callerRank;
    options.targetBackendId_ = targetBackendId;
    if (targetBackendId.empty()) {
        MMC_LOG_ERROR("ALLOC_LOCAL_FIRST: no target backendId for caller rank " << callerRank
                                                                                << ", falling back to ALLOC_ARRANGE");
        options.flags_ = (options.flags_ & ~0xFF) | ALLOC_ARRANGE;
        TP_TRACE_END(TP_MMC_META_LOCAL_FIRST_EXPAND_RANK, MMC_ERROR);
        return;
    }
    std::vector<uint32_t> targetRanks = GetRanksForBackendId(targetBackendId);
    std::shuffle(targetRanks.begin(), targetRanks.end(), expandRanksRng);
    options.preferredRank_ = std::move(targetRanks);
    MMC_LOG_DEBUG("ALLOC_LOCAL_FIRST: caller rank " << callerRank << ", target backendId[" << targetBackendId
                                                    << "], ranks=" << targetRanks.size());
    TP_TRACE_END(TP_MMC_META_LOCAL_FIRST_EXPAND_RANK, MMC_OK);
}

} // namespace mmc
} // namespace ock
