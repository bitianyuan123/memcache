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

#include "mmc_configuration.h"

#include <iostream>
#include <limits>
#include <string>
#include <type_traits>
#include <mmc_functions.h>

#include "mmc_kv_parser.h"

namespace ock {
namespace mmc {

static constexpr int MAX_CONF_ITEM_COUNT = 100;

void StringToUpper(std::string &str)
{
    for (char &c : str) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
}

Configuration::~Configuration()
{
    for (auto validator : mValueValidator) {
        validator.second.Set(nullptr);
    }
    for (auto converter : mValueConverter) {
        converter.second.Set(nullptr);
    }
    mValueValidator.clear();
    mValueConverter.clear();
}

bool Configuration::ApplyTlsSettings(const local_config &config)
{
    bool res = true;
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_ENABLE.first, config.tls_enable);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_CA_PATH.first, config.tls_ca_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_CRL_PATH.first, config.tls_ca_crl_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_CERT_PATH.first, config.tls_cert_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_KEY_PATH.first, config.tls_key_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_KEY_PASS_PATH.first, config.tls_key_pass_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_PACKAGE_PATH.first, config.tls_package_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_TLS_DECRYPTER_PATH.first, config.tls_decrypter_path);

    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_ENABLE.first, config.config_store_tls_enable);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_CA_PATH.first, config.config_store_tls_ca_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_CRL_PATH.first, config.config_store_tls_ca_crl_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_CERT_PATH.first, config.config_store_tls_cert_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_KEY_PATH.first, config.config_store_tls_key_path);
    res &=
        SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_KEY_PASS_PATH.first, config.config_store_tls_key_pass_path);
    res &=
        SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_PACKAGE_PATH.first, config.config_store_tls_package_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CS_TLS_DECRYPTER_PATH.first,
                                  config.config_store_tls_decrypter_path);

    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_ENABLE.first, config.hcom_tls_enable);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_CA_PATH.first, config.hcom_tls_ca_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_CRL_PATH.first, config.hcom_tls_ca_crl_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_CERT_PATH.first, config.hcom_tls_cert_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_KEY_PATH.first, config.hcom_tls_key_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_KEY_PASS_PATH.first, config.hcom_tls_key_pass_path);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_HCOM_TLS_DECRYPTER_PATH.first, config.hcom_tls_decrypter_path);
    return res;
}

bool Configuration::ApplyClientSettings(const local_config &config)
{
    bool res = true;
    res &=
        SetWithTypeAutoConvert(ConfConstant::OKC_MMC_CLIENT_RETRY_MILLISECONDS.first, config.client_retry_milliseconds);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CLIENT_TIMEOUT_SECONDS.first, config.client_timeout_seconds);
    res &=
        SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE.first, config.read_thread_pool_size);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE.first,
                                  config.write_thread_pool_size);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_IO.first, config.aggregate_io);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_CLIENT_AGGREGATE_NUM.first, config.aggregate_num);
    return res;
}

bool Configuration::Setup(const local_config *config)
{
    if (config == nullptr) {
        MMC_LOG_ERROR("config is nullptr");
        return false;
    }
    if (config->config_path[0] != '\0') {
        MMC_LOG_TRACE("Try to load config from file " << config->config_path);
        return LoadFromFile(config->config_path);
    }

    MMC_LOG_TRACE("Try to setup config");
    LoadConfigurations();
    if (!Initialized()) {
        return false;
    }

    bool res{true};
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_META_SERVICE_URL.first, config->meta_service_url);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT.first, config->config_store_url);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_BACKEND_ID.first, config->backend_id);
    const std::string nodeLabel(config->node_label, strnlen(config->node_label, sizeof(config->node_label)));
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_NODE_LABEL.first, nodeLabel);
    const std::string deploymentMode(config->deployment_mode,
                                     strnlen(config->deployment_mode, sizeof(config->deployment_mode)));
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_LOCAL_SERVICE_DEPLOYMENT_MODE.first, deploymentMode);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_LOG_LEVEL.first, config->log_level);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_WORLD_SIZE.first, config->world_size);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_PROTOCOL.first, config->protocol);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_HCOM_URL.first, config->hcom_url);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_DRAM_SIZE.first, config->dram_size);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_HBM_SIZE.first, config->hbm_size);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_DRAM_SIZE.first, config->max_dram_size);
    res &= SetWithTypeAutoConvert(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_HBM_SIZE.first, config->max_hbm_size);
    res &= ApplyClientSettings(*config);

    res &= ApplyTlsSettings(*config);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_DYNAMIC_CONFIG_ENABLE.first, config->dynamic_config_enable);
    res &= SetWithTypeAutoConvert(ConfConstant::OCK_MMC_DYNAMIC_CONFIG_INTERVAL.first, config->dynamic_config_interval);
    if (res) {
        NormalizeConfs();
        ResolveAllUrlDomains();
        WarnIfMetaServiceUrlLoopback();
    }
    return res;
}

void Configuration::LogLoadedSettings(KVParser &kvParser, uint32_t size)
{
    MMC_LOG_INFO("Loaded " << size << " config items:");
    for (uint32_t i = 0; i < size; i++) {
        std::string key;
        std::string value;
        kvParser.GetI(i, key, value);
        // 对端组件的配置项已登记并校验，会正常打印（敏感项仍打码）；
        // 仅 ubsio.* 等第三方项既不解析也不打印，避免第三方密钥落日志
        if (IsExternalConf(key)) {
            continue;
        }
        if (IsSensitiveConf(key)) {
            value = "******";
        }
        MMC_LOG_INFO("  " << key << " = " << value);
    }
}

bool Configuration::LoadFromFile(const std::string &filePath)
{
    LoadConfigurations();
    if (!Initialized()) {
        return false;
    }
    auto *kvParser = new (std::nothrow) KVParser();
    if (kvParser == nullptr) {
        return false;
    }
    if (kvParser->FromFile(filePath) != MMC_OK) {
        SAFE_DELETE(kvParser);
        return false;
    }

    uint32_t size = kvParser->Size();
    if (size > MAX_CONF_ITEM_COUNT) {
        SAFE_DELETE(kvParser);
        return false;
    }
    for (uint32_t i = 0; i < size; i++) {
        std::string key;
        std::string value;
        kvParser->GetI(i, key, value);
        if (!SetWithTypeAutoConvert(key, value)) {
            SAFE_DELETE(kvParser);
            return false;
        }
    }

    if (!kvParser->CheckSet(mMustKeys)) {
        SAFE_DELETE(kvParser);
        return false;
    }

    LogLoadedSettings(*kvParser, size);

    SAFE_DELETE(kvParser);

    NormalizeConfs();
    ResolveAllUrlDomains();
    // 输出归一化后实际生效的配置存储地址，便于排查双键不一致场景
    MMC_LOG_INFO("effective config_store_url: " << GetEffectiveConfigStoreUrl());
    WarnIfMetaServiceUrlLoopback();
    return true;
}

void Configuration::WarnIfMetaServiceUrlLoopback()
{
    const std::string url = GetString(ConfConstant::OCK_MMC_META_SERVICE_URL);
    // 回环地址只在单机部署下有效；多机部署漏配会静默使用默认值，这里提前在启动日志中暴露
    if (url.find("127.0.0.1:") != std::string::npos || url.find("localhost:") != std::string::npos) {
        MMC_LOG_WARN(ConfConstant::OCK_MMC_META_SERVICE_URL.first
                     << " uses loopback address <" << url
                     << ">, configure a reachable address explicitly for multi-node deployment");
    }
}

int32_t Configuration::GetInt(const std::pair<const char *, int32_t> &item)
{
    GUARD(&mLock, mLock);
    const auto iter = mIntItems.find(item.first);
    if (iter != mIntItems.end()) {
        return iter->second;
    }
    return item.second;
}

float Configuration::GetFloat(const std::pair<const char *, float> &item)
{
    GUARD(&mLock, mLock);
    const auto iter = mFloatItems.find(item.first);
    if (iter != mFloatItems.end()) {
        return iter->second;
    }
    return item.second;
}

std::string Configuration::GetString(const std::pair<const char *, const char *> &item)
{
    GUARD(&mLock, mLock);
    const auto iter = mStrItems.find(item.first);
    if (iter != mStrItems.end()) {
        return iter->second;
    }
    return item.second;
}

bool Configuration::GetBool(const std::pair<const char *, bool> &item)
{
    GUARD(&mLock, mLock);
    const auto iter = mBoolItems.find(item.first);
    if (iter != mBoolItems.end()) {
        return iter->second;
    }
    return item.second;
}

uint64_t Configuration::GetUInt64(const std::pair<const char *, uint64_t> &item)
{
    GUARD(&mLock, mLock);
    const auto iter = mUInt64Items.find(item.first);
    if (iter != mUInt64Items.end()) {
        return iter->second;
    }
    return item.second;
}

uint64_t Configuration::GetUInt64(const char *key, uint64_t defaultValue)
{
    GUARD(&mLock, mLock);
    const auto iter = mUInt64Items.find(key);
    if (iter != mUInt64Items.end()) {
        return iter->second;
    }
    return defaultValue;
}

void Configuration::Set(const std::string &key, int32_t value)
{
    GUARD(&mLock, mLock);
    if (mIntItems.count(key) > 0) {
        mIntItems.at(key) = value;
    }
}

void Configuration::Set(const std::string &key, float value)
{
    GUARD(&mLock, mLock);
    if (mFloatItems.count(key) > 0) {
        mFloatItems.at(key) = value;
    }
}

void Configuration::Set(const std::string &key, const std::string &value)
{
    GUARD(&mLock, mLock);
    if (mStrItems.count(key) > 0) {
        mStrItems.at(key) = value;
    }
}

void Configuration::Set(const std::string &key, bool value)
{
    GUARD(&mLock, mLock);
    if (mBoolItems.count(key) > 0) {
        mBoolItems.at(key) = value;
    }
}

void Configuration::Set(const std::string &key, uint64_t value)
{
    GUARD(&mLock, mLock);
    if (mUInt64Items.count(key) > 0) {
        mUInt64Items.at(key) = value;
    }
}

template<typename T>
bool Configuration::SetWithTypeAutoConvert(const std::string &key, const T &value)
{
    std::string strValue;
    if constexpr (std::is_same_v<T, bool>) {
        strValue = value ? "true" : "false";
    } else if constexpr (std::is_same_v<T, std::string>) {
        strValue = value;
    } else if constexpr (std::is_same_v<T, const char *> || std::is_same_v<T, char *>) {
        strValue = (value == nullptr) ? "" : value;
    } else if constexpr (std::is_array_v<T> && std::is_same_v<std::remove_extent_t<T>, char>) {
        strValue = value;
    } else {
        strValue = std::to_string(value);
    }
    return SetWithTypeAutoConvert(key, strValue);
}

bool Configuration::SetNumericValue(ConfValueType valueType, const std::string &key, const std::string &value)
{
    if (valueType == ConfValueType::VINT) {
        long tmp = 0;
        if (!OckStol(value, tmp) || tmp > INT32_MAX || tmp < INT32_MIN) {
            std::cerr << "<" << key << "> was empty or in wrong type, it should be a int number." << std::endl;
            return false;
        }
        mIntItems[key] = static_cast<int32_t>(tmp);
    } else if (valueType == ConfValueType::VFLOAT) {
        float tmp = 0.0;
        if (!OckStof(value, tmp)) {
            std::cerr << "<" << key << "> was empty or in wrong type, it should be a float number." << std::endl;
            return false;
        }
        mFloatItems[key] = tmp;
    } else if (valueType == ConfValueType::VUINT64) {
        uint64_t tmp = 0;
        if (!OckStoULL(value, tmp)) {
            std::cerr << "<" << key << "> was empty or in wrong type, it should be a unsigned long long number."
                      << std::endl;
            return false;
        }
        mUInt64Items[key] = tmp;
    }
    return true;
}

bool Configuration::SetWithTypeAutoConvert(const std::string &key, const std::string &value)
{
    GUARD(&mLock, mLock);
    auto iter = mValueTypes.find(key);
    if (iter == mValueTypes.end()) {
        // ubsio.* 等第三方组件配置项由对应组件解析，本层放行
        if (IsExternalConf(key)) {
            return true;
        }
        std::cerr << "Invalid key <" << key << ">." << std::endl;
        return false;
    }
    auto iterIgnored = std::find(mInvalidSetConfs.begin(), mInvalidSetConfs.end(), key);
    if (iterIgnored != mInvalidSetConfs.end()) {
        std::cerr << "Invalid key <" << key << ">." << std::endl;
        return false;
    }
    // Keep the raw file value of every parsed item so callers can use the
    // initialized configuration as the fixed baseline for hot-reload checks.
    mAllItems[key] = value;
    ConfValueType valueType = iter->second;
    if (valueType == ConfValueType::VSTRING) {
        return mStrItems.count(key) == 0 || SetWithStrAutoConvert(key, value);
    }
    if (valueType != ConfValueType::VBOOL) {
        return SetNumericValue(valueType, key, value);
    }

    bool b = false;
    if (!IsBool(value, b)) {
        std::cerr << "<" << key << "> should represent a bool value." << std::endl;
        return false;
    }
    mBoolItems[key] = b;
    return true;
}

static bool IsMemorySizeKey(const std::string &key)
{
    return key == ConfConstant::OKC_MMC_LOCAL_SERVICE_DRAM_SIZE.first ||
           key == ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_DRAM_SIZE.first ||
           key == ConfConstant::OKC_MMC_LOCAL_SERVICE_HBM_SIZE.first ||
           key == ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_HBM_SIZE.first ||
           key == ConfConstant::OCK_MMC_CLIENT_BATCH_CHUNK_SIZE.first;
}

bool Configuration::SetWithStrAutoConvert(const std::string &key, const std::string &value)
{
    if (key == ConfConstant::OKC_MMC_LOCAL_SERVICE_NODE_LABEL.first && !IsValidNodeLabel(value)) {
        MMC_LOG_ERROR(key << ": " << NODE_LABEL_REQUIREMENT);
        return false;
    }
    std::string tempValue = value;
    if (IsMemorySizeKey(key)) {
        auto memSize = ParseMemSize(tempValue);
        if (memSize == UINT64_MAX) {
            std::cerr << "Memory size value (" << tempValue << ") is invalid." << std::endl
                      << "please check 'ock.mmc.local_service.dram.size' 'ock.mmc.local_service.hbm.size'" << std::endl;
            return false;
        }
        mUInt64Items.insert(std::make_pair(key, memSize));
    }
    if (find(mPathConfs.begin(), mPathConfs.end(), key) != mPathConfs.end() &&
        !GetRealPath(tempValue)) { // 简化路径为绝对路径
        std::cerr << "Simplify <" << key << "> to absolute path failed." << std::endl;
        return false;
    }
    mStrItems[key] = tempValue;
    return true;
}

bool Configuration::IsSensitiveConf(const std::string &key) const
{
    return std::find(mSensitiveConfs.begin(), mSensitiveConfs.end(), key) != mSensitiveConfs.end();
}

void Configuration::AddIgnoredConfPrefix(const std::string &prefix)
{
    if (prefix.empty()) {
        return;
    }
    mIgnoredConfPrefixes.push_back(prefix);
}

void Configuration::AddExternalConfPrefix(const std::string &prefix)
{
    if (prefix.empty()) {
        return;
    }
    mExternalConfPrefixes.push_back(prefix);
}

bool Configuration::IsExternalConf(const std::string &key) const
{
    for (const auto &prefix : mExternalConfPrefixes) {
        if (key.compare(0, prefix.size(), prefix) == 0) {
            return true;
        }
    }
    return false;
}

void Configuration::RegisterCommonConfs()
{
    using namespace ConfConstant;
    // 两个进程都要读取的基础配置项：MetaService 地址、日志级别、TLS 与动态配置
    // meta_service_url：MetaService 用作监听地址，LocalService/Client 用作连接地址。该键保持可选以兼容
    // 单机部署（默认 tcp://127.0.0.1:5000 可用）；一旦配置则不允许为空值。多机部署漏配时会使用回环地址，
    // 由 WarnIfMetaServiceUrlLoopback 在加载成功后打印告警。
    AddStrConf(
        OCK_MMC_META_SERVICE_URL,
        VUrlPort::Create(OCK_MMC_META_SERVICE_URL.first, VUrlPort::kDefaultMinPort, VUrlPort::kDefaultMaxPort, false),
        0);
    AddStrConf(OCK_MMC_META_SERVICE_CONFIG_STORE_URL, VNoCheck::Create(), 0);
    AddStrConf(OCK_MMC_LOG_LEVEL, VStrEnum::Create(OCK_MMC_LOG_LEVEL.first, LOG_LEVEL_ENUM_STR), 0);
    // 性能打点落盘目录：MetaService 与 LocalService 共用，容器部署时可指向持久化挂载目录；仅接受绝对路径。
    AddStrConf(OCK_MMC_PTRACER_DUMP_PATH, VAbsPath::Create(OCK_MMC_PTRACER_DUMP_PATH.first, PATH_MAX_LEN), 0);

    AddBoolConf(OCK_MMC_TLS_ENABLE, VStrEnum::Create(OCK_MMC_TLS_ENABLE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_TLS_CA_PATH, VStrLength::Create(OCK_MMC_TLS_CA_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_TLS_CRL_PATH, VStrLength::Create(OCK_MMC_TLS_CRL_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_TLS_CERT_PATH, VStrLength::Create(OCK_MMC_TLS_CERT_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_TLS_KEY_PATH, VStrLength::Create(OCK_MMC_TLS_KEY_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_TLS_KEY_PASS_PATH, VStrLength::Create(OCK_MMC_TLS_KEY_PASS_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_TLS_PACKAGE_PATH, VStrLength::Create(OCK_MMC_TLS_PACKAGE_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_TLS_DECRYPTER_PATH, VStrLength::Create(OCK_MMC_TLS_DECRYPTER_PATH.first, TLS_PATH_MAX_LEN), 0);

    AddBoolConf(OCK_MMC_CS_TLS_ENABLE, VStrEnum::Create(OCK_MMC_CS_TLS_ENABLE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_CS_TLS_CA_PATH, VStrLength::Create(OCK_MMC_CS_TLS_CA_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_CS_TLS_CRL_PATH, VStrLength::Create(OCK_MMC_CS_TLS_CRL_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_CS_TLS_CERT_PATH, VStrLength::Create(OCK_MMC_CS_TLS_CERT_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_CS_TLS_KEY_PATH, VStrLength::Create(OCK_MMC_CS_TLS_KEY_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_CS_TLS_KEY_PASS_PATH, VStrLength::Create(OCK_MMC_CS_TLS_KEY_PASS_PATH.first, TLS_PATH_MAX_LEN),
               0);
    AddStrConf(OCK_MMC_CS_TLS_PACKAGE_PATH, VStrLength::Create(OCK_MMC_CS_TLS_PACKAGE_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_CS_TLS_DECRYPTER_PATH, VStrLength::Create(OCK_MMC_CS_TLS_DECRYPTER_PATH.first, TLS_PATH_MAX_LEN),
               0);

    AddBoolConf(OCK_MMC_DYNAMIC_CONFIG_ENABLE, VStrEnum::Create(OCK_MMC_DYNAMIC_CONFIG_ENABLE.first, BOOL_ENUM_STR), 0);
    AddIntConf(OCK_MMC_DYNAMIC_CONFIG_INTERVAL,
               VIntRange::Create(OCK_MMC_DYNAMIC_CONFIG_INTERVAL.first, MIN_DYNAMIC_CONFIG_INTERVAL,
                                 MAX_DYNAMIC_CONFIG_INTERVAL),
               0);

    // ubsio.* 由 ubsio 组件自行解析，Configuration 层只放行、不登记也不校验
    AddExternalConfPrefix("ubsio.");
}

void Configuration::RegisterMetricsTlsConfs()
{
    using namespace ConfConstant;
    AddBoolConf(OCK_MMC_METRICS_TLS_ENABLE, VStrEnum::Create(OCK_MMC_METRICS_TLS_ENABLE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_METRICS_TLS_CA_PATH, VStrLength::Create(OCK_MMC_METRICS_TLS_CA_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_METRICS_TLS_CRL_PATH, VStrLength::Create(OCK_MMC_METRICS_TLS_CRL_PATH.first, TLS_PATH_MAX_LEN),
               0);
    AddStrConf(OCK_MMC_METRICS_TLS_CERT_PATH, VStrLength::Create(OCK_MMC_METRICS_TLS_CERT_PATH.first, TLS_PATH_MAX_LEN),
               0);
    AddStrConf(OCK_MMC_METRICS_TLS_KEY_PATH, VStrLength::Create(OCK_MMC_METRICS_TLS_KEY_PATH.first, TLS_PATH_MAX_LEN),
               0);
    AddStrConf(OCK_MMC_METRICS_TLS_KEY_PASS_PATH,
               VStrLength::Create(OCK_MMC_METRICS_TLS_KEY_PASS_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_METRICS_TLS_PACKAGE_PATH,
               VStrLength::Create(OCK_MMC_METRICS_TLS_PACKAGE_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_METRICS_TLS_DECRYPTER_PATH,
               VStrLength::Create(OCK_MMC_METRICS_TLS_DECRYPTER_PATH.first, TLS_PATH_MAX_LEN), 0);
}

void Configuration::RegisterKvEventConfs()
{
    using namespace ConfConstant;
    AddBoolConf(OCK_MMC_KV_EVENTS_ENABLE, VStrEnum::Create(OCK_MMC_KV_EVENTS_ENABLE.first, BOOL_ENUM_STR), 0);
    AddIntConf(OCK_MMC_KV_EVENTS_TRANSPORT,
               VIntRange::Create(OCK_MMC_KV_EVENTS_TRANSPORT.first, 0, KV_EVENT_TRANSPORT_TYPE_COUNT - 1), 0);
    AddStrConf(OCK_MMC_KV_EVENTS_ENDPOINT, VUrlPort::Create(OCK_MMC_KV_EVENTS_ENDPOINT.first), 0);
    AddStrConf(OCK_MMC_KV_EVENTS_MODEL_NAME, VNoCheck::Create(), 0);
    AddStrConf(OCK_MMC_KV_EVENTS_TENANT_ID, VNoCheck::Create(), 0);
    AddIntConf(OCK_MMC_KV_EVENTS_BLOCK_SIZE, VNoCheck::Create(), 0);
    AddIntConf(OCK_MMC_KV_EVENTS_QUEUE_CAPACITY, VNoCheck::Create(), 0);
    AddBoolConf(OCK_MMC_KV_EVENTS_HASH_AS_INT, VStrEnum::Create(OCK_MMC_KV_EVENTS_HASH_AS_INT.first, BOOL_ENUM_STR), 0);
    AddBoolConf(OCK_MMC_ZMQ_ENABLE_CURVE, VStrEnum::Create(OCK_MMC_ZMQ_ENABLE_CURVE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_ZMQ_PUBLIC_KEY, VStrLength::Create(OCK_MMC_ZMQ_PUBLIC_KEY.first, CURVE_KEY_Z85_LEN), 0);
    AddStrConf(OCK_MMC_ZMQ_SECRET_KEY, VStrLength::Create(OCK_MMC_ZMQ_SECRET_KEY.first, CURVE_KEY_Z85_LEN),
               CONF_SENSITIVE);
}

void Configuration::RegisterEvictionConfs()
{
    using namespace ConfConstant;
    AddIntConf(OKC_MMC_EVICT_THRESHOLD_HIGH,
               VIntRange::Create(OKC_MMC_EVICT_THRESHOLD_HIGH.first, MIN_EVICT_THRESHOLD, MAX_EVICT_THRESHOLD), 0);
    AddIntConf(OKC_MMC_EVICT_THRESHOLD_LOW,
               VIntRange::Create(OKC_MMC_EVICT_THRESHOLD_LOW.first, MIN_EVICT_THRESHOLD, MAX_EVICT_THRESHOLD - 1), 0);
    AddIntConf(
        OKC_MMC_DEFRAG_EVICT_THRESHOLD,
        VIntRange::Create(OKC_MMC_DEFRAG_EVICT_THRESHOLD.first, MIN_DEFRAG_EVICT_THRESHOLD, MAX_DEFRAG_EVICT_THRESHOLD),
        0);
    AddBoolConf(OCK_MMC_PREFETCH_ENABLED, VStrEnum::Create(OCK_MMC_PREFETCH_ENABLED.first, BOOL_ENUM_STR), 0);
    AddBoolConf(OCK_MMC_META_SERVICE_ENABLE_MAX_VALUE_MODE,
                VStrEnum::Create(OCK_MMC_META_SERVICE_ENABLE_MAX_VALUE_MODE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_ALLOC_STRATEGY, VStrEnum::Create(OCK_MMC_ALLOC_STRATEGY.first, ALLOC_STRATEGY_ENUM_STR), 0);
    AddIntConf(OCK_MMC_ASYNC_FLUSH_INTERVAL_MS,
               VIntRange::Create(OCK_MMC_ASYNC_FLUSH_INTERVAL_MS.first, MIN_FLUSH_INTERVAL_MS, MAX_FLUSH_INTERVAL_MS),
               0);
    AddIntConf(OCK_MMC_ASYNC_FLUSH_BATCH_LIMIT,
               VIntRange::Create(OCK_MMC_ASYNC_FLUSH_BATCH_LIMIT.first, MIN_FLUSH_BATCH_LIMIT, MAX_FLUSH_BATCH_LIMIT),
               0);
    AddIntConf(OCK_MMC_PENDING_WAIT_TIMEOUT_MS,
               VIntRange::Create(OCK_MMC_PENDING_WAIT_TIMEOUT_MS.first, MIN_PENDING_WAIT_TIMEOUT_MS,
                                 MAX_PENDING_WAIT_TIMEOUT_MS),
               0);
    AddIntConf(OCK_MMC_META_LEASE_TTL_MS,
               VIntRange::Create(OCK_MMC_META_LEASE_TTL_MS.first, MIN_LEASE_TTL_MS, MAX_LEASE_TTL_MS), 0);
    AddIntConf(
        OCK_MMC_META_LRU_SHARD_COUNT,
        VIntRange::Create(OCK_MMC_META_LRU_SHARD_COUNT.first, MIN_META_LRU_SHARD_COUNT, MAX_META_LRU_SHARD_COUNT), 0);
    AddStrConf(OCK_MMC_META_LRU_TYPE, VStrEnum::Create(OCK_MMC_META_LRU_TYPE.first, META_LRU_TYPE_ENUM_STR), 0);
    AddIntConf(OCK_MMC_META_NET_POOL_BASE,
               VIntRange::Create(OCK_MMC_META_NET_POOL_BASE.first, MIN_META_NET_POOL_BASE, MAX_META_NET_POOL_BASE), 0);
    AddIntConf(
        OKC_MMC_EVICT_YIELD_INTERVAL,
        VIntRange::Create(OKC_MMC_EVICT_YIELD_INTERVAL.first, MIN_EVICT_YIELD_INTERVAL, MAX_EVICT_YIELD_INTERVAL), 0);
    AddIntConf(OKC_MMC_EVICT_YIELD_DURATION_US,
               VIntRange::Create(OKC_MMC_EVICT_YIELD_DURATION_US.first, MIN_EVICT_YIELD_DURATION_US,
                                 MAX_EVICT_YIELD_DURATION_US),
               0);
}

void Configuration::RegisterMetaServiceConfs(bool owner)
{
    using namespace ConfConstant;
    // MetaService 当前没有必填配置项，owner 预留给后续新增的必填项
    (void)owner;
    AddStrConf(OCK_MMC_META_SERVICE_HTTP_URL, VUrlPort::Create(OCK_MMC_META_SERVICE_HTTP_URL.first), 0);
    AddUInt64Conf(
        OCK_MMC_METRICS_REPORT_INTERVAL_SECONDS,
        VUInt64Range::Create(OCK_MMC_METRICS_REPORT_INTERVAL_SECONDS.first, MIN_INTERVAL_SECONDS, MAX_INTERVAL_SECONDS),
        0);
    AddUInt64Conf(
        OCK_MMC_EVICT_CHECK_INTERVAL_SECONDS,
        VUInt64Range::Create(OCK_MMC_EVICT_CHECK_INTERVAL_SECONDS.first, MIN_INTERVAL_SECONDS, MAX_INTERVAL_SECONDS),
        0);
    AddBoolConf(OCK_MMC_META_HA_ENABLE, VStrEnum::Create(OCK_MMC_META_HA_ENABLE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_LOG_PATH, VStrLength::Create(OCK_MMC_LOG_PATH.first, PATH_MAX_LEN), 0);
    AddIntConf(
        OCK_MMC_LOG_ROTATION_FILE_SIZE,
        VIntRange::Create(OCK_MMC_LOG_ROTATION_FILE_SIZE.first, MIN_LOG_ROTATION_FILE_SIZE, MAX_LOG_ROTATION_FILE_SIZE),
        0);
    AddIntConf(OCK_MMC_LOG_ROTATION_FILE_COUNT,
               VIntRange::Create(OCK_MMC_LOG_ROTATION_FILE_COUNT.first, MIN_LOG_ROTATION_FILE_COUNT,
                                 MAX_LOG_ROTATION_FILE_COUNT),
               0);
    AddStrConf(OCK_MMC_LOG_OUTPUT_TARGET, VStrEnum::Create(OCK_MMC_LOG_OUTPUT_TARGET.first, LOG_OUTPUT_TARGET_ENUM_STR),
               0);
    RegisterEvictionConfs();

    RegisterKvEventConfs();
    RegisterMetricsTlsConfs();
}

void Configuration::RegisterHcomTlsConfs()
{
    using namespace ConfConstant;
    AddBoolConf(OCK_MMC_HCOM_TLS_ENABLE, VStrEnum::Create(OCK_MMC_HCOM_TLS_ENABLE.first, BOOL_ENUM_STR), 0);
    AddStrConf(OCK_MMC_HCOM_TLS_CA_PATH, VStrLength::Create(OCK_MMC_HCOM_TLS_CA_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_HCOM_TLS_CRL_PATH, VStrLength::Create(OCK_MMC_HCOM_TLS_CRL_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_HCOM_TLS_CERT_PATH, VStrLength::Create(OCK_MMC_HCOM_TLS_CERT_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_HCOM_TLS_KEY_PATH, VStrLength::Create(OCK_MMC_HCOM_TLS_KEY_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_HCOM_TLS_KEY_PASS_PATH,
               VStrLength::Create(OCK_MMC_HCOM_TLS_KEY_PASS_PATH.first, TLS_PATH_MAX_LEN), 0);
    AddStrConf(OCK_MMC_HCOM_TLS_DECRYPTER_PATH,
               VStrLength::Create(OCK_MMC_HCOM_TLS_DECRYPTER_PATH.first, TLS_PATH_MAX_LEN), 0);
}

void Configuration::RegisterLocalServiceConfs(bool owner)
{
    using namespace ConfConstant;
    AddIntConf(OKC_MMC_LOCAL_SERVICE_WORLD_SIZE,
               VIntRange::Create(OKC_MMC_LOCAL_SERVICE_WORLD_SIZE.first, MIN_WORLD_SIZE, MAX_WORLD_SIZE), 0);
    AddStrConf(OKC_MMC_LOCAL_SERVICE_BM_IP_PORT, VNoCheck::Create(), 0);
    AddStrConf(OKC_MMC_LOCAL_SERVICE_BM_IP_PORT_DOMAIN, VNoCheck::Create(), 0);

    AddStrConf(OKC_MMC_LOCAL_SERVICE_PROTOCOL,
               VStrLayeredProtocol::Create(OKC_MMC_LOCAL_SERVICE_PROTOCOL.first, LOCAL_SERVER_PROTOCAL_ENUM_STR),
               MustFlag(owner)); // REQUIRED for LocalService/Client only
    AddStrConf(OKC_MMC_LOCAL_SERVICE_DRAM_SIZE, VNoCheck::Create(),
               MustFlag(owner)); // REQUIRED for LocalService/Client only
    AddStrConf(OKC_MMC_LOCAL_SERVICE_MAX_DRAM_SIZE, VNoCheck::Create(), 0);
    AddStrConf(OKC_MMC_LOCAL_SERVICE_HBM_SIZE, VNoCheck::Create(), 0);
    AddStrConf(OKC_MMC_LOCAL_SERVICE_MAX_HBM_SIZE, VNoCheck::Create(), 0);
    // SSD 容量键仍保留登记：历史配置文件可能携带该项，统一校验后不能把它当作未知键拒绝
    AddStrConf(OCK_MMC_LOCAL_SERVICE_SSD_SIZE, VNoCheck::Create(), 0);

    AddStrConf(OKC_MMC_LOCAL_SERVICE_BM_HCOM_URL, VNoCheck::Create(), 0);
    AddStrConf(OKC_MMC_LOCAL_SERVICE_BACKEND_ID, VNoCheck::Create(), 0);
    AddStrConf(OKC_MMC_LOCAL_SERVICE_NODE_LABEL,
               VStrLength::Create(OKC_MMC_LOCAL_SERVICE_NODE_LABEL.first, PROTOCOL_SIZE - 1), 0);
    AddStrConf(OCK_MMC_LOCAL_SERVICE_ROLE,
               VStrEnum::Create(OCK_MMC_LOCAL_SERVICE_ROLE.first, LOCAL_SERVER_ROLE_ENUM_STR), 0);
    AddStrConf(OCK_MMC_LOCAL_SERVICE_DEPLOYMENT_MODE,
               VStrEnum::Create(OCK_MMC_LOCAL_SERVICE_DEPLOYMENT_MODE.first, LOCAL_DEPLOYMENT_MODE_ENUM_STR), 0);
    RegisterHcomTlsConfs();

    AddIntConf(OKC_MMC_CLIENT_RETRY_MILLISECONDS,
               VIntRange::Create(OKC_MMC_CLIENT_RETRY_MILLISECONDS.first, MIN_RETRY_MS, MAX_RETRY_MS), 0);
    AddIntConf(OCK_MMC_CLIENT_TIMEOUT_SECONDS,
               VIntRange::Create(OCK_MMC_CLIENT_TIMEOUT_SECONDS.first, MIN_TIMEOUT_SEC, MAX_TIMEOUT_SEC), 0);
    AddIntConf(
        OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE,
        VIntRange::Create(OCK_MMC_CLIENT_READ_THREAD_POOL_SIZE.first, MIN_THREAD_POOL_SIZE, MAX_THREAD_POOL_SIZE), 0);
    AddBoolConf(OCK_MMC_CLIENT_AGGREGATE_IO, VStrEnum::Create(OCK_MMC_CLIENT_AGGREGATE_IO.first, BOOL_ENUM_STR), 0);
    AddIntConf(
        OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE,
        VIntRange::Create(OCK_MMC_CLIENT_WRITE_THREAD_POOL_SIZE.first, MIN_THREAD_POOL_SIZE, MAX_THREAD_POOL_SIZE), 0);
    AddBoolConf(OCK_MMC_LOCAL_SERVICE_STORAGE_ENABLED,
                VStrEnum::Create(OCK_MMC_LOCAL_SERVICE_STORAGE_ENABLED.first, BOOL_ENUM_STR), 0);
    AddBoolConf(OCK_MMC_LOCAL_SERVICE_DRAM_BEST_EFFORT,
                VStrEnum::Create(OCK_MMC_LOCAL_SERVICE_DRAM_BEST_EFFORT.first, BOOL_ENUM_STR), 0);
    AddIntConf(OCK_MMC_CLIENT_AGGREGATE_NUM,
               VIntRange::Create(OCK_MMC_CLIENT_AGGREGATE_NUM.first, 1, MAX_AGGREGATE_NUM), 0);
    AddStrConf(OCK_MMC_CLIENT_BATCH_CHUNK_SIZE, VNoCheck::Create(), 0);
    AddIntConf(OCK_MMC_CLIENT_BATCH_CHUNK_COUNT,
               VIntRange::Create(OCK_MMC_CLIENT_BATCH_CHUNK_COUNT.first, 1, MAX_BATCH_CHUNK_COUNT), 0);
}

void Configuration::SetValidator(const std::string &key, const ValidatorPtr &validator, uint32_t flag)
{
    if (validator == nullptr) {
        std::string errorInfo = "The validator of <" + key + "> create failed, maybe out of memory.";
        mLoadDefaultErrors.push_back(errorInfo);
        return;
    }
    if (mValueValidator.find(key) == mValueValidator.end()) {
        mValueValidator.insert(std::make_pair(key, validator));
    } else {
        mValueValidator.at(key) = validator;
    }
    if (flag & CONF_MUST) {
        mMustKeys.push_back(key);
    }
    if (flag & CONF_SENSITIVE) {
        mSensitiveConfs.push_back(key);
    }
}

void Configuration::AddIntConf(const std::pair<std::string, int> &pair, const ValidatorPtr &validator, uint32_t flag)
{
    mIntItems.insert(pair);
    mValueTypes.insert(std::make_pair(pair.first, ConfValueType::VINT));
    SetValidator(pair.first, validator, flag);
}

void Configuration::AddStrConf(const std::pair<std::string, std::string> &pair, const ValidatorPtr &validator,
                               uint32_t flag)
{
    mStrItems.insert(pair);
    mValueTypes.insert(std::make_pair(pair.first, ConfValueType::VSTRING));
    SetValidator(pair.first, validator, flag);
}

void Configuration::AddBoolConf(const std::pair<std::string, bool> &pair, const ValidatorPtr &validator, uint32_t flag)
{
    mBoolItems.insert(pair);
    mValueTypes.insert(std::make_pair(pair.first, ConfValueType::VBOOL));
    SetValidator(pair.first, validator, flag);
}

void Configuration::AddUInt64Conf(const std::pair<std::string, uint64_t> &pair, const ValidatorPtr &validator,
                                  uint32_t flag)
{
    mUInt64Items.insert(pair);
    mValueTypes.insert(std::make_pair(pair.first, ConfValueType::VUINT64));
    SetValidator(pair.first, validator, flag);
}

void Configuration::ValidateOneType(const std::string &key, const ValidatorPtr &validator,
                                    std::vector<std::string> &errors, ConfValueType &vType)
{
    if (validator == nullptr) {
        errors.push_back("Failed to validate <" + key + ">, validator is NULL");
        return;
    }
    switch (vType) {
        case ConfValueType::VSTRING: {
            auto valueIterStr = mStrItems.find(key);
            if (valueIterStr == mStrItems.end()) {
                errors.push_back("Failed to find <" + key + "> in string value map, which should not happen.");
                break;
            }
            AddValidateError(validator, errors, valueIterStr);
            break;
        }
        case ConfValueType::VFLOAT: {
            auto valueIterFloat = mFloatItems.find(key);
            if (valueIterFloat == mFloatItems.end()) {
                errors.push_back("Failed to find <" + key + "> in float value map, which should not happen.");
                break;
            }
            AddValidateError(validator, errors, valueIterFloat);
            break;
        }
        case ConfValueType::VINT: {
            auto valueIterInt = mIntItems.find(key);
            if (valueIterInt == mIntItems.end()) {
                errors.push_back("Failed to find <" + key + "> in int value map, which should not happen.");
                break;
            }
            AddValidateError(validator, errors, valueIterInt);
            break;
        }
        case ConfValueType::VUINT64: {
            auto valueIterULL = mUInt64Items.find(key);
            if (valueIterULL == mUInt64Items.end()) {
                errors.push_back("Failed to find <" + key + "> in UInt64 value map, which should not happen.");
                break;
            }
            AddValidateError(validator, errors, valueIterULL);
            break;
        }
        default:;
    }
}

void Configuration::ValidateItem(const std::string &itemKey, std::vector<std::string> &errors)
{
    auto validatorIter = mValueValidator.find(itemKey);
    if (validatorIter == mValueValidator.end()) {
        errors.push_back("Failed to find <" + itemKey + "> in Validator map, which should not happen.");
        return;
    }
    auto typeIter = mValueTypes.find(itemKey);
    if (typeIter == mValueTypes.end()) {
        errors.push_back("Failed to find <" + itemKey + "> in type map, which should not happen.");
        return;
    }
    ValidateOneType(validatorIter->first, validatorIter->second, errors, typeIter->second);
}

std::vector<std::string> Configuration::ValidateConf()
{
    using namespace ConfConstant;
    std::vector<std::string> errors;
    for (const auto &validate : mValueValidator) {
        if (validate.second == nullptr) {
            std::string errorInfo = "The validator of <" + validate.first + "> create failed, maybe out of memory.";
            errors.push_back(errorInfo);
            continue;
        }
        ValidateItem(validate.first, errors);
    }
    return errors;
}

void Configuration::LoadConfigurations()
{
    mLoadDefaultErrors.clear();
    mIgnoredConfPrefixes.clear();
    mExternalConfPrefixes.clear();
    mInitialized = false;
    LoadDefault();
    if (!mLoadDefaultErrors.empty()) {
        for (auto &errorInfo : mLoadDefaultErrors) {
            std::cerr << errorInfo << std::endl;
        }
        mLoadDefaultErrors.clear();
        return;
    }
    mLoadDefaultErrors.clear();
    mInitialized = true;
}

void Configuration::GetAccTlsConfig(mmc_tls_config &tlsConfig)
{
    tlsConfig.tlsEnable = GetBool(ConfConstant::OCK_MMC_TLS_ENABLE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_CA_PATH), tlsConfig.caPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_CRL_PATH), tlsConfig.crlPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_CERT_PATH), tlsConfig.certPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_KEY_PATH), tlsConfig.keyPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_KEY_PASS_PATH), tlsConfig.keyPassPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_PACKAGE_PATH), tlsConfig.packagePath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_TLS_DECRYPTER_PATH), tlsConfig.decrypterLibPath, TLS_PATH_SIZE);
}

void Configuration::GetHcomTlsConfig(mmc_tls_config &tlsConfig)
{
    tlsConfig.tlsEnable = GetBool(ConfConstant::OCK_MMC_HCOM_TLS_ENABLE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_HCOM_TLS_CA_PATH), tlsConfig.caPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_HCOM_TLS_CRL_PATH), tlsConfig.crlPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_HCOM_TLS_CERT_PATH), tlsConfig.certPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_HCOM_TLS_KEY_PATH), tlsConfig.keyPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_HCOM_TLS_KEY_PASS_PATH), tlsConfig.keyPassPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_HCOM_TLS_DECRYPTER_PATH), tlsConfig.decrypterLibPath, TLS_PATH_SIZE);
}

void Configuration::GetConfigStoreTlsConfig(mmc_tls_config &tlsConfig)
{
    tlsConfig.tlsEnable = GetBool(ConfConstant::OCK_MMC_CS_TLS_ENABLE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_CA_PATH), tlsConfig.caPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_CRL_PATH), tlsConfig.crlPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_CERT_PATH), tlsConfig.certPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_KEY_PATH), tlsConfig.keyPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_KEY_PASS_PATH), tlsConfig.keyPassPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_PACKAGE_PATH), tlsConfig.packagePath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_CS_TLS_DECRYPTER_PATH), tlsConfig.decrypterLibPath, TLS_PATH_SIZE);
}

void Configuration::GetMetricsTlsConfig(mmc_tls_config &tlsConfig)
{
    tlsConfig.tlsEnable = GetBool(ConfConstant::OCK_MMC_METRICS_TLS_ENABLE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_CA_PATH), tlsConfig.caPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_CRL_PATH), tlsConfig.crlPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_CERT_PATH), tlsConfig.certPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_KEY_PATH), tlsConfig.keyPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_KEY_PASS_PATH), tlsConfig.keyPassPath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_PACKAGE_PATH), tlsConfig.packagePath, TLS_PATH_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_METRICS_TLS_DECRYPTER_PATH), tlsConfig.decrypterLibPath, TLS_PATH_SIZE);
}

int Configuration::ValidateTLSConfig(const mmc_tls_config &tlsConfig)
{
    if (tlsConfig.tlsEnable == false) {
        return MMC_OK;
    }

    const std::map<const char *, std::string> compulsoryMap{
        {tlsConfig.caPath, "CA(Certificate Authority) file"},
        {tlsConfig.certPath, "certificate file"},
        {tlsConfig.keyPath, "private key file"},
    };

    for (const auto &item : compulsoryMap) {
        MMC_RETURN_ERROR(ValidatePathNotSymlink(item.first), item.second << " does not exist or is a symlink");
    }

    if (!std::string(tlsConfig.crlPath).empty()) {
        MMC_RETURN_ERROR(ValidatePathNotSymlink(tlsConfig.crlPath),
                         "CRL(Certificate Revocation List) file does not exist or is a symlink");
    }
    if (!std::string(tlsConfig.keyPassPath).empty()) {
        MMC_RETURN_ERROR(ValidatePathNotSymlink(tlsConfig.keyPassPath),
                         "private key passphrase file does not exist or is a symlink");
    }
    if (!std::string(tlsConfig.packagePath).empty()) {
        MMC_RETURN_ERROR(ValidatePathNotSymlink(tlsConfig.packagePath),
                         "openssl dynamic library directory does not exist or is a symlink");
    }
    if (!std::string(tlsConfig.decrypterLibPath).empty()) {
        MMC_RETURN_ERROR(ValidatePathNotSymlink(tlsConfig.decrypterLibPath),
                         "decrypter library file does not exist or is a symlink");
    }

    return MMC_OK;
}

const std::string Configuration::GetBinDir()
{
    // 处理相对路径：获取当前可执行文件所在目录的父目录
    // 第一步：获取mmc_meta_service路径
    char pathBuf[PATH_MAX] = {0};
    ssize_t count = readlink("/proc/self/exe", pathBuf, PATH_MAX - 1); // 预留终止符空间
    if (count == -1) {
        MMC_LOG_ERROR("mmc meta service not found bin path");
        return ""; // 错误时返回空字符串，避免后续错误
    }
    pathBuf[count] = '\0'; // 确保字符串终止

    // 第二步：获取可执行文件所在目录
    std::string binPath(pathBuf);
    size_t lastSlash = binPath.find_last_of('/');
    if (lastSlash == std::string::npos) {
        return ""; // 无效路径
    }
    std::string exeDir = binPath.substr(0, lastSlash);
    return exeDir;
}

const std::string Configuration::GetLogPath(const std::string &logPath)
{
    if (!logPath.empty() && logPath[0] == '/') {
        // 绝对路径直接返回
        return logPath;
    }

    std::string exeDir = GetBinDir();
    // 第三步：获取该目录的父目录
    size_t parentLastSlash = exeDir.find_last_of('/');
    if (parentLastSlash == std::string::npos) {
        return "/" + logPath; // 根目录下直接拼接相对路径
    }
    std::string parentDir = exeDir.substr(0, parentLastSlash);

    // 拼接相对路径（确保路径分隔符正确）
    return parentDir + "/" + logPath;
}

int Configuration::ValidateLogPathConfig(const std::string &logPath)
{
    struct stat pathStat {};

    if (logPath.empty()) {
        MMC_LOG_ERROR("path is empty.");
        return MMC_ERROR;
    }

    // 检查路径是否存在，不存在则返回成功，初始化时spdlog会创建
    if (access(logPath.c_str(), F_OK) != 0) {
        if (errno == ENOENT) {
            return MMC_OK;
        }
    }

    // 使用lstat检查是否为软链接
    if (lstat(logPath.c_str(), &pathStat) != 0) {
        MMC_LOG_ERROR("lstat failed for path " << logPath << ", error: " << errno);
        return MMC_ERROR;
    }

    // 检查是否为软链接
    if (S_ISLNK(pathStat.st_mode)) {
        MMC_LOG_ERROR("path " << logPath << " is a symlink. ");
        return MMC_ERROR;
    }

    return MMC_OK;
}

// 判断 value * factor 是否超过 uint64_t 上限，用于 ParseMemSize 溢出检查
static bool WillMemSizeOverflow(double value, uint64_t factor)
{
    if (value <= 0) {
        return false;
    }
    long double maxVal = static_cast<long double>(std::numeric_limits<uint64_t>::max());
    long double f = static_cast<long double>(factor);
    long double v = static_cast<long double>(value);
    return v > maxVal / f;
}

// 单位对应的字节因子
static uint64_t GetMemUnitFactor(MemUnit unit)
{
    switch (unit) {
        case MemUnit::B:
            return 1U;
        case MemUnit::KB:
            return KB_MEM_BYTES;
        case MemUnit::MB:
            return MB_MEM_BYTES;
        case MemUnit::GB:
            return GB_MEM_BYTES;
        case MemUnit::TB:
            return TB_MEM_BYTES;
        default:
            return 0;
    }
}

uint64_t Configuration::ParseMemSize(const std::string &memStr)
{
    if (memStr.empty()) {
        // UINT64_MAX代表无效值
        return UINT64_MAX;
    }
    // 查找第一个非数字字符，区分数值和单位
    size_t i = 0;
    while (i < memStr.size() && (isdigit(memStr[i]) || memStr[i] == '.')) {
        i++;
    }
    // 提取数值部分
    std::string numStr = memStr.substr(0, i);
    double num;
    try {
        num = std::stod(numStr);
    } catch (const std::exception &e) {
        return UINT64_MAX;
    }

    // 提取单位部分
    std::string unitStr = (i < memStr.size()) ? memStr.substr(i) : "b";
    OckTrimString(unitStr);
    uint64_t factor = GetMemUnitFactor(ParseMemUnit(unitStr));
    if (factor == 0) {
        return UINT64_MAX;
    }
    if (WillMemSizeOverflow(num, factor)) {
        return UINT64_MAX;
    }
    return static_cast<uint64_t>(num * factor);
}

// 转换字符串单位到枚举
MemUnit Configuration::ParseMemUnit(const std::string &unit)
{
    if (unit.empty()) {
        return MemUnit::B;
    }

    std::string lowerUnit = unit;
    std::transform(lowerUnit.begin(), lowerUnit.end(), lowerUnit.begin(), ::tolower);

    static constexpr std::pair<const char *, MemUnit> UNITS[] = {
        {"b", MemUnit::B},  {"k", MemUnit::KB},  {"kb", MemUnit::KB}, {"m", MemUnit::MB},  {"mb", MemUnit::MB},
        {"g", MemUnit::GB}, {"gb", MemUnit::GB}, {"t", MemUnit::TB},  {"tb", MemUnit::TB},
    };
    for (const auto &[name, memUnit] : UNITS) {
        if (lowerUnit == name) {
            return memUnit;
        }
    }

    return MemUnit::UNKNOWN;
}

std::string Configuration::ResolveUrlField(const std::string &url, const std::string &fieldName)
{
    const std::string name = fieldName.empty() ? std::string("(unknown)") : fieldName;
    if (url.empty()) {
        return {};
    }
    UrlParser parser;
    const std::string resolvedUrl = parser.ResolveDomainToIp(url);
    if (!resolvedUrl.empty() && resolvedUrl != url) {
        MMC_LOG_DEBUG("Resolved domain for " << name << ": " << url << " -> " << resolvedUrl);
        return resolvedUrl;
    }
    return url;
}

void Configuration::ResolveAllUrlDomains()
{
    MMC_LOG_INFO("start resolving all URL domains.");
    // The meta service URL is the connect target for clients and may be a domain
    // subject to DNS-based failover. Keep the original value so MetaNetClient can
    // re-resolve on connect/reconnect and pick up a repointed DNS record. Pinning
    // it to an IP here would discard the domain and break automatic failover.
    static constexpr const char *kPreservedUrlKeys[] = {
        ConfConstant::OCK_MMC_META_SERVICE_URL.first,
    };
    static constexpr const char *kUrlKeys[] = {
        ConfConstant::OCK_MMC_META_SERVICE_CONFIG_STORE_URL.first,
        ConfConstant::OCK_MMC_META_SERVICE_HTTP_URL.first,
        ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT.first,
        ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_HCOM_URL.first,
    };
    for (const char *key : kPreservedUrlKeys) {
        const std::string url = GetString(std::make_pair(key, ""));
        ResolveUrlField(url, key); // validate/log only, do NOT overwrite
    }
    // Preserve the original (domain) form of config_store_url so the local service
    // can periodically re-resolve it without re-reading the config file. This is
    // captured here, before the kUrlKeys loop overwrites the resolved IP below.
    const std::string storeUrl = GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT);
    Set(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT_DOMAIN.first, storeUrl);
    for (const char *key : kUrlKeys) {
        const std::string url = GetString(std::make_pair(key, ""));
        const std::string resolvedUrl = ResolveUrlField(url, key);
        if (resolvedUrl.empty() || resolvedUrl == url) {
            continue;
        }
        Set(key, resolvedUrl);
    }
}

void MetaServiceConfig::ReadMetaCacheOptions(mmc_meta_service_config_t &config)
{
    config.evictThresholdHigh = GetInt(ConfConstant::OKC_MMC_EVICT_THRESHOLD_HIGH);
    config.evictThresholdLow = GetInt(ConfConstant::OKC_MMC_EVICT_THRESHOLD_LOW);
    config.defragEvictThreshold = static_cast<uint16_t>(GetInt(ConfConstant::OKC_MMC_DEFRAG_EVICT_THRESHOLD));
    config.prefetchEnabled = GetBool(ConfConstant::OCK_MMC_PREFETCH_ENABLED);
    config.enableMaxValueMode = GetBool(ConfConstant::OCK_MMC_META_SERVICE_ENABLE_MAX_VALUE_MODE);
    // 全局分配策略由 MetaService 统一管理：仅 arrange/local_first 会强制覆盖请求侧策略；
    // 其余(未配置/random)记为 0 表示不强制，尊重请求侧策略(默认 flags=0 走 arrange 随机分散)。
    std::string allocStrategyStr = GetString(ConfConstant::OCK_MMC_ALLOC_STRATEGY);
    StringToUpper(allocStrategyStr);
    if (allocStrategyStr == "LOCAL_FIRST") {
        config.allocStrategy = ALLOC_LOCAL_FIRST;
    } else if (allocStrategyStr == "ARRANGE") {
        config.allocStrategy = ALLOC_ARRANGE;
    } else {
        config.allocStrategy = 0; // 未配置(random/默认)：不强制
    }
    config.asyncFlushIntervalMs = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_ASYNC_FLUSH_INTERVAL_MS));
    config.asyncFlushBatchLimit = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_ASYNC_FLUSH_BATCH_LIMIT));
    config.pendingWaitTimeoutMs = static_cast<uint64_t>(GetInt(ConfConstant::OCK_MMC_PENDING_WAIT_TIMEOUT_MS));
    config.leaseTtlMs = static_cast<uint64_t>(GetInt(ConfConstant::OCK_MMC_META_LEASE_TTL_MS));
    config.lruShardCount = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_META_LRU_SHARD_COUNT));
    config.lruType = GetString(ConfConstant::OCK_MMC_META_LRU_TYPE) == "sharded_lru" ? MMC_META_LRU_TYPE_SHARDED_LRU
                                                                                     : MMC_META_LRU_TYPE_LRU;
    config.netPoolBase = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_META_NET_POOL_BASE));
    config.worldSize = static_cast<uint32_t>(GetInt(ConfConstant::OKC_MMC_LOCAL_SERVICE_WORLD_SIZE));
    config.evictYieldInterval = static_cast<uint32_t>(GetInt(ConfConstant::OKC_MMC_EVICT_YIELD_INTERVAL));
    config.evictYieldDurationUs = static_cast<uint32_t>(GetInt(ConfConstant::OKC_MMC_EVICT_YIELD_DURATION_US));
}

void MetaServiceConfig::GetMetaServiceConfig(mmc_meta_service_config_t &config)
{
    SafeCopy(GetString(ConfConstant::OCK_MMC_META_SERVICE_URL), config.discoveryURL, DISCOVERY_URL_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_META_SERVICE_CONFIG_STORE_URL), config.configStoreURL, DISCOVERY_URL_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_META_SERVICE_HTTP_URL), config.httpURL, DISCOVERY_URL_SIZE);

    config.haEnable = GetBool(ConfConstant::OCK_MMC_META_HA_ENABLE);
    std::string logLevelStr = GetString(ConfConstant::OCK_MMC_LOG_LEVEL);
    StringToUpper(logLevelStr);
    config.logLevel = MmcOutLogger::Instance().GetLogLevel(logLevelStr);

    SafeCopy(GetLogPath(GetString(ConfConstant::OCK_MMC_LOG_PATH)), config.logPath, PATH_MAX_SIZE);
    ReadMetaCacheOptions(config);
    config.logRotationFileSize = GetInt(ConfConstant::OCK_MMC_LOG_ROTATION_FILE_SIZE) * MB_NUM;
    config.logRotationFileCount = GetInt(ConfConstant::OCK_MMC_LOG_ROTATION_FILE_COUNT);
    std::string logOutputTargetStr = GetString(ConfConstant::OCK_MMC_LOG_OUTPUT_TARGET);
    StringToUpper(logOutputTargetStr);
    if (logOutputTargetStr == "SCREEN") {
        config.logOutputTarget = LOG_OUTPUT_TARGET_SCREEN;
    } else if (logOutputTargetStr == "BOTH") {
        config.logOutputTarget = LOG_OUTPUT_TARGET_BOTH;
    } else {
        config.logOutputTarget = LOG_OUTPUT_TARGET_FILE;
    }
    config.metricsReportIntervalSeconds = GetUInt64(ConfConstant::OCK_MMC_METRICS_REPORT_INTERVAL_SECONDS);
    config.evictCheckIntervalSeconds = GetUInt64(ConfConstant::OCK_MMC_EVICT_CHECK_INTERVAL_SECONDS);
    GetAccTlsConfig(config.accTlsConfig);
    GetConfigStoreTlsConfig(config.configStoreTlsConfig);
    config.kvEvents.enable = GetBool(ConfConstant::OCK_MMC_KV_EVENTS_ENABLE);
    config.kvEvents.transportType = static_cast<int32_t>(GetInt(ConfConstant::OCK_MMC_KV_EVENTS_TRANSPORT));
    SafeCopy(GetString(ConfConstant::OCK_MMC_KV_EVENTS_ENDPOINT), config.kvEvents.endpoint, DISCOVERY_URL_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_KV_EVENTS_MODEL_NAME), config.kvEvents.modelName, KV_EVENT_FIELD_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_KV_EVENTS_TENANT_ID), config.kvEvents.tenantId, KV_EVENT_FIELD_SIZE);
    config.kvEvents.blockSize = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_KV_EVENTS_BLOCK_SIZE));
    config.kvEvents.queueCapacity = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_KV_EVENTS_QUEUE_CAPACITY));
    config.kvEvents.hashAsInt = GetBool(ConfConstant::OCK_MMC_KV_EVENTS_HASH_AS_INT);
    config.zmq.enableCurve = GetBool(ConfConstant::OCK_MMC_ZMQ_ENABLE_CURVE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_ZMQ_PUBLIC_KEY), config.zmq.publicKey, KV_EVENT_FIELD_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_ZMQ_SECRET_KEY), config.zmq.secretKey, KV_EVENT_FIELD_SIZE);
    GetMetricsTlsConfig(config.metricsTlsConfig);
}

void ClientConfig::ReadLocalMemoryOptions(mmc_local_service_config_t &config)
{
    config.localDRAMSize = GetUInt64(ConfConstant::OKC_MMC_LOCAL_SERVICE_DRAM_SIZE.first, GB_MEM_BYTES);
    // 分离部署时一份配置文件同时服务“贡献内存的独立 LocalService”和“不贡献内存的推理进程内置
    // LocalService”，只有 dram.size 需要按进程区分：文件里写本节点真实容量，推理进程用该环境变量覆盖为 0。
    // 因此这里环境变量优先于配置文件，与 backend_id/role 的 config > env 顺序相反，属于有意为之。
    // 未设置该变量时保持配置文件值，多文件部署方式行为不变。
    const std::string envDramSize = SafeGetEnv("MMC_LOCAL_SERVICE_DRAM_SIZE");
    if (!envDramSize.empty()) {
        const uint64_t envDramSizeBytes = Configuration::ParseMemSize(envDramSize);
        if (envDramSizeBytes == UINT64_MAX) {
            MMC_LOG_ERROR("invalid MMC_LOCAL_SERVICE_DRAM_SIZE <" << envDramSize << ">, keep "
                                                                  << ConfConstant::OKC_MMC_LOCAL_SERVICE_DRAM_SIZE.first
                                                                  << " from config file");
        } else {
            MMC_LOG_INFO(ConfConstant::OKC_MMC_LOCAL_SERVICE_DRAM_SIZE.first
                         << " is overridden by MMC_LOCAL_SERVICE_DRAM_SIZE, " << config.localDRAMSize << " -> "
                         << envDramSizeBytes);
            config.localDRAMSize = envDramSizeBytes;
        }
    }
    config.localMaxDRAMSize = GetUInt64(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_DRAM_SIZE.first, DEFAULT_MAX_DRAM_SIZE);
    config.localHBMSize = GetUInt64(ConfConstant::OKC_MMC_LOCAL_SERVICE_HBM_SIZE.first, 0);
    config.localMaxHBMSize = GetUInt64(ConfConstant::OKC_MMC_LOCAL_SERVICE_MAX_HBM_SIZE.first, config.localHBMSize);
    config.storageEnabled = GetBool(ConfConstant::OCK_MMC_LOCAL_SERVICE_STORAGE_ENABLED);
    // 共用一份配置文件时，推理进程用 MMC_LOCAL_SERVICE_DRAM_SIZE=0 声明本进程不贡献内存，SSD 磁盘由
    // 独立 LocalService 独占，该进程不应再初始化 UBSIO，因此这里直接把开关收敛为关闭。
    // 仅对“环境变量显式覆盖为 0”生效：配置文件里写 dram.size=0 且开启 SSD 仍按非法配置报错。
    if (!envDramSize.empty() && config.localDRAMSize == 0) {
        if (config.storageEnabled) {
            MMC_LOG_WARN("MMC_LOCAL_SERVICE_DRAM_SIZE=0 disables SSD pooling for this process, ignoring "
                         << ConfConstant::OCK_MMC_LOCAL_SERVICE_STORAGE_ENABLED.first << "=true");
        }
        config.storageEnabled = false;
    }
}

void ClientConfig::GetLocalServiceConfig(mmc_local_service_config_t &config)
{
    SafeCopy(GetString(ConfConstant::OCK_MMC_META_SERVICE_URL), config.discoveryURL, DISCOVERY_URL_SIZE);

    config.worldSize = static_cast<uint32_t>(GetInt(ConfConstant::OKC_MMC_LOCAL_SERVICE_WORLD_SIZE));
    SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT), config.bmIpPort, DISCOVERY_URL_SIZE);
    SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_IP_PORT_DOMAIN), config.bmIpPortDomain,
             DISCOVERY_URL_SIZE);
    SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BM_HCOM_URL), config.bmHcomUrl, DISCOVERY_URL_SIZE);
    // backend_id 取值顺序与 role 完全一致：配置文件显式配了就用配置 > 否则环境变量 > 否则默认空
    SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_BACKEND_ID), config.backendId, DISCOVERY_URL_SIZE);
    // node_label 与 backend_id 同构：这里只取配置值（默认空串），环境变量由
    // MmcLocalServiceDefault::ResolveNodeLabel() 兜底，保证 config > env > 默认。
    SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_NODE_LABEL), config.nodeLabel, PROTOCOL_SIZE);
    if (!IsConfigured(ConfConstant::OKC_MMC_LOCAL_SERVICE_BACKEND_ID.first)) {
        const std::string envBackendId = SafeGetEnv("MMC_LOCAL_SERVICE_BACKEND_ID");
        if (!envBackendId.empty()) {
            SafeCopy(envBackendId, config.backendId, DISCOVERY_URL_SIZE);
        }
    }
    config.createId = 0;
    SafeCopy(GetString(ConfConstant::OKC_MMC_LOCAL_SERVICE_PROTOCOL), config.dataOpType, PROTOCOL_SIZE);
    SafeCopy(GetString(ConfConstant::OCK_MMC_LOCAL_SERVICE_DEPLOYMENT_MODE), config.deploymentMode, PROTOCOL_SIZE);
    ReadLocalMemoryOptions(config);
    // role 取值顺序与 backend_id 完全一致：配置文件显式配了就用配置 > 否则环境变量 > 否则内置默认 writer
    SafeCopy(GetString(ConfConstant::OCK_MMC_LOCAL_SERVICE_ROLE), config.role, PROTOCOL_SIZE);
    if (!IsConfigured(ConfConstant::OCK_MMC_LOCAL_SERVICE_ROLE.first)) {
        const std::string envNodeRole = SafeGetEnv("MMC_LOCAL_SERVICE_ROLE");
        if (!envNodeRole.empty()) {
            SafeCopy(envNodeRole, config.role, PROTOCOL_SIZE);
        }
    }
    config.reserved = false;
    if (GetBool(ConfConstant::OCK_MMC_LOCAL_SERVICE_DRAM_BEST_EFFORT)) {
        config.flags |= SMEM_BM_FLAG_DRAM_BEST_EFFORT;
    }

    std::string logLevelStr = GetString(ConfConstant::OCK_MMC_LOG_LEVEL);
    StringToUpper(logLevelStr);
    config.logLevel = MmcOutLogger::Instance().GetLogLevel(logLevelStr);
    GetAccTlsConfig(config.accTlsConfig);
    GetHcomTlsConfig(config.hcomTlsConfig);
    GetConfigStoreTlsConfig(config.configStoreTlsConfig);
    config.dynamicConfigEnable = GetBool(ConfConstant::OCK_MMC_DYNAMIC_CONFIG_ENABLE);
    config.dynamicConfigInterval = static_cast<uint32_t>(GetInt(ConfConstant::OCK_MMC_DYNAMIC_CONFIG_INTERVAL));
}

static constexpr uint32_t MIN_HCOM_PORT = 1024;
static constexpr uint32_t MAX_HCOM_PORT = 65535;

static Result ParseHcomPort(const std::string &url, const std::string &hostPort, size_t colonPos, uint32_t &port)
{
    for (size_t i = colonPos + 1; i < hostPort.size(); ++i) {
        const char c = hostPort[i];
        if (c < '0' || c > '9') {
            MMC_LOG_ERROR("Invalid ock.mmc.local_service.hcom_url: " << url << ", port must be numeric");
            return MMC_INVALID_PARAM;
        }
        port = port * 10U + static_cast<uint32_t>(c - '0');
        if (port > MAX_HCOM_PORT) {
            break;
        }
    }
    if (port < MIN_HCOM_PORT || port > MAX_HCOM_PORT) {
        MMC_LOG_ERROR("Invalid ock.mmc.local_service.hcom_url: " << url << ", port must be in [" << MIN_HCOM_PORT
                                                                 << ", " << MAX_HCOM_PORT << "]");
        return MMC_INVALID_PARAM;
    }
    return MMC_OK;
}

Result ClientConfig::ValidateHcomDerivedPort(const mmc_local_service_config_t &config)
{
    constexpr const char *kScheme = "tcp://";
    constexpr size_t kSchemeLen = 6;
    const std::string url(config.bmHcomUrl);
    if (url.empty() || url.compare(0, kSchemeLen, kScheme) != 0) {
        // 非 tcp:// 形式（如 ubc://）由 memfabric 侧解析与校验，这里不做额外约束
        return MMC_OK;
    }

    const std::string hostPort = url.substr(kSchemeLen);
    const size_t colonPos = hostPort.rfind(':');
    if (colonPos == std::string::npos || colonPos + 1 >= hostPort.size()) {
        MMC_LOG_ERROR("Invalid ock.mmc.local_service.hcom_url: " << url << ", host or port is missing");
        return MMC_INVALID_PARAM;
    }

    uint32_t port = 0;
    const Result ret = ParseHcomPort(url, hostPort, colonPos, port);
    if (ret != MMC_OK) {
        return ret;
    }
    const uint32_t rankCount = (config.worldSize == 0U) ? 1U : config.worldSize;
    if (rankCount - 1U > MAX_HCOM_PORT - port) {
        MMC_LOG_ERROR("Invalid ock.mmc.local_service.hcom_url: base port "
                      << port << " leaves no room for " << rankCount << " ranks; the maximum allowed base port is "
                      << (MAX_HCOM_PORT - (rankCount - 1U)) << " (65535 - (world_size - 1))");
        return MMC_INVALID_PARAM;
    }
    return MMC_OK;
}

uint64_t ClientConfig::ResolveMemoryAlignment(bool standalone, const std::string &protocol)
{
    if (standalone) {
        return DRAM_SIZE_ALIGNMENT;
    }
    constexpr uint64_t GB_SIZE_ALIGNMENT = 1073741824; // 1GB
    if (protocol == "device_rdma" || protocol == "device_urma" || protocol == "device_sdma") {
        return GB_SIZE_ALIGNMENT;
    }
    return DRAM_SIZE_ALIGNMENT;
}

Result ClientConfig::AlignAndValidateMemorySizes(mmc_local_service_config_t &config, uint64_t alignment)
{
    constexpr uint64_t GB_SIZE_ALIGNMENT = 1073741824; // 1GB
    auto align_up = [](uint64_t size, uint64_t align) {
        if (size == 0)
            return size;
        return (size + align - 1) / align * align;
    };

    config.localDRAMSize = align_up(config.localDRAMSize, alignment);
    config.localMaxDRAMSize = align_up(config.localMaxDRAMSize, alignment);
    config.localHBMSize = align_up(config.localHBMSize, alignment);
    config.localMaxHBMSize = align_up(config.localMaxHBMSize, alignment);

    const char *alignLabel = (alignment == GB_SIZE_ALIGNMENT) ? "1GB" : "2MB";
    if (config.localMaxDRAMSize > MAX_DRAM_SIZE) {
        MMC_LOG_ERROR("After alignment " << alignLabel << ", ock.mmc.local_service.max.dram.size("
                                         << config.localMaxDRAMSize << ") exceeds (" << MAX_DRAM_SIZE << ")");
        return MMC_INVALID_PARAM;
    }
    if (config.localMaxDRAMSize < config.localDRAMSize) {
        MMC_LOG_ERROR("ock.mmc.local_service.max.dram.size(" << config.localMaxDRAMSize
                                                             << ") is smaller than ock.mmc.local_service.dram.size("
                                                             << config.localDRAMSize << ")");
        return MMC_INVALID_PARAM;
    }
    if (config.localHBMSize > MAX_HBM_SIZE) {
        MMC_LOG_ERROR("After alignment " << alignLabel << ", ock.mmc.local_service.hbm.size(" << config.localHBMSize
                                         << ") exceeds (" << MAX_HBM_SIZE << ")");
        return MMC_INVALID_PARAM;
    }
    if (config.localMaxHBMSize > MAX_HBM_SIZE) {
        MMC_LOG_ERROR("After alignment " << alignLabel << ", ock.mmc.local_service.max.hbm.size("
                                         << config.localMaxHBMSize << ") exceeds (" << MAX_HBM_SIZE << ")");
        return MMC_INVALID_PARAM;
    }
    if (config.localMaxHBMSize < config.localHBMSize) {
        MMC_LOG_ERROR("ock.mmc.local_service.max.hbm.size(" << config.localMaxHBMSize
                                                            << ") is smaller than ock.mmc.local_service.hbm.size("
                                                            << config.localHBMSize << ");");
        return MMC_INVALID_PARAM;
    }

    MMC_LOG_INFO("After alignment " << alignLabel << ", ock.mmc.local_service.dram.size is " << config.localDRAMSize
                                    << ", ock.mmc.local_service.max.dram.size is " << config.localMaxDRAMSize);
    MMC_LOG_INFO("After alignment " << alignLabel << ", ock.mmc.local_service.hbm.size is " << config.localHBMSize
                                    << ", ock.mmc.local_service.max.hbm.size is " << config.localMaxHBMSize);
    return MMC_OK;
}

Result ClientConfig::ValidateLocalServiceConfig(mmc_local_service_config_t &config)
{
    MMC_RETURN_ERROR(ValidateHcomDerivedPort(config), "invalid hcom_url port configuration");

    MMC_VALIDATE_RETURN(!config.storageEnabled || config.localDRAMSize > 0,
                        "Conflicting configuration: ock.mmc.local_service.dram.size = 0 and "
                        "ock.mmc.local_service.storage.enabled = true",
                        MMC_INVALID_PARAM);

    const bool standalone = std::string(config.deploymentMode) == "standalone";
    const std::string protocol(config.dataOpType);
    const uint64_t alignment = ResolveMemoryAlignment(standalone, protocol);

    constexpr uint64_t GB_SIZE_ALIGNMENT = 1073741824; // 1GB
    MMC_LOG_DEBUG("Before alignment " << (alignment == GB_SIZE_ALIGNMENT ? "1GB" : "2MB")
                                      << ", ock.mmc.local_service.dram.size is " << config.localDRAMSize
                                      << ", ock.mmc.local_service.max.dram.size is " << config.localMaxDRAMSize
                                      << ", ock.mmc.local_service.hbm.size is " << config.localHBMSize
                                      << ", ock.mmc.local_service.max.hbm.size is " << config.localMaxHBMSize);

    MMC_RETURN_ERROR(AlignAndValidateMemorySizes(config, alignment), "Invalid local service memory size configuration");

    if (MmcSmemBmHelper::ResolveSmemBmFlags(protocol, config.localDRAMSize, config.localHBMSize, config.flags,
                                            standalone) != MMC_OK) {
        MMC_LOG_ERROR("Invalid protocol and memory config, protocol is " << protocol << ", dramSize is "
                                                                         << config.localDRAMSize << ", hbmSize is "
                                                                         << config.localHBMSize);
        return MMC_INVALID_PARAM;
    }

    MMC_VALIDATE_RETURN(ValidateTLSConfig(config.accTlsConfig) == MMC_OK, "Invalid acc_link TLS config",
                        MMC_INVALID_PARAM);
    MMC_VALIDATE_RETURN(ValidateTLSConfig(config.hcomTlsConfig) == MMC_OK, "Invalid hcom TLS config",
                        MMC_INVALID_PARAM);
    MMC_VALIDATE_RETURN(ValidateTLSConfig(config.configStoreTlsConfig) == MMC_OK, "Invalid config store TLS config",
                        MMC_INVALID_PARAM);

    return MMC_OK;
}

} // namespace mmc
} // namespace ock
