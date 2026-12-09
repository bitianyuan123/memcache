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
#include <cstddef>
#include <cstdint>
#include <new>
#include <string>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include "mmc_define.h"
#include "mmc_session_affinity.h"

namespace ock {
namespace mmc {
namespace {

constexpr std::size_t MAX_SESSION_BYTES = 128;
constexpr std::size_t MAX_BACKEND_BYTES = 1024;
constexpr char SESSION_SEPARATOR = ':';

AffinityStatus ValidateIdentity(const AffinityRequest &request)
{
    if (UNLIKELY(request.sessionId.empty())) {
        return AffinityStatus::EmptySession;
    }
    if (UNLIKELY(request.sessionId.size() > MAX_SESSION_BYTES)) {
        return AffinityStatus::SessionTooLong;
    }
    return AffinityStatus::Ok;
}

AffinityStatus ValidateBackend(const std::string &backendId)
{
    if (UNLIKELY(backendId.empty())) {
        return AffinityStatus::EmptyBackend;
    }
    if (UNLIKELY(backendId.size() > MAX_BACKEND_BYTES)) {
        return AffinityStatus::BackendTooLong;
    }
    return AffinityStatus::Ok;
}

AffinityStatus ValidateRequest(const AffinityRequest &request)
{
    if (UNLIKELY(request.backendIds.empty())) {
        return AffinityStatus::EmptyNodes;
    }
    return ValidateIdentity(request);
}

std::string EncodeSession(const AffinityRequest &request)
{
    // Hash input: decimal Session byte length + ':' + Session ID + backend ID.
    std::string buffer = std::to_string(request.sessionId.size());
    buffer.reserve(buffer.size() + sizeof(SESSION_SEPARATOR) + request.sessionId.size() + MAX_BACKEND_BYTES);
    buffer.push_back(SESSION_SEPARATOR);
    buffer.append(request.sessionId);
    return buffer;
}

bool ByteLess(char left, char right)
{
    return static_cast<unsigned char>(left) < static_cast<unsigned char>(right);
}

// 按得分降序，相同得分按 backendId 字节序升序排列
bool NodeScoreHigher(const NodeScore &left, const NodeScore &right)
{
    if (left.score != right.score) {
        return left.score > right.score;
    }
    return std::lexicographical_compare(left.backendId.begin(), left.backendId.end(), right.backendId.begin(),
                                        right.backendId.end(), ByteLess);
}

AffinityStatus FillScores(const AffinityRequest &request, std::vector<NodeScore> &scores, AffinityError &result)
{
    scores.reserve(request.backendIds.size());
    auto buffer = EncodeSession(request);
    const std::size_t prefixSize = buffer.size();
    for (std::size_t index = 0; index < request.backendIds.size(); ++index) {
        const std::string &backendId = request.backendIds[index];
        const auto status = ValidateBackend(backendId);
        if (UNLIKELY(status != AffinityStatus::Ok)) {
            result.backendIndex = index;
            result.backendLength = backendId.size();
            return status;
        }
        buffer.resize(prefixSize);
        buffer.append(backendId);
        const auto score = static_cast<std::uint64_t>(XXH3_64bits(buffer.data(), buffer.size()));
        scores.push_back(NodeScore{backendId, score, index});
    }
    return AffinityStatus::Ok;
}

AffinityStatus BuildOrderImpl(const AffinityRequest &request, std::vector<NodeScore> &order, AffinityError &result)
{
    auto status = ValidateRequest(request);
    if (UNLIKELY(status != AffinityStatus::Ok)) {
        return status;
    }
    std::vector<NodeScore> scores;
    status = FillScores(request, scores, result);
    if (UNLIKELY(status != AffinityStatus::Ok)) {
        return status;
    }
    std::sort(scores.begin(), scores.end(), NodeScoreHigher);
    order.swap(scores);
    return AffinityStatus::Ok;
}

AffinityStatus BuildOrder(const AffinityRequest &request, std::vector<NodeScore> &order, AffinityError &result)
{
    try {
        return BuildOrderImpl(request, order, result);
    } catch (const std::bad_alloc &) {
        return AffinityStatus::ResourceExhausted;
    }
}

} // namespace

AffinityStatus BuildAffinityOrder(const AffinityRequest &request, std::vector<NodeScore> &order, AffinityLogger &logger)
{
    AffinityError result;
    result.nodeCount = request.backendIds.size();
    result.sessionLength = request.sessionId.size();
    result.status = BuildOrder(request, order, result);
    if (UNLIKELY(result.status != AffinityStatus::Ok)) {
        logger.LogError(result);
    }
    return result.status;
}

} // namespace mmc
} // namespace ock
