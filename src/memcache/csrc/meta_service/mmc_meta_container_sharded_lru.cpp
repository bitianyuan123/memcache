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

#ifndef MF_HYBRID_MMC_META_CONTAINER_SHARDED_LRU_H
#define MF_HYBRID_MMC_META_CONTAINER_SHARDED_LRU_H

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <queue>
#include <thread>
#include <vector>

#include "mmc_meta_container_lru.cpp"

namespace ock {
namespace mmc {

constexpr uint64_t kShardHashBits = 64;

template<typename Key, typename Value>
class MmcMetaContainerShardedLRU : public MmcMetaContainer<Key, Value> {
public:
    using typename MmcMetaContainer<Key, Value>::OwnedKey;

    explicit MmcMetaContainerShardedLRU(std::function<MediaType(const Value &)> getTypeFunc, uint32_t lruShardCount)
        : shardSelectShift_(kShardHashBits - GetShardSelectBits(lruShardCount))
    {
        shards_.reserve(lruShardCount);
        for (uint32_t i = 0; i < lruShardCount; ++i) {
            shards_.emplace_back(std::make_unique<MmcMetaContainerLRU<Key, Value>>(getTypeFunc));
        }
    }

    Result Insert(const Key &key, const Value &value) override
    {
        return ShardOf(key).Insert(key, value);
    }

    Result Get(const Key &key, Value &value) override
    {
        return ShardOf(key).Get(key, value);
    }

    Result Erase(const Key &key) override
    {
        return ShardOf(key).Erase(key);
    }

    Result Erase(const Key &key, Value &value) override
    {
        return ShardOf(key).Erase(key, value);
    }

    Result EraseIfMatch(const Key &key, const Value &expected) override
    {
        return ShardOf(key).EraseIfMatch(key, expected);
    }

    Result EraseIfEmpty(const Key &key, std::function<bool(const Value &)> isEmptyFunc) override
    {
        return ShardOf(key).EraseIfEmpty(key, isEmptyFunc);
    }

    size_t EraseIfEmptyBatch(const std::vector<OwnedKey> &keys,
                             const std::function<bool(const Value &)> &isEmptyFunc) override
    {
        if (keys.empty() || shards_.empty()) {
            return 0;
        }
        // 按 shard 归组后逐片一次写锁处理，避免逐 key 取写锁
        std::vector<std::vector<OwnedKey>> perShard(shards_.size());
        for (const auto &key : keys) {
            perShard[ShardIndex(key)].push_back(key);
        }
        size_t erased = 0;
        for (size_t i = 0; i < shards_.size(); ++i) {
            if (!perShard[i].empty()) {
                erased += shards_[i]->EraseIfEmptyBatch(perShard[i], isEmptyFunc);
            }
        }
        return erased;
    }

    Result EraseAll(std::function<void(const Key &, const Value &)> removeFunc) override
    {
        for (size_t i = 0; i < shards_.size(); ++i) {
            shards_[i]->EraseAll(removeFunc);
        }
        return MMC_OK;
    }

    void SetShardLruPool(MmcThreadPoolPtr pool) override
    {
        shardLruPool_ = std::move(pool);
    }

    void EraseIf(std::function<bool(const Key &, const Value &)> matchFunc) override
    {
        const size_t shardCount = shards_.size();
        if (shardCount == 0) {
            return;
        }
        if (shardLruPool_ == nullptr) {
            for (size_t i = 0; i < shardCount; ++i) {
                shards_[i]->EraseIf(matchFunc);
            }
            return;
        }

        std::vector<std::future<void>> futures;
        futures.reserve(shardCount);
        for (size_t i = 0; i < shardCount; ++i) {
            auto future = shardLruPool_->Enqueue([this, i, &matchFunc]() { shards_[i]->EraseIf(matchFunc); });
            if (!future.valid()) {
                // 线程池已停止（Enqueue 返回无效 future）：当前 shard 退化为串行执行
                shards_[i]->EraseIf(matchFunc);
                continue;
            }
            futures.emplace_back(std::move(future));
        }
        for (auto &future : futures) {
            try {
                future.get();
            } catch (const std::exception &e) {
                MMC_LOG_WARN("EraseIf shard task failed: " << e.what());
            }
        }
    }

    void IterateIf(std::function<bool(const Key &, const Value &)> matchFunc,
                   std::map<OwnedKey, Value> &matchedValues) override
    {
        const size_t shardCount = shards_.size();
        if (shardCount == 0) {
            return;
        }
        if (shardLruPool_ == nullptr) {
            for (size_t i = 0; i < shardCount; ++i) {
                shards_[i]->IterateIf(matchFunc, matchedValues);
            }
            return;
        }

        // 并行遍历：每个 shard 写自己的结果 map，避免并发写同一个 std::map；
        // 合并阶段单线程执行，语义与串行版本一致（matchFunc 需线程安全，见头文件约定）。
        std::vector<std::map<OwnedKey, Value>> shardResults(shardCount);
        std::vector<std::future<void>> futures;
        futures.reserve(shardCount);
        for (size_t i = 0; i < shardCount; ++i) {
            auto future = shardLruPool_->Enqueue(
                [this, i, &matchFunc, &shardResults]() { shards_[i]->IterateIf(matchFunc, shardResults[i]); });
            if (!future.valid()) {
                // 线程池已停止（Enqueue 返回无效 future）：当前 shard 退化为串行执行
                shards_[i]->IterateIf(matchFunc, shardResults[i]);
                continue;
            }
            futures.emplace_back(std::move(future));
        }
        for (auto &future : futures) {
            try {
                future.get();
            } catch (const std::exception &e) {
                MMC_LOG_WARN("IterateIf shard task failed: " << e.what());
            }
        }
        for (auto &result : shardResults) {
            matchedValues.insert(result.begin(), result.end());
        }
    }

    void GetAllKeys(std::vector<OwnedKey> &keys) override
    {
        for (size_t i = 0; i < shards_.size(); ++i) {
            shards_[i]->GetAllKeys(keys);
        }
    }

    size_t GetKeyCount() override
    {
        size_t keyCount = 0;
        for (size_t i = 0; i < shards_.size(); ++i) {
            keyCount += shards_[i]->GetKeyCount();
        }
        return keyCount;
    }

    size_t GetKeyCount(MediaType mediaType) override
    {
        if (mediaType >= MEDIA_NONE || mediaType == MEDIA_SSD) {
            return 0;
        }

        size_t keyCount = 0;
        for (const auto &shard : shards_) {
            keyCount += shard->GetKeyCount(mediaType);
        }
        return keyCount;
    }

    std::vector<OwnedKey> GetEvictCandidateKeys(MediaType mediaType, size_t count) override
    {
        std::vector<OwnedKey> keys;
        if (mediaType >= MEDIA_NONE || mediaType == MEDIA_SSD || count == 0 || shards_.empty()) {
            return keys;
        }

        constexpr size_t kCensusThreadCount = 4;
        const size_t shardCount = shards_.size();
        const size_t threadCount = std::min(kCensusThreadCount, shardCount);
        const size_t shardsPerThread = (shardCount + threadCount - 1) / threadCount;
        std::vector<size_t> shardCandidateCounts(shardCount);
        size_t candidateCount = 0;
        for (size_t shard = 0; shard < shardCount; ++shard) {
            shardCandidateCounts[shard] = shards_[shard]->GetEvictionCandidateCount(mediaType);
            candidateCount += shardCandidateCounts[shard];
        }
        if (candidateCount == 0) {
            return keys;
        }

        const size_t targetCount = std::min(count, candidateCount);
        const auto coldSequences =
            CollectGlobalColdSequences(mediaType, targetCount, shardCandidateCounts, threadCount, shardsPerThread);
        if (coldSequences.empty()) {
            return keys;
        }

        auto candidates = CollectCandidates(mediaType, coldSequences.back(), true, threadCount, shardsPerThread);
        std::sort(candidates.begin(), candidates.end(), [](const ShardCandidate &left, const ShardCandidate &right) {
            return left.candidate.accessSequence < right.candidate.accessSequence;
        });

        keys.reserve(std::min(targetCount, candidates.size()));
        for (const auto &candidate : candidates) {
            if (keys.size() >= targetCount) {
                break;
            }
            keys.push_back(candidate.candidate.key);
        }
        return keys;
    }

    Result Promote(const Key &key) override
    {
        return ShardOf(key).Promote(key);
    }

    Result BatchPromote(const std::vector<Key> &keys) override
    {
        if (keys.empty()) {
            return MMC_OK;
        }
        if (shards_.size() == 1) {
            return shards_[0]->BatchPromote(keys);
        }
        // 按 shard 分桶，各 shard 内部一次持锁批量提升
        std::vector<std::vector<Key>> shardKeys(shards_.size());
        for (const Key &key : keys) {
            shardKeys[ShardIndex(key)].push_back(key);
        }
        for (size_t shard = 0; shard < shards_.size(); ++shard) {
            if (!shardKeys[shard].empty()) {
                shards_[shard]->BatchPromote(shardKeys[shard]);
            }
        }
        return MMC_OK;
    }

    Result Demote(const Key &key) override
    {
        return ShardOf(key).Demote(key);
    }

    Result DemoteIfMatch(const Key &key, const Value &expected) override
    {
        return ShardOf(key).DemoteIfMatch(key, expected);
    }

    MediaType GetMediaType(const Key &key) override
    {
        return ShardOf(key).GetMediaType(key);
    }

    Result InsertLru(const Key &key, MediaType type) override
    {
        return ShardOf(key).InsertLru(key, type);
    }

    Result InsertLruIfMatch(const Key &key, const Value &expected, MediaType type) override
    {
        return ShardOf(key).InsertLruIfMatch(key, expected, type);
    }

    Result RemoveFromLru(const Key &key, MediaType type) override
    {
        return ShardOf(key).RemoveFromLru(key, type);
    }

    void MultiLevelElimination(const std::vector<std::pair<uint16_t, uint16_t>> &evictWatermarks,
                               const std::vector<MediaType> &needEvictList,
                               const std::vector<uint16_t> &nowMemoryThresholds,
                               std::function<EvictResult(const Key &, const Value &, MediaType)> moveFunc,
                               uint32_t yieldInterval = 0, uint32_t yieldDurationUs = 0) override
    {
        for (size_t i = 0; i < needEvictList.size(); ++i) {
            const MediaType mediaType = needEvictList[i];
            const uint16_t nowThreshold = nowMemoryThresholds[i];
            if (mediaType >= MEDIA_NONE || mediaType == MEDIA_SSD) {
                MMC_LOG_ERROR("Invalid mediaType: " << mediaType);
                continue;
            }

            const uint16_t high = evictWatermarks[mediaType].first;
            const uint16_t low = evictWatermarks[mediaType].second;
            if (high == 0 || nowThreshold <= low) {
                continue;
            }

            EvictMedia(mediaType, static_cast<uint16_t>(nowThreshold - low), high,
                       {moveFunc, yieldInterval, yieldDurationUs});
        }
    }

    size_t EvictDefragTargets(const std::vector<Key> &keys,
                              std::function<EvictResult(const Key &, const Value &, MediaType)> moveFunc,
                              MediaType mediaType, uint32_t yieldInterval = 0, uint32_t yieldDurationUs = 0) override
    {
        std::vector<std::vector<Key>> shardKeys(shards_.size());
        for (const auto &key : keys) {
            shardKeys[ShardIndex(key)].push_back(key);
        }

        size_t evicted = 0;
        for (size_t shard = 0; shard < shards_.size(); ++shard) {
            if (shardKeys[shard].empty()) {
                continue;
            }
            const size_t shardEvicted = shards_[shard]->EvictDefragTargets(shardKeys[shard], moveFunc, mediaType,
                                                                           yieldInterval, yieldDurationUs);
            evicted += shardEvicted;
            MMC_LOG_DEBUG("EvictDefragTargets shard " << shard << ", media: " << mediaType << ", keys: "
                                                      << shardKeys[shard].size() << ", evicted: " << shardEvicted);
        }

        MMC_LOG_INFO("EvictDefragTargets done, media: " << mediaType << ", shards: " << shards_.size()
                                                        << ", keys: " << keys.size() << ", evicted: " << evicted);
        return evicted;
    }

private:
    using Candidate = typename MmcMetaContainerLRU<Key, Value>::EvictionCandidate;

    struct ShardCandidate {
        size_t shard;
        Candidate candidate;
    };

    struct EvictionScan {
        MediaType mediaType;
        size_t threadCount;
        size_t shardsPerThread;
    };

    struct EvictionBatch {
        std::vector<ShardCandidate> primary;
        std::vector<ShardCandidate> reserve;
        size_t targetCount = 0;
        uint64_t reserveCutoff = 0;
        bool recoveredFullPopulation = false;
    };

    struct EvictionAction {
        const std::function<EvictResult(const Key &, const Value &, MediaType)> &move;
        uint32_t yieldInterval;
        uint32_t yieldDurationUs;
    };

    struct EvictionProgress {
        size_t evicted = 0;
        size_t attempted = 0;
    };

    static void PartitionCandidates(std::vector<ShardCandidate> &candidates, uint64_t targetCutoff,
                                    EvictionBatch &batch)
    {
        // 两个候选组内部都不要求有序。
        // 所有 primary candidate 都属于全局目标集合；
        // 只有当并发变化导致部分 primary candidate 失效时，才会使用 reserve candidate。
        batch.primary.reserve(batch.targetCount);
        batch.reserve.reserve(candidates.size() - batch.targetCount);
        for (auto &candidate : candidates) {
            if (candidate.candidate.accessSequence <= targetCutoff) {
                batch.primary.push_back(std::move(candidate));
            } else {
                batch.reserve.push_back(std::move(candidate));
            }
        }
    }

    EvictionBatch PrepareEvictionBatch(const EvictionScan &scan, size_t numEvictObjs,
                                       const std::vector<uint64_t> &coldSequences)
    {
        EvictionBatch batch;
        // 确定全局淘汰边界后，再把边界以内的真实 key 候选收集出来
        std::vector<ShardCandidate> candidates;
        uint64_t targetCutoff = 0;
        if (coldSequences.size() >= numEvictObjs) {
            targetCutoff = coldSequences[numEvictObjs - 1];
            batch.reserveCutoff = coldSequences.back();
            candidates =
                CollectCandidates(scan.mediaType, batch.reserveCutoff, true, scan.threadCount, scan.shardsPerThread);
        }

        // 正常候选不够目标数，说明两个阶段之间发生了较严重的并发变化， 重新收集candidate
        if (candidates.size() < numEvictObjs) {
            candidates = CollectCandidates(scan.mediaType, std::numeric_limits<uint64_t>::max(), true, scan.threadCount,
                                           scan.shardsPerThread);
            batch.recoveredFullPopulation = true;
        }
        if (candidates.empty()) {
            return batch;
        }

        batch.targetCount = std::min(numEvictObjs, candidates.size());
        if (batch.recoveredFullPopulation) {
            // 这是一个很少触发的路径：在 key 物化之前，有界快照已经发生了变化。进入全量重收集之后，candidates 是 当前所有可淘汰对象，要重新计算 targetCutoff
            auto targetIter = candidates.begin() + (batch.targetCount - 1);
            std::nth_element(candidates.begin(), targetIter, candidates.end(),
                             [](const ShardCandidate &left, const ShardCandidate &right) {
                                 return left.candidate.accessSequence < right.candidate.accessSequence;
                             });
            targetCutoff = targetIter->candidate.accessSequence;
        }
        PartitionCandidates(candidates, targetCutoff, batch);
        return batch;
    }

    size_t EvictBatch(const EvictionScan &scan, const EvictionBatch &batch, bool hasMoreCandidates,
                      const EvictionAction &action)
    {
        // 阶段 3：在候选项所属 shard 的锁保护下重新校验。
        // 从候选收集到真正执行之间，候选项可能已经被提升、删除，或移动到了其他位置。
        // 如果发生这种情况，就使用 reserve candidate 补足目标数量。
        EvictionProgress progress;
        EvictCandidates(batch.primary, batch.targetCount, progress, scan.mediaType, action);
        if (progress.evicted < batch.targetCount) {
            EvictCandidates(batch.reserve, batch.targetCount, progress, scan.mediaType, action);
        }
        if (progress.evicted < batch.targetCount && !batch.recoveredFullPopulation && hasMoreCandidates) {
            // 因为并发 Get/Promote、删除、换介质等，很多候选在真正淘汰时已失效，EvictCandidate 返回 FAIL。主候选和备用候选都试完后，实际淘汰数还没达到 targetCount
            // 在这条少见的恢复路径中，仍然会扫描剩余候选， 继续尝试淘汰，直到达到 targetCount 或候选耗尽
            // 但扫描过程会并行执行。
            auto refillCandidates =
                CollectCandidates(scan.mediaType, batch.reserveCutoff, false, scan.threadCount, scan.shardsPerThread);
            EvictCandidates(refillCandidates, batch.targetCount, progress, scan.mediaType, action);
        }
        return progress.evicted;
    }

    void EvictMedia(MediaType mediaType, uint16_t excess, uint16_t high, const EvictionAction &action)
    {
        constexpr size_t CENSUS_THREAD_COUNT = 4;
        const size_t shardCount = shards_.size();
        const size_t threadCount = std::min(CENSUS_THREAD_COUNT, shardCount);
        const size_t shardsPerThread = (shardCount + threadCount - 1) / threadCount;
        size_t candidateCount = 0;
        std::vector<size_t> shardCandidateCounts(shardCount);

        // 统计所有 shard 中这个介质层的 LRU 对象数
        for (size_t shard = 0; shard < shardCount; ++shard) {
            shardCandidateCounts[shard] = shards_[shard]->GetEvictionCandidateCount(mediaType);
            candidateCount += shardCandidateCounts[shard];
        }
        if (candidateCount == 0) {
            return;
        }

        const size_t numEvictObjs = std::max(
            std::min(candidateCount * static_cast<size_t>(excess) / high, candidateCount), static_cast<size_t>(1));

        constexpr size_t MIN_RESERVE_SLACK = 64;
        constexpr size_t RESERVE_SLACK_DIVISOR = 10;
        // 多拿一些候选，应对候选在执行前失效；
        const size_t reserveSlack =
            std::max(MIN_RESERVE_SLACK, (numEvictObjs + RESERVE_SLACK_DIVISOR - 1) / RESERVE_SLACK_DIVISOR);
        const size_t reserveCount = std::min(candidateCount, numEvictObjs + reserveSlack);

        const auto coldSequences =
            CollectGlobalColdSequences(mediaType, reserveCount, shardCandidateCounts, threadCount, shardsPerThread);

        const EvictionScan scan{mediaType, threadCount, shardsPerThread};
        const auto batch = PrepareEvictionBatch(scan, numEvictObjs, coldSequences);
        if (batch.targetCount == 0) {
            return;
        }
        const size_t evicted = EvictBatch(scan, batch, reserveCount < candidateCount, action);
        MMC_LOG_INFO("Evicted " << evicted << " keys from " << mediaType << ". Candidate count: " << candidateCount
                                << ".");
    }

    template<typename Func>
    void ForEachShardRangeInParallel(size_t threadCount, size_t shardsPerThread, Func func)
    {
        std::vector<std::thread> threads;
        threads.reserve(threadCount);
        for (size_t thread = 0; thread < threadCount; ++thread) {
            threads.emplace_back([&, thread] {
                const size_t firstShard = thread * shardsPerThread;
                const size_t lastShard = std::min(firstShard + shardsPerThread, shards_.size());
                func(thread, firstShard, lastShard);
            });
        }
        for (auto &thread : threads) {
            thread.join();
        }
    }

    std::vector<uint64_t> CollectGlobalColdSequences(MediaType mediaType, size_t reserveCount,
                                                     const std::vector<size_t> &shardCandidateCounts,
                                                     size_t threadCount, size_t shardsPerThread)
    {
        std::vector<std::vector<uint64_t>> shardFrontiers(shards_.size());
        ForEachShardRangeInParallel(threadCount, shardsPerThread, [&](size_t, size_t firstShard, size_t lastShard) {
            for (size_t shard = firstShard; shard < lastShard; ++shard) {
                shards_[shard]->CollectColdestEvictionSequences(
                    mediaType, std::min(reserveCount, shardCandidateCounts[shard]), shardFrontiers[shard]);
            }
        });

        // 把各 shard 的“最冷访问序号”做一次全局归并，选出全局最老的前 reserveCount 个候选。
        struct HeapEntry {
            size_t shard;
            size_t index;
        };
        auto older = [&shardFrontiers](const HeapEntry &left, const HeapEntry &right) {
            return shardFrontiers[left.shard][left.index] > shardFrontiers[right.shard][right.index];
        };
        std::priority_queue<HeapEntry, std::vector<HeapEntry>, decltype(older)> coldHeap(older);
        for (size_t shard = 0; shard < shards_.size(); ++shard) {
            if (!shardFrontiers[shard].empty()) {
                coldHeap.push({shard, 0});
            }
        }

        std::vector<uint64_t> coldSequences;
        coldSequences.reserve(reserveCount);
        while (!coldHeap.empty() && coldSequences.size() < reserveCount) {
            const auto entry = coldHeap.top();
            coldHeap.pop();
            coldSequences.push_back(shardFrontiers[entry.shard][entry.index]);
            if (entry.index + 1 < shardFrontiers[entry.shard].size()) {
                coldHeap.push({entry.shard, entry.index + 1});
            }
        }
        return coldSequences;
    }

    std::vector<ShardCandidate> CollectCandidates(MediaType mediaType, uint64_t cutoff, bool olderOrEqual,
                                                  size_t threadCount, size_t shardsPerThread)
    {
        std::vector<std::vector<ShardCandidate>> localCandidates(threadCount);
        ForEachShardRangeInParallel(
            threadCount, shardsPerThread, [&](size_t thread, size_t firstShard, size_t lastShard) {
                for (size_t shard = firstShard; shard < lastShard; ++shard) {
                    std::vector<Candidate> shardCandidates;
                    shards_[shard]->CollectEvictionCandidates(mediaType, cutoff, olderOrEqual, shardCandidates);
                    for (auto &candidate : shardCandidates) {
                        localCandidates[thread].push_back({shard, std::move(candidate)});
                    }
                }
            });

        std::vector<ShardCandidate> candidates;
        for (auto &local : localCandidates) {
            candidates.insert(candidates.end(), std::make_move_iterator(local.begin()),
                              std::make_move_iterator(local.end()));
        }
        return candidates;
    }

    void EvictCandidates(const std::vector<ShardCandidate> &batch, size_t targetCount, EvictionProgress &progress,
                         MediaType mediaType, const EvictionAction &action)
    {
        for (const auto &candidate : batch) {
            if (progress.evicted >= targetCount)
                break;
            const auto result = shards_[candidate.shard]->EvictCandidate(candidate.candidate, action.move, mediaType);
            if (result != EvictResult::FAIL) {
                ++progress.evicted;
            }
            ++progress.attempted;
            if (action.yieldInterval > 0 && action.yieldDurationUs > 0 &&
                progress.attempted % action.yieldInterval == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(action.yieldDurationUs));
            }
        }
    }

    static uint64_t GetShardSelectBits(uint32_t shardCount)
    {
        uint64_t shardSelectBits = 0;
        while (shardCount > 1) {
            ++shardSelectBits;
            shardCount >>= 1;
        }
        return shardSelectBits;
    }

    MmcMetaContainerLRU<Key, Value> &ShardOf(const Key &key)
    {
        return *shards_[ShardIndex(key)];
    }

    size_t ShardIndex(const Key &key) const
    {
        if (shards_.size() == 1) {
            return 0;
        }
        const uint64_t hash = static_cast<uint64_t>(std::hash<Key>{}(key));
        return hash >> shardSelectShift_;
    }

    uint64_t shardSelectShift_;
    std::vector<std::unique_ptr<MmcMetaContainerLRU<Key, Value>>> shards_;
    MmcThreadPoolPtr shardLruPool_;
};

template class MmcMetaContainerShardedLRU<std::string, MmcMemObjMetaPtr>;
template class MmcMetaContainerShardedLRU<std::string_view, MmcMemObjMetaPtr>;

template<typename Key, typename Value>
MmcRef<MmcMetaContainer<Key, Value>>
MmcMetaContainerFactory<Key, Value>::Create(MetaLruType lruType, std::function<MediaType(const Value &)> getTypeFunc,
                                            uint32_t lruShardCount)
{
    switch (lruType) {
        case MetaLruType::LRU:
            return MmcMakeRef<MmcMetaContainerLRU<Key, Value>>(getTypeFunc).Get();
        case MetaLruType::SHARDED_LRU:
            return MmcMakeRef<MmcMetaContainerShardedLRU<Key, Value>>(getTypeFunc, lruShardCount).Get();
        default:
            return nullptr;
    }
}

template class MmcMetaContainerFactory<std::string, MmcMemObjMetaPtr>;
template class MmcMetaContainerFactory<std::string_view, MmcMemObjMetaPtr>;

} // namespace mmc
} // namespace ock

#endif // MF_HYBRID_MMC_META_CONTAINER_SHARDED_LRU_H
