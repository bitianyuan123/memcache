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

#include <gtest/gtest.h>

#include "mmc_msg_client_meta.h"
#include "mmc_client_default.h"

using namespace ock::mmc;

namespace {
constexpr uint64_t TEST_BLOB_SIZE = 4096;
constexpr uint32_t TEST_RANK = 7;
constexpr uint64_t TEST_OPERATE_ID = 123;
constexpr uint64_t TEST_LEASE_TTL = 5000;
constexpr size_t TEST_NODE_RANK_COUNT = 1;

AllocOptions MakeSessionAllocOption(const std::string &sessionId)
{
    AllocOptions option{TEST_BLOB_SIZE, 1, MEDIA_DRAM, {}, ALLOC_RANDOM | ALLOC_FLAGS_GVA_MALLOC_MASK};
    if (!sessionId.empty()) {
        option.flags_ = ALLOC_SESSION_AFFINITY | ALLOC_FLAGS_GVA_MALLOC_MASK;
        option.sessionId_ = sessionId;
    }
    return option;
}
} // namespace

TEST(SessionAllocationProto, MixedBatchRoundTripPreservesEmptyAndBinarySessionIds)
{
    constexpr size_t NULL_SESSION_SIZE = 3;
    const std::vector<std::string> sessions{"session-a", "", std::string("a\0b", NULL_SESSION_SIZE),
                                            std::string(MAX_SESSION_ID_BYTES, 's')};
    BatchAllocRequest request;
    request.rankId_ = TEST_RANK;
    request.operateId_ = TEST_OPERATE_ID;
    request.leaseTtlMs_ = TEST_LEASE_TTL;
    for (const auto &sessionId : sessions) {
        request.keys_.push_back("key-" + std::to_string(request.keys_.size()));
        request.options_.push_back(MakeSessionAllocOption(sessionId));
        request.options_.back().sessionNodeEnds_ = {TEST_NODE_RANK_COUNT};
        request.options_.back().sessionNodeProbe_ = true;
    }
    NetMsgPacker packer;
    ASSERT_EQ(request.Serialize(packer), MMC_OK);
    NetMsgUnpacker unpacker(packer.String());
    BatchAllocRequest decoded;
    ASSERT_EQ(decoded.Deserialize(unpacker), MMC_OK);
    EXPECT_EQ(decoded.msgId, ML_BATCH_ALLOC_REQ);
    EXPECT_EQ(decoded.keys_, request.keys_);
    EXPECT_EQ(decoded.rankId_, request.rankId_);
    EXPECT_EQ(decoded.operateId_, request.operateId_);
    EXPECT_EQ(decoded.leaseTtlMs_, request.leaseTtlMs_);
    ASSERT_EQ(decoded.options_.size(), sessions.size());
    for (size_t index = 0; index < sessions.size(); ++index) {
        EXPECT_EQ(decoded.options_[index].sessionId_, sessions[index]);
        EXPECT_EQ(decoded.options_[index].flags_, request.options_[index].flags_);
        EXPECT_TRUE(decoded.options_[index].sessionNodeEnds_.empty());
        EXPECT_FALSE(decoded.options_[index].sessionNodeProbe_);
    }
}

TEST(SessionAllocationProto, NonSessionOptionOmitsSessionPayload)
{
    AllocOptions option{TEST_BLOB_SIZE, 1, MEDIA_DRAM, {TEST_RANK}, ALLOC_RANDOM};
    NetMsgPacker actual;
    ASSERT_EQ(option.Serialize(actual), MMC_OK);
    NetMsgPacker withoutSession;
    withoutSession.Serialize(option.blobSize_);
    withoutSession.Serialize(option.numBlobs_);
    withoutSession.Serialize(option.mediaType_);
    withoutSession.Serialize(option.preferredRank_);
    withoutSession.Serialize(option.flags_);
    EXPECT_EQ(actual.String(), withoutSession.String());
    NetMsgUnpacker unpacker(withoutSession.String());
    AllocOptions decoded;
    decoded.sessionId_ = "old-session";
    ASSERT_EQ(decoded.Deserialize(unpacker), MMC_OK);
    EXPECT_TRUE(decoded.sessionId_.empty());
}

TEST(SessionAllocationProto, SingleAllocationRoundTripPreservesSessionAndOperation)
{
    AllocRequest request{"key", MakeSessionAllocOption("session"), TEST_OPERATE_ID, TEST_RANK};
    NetMsgPacker packer;
    ASSERT_EQ(request.Serialize(packer), MMC_OK);
    NetMsgUnpacker unpacker(packer.String());
    AllocRequest decoded;
    ASSERT_EQ(decoded.Deserialize(unpacker), MMC_OK);
    EXPECT_EQ(decoded.msgId, ML_ALLOC_REQ);
    EXPECT_EQ(decoded.options_.sessionId_, "session");
    EXPECT_EQ(decoded.operateId_, TEST_OPERATE_ID);
    EXPECT_EQ(decoded.rankId_, TEST_RANK);
}

TEST(SessionAllocationProto, RejectsInvalidOrTruncatedSessionExtension)
{
    for (const auto &sessionId : {std::string{}, std::string(MAX_SESSION_ID_BYTES + 1U, 's')}) {
        auto option = MakeSessionAllocOption(sessionId);
        option.flags_ = ALLOC_SESSION_AFFINITY;
        NetMsgPacker packer;
        ASSERT_EQ(option.Serialize(packer), MMC_OK);
        NetMsgUnpacker unpacker(packer.String());
        AllocOptions decoded;
        EXPECT_EQ(decoded.Deserialize(unpacker), MMC_INVALID_PARAM);
    }
    NetMsgPacker packer;
    ASSERT_EQ(MakeSessionAllocOption("session").Serialize(packer), MMC_OK);
    auto truncated = packer.String();
    truncated.pop_back();
    NetMsgUnpacker unpacker(truncated);
    AllocOptions decoded;
    EXPECT_NE(decoded.Deserialize(unpacker), MMC_OK);
}
