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

#pragma once

#include <algorithm>
#include <map>
#include <utility>
#include <vector>
#include <cctype>
#include <cstdint>

#include "mmc_lock.h"
#include "mmc_ref.h"
#include "mmc_config_validator.h"
#include "mmc_config_convertor.h"
#include "mmc_config_const.h"
#include "mmc_def.h"
#include "mmc_logger.h"
#include "mmc_types.h"
#include "mmc_last_error.h"
#include "common/mmc_smem_bm_helper.h"
#include "smem_bm_def.h"

#ifndef SMEM_BM_FLAG_DRAM_BEST_EFFORT
#define SMEM_BM_FLAG_DRAM_BEST_EFFORT (1U << 10)
#endif

#include "mmc.h"
#include "common/mmc_functions.h"
#include "common/mmc_ip_validator.h"

namespace ock {
namespace mmc {
constexpr uint32_t CONF_MUST = 1;
constexpr uint32_t CONF_SENSITIVE = (1U << 1);
constexpr uint64_t DRAM_SIZE_ALIGNMENT = 2097152; // 2MB
constexpr uint64_t HBM_SIZE_ALIGNMENT = 2097152;  // 2MB

const std::string BOOL_ENUM_STR = "false||true";
const std::string LOG_LEVEL_ENUM_STR = "debug||info||warn||error";
const std::string META_LRU_TYPE_ENUM_STR = "lru||sharded_lru";
const std::string LOG_OUTPUT_TARGET_ENUM_STR = "screen||file||both";
constexpr int32_t LOG_OUTPUT_TARGET_SCREEN = 0;
constexpr int32_t LOG_OUTPUT_TARGET_FILE = 1;
constexpr int32_t LOG_OUTPUT_TARGET_BOTH = 2;
const std::string LOCAL_SERVER_PROTOCAL_ENUM_STR =
    "host_rdma||host_urma||host_tcp||device_rdma||device_urma||device_sdma||host_shm";
const std::string LOCAL_SERVER_ROLE_ENUM_STR = "writer||memory";
const std::string LOCAL_DEPLOYMENT_MODE_ENUM_STR = "in_process||standalone";
const std::string ALLOC_STRATEGY_ENUM_STR = "random||arrange||local_first";

// 定义单位与字节的转换关系
enum class MemUnit { B, KB, MB, GB, TB, UNKNOWN };

enum class ConfValueType {
    VINT = 0,
    VFLOAT = 1,
    VSTRING = 2,
    VBOOL = 3,
    VUINT64 = 4,
};

void StringToUpper(std::string &str);

class KVParser;
class Configuration;
using ConfigurationPtr = MmcRef<Configuration>;

class Configuration : public MmcReferable {
public:
    Configuration() = default;
    ~Configuration() override;

    // forbid copy operation
    Configuration(const Configuration &) = delete;
    Configuration &operator=(const Configuration &) = delete;

    // forbid move operation
    Configuration(const Configuration &&) = delete;
    Configuration &operator=(const Configuration &&) = delete;

    bool Setup(const local_config *config);
    bool LoadFromFile(const std::string &filePath);

    static uint64_t ParseMemSize(const std::string &memStr);
    static MemUnit ParseMemUnit(const std::string &unit);

    int32_t GetInt(const std::pair<const char *, int32_t> &item);
    float GetFloat(const std::pair<const char *, float> &item);
    std::string GetString(const std::pair<const char *, const char *> &item);
    bool GetBool(const std::pair<const char *, bool> &item);
    uint64_t GetUInt64(const std::pair<const char *, uint64_t> &item);
    uint64_t GetUInt64(const char *key, uint64_t defaultValue);

    void Set(const std::string &key, int32_t value);
    void Set(const std::string &key, float value);
    void Set(const std::string &key, const std::string &value);
    void Set(const std::string &key, bool value);
    void Set(const std::string &key, uint64_t value);

    bool SetWithTypeAutoConvert(const std::string &key, const std::string &value);

    template<typename T>
    bool SetWithTypeAutoConvert(const std::string &key, const T &value);

    void AddIntConf(const std::pair<std::string, int> &pair, const ValidatorPtr &validator = nullptr,
                    uint32_t flag = CONF_MUST);
    void AddStrConf(const std::pair<std::string, std::string> &pair, const ValidatorPtr &validator = nullptr,
                    uint32_t flag = CONF_MUST);
    void AddBoolConf(const std::pair<std::string, bool> &pair, const ValidatorPtr &validator = nullptr,
                     uint32_t flag = CONF_MUST);
    void AddUInt64Conf(const std::pair<std::string, uint64_t> &pair, const ValidatorPtr &validator = nullptr,
                       uint32_t flag = CONF_MUST);
    void AddConverter(const std::string &key, const ConverterPtr &converter);
    void AddPathConf(const std::pair<std::string, std::string> &pair, const ValidatorPtr &validator = nullptr,
                     uint32_t flag = CONF_MUST);
    // 登记属于对端组件、本进程不使用的配置项前缀。融合部署时 MetaService 与 LocalService 共用一份配置文件，
    // 该前缀仅用于热加载跳过对端键，避免把它们误报为“不能热加载”。
    void AddIgnoredConfPrefix(const std::string &prefix);
    std::vector<std::string> ValidateConf();

    // 该 key 是否被显式设置过（配置文件或 python setup 都会写进 mAllItems；默认值不会）
    bool IsConfigured(const std::string &key) const
    {
        return mAllItems.find(key) != mAllItems.end();
    }
    void GetAccTlsConfig(mmc_tls_config &tlsConfig);
    void GetHcomTlsConfig(mmc_tls_config &tlsConfig);
    void GetConfigStoreTlsConfig(mmc_tls_config &tlsConfig);
    void GetMetricsTlsConfig(mmc_tls_config &tlsConfig);

    static int ValidateTLSConfig(const mmc_tls_config &tlsConfig);

    const std::string GetBinDir();
    const std::string GetLogPath(const std::string &logPath);
    static int ValidateLogPathConfig(const std::string &logPath);

    bool Initialized() const
    {
        return mInitialized;
    }
    const std::map<std::string, std::string> &GetAllItems() const
    {
        return mAllItems;
    }
    static std::string ResolveUrlField(const std::string &field, const std::string &fieldName = "");

    bool IsSensitiveConf(const std::string &key) const;

    // 共用一份配置文件时，配置项已由两个进程统一登记并校验；该前缀列表仅用于热加载流程，
    // 跳过属于对端组件的键，避免把它们误报为“不能热加载”。
    const std::vector<std::string> &GetIgnoredConfPrefixes() const
    {
        return mIgnoredConfPrefixes;
    }

protected:
    // 单份配置文件同时承载 MetaService 与 LocalService 的配置项。两个进程都登记两套配置项，
    // 这样无论哪一侧写错键名、类型还是取值，都会在加载/校验阶段被发现；owner 只决定本组件的
    // 必填项，避免独立配置文件方式被对端的必填项误伤。
    void RegisterCommonConfs();
    void RegisterMetaServiceConfs(bool owner);
    void RegisterLocalServiceConfs(bool owner);

    static uint32_t MustFlag(bool owner)
    {
        return owner ? CONF_MUST : 0U;
    }

    // 登记完全由第三方组件（如 ubsio）解析的配置项前缀：加载时放行，但不登记、不校验。
    void AddExternalConfPrefix(const std::string &prefix);

private:
    bool ApplyClientSettings(const local_config &config);

    bool ApplyTlsSettings(const local_config &config);
    void LogLoadedSettings(KVParser &kvParser, uint32_t size);
    bool SetNumericValue(ConfValueType valueType, const std::string &key, const std::string &value);
    void RegisterEvictionConfs();
    void RegisterKvEventConfs();
    void RegisterMetricsTlsConfs();
    void RegisterHcomTlsConfs();

    bool SetWithStrAutoConvert(const std::string &key, const std::string &value);

    bool IsExternalConf(const std::string &key) const;

    // 多机部署漏配 meta_service_url 时会静默使用默认回环地址，加载成功后打印告警提示显式配置
    void WarnIfMetaServiceUrlLoopback();

    void SetValidator(const std::string &key, const ValidatorPtr &validator, uint32_t flag);

    template<class T>
    static void AddValidateError(const ValidatorPtr &validator, std::vector<std::string> &errors, const T &iter)
    {
        if (validator == nullptr) {
            errors.push_back("Failed to validate <" + iter->first + ">, validator is NULL");
            return;
        }
        if (!(validator->Validate(iter->second))) {
            errors.push_back(validator->ErrorMessage());
        }
    }
    void ValidateOneType(const std::string &key, const ValidatorPtr &validator, std::vector<std::string> &errors,
                         ConfValueType &vType);

    void ValidateItem(const std::string &itemKey, std::vector<std::string> &errors);

    void LoadConfigurations();

    void ResolveAllUrlDomains();

    virtual void LoadDefault() {}

    // 加载完成、URL 解析之前的归一化钩子：用于把互为别名的配置键收敛到统一来源。
    virtual void NormalizeConfs() {}

    // 加载完成后实际生效的配置存储地址，仅用于加载日志排查。
    // MetaService 以 meta_service.config_store_url 为准；LocalService/Client 以归一化后的 local 键为准。
    virtual std::string GetEffectiveConfigStoreUrl()
    {
        return GetString(ConfConstant::OCK_MMC_META_SERVICE_CONFIG_STORE_URL);
    }

    std::string mConfigPath;

    std::map<std::string, int32_t> mIntItems;
    std::map<std::string, float> mFloatItems;
    std::map<std::string, std::string> mStrItems;
    std::map<std::string, bool> mBoolItems;
    std::map<std::string, uint64_t> mUInt64Items;
    std::map<std::string, std::string> mAllItems;

    std::map<std::string, ConfValueType> mValueTypes;
    std::map<std::string, ValidatorPtr> mValueValidator;
    std::map<std::string, ConverterPtr> mValueConverter;

    std::vector<std::pair<std::string, std::string>> mServiceList;
    std::vector<std::string> mMustKeys;
    std::vector<std::string> mSensitiveConfs;
    std::vector<std::string> mLoadDefaultErrors;

    std::vector<std::string> mPathConfs;
    std::vector<std::string> mExceptPrintConfs;
    std::vector<std::string> mInvalidSetConfs;
    std::vector<std::string> mIgnoredConfPrefixes;
    std::vector<std::string> mExternalConfPrefixes;

    bool mInitialized = false;
    Lock mLock;
};

class MetaServiceConfig final : public Configuration {
public:
    void LoadDefault() override
    {
        // 单份配置文件同时包含 MetaService 与 LocalService 的配置项：两套都登记并校验，
        // 只有 MetaService 自己的配置项参与必填校验（当前没有必填项）。
        RegisterCommonConfs();
        RegisterMetaServiceConfs(true);
        RegisterLocalServiceConfs(false);

        // 热加载时仍需跳过属于对端组件的配置项，避免误报“不能热加载”
        AddIgnoredConfPrefix("ock.mmc.local_service.");
        AddIgnoredConfPrefix("ock.mmc.client.");
        AddIgnoredConfPrefix("ubsio.");
    }

    void GetMetaServiceConfig(mmc_meta_service_config_t &config);

private:
    void ReadMetaCacheOptions(mmc_meta_service_config_t &config);
};

class ClientConfig final : public Configuration {
public:
    void LoadDefault() override
    {
        // 单份配置文件同时包含 MetaService 与 LocalService 的配置项：两套都登记并校验，
        // 只有 LocalService/Client 自己的配置项参与必填校验。
        RegisterCommonConfs();
        RegisterMetaServiceConfs(false);
        RegisterLocalServiceConfs(true);

        // 热加载时仍需跳过属于对端组件的配置项，避免误报“不能热加载”
        AddIgnoredConfPrefix("ock.mmc.meta.");
        AddIgnoredConfPrefix("ock.mmc.meta_service.metrics");
        AddIgnoredConfPrefix("ock.mmc.meta_service.lru_");
        AddIgnoredConfPrefix("ock.mmc.meta_service.alloc.");
        AddIgnoredConfPrefix("ock.mmc.meta_service.net_pool_base");
        AddIgnoredConfPrefix("ock.mmc.evict");
        AddIgnoredConfPrefix("ock.mmc.defrag_");
        AddIgnoredConfPrefix("ock.mmc.log_path");
        AddIgnoredConfPrefix("ock.mmc.log_rotation_");
        AddIgnoredConfPrefix("ock.mmc.log_output_target");
        AddIgnoredConfPrefix("ock.mmc.metrics.");
        AddIgnoredConfPrefix("ock.mmc.kv_events.");
        AddIgnoredConfPrefix("ock.mmc.zmq.");
        AddIgnoredConfPrefix("ock.mmc.storage.");
        AddIgnoredConfPrefix("ock.mmc.alloc_strategy");
        AddIgnoredConfPrefix("ubsio.");
    }

    // 两个 config_store_url 键指向同一个配置存储：显式配置了 meta_service.config_store_url 时以它为准，
    // 同步给本地服务读取的 local_service.config_store_url；未配置时（旧模板或 C/Python Setup 路径）
    // 保留 local_service.config_store_url 原值，保证存量调用方行为不变。
    void NormalizeConfs() override
    {
        if (!IsConfigured(ConfConstant::OCK_MMC_META_SERVICE_CONFIG_STORE_URL.first)) {
            return;
        }
        const std::string metaStoreUrl = GetString(ConfConstant::OCK_MMC_META_SERVICE_CONFIG_STORE_URL);
        if (IsConfigured(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT.first) &&
            GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT) != metaStoreUrl) {
            MMC_LOG_WARN("both config_store_url keys are set but differ, use "
                         << ConfConstant::OCK_MMC_META_SERVICE_CONFIG_STORE_URL.first << "=" << metaStoreUrl
                         << ", ignore " << ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT.first);
        }
        Set(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT.first, metaStoreUrl);
    }

    // 归一化后 local 键已经是实际生效值（meta 键未配置时保留文件原值）。
    std::string GetEffectiveConfigStoreUrl() override
    {
        return GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT);
    }

    void GetLocalServiceConfig(mmc_local_service_config_t &config);

    void GetClientConfig(mmc_client_config_t &config)
    {
        SafeCopy(GetString(ConfConstant::OCK_MMC_META_SERVICE_URL), config.discoveryURL, DISCOVERY_URL_SIZE);

        config.rpcRetryTimeOut = static_cast<uint32_t>(GetInt(ConfConstant::OKC_MMC_CLIENT_RETRY_MILLISECONDS));
        config.timeOut = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_CLIENT_TIMEOUT_SECONDS));
        config.readThreadPoolNum = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE));
        config.aggregateIO = GetBool(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_IO);
        config.aggregateNum = GetInt(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_NUM);
        config.writeThreadPoolNum = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE));
        config.batchChunkSize =
            GetUInt64(ConfConstant::OCK_MMC_CLIENT_BATCH_CHUNK_SIZE.first, DEFAULT_BATCH_CHUNK_SIZE);
        config.batchChunkCount = GetInt(ConfConstant::OCK_MMC_CLIENT_BATCH_CHUNK_COUNT);
        std::string logLevelStr = GetString(ConfConstant::OCK_MMC_LOG_LEVEL);
        StringToUpper(logLevelStr);
        config.logLevel = MmcOutLogger::Instance().GetLogLevel(logLevelStr);
        GetAccTlsConfig(config.tlsConfig);
        SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_PROTOCOL), config.dataOpType, PROTOCOL_SIZE);
        SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT), config.configStoreURL, DISCOVERY_URL_SIZE);
        GetConfigStoreTlsConfig(config.configStoreTlsConfig);
        config.worldSize = static_cast<uint32_t>(GetInt(ConfConstant::OKC_MMC_LOCAL_SERVICE_WORLD_SIZE));
        // 格式校验：非空且 scheme 既非 etcd:// 也非 tcp:// 时显式告警，避免静默落入非 etcd
        // 分支直连静态地址（那会把“连不上 etcd”伪装成“连不上 MetaService”，难以区分）。
        const std::string storeUrl(config.configStoreURL);
        if (!storeUrl.empty() && storeUrl.find("etcd://") != 0 && storeUrl.find("tcp://") != 0) {
            MMC_LOG_WARN("unexpected config_store_url scheme, value: " << storeUrl
                                                                       << "; expected etcd:// or tcp://, the etcd HA "
                                                                          "client-only discovery will be skipped");
        }
    }

    // hcom 的实际侦听端口 = ock.mmc.local_service.hcom_url 里的端口 + local_rank（rank ∈ [0, world_size-1]），
    // 由 memfabric 侧派生。基准端口过大只会在运行期才报错，这里在配置期提前拦截。
    static Result ValidateHcomDerivedPort(const mmc_local_service_config_t &config);

    static uint64_t ResolveMemoryAlignment(bool standalone, const std::string &protocol);
    static Result AlignAndValidateMemorySizes(mmc_local_service_config_t &config, uint64_t alignment);
    static Result ValidateLocalServiceConfig(mmc_local_service_config_t &config);

private:
    void ReadLocalMemoryOptions(mmc_local_service_config_t &config);
};

} // namespace mmc
} // namespace ock
