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

#include "mmc_meta_service_process.h"

#include <csignal>
#include <chrono>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <iostream>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include <pybind11/embed.h>
#include <pybind11/numpy.h>
#pragma GCC diagnostic pop

#include "spdlogger4c.h"
#include "spdlogger.h"
#include "mf_out_logger.h"

#include "mmc_configuration.h"
#include "mmc_env.h"
#include "mmc_logger.h"
#include "mmc_meta_service.h"
#include "mmc_ptracer.h"
#include "mmc_ip_validator.h"

namespace ock {
namespace mmc {
static volatile sig_atomic_t g_processExitRequested = 0;
static volatile sig_atomic_t g_receivedExitSignal = 0;
const std::string PROTOCOL_HTTP = "http://";
constexpr std::chrono::milliseconds PROCESS_EXIT_POLL_INTERVAL{100u};

int MmcMetaServiceProcess::MainForExecutable()
{
    pybind11::scoped_interpreter guard{};
    pybind11::gil_scoped_release release;

    // Python 方式启动已经在解释器中，不能再次创建解释器
    return MainForPython();
}

int MmcMetaServiceProcess::MainForPython()
{
    g_processExitRequested = 0;
    g_receivedExitSignal = 0;

    if (CheckIsRunning()) {
        std::cerr << "Error, meta service is already running." << std::endl;
        return -1;
    }

    if (!isSetupConfig_) {
        if (LoadConfig() != 0) {
            std::cerr << "Error, failed to load config." << std::endl;
            return -1;
        }
    }

    RegisterSignal();
    RegisterFatalSignal();

    ptracer_config_t ptraceConfig{.tracerType = 1, .dumpFilePath = "/var/log/memfabric_hybrid"};
    const auto result = ptracer_init(&ptraceConfig);
    if (result != MMC_OK) {
        std::cout << "Warning, init ptracer module failed, result: " << result
                  << ", error msg: " << ptracer_get_last_err_msg() << std::endl;
    }

    if (InitLogger(config_)) {
        std::cerr << "Error, failed to init logger." << std::endl;
        return -1;
    }

    if (config_.haEnable) {
        leaderElection_ = new (std::nothrow)
            MmcMetaServiceLeaderElection("leader_election", META_POD_NAME, META_NAMESPACE, META_LEASE_NAME);
        if (leaderElection_ == nullptr || leaderElection_->Start(config_) != MMC_OK) {
            std::cerr << "Error, failed to start meta service leader election." << std::endl;
            Exit();
            return -1;
        }
    }

    metaService_ = new (std::nothrow) MmcMetaService("meta_service");
    if (metaService_ == nullptr || metaService_->Start(config_) != MMC_OK) {
        std::cerr << "Error, failed to start MmcMetaService." << std::endl;
        Exit();
        return -1;
    }

    if (StartHttpServer() != MMC_OK) {
        std::cerr << "Error, failed to start the HTTP Service." << std::endl;
        Exit();
        return -1;
    }

    MMC_AUDIT_LOG("Meta Service launched successfully");
    while (g_processExitRequested == 0) {
        std::this_thread::sleep_for(PROCESS_EXIT_POLL_INTERVAL);
    }

    std::cout << "Received exit signal[" << g_receivedExitSignal << "]" << std::endl;
    Exit();

    MMC_AUDIT_LOG("Meta Service stopped");

    return 0;
}

int MmcMetaServiceProcess::Setup(const mmc_meta_service_config_t &config)
{
    const auto oldConfig = config_;
    const auto oldIsSetupConfig = isSetupConfig_;
    config_ = config;
    ResolveAllUrlDomains();
    isSetupConfig_ = true;
    if (ValidateConfig() != 0) {
        // recover old config
        config_ = oldConfig;
        isSetupConfig_ = oldIsSetupConfig;
        return -1;
    }
    return 0;
}

bool MmcMetaServiceProcess::CheckIsRunning()
{
    const std::string filePath = "/tmp/mmc_meta_service";
    const std::string fileName = filePath + ".lock";
    const int fd = open(fileName.c_str(), O_WRONLY | O_CREAT, 0600);
    if (fd < 0) {
        std::cerr << "Open file " << fileName.c_str() << " failed, error message is " << strerror(errno) << "."
                  << std::endl;
        return true;
    }
    flock lock{};
    lock.l_type = F_WRLCK;
    lock.l_start = 0;
    lock.l_whence = SEEK_SET;
    lock.l_len = 0;
    const auto ret = fcntl(fd, F_SETLK, &lock);
    if (ret < 0) {
        std::cerr << "Fail to start mmc_meta_service, process lock file is locked." << std::endl;
        close(fd);
        return true;
    }
    return false;
}

int MmcMetaServiceProcess::LoadConfig()
{
    MetaServiceConfig configManager;
    if (MMC_META_CONF_PATH.empty()) {
        std::cout << "[WARNING] MMC_META_CONFIG_PATH is not set. "
                  << "All configuration items use default values." << std::endl;
    } else {
        // Read configuration from config file
        const auto confPath = MMC_META_CONF_PATH;
        if (!configManager.LoadFromFile(confPath)) {
            std::cerr << "Failed to load config from file" << std::endl;
            return -1;
        }
        const std::vector<std::string> validationError = configManager.ValidateConf();
        if (!validationError.empty()) {
            std::cerr << "Wrong configuration in file <" << confPath
                      << ">, because of following mistakes:" << std::endl;
            for (auto &item : validationError) {
                std::cout << item << std::endl;
            }
            return -1;
        }
    }
    configManager.GetMetaServiceConfig(config_);

    if (ValidateConfig() != 0) {
        std::cerr << "Error, invalid config." << std::endl;
        return -1;
    }
    return 0;
}

void MmcMetaServiceProcess::ResolveAllUrlDomains()
{
    MMC_LOG_INFO("start resolving all URL domains.");
    std::string discoveryURL = config_.discoveryURL;
    std::string configStoreURL = config_.configStoreURL;
    std::string httpURL = config_.httpURL;

    discoveryURL = Configuration::ResolveUrlField(discoveryURL, "discoveryURL");
    configStoreURL = Configuration::ResolveUrlField(configStoreURL, "configStoreURL");
    httpURL = Configuration::ResolveUrlField(httpURL, "httpURL");

    SafeCopy(discoveryURL, config_.discoveryURL, sizeof(config_.discoveryURL));
    SafeCopy(configStoreURL, config_.configStoreURL, sizeof(config_.configStoreURL));
    SafeCopy(httpURL, config_.httpURL, sizeof(config_.httpURL));
}

int MmcMetaServiceProcess::ValidateConfig() const
{
    if (config_.logLevel < DEBUG_LEVEL || config_.logLevel >= BUTT_LEVEL) {
        std::cerr << "Invalid log level." << std::endl;
        return -1;
    }
    if (MetaServiceConfig::ValidateTLSConfig(config_.accTlsConfig) != MMC_OK) {
        std::cerr << "Invalid tls config." << std::endl;
        return -1;
    }
    if (MetaServiceConfig::ValidateTLSConfig(config_.configStoreTlsConfig) != MMC_OK) {
        std::cerr << "Invalid tls config." << std::endl;
        return -1;
    }
    if (MetaServiceConfig::ValidateLogPathConfig(config_.logPath) != MMC_OK) {
        std::cerr << "Invalid log path, please check 'ock.mmc.log_path' " << std::endl;
        return -1;
    }

    return 0;
}

void MmcMetaServiceProcess::RegisterSignal()
{
    struct sigaction action{};
    action.sa_handler = SignalInterruptHandler;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGINT, &action, nullptr) != 0) {
        std::cerr << "Register SIGINT handler failed" << std::endl;
    }

    if (sigaction(SIGTERM, &action, nullptr) != 0) {
        std::cerr << "Register SIGTERM handler failed" << std::endl;
    }
}

void MmcMetaServiceProcess::SignalInterruptHandler(const int signal)
{
    g_receivedExitSignal = signal;
    g_processExitRequested = 1;
}

void MmcMetaServiceProcess::RegisterFatalSignal()
{
    struct sigaction action {};
    action.sa_sigaction = FatalSignalHandler;
    action.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&action.sa_mask);

    const int fatalSignals[] = {SIGABRT, SIGBUS, SIGSEGV, SIGFPE, SIGILL, SIGSYS};
    for (int sig : fatalSignals) {
        if (sigaction(sig, &action, nullptr) != 0) {
            std::cerr << "Register fatal signal " << sig << " handler failed" << std::endl;
        }
    }

    // SIGPIPE is an expected runtime event: log and continue, do not terminate
    struct sigaction pipeAction {};
    pipeAction.sa_sigaction = FatalSignalHandler;
    pipeAction.sa_flags = SA_SIGINFO;
    sigemptyset(&pipeAction.sa_mask);
    if (sigaction(SIGPIPE, &pipeAction, nullptr) != 0) {
        std::cerr << "Register SIGPIPE handler failed" << std::endl;
    }
}

namespace {
void PrintSignalInfo(siginfo_t *info)
{
    MMC_LOG_ERROR_SIGNAL_SAFE("============================ SIGINFO ============================\n");
    MMC_LOG_SIGNAL_SAFE(
        "Fatal signal caught, signo=%d code=%d errno=%d sender_pid=%d sender_uid=%u addr=%p addr_lsb=%d\n",
        info->si_signo, info->si_code, info->si_errno, info->si_pid, static_cast<unsigned int>(info->si_uid),
        info->si_addr, info->si_addr_lsb);

#ifdef si_pkey
    MMC_LOG_SIGNAL_SAFE("pkey=%d\n", info->si_pkey);
#endif
#ifdef si_call_addr
    MMC_LOG_SIGNAL_SAFE("call_addr=%p\n", info->si_call_addr);
#endif
}

void DumpProcFile(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return;
    }
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        ock::mmc::LogSignalSafe(buf, static_cast<size_t>(n));
    }
    close(fd);
}

void PrintRegistersX86(void *ucontext)
{
#if defined(__x86_64__)
    auto *ctx = static_cast<ucontext_t *>(ucontext);
    const greg_t *gregs = ctx->uc_mcontext.gregs;
    struct RegisterField {
        const char *name;
        int index;
    };
    const RegisterField kFields[] = {
        {"rax", REG_RAX}, {"rbx", REG_RBX}, {"rcx", REG_RCX},    {"rdx", REG_RDX},       {"rsi", REG_RSI},
        {"rdi", REG_RDI}, {"rbp", REG_RBP}, {"rsp", REG_RSP},    {"r8", REG_R8},         {"r9", REG_R9},
        {"r10", REG_R10}, {"r11", REG_R11}, {"r12", REG_R12},    {"r13", REG_R13},       {"r14", REG_R14},
        {"r15", REG_R15}, {"rip", REG_RIP}, {"eflags", REG_EFL}, {"trapno", REG_TRAPNO}, {"err", REG_ERR},
        {"cr2", REG_CR2},
    };
    constexpr int kFieldCount = static_cast<int>(sizeof(kFields) / sizeof(kFields[0]));
    constexpr int kRegsPerLine = 4;
    for (int i = 0; i < kFieldCount; i++) {
        const char *sep = (i % kRegsPerLine == kRegsPerLine - 1 || i == kFieldCount - 1) ? "\n" : " ";
        MMC_LOG_SIGNAL_SAFE("%s=0x%016llx%s", kFields[i].name, static_cast<unsigned long long>(gregs[kFields[i].index]),
                            sep);
    }
#else
    (void)ucontext;
#endif
}

void PrintRegistersAarch64(void *ucontext)
{
#if defined(__aarch64__)
    auto *ctx = static_cast<ucontext_t *>(ucontext);
    const mcontext_t &mc = ctx->uc_mcontext;
    constexpr int kGeneralRegCount = 31; // x0..x30, x29 即 fp、x30 即 lr
    constexpr int kRegsPerLine = 4;
    for (int i = 0; i < kGeneralRegCount; i++) {
        const char *sep = (i % kRegsPerLine == kRegsPerLine - 1 || i == kGeneralRegCount - 1) ? "\n" : " ";
        MMC_LOG_SIGNAL_SAFE("x%d=0x%016llx%s", i, static_cast<unsigned long long>(mc.regs[i]), sep);
    }
    MMC_LOG_SIGNAL_SAFE("sp=0x%016llx pc=0x%016llx pstate=0x%016llx\n", static_cast<unsigned long long>(mc.sp),
                        static_cast<unsigned long long>(mc.pc), static_cast<unsigned long long>(mc.pstate));
#else
    (void)ucontext;
#endif
}

void PrintRegisters(void *ucontext)
{
    MMC_LOG_ERROR_SIGNAL_SAFE("============================ REGISTERS ============================\n");
    if (ucontext == nullptr) {
        MMC_LOG_SIGNAL_SAFE("ucontext is null, skip register dump\n");
        return;
    }
    PrintRegistersX86(ucontext);
    PrintRegistersAarch64(ucontext);
}

void PrintUsage()
{
    MMC_LOG_ERROR_SIGNAL_SAFE("============================ USAGE ============================\n");
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        MMC_LOG_SIGNAL_SAFE("cpu_user=%ld.%06lds cpu_sys=%ld.%06lds maxrss_kb=%ld minflt=%ld majflt=%ld "
                            "inblock=%ld oublock=%ld nvcsw=%ld nivcsw=%ld\n",
                            static_cast<long>(usage.ru_utime.tv_sec), static_cast<long>(usage.ru_utime.tv_usec),
                            static_cast<long>(usage.ru_stime.tv_sec), static_cast<long>(usage.ru_stime.tv_usec),
                            static_cast<long>(usage.ru_maxrss), static_cast<long>(usage.ru_minflt),
                            static_cast<long>(usage.ru_majflt), static_cast<long>(usage.ru_inblock),
                            static_cast<long>(usage.ru_oublock), static_cast<long>(usage.ru_nvcsw),
                            static_cast<long>(usage.ru_nivcsw));
    }
    DumpProcFile("/proc/loadavg");
    DumpProcFile("/proc/meminfo");
}

void PrintMemoryMaps()
{
    MMC_LOG_ERROR_SIGNAL_SAFE("============================ MEMORY MAPS ============================\n");
    DumpProcFile("/proc/self/maps");
}

void PrintBacktrace()
{
    MMC_LOG_ERROR_SIGNAL_SAFE("============================ BACKTRACE ============================\n");

    constexpr unsigned int kBacktraceWatchdogSeconds = 2;
    struct sigaction watchdogAction {};
    struct sigaction oldAction {};
    watchdogAction.sa_handler = [](int) { raise(SIGQUIT); };
    sigaction(SIGALRM, &watchdogAction, &oldAction);
    alarm(kBacktraceWatchdogSeconds);

    void *btBuf[64];
    int btSize = backtrace(btBuf, 64);
    backtrace_symbols_fd(btBuf, btSize, GetSignalLogFd());

    alarm(0);
    sigaction(SIGALRM, &oldAction, nullptr);
}
} // namespace

void MmcMetaServiceProcess::FatalSignalHandler(int sig, siginfo_t *info, void *ucontext)
{
    PrintSignalInfo(info);
    PrintRegisters(ucontext);
    PrintUsage();
    PrintBacktrace();
    PrintMemoryMaps();

    if (sig == SIGPIPE) {
        return;
    }

    // Fatal signal: restore default action and re-raise to produce a core dump
    struct sigaction action {};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    sigaction(sig, &action, nullptr);
    (void)raise(sig);
}

int MmcMetaServiceProcess::InitLogger(const mmc_meta_service_config_t &options)
{
    const std::string logPath = std::string(options.logPath) + "/logs/mmc-meta.log";
    const std::string logAuditPath = std::string(options.logPath) + "/logs/mmc-meta-audit.log";

    std::cout << "Meta service log level " << options.logLevel << ", log path: " << logPath
              << ", audit log path: " << logAuditPath << ", log rotation file size: " << options.logRotationFileSize
              << ", log rotation file count: " << options.logRotationFileCount << std::endl;

    auto ret = MmcOutLogger::Instance().SetLogLevel(static_cast<LogLevel>(options.logLevel));
    if (ret != 0) {
        std::cerr << "Failed to set log level " << options.logLevel << std::endl;
        return -1;
    }
    mf::OutLogger::Instance().SetLogLevel(static_cast<mf::LogLevel>(options.logLevel));
    ret = SPDLOG_Init(logPath.c_str(), options.logLevel, options.logRotationFileSize, options.logRotationFileCount);
    if (ret != 0) {
        std::cerr << "Failed to init spdlog, error: " << SPDLOG_GetLastErrorMessage() << std::endl;
        return -1;
    }
    MmcOutLogger::Instance().SetExternalLogFunction(SPDLOG_LogMessage);
    mf::OutLogger::Instance().SetExternalLogFunction(SPDLOG_LogMessage);
    ret = SPDLOG_AuditInit(logAuditPath.c_str(), options.logRotationFileSize, options.logRotationFileCount);
    if (ret != 0) {
        std::cerr << "Failed to init audit spdlog, error: " << SPDLOG_GetLastErrorMessage() << std::endl;
        return -1;
    }
    MmcOutLogger::Instance().SetExternalAuditLogFunction(SPDLOG_AuditLogMessage);

    return 0;
}

int MmcMetaServiceProcess::ExtractIpPortFromUrl(const std::string &url, std::string &ip, uint16_t &port)
{
    std::string hostPortStr = url;
    const size_t protocolPos = url.find("://");
    /* config protocol header */
    if (protocolPos != std::string::npos) {
        const size_t httpPos = url.find(PROTOCOL_HTTP);
        /* config protocol header, but not http, return error code */
        if (httpPos == std::string::npos) {
            MMC_LOG_ERROR("http URL: protol " << PROTOCOL_HTTP << " not found.");
            return MMC_INVALID_PARAM;
        }
        hostPortStr = url.substr(PROTOCOL_HTTP.length());
    } else {
        MMC_LOG_WARN("metrics URL: protocol not found, use http.");
    }

    /* verify ip and port using IpAddressParserMgr to support both IPv4 and IPv6 */
    auto parser = IpAddressParserMgr::getInstance().CreateParser(hostPortStr);
    if (parser == nullptr) {
        MMC_LOG_ERROR("Invalid http URL, failed to create socket address parser");
        return MMC_INVALID_PARAM;
    }

    if (!parser->IsInitialized()) {
        MMC_LOG_ERROR("Invalid http URL, socket address parser initialization failed");
        return MMC_INVALID_PARAM;
    }

    ip = parser->GetIp();
    port = parser->GetPort();
    return MMC_OK;
}

int MmcMetaServiceProcess::StartHttpServer()
{
    MMC_VALIDATE_RETURN(metaService_ != nullptr, "metaService not been initialized", MMC_ERROR);
    auto metaMgrProxyPtr = metaService_->GetMetaMgrProxy();
    MMC_VALIDATE_RETURN(metaMgrProxyPtr != nullptr, "metaMgrProxy is nullptr", MMC_ERROR);
    auto metaManagerPtr = metaMgrProxyPtr->GetMetaManager();
    MMC_VALIDATE_RETURN(metaManagerPtr != nullptr, "metaManager is nullptr", MMC_ERROR);

    std::string host;
    uint16_t port;
    auto ret = ExtractIpPortFromUrl(config_.httpURL, host, port);
    if (ret != MMC_OK) {
        MMC_LOG_ERROR("Extract ip and port from http URL: " << config_.httpURL << " failed");
        return ret;
    }

    MMC_LOG_TRACE("Starting HTTP server on " << host << ":" << port);
    if (leaderElection_ == nullptr) {
        MMC_LOG_INFO("HA snapshot provider will return default state because leader election is not initialized");
    }

    try {
        const auto haSnapshotProvider = [this]() {
            RestHaSnapshot snapshot;
            if (leaderElection_ == nullptr) {
                MMC_LOG_INFO(
                    "HA snapshot provider will return default state because leader election is not initialized");
                return snapshot;
            }

            const MmcHaSnapshot haSnapshot = leaderElection_->GetSnapshot();
            snapshot.role = haSnapshot.role;
            snapshot.haState = haSnapshot.haState;
            snapshot.leaderPresent = haSnapshot.leaderPresent;
            snapshot.leaderAddress = haSnapshot.leaderAddress;
            snapshot.viewVersion = haSnapshot.viewVersion;
            return snapshot;
        };
        MmcRestApiFacadePtr restApiFacade =
            MmcMakeRef<MmcRestApiFacade>(metaService_, metaMgrProxyPtr, haSnapshotProvider);
        MMC_VALIDATE_RETURN(restApiFacade != nullptr, "rest api facade is nullptr", MMC_ERROR);
        httpServer_ = new MmcHttpServer(host, port, restApiFacade);
        httpServer_->Start();
        return MMC_OK;
    } catch (const std::exception &e) {
        MMC_LOG_ERROR("Failed to start HTTP server: " << e.what());
        return MMC_ERROR;
    }
}

void MmcMetaServiceProcess::Exit()
{
    if (metaService_ != nullptr) {
        metaService_->Stop();
    }
    if (leaderElection_ != nullptr) {
        leaderElection_->Stop();
    }
    if (httpServer_ != nullptr) {
        httpServer_->Stop();
        delete httpServer_;
        httpServer_ = nullptr;
    }
    ptracer_uninit();
}

} // namespace mmc
} // namespace ock
