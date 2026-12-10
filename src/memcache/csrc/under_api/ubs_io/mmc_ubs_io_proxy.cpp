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
#include <algorithm>
#include <array>
#include <vector>
#include <cstdint>
#include <string>
#include "mmc_last_error.h"
#include "mmc_logger.h"
#include "mmc_ptracer.h"
#include "dl_ubsio_api.h"
#include "mmc_ubs_io_proxy.h"

namespace ock {
namespace mmc {
namespace {
// UBSIO KVC 批接口的整体返回码，与逐 key 返回的 BoostIO CResult 属于不同错误域。
enum class UbsioKvcError : Result {
    OK = 0,
    ERROR = 1,
    INNER_ERROR = 2,
    INVALID_PARAM = 3,
    ALLOC_FAILED = 4,
    TRY_AGAIN = 5,
    BIO_ERROR = 6,
    NO_NDS = 7,
    MAX = 8,
};

// BatchStat、BatchDelete 等接口中每个 key 返回的 BoostIO CResult。
enum class UbsioCacheError : Result {
    OK = 0,
    PROTECTED = 1,
    ERROR = 2,
    INVALID_PARAM = 3,
    BUSY = 4,
    NEED_RETRY = 5,
    NOT_READY = 6,
    NOT_FOUND = 7,
    CONFLICT = 8,
    MISS = 9,
    NO_SPACE = 10,
    UNAVAILABLE = 11,
    EXCEED_QUOTA = 12,
    PARTITION_FAULT = 13,
    READ_EXCEED = 14,
    ALREADY_EXISTS = 15,
    DISK_FAULT = 16,
    UNDERFS_FAULT = 17,
    MAX = 18,
};

Result NormalizeUbsioItemResult(Result result)
{
    // UBSIO 使用正数 CResult，而 MemCache 公开 API 使用稳定的负数错误码。
    // 只有逐 key 的 NOT_FOUND 表示缓存未命中，其他正数均表示执行失败。
    const auto error = static_cast<UbsioCacheError>(result);
    if (error == UbsioCacheError::OK) {
        return MMC_OK;
    }
    return error == UbsioCacheError::NOT_FOUND ? MMC_UNMATCHED_KEY : MMC_ERROR;
}

Result NormalizeUbsioCallResult(Result result)
{
    if (result <= MMC_OK) {
        return result;
    }
    const auto error = static_cast<UbsioKvcError>(result);
    if (error == UbsioKvcError::INVALID_PARAM) {
        return MMC_INVALID_PARAM;
    }
    if (error == UbsioKvcError::BIO_ERROR) {
        return MMC_SSD_NOT_AVAILABLE;
    }
    return MMC_ERROR;
}
} // namespace

std::map<std::string, MmcRef<MmcUbsIoProxy>> MmcUbsIoProxyFactory::instances_;
std::mutex MmcUbsIoProxyFactory::instanceMutex_;

Result MmcUbsIoProxy::InitUbsIo(int32_t deviceId, const std::string &confPath)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (started_) {
        MMC_LOG_TRACE("MmcUbsIoProxy " << name_ << " already init");
        return MMC_OK;
    }

    Result result = DlUbsioApi::LoadLibrary();
    if (result != MMC_OK) {
        MMC_LOG_ERROR("Failed to load ubsio library, deviceId=" << deviceId << ", error: " << result);
        return result;
    }
    // Register meta event callback before UbsioClientInit to avoid missing recovery events
    if (metaEventCallback_ != nullptr) {
        result = RegisterMetaEventCallback();
        if (result != MMC_OK) {
            MMC_LOG_ERROR("Failed to register meta event callback, error: " << result);
            DlUbsioApi::CleanupLibrary();
            return result;
        }
    }
    result = DlUbsioApi::UbsioClientInit(deviceId, confPath);
    if (result != MMC_OK) {
        MMC_LOG_ERROR("Failed to init ubsio, deviceId=" << deviceId << ", error: " << result);
        DlUbsioApi::CleanupLibrary();
        return result;
    }

    UbsioInitInfo info{};
    result = DlUbsioApi::UbsioGetInitInfo(info);
    if (result != MMC_OK) {
        MMC_LOG_WARN("Failed to query UBSIO initialization info, ret=" << result);
        info = {};
    }

    slot_ = info.ndsEnable != 0 ? info.slot : 0;
    ssdMetadataSeparated_ = info.underFsType == UBSIO_UNDERFS_SHARED;
    started_ = true;
    MMC_LOG_TRACE("InitUbsIo success, deviceId=" << deviceId << ", underFsType=" << info.underFsType);
    return MMC_OK;
}

void MmcUbsIoProxy::DestroyUbsIo()
{
    if (started_) {
        DlUbsioApi::CleanupLibrary();
        started_ = false;
        ssdMetadataSeparated_ = false;
        slot_ = 0;
        MMC_LOG_TRACE("DestroyUbsIo completed");
    }
}

void MmcUbsIoProxy::StaticMetaEventCallback(void *context, const UbsioMetaEventC *events, uint32_t count)
{
    if (context == nullptr || events == nullptr || count == 0) {
        return;
    }
    auto *proxy = static_cast<MmcUbsIoProxy *>(context);
    UbsIoMetaCallback callback;
    {
        std::lock_guard<std::mutex> eventGuard(proxy->metaEventMutex_);
        callback = proxy->metaEventCallback_;
    }
    if (callback == nullptr) {
        return;
    }
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_META_EVENT_CB);
    std::vector<std::string> deleteKeys;
    for (uint32_t i = 0; i < count; ++i) {
        if (events[i].type == UBSIO_META_DELETE_C) {
            deleteKeys.emplace_back(events[i].key, events[i].keyLen);
        }
    }
    if (!deleteKeys.empty()) {
        callback(UBSIO_META_DELETE_C, deleteKeys);
    }
    TP_TRACE_END(TP_MMC_UBS_IO_META_EVENT_CB, deleteKeys.size());
}

Result MmcUbsIoProxy::GetResourceInfo(UbsioResourceInfo &info) const
{
    return DlUbsioApi::UbsioGetResourceInfo(info);
}

Result MmcUbsIoProxy::RegisterMetaEventCallback()
{
    return DlUbsioApi::UbsioRegisterMetaEventCallback(&StaticMetaEventCallback, this);
}

Result MmcUbsIoProxy::ScanKvCache(const UbsioKvKeyInfo *&items, uint64_t &count, bool &hasMore)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_SCAN_KEY);
    Result ret = DlUbsioApi::UbsioKvCacheScanKey(&items, &count, &hasMore);
    TP_TRACE_END(TP_MMC_UBS_IO_SCAN_KEY, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("ubsIo ScanKvCache failed, ret=" << ret);
    }
    return ret;
}

void MmcUbsIoProxy::FreeScanKeyResult(const UbsioKvKeyInfo *items)
{
    DlUbsioApi::UbsioKvCacheFreeScanKeyResult(&items);
}

Result MmcUbsIoProxy::Put(const std::string &key, void *buf, size_t length, const std::string &sessionId)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(buf != nullptr, "buf is nullptr", MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(!key.empty(), "key is empty", MMC_INVALID_PARAM);

    if (sessionId.size() > UBSIO_KV_MAX_SESSION_BYTES || sessionId.find('\0') != std::string::npos) {
        MMC_LOG_ERROR("Invalid UBS IO Session string, length:" << sessionId.size() << ".");
        return MMC_INVALID_PARAM;
    }

    uint32_t flags = 0;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_PUT);
    int32_t ret =
        DlUbsioApi::UbsioPut(key.c_str(), buf, length, flags, sessionId.empty() ? nullptr : sessionId.c_str());
    TP_TRACE_END(TP_MMC_UBS_IO_PUT, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("ubsIo Put failed, key=" << key << ", ret=" << ret);
    }
    return ret;
}

Result MmcUbsIoProxy::Get(const std::string &key, void *buf, size_t length)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(buf != nullptr, "buf is nullptr", MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(!key.empty(), "key is empty", MMC_INVALID_PARAM);

    uint32_t flags = 0;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_GET);
    int32_t ret = DlUbsioApi::UbsioGet(key.c_str(), buf, length, flags);
    TP_TRACE_END(TP_MMC_UBS_IO_GET, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("ubsIo Get failed, key=" << key << ", ret=" << ret);
    }
    return ret;
}

bool MmcUbsIoProxy::Exist(const std::string &key)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, false);
    MMC_ASSERT_LOG_AND_RETURN(!key.empty(), "key is empty", false);

    uint32_t flags = 0;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_EXIST);
    bool exists = DlUbsioApi::UbsioExist(key.c_str(), flags);
    TP_TRACE_END(TP_MMC_UBS_IO_EXIST, exists ? MMC_OK : MMC_UNMATCHED_KEY);
    return exists;
}

Result MmcUbsIoProxy::Delete(const std::string &key)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!key.empty(), "key is empty", MMC_INVALID_PARAM);

    uint32_t flags = 0;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_DELETE);
    int32_t ret = DlUbsioApi::UbsioDelete(key.c_str(), flags);
    TP_TRACE_END(TP_MMC_UBS_IO_DELETE, ret);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("ubsIo Delete failed, key=" << key << ", ret=" << ret);
    }
    return ret;
}

Result MmcUbsIoProxy::GetLength(const std::string &key, size_t &length)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!key.empty(), "key is empty", MMC_INVALID_PARAM);

    uint32_t flags = 0;
    size_t tempLength = 0;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_LENGTH);
    int32_t ret = DlUbsioApi::UbsioGetLength(key.c_str(), &tempLength, flags);
    TP_TRACE_END(TP_MMC_UBS_IO_LENGTH, ret);
    if (ret == 0) {
        length = tempLength;
        return MMC_OK;
    }
    return MMC_ERROR;
}

Result MmcUbsIoProxy::BatchPut(const std::vector<std::string> &keys, const std::vector<void *> &bufs,
                               const std::vector<size_t> &lengths, std::vector<int> &results)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!keys.empty(), "keys are empty", MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(keys.size() == bufs.size(),
                              "keys.size() = " << keys.size() << ", bufs.size() = " << bufs.size(), MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(keys.size() == lengths.size(),
                              "keys.size() = " << keys.size() << ", lengths.size() = " << lengths.size(),
                              MMC_INVALID_PARAM);

    const uint32_t keysCount = static_cast<uint32_t>(keys.size());
    std::vector<const char *> keyPtrs;
    keyPtrs.reserve(keysCount);
    for (const auto &key : keys) {
        keyPtrs.emplace_back(key.c_str());
    }
    std::vector<void *> bufferPtrs(bufs.begin(), bufs.end());
    std::vector<size_t> lengthCopy(lengths.begin(), lengths.end());

    uint32_t flags = 0;

    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_PUT);
    int32_t ret = DlUbsioApi::UbsioBatchPut(keyPtrs.data(), keysCount, bufferPtrs.data(), lengthCopy.data(),
                                            results.data(), flags);
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_PUT, ret);
    return ret;
}

Result MmcUbsIoProxy::BatchGet(const std::vector<std::string> &keys, void **bufs, std::vector<size_t> &lengths,
                               std::vector<int> &results)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!keys.empty(), "keys are empty", MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(keys.size() == lengths.size(),
                              "keys.size() = " << keys.size() << ", lengths.size() = " << lengths.size(),
                              MMC_INVALID_PARAM);

    const uint32_t keysCount = static_cast<uint32_t>(keys.size());
    std::vector<const char *> keyPtrs;
    keyPtrs.reserve(keysCount);
    for (const auto &key : keys) {
        keyPtrs.emplace_back(key.c_str());
    }

    uint32_t flags = 0;

    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_GET);
    int32_t ret = DlUbsioApi::UbsioBatchGet(keyPtrs.data(), keysCount, bufs, lengths.data(), results.data(), flags);
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_GET, ret);
    return ret;
}

static bool ValidNdsReadRow(uint8_t slot, size_t count, size_t lengthCount)
{
    return slot != 0 && slot <= MAX_LOCAL_FILE_SLOT && count > 0 && count == lengthCount && count <= UINT32_MAX;
}

Result MmcUbsIoProxy::BatchGetWithHBM(const std::vector<std::string> &keys,
                                      std::vector<std::vector<void *>> &npuBufAddrs,
                                      std::vector<std::vector<size_t>> &npuBufLengths, std::vector<int> &results,
                                      const std::vector<uint8_t> &slots)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!keys.empty(), "keys are empty", MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(keys.size() == npuBufAddrs.size() && keys.size() == npuBufLengths.size(),
                              "keys.size() = " << keys.size() << ", npuBufAddrs.size() = " << npuBufAddrs.size()
                                               << ", npuBufLengths.size() = " << npuBufLengths.size(),
                              MMC_INVALID_PARAM);
    MMC_ASSERT_LOG_AND_RETURN(keys.size() == results.size(),
                              "keys.size() = " << keys.size() << ", results.size() = " << results.size(),
                              MMC_INVALID_PARAM);

    MMC_VALIDATE_RETURN(FileSlot() != 0, "LocalFS NDS route unavailable", MMC_SSD_NOT_AVAILABLE);
    MMC_VALIDATE_RETURN(slots.size() == keys.size() && keys.size() <= UINT32_MAX, "Invalid LocalFS NDS batch size",
                        MMC_INVALID_PARAM);

    std::vector<const char *> keyPtrs(keys.size());
    std::vector<void *const *> bufferRows(keys.size());
    std::vector<const size_t *> lengthRows(keys.size());
    std::vector<uint32_t> iovCounts(keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        const auto count = npuBufAddrs[i].size();
        if (!ValidNdsReadRow(slots[i], count, npuBufLengths[i].size())) {
            return MMC_INVALID_PARAM;
        }
        keyPtrs[i] = keys[i].c_str();
        bufferRows[i] = npuBufAddrs[i].data();
        lengthRows[i] = npuBufLengths[i].data();
        iovCounts[i] = static_cast<uint32_t>(count);
    }

    const auto ret =
        DlUbsioApi::UbsioBatchGetWithHBM(keyPtrs.data(), static_cast<uint32_t>(keys.size()), slots.data(),
                                         bufferRows.data(), lengthRows.data(), iovCounts.data(), results.data());
    if (ret != 0) {
        return NormalizeUbsioCallResult(ret);
    }
    for (auto &result : results) {
        if (result >= 0) {
            result = result == static_cast<int>(UbsioCacheError::INVALID_PARAM) ? MMC_INVALID_PARAM
                                                                                : NormalizeUbsioItemResult(result);
        }
    }
    return MMC_OK;
}

Result MmcUbsIoProxy::BatchGetFree(void **bufs, int keysCount)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);

    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_FREE);
    int32_t ret = DlUbsioApi::UbsioBatchFreeAddress(bufs, keysCount);
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_FREE, ret);
    return ret;
}

Result MmcUbsIoProxy::BatchExist(const std::vector<std::string> &keys, bool *results)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!keys.empty(), "keys are empty", MMC_INVALID_PARAM);

    const uint32_t keysCount = static_cast<uint32_t>(keys.size());
    std::vector<const char *> keyPtrs;
    keyPtrs.reserve(keysCount);
    for (const auto &key : keys) {
        keyPtrs.emplace_back(key.c_str());
    }

    uint32_t flags = 0;

    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_EXIST);
    int32_t ret = DlUbsioApi::UbsioBatchExist(keyPtrs.data(), keysCount, results, flags);
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_EXIST, ret);
    return ret;
}

Result MmcUbsIoProxy::BatchDelete(const std::vector<std::string> &keys, std::vector<int32_t> &results)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!keys.empty(), "keys are empty", MMC_INVALID_PARAM);

    const uint32_t keysCount = static_cast<uint32_t>(keys.size());
    std::vector<const char *> keyPtrs;
    keyPtrs.reserve(keysCount);
    for (const auto &key : keys) {
        keyPtrs.emplace_back(key.c_str());
    }

    uint32_t flags = 0;

    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_DELETE);
    int32_t ret = DlUbsioApi::UbsioBatchDelete(keyPtrs.data(), keysCount, results.data(), flags);
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_DELETE, ret);
    return ret;
}

Result MmcUbsIoProxy::BatchGetLength(const std::vector<std::string> &keys, std::vector<size_t> &lengths,
                                     std::vector<int32_t> &results)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    MMC_ASSERT_LOG_AND_RETURN(!keys.empty(), "keys are empty", MMC_INVALID_PARAM);

    const uint32_t keysCount = static_cast<uint32_t>(keys.size());
    std::vector<const char *> keyPtrs;
    keyPtrs.reserve(keysCount);
    for (const auto &key : keys) {
        keyPtrs.emplace_back(key.c_str());
    }

    lengths.assign(keysCount, 0);
    uint32_t flags = 0;

    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_LENGTH);
    int32_t ret = DlUbsioApi::UbsioBatchGetLength(keyPtrs.data(), keysCount, lengths.data(), results.data(), flags);
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_LENGTH, ret);
    return ret;
}

static std::vector<const char *> GetStringPointers(const std::vector<std::string> &values)
{
    std::vector<const char *> pointers;
    pointers.reserve(values.size());
    for (const auto &value : values) {
        pointers.push_back(value.c_str());
    }
    return pointers;
}

static Result PrepareSessionPointers(const std::vector<std::string> &sessionIds, std::vector<const char *> &sessions)
{
    for (size_t index = 0; index < sessionIds.size(); ++index) {
        if (sessionIds[index].size() > UBSIO_KV_MAX_SESSION_BYTES ||
            sessionIds[index].find('\0') != std::string::npos) {
            MMC_LOG_ERROR("Invalid UBS IO Session string, item:" << index << ".");
            return MMC_INVALID_PARAM;
        }
        sessions[index] = sessionIds[index].empty() ? nullptr : sessionIds[index].c_str();
    }
    return MMC_OK;
}

Result MmcUbsIoProxy::BatchPutWithSession(const std::vector<std::string> &keys, const std::vector<void *> &buffers,
                                          const std::vector<size_t> &sizes, const std::vector<std::string> &sessionIds,
                                          std::vector<int> &results)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "UBS IO is not initialized.", MMC_NOT_INITIALIZED);
    if (keys.size() != buffers.size() || keys.size() != sizes.size() || keys.size() != sessionIds.size() ||
        keys.size() > UINT32_MAX) {
        MMC_LOG_ERROR("Session put batch shape mismatch, count:" << keys.size() << ".");
        return MMC_INVALID_PARAM;
    }
    results.assign(keys.size(), MMC_ERROR);
    if (keys.empty()) {
        return MMC_OK;
    }
    if (std::all_of(sessionIds.begin(), sessionIds.end(), [](const auto &id) { return id.empty(); })) {
        return BatchPut(keys, buffers, sizes, results);
    }
    std::vector<const char *> sessions(keys.size());
    auto pointers = GetStringPointers(keys);
    const auto ret = PrepareSessionPointers(sessionIds, sessions);
    if (ret != MMC_OK) {
        return ret;
    }
    auto mutableBuffers = buffers;
    auto mutableSizes = sizes;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_PUT);
    const auto callResult = NormalizeUbsioCallResult(
        DlUbsioApi::UbsioBatchPut(pointers.data(), static_cast<uint32_t>(keys.size()), mutableBuffers.data(),
                                  mutableSizes.data(), results.data(), 0, sessions.data()));
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_PUT, callResult);
    for (auto &result : results) {
        result = callResult == MMC_OK ? NormalizeUbsioItemResult(result) : callResult;
    }
    return callResult;
}

static Result DecodeStatResult(const UbsioKvBatchStat &stat,
                               const std::array<char, UBSIO_KV_SESSION_BUFFER_SIZE> *session, size_t index,
                               StorageObjectInfo &info)
{
    auto ret = NormalizeUbsioItemResult(stat.result);
    if (ret != MMC_OK) {
        return ret;
    }
    if (stat.size == 0) {
        MMC_LOG_ERROR("Invalid storage object size, item:" << index << ".");
        return MMC_ERROR;
    }
    if (session != nullptr) {
        const auto end = std::find(session->begin(), session->end(), '\0');
        if (end == session->end()) {
            MMC_LOG_ERROR("Invalid storage Session metadata, item:" << index << ".");
            return MMC_ERROR;
        }
        info.sessionId.assign(session->begin(), end);
    }
    info.size = stat.size;
    return MMC_OK;
}

Result MmcUbsIoProxy::BatchStat(const std::vector<std::string> &keys, std::vector<StorageObjectInfo> &infos,
                                std::vector<Result> &results, bool withSession)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "UBS IO is not initialized.", MMC_NOT_INITIALIZED);
    if (keys.size() > UINT32_MAX) {
        return MMC_INVALID_PARAM;
    }
    infos.assign(keys.size(), {});
    results.assign(keys.size(), MMC_ERROR);
    if (keys.empty()) {
        return MMC_OK;
    }
    auto pointers = GetStringPointers(keys);
    std::vector<UbsioKvBatchStat> stats(keys.size());
    std::vector<std::array<char, UBSIO_KV_SESSION_BUFFER_SIZE>> sessionBuffers(withSession ? keys.size() : 0);
    std::vector<char *> sessions;
    sessions.reserve(sessionBuffers.size());
    for (auto &buffer : sessionBuffers) {
        sessions.push_back(buffer.data());
    }
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_BATCH_STAT);
    const auto callResult = NormalizeUbsioCallResult(DlUbsioApi::UbsioBatchStat(
        pointers.data(), static_cast<uint32_t>(keys.size()), stats.data(), 0, withSession ? sessions.data() : nullptr));
    TP_TRACE_END(TP_MMC_UBS_IO_BATCH_STAT, callResult);
    for (size_t index = 0; index < keys.size(); ++index) {
        results[index] =
            callResult == MMC_OK
                ? DecodeStatResult(stats[index], withSession ? &sessionBuffers[index] : nullptr, index, infos[index])
                : callResult;
    }
    return callResult;
}

Result MmcUbsIoProxy::RegisterMem(void *addr, size_t length)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    return DlUbsioApi::UbsioRegisterMem(addr, length);
}

Result MmcUbsIoProxy::UnregisterMem(void *addr, size_t length)
{
    MMC_ASSERT_LOG_AND_RETURN(started_, "started_ = " << started_, MMC_NOT_INITIALIZED);
    return DlUbsioApi::UbsioUnregisterMem(addr, length);
}
} // namespace mmc
} // namespace ock
