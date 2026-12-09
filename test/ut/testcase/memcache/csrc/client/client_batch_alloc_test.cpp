/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2026-2026. All rights reserved.
 * MemCache_Hybrid is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <future>
#include <tuple>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

// Load dependencies before changing access to the client under test.
#include "mmc_common_includes.h"
#include "mmc_meta_net_client.h"
#include "mmc_def.h"
#include "mmc_bm_proxy.h"
#include "mmc_interval_map.h"
#include "mmc_client_local_gva_blob_tracker.h"
#include "mmc_ubs_io_proxy.h"
#include "mmc_thread_pool.h"
#include "mmc_msg_client_meta.h"
#include "mmc_bandwidth_collector.h"

#define private public
#include "mmc_client_default.h"
#undef private

using namespace ock::mmc;

constexpr uint64_t TEST_GVA = 4096;
constexpr uint64_t TEST_SIZE = 4096;
constexpr uint64_t TEST_LEASE_TTL_MS = 5000;
constexpr uint64_t TEST_OPERATE_ID = 1;

TEST(ClientBatchAlloc, ReadableSsdOnlyReturnsSentinelWithoutRegistration)
{
    for (uint64_t ssdGva : {uint64_t{0}, UINT64_MAX}) {
        MmcClientDefault client("batch_alloc_test");
        const std::vector<MmcMemBlobDesc> blobs{{0, ssdGva, TEST_SIZE, MEDIA_SSD, READABLE, 0}};
        uintptr_t gva = 0;
        EXPECT_EQ(client.RegisterBatchAllocBlobs("ssd_key", blobs, TEST_OPERATE_ID, gva), MMC_OK);
        EXPECT_EQ(gva, static_cast<uintptr_t>(UINT64_MAX));
        LocalGvaBlobInfo info;
        EXPECT_EQ(client.gvaBlobTracker_.FindBlobByKey("ssd_key", info), MMC_UNMATCHED_KEY);
    }
}

TEST(ClientBatchAlloc, MixedMediaSelectsResidentBlobRegardlessOfOrder)
{
    const MmcMemBlobDesc ssdBlob{0, 0, TEST_SIZE, MEDIA_SSD, READABLE, 0};
    for (MediaType media : {MEDIA_DRAM, MEDIA_HBM}) {
        const MmcMemBlobDesc memoryBlob{0,         TEST_GVA,         TEST_SIZE, static_cast<uint16_t>(media),
                                        ALLOCATED, TEST_LEASE_TTL_MS};
        for (const auto &blobs :
             {std::vector<MmcMemBlobDesc>{ssdBlob, memoryBlob}, std::vector<MmcMemBlobDesc>{memoryBlob, ssdBlob}}) {
            MmcClientDefault client("batch_alloc_test");
            uintptr_t gva = 0;
            ASSERT_EQ(client.RegisterBatchAllocBlobs("memory_key", blobs, TEST_OPERATE_ID, gva), MMC_OK);
            EXPECT_EQ(gva, static_cast<uintptr_t>(TEST_GVA));
            LocalGvaBlobInfo info;
            ASSERT_EQ(client.gvaBlobTracker_.FindWritable(TEST_GVA, TEST_SIZE, info), MMC_OK);
            EXPECT_EQ(info.blob.mediaType_, static_cast<uint16_t>(media));
        }
    }
}

TEST(ClientBatchAlloc, InvalidBlobsLeaveFailureGvaWithoutRegistration)
{
    const std::vector<MmcMemBlobDesc> invalidBlobs{
        {0, 0, TEST_SIZE, MEDIA_DRAM, ALLOCATED, TEST_LEASE_TTL_MS},
        {0, UINT64_MAX, TEST_SIZE, MEDIA_DRAM, ALLOCATED, TEST_LEASE_TTL_MS},
        {0, TEST_GVA, 0, MEDIA_DRAM, ALLOCATED, TEST_LEASE_TTL_MS},
        {0, 0, TEST_SIZE, MEDIA_SSD, ALLOCATED, 0},
        {0, 0, 0, MEDIA_SSD, READABLE, 0},
    };
    for (const auto &blob : invalidBlobs) {
        MmcClientDefault client("batch_alloc_test");
        uintptr_t gva = 0;
        EXPECT_NE(client.RegisterBatchAllocBlobs("invalid_key", {blob}, TEST_OPERATE_ID, gva), MMC_OK);
        EXPECT_EQ(gva, static_cast<uintptr_t>(0));
        LocalGvaBlobInfo info;
        EXPECT_EQ(client.gvaBlobTracker_.FindBlobByKey("invalid_key", info), MMC_UNMATCHED_KEY);
    }
}

TEST(ClientBatchAlloc, UninitializedClientReturnsZeroForEveryKey)
{
    MmcClientDefault client("batch_alloc_test");
    const std::vector<std::string> keys{"key_a", "key_b"};
    const std::vector<size_t> sizes(keys.size(), static_cast<size_t>(TEST_SIZE));
    std::vector<uintptr_t> gvas(keys.size(), static_cast<uintptr_t>(UINT64_MAX));
    const mmc_put_options options{};
    EXPECT_EQ(client.BatchMalloc(keys, sizes, options, TEST_LEASE_TTL_MS, gvas), MMC_CLIENT_NOT_INIT);
    EXPECT_EQ(gvas, std::vector<uintptr_t>(keys.size(), 0));
}

TEST(ClientSessionAffinity, OptionalAndMixedSessionValidation)
{
    constexpr size_t KEY_COUNT = 3;
    EXPECT_TRUE(ValidateSessionIds({}, KEY_COUNT));
    EXPECT_TRUE(ValidateSessionIds({"session-a", "", "session-b"}, KEY_COUNT));
    EXPECT_TRUE(ValidateSessionIds({"", "", ""}, KEY_COUNT));
    EXPECT_TRUE(ValidateSessionIds({std::string(MAX_SESSION_ID_BYTES, 's')}, 1U));
    EXPECT_FALSE(ValidateSessionIds({std::string(MAX_SESSION_ID_BYTES + 1U, 's')}, 1U));
    EXPECT_FALSE(ValidateSessionIds({"session-a"}, KEY_COUNT));
}

TEST(ClientSessionAffinity, MixedKeysKeepLegacyFlagsAndGvaMallocMarker)
{
    MmcClientDefault client("session_test");
    mmc_put_options options{};
    options.replicaNum = 1;
    options.policy = NATIVE_AFFINITY;
    std::fill(std::begin(options.preferredLocalServiceIDs), std::end(options.preferredLocalServiceIDs), -1);
    const std::string maxSessionId(MAX_SESSION_ID_BYTES, 's');
    const std::vector<const char *> sessionIds{"session-a", "", maxSessionId.c_str()};
    options.sessionIds = sessionIds.data();
    options.sessionIdCount = sessionIds.size();
    const uint32_t flags = ALLOC_RANDOM | ALLOC_FLAGS_GVA_MALLOC_MASK;
    for (size_t index = 0; index < options.sessionIdCount; ++index) {
        AllocOptions result;
        ASSERT_EQ(client.PrepareAllocOpt(TEST_SIZE, options, flags, result, index), MMC_OK);
        EXPECT_EQ(result.sessionId_, options.sessionIds[index]);
        EXPECT_NE(result.flags_ & ALLOC_FLAGS_GVA_MALLOC_MASK, 0U);
        if (result.sessionId_.empty()) {
            EXPECT_EQ(result.flags_, flags);
            EXPECT_EQ(result.preferredRank_.size(), 1U);
        } else {
            EXPECT_EQ(result.flags_ & 0xFFU, ALLOC_SESSION_AFFINITY);
            EXPECT_TRUE(result.preferredRank_.empty());
        }
    }
}

TEST(ClientSessionAffinity, BatchRetryKeepsOriginalKeySessionAssociation)
{
    mmc_put_options options{};
    const std::vector<const char *> sessionIds{"session-a", "", "session-c", "session-d"};
    options.sessionIds = sessionIds.data();
    options.sessionIdCount = sessionIds.size();
    constexpr size_t FIRST_RETRY = 1;
    constexpr size_t SECOND_RETRY = 3;
    const auto retry = SelectPutRetrySessionIds(options, {SECOND_RETRY, FIRST_RETRY});
    EXPECT_EQ(retry, (std::vector<const char *>{sessionIds[SECOND_RETRY], sessionIds[FIRST_RETRY]}));
    EXPECT_EQ(options.sessionIdCount, sessionIds.size());
    EXPECT_TRUE(SelectPutRetrySessionIds({}, {SECOND_RETRY, FIRST_RETRY}).empty());
}

TEST(ClientSessionAffinity, MixedBatchPreservesExplicitRanksForUnspecifiedSessions)
{
    constexpr int32_t FORCED_RANK = 7;
    MmcClientDefault client("mixed_preferred_rank_test");
    mmc_put_options options{};
    options.replicaNum = 1;
    std::fill(std::begin(options.preferredLocalServiceIDs), std::end(options.preferredLocalServiceIDs), -1);
    options.preferredLocalServiceIDs[0] = FORCED_RANK;
    const std::vector<const char *> sessionIds{"session-a", nullptr};
    options.sessionIds = sessionIds.data();
    options.sessionIdCount = sessionIds.size();
    const uint32_t flags = ALLOC_RANDOM | ALLOC_FLAGS_GVA_MALLOC_MASK;
    AllocOptions session;
    ASSERT_EQ(client.PrepareAllocOpt(TEST_SIZE, options, flags, session, 0), MMC_OK);
    EXPECT_EQ(session.flags_, ALLOC_SESSION_AFFINITY | ALLOC_FLAGS_GVA_MALLOC_MASK);
    EXPECT_TRUE(session.preferredRank_.empty());
    constexpr size_t LEGACY_KEY_INDEX = 1;
    AllocOptions legacy;
    ASSERT_EQ(client.PrepareAllocOpt(TEST_SIZE, options, flags, legacy, LEGACY_KEY_INDEX), MMC_OK);
    EXPECT_EQ(legacy.flags_, ALLOC_FORCE_BY_RANK | ALLOC_FLAGS_GVA_MALLOC_MASK);
    EXPECT_EQ(legacy.preferredRank_, (std::vector<uint32_t>{static_cast<uint32_t>(FORCED_RANK)}));
}

TEST(ClientBatchGet, CopyFailureOnlyUpdatesSubmittedKeyIndices)
{
    MmcClientDefault client("batch_get_test");
    std::promise<int32_t> copy;
    copy.set_value(MMC_ERROR);
    std::vector<std::tuple<uint32_t, uint32_t, std::future<int32_t>>> futures;
    std::vector<int> results{MMC_OK, MMC_OK, MMC_OK};
    const std::vector<size_t> ndsIndices{1};
    futures.emplace_back(0, results.size() - 1, copy.get_future());

    client.WaitFeatures(futures, results, ndsIndices);

    EXPECT_EQ(results, (std::vector<int>{MMC_ERROR, MMC_OK, MMC_ERROR}));
}
