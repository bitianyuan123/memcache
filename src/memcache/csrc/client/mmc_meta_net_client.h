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

#ifndef SMEM_MMC_META_NET_CLIENT_H
#define SMEM_MMC_META_NET_CLIENT_H

#include <atomic>
#include <chrono>
#include <thread>

#include "mmc_types.h"
#include "mmc_local_common.h"
#include "mmc_net_engine.h"
#include "mmc_blob_common.h"
#include "mmc_thread_pool.h"

namespace ock {
namespace mmc {
constexpr int NET_RETRY_COUNT = 180;
constexpr int TIMEOUT_60_SECONDS = 60;
constexpr int SYNC_CALL_INTERVAL = 200;
constexpr int FIRST_RETRY = 1;
constexpr int RETRY_LOG_INTERVAL = 10;

struct MetaReplicateRequest;
using ClientRetryHandler = std::function<int32_t(void)>;
using ClientReplicateHandler = std::function<Result(const MetaReplicateRequest &, std::vector<Result> &)>;
using ClientBlobCopyHandler =
    std::function<int32_t(const std::string &key, const MmcMemBlobDesc &src, const MmcMemBlobDesc &dst)>;
using ClientBlobDeleteHandler = std::function<int32_t(const std::string &key, const MmcMemBlobDesc &blob)>;
using ClientBatchBlobCopyHandler =
    std::function<std::vector<Result>(const std::vector<std::string> &keys, const std::vector<MmcMemBlobDesc> &srcBlobs,
                                      const std::vector<MmcMemBlobDesc> &dstBlobs)>;
using ClientBatchStorageStatHandler =
    std::function<Result(const std::vector<std::string> &keys, std::vector<Result> &results,
                         std::vector<StorageObjectInfo> &infos, bool withSession)>;
using UrlResolver = std::function<bool(const std::string &url, std::string &ip, uint16_t &port)>;
using DiscoverUrlFunc = std::function<std::string()>;
class MetaNetClient : public MmcReferable {
public:
    explicit MetaNetClient(const std::string &serverUrl, const std::string &inputName = "");

    ~MetaNetClient() override;

    /**
     * @brief Start the net client to meta net server
     *
     * @param config       [in] mmc client config
     * @return 0 if successful
     */
    Result Start(const NetEngineOptions &config);

    /**
     * @brief Stop the net client
     */
    void Stop();

    /**
     * @brief Connect to net server
     *
     * @param url          [in] url of net server
     * @param ignoreRankId [in] announce the local rank id as invalid (UINT64_MAX)
     * @return 0 if successful
     */
    Result Connect(const std::string &url, bool ignoreRankId = false);

    /**
     * @brief Force re-resolve the server URL and reconnect.
     *
     * Re-resolves serverUrl_ (so a repointed DNS record is picked up) and force
     * re-establishes the peer link. Used for proactive DNS failover and by the
     * link-broken retry path.
     * @return 0 if successful
     */
    Result Reconnect();

    /**
     * @brief Override the URL->ip:port resolver (default uses getaddrinfo).
     *
     * Intended for tests that simulate DNS switching without real DNS, and for
     * deployments that need a custom resolver.
     */
    void SetUrlResolver(const UrlResolver &resolver)
    {
        resolver_ = resolver;
    }

    /**
     * @brief Update server URL for reconnection without disconnecting current connection.
     * When the connection breaks, HandleLinkBroken will use the new URL to reconnect.
     * @param url          [in] new url of net server
     * @return 0 if successful
     */
    Result UpdateServerUrl(const std::string &url);

    /**
     * @brief Handle the leader/server change notification (from HA leader-change callback).
     *
     * Self-contained reconnect flow driven by discoverUrlFunc_: on every attempt the
     * leader address is re-discovered, compared with the current ip_/port_ and the peer
     * link re-established when different, followed by retryHandler_ (re-register BM on
     * the new leader). Retries up to retryCount_ times with a 2s sleep between attempts.
     *
     * Idempotent: if the discovered address equals the current one -- e.g.
     * HandleLinkBroken already completed the switch, or the leader address did not
     * actually change -- nothing happens and the healthy connection is left untouched.
     * Does nothing when discoverUrlFunc_ is not registered (nowhere to learn the new
     * address from, same policy as HandleLinkBroken).
     *
     * @return 0 if reconnected (and retryHandler_ succeeded), already on the target
     *         server, or no discoverUrlFunc_; error otherwise
     */
    Result HandleServerChangedNotify();

    /**
     * @brief Discover the leader address via discoverUrlFunc_ and apply it to the
     * client state when it differs from the current one.
     *
     * Shared single-attempt discover step of HandleLinkBroken's and
     * HandleServerChangedNotify's retry loops: discovers the url, resolves it,
     * compares with the current ip_/port_ (actual connected address, assigned only
     * after ResolveAndConnect succeeds) and updates serverUrl_ when different.
     * Never writes ip_/port_ -- they reflect the actual connection, not the desired
     * target. Does not touch the connection itself -- reconnection stays the
     * caller's job (ResolveAndConnect).
     *
     * @param switched    [out] true: state updated to a different address, caller
     *                    should reconnect; false: discovered address equals the
     *                    current one (idempotent, nothing modified)
     * @return 0 if the address was applied or already current; error if not
     *         discoverable yet (empty/unresolvable, caller may retry later)
     */
    Result ApplyDiscoveredServerUrl(bool &switched);

    /**
     * @brief Do sync call to net server, returned if server response or timeout
     *
     * @tparam REQ         [in] request class type
     * @tparam RESP        [in] response class type
     * @param req          [in] request
     * @param resp         [in/out] response
     * @param timeoutInMilliSecond [in] timeout in millisecond
     * @return
     */
    template<typename REQ, typename RESP>
    Result SyncCall(const REQ &req, RESP &resp, int32_t timeoutInMilliSecond)
    {
        Result ret = MMC_ERROR;
        MMC_ASSERT_LOG_AND_RETURN(engine_.Get() != nullptr, "engine_.Get() is nullptr", ret);

        auto start = std::chrono::high_resolution_clock::now();
        // 预计算超时时间点（开始时间 + 超时毫秒数）
        const auto timeoutTime = start + std::chrono::milliseconds(timeoutInMilliSecond);
        int retryCount = 0; // 记录重试次数
        do {
            ret = engine_->Call(rankId_, req.msgId, req, resp, TIMEOUT_60_SECONDS);
            if (ret != MMC_LINK_NOT_FOUND && ret != MMC_TIMEOUT) {
                break;
            }

            // 检查是否已超时（避免无效休眠）
            auto now = std::chrono::high_resolution_clock::now();
            if (now >= timeoutTime) {
                break;
            }

            // 计算剩余时间，避免休眠超过超时时间
            auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(timeoutTime - now).count();
            auto sleepTime = std::min(remaining, (int64_t)SYNC_CALL_INTERVAL);
            std::this_thread::sleep_for(std::chrono::milliseconds(sleepTime));
            retryCount++;
            if (retryCount == FIRST_RETRY || retryCount % RETRY_LOG_INTERVAL == 0) {
                MMC_LOG_DEBUG("SyncCall retry " << retryCount << ", ret=" << ret);
            }
        } while (true);

        auto now = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count();
        MMC_RETURN_ERROR(ret,
                         "SyncCall failed, retry " << retryCount << ", and last for " << duration << " milliseconds");

        MMC_LOG_DEBUG("SyncCall successfully, retry " << retryCount << ", and last for " << duration
                                                      << " milliseconds");
        return ret;
    }

    /**
     * @brief Get status of net client
     *
     * @return status
     */
    bool Status();

    void RegisterRetryHandler(const ClientRetryHandler &retryHandler, const ClientReplicateHandler &replicateHandler,
                              const ClientBlobCopyHandler &blobCopyHandler,
                              const ClientBlobDeleteHandler &blobDeleteHandler = nullptr,
                              const ClientBatchBlobCopyHandler &batchBlobCopyHandler = nullptr)
    {
        retryHandler_ = retryHandler;
        replicateHandler_ = replicateHandler;
        blobCopyHandler_ = blobCopyHandler;
        blobDeleteHandler_ = blobDeleteHandler;
        batchBlobCopyHandler_ = batchBlobCopyHandler;
    }

    void RegisterStorageHandler(const ClientBatchStorageStatHandler &batchStorageStatHandler)
    {
        batchStorageStatHandler_ = batchStorageStatHandler;
    }

    void SetBackupPool(const MmcThreadPoolPtr &pool)
    {
        backupPool_ = pool;
    }

    void RegisterDiscoverUrlFunc(DiscoverUrlFunc func)
    {
        discoverUrlFunc_ = std::move(func);
    }

private:
    Result HandleMetaReplicate(const NetContextPtr &context);
    Result HandlePing(const NetContextPtr &context);
    Result HandleLinkBroken(const NetLinkPtr &link);
    Result HandleBlobCopy(const NetContextPtr &context);
    Result HandleBlobDelete(const NetContextPtr &context);
    Result HandleBatchBlobCopy(const NetContextPtr &context);
    Result HandleBatchStorageStat(const NetContextPtr &context);
    Result ResolveAndConnect(bool isForce);

private:
    NetEnginePtr engine_;
    NetLinkPtr link2Index_ = nullptr;
    uint16_t rankId_ = UINT16_MAX;
    bool ignoreRankId_ = false;
    std::string ip_ = "";
    uint64_t port_ = 5000U;
    const uint32_t retryCount_ = NET_RETRY_COUNT;
    ClientRetryHandler retryHandler_ = nullptr;
    ClientReplicateHandler replicateHandler_ = nullptr;
    ClientBlobCopyHandler blobCopyHandler_ = nullptr;
    ClientBlobDeleteHandler blobDeleteHandler_ = nullptr;
    ClientBatchBlobCopyHandler batchBlobCopyHandler_ = nullptr;
    ClientBatchStorageStatHandler batchStorageStatHandler_ = nullptr;
    MmcThreadPoolPtr backupPool_;
    DiscoverUrlFunc discoverUrlFunc_;
    std::string serverUrl_;
    UrlResolver resolver_;

    /* Protects started_, ip_, port_, serverUrl_ from concurrent access between
     * UpdateServerUrl (config polling thread) and HandleLinkBroken (IO callback thread). */
    std::mutex mutex_;
    bool started_ = false;
    std::atomic<bool> stopping_ = false;
    // 防止 HandleLinkBroken 与 HandleServerChangedNotify 并发重连
    std::atomic<bool> reconnecting_{false};
    std::string name_;
};

inline bool MetaNetClient::Status()
{
    std::lock_guard<std::mutex> ld(mutex_);
    return started_;
}

using MetaNetClientPtr = MmcRef<MetaNetClient>;

class MetaNetClientFactory : public MmcReferable {
public:
    static MmcRef<MetaNetClient> GetInstance(const std::string &serverUrl, const std::string inputName = "")
    {
        std::lock_guard<std::mutex> lock(instanceMutex_);
        std::string key = serverUrl + inputName;
        auto it = instances_.find(key);
        if (it == instances_.end()) {
            MmcRef<MetaNetClient> instance = new (std::nothrow) MetaNetClient(serverUrl, inputName);
            if (instance == nullptr) {
                MMC_LOG_ERROR("new MetaNetClient failed, probably out of memory");
                return nullptr;
            }
            instances_[key] = instance;
            return instance;
        }
        return it->second;
    }

private:
    static std::map<std::string, MmcRef<MetaNetClient>> instances_;
    static std::mutex instanceMutex_;
};
} // namespace mmc
} // namespace ock
#endif // SMEM_MMC_META_NET_CLIENT_H
