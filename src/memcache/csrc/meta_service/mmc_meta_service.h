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

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mmc_def.h"
#include "mmc_global_allocator.h"
#include "mmc_session_affinity.h"
#include "mmc_meta_net_server.h"
#include "mmc_meta_mgr_proxy.h"
#include "mmc_periodic_task.h"
#include "smem_config_store_api.h"

namespace ock {
namespace mmc {
class MmcMetaService : public MmcReferable {
    friend class SessionAffinityMetaTest;

public:
    explicit MmcMetaService(const std::string &name) : name_(name), options_{} {}

    Result Start(const mmc_meta_service_config_t &options);

    // Hot-reload meta service tunables (lease TTL, evict thresholds, rewarm watermark, prefetch)
    // without restart. Validates and pushes to MmcMetaMgrProxy; options_ is updated only on success.
    Result UpdateConfig(const mmc_meta_service_config_t &options);

    // Hot-reload the defrag eviction waste percent threshold independently of the evict watermarks.
    Result UpdateDefragEvictThreshold(uint16_t defragEvictThreshold);

    void Stop();

    // 注册一个内存贡献节点（LocalService/BM）：将其提供的各介质内存池（bm）纳入集群可分配空间，
    // 并登记 rank -> backendId 关联，供节点亲和分配（local_first）识别写者/内存节点拓扑。
    // 参数说明：
    //   rank          该 LocalService 进程的全局 rank id（内存提供者身份）
    //   mediaType     各内存池介质类型（HBM/DDR/SSD...），与 bm/capacity 一一对应
    //   bm            各介质内存池起始地址（base mem），长度与 mediaType 一致
    //   capacity      各介质内存池容量，长度与 mediaType 一致
    //   blobList      已存在的内存块列表（注册时随附，供元数据恢复）
    //   storageOptions 是否启用 SSD 存储池及其元数据分离模式
    //   backendId     节点的 backendId，通常取节点连接 IP/域名；理想情况下同机器的多个
    //                 LocalService share 同一 backendId。用途：1) 节点亲和分配按 backendId 维度
    //                 选择目标；2) kvevent key存入删除事件/广播。
    //   role          节点角色："writer"（写者，如 P，会有数据写入）/ "memory"（纯内存提供者，如 D，
    //                 只贡献内存不参与写入）。节点亲和分配时，写者的分布表按角色构建，
    //                 让写者均匀地把数据分流到内存节点上。
    Result BmRegister(uint32_t rank, std::vector<uint16_t> mediaType, std::vector<uint64_t> bm,
                      std::vector<uint64_t> capacity, std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList,
                      const StorageOptions &storageOptions = {}, const std::string &backendId = "",
                      const std::string &nodeLabel = "", const std::string &role = "",
                      const SessionRebuildHints &sessionIds = {});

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

    // kv_event 开关：HA 切主/切备时由本对象转发给 MetaManager（standby 期间不广播）
    void SetPublishActive(bool active);
    void SetPeriodicEvictActive(bool active);

    void OnBecomeLeader();
    void OnBecomeStandby();

    void PrepareAllocationOptions(AllocOptions &options, uint32_t callerRank);
    void PrepareBatchAllocationOptions(std::vector<AllocOptions> &options, uint32_t callerRank);

private:
    Result LoadRankBackup(uint32_t rank, const StorageOptions &storageOptions,
                          std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList);

    Result ApplyStartupOptions(const mmc_meta_service_config_t &options);
    Result StartMetaManager();
    Result StartBackupManager();
    Result StartConfigStore();
    void StartPeriodicEviction();
    void ActivateRegisteredRank(uint32_t rank, const std::vector<uint16_t> &mediaTypes, size_t rebuildSize);

    struct SessionAffinityMediaTopology {
        std::vector<std::string> backendIds;
        std::vector<std::vector<uint32_t>> ranks;
        size_t rankCount{0};
    };

    struct SessionAffinityTopology {
        std::array<SessionAffinityMediaTopology, MEDIA_SSD> media;
        uint16_t defaultMedia{MEDIA_NONE};
    };

    using SessionAffinityTopologyPtr = std::shared_ptr<const SessionAffinityTopology>;
    using SessionAffinityMediaGroups = std::unordered_map<std::string, std::vector<AllocOptions *>>; // key: session ID
    using SessionAffinityBatchGroups = std::array<SessionAffinityMediaGroups, MEDIA_SSD>;

    Result ExpandSessionAffinityRanks(AllocOptions &options);
    void GroupBatchAllocationOptions(std::vector<AllocOptions> &options, uint32_t callerRank, uint16_t defaultMedia,
                                     SessionAffinityBatchGroups &groups);
    void PrepareSessionAffinityGroups(const SessionAffinityMediaGroups &groups,
                                      const SessionAffinityMediaTopology &nodes, uint16_t media);
    Result BuildSessionAffinityOrder(const std::string &sessionId, const SessionAffinityMediaTopology &nodes,
                                     std::vector<NodeScore> &order);
    Result BuildSessionAffinityOptions(AllocOptions &options, const SessionAffinityMediaTopology &nodes,
                                       uint16_t media);
    void FillSessionAffinityOptions(AllocOptions &options, const SessionAffinityMediaTopology &nodes,
                                    const std::vector<NodeScore> &order, uint16_t media);
    void GroupSessionAffinityRanks(const std::vector<MmcLocation> &locations,
                                   std::map<std::string, std::vector<uint32_t>> &nodeRanks);
    bool BuildSessionAffinityMediaTopology(uint16_t media, SessionAffinityMediaTopology &nodes);
    std::shared_ptr<SessionAffinityTopology> BuildSessionAffinityTopology();
    void LogSessionAffinityTopology(const SessionAffinityTopology &topology) const;
    void RebuildSessionAffinityTopology();
    void RegisterHaLeaderCallback();
    Result StartMetaNetServer();
    void StopMetaNetServer();
    Result BmUnregisterWithoutLock(uint32_t rank, uint16_t mediaType, bool deadRank = false);
    // rank 已无任何介质时清掉 MetaManager 里的 rank registry（含 0G 纯 client rank）
    void EraseRankRegistryIfEmpty(uint32_t rank);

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
    SessionAffinityTopologyPtr sessionAffinityTopology_; // backendId → ranks
    std::unordered_map<std::string, std::string> metadata_;
    ock::smem::StorePtr confStore_ = nullptr;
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
