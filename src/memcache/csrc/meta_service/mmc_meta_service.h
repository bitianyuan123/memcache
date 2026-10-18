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
#ifndef MEM_FABRIC_MMC_META_SERVICE_DEFAULT_H
#define MEM_FABRIC_MMC_META_SERVICE_DEFAULT_H

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mmc_def.h"
#include "mmc_global_allocator.h"
#include "mmc_meta_net_server.h"
#include "mmc_meta_mgr_proxy.h"
#include "mmc_periodic_task.h"
#include "smem_config_store_api.h"
#include "kv_event/mmc_kv_event_runtime.h"

namespace ock {
namespace mmc {
class MmcMetaService : public MmcReferable {
public:
    explicit MmcMetaService(const std::string &name) : name_(name), options_{} {}

    Result Start(const mmc_meta_service_config_t &options);

    // Hot-reload meta service tunables (lease TTL, evict thresholds, rewarm watermark, prefetch)
    // without restart. Validates and pushes to MmcMetaMgrProxy; options_ is updated only on success.
    Result UpdateConfig(const mmc_meta_service_config_t &options);

    // Hot-reload the defrag eviction waste percent threshold independently of the evict watermarks.
    Result UpdateDefragEvictThreshold(uint16_t defragEvictThreshold);

    void Stop();

    Result BmRegister(uint32_t rank, std::vector<uint16_t> mediaType, std::vector<uint64_t> bm,
                      std::vector<uint64_t> capacity, std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList,
                      bool storageEnabled = false, const std::string &backendId = "");

    Result BmUnregister(uint32_t rank, uint16_t mediaType);

    Result ClearResource(uint32_t rank);

    Result ClearAllResources();

    const std::string &Name() const;

    const mmc_meta_service_config_t &Options() const;

    const MmcMetaMgrProxyPtr &GetMetaMgrProxy() const;

    bool IsConfigStoreReady() const;

    Result GetMetadata(const std::string &key, std::string &value, int64_t timeoutMs = 0);

    Result PutMetadata(const std::string &key, const std::string &value);

    Result DeleteMetadata(const std::string &key);

    void SetPublishActive(bool active);
    void SetPeriodicEvictActive(bool active);
    bool KvEventsEnabled() const;
    kv_event::KvEventStats GetKvEventStats() const;

    void OnBecomeLeader();
    void OnBecomeStandby();

private:
    void RegisterHaLeaderCallback();
    Result StartMetaNetServer();
    void StopMetaNetServer();
    std::string GetBackendIdForRank(uint32_t rank);
    Result BmUnregisterWithoutLock(uint32_t rank, uint16_t mediaType, bool waitForLease = true);
    void PublishClearedForRanks(const std::vector<uint32_t> &ranks);

private:
    MetaNetServerPtr metaNetServer_;
    MmcMetaMgrProxyPtr metaMgrProxy_;
    MMCMetaBackUpMgrPtr metaBackUpMgrPtr_;

    std::mutex mutex_;
    bool started_ = false;
    bool metaNetServerPending_{false};
    std::string metaServiceAddr_;
    std::string name_;
    mmc_meta_service_config_t options_;
    NetEngineOptions netOptions_;
    std::unordered_map<uint32_t, std::unordered_set<uint16_t>> rankMediaTypeMap_;
    std::mutex rankBackendIdMapLock_;
    std::unordered_map<uint32_t, std::string> rankBackendIdMap_;
    std::unordered_map<std::string, std::string> metadata_;
    ock::smem::StorePtr confStore_ = nullptr;
    MmcKvEventRuntime kvEvents_;
    bool kvEventsPublishActive_{false};
    std::atomic<bool> periodicEvictActive_{false};
    void StartMetricsReportTask();
    bool IsSsdAvailable(uint32_t rank) const;
    void OnAsyncFlushComplete(uint32_t rank, const std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobs);
};
inline const std::string &MmcMetaService::Name() const
{
    return name_;
}

inline const mmc_meta_service_config_t &MmcMetaService::Options() const
{
    return options_;
}

inline const MmcMetaMgrProxyPtr &MmcMetaService::GetMetaMgrProxy() const
{
    return metaMgrProxy_;
}

inline bool MmcMetaService::IsConfigStoreReady() const
{
    return confStore_ != nullptr;
}

using MmcMetaServiceDefaultPtr = MmcRef<MmcMetaService>;
} // namespace mmc
} // namespace ock

#endif // MEM_FABRIC_MMC_META_SERVICE_DEFAULT_H
