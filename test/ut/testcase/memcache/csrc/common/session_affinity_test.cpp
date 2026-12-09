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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "mmc_session_affinity.h"

using namespace ock::mmc;

namespace {
constexpr size_t SESSION_LIMIT = 128;
constexpr size_t BACKEND_LIMIT = 1024;
constexpr size_t VECTOR_COUNT = 64;

class AffinityTestLogger : public AffinityLogger {
public:
    void LogError(const AffinityError &result) noexcept override
    {
        lastError = result;
        ++count;
    }
    AffinityError lastError;
    size_t count{0};
};

std::vector<std::string> BackendNames(const std::vector<NodeScore> &order)
{
    std::vector<std::string> names;
    for (const auto &node : order) {
        names.push_back(node.backendId);
    }
    return names;
}
} // namespace

TEST(SessionAffinityHash, ScoresMatchIndependentXxh3Reference)
{
    // Golden values generated independently with the distribution's libxxhash 0.8.1 XXH3_64bits.
    // XXH3 output is stable since v0.8.0; vary message lengths across the short-input branches.
    const std::array<uint64_t, VECTOR_COUNT> expected{
        0xC414B9777853E731ULL, 0xEA28AE21C01037C8ULL, 0xA2658717C2681214ULL, 0xF61350D48E618574ULL,
        0xD876F87034805259ULL, 0xBD4F74042D5BE287ULL, 0x590464F6ECDA96A2ULL, 0x69A95689CBEE391CULL,
        0xAD96BC35AD26F9E6ULL, 0x7EEB2D88225E0D22ULL, 0xF9A5EA4AEF5F2233ULL, 0x5486B2C38D61198CULL,
        0xD5D04D7F80CE1A88ULL, 0x25D30FAE7F2DB0E2ULL, 0xB54EAD7A493A9A7EULL, 0x2691C2B78C1EC0C2ULL,
        0x6712C2A71F09DB0DULL, 0xB66FBDB9D2412EAEULL, 0x3FDF80464E55EE44ULL, 0xA9CAF3F2AFB944D1ULL,
        0xDDBCCAD45B3D4A74ULL, 0xADC0E19D0B110DBAULL, 0xD56809EC7F50F9E9ULL, 0x37AE70A9B9115AFAULL,
        0x772ED3A31111DE54ULL, 0xB1A45204A34B438AULL, 0x2DF99ABF2C56474BULL, 0x1347DA21421141CEULL,
        0x881A8235852C0606ULL, 0xFBBB96BF5C96CA54ULL, 0xE3FAE99F9854A9D7ULL, 0xAC59108F64CB3783ULL,
        0x2C273DA8FC0C5F1BULL, 0x793A7346C6E26B83ULL, 0x41426D807178BB78ULL, 0xFD39DDF6EB65794FULL,
        0xD26328FBB32D7C06ULL, 0xBBFD588E74414A14ULL, 0x5E6D4E7783854627ULL, 0xBB83C99AA3EDF216ULL,
        0x70E30BB065A14FD0ULL, 0x064810F83CBAAC0EULL, 0x790F61256FB5220AULL, 0x172C987C3B6E38FEULL,
        0x27F19A5DE816A51EULL, 0x5A8E31A58F3BBA54ULL, 0x8A65EA4AA3E1B145ULL, 0x92092CC5434A825FULL,
        0xF6FC4843D3EC80B9ULL, 0x9A6EA98D4A9A5B0FULL, 0x07476ADA7118EFCBULL, 0x410F91CE718A06D7ULL,
        0x9097D841F8FF8DBAULL, 0xC8619BBA47AB0219ULL, 0x97DF622F8F2A2E4CULL, 0x78446D8CA75D05A7ULL,
        0x2D83CB096AA86E73ULL, 0x8496D6C0074D42E3ULL, 0x262F05FDEB845F32ULL, 0x4D0420F301A59059ULL,
        0x2EA2C08BFF16B1ADULL, 0x68003D730F7254B4ULL, 0x5343C6174F5E686DULL, 0xE29860DB457FE365ULL,
    };
    AffinityRequest request{"", {"node"}};
    AffinityTestLogger logger;
    for (size_t index = 0; index < expected.size(); ++index) {
        request.sessionId.push_back(static_cast<char>(index + 1U));
        std::vector<NodeScore> order;
        ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
        ASSERT_EQ(order.size(), 1U);
        EXPECT_EQ(order.front().score, expected[index]) << "vector index=" << index;
    }
    EXPECT_EQ(logger.count, 0U);
}

TEST(SessionAffinityHash, NodeOrderIsIndependentOfDiscoveryOrder)
{
    AffinityRequest request{"session-42", {"backend-a", "backend-b", "backend-c"}};
    AffinityTestLogger logger;
    std::vector<NodeScore> order;
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    const std::vector<std::string> expected{"backend-a", "backend-b", "backend-c"};
    EXPECT_EQ(BackendNames(order), expected);
    const auto originalOrder = order;
    std::reverse(request.backendIds.begin(), request.backendIds.end());
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    EXPECT_EQ(BackendNames(order), expected);
    for (size_t index = 0; index < order.size(); ++index) {
        EXPECT_EQ(order[index].score, originalOrder[index].score);
        ASSERT_LT(order[index].backendIndex, request.backendIds.size());
        EXPECT_EQ(request.backendIds[order[index].backendIndex], order[index].backendId);
    }
}

TEST(SessionAffinityHash, RemovingNodePreservesSurvivingRelativeOrder)
{
    AffinityRequest request{"session-42", {"backend-a", "backend-b", "backend-c"}};
    AffinityTestLogger logger;
    std::vector<NodeScore> order;
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    request.backendIds.erase(request.backendIds.begin() + 1);
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    EXPECT_EQ(BackendNames(order), (std::vector<std::string>{"backend-a", "backend-c"}));
}

TEST(SessionAffinityHash, MaximumLengthsAndEmbeddedNullAreHashedWithoutTruncation)
{
    AffinityRequest request{std::string(SESSION_LIMIT, 's'), {std::string(BACKEND_LIMIT, 'b')}};
    AffinityTestLogger logger;
    std::vector<NodeScore> order;
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    EXPECT_EQ(order.front().score, 0x4F32C6EDF49D3F79ULL);
    constexpr size_t EMBEDDED_NULL_LENGTH = 3;
    request.sessionId = std::string("a\0b", EMBEDDED_NULL_LENGTH);
    request.backendIds = {"node"};
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    EXPECT_EQ(order.front().score, 0x3CE2F4FAD10D520FULL);
    request.sessionId = "a";
    ASSERT_EQ(BuildAffinityOrder(request, order, logger), AffinityStatus::Ok);
    EXPECT_EQ(order.front().score, 0x7B88DED985EC5A0FULL);
}

TEST(SessionAffinityHash, InvalidInputsPreserveOutput)
{
    const std::vector<std::pair<AffinityRequest, AffinityStatus>> cases{
        {{"", {"node"}}, AffinityStatus::EmptySession},
        {{std::string(SESSION_LIMIT + 1U, 's'), {"node"}}, AffinityStatus::SessionTooLong},
        {{"s", {}}, AffinityStatus::EmptyNodes},
        {{"s", {""}}, AffinityStatus::EmptyBackend},
        {{"s", {std::string(BACKEND_LIMIT + 1U, 'b')}}, AffinityStatus::BackendTooLong},
    };
    AffinityTestLogger logger;
    for (const auto &testCase : cases) {
        std::vector<NodeScore> order{{"unchanged", 0, 0}};
        EXPECT_EQ(BuildAffinityOrder(testCase.first, order, logger), testCase.second);
        EXPECT_EQ(BackendNames(order), (std::vector<std::string>{"unchanged"}));
        EXPECT_EQ(logger.lastError.status, testCase.second);
    }
    EXPECT_EQ(logger.count, cases.size());
}
