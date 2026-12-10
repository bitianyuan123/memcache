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

#include "mmc_meta_backup_mgr_default.h"

#include "mmc_meta_backup_mgr_factory.h"
#include "mmc_mem_obj_meta.h"
#include "mmc_msg_client_meta.h"
#include "mmc_ptracer.h"

namespace ock {
namespace mmc {

namespace {
constexpr int ASYNC_FLUSH_RPC_TIMEOUT_SECOND = 60;
constexpr std::chrono::seconds kDrainRankTimeout{30};
} // namespace

std::map<std::string, MmcRef<MMCMetaBackUpMgr>> MMCMetaBackUpMgrFactory::instances_;
std::mutex MMCMetaBackUpMgrFactory::instanceMutex_;

void MMCMetaBackUpMgrDefault::BackupThreadFunc()
{
    auto interval = std::chrono::milliseconds(asyncFlushIntervalMs_);
    while (true) {
        {
            std::unique_lock<std::mutex> lock(backupThreadLock_);
            backupThreadCv_.wait_for(lock, interval, [this] { return !backupListsByRank_.empty() || !started_; });
        }
        if (!started_) {
            MMC_LOG_TRACE("backup thread destroy, thread id " << pthread_self());
            break;
        }

        SendBackup2Local();
    }
}

void MMCMetaBackUpMgrDefault::TakePendingBackups(std::map<uint32_t, std::vector<MetaBackUpOperate>> &rankGroups)
{
    std::lock_guard<std::mutex> lg(backupThreadLock_);
    const size_t batchLimit = asyncFlushBatchLimit_;
    for (auto it = backupListsByRank_.begin(); it != backupListsByRank_.end();) {
        const uint32_t rank = it->first;
        if (drainingRanks_.count(rank) != 0) {
            backupPendingCount_ -= it->second.size();
            it = backupListsByRank_.erase(it);
            continue;
        }
        auto &group = rankGroups[rank];
        auto &pending = it->second;
        while (!pending.empty() && group.size() < batchLimit) {
            group.push_back(std::move(pending.front()));
            pending.pop_front();
            --backupPendingCount_;
        }
        if (pending.empty()) {
            it = backupListsByRank_.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &[rank, entries] : rankGroups) {
        if (!entries.empty()) {
            // 表示该 rank 有一批备份正在执行
            ++inFlightBackups_[rank];
        }
    }
}

void MMCMetaBackUpMgrDefault::SendBackup2Local()
{
    if (metaNetServer_ == nullptr) {
        MMC_LOG_WARN("MMCMetaBackUpMgr back up net not start");
        return;
    }

    std::map<uint32_t, std::vector<MetaBackUpOperate>> rankGroups;
    TakePendingBackups(rankGroups);

    if (rankGroups.empty()) {
        return;
    }

    MMC_LOG_DEBUG("Backup sending " << rankGroups.size() << " rank groups");
    if (backupPool_ != nullptr) {
        std::vector<std::future<void>> futures;
        for (auto &[rank, entries] : rankGroups) {
            auto future = backupPool_->Enqueue([this, rank, &entries]() { SendBackupForRank(rank, entries); });
            if (!future.valid()) {
                // 线程池不可用（如正在停止），原地处理，保证备份/刷盘请求不丢
                MMC_LOG_WARN("backup pool unavailable, send backup for rank=" << rank << " inline");
                SendBackupForRank(rank, entries);
                continue;
            }
            futures.push_back(std::move(future));
        }
        for (auto &f : futures) {
            f.wait();
        }
    } else {
        for (auto &[rank, entries] : rankGroups) {
            SendBackupForRank(rank, entries);
        }
    }
}

void MMCMetaBackUpMgrDefault::CompleteBackup(uint32_t rank, const MetaReplicateRequest &request,
                                             const Response &response)
{
    if (!onAsyncFlushComplete_) {
        return;
    }

    if (response.keyResults_.size() != request.ops_.size()) {
        MMC_LOG_ERROR("keyResults size mismatch, response=" << response.keyResults_.size()
                                                            << ", request=" << request.ops_.size());
        return;
    }

    std::vector<std::pair<std::string, MmcMemBlobDesc>> flushedBlobs;
    for (size_t i = 0; i < response.keyResults_.size(); ++i) {
        if (request.ops_[i] == META_BACKUP_ADD) {
            CollectFlushedBlob(rank, request, i, response.keyResults_[i], flushedBlobs);
        } else if (response.keyResults_[i] != MMC_OK) {
            MMC_LOG_WARN("backup op failed, op=" << request.ops_[i] << ", key=" << request.keys_[i]
                                                 << ", ret=" << response.keyResults_[i]);
        }
    }
    if (!flushedBlobs.empty()) {
        onAsyncFlushComplete_(rank, flushedBlobs);
    }
}

void MMCMetaBackUpMgrDefault::CollectFlushedBlob(uint32_t rank, const MetaReplicateRequest &request, size_t i,
                                                 Result result,
                                                 std::vector<std::pair<std::string, MmcMemBlobDesc>> &flushedBlobs)
{
    // 只有 DRAM ADD 发往可用源 rank 时才会由 LocalService 读取 GVA 并写入 UBSIO；
    // 其他 ADD 即使返回成功也只是普通元数据备份，不能误报为异步刷盘成功。
    const bool isFlush =
        request.blobs_[i].mediaType_ == MEDIA_DRAM && isSsdAvailableFunc_ != nullptr && isSsdAvailableFunc_(rank);
    if (!isFlush) {
        if (result != MMC_OK) {
            MMC_LOG_WARN("backup add failed for key=" << request.keys_[i] << ", ret=" << result);
        }
        return;
    }
    if (result == MMC_OK) {
        MmcMemBlobDesc ssdDesc = request.blobs_[i];
        ssdDesc.mediaType_ = MEDIA_SSD;
        ssdDesc.gva_ = 0;
        ssdDesc.allocSize_ = 0; // SSD 副本不走 allocator 释放，无切块语义
        flushedBlobs.emplace_back(request.keys_[i], ssdDesc);
    } else {
        MMC_LOG_WARN("async flush failed for key=" << request.keys_[i] << ", ret=" << result);
    }
}

bool MMCMetaBackUpMgrDefault::AcquireBackupSession(const MetaBackUpOperate &entry, std::string &sessionId,
                                                   std::vector<BackupReadLease> &leases)
{
    if (entry.op_ == META_BACKUP_ADD && entry.desc_.mediaType_ == MEDIA_DRAM) {
        BackupReadLease lease;
        if (!acquireReadLease_ || !releaseReadLease_ || acquireReadLease_(entry.key_, entry.desc_, lease) != MMC_OK) {
            MMC_LOG_DEBUG("Skip backup without a DRAM read lease, key=" << entry.key_ << ", blob=" << entry.desc_);
            return false;
        }
        sessionId = lease.object->SessionId();
        leases.push_back(std::move(lease));
    }
    const bool metadataOnlyAdd =
        entry.op_ == META_BACKUP_ADD_REWARM || (entry.op_ == META_BACKUP_ADD && entry.desc_.mediaType_ != MEDIA_DRAM);
    if (metadataOnlyAdd && getSessionId_) {
        sessionId = getSessionId_(entry.key_, entry.desc_);
    }
    return true;
}

void MMCMetaBackUpMgrDefault::BuildBackupRequest(std::vector<MetaBackUpOperate> &entries, MetaReplicateRequest &request,
                                                 std::vector<BackupReadLease> &leases)
{
    leases.reserve(entries.size());
    request.sessionIds_.reserve(entries.size());
    request.ops_.reserve(entries.size());
    request.keys_.reserve(entries.size());
    request.blobs_.reserve(entries.size());
    for (auto &e : entries) {
        std::string sessionId;
        if (!AcquireBackupSession(e, sessionId, leases)) {
            continue;
        }
        request.sessionIds_.push_back(std::move(sessionId));
        request.ops_.push_back(e.op_);
        request.keys_.push_back(std::move(e.key_));
        request.blobs_.push_back(e.desc_);
    }
}

void MMCMetaBackUpMgrDefault::SendBackupForRank(uint32_t rank, std::vector<MetaBackUpOperate> &entries)
{
    struct BackupCompletion {
        MMCMetaBackUpMgrDefault *manager;
        uint32_t rank;
        ~BackupCompletion()
        {
            manager->FinishBackupForRank(rank);
        }
    } completion{this, rank};

    MetaReplicateRequest request;
    std::vector<BackupReadLease> leases;
    BuildBackupRequest(entries, request, leases);

    if (request.ops_.empty()) {
        return;
    }
    MMC_LOG_DEBUG("Backup flush rank=" << rank << " keys=" << request.keys_.size());

    Response response;
    TP_TRACE_BEGIN(TP_MMC_META_ASYNC_FLUSH_RPC);
    Result ret = metaNetServer_->SyncCall(rank, request, response, ASYNC_FLUSH_RPC_TIMEOUT_SECOND);
    TP_TRACE_END(TP_MMC_META_ASYNC_FLUSH_RPC, ret);
    for (const auto &lease : leases) {
        releaseReadLease_(lease);
    }

    if (ret != MMC_OK) {
        MMC_LOG_ERROR("mmc meta back up failed, bm rank " << rank << ", ret=" << ret
                                                          << ", keys: " << request.KeysString());
        return;
    }

    CompleteBackup(rank, request, response);
}

void MMCMetaBackUpMgrDefault::FinishBackupForRank(uint32_t rank)
{
    std::lock_guard<std::mutex> lock(backupThreadLock_);
    auto it = inFlightBackups_.find(rank);
    if (it == inFlightBackups_.end()) {
        return;
    }
    if (--it->second == 0) {
        inFlightBackups_.erase(it);
        backupThreadCv_.notify_all();
    }
}

bool MMCMetaBackUpMgrDefault::DrainRank(uint32_t rank)
{
    std::unique_lock<std::mutex> lock(backupThreadLock_);
    drainingRanks_.insert(rank);
    // 从该 rank 的待备份队列中删除所有尚未发送任务。
    auto pending = backupListsByRank_.find(rank);
    if (pending != backupListsByRank_.end()) {
        backupPendingCount_ -= pending->second.size();
        backupListsByRank_.erase(pending);
    }
    // 等待该 rank 已经发出的备份任务全部完成
    return backupThreadCv_.wait_for(lock, kDrainRankTimeout,
                                    [this, rank] { return inFlightBackups_.count(rank) == 0; });
}

void MMCMetaBackUpMgrDefault::ActivateRank(uint32_t rank)
{
    std::lock_guard<std::mutex> lock(backupThreadLock_);
    drainingRanks_.erase(rank);
}

} // namespace mmc
} // namespace ock
