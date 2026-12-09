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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "mmc_client_default.h"
#include "mmcache_store.h"
#include "smem_bm_def.h"

using namespace ock::mmc;

TEST(SessionConfigValidation, SingleWriteRejectsTooLongOrMismatchedIdsBeforeClientInitialization)
{
    MmcacheStore store;
    char buffer = 0;
    ReplicateConfig config;
    config.sessionIds = {std::string(MAX_SESSION_ID_BYTES + 1U, 's')};
    EXPECT_EQ(store.PutFrom("key", &buffer, sizeof(buffer), SMEMB_COPY_H2G, config), MMC_ERROR);
    config.sessionIds = {"session-a", "session-b"};
    EXPECT_EQ(store.PutFrom("key", &buffer, sizeof(buffer), SMEMB_COPY_H2G, config), MMC_ERROR);
}

TEST(SessionConfigValidation, SessionCanUseExistingReplicateConfigWithPreferredRanks)
{
    MmcacheStore store;
    char buffer = 0;
    ReplicateConfig config;
    config.sessionIds = {"session-a"};
    config.preferredLocalServiceIDs = {0};
    EXPECT_EQ(store.PutFrom("key", &buffer, sizeof(buffer), SMEMB_COPY_H2G, config), MMC_CLIENT_NOT_INIT);
}

TEST(SessionConfigValidation, BatchMallocRejectsMismatchedOrTooLongSessions)
{
    MmcacheStore store;
    constexpr size_t KEY_COUNT = 2;
    constexpr size_t BLOB_BYTES = 4096;
    const std::vector<std::string> keys{"key-a", "key-b"};
    const std::vector<size_t> sizes(KEY_COUNT, BLOB_BYTES);
    const std::vector<uintptr_t> failed(KEY_COUNT, 0);
    ReplicateConfig config;
    config.sessionIds = {"session-a"};
    EXPECT_EQ(store.BatchMalloc(keys, sizes, MEDIA_DRAM, 0, config), failed);
    config.sessionIds = {"", std::string(MAX_SESSION_ID_BYTES + 1U, 's')};
    EXPECT_EQ(store.BatchMalloc(keys, sizes, MEDIA_DRAM, 0, config), failed);
}
