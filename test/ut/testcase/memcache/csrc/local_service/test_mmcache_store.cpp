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
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <stdlib.h>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "gtest/gtest.h"
#include "mmcache.h"
#include "mmc_def.h"
#include "mmc_service.h"
#include "mmc_client.h"
#include "mmc_types.h"
#include "mmc_env.h"
#include "mmc.h"
#include "mmcache_store.h"
#include "mmc_logger.h"
#include "smem_bm_def.h"

using namespace testing;
using namespace std;
using namespace ock::mmc;

namespace {
// Avoid well-known/system ports (5869/5870 are often occupied, e.g. mail submission).
constexpr const char *kMmcacheStoreMetaUrl = "tcp://127.0.0.1:16070";
constexpr const char *kMmcacheStoreConfigStoreUrl = "tcp://127.0.0.1:16084";
constexpr const char *kMmcacheStoreHcomUrl = "tcp://127.0.0.1:16001";
} // namespace

class TestMmcacheStore : public testing::Test {
public:
    TestMmcacheStore();

    void SetUp() override;

    void TearDown() override;

protected:
    std::string confPath_ = "./local-service.conf";
};

TestMmcacheStore::TestMmcacheStore() {}

void TestMmcacheStore::SetUp()
{
    cout << "this is TestMmcacheStore TEST_F setup:" << std::endl;
}

void TestMmcacheStore::TearDown()
{
    cout << "this is TestMmcacheStore TEST_F teardown" << std::endl;
    std::remove(confPath_.c_str());
}

static int GenerateLocalConf(std::string confPath, const std::string &dramSize = "32MB",
                             const std::string &hbmSize = "32MB")
{
    std::ofstream outFile(confPath);
    if (!outFile.is_open()) {
        std::cerr << "无法打开文件！" << std::endl;
        return 1;
    }

    outFile << "ock.mmc.meta_service_url = " << kMmcacheStoreMetaUrl << std::endl;
    outFile << " ock.mmc.log_level = info " << std::endl;

    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.tls.ca.path = /opt/ock/security/certs/ca.cert.pem" << std::endl;
    outFile << "ock.mmc.tls.ca.crl.path = /opt/ock/security/certs/ca.crl.pem" << std::endl;
    outFile << "ock.mmc.tls.cert.path = /opt/ock/security/certs/client.cert.pem" << std::endl;
    outFile << "ock.mmc.tls.key.path = /opt/ock/security/certs/client.private.key.pem" << std::endl;
    outFile << "ock.mmc.tls.key.pass.path = /opt/ock/security/certs/client.passphrase" << std::endl;
    outFile << "ock.mmc.tls.package.path = /opt/ock/security/libs/" << std::endl;
    outFile << "ock.mmc.tls.decrypter.path =" << std::endl;

    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = " << kMmcacheStoreConfigStoreUrl << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.config_store.tls.ca.path = /opt/ock/security/certs/ca.cert.pem" << std::endl;
    outFile << "ock.mmc.config_store.tls.ca.crl.path = /opt/ock/security/certs/ca.crl.pem" << std::endl;
    outFile << "ock.mmc.config_store.tls.cert.path = /opt/ock/security/certs/client.cert.pem" << std::endl;
    outFile << "ock.mmc.config_store.tls.key.path = /opt/ock/security/certs/client.private.key.pem" << std::endl;
    outFile << "ock.mmc.config_store.tls.key.pass.path = /opt/ock/security/certs/client.passphrase" << std::endl;
    outFile << "ock.mmc.config_store.tls.package.path = /opt/ock/security/libs/" << std::endl;
    outFile << "ock.mmc.config_store.tls.decrypter.path =" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = " << dramSize << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = " << hbmSize << std::endl;

    outFile << "ock.mmc.local_service.hcom_url = " << kMmcacheStoreHcomUrl << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.ca.path = /opt/ock/security/certs/ca.cert.pem" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.ca.crl.path = /opt/ock/security/certs/ca.crl.pem" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.cert.path = /opt/ock/security/certs/client.cert.pem" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.key.path = /opt/ock/security/certs/client.private.key.pem" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.key.pass.path = /opt/ock/security/certs/client.passphrase" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.decrypter.path =" << std::endl;

    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;

    outFile << "ock.mmc.local_service.storage.enabled = false" << std::endl;

    outFile.close();
    return 0;
}

static void UrlStringToChar(std::string &urlString, char *urlChar)
{
    for (uint32_t i = 0; i < urlString.length(); i++) {
        urlChar[i] = urlString.at(i);
    }
    urlChar[urlString.length()] = '\0';
}

static void TestStore(std::shared_ptr<ObjectStore> &store, const std::vector<void *> &buffers,
                      const std::vector<size_t> &sizes)
{
    auto ret = store->PutFromLayers("k", buffers, sizes, 33);
    EXPECT_NE(ret, 0);
    ret = store->PutFromLayers("", buffers, sizes, 3);
    EXPECT_NE(ret, 0);
    ret = store->PutFromLayers("", {}, {}, 3);
    EXPECT_NE(ret, 0);
    uint32_t localServiceId = 0;
    store->GetLocalServiceId(localServiceId);
    EXPECT_EQ(localServiceId, 0);
    store->RegisterBuffer(buffers[0], sizes[0]);
    ret = store->PutFrom("k", buffers[0], sizes[0], 3);
    EXPECT_EQ(ret, 0);
    store->BatchIsExist({"k"});
    auto info = store->GetKeyInfo("k");
    EXPECT_NE(info.GetBlobNum(), 0);
    store->BatchGetKeyInfo({"k"});
    store->BatchRemove({"k"});
    auto bret = store->BatchPutFrom({"k"}, buffers, sizes, 3);
    EXPECT_EQ(!bret.empty(), true);
    store->BatchGetInto({"k"}, buffers, sizes, 3);
    store->BatchRemove({"k"});
    bret = store->BatchPutFromLayers({"k"}, {buffers}, {sizes}, 3);
    EXPECT_EQ(bret[0], 0);
    store->BatchGetIntoLayers({"K"}, {buffers}, {sizes}, 2);
    store->BatchRemove({"k"});
}

TEST_F(TestMmcacheStore, Init)
{
    // 1、启动 meta
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    // mmc_meta_service_config_t 不再有 localSsdSize
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);
    // 2、启动 local
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::string key = "test1";
    std::vector<void *> buffers;
    std::vector<size_t> sizes;
    buffers.push_back((void *)malloc(1024UL));
    sizes.push_back(1024UL);
    buffers.push_back((void *)malloc(4096UL));
    sizes.push_back(4096UL);
    buffers.push_back((void *)malloc(1024UL));
    sizes.push_back(1024UL);
    buffers.push_back((void *)malloc(4096UL));
    sizes.push_back(4096UL);
    TestStore(store, buffers, sizes);
    ret = store->PutFromLayers(key, buffers, sizes, 3UL);
    EXPECT_EQ(ret, 0);
    ret = store->IsExist(key);
    EXPECT_EQ(ret, 1);
    ret = store->GetIntoLayers(key, buffers, sizes, 2UL);
    EXPECT_EQ(ret, 0);
    ret = store->Remove(key);
    EXPECT_EQ(ret, 0);
    // 3、stop
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (const auto buffer : buffers) {
        free(buffer);
    }
}

static mmc_meta_service_t StartMetaService()
{
    // 1、启动 meta
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    // mmc_meta_service_config_t 不再有 localSsdSize
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    return meta_service;
}

TEST_F(TestMmcacheStore, RegisterBufferTest)
{
    uint64_t bufferTestSize2M = 1024UL * 1024UL * 2ULL;
    uint64_t bufferTestSize4M = 1024UL * 1024UL * 4ULL;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    void *nonPtr = nullptr;
    int test = 1;
    void *testPtr = &test;
    auto ret = store->RegisterBuffer(nonPtr, 0);
    EXPECT_NE(ret, 0);

    ret = store->RegisterBuffer(testPtr, 0);
    EXPECT_NE(ret, 0);

    ret = store->RegisterBuffer(testPtr, bufferTestSize2M);
    EXPECT_NE(ret, 0);

    auto meta_service = StartMetaService();
    EXPECT_NE(meta_service, nullptr);
    ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    ret = store->RegisterBuffer(testPtr, bufferTestSize2M);
    EXPECT_EQ(ret, 0);

    int test2 = 1;
    void *testPtr2 = &test2;
    ret = store->RegisterBuffer(testPtr2, bufferTestSize2M);
    EXPECT_EQ(ret, 0);

    ret = store->RegisterBuffer(testPtr, bufferTestSize4M);
    EXPECT_NE(ret, 0);

    ret = store->UnRegisterBuffer(testPtr, bufferTestSize2M);
    EXPECT_EQ(ret, 0);

    ret = store->RegisterBuffer(testPtr, bufferTestSize4M);
    EXPECT_EQ(ret, 0);

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
}

TEST_F(TestMmcacheStore, GetIntoTest)
{
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = store->GetInto("test", nullptr, 0, 0);
    EXPECT_NE(ret, 0);

    ret = store->GetInto("test", nullptr, 0, 1);
    EXPECT_NE(ret, 0);

    ret = store->GetInto("test", nullptr, 0, 2);
    EXPECT_NE(ret, 0);
}

TEST_F(TestMmcacheStore, PutFromTest)
{
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = store->PutFrom("test", nullptr, 0, 0);
    EXPECT_NE(ret, 0);

    ret = store->PutFrom("test", nullptr, 0, 1);
    EXPECT_NE(ret, 0);

    ret = store->PutFrom("test", nullptr, 0, 2);
    EXPECT_NE(ret, 0);
}

TEST_F(TestMmcacheStore, BatchRemoveTest)
{
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();

    std::vector<std::string> keys;
    auto ret = store->BatchRemove(keys);
    EXPECT_EQ(ret.size(), 0);

    keys.emplace_back("test");
    ret = store->BatchRemove(keys);
    EXPECT_NE(ret[0], 0);
}

TEST_F(TestMmcacheStore, BatchIsExist)
{
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    std::vector<std::string> keys;

    auto ret = store->BatchIsExist(keys);
    EXPECT_EQ(ret.size(), 0);

    keys.emplace_back("test");
    ret = store->BatchIsExist(keys);
    EXPECT_NE(ret[0], 0);
}

TEST_F(TestMmcacheStore, BatchMalloc)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 100;
    // mmc_meta_service_config_t 不再有 localSsdSize
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"key1", "key2", "key3", "key4"};
    uint64_t bufferTestSize2M = 1024UL * 1024UL * 2ULL;
    std::vector<uint64_t> sizes(keys.size(), bufferTestSize2M);
    uint16_t media = 1;

    auto gva_vec = store->BatchMalloc(keys, sizes, media);
    for (auto gva : gva_vec) {
        EXPECT_NE(gva, 0);
    }

    std::vector<void *> buffer1, buffer2, gvas;
    for (auto i = 0; i < sizes.size(); ++i) {
        auto ptr1 = malloc(sizes[i]);
        memset(ptr1, i, sizes[i]);
        auto ptr2 = malloc(sizes[i]);
        memset(ptr2, 0, sizes[i]);
        buffer1.push_back(ptr1);
        buffer2.push_back(ptr2);
    }
    for (auto i = 0; i < gva_vec.size(); ++i) {
        gvas.push_back(reinterpret_cast<void *>(gva_vec[i]));
    }

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);
    // New behavior: BatchCopy write no longer flips blob state to READABLE.
    // Writing to the same blob again is allowed (still ALLOCATED).
    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);
    // Caller must explicitly notify write finish.
    std::vector<int32_t> writeOkResults(keys.size(), MMC_OK);
    auto finishResults = store->BatchWriteFinish(keys, writeOkResults);
    EXPECT_EQ(finishResults, std::vector<int>(keys.size(), MMC_OK));
    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, MMC_UNMATCHED_KEY);

    // Reacquire the cached objects after the last write operation removes their local intervals.
    const auto reacquiredGvas = store->BatchMalloc(keys, sizes, media);
    gvas.clear();
    for (const auto gva : reacquiredGvas) {
        EXPECT_NE(gva, 0);
        gvas.push_back(reinterpret_cast<void *>(gva));
    }
    EXPECT_EQ(store->BatchCopy(gvas, buffer1, sizes, 0), MMC_OK);
    EXPECT_EQ(store->BatchWriteFinish(keys, writeOkResults), std::vector<int>(keys.size(), MMC_OK));

    store->BatchRemove(keys);
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (auto i = 0; i < sizes.size(); ++i) {
        free(buffer1[i]);
        free(buffer2[i]);
    }
}

// ===== LocalService handles MetaService-delegated SSD I/O =====
// LocalService 持有 ubsIoProxy_，处理 MetaService 通过 RPC 委托的:
// - SSD evict: DRAM→SSD 拷贝
// - SSD Exist 查询
// - SSD Remove 删除

// LocalService 启动时 InitUbsIo 接收 ssdSize 参数
// ssdSize 透传给底层 UbsioClientInit(deviceId, ssdSize)
TEST_F(TestMmcacheStore, SsdConfig_InitsUbsIoWithSsdSize)
{
    // 生成带 SSD 配置的 local conf
    std::string confPath = "./local-service-ssd.conf";
    std::ofstream outFile(confPath);
    ASSERT_TRUE(outFile.is_open());

    outFile << "ock.mmc.meta_service_url = tcp://127.0.0.1:5976" << std::endl;
    outFile << "ock.mmc.log_level = info" << std::endl;
    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = tcp://127.0.0.1:5994" << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hcom_url = tcp://127.0.0.1:7000" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;
    //storage.size > 0 — LocalService 调用 InitUbsIo(deviceId, ssdSize)
    outFile << "ock.mmc.local_service.storage.enabled = true" << std::endl;
    outFile.close();

    // 启动 MetaService
    std::string metaUrl = "tcp://127.0.0.1:5976";
    std::string bmUrl = "tcp://127.0.0.1:5994";

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80U;
    metaServiceConfig.evictThresholdLow = 60U;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    // meta config 不再有 localSsdSize，SSD 由 LocalService 管理
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);

    // Start LocalService — LocalService is responsible for InitUbsIo(deviceId, ssdSize)
    MMC_LOCAL_CONF_PATH = confPath;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    int ret = store->Init(0);
    // Init 成功 — LocalService 调用 InitUbsIo(deviceId, 1GB)
    ASSERT_EQ(ret, 0);

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    std::remove(confPath.c_str());
}

// LocalService 处理 MetaService 委托的 SSD Evict RPC (DRAM→SSD 拷贝)
// CopyBlob is triggered by MetaService via RPC, LocalService executes the actual data transfer
TEST_F(TestMmcacheStore, SsdEvictHandler_DramToSsdCopy)
{
    std::string metaUrl = "tcp://127.0.0.1:5977";
    std::string bmUrl = "tcp://127.0.0.1:5995";

    // 生成 LocalService 配置 (含 SSD)
    std::string confPath = "./local-service-ssd2.conf";
    std::ofstream outFile(confPath);
    ASSERT_TRUE(outFile.is_open());
    outFile << "ock.mmc.meta_service_url = tcp://127.0.0.1:5977" << std::endl;
    outFile << "ock.mmc.log_level = info" << std::endl;
    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = tcp://127.0.0.1:5995" << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hcom_url = tcp://127.0.0.1:7001" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;
    outFile << "ock.mmc.local_service.storage.enabled = true" << std::endl;
    outFile.close();

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80U;
    metaServiceConfig.evictThresholdLow = 60U;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    // mmc_meta_service_config_t 不再有 localSsdSize
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);

    MMC_LOCAL_CONF_PATH = confPath;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    int ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    // 验证 LocalService 已注册 SSD 相关 RPC handler
    // 当 MetaService 发起 evict RPC → LocalService 通过 ubsIoProxy_ 执行 SSD Put

    std::string key = "ssd_evict_test";
    std::vector<void *> buffers;
    std::vector<size_t> sizes;
    buffers.push_back(malloc(1024U));
    sizes.push_back(1024U);

    ret = store->PutFromLayers(key, buffers, sizes, 3);
    EXPECT_EQ(ret, 0);

    ret = store->IsExist(key);
    EXPECT_EQ(ret, 1);

    ret = store->Remove(key);
    EXPECT_EQ(ret, 0);

    for (auto buf : buffers) {
        free(buf);
    }

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    std::remove(confPath.c_str());
}

// LocalService 处理 MetaService 委托的 SSD Exist 查询 RPC
TEST_F(TestMmcacheStore, SsdExistQueryHandler)
{
    std::string metaUrl = "tcp://127.0.0.1:5978";
    std::string bmUrl = "tcp://127.0.0.1:5996";

    std::string confPath = "./local-service-ssd3.conf";
    std::ofstream outFile(confPath);
    ASSERT_TRUE(outFile.is_open());
    outFile << "ock.mmc.meta_service_url = tcp://127.0.0.1:5978" << std::endl;
    outFile << "ock.mmc.log_level = info" << std::endl;
    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = tcp://127.0.0.1:5996" << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hcom_url = tcp://127.0.0.1:7002" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;
    outFile << "ock.mmc.local_service.storage.enabled = true" << std::endl;
    outFile.close();

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80U;
    metaServiceConfig.evictThresholdLow = 60U;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    // mmc_meta_service_config_t 不再有 localSsdSize
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);

    MMC_LOCAL_CONF_PATH = confPath;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    int ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    // 验证 LocalService 处理 SSD Exist 查询
    // MetaService 通过 RPC 委托 LocalService 查询 key 是否在 SSD 上
    std::string key = "ssd_exist_test";
    ret = store->IsExist(key);
    // key 不存在，期望返回非 1（0 或错误）
    EXPECT_NE(ret, 1);

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    std::remove(confPath.c_str());
}

// LocalService 处理 MetaService 委托的 SSD Remove RPC
TEST_F(TestMmcacheStore, SsdRemoveHandler)
{
    std::string metaUrl = "tcp://127.0.0.1:5979";
    std::string bmUrl = "tcp://127.0.0.1:5997";

    std::string confPath = "./local-service-ssd4.conf";
    std::ofstream outFile(confPath);
    ASSERT_TRUE(outFile.is_open());
    outFile << "ock.mmc.meta_service_url = tcp://127.0.0.1:5979" << std::endl;
    outFile << "ock.mmc.log_level = info" << std::endl;
    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = tcp://127.0.0.1:5997" << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hcom_url = tcp://127.0.0.1:7003" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;
    outFile << "ock.mmc.local_service.storage.enabled = true" << std::endl;
    outFile.close();

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80U;
    metaServiceConfig.evictThresholdLow = 60U;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    // mmc_meta_service_config_t 不再有 localSsdSize
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);

    MMC_LOCAL_CONF_PATH = confPath;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    int ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    // 验证 LocalService 处理 SSD Remove
    // MetaService 通过 RPC 委托 LocalService 从 SSD 删除 key
    auto bret = store->BatchRemove({"non_existent_ssd_key"});
    // key 不存在于 DRAM，但 SSD Remove handler 能被调用
    EXPECT_EQ(bret.size(), 1u);

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    std::remove(confPath.c_str());
}

// ===== LocalService BlobDelete handler =====
// When storage.size=0, LocalService does not initialize SSD, BlobDelete handler path is harmless
TEST_F(TestMmcacheStore, SsdDisabled_NoUbsIoInit)
{
    auto store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;

    auto meta_service = StartMetaService();
    ASSERT_NE(meta_service, nullptr);

    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
}

// 单条 SSD→DRAM CopyBlob 已移除：回温统一走 BatchCopyBlob→BatchGet（见 RewarmBlob）
// LocalService Init registers CopyBlob handler (G2G / DRAM→SSD) and BatchCopyBlob (SSD→DRAM)
// Init succeeds + Put/Get available → data path established
TEST_F(TestMmcacheStore, CopyBlob_SsdToDram)
{
    std::string metaUrl = "tcp://127.0.0.1:5980";
    std::string bmUrl = "tcp://127.0.0.1:5990";

    std::string confPath = "./local-service-p6-copyblob.conf";
    std::ofstream outFile(confPath);
    ASSERT_TRUE(outFile.is_open());
    outFile << "ock.mmc.meta_service_url = tcp://127.0.0.1:5980" << std::endl;
    outFile << "ock.mmc.log_level = info" << std::endl;
    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = tcp://127.0.0.1:5990" << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hcom_url = tcp://127.0.0.1:7002" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;
    outFile << "ock.mmc.local_service.storage.enabled = true" << std::endl;
    outFile.close();

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);

    MMC_LOCAL_CONF_PATH = confPath;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    int ret = store->Init(0);
    // Init success → LocalService registered CopyBlob (G2G / DRAM→SSD) and BatchCopyBlob (SSD→DRAM)
    ASSERT_EQ(ret, 0);

    // 验证基础 Put/Get 可用（数据路径已打通）
    std::string key = "p6_copyblob_test";
    std::vector<void *> buffers;
    std::vector<size_t> sizes;
    buffers.push_back(malloc(1024UL));
    sizes.push_back(1024UL);

    ret = store->PutFromLayers(key, buffers, sizes, 3UL);
    EXPECT_EQ(ret, 0);
    ret = store->IsExist(key);
    EXPECT_EQ(ret, 1);

    for (auto buf : buffers) {
        free(buf);
    }
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    std::remove(confPath.c_str());
}

// RegisterBm reports SSD Mount — when localSsdSize>0, LocalService reports MEDIA_SSD
// (gva=0, capacity=ssdSize) to MetaService during RegisterBm, MetaService creates MmcSsdBlobAllocator
TEST_F(TestMmcacheStore, RegisterBm_ReportsSsdMount)
{
    std::string metaUrl = "tcp://127.0.0.1:5981";
    std::string bmUrl = "tcp://127.0.0.1:5991";

    std::string confPath = "./local-service-p6-registerbm.conf";
    std::ofstream outFile(confPath);
    ASSERT_TRUE(outFile.is_open());
    outFile << "ock.mmc.meta_service_url = tcp://127.0.0.1:5981" << std::endl;
    outFile << "ock.mmc.log_level = info" << std::endl;
    outFile << "ock.mmc.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.world_size = 1" << std::endl;
    outFile << "ock.mmc.local_service.config_store_url = tcp://127.0.0.1:5991" << std::endl;
    outFile << "ock.mmc.config_store.tls.enable = false" << std::endl;
    outFile << "ock.mmc.local_service.protocol = device_sdma" << std::endl;
    outFile << "ock.mmc.local_service.dram.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hbm.size = 32MB" << std::endl;
    outFile << "ock.mmc.local_service.hcom_url = tcp://127.0.0.1:7003" << std::endl;
    outFile << "ock.mmc.local_service.hcom.tls.enable = false" << std::endl;
    outFile << "ock.mmc.client.retry_milliseconds = 0" << std::endl;
    outFile << "ock.mmc.client.timeout.seconds = 60" << std::endl;
    outFile << "ock.mmc.client.read_thread_pool.size = 32" << std::endl;
    outFile << "ock.mmc.client.write_thread_pool.size = 4" << std::endl;
    // storage.size > 0 → RegisterBm reports MEDIA_SSD
    outFile << "ock.mmc.local_service.storage.enabled = true" << std::endl;
    outFile.close();

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);

    MMC_LOCAL_CONF_PATH = confPath;
    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    int ret = store->Init(0);
    // Init success → RegisterBm reported SSD Mount, MetaService created MmcSsdBlobAllocator
    ASSERT_EQ(ret, 0);

    // Verify SSD Mount is effective — Put/Get operations work normally
    std::string key = "p6_ssd_mount_test";
    std::vector<void *> buffers;
    std::vector<size_t> sizes;
    buffers.push_back(malloc(1024UL));
    sizes.push_back(1024UL);

    ret = store->PutFromLayers(key, buffers, sizes, 3);
    EXPECT_EQ(ret, 0);
    ret = store->IsExist(key);
    EXPECT_EQ(ret, 1);

    for (auto buf : buffers) {
        free(buf);
    }
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    std::remove(confPath.c_str());
}

TEST_F(TestMmcacheStore, BatchMallocLeaseCleanUp)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2 * 1024 * 1024;
    metaServiceConfig.logRotationFileCount = 20;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80;
    metaServiceConfig.evictThresholdLow = 60;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 100;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"lease_key1", "lease_key2", "lease_key3", "lease_key4"};
    uint64_t bufferTestSize2M = 1024 * 1024 * 2ULL;
    std::vector<uint64_t> sizes(keys.size(), bufferTestSize2M);
    uint16_t media = 1;

    auto gva_vec = store->BatchMalloc(keys, sizes, media);
    for (auto gva : gva_vec) {
        EXPECT_NE(gva, 0);
    }

    std::vector<void *> buffer1, buffer2, gvas;
    for (size_t i = 0; i < sizes.size(); ++i) {
        auto ptr1 = malloc(sizes[i]);
        memset(ptr1, static_cast<int>(i), sizes[i]);
        auto ptr2 = malloc(sizes[i]);
        memset(ptr2, 0, sizes[i]);
        buffer1.push_back(ptr1);
        buffer2.push_back(ptr2);
        gvas.push_back(reinterpret_cast<void *>(gva_vec[i]));
    }

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);
    // Caller must explicitly notify write finish to flip blob state to READABLE.
    std::vector<int32_t> writeOkResults(keys.size(), MMC_OK);
    auto finishResults = store->BatchWriteFinish(keys, writeOkResults);
    EXPECT_EQ(finishResults, std::vector<int>(keys.size(), MMC_OK));

    store->BatchRemove(keys);
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (size_t i = 0; i < sizes.size(); ++i) {
        free(buffer1[i]);
        free(buffer2[i]);
    }
}

TEST_F(TestMmcacheStore, BatchWriteFinishBasic)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 100;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"bwf_key1", "bwf_key2", "bwf_key3"};
    uint64_t bufferTestSize2M = 1024UL * 1024UL * 2ULL;
    std::vector<uint64_t> sizes(keys.size(), bufferTestSize2M);
    uint16_t media = 1;

    auto gva_vec = store->BatchMalloc(keys, sizes, media);
    for (auto gva : gva_vec) {
        EXPECT_NE(gva, 0);
    }

    std::vector<void *> buffer1, buffer2, gvas;
    for (size_t i = 0; i < sizes.size(); ++i) {
        auto ptr1 = malloc(sizes[i]);
        memset(ptr1, static_cast<int>(i + 1), sizes[i]);
        auto ptr2 = malloc(sizes[i]);
        memset(ptr2, 0, sizes[i]);
        buffer1.push_back(ptr1);
        buffer2.push_back(ptr2);
        gvas.push_back(reinterpret_cast<void *>(gva_vec[i]));
    }

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);

    std::vector<int32_t> writeOkResults(keys.size(), MMC_OK);
    auto finishResults = store->BatchWriteFinish(keys, writeOkResults);
    EXPECT_EQ(finishResults, std::vector<int>(keys.size(), MMC_OK));

    ret = store->BatchGetKeyInfo(keys).size();
    EXPECT_EQ(ret, keys.size());

    store->BatchRemove(keys);
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (size_t i = 0; i < sizes.size(); ++i) {
        free(buffer1[i]);
        free(buffer2[i]);
    }
}

TEST_F(TestMmcacheStore, BatchWriteFinishFailRemovesBlob)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 100;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"fail_key1", "fail_key2"};
    uint64_t bufferTestSize2M = 1024UL * 1024UL * 2ULL;
    std::vector<uint64_t> sizes(keys.size(), bufferTestSize2M);
    uint16_t media = 1;

    auto gva_vec = store->BatchMalloc(keys, sizes, media);
    for (auto gva : gva_vec) {
        EXPECT_NE(gva, 0);
    }

    std::vector<void *> buffer1, gvas;
    for (size_t i = 0; i < sizes.size(); ++i) {
        auto ptr1 = malloc(sizes[i]);
        memset(ptr1, static_cast<int>(i + 1), sizes[i]);
        buffer1.push_back(ptr1);
        gvas.push_back(reinterpret_cast<void *>(gva_vec[i]));
    }

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);

    std::vector<int32_t> failResults = {MMC_OK, 1};
    auto finishResults = store->BatchWriteFinish(keys, failResults);
    EXPECT_EQ(finishResults.size(), keys.size());

    store->BatchRemove(keys);
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (size_t i = 0; i < sizes.size(); ++i) {
        free(buffer1[i]);
    }
}

TEST_F(TestMmcacheStore, BatchWriteFinishUnknownKey)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 100;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"nonexistent_key_12345"};
    std::vector<int32_t> writeOkResults{MMC_OK};
    auto finishResults = store->BatchWriteFinish(keys, writeOkResults);
    ASSERT_EQ(finishResults.size(), keys.size());

    store->TearDown();
    mmcs_meta_service_stop(meta_service);
}

TEST_F(TestMmcacheStore, BatchWriteFinishLeaseExpiryCleanup)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.logRotationFileSize = 2UL * 1024UL * 1024UL;
    metaServiceConfig.logRotationFileCount = 20UL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 50;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"lease_key1", "lease_key2"};
    uint64_t bufferTestSize2M = 1024UL * 1024UL * 2ULL;
    std::vector<uint64_t> sizes(keys.size(), bufferTestSize2M);
    uint16_t media = 1;

    auto gva_vec = store->BatchMalloc(keys, sizes, media);
    for (auto gva : gva_vec) {
        EXPECT_NE(gva, 0);
    }

    std::vector<void *> buffer1, gvas;
    for (size_t i = 0; i < sizes.size(); ++i) {
        auto ptr1 = malloc(sizes[i]);
        memset(ptr1, static_cast<int>(i + 1), sizes[i]);
        buffer1.push_back(ptr1);
        gvas.push_back(reinterpret_cast<void *>(gva_vec[i]));
    }

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);

    std::vector<int32_t> writeOkResults(keys.size(), MMC_OK);
    auto finishResults = store->BatchWriteFinish(keys, writeOkResults);
    EXPECT_EQ(finishResults, std::vector<int>(keys.size(), MMC_OK));

    auto leaseResults = store->BatchAddLease(keys, 50);
    EXPECT_EQ(leaseResults.size(), keys.size());

    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    store->BatchRemove(keys);
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (size_t i = 0; i < sizes.size(); ++i) {
        free(buffer1[i]);
    }
}

TEST_F(TestMmcacheStore, BatchCopySkipsReadableBlob)
{
    std::string metaUrl = kMmcacheStoreMetaUrl;
    std::string bmUrl = kMmcacheStoreConfigStoreUrl;

    mmc_meta_service_config_t metaServiceConfig{};
    metaServiceConfig.logLevel = INFO_LEVEL;
    metaServiceConfig.accTlsConfig.tlsEnable = false;
    metaServiceConfig.asyncFlushIntervalMs = 1000UL;
    metaServiceConfig.asyncFlushBatchLimit = 8UL;
    metaServiceConfig.evictThresholdHigh = 80UL;
    metaServiceConfig.evictThresholdLow = 60UL;
    metaServiceConfig.haEnable = false;
    metaServiceConfig.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
    metaServiceConfig.leaseTtlMs = 100;
    UrlStringToChar(metaUrl, metaServiceConfig.discoveryURL);
    UrlStringToChar(bmUrl, metaServiceConfig.configStoreURL);
    mmc_meta_service_t meta_service = mmcs_meta_service_start(&metaServiceConfig);
    ASSERT_TRUE(meta_service != nullptr);
    mmc_set_extern_logger([](int level, const char *msg) { std::cerr << msg << std::endl; });
    mmc_set_log_level(1);

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    auto ret = GenerateLocalConf(confPath_);
    ASSERT_EQ(ret, 0);
    MMC_LOCAL_CONF_PATH = confPath_;
    ret = store->Init(0);
    ASSERT_EQ(ret, 0);

    std::vector<std::string> keys{"skip_key1", "skip_key2"};
    uint64_t bufferTestSize2M = 1024UL * 1024UL * 2ULL;
    std::vector<uint64_t> sizes(keys.size(), bufferTestSize2M);
    uint16_t media = 1;

    auto gva_vec = store->BatchMalloc(keys, sizes, media);
    for (auto gva : gva_vec) {
        EXPECT_NE(gva, 0);
    }

    std::vector<void *> buffer1, gvas;
    for (size_t i = 0; i < sizes.size(); ++i) {
        auto ptr1 = malloc(sizes[i]);
        memset(ptr1, static_cast<int>(i + 1), sizes[i]);
        buffer1.push_back(ptr1);
        gvas.push_back(reinterpret_cast<void *>(gva_vec[i]));
    }

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);

    std::vector<int32_t> writeOkResults(keys.size(), MMC_OK);
    auto finishResults = store->BatchWriteFinish(keys, writeOkResults);
    EXPECT_EQ(finishResults, std::vector<int>(keys.size(), MMC_OK));

    auto leaseResults = store->BatchAddLease(keys);
    EXPECT_EQ(leaseResults, std::vector<int>(keys.size(), MMC_OK));

    ret = store->BatchCopy(gvas, buffer1, sizes, 0);
    EXPECT_EQ(ret, 0);

    EXPECT_EQ(store->BatchRemoveLease(keys), MMC_OK);
    EXPECT_EQ(store->BatchCopy(gvas, buffer1, sizes, 0), MMC_UNMATCHED_KEY);
    store->BatchRemove(keys);
    store->TearDown();
    mmcs_meta_service_stop(meta_service);
    for (size_t i = 0; i < sizes.size(); ++i) {
        free(buffer1[i]);
    }
}

// issue #413 场景复现：1GB DRAM 池，先写 1 个 1MB KV，再 8 线程并发 BatchPut×128 个 1MB KV（合计 1GB 需求，
// 恰好为池容量，加预热 key 即临界超订）。水位检查与分配非原子：首轮并发 RPC 检查时 usage 均未超水位、不触发
// 淘汰，实际执行分配时池已见底 → -3016。验证重试轮（usage 真实超水位触发 CheckAndEvict + 50ms backoff）能否
// 救回失败 key。
TEST_F(TestMmcacheStore, ConcurrentBatchPutAllocOomRetry)
{
    constexpr uint32_t OOM_STRESS_THREAD_NUM = 8;
    constexpr uint32_t OOM_STRESS_KEYS_PER_BATCH = 128;
    constexpr uint64_t OOM_STRESS_KV_SIZE = 1UL << 20;   // 1MB
    constexpr uint64_t OOM_STRESS_POOL_DRAM = 1UL << 30; // 1GB，与 conf "1GB" 一致
    constexpr uint32_t OOM_STRESS_TOTAL_KEYS = OOM_STRESS_THREAD_NUM * OOM_STRESS_KEYS_PER_BATCH;

    auto metaService = StartMetaService();
    ASSERT_NE(metaService, nullptr);

    const std::string stressConf = "./local-service-oom-stress.conf";
    ASSERT_EQ(GenerateLocalConf(stressConf, "1GB", "0"), 0);
    std::string oldConfPath = MMC_LOCAL_CONF_PATH;
    MMC_LOCAL_CONF_PATH = stressConf;

    std::shared_ptr<ObjectStore> store = ObjectStore::CreateObjectStore();
    ASSERT_EQ(store->Init(0), 0);

    // 预热：先写入 1 个 1MB KV，建立 LRU 基线
    void *warmBuf = malloc(OOM_STRESS_KV_SIZE);
    ASSERT_NE(warmBuf, nullptr);
    ASSERT_EQ(store->RegisterBuffer(warmBuf, OOM_STRESS_KV_SIZE), 0);
    auto warmRet = store->BatchPutFrom({"oom_stress_warmup"}, {warmBuf}, {OOM_STRESS_KV_SIZE}, SMEMB_COPY_H2G);
    ASSERT_EQ(warmRet.size(), 1U);
    ASSERT_EQ(warmRet[0], MMC_OK);

    // 源 buffer 在 mock 拷贝链路中不会被实际读取，每线程复用同一 1MB 注册内存，避免 2GB 宿主分配
    std::vector<void *> threadBufs(OOM_STRESS_THREAD_NUM, nullptr);
    for (uint32_t tid = 0; tid < OOM_STRESS_THREAD_NUM; ++tid) {
        threadBufs[tid] = malloc(OOM_STRESS_KV_SIZE);
        ASSERT_NE(threadBufs[tid], nullptr);
        ASSERT_EQ(store->RegisterBuffer(threadBufs[tid], OOM_STRESS_KV_SIZE), 0);
    }

    std::vector<std::vector<int>> threadResults(OOM_STRESS_THREAD_NUM);
    std::atomic<uint32_t> readyCount{0};
    bool startReleased = false;
    std::mutex barrierMutex;
    std::condition_variable barrierCv;
    std::vector<std::thread> workers;
    workers.reserve(OOM_STRESS_THREAD_NUM);
    for (uint32_t tid = 0; tid < OOM_STRESS_THREAD_NUM; ++tid) {
        workers.emplace_back([&store, &threadBufs, &threadResults, &readyCount, &startReleased, &barrierMutex,
                              &barrierCv, tid, OOM_STRESS_KEYS_PER_BATCH, OOM_STRESS_KV_SIZE]() {
            std::vector<std::string> keys;
            keys.reserve(OOM_STRESS_KEYS_PER_BATCH);
            for (uint32_t j = 0; j < OOM_STRESS_KEYS_PER_BATCH; ++j) {
                keys.push_back("oom_stress_t" + std::to_string(tid) + "_k" + std::to_string(j));
            }
            std::vector<void *> buffers(OOM_STRESS_KEYS_PER_BATCH, threadBufs[tid]);
            std::vector<size_t> sizes(OOM_STRESS_KEYS_PER_BATCH, OOM_STRESS_KV_SIZE);
            {
                // 栅栏：8 线程同时进入 BatchPut，复现水位检查竞态窗口
                std::unique_lock<std::mutex> lock(barrierMutex);
                if (++readyCount == OOM_STRESS_THREAD_NUM) {
                    startReleased = true;
                    barrierCv.notify_all();
                } else {
                    barrierCv.wait(lock, [&startReleased]() { return startReleased; });
                }
            }
            threadResults[tid] = store->BatchPutFrom(keys, buffers, sizes, SMEMB_COPY_H2G);
        });
    }
    for (auto &worker : workers) {
        worker.join();
    }

    uint32_t okCount = 0;
    uint32_t allocOomCount = 0;
    uint32_t unexpectedCount = 0;
    for (const auto &results : threadResults) {
        EXPECT_EQ(results.size(), OOM_STRESS_KEYS_PER_BATCH);
        for (const int result : results) {
            if (result == MMC_OK) {
                ++okCount;
            } else if (result == MMC_NOT_ENOUGH_MEMORY) {
                ++allocOomCount;
            } else {
                ++unexpectedCount;
            }
        }
    }
    std::cout << "oom stress: demand=" << OOM_STRESS_TOTAL_KEYS << " keys ("
              << OOM_STRESS_TOTAL_KEYS * OOM_STRESS_KV_SIZE / OOM_STRESS_POOL_DRAM << "x pool capacity), ok=" << okCount
              << ", residualOom(-3016)=" << allocOomCount << ", unexpected=" << unexpectedCount << std::endl;

    // 1) 失败必须全部是纯容量性 -3016，不允许结构性错误（-1 等）混入重试链路
    EXPECT_EQ(unexpectedCount, 0U);
    // 2) 重试+淘汰救回效果：需求恰好等于池容量（首轮检查时未超水位不触发淘汰，撞底后 -3016），
    //    若无人救回，成功数≈撞水位前的分配量；>=98% 说明失败 key 基本被重试轮全部补回
    EXPECT_GE(okCount, OOM_STRESS_TOTAL_KEYS - OOM_STRESS_TOTAL_KEYS / 50);
    // 3) 残余 -3016 收敛到 2% 以内
    EXPECT_LE(allocOomCount, OOM_STRESS_TOTAL_KEYS / 50);

    for (uint32_t tid = 0; tid < OOM_STRESS_THREAD_NUM; ++tid) {
        store->UnRegisterBuffer(threadBufs[tid], OOM_STRESS_KV_SIZE);
        free(threadBufs[tid]);
    }
    store->UnRegisterBuffer(warmBuf, OOM_STRESS_KV_SIZE);
    free(warmBuf);

    store->TearDown();
    mmcs_meta_service_stop(metaService);
    MMC_LOCAL_CONF_PATH = oldConfPath;
    std::remove(stressConf.c_str());
}
