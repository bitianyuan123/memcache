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
#include "mmc_mem_blob.h"
#include "mmc_meta_backup_mgr_factory.h"
namespace ock {
namespace mmc {

const StateTransTable MmcMemBlob::stateTransTable_ = BlobStateMachine::GetGlobalTransTable();
SsdPreFreeHandler MmcMemBlob::ssdPreFreeHandler_ = nullptr;

void MmcMemBlob::SsdPreFree(const std::string &key, const MmcMemBlobDesc &desc)
{
    if (ssdPreFreeHandler_ != nullptr && desc.mediaType_ == MEDIA_SSD) {
        ssdPreFreeHandler_(key, desc);
    }
}

Result MmcMemBlob::UpdateState(const std::string &key, uint32_t rankId, uint32_t operateId, BlobActionResult ret)
{
    auto curStateIter = stateTransTable_.find(state_);
    if (curStateIter == stateTransTable_.end()) {
        MMC_LOG_ERROR("Cannot update state:" << ret << "! The current state " << state_
                                             << " is not in the stateTransTable! key:" << key << ", gva=" << gva_
                                             << ", type=" << mediaType_);
        return MMC_UNMATCHED_STATE;
    }

    const auto retIter = curStateIter->second.find(ret);
    if (retIter == curStateIter->second.end()) {
        MMC_LOG_ERROR("Cannot find " << ret << " from " << state_ << "! key:" << key << ", gva=" << gva_
                                     << ", type=" << mediaType_);
        return MMC_UNMATCHED_RET;
    }

    MMC_LOG_DEBUG("update [" << key << "] state from " << state_ << " to " << retIter->second.state_ << ", gva=" << gva_
                             << ", type=" << mediaType_ << ", rankId=" << rankId << ", operateId=" << operateId);

    auto oldState = state_;
    state_ = retIter->second.state_;
    if (retIter->second.action_) {
        const uint64_t leaseWaitStartMs = ock::dagger::Monotonic::TimeUs() / 1000U;
        auto res = retIter->second.action_(metaLeaseManager_, rankId, operateId);
        if (res == MMC_TIMEOUT) {
            MMC_LOG_WARN("Lease wait timeout on removal, key:"
                         << key << ", gva=" << gva_ << ", type=" << mediaType_
                         << ", waitedMs=" << ock::dagger::Monotonic::TimeUs() / 1000U - leaseWaitStartMs);
        } else if (res != MMC_OK) {
            MMC_LOG_ERROR("Blob update current state is " << std::to_string(state_) << " by ret(" << std::to_string(ret)
                                                          << ") failed! key=" << key << ", gva=" << gva_
                                                          << ", type=" << mediaType_ << ", res=" << res);
            return res;
        }
    }

    if (oldState == ALLOCATED && ret == MMC_WRITE_OK) {
        auto bakRet = Backup(key);
        if (bakRet != MMC_OK) {
            MMC_LOG_WARN("unable to backup " << bakRet << " for key:" << key);
            // 备份失败是可以容忍的，不应该打断update流程
        }
    }

    return MMC_OK;
}

Result MmcMemBlob::UpdateState(const BlobActionResult ret)
{
    auto curStateIter = stateTransTable_.find(state_);
    if (curStateIter == stateTransTable_.end()) {
        MMC_LOG_ERROR("Cannot update state:" << ret << "! The current state " << state_
                                             << " is not in the stateTransTable!");
        return MMC_UNMATCHED_STATE;
    }

    const auto retIter = curStateIter->second.find(ret);
    if (retIter == curStateIter->second.end()) {
        MMC_LOG_ERROR("cannot find " << std::to_string(ret) << " from " << std::to_string(state_));

        return MMC_UNMATCHED_RET;
    }

    state_ = retIter->second.state_;
    // 仅切换状态，不执行租约或备份动作；用于无租约的 CopyBlob 和故障节点清理。
    return MMC_OK;
}

Result MmcMemBlob::Backup(const std::string &key)
{
    MMCMetaBackUpMgrPtr mmcBackupPtr = MMCMetaBackUpMgrFactory::GetInstance("DefaultMetaBackup");
    if (mmcBackupPtr == nullptr) {
        MMC_LOG_ERROR("key " << key << " meta back up failed");
        return MMC_META_BACKUP_ERROR;
    }
    MmcMemBlobDesc desc = GetDesc();
    uint32_t op = IsRewarmOrigin() ? META_BACKUP_ADD_REWARM : META_BACKUP_ADD;
    MMC_LOG_DEBUG("Backup add " << key << " for blob: " << desc << " op=" << op);
    return mmcBackupPtr->Add(key, desc, op);
}

Result MmcMemBlob::BackupRemove(const std::string &key)
{
    MMCMetaBackUpMgrPtr mmcBackupPtr = MMCMetaBackUpMgrFactory::GetInstance("DefaultMetaBackup");
    if (mmcBackupPtr == nullptr) {
        MMC_LOG_ERROR("key " << key << " meta back up failed");
        return MMC_META_BACKUP_ERROR;
    }
    MmcMemBlobDesc desc = GetDesc();
    MMC_LOG_DEBUG("Backup remove " << key << " for blob: " << desc);
    return mmcBackupPtr->Remove(key, desc);
}

} // namespace mmc
} // namespace ock
