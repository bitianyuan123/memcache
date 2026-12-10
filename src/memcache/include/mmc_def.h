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
#ifndef __MEMFABRIC_MMC_DEF_H__
#define __MEMFABRIC_MMC_DEF_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DISCOVERY_URL_SIZE               1024
#define PATH_MAX_SIZE                    1024
#define PROTOCOL_SIZE                    64
#define KV_EVENT_FIELD_SIZE              256
#define MAX_BATCH_OP_COUNT               16384
#define TLS_PATH_SIZE                    256
#define MMC_TAG_SIZE                     32
#define MMC_TAG_OP_INFO_SIZE             256
#define TLS_PATH_MAX_LEN                 (TLS_PATH_SIZE - 1)
#define MMC_DEFAULT_META_LRU_SHARD_COUNT 16U
#define MMC_MAX_META_LRU_SHARD_COUNT     1024U
#define MMC_DEFAULT_META_RANK_CAPACITY   256U
#define MMC_DEFAULT_META_NET_POOL_BASE   16U
#define MMC_META_LRU_TYPE_LRU            0U
#define MMC_META_LRU_TYPE_SHARDED_LRU    1U

/* Media type values, consistent with internal enum MediaType (see common/mmc_types.h) */
#define MMC_MEDIA_HBM  0
#define MMC_MEDIA_DRAM 1
#define MMC_MEDIA_SSD  2
#define MMC_MEDIA_NONE 3

#ifdef __cplusplus
extern "C" {
#endif

typedef void *mmc_meta_service_t;
typedef void *mmc_local_service_t;
typedef void *mmc_client_t;
#ifndef MMC_OUT_LOGGER
typedef void (*ExternalLog)(int level, const char *msg);
#endif

typedef struct {
    bool tlsEnable;
    char caPath[TLS_PATH_SIZE];
    char crlPath[TLS_PATH_SIZE];
    char certPath[TLS_PATH_SIZE];
    char keyPath[TLS_PATH_SIZE];
    char keyPassPath[TLS_PATH_SIZE];
    char packagePath[TLS_PATH_SIZE];
    char decrypterLibPath[TLS_PATH_SIZE];
} mmc_tls_config;

typedef struct {
    bool enable;
    char endpoint[DISCOVERY_URL_SIZE]; /* ZMQ PUB bind, e.g. tcp://0.0.0.0:5557 */
    char modelName[KV_EVENT_FIELD_SIZE];
    char tenantId[KV_EVENT_FIELD_SIZE];
    uint32_t blockSize;
    uint32_t queueCapacity;
    bool hashAsInt;        /* true: u64 hash (default); false: hex string */
    int32_t transportType; /* KV_EVENT_TRANSPORT enum value, see common/mmc_types.h */
} mmc_kv_events_config_t;

typedef struct {
    bool enableCurve;                    /* ZMQ CURVE encryption (server-only auth), default false */
    char publicKey[KV_EVENT_FIELD_SIZE]; /* Z85 encoded 40-char server public key */
    char secretKey[KV_EVENT_FIELD_SIZE]; /* Z85 encoded 40-char server secret key, keep secret */
} mmc_zmq_config_t;

typedef struct {
    char discoveryURL[DISCOVERY_URL_SIZE];   /* composed by schema and url, e.g. tcp:// or etcd:// or zk:// */
    char configStoreURL[DISCOVERY_URL_SIZE]; /* composed by schema and url, e.g. tcp:// or etcd:// or zk:// */
    char httpURL[DISCOVERY_URL_SIZE];
    bool haEnable;
    int32_t logLevel;
    char logPath[PATH_MAX_SIZE];
    int32_t logRotationFileSize;
    int32_t logRotationFileCount;
    int32_t logOutputTarget; /* 0=screen, 1=file, 2=both */
    uint16_t evictThresholdHigh;
    uint16_t evictThresholdLow;
    uint16_t defragEvictThreshold;
    uint64_t leaseTtlMs;
    uint32_t evictYieldInterval;   /* GC eviction yield: evict this many objects then sleep, 0=disabled */
    uint32_t evictYieldDurationUs; /* GC eviction yield: sleep duration in microseconds per yield */
    mmc_tls_config accTlsConfig;
    mmc_tls_config configStoreTlsConfig;
    mmc_tls_config metricsTlsConfig;
    uint32_t metricsReportIntervalSeconds;
    /* KV cache event publisher (opt-in, default disabled). */
    mmc_kv_events_config_t kvEvents;
    bool prefetchEnabled;
    uint32_t asyncFlushIntervalMs;
    uint32_t asyncFlushBatchLimit;
    /* ZMQ transport plugin config (independent of kv_events). */
    mmc_zmq_config_t zmq;
    uint64_t pendingWaitTimeoutMs;
    uint32_t evictCheckIntervalSeconds;
    /* Meta LRU implementation: MMC_META_LRU_TYPE_LRU or MMC_META_LRU_TYPE_SHARDED_LRU. */
    uint32_t lruType;
    /* Used only when lruType is MMC_META_LRU_TYPE_SHARDED_LRU. Must be a power of two in [1, 1024]. */
    uint32_t lruShardCount;
    // 分配时 padding 到全局最大对齐值，全网统一，由 MetaService 统一管理。
    bool enableMaxValueMode;
    // 全局分配策略由 MetaService 统一管理(AllocFlags): 0/未配置不强制(尊重请求侧策略,
    // 请求默认 flags=0 走 InnerAlloc default→ArrangeLocality)、ALLOC_ARRANGE/ALLOC_LOCAL_FIRST 强制覆盖。
    uint32_t allocStrategy;
    // MetaService 网络异步线程池线程数；0 表示使用默认值，有效范围 [4, 256]，重启生效。
    uint32_t netPoolBase;
    /* Cluster world size: rank id ∈ [0, worldSize-1]；rank 状态表按它一次性分配 */
    uint32_t worldSize;
} mmc_meta_service_config_t;

typedef struct {
    char discoveryURL[DISCOVERY_URL_SIZE];
    uint32_t deviceId;
    uint32_t rankId; // bmRankId: BM全局统一编号
    uint32_t worldSize;
    char bmIpPort[DISCOVERY_URL_SIZE];
    char bmHcomUrl[DISCOVERY_URL_SIZE];
    char backendId[DISCOVERY_URL_SIZE]; // Backend identity for kv_event (pod IP etc.)
    char role[PROTOCOL_SIZE];           // 本实例角色: "writer"(P,写者) / "memory"(D,仅提供内存)
    uint32_t createId;
    char dataOpType[PROTOCOL_SIZE];
    uint64_t localDRAMSize;
    uint64_t localMaxDRAMSize;
    uint64_t localHBMSize;
    uint64_t localMaxHBMSize;
    bool storageEnabled;
    uint32_t flags;
    mmc_tls_config accTlsConfig;
    int32_t logLevel;
    ExternalLog logFunc;
    mmc_tls_config hcomTlsConfig;
    mmc_tls_config configStoreTlsConfig;
    bool dynamicConfigEnable;
    uint32_t dynamicConfigInterval;
    char configFilePath[PATH_MAX_SIZE];
    char bmIpPortDomain[DISCOVERY_URL_SIZE]; // original (domain) form of config_store_url, for periodic re-resolution
    char tag[MMC_TAG_SIZE];
    bool reserved; // Retains the local service configuration layout.
    // 追加在末尾：避免破坏既有 positional aggregate 初始化
    char nodeLabel[PROTOCOL_SIZE];      // Node label for drain (one label may cover several ranks)
    char deploymentMode[PROTOCOL_SIZE]; // Deployment mode: "in_process"(default), "standalone"
    // 性能打点（ptracer）落盘目录，由配置项 ock.mmc.ptracer_path 填充；容器部署时应指向持久化挂载目录。
    char ptraceDumpPath[PATH_MAX_SIZE];
} mmc_local_service_config_t;

typedef struct {
    char discoveryURL[DISCOVERY_URL_SIZE];
    uint32_t rankId;
    uint32_t rpcRetryTimeOut;
    uint32_t timeOut;
    uint32_t readThreadPoolNum;
    uint32_t writeThreadPoolNum;
    bool aggregateIO;
    int32_t aggregateNum;
    int32_t logLevel;
    ExternalLog logFunc;
    mmc_tls_config tlsConfig;
    char dataOpType[PROTOCOL_SIZE];
    uint64_t batchChunkSize;
    uint32_t batchChunkCount;
    /* 以下三项供 etcd HA 模式下的 client-only 进程发现 MetaService 地址。 */
    char configStoreURL[DISCOVERY_URL_SIZE]; // local_service.config_store_url
    mmc_tls_config configStoreTlsConfig;     // config store TLS，缺失会让 TLS 集群静默连不上
    uint32_t worldSize;                      // local_service.world_size
} mmc_client_config_t;

typedef struct {
    uint64_t addr;
    uint32_t type; // enum MediaType
    uint64_t offset;
    uint64_t len;
} mmc_buffer;

typedef enum affinity_policy
#ifdef __cplusplus
    : int
#endif
{ NATIVE_AFFINITY = 0,
} affinity_policy;

#define MAX_BLOB_COPIES 8

#define GET_KEY_INFO_FOR_LAYER_WISE 1U
#define GET_DATA_FOR_LAYER_WISE     1U
#define MMC_REMOVE_FLAG_LAZY        (1U << 0) /* 懒删除：标记为优先淘汰，按首次懒删除的 FIFO 顺序自然淘汰 */
/* 保留SSD副本：仅释放内存层，key降级为SSD-only，不删SSD数据与元数据 */
/* 与 LAZY 同时置位时：内存层懒删除，淘汰时仅释放内存层，SSD 副本始终保留 */
#define MMC_REMOVE_FLAG_KEEP_SSD (1U << 1)

typedef struct {
    uint16_t mediaType;
    affinity_policy policy;
    uint16_t replicaNum; // Less than or equal to MAX_BLOB_COPIES=8
    int32_t preferredLocalServiceIDs[MAX_BLOB_COPIES];
    const char *const *sessionIds; // Optional array of one C string per key, at most 128 bytes each.
    size_t sessionIdCount;         // 0 if sessionIds is NULL, otherwise the number of keys.
} mmc_put_options;

typedef struct {
    uint64_t size;
    uint16_t prot;
    uint8_t numBlobs;
    bool valid;
    uint32_t ranks[MAX_BLOB_COPIES];
    uint16_t types[MAX_BLOB_COPIES];
    uint64_t gvas[MAX_BLOB_COPIES];
} mmc_data_info;

#ifdef __cplusplus
}
#endif

#endif //__MEMFABRIC_MMC_DEF_H__
