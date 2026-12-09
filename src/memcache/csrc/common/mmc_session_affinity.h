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

#ifndef MMC_SESSION_AFFINITY_H
#define MMC_SESSION_AFFINITY_H

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace ock {
namespace mmc {

inline constexpr std::size_t INVALID_BACKEND_INDEX = std::numeric_limits<std::size_t>::max();

enum class AffinityStatus {
    Ok,
    EmptySession,
    SessionTooLong,
    EmptyBackend,
    BackendTooLong,
    EmptyNodes,
    ResourceExhausted = 7 // Preserve the existing diagnostic status code.
};

struct NodeScore {
    std::string backendId;
    std::uint64_t score = 0;
    std::size_t backendIndex = 0;
};

struct AffinityRequest {
    std::string sessionId;
    // Caller guarantees unique backend IDs; Meta obtains them from its node map.
    std::vector<std::string> backendIds;
};

struct AffinityError {
    AffinityStatus status = AffinityStatus::Ok;
    std::size_t nodeCount = 0;
    std::size_t backendIndex = INVALID_BACKEND_INDEX;
    std::size_t sessionLength = 0;
    std::size_t backendLength = 0;
};

class AffinityLogger {
public:
    virtual ~AffinityLogger() = default;
    virtual void LogError(const AffinityError &result) noexcept = 0;
};

AffinityStatus BuildAffinityOrder(const AffinityRequest &request, std::vector<NodeScore> &order,
                                  AffinityLogger &logger);

} // namespace mmc
} // namespace ock

#endif
