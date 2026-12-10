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
#ifndef MF_HYBRID_MMC_SMEM_BM_HELPER_H
#define MF_HYBRID_MMC_SMEM_BM_HELPER_H

#include <algorithm>
#include <string>
#include <vector>
#include "config/mmc_functions.h"
#include "mmc_logger.h"
#include "mmc_def.h"
#include "mmc_types.h"
#include "smem_bm_def.h"

namespace ock {
namespace mmc {
class MmcSmemBmHelper {
public:
    static inline smem_bm_data_op_type TransSingleDataOpType(const std::string &dataOpType)
    {
        if (dataOpType == "device_sdma") {
            return SMEMB_DATA_OP_SDMA;
        }
        if (dataOpType == "device_rdma") {
            return SMEMB_DATA_OP_DEVICE_RDMA;
        }
        if (dataOpType == "device_urma") {
            return SMEMB_DATA_OP_DEVICE_URMA;
        }
        if (dataOpType == "host_tcp") {
            return SMEMB_DATA_OP_HOST_TCP;
        }
        if (dataOpType == "host_rdma") {
            return SMEMB_DATA_OP_HOST_RDMA;
        }
        if (dataOpType == "host_urma") {
            return SMEMB_DATA_OP_HOST_URMA;
        }
        if (dataOpType == "host_shm") {
            return SMEMB_DATA_OP_HOST_SHM;
        }
        return SMEMB_DATA_OP_BUTT;
    }

    static inline Result ParseSmemBmProtocol(const std::string &protocol, smem_bm_data_op_type &dataOpType,
                                             std::string &tagOpInfo)
    {
        std::vector<std::string> layers;
        SplitStr(protocol, ":", layers);
        dataOpType = static_cast<smem_bm_data_op_type>(0U);
        tagOpInfo.clear();
        std::string parsedTagOpInfo;
        bool hasEnabledLayer = false;
        bool hasLayer = false;
        for (const auto &layer : layers) {
            if (!layer.empty()) {
                const auto layerOpType = TransSingleDataOpType(layer);
                if (layerOpType == SMEMB_DATA_OP_BUTT) {
                    MMC_LOG_ERROR("ParseSmemBmProtocol invalid protocol layer, layer: " << layer
                                                                                        << ", protocol: " << protocol);
                    return MMC_INVALID_PARAM;
                }
                dataOpType = static_cast<smem_bm_data_op_type>(dataOpType | layerOpType);
                hasEnabledLayer = true;
            }
            if (hasLayer) {
                parsedTagOpInfo.push_back(':');
            }
            hasLayer = true;
            parsedTagOpInfo.append(layer);
        }

        if (!hasEnabledLayer) {
            MMC_LOG_ERROR("ParseSmemBmProtocol no enabled protocol layer, protocol: " << protocol);
            return MMC_INVALID_PARAM;
        }
        if (layers.size() > 1U) {
            tagOpInfo = parsedTagOpInfo;
        }
        return MMC_OK;
    }

    // 独立部署由 deployment_mode=standalone 声明，有 DRAM 贡献的进程推导为 provider，零内存进程推导为 proxy，两种角色均要求 HBM 为 0
    static inline Result DeriveStandaloneRoleFlags(uint64_t localDRAMSize, uint64_t localHBMSize,
                                                   uint32_t &derivedFlags)
    {
        derivedFlags = 0;
        if (localDRAMSize > 0U && localHBMSize == 0U) {
            derivedFlags = SMEM_BM_FLAG_MULTI_NPU_PROVIDER;
            return MMC_OK;
        }
        if (localDRAMSize == 0U && localHBMSize == 0U) {
            derivedFlags = SMEM_BM_FLAG_CREATE_FOR_PROXY;
            return MMC_OK;
        }
        MMC_LOG_ERROR("Invalid standalone memory config for provider/proxy role, dramSize: "
                      << localDRAMSize << ", hbmSize: " << localHBMSize);
        return MMC_INVALID_PARAM;
    }

    static inline Result ResolveSmemBmFlags(const std::string &dataOpType, uint64_t localDRAMSize,
                                            uint64_t localHBMSize, uint32_t &flags, bool standalone)
    {
        smem_bm_data_op_type opType = SMEMB_DATA_OP_BUTT;
        std::string tagOpInfo;
        if (ParseSmemBmProtocol(dataOpType, opType, tagOpInfo) != MMC_OK) {
            return MMC_INVALID_PARAM;
        }
        (void)opType;
        (void)tagOpInfo;

        constexpr uint32_t providerProxyFlagMask = SMEM_BM_FLAG_CREATE_FOR_PROXY | SMEM_BM_FLAG_MULTI_NPU_PROVIDER;
        if ((flags & providerProxyFlagMask) == providerProxyFlagMask) {
            MMC_LOG_ERROR("Provider and proxy flags are mutually exclusive, flags: 0x" << std::hex << flags);
            return MMC_INVALID_PARAM;
        }

        if (!standalone) {
            if ((flags & providerProxyFlagMask) != 0U) {
                MMC_LOG_ERROR("Role flags set for non standalone deployment, flags: 0x" << std::hex << flags);
                return MMC_INVALID_PARAM;
            }
            return MMC_OK;
        }

        uint32_t derivedFlags = 0;
        MMC_RETURN_ERROR(DeriveStandaloneRoleFlags(localDRAMSize, localHBMSize, derivedFlags),
                         "Invalid standalone memory config for provider/proxy role, dramSize: "
                             << localDRAMSize << ", hbmSize: " << localHBMSize);

        if ((flags & providerProxyFlagMask) != 0U && (flags & providerProxyFlagMask) != derivedFlags) {
            MMC_LOG_ERROR("Role flags conflict with derived role, flags: 0x" << std::hex << flags << ", derived: 0x"
                                                                             << derivedFlags);
            return MMC_INVALID_PARAM;
        }
        flags |= derivedFlags;
        return MMC_OK;
    }

    static inline smem_tls_config TransSmemTlsConfig(const mmc_tls_config &config)
    {
        smem_tls_config smemConfig = {};
        smemConfig.tlsEnable = config.tlsEnable;
        std::copy_n(config.caPath, SMEM_TLS_PATH_SIZE, smemConfig.caPath);
        std::copy_n(config.crlPath, SMEM_TLS_PATH_SIZE, smemConfig.crlPath);
        std::copy_n(config.certPath, SMEM_TLS_PATH_SIZE, smemConfig.certPath);
        std::copy_n(config.keyPath, SMEM_TLS_PATH_SIZE, smemConfig.keyPath);
        std::copy_n(config.keyPassPath, SMEM_TLS_PATH_SIZE, smemConfig.keyPassPath);
        std::copy_n(config.packagePath, SMEM_TLS_PATH_SIZE, smemConfig.packagePath);
        std::copy_n(config.decrypterLibPath, SMEM_TLS_PATH_SIZE, smemConfig.decrypterLibPath);

        return smemConfig;
    }

    static inline smem_bm_deployment_mode TransSmemDeploymentMode(const std::string &deploymentMode)
    {
        if (deploymentMode == "standalone") {
            return SMEM_BM_DEPLOYMENT_MODE_STANDALONE;
        }
        return SMEM_BM_DEPLOYMENT_MODE_IN_PROCESS;
    }
};

} // namespace mmc
} // namespace ock
#endif // MF_HYBRID_MMC_SMEM_BM_HELPER_H
