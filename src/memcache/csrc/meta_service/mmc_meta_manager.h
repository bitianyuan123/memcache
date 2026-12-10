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
#ifndef MEM_FABRIC_MMC_META_MANAGER_H
#define MEM_FABRIC_MMC_META_MANAGER_H

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <list>
#include <map>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "mmc_locality_distribution.h"
#include "mmc_defrag_evict.h"
#include "mmc_global_allocator.h"
#include "mmc_types.h"
#include "mmc_mem_obj_meta.h"
#include "mmc_meta_container.h"
#include "mmc_meta_backup_mgr.h"
#include "mmc_meta_net_server.h"
#include "mmc_rank_blob_index.h"
#include "mmc_thread_pool.h"
#include "kv_event/mmc_kv_event_runtime.h"

namespace ock {
namespace mmc {
struct BatchStorageStatRequest;

/**
 * @brief drain 统计
 *
 *        口径分两级：
 *        - key 级（totalKeys / successfulKeys / evictedKeys / skippedKeys / failedKeys / oomKeys）：
 *          统计对象是"计划迁移的 key"（源 rank 上有 HBM/DRAM 副本的 key，不含只有 SSD 副本的 key），
 *          结果字段构成一次划分：successful + evicted + skipped + failed + oom + cancelled == totalKeys。
 *          一个 key 有多份源副本时，任一副本出现更严重的结果就按最严重的一类计一次
 *          （严重度：cancelled > oom > failed > skipped > evicted > successful）。
 *        - blob 级（totalBlobs / movedBlobs / movedBytes）：统计对象是"要搬的 blob"，
 *          即 key 在源 rank 上的 HBM/DRAM 副本；一次迁移操作（一个 task）只搬一个 blob。
 *          因此 totalBlobs = Σ_keys(该 key 在源 rank 上的 HBM/DRAM 副本数)，
 *          且 movedBlobs ≤ totalBlobs（差额 = 失败/跳过/未执行的 blob，key 级已给出归类）。
 *
 *        字段按"何时可读"分组：控制参数（cancelRequested/status）随时可读；快照类
 *        （totalKeys/totalBlobs）在快照后固定；实时类（movedBlobs/movedBytes）由 worker
 *        并发累加，迁移中即可读；结束类（successful/skipped/failed/oom/cancelled）在 worker 全部
 *        退出后一次性汇总，迁移过程中恒为 0。各字段都是 atomic，跨线程读取安全。
 */
struct MmcDrainStats {
    /* cancel 请求标志（控制参数）：worker 在 blob 边界检查到后提前退出；只停后续迁移，不回滚已完成的 */
    std::atomic<bool> cancelRequested{false};

    /* drain 任务标识（uuid）：SubmitDrain 生成后透传，query 用它精确查询；同一对象内只读 */
    std::string id;

    /* drain 生命周期状态（控制参数）：submit 后为 SUBMITTED，迁移流程结束置 DONE/FAILED/CANCELLED */
    enum DrainStatus : uint8_t {
        SUBMITTED = 0, /* 已提交，迁移进行中 */
        DONE = 1,      /* 迁移流程正常结束（可能含 oom/failed 的 key） */
        FAILED = 2,    /* 整体无法执行（参数非法、无可用目标等） */
        CANCELLED = 3, /* 收到 cancel 请求后提前停止，已迁移的数据不回滚 */
    };
    std::atomic<DrainStatus> status{SUBMITTED};

    /* ---- 快照后即确定（迁移开始后不再变化） ---- */
    std::atomic<uint64_t> totalKeys{0}; /* 计划迁移的 key 数（src rank 上有 HBM/DRAM 副本，不含 SSD） */
    std::atomic<uint64_t> totalBlobs{0}; /* 计划搬迁的 blob 数（各 key 在源 rank 上的 HBM/DRAM 副本数之和） */

    /* ---- 实时累加（worker 并发更新，迁移过程中即可读到进度） ---- */
    std::atomic<uint64_t> movedBlobs{0}; /* 已成功搬迁的 blob 数：一个 task 只搬一个 blob */
    std::atomic<uint64_t> movedBytes{0}; /* 已成功迁移的字节数 */

    /* ---- 结束时一次性收集（worker 全部 join 后由主线程汇总，迁移过程中恒为 0） ---- */
    std::atomic<uint64_t> successfulKeys{0}; /* 源上的副本已全部迁到目标、且目标副本可读 */
    std::atomic<uint64_t> evictedKeys{0};    /* 原本迁移成功，随后被本任务的 OOM 重试整键淘汰 */
    std::atomic<uint64_t> skippedKeys{0}; /* 计划迁移但合理放弃：迁移时 key 在源侧已找不到（被删除/后台清掉） */
    std::atomic<uint64_t> failedKeys{0};    /* 迁移失败（-3016 之外的原因，例如拷贝 RPC 失败） */
    std::atomic<uint64_t> cancelledKeys{0}; /* 被取消的 key 数 */
    std::atomic<uint64_t> oomKeys{0};       /* 目标空间不足(-3016)、换目标重试耗尽后仍失败 */

    void Reset()
    {
        for (auto *field : {&totalKeys, &successfulKeys, &evictedKeys, &skippedKeys, &failedKeys, &oomKeys,
                            &cancelledKeys, &totalBlobs, &movedBlobs, &movedBytes}) {
            field->store(0, std::memory_order_relaxed);
        }
        status.store(SUBMITTED, std::memory_order_relaxed);
        cancelRequested.store(false, std::memory_order_relaxed);
    }
};

constexpr int METAMGR_POOL_BASE = 16;
constexpr int REWARM_POOL_BASE = 32;
constexpr int REMOVE_POOL_BASE = 16;
constexpr size_t DRAIN_POOL_BASE = 16;

// LocalService 注册进 MetaManager 后的 rank 描述。所有 "这个 rank 是什么" 的追踪都收敛在这里：
// node_label（drain 选源）、backend_id（kv_event 上报）、介质集合、是否启用 SSD。
// 后续新增字段只改结构体，不动调用点。
struct MmcRankInfo {
    uint32_t rank{0};
    std::string nodeLabel;                   // 空 = 未配置，不参与 label 匹配
    std::string backendId;                   // kv_event 上报 + local_first 选目标键
    std::string role;                        // "writer"(P) / "memory"(D)，local_first 用
    std::unordered_set<uint16_t> mediaTypes; // 空 = 0G 纯 client rank
    bool storageEnabled{false};
};

struct MmcMemMetaDesc {
    uint16_t prot_{0};
    uint8_t priority_{0};
    uint8_t numBlobs_{0};
    uint8_t fileSlot{0};
    bool ssdRouteUnavailable{false};
    uint64_t size_{0};
    std::vector<MmcMemBlobDesc> blobs_;

    MmcMemMetaDesc() = default;
    MmcMemMetaDesc(const uint16_t &prot, const uint8_t &priority, const uint8_t &numBlobs, const uint64_t &size)
        : prot_(prot), priority_(priority), numBlobs_(numBlobs), size_(size)
    {}

    MmcMemMetaDesc(const uint16_t &prot, const uint8_t &priority, const uint8_t &numBlobs, const uint64_t &size,
                   const std::vector<MmcMemBlobPtr> &blobs)
        : prot_(prot), priority_(priority), numBlobs_(numBlobs), size_(size)
    {
        for (const auto &blob : blobs) {
            AddBlob(blob);
        }
    }

    void AddBlob(const MmcMemBlobPtr &blob)
    {
        blobs_.push_back(blob->GetDesc());
    }

    void AddBlobs(const std::vector<MmcMemBlobPtr> &blobs)
    {
        for (const auto &blob : blobs) {
            AddBlob(blob);
        }
    }

    void FillFrom(const MmcMemObjMetaPtr &memObj, const MmcMemBlobPtr &blob)
    {
        prot_ = memObj->Prot();
        priority_ = memObj->Priority();
        size_ = memObj->Size();
        blobs_.clear();
        blobs_.push_back(blob->GetDesc());
        numBlobs_ = static_cast<uint8_t>(blobs_.size());
    }

    uint16_t Prot()
    {
        return prot_;
    };

    uint8_t Priority()
    {
        return priority_;
    };

    uint8_t NumBlobs()
    {
        return numBlobs_;
    };

    uint64_t Size()
    {
        return size_;
    };

    void FillFromMeta(const MmcMemObjMetaPtr &memObj, std::vector<MmcMemBlobDesc> blobDescs)
    {
        prot_ = memObj->Prot();
        priority_ = memObj->Priority();
        size_ = memObj->Size();
        numBlobs_ = static_cast<uint8_t>(blobDescs.size());
        blobs_ = std::move(blobDescs);
    }
};

struct MmcMetaExtConfig {
    bool prefetchEnabled = false;
    uint64_t pendingWaitTimeoutMs = 300U;
    // kv_event 配置由 MetaService 从 meta 配置构建后传入，manager 不再依赖 mmc_meta_service_config_t。
    kv_event::KvEventConfig kvEventConfig{};
    bool haEnable{false};
};

struct GetByRankContext {
    const std::vector<std::string> &keys;
    std::vector<MmcMemMetaDesc> &objMetas;
    uint32_t opRankId;
    uint32_t opSeq;
    uint16_t targetMediaType = MEDIA_NONE;
    uint8_t slot{0};
    std::vector<MmcMemObjMetaPtr> objs;                 // 原始下标对应的 key 粒度元数据。
    std::map<uint32_t, std::vector<size_t>> rankGroups; // 按执行 rank 分组的回温 key 下标。
    std::vector<size_t> pendingWaitList;                // 等待其他请求完成回温的 key 下标。
    std::vector<size_t> deferredLockList; // 待统一申请读租约的内存和 SSD 直读命中项下标。

    // 以下字段仅用于 SSD 元数据分离模式下的存储查询和 SSD-only key 回温。
    std::vector<StorageObjectInfo> storageInfos;
    std::vector<uint64_t> sizes;        // 已查询的 value size；为空时查询 SSD。
    std::vector<size_t> missingIndexes; // Meta 缺失 key 的原始下标。

    /**
     * @brief 初始化批量查询上下文，并从操作标识解析 rank 和序列号
     * @param keyList          [in] 原始请求 key
     * @param id               [in] 操作标识
     * @param metas            [out] 每个 key 的 Blob 元数据
     * @param storageSizes     [in] 可选的存储 value size
     */
    GetByRankContext(const std::vector<std::string> &keyList, uint64_t id, std::vector<MmcMemMetaDesc> &metas,
                     const std::vector<uint64_t> &storageSizes)
        : keys(keyList), objMetas(metas), opRankId(GetRankIdByOperateId(id)), opSeq(GetSequenceByOperateId(id)),
          objs(keyList.size()), sizes(storageSizes)
    {}
};

struct RewarmGroupContext {
    uint32_t opRankId;
    uint32_t opSeq;
    const std::vector<std::string> &keys;
    const std::vector<MmcMemObjMetaPtr> &objs;
    std::vector<MmcMemMetaDesc> &objMetas;
};

struct BatchRpcData {
    std::vector<std::string> keys;
    std::vector<MmcMemBlobDesc> srcBlobs;
    std::vector<MmcMemBlobDesc> dstBlobs;
    std::vector<size_t> groupIndices;
};

struct RewarmCtx {
    uint32_t opRankId = 0;
    uint32_t opSeq = 0;
    MediaType srcMedia = MEDIA_NONE;
    MediaType dstMedia = MEDIA_NONE;
};

/* drain 的 key 级结果：数值越大越严重；一个 key 有多份源副本时取最严重的一档 */
enum DrainKeyOutcome : uint8_t {
    DRAIN_KEY_PLANNED = 0,
    DRAIN_KEY_SUCCESS,   /* 源副本已全部迁到目标且目标副本可读 */
    DRAIN_KEY_EVICTED,   /* 迁移成功后整个 key 被本任务的重试淘汰 */
    DRAIN_KEY_SKIPPED,   /* 计划迁移但合理放弃：迁移时 key 在源侧已找不到 */
    DRAIN_KEY_FAILED,    /* 迁移失败（-3016 之外的原因） */
    DRAIN_KEY_OOM,       /* 目标空间不足(-3016)、换目标重试耗尽 */
    DRAIN_KEY_CANCELLED, /* 被取消的 key */
};

struct DrainBlobTask {
    std::string key;
    MmcLocation src;
    uint64_t size{0};
    uint32_t keyIdx{0}; /* 归属 key 在 matched 里的下标，用于汇总 key 级统计 */
    DrainKeyOutcome outcome{DRAIN_KEY_PLANNED};
};

using DrainTargetsByMedia = std::map<uint16_t, std::vector<uint32_t>>;

struct DrainEvictionResult {
    std::unordered_set<std::string> removedKeys; // 本轮实际从容器删除的 key；释放部分副本时不计入。
    size_t keys{0};
    uint64_t bytes{0};

    void RecordRelease(const std::string &key, uint64_t releasedBytes, bool keyRemoved)
    {
        ++keys;
        bytes += releasedBytes;
        if (keyRemoved) {
            removedKeys.insert(key);
        }
    }
};

class MmcMetaManager : public MmcReferable {
    friend class TestMmcMetaManager;
    friend class SessionAffinityMetaTest;
    friend class TestRankBlobIndexFallback;

public:
    std::vector<MmcLocation> GetAllocationLocations(uint16_t media)
    {
        const auto type =
            media == MEDIA_NONE ? globalAllocator_->GetTopLayerMediumType() : static_cast<MediaType>(media);
        return globalAllocator_->GetMediaLocations(type);
    }

    explicit MmcMetaManager(uint64_t defaultTtl, uint16_t evictThresholdHigh, uint16_t evictThresholdLow,
                            const MmcMetaExtConfig &extConfig = {}, uint32_t evictYieldInterval = 0,
                            uint32_t evictYieldDurationUs = 100,
                            uint32_t lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT,
                            MetaLruType lruType = MetaLruType::LRU,
                            uint32_t rankCapacity = MMC_DEFAULT_META_RANK_CAPACITY)
        : defaultTtlMs_(defaultTtl == 0 ? MMC_DATA_TTL_MS : defaultTtl),
          evictThresholds_(PackEvictThresholds(evictThresholdHigh, evictThresholdLow)), extConfig_(extConfig),
          evictYieldInterval_(evictYieldInterval), evictYieldDurationUs_(evictYieldDurationUs),
          lruShardCount_(lruShardCount), lruType_(lruType), rankCapacity_(rankCapacity)
    {}
    // evictYieldInterval: number of evicted objects between yields (0=disabled, default=0)
    // evictYieldDurationUs: sleep duration per yield in microseconds (default=100us)

    ~MmcMetaManager() override
    {
        Stop();
    }

    // Hot-reload lease TTL and evict high/low watermark without restart. Only applied when
    // the values actually differ. Validation mirrors MmcMetaService::Start. Returns
    // MMC_INVALID_PARAM and keeps current values on failure.
    Result UpdateConfig(uint64_t leaseTtlMs, uint16_t evictThresholdHigh, uint16_t evictThresholdLow);

    // Hot-reload the defrag eviction waste percent threshold independently of the evict watermarks.
    // Returns MMC_INVALID_PARAM and keeps the current value on failure.
    Result UpdateDefragEvictThreshold(uint16_t defragEvictThreshold);

    Result Start()
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (started_) {
            MMC_LOG_TRACE("MmcMetaMgrProxyDefault already started");
            return MMC_OK;
        }
        globalAllocator_ = MmcMakeRef<MmcGlobalAllocator>(rankCapacity_);
        MMC_ASSERT_LOG_AND_RETURN(globalAllocator_ != nullptr, "globalAllocator_ is nullptr", MMC_MALLOC_FAILED);
        blobIndex_.SetRankStoppedFn([this](uint32_t rank) { return globalAllocator_->IsUnavailable(rank); });
        auto GetTypeFunc = [](const MmcMemObjMetaPtr &objMeta) -> MediaType { return objMeta->GetBlobType(); };
        metaContainer_ =
            MmcMetaContainerFactory<std::string_view, MmcMemObjMetaPtr>::Create(lruType_, GetTypeFunc, lruShardCount_);
        MMC_ASSERT_LOG_AND_RETURN(metaContainer_ != nullptr, "metaContainer_ is nullptr", MMC_MALLOC_FAILED);
        threadPool_ = MmcMakeRef<MmcThreadPool>("metamgr_pool", METAMGR_POOL_BASE);
        MMC_ASSERT_LOG_AND_RETURN(threadPool_ != nullptr, "threadPool_ is nullptr", MMC_MALLOC_FAILED);
        MMC_RETURN_ERROR(threadPool_->Start(), "thread pool start failed");
        drainThreadPool_ = MmcMakeRef<MmcThreadPool>("drain_pool", DRAIN_POOL_BASE);
        MMC_ASSERT_LOG_AND_RETURN(drainThreadPool_ != nullptr, "drainThreadPool_ is nullptr", MMC_MALLOC_FAILED);
        MMC_RETURN_ERROR(drainThreadPool_->Start(), "drain thread pool start failed");
        rewarmThreadPool_ = MmcMakeRef<MmcThreadPool>("rewarm_pool", REWARM_POOL_BASE);
        MMC_ASSERT_LOG_AND_RETURN(rewarmThreadPool_ != nullptr, "rewarmThreadPool_ is nullptr", MMC_MALLOC_FAILED);
        MMC_RETURN_ERROR(rewarmThreadPool_->Start(), "rewarm thread pool start failed");
        // Dedicated pool for evicting keys that still have active read leases (useClient non-empty).
        // FreeBlobs on such keys blocks in LeaseWait until lease timeout; isolating them avoids
        // starving the metamgr_pool used by Alloc/Get/Update/RPC paths.
        removeThreadPool_ = MmcMakeRef<MmcThreadPool>("remove_pool", REMOVE_POOL_BASE);
        MMC_ASSERT_LOG_AND_RETURN(removeThreadPool_ != nullptr, "removeThreadPool_ is nullptr", MMC_MALLOC_FAILED);
        MMC_RETURN_ERROR(removeThreadPool_->Start(), "remove thread pool start failed");
        // shard 级并行操作（EraseIf / IterateIf）共用的线程池：与 shard 数量对齐，
        // 上限 kShardLruPoolMax（可按需调整）。断链清理会一次锁住全部 shard，
        // 线程数与 shard 数一致时收益最大。
        constexpr uint32_t kShardLruPoolMax = 32;
        shardLruThreadPool_ =
            MmcMakeRef<MmcThreadPool>("ShardLruPool", std::min<uint32_t>(lruShardCount_, kShardLruPoolMax));
        MMC_ASSERT_LOG_AND_RETURN(shardLruThreadPool_ != nullptr, "shardLruThreadPool_ is nullptr", MMC_MALLOC_FAILED);
        MMC_RETURN_ERROR(shardLruThreadPool_->Start(), "shardlru thread pool start failed");
        metaContainer_->SetShardLruPool(shardLruThreadPool_);
        // P4: 注册 FreeBlobs 的 SSD 预释放回调，在释放 SSD blob 前通过 RPC 删除远端数据
        MmcMemBlob::ssdPreFreeHandler_ = [this](const std::string &key, const MmcMemBlobDesc &desc) {
            threadPool_->Enqueue([this, key, desc]() {
                Result ret = BlobDeleteRpc(key, desc);
                if (ret != MMC_OK) {
                    MMC_LOG_WARN("Unable to BlobDeleteRpc for key: " << key << ", rank: " << desc.rank_
                                                                     << ", ret: " << ret);
                }
            });
        };
        // kv_event 在 manager 内部启动：backend_id 由本对象的 rank registry 回答，
        // 不再需要 MetaService 注入回调。
        kvEvents_.Start(extConfig_.kvEventConfig, extConfig_.haEnable,
                        [this](uint32_t rank) { return GetBackendId(rank); });
        {
            std::lock_guard<std::mutex> statsGuard(drainStatsMutex_);
            acceptingDrainJobs_ = true;
        }
        started_ = true;
        return MMC_OK;
    }

    void Stop()
    {
        std::lock_guard<std::mutex> guard(mutex_);
        if (!started_) {
            return;
        }
        {
            std::lock_guard<std::mutex> statsGuard(drainStatsMutex_);
            acceptingDrainJobs_ = false;
            for (const auto &stats : drainStats_) {
                if (stats->status.load() == MmcDrainStats::SUBMITTED) {
                    stats->cancelRequested.store(true);
                }
            }
        }
        // 先等协调任务完成，它们仍需使用 drain pool；全部 worker 退出后再销毁迁移池。
        threadPool_->Destroy();
        drainThreadPool_->Destroy();
        // 先断开容器对线程池的引用，再销毁线程池：避免停止阶段的 EraseIf 走并行分支拿无效 future
        if (metaContainer_ != nullptr) {
            metaContainer_->SetShardLruPool(nullptr);
        }
        shardLruThreadPool_->Destroy();
        rewarmThreadPool_->Destroy();
        removeThreadPool_->Destroy();
        MmcMemBlob::ssdPreFreeHandler_ = nullptr;
        // 停机后容器析构只释放容器自身对 meta 的引用，索引链上 blob 持有的 owner 强引用若不归还，
        // meta 与其 blobs_ 会形成引用环永不析构。这里先清空索引（Unhook 归 owner 引用），
        // 后续容器/meta 按正常引用计数析构；只拆链不摘 blobs_，不涉及分配器空间归还。
        blobIndex_.Clear();
        // 事件通道最后关：先对所有已注册 rank 发 cleared，再用写锁等掉在途广播，最后销毁 runtime
        PublishClearedForAllRanks();
        {
            std::unique_lock<std::shared_mutex> kvGuard(kvEventMutex_);
            kvEvents_.Shutdown();
        }
        started_ = false;
        MMC_LOG_TRACE("Stop MmcMetaManager");
    }

    /**
     * @brief Get the meta object and extend the lease
     * @param key          [in] key of the meta object
     * @param objMeta      [out] the meta object obtained
     */
    Result Get(const std::string &key, uint64_t operateId, MmcBlobFilterPtr filterPtr, MmcMemMetaDesc &objMeta);

    /**
     * @brief Alloc the global memory space and create the meta object
     * @param key          [in] key of the meta object
     * @param metaInfo     [out] the meta object created
     */
    Result Alloc(const std::string &key, const AllocOptions &allocOpt, uint64_t operateId, uint64_t leaseTtlMs,
                 MmcMemMetaDesc &objMeta);

    /**
     * @brief Batch get with Meta classification and rewarm grouped by execution rank
     * @param keys         [in] keys of the meta objects
     * @param operateId    [in] operate id
     * @param objMetas     [out] meta descriptors per key
     * @param sizes        [in] optional sizes already returned by storage stat
     * @param attachReadLease [in] whether to hold a DRAM read lease for the caller
     */
    Result GetByRank(const std::vector<std::string> &keys, uint64_t operateId, std::vector<MmcMemMetaDesc> &objMetas,
                     const std::vector<uint64_t> &sizes = {}, bool attachReadLease = true,
                     uint16_t targetMediaType = MEDIA_NONE, uint8_t readerSlot = 0);

    /**
     * @brief Update the state
     * @param req          [in] update state request
     */
    Result UpdateState(const std::string &key, const MmcLocation &loc, const BlobActionResult &actRet,
                       uint64_t operateId);

    // Remove 的实际执行结果，供 REST 等调用方按真实行为统计，而不是按请求标志猜测
    enum class RemoveOutcome {
        kRemoved = 0, // 已真实释放内存层（含 KEEP_SSD 仅释放内存层、SSD-only 退化为全量删除）
        kMarkedLazy = 1, // 仅标记为优先淘汰，数据仍可访问
        kNoop = 2        // 未产生实际释放：key 已在目标层（如 SSD-only key 上再次请求 KEEP_SSD）
    };

    /**
     * @brief remove the meta object
     * @param key          [in] key of the to-be-removed meta object
     * @param flags        [in] MMC_REMOVE_FLAG_* 组合
     * @param outcome      [out] 实际执行结果，可为 nullptr
     */
    Result Remove(const std::string &key, uint32_t flags = 0, RemoveOutcome *outcome = nullptr);

    /**
     * @brief remove all the keys
     */
    Result RemoveAll();

    /**
     * @brief unmount new mem pool contributor
     * @param loc               [in] location of the new mem pool contributor
     * @param localMemInitInfo  [in] info of the new mem pool contributor
     * @param blobList          [in] if not empty, the allocator will be rebuild from blobList
     */
    Result Mount(const MmcLocation &loc, const MmcLocalMemlInitInfo &localMemInitInfo,
                 std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList, bool enableMaxValueMode = false,
                 const SessionRebuildHints &sessionIds = {});

    Result Mount(const std::vector<MmcLocation> &locs, const std::vector<MmcLocalMemlInitInfo> &localMemInitInfos,
                 std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList, const StorageOptions &storageOptions,
                 bool enableMaxValueMode = false, const SessionRebuildHints &sessionIds = {});

    /**
     * @brief unmount the mempool contributor at given location
     * @param loc          [in] location of the mem pool contributor to be unmounted
     */
    Result Unmount(const MmcLocation &loc, bool deadRank = false);

    /**
     * @brief Clean SSD blobs of a rank from the meta container
     * @param rank [in] rank whose SSD blobs should be removed
     * @param deadRank [in] skip lease waits when cleaning up a disconnected rank
     */
    Result CleanSsdBlobs(uint32_t rank, bool deadRank = false);

    /**
     * @brief Get all segment info: rank, medium, size, used size...
     */
    nlohmann::json GetAllSegmentInfo() const;

    /**
     * @brief 对账容器侧 blob 总数与反向索引侧 blob 总数。
     * 两者瞬时差异可来自"已入容器但尚未完成发布补挂链"的短暂窗口（容器侧计数略高；
     * 在途创建对象不挂链，不再产生索引侧多计），
     * 静默状态下应相等；持续偏差说明 AddBlob/DetachBlobs 统一出入口漏挂/漏摘，须告警定位。
     * @return {容器侧 blob 总数, 索引侧 blob 总数}
     */
    std::pair<uint64_t, uint64_t> AuditRankBlobIndex();

    /**
     * @brief Prefetch keys from SSD to DRAM.
     * @param keys          [in] keys of the meta objects to be prefetched
     * @param srcMedia      [in] source media type, default MEDIA_SSD (reserved)
     * @param dstMedia      [in] destination media type, default MEDIA_DRAM (reserved)
     * @param flags         [in] reserved, not used yet
     */
    Result PrefetchKeys(const std::vector<std::string> &keys, MediaType srcMedia = MediaType::MEDIA_SSD,
                        MediaType dstMedia = MediaType::MEDIA_DRAM, uint32_t flags = 0);

    /**
     * @brief Prefetch keys from SSD to DRAM.
     * @param keys             [in] keys to prefetch
     * @param sizes            [in] storage value sizes aligned with keys
     */
    Result AsyncPrefetchKeys(const std::vector<std::string> &keys, const std::vector<uint64_t> &sizes = {},
                             const std::vector<StorageObjectInfo> &storageInfos = {});

    /**
     * @brief Prefetch a single key from SSD to DRAM.
     * @param key           [in] key of the meta object to be prefetched
     */
    Result PrefetchKey(const std::string &key)
    {
        return PrefetchKeys({key});
    }

    /**
     * @brief Evict keys from src media to dst media.
     *        Currently only supports DRAM to SSD, other combos are not supported yet.
     *        When SSD is unavailable or DRAM usage is above the rewarm watermark,
     *        the DRAM blob is removed directly.
     * @param keys          [in] keys of the meta objects to be evicted
     * @param srcMedia      [in] source media type, default MEDIA_DRAM (reserved)
     * @param dstMedia      [in] destination media type, default MEDIA_SSD (reserved)
     * @param flags         [in] reserved, not used yet
     */
    Result EvictKeys(std::vector<std::string> keys, MediaType srcMedia = MediaType::MEDIA_DRAM,
                     MediaType dstMedia = MediaType::MEDIA_SSD, uint32_t flags = 0);

    /**
     * @brief Evict a single key from DRAM to SSD.
     * @param key           [in] key of the meta object to be evicted
     */
    Result EvictKey(const std::string &key)
    {
        return EvictKeys({key});
    }

    /**
     * @brief Check if a meta object (key) is in memory
     * @param key          [in] key of the meta object
     */
    Result ExistKey(const std::string &key);
    /**
     * @brief Batch exist check; prefetch SSD-resident keys via aggregated rewarm
     * @param keys          [in] keys of the meta objects
     * @param results       [out] per-key exist results; MMC_OK if exist, MMC_UNMATCHED_KEY otherwise
     */
    Result BatchExist(const std::vector<std::string> &keys, std::vector<Result> &results);

    Result PromoteKey(const std::string &key);

    /**
     * @brief Rewarm blob from SSD to DRAM (P5: SSD→DRAM回温)
     * @param key           [in] key of the meta object
     * @param objMeta       [in] meta object (already looked up, lock held)
     */
    Result RewarmBlob(const std::string &key, const MmcMemObjMetaPtr &objMeta, std::unique_lock<std::mutex> &guard,
                      const MmcMemBlobDesc &srcDesc, MediaType dstMediaType, MmcMemBlobPtr &dstBlob);

    Result RewarmAllocBlob(const std::string &key, const MmcMemBlobDesc &srcDesc, MediaType dstMediaType,
                           const MmcMemObjMetaPtr &objMeta, MmcMemBlobPtr &outBlob, MmcMemBlobDesc &outDesc);
    void RewarmFinalize(const std::string &key, const MmcMemBlobPtr &blob, MediaType dstMediaType, uint32_t srcRank);

    /**
      * @brief Get blob query info with key
      * @param key            [in] key of the meta object
      * @param operateId      [in] operateId of the meta object
      * @param flags          [int] the flags of query operation
      * @param queryInfo      [out] the query info of the meta object
      */
    Result Query(const std::string &key, uint64_t operateId, uint32_t flags, MemObjQueryInfo &queryInfo);

    /**
      * @brief Add a read lease for a readable single-blob key and fill query info
      * @param key            [in] key of the meta object
      * @param operateId      [in] operateId of the lease
      * @param leaseTtlMs     [in] lease time to add, in milliseconds. If 0, use configured default TTL
      * @param queryInfo      [out] the query info of the meta object
      */
    Result AddLease(const std::string &key, uint64_t operateId, uint64_t leaseTtlMs, MemObjQueryInfo &queryInfo);

    /**
      * @brief Remove a read lease for a readable single-blob key
      * @param key            [in] key of the meta object
      * @param operateId      [in] operateId of the lease
      */
    Result RemoveLease(const std::string &key, uint64_t operateId);

    /**
     * @brief Get all keys
     * @param keys           [out] vector to store all keys
     */
    Result GetAllKeys(std::vector<std::string> &keys);

    /**
     * @brief Get the number of keys
     * @param count          [out] number of keys
     */
    Result GetKeyCount(size_t &count);

    /**
     * @brief check and evict meta objects
     */
    void CheckAndEvict(MediaType media, uint64_t wantAllocSize);

    /**
     * @brief 碎片整理式异步淘汰（周期任务入口，紧随 CheckAndEvict 之后执行）：
     *        1. 投递异步任务前同步检测所有 (media, loc)，收集碎片化地址空间
     *           （多段空闲且最大连续空闲块不足 1000MB，大块 put 无法直接满足）
     *        2. 容器读锁内全量构建 blob 与 gva 的关系（冷 key 拷贝池 + (gva, keyIdx) 索引）
     *        3. 索引与分配器 addressTree 记录的空闲地址段归并扫描，构造全量段图
     *        4. 窗口贪心选出段图上地址连续最长的冷 key 序列（LRU 尾部 20%）
     *        5. 对这些 key 进行异步释放，与相邻空闲段合并出更大的连续空闲块
     *        无碎片化地址空间时不投递异步任务
     */
    void DefragEvict();

    /**
     * @brief 同步碎片检测：逐介质枚举已挂载 location，按（总空闲, 最大连续空闲块）
     *        O(1) 判断碎片化（多段空闲且最大连续空闲块不足 1000MB），
     *        收集需整理的地址空间
     * @return (media, 碎片化 loc 列表) 按介质分组，无碎片时为空
     */
    std::vector<std::pair<MediaType, std::vector<MmcLocation>>> DetectDefragLocs();

    bool IsEvictRunning() const noexcept
    {
        return evictCheck_.load(std::memory_order_relaxed);
    }

    inline uint64_t Ttl()
    {
        return defaultTtlMs_.load(std::memory_order_relaxed);
    }

    std::vector<std::pair<uint16_t, uint16_t>> GetEvictWatermark() const
    {
        // Use one snapshot for the high/low pair and all memory media in this eviction check.
        const auto thresholds = evictThresholds_.load(std::memory_order_relaxed);
        const std::pair<uint16_t, uint16_t> watermark{static_cast<uint16_t>(thresholds >> kEvictThresholdShift),
                                                      static_cast<uint16_t>(thresholds)};
        std::vector<std::pair<uint16_t, uint16_t>> result(MEDIA_NONE);
        for (int i = 0; i < MEDIA_NONE; i++) {
            if (i == MEDIA_SSD) {
                continue;
            }
            result[i] = watermark;
        }
        return result;
    }

    /**
     * @brief copy blob to loc
     */
    Result ReplicateBlob(const std::string &key, const MmcLocation &loc);

    /**
     * @brief Copy a blob to the destination and release the source replicas.
     * @param updateLru Update LRU membership and position. Pass false for same-media relocation.
     */
    Result MoveBlob(const std::string &key, const MmcLocation &src, const MmcLocation &dst, bool updateLru = true);

    /**
     * @brief 同步执行 drain，冻结源 rank 并迁移快照中的副本。
     * @param dstRanks    [in] 目标 rank 列表，为空时按介质自动选择可用 rank
     * @param srcRanks    [in] 待排空的源 rank 列表
     * @param concurrency [in] 请求的迁移并发度，0 按 1 处理
     * @param stats       [in,out] 本次任务的非空统计对象，读取取消标记并更新状态和计数
     * @return 任务结束或取消返回 MMC_OK，各 key 的迁移结果见 stats。参数或资源异常返回错误码
     */
    Result Drain(const std::vector<uint32_t> &dstRanks, const std::vector<uint32_t> &srcRanks, uint32_t concurrency,
                 const std::shared_ptr<MmcDrainStats> &stats);

    /**
     * @brief 提交一次异步 drain：提交到 manager 的线程池，立即返回。
     *        统计在提交时登记，调用方通过 GetDrainStats() 轮询状态与计数。
     * @param dstRanks    [in] 目标 rank 列表，空表示自动选择
     * @param srcRanks    [in] 源 rank 列表（迁移开始时被标记为 draining）
     * @param concurrency [in] 内部迁移并发度，0 视作 1
     * @param drainId     [out] 本次任务 uuid（提交前生成并返回，供上层按 id 轮询 query）
     * @return MMC_OK 表示任务已入队；状态非法或提交失败返回错误码
     */
    Result SubmitDrain(const std::vector<uint32_t> &dstRanks, const std::vector<uint32_t> &srcRanks,
                       uint32_t concurrency, std::string &drainId);

    /**
     * @brief 取所有 drain 的统计快照（含 submitted/done/failed），供 REST query 轮询。
     * @return 统计对象指针的拷贝；对象本身由 manager 持有，读取其 atomic 字段是安全的
     */
    std::vector<std::shared_ptr<MmcDrainStats>> GetDrainStats() const;

    /**
     * @brief 按 uuid 取单个 drain 的统计。
     * @param drainId [in] 任务 uuid
     * @return 命中返回统计对象指针，未找到返回 nullptr
     */
    std::shared_ptr<MmcDrainStats> GetDrainStats(const std::string &drainId) const;

    /**
     * @brief 请求取消一个进行中的 drain：只置 cancelRequested 标志，迁移线程在 blob 边界退出。
     *        已迁移的数据不回滚；draining 标记保持不变（节点仍处于排空中，只是这次没搬完）。
     * @param drainId [in] 任务 uuid
     * @return MMC_OK 已受理；MMC_UNMATCHED_KEY 未找到该任务；MMC_ERROR 任务已结束
     */
    Result CancelDrain(const std::string &drainId);

    // 当前处于 draining 状态的 rank 列表（升序），供 REST 查询
    std::vector<uint32_t> GetDrainingRanks() const;

    MmcThreadPoolPtr GetRewarmThreadPool() const
    {
        return rewarmThreadPool_;
    }

    // 临时方案
    void SetMetaNetServer(MetaNetServerPtr metaNetServer)
    {
        metaNetServer_ = metaNetServer;
    }

    // ---------------------------------------------------------------------
    // rank registry：LocalService 注册的唯一入口（BmRegister -> 这里）
    // ---------------------------------------------------------------------
    // 幂等；blobList 分片、0G 纯 client rank 都要调用。nodeLabel/backendId 直接覆盖，
    // 允许节点改标签后通过重新注册生效。
    Result RegisterRank(uint32_t rank, const std::string &nodeLabel, const std::string &backendId,
                        const std::vector<uint16_t> &mediaTypes, bool storageEnabled, const std::string &role = "");
    // 该 rank 已无任何介质时调用，清掉 registry 条目
    Result UnregisterRank(uint32_t rank);
    std::string GetBackendId(uint32_t rank) const;
    // 只按 node_label 精确匹配
    Result ResolveRanksByNodeLabel(const std::string &nodeLabel, std::vector<uint32_t> &ranks) const;
    // 选源/选目标的统一解析：① node_label 精确匹配；② 回退为十进制 rank id；③ 都没有则报错
    Result GetRegisteredRanks(std::vector<uint32_t> &ranks) const;
    std::string GetBackendRole(const std::string &backendId) const;

    // ---------------------------------------------------------------------
    // 节点亲和分配（local_first）：backendId <-> rank 双向表 + 写者分布表都由 manager 维护
    // ---------------------------------------------------------------------
    // backendId -> ranks（反查；与 rankRegistry_[rank].backendId 构成双向表）
    std::vector<uint32_t> GetRanksForBackendId(const std::string &backendId) const;
    // ALLOC_LOCAL_FIRST：按写者分布表选目标 backendId，展开为其全部 ranks 作为候选
    void ExpandLocalFirstRanks(AllocOptions &options, uint32_t callerRank);

    // ---------------------------------------------------------------------
    // kv_event：runtime 由 manager 持有，MetaService 只做 leader/standby 开关转发
    // ---------------------------------------------------------------------
    void SetKvEventPublishActive(bool active);
    bool KvEventsEnabled() const;
    kv_event::KvEventStats GetKvEventStats() const;
    // 进程/节点停止前对所有已注册 rank 发 cleared，再关停 publisher
    void PublishClearedForAllRanks();

    // UBS IO metadata event handlers
    Result RemoveSsdBlob(const std::string &key, uint32_t rank);
    Result AddSsdBlob(const std::string &key, const MmcMemBlobDesc &desc);

    // On success, record the original object and lease ID for ReleaseBackupReadLease.
    Result AcquireBackupReadLease(const std::string &key, const MmcMemBlobDesc &source, BackupReadLease &lease);
    void ReleaseBackupReadLease(const BackupReadLease &lease);

    bool IsSsdAvailable(uint32_t rank) const
    {
        std::lock_guard<std::mutex> guard(ssdMutex_);
        return storageRanks_.count(rank) != 0;
    }

    bool IsAnySsdEnabled() const
    {
        std::lock_guard<std::mutex> guard(ssdMutex_);
        return !storageRanks_.empty();
    }

    std::vector<MmcLocation> GetSessionAllocationLocations(uint16_t media);

    void SetStorageAllocationPreparer(std::function<void(std::vector<AllocOptions> &)> preparer)
    {
        prepareStorageAllocations_ = std::move(preparer);
    }

    std::string GetObjectSessionId(const std::string &key, const MmcMemBlobDesc &source);

    Result ValidateSsdMetadataSeparation(bool separated) const
    {
        if (ssdMetadataSeparationResolved_.load(std::memory_order_acquire) && IsSsdMetadataSeparated() != separated) {
            MMC_LOG_ERROR("SSD metadata separation mismatch, current=" << IsSsdMetadataSeparated()
                                                                       << ", reported=" << separated);
            return MMC_INVALID_PARAM;
        }
        return MMC_OK;
    }

    /**
     * @brief 判断是否启用 SSD 元数据分离模式
     */
    bool IsSsdMetadataSeparated() const
    {
        return ssdMetadataSeparated_.load(std::memory_order_acquire);
    }

    /**
     * @brief 优先选择指定存储 rank，否则从启用存储的 rank 中随机选择
     * @param preferredRank    [in] 优先选择的 rank，UINT32_MAX 表示不指定
     * @param storageRank      [out] 选中的存储 rank
     */
    Result GetRandomStorageRank(uint32_t preferredRank, uint32_t &storageRank) const noexcept;

    /**
     * @brief 通过 RPC 批量查询存储 key 的存在性、大小和可选 Session ID
     * @param request          [in] 待查询的 key 和 Session 查询标志
     * @param results          [out] 每个 key 的查询结果
     * @param infos            [out] 每个 key 的存储大小和 Session ID
     * @param requestRank      [in] 请求来源 rank，用于优先选择存储节点
     * @param storageRank      [out] 实际执行查询的存储节点，可为空
     */
    Result BatchStorageStatRpc(const BatchStorageStatRequest &request, std::vector<Result> &results,
                               std::vector<StorageObjectInfo> &infos, uint32_t requestRank,
                               uint32_t *storageRank = nullptr);
    std::vector<AllocOptions> PrepareStorageAllocations(const std::vector<StorageObjectInfo> &infos);

    /**
     * @brief 同步查询存储，按预取策略异步回温命中的 key
     * @param keys             [in] 待查询的 key
     * @param results          [out] 每个 key 的查询结果，不等待回温完成
     * @param sizes            [out] 每个 key 的存储 value size
     * @param requestRank      [in] 请求来源 rank，用于优先选择存储节点
     */
    Result BatchLookupStorage(const std::vector<std::string> &keys, std::vector<Result> &results,
                              std::vector<uint64_t> &sizes, uint32_t requestRank);

    bool CanDirectRead(uint32_t readerRank, uint32_t owner, uint8_t readerSlot, uint8_t &slot) const;

    bool SelectDirectStorage(uint32_t rank, uint8_t readerSlot, uint8_t &slot) const
    {
        std::lock_guard<std::mutex> guard(ssdMutex_);
        const auto it = storageRanks_.find(rank);
        if (readerSlot == 0 || it == storageRanks_.end() || it->second == 0) {
            return false;
        }
        slot = it->second;
        return true;
    }

private:
    Result RetryFragmentedAlloc(const std::string &key, const AllocOptions &allocOpt, Result ret,
                                std::vector<MmcMemBlobPtr> &blobs);
    Result GrantAllocLeases(const MmcMemObjMetaPtr &tempMetaObj, const std::vector<MmcMemBlobPtr> &blobs,
                            uint64_t operateId, uint64_t leaseTtlMs);
    Result PublishAllocatedBlobs(const MmcMemObjMetaPtr &tempMetaObj, std::vector<MmcMemBlobPtr> &blobs);
    Result AllocateWritableBlobs(const std::string &key, const AllocOptions &allocOpt,
                                 std::vector<MmcMemBlobPtr> &blobs);
    Result RemoveFailedWrite(const std::string &key, const MmcLocation &loc);

    Result AllocWithNodeFallback(const AllocOptions &options, std::vector<MmcMemBlobPtr> &blobs);

    Result ExistKeyCore(const std::string &key, MmcMemObjMetaPtr &memObj, MmcMemBlobPtr &upperBlob,
                        MmcMemBlobPtr &lowerBlob);
    Result ResolveAndFillMetaDesc(const std::string &key, uint64_t operateId, MmcBlobFilterPtr filterPtr,
                                  const MmcMemObjMetaPtr &memObj, MmcMemMetaDesc &objMeta);

    Result TryRewarmForGet(const std::string &key, uint64_t operateId, const MmcMemObjMetaPtr &memObj,
                           MmcMemBlobPtr &lowerBlob, std::unique_lock<std::mutex> &guard, MmcMemBlobPtr &selectedBlob);

    Result AllocCopyDestination(const std::string &key, const MmcMemBlobDesc &srcBlob, const MmcLocation &dstLoc,
                                MmcMemBlobPtr &blob);

    Result CopyBlob(const std::string &key, const MmcMemObjMetaPtr &objMeta, const MmcMemBlobDesc &srcBlob,
                    const MmcLocation &dstLoc);

    void RollbackMountedLocations(const std::vector<MmcLocation> &locs, size_t mounted);
    bool ShouldRestoreSessions(const StorageOptions &storageOptions) const;
    bool MergeRebuiltBlob(const std::string &key, const MmcMemBlobPtr &blobPtr);
    Result RebuildBlob(const std::string &key, const MmcMemBlobDesc &desc, const SessionRebuildHints &sessionIds);

    Result RebuildMeta(std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList,
                       const SessionRebuildHints &sessionIds = {});

    Result RemoveBlobs(uint32_t rank, MediaType mediaType);
    Result RemoveBlobsForDeadRank(uint32_t rank, MediaType mediaType);

    /**
     * @brief meta 对象统一创建入口：注入 (rank, media) 反向索引并记录 key。
     * 所有进入容器的 MmcMemObjMeta 必须经此创建，否则其 blob 不进索引，
     * 断链清理将退化为全表扫描兜底路径。
     */
    MmcMemObjMetaPtr NewMemObjMeta(const std::string &key, const std::string &sessionId = {});

    /**
     * @brief 沿 (rank, media) 反向索引链 drain，代价 O(该 rank 的 blob 数)。
     * 与正常淘汰的竞态以"认领"方式解决：Unhook 成功者负责摘除与收尾，失败者直接跳过，杜绝双重释放。
     * @param returnSpace true=常规断链清理（FinalizeBlobs 归还分配器空间）；
     *                    false=死节点（不迁移状态机、不摘备份、不归还分配器，整段随 ForceUnmount 丢弃）
     */
    void DrainRankBlobIndex(uint32_t rank, MediaType mediaType, const MmcBlobFilterPtr &filter, bool returnSpace,
                            std::atomic<uint64_t> &handledBlobs, std::atomic<uint64_t> &erasedKeys);

    /* drain 辅助：单个 owner 的 DetachBlobs + FinalizeBlobs，空壳 key 追加到 emptyKeys 由调用方分批 flush */
    void DrainOneBlobOwner(const MmcMemObjMetaPtr &owner, const MmcBlobFilterPtr &filter, bool returnSpace,
                           std::atomic<uint64_t> &handledBlobs, std::vector<std::string> &emptyKeys);

    /* drain 辅助：一次容器写锁批量删除空壳 meta（谓词在写锁内二次判空） */
    void FlushEmptyMetaKeys(std::vector<std::string> &emptyKeys, std::atomic<uint64_t> &erasedKeys);

    /**
     * @brief 旧全表扫描路径（EraseIf），仅作兜底：当 (rank, media) drain 后分配器仍持有
     * 未归还空间（存在未接入反向索引的历史路径 blob）时使用。正常情况下不会被触发。
     */
    void RemoveBlobsScanFallback(const MmcBlobFilterPtr &filter, std::atomic<uint64_t> &freedBlobs,
                                 std::atomic<uint64_t> &erasedKeys);

    bool CheckActiveLease(const std::string &key, const MmcMemObjMetaPtr &meta, const MmcBlobFilterPtr &filter);

    /* Remove 辅助：返回 true 表示请求已处理完毕(ret 为最终结果)，false 表示继续走普通删除路径。
     * keepSsdOnEvict：懒删除淘汰时只释放内存层、保留 SSD 副本（LAZY|KEEP_SSD 组合语义） */
    bool TryLazyRemove(const std::string &key, Result &ret, bool keepSsdOnEvict = false);

    /* examinedObj：返回本次判定所依据的对象版本；返回 false（无 SSD 副本）时调用方必须用它做条件删除，
     * 避免按 key 删掉并发重建的新对象 */
    bool TryKeepSsdRemove(const std::string &key, Result &ret, RemoveOutcome *outcome, MmcMemObjMetaPtr &examinedObj);

    Result EraseAndRemove(const std::string &key);

    /* 仅当容器内 key 仍映射到 expected 时才删除并释放其全部 blob */
    Result EraseAndRemoveIfMatch(const std::string &key, const MmcMemObjMetaPtr &expected);

    void PushRemoveList(const std::string &key, const MmcMemObjMetaPtr &meta, const MmcBlobFilterPtr &filter,
                        bool triggerSsdPreFree);

    // 同步执行删除列表（FreeBlobs + removed 回调）。仅在异步入队失败时兜底调用，
    // 契约：调用方必须已持有 meta->Mutex()
    void DoRemoveBlobs(const std::string &key, const MmcMemObjMetaPtr &meta, const MmcBlobFilterPtr &filter,
                       bool triggerSsdPreFree);

    // 发布 KV 事件：读锁（shared）保护 publisher 生命周期，广播之间互不阻塞；
    // 只有 Stop 里的 Shutdown 取写锁，等所有在途广播退出后才销毁 runtime。
    // 契约：不要在持有 objMeta->Mutex() 时调用（publisher 队列满时 Enqueue 会阻塞）。
    void KvEventStored(const std::string &key, uint32_t rank, uint16_t mediaType)
    {
        std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
        kvEvents_.OnMetaStored(key, rank, mediaType);
    }

    void KvEventRemoved(const std::string &key, uint32_t rank, uint16_t mediaType)
    {
        std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
        kvEvents_.OnMetaRemoved(key, rank, mediaType);
    }

    void KvEventCleared(uint32_t rank, uint16_t mediaType)
    {
        std::shared_lock<std::shared_mutex> guard(kvEventMutex_);
        kvEvents_.OnMetaCleared(rank, mediaType);
    }

    EvictResult EvictCallBackFunction(const std::string &key, const MmcMemObjMetaPtr &objMeta, MediaType srcMediaType);

    /**
     * @brief 内存碎片场景的强制淘汰（同步执行）：从 LRU 尾部直接强制释放 5% 的 key；
     *        有活跃租约等不可释放的 key 跳过后向后延伸一次补足目标（候选预留一倍余量），遍历完候选仍未达到目标即结束。
     *        仅释放 fragmentedRanks 中 rank 的 blob，避免跨 rank 释放错空间
     * @param media            [in] 介质类型
     * @param fragmentedRanks  [in] 碎片化 rank 列表，仅释放这些 rank 上的 blob
     * @param wantAllocSize    [in] 触发淘汰的申请大小，仅用于日志
     * @return 本次实际释放的 key 个数，0 表示无可释放的 key
     */
    size_t ForceEvictForFragmentation(MediaType media, const std::vector<uint32_t> &fragmentedRanks,
                                      uint64_t wantAllocSize);

    /**
     * @brief 同步强制释放 key 在指定介质上目标 rank 的 blob（与 EvictCallBackFunction 同构但同步执行）：
     *        持锁选取首个命中 targetRanks 的 READABLE blob，目标层有空间时同步 move-down 该 rank 的 blob，
     *        否则同步删除；该 blob 有活跃租约时直接跳过。key 在同介质其他 rank 的副本及其他介质
     *        （如 SSD）的 blob 均保留，避免跨 rank 释放错空间、无谓丢数据
     * @param key         [in] 待释放的 key
     * @param media       [in] 源介质类型
     * @param targetRanks [in] 目标 rank 列表（碎片化 rank），仅释放这些 rank 上的 blob
     * @return true 表示已成功释放；key 不存在、目标 rank 无可释放 READABLE blob 或有活跃租约时返回 false
     */
    bool ForceReleaseKey(const std::string &key, MediaType media, const std::vector<uint32_t> &targetRanks);

    /**
     * @brief 校验源、目标 rank，领取源 rank，冻结备份并检查池水位。
     * @param srcRanks        [in] 请求排空的源 rank
     * @param dstRanks        [in] 请求指定的目标 rank
     * @param effectiveSrcSet [out] 本任务新领取的源 rank，全部已冻结时为空
     * @return 校验通过返回 MMC_OK，参数非法或依赖不可用时返回错误码
     */
    Result PrepareDrainSourceRanks(const std::vector<uint32_t> &srcRanks, const std::vector<uint32_t> &dstRanks,
                                   std::unordered_set<uint32_t> &effectiveSrcSet);

    /**
     * @brief 收集源 rank 上的 HBM、DRAM 副本，为每个副本生成一个迁移任务。
     * @param srcRanks [in] 本次 drain 已领取的源 rank 集合
     * @param stats    [out] 写入快照命中的 key 数和待迁移的 Blob 数
     * @return 待迁移的 Blob 任务，每个任务保留所属 key 的快照下标
     */
    std::vector<DrainBlobTask> CollectDrainTasks(const std::unordered_set<uint32_t> &srcRanks, MmcDrainStats &stats);

    /**
     * @brief 按介质收集可接收迁移副本的目标 rank，排除源 rank 和已冻结的 rank。
     * @param srcRanks [in] 本次 drain 已领取的源 rank 集合
     * @param dstRanks [in] 指定的目标 rank 列表，为空时从所有已挂载 rank 中选择
     * @return HBM 和 DRAM 各自的候选 rank 列表，各列表可以为空
     */
    DrainTargetsByMedia PrepareDrainTargetRanks(const std::unordered_set<uint32_t> &srcRanks,
                                                const std::vector<uint32_t> &dstRanks);

    /**
     * @brief 执行一个已领取的 Blob 迁移任务，遇到空间不足时重试，剔除已冻结的目标。
     * @param blobTask   [in] 待迁移副本的 key 和源位置
     * @param candidates [in,out] 当前 worker 的同介质候选 rank，移除新冻结的目标
     * @return 该副本在本轮的迁移结果
     */
    DrainKeyOutcome DoDrainBlobTask(const DrainBlobTask &blobTask, std::vector<uint32_t> &candidates);

    /**
     * @brief 在一个 worker 中逐个领取并迁移 Blob，在任务边界检查取消请求。
     * @param pending          [in,out] 本轮任务列表，迁移结果写回对应任务
     * @param cursor           [in,out] 本轮所有 worker 共享的领取位置
     * @param workerDstByMedia [in] 当前 worker 独立使用的候选 rank 副本
     * @param stats            [in,out] 读取取消标志，更新已迁移的副本数和字节数
     */
    void DrainWorker(const std::vector<DrainBlobTask *> &pending, std::atomic<uint64_t> &cursor,
                     DrainTargetsByMedia workerDstByMedia, MmcDrainStats &stats);

    /**
     * @brief 在线程池执行一轮 Blob 迁移，等待所有已提交的 worker 结束。
     * @param pending     [in,out] 本轮任务，已领取任务的迁移结果写回对应的 Blob 任务
     * @param dstByMedia  [in] 按介质分组的初始目标 rank，各 worker 独立剔除新冻结的目标
     * @param concurrency [in] 请求的并发度，0 按 1 处理，实际并发受任务数和线程池大小限制
     * @param stats       [in,out] 读取取消标记，累加成功迁移的 Blob 数和字节数
     * @return 本轮 worker 全部提交并收回时返回 MMC_OK，提交失败返回 MMC_ERROR
     */
    Result RunDrainRoundInParallel(const std::vector<DrainBlobTask *> &pending, const DrainTargetsByMedia &dstByMedia,
                                   uint32_t concurrency, MmcDrainStats &stats);

    /**
     * @brief 等待淘汰单飞标志，为待重试的 OOM 副本按介质释放空间。
     * @param pending    [in] 待重试的副本
     * @param dstByMedia [in] 各介质的目标 rank
     * @param stats      [in] 任务标识和取消标志
     * @param round      [in] 当前轮次，用于进度日志
     * @param finalRetry [in,out] 标记释放量为零或等待超时的介质只再重试一轮
     */
    std::unordered_set<std::string> EvictForDrainRetry(const std::vector<DrainBlobTask *> &pending,
                                                       const DrainTargetsByMedia &dstByMedia,
                                                       const MmcDrainStats &stats, size_t round,
                                                       std::array<bool, MEDIA_NONE> &finalRetry);

    /**
     * @brief 逐轮执行 Blob 迁移任务，遇到 OOM 时按全局 LRU 淘汰冷副本，再重试本轮因 OOM 失败的任务。
     *        从 m+n 个 rank 缩减到 m 个目标 rank 时，优先保留源和目标上的热数据。
     * @param blobTasks   [in,out] 快照中的迁移任务及其逐轮更新的结果
     * @param dstByMedia  [in] 各介质初始候选目标
     * @param concurrency [in] 每轮请求的 worker 并发度
     * @param stats       [in,out] 读取取消标志并累计迁移进度
     * @return 各轮完成或任务取消返回 MMC_OK，worker 提交失败返回 MMC_ERROR
     */
    Result RunDrainRounds(std::vector<DrainBlobTask> &blobTasks, const DrainTargetsByMedia &dstByMedia,
                          uint32_t concurrency, MmcDrainStats &stats);

    /**
     * @brief 每轮 OOM 重试淘汰后，将已迁移成功且 key 在本轮被整键删除的源端任务标记为 DRAIN_KEY_EVICTED。
     * @param blobTasks   [in,out] 本次 Drain 的源端迁移任务及其结果
     * @param removedKeys [in] 本轮淘汰从容器中整键删除的 key 集合
     */
    static void MarkEvictedDrainKeys(std::vector<DrainBlobTask> &blobTasks,
                                     const std::unordered_set<std::string> &removedKeys);

    /**
     * @brief 将同一个 key 的各副本结果按严重度归并，每个快照 key 只计入一类。
     * @param blobTasks [in] 快照中的全部 Blob 任务及其最终结果
     * @param stats     [in,out] 读取快照 key 数，汇总成功、整键淘汰、跳过、失败、OOM 和取消的 key 数
     */
    static void SummarizeDrainKeys(const std::vector<DrainBlobTask> &blobTasks, MmcDrainStats &stats);

    /**
     * @brief 按指定介质的全局 LRU 顺序，从迁移目标和 draining rank 上释放冷副本，直至达到字节目标或候选耗尽。
     * @param media    [in] 待释放空间的介质
     * @param dstRanks [in] 该介质上的迁移目标 rank 列表
     * @param targetBytes [in] 本轮期望释放的字节数，包含 OOM 待重试数据及余量
     * @param stats    [in] 本次 drain 的任务标识和取消标记
     * @return 本轮实际释放副本的 key 数和释放的字节数
     */
    DrainEvictionResult ForceEvictForDrain(MediaType media, const std::vector<uint32_t> &dstRanks, uint64_t targetBytes,
                                           const MmcDrainStats &stats);

    /**
     * @brief 选取一个匹配的 rank，释放该 key 在指定介质上该 rank 的可读副本，遇到活跃租约时跳过。
     * @param key   [in] 待淘汰的 key
     * @param media [in] 副本所在介质
     * @param ranks [in] 允许释放副本的 rank 集合
     * @return 实际释放的字节数，以及是否从容器中删除了整个 key
     */
    std::pair<uint64_t, bool> ReleaseKeyForDrain(const std::string &key, MediaType media,
                                                 const std::unordered_set<uint32_t> &ranks);

    /**
     * @brief 单个介质上的碎片整理式淘汰（异步任务内执行）：对同步检测传入的
     *        碎片化 loc 列表，由容器在锁内全量构建 blob 索引并与空闲段归并出
     *        全量段图，窗口贪心选出地址连续最长的冷 key 序列（LRU 尾部 20%）
     *        后调 EvictDefragTargets 逐个 move-down 释放（与 CheckAndEvict 同构）
     * @param media [in] 目标介质类型
     * @param locs  [in] 同步检测判碎片化的地址空间列表
     */
    void DefragEvictForMedia(MediaType media, const std::vector<MmcLocation> &locs);

    /**
     * @brief 碎片整理冷 key 候选池与释放目标计算：LRU 尾部 20%（最久未使用）为候选，
     *        释放目标为该介质 LRU 总量 5%，均按介质整体计算一次（rank 循环外复用）
     * @param media         [in]  目标介质类型
     * @param coldKeys      [out] 冷 key 候选集合
     * @param releaseTarget [out] 单次释放目标数量（最少 1）
     * @return false 表示无冷 key 候选，应跳过该介质
     */
    bool GetDefragColdKeys(MediaType media, std::unordered_set<std::string> &coldKeys, size_t &releaseTarget);

    /**
     * @brief 碎片整理 blob 地址索引构建：metaLock 读锁内遍历 metaMap，收集属于
     *        (media, rank) 地址空间的 blob 记录 (gva, 4K 对齐大小, keyIdx, 可释放)，
     *        冷 key 同时拷贝入 coldKeyCopies——锁释放后 metaMap 内 key 指针不可解引用。
     *        索引按 gva 升序返回（PickDefragWindow 契约）
     * @param media         [in]  目标介质类型
     * @param rank          [in]  目标 rank（gva 地址空间隔离单位）
     * @param coldKeys      [in]  冷 key 候选集合（标记可释放）
     * @param blobIdx       [out] 按 gva 升序的 blob 索引
     * @param coldKeyCopies [out] keyIdx 到冷 key 字符串的锁内拷贝（防悬垂）
     * @return false 表示该 (media, rank) 上无任何 blob，应跳过
     */
    bool BuildDefragBlobIndex(MediaType media, uint32_t rank, const std::unordered_set<std::string> &coldKeys,
                              std::vector<DefragBlobEntry> &blobIdx,
                              std::unordered_map<uint32_t, std::string> &coldKeyCopies);

    /**
     * @brief 单个 (rank, media) 地址空间上的碎片整理：空闲段快照预判碎片化
     *        （多段空闲且最大连续空闲块不足 1000MB，大块 put 无法直接满足）后，
     *        构建 blob 索引、窗口贪心选中连续冷 key（凑够 5% 目标），
     *        调 EvictDefragTargets 持写锁逐 key move-down 释放
     * @param media         [in] 目标介质类型
     * @param loc           [in] 目标分配器位置
     * @param coldKeys      [in] 冷 key 候选集合
     * @param releaseTarget [in] 单次释放目标数量
     */
    void DefragEvictForRank(MediaType media, MmcLocation loc, const std::unordered_set<std::string> &coldKeys,
                            size_t releaseTarget);

    /**
     * @brief 内存碎片场景下的同步分配：循环执行强制淘汰并重试分配，
     *        直到分配成功或强制淘汰已无可释放的 key，保证一次 Alloc 调用内完成清理与分配
     * @param allocOpt         [in]  分配请求
     * @param media            [in]  发生分配失败的介质类型
     * @param fragmentedRanks  [in]  碎片化 rank 列表，强制淘汰仅释放这些 rank 上的 blob
     * @param originRet        [in]  原始分配失败错误码（无进展或单飞行冲突时原样返回）
     * @param blobs            [out] 分配成功的 blob 列表
     * @return 分配结果，MMC_OK 表示清理后分配成功
     */
    Result AllocWithForceEvict(const AllocOptions &allocOpt, MediaType media,
                               const std::vector<uint32_t> &fragmentedRanks, Result originRet,
                               std::vector<MmcMemBlobPtr> &blobs);

    EvictResult EvictRemoveSrc(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                               const MmcBlobFilterPtr &srcFilter, MediaType dstMedium);
    EvictResult EvictRemoveSrc(const std::string &key, const MmcMemObjMetaPtr &objMeta, MediaType srcMediaType,
                               MediaType dstMedium);

    EvictResult DispatchMoveBlob(const std::string &key, const MmcMemObjMetaPtr &objMeta,
                                 const MmcBlobFilterPtr &srcFilter, const MmcLocation &src, const MmcLocation &dst,
                                 MediaType srcMediaType, MediaType dstMedium);

    Result BlobDeleteRpc(const std::string &key, const MmcMemBlobDesc &blob);

    /**
     * @brief 为 SSD-only key 准备目标 DRAM Blob，并加入对应 rank 的回温分组
     * @param index            [in] key 在原始请求中的下标
     * @param storageSize      [in] 存储 value size
     * @param context          [in/out] 批量查询结果和回温分组
     */
    void PrepareBatchRewarmBlob(size_t index, const StorageObjectInfo &info, const AllocOptions &options,
                                GetByRankContext &context);

    /**
     * @brief 为普通 Meta key 准备 SSD 回温任务，并加入对应 rank 的回温分组
     * @param key              [in] 原始请求 key
     * @param index            [in] key 在原始请求中的下标
     * @param memObj           [in] key 粒度元数据对象
     * @param srcBlob          [in] 最底层可读源 Blob
     * @param context          [in/out] 批量查询结果和回温分组
     */
    void PrepareRewarmTask(const std::string &key, size_t index, const MmcMemObjMetaPtr &memObj,
                           const MmcMemBlobPtr &srcBlob, GetByRankContext &context);

    /**
     * @brief 将单个 Meta key 分类为可读、等待写入或需要回温，并归入对应分组
     * @param index            [in] key 在原始请求中的下标
     * @param memObj           [in] 已查询到的 Meta 对象
     * @param context          [in/out] 批量查询结果和回温分组
     */
    void ClassifyAndGroupMetaKey(size_t index, const MmcMemObjMetaPtr &memObj, GetByRankContext &context);

    /**
     * @brief 批量查询并分类 Meta key，记录需要继续查询存储的缺失项
     * @param context          [in/out] 请求 key、查询结果和分类分组
     */
    void ClassifyAndGroupMetaKeys(GetByRankContext &context);

    /**
     * @brief 分离模式下聚合 Meta 缺失项，获取存储大小并准备回温 Blob
     * @param context          [in/out] Meta 缺失项、存储大小和回温分组
     */
    Result ClassifyStorageMisses(GetByRankContext &context);

    std::vector<std::future<void>> SubmitRewarmGroups(GetByRankContext &context, bool attachReadLease);
    void PublishPendingRewarm(size_t index, const MmcMemObjMetaPtr &memObj, std::vector<MmcMemBlobPtr> &newBlobs,
                              GetByRankContext &context);
    void FinalizeRolledBackBlobs(const std::string &key, const MmcMemObjMetaPtr &memObj,
                                 std::vector<MmcMemBlobPtr> &blobs, std::unique_lock<std::mutex> &guard);
    struct PreparedRewarm {
        MmcMemBlobPtr src;
        MmcMemBlobPtr dst;
        MmcMemBlobDesc srcDesc;
        MmcMemBlobDesc dstDesc;
        bool copied = false;
    };
    bool PrepareRankRewarm(uint32_t rank, size_t index, const RewarmGroupContext &context, PreparedRewarm &item);
    void FinishRankRewarm(size_t index, const RewarmGroupContext &context, const PreparedRewarm &item,
                          const RewarmCtx &ctx, bool attachReadLease);
    void RunQueuedPrefetch(const std::vector<std::string> &keys, const std::vector<uint64_t> &sizes,
                           const std::vector<StorageObjectInfo> &storageInfos);
    bool ClassifyExistingRewarm(size_t index, GetByRankContext &context);

    void RewarmRankGroup(uint32_t rank, const std::vector<size_t> &indices, const RewarmGroupContext &context,
                         bool attachReadLease = true);

    void AttachReadLocks(GetByRankContext &context);

    void PendingWaitAndFill(const std::vector<std::string> &keys, const std::vector<MmcMemObjMetaPtr> &objs,
                            uint32_t opRankId, uint32_t opSeq, std::vector<MmcMemMetaDesc> &objMetas, size_t index,
                            bool attachReadLease, const std::chrono::steady_clock::time_point &deadline);

    Result SendBatchRpc(uint32_t rank, BatchRpcData &batch, std::vector<bool> &copyOk);

    void RollbackEntry(const std::string &key, const MmcMemObjMetaPtr &memObj, const MmcMemBlobPtr &srcBlob,
                       const MmcMemBlobPtr &dstBlob, uint32_t opRankId, uint32_t opSeq);

    void RollbackPendingRewarm(const std::string &key, const MmcMemObjMetaPtr &memObj, uint32_t opRankId,
                               uint32_t opSeq);

    Result ApplyRewarm(const std::string &key, const MmcMemObjMetaPtr &memObj, const MmcMemBlobPtr &srcBlob,
                       const MmcMemBlobDesc &srcDesc, const MmcMemBlobPtr &dstBlob, const RewarmCtx &ctx,
                       MmcMemMetaDesc &objMeta, bool attachReadLease = true);

    /**
     * @brief 重建写者分布表 writeDistributionTable_：按 backendId 的角色（writer/memory）及其
     *        下 rank 数量做加权，供 local_first 分配挑选目标 backend。
     * @note 调用方必须已持有 rankRegistryMutex_ 的写锁（unique_lock）。本函数直接读取
     *       backendIdRoleMap_ / backendIdRankMap_ 等派生表，内部不再加锁。
     */
    void RebuildWriteDistributionTable();

    /**
     * @brief 为写入方 rank 挑选一个目标 backendId，是 local_first 均衡写入的入口。
     * @param callerRank [in] 发起写入的 rank
     * @return 目标 backendId；caller 未注册、不是 writer、或分布表中无可用目标时返回空串，
     *         调用方据此退回默认分配策略。
     * @note 内部自行取 rankRegistryMutex_ 读锁（shared_lock），调用方无需持锁。
     */
    std::string SelectTargetBackendForRank(uint32_t callerRank);

private:
    bool TryAcquireDrainEviction(const MmcDrainStats &stats);
    void RemoveBackendRankLocked(const std::string &backendId, uint32_t rank);
    void AddBackendRankLocked(const std::string &backendId, const std::string &role, uint32_t rank);
    void ReleaseDrainCandidate(const std::string &key, MediaType media, const std::unordered_set<uint32_t> &ranks,
                               std::unordered_set<std::string> &releasedKeys, DrainEvictionResult &released);

    static constexpr uint32_t kEvictThresholdShift = 16;

    static constexpr uint32_t PackEvictThresholds(uint16_t high, uint16_t low)
    {
        return (static_cast<uint32_t>(high) << kEvictThresholdShift) | low;
    }

    std::mutex mutex_;
    bool started_ = false;
    // 常规淘汰（CheckAndEvict）与碎片强制淘汰（ForceEvictForFragmentation）共用单飞行标志：
    // 同一时刻最多一个淘汰在执行，避免两者并发重复释放 key
    std::atomic<bool> evictCheck_{false}; /* if any evict worker (check-and-evict or force evict) is running */

    // (rank, media) 反向索引。必须先于 metaContainer_ 声明：成员逆序析构，
    // 保证容器（连同其中 meta/blob）析构时索引对象仍存活（blob 统一出入口摘除会访问索引）
    MmcRankBlobIndex blobIndex_;
    // key 以 string_view 存入容器，指向 MmcMemObjMeta::key_（每 key 仅保留一份字符串）
    MmcRef<MmcMetaContainer<std::string_view, MmcMemObjMetaPtr>> metaContainer_;
    MmcGlobalAllocatorPtr globalAllocator_;
    // std::unordered_set<std::string> evictMap_;
    // ReadWriteLock evictMapLock_;

    std::atomic<uint64_t> defaultTtlMs_;    /* default ttl in milliseconds */
    std::atomic<uint32_t> evictThresholds_; /* high in upper 16 bits, low in lower 16 bits */
    std::atomic<uint16_t> defragEvictThreshold_{static_cast<uint16_t>(DEFRAG_EVICT_WASTE_PERCENT_THRESHOLD)};
    MmcMetaExtConfig extConfig_;
    uint32_t evictYieldInterval_;   /* GC eviction yield interval (0=disabled) */
    uint32_t evictYieldDurationUs_; /* GC eviction yield sleep duration in microseconds */
    uint32_t lruShardCount_;
    MetaLruType lruType_;
    uint32_t rankCapacity_{MMC_DEFAULT_META_RANK_CAPACITY};
    // 碎片整理式异步淘汰的单飞行标志：与 evictCheck_ 独立，
    // 避免周期任务内 CheckAndEvict 异步未完成时碎片整理始终被跳过；
    // 与其他淘汰并发释放同一 key 时由 objMeta 锁内 GetBlobs 空检查兜底
    std::atomic<bool> defragCheck_{false};
    MetaNetServerPtr metaNetServer_;
    MmcThreadPoolPtr threadPool_;

    // 保护 rankRegistry_ 及下面两张派生表（backendIdRankMap_ / backendIdRoleMap_ /
    // writeDistributionTable_）；读多写少：查询走 shared，注册/注销走 unique。
    mutable std::shared_mutex rankRegistryMutex_;
    // rank 元信息注册表：rank -> {node_label, backend_id, role, 介质集合, storage_enabled}。
    // 后续新增的 rank 级元信息（例如容量权重、拓扑/亲和标签）统一往 MmcRankInfo 里加字段，
    // 不要再在 MetaService 等上层另建同质 map —— rank 描述的单一真源就是这个结构体。
    std::unordered_map<uint32_t, MmcRankInfo> rankRegistry_;
    // local_first 分配：backendId -> ranks 反查表，帮助 rank 反查它所在节点的 backendId
    //（与 rankRegistry_[rank].backendId 构成双向表，RegisterRank/UnregisterRank 增量维护）
    std::unordered_map<std::string, std::unordered_set<uint32_t>> backendIdRankMap_;
    // local_first：确认 backendId 的节点身份，"writer" 承载写入 / "memory" 不写入、只贡献内存
    //（同一 backendId 的 role 以先到者为准，后到者冲突只告警）
    std::unordered_map<std::string, std::string> backendIdRoleMap_;
    // local_first：按节点身份构建的均衡分配表（写者 -> 加权目标 backendId 列表，registry 的派生缓存）
    std::vector<BackendDistribution> writeDistributionTable_;

    // kv_event runtime 与生命周期锁：广播走 shared，Shutdown 走 unique
    MmcKvEventRuntime kvEvents_;
    mutable std::shared_mutex kvEventMutex_;

    // 仅执行 Drain 迁移 worker；协调任务留在 threadPool_，避免同池等待子任务。
    MmcThreadPoolPtr drainThreadPool_;
    MmcThreadPoolPtr rewarmThreadPool_;
    MmcThreadPoolPtr removeThreadPool_;
    // shard 级并行池（EraseIf / IterateIf 共用）：线程数按 shard 数对齐（上限 kShardLruPoolMax）
    MmcThreadPoolPtr shardLruThreadPool_;
    std::function<void(std::vector<AllocOptions> &)> prepareStorageAllocations_;
    // 由首次成功的存储注册确定，在当前 manager 生命周期内保持固定。
    std::atomic<bool> ssdMetadataSeparated_{false};
    std::atomic<bool> ssdMetadataSeparationResolved_{false};
    std::unordered_map<uint32_t, uint8_t> storageRanks_;
    mutable std::mutex ssdMutex_;

    // 异步 drain 的统计登记表：SubmitDrain 起线程前登记，Drain 结束时回写 status。
    // 用 shared_ptr 是因为 MmcDrainStats 含 atomic 成员，不可拷贝/移动，vector 里放指针；
    // push_back 与 query 读取并发，统一由 drainStatsMutex_ 保护
    mutable std::mutex drainStatsMutex_;
    bool acceptingDrainJobs_{false};
    std::vector<std::shared_ptr<MmcDrainStats>> drainStats_;
};
using MmcMetaManagerPtr = MmcRef<MmcMetaManager>;
} // namespace mmc
} // namespace ock

#endif // MEM_FABRIC_MMC_META_MANAGER_H
