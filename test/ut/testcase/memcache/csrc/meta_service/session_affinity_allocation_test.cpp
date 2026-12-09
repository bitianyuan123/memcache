/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025-2026. All rights reserved.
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
#include <array>
#include <atomic>
#include <iostream>
#include <numeric>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "mmc_meta_service.h"
#include "mmc_meta_backup_mgr_default.h"
#include "mmc_session_affinity.h"

namespace ock {
namespace mmc {
extern thread_local std::mt19937 gExpandRanksRng;

namespace {
constexpr uint32_t BACKEND_COUNT = 4;
constexpr uint32_t RANKS_PER_BACKEND = 8;
constexpr uint32_t RANK_COUNT = BACKEND_COUNT * RANKS_PER_BACKEND;
constexpr uint64_t BLOB_SIZE = SIZE_32K;
constexpr uint64_t RANK_CAPACITY = BLOB_SIZE * RANKS_PER_BACKEND;
constexpr size_t BLOCKS_PER_BACKEND =
    static_cast<size_t>(RANK_CAPACITY / BLOB_SIZE) * static_cast<size_t>(RANKS_PER_BACKEND);
constexpr size_t TOTAL_CAPACITY_BLOCKS = BLOCKS_PER_BACKEND * static_cast<size_t>(BACKEND_COUNT);
constexpr size_t SINGLE_BLOB_COUNT = 1;
constexpr uint16_t EVICT_HIGH = 100;
constexpr uint16_t EVICT_LOW = 99;
constexpr uint64_t LEASE_TTL_MS = 1;
constexpr size_t SIMULATED_SESSIONS = 2000;
constexpr size_t BLOCKS_PER_SESSION = 16;
constexpr size_t MIN_SESSION_SHARE = SIMULATED_SESSIONS / 5U;
constexpr size_t MAX_SESSION_SHARE = SIMULATED_SESSIONS * 3U / 10U;
constexpr uint32_t UNKNOWN_CALLER = UINT32_MAX;
} // namespace

class SessionAffinityMetaTest : public testing::Test {
public:
    void SetUp() override
    {
        service_ = MmcMakeRef<MmcMetaService>("session_affinity_test");
        service_->metaMgrProxy_ = MmcMakeRef<MmcMetaMgrProxy>(nullptr);
        ASSERT_EQ(service_->metaMgrProxy_->Start(LEASE_TTL_MS, EVICT_HIGH, EVICT_LOW), MMC_OK);
        allocator_ = service_->metaMgrProxy_->GetMetaManager()->globalAllocator_;
        service_->metaMgrProxy_->GetMetaManager()->SetStorageAllocationPreparer(
            [this](std::vector<AllocOptions> &options) {
                service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
            });
        auto backup = MmcMakeRef<MMCMetaBackUpMgrDefault>();
        ASSERT_NE(backup, nullptr);
        service_->metaBackUpMgrPtr_ = backup.Get();
        service_->started_ = true;
        for (uint32_t rank = 0; rank < RANK_COUNT; ++rank) {
            const std::string backend = "backend-" + std::to_string(rank / RANKS_PER_BACKEND);
            ASSERT_EQ(RegisterRank(rank, backend, {MEDIA_DRAM}), MMC_OK);
        }
    }

    void TearDown() override
    {
        if (service_ != nullptr && service_->metaMgrProxy_ != nullptr) {
            service_->metaMgrProxy_->Stop();
            service_->started_ = false;
        }
    }

protected:
    Result RegisterRank(uint32_t rank, const std::string &backendId, const std::vector<uint16_t> &media,
                        const StorageOptions &storageOptions = {})
    {
        std::vector<std::pair<std::string, MmcMemBlobDesc>> blobs;
        const std::vector<uint64_t> addresses(media.size(), RANK_CAPACITY * rank);
        const std::vector<uint64_t> capacities(media.size(), RANK_CAPACITY);
        return service_->BmRegister(rank, media, addresses, capacities, blobs, storageOptions, backendId, "", "memory");
    }

    auto Topology() const
    {
        return std::atomic_load_explicit(&service_->sessionAffinityTopology_, std::memory_order_acquire);
    }

    std::vector<uint32_t> CachedRanks(uint16_t media, const std::string &backendId) const
    {
        const auto snapshot = Topology();
        if (snapshot == nullptr) {
            return {};
        }
        const auto &nodes = snapshot->media[media];
        const auto iter = std::find(nodes.backendIds.begin(), nodes.backendIds.end(), backendId);
        if (iter == nodes.backendIds.end()) {
            return {};
        }
        const auto index = static_cast<size_t>(std::distance(nodes.backendIds.begin(), iter));
        return nodes.ranks[index];
    }

    AllocOptions MakeOptions(const std::string &sessionId, uint16_t media = MEDIA_DRAM)
    {
        AllocOptions option{
            BLOB_SIZE, static_cast<uint32_t>(SINGLE_BLOB_COUNT), media, {}, ALLOC_RANDOM | ALLOC_FLAGS_GVA_MALLOC_MASK};
        option.sessionId_ = sessionId;
        return option;
    }

    AllocOptions Prepare(const std::string &sessionId, uint32_t caller = UNKNOWN_CALLER)
    {
        auto option = MakeOptions(sessionId);
        service_->PrepareAllocationOptions(option, caller);
        return option;
    }

    Result Allocate(const AllocOptions &options, std::vector<MmcMemBlobPtr> &blobs)
    {
        return service_->GetMetaMgrProxy()->GetMetaManager()->AllocWithNodeFallback(options, blobs);
    }

    std::vector<uint32_t> BackendOrder(const AllocOptions &option) const
    {
        std::vector<uint32_t> order;
        for (size_t index = 0; index < option.preferredRank_.size(); index += RANKS_PER_BACKEND) {
            order.push_back(option.preferredRank_[index] / RANKS_PER_BACKEND);
        }
        return order;
    }

    void DropTopology()
    {
        std::atomic_store_explicit(&service_->sessionAffinityTopology_, MmcMetaService::SessionAffinityTopologyPtr{},
                                   std::memory_order_release);
    }

    void SetStrategy(uint32_t strategy)
    {
        service_->options_.allocStrategy = strategy;
    }

    void ForgetBackend(uint32_t backend)
    {
        for (uint32_t index = 0; index < RANKS_PER_BACKEND; ++index) {
            ASSERT_EQ(service_->ClearResource(backend * RANKS_PER_BACKEND + index), MMC_OK);
        }
    }

    MmcMetaServiceDefaultPtr service_;
    MmcGlobalAllocatorPtr allocator_;
};

TEST_F(SessionAffinityMetaTest, SameSessionPreservesNodeOrderAcrossCallersAndRankShuffles)
{
    const auto snapshot = Topology();
    ASSERT_NE(snapshot, nullptr);
    const auto cachedRanks = snapshot->media[MEDIA_DRAM].ranks;
    const auto first = Prepare("session-a", 0);
    ASSERT_EQ(first.preparationResult_, MMC_OK);
    ASSERT_EQ(first.preferredRank_.size(), RANK_COUNT);
    for (uint32_t caller = 0; caller < RANK_COUNT; ++caller) {
        const auto next = Prepare("session-a", caller);
        ASSERT_EQ(next.preparationResult_, MMC_OK);
        ASSERT_EQ(next.preferredRank_.size(), RANK_COUNT);
        for (size_t index = 0; index < next.preferredRank_.size(); ++index) {
            EXPECT_EQ(next.preferredRank_[index] / RANKS_PER_BACKEND, first.preferredRank_[index] / RANKS_PER_BACKEND);
        }
        EXPECT_EQ(std::set<uint32_t>(next.preferredRank_.begin(), next.preferredRank_.end()).size(), RANK_COUNT);
        EXPECT_NE(next.flags_ & ALLOC_FLAGS_GVA_MALLOC_MASK, 0U);
    }
    EXPECT_EQ(Topology(), snapshot);
    EXPECT_EQ(snapshot->media[MEDIA_DRAM].ranks, cachedRanks);
}

TEST_F(SessionAffinityMetaTest, FullPrimaryNodeSpillsToSecondHrwNode)
{
    auto option = MakeOptions("session-a");
    service_->PrepareAllocationOptions(option, UNKNOWN_CALLER);
    ASSERT_EQ(option.preparationResult_, MMC_OK);
    std::vector<MmcMemBlobPtr> held;
    for (size_t index = 0; index < RANKS_PER_BACKEND; ++index) {
        AllocOptions fill{RANK_CAPACITY, 1, MEDIA_DRAM, {option.preferredRank_[index]}, ALLOC_FORCE_BY_RANK};
        ASSERT_EQ(allocator_->Alloc(fill, held), MMC_OK);
    }
    AllocRequest request{"spill-key", option, static_cast<uint64_t>(SINGLE_BLOB_COUNT), UNKNOWN_CALLER};
    AllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->Alloc(request, response), MMC_OK);
    ASSERT_EQ(response.blobs_.size(), SINGLE_BLOB_COUNT);
    EXPECT_EQ(response.blobs_.front().rank_ / RANKS_PER_BACKEND,
              option.preferredRank_[RANKS_PER_BACKEND] / RANKS_PER_BACKEND);
    allocator_->Free(held);
}

TEST_F(SessionAffinityMetaTest, BatchAllocSpillsToNextNodesAsSessionGrows)
{
    constexpr size_t FULL_BACKENDS = 2;
    constexpr size_t REQUEST_BLOCKS = BLOCKS_PER_BACKEND * FULL_BACKENDS + SINGLE_BLOB_COUNT;
    const std::string sessionId = "session-42";
    const auto first = Prepare(sessionId);
    ASSERT_EQ(first.preparationResult_, MMC_OK);
    ASSERT_EQ(first.preferredRank_.size(), RANK_COUNT);
    const auto snapshot = Topology();
    BatchAllocRequest request;
    for (size_t block = 0; block < REQUEST_BLOCKS; ++block) {
        request.keys_.push_back("spill-block-" + std::to_string(block));
        request.options_.emplace_back(BLOB_SIZE, static_cast<uint32_t>(SINGLE_BLOB_COUNT), MEDIA_DRAM,
                                      std::vector<uint32_t>{}, ALLOC_RANDOM | ALLOC_FLAGS_GVA_MALLOC_MASK);
        request.options_.back().sessionId_ = sessionId;
    }
    service_->PrepareBatchAllocationOptions(request.options_, UNKNOWN_CALLER);
    for (const auto &option : request.options_) {
        ASSERT_EQ(option.sessionNodeEnds_.size(), BACKEND_COUNT);
        EXPECT_EQ(option.sessionNodeEnds_.front(), RANKS_PER_BACKEND);
        EXPECT_EQ(option.sessionNodeEnds_.back(), RANK_COUNT);
    }
    BatchAllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->BatchAlloc(request, response), MMC_OK);
    ASSERT_EQ(response.results_.size(), REQUEST_BLOCKS);
    ASSERT_EQ(response.blobs_.size(), REQUEST_BLOCKS);
    std::array<size_t, RANK_COUNT> rankBlocks{};
    for (size_t block = 0; block < REQUEST_BLOCKS; ++block) {
        ASSERT_EQ(response.results_[block], MMC_OK) << "Block index: " << block;
        ASSERT_EQ(response.blobs_[block].size(), SINGLE_BLOB_COUNT);
        const uint32_t rank = response.blobs_[block].front().rank_;
        ASSERT_LT(rank, RANK_COUNT);
        const size_t orderIndex = block / BLOCKS_PER_BACKEND;
        EXPECT_EQ(rank / RANKS_PER_BACKEND, first.preferredRank_[orderIndex * RANKS_PER_BACKEND] / RANKS_PER_BACKEND);
        ++rankBlocks[rank];
    }
    for (size_t index = 0; index < FULL_BACKENDS * RANKS_PER_BACKEND; ++index) {
        EXPECT_EQ(rankBlocks[first.preferredRank_[index]], RANK_CAPACITY / BLOB_SIZE);
    }
    EXPECT_EQ(Topology(), snapshot);
    std::cout << "SESSION_SPILL batchBlocks=" << REQUEST_BLOCKS
              << " firstBackend=" << first.preferredRank_.front() / RANKS_PER_BACKEND
              << " firstBlocks=" << BLOCKS_PER_BACKEND
              << " secondBackend=" << first.preferredRank_[RANKS_PER_BACKEND] / RANKS_PER_BACKEND
              << " secondBlocks=" << BLOCKS_PER_BACKEND
              << " thirdBackend=" << first.preferredRank_[FULL_BACKENDS * RANKS_PER_BACKEND] / RANKS_PER_BACKEND
              << " thirdBlocks=" << SINGLE_BLOB_COUNT << std::endl;
}

TEST_F(SessionAffinityMetaTest, FullNodesSpillInHrwOrderAndFreedPrimarySpaceIsReused)
{
    const std::string sessionId = "session-42";
    const auto first = Prepare(sessionId);
    ASSERT_EQ(first.preparationResult_, MMC_OK);
    ASSERT_EQ(first.preferredRank_.size(), RANK_COUNT);
    const auto snapshot = Topology();
    std::vector<MmcMemBlobPtr> held;
    std::array<size_t, RANK_COUNT> rankBlocks{};
    for (size_t block = 0; block < TOTAL_CAPACITY_BLOCKS; ++block) {
        const auto storageOptions =
            service_->GetMetaMgrProxy()->GetMetaManager()->PrepareStorageAllocations({{BLOB_SIZE, sessionId}});
        ASSERT_EQ(storageOptions.size(), SINGLE_BLOB_COUNT);
        const auto &option = storageOptions.front();
        ASSERT_EQ(option.preparationResult_, MMC_OK);
        std::vector<MmcMemBlobPtr> blobs;
        ASSERT_EQ(Allocate(option, blobs), MMC_OK) << "Block index: " << block;
        ASSERT_EQ(blobs.size(), SINGLE_BLOB_COUNT);
        const uint32_t rank = blobs.front()->Rank();
        ASSERT_LT(rank, RANK_COUNT);
        const size_t orderIndex = block / BLOCKS_PER_BACKEND;
        EXPECT_EQ(rank / RANKS_PER_BACKEND, first.preferredRank_[orderIndex * RANKS_PER_BACKEND] / RANKS_PER_BACKEND);
        ++rankBlocks[rank];
        held.push_back(blobs.front());
    }
    for (const size_t count : rankBlocks) {
        EXPECT_EQ(count, RANK_CAPACITY / BLOB_SIZE);
    }
    std::vector<MmcMemBlobPtr> extra;
    const auto fullResult = Allocate(Prepare(sessionId), extra);
    EXPECT_NE(fullResult, MMC_OK);
    EXPECT_TRUE(extra.empty());
    ASSERT_EQ(allocator_->Free(held.front()), MMC_OK);
    held.erase(held.begin());
    ASSERT_EQ(Allocate(Prepare(sessionId), extra), MMC_OK);
    ASSERT_EQ(extra.size(), SINGLE_BLOB_COUNT);
    const uint32_t reusedBackend = extra.front()->Rank() / RANKS_PER_BACKEND;
    EXPECT_EQ(reusedBackend, first.preferredRank_.front() / RANKS_PER_BACKEND);
    EXPECT_EQ(Topology(), snapshot);
    std::cout << "SESSION_SPILL fullBlocks=" << TOTAL_CAPACITY_BLOCKS << " exhaustedRet=" << fullResult
              << " reusedBackend=" << reusedBackend << std::endl;
    allocator_->Free(extra);
    allocator_->Free(held);
}

TEST_F(SessionAffinityMetaTest, ExhaustedCandidatesDoNotFallBackOutsideOrderedNodes)
{
    const auto option = Prepare("session-a");
    AllocOptions restricted = option;
    restricted.preferredRank_.resize(RANKS_PER_BACKEND);
    std::vector<MmcMemBlobPtr> held;
    for (uint32_t rank : restricted.preferredRank_) {
        AllocOptions fill{RANK_CAPACITY, 1, MEDIA_DRAM, {rank}, ALLOC_FORCE_BY_RANK};
        ASSERT_EQ(allocator_->Alloc(fill, held), MMC_OK);
    }
    std::vector<MmcMemBlobPtr> blobs;
    EXPECT_NE(allocator_->Alloc(restricted, blobs), MMC_OK);
    EXPECT_TRUE(blobs.empty());
    // Legacy local_first still retains its existing random fallback.
    restricted.flags_ = ALLOC_LOCAL_FIRST;
    ASSERT_EQ(allocator_->Alloc(restricted, blobs), MMC_OK);
    ASSERT_EQ(blobs.size(), 1U);
    EXPECT_NE(blobs.front()->Rank() / RANKS_PER_BACKEND, option.preferredRank_.front() / RANKS_PER_BACKEND);
    allocator_->Free(blobs);
    allocator_->Free(held);
}

TEST_F(SessionAffinityMetaTest, MixedBatchLeavesUnspecifiedKeyOnOriginalStrategy)
{
    SetStrategy(ALLOC_ARRANGE);
    const auto session = Prepare("session-a");
    const auto legacy = Prepare("");
    EXPECT_EQ(session.flags_ & 0xFFU, ALLOC_SESSION_AFFINITY);
    EXPECT_EQ(legacy.flags_ & 0xFFU, ALLOC_ARRANGE);
    EXPECT_TRUE(legacy.preferredRank_.empty());
    BatchAllocRequest request{{"session-key", "legacy-key"}, {session, legacy}, 0, 0, 0};
    service_->PrepareBatchAllocationOptions(request.options_, UNKNOWN_CALLER);
    BatchAllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->BatchAlloc(request, response), MMC_OK);
    ASSERT_EQ(response.results_.size(), request.keys_.size());
    EXPECT_EQ(response.results_, (std::vector<Result>{MMC_OK, MMC_OK}));
    ASSERT_EQ(response.blobs_.front().size(), 1U);
    EXPECT_EQ(response.blobs_.front().front().rank_ / RANKS_PER_BACKEND,
              session.preferredRank_.front() / RANKS_PER_BACKEND);
}

TEST_F(SessionAffinityMetaTest, DefaultSeedSupportsMixedBatchWithoutConfiguration)
{
    BatchAllocRequest request{{"session-key", "legacy-key"}, {Prepare("session-a"), Prepare("")}, 0, 0, 0};
    service_->PrepareBatchAllocationOptions(request.options_, UNKNOWN_CALLER);
    BatchAllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->BatchAlloc(request, response), MMC_OK);
    EXPECT_EQ(response.results_, (std::vector<Result>{MMC_OK, MMC_OK}));
}

TEST_F(SessionAffinityMetaTest, BatchSameSessionReusesOrderAndShufflesEachKey)
{
    constexpr size_t KEY_COUNT = 64;
    constexpr uint32_t RANDOM_SEED = 0;
    const std::vector<uint32_t> expectedOrder{0U, 3U, 2U, 1U};
    const auto snapshot = Topology();
    const auto originalRanks = snapshot->media[MEDIA_DRAM].ranks;
    std::vector<AllocOptions> options(KEY_COUNT, MakeOptions("session-42"));
    const auto savedRandom = gExpandRanksRng;
    gExpandRanksRng.seed(RANDOM_SEED);
    service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
    gExpandRanksRng = savedRandom;
    std::set<std::vector<uint32_t>> permutations;
    for (const auto &option : options) {
        ASSERT_EQ(option.preparationResult_, MMC_OK);
        ASSERT_EQ(option.preferredRank_.size(), RANK_COUNT);
        EXPECT_EQ(BackendOrder(option), expectedOrder);
        EXPECT_EQ(std::set<uint32_t>(option.preferredRank_.begin(), option.preferredRank_.end()).size(), RANK_COUNT);
        EXPECT_EQ(option.flags_ & 0xFFU, ALLOC_SESSION_AFFINITY);
        EXPECT_NE(option.flags_ & ALLOC_FLAGS_GVA_MALLOC_MASK, 0U);
        using Difference = std::vector<uint32_t>::difference_type;
        for (size_t node = SINGLE_BLOB_COUNT; node < option.sessionNodeEnds_.size(); ++node) {
            const auto begin = static_cast<Difference>(option.sessionNodeEnds_[node - SINGLE_BLOB_COUNT]);
            const auto end = static_cast<Difference>(option.sessionNodeEnds_[node]);
            EXPECT_TRUE(std::is_sorted(option.preferredRank_.begin() + begin, option.preferredRank_.begin() + end));
        }
        permutations.insert(option.preferredRank_);
    }
    EXPECT_GT(permutations.size(), SINGLE_BLOB_COUNT);
    EXPECT_EQ(Topology(), snapshot);
    EXPECT_EQ(snapshot->media[MEDIA_DRAM].ranks, originalRanks);
}

TEST_F(SessionAffinityMetaTest, BatchMixedSessionsMatchSingleKeyPlacementAndKeepLegacyRank)
{
    SetStrategy(ALLOC_ARRANGE);
    constexpr uint32_t LEGACY_RANK = RANK_COUNT - static_cast<uint32_t>(SINGLE_BLOB_COUNT);
    const auto orderA = BackendOrder(Prepare("session-42"));
    const auto orderB = BackendOrder(Prepare("session-a"));
    const std::vector<std::string> sessions{"session-42", "session-a", "session-42", "", "session-a", ""};
    BatchAllocRequest request;
    for (size_t index = 0; index < sessions.size(); ++index) {
        request.keys_.push_back("mixed-session-" + std::to_string(index));
        request.options_.push_back(MakeOptions(sessions[index]));
        request.options_.back().preferredRank_ = {LEGACY_RANK};
    }
    service_->PrepareBatchAllocationOptions(request.options_, UNKNOWN_CALLER);
    for (size_t index = 0; index < sessions.size(); ++index) {
        const auto &option = request.options_[index];
        ASSERT_EQ(option.preparationResult_, MMC_OK);
        if (sessions[index].empty()) {
            EXPECT_EQ(option.flags_ & 0xFFU, ALLOC_ARRANGE);
            EXPECT_EQ(option.preferredRank_, (std::vector<uint32_t>{LEGACY_RANK}));
        } else {
            EXPECT_EQ(BackendOrder(option), sessions[index] == "session-42" ? orderA : orderB);
        }
    }
    BatchAllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->BatchAlloc(request, response), MMC_OK);
    ASSERT_EQ(response.results_.size(), sessions.size());
    for (size_t index = 0; index < sessions.size(); ++index) {
        ASSERT_EQ(response.results_[index], MMC_OK);
        ASSERT_EQ(response.blobs_[index].size(), SINGLE_BLOB_COUNT);
        EXPECT_EQ(response.blobs_[index].front().rank_, request.options_[index].preferredRank_.front());
    }
}

TEST_F(SessionAffinityMetaTest, BatchDistinctSessionsMatchSingleKeyOrders)
{
    constexpr size_t KEY_COUNT = 16;
    std::vector<AllocOptions> options;
    std::vector<std::vector<uint32_t>> expected;
    for (size_t index = 0; index < KEY_COUNT; ++index) {
        const std::string session = "unique-session-" + std::to_string(index);
        expected.push_back(BackendOrder(Prepare(session)));
        options.push_back(MakeOptions(session));
    }
    service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
    for (size_t index = 0; index < KEY_COUNT; ++index) {
        ASSERT_EQ(options[index].preparationResult_, MMC_OK);
        ASSERT_EQ(options[index].preferredRank_.size(), RANK_COUNT);
        EXPECT_EQ(BackendOrder(options[index]), expected[index]);
    }
}

TEST_F(SessionAffinityMetaTest, BatchSameSessionSeparatesMediaAndResolvesDefault)
{
    constexpr uint32_t OTHER_HBM_RANK = RANK_COUNT - RANKS_PER_BACKEND;
    ASSERT_EQ(RegisterRank(0, "backend-0", {MEDIA_HBM}), MMC_OK);
    ASSERT_EQ(RegisterRank(OTHER_HBM_RANK, "backend-3", {MEDIA_HBM}), MMC_OK);
    const std::vector<uint16_t> media{MEDIA_HBM, MEDIA_DRAM, MEDIA_NONE, MEDIA_HBM, MEDIA_DRAM, MEDIA_NONE};
    std::vector<AllocOptions> options;
    for (const uint16_t type : media) {
        options.push_back(MakeOptions("session-42", type));
    }
    service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
    for (size_t index = 0; index < media.size(); ++index) {
        const auto &option = options[index];
        ASSERT_EQ(option.preparationResult_, MMC_OK);
        const uint16_t expectedMedia = static_cast<uint16_t>(media[index] == MEDIA_DRAM ? MEDIA_DRAM : MEDIA_HBM);
        EXPECT_EQ(option.mediaType_, expectedMedia);
        if (expectedMedia == MEDIA_HBM) {
            EXPECT_EQ(std::set<uint32_t>(option.preferredRank_.begin(), option.preferredRank_.end()),
                      (std::set<uint32_t>{0, OTHER_HBM_RANK}));
        } else {
            EXPECT_EQ(option.preferredRank_.size(), RANK_COUNT);
        }
    }
}

TEST_F(SessionAffinityMetaTest, BatchGroupFailureDoesNotAffectOtherGroupsOrLegacyKeys)
{
    constexpr size_t SESSION_LIMIT = 128;
    const std::string invalidSession(SESSION_LIMIT + SINGLE_BLOB_COUNT, 's');
    const std::vector<Result> expected{MMC_INVALID_PARAM, MMC_OK, MMC_INVALID_PARAM, MMC_INVALID_PARAM, MMC_OK};
    std::vector<AllocOptions> options{MakeOptions("session-a", MEDIA_HBM), MakeOptions("session-a"),
                                      MakeOptions(invalidSession), MakeOptions(invalidSession), MakeOptions("")};
    service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
    BatchAllocRequest request;
    request.options_ = options;
    for (size_t index = 0; index < options.size(); ++index) {
        EXPECT_EQ(options[index].preparationResult_, expected[index]);
        request.keys_.push_back("group-failure-" + std::to_string(index));
    }
    BatchAllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->BatchAlloc(request, response), MMC_OK);
    EXPECT_EQ(response.results_, expected);
}

TEST_F(SessionAffinityMetaTest, BatchWithoutTopologyStillSupportsLegacyKeys)
{
    DropTopology();
    SetStrategy(ALLOC_ARRANGE);
    std::vector<AllocOptions> options{MakeOptions("session-a"), MakeOptions("")};
    service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
    EXPECT_EQ(options.front().preparationResult_, MMC_INVALID_PARAM);
    EXPECT_EQ(options.back().preparationResult_, MMC_OK);
    EXPECT_EQ(options.back().flags_ & 0xFFU, ALLOC_ARRANGE);
    BatchAllocRequest request{{"unavailable-session", "legacy-without-topology"}, options, 0, 0, 0};
    BatchAllocResponse response;
    ASSERT_EQ(service_->GetMetaMgrProxy()->BatchAlloc(request, response), MMC_OK);
    EXPECT_EQ(response.results_, (std::vector<Result>{MMC_INVALID_PARAM, MMC_OK}));
}

TEST_F(SessionAffinityMetaTest, BatchUsesFreshTopologyAfterBackendRemoval)
{
    constexpr uint32_t REMOVED_BACKEND = 0;
    const auto oldSnapshot = Topology();
    std::vector<AllocOptions> first{MakeOptions("session-42"), MakeOptions("session-42")};
    service_->PrepareBatchAllocationOptions(first, UNKNOWN_CALLER);
    EXPECT_EQ(BackendOrder(first.front()), (std::vector<uint32_t>{0U, 3U, 2U, 1U}));
    ForgetBackend(REMOVED_BACKEND);
    ASSERT_NE(Topology(), oldSnapshot);
    auto second = first;
    service_->PrepareBatchAllocationOptions(second, UNKNOWN_CALLER);
    for (const auto &option : second) {
        ASSERT_EQ(option.preparationResult_, MMC_OK);
        EXPECT_EQ(option.preferredRank_.size(), RANK_COUNT - RANKS_PER_BACKEND);
        EXPECT_EQ(BackendOrder(option), (std::vector<uint32_t>{3U, 2U, 1U}));
    }
    EXPECT_EQ(oldSnapshot->media[MEDIA_DRAM].rankCount, RANK_COUNT);
}

TEST_F(SessionAffinityMetaTest, SeparatedModeDoesNotChangeLegacyPlacement)
{
    ASSERT_EQ(RegisterRank(0, "backend-0", {MEDIA_DRAM}, StorageOptions{true, true}), MMC_OK);
    ASSERT_TRUE(service_->GetMetaMgrProxy()->GetMetaManager()->IsSsdMetadataSeparated());
    EXPECT_EQ(Prepare("session-a").preparationResult_, MMC_OK);
    EXPECT_EQ(Prepare("").preparationResult_, MMC_OK);
    std::vector<AllocOptions> options{MakeOptions("session-a"), MakeOptions(""), MakeOptions("session-a")};
    service_->PrepareBatchAllocationOptions(options, UNKNOWN_CALLER);
    EXPECT_EQ(options.front().preparationResult_, MMC_OK);
    EXPECT_EQ(options.back().preparationResult_, MMC_OK);
    EXPECT_EQ(options[SINGLE_BLOB_COUNT].preparationResult_, MMC_OK);
}

TEST_F(SessionAffinityMetaTest, Xxh3PreservesExpectedNodeOrder)
{
    // Golden node order calculated independently with libxxhash XXH3_64bits and decimal-length-prefixed concatenation.
    const std::array<uint32_t, BACKEND_COUNT> expectedBackends{0U, 3U, 2U, 1U};
    const auto option = Prepare("session-42");
    ASSERT_EQ(option.preparationResult_, MMC_OK);
    ASSERT_EQ(option.preferredRank_.size(), RANK_COUNT);
    for (size_t index = 0; index < option.preferredRank_.size(); ++index) {
        EXPECT_EQ(option.preferredRank_[index] / RANKS_PER_BACKEND, expectedBackends[index / RANKS_PER_BACKEND]);
    }
}

TEST_F(SessionAffinityMetaTest, RemovedNodePreservesRemainingHrwOrder)
{
    const auto oldSnapshot = Topology();
    const auto before = Prepare("session-a");
    const uint32_t removed = before.preferredRank_.front() / RANKS_PER_BACKEND;
    ASSERT_EQ(service_->ClearResource(removed * RANKS_PER_BACKEND), MMC_OK);
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "backend-" + std::to_string(removed)).size(), RANKS_PER_BACKEND - 1U);
    EXPECT_EQ(Prepare("session-a").preferredRank_.size(), RANK_COUNT - 1U);
    ForgetBackend(removed);
    EXPECT_NE(Topology(), oldSnapshot);
    EXPECT_EQ(oldSnapshot->media[MEDIA_DRAM].rankCount, RANK_COUNT);
    const auto after = Prepare("session-a");
    ASSERT_EQ(after.preferredRank_.size(), RANK_COUNT - RANKS_PER_BACKEND);
    for (size_t index = 0; index < after.preferredRank_.size(); ++index) {
        EXPECT_EQ(after.preferredRank_[index] / RANKS_PER_BACKEND,
                  before.preferredRank_[index + RANKS_PER_BACKEND] / RANKS_PER_BACKEND);
    }
}

TEST_F(SessionAffinityMetaTest, MediaRemovalPreservesOtherMediaAndUpdatesDefault)
{
    ASSERT_EQ(RegisterRank(0, "backend-0", {MEDIA_HBM}), MMC_OK);
    const auto bothMedia = Topology();
    ASSERT_NE(bothMedia, nullptr);
    EXPECT_EQ(bothMedia->defaultMedia, MEDIA_HBM);
    EXPECT_EQ(CachedRanks(MEDIA_HBM, "backend-0"), (std::vector<uint32_t>{0}));
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "backend-0").size(), RANKS_PER_BACKEND);
    auto defaultRequest = Prepare("session-a");
    defaultRequest.mediaType_ = MEDIA_NONE;
    service_->PrepareAllocationOptions(defaultRequest, UNKNOWN_CALLER);
    EXPECT_EQ(defaultRequest.mediaType_, MEDIA_HBM);
    EXPECT_EQ(defaultRequest.preferredRank_, (std::vector<uint32_t>{0}));
    ASSERT_EQ(service_->BmUnregister(0, MEDIA_HBM), MMC_OK);
    EXPECT_NE(Topology(), bothMedia);
    EXPECT_EQ(Topology()->defaultMedia, MEDIA_DRAM);
    EXPECT_TRUE(CachedRanks(MEDIA_HBM, "backend-0").empty());
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "backend-0").size(), RANKS_PER_BACKEND);
    EXPECT_EQ(bothMedia->media[MEDIA_HBM].rankCount, 1U);
    defaultRequest = Prepare("session-a");
    defaultRequest.mediaType_ = MEDIA_NONE;
    service_->PrepareAllocationOptions(defaultRequest, UNKNOWN_CALLER);
    EXPECT_EQ(defaultRequest.preparationResult_, MMC_OK);
    EXPECT_EQ(defaultRequest.mediaType_, MEDIA_DRAM);
    EXPECT_EQ(defaultRequest.preferredRank_.size(), RANK_COUNT);
}

TEST_F(SessionAffinityMetaTest, ReconnectUpdatesBackendAndEmptyIdentityRemovesOnlyThatRank)
{
    const auto original = Topology();
    ASSERT_EQ(RegisterRank(0, "moved-backend", {MEDIA_DRAM}), MMC_OK);
    EXPECT_NE(Topology(), original);
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "moved-backend"), (std::vector<uint32_t>{0}));
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "backend-0").size(), RANKS_PER_BACKEND - 1U);
    EXPECT_EQ(original->media[MEDIA_DRAM].ranks.front().size(), RANKS_PER_BACKEND);
    ASSERT_EQ(RegisterRank(0, "", {MEDIA_DRAM}), MMC_OK);
    EXPECT_TRUE(CachedRanks(MEDIA_DRAM, "moved-backend").empty());
    EXPECT_EQ(Topology()->media[MEDIA_DRAM].rankCount, RANK_COUNT - 1U);
    EXPECT_EQ(Prepare("session-a").preferredRank_.size(), RANK_COUNT - 1U);
}

TEST_F(SessionAffinityMetaTest, DefaultMediaStillUsesMountedHbmWhenItsBackendIsEmpty)
{
    constexpr uint32_t EXTRA_RANK = RANK_COUNT;
    ASSERT_EQ(RegisterRank(EXTRA_RANK, "", {MEDIA_HBM}), MMC_OK);
    EXPECT_EQ(Topology()->defaultMedia, MEDIA_HBM);
    EXPECT_TRUE(Topology()->media[MEDIA_HBM].backendIds.empty());
    auto request = Prepare("session-a");
    request.mediaType_ = MEDIA_NONE;
    service_->PrepareAllocationOptions(request, UNKNOWN_CALLER);
    EXPECT_EQ(request.preparationResult_, MMC_INVALID_PARAM);
    EXPECT_EQ(Prepare("session-a").preparationResult_, MMC_OK);
}

TEST_F(SessionAffinityMetaTest, FailedUnmountKeepsMountedPoolAndSuccessRemovesIt)
{
    AllocOptions allocation{BLOB_SIZE, 1, MEDIA_DRAM, {0}, ALLOC_FORCE_BY_RANK};
    std::vector<MmcMemBlobPtr> held;
    ASSERT_EQ(allocator_->Alloc(allocation, held), MMC_OK);
    const auto original = Topology();
    EXPECT_NE(service_->BmUnregister(0, MEDIA_DRAM), MMC_OK);
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "backend-0").size(), RANKS_PER_BACKEND);
    allocator_->Free(held);
    ASSERT_EQ(service_->BmUnregister(0, MEDIA_DRAM), MMC_OK);
    EXPECT_EQ(CachedRanks(MEDIA_DRAM, "backend-0").size(), RANKS_PER_BACKEND - 1U);
    EXPECT_EQ(original->media[MEDIA_DRAM].rankCount, RANK_COUNT);
}

TEST_F(SessionAffinityMetaTest, ClearAllResourcesPublishesEmptyTopology)
{
    const auto original = Topology();
    ASSERT_EQ(service_->ClearAllResources(), MMC_OK);
    const auto empty = Topology();
    ASSERT_NE(empty, nullptr);
    EXPECT_NE(empty, original);
    EXPECT_EQ(empty->defaultMedia, MEDIA_NONE);
    EXPECT_EQ(empty->media[MEDIA_DRAM].rankCount, 0U);
    EXPECT_TRUE(empty->media[MEDIA_DRAM].backendIds.empty());
    EXPECT_EQ(Prepare("session-a").preparationResult_, MMC_INVALID_PARAM);
    EXPECT_EQ(original->media[MEDIA_DRAM].rankCount, RANK_COUNT);
}

TEST_F(SessionAffinityMetaTest, ReaderCanUseSnapshotsWhileRanksReconnect)
{
    constexpr size_t RECONNECT_ROUNDS = 16;
    constexpr size_t BACKEND_VARIANTS = 2;
    const auto original = Topology();
    const auto originalRanks = original->media[MEDIA_DRAM].ranks;
    std::atomic<bool> stop{false};
    std::atomic<bool> valid{true};
    std::atomic<size_t> reads{0};
    std::thread reader([&]() {
        do {
            const auto option = Prepare("concurrent-session");
            if (option.preparationResult_ != MMC_OK || option.preferredRank_.size() != RANK_COUNT) {
                valid.store(false);
            }
            reads.fetch_add(1);
        } while (!stop.load());
    });
    for (size_t round = 0; round < RECONNECT_ROUNDS; ++round) {
        const std::string backend = round % BACKEND_VARIANTS == 0 ? "moved-backend" : "backend-0";
        if (RegisterRank(0, backend, {MEDIA_DRAM}) != MMC_OK) {
            valid.store(false);
        }
    }
    stop.store(true);
    reader.join();
    EXPECT_TRUE(valid.load());
    EXPECT_GT(reads.load(), 0U);
    EXPECT_EQ(original->media[MEDIA_DRAM].ranks, originalRanks);
}

TEST_F(SessionAffinityMetaTest, SimulatesFourBackendsAndEightRanksWithoutMultipleMachines)
{
    std::array<size_t, BACKEND_COUNT> sessions{};
    std::array<size_t, RANK_COUNT> blocks{};
    for (size_t session = 0; session < SIMULATED_SESSIONS; ++session) {
        std::vector<MmcMemBlobPtr> held;
        const std::string sessionId = "simulated-session-" + std::to_string(session);
        const auto first = Prepare(sessionId);
        ASSERT_EQ(first.preparationResult_, MMC_OK);
        const uint32_t backend = first.preferredRank_.front() / RANKS_PER_BACKEND;
        ++sessions[backend];
        for (size_t block = 0; block < BLOCKS_PER_SESSION; ++block) {
            const auto option = Prepare(sessionId);
            ASSERT_EQ(Allocate(option, held), MMC_OK);
            const uint32_t rank = held.back()->Rank();
            ASSERT_EQ(rank / RANKS_PER_BACKEND, backend);
            ++blocks[rank];
        }
        allocator_->Free(held);
    }
    std::cout << "SESSION_SIMULATION sessions=" << SIMULATED_SESSIONS << " blocksPerSession=" << BLOCKS_PER_SESSION
              << std::endl;
    for (size_t backend = 0; backend < BACKEND_COUNT; ++backend) {
        EXPECT_GE(sessions[backend], MIN_SESSION_SHARE);
        EXPECT_LE(sessions[backend], MAX_SESSION_SHARE);
        auto begin = blocks.begin() + backend * RANKS_PER_BACKEND;
        const auto range = std::minmax_element(begin, begin + RANKS_PER_BACKEND);
        constexpr size_t RANK_SKEW_LIMIT = 2;
        EXPECT_LE(*range.second, *range.first * RANK_SKEW_LIMIT);
        std::cout << "SESSION_SIMULATION backend=" << backend << " sessions=" << sessions[backend] << " rankBlocks=";
        for (size_t rank = 0; rank < RANKS_PER_BACKEND; ++rank) {
            std::cout << blocks[backend * RANKS_PER_BACKEND + rank] << " ";
        }
        std::cout << std::endl;
    }
}

} // namespace mmc
} // namespace ock
