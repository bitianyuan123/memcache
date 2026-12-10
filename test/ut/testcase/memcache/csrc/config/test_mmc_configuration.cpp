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
#include "gtest/gtest.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
#include <unistd.h>

#define private public
#include "mmc_smem_bm_helper.h"
#include "mmc_configuration.h"
#include "mmc_def.h"
#undef private

#include "mmc_meta_metric_manager.h"

using namespace testing;
using namespace std;
using namespace ock::mmc;

class TestMmcConfiguration : public testing::Test {
public:
    TestMmcConfiguration();

    void SetUp() override;

    void TearDown() override;

protected:
};
TestMmcConfiguration::TestMmcConfiguration() = default;

void TestMmcConfiguration::SetUp() {}

void TestMmcConfiguration::TearDown() {}

static local_config CreateLocalConfigWithCurrentDefaults()
{
    local_config config{};
    SafeCopy("tcp://127.0.0.1:5000", config.meta_service_url, sizeof(config.meta_service_url));
    SafeCopy("tcp://127.0.0.1:6000", config.config_store_url, sizeof(config.config_store_url));
    SafeCopy("", config.backend_id, sizeof(config.backend_id));
    SafeCopy("in_process", config.deployment_mode, sizeof(config.deployment_mode));
    SafeCopy("info", config.log_level, sizeof(config.log_level));
    config.world_size = 256UL;
    SafeCopy("host_rdma", config.protocol, sizeof(config.protocol));
    SafeCopy("tcp://127.0.0.1:7000", config.hcom_url, sizeof(config.hcom_url));
    SafeCopy("1GB", config.dram_size, sizeof(config.dram_size));
    SafeCopy("0", config.hbm_size, sizeof(config.hbm_size));
    SafeCopy("1TB", config.max_dram_size, sizeof(config.max_dram_size));
    SafeCopy("0", config.max_hbm_size, sizeof(config.max_hbm_size));
    config.client_retry_milliseconds = 0;
    config.client_timeout_seconds = 60UL;
    config.read_thread_pool_size = 32UL;
    config.write_thread_pool_size = 4UL;
    config.aggregate_io = true;
    config.aggregate_num = 122UL;
    config.tls_enable = false;
    config.config_store_tls_enable = false;
    config.hcom_tls_enable = false;
    config.dynamic_config_enable = true;
    config.dynamic_config_interval = DEFAULT_DYNAMIC_CONFIG_INTERVAL;
    return config;
}

// Preserve every byte of a maximum-length label and reject input that cannot round-trip through the C API.
TEST_F(TestMmcConfiguration, NodeLabelBoundaries)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    const std::string prefix(sizeof(config.node_label) - 1, 'a');
    SafeCopy(prefix, config.node_label, sizeof(config.node_label));
    ASSERT_TRUE(clientConfig.Setup(&config));
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.nodeLabel, prefix);
    config.node_label[sizeof(config.node_label) - 1] = 'x';
    ClientConfig unterminated;
    EXPECT_FALSE(unterminated.Setup(&config));
    const auto &key = ConfConstant::OKC_MMC_LOCAL_SERVICE_NODE_LABEL.first;
    EXPECT_FALSE(clientConfig.SetWithTypeAutoConvert(key, prefix + "y"));
    EXPECT_FALSE(clientConfig.SetWithTypeAutoConvert(key, std::string("a\0b", 3)));
}

// 独立部署启动差异：standalone 不再改写协议，部署模式单独透传，由 MemFabric 推导 host_shm 数据通路。
TEST_F(TestMmcConfiguration, StandaloneDeploymentKeepsProtocol)
{
    auto config = CreateLocalConfigWithCurrentDefaults();
    SafeCopy("device_rdma", config.protocol, sizeof(config.protocol));
    SafeCopy("standalone", config.deployment_mode, sizeof(config.deployment_mode));

    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.Setup(&config));
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_STREQ(serviceConfig.dataOpType, "device_rdma");
    EXPECT_STREQ(serviceConfig.deploymentMode, "standalone");

    mmc_client_config_t clientConfigRes{};
    clientConfig.GetClientConfig(clientConfigRes);
    EXPECT_STREQ(clientConfigRes.dataOpType, "device_rdma");

    auto explicitConfig = CreateLocalConfigWithCurrentDefaults();
    SafeCopy("host_shm:device_rdma", explicitConfig.protocol, sizeof(explicitConfig.protocol));
    SafeCopy("standalone", explicitConfig.deployment_mode, sizeof(explicitConfig.deployment_mode));
    ClientConfig explicitClientConfig;
    ASSERT_TRUE(explicitClientConfig.Setup(&explicitConfig));
    mmc_local_service_config_t explicitServiceConfig{};
    explicitClientConfig.GetLocalServiceConfig(explicitServiceConfig);
    EXPECT_STREQ(explicitServiceConfig.dataOpType, "host_shm:device_rdma");

    auto inProcessConfig = CreateLocalConfigWithCurrentDefaults();
    SafeCopy("device_rdma", inProcessConfig.protocol, sizeof(inProcessConfig.protocol));
    ClientConfig inProcessClientConfig;
    ASSERT_TRUE(inProcessClientConfig.Setup(&inProcessConfig));
    mmc_local_service_config_t inProcessServiceConfig{};
    inProcessClientConfig.GetLocalServiceConfig(inProcessServiceConfig);
    EXPECT_STREQ(inProcessServiceConfig.dataOpType, "device_rdma");
    EXPECT_STREQ(inProcessServiceConfig.deploymentMode, "in_process");
}

TEST_F(TestMmcConfiguration, ValidateTLSConfigTest)
{
    mmc_tls_config tlsConfig{};
    tlsConfig.tlsEnable = true;
    // 1. caPath is empty
    auto ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    // 2. certPath is empty
    SafeCopy("./", tlsConfig.caPath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    // 3. keyPath is empty
    SafeCopy("./", tlsConfig.certPath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    // 4. crlPath is error
    SafeCopy("./", tlsConfig.keyPath, TLS_PATH_SIZE);
    SafeCopy("nonPath", tlsConfig.crlPath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    // 4. keyPassPath is error
    SafeCopy("./", tlsConfig.crlPath, TLS_PATH_SIZE);
    SafeCopy("nonPath", tlsConfig.keyPassPath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    // 5. packagePath is error
    SafeCopy("./", tlsConfig.keyPassPath, TLS_PATH_SIZE);
    SafeCopy("nonPath", tlsConfig.packagePath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    // 6. decrypterLibPath is error
    SafeCopy("./", tlsConfig.packagePath, TLS_PATH_SIZE);
    SafeCopy("nonPath", tlsConfig.decrypterLibPath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_NE(ret, MMC_OK);

    SafeCopy("./", tlsConfig.decrypterLibPath, TLS_PATH_SIZE);
    ret = Configuration::ValidateTLSConfig(tlsConfig);
    ASSERT_EQ(ret, MMC_OK);
}

TEST_F(TestMmcConfiguration, GetLogPathTest)
{
    Configuration configuration;

    auto logPath = configuration.GetLogPath("");
    ASSERT_NE(logPath, "");

    logPath = configuration.GetLogPath("/");
    ASSERT_EQ(logPath, "/");

    logPath = configuration.GetLogPath("./");
    ASSERT_NE(logPath, "/");
}

TEST_F(TestMmcConfiguration, EvictYieldConfigDefaultsTest)
{
    MetaServiceConfig config;
    config.LoadDefault();

    EXPECT_EQ(config.GetInt(ConfConstant::OKC_MMC_EVICT_YIELD_INTERVAL), 0);
    EXPECT_EQ(config.GetInt(ConfConstant::OKC_MMC_EVICT_YIELD_DURATION_US), 100);
}

TEST_F(TestMmcConfiguration, SensitiveConfMaskingTest)
{
    MetaServiceConfig config;
    config.LoadDefault();

    // ZMQ private key 被标记为敏感配置，打印时需脱敏
    ASSERT_TRUE(config.IsSensitiveConf(ConfConstant::OCK_MMC_ZMQ_SECRET_KEY.first));
    // 其他常规配置不应被标记为敏感
    ASSERT_FALSE(config.IsSensitiveConf(ConfConstant::OCK_MMC_ZMQ_PUBLIC_KEY.first));
    ASSERT_FALSE(config.IsSensitiveConf(ConfConstant::OCK_MMC_LOG_LEVEL.first));
    ASSERT_FALSE(config.IsSensitiveConf(ConfConstant::OCK_MMC_META_SERVICE_URL.first));
}

TEST_F(TestMmcConfiguration, EvictYieldConfigValidationTest)
{
    MetaServiceConfig config;
    config.LoadDefault();

    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_INTERVAL.first, static_cast<int32_t>(100));
    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_DURATION_US.first, static_cast<int32_t>(200));

    mmc_meta_service_config_t metaConfig{};
    config.GetMetaServiceConfig(metaConfig);

    EXPECT_EQ(metaConfig.evictYieldInterval, 100U);
    EXPECT_EQ(metaConfig.evictYieldDurationUs, 200U);
}

TEST_F(TestMmcConfiguration, MetaLruTypeConfigDefaultsAndConverts)
{
    MetaServiceConfig config;
    config.LoadDefault();

    mmc_meta_service_config_t metaConfig{};
    config.GetMetaServiceConfig(metaConfig);
    EXPECT_EQ(metaConfig.lruType, MMC_META_LRU_TYPE_SHARDED_LRU);

    config.Set(ConfConstant::OCK_MMC_META_LRU_TYPE.first, std::string("lru"));
    config.GetMetaServiceConfig(metaConfig);
    EXPECT_EQ(metaConfig.lruType, MMC_META_LRU_TYPE_LRU);
}

TEST_F(TestMmcConfiguration, EvictYieldConfigRangeValidationTest)
{
    MetaServiceConfig config;
    config.LoadDefault();

    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_INTERVAL.first, static_cast<int32_t>(-1));
    auto errors = config.ValidateConf();
    ASSERT_FALSE(errors.empty());

    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_INTERVAL.first, static_cast<int32_t>(100001));
    errors = config.ValidateConf();
    ASSERT_FALSE(errors.empty());

    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_INTERVAL.first, static_cast<int32_t>(100));
    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_DURATION_US.first, static_cast<int32_t>(10001));
    errors = config.ValidateConf();
    ASSERT_FALSE(errors.empty());

    config.Set(ConfConstant::OKC_MMC_EVICT_YIELD_DURATION_US.first, static_cast<int32_t>(200));
    errors = config.ValidateConf();
    ASSERT_TRUE(errors.empty());
}

TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigTest)
{
    // 测试设备类型协议（1GB对齐）
    mmc_local_service_config_t deviceConfig{};
    deviceConfig.logLevel = INFO_LEVEL;
    deviceConfig.accTlsConfig.tlsEnable = false;
    deviceConfig.hcomTlsConfig.tlsEnable = false;
    deviceConfig.configStoreTlsConfig.tlsEnable = false;

    // 测试device_rdma协议，1GB向上对齐
    SafeCopy("device_rdma", deviceConfig.dataOpType, PROTOCOL_SIZE);
    deviceConfig.localDRAMSize = 1536 * 1024 * 1024;       // 1.5GB，应该对齐到2GB
    deviceConfig.localMaxDRAMSize = 3584ULL * 1024 * 1024; // 3.5GB，应该对齐到4GB
    deviceConfig.localHBMSize = 2048ULL * 1024 * 1024;     // 2GB，已经对齐
    deviceConfig.localMaxHBMSize = 4096ULL * 1024 * 1024;  // 4GB，已经对齐

    auto ret = ClientConfig::ValidateLocalServiceConfig(deviceConfig);
    ASSERT_EQ(ret, MMC_OK);
    ASSERT_EQ(deviceConfig.localDRAMSize, 2ULL * 1024 * 1024 * 1024);    // 2GB
    ASSERT_EQ(deviceConfig.localMaxDRAMSize, 4ULL * 1024 * 1024 * 1024); // 4GB
    ASSERT_EQ(deviceConfig.localHBMSize, 2ULL * 1024 * 1024 * 1024);     // 2GB
    ASSERT_EQ(deviceConfig.localMaxHBMSize, 4ULL * 1024 * 1024 * 1024);  // 4GB

    // 测试device_urma协议，1GB向上对齐
    SafeCopy("device_urma", deviceConfig.dataOpType, PROTOCOL_SIZE);
    deviceConfig.localDRAMSize = 768ULL * 1024ULL * 1024ULL;     // 768MB，应该对齐到1GB
    deviceConfig.localMaxDRAMSize = 1024ULL * 1024ULL * 1024ULL; // 1GB，已经对齐
    deviceConfig.localHBMSize = 256ULL * 1024ULL * 1024ULL;      // 256MB，应该对齐到1GB
    deviceConfig.localMaxHBMSize = 2ULL * 1024ULL * 1024ULL * 1024ULL;

    ret = ClientConfig::ValidateLocalServiceConfig(deviceConfig);
    ASSERT_EQ(ret, MMC_OK);
    ASSERT_EQ(deviceConfig.localDRAMSize, 1ULL * 1024ULL * 1024ULL * 1024ULL);
    ASSERT_EQ(deviceConfig.localMaxDRAMSize, 1ULL * 1024ULL * 1024ULL * 1024ULL);
    ASSERT_EQ(deviceConfig.localHBMSize, 1ULL * 1024ULL * 1024ULL * 1024ULL);
    ASSERT_EQ(deviceConfig.localMaxHBMSize, 2ULL * 1024ULL * 1024ULL * 1024ULL);
    smem_bm_data_op_type opType = SMEMB_DATA_OP_BUTT;
    std::string tagOpInfo;
    ASSERT_EQ(MmcSmemBmHelper::ParseSmemBmProtocol("device_urma", opType, tagOpInfo), MMC_OK);
    ASSERT_EQ(opType, SMEMB_DATA_OP_DEVICE_URMA);
    ASSERT_EQ(tagOpInfo, "");

    // 测试device_sdma协议，1GB向上对齐
    SafeCopy("device_sdma", deviceConfig.dataOpType, PROTOCOL_SIZE);
    deviceConfig.localDRAMSize = 512ULL * 1024 * 1024;     // 512MB，应该对齐到1GB
    deviceConfig.localMaxDRAMSize = 1024ULL * 1024 * 1024; // 1GB，已经对齐
    deviceConfig.localHBMSize = 128ULL * 1024 * 1024;      // 128MB，应该对齐到1GB
    deviceConfig.localMaxHBMSize = 2048ULL * 1024 * 1024;  // 2GB，已经对齐

    ret = ClientConfig::ValidateLocalServiceConfig(deviceConfig);
    ASSERT_EQ(ret, MMC_OK);
    ASSERT_EQ(deviceConfig.localDRAMSize, 1ULL * 1024 * 1024 * 1024);    // 1GB
    ASSERT_EQ(deviceConfig.localMaxDRAMSize, 1ULL * 1024 * 1024 * 1024); // 1GB
    ASSERT_EQ(deviceConfig.localHBMSize, 1ULL * 1024 * 1024 * 1024);     // 1GB
    ASSERT_EQ(deviceConfig.localMaxHBMSize, 2ULL * 1024 * 1024 * 1024);  // 2GB

    // 测试主机类型协议（2MB对齐）
    mmc_local_service_config_t hostConfig{};
    hostConfig.logLevel = INFO_LEVEL;
    hostConfig.accTlsConfig.tlsEnable = false;
    hostConfig.hcomTlsConfig.tlsEnable = false;
    hostConfig.configStoreTlsConfig.tlsEnable = false;

    // 测试host_rdma协议，2MB向上对齐
    SafeCopy("host_rdma", hostConfig.dataOpType, PROTOCOL_SIZE);
    hostConfig.localDRAMSize = 3ULL * 1024 * 1024;    // 3MB，应该对齐到4MB
    hostConfig.localMaxDRAMSize = 5ULL * 1024 * 1024; // 5MB，应该对齐到6MB
    hostConfig.localHBMSize = 2ULL * 1024 * 1024;     // 2MB，已经对齐
    hostConfig.localMaxHBMSize = 4ULL * 1024 * 1024;  // 4MB，已经对齐

    ret = ClientConfig::ValidateLocalServiceConfig(hostConfig);
    ASSERT_EQ(ret, MMC_OK);
    ASSERT_EQ(hostConfig.localDRAMSize, 4ULL * 1024 * 1024);    // 4MB
    ASSERT_EQ(hostConfig.localMaxDRAMSize, 6ULL * 1024 * 1024); // 6MB
    ASSERT_EQ(hostConfig.localHBMSize, 2ULL * 1024 * 1024);     // 2MB
    ASSERT_EQ(hostConfig.localMaxHBMSize, 4ULL * 1024 * 1024);  // 4MB

    // 测试host_tcp协议，2MB向上对齐
    SafeCopy("host_tcp", hostConfig.dataOpType, PROTOCOL_SIZE);
    hostConfig.localDRAMSize = 1ULL * 1024 * 1024;    // 1MB，应该对齐到2MB
    hostConfig.localMaxDRAMSize = 3ULL * 1024 * 1024; // 3MB，应该对齐到4MB
    hostConfig.localHBMSize = 512ULL * 1024;          // 512KB，应该对齐到2MB
    hostConfig.localMaxHBMSize = 1536ULL * 1024;      // 1.5MB，应该对齐到2MB

    ret = ClientConfig::ValidateLocalServiceConfig(hostConfig);
    ASSERT_EQ(ret, MMC_OK);
    ASSERT_EQ(hostConfig.localDRAMSize, 2ULL * 1024 * 1024);    // 2MB
    ASSERT_EQ(hostConfig.localMaxDRAMSize, 4ULL * 1024 * 1024); // 4MB
    ASSERT_EQ(hostConfig.localHBMSize, 2ULL * 1024 * 1024);     // 2MB
    ASSERT_EQ(hostConfig.localMaxHBMSize, 2ULL * 1024 * 1024);  // 2MB

    // 测试边界情况：配置为0
    mmc_local_service_config_t zeroConfig{};
    zeroConfig.logLevel = INFO_LEVEL;
    zeroConfig.accTlsConfig.tlsEnable = false;
    zeroConfig.hcomTlsConfig.tlsEnable = false;
    zeroConfig.configStoreTlsConfig.tlsEnable = false;
    SafeCopy("host_rdma", zeroConfig.dataOpType, PROTOCOL_SIZE);
    zeroConfig.localDRAMSize = 0;
    zeroConfig.localMaxDRAMSize = 0;
    zeroConfig.localHBMSize = 0;
    zeroConfig.localMaxHBMSize = 0;

    ret = ClientConfig::ValidateLocalServiceConfig(zeroConfig);
    ASSERT_EQ(ret, MMC_OK); // 两者都为0是允许的（分离部署场景）

    // 测试一个为0，一个不为0的情况
    zeroConfig.localDRAMSize = 2ULL * 1024 * 1024;    // 2MB
    zeroConfig.localMaxDRAMSize = 2ULL * 1024 * 1024; // 2MB
    zeroConfig.localHBMSize = 0;
    zeroConfig.localMaxHBMSize = 0;

    ret = ClientConfig::ValidateLocalServiceConfig(zeroConfig);
    ASSERT_EQ(ret, MMC_OK);
    ASSERT_EQ(zeroConfig.localDRAMSize, 2ULL * 1024 * 1024); // 2MB
    ASSERT_EQ(zeroConfig.localHBMSize, 0);                   // 保持为0
}

TEST_F(TestMmcConfiguration, SmemBmProtocolAndRoleFlagsTest)
{
    smem_bm_data_op_type protocolOpType = SMEMB_DATA_OP_BUTT;
    std::string protocolTagOpInfo;
    ASSERT_EQ(
        MmcSmemBmHelper::ParseSmemBmProtocol("host_shm:device_rdma:device_urma", protocolOpType, protocolTagOpInfo),
        MMC_OK);
    EXPECT_EQ(protocolOpType, SMEMB_DATA_OP_HOST_SHM | SMEMB_DATA_OP_DEVICE_RDMA | SMEMB_DATA_OP_DEVICE_URMA);
    EXPECT_EQ(protocolTagOpInfo, "host_shm:device_rdma:device_urma");

    ASSERT_EQ(MmcSmemBmHelper::ParseSmemBmProtocol("device_rdma", protocolOpType, protocolTagOpInfo), MMC_OK);
    EXPECT_EQ(protocolOpType, SMEMB_DATA_OP_DEVICE_RDMA);
    EXPECT_EQ(protocolTagOpInfo, "");

    ASSERT_EQ(MmcSmemBmHelper::ParseSmemBmProtocol("host_shm::device_rdma", protocolOpType, protocolTagOpInfo), MMC_OK);
    EXPECT_EQ(protocolOpType, SMEMB_DATA_OP_HOST_SHM | SMEMB_DATA_OP_DEVICE_RDMA);
    EXPECT_EQ(protocolTagOpInfo, "host_shm::device_rdma");

    EXPECT_EQ(MmcSmemBmHelper::ParseSmemBmProtocol("::", protocolOpType, protocolTagOpInfo), MMC_INVALID_PARAM);

    auto protocolValidator = VStrLayeredProtocol::Create("protocol", LOCAL_SERVER_PROTOCAL_ENUM_STR);
    ASSERT_TRUE(protocolValidator->Initialize());
    EXPECT_TRUE(protocolValidator->Validate("host_shm::device_rdma"));
    EXPECT_FALSE(protocolValidator->Validate("HOST_SHM::device_rdma"));
    EXPECT_FALSE(protocolValidator->Validate("::"));

    uint32_t flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("host_shm:device_rdma", 2U * 1024U * 1024U, 0, flags, false), MMC_OK);
    EXPECT_EQ(flags, 0U);

    flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("host_shm:device_rdma:device_urma", 0, 0, flags, false), MMC_OK);
    EXPECT_EQ(flags, 0U);

    flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("device_rdma", 2U * 1024U * 1024U, 0, flags, true), MMC_OK);
    EXPECT_EQ(flags, SMEM_BM_FLAG_MULTI_NPU_PROVIDER);

    flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("device_rdma", 0, 0, flags, true), MMC_OK);
    EXPECT_EQ(flags, SMEM_BM_FLAG_CREATE_FOR_PROXY);

    flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("device_rdma", 2U * 1024U * 1024U, 0, flags, false), MMC_OK);
    EXPECT_EQ(flags, 0U);

    flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("host_rdma", 0, 0, flags, true), MMC_OK);
    EXPECT_EQ(flags, SMEM_BM_FLAG_CREATE_FOR_PROXY);

    flags = 0;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("host_rdma", 2U * 1024U * 1024U, 0, flags, false), MMC_OK);
    EXPECT_EQ(flags, 0U);

    flags = SMEM_BM_FLAG_MULTI_NPU_PROVIDER | SMEM_BM_FLAG_CREATE_FOR_PROXY;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("device_rdma", 2U * 1024U * 1024U, 0, flags, true),
              MMC_INVALID_PARAM);

    flags = SMEM_BM_FLAG_MULTI_NPU_PROVIDER;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("device_rdma", 0, 0, flags, false), MMC_INVALID_PARAM);

    flags = SMEM_BM_FLAG_MULTI_NPU_PROVIDER;
    EXPECT_EQ(MmcSmemBmHelper::ResolveSmemBmFlags("device_rdma", 0, 0, flags, true), MMC_INVALID_PARAM);

    mmc_local_service_config_t config{};
    config.logLevel = INFO_LEVEL;
    config.accTlsConfig.tlsEnable = false;
    config.hcomTlsConfig.tlsEnable = false;
    config.configStoreTlsConfig.tlsEnable = false;
    SafeCopy("device_rdma", config.dataOpType, PROTOCOL_SIZE);
    SafeCopy("standalone", config.deploymentMode, PROTOCOL_SIZE);
    config.localDRAMSize = 2U * 1024U * 1024U;
    config.localMaxDRAMSize = 2U * 1024U * 1024U;
    config.localHBMSize = 2U * 1024U * 1024U;
    config.localMaxHBMSize = 2U * 1024U * 1024U;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

TEST_F(TestMmcConfiguration, StorageEnabledRejectsZeroDram)
{
    for (const auto *dramSize : {"0", "0MB", "0GB"}) {
        SCOPED_TRACE(dramSize);
        ClientConfig clientConfig;
        auto config = CreateLocalConfigWithCurrentDefaults();
        SafeCopy(dramSize, config.dram_size, sizeof(config.dram_size));
        ASSERT_TRUE(clientConfig.Setup(&config));
        clientConfig.Set(ConfConstant::OCK_MMC_LOCAL_SERVICE_STORAGE_ENABLED.first, true);

        mmc_local_service_config_t serviceConfig{};
        clientConfig.GetLocalServiceConfig(serviceConfig);
        ASSERT_EQ(serviceConfig.localDRAMSize, 0);
        ASSERT_GT(serviceConfig.localMaxDRAMSize, 0);
        ASSERT_TRUE(serviceConfig.storageEnabled);
        EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_INVALID_PARAM);

        SafeCopy("device_rdma", serviceConfig.dataOpType, sizeof(serviceConfig.dataOpType));
        serviceConfig.localHBMSize = GB_MEM_BYTES;
        serviceConfig.localMaxHBMSize = GB_MEM_BYTES;
        EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_INVALID_PARAM);
    }
}

TEST_F(TestMmcConfiguration, StorageDisabledAllowsZeroDram)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    SafeCopy("0", config.dram_size, sizeof(config.dram_size));
    ASSERT_TRUE(clientConfig.Setup(&config));

    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    ASSERT_FALSE(serviceConfig.storageEnabled);
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_OK);
    EXPECT_EQ(serviceConfig.localDRAMSize, 0);

    SafeCopy("device_rdma", serviceConfig.dataOpType, sizeof(serviceConfig.dataOpType));
    serviceConfig.localHBMSize = GB_MEM_BYTES;
    serviceConfig.localMaxHBMSize = GB_MEM_BYTES;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_OK);
    EXPECT_EQ(serviceConfig.localDRAMSize, 0);
}

TEST_F(TestMmcConfiguration, StorageEnabledAllowsNonzeroDram)
{
    for (const auto *protocol : {"host_rdma", "device_rdma"}) {
        SCOPED_TRACE(protocol);
        ClientConfig clientConfig;
        auto config = CreateLocalConfigWithCurrentDefaults();
        SafeCopy(protocol, config.protocol, sizeof(config.protocol));
        SafeCopy("1MB", config.dram_size, sizeof(config.dram_size));
        ASSERT_TRUE(clientConfig.Setup(&config));
        clientConfig.Set(ConfConstant::OCK_MMC_LOCAL_SERVICE_STORAGE_ENABLED.first, true);

        mmc_local_service_config_t serviceConfig{};
        clientConfig.GetLocalServiceConfig(serviceConfig);
        EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_OK);
        EXPECT_GT(serviceConfig.localDRAMSize, 0);
        EXPECT_TRUE(serviceConfig.storageEnabled);
    }
}

TEST_F(TestMmcConfiguration, SetTest)
{
    Configuration configuration;
    std::string testKey = "testKey";

    configuration.Set(testKey, 1);
    ASSERT_EQ(configuration.GetInt({testKey.c_str(), 0}), 0);
    configuration.AddIntConf({testKey, 0});
    configuration.Set(testKey, 1);
    ASSERT_EQ(configuration.GetInt({testKey.c_str(), 0}), 1);

    configuration.Set(testKey, 1.0f);
    ASSERT_EQ(configuration.GetFloat({testKey.c_str(), 0.0f}), 0.0f);
    configuration.mFloatItems[testKey] = 0.0;
    configuration.Set(testKey, 1.0f);
    ASSERT_EQ(configuration.GetFloat({testKey.c_str(), 0.0f}), 1.0f);

    configuration.Set(testKey, testKey);
    ASSERT_EQ(configuration.GetString({testKey.c_str(), ""}), "");
    configuration.AddStrConf({testKey, ""});
    configuration.Set(testKey, testKey);
    ASSERT_EQ(configuration.GetString({testKey.c_str(), testKey.c_str()}), testKey);

    configuration.Set(testKey, true);
    ASSERT_EQ(configuration.GetBool({testKey.c_str(), false}), false);
    configuration.AddBoolConf({testKey, false});
    configuration.Set(testKey, true);
    ASSERT_EQ(configuration.GetBool({testKey.c_str(), false}), true);

    configuration.Set(testKey, 1LU);
    ASSERT_EQ(configuration.GetUInt64({testKey.c_str(), 0LU}), 0LU);
    configuration.AddUInt64Conf({testKey, 0LU});
    configuration.Set(testKey, 1LU);
    ASSERT_EQ(configuration.GetUInt64({testKey.c_str(), 0LU}), 1LU);
}

TEST_F(TestMmcConfiguration, ParseMemSizeTest)
{
    Configuration configuration;
    auto ret = configuration.ParseMemSize("");
    ASSERT_EQ(ret, UINT64_MAX);

    ret = configuration.ParseMemSize("aB");
    ASSERT_EQ(ret, UINT64_MAX);

    ret = configuration.ParseMemSize("1B");
    ASSERT_EQ(ret, 1);

    ret = configuration.ParseMemSize("1KB");
    ASSERT_EQ(ret, KB_MEM_BYTES);

    ret = configuration.ParseMemSize("1MB");
    ASSERT_EQ(ret, MB_MEM_BYTES);

    ret = configuration.ParseMemSize("1GB");
    ASSERT_EQ(ret, GB_MEM_BYTES);

    ret = configuration.ParseMemSize("1TB");
    ASSERT_EQ(ret, TB_MEM_BYTES);
}

// Leaving max.dram.size unset uses 3 TiB for the effective LocalService DRAM limit.
TEST_F(TestMmcConfiguration, MissingMaxDramSizeUsesDefault)
{
    ClientConfig clientConfig;
    clientConfig.LoadConfigurations();

    ASSERT_TRUE(clientConfig.Initialized());
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_DRAM_SIZE), "3TB");
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, GB_MEM_BYTES);
    EXPECT_EQ(serviceConfig.localMaxDRAMSize, clientConfig.ParseMemSize("3TB"));
}

TEST_F(TestMmcConfiguration, SetupWithErrorHandlingTest)
{
    ClientConfig clientConfig;
    auto ret = clientConfig.Setup(nullptr);
    ASSERT_FALSE(ret);

    auto config = CreateLocalConfigWithCurrentDefaults();
    SafeCopy("/non/exist/path.conf", config.config_path, sizeof(config.config_path));
    ret = clientConfig.Setup(&config);
    ASSERT_FALSE(ret);
}

TEST_F(TestMmcConfiguration, SetupWithFullConfigTest)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    SafeCopy("tcp://127.0.0.1:5001", config.meta_service_url, sizeof(config.meta_service_url));
    SafeCopy("tcp://127.0.0.1:6001", config.config_store_url, sizeof(config.config_store_url));
    SafeCopy("debug", config.log_level, sizeof(config.log_level));
    config.world_size = 128UL;
    SafeCopy("device_rdma", config.protocol, sizeof(config.protocol));
    SafeCopy("tcp://127.0.0.1:7001", config.hcom_url, sizeof(config.hcom_url));
    SafeCopy("2GB", config.dram_size, sizeof(config.dram_size));
    SafeCopy("4GB", config.hbm_size, sizeof(config.hbm_size));
    SafeCopy("128GB", config.max_dram_size, sizeof(config.max_dram_size));
    SafeCopy("64GB", config.max_hbm_size, sizeof(config.max_hbm_size));
    config.client_retry_milliseconds = 5000UL;
    config.client_timeout_seconds = 120UL;
    config.read_thread_pool_size = 16UL;
    config.write_thread_pool_size = 8UL;
    config.aggregate_io = true;
    config.aggregate_num = 256UL;

    config.tls_enable = true;
    SafeCopy("/etc/ssl/ca.pem", config.tls_ca_path, sizeof(config.tls_ca_path));
    SafeCopy("/etc/ssl/cert.pem", config.tls_cert_path, sizeof(config.tls_cert_path));
    SafeCopy("/etc/ssl/key.pem", config.tls_key_path, sizeof(config.tls_key_path));
    config.config_store_tls_enable = true;
    SafeCopy("/etc/ssl/cs_ca.pem", config.config_store_tls_ca_path, sizeof(config.config_store_tls_ca_path));
    config.hcom_tls_enable = true;
    SafeCopy("/etc/ssl/hcom_cert.pem", config.hcom_tls_cert_path, sizeof(config.hcom_tls_cert_path));

    const auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_META_SERVICE_URL), "tcp://127.0.0.1:5001");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT), "tcp://127.0.0.1:6001");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_LOG_LEVEL), "debug");
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OKC_MMC_LOCAL_SERVICE_WORLD_SIZE), 128UL);
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_PROTOCOL), "device_rdma");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_HCOM_URL), "tcp://127.0.0.1:7001");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_DRAM_SIZE), "2GB");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_HBM_SIZE), "4GB");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_DRAM_SIZE), "128GB");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_HBM_SIZE), "64GB");
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OKC_MMC_CLIENT_RETRY_MILLISECONDS), 5000UL);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_TIMEOUT_SECONDS), 120UL);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE), 16UL);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE), 8UL);
    ASSERT_EQ(clientConfig.GetBool(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_IO), true);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_NUM), 256UL);

    ASSERT_EQ(clientConfig.GetBool(ConfConstant::OCK_MMC_TLS_ENABLE), true);
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_TLS_CA_PATH), "/etc/ssl/ca.pem");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_TLS_CERT_PATH), "/etc/ssl/cert.pem");
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_TLS_KEY_PATH), "/etc/ssl/key.pem");
    ASSERT_EQ(clientConfig.GetBool(ConfConstant::OCK_MMC_CS_TLS_ENABLE), true);
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_CS_TLS_CA_PATH), "/etc/ssl/cs_ca.pem");
    ASSERT_EQ(clientConfig.GetBool(ConfConstant::OCK_MMC_HCOM_TLS_ENABLE), true);
    ASSERT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_HCOM_TLS_CERT_PATH), "/etc/ssl/hcom_cert.pem");
}

TEST_F(TestMmcConfiguration, SetupWithBoundaryValuesTest)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();

    config.client_retry_milliseconds = MIN_RETRY_MS;
    config.client_timeout_seconds = MIN_TIMEOUT_SEC;
    config.read_thread_pool_size = MIN_THREAD_POOL_SIZE;
    config.write_thread_pool_size = MIN_THREAD_POOL_SIZE;
    config.aggregate_num = 1UL;

    auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OKC_MMC_CLIENT_RETRY_MILLISECONDS), MIN_RETRY_MS);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_TIMEOUT_SECONDS), MIN_TIMEOUT_SEC);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE), MIN_THREAD_POOL_SIZE);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE), MIN_THREAD_POOL_SIZE);
    ASSERT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_NUM), 1UL);

    ClientConfig clientConfigMax;
    config.client_retry_milliseconds = MAX_RETRY_MS;
    config.client_timeout_seconds = MAX_TIMEOUT_SEC;
    config.read_thread_pool_size = MAX_THREAD_POOL_SIZE;
    config.write_thread_pool_size = MAX_THREAD_POOL_SIZE;
    config.aggregate_num = MAX_AGGREGATE_NUM;
    config.world_size = MAX_WORLD_SIZE;

    ret = clientConfigMax.Setup(&config);
    ASSERT_TRUE(ret);

    ASSERT_EQ(clientConfigMax.GetInt(ConfConstant::OKC_MMC_CLIENT_RETRY_MILLISECONDS), MAX_RETRY_MS);
    ASSERT_EQ(clientConfigMax.GetInt(ConfConstant::OCK_MMC_CLIENT_TIMEOUT_SECONDS), MAX_TIMEOUT_SEC);
    ASSERT_EQ(clientConfigMax.GetInt(ConfConstant::OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE), MAX_THREAD_POOL_SIZE);
    ASSERT_EQ(clientConfigMax.GetInt(ConfConstant::OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE), MAX_THREAD_POOL_SIZE);
    ASSERT_EQ(clientConfigMax.GetInt(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_NUM), MAX_AGGREGATE_NUM);
    ASSERT_EQ(clientConfigMax.GetInt(ConfConstant::OKC_MMC_LOCAL_SERVICE_WORLD_SIZE), MAX_WORLD_SIZE);
}

TEST_F(TestMmcConfiguration, DramBestEffortDefaultDisabledTest)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    const auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    mmc_local_service_config_t localServiceConfig{};
    clientConfig.GetLocalServiceConfig(localServiceConfig);
    ASSERT_EQ(localServiceConfig.flags & SMEM_BM_FLAG_DRAM_BEST_EFFORT, 0U);
}

TEST_F(TestMmcConfiguration, DramBestEffortEnabledTest)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    const auto key = std::string(ConfConstant::OCK_MMC_LOCAL_SERVICE_DRAM_BEST_EFFORT.first);
    clientConfig.Set(key, true);

    mmc_local_service_config_t localServiceConfig{};
    clientConfig.GetLocalServiceConfig(localServiceConfig);
    ASSERT_NE(localServiceConfig.flags & SMEM_BM_FLAG_DRAM_BEST_EFFORT, 0U);
}

TEST_F(TestMmcConfiguration, LogOutputTargetEnumConversionTest)
{
    // Test string-to-enum conversion for log_output_target config
    MetaServiceConfig metaConfig;
    metaConfig.LoadDefault();

    // NOTE: must use std::string() wrapper for the value argument — otherwise
    // Set(const string&, bool) is selected (const char* → bool is a standard
    // conversion, preferred over const char* → std::string user-defined).

    // "screen" -> LOG_OUTPUT_TARGET_SCREEN (0)
    metaConfig.Set(ConfConstant::OCK_MMC_LOG_OUTPUT_TARGET.first, std::string("screen"));
    mmc_meta_service_config_t config1{};
    metaConfig.GetMetaServiceConfig(config1);
    ASSERT_EQ(config1.logOutputTarget, LOG_OUTPUT_TARGET_SCREEN);

    // "file" -> LOG_OUTPUT_TARGET_FILE (1)
    metaConfig.Set(ConfConstant::OCK_MMC_LOG_OUTPUT_TARGET.first, std::string("file"));
    mmc_meta_service_config_t config2{};
    metaConfig.GetMetaServiceConfig(config2);
    ASSERT_EQ(config2.logOutputTarget, LOG_OUTPUT_TARGET_FILE);

    // "both" -> LOG_OUTPUT_TARGET_BOTH (2)
    metaConfig.Set(ConfConstant::OCK_MMC_LOG_OUTPUT_TARGET.first, std::string("both"));
    mmc_meta_service_config_t config3{};
    metaConfig.GetMetaServiceConfig(config3);
    ASSERT_EQ(config3.logOutputTarget, LOG_OUTPUT_TARGET_BOTH);

    // Default value (not explicitly set) should be "file" -> 1
    MetaServiceConfig defaultConfig;
    defaultConfig.LoadDefault();
    mmc_meta_service_config_t config4{};
    defaultConfig.GetMetaServiceConfig(config4);
    ASSERT_EQ(config4.logOutputTarget, LOG_OUTPUT_TARGET_FILE);

    // Case insensitivity: "SCREEN" and "Both" should work
    metaConfig.Set(ConfConstant::OCK_MMC_LOG_OUTPUT_TARGET.first, std::string("SCREEN"));
    mmc_meta_service_config_t config5{};
    metaConfig.GetMetaServiceConfig(config5);
    ASSERT_EQ(config5.logOutputTarget, LOG_OUTPUT_TARGET_SCREEN);

    metaConfig.Set(ConfConstant::OCK_MMC_LOG_OUTPUT_TARGET.first, std::string("Both"));
    mmc_meta_service_config_t config6{};
    metaConfig.GetMetaServiceConfig(config6);
    ASSERT_EQ(config6.logOutputTarget, LOG_OUTPUT_TARGET_BOTH);
}

TEST_F(TestMmcConfiguration, EvictCheckIntervalDefaultsAndCanBeDisabled)
{
    MetaServiceConfig metaConfig;
    metaConfig.LoadDefault();

    mmc_meta_service_config_t defaultConfig{};
    metaConfig.GetMetaServiceConfig(defaultConfig);
    EXPECT_EQ(defaultConfig.evictCheckIntervalSeconds, 5U);

    metaConfig.Set(ConfConstant::OCK_MMC_EVICT_CHECK_INTERVAL_SECONDS.first, static_cast<uint64_t>(0));
    mmc_meta_service_config_t disabledConfig{};
    metaConfig.GetMetaServiceConfig(disabledConfig);
    EXPECT_EQ(disabledConfig.evictCheckIntervalSeconds, 0U);
}

TEST_F(TestMmcConfiguration, DynamicConfigDefaultsInLocalServiceConfig)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    const auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);

    EXPECT_TRUE(serviceConfig.dynamicConfigEnable);
    EXPECT_EQ(serviceConfig.dynamicConfigInterval, DEFAULT_DYNAMIC_CONFIG_INTERVAL);
}

TEST_F(TestMmcConfiguration, DynamicConfigSetupWithCustomValues)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();

    config.dynamic_config_enable = false;
    config.dynamic_config_interval = 10;

    const auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    EXPECT_FALSE(clientConfig.GetBool(ConfConstant::OCK_MMC_DYNAMIC_CONFIG_ENABLE));
    EXPECT_EQ(clientConfig.GetInt(ConfConstant::OCK_MMC_DYNAMIC_CONFIG_INTERVAL), 10);
}

TEST_F(TestMmcConfiguration, DynamicConfigGetLocalServiceConfig)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();

    config.dynamic_config_enable = false;
    config.dynamic_config_interval = 15;

    const auto ret = clientConfig.Setup(&config);
    ASSERT_TRUE(ret);

    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);

    EXPECT_FALSE(serviceConfig.dynamicConfigEnable);
    EXPECT_EQ(serviceConfig.dynamicConfigInterval, 15U);
}

TEST_F(TestMmcConfiguration, DynamicConfigIntervalRangeBounds)
{
    EXPECT_EQ(MIN_DYNAMIC_CONFIG_INTERVAL, 1);
    EXPECT_EQ(MAX_DYNAMIC_CONFIG_INTERVAL, 300);
    EXPECT_EQ(DEFAULT_DYNAMIC_CONFIG_INTERVAL, 5);
}

namespace {
constexpr uint64_t HUGE_MEM_SIZE = 17ULL << 40; // 超过 DRAM 16TB 上限，也超过 HBM 1TB 上限
constexpr uint64_t ALIGNED_2MB = 2ULL * 1024 * 1024;
constexpr uint64_t ALIGNED_4MB = 4ULL * 1024 * 1024;

mmc_local_service_config_t MakeValidBaseConfig()
{
    mmc_local_service_config_t config{};
    config.logLevel = INFO_LEVEL;
    SafeCopy("host_rdma", config.dataOpType, PROTOCOL_SIZE);
    config.accTlsConfig.tlsEnable = false;
    config.hcomTlsConfig.tlsEnable = false;
    config.configStoreTlsConfig.tlsEnable = false;
    return config;
}
} // namespace

// localDRAMSize 超过上限
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigDramExceedsMax_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = HUGE_MEM_SIZE;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// localMaxDRAMSize 超过上限
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigMaxDramExceedsMax_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = HUGE_MEM_SIZE;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// localMaxDRAMSize 小于 localDRAMSize
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigMaxDramLessThanDram_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_4MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// localHBMSize 超过上限
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigHbmExceedsMax_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = HUGE_MEM_SIZE;
    config.localMaxHBMSize = ALIGNED_2MB;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// localMaxHBMSize 超过上限
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigMaxHbmExceedsMax_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = HUGE_MEM_SIZE;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// localMaxHBMSize 小于 localHBMSize
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigMaxHbmLessThanHbm_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_4MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// acc_link TLS 配置无效
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigTlsAccInvalid_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    config.accTlsConfig.tlsEnable = true; // 未提供有效路径
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// hcom TLS 配置无效
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigTlsHcomInvalid_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    config.hcomTlsConfig.tlsEnable = true;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// config store TLS 配置无效
TEST_F(TestMmcConfiguration, ValidateLocalServiceConfigTlsConfigStoreInvalid_Fail)
{
    auto config = MakeValidBaseConfig();
    config.localDRAMSize = ALIGNED_2MB;
    config.localMaxDRAMSize = ALIGNED_2MB;
    config.localHBMSize = ALIGNED_2MB;
    config.localMaxHBMSize = ALIGNED_2MB;
    config.configStoreTlsConfig.tlsEnable = true;
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(config), MMC_INVALID_PARAM);
}

// 调用 GetClientConfig 覆盖其内部 getter 调用
TEST_F(TestMmcConfiguration, GetClientConfig_PopulatesConfig)
{
    ClientConfig clientConfig;
    auto config = CreateLocalConfigWithCurrentDefaults();
    ASSERT_TRUE(clientConfig.Setup(&config));
    mmc_client_config_t clientCfg{};
    clientConfig.GetClientConfig(clientCfg);
    EXPECT_EQ(string(clientCfg.dataOpType), "host_rdma");
    EXPECT_EQ(clientCfg.rpcRetryTimeOut, 0U);
    EXPECT_EQ(clientCfg.timeOut, 60U);
}

// RankedOpMetrics 覆盖 per-rank 计数器与序列化分支
TEST_F(TestMmcConfiguration, RankedOpMetricsIncrementAndAppendBranches)
{
    RankedOpMetrics metrics;
    constexpr uint32_t validRank = 7;
    constexpr uint32_t invalidRank = UINT32_MAX;
    // 合法 rank：递增四类计数（首次创建 + 已存在共享读路径）
    metrics.IncrementRequest(validRank);
    metrics.IncrementSuccess(validRank);
    metrics.IncrementFailure(validRank);
    metrics.IncrementNotFound(validRank);
    metrics.IncrementRequest(validRank); // 再次命中已存在分支
    // 非法 rank 应被忽略
    metrics.IncrementRequest(invalidRank);
    metrics.IncrementSuccess(invalidRank);
    metrics.IncrementFailure(invalidRank);
    metrics.IncrementNotFound(invalidRank);
    // 仅 notFound 的 rank，覆盖 rv/sv/fv==0 分支
    constexpr uint32_t notFoundOnlyRank = 9;
    metrics.IncrementNotFound(notFoundOnlyRank);

    std::ostringstream oss;
    metrics.AppendPerRankToStream(oss, "req", "succ", "fail", "nf");
    EXPECT_FALSE(oss.str().empty());

    // 空 nfName 分支
    std::ostringstream ossEmptyNf;
    metrics.AppendPerRankToStream(ossEmptyNf, "req", "succ", "fail", "");
    EXPECT_FALSE(ossEmptyNf.str().empty());
}

namespace {
constexpr uint64_t ONE_GB_BYTES = 1024UL * 1024UL * 1024UL;

std::string WriteSharedConfigFile(const std::string &content)
{
    char filePathTemplate[] = "/tmp/mmc_shared_config_test_XXXXXX";
    int fd = mkstemp(filePathTemplate);
    if (fd == -1) {
        return {};
    }
    close(fd);
    const std::string filePath(filePathTemplate);
    std::ofstream ofs(filePath, std::ios::trunc);
    if (!ofs.is_open()) {
        std::remove(filePath.c_str());
        return {};
    }
    ofs << content;
    ofs.close();
    return filePath;
}

// 融合部署共用的配置文件：同时包含 MetaService 与 LocalService 的配置项
const char *SHARED_CONFIG_CONTENT = "ock.mmc.meta_service_url=tcp://127.0.0.1:5000\n"
                                    "ock.mmc.meta_service.config_store_url=tcp://127.0.0.1:6000\n"
                                    "ock.mmc.meta_service.metrics_url=http://127.0.0.1:8000\n"
                                    "ock.mmc.log_level=info\n"
                                    "ock.mmc.local_service.config_store_url=tcp://127.0.0.1:6000\n"
                                    "ock.mmc.local_service.protocol=host_rdma\n"
                                    "ock.mmc.local_service.dram.size=1GB\n";
} // namespace

// 场景：融合部署下 MetaService 与 LocalService 共用一份配置文件，文件中同时存在两类配置项。
// 预期：MetaServiceConfig 加载成功，MetaService 配置项生效；LocalService 配置项同样被登记并通过校验。
TEST_F(TestMmcConfiguration, MetaConfigValidatesLocalServiceItems)
{
    const std::string filePath = WriteSharedConfigFile(SHARED_CONFIG_CONTENT);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    EXPECT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_EQ(metaConfig.GetString(ConfConstant::OCK_MMC_META_SERVICE_HTTP_URL), "http://127.0.0.1:8000");
    EXPECT_TRUE(metaConfig.IsConfigured("ock.mmc.local_service.dram.size"));
    EXPECT_TRUE(metaConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：融合部署共用配置文件被 LocalService 读取。
// 预期：ClientConfig 加载成功，LocalService 配置项生效；MetaService 配置项同样被登记并通过校验。
TEST_F(TestMmcConfiguration, ClientConfigValidatesMetaServiceItems)
{
    const std::string filePath = WriteSharedConfigFile(SHARED_CONFIG_CONTENT);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    EXPECT_TRUE(clientConfig.LoadFromFile(filePath));
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(std::string(serviceConfig.dataOpType), "host_rdma");
    EXPECT_EQ(serviceConfig.localDRAMSize, ONE_GB_BYTES);
    EXPECT_TRUE(clientConfig.IsConfigured("ock.mmc.meta_service.metrics_url"));
    EXPECT_TRUE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：配置文件方式下未配置 ock.mmc.ptracer_path 时读取默认落盘目录。
// 预期：MetaServiceConfig 与 ClientConfig 均返回默认值 /var/log/memcache_hybrid/ptrace。
TEST_F(TestMmcConfiguration, PtracerDumpPathUsesDefaultWhenNotConfigured)
{
    MetaServiceConfig metaConfig;
    metaConfig.LoadDefault();
    EXPECT_EQ(metaConfig.GetString(ConfConstant::OCK_MMC_PTRACER_DUMP_PATH), DEFAULT_PTRACE_DUMP_PATH);

    ClientConfig clientConfig;
    clientConfig.LoadDefault();
    EXPECT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_PTRACER_DUMP_PATH), DEFAULT_PTRACE_DUMP_PATH);
}

// 场景：共用配置文件（融合部署最小必填项）中显式配置 ock.mmc.ptracer_path，模拟容器部署指向持久化目录。
// 预期：MetaServiceConfig 与 ClientConfig 均加载成功并读取到自定义目录，且配置校验通过。
TEST_F(TestMmcConfiguration, PtracerDumpPathLoadedFromConfigFile)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.ptracer_path=/data/ptrace\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());

    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_EQ(metaConfig.GetString(ConfConstant::OCK_MMC_PTRACER_DUMP_PATH), "/data/ptrace");
    EXPECT_TRUE(metaConfig.ValidateConf().empty());

    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_PTRACER_DUMP_PATH), "/data/ptrace");
    EXPECT_TRUE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：共用配置文件将 ock.mmc.ptracer_path 配置为相对路径。
// 预期：MetaServiceConfig 与 ClientConfig 均能解析该配置项，但 ValidateConf 返回错误，避免相对路径被
//      MemFabric 按根目录创建目录、按当前工作目录打开落盘文件，最终因目录与文件位置不一致导致
//      ptracer_init 返回 ENOENT。
TEST_F(TestMmcConfiguration, PtracerDumpPathRejectsRelativePath)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.ptracer_path=ptrace\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());

    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_FALSE(metaConfig.ValidateConf().empty());

    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_FALSE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：共用配置文件中出现不属于任何组件的未知配置项（例如拼写错误）。
// 预期：两个进程均加载失败，未知配置项不会被静默忽略。
TEST_F(TestMmcConfiguration, SharedConfigRejectsUnknownKey)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.unknwon.key=1\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    EXPECT_FALSE(metaConfig.LoadFromFile(filePath));
    ClientConfig clientConfig;
    EXPECT_FALSE(clientConfig.LoadFromFile(filePath));
    std::remove(filePath.c_str());
}

// 场景：共用配置文件中出现完全由第三方组件（ubsio）解析的配置项。
// 预期：MetaService 与 LocalService 的 Configuration 层均加载成功并放行该项，该项不进入已配置项；
//       该键由 ubsio 自身解析配置时校验，不在 Configuration 层的校验范围内。
TEST_F(TestMmcConfiguration, SharedConfigAllowsExternalUbsioKeys)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ubsio.mem.size_in_gbb=1\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    EXPECT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_FALSE(metaConfig.IsConfigured("ubsio.mem.size_in_gbb"));
    ClientConfig clientConfig;
    EXPECT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_FALSE(clientConfig.IsConfigured("ubsio.mem.size_in_gbb"));
    std::remove(filePath.c_str());
}

// 场景：共用配置文件中对端组件的键名拼写错误（dram.szie），由 MetaService 读取。
// 预期：统一登记后该键不再是“对端前缀内未知项”，MetaService 与 LocalService 均加载失败。
TEST_F(TestMmcConfiguration, SharedConfigRejectsPeerKeyTypo)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.local_service.dram.szie=1GB\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    EXPECT_FALSE(metaConfig.LoadFromFile(filePath));
    ClientConfig clientConfig;
    EXPECT_FALSE(clientConfig.LoadFromFile(filePath));
    std::remove(filePath.c_str());
}

// 场景：共用配置文件中对端组件的配置项取值类型错误。
// 预期：LocalService 的布尔项在 MetaService 侧、MetaService 的布尔项在 LocalService 侧，均加载失败。
TEST_F(TestMmcConfiguration, SharedConfigRejectsPeerKeyWrongType)
{
    const std::string badLocal = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.local_service.storage.enabled=maybe\n";
    const std::string localPath = WriteSharedConfigFile(badLocal);
    ASSERT_FALSE(localPath.empty());
    MetaServiceConfig metaConfig;
    EXPECT_FALSE(metaConfig.LoadFromFile(localPath));
    std::remove(localPath.c_str());

    const std::string badMeta = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.meta.ha.enable=maybe\n";
    const std::string metaPath = WriteSharedConfigFile(badMeta);
    ASSERT_FALSE(metaPath.empty());
    ClientConfig clientConfig;
    EXPECT_FALSE(clientConfig.LoadFromFile(metaPath));
    std::remove(metaPath.c_str());
}

// 场景：共用配置文件中 MetaService 配置项取值超出合法范围（evict_threshold_high 上限 99，文件中写 999）。
// 预期：类型合法可加载成功，但 ValidateConf 在该项原本的宿主进程与对端进程都报出范围错误。
TEST_F(TestMmcConfiguration, SharedConfigValidatesPeerKeyRange)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.evict_threshold_high=999\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_FALSE(metaConfig.ValidateConf().empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_FALSE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：共用配置文件中出现对端组件专属的合法键（MetaService 的 net_pool_base、LocalService 的 storage.size）。
// 预期：两个进程都能加载成功并登记这些键（不会因未登记被判为无效键）；MetaService 侧 net_pool_base 能生效。
TEST_F(TestMmcConfiguration, SharedConfigAcceptsPeerOnlyKeys)
{
    const std::string content = std::string(SHARED_CONFIG_CONTENT) + "ock.mmc.meta_service.net_pool_base=32\n"
                                                                     "ock.mmc.local_service.storage.size=1GB\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_TRUE(metaConfig.IsConfigured("ock.mmc.local_service.storage.size"));
    mmc_meta_service_config_t metaServiceConfig{};
    metaConfig.GetMetaServiceConfig(metaServiceConfig);
    EXPECT_EQ(metaServiceConfig.netPoolBase, 32U);
    EXPECT_TRUE(metaConfig.ValidateConf().empty());

    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_TRUE(clientConfig.IsConfigured("ock.mmc.meta_service.net_pool_base"));
    EXPECT_TRUE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：仅包含 MetaService 配置项的独立配置文件（旧部署方式），不包含 LocalService 的必填项。
// 预期：MetaService 正常加载；LocalService 因缺少必填项（protocol/dram.size）加载失败，
//       说明对端组件的必填要求没有被传递到本进程。
TEST_F(TestMmcConfiguration, StandaloneMetaOnlyConfigKeepsMustKeysPerComponent)
{
    const char *metaOnlyContent = "ock.mmc.meta_service_url=tcp://127.0.0.1:5000\n"
                                  "ock.mmc.meta_service.config_store_url=tcp://127.0.0.1:6000\n"
                                  "ock.mmc.meta_service.metrics_url=http://127.0.0.1:8000\n"
                                  "ock.mmc.log_level=info\n";
    const std::string filePath = WriteSharedConfigFile(metaOnlyContent);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    EXPECT_TRUE(metaConfig.LoadFromFile(filePath));
    ClientConfig clientConfig;
    EXPECT_FALSE(clientConfig.LoadFromFile(filePath));
    std::remove(filePath.c_str());
}

namespace {
constexpr uint64_t ONE_TB_BYTES = 1024UL * ONE_GB_BYTES;
constexpr uint64_t SIX_HUNDRED_GB_BYTES = 600UL * ONE_GB_BYTES;

// 分离部署共用的配置文件：dram.size 写独立 LocalService 的真实容量，推理进程靠环境变量覆盖为 0
const char *STANDALONE_CONFIG_CONTENT = "ock.mmc.meta_service_url=tcp://127.0.0.1:5000\n"
                                        "ock.mmc.meta_service.config_store_url=tcp://127.0.0.1:6000\n"
                                        "ock.mmc.meta_service.metrics_url=http://127.0.0.1:8000\n"
                                        "ock.mmc.log_level=info\n"
                                        "ock.mmc.local_service.config_store_url=tcp://127.0.0.1:6000\n"
                                        "ock.mmc.local_service.protocol=device_sdma\n"
                                        "ock.mmc.local_service.dram.size=600GB\n"
                                        "ock.mmc.local_service.max.dram.size=1024GB\n";
} // namespace

// 场景：分离部署共用一份配置文件，文件里 dram.size 为独立 LocalService 的 600GB，
// 推理进程通过 MMC_LOCAL_SERVICE_DRAM_SIZE=0 覆盖自身配置。
// 预期：环境变量优先于配置文件，localDRAMSize 被覆盖为 0，localMaxDRAMSize 仍为文件中的 1024GB。
TEST_F(TestMmcConfiguration, ClientConfigDramSizeEnvOverridesConfigFile)
{
    const std::string filePath = WriteSharedConfigFile(STANDALONE_CONFIG_CONTENT);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    setenv("MMC_LOCAL_SERVICE_DRAM_SIZE", "0", 1);
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, 0UL);
    EXPECT_EQ(serviceConfig.localMaxDRAMSize, ONE_TB_BYTES);
    unsetenv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    std::remove(filePath.c_str());
}

// 场景：未设置 MMC_LOCAL_SERVICE_DRAM_SIZE（原三文件/双文件部署方式）。
// 预期：dram.size 完全取配置文件值 600GB，行为与改动前一致。
TEST_F(TestMmcConfiguration, ClientConfigDramSizeKeepsConfigFileValueWithoutEnv)
{
    unsetenv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    const std::string filePath = WriteSharedConfigFile(STANDALONE_CONFIG_CONTENT);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, SIX_HUNDRED_GB_BYTES);
    EXPECT_EQ(serviceConfig.localMaxDRAMSize, ONE_TB_BYTES);
    std::remove(filePath.c_str());
}

// 场景：MMC_LOCAL_SERVICE_DRAM_SIZE 配置了非法值。
// 预期：不覆盖 dram.size，保留配置文件中的 600GB，加载与初始化均不中断。
TEST_F(TestMmcConfiguration, ClientConfigDramSizeIgnoresInvalidEnv)
{
    const std::string filePath = WriteSharedConfigFile(STANDALONE_CONFIG_CONTENT);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    setenv("MMC_LOCAL_SERVICE_DRAM_SIZE", "not-a-size", 1);
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, SIX_HUNDRED_GB_BYTES);
    unsetenv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    std::remove(filePath.c_str());
}

// 场景：启用 SSD 的分离部署共用一份配置文件，推理进程用 MMC_LOCAL_SERVICE_DRAM_SIZE=0 覆盖内存贡献，
// 文件中的 storage.enabled 仍为 true（为独立 LocalService 打开）。
// 预期：推理进程的 SSD 开关被收敛为 false，且本地服务配置校验通过，进程可正常启动。
TEST_F(TestMmcConfiguration, ClientConfigZeroDramEnvDisablesStorage)
{
    const std::string content = std::string(STANDALONE_CONFIG_CONTENT) + "ock.mmc.local_service.storage.enabled=true\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    setenv("MMC_LOCAL_SERVICE_DRAM_SIZE", "0", 1);
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, 0UL);
    EXPECT_FALSE(serviceConfig.storageEnabled);
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_OK);
    unsetenv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    std::remove(filePath.c_str());
}

// 场景：未设置 MMC_LOCAL_SERVICE_DRAM_SIZE，文件中 dram.size 非 0 且开启 SSD。
// 预期：storage.enabled 保持配置文件中的 true，本地服务配置校验通过。
TEST_F(TestMmcConfiguration, ClientConfigNonzeroDramKeepsStorageEnabled)
{
    unsetenv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    const std::string content = std::string(STANDALONE_CONFIG_CONTENT) + "ock.mmc.local_service.storage.enabled=true\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, SIX_HUNDRED_GB_BYTES);
    EXPECT_TRUE(serviceConfig.storageEnabled);
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_OK);
    std::remove(filePath.c_str());
}

// 场景：配置文件里直接写 dram.size=0 且开启 SSD，未设置覆盖用的环境变量。
// 预期：不触发环境变量收敛逻辑，保持非法组合并在校验阶段返回 MMC_INVALID_PARAM（存量语义不变）。
TEST_F(TestMmcConfiguration, ClientConfigZeroDramInFileKeepsStorageAndFailsValidation)
{
    unsetenv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    const std::string content = "ock.mmc.meta_service_url=tcp://127.0.0.1:5000\n"
                                "ock.mmc.local_service.protocol=device_sdma\n"
                                "ock.mmc.local_service.dram.size=0\n"
                                "ock.mmc.local_service.max.dram.size=1024GB\n"
                                "ock.mmc.local_service.storage.enabled=true\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    mmc_local_service_config_t serviceConfig{};
    clientConfig.GetLocalServiceConfig(serviceConfig);
    EXPECT_EQ(serviceConfig.localDRAMSize, 0UL);
    EXPECT_TRUE(serviceConfig.storageEnabled);
    EXPECT_EQ(ClientConfig::ValidateLocalServiceConfig(serviceConfig), MMC_INVALID_PARAM);
    std::remove(filePath.c_str());
}

// 场景：共用一份配置文件时，热加载流程需要拿到“属于对端组件”的忽略前缀。
// 预期：MetaServiceConfig 暴露 local_service 前缀，ClientConfig 暴露 meta 与 zmq 前缀。
TEST_F(TestMmcConfiguration, ExposesIgnoredConfPrefixes)
{
    const std::string filePath = WriteSharedConfigFile(SHARED_CONFIG_CONTENT);
    ASSERT_FALSE(filePath.empty());

    auto hasPrefix = [](const std::vector<std::string> &prefixes, const std::string &target) {
        for (const auto &prefix : prefixes) {
            if (prefix == target) {
                return true;
            }
        }
        return false;
    };

    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_TRUE(hasPrefix(metaConfig.GetIgnoredConfPrefixes(), "ock.mmc.local_service."));

    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_TRUE(hasPrefix(clientConfig.GetIgnoredConfPrefixes(), "ock.mmc.zmq."));

    std::remove(filePath.c_str());
}

// 场景：MetaService 配置文件省略可选键 ock.mmc.meta_service_url。
// 预期：LoadFromFile 返回 true，读取到默认地址 tcp://127.0.0.1:5000，ValidateConf 通过（仅打印回环告警）。
TEST_F(TestMmcConfiguration, MetaConfigMissingMetaServiceUrlUsesDefault)
{
    const std::string filePath = WriteSharedConfigFile("ock.mmc.log_level=info\n");
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_EQ(metaConfig.GetString(ConfConstant::OCK_MMC_META_SERVICE_URL), "tcp://127.0.0.1:5000");
    EXPECT_TRUE(metaConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：LocalService/Client 配置文件省略可选键 ock.mmc.meta_service_url。
// 预期：LoadFromFile 返回 true（本组件的必填项 protocol、dram.size 已配置），ValidateConf 通过。
TEST_F(TestMmcConfiguration, ClientConfigMissingMetaServiceUrlUsesDefault)
{
    const std::string filePath = WriteSharedConfigFile("ock.mmc.local_service.protocol=host_rdma\n"
                                                       "ock.mmc.local_service.dram.size=1GB\n");
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_EQ(clientConfig.GetString(ConfConstant::OCK_MMC_META_SERVICE_URL), "tcp://127.0.0.1:5000");
    EXPECT_TRUE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：meta_service_url 已配置但缺少 <scheme>:// 前缀（键存在，值格式非法）。
// 预期：加载阶段通过（键可选，不做存在性要求），ValidateConf 返回格式错误。
TEST_F(TestMmcConfiguration, MetaServiceUrlInvalidFormatFailsValidation)
{
    const std::string content = "ock.mmc.meta_service_url=127.0.0.1:5000\n"
                                "ock.mmc.log_level=info\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_FALSE(metaConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：meta_service_url 在文件中写为空值（键存在但值为空）。
// 预期：加载阶段通过，ValidateConf 返回取值错误，显式配置的地址项不允许留空。
TEST_F(TestMmcConfiguration, MetaServiceUrlEmptyValueFailsValidation)
{
    const std::string content = "ock.mmc.meta_service_url=\n"
                                "ock.mmc.local_service.protocol=host_rdma\n"
                                "ock.mmc.local_service.dram.size=1GB\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_FALSE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：meta_service_url 的端口小于校验下限（1025）。
// 预期：加载阶段通过，ValidateConf 返回端口越界错误。
TEST_F(TestMmcConfiguration, MetaServiceUrlPortOutOfRangeFailsValidation)
{
    const std::string content = "ock.mmc.meta_service_url=tcp://127.0.0.1:80\n"
                                "ock.mmc.log_level=info\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_FALSE(metaConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// 场景：meta_service_url 使用合法地址（含域名形式）时不应被新增校验误伤。
// 预期：加载与 ValidateConf 均通过。
TEST_F(TestMmcConfiguration, MetaServiceUrlValidDomainPassesValidation)
{
    const std::string content = "ock.mmc.meta_service_url=tcp://localhost:5000\n"
                                "ock.mmc.log_level=info\n"
                                "ock.mmc.local_service.protocol=host_rdma\n"
                                "ock.mmc.local_service.dram.size=1GB\n";
    const std::string filePath = WriteSharedConfigFile(content);
    ASSERT_FALSE(filePath.empty());
    MetaServiceConfig metaConfig;
    ASSERT_TRUE(metaConfig.LoadFromFile(filePath));
    EXPECT_TRUE(metaConfig.ValidateConf().empty());
    ClientConfig clientConfig;
    ASSERT_TRUE(clientConfig.LoadFromFile(filePath));
    EXPECT_TRUE(clientConfig.ValidateConf().empty());
    std::remove(filePath.c_str());
}

// SimplePerRankCounter 覆盖递增/递减/查询分支
TEST_F(TestMmcConfiguration, SimplePerRankCounterIncrementDecrementBranches)
{
    SimplePerRankCounter counter;
    constexpr uint32_t validRank = 3;
    constexpr uint32_t invalidRank = UINT32_MAX;
    counter.Increment(validRank);
    counter.Increment(validRank, 5);
    counter.Decrement(validRank, 2);
    counter.Increment(invalidRank); // 被忽略
    counter.Decrement(invalidRank); // 被忽略
    const auto rankMap = counter.GetRankMap();
    EXPECT_EQ(rankMap.at(validRank), 4U); // 1 + 5 - 2
}
