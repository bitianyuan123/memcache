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
#ifndef MEM_FABRIC_MMC_LOCALITY_STRATEGY_H
#define MEM_FABRIC_MMC_LOCALITY_STRATEGY_H

#include <atomic>
#include <vector>
#include <set>
#include <random>
#include <algorithm>
#include <ostream>
#include <cstdint>
#include "mmc_mem_blob.h"
#include "mmc_types.h"
#include "mmc_blob_allocator.h"
#include "mmc_msg_base.h"
#include "mmc_msg_client_meta.h"

namespace ock {
namespace mmc {

struct MmcLocalMemCurInfo {
    uint64_t capacity_;
};

using MmcMemPoolCurInfo = std::map<MmcLocation, MmcLocalMemCurInfo>;

using MmcAllocators = std::map<MmcLocation, MmcBlobAllocatorPtr>;

class MmcLocalityStrategy : public MmcReferable {
public:
    static bool IsRankExcluded(uint32_t rank, const std::unordered_set<uint32_t> &excludeRanks,
                               const std::vector<std::atomic<bool>> &drainingFlags,
                               const std::vector<std::atomic<bool>> &unavailableFlags)
    {
        if (excludeRanks.find(rank) != excludeRanks.end()) {
            return true;
        }
        if (rank < drainingFlags.size() && drainingFlags[rank].load(std::memory_order_relaxed)) {
            return true;
        }
        return rank < unavailableFlags.size() && unavailableFlags[rank].load(std::memory_order_relaxed);
    }

    static Result ArrangeLocality(const MmcAllocators &allocators, const AllocOptions &allocReq,
                                  std::vector<MmcMemBlobPtr> &blobs, std::unordered_set<uint32_t> &excludeRanks,
                                  const std::vector<std::atomic<bool>> &drainingFlags,
                                  const std::vector<std::atomic<bool>> &unavailableFlags)
    {
        if (allocators.empty()) {
            MMC_LOG_ERROR("Cannot allocate blob, allocators empty");
            return MMC_ERROR;
        }
        if (allocators.size() < allocReq.numBlobs_) {
            MMC_LOG_ERROR("Cannot allocate blob, allocators not enough");
            return MMC_ERROR;
        }
        size_t allocatedCount = 0;
        if (!allocReq.preferredRank_.empty() &&
            !IsRankExcluded(allocReq.preferredRank_[0], excludeRanks, drainingFlags, unavailableFlags)) {
            MmcLocation location{};
            location.mediaType_ = static_cast<MediaType>(allocReq.mediaType_);
            location.rank_ = allocReq.preferredRank_[0];
            auto itPrefer = allocators.find(location);
            if (itPrefer != allocators.end()) {
                auto allocator = itPrefer->second;
                MmcMemBlobPtr blob = allocator->Alloc(allocReq.blobSize_);
                if (blob != nullptr) {
                    excludeRanks.insert(location.rank_);
                    blobs.push_back(blob);
                    allocatedCount++;
                }
            }
        }

        if (allocatedCount == allocReq.numBlobs_) {
            return MMC_OK;
        }

        AllocOptions tmpAllocReq = allocReq;
        tmpAllocReq.numBlobs_ = allocReq.numBlobs_ - allocatedCount;
        tmpAllocReq.flags_ = static_cast<uint32_t>(ALLOC_RANDOM);

        return RandomAssign(allocators, tmpAllocReq, blobs, excludeRanks, drainingFlags, unavailableFlags);
    }

    static Result AssignByRankOrder(const MmcAllocators &allocators, const AllocOptions &allocReq,
                                    std::vector<MmcMemBlobPtr> &blobs, std::unordered_set<uint32_t> &excludeRanks,
                                    const std::vector<std::atomic<bool>> &drainingFlags,
                                    const std::vector<std::atomic<bool>> &unavailableFlags)
    {
        if (allocators.empty()) {
            MMC_LOG_ERROR("Cannot allocate blob, allocators empty");
            return MMC_ERROR;
        }
        if (allocReq.preferredRank_.empty()) {
            MMC_LOG_ERROR("Cannot allocate blob, preferred ranks empty, flags:" << allocReq.flags_ << ".");
            return MMC_ERROR;
        }
        size_t allocatedCount = 0;
        for (const uint32_t rank : allocReq.preferredRank_) {
            if (IsRankExcluded(rank, excludeRanks, drainingFlags, unavailableFlags)) {
                continue;
            }
            MmcMemBlobPtr blob = AllocPreferredRank(allocators, allocReq, rank);
            if (blob != nullptr) {
                MMC_LOG_DEBUG("AssignByRankOrder: blob[" << allocatedCount << "] allocated on rank=" << rank
                                                         << ", mediaType=" << allocReq.mediaType_
                                                         << ", blobSize=" << allocReq.blobSize_ << ".");
                excludeRanks.insert(rank);
                blobs.push_back(blob);
                allocatedCount++;
                if (allocatedCount >= allocReq.numBlobs_) {
                    break;
                }
            }
        }
        if (allocatedCount < allocReq.numBlobs_) {
            if (!allocReq.sessionNodeProbe_) {
                MMC_LOG_WARN("Preferred rank allocation failed, requested:" << allocReq.numBlobs_
                                                                            << ", allocated:" << allocatedCount
                                                                            << ", flags:" << allocReq.flags_ << ".");
            }
            return MMC_ERROR;
        }
        MMC_LOG_DEBUG("AssignByRankOrder: allocated " << allocatedCount << " blobs of size " << allocReq.blobSize_
                                                      << ".");
        return MMC_OK;
    }

    static Result ForceAssign(const MmcAllocators &allocators, const AllocOptions &allocReq,
                              std::vector<MmcMemBlobPtr> &blobs)
    {
        if (allocators.empty()) {
            MMC_LOG_ERROR("Cannot allocate blob, allocators empty");
            return MMC_ERROR;
        }
        if (allocReq.numBlobs_ != 1) {
            MMC_LOG_ERROR("force assign allocate blob numBlobs must be 1");
            return MMC_ERROR;
        }
        MmcLocation location{};
        location.mediaType_ = static_cast<MediaType>(allocReq.mediaType_);
        location.rank_ = allocReq.preferredRank_.empty() ? 0 : allocReq.preferredRank_[0];
        auto itPrefer = allocators.find(location);
        if (itPrefer == allocators.end()) {
            MMC_LOG_ERROR("Cannot force assign allocate blob, allocator rank: " << location.rank_ << " media type: "
                                                                                << location.mediaType_ << " not found");
            return MMC_ERROR;
        }
        auto it = itPrefer;

        auto allocator = it->second;
        if (allocator == nullptr) {
            MMC_LOG_ERROR("Cannot force assign allocate blob, allocator rank: "
                          << location.rank_ << " media type: " << location.mediaType_ << " is nullptr");
            return MMC_ERROR;
        }
        MmcMemBlobPtr blob = allocator->Alloc(allocReq.blobSize_);
        if (blob != nullptr) {
            blobs.push_back(blob);
        } else {
            // null 的两种成因（该 rank 剩余空间不足 / allocator stopped 卸载窗口）对调用方
            // 语义一致：本 rank 不可用。区别于"rank 不存在/参数错"等结构性 MMC_ERROR，
            // 供 client 侧区分是否值得走单次重试（触发淘汰/切节点可恢复）
            MMC_LOG_WARN("Cannot force assign allocate blob, allocator rank: "
                         << location.rank_ << " media type: " << location.mediaType_ << " cannot alloc space");
            return MMC_NOT_ENOUGH_MEMORY;
        }

        return MMC_OK;
    }

    static Result RandomAssign(const MmcAllocators &allocators, const AllocOptions &allocReq,
                               std::vector<MmcMemBlobPtr> &blobs, std::unordered_set<uint32_t> &excludeRanks,
                               const std::vector<std::atomic<bool>> &drainingFlags,
                               const std::vector<std::atomic<bool>> &unavailableFlags)
    {
        if (allocators.empty()) {
            MMC_LOG_ERROR("Cannot allocate blob, allocators empty");
            return MMC_ERROR;
        }
        const auto media = static_cast<MediaType>(allocReq.mediaType_);
        const auto first = allocators.lower_bound(MmcLocation{std::numeric_limits<uint32_t>::min(), media});
        const auto last = allocators.upper_bound(MmcLocation{std::numeric_limits<uint32_t>::max(), media});
        const size_t numCandidates = static_cast<size_t>(std::distance(first, last));
        if (numCandidates == 0) {
            MMC_LOG_ERROR("No allocators found for media type: " << allocReq.mediaType_);
            return MMC_ERROR;
        }
        if (numCandidates < allocReq.numBlobs_) {
            MMC_LOG_ERROR("Not enough allocators for media type: " << allocReq.mediaType_
                                                                   << ", required: " << allocReq.numBlobs_
                                                                   << ", available: " << numCandidates);
            return MMC_ERROR;
        }
        const auto indices = ShuffledIndices(numCandidates);
        size_t allocatedCount = 0;
        for (size_t i = 0; i < numCandidates; ++i) {
            auto it = first;
            std::advance(it, indices[i]);
            if (IsRankExcluded(it->first.rank_, excludeRanks, drainingFlags, unavailableFlags)) {
                continue;
            }
            MmcMemBlobPtr blob = it->second->Alloc(allocReq.blobSize_);
            if (blob != nullptr) {
                blobs.push_back(blob);
                allocatedCount++;
                if (allocatedCount >= allocReq.numBlobs_) {
                    break;
                }
            }
        }
        if (allocatedCount < allocReq.numBlobs_) {
            MMC_LOG_WARN("RandomAssign failed to allocate all blobs. Requested: " << allocReq.numBlobs_
                                                                                  << ", allocated: " << allocatedCount);
            return MMC_NOT_ENOUGH_MEMORY; // 候选数量够而空间不足：容量性失败，可重试
        }
        return MMC_OK;
    }

private:
    static std::vector<size_t> ShuffledIndices(size_t numCandidates)
    {
        std::vector<size_t> indices;
        indices.reserve(numCandidates);
        for (size_t i = 0; i < numCandidates; ++i) {
            indices.push_back(i);
        }
        std::random_device rd;
        std::mt19937 rng(rd());
        std::shuffle(indices.begin(), indices.end(), rng);
        return indices;
    }

    static MmcMemBlobPtr AllocPreferredRank(const MmcAllocators &allocators, const AllocOptions &allocReq,
                                            uint32_t rank)
    {
        MmcLocation location{};
        location.mediaType_ = static_cast<MediaType>(allocReq.mediaType_);
        location.rank_ = rank;
        auto it = allocators.find(location);
        if (it == allocators.end()) {
            MMC_LOG_DEBUG("AssignByRankOrder: allocator not found, rank:" << rank << ", mediaType:"
                                                                          << location.mediaType_ << ".");
            return nullptr;
        }
        return it->second->Alloc(allocReq.blobSize_);
    }
};

} // namespace mmc
} // namespace ock

#endif // MEM_FABRIC_MMC_LOCALITY_STRATEGY_H
