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

#include "mmc_meta_metric_manager.h"

#include <iterator>
#include <cstring>

#include "mmc_logger.h"

namespace prometheus {
namespace simpleapi {
auto registry_ptr = std::make_shared<Registry>();
Registry &registry = *registry_ptr;
} // namespace simpleapi
} // namespace prometheus

namespace ock {
namespace mmc {

bool MmcMetaMetricManager::IsPerRankEnabled()
{
    static const bool enabled = []() {
        const char *env = std::getenv("MMC_ENABLE_PER_RANK_METRICS");
        bool on = env != nullptr && (std::strcmp(env, "1") == 0 || std::strcmp(env, "true") == 0 ||
                                     std::strcmp(env, "ON") == 0 || std::strcmp(env, "on") == 0);
        MMC_LOG_INFO("MMC_ENABLE_PER_RANK_METRICS=" << (env != nullptr ? env : "(unset)") << ", enabled=" << on);
        return on;
    }();
    return enabled;
}

void MmcMetaMetricManager::ReadObjectCounters(MmcMetaMetricSnapshot &snapshot) const
{
    snapshot.allocRequestCount = static_cast<uint64_t>(allocRequestCounter_.value());
    snapshot.allocSuccessCount = static_cast<uint64_t>(allocSuccessCounter_.value());
    snapshot.allocFailureCount = static_cast<uint64_t>(allocFailureCounter_.value());
    snapshot.batchAllocRequestCount = static_cast<uint64_t>(batchAllocRequestCounter_.value());
    snapshot.batchAllocSuccessCount = static_cast<uint64_t>(batchAllocSuccessCounter_.value());
    snapshot.batchAllocFailureCount = static_cast<uint64_t>(batchAllocFailureCounter_.value());
    snapshot.getRequestCount = static_cast<uint64_t>(getRequestCounter_.value());
    snapshot.getSuccessCount = static_cast<uint64_t>(getSuccessCounter_.value());
    snapshot.getFailureCount = static_cast<uint64_t>(getFailureCounter_.value());
    snapshot.getNotFoundCount = static_cast<uint64_t>(getNotFoundCounter_.value());
    snapshot.batchGetRequestCount = static_cast<uint64_t>(batchGetRequestCounter_.value());
    snapshot.batchGetSuccessCount = static_cast<uint64_t>(batchGetSuccessCounter_.value());
    snapshot.batchGetFailureCount = static_cast<uint64_t>(batchGetFailureCounter_.value());
    snapshot.batchGetNotFoundCount = static_cast<uint64_t>(batchGetNotFoundCounter_.value());
    snapshot.removeRequestCount = static_cast<uint64_t>(removeRequestCounter_.value());
    snapshot.removeSuccessCount = static_cast<uint64_t>(removeSuccessCounter_.value());
    snapshot.removeFailureCount = static_cast<uint64_t>(removeFailureCounter_.value());
    snapshot.removeNotFoundCount = static_cast<uint64_t>(removeNotFoundCounter_.value());
    snapshot.batchRemoveRequestCount = static_cast<uint64_t>(batchRemoveRequestCounter_.value());
    snapshot.batchRemoveSuccessCount = static_cast<uint64_t>(batchRemoveSuccessCounter_.value());
    snapshot.batchRemoveFailureCount = static_cast<uint64_t>(batchRemoveFailureCounter_.value());
    snapshot.batchRemoveNotFoundCount = static_cast<uint64_t>(batchRemoveNotFoundCounter_.value());
    snapshot.removeAllRequestCount = static_cast<uint64_t>(removeAllRequestCounter_.value());
    snapshot.removeAllSuccessCount = static_cast<uint64_t>(removeAllSuccessCounter_.value());
    snapshot.removeAllFailureCount = static_cast<uint64_t>(removeAllFailureCounter_.value());
    snapshot.updateStateRequestCount = static_cast<uint64_t>(updateStateRequestCounter_.value());
    snapshot.updateStateSuccessCount = static_cast<uint64_t>(updateStateSuccessCounter_.value());
    snapshot.updateStateFailureCount = static_cast<uint64_t>(updateStateFailureCounter_.value());
    snapshot.updateStateNotFoundCount = static_cast<uint64_t>(updateStateNotFoundCounter_.value());
    snapshot.batchUpdateStateRequestCount = static_cast<uint64_t>(batchUpdateStateRequestCounter_.value());
    snapshot.batchUpdateStateSuccessCount = static_cast<uint64_t>(batchUpdateStateSuccessCounter_.value());
    snapshot.batchUpdateStateFailureCount = static_cast<uint64_t>(batchUpdateStateFailureCounter_.value());
    snapshot.batchUpdateStateNotFoundCount = static_cast<uint64_t>(batchUpdateStateNotFoundCounter_.value());
}

void MmcMetaMetricManager::ReadLookupCounters(MmcMetaMetricSnapshot &snapshot) const
{
    snapshot.queryRequestCount = static_cast<uint64_t>(queryRequestCounter_.value());
    snapshot.querySuccessCount = static_cast<uint64_t>(querySuccessCounter_.value());
    snapshot.queryFailureCount = static_cast<uint64_t>(queryFailureCounter_.value());
    snapshot.queryNotFoundCount = static_cast<uint64_t>(queryNotFoundCounter_.value());
    snapshot.batchQueryRequestCount = static_cast<uint64_t>(batchQueryRequestCounter_.value());
    snapshot.batchQuerySuccessCount = static_cast<uint64_t>(batchQuerySuccessCounter_.value());
    snapshot.batchQueryFailureCount = static_cast<uint64_t>(batchQueryFailureCounter_.value());
    snapshot.batchQueryNotFoundCount = static_cast<uint64_t>(batchQueryNotFoundCounter_.value());
    snapshot.getAllKeysRequestCount = static_cast<uint64_t>(getAllKeysRequestCounter_.value());
    snapshot.getAllKeysSuccessCount = static_cast<uint64_t>(getAllKeysSuccessCounter_.value());
    snapshot.getAllKeysFailureCount = static_cast<uint64_t>(getAllKeysFailureCounter_.value());
    snapshot.existKeyRequestCount = static_cast<uint64_t>(existKeyRequestCounter_.value());
    snapshot.existKeySuccessCount = static_cast<uint64_t>(existKeySuccessCounter_.value());
    snapshot.existKeyFailureCount = static_cast<uint64_t>(existKeyFailureCounter_.value());
    snapshot.existKeyNotFoundCount = static_cast<uint64_t>(existKeyNotFoundCounter_.value());
    snapshot.batchExistKeyRequestCount = static_cast<uint64_t>(batchExistKeyRequestCounter_.value());
    snapshot.batchExistKeySuccessCount = static_cast<uint64_t>(batchExistKeySuccessCounter_.value());
    snapshot.batchExistKeyFailureCount = static_cast<uint64_t>(batchExistKeyFailureCounter_.value());
    snapshot.batchExistKeyNotFoundCount = static_cast<uint64_t>(batchExistKeyNotFoundCounter_.value());
    snapshot.mountRequestCount = static_cast<uint64_t>(mountRequestCounter_.value());
    snapshot.mountSuccessCount = static_cast<uint64_t>(mountSuccessCounter_.value());
    snapshot.mountFailureCount = static_cast<uint64_t>(mountFailureCounter_.value());
    snapshot.unmountRequestCount = static_cast<uint64_t>(unmountRequestCounter_.value());
    snapshot.unmountSuccessCount = static_cast<uint64_t>(unmountSuccessCounter_.value());
    snapshot.unmountFailureCount = static_cast<uint64_t>(unmountFailureCounter_.value());
}

MmcMetaMetricSnapshot MmcMetaMetricManager::GetSnapshot() const
{
    MmcMetaMetricSnapshot snapshot;
    ReadObjectCounters(snapshot);
    ReadLookupCounters(snapshot);
    snapshot.evictCount = static_cast<uint64_t>(evictCounter_.value());
    snapshot.rewarmCount = static_cast<uint64_t>(rewarmCounter_.value());
    snapshot.rewarmFailCount = static_cast<uint64_t>(rewarmFailCounter_.value());
    snapshot.getHitDramCount = static_cast<uint64_t>(getHitDramCounter_.value());
    snapshot.queryHitKeysCount = static_cast<uint64_t>(queryHitKeysCounter_.value());
    snapshot.getHitSsdCount = static_cast<uint64_t>(getHitSsdCounter_.value());
    snapshot.rewarmBytesCount = static_cast<uint64_t>(rewarmBytesCounter_.value());
    snapshot.rewarmBytesCurrent = static_cast<uint64_t>(rewarmBytesCurrentGauge_.value());
    snapshot.keyCount = static_cast<uint64_t>(keyCountGauge_.value());
    snapshot.asyncFlushBlobAdded = static_cast<uint64_t>(asyncFlushBlobAddedCounter_.value());
    snapshot.asyncFlushBlobBytes = static_cast<uint64_t>(asyncFlushBlobBytesCounter_.value());
    snapshot.localFirstFallbackCount = static_cast<uint64_t>(localFirstFallbackCounter_.value());

    // per-rank internal counters
    if (IsPerRankEnabled()) {
        snapshot.evictCountByRank = evictRankedCounter_.GetRankMap();
        snapshot.getHitDramCountByRank = getHitDramRankedCounter_.GetRankMap();
        snapshot.getHitSsdCountByRank = getHitSsdRankedCounter_.GetRankMap();
        snapshot.rewarmCountByRank = rewarmRankedCounter_.GetRankMap();
        snapshot.rewarmFailCountByRank = rewarmFailRankedCounter_.GetRankMap();
        snapshot.rewarmBytesByRank = rewarmBytesRankedCounter_.GetRankMap();
        snapshot.rewarmBytesCurrentByRank = rewarmBytesCurrentRankedCounter_.GetRankMap();
        snapshot.asyncFlushBlobAddedByRank = asyncFlushBlobAddedRankedCounter_.GetRankMap();
        snapshot.asyncFlushBlobBytesByRank = asyncFlushBlobBytesRankedCounter_.GetRankMap();
    }

    return snapshot;
}

void MmcMetaMetricManager::AppendRestApiPerRankMetrics(std::ostringstream &oss) const
{
    rankedAlloc_.AppendPerRankToStream(oss, "memcache_alloc_requests_total", "memcache_alloc_successes_total",
                                       "memcache_alloc_failures_total", "");
    rankedBatchAlloc_.AppendPerRankToStream(oss, "memcache_batch_alloc_requests_total",
                                            "memcache_batch_alloc_successes_total",
                                            "memcache_batch_alloc_failures_total", "");
    rankedGet_.AppendPerRankToStream(oss, "memcache_get_requests_total", "memcache_get_successes_total",
                                     "memcache_get_failures_total", "memcache_get_not_found_total");
    rankedBatchGet_.AppendPerRankToStream(oss, "memcache_batch_get_requests_total",
                                          "memcache_batch_get_successes_total", "memcache_batch_get_failures_total",
                                          "memcache_batch_get_not_found_total");
    rankedRemove_.AppendPerRankToStream(oss, "memcache_remove_requests_total", "memcache_remove_successes_total",
                                        "memcache_remove_failures_total", "memcache_remove_not_found_total");
    rankedBatchRemove_.AppendPerRankToStream(
        oss, "memcache_batch_remove_requests_total", "memcache_batch_remove_successes_total",
        "memcache_batch_remove_failures_total", "memcache_batch_remove_not_found_total");
    rankedRemoveAll_.AppendPerRankToStream(oss, "memcache_remove_all_requests_total",
                                           "memcache_remove_all_successes_total", "memcache_remove_all_failures_total",
                                           "");
    rankedUpdateState_.AppendPerRankToStream(
        oss, "memcache_update_state_requests_total", "memcache_update_state_successes_total",
        "memcache_update_state_failures_total", "memcache_update_state_not_found_total");
    rankedBatchUpdateState_.AppendPerRankToStream(
        oss, "memcache_batch_update_state_requests_total", "memcache_batch_update_state_successes_total",
        "memcache_batch_update_state_failures_total", "memcache_batch_update_state_not_found_total");
    rankedQuery_.AppendPerRankToStream(oss, "memcache_query_requests_total", "memcache_query_successes_total",
                                       "memcache_query_failures_total", "memcache_query_not_found_total");
    rankedBatchQuery_.AppendPerRankToStream(
        oss, "memcache_batch_query_requests_total", "memcache_batch_query_successes_total",
        "memcache_batch_query_failures_total", "memcache_batch_query_not_found_total");
    rankedGetAllKeys_.AppendPerRankToStream(oss, "memcache_get_all_keys_requests_total",
                                            "memcache_get_all_keys_successes_total",
                                            "memcache_get_all_keys_failures_total", "");
    rankedExistKey_.AppendPerRankToStream(oss, "memcache_exist_key_requests_total",
                                          "memcache_exist_key_successes_total", "memcache_exist_key_failures_total",
                                          "memcache_exist_key_not_found_total");
    rankedBatchExistKey_.AppendPerRankToStream(
        oss, "memcache_batch_exist_key_requests_total", "memcache_batch_exist_key_successes_total",
        "memcache_batch_exist_key_failures_total", "memcache_batch_exist_key_not_found_total");
    rankedMount_.AppendPerRankToStream(oss, "memcache_mount_requests_total", "memcache_mount_successes_total",
                                       "memcache_mount_failures_total", "");
    rankedUnmount_.AppendPerRankToStream(oss, "memcache_unmount_requests_total", "memcache_unmount_successes_total",
                                         "memcache_unmount_failures_total", "");
}

const MmcMetaMetricManager::OperationCounters MmcMetaMetricManager::operationCounters_[] = {
    {RestMetricType::ALLOC, &MmcMetaMetricManager::allocRequestCounter_, &MmcMetaMetricManager::allocSuccessCounter_,
     &MmcMetaMetricManager::allocFailureCounter_, nullptr, &MmcMetaMetricManager::rankedAlloc_},
    {RestMetricType::BATCH_ALLOC, &MmcMetaMetricManager::batchAllocRequestCounter_,
     &MmcMetaMetricManager::batchAllocSuccessCounter_, &MmcMetaMetricManager::batchAllocFailureCounter_, nullptr,
     &MmcMetaMetricManager::rankedBatchAlloc_},
    {RestMetricType::GET, &MmcMetaMetricManager::getRequestCounter_, &MmcMetaMetricManager::getSuccessCounter_,
     &MmcMetaMetricManager::getFailureCounter_, &MmcMetaMetricManager::getNotFoundCounter_,
     &MmcMetaMetricManager::rankedGet_},
    {RestMetricType::BATCH_GET, &MmcMetaMetricManager::batchGetRequestCounter_,
     &MmcMetaMetricManager::batchGetSuccessCounter_, &MmcMetaMetricManager::batchGetFailureCounter_,
     &MmcMetaMetricManager::batchGetNotFoundCounter_, &MmcMetaMetricManager::rankedBatchGet_},
    {RestMetricType::REMOVE, &MmcMetaMetricManager::removeRequestCounter_, &MmcMetaMetricManager::removeSuccessCounter_,
     &MmcMetaMetricManager::removeFailureCounter_, &MmcMetaMetricManager::removeNotFoundCounter_,
     &MmcMetaMetricManager::rankedRemove_},
    {RestMetricType::BATCH_REMOVE, &MmcMetaMetricManager::batchRemoveRequestCounter_,
     &MmcMetaMetricManager::batchRemoveSuccessCounter_, &MmcMetaMetricManager::batchRemoveFailureCounter_,
     &MmcMetaMetricManager::batchRemoveNotFoundCounter_, &MmcMetaMetricManager::rankedBatchRemove_},
    {RestMetricType::REMOVE_ALL, &MmcMetaMetricManager::removeAllRequestCounter_,
     &MmcMetaMetricManager::removeAllSuccessCounter_, &MmcMetaMetricManager::removeAllFailureCounter_, nullptr,
     &MmcMetaMetricManager::rankedRemoveAll_},
    {RestMetricType::UPDATE_STATE, &MmcMetaMetricManager::updateStateRequestCounter_,
     &MmcMetaMetricManager::updateStateSuccessCounter_, &MmcMetaMetricManager::updateStateFailureCounter_,
     &MmcMetaMetricManager::updateStateNotFoundCounter_, &MmcMetaMetricManager::rankedUpdateState_},
    {RestMetricType::BATCH_UPDATE_STATE, &MmcMetaMetricManager::batchUpdateStateRequestCounter_,
     &MmcMetaMetricManager::batchUpdateStateSuccessCounter_, &MmcMetaMetricManager::batchUpdateStateFailureCounter_,
     &MmcMetaMetricManager::batchUpdateStateNotFoundCounter_, &MmcMetaMetricManager::rankedBatchUpdateState_},
    {RestMetricType::QUERY, &MmcMetaMetricManager::queryRequestCounter_, &MmcMetaMetricManager::querySuccessCounter_,
     &MmcMetaMetricManager::queryFailureCounter_, &MmcMetaMetricManager::queryNotFoundCounter_,
     &MmcMetaMetricManager::rankedQuery_},
    {RestMetricType::BATCH_QUERY, &MmcMetaMetricManager::batchQueryRequestCounter_,
     &MmcMetaMetricManager::batchQuerySuccessCounter_, &MmcMetaMetricManager::batchQueryFailureCounter_,
     &MmcMetaMetricManager::batchQueryNotFoundCounter_, &MmcMetaMetricManager::rankedBatchQuery_},
    {RestMetricType::GET_ALL_KEYS, &MmcMetaMetricManager::getAllKeysRequestCounter_,
     &MmcMetaMetricManager::getAllKeysSuccessCounter_, &MmcMetaMetricManager::getAllKeysFailureCounter_, nullptr,
     &MmcMetaMetricManager::rankedGetAllKeys_},
    {RestMetricType::EXIST_KEY, &MmcMetaMetricManager::existKeyRequestCounter_,
     &MmcMetaMetricManager::existKeySuccessCounter_, &MmcMetaMetricManager::existKeyFailureCounter_,
     &MmcMetaMetricManager::existKeyNotFoundCounter_, &MmcMetaMetricManager::rankedExistKey_},
    {RestMetricType::BATCH_EXIST_KEY, &MmcMetaMetricManager::batchExistKeyRequestCounter_,
     &MmcMetaMetricManager::batchExistKeySuccessCounter_, &MmcMetaMetricManager::batchExistKeyFailureCounter_,
     &MmcMetaMetricManager::batchExistKeyNotFoundCounter_, &MmcMetaMetricManager::rankedBatchExistKey_},
    {RestMetricType::MOUNT, &MmcMetaMetricManager::mountRequestCounter_, &MmcMetaMetricManager::mountSuccessCounter_,
     &MmcMetaMetricManager::mountFailureCounter_, nullptr, &MmcMetaMetricManager::rankedMount_},
    {RestMetricType::UNMOUNT, &MmcMetaMetricManager::unmountRequestCounter_,
     &MmcMetaMetricManager::unmountSuccessCounter_, &MmcMetaMetricManager::unmountFailureCounter_, nullptr,
     &MmcMetaMetricManager::rankedUnmount_},
};

const MmcMetaMetricManager::OperationCounters *MmcMetaMetricManager::GetOperationCounters(RestMetricType type)
{
    const auto index = static_cast<size_t>(type);
    if (index >= std::size(operationCounters_) || operationCounters_[index].type != type) {
        return nullptr;
    }
    return &operationCounters_[index];
}

void MmcMetaMetricManager::IncrementRequestCounter(RestMetricType type)
{
    const auto *counters = GetOperationCounters(type);
    if (counters == nullptr) {
        return;
    }
    (this->*counters->requests)++;
}

void MmcMetaMetricManager::IncrementRequestCounter(RestMetricType type, uint32_t rank)
{
    IncrementRequestCounter(type);
    if (!IsPerRankEnabled()) {
        return;
    }
    const auto *counters = GetOperationCounters(type);
    if (counters != nullptr) {
        (this->*counters->ranked).IncrementRequest(rank);
    }
}

void MmcMetaMetricManager::IncrementSuccessCounter(RestMetricType type)
{
    const auto *counters = GetOperationCounters(type);
    if (counters == nullptr) {
        return;
    }
    (this->*counters->successes)++;
}

void MmcMetaMetricManager::IncrementSuccessCounter(RestMetricType type, uint32_t rank)
{
    IncrementSuccessCounter(type);
    if (!IsPerRankEnabled()) {
        return;
    }
    const auto *counters = GetOperationCounters(type);
    if (counters != nullptr) {
        (this->*counters->ranked).IncrementSuccess(rank);
    }
}

void MmcMetaMetricManager::IncrementFailureCounter(RestMetricType type)
{
    const auto *counters = GetOperationCounters(type);
    if (counters == nullptr) {
        return;
    }
    (this->*counters->failures)++;
}

void MmcMetaMetricManager::IncrementFailureCounter(RestMetricType type, uint32_t rank)
{
    IncrementFailureCounter(type);
    if (!IsPerRankEnabled()) {
        return;
    }
    const auto *counters = GetOperationCounters(type);
    if (counters != nullptr) {
        (this->*counters->ranked).IncrementFailure(rank);
    }
}

void MmcMetaMetricManager::IncrementNotFoundCounter(RestMetricType type)
{
    const auto *counters = GetOperationCounters(type);
    if (counters == nullptr || counters->notFound == nullptr) {
        return;
    }
    (this->*counters->notFound)++;
}

void MmcMetaMetricManager::IncrementNotFoundCounter(RestMetricType type, uint32_t rank)
{
    IncrementNotFoundCounter(type);
    if (!IsPerRankEnabled()) {
        return;
    }
    const auto *counters = GetOperationCounters(type);
    if (counters != nullptr && counters->notFound != nullptr) {
        (this->*counters->ranked).IncrementNotFound(rank);
    }
}

} // namespace mmc
} // namespace ock
