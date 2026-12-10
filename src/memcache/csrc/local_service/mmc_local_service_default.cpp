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

#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>

#include "smem_bm_api.h"
#include "mmc_meta_net_client.h"
#include "mmc_msg_client_meta.h"
#include "mmc_ptracer.h"
#include "mmc_functions.h"
#include "mmc_configuration.h"
#include "mmc_smem_bm_helper.h"
#include "mmc_local_service_default.h"
#include "mmc_version.h"

namespace ock {
namespace mmc {
constexpr int TIMEOUT_THIRTY = 30;
constexpr int CLIENT_THREAD_COUNT = 2;
constexpr size_t kSsdRebuildQueryBatchSize = 1024;

namespace {
bool IsEtcdStoreUrl(const char *storeUrl)
{
    return storeUrl != nullptr && (std::string(storeUrl).find("etcd://") == 0);
}
} // namespace

MmcLocalServiceDefault::~MmcLocalServiceDefault()
{
    StopConfigPolling();
}

Result MmcLocalServiceDefault::ConnectMetaNetServer(const NetEngineOptions &netOptions)
{
    if (metaNetClient_->Start(netOptions) != MMC_OK) {
        MMC_LOG_ERROR("Failed to start net server of local service, bmRankId=" << options_.rankId);
        return MMC_ERROR;
    }
    if (!IsEtcdStoreUrl(options_.bmIpPort)) {
        // 非 etcd 模式（进程级）：MetaService 监听 meta_service_url 配置端口，直接使用配置值。
        MMC_LOG_TRACE("non-etcd mode: connect MetaService via configured URL: " << options_.discoveryURL);
        if (metaNetClient_->Connect(options_.discoveryURL) != MMC_OK) {
            MMC_LOG_ERROR("Failed to start net server of local service, bmRankId=" << options_.rankId);
            return MMC_ERROR;
        }
        return MMC_OK;
    }
    // etcd HA 模式：MetaService 地址由 leader 动态分配并注册进 etcd（TTL lease）。
    // 链路故障窗口内 lease 会短暂消失（约一次选举周期），且端口随 leader 切换变化，
    // 因此发现失败或连接失败都必须回到发现步骤重试，禁止固定使用单次结果。
    constexpr int kRetryIntervalSec = 2;
    constexpr int kMaxWaitSec = 60;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kMaxWaitSec);
    while (std::chrono::steady_clock::now() < deadline) {
        if (stopRequested_.load(std::memory_order_relaxed)) {
            MMC_LOG_WARN("LocalService stop requested, abort MetaService discovery, rank=" << options_.rankId);
            return MMC_ERROR;
        }
        char metaIp[64] = {0};
        uint16_t metaPort = 0;
        if (ock::mmc::MFSmemApi::SmemBmGetBindableLeaderAddress(metaIp, sizeof(metaIp), &metaPort) == 0 &&
            metaIp[0] != '\0') {
            const std::string connectUrl = "tcp://" + std::string(metaIp) + ":" + std::to_string(metaPort);
            MMC_LOG_TRACE("etcd HA: discovered MetaService leader via ConfigStore, " << connectUrl);
            if (metaNetClient_->Connect(connectUrl) == MMC_OK) {
                MMC_LOG_INFO("MetaNetClient connected to " << connectUrl << ", rank=" << options_.rankId);
                return MMC_OK;
            }
            MMC_LOG_WARN("MetaNetClient connect " << connectUrl << " failed, rank=" << options_.rankId
                                                  << ", will rediscover MetaService addr");
        } else {
            MMC_LOG_WARN("MetaService addr not found in backend yet, rank=" << options_.rankId << ", retry in "
                                                                            << kRetryIntervalSec << "s");
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::seconds(kRetryIntervalSec));
    }
    MMC_LOG_ERROR("Failed to start net server of local service, bmRankId=" << options_.rankId
                                                                           << ", discoveryURL=" << options_.discoveryURL
                                                                           << ", waited " << kMaxWaitSec << "s");
    return MMC_ERROR;
}

Result MmcLocalServiceDefault::StartMetaClient()
{
    metaNetClient_ = MetaNetClientFactory::GetInstance(this->options_.discoveryURL, "MetaClientCommon").Get();
    MMC_ASSERT_LOG_AND_RETURN(metaNetClient_.Get() != nullptr, "metaNetClient_.Get() is nullptr",
                              MMC_NEW_OBJECT_FAILED);
    if (!metaNetClient_->Status()) {
        NetEngineOptions options;
        options.name = name_;
        options.threadCount = CLIENT_THREAD_COUNT;
        options.rankId = options_.rankId;
        options.startListener = false;
        options.tlsOption = options_.accTlsConfig;
        options.logLevel = options_.logLevel;
        options.logFunc = options_.logFunc;

        if (ConnectMetaNetServer(options) != MMC_OK) {
            metaNetClient_->Stop();
            DestroyBm();
            return MMC_ERROR;
        }
    }
    return MMC_OK;
}

Result MmcLocalServiceDefault::StartStorage(const mmc_local_service_config_t &config)
{
    if (options_.storageEnabled) {
        ubsioEventPool_ = MmcMakeRef<MmcThreadPool>("io_evt_pool", UBSIO_EVENT_POOL_SIZE);
        MMC_ASSERT_LOG_AND_RETURN(ubsioEventPool_ != nullptr, "ubsioEventPool_ is nullptr", MMC_MALLOC_FAILED);
        MMC_RETURN_ERROR(ubsioEventPool_->Start(), "ubsio event pool start failed");

        if (InitUbsIo(config.deviceId, config.configFilePath) != MMC_OK) {
            MMC_LOG_ERROR("Failed to init ubsIo of local service " << name_);
            ubsioEventPool_->Destroy();
            metaNetClient_->Stop();
            DestroyBm();
            return MMC_ERROR;
        }
    } else {
        MMC_LOG_INFO("SSD storage disabled, rank=" << options_.rankId);
    }
    return MMC_OK;
}

void MmcLocalServiceDefault::RegisterMetaHandlers()
{
    metaNetClient_->SetBackupPool(ubsioEventPool_);
    metaNetClient_->RegisterRetryHandler(
        std::bind(&MmcLocalServiceDefault::ReconnectBm, this),
        std::bind(&MmcLocalServiceDefault::UpdateMetaBackup, this, std::placeholders::_1, std::placeholders::_2),
        std::bind(&MmcLocalServiceDefault::CopyBlob, this, std::placeholders::_1, std::placeholders::_2,
                  std::placeholders::_3),
        std::bind(&MmcLocalServiceDefault::BlobDelete, this, std::placeholders::_1, std::placeholders::_2),
        std::bind(&MmcLocalServiceDefault::BatchCopyBlob, this, std::placeholders::_1, std::placeholders::_2,
                  std::placeholders::_3));
    metaNetClient_->RegisterStorageHandler(std::bind(&MmcLocalServiceDefault::BatchStorageStat, this,
                                                     std::placeholders::_1, std::placeholders::_2,
                                                     std::placeholders::_3, std::placeholders::_4));

    metaNetClient_->RegisterDiscoverUrlFunc([this]() -> std::string { return DiscoverMetaServiceUrl(); });

    // HA(etcd) 模式：注册 leader 变更回调。
    if (IsEtcdStoreUrl(options_.bmIpPort)) {
        auto regRet =
            ock::mmc::MFSmemApi::SmemBmRegisterLeaderChangeCallback(&MmcLocalServiceDefault::OnLeaderChanged, this);
        if (regRet != MMC_OK) {
            MMC_LOG_WARN("Register leader change callback failed, ret: "
                         << regRet << ", leader switch relies on link-broken only");
        }
    }
}

Result MmcLocalServiceDefault::Start(const mmc_local_service_config_t &config)
{
    std::lock_guard<std::mutex> guard(mutex_);
    if (started_) {
        MMC_LOG_TRACE("MetaService " << name_ << " already started");
        return MMC_OK;
    }
    stopRequested_.store(false, std::memory_order_relaxed);

    // 初始化BM，并更新bmRankId
    options_ = config;
    MMC_RETURN_ERROR(ResolveNodeLabel(), "Invalid local service node label");
    MMC_RETURN_ERROR(ock::mmc::MmcOutLogger::Instance().SetLogLevel(static_cast<LogLevel>(options_.logLevel)),
                     "failed to set log level " << options_.logLevel);
    if (options_.logFunc != nullptr) {
        ock::mmc::MmcOutLogger::Instance().SetExternalLogFunction(options_.logFunc);
    }
    MMC_LOG_TRACE("Starting MemCache LocalService " << name_ << ", " << LIB_VERSION);
    MMC_RETURN_ERROR(InitBm(), "Failed to init bm of local service " << name_);

    auto ret = StartMetaClient();
    if (ret != MMC_OK) {
        return ret;
    }

    ret = StartStorage(config);
    if (ret != MMC_OK) {
        return ret;
    }
    pid_ = getpid();

    if (RegisterBm() != MMC_OK) {
        MMC_LOG_ERROR("Failed to register bm, name=" << name_ << ", bmRankId=" << options_.rankId);
        if (ubsIoProxyPtr_ != nullptr) {
            ubsIoProxyPtr_->SetMetaEventCallback(nullptr);
            ubsIoProxyPtr_->DestroyUbsIo();
        }
        if (ubsioEventPool_ != nullptr) {
            ubsioEventPool_->Destroy();
        }
        metaNetClient_->Stop();
        DestroyBm();
        return MMC_ERROR;
    }
    RegisterMetaHandlers();
    started_ = true;
    if (options_.dynamicConfigEnable && options_.configFilePath[0] != '\0') {
        StartConfigPolling();
    }
    MMC_LOG_TRACE("Started LocalService (" << name_ << ") server " << options_.discoveryURL
                                           << ", rank: " << options_.rankId);
    return MMC_OK;
}

std::string MmcLocalServiceDefault::DiscoverMetaServiceUrl() const
{
    // 非 etcd 模式（进程级）：MetaService 地址固定为 meta_service_url 配置值，
    // 返回空让 MetaNetClient 使用默认（配置的 discoveryURL）。
    if (!IsEtcdStoreUrl(options_.bmIpPort)) {
        return "";
    }
    char metaIp[64] = {0};
    uint16_t metaPort = 0;
    if (ock::mmc::MFSmemApi::SmemBmGetBindableLeaderAddress(metaIp, sizeof(metaIp), &metaPort) == 0 &&
        metaIp[0] != '\0') {
        return "tcp://" + std::string(metaIp) + ":" + std::to_string(metaPort);
    }
    return "";
}

void MmcLocalServiceDefault::OnLeaderChanged(void *userData)
{
    auto *self = static_cast<MmcLocalServiceDefault *>(userData);
    if (self == nullptr) {
        return;
    }
    // 运行在 libsmem 派发的异步线程上：快照 metaNetClient_（避免与 Stop() 竞争），
    // Stop() 之后快照为空则静默返回。本层只负责注册与下发；地址发现（discoverUrlFunc_）、
    // 幂等比较、强制重连与 BM 重注册全部由 MetaNetClient::HandleServerChangedNotify 完成。
    MetaNetClientPtr client;
    {
        std::lock_guard<std::mutex> guard(self->mutex_);
        client = self->metaNetClient_;
    }
    if (client == nullptr) {
        MMC_LOG_TRACE("Leader changed but local service stopped, skip");
        return;
    }
    (void)client->HandleServerChangedNotify();
}

void MmcLocalServiceDefault::Stop()
{
    stopRequested_.store(true, std::memory_order_relaxed);
    std::lock_guard<std::mutex> guard(mutex_);
    if (!started_) {
        MMC_LOG_WARN("MmcLocalServiceDefault has not been started" << ", rank: " << options_.rankId);
        return;
    }
    started_ = false;
    StopConfigPolling();

    // 先解绑 UBSIO callback，防止 UBSIO 线程继续投递新事件
    if (ubsIoProxyPtr_ != nullptr) {
        ubsIoProxyPtr_->SetMetaEventCallback(nullptr);
    }

    // 排空已入队的事件
    if (ubsioEventPool_ != nullptr) {
        ubsioEventPool_->Destroy();
    }

    // 回调已解绑、事件已排空，安全停止 UBSIO
    if (ubsIoProxyPtr_ != nullptr) {
        ubsIoProxyPtr_->DestroyUbsIo();
        ubsIoProxyPtr_ = nullptr;
    }

    // 注销 RPC 依赖链路存活，须在断链前发送（best-effort，失败由断链自动清理兜底）
    UnregisterBm();
    // 先断链再销毁 MF：链路的重发现/重连/拷贝回调依赖 MF（etcd leader 发现、ReconnectBm、
    // CopyBlob 均触达 bmProxyPtr_），MF 先销毁会留下链路回调打进死区的窗口
    if (metaNetClient_ != nullptr) {
        metaNetClient_->Stop();
        metaNetClient_ = nullptr;
    }
    DestroyBm();

    std::lock_guard<std::mutex> guardBlob(blobMutex_);
    blobMap_.clear();
    MMC_LOG_TRACE("Stop MmcLocalServiceDefault (" << name_ << ") server " << options_.discoveryURL
                                                  << ", rank: " << options_.rankId);
}

// 初始化进程级 ptracer。必须在 bmProxy->InitBm() 之前调用：其内部 SmemBmInit 会触发 hybm_init，
// 而 ptracer_init 为首次调用生效，晚于 hybm_init 时自定义目录会静默失效。
void MmcLocalServiceDefault::InitPtracer()
{
    // 落盘目录直接取自 options_（成员，生命周期覆盖 ptracer 使用期）；为空时回退默认目录。
    // 仅接受绝对路径：MemFabric 创建目录按绝对路径从根逐级创建，打开落盘文件却按当前工作目录
    // 解析，相对路径会因目录与文件位置不一致返回 ENOENT。
    const std::string configuredPath = options_.ptraceDumpPath;
    std::string dumpPath = DEFAULT_PTRACE_DUMP_PATH;
    if (!configuredPath.empty() && configuredPath.front() != '/') {
        MMC_LOG_WARN("Invalid ptracer dump path [" << configuredPath << "], only absolute path is supported, "
                                                   << "fallback to default path: " << DEFAULT_PTRACE_DUMP_PATH);
    } else if (!configuredPath.empty()) {
        dumpPath = configuredPath;
    }
    ptracer_config_t ptraceConfig{.tracerType = 1, .dumpFilePath = dumpPath.c_str()};
    const auto ptracerRet = ptracer_init(&ptraceConfig);
    if (ptracerRet != MMC_OK) {
        MMC_LOG_WARN("Failed to bind MMC ptracer to MF, result: " << ptracerRet
                                                                  << ", error: " << ptracer_get_last_err_msg());
    }
}

Result MmcLocalServiceDefault::InitBm()
{
    uint32_t initFlags = options_.flags;
    const std::string protocol(options_.dataOpType);
    const std::string deploymentMode(options_.deploymentMode);
    MMC_RETURN_ERROR(MmcSmemBmHelper::ResolveSmemBmFlags(protocol, options_.localDRAMSize, options_.localHBMSize,
                                                         initFlags, deploymentMode == "standalone"),
                     "Invalid protocol and memory config, protocol=" << protocol
                                                                     << ", dramSize=" << options_.localDRAMSize
                                                                     << ", hbmSize=" << options_.localHBMSize);
    mmc_bm_init_config_t initConfig = {.deviceId = options_.deviceId,
                                       .worldSize = options_.worldSize,
                                       .ipPort = options_.bmIpPort,
                                       .hcomUrl = options_.bmHcomUrl,
                                       .logLevel = options_.logLevel,
                                       .logFunc = options_.logFunc,
                                       .flags = initFlags,
                                       .hcomTlsConfig = options_.hcomTlsConfig,
                                       .storeTlsConfig = options_.configStoreTlsConfig};

    uint32_t createFlags = initFlags;
    if (options_.storageEnabled && options_.localDRAMSize > 0) {
        createFlags |= SMEM_BM_FLAG_DRAM_MAP_HOST_VA;
    }
    mmc_bm_create_config_t createConfig = {.id = options_.createId,
                                           .memberSize = options_.worldSize,
                                           .dataOpType = options_.dataOpType,
                                           .tag = options_.tag,
                                           .localDRAMSize = options_.localDRAMSize,
                                           .localMaxDRAMSize = options_.localMaxDRAMSize,
                                           .localHBMSize = options_.localHBMSize,
                                           .localMaxHBMSize = options_.localMaxHBMSize,
                                           .flags = createFlags,
                                           .deploymentMode = deploymentMode};

    MmcBmProxyPtr bmProxy = MmcBmProxyFactory::GetInstance("bmProxyDefault");
    MMC_ASSERT_LOG_AND_RETURN(bmProxy != nullptr, "bmProxy is nullptr", MMC_ERROR);
    InitPtracer();

    Result ret = bmProxy->InitBm(initConfig, createConfig);
    if (ret != MMC_OK) {
        ptracer_uninit();
        return ret;
    }
    options_.rankId = bmProxy->RankId();
    bmProxyPtr_ = bmProxy;
    return ret;
}

Result MmcLocalServiceDefault::UnregisterBm()
{
    MMC_RETURN_ERROR(bmProxyPtr_ == nullptr, "bm proxy has not been initialized.");

    BmUnregisterRequest req;
    req.mediaType_.clear();
    req.rank_ = options_.rankId;
    for (MediaType type = MEDIA_HBM; type != MEDIA_NONE;) {
        if (bmProxyPtr_->GetGva(type) != 0 && bmProxyPtr_->GetCapacity(type) != 0) {
            req.mediaType_.emplace_back(type);
        }
        type = MoveDown(type);
    }
    Response resp;
    // Best-effort unregister: MetaService auto-cleans on link break, so don't block shutdown.
    Result ret = SyncCallMeta(req, resp, BM_UNREGISTER_TIMEOUT_SECOND);
    if (ret || resp.ret_) {
        MMC_LOG_WARN("unregister ret: " << ret << ", respRet: " << resp.ret_);
    }
    return MMC_OK;
}

Result MmcLocalServiceDefault::DestroyBm()
{
    MMC_RETURN_ERROR(bmProxyPtr_ == nullptr, "bm proxy has not been initialized.");
    bmProxyPtr_->DestroyBm();
    ptracer_uninit();
    bmProxyPtr_ = nullptr;
    return MMC_OK;
}

Result MmcLocalServiceDefault::RegisterBm()
{
    MMC_RETURN_ERROR(bmProxyPtr_ == nullptr, "bm proxy has not been initialized.");
    std::unique_lock<std::mutex> lockGuard(blobMutex_);
    return RebuildBm();
}

Result MmcLocalServiceDefault::RebuildBm()
{
    BmRegisterRequest req;
    RegisterBaseInfo(req);

    const bool reportSessions = ubsIoProxyPtr_ == nullptr || req.ssdMetadataSeparated_;
    Response resp;
    for (const auto &entry : blobMap_) {
        for (const auto &backup : entry.second) {
            req.blobList_.emplace_back(entry.first, backup.desc);
            if (reportSessions) {
                req.sessionIds_.push_back(backup.sessionId);
            }
        }
        if (req.blobList_.size() >= static_cast<size_t>(blobRebuildSendMaxCount)) {
            MMC_LOG_DEBUG("mmc meta blob rebuild count " << req.blobList_.size());
            MMC_RETURN_ERROR(SyncCallMeta(req, resp, TIMEOUT_THIRTY), "bm register failed, bmRankId=" << req.rank_);
            MMC_RETURN_ERROR(resp.ret_, "bm register failed, bmRankId=" << req.rank_ << ", retCode=" << resp.ret_);
            req.blobList_.clear();
            req.sessionIds_.clear();
        }
    }

    if (!req.blobList_.empty()) {
        MMC_LOG_DEBUG("mmc meta blob rebuild count " << req.blobList_.size());
        MMC_RETURN_ERROR(SyncCallMeta(req, resp, TIMEOUT_THIRTY), "bm register failed, bmRankId=" << req.rank_);
        MMC_RETURN_ERROR(resp.ret_, "bm register failed, bmRankId=" << req.rank_ << ", retCode=" << resp.ret_);
        req.blobList_.clear();
        req.sessionIds_.clear();
    }

    // An empty registration marks completion after all key batches are processed and reported.
    MMC_RETURN_ERROR(SyncCallMeta(req, resp, TIMEOUT_THIRTY), "bm register failed, bmRankId=" << req.rank_);
    MMC_RETURN_ERROR(resp.ret_, "bm register failed, bmRankId=" << req.rank_ << ", retCode=" << resp.ret_);
    req.blobList_.clear();
    req.sessionIds_.clear();
    return MMC_OK;
}

std::pair<size_t, size_t> MmcLocalServiceDefault::UpdateSsdRebuildBatch(BlobBackupMap::iterator &it,
                                                                        const BlobBackupMap::iterator &batchEnd,
                                                                        const bool *exists)
{
    size_t removedCount = 0;
    size_t supplementedCount = 0;
    for (size_t index = 0; it != batchEnd; ++index) {
        auto &backups = it->second;
        for (auto backup = backups.begin(); backup != backups.end();) {
            if (backup->desc.mediaType_ == MEDIA_SSD && !exists[index]) {
                backup = backups.erase(backup);
                ++removedCount;
            } else {
                ++backup;
            }
        }

        const bool hasSsdDesc = std::any_of(backups.begin(), backups.end(), [](const LocalBlobBackup &backup) {
            return backup.desc.mediaType_ == MEDIA_SSD;
        });

        if (!hasSsdDesc && exists[index] && !backups.empty()) {
            MmcMemBlobDesc ssdDesc = backups.front().desc;
            ssdDesc.gva_ = 0;
            ssdDesc.mediaType_ = MEDIA_SSD;
            ssdDesc.allocSize_ = 0; // SSD 副本不走 allocator 释放，无切块语义
            backups.push_back({ssdDesc, {}});
            ++supplementedCount;
        }

        if (backups.empty()) {
            it = blobMap_.erase(it);
        } else {
            ++it;
        }
    }

    return {removedCount, supplementedCount};
}

Result MmcLocalServiceDefault::ReconnectBm()
{
    MMC_RETURN_ERROR(bmProxyPtr_ == nullptr, "bm proxy has not been initialized.");
    std::unique_lock<std::mutex> lockGuard(blobMutex_);
    if (ubsIoProxyPtr_ == nullptr || ubsIoProxyPtr_->IsSsdMetadataSeparated()) {
        return RebuildBm();
    }

    auto it = blobMap_.begin();
    const auto end = blobMap_.end();
    std::vector<std::string> queryKeys;
    queryKeys.reserve(kSsdRebuildQueryBatchSize);

    while (it != end) {
        queryKeys.clear();
        auto batchEnd = it;
        while (batchEnd != end && queryKeys.size() < kSsdRebuildQueryBatchSize) {
            queryKeys.push_back(batchEnd->first);
            ++batchEnd;
        }

        std::array<bool, kSsdRebuildQueryBatchSize> exists{};
        Result ret = ubsIoProxyPtr_->BatchExist(queryKeys, exists.data());
        if (ret != MMC_OK) {
            exists.fill(false);
            MMC_LOG_WARN("SSD rebuild BatchExist failed, treating batch as missing, keyCount=" << queryKeys.size()
                                                                                               << ", ret=" << ret);
        }

        const auto rebuildCounts = UpdateSsdRebuildBatch(it, batchEnd, exists.data());
        if (rebuildCounts.first != 0) {
            MMC_LOG_INFO("SSD rebuild removed stale backups, keyCount=" << queryKeys.size()
                                                                        << ", removedCount=" << rebuildCounts.first);
        }
        if (rebuildCounts.second != 0) {
            MMC_LOG_INFO("SSD rebuild supplemented backups, keyCount=" << queryKeys.size() << ", supplementedCount="
                                                                       << rebuildCounts.second);
        }
    }
    return RebuildBm();
}

void MmcLocalServiceDefault::RegisterBaseInfo(BmRegisterRequest &req)
{
    req.rank_ = options_.rankId;
    req.backendId_ = ResolveBackendId();
    req.nodeLabel_ = options_.nodeLabel;
    req.role_ = options_.role;
    req.storageEnabled_ = options_.storageEnabled;
    req.ssdMetadataSeparated_ = ubsIoProxyPtr_ != nullptr && ubsIoProxyPtr_->IsSsdMetadataSeparated();
    req.slot_ = ubsIoProxyPtr_ != nullptr ? ubsIoProxyPtr_->FileSlot() : 0;
    for (MediaType type = MEDIA_HBM; type != MEDIA_NONE;) {
        uint64_t gva = bmProxyPtr_->GetGva(type);
        uint64_t capacity = bmProxyPtr_->GetCapacity(type);
        if (gva != 0 && capacity != 0) {
            req.addr_.emplace_back(gva);
            req.mediaType_.emplace_back(type);
            req.capacity_.emplace_back(capacity);
            MMC_LOG_INFO("mmc local register capacity:" << req.capacity_.back() << ", type:" << req.mediaType_.back());
        }
        type = MoveDown(type);
    }
    if (ubsIoProxyPtr_ == nullptr && options_.storageEnabled) {
        MMC_LOG_ERROR("SSD storage enabled but ubsIo proxy not initialized, rank=" << options_.rankId);
    }
    req.blobList_.clear();
}

Result MmcLocalServiceDefault::InitUbsIo(int32_t deviceId, const std::string &confPath)
{
    MmcUbsIoProxyPtr ubsIoProxy = MmcUbsIoProxyFactory::GetInstance("ubsIoProxyDefault");
    MMC_ASSERT_LOG_AND_RETURN(ubsIoProxy != nullptr, "ubsIoProxy is nullptr", MMC_ERROR);
    MMC_ASSERT_LOG_AND_RETURN(metaNetClient_ != nullptr && metaNetClient_->Status(),
                              "metaNetClient_ not ready when registering UBS IO callback", MMC_NOT_INITIALIZED);
    ubsIoProxyPtr_ = ubsIoProxy;

    ubsIoProxy->SetMetaEventCallback([this](int type, const std::vector<std::string> &keys) {
        ubsioEventPool_->Enqueue([this, type, keys]() { HandleUbsIoMetaEvents(type, keys); });
    });

    auto ret = ubsIoProxy->InitUbsIo(deviceId, confPath);
    if (ret != MMC_OK) {
        ubsIoProxy->SetMetaEventCallback(nullptr);
        ubsIoProxyPtr_ = nullptr;
        return ret;
    }

    if (!ubsIoProxyPtr_->IsSsdMetadataSeparated()) {
        ret = RecoverBlob(ubsIoProxy);
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("Failed to recover blobMap from ubs, name=" << name_ << ", ret=" << ret);
            ubsIoProxy->SetMetaEventCallback(nullptr);
            ubsIoProxy->DestroyUbsIo();
            ubsIoProxyPtr_ = nullptr;
            return ret;
        }
    }
    return MMC_OK;
}

Result MmcLocalServiceDefault::RecoverBlob(const MmcUbsIoProxyPtr &ubsIoProxy)
{
    uint64_t recoveredCount = 0;
    bool hasMore = true;
    while (hasMore) {
        const UbsioKvKeyInfo *items = nullptr;
        uint64_t count = 0;
        Result ret = ubsIoProxy->ScanKvCache(items, count, hasMore);
        if (ret != MMC_OK) {
            MMC_LOG_WARN("Failed to scan persisted KV from ubs, skip blobMap recovery, ret=" << ret);
            return ret;
        }
        if (items == nullptr || count == 0) {
            break;
        }
        {
            std::lock_guard<std::mutex> guard(blobMutex_);
            for (uint64_t i = 0; i < count; ++i) {
                const UbsioKvKeyInfo &info = items[i];
                if (info.keyLen == 0 || info.keyLen >= UBSIO_KV_MAX_KEY_SIZE) {
                    MMC_LOG_WARN("Skip invalid persisted KV item, index=" << i);
                    continue;
                }
                std::string key(info.key, info.keyLen);
                MmcMemBlobDesc desc;
                desc.mediaType_ = MEDIA_SSD;
                desc.size_ = info.valueLen;
                desc.gva_ = 0;
                desc.rank_ = options_.rankId;
                blobMap_[key].push_back({desc, {}});
            }
        }
        ubsIoProxy->FreeScanKeyResult(items);
        recoveredCount += count;
    }

    MMC_LOG_INFO("Recovered " << recoveredCount << " persisted keys from ubs into blobMap");
    return MMC_OK;
}

std::string MmcLocalServiceDefault::GetBackupSessionId(const std::string &key, const MmcMemBlobDesc &blob) const
{
    const auto entry = blobMap_.find(key);
    if (entry == blobMap_.end()) {
        return {};
    }
    for (const auto &backup : entry->second) {
        if (backup.desc == blob) {
            return backup.sessionId;
        }
    }
    return {};
}

Result MmcLocalServiceDefault::UpdateMetaBackup(const MetaReplicateRequest &request, std::vector<Result> &results)
{
    if (request.keys_.size() != request.ops_.size() || request.keys_.size() != request.blobs_.size() ||
        (!request.sessionIds_.empty() && request.keys_.size() != request.sessionIds_.size())) {
        MMC_LOG_ERROR("Metadata backup array size mismatch, keyCount:"
                      << request.keys_.size() << ", opCount:" << request.ops_.size() << ", blobCount:"
                      << request.blobs_.size() << ", sessionCount:" << request.sessionIds_.size() << ".");
        return MMC_INVALID_PARAM;
    }
    auto tasks = ProcessBackupMetadata(request, results);
    BatchFlushToSsd(tasks, request.keys_, request.blobs_, results, request.sessionIds_);
    return MMC_OK;
}

Result MmcLocalServiceDefault::BatchStorageStat(const std::vector<std::string> &keys, std::vector<Result> &results,
                                                std::vector<StorageObjectInfo> &infos, bool withSession)
{
    infos.assign(keys.size(), {});
    results.assign(keys.size(), MMC_SSD_NOT_AVAILABLE);
    if (!options_.storageEnabled || ubsIoProxyPtr_ == nullptr || !ubsIoProxyPtr_->IsReady()) {
        return MMC_SSD_NOT_AVAILABLE;
    }
    TP_TRACE_BEGIN(TP_MMC_LOCAL_UBS_IO_BATCH_STAT);
    const auto result = ubsIoProxyPtr_->BatchStat(keys, infos, results, withSession);
    TP_TRACE_END(TP_MMC_LOCAL_UBS_IO_BATCH_STAT, result);
    return result;
}

static bool AddBackup(std::vector<LocalBlobBackup> &backups, const MmcMemBlobDesc &blob, const std::string &sessionId)
{
    const auto existing = std::find_if(backups.begin(), backups.end(), [&blob](const LocalBlobBackup &backup) {
        return backup.desc.mediaType_ == blob.mediaType_;
    });
    if (existing == backups.end()) {
        backups.push_back({blob, sessionId});
        return true;
    }
    if (existing->desc != blob) {
        MMC_LOG_WARN("Duplicate blob backup for the same media, media:" << blob.mediaType_ << ", rank:" << blob.rank_
                                                                        << ".");
        return false;
    }
    if (!sessionId.empty()) {
        existing->sessionId = sessionId;
    }
    return true;
}

bool MmcLocalServiceDefault::EraseBackup(const std::string &key, const MmcMemBlobDesc &blob)
{
    auto it = blobMap_.find(key);
    if (it == blobMap_.end()) {
        MMC_LOG_WARN("Backup remove key not found in blobMap, key:" << key << ".");
        return false;
    }
    auto &backups = it->second;
    const auto backup = std::find_if(backups.begin(), backups.end(),
                                     [&blob](const LocalBlobBackup &entry) { return entry.desc == blob; });
    if (backup == backups.end()) {
        MMC_LOG_WARN("Backup remove blob desc mismatch in blobMap, key:" << key << ", media:" << blob.mediaType_
                                                                         << ", rank:" << blob.rank_ << ".");
        return false;
    }
    backups.erase(backup);
    if (backups.empty()) {
        blobMap_.erase(it);
    }
    return true;
}

bool MmcLocalServiceDefault::AddBackupForFlush(const MetaReplicateRequest &request, size_t index,
                                               const std::string &sessionId, Result &result)
{
    const auto &blob = request.blobs_[index];
    if (!AddBackup(blobMap_[request.keys_[index]], blob, sessionId)) {
        result = MMC_DUPLICATED_OBJECT;
        return false;
    }
    if (request.ops_[index] == META_BACKUP_ADD && blob.mediaType_ == MEDIA_DRAM && ubsIoProxyPtr_ != nullptr &&
        bmProxyPtr_ != nullptr) {
        return true;
    }
    // 回温、非 DRAM 副本或未启用刷盘时只记录元数据。
    result = MMC_OK;
    return false;
}

bool MmcLocalServiceDefault::ApplyBackupOperation(const MetaReplicateRequest &request, size_t index,
                                                  const std::string &sessionId, Result &keyResult,
                                                  std::vector<size_t> &flushTasks)
{
    switch (request.ops_[index]) {
        case META_BACKUP_ADD:
        case META_BACKUP_ADD_REWARM:
            if (AddBackupForFlush(request, index, sessionId, keyResult)) {
                flushTasks.push_back(index);
            }
            return true;
        case META_BACKUP_REMOVE:
            keyResult = EraseBackup(request.keys_[index], request.blobs_[index]) ? MMC_OK : MMC_UNMATCHED_KEY;
            return true;
        default:
            MMC_LOG_ERROR("Unexpected metadata backup operation, key=" << request.keys_[index] << ".");
            return false;
    }
}

std::vector<size_t> MmcLocalServiceDefault::ProcessBackupMetadata(const MetaReplicateRequest &request,
                                                                  std::vector<Result> &keyResults)
{
    const size_t length = request.keys_.size();
    keyResults.resize(length, MMC_ERROR);
    std::vector<size_t> flushTasks;
    std::lock_guard<std::mutex> guard(blobMutex_);
    const std::string emptySessionId;
    const bool separated = ubsIoProxyPtr_ != nullptr && ubsIoProxyPtr_->IsSsdMetadataSeparated();
    const bool keepSessions = !request.sessionIds_.empty() && (ubsIoProxyPtr_ == nullptr || separated);
    size_t unexpectedOps = 0;
    for (size_t i = 0; i < length; i++) {
        if (request.blobs_[i].mediaType_ == MEDIA_SSD && separated) {
            keyResults[i] = MMC_OK;
            continue;
        }
        const auto &sessionId = keepSessions ? request.sessionIds_[i] : emptySessionId;
        if (!ApplyBackupOperation(request, i, sessionId, keyResults[i], flushTasks)) {
            ++unexpectedOps;
        }
    }
    if (unexpectedOps > 0) {
        MMC_LOG_ERROR("ProcessBackupMetadata unexpected op count=" << unexpectedOps << "/" << length);
    }
    return flushTasks;
}

void MmcLocalServiceDefault::CollectFlushParams(const std::vector<size_t> &indices,
                                                const std::vector<std::string> &keys,
                                                const std::vector<MmcMemBlobDesc> &blobs,
                                                std::vector<Result> &keyResults, BatchIoParams &out)
{
    for (size_t idx : indices) {
        uint64_t srcVa = 0;
        TP_TRACE_BEGIN(TP_MMC_META_ASYNC_FLUSH_RESOLVE_VA);
        Result gvaRet = bmProxyPtr_->GvaToVa(blobs[idx].gva_, MEDIA_DRAM, srcVa);
        TP_TRACE_END(TP_MMC_META_ASYNC_FLUSH_RESOLVE_VA, gvaRet);
        if (gvaRet != MMC_OK) {
            MMC_LOG_WARN("Failed to resolve VA for SSD flush, key=" << keys[idx] << ", gva=" << blobs[idx].gva_);
            keyResults[idx] = gvaRet;
            continue;
        }
        out.keys.push_back(keys[idx]);
        out.vas.push_back(reinterpret_cast<void *>(srcVa));
        out.sizes.push_back(blobs[idx].size_);
        out.validIdx.push_back(idx);
    }
}

size_t MmcLocalServiceDefault::ExecuteFlushBatch(BatchIoParams &params, const std::vector<MmcMemBlobDesc> &blobs,
                                                 std::vector<Result> &keyResults)
{
    std::vector<int> batchResults(params.keys.size(), MMC_ERROR);
    const bool separated = ubsIoProxyPtr_->IsSsdMetadataSeparated();
    TP_TRACE_BEGIN(TP_MMC_META_ASYNC_FLUSH_BATCH_PUT);
    Result batchRet = separated ? ubsIoProxyPtr_->BatchPutWithSession(params.keys, params.vas, params.sizes,
                                                                      params.sessionIds, batchResults)
                                : ubsIoProxyPtr_->BatchPut(params.keys, params.vas, params.sizes, batchResults);
    TP_TRACE_END(TP_MMC_META_ASYNC_FLUSH_BATCH_PUT, batchRet);

    size_t successCnt = 0;
    for (size_t i = 0; i < params.keys.size(); ++i) {
        if (batchRet == MMC_OK && batchResults[i] == 0) {
            if (separated) {
                keyResults[params.validIdx[i]] = MMC_OK;
                ++successCnt;
                continue;
            }
            MmcMemBlobDesc ssdDesc = blobs[params.validIdx[i]];
            ssdDesc.mediaType_ = MEDIA_SSD;
            ssdDesc.gva_ = 0;
            ssdDesc.allocSize_ = 0; // SSD 副本不走 allocator 释放，无切块语义
            // 刷盘成功并写入 blobMap 后才返回成功，保证 keyResults 反映完整结果
            {
                std::lock_guard<std::mutex> guard(blobMutex_);
                if (AddBackup(blobMap_[params.keys[i]], ssdDesc, {})) {
                    keyResults[params.validIdx[i]] = MMC_OK;
                    ++successCnt;
                } else {
                    keyResults[params.validIdx[i]] = MMC_DUPLICATED_OBJECT;
                    MMC_LOG_WARN("Failed to record SSD desc in blobMap, key=" << params.keys[i]);
                }
            }
        } else {
            MMC_LOG_WARN("Failed to flush blob to SSD, key=" << params.keys[i] << ", batchRet=" << batchRet
                                                             << ", result=" << batchResults[i]);
            // UBS 返回码与 MMC 错误码不是一个体系，统一映射为 MMC_ERROR，具体码留在日志中
            keyResults[params.validIdx[i]] = MMC_ERROR;
        }
    }
    return successCnt;
}

void MmcLocalServiceDefault::BatchFlushToSsd(const std::vector<size_t> &indices, const std::vector<std::string> &keys,
                                             const std::vector<MmcMemBlobDesc> &blobs, std::vector<Result> &keyResults,
                                             const std::vector<std::string> &sessionIds)
{
    BatchIoParams params;
    CollectFlushParams(indices, keys, blobs, keyResults, params);
    if (params.keys.empty()) {
        if (!indices.empty()) {
            MMC_LOG_WARN("BatchFlushToSsd all GvaToVa failed, count=" << indices.size());
        }
        return;
    }

    if (ubsIoProxyPtr_->IsSsdMetadataSeparated()) {
        params.sessionIds.reserve(params.validIdx.size());
        for (size_t index : params.validIdx) {
            params.sessionIds.push_back(sessionIds.empty() ? std::string{} : sessionIds[index]);
        }
    }
    size_t successCnt = ExecuteFlushBatch(params, blobs, keyResults);
    if (successCnt < indices.size()) {
        MMC_LOG_WARN("BatchFlushToSsd completed, success=" << successCnt << "/" << indices.size());
    } else {
        MMC_LOG_DEBUG("BatchFlushToSsd completed, flushed " << successCnt << " blobs");
    }
}

Result MmcLocalServiceDefault::CopyBlob(const std::string &key, const MmcMemBlobDesc &src, const MmcMemBlobDesc &dst)
{
    if (bmProxyPtr_ == nullptr) {
        MMC_LOG_ERROR("bm proxy is null, src=" << src << ", dst=" << dst);
        return MMC_ERROR;
    }

    if (src.mediaType_ == MEDIA_SSD) {
        // 单条 SSD->DRAM 拷贝已移除：回温统一走 BatchCopyBlob->BatchGet
        MMC_LOG_ERROR("single SSD->DRAM copy is not supported, key=" << key << ", src=" << src << ", dst=" << dst);
        return MMC_ERROR;
    }
    auto ret = bmProxyPtr_->Copy(src.gva_, dst.gva_, dst.size_, SMEMB_COPY_G2G);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("bm put failed:" << ret << ", src=" << src << ", dst=" << dst);
        return MMC_ERROR;
    }
    MMC_LOG_DEBUG("G2G copy ok, key=" << key << ", size=" << dst.size_);
    return MMC_OK;
}

Result MmcLocalServiceDefault::BlobDelete(const std::string &key, const MmcMemBlobDesc &blob)
{
    MMC_LOG_DEBUG("delete blob, key=" << key << ", rank=" << blob.rank_);

    if (ubsIoProxyPtr_ == nullptr) {
        MMC_LOG_ERROR("ubsIo proxy is null or ssd disabled, key=" << key);
        return MMC_SSD_NOT_AVAILABLE;
    }

    if (blob.mediaType_ != MEDIA_SSD) {
        MMC_LOG_ERROR("blob type is mismatch, expected SSD(" << MEDIA_SSD << "), got " << blob.mediaType_
                                                             << ", key=" << key);
        return MMC_ERROR;
    }

    Result ret = ubsIoProxyPtr_->Delete(key);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("ubsIo delete failed:" << ret << ", key=" << key << ", rank=" << blob.rank_);
        return ret;
    }
    MMC_LOG_DEBUG("Deleted blob successfully, key=" << key);
    return MMC_OK;
}

std::string MmcLocalServiceDefault::ResolveBackendId()
{
    // 优先级：显式配置（Python API / 配置文件）> 环境变量 > 本机 IP 兜底
    if (options_.backendId[0] != '\0') {
        return std::string(options_.backendId);
    }

    std::string envBackendId = SafeGetEnv("MMC_LOCAL_SERVICE_BACKEND_ID");
    if (!envBackendId.empty()) {
        return envBackendId;
    }

    // 最后兜底：取本机第一个可用 IP。同一个节点的多个 LocalService 会得到同一个值，
    // 正好满足「同机共享 backendId」的亲和分组语义，避免未配置时被排除在 local_first 分布表之外。
    std::string localIp = TryFindLinuxFirstIp();
    if (!localIp.empty()) {
        MMC_LOG_INFO("backend_id is not set in config/env, fallback to local ip "
                     << localIp
                     << "; set ock.mmc.local_service.backend_id or MMC_LOCAL_SERVICE_BACKEND_ID to override");
        return localIp;
    }

    // 走到这里说明「配置 / 环境变量 / 本机 IP 兜底」全部失效。LocalService 侧看不到 MetaService 的
    // alloc_strategy，无法判断当前是否为 local_first，因此只提示风险，不做校验。
    MMC_LOG_WARN("backend_id is not set in config/env and the local-ip fallback also found no usable address; "
                 "backend_id will be empty. If MetaService is running with alloc_strategy=local_first, this rank "
                 "will not appear in the write distribution: it stays writable, but is starved by priority and "
                 "only receives data when allocation falls back to ALLOC_RANDOM. It still contributes DRAM "
                 "capacity, so the pool looks bigger than the capacity actually in use");
    return std::string();
}
Result MmcLocalServiceDefault::ResolveNodeLabel()
{
    if (options_.nodeLabel[0] != '\0') {
        MMC_VALIDATE_RETURN(strnlen(options_.nodeLabel, sizeof(options_.nodeLabel)) < sizeof(options_.nodeLabel),
                            NODE_LABEL_REQUIREMENT, MMC_INVALID_PARAM);
        return MMC_OK;
    }

    const std::string envNodeLabel = SafeGetEnv("MMC_LOCAL_SERVICE_NODE_LABEL");
    MMC_VALIDATE_RETURN(IsValidNodeLabel(envNodeLabel), "MMC_LOCAL_SERVICE_NODE_LABEL: " << NODE_LABEL_REQUIREMENT,
                        MMC_INVALID_PARAM);
    SafeCopy(envNodeLabel, options_.nodeLabel, sizeof(options_.nodeLabel));
    return MMC_OK;
}

std::vector<Result> MmcLocalServiceDefault::BatchCopyBlob(const std::vector<std::string> &keys,
                                                          const std::vector<MmcMemBlobDesc> &srcBlobs,
                                                          const std::vector<MmcMemBlobDesc> &dstBlobs)
{
    size_t count = keys.size();
    if (count == 0) {
        return {};
    }

    std::vector<Result> results(count, MMC_ERROR);
    if (count != srcBlobs.size() || count != dstBlobs.size()) {
        MMC_LOG_ERROR("size mismatch in batch copy, keys=" << count << ", srcBlobs=" << srcBlobs.size()
                                                           << ", dstBlobs=" << dstBlobs.size());
        return std::vector<Result>(count, MMC_INVALID_PARAM);
    }

    if (bmProxyPtr_ == nullptr) {
        MMC_LOG_ERROR("bm proxy is null in batch copy");
        return results;
    }

    bool srcIsSsd = (srcBlobs[0].mediaType_ == MEDIA_SSD);
    bool dstIsSsd = (dstBlobs[0].mediaType_ == MEDIA_SSD);

    if (!srcIsSsd && !dstIsSsd) {
        for (size_t i = 0; i < count; ++i) {
            results[i] = CopyBlob(keys[i], srcBlobs[i], dstBlobs[i]);
        }
        return results;
    }

    if (ubsIoProxyPtr_ == nullptr) {
        MMC_LOG_ERROR("ubsIo proxy unavailable for batch copy");
        return std::vector<Result>(count, MMC_SSD_NOT_AVAILABLE);
    }

    BatchIoParams params;
    CollectBatchIoParams(keys, srcBlobs, dstBlobs, srcIsSsd, results, params);
    ExecuteBatchIo(params, srcIsSsd, results);

    return results;
}

static bool ValidCopyBlob(const std::string &key, const MmcMemBlobDesc &src, const MmcMemBlobDesc &dst, bool srcIsSsd,
                          Result &result)
{
    if (srcIsSsd && src.size_ > dst.size_) {
        MMC_LOG_ERROR("Source size " << src.size_ << " exceeds destination size " << dst.size_ << ", key=" << key
                                     << ".");
        return false;
    }
    if (!srcIsSsd && (src.gva_ == 0 || src.size_ == 0)) {
        MMC_LOG_ERROR("Invalid source blob in batch copy, key=" << key << ", size=" << src.size_ << ".");
        result = MMC_INVALID_PARAM;
        return false;
    }
    return true;
}

void MmcLocalServiceDefault::CollectBatchIoParams(const std::vector<std::string> &keys,
                                                  const std::vector<MmcMemBlobDesc> &srcBlobs,
                                                  const std::vector<MmcMemBlobDesc> &dstBlobs, bool srcIsSsd,
                                                  std::vector<Result> &results, BatchIoParams &out)
{
    size_t count = keys.size();
    if (srcBlobs.size() < count || dstBlobs.size() < count || results.size() < count) {
        MMC_LOG_ERROR("size mismatch in batch copy, keys=" << count << ", srcBlobs=" << srcBlobs.size() << ", dstBlobs="
                                                           << dstBlobs.size() << ", results=" << results.size());
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        if (!ValidCopyBlob(keys[i], srcBlobs[i], dstBlobs[i], srcIsSsd, results[i])) {
            continue;
        }
        const auto &memoryBlob = srcIsSsd ? dstBlobs[i] : srcBlobs[i];
        uint64_t va = 0;
        const auto ret = bmProxyPtr_->GvaToVa(memoryBlob.gva_, static_cast<MediaType>(memoryBlob.mediaType_), va);
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("GVA to VA failed, key=" << keys[i] << ", sourceIsSsd=" << srcIsSsd << ", ret=" << ret
                                                   << ".");
            results[i] = ret;
            continue;
        }
        out.keys.push_back(keys[i]);
        out.vas.push_back(reinterpret_cast<void *>(va));
        out.sizes.push_back(srcBlobs[i].size_);
        out.validIdx.push_back(i);
        if (!srcIsSsd && ubsIoProxyPtr_->IsSsdMetadataSeparated()) {
            std::lock_guard<std::mutex> guard(blobMutex_);
            out.sessionIds.push_back(GetBackupSessionId(keys[i], srcBlobs[i]));
        }
    }
}

void MmcLocalServiceDefault::ExecuteBatchIo(BatchIoParams &params, bool srcIsSsd, std::vector<Result> &results)
{
    if (params.keys.empty()) {
        return;
    }
    std::vector<int> batchResults(params.keys.size(), MMC_ERROR);
    Result batchRet = MMC_ERROR;
    if (srcIsSsd) {
        TP_TRACE_BEGIN(TP_MMC_LOCAL_UBS_IO_BATCH_GET);
        batchRet = ubsIoProxyPtr_->BatchGet(params.keys, params.vas.data(), params.sizes, batchResults);
        TP_TRACE_END(TP_MMC_LOCAL_UBS_IO_BATCH_GET, batchRet);
    } else {
        TP_TRACE_BEGIN(TP_MMC_LOCAL_UBS_IO_BATCH_PUT);
        batchRet = ubsIoProxyPtr_->IsSsdMetadataSeparated()
                       ? ubsIoProxyPtr_->BatchPutWithSession(params.keys, params.vas, params.sizes, params.sessionIds,
                                                             batchResults)
                       : ubsIoProxyPtr_->BatchPut(params.keys, params.vas, params.sizes, batchResults);
        TP_TRACE_END(TP_MMC_LOCAL_UBS_IO_BATCH_PUT, batchRet);
    }
    for (size_t j = 0; j < params.keys.size(); ++j) {
        if (params.validIdx[j] >= results.size()) {
            MMC_LOG_ERROR("validIdx out of range, idx=" << params.validIdx[j] << ", results.size=" << results.size());
            continue;
        }
        if (batchRet == MMC_OK && batchResults[j] == 0) {
            results[params.validIdx[j]] = MMC_OK;
            MMC_LOG_DEBUG("batch copy ok, direction=" << (srcIsSsd ? "get" : "put") << ", key=" << params.keys[j]
                                                      << ", size=" << params.sizes[j]);
        } else {
            MMC_LOG_ERROR("batch copy failed, direction=" << (srcIsSsd ? "get" : "put") << ", key=" << params.keys[j]
                                                          << " batchRet: " << batchRet
                                                          << " indexRet: " << batchResults[j]);
        }
    }
}
size_t MmcLocalServiceDefault::RemoveLocalSsdBackups(const std::vector<std::string> &keys)
{
    size_t removedCount = 0;
    std::lock_guard<std::mutex> guard(blobMutex_);
    for (const auto &key : keys) {
        auto it = blobMap_.find(key);
        if (it == blobMap_.end()) {
            continue;
        }
        auto &backups = it->second;
        const auto oldSize = backups.size();
        backups.erase(std::remove_if(backups.begin(), backups.end(),
                                     [this](const LocalBlobBackup &backup) {
                                         return backup.desc.mediaType_ == MEDIA_SSD &&
                                                backup.desc.rank_ == options_.rankId;
                                     }),
                      backups.end());
        removedCount += oldSize - backups.size();
        if (backups.empty()) {
            blobMap_.erase(it);
        }
    }
    return removedCount;
}

void MmcLocalServiceDefault::HandleUbsIoMetaEvents(int type, const std::vector<std::string> &keys)
{
    if (keys.empty()) {
        return;
    }
    if (type != UBSIO_META_DELETE) {
        MMC_LOG_ERROR("unknown UBS IO meta event type=" << type << ", keyCount=" << keys.size());
        return;
    }

    // UBS IO has already deleted the data. Clean the recovery descriptors even when Meta is unavailable,
    // and release blobMutex_ before the RPC. A failed notification must not restore stale SSD descriptors.
    const auto removedCount = RemoveLocalSsdBackups(keys);
    MMC_LOG_DEBUG("UBS IO meta DELETE local cleanup, keyCount=" << keys.size() << ", removedCount=" << removedCount);
    if (metaNetClient_ == nullptr) {
        MMC_LOG_WARN("metaNetClient_ is nullptr, skipping UBS IO meta DELETE RPC, keyCount=" << keys.size());
        return;
    }

    UbsIoMetaDeleteRequest request;
    request.rank_ = options_.rankId;
    request.keys_ = keys;
    UbsIoMetaDeleteResponse response;
    TP_TRACE_BEGIN(TP_MMC_UBS_IO_META_DELETE_RPC);
    Result ret = SyncCallMeta(request, response, TIMEOUT_THIRTY);
    TP_TRACE_END(TP_MMC_UBS_IO_META_DELETE_RPC, ret);
    if (ret != MMC_OK || response.ret_ != MMC_OK) {
        MMC_LOG_WARN("UBS IO meta DELETE RPC failed, ret=" << ret << ", resp=" << response.ret_
                                                           << ", keyCount=" << keys.size());
    } else {
        MMC_LOG_DEBUG("UBS IO meta DELETE RPC success, keyCount=" << keys.size());
    }
}

void MmcLocalServiceDefault::StartConfigPolling()
{
    struct stat fileStat;
    if (stat(options_.configFilePath, &fileStat) == 0) {
        lastConfigMtime_ = fileStat.st_mtime;
    } else {
        MMC_LOG_WARN("Failed to stat config file: " << options_.configFilePath);
    }

    auto periodicTask = MmcPeriodicTaskFactory::GetInstance();
    if (periodicTask == nullptr) {
        MMC_LOG_ERROR("Failed to get periodic task instance for config polling");
        return;
    }

    auto ret = periodicTask->RegisterTask(configPollTaskName, options_.dynamicConfigInterval, [this]() {
        struct stat fileStat {};
        if (stat(options_.configFilePath, &fileStat) != 0) {
            MMC_LOG_WARN("Failed to stat config file: " << options_.configFilePath);
            return;
        }
        const bool fileModified = (fileStat.st_mtime != lastConfigMtime_);
        lastConfigMtime_ = fileStat.st_mtime;
        if (fileModified) {
            // Full reload: re-read the file, re-resolve all URL domains, apply changes.
            MMC_LOG_TRACE("Config file modified, reloading...");
            auto ret = UpdateConfig();
            if (ret != MMC_OK) {
                MMC_LOG_WARN("Failed to update config, will retry next cycle, ret=" << ret);
            }
            return;
        }
        // File unchanged: only re-resolve config_store_url from the preserved
        // domain so a DNS repoint (no file change) is still picked up and fed to
        // the BM via UpdateStoreUrl. Cheap: a single getaddrinfo, no file read.
        ReResolveStoreUrl();
    });
    if (!ret) {
        MMC_LOG_ERROR("Failed to register config polling task");
        return;
    }
    if (!periodicTask->IsRunning() && !periodicTask->Start()) {
        MMC_LOG_ERROR("Failed to start periodic task scheduler for config polling");
        return;
    }
    MMC_LOG_TRACE("Config polling task registered, interval: " << options_.dynamicConfigInterval
                                                               << "s, file: " << options_.configFilePath);
}

void MmcLocalServiceDefault::StopConfigPolling()
{
    auto periodicTask = MmcPeriodicTaskFactory::GetInstance();
    if (periodicTask != nullptr) {
        periodicTask->UnregisterTask(configPollTaskName);
    }
}

void MmcLocalServiceDefault::UpdateConfigStoreUrl(const mmc_local_service_config_t &newServiceConfig)
{
    // Compare and update config_store_url (bmIpPort)
    std::string oldStoreUrl(options_.bmIpPort);
    std::string newStoreUrl(newServiceConfig.bmIpPort);
    // Always refresh the preserved domain so subsequent ReResolveStoreUrl cycles
    // re-resolve the latest configured domain (covers a domain change in the file).
    SafeCopy(newServiceConfig.bmIpPortDomain, options_.bmIpPortDomain, DISCOVERY_URL_SIZE);
    if (oldStoreUrl != newStoreUrl) {
        MMC_LOG_TRACE("config_store_url changed from " << oldStoreUrl << " to " << newStoreUrl);
        if (bmProxyPtr_ != nullptr) {
            if (auto ret = bmProxyPtr_->UpdateStoreUrl(newStoreUrl); ret == MMC_OK) {
                SafeCopy(newStoreUrl, options_.bmIpPort, DISCOVERY_URL_SIZE);
            } else {
                MMC_LOG_ERROR("Failed to update bm store URL, ret=" << ret << ", url=" << newStoreUrl);
            }
        }
    }
}

Result MmcLocalServiceDefault::UpdateConfig()
{
    ClientConfig newConfig;
    if (!newConfig.LoadFromFile(options_.configFilePath)) {
        MMC_LOG_ERROR("Failed to load config from file: " << options_.configFilePath);
        return MMC_ERROR;
    }

    mmc_local_service_config_t newServiceConfig{};
    newConfig.GetLocalServiceConfig(newServiceConfig);

    // Compare and update meta_service_url (discoveryURL)
    std::string oldMetaUrl(options_.discoveryURL);
    std::string newMetaUrl(newServiceConfig.discoveryURL);
    if (oldMetaUrl != newMetaUrl) {
        MMC_LOG_TRACE("meta_service_url changed from " << oldMetaUrl << " to " << newMetaUrl);
        if (metaNetClient_ != nullptr) {
            if (auto ret = metaNetClient_->UpdateServerUrl(newMetaUrl); ret == MMC_OK) {
                SafeCopy(newMetaUrl, options_.discoveryURL, DISCOVERY_URL_SIZE);
            } else {
                MMC_LOG_ERROR("Failed to update meta net client server URL, ret=" << ret << ", url=" << newMetaUrl);
            }
        }
    }

    UpdateConfigStoreUrl(newServiceConfig);

    // Compare and update log_level: process-wide MmcOutLogger is owned by the process-level
    // polling task; here we only push the new level to the BM/smem logger.
    if (options_.logLevel != newServiceConfig.logLevel) {
        MMC_LOG_TRACE("log_level changed from " << options_.logLevel << " to " << newServiceConfig.logLevel);
        if (bmProxyPtr_ == nullptr) {
            MMC_LOG_WARN("BM proxy not started, log level update deferred");
        } else if (auto ret = bmProxyPtr_->UpdateLogLevel(newServiceConfig.logLevel); ret == MMC_OK) {
            options_.logLevel = newServiceConfig.logLevel;
        } else {
            MMC_LOG_WARN("Failed to update bm log level to " << newServiceConfig.logLevel << ", ret=" << ret);
        }
    }

    return MMC_OK;
}

void MmcLocalServiceDefault::ReResolveStoreUrl()
{
    // No domain preserved (config_store_url was a literal IP): nothing to re-resolve.
    if (options_.bmIpPortDomain[0] == '\0') {
        return;
    }
    const std::string domain(options_.bmIpPortDomain);
    const std::string resolved = Configuration::ResolveUrlField(domain, "config_store_url");
    // ResolveUrlField returns the original domain when resolution failed, or the
    // same value when it is already a literal IP; in both cases there is no new IP.
    if (resolved.empty() || resolved == domain || resolved == options_.bmIpPort) {
        return;
    }
    MMC_LOG_TRACE("config_store_url re-resolved from " << options_.bmIpPort << " to " << resolved);
    if (bmProxyPtr_ == nullptr || bmProxyPtr_->UpdateStoreUrl(resolved) != MMC_OK) {
        MMC_LOG_WARN("Failed to update bm store URL to " << resolved << ", will retry next cycle");
        return;
    }
    SafeCopy(resolved, options_.bmIpPort, DISCOVERY_URL_SIZE);
}

} // namespace mmc
} // namespace ock
