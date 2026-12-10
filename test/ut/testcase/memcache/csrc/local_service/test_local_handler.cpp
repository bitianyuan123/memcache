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

#include <dlfcn.h>
#include <iostream>
#include <memory>
#include "mmc_meta_manager.h"
#include "mmc_bm_proxy.h"
#include "mmc_local_service_default.h"
#include "mmc_ref.h"
#include "gtest/gtest.h"

namespace {
using MockGetLastCreate2OptionFn = const smem_bm_create_option_t *(*)();
using MockResetLastCreate2OptionFn = void (*)();

void *GetMockSmemLibHandle()
{
    const char *libDir = std::getenv("MEMFABRIC_HYBRID_EXTEND_LIB_PATH");
    if (libDir == nullptr || libDir[0] == '\0') {
        return nullptr;
    }
    std::string libPath = libDir;
    if (libPath.back() != '/') {
        libPath.push_back('/');
    }
    libPath.append("libmf_smem.so");

    dlerror();
    void *handle = dlopen(libPath.c_str(), RTLD_LAZY | RTLD_NOLOAD);
    if (handle == nullptr) {
        handle = dlopen(libPath.c_str(), RTLD_LAZY);
    }
    return handle;
}

const smem_bm_create_option_t *MockSmemBmGetLastCreate2Option()
{
    void *handle = GetMockSmemLibHandle();
    if (handle == nullptr) {
        return nullptr;
    }
    auto fn = reinterpret_cast<MockGetLastCreate2OptionFn>(dlsym(handle, "MockSmemBmGetLastCreate2Option"));
    return fn != nullptr ? fn() : nullptr;
}

void MockSmemBmResetLastCreate2Option()
{
    void *handle = GetMockSmemLibHandle();
    if (handle == nullptr) {
        return;
    }
    auto fn = reinterpret_cast<MockResetLastCreate2OptionFn>(dlsym(handle, "MockSmemBmResetLastCreate2Option"));
    if (fn != nullptr) {
        fn();
    }
}
} // namespace

using namespace testing;
using namespace std;
using namespace ock::mmc;

class TestLocalHandler : public testing::Test {
public:
    TestLocalHandler();

    void SetUp() override;

    void TearDown() override;

protected:
};
TestLocalHandler::TestLocalHandler() {}

void TestLocalHandler::SetUp()
{
    cout << "this is Meta Manger TEST_F setup:" << std::endl;
}

void TestLocalHandler::TearDown()
{
    cout << "this is Meta Manager TEST_F teardown" << std::endl;
}

TEST_F(TestLocalHandler, Init)
{
    MmcLocation loc{0, MEDIA_DRAM};
    MmcLocalMemlInitInfo locInfo{100, 1000};

    uint64_t defaultTtl = 2000;
    MmcRef<MmcMetaManager> metaMng = MmcMakeRef<MmcMetaManager>(defaultTtl, 70U, 60U);
    metaMng->Start();
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobMap;
    metaMng->Mount(loc, locInfo, blobMap);
    ASSERT_TRUE(metaMng != nullptr);
    metaMng->Stop();
}

TEST_F(TestLocalHandler, BatchStorageStatWithoutStorageReturnsPerKeyErrors)
{
    MmcLocalServiceDefault localService("batch_storage_stat_disabled");
    const std::vector<std::string> keys = {"stat_disabled_first", "stat_disabled_second"};
    std::vector<Result> results;
    std::vector<StorageObjectInfo> infos;

    Result ret = localService.BatchStorageStat(keys, results, infos);

    EXPECT_EQ(ret, MMC_SSD_NOT_AVAILABLE);
    ASSERT_EQ(results.size(), keys.size());
    ASSERT_EQ(infos.size(), keys.size());
    for (size_t index = 0; index < keys.size(); ++index) {
        EXPECT_EQ(results[index], MMC_SSD_NOT_AVAILABLE);
        EXPECT_EQ(infos[index].size, 0U);
        EXPECT_TRUE(infos[index].sessionId.empty());
    }
}

TEST_F(TestLocalHandler, Alloc)
{
    MmcLocation loc{0, MEDIA_DRAM};
    MmcLocalMemlInitInfo locInfo{0, 1000000};

    uint64_t defaultTtl = 2000;
    MmcRef<MmcMetaManager> metaMng = MmcMakeRef<MmcMetaManager>(defaultTtl, 70U, 60U);
    metaMng->Start();
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobMap;
    metaMng->Mount(loc, locInfo, blobMap);

    AllocOptions allocReq{SIZE_32K, 1, MEDIA_DRAM, {0}, 0}; // blobSize, numBlobs, mediaType, preferredRank, flags
    MmcMemMetaDesc objMeta;
    Result ret = metaMng->Alloc("test_string", allocReq, 1, 0, objMeta);
    ASSERT_TRUE(ret == MMC_OK);
    ASSERT_TRUE(objMeta.NumBlobs() == 1);
    ASSERT_TRUE(objMeta.Size() == SIZE_32K);

    metaMng->UpdateState("test_string", loc, MMC_WRITE_OK, 1);

    ret = metaMng->Remove("test_string");
    ASSERT_TRUE(ret == MMC_OK);
    metaMng->Stop();
}

class TestMmcBmProxy : public testing::Test {
protected:
    void SetUp() override
    {
        proxy = MmcMakeRef<MmcBmProxy>("test_proxy");

        initConfig = {.deviceId = 0,
                      .worldSize = 4,
                      .ipPort = "127.0.0.1:5000",
                      .hcomUrl = "tcp://127.0.0.1:5001",
                      .logLevel = INFO_LEVEL,
                      .logFunc = nullptr,
                      .flags = 0,
                      .hcomTlsConfig = {},
                      .storeTlsConfig = {}};

        createConfig = {.id = 12345,
                        .memberSize = 4,
                        .dataOpType = "device_sdma",
                        .localDRAMSize = 0,
                        .localMaxDRAMSize = 0,
                        .localHBMSize = 1024 * 1024 * 2,
                        .localMaxHBMSize = 0,
                        .flags = 0};

        oneDimBuffer = {.addr = 0x1000, .type = 0, .offset = 0, .len = 1024};
    }

    Result InitBmWithConfig()
    {
        return proxy->InitBm(initConfig, createConfig);
    }

    MmcRef<MmcBmProxy> proxy;
    mmc_bm_init_config_t initConfig;
    mmc_bm_create_config_t createConfig;
    mmc_buffer oneDimBuffer;
};

TEST_F(TestMmcBmProxy, InitBm_Success)
{
    Result ret = InitBmWithConfig();
    EXPECT_EQ(ret, MMC_OK);
}

TEST_F(TestMmcBmProxy, InitBm_AlreadyStarted)
{
    InitBmWithConfig();
    Result ret = InitBmWithConfig();
    EXPECT_EQ(ret, MMC_OK);
}

// InitBm_InvalidOpType removed: smem library no longer rejects SMEMB_DATA_OP_BUTT at create time, so InitBm succeeds even for unknown types.

// 56-bit GVA 始终启用，不再依赖容量阈值判断。
TEST_F(TestMmcBmProxy, InitBm_AlwaysEnable56BitsGva)
{
    MockSmemBmResetLastCreate2Option();
    // 验证初始化传给 SMEM 的 56-bit GVA 开关始终为 true
    Result ret = InitBmWithConfig();
    EXPECT_EQ(ret, MMC_OK);

    const smem_bm_create_option_t *captured = MockSmemBmGetLastCreate2Option();
    ASSERT_NE(captured, nullptr);
    EXPECT_TRUE(captured->enable56BitsGva);
}

TEST_F(TestMmcBmProxy, InitBm_PassesInProcessDeploymentMode)
{
    MockSmemBmResetLastCreate2Option();
    Result ret = InitBmWithConfig();
    EXPECT_EQ(ret, MMC_OK);

    const smem_bm_create_option_t *captured = MockSmemBmGetLastCreate2Option();
    ASSERT_NE(captured, nullptr);
    EXPECT_EQ(captured->deploymentMode, SMEM_BM_DEPLOYMENT_MODE_IN_PROCESS);
}

TEST_F(TestMmcBmProxy, InitBm_PassesStandaloneDeploymentMode)
{
    MockSmemBmResetLastCreate2Option();
    createConfig.deploymentMode = "standalone";
    Result ret = InitBmWithConfig();
    EXPECT_EQ(ret, MMC_OK);

    const smem_bm_create_option_t *captured = MockSmemBmGetLastCreate2Option();
    ASSERT_NE(captured, nullptr);
    EXPECT_EQ(captured->deploymentMode, SMEM_BM_DEPLOYMENT_MODE_STANDALONE);
}

TEST_F(TestMmcBmProxy, DestroyBm_Success)
{
    InitBmWithConfig();
    proxy->DestroyBm();
    EXPECT_EQ(proxy->GetGva(MEDIA_HBM), 0UL);
}

TEST_F(TestMmcBmProxy, DestroyBm_NotStarted)
{
    proxy->DestroyBm();
    EXPECT_EQ(proxy->GetGva(MEDIA_HBM), 0UL);
}

TEST_F(TestMmcBmProxy, Put_OneDimSuccess)
{
    InitBmWithConfig();
    Result ret = proxy->Put(&oneDimBuffer, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_OK);
}

TEST_F(TestMmcBmProxy, Put_OneDimSizeExceed)
{
    InitBmWithConfig();
    oneDimBuffer.len = 2048;
    Result ret = proxy->Put(&oneDimBuffer, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_ERROR);
}

TEST_F(TestMmcBmProxy, Put_NullBuffer)
{
    InitBmWithConfig();
    Result ret = proxy->Put(nullptr, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_ERROR);
}

TEST_F(TestMmcBmProxy, Get_OneDimSuccess)
{
    InitBmWithConfig();
    Result ret = proxy->Get(&oneDimBuffer, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_OK);
}

TEST_F(TestMmcBmProxy, Get_OneDimSizeMismatch)
{
    InitBmWithConfig();
    oneDimBuffer.len = 2048;
    Result ret = proxy->Get(&oneDimBuffer, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_ERROR);
}

TEST_F(TestMmcBmProxy, Get_NullBuffer)
{
    InitBmWithConfig();
    Result ret = proxy->Get(nullptr, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_ERROR);
}

TEST_F(TestMmcBmProxy, Get_NotInitialized)
{
    Result ret = proxy->Get(&oneDimBuffer, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_ERROR);
}

TEST_F(TestMmcBmProxy, Put_NotInitialized)
{
    Result ret = proxy->Put(&oneDimBuffer, 0x2000, 1024);
    EXPECT_EQ(ret, MMC_ERROR);
}

TEST(MmcBmProxyFactory, GetInstance)
{
    auto proxy1 = MmcBmProxyFactory::GetInstance("proxy1");
    auto proxy2 = MmcBmProxyFactory::GetInstance("proxy2");
    auto proxy1_again = MmcBmProxyFactory::GetInstance("proxy1");

    EXPECT_NE(proxy1.Get(), nullptr);
    EXPECT_NE(proxy2.Get(), nullptr);
    EXPECT_EQ(proxy1.Get(), proxy1_again.Get());
}
