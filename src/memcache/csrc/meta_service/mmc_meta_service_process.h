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
#ifndef MMC_META_SERVICE_PROCESS_H
#define MMC_META_SERVICE_PROCESS_H

#include <csignal>

#include "mmc_leader_election.h"
#include "mmc_configuration.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstack-usage="
#pragma GCC diagnostic ignored "-Wfloat-equal"
#include "mmc_http_server.h"
#pragma GCC diagnostic pop

#include "mmc_meta_service.h"

namespace ock {
namespace mmc {

class MmcMetaServiceProcess {
public:
    static MmcMetaServiceProcess &getInstance()
    {
        static MmcMetaServiceProcess meta;
        return meta;
    }
    MmcMetaServiceProcess() = default;
    ~MmcMetaServiceProcess() = default;
    MmcMetaServiceProcess(const MmcMetaServiceProcess &) = delete;
    MmcMetaServiceProcess &operator=(const MmcMetaServiceProcess &) = delete;

    int Setup(const mmc_meta_service_config_t &config);
    int MainForExecutable();
    int MainForPython();

private:
    int StartLeaderElection();

    int InitDiagnostics();
    void WaitForExitSignal();

    static bool CheckIsRunning();
    int LoadConfig();
    int ValidateConfig() const;
    void ResolveAllUrlDomains();
    static int ExtractIpPortFromUrl(const std::string &url, std::string &ip, uint16_t &port);
    static void RegisterSignal();
    static void SignalInterruptHandler(const int signal);
    static void RegisterFatalSignal();
    static void FatalSignalHandler(int signal, siginfo_t *info, void *ucontext);
    static int InitLogger(const mmc_meta_service_config_t &options);
    void InitPtracer();
    void StartConfigPolling();
    static acc::AccTlsOption BuildMetricsTlsOption(const mmc_meta_service_config_t &config);
    int ValidateMetaServiceReady() const;
    int ResolveAndValidateHttpUrl(std::string &host, uint16_t &port) const;
    int CreateAndStartHttpServer(const std::string &host, uint16_t port);
    int StartHttpServer();
    void Exit();

    mmc_meta_service_config_t config_{};
    std::string ptraceDumpPath_;
    bool isSetupConfig_{false};
    MmcMetaService *metaService_{};
    MmcMetaServiceLeaderElection *leaderElection_{};
    MmcHttpServer *httpServer_{};
    time_t lastConfigMtime_{0};
};

} // namespace mmc
} // namespace ock

#endif
