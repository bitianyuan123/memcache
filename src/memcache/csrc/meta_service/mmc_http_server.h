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

#ifndef MEM_HTTP_SERVER_H
#define MEM_HTTP_SERVER_H

#include <atomic>

#include "mmc_http_runtime.h"

#include "mmc_rest_api_facade.h"

namespace ock {
namespace mmc {

struct MmcHttpServerTlsConfig {
    acc::AccTlsOption tlsOption;
    std::string sslLibPath;
    std::string decrypterLibPath;
};

class MmcHttpServer {
public:
    MmcHttpServer(const std::string &host, const uint16_t port, const MmcRestApiFacadePtr &restApiFacade,
                  const MmcHttpServerTlsConfig &tlsConfig = {})
        : host_(host), port_(port), restApiFacade_(restApiFacade), server_(acc::AccHttpServer::Create()),
          tlsOption_(tlsConfig.tlsOption), sslLibPath_(tlsConfig.sslLibPath),
          decrypterLibPath_(tlsConfig.decrypterLibPath)
    {
        RegisterUrls();
    }

    ~MmcHttpServer();

    bool Start();

    void Stop();

    bool IsRunning() const
    {
        return running_.load();
    }

    MmcHttpServer(const MmcHttpServer &) = delete;
    MmcHttpServer &operator=(const MmcHttpServer &) = delete;

private:
    Result RemoveEvictedKeys(const std::vector<std::string> &keys, uint32_t flags, size_t &numEvicted,
                             size_t &numMarked);
    int32_t HandleGetMetadata(acc::AccHttpRequestContext &ctx);
    int32_t HandlePutMetadata(acc::AccHttpRequestContext &ctx);
    int32_t HandleDeleteMetadata(acc::AccHttpRequestContext &ctx);
    int32_t HandleDeleteKey(acc::AccHttpRequestContext &ctx);
    int32_t HandleDeleteAllKeys(acc::AccHttpRequestContext &ctx);
    int32_t HandleGetAllKeys(acc::AccHttpRequestContext &ctx);
    int32_t HandleQueryKey(acc::AccHttpRequestContext &ctx);
    int32_t HandleBatchQueryKeys(acc::AccHttpRequestContext &ctx);
    int32_t HandleEvict(acc::AccHttpRequestContext &ctx);
    int32_t HandlePrefetch(acc::AccHttpRequestContext &ctx);
    void RegisterCapacityEndpoints();
    int32_t HandleQuerySegment(acc::AccHttpRequestContext &ctx);
    int32_t HandleSubmitDrain(acc::AccHttpRequestContext &ctx);
    int32_t HandleQueryDrain(acc::AccHttpRequestContext &ctx);
    int32_t HandleCancelDrain(acc::AccHttpRequestContext &ctx);
    void RegisterTraceMetricsEndpoints();

    void RegisterUrls();
    void RegisterHealthCheckEndpoint();
    void RegisterDataManagementEndpoints();
    void RegisterSegmentManagementEndpoints();
    void RegisterDrainJobEndpoints();
    void RegisterMetricsEndpoint();
    void RegisterMfClusterStatusEndpoint();
    bool SetupTls();

    std::atomic<bool> running_{false};
    std::string host_;
    uint16_t port_;
    MmcRestApiFacadePtr restApiFacade_;
    acc::AccHttpServerPtr server_;
    acc::AccTlsOption tlsOption_;
    std::string sslLibPath_;
    std::string decrypterLibPath_;
};

} // namespace mmc
} // namespace ock

#endif
