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
#ifndef MEM_FABRIC_MMC_GLOBAL_ALLOCATOR_H
#define MEM_FABRIC_MMC_GLOBAL_ALLOCATOR_H

#include "nlohmann/json.hpp"

#include "mmc_blob_allocator.h"
#include "mmc_locality_strategy.h"
#include "mmc_read_write_lock.h"
#include "mmc_meta_metric_manager.h"

namespace ock {
namespace mmc {

constexpr int LEVEL_BASE = 100;

using MmcMemPoolInitInfo = std::map<MmcLocation, MmcLocalMemlInitInfo>;

inline std::ostream &operator<<(std::ostream &os, const std::vector<MmcMemBlobPtr> &vec)
{
    os << ", Rank[";
    for (size_t i = 0; i < vec.size(); ++i) {
        if (i > 0) {
            os << ", ";
        }
        os << vec[i]->Rank();
    }
    os << "]";
    return os;
}

class MmcGlobalAllocator : public MmcReferable {
public:
    explicit MmcGlobalAllocator(uint32_t rankCapacity = MMC_DEFAULT_META_RANK_CAPACITY)
        : drainingFlags_(rankCapacity), unavailableFlags_(rankCapacity)
    {}

    /**
     * @brief
     * blob分配策略实现
     * @param allocOpt
     * 1. preferredRank为空时（实际上至少有一个local rank），numBlobs可以是 <= MAX_BLOB_COPIES 的任意值
     * 2. preferredRank非空时，rank不能重复，且rank个数 <= numBlobs
     * 3. preferredRank大于1的时候，必定是强制分配场景，例如：
     *    replicaNum=4，preferredLocalServiceIDs=[0,1]场景，需要强制在0,1上分配两个副本，剩下2个副本按默认分配策略处理；且需要排除已分配过的rank列表
     * @param blobs
     * @return Result
     */
    Result Alloc(const AllocOptions &allocOpt, std::vector<MmcMemBlobPtr> &blobs)
    {
        // ALLOC_LOCAL_FIRST: preferredRank_是候选本地rank集合，不需要numBlobs>=preferredRank_.size()
        bool isLocalFirst = (allocOpt.flags_ & 0xFF) == ALLOC_LOCAL_FIRST;
        const bool isSession = (allocOpt.flags_ & 0xFFU) == ALLOC_SESSION_AFFINITY;
        if (!HasValidPreferredRanks(allocOpt, isLocalFirst, isSession)) {
            return MMC_ERROR;
        }

        AllocOptions allocReq = allocOpt;
        if (allocReq.mediaType_ == MEDIA_NONE) {
            allocReq.mediaType_ = static_cast<uint16_t>(GetTopLayerMediumType());
        }
        std::unordered_set<uint32_t> excludeRanks;
        if (HasExcludedForcedRank(allocReq, excludeRanks)) {
            return MMC_NOT_ENOUGH_MEMORY;
        }
        if (isSession) {
            globalAllocLock_.LockRead();
            const auto ret = InnerAlloc(allocReq, blobs, excludeRanks);
            globalAllocLock_.UnlockRead();
            if (ret != MMC_OK) {
                Free(blobs);
            }
            return ret;
        }
        // ALLOC_LOCAL_FIRST: preferredRank_已被HandleAlloc扩展为同节点所有rank，
        if (isLocalFirst) {
            return AllocLocalFirst(allocReq, blobs, excludeRanks);
        }
        if (allocReq.preferredRank_.size() <= 1u) {
            return AllocSingleCandidate(allocReq, blobs, excludeRanks);
        }
        return AllocPreferredRanks(allocReq, blobs, excludeRanks);
    }

    void Free(std::vector<MmcMemBlobPtr> &blobs) noexcept
    {
        for (const auto &blob : blobs) {
            Free(blob);
        }
        blobs.clear();
    }

    Result Free(const MmcMemBlobPtr &blob)
    {
        if (blob == nullptr) {
            MMC_LOG_ERROR("Free blob failed, blob is nullptr");
            return MMC_INVALID_PARAM;
        }
        if (blob->Type() == MEDIA_SSD) {
            MMC_LOG_DEBUG("Free SSD blob (UBS IO managed), skipping allocator release, blob: " << blob->GetDesc());
            return MMC_OK;
        }
        globalAllocLock_.LockRead();
        const MmcLocation location{blob->Rank(), static_cast<MediaType>(blob->Type())};
        const auto iter = allocators_.find(location);
        if (iter == allocators_.end()) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("Free blob failed, location not found, rank: " << location.rank_
                                                                         << ", mediaType: " << location.mediaType_);
            return MMC_INVALID_PARAM;
        }

        const auto &allocator = iter->second;
        if (allocator == nullptr) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("Free blob failed, allocator is nullptr");
            return MMC_ERROR;
        }
        Result ret = allocator->Release(blob);
        if (ret == MMC_OK && static_cast<int>(location.mediaType_) < MEDIA_NONE) {
            SubSat(usedSize_[location.mediaType_], blob->AllocSize());
        }
        globalAllocLock_.UnlockRead();
        if (ret != MMC_OK) {
            MMC_LOG_ERROR("Free blob failed, blob: " << blob->GetDesc());
        }
        return ret;
    };

    Result Mount(const MmcLocation &loc, const MmcLocalMemlInitInfo &localMemInitInfo, bool enableMaxValueMode = false)
    {
        if (loc.rank_ >= drainingFlags_.size()) {
            MMC_LOG_ERROR("rank " << loc.rank_ << " exceeds rank state table size " << drainingFlags_.size()
                                  << ", reject mount");
            return MMC_INVALID_PARAM;
        }
        globalAllocLock_.LockWrite();
        auto iter = allocators_.find(loc);
        if (iter != allocators_.end()) {
            globalAllocLock_.UnlockWrite();
            MMC_LOG_INFO("not need mount at the existing position, loc: " << loc);
            return MMC_OK;
        }

        MMC_LOG_INFO("GlobalAllocator Mount " << loc << " enableMaxValueMode:" << enableMaxValueMode);
        enableMaxValueMode_.store(enableMaxValueMode, std::memory_order_relaxed);
        auto allocator = MmcBlobAllocator::Create(loc, localMemInitInfo, enableMaxValueMode, &maxAlignedSize_);
        allocators_[loc] = allocator;
        if (allocator != nullptr && static_cast<int>(loc.mediaType_) < MEDIA_NONE) {
            totalSize_[loc.mediaType_].fetch_add(allocator->GetUsageInfo().first, std::memory_order_relaxed);
        }

        MMC_LOG_TRACE("Mount bm on " << loc << ", capacity:" << localMemInitInfo.capacity_ << "  successfully");
        globalAllocLock_.UnlockWrite();
        return MMC_OK;
    }

    Result Start(const MmcLocation &loc)
    {
        globalAllocLock_.LockRead();
        const auto iter = allocators_.find(loc);
        if (iter == allocators_.end()) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("location not found, rank: " << loc.rank_ << ", mediaType: " << loc.mediaType_);
            return MMC_INVALID_PARAM;
        }

        const auto &allocator = iter->second;
        if (allocator == nullptr) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("Start failed, allocator is nullptr");
            return MMC_ERROR;
        }
        allocator->Start();
        globalAllocLock_.UnlockRead();
        return MMC_OK;
    }

    Result Stop(const MmcLocation &loc)
    {
        globalAllocLock_.LockRead();
        const auto iter = allocators_.find(loc);
        if (iter == allocators_.end()) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("location not found, rank: " << loc.rank_ << ", mediaType: " << loc.mediaType_);
            return MMC_INVALID_PARAM;
        }

        const auto &allocator = iter->second;
        if (allocator == nullptr) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("Stop failed, allocator is nullptr");
            return MMC_ERROR;
        }
        allocator->Stop();
        MMC_LOG_TRACE("Stop one bm successfully, loc: " << loc);
        globalAllocLock_.UnlockRead();
        return MMC_OK;
    }

    Result Unmount(const MmcLocation &loc)
    {
        globalAllocLock_.LockWrite();
        auto iter = allocators_.find(loc);
        if (iter == allocators_.end()) {
            globalAllocLock_.UnlockWrite();
            MMC_LOG_ERROR("Cannot find the given {rank:" << loc.rank_ << ", type:" << loc.mediaType_
                                                         << "} in the mem pool");
            return MMC_INVALID_PARAM;
        }
        if (iter->second == nullptr) {
            globalAllocLock_.UnlockWrite();
            MMC_LOG_ERROR("Unmount failed, allocator is nullptr");
            return MMC_ERROR;
        }
        if (!iter->second->CanUnmount()) {
            globalAllocLock_.UnlockWrite();
            MMC_LOG_ERROR("Cannot unmount the given {rank:" << loc.rank_ << ", type:" << loc.mediaType_
                                                            << "}  in the mem pool, space is in use");
            return MMC_INVALID_PARAM;
        }
        if (static_cast<int>(loc.mediaType_) < MEDIA_NONE) {
            const auto usage = iter->second->GetUsageInfo();
            SubSat(totalSize_[loc.mediaType_], usage.first);
            SubSat(usedSize_[loc.mediaType_], usage.second);
        }
        allocators_.erase(iter);
        MMC_LOG_DEBUG("Unmount one bm successfully, loc: " << loc);
        globalAllocLock_.UnlockWrite();
        return MMC_OK;
    }

    // 死节点清理：整段丢弃分配器，不再校验 allocatedSize_==0
    Result ForceUnmount(const MmcLocation &loc)
    {
        globalAllocLock_.LockWrite();
        auto iter = allocators_.find(loc);
        if (iter == allocators_.end()) {
            globalAllocLock_.UnlockWrite();
            return MMC_OK;
        }
        // 死节点路径下 RemoveBlobsForDeadRank 直接丢弃 blob、不回调 Free，usedSize_ 仍包含该 rank 的用量；
        // 这里按分配器实际容量/用量对称扣减，与 Unmount 保持一致，避免重连后 Mount 重复累加。
        if (static_cast<int>(loc.mediaType_) < MEDIA_NONE && iter->second != nullptr) {
            const auto usage = iter->second->GetUsageInfo();
            SubSat(totalSize_[loc.mediaType_], usage.first);
            SubSat(usedSize_[loc.mediaType_], usage.second);
        }
        allocators_.erase(iter);
        globalAllocLock_.UnlockWrite();
        MMC_LOG_WARN("ForceUnmount bm for dead rank, loc: " << loc);
        return MMC_OK;
    }

    Result BuildFromBlobs(const MmcLocation &location, std::vector<std::pair<std::string, MmcMemBlobDesc>> &blobList)
    {
        globalAllocLock_.LockRead();
        const auto iter = allocators_.find(location);
        if (iter == allocators_.end()) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("Build from blobs failed, location not found, rank: " << location.rank_ << ", mediaType: "
                                                                                << location.mediaType_);
            return MMC_INVALID_PARAM;
        }

        const auto &allocator = iter->second;
        if (allocator == nullptr) {
            globalAllocLock_.UnlockRead();
            MMC_LOG_ERROR("BuildFromBlobs failed, allocator is nullptr");
            return MMC_ERROR;
        }
        const bool needUpdateUsage = static_cast<int>(location.mediaType_) < MEDIA_NONE;
        const uint64_t usedBefore = needUpdateUsage ? allocator->GetUsageInfo().second : 0;
        Result ret = allocator->BuildFromBlobs(blobList);
        if (ret == MMC_OK && needUpdateUsage) {
            const uint64_t usedAfter = allocator->GetUsageInfo().second;
            if (usedAfter > usedBefore) {
                usedSize_[location.mediaType_].fetch_add(usedAfter - usedBefore, std::memory_order_relaxed);
            }
        }
        globalAllocLock_.UnlockRead();
        return ret;
    }

    // 判断某个 (rank, media) 是否还有已分配的 blob；用于断链清理前的短路判断。
    bool HasAllocatedBlobs(uint32_t rank, MediaType media)
    {
        globalAllocLock_.LockRead();
        auto iter = allocators_.find(MmcLocation{rank, media});
        bool has = (iter != allocators_.end() && iter->second != nullptr && !iter->second->CanUnmount());
        globalAllocLock_.UnlockRead();
        return has;
    }

    void GetUsedInfo(uint64_t (&totalSize)[MEDIA_NONE], uint64_t (&usedSize)[MEDIA_NONE])
    {
        // Hot path: read the approximate per-media counters instead of taking
        // the global lock and walking every rank allocator.
        for (int i = 0; i < MEDIA_NONE; ++i) {
            totalSize[i] = totalSize_[i].load(std::memory_order_relaxed);
            usedSize[i] = usedSize_[i].load(std::memory_order_relaxed);
        }

        // draining rank 已不参与分配（Alloc 会跳过），但它的容量与已用仍留在上面的计数器里。
        // 若直接用它算水位，drain 中后期（源 rank 已搬空、存活 rank 快满）会出现
        // "存活 rank 已满、全局水位却没到 high" → 淘汰不触发，写入持续 -3016。
        // 因此这里把 draining rank 的 capacity 与实际占用从总量里扣掉，得到"可分配池"的水位。
        // 占用用 allocatedSize_（含对齐/padding 的实际申请量），不用 requestedSize_（逻辑内容大小）。
        const auto drainingRanks = GetDrainingRanks();
        if (drainingRanks.empty()) {
            return;
        }
        globalAllocLock_.LockRead();
        for (const auto &entry : allocators_) {
            const auto &location = entry.first;
            const auto &allocator = entry.second;
            if (allocator == nullptr || drainingRanks.find(location.rank_) == drainingRanks.end()) {
                continue;
            }
            const int media = static_cast<int>(location.mediaType_);
            if (media < 0 || media >= MEDIA_NONE) {
                continue;
            }
            const auto usage = allocator->GetUsageInfo(); // {capacity_, allocatedSize_}
            // 计数器是近似的（先 Mount 后累加），这里做饱和减法，避免瞬时为负下溢
            totalSize[media] = totalSize[media] > usage.first ? totalSize[media] - usage.first : 0;
            usedSize[media] = usedSize[media] > usage.second ? usedSize[media] - usage.second : 0;
        }
        globalAllocLock_.UnlockRead();
    }

    uint64_t GetFreeSpace(MediaType type)
    {
        if (type == MEDIA_NONE || type == MEDIA_SSD) {
            return 0;
        }
        uint64_t totalSize[MEDIA_NONE] = {0};
        uint64_t usedSize[MEDIA_NONE] = {0};
        GetUsedInfo(totalSize, usedSize);
        return totalSize[type] - usedSize[type];
    }

    /**
     * @brief 查询指定介质在所有 rank 上最大的单个连续空闲块大小
     * @param type    [in] 介质类型，MEDIA_NONE 表示最顶层介质
     * @return 最大连续空闲块大小，无可用分配器时为 0
     */
    uint64_t GetMaxContiguousFreeSize(MediaType type)
    {
        if (type == MEDIA_NONE) {
            type = GetTopLayerMediumType();
        }
        if (type == MEDIA_NONE || type == MEDIA_SSD) {
            return 0;
        }
        globalAllocLock_.LockRead();
        uint64_t maxFreeSize = 0;
        for (const auto &[loc, allocator] : allocators_) {
            if (loc.mediaType_ != type || allocator == nullptr) {
                continue;
            }
            maxFreeSize = std::max(maxFreeSize, allocator->GetMaxContiguousFreeSize());
        }
        globalAllocLock_.UnlockRead();
        return maxFreeSize;
    }

    /**
     * @brief 查询指定 location 的空闲空间概要：总空闲大小与最大连续空闲块大小
     * @param loc    [in] 位置（rank + 介质）
     * @return (总空闲大小, 最大连续空闲块大小)，location 不存在时为 (0, 0)
     */
    std::pair<uint64_t, uint64_t> GetLocFreeSummary(const MmcLocation &loc)
    {
        if (loc.mediaType_ == MEDIA_NONE || loc.mediaType_ == MEDIA_SSD) {
            return {0, 0};
        }
        globalAllocLock_.LockRead();
        std::pair<uint64_t, uint64_t> freeSummary{0, 0};
        const auto iter = allocators_.find(loc);
        if (iter != allocators_.end() && iter->second != nullptr) {
            const auto usage = iter->second->GetUsageInfo();
            freeSummary.first = usage.first - usage.second;
            freeSummary.second = iter->second->GetMaxContiguousFreeSize();
        }
        globalAllocLock_.UnlockRead();
        return freeSummary;
    }

    /**
     * @brief 获取指定 location 分配器 addressTree 中的空闲地址段快照（gva 绝对地址）
     * @param loc    [in] 位置（rank + 介质）
     * @return 空闲地址段列表，location 不存在时为空
     */
    std::vector<SpaceRange> GetFreeSegments(const MmcLocation &loc)
    {
        if (loc.mediaType_ == MEDIA_NONE || loc.mediaType_ == MEDIA_SSD) {
            return {};
        }
        globalAllocLock_.LockRead();
        std::vector<SpaceRange> segments;
        const auto iter = allocators_.find(loc);
        if (iter != allocators_.end() && iter->second != nullptr) {
            segments = iter->second->GetFreeSegments();
        }
        globalAllocLock_.UnlockRead();
        return segments;
    }

    /**
     * @brief 枚举指定介质已挂载的所有 location（rank + 介质），按 map 序（rank 升序）
     * @param type    [in] 介质类型
     * @return location 列表，无挂载分配器时为空
     */
    std::vector<MmcLocation> GetMediaLocations(MediaType type)
    {
        std::vector<MmcLocation> locations;
        if (type == MEDIA_NONE || type == MEDIA_SSD) {
            return locations;
        }
        globalAllocLock_.LockRead();
        for (const auto &[loc, allocator] : allocators_) {
            if (loc.mediaType_ == type && allocator != nullptr) {
                locations.push_back(loc);
            }
        }
        globalAllocLock_.UnlockRead();
        return locations;
    }

    /**
     * @brief 判断一次分配失败是否由内存碎片导致：总空闲足够（非容量耗尽），但申请大小超过系统中最大的单个连续空闲块
     * @param media       [in] 介质类型，MEDIA_NONE 表示最顶层介质
     * @param wantSize    [in] 申请的 blob 数据大小
     * @return true 表示属于碎片场景，可通过强制淘汰整理出满足申请的连续内存
     */
    bool IsFragmentation(MediaType media, uint64_t wantSize)
    {
        if (media == MEDIA_NONE) {
            media = GetTopLayerMediumType();
        }
        if (media == MEDIA_NONE || media == MEDIA_SSD) {
            return false;
        }
        auto alignedSize = MmcBlobAllocator::AllocSizeAlignUp(wantSize);
        // max 模式下切块粒度会被放大到历史最大对齐值，与 MmcBlobAllocator::Alloc 的实际切块保持一致
        if (enableMaxValueMode_.load(std::memory_order_relaxed)) {
            alignedSize = std::max(alignedSize, GetMaxAlignedSize());
        }
        // 总空闲不足属于容量耗尽而非碎片：应由常规水位淘汰（可搬移到低层介质）处理，
        // 强制淘汰直接丢弃数据，不应在容量不足时触发
        if (GetFreeSpace(media) < alignedSize) {
            return false;
        }
        return GetMaxContiguousFreeSize(media) < alignedSize;
    }

    /**
     * @brief 获取指定介质上因碎片化无法满足申请大小的 rank 列表，用于限定强制淘汰的目标 rank。
     *        不同 rank 的 gva 地址空间独立，跨 rank 释放无法为失败 rank 整理出连续内存。
     *        Alloc 经 ArrangeLocality/RandomAssign 可能在任意 rank 上失败，须检查所有已挂载 rank
     * @param media          [in] 介质类型，MEDIA_NONE 表示最顶层介质
     * @param wantSize       [in] 申请的 blob 数据大小
     * @return 碎片化 rank 列表（总空闲 ≥ 申请但最大连续空闲块 < 申请），无碎片化 rank 时为空
     */
    std::vector<uint32_t> GetFragmentedRanks(MediaType media, uint64_t wantSize)
    {
        if (media == MEDIA_NONE) {
            media = GetTopLayerMediumType();
        }
        if (media == MEDIA_NONE || media == MEDIA_SSD) {
            return {};
        }
        auto alignedSize = MmcBlobAllocator::AllocSizeAlignUp(wantSize);
        if (enableMaxValueMode_.load(std::memory_order_relaxed)) {
            alignedSize = std::max(alignedSize, GetMaxAlignedSize());
        }
        std::vector<uint32_t> ranks;
        globalAllocLock_.LockRead();
        for (const auto &[loc, allocator] : allocators_) {
            if (loc.mediaType_ != media || allocator == nullptr) {
                continue;
            }
            auto [total, used] = allocator->GetUsageInfo();
            uint64_t freeSpace = total - used;
            // 总空闲不足属于容量耗尽：淘汰少量 key 无法补足，跳过
            if (freeSpace >= alignedSize && allocator->GetMaxContiguousFreeSize() < alignedSize) {
                ranks.push_back(loc.rank_);
            }
        }
        globalAllocLock_.UnlockRead();
        return ranks;
    }

    MediaType GetTopLayerMediumType()
    {
        MediaType result = MEDIA_NONE;
        globalAllocLock_.LockRead();
        for (const auto &[location, allocator] : allocators_) {
            result = location.mediaType_;
            break;
        }
        globalAllocLock_.UnlockRead();
        return result;
    }

    bool IsAboveUsageRatio(MediaType type, uint16_t watermark)
    {
        if (type == MEDIA_NONE || type == MEDIA_SSD || watermark == 0) {
            return false;
        }
        globalAllocLock_.LockRead();
        uint64_t total = 0;
        uint64_t used = 0;
        for (const auto &[loc, allocator] : allocators_) {
            if (loc.mediaType_ != type || allocator == nullptr) {
                continue;
            }
            auto [t, u] = allocator->GetUsageInfo();
            total += t;
            used += u;
        }
        globalAllocLock_.UnlockRead();
        if (total == 0) {
            return false;
        }
        if (used > std::numeric_limits<uint64_t>::max() / LEVEL_BASE) {
            MMC_LOG_ERROR("overflow in IsAboveUsageRatio: used=" << used << ", LEVEL_BASE=" << LEVEL_BASE);
            return false;
        }
        return (used * LEVEL_BASE / total) >= watermark;
    }

    std::vector<MediaType> GetNeedEvictList(const std::vector<std::pair<uint16_t, uint16_t>> &evictWatermarks,
                                            std::vector<uint16_t> &nowMemoryThresholds, MediaType media,
                                            uint64_t wantAllocSize)
    {
        if (media == MEDIA_NONE) {
            media = GetTopLayerMediumType();
        }
        std::vector<MediaType> results;
        uint64_t totalSize[MEDIA_NONE] = {0};
        uint64_t usedSize[MEDIA_NONE] = {0};
        GetUsedInfo(totalSize, usedSize);
        for (int i = MEDIA_NONE - 1; i >= 0; i--) {
            if (static_cast<MediaType>(i) == MEDIA_SSD) {
                continue;
            }
            uint16_t level = evictWatermarks[i].first;
            if (usedSize[i] > std::numeric_limits<uint64_t>::max() / LEVEL_BASE ||
                (level != 0 && (totalSize[i] > std::numeric_limits<uint64_t>::max() / level))) {
                MMC_LOG_ERROR("overflow: usedSize: " << usedSize[i] << ", LEVEL_BASE: " << LEVEL_BASE
                                                     << ", totalSize: " << totalSize[i] << ", level: " << level);
                continue;
            }
            if (usedSize[i] * LEVEL_BASE > totalSize[i] * level) {
                uint16_t nowMemoryThreshold = usedSize[i] * LEVEL_BASE / totalSize[i];
                results.push_back(static_cast<MediaType>(i));
                nowMemoryThresholds.push_back(nowMemoryThreshold);
                MMC_LOG_DEBUG("Medium " << static_cast<MediaType>(i) << " need evict, usedSize: " << usedSize[i]
                                        << ", totalSize: " << totalSize[i]);
            } else {
                if (media == static_cast<MediaType>(i) && (totalSize[i] - usedSize[i] < wantAllocSize)) {
                    MMC_LOG_WARN("Medium " << static_cast<MediaType>(i)
                                           << " need evict, but the alloc size of req is greater than remain, and it "
                                              "does not meet the conditions of high evict level , the "
                                              "elimination cannot be triggered, usedSize: "
                                           << usedSize[i] << ", totalSize: " << totalSize[i]
                                           << ", wantAllocSize: " << wantAllocSize);
                }
            }
        }
        return results;
    }

    nlohmann::json GetAllSegmentInfo()
    {
        globalAllocLock_.LockRead();
        nlohmann::json segmentArray = nlohmann::json::array();
        for (const auto &[fst, snd] : allocators_) {
            const auto &allocator = snd;
            if (allocator == nullptr) {
                MMC_LOG_ERROR("allocator is nullptr");
                continue;
            }
            segmentArray.push_back(allocator->GetInfo());
        }
        globalAllocLock_.UnlockRead();
        return segmentArray;
    }

    uint64_t GetMaxAlignedSize() const
    {
        return maxAlignedSize_.load(std::memory_order_relaxed);
    }

    /**
     * @brief 把一批 rank 置为 draining：drain 期间这些 rank 不再参与分配（Alloc 会跳过）
     * @param ranks [in] rank 列表，重复/不存在都安全
     */
    void StartDraining(const std::vector<uint32_t> &ranks)
    {
        std::lock_guard<std::mutex> guard(drainingMutex_);
        for (const auto rank : ranks) {
            SetRankFlag(drainingFlags_, rank);
        }
    }

    /**
     * @brief 原子地领取一批待 drain 的 rank：返回本次真正领到的（此前不在 draining 集合里的）。
     *        并发调用时同一个 rank 只会被一个调用方领到，避免重复迁移同一批副本。
     *        语义上等价于"过滤掉已 draining 的 rank + 把它们标记为 draining"，但 check 与 mark
     *        在同一把锁内完成，不存在两次调用都读到旧集合的窗口。
     */
    std::vector<uint32_t> TryStartDraining(const std::vector<uint32_t> &ranks)
    {
        std::lock_guard<std::mutex> guard(drainingMutex_);
        std::vector<uint32_t> claimed;
        claimed.reserve(ranks.size());
        for (const auto rank : ranks) {
            if (IsRankFlagSet(unavailableFlags_, rank)) {
                continue; // 已进入卸载流程，不再作为迁移源
            }
            if (SetRankFlag(drainingFlags_, rank)) {
                claimed.push_back(rank);
            }
        }
        return claimed;
    }

    /**
     * @brief 清除指定 rank 的 draining 标记
     */
    void StopDraining(const std::vector<uint32_t> &ranks)
    {
        std::lock_guard<std::mutex> guard(drainingMutex_);
        for (const auto rank : ranks) {
            ClearRankFlag(drainingFlags_, rank);
        }
    }

    /**
     * @brief 是否处于 draining 状态
     */
    bool IsDraining(uint32_t rank) const
    {
        return IsRankFlagSet(drainingFlags_, rank);
    }

    /**
     * @brief 当前 draining rank 快照（drain 选源时用）
     */
    std::unordered_set<uint32_t> GetDrainingRanks() const
    {
        std::unordered_set<uint32_t> ranks;
        for (size_t rank = 0; rank < drainingFlags_.size(); ++rank) {
            if (drainingFlags_[rank].load(std::memory_order_relaxed)) {
                ranks.insert(rank);
            }
        }
        return ranks;
    }

    /**
     * @brief 标记 rank 不可读写：drain/卸载入口调用后，新的 Alloc 在入口即拒绝，
     *        已分配未发布的在途 Alloc 在发布前二次检查并回滚；直到该 rank 重新 Mount 才清除。
     * @return true 表示本次新插入（调用方失败回滚时据此恢复）
     */
    bool MarkUnavailable(uint32_t rank)
    {
        std::lock_guard<std::mutex> guard(drainingMutex_);
        return SetRankFlag(unavailableFlags_, rank);
    }

    /**
     * @brief rank 重新注册（Mount 成功）后恢复可读写
     */
    void ClearUnavailable(uint32_t rank)
    {
        std::lock_guard<std::mutex> guard(drainingMutex_);
        ClearRankFlag(unavailableFlags_, rank);
    }

    /**
     * @brief rank 是否已进入 drain/卸载流程（不可读写）
     */
    bool IsUnavailable(uint32_t rank) const
    {
        return IsRankFlagSet(unavailableFlags_, rank);
    }

private:
    bool HasValidPreferredRanks(const AllocOptions &allocOpt, bool isLocalFirst, bool isSession) const
    {
        std::unordered_set<uint32_t> uniqueRanks(allocOpt.preferredRank_.begin(), allocOpt.preferredRank_.end());
        if ((!isLocalFirst && !isSession && allocOpt.numBlobs_ < allocOpt.preferredRank_.size()) ||
            uniqueRanks.size() != allocOpt.preferredRank_.size()) {
            MMC_LOG_ERROR("Invalid alloc option: " << allocOpt);
            return false;
        }
        return true;
    }

    Result AllocSingleCandidate(const AllocOptions &allocReq, std::vector<MmcMemBlobPtr> &blobs,
                                std::unordered_set<uint32_t> &excludeRanks)
    {
        globalAllocLock_.LockRead();
        auto ret = InnerAlloc(allocReq, blobs, excludeRanks);
        globalAllocLock_.UnlockRead();
        if (ret != MMC_OK) {
            Free(blobs);
            if (ret == MMC_NOT_ENOUGH_MEMORY) {
                // 容量性失败（可重试）：调用方会重试/换目标，这里不能打 ERROR
                MMC_LOG_WARN("Simple alloc out of space, ret: " << ret << ", allocReq: " << allocReq);
            } else {
                MMC_LOG_ERROR("Simple alloc failed, ret: " << ret << ", allocReq: " << allocReq);
            }
        }
        return ret;
    }

    Result AllocPreferredRanks(const AllocOptions &allocReq, std::vector<MmcMemBlobPtr> &blobs,
                               std::unordered_set<uint32_t> &excludeRanks)
    {
        globalAllocLock_.LockRead();
        Result result{};
        for (const uint32_t rank : allocReq.preferredRank_) {
            AllocOptions tmpAllocReq = allocReq;
            tmpAllocReq.preferredRank_ = {rank};
            tmpAllocReq.numBlobs_ = 1u;
            tmpAllocReq.flags_ = static_cast<uint32_t>(ALLOC_FORCE_BY_RANK);
            if ((result = InnerAlloc(tmpAllocReq, blobs, excludeRanks)) != MMC_OK) {
                MMC_LOG_ERROR("Force alloc failed, result: " << result << ", allocReq: " << tmpAllocReq);
                globalAllocLock_.UnlockRead();
                Free(blobs);
                return result;
            }
        }
        excludeRanks.insert(allocReq.preferredRank_.begin(), allocReq.preferredRank_.end());
        if (allocReq.numBlobs_ - allocReq.preferredRank_.size() > 0) {
            AllocOptions tmpAllocReq = allocReq;
            tmpAllocReq.numBlobs_ = allocReq.numBlobs_ - allocReq.preferredRank_.size();
            tmpAllocReq.flags_ = static_cast<uint32_t>(ALLOC_RANDOM);
            if ((result = InnerAlloc(tmpAllocReq, blobs, excludeRanks)) != MMC_OK) {
                MMC_LOG_ERROR("Arrange alloc failed, result: " << result << ", allocReq: " << tmpAllocReq);
                globalAllocLock_.UnlockRead();
                Free(blobs);
                return result;
            }
        }
        globalAllocLock_.UnlockRead();
        if (blobs.size() != allocReq.numBlobs_) {
            MMC_LOG_ERROR("More alloc failed, " << allocReq << blobs);
            Free(blobs);
            return MMC_ERROR;
        }
        MMC_LOG_DEBUG("More alloc, " << allocReq << blobs);
        return MMC_OK;
    }

    Result AllocLocalFirst(const AllocOptions &allocReq, std::vector<MmcMemBlobPtr> &blobs,
                           std::unordered_set<uint32_t> &excludeRanks)
    {
        globalAllocLock_.LockRead();
        auto ret = InnerAlloc(allocReq, blobs, excludeRanks);
        if (ret == MMC_OK) {
            globalAllocLock_.UnlockRead();
            return ret;
        }
        // 权重选中的目标 backendId 内分配完全失败（空间不足/rank掉线），回退全 ranks 随机
        // 注意：此处仍持有 globalAllocLock_ 读锁，而 Free() -> Free(blob) 会再次 LockRead()；
        // std::shared_mutex 不可重入，若此时有写者（Mount/Unmount）排队，二次读锁会与写锁形成环。
        // 因此先放锁、释放完成后再重新加锁进入回退重试（与文件内其它 Free 调用点保持一致）。
        globalAllocLock_.UnlockRead();
        Free(blobs);
        globalAllocLock_.LockRead();
        excludeRanks.clear();
        // 回退到全 ranks 随机时仍然要避开 draining rank，否则 drain 期间会把数据又写回源节点
        AllocOptions randomReq = allocReq;
        randomReq.flags_ = static_cast<uint32_t>(ALLOC_RANDOM);
        randomReq.preferredRank_.clear();
        MmcMetaMetricManager::GetInstance().IncrementLocalFirstFallbackCounter();
        MMC_LOG_WARN("ALLOC_LOCAL_FIRST: target backendId[" << allocReq.targetBackendId_ << "] alloc failed for "
                                                            << "callerRank=" << allocReq.callerRank_
                                                            << ", retry with ALLOC_RANDOM");
        ret = InnerAlloc(randomReq, blobs, excludeRanks);
        globalAllocLock_.UnlockRead();
        if (ret != MMC_OK) {
            Free(blobs);
            MMC_LOG_ERROR("Local first alloc failed, ret: " << ret << ", allocReq: " << allocReq);
        }
        return ret;
    }

    bool HasExcludedForcedRank(const AllocOptions &allocReq, const std::unordered_set<uint32_t> &excludeRanks)
    {
        // ForceAssign 不接收 excludeRanks（见米 MmcLocalityStrategy::ForceAssign），只能前置拒绝；
        // 其余 flag（ARRANGE/RANDOM/LOCAL_FIRST）的候选过滤由 InnerAlloc 内部的 excludeRanks 完成，
        // 不能在这里整单拒绝，否则 LOCAL_FIRST 的同节点候选里只要有一个 draining rank 就会误杀。
        if ((allocReq.flags_ & 0xFF) == ALLOC_FORCE_BY_RANK && !allocReq.preferredRank_.empty()) {
            for (const auto rank : allocReq.preferredRank_) {
                if (IsRankExcluded(rank, excludeRanks)) {
                    // 返回 -3016（容量不足）而非 MMC_ERROR：drain 的 worker 只对 -3016 换目标重试，
                    // 这样"目标 rank 在迁移途中被别的 drain 标成 draining"时能自动改投别的 rank，
                    // 也堵住"数据被复制到已 draining 的 rank、该 rank 不再被任何人迁移"的窗口
                    MMC_LOG_WARN("Alloc rejected: rank " << rank << " is draining, req: " << allocReq);
                    return true;
                }
            }
        }
        return false;
    }

    static bool IsRankFlagSet(const std::vector<std::atomic<bool>> &flags, uint32_t rank)
    {
        return rank < flags.size() && flags[rank].load(std::memory_order_acquire);
    }

    static bool SetRankFlag(std::vector<std::atomic<bool>> &flags, uint32_t rank)
    {
        if (rank >= flags.size()) {
            MMC_LOG_ERROR("rank " << rank << " exceeds rank state table size " << flags.size()
                                  << ", drain/unavailable state is not recorded");
            return false;
        }
        return !flags[rank].exchange(true, std::memory_order_acq_rel);
    }

    static void ClearRankFlag(std::vector<std::atomic<bool>> &flags, uint32_t rank)
    {
        if (rank >= flags.size()) {
            MMC_LOG_ERROR("rank " << rank << " exceeds rank state table size " << flags.size() << ", clear is ignored");
            return;
        }
        flags[rank].store(false, std::memory_order_release);
    }

    bool IsRankExcluded(uint32_t rank, const std::unordered_set<uint32_t> &excludeRanks) const
    {
        if (excludeRanks.find(rank) != excludeRanks.end()) {
            return true;
        }
        if (rank < drainingFlags_.size() && drainingFlags_[rank].load(std::memory_order_relaxed)) {
            return true;
        }
        return rank < unavailableFlags_.size() && unavailableFlags_[rank].load(std::memory_order_relaxed);
    }

    static void SubSat(std::atomic<uint64_t> &value, uint64_t delta)
    {
        uint64_t current = value.load(std::memory_order_relaxed);
        while (current >= delta && !value.compare_exchange_weak(current, current - delta, std::memory_order_relaxed)) {}
    }

    Result InnerAlloc(const AllocOptions &allocReq, std::vector<MmcMemBlobPtr> &blobs,
                      std::unordered_set<uint32_t> &excludeRanks)
    {
        if (allocators_.empty()) {
            MMC_LOG_ERROR("Alloc allocators_ is empty");
            return MMC_ERROR;
        }
        const size_t blobCountBefore = blobs.size();
        Result ret;
        switch (allocReq.flags_ & 0xFF) {
            case ALLOC_ARRANGE:
                ret = MmcLocalityStrategy::ArrangeLocality(allocators_, allocReq, blobs, excludeRanks, drainingFlags_,
                                                           unavailableFlags_);
                break;

            case ALLOC_FORCE_BY_RANK:
                ret = MmcLocalityStrategy::ForceAssign(allocators_, allocReq, blobs);
                break;

            case ALLOC_RANDOM:
                ret = MmcLocalityStrategy::RandomAssign(allocators_, allocReq, blobs, excludeRanks, drainingFlags_,
                                                        unavailableFlags_);
                break;

            case ALLOC_SESSION_AFFINITY:
            case ALLOC_LOCAL_FIRST:
                ret = MmcLocalityStrategy::AssignByRankOrder(allocators_, allocReq, blobs, excludeRanks, drainingFlags_,
                                                             unavailableFlags_);
                break;

            default:
                ret = MmcLocalityStrategy::ArrangeLocality(allocators_, allocReq, blobs, excludeRanks, drainingFlags_,
                                                           unavailableFlags_);
                break;
        }
        // Count every blob produced by this call, including partially allocated
        // blobs on failure; Alloc() frees them through Free(), which subtracts.
        for (size_t i = blobCountBefore; i < blobs.size(); ++i) {
            const auto &blob = blobs[i];
            if (blob != nullptr && static_cast<int>(blob->Type()) < MEDIA_NONE) {
                usedSize_[blob->Type()].fetch_add(blob->AllocSize(), std::memory_order_relaxed);
            }
        }
        return ret;
    }

    // maxAlignedSize_ 声明在 allocators_ 之前，确保析构时 blob allocator 先销毁（它们持有此指针）
    std::atomic<uint64_t> maxAlignedSize_{0};
    std::atomic<bool> enableMaxValueMode_{false};
    MmcAllocators allocators_;
    ReadWriteLock globalAllocLock_;
    mutable std::mutex drainingMutex_;
    std::vector<std::atomic<bool>> drainingFlags_;
    std::vector<std::atomic<bool>> unavailableFlags_;
    // Approximate per-media usage, updated on the allocation/free hot path so
    // watermark checks no longer need to lock and walk every rank allocator.
    std::atomic<uint64_t> usedSize_[MEDIA_NONE]{};
    std::atomic<uint64_t> totalSize_[MEDIA_NONE]{};
};

using MmcGlobalAllocatorPtr = MmcRef<MmcGlobalAllocator>;

} // namespace mmc
} // namespace ock

#endif // MEM_FABRIC_MMC_GLOBAL_ALLOCATOR_H
