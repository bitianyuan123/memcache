/*
 * Copyright (c) Huawei Technologies Co., Ltd. 2025-2026. All rights reserved.
 * MemCache_Hybrid is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "mmc_meta_net_client.h"
#include "nlohmann/json.hpp"
#include "mock_mmc_http_client.h"

#include "mmc_blob_allocator.h"
#include "mmc_meta_common.h"
#include "mmc_http_server.h"
#include "mmc_meta_metric_manager.h"
#include "mmc_meta_service.h"
#include "mmc_msg_client_meta.h"
#include "mmc_ref.h"
#include "mmc_rest_api_facade.h"
#include "common/mmc_functions.h"

using namespace testing;
using namespace std;
using namespace ock::mmc;

constexpr char kHttpMetaKey[] = "http-contract-metadata";
constexpr char kHttpAllocKey[] = "http-contract-key";
constexpr char kHttpLocalHost[] = "127.0.0.1";
constexpr char kHttpTcpUrlPrefix[] = "tcp://127.0.0.1:";
constexpr char kHttpMetadataValue[] = "metadata-value-1";
constexpr char kHttpHbmSegmentName[] = "rank-0-hbm";
constexpr char kHttpDramSegmentName[] = "rank-0-dram";
constexpr uint64_t kHttpSegmentCapacityBytes = 65536;
constexpr uint32_t kHttpRankId = 0;
constexpr int kHttpStartRetryCount = 20;
constexpr uint16_t kHttpTestPortBase = 30000;
constexpr uint16_t kHttpTestPortStride = 20;
constexpr int kHttpWaitRetryCount = 50;
constexpr int kHttpWaitIntervalMs = 20;
constexpr int kHttpLogRotationFileCount = 20;
constexpr int kHttpEvictThresholdHigh = 70;
constexpr int kHttpEvictThresholdLow = 60U;
constexpr size_t kBytesPerKilobyte = 1024;
constexpr size_t kKilobytesPerMegabyte = 1024;
constexpr size_t kHttpLogRotationFileSizeMb = 2;
constexpr size_t kHttpLogRotationFileSize = kHttpLogRotationFileSizeMb * kKilobytesPerMegabyte * kBytesPerKilobyte;
constexpr pid_t kHttpPidModuloBase = 1000;
constexpr int kHttpCandidatePortAttemptStride = 3;
constexpr int kHttpDefaultSocketProtocol = 0;
constexpr uint16_t kHttpInvalidPort = 0;
constexpr int kHttpStatusOk = 200;
constexpr int kHttpStatusBadRequest = 400;
constexpr in_port_t kHttpEphemeralPort = 0;
constexpr int kHttpDiscoveryPortOffset = 0;
constexpr int kHttpConfigStorePortOffset = 1;
constexpr int kHttpServerPortOffset = 2;
constexpr uint32_t kHttpInitInfoRankId = 0;
constexpr int kHttpAllocOffset = 0;
constexpr uint64_t kHttpExpectedBlobCount = 1;
constexpr size_t kHttpExpectedBlobCountSize = 1U;
constexpr size_t kHttpExpectedSegmentCount = 2U;
constexpr size_t kHttpFirstItemIndex = 0U;
constexpr size_t kHttpSecondItemIndex = 1U;
constexpr int kHttpSegmentStatusOk = 1;
constexpr uint64_t kHttpZeroUsedBytes = 0U;
constexpr double kHttpNpuUsageRatioExpected = 0.5;
constexpr double kHttpCpuUsageRatioExpected = 0.0;

uint16_t BuildCandidatePort(int attempt, int offset)
{
    return static_cast<uint16_t>(kHttpTestPortBase + (getpid() % kHttpPidModuloBase) * kHttpTestPortStride +
                                 attempt * kHttpCandidatePortAttemptStride + offset);
}

class MmcMetaServiceHttpTest : public testing::Test {
public:
    MmcMetaServiceHttpTest() = default;

    void SetUp() override;
    void TearDown() override;

protected:
    static uint16_t GetFreePort();
    static void CopyUrl(const std::string &url, char *dest);
    static std::shared_ptr<MmcHttpResponse> WaitForResponse(MockMmcHttpClient &client, const std::string &path);

    void StartService();
    void MountSegments();
    void PrepareAllocatedKey();
    void StartHttpServer();

protected:
    uint16_t discoveryPort_{kHttpInvalidPort};
    uint16_t configStorePort_{kHttpInvalidPort};
    uint16_t httpPort_{kHttpInvalidPort};
    mmc_meta_service_config_t metaServiceConfig_{};
    MmcMetaServicePtr metaService_;
    MmcMetaMgrProxyPtr metaMgrProxy_;
    MmcMetaManagerPtr metaManager_;
    MmcRestApiFacadePtr restApiFacade_;
    std::unique_ptr<MmcHttpServer> httpServer_;
};

uint16_t MmcMetaServiceHttpTest::GetFreePort()
{
    const int socketFd = ::socket(AF_INET, SOCK_STREAM, kHttpDefaultSocketProtocol);
    if (socketFd < 0) {
        return kHttpInvalidPort;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = kHttpEphemeralPort;
    if (::bind(socketFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(socketFd);
        return kHttpInvalidPort;
    }

    socklen_t addrLen = sizeof(addr);
    if (::getsockname(socketFd, reinterpret_cast<sockaddr *>(&addr), &addrLen) != 0) {
        ::close(socketFd);
        return kHttpInvalidPort;
    }

    ::close(socketFd);
    return ntohs(addr.sin_port);
}

void MmcMetaServiceHttpTest::CopyUrl(const std::string &url, char *dest)
{
    for (size_t i = 0; i < url.size(); ++i) {
        dest[i] = url[i];
    }
    dest[url.size()] = '\0';
}

std::shared_ptr<MmcHttpResponse> MmcMetaServiceHttpTest::WaitForResponse(MockMmcHttpClient &client,
                                                                         const std::string &path)
{
    for (int i = 0; i < kHttpWaitRetryCount; ++i) {
        auto response = client.Get(path);
        if (response && response->status == kHttpStatusOk) {
            return response;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kHttpWaitIntervalMs));
    }
    return nullptr;
}

void MmcMetaServiceHttpTest::StartService()
{
    for (int attempt = 0; attempt < kHttpStartRetryCount; ++attempt) {
        discoveryPort_ = BuildCandidatePort(attempt, kHttpDiscoveryPortOffset);
        configStorePort_ = BuildCandidatePort(attempt, kHttpConfigStorePortOffset);

        metaService_ = MmcMakeRef<MmcMetaService>("httpMetaService");
        ASSERT_NE(metaService_, nullptr);

        metaServiceConfig_ = {};
        metaServiceConfig_.logLevel = INFO_LEVEL;
        metaServiceConfig_.logRotationFileSize = kHttpLogRotationFileSize;
        metaServiceConfig_.logRotationFileCount = kHttpLogRotationFileCount;
        metaServiceConfig_.evictThresholdHigh = kHttpEvictThresholdHigh;
        metaServiceConfig_.evictThresholdLow = kHttpEvictThresholdLow;
        metaServiceConfig_.haEnable = false;
        metaServiceConfig_.lruShardCount = MMC_DEFAULT_META_LRU_SHARD_COUNT;
        metaServiceConfig_.accTlsConfig.tlsEnable = false;
        metaServiceConfig_.asyncFlushIntervalMs = 1000UL;
        metaServiceConfig_.asyncFlushBatchLimit = 8UL;
        // mmc_meta_service_config_t no longer has localSsdSize

        const std::string discoveryUrl = std::string(kHttpTcpUrlPrefix) + std::to_string(discoveryPort_);
        const std::string configStoreUrl = std::string(kHttpTcpUrlPrefix) + std::to_string(configStorePort_);
        CopyUrl(discoveryUrl, metaServiceConfig_.discoveryURL);
        CopyUrl(configStoreUrl, metaServiceConfig_.configStoreURL);

        if (metaService_->Start(metaServiceConfig_) == MMC_OK) {
            metaMgrProxy_ = metaService_->GetMetaMgrProxy();
            ASSERT_NE(metaMgrProxy_, nullptr);
            metaManager_ = metaMgrProxy_->GetMetaManager();
            ASSERT_NE(metaManager_, nullptr);
            return;
        }

        if (metaService_ != nullptr) {
            metaService_->Stop();
        }
        metaService_ = nullptr;
        metaMgrProxy_ = nullptr;
        metaManager_ = nullptr;
    }

    FAIL() << "Failed to start meta service after retries";
}

void MmcMetaServiceHttpTest::MountSegments()
{
    std::vector<MmcLocation> locations;
    locations.emplace_back(kHttpRankId, MEDIA_HBM);
    locations.emplace_back(kHttpRankId, MEDIA_DRAM);

    std::vector<MmcLocalMemlInitInfo> initInfos;
    initInfos.push_back(MmcLocalMemlInitInfo{kHttpInitInfoRankId, kHttpSegmentCapacityBytes});
    initInfos.push_back(MmcLocalMemlInitInfo{kHttpInitInfoRankId, kHttpSegmentCapacityBytes});

    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobMap;
    ASSERT_EQ(metaManager_->Mount(locations, initInfos, blobMap, StorageOptions{}), MMC_OK);
}

void MmcMetaServiceHttpTest::PrepareAllocatedKey()
{
    AllocRequest allocRequest(
        kHttpAllocKey, AllocOptions(SIZE_32K, kHttpExpectedBlobCount, MEDIA_HBM, {kHttpRankId}, kHttpAllocOffset),
        GenerateOperateId(kHttpRankId), kHttpRankId);
    AllocResponse allocResponse;
    ASSERT_EQ(metaMgrProxy_->Alloc(allocRequest, allocResponse), MMC_OK);
    ASSERT_EQ(allocResponse.numBlobs_, kHttpExpectedBlobCount);
    ASSERT_EQ(allocResponse.blobs_.size(), kHttpExpectedBlobCountSize);

    const auto &allocatedBlob = allocResponse.blobs_[kHttpFirstItemIndex];
    UpdateRequest updateRequest(MMC_WRITE_OK, kHttpAllocKey, allocatedBlob.rank_, allocatedBlob.mediaType_,
                                allocRequest.operateId_);
    Response updateResponse;
    ASSERT_EQ(metaMgrProxy_->UpdateState(updateRequest, updateResponse), MMC_OK);
    ASSERT_EQ(updateResponse.ret_, MMC_OK);
}

void MmcMetaServiceHttpTest::StartHttpServer()
{
    restApiFacade_ = MmcMakeRef<MmcRestApiFacade>(metaService_.Get(), metaMgrProxy_, nullptr);
    ASSERT_NE(restApiFacade_, nullptr);

    for (int attempt = 0; attempt < kHttpStartRetryCount; ++attempt) {
        httpPort_ = BuildCandidatePort(attempt, kHttpServerPortOffset);

        httpServer_ = std::make_unique<MmcHttpServer>(kHttpLocalHost, httpPort_, restApiFacade_);
        ASSERT_TRUE(httpServer_->Start());

        MockMmcHttpClient client(kHttpLocalHost, httpPort_);
        if (WaitForResponse(client, "/health") != nullptr) {
            return;
        }

        httpServer_->Stop();
        httpServer_.reset();
    }

    FAIL() << "Failed to start HTTP server after retries";
}

void MmcMetaServiceHttpTest::SetUp()
{
    StartService();
    MountSegments();
    PrepareAllocatedKey();
    StartHttpServer();
}

void MmcMetaServiceHttpTest::TearDown()
{
    if (httpServer_ != nullptr) {
        httpServer_->Stop();
        httpServer_.reset();
    }
    if (metaService_ != nullptr) {
        metaService_->Stop();
    }
}

TEST_F(MmcMetaServiceHttpTest, RoutesContract)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    auto healthResponse = WaitForResponse(client, "/health");
    ASSERT_NE(healthResponse, nullptr);
    ASSERT_EQ(healthResponse->status, kHttpStatusOk);
    auto healthJson = nlohmann::json::parse(healthResponse->body);
    EXPECT_EQ(healthJson.at("status"), "ok");
    EXPECT_EQ(healthJson.at("role"), "unknown");
    EXPECT_EQ(healthJson.at("ha_state"), "unknown");
    EXPECT_TRUE(healthJson.at("service_ready").get<bool>());

    auto livezResponse = WaitForResponse(client, "/livez");
    ASSERT_NE(livezResponse, nullptr);
    ASSERT_EQ(livezResponse->status, kHttpStatusOk);
    EXPECT_EQ(livezResponse->body, "ok");

    auto roleResponse = WaitForResponse(client, "/role");
    ASSERT_NE(roleResponse, nullptr);
    EXPECT_EQ(roleResponse->body, "unknown");

    auto haStatusResponse = WaitForResponse(client, "/ha_status");
    ASSERT_NE(haStatusResponse, nullptr);
    EXPECT_EQ(haStatusResponse->body, "unknown");

    auto leaderResponse = WaitForResponse(client, "/leader");
    ASSERT_NE(leaderResponse, nullptr);
    auto leaderJson = nlohmann::json::parse(leaderResponse->body);
    EXPECT_FALSE(leaderJson.at("present").get<bool>());

    auto putResponse = client.Put(std::string("/metadata?key=") + kHttpMetaKey, kHttpMetadataValue, "text/plain");
    ASSERT_NE(putResponse, nullptr);
    EXPECT_EQ(putResponse->body, "metadata updated");

    auto getMetadataResponse = WaitForResponse(client, std::string("/metadata?key=") + kHttpMetaKey);
    ASSERT_NE(getMetadataResponse, nullptr);
    EXPECT_EQ(getMetadataResponse->body, kHttpMetadataValue);

    auto queryKeyResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryKeyResponse, nullptr);
    auto queryKeyJson = nlohmann::json::parse(queryKeyResponse->body);
    EXPECT_EQ(queryKeyJson.at("key"), kHttpAllocKey);
    EXPECT_TRUE(queryKeyJson.at("valid").get<bool>());
    EXPECT_EQ(queryKeyJson.at("size").get<uint64_t>(), SIZE_32K);
    EXPECT_EQ(queryKeyJson.at("numBlobs").get<uint64_t>(), kHttpExpectedBlobCount);
    EXPECT_EQ(queryKeyJson.at("blobs").size(), kHttpExpectedBlobCountSize);
    EXPECT_EQ(queryKeyJson.at("blobs").at(kHttpFirstItemIndex).at("rank").get<uint32_t>(), kHttpRankId);
    EXPECT_EQ(queryKeyJson.at("blobs").at(kHttpFirstItemIndex).at("medium"), "HBM");

    auto batchQueryResponse =
        WaitForResponse(client, std::string("/batch_query_keys?keys=") + kHttpAllocKey + ",missing-key");
    ASSERT_NE(batchQueryResponse, nullptr);
    auto batchQueryJson = nlohmann::json::parse(batchQueryResponse->body);
    EXPECT_TRUE(batchQueryJson.at("success").get<bool>());
    ASSERT_EQ(batchQueryJson.at("data").size(), kHttpExpectedSegmentCount);
    EXPECT_EQ(batchQueryJson.at("data").at(kHttpFirstItemIndex).at("key"), kHttpAllocKey);
    EXPECT_TRUE(batchQueryJson.at("data").at(kHttpFirstItemIndex).at("valid").get<bool>());
    EXPECT_FALSE(batchQueryJson.at("data").at(kHttpSecondItemIndex).at("valid").get<bool>());

    auto allKeysResponse = WaitForResponse(client, "/get_all_keys");
    ASSERT_NE(allKeysResponse, nullptr);
    EXPECT_EQ(allKeysResponse->body, std::string(kHttpAllocKey) + "\n");

    auto allSegmentsResponse = WaitForResponse(client, "/get_all_segments");
    ASSERT_NE(allSegmentsResponse, nullptr);
    EXPECT_EQ(allSegmentsResponse->body, std::string(kHttpHbmSegmentName) + "\n" + kHttpDramSegmentName + "\n");

    auto querySegmentResponse = WaitForResponse(client, std::string("/query_segment?segment=") + kHttpHbmSegmentName);
    ASSERT_NE(querySegmentResponse, nullptr);
    auto querySegmentJson = nlohmann::json::parse(querySegmentResponse->body);
    EXPECT_EQ(querySegmentJson.at("segment"), kHttpHbmSegmentName);
    EXPECT_EQ(querySegmentJson.at("medium"), "HBM");
    EXPECT_EQ(querySegmentJson.at("total_bytes").get<uint64_t>(), kHttpSegmentCapacityBytes);
    EXPECT_EQ(querySegmentJson.at("used_bytes").get<uint64_t>(), SIZE_32K);
    EXPECT_EQ(querySegmentJson.at("remaining_bytes").get<uint64_t>(), kHttpSegmentCapacityBytes - SIZE_32K);

    auto segmentStatusResponse =
        WaitForResponse(client, std::string("/api/v1/segments/status?segment=") + kHttpHbmSegmentName);
    ASSERT_NE(segmentStatusResponse, nullptr);
    auto segmentStatusJson = nlohmann::json::parse(segmentStatusResponse->body);
    EXPECT_TRUE(segmentStatusJson.at("success").get<bool>());
    EXPECT_EQ(segmentStatusJson.at("segment"), kHttpHbmSegmentName);
    EXPECT_EQ(segmentStatusJson.at("status").get<int>(), kHttpSegmentStatusOk);
    EXPECT_EQ(segmentStatusJson.at("status_name"), "OK");

    auto capacityUsageResponse = WaitForResponse(client, "/api/v1/capacity/usage");
    ASSERT_NE(capacityUsageResponse, nullptr);
    auto capacityUsageJson = nlohmann::json::parse(capacityUsageResponse->body);
    EXPECT_TRUE(capacityUsageJson.at("data_source_ready").get<bool>());
    EXPECT_FALSE(capacityUsageJson.at("degraded").get<bool>());
    EXPECT_EQ(capacityUsageJson.at("npu").at("total_bytes").get<uint64_t>(), kHttpSegmentCapacityBytes);
    EXPECT_EQ(capacityUsageJson.at("npu").at("used_bytes").get<uint64_t>(), SIZE_32K);
    EXPECT_EQ(capacityUsageJson.at("npu").at("free_bytes").get<uint64_t>(), kHttpSegmentCapacityBytes - SIZE_32K);
    EXPECT_DOUBLE_EQ(capacityUsageJson.at("npu").at("usage_ratio").get<double>(), kHttpNpuUsageRatioExpected);
    EXPECT_EQ(capacityUsageJson.at("cpu").at("total_bytes").get<uint64_t>(), kHttpSegmentCapacityBytes);
    EXPECT_EQ(capacityUsageJson.at("cpu").at("used_bytes").get<uint64_t>(), kHttpZeroUsedBytes);
    EXPECT_EQ(capacityUsageJson.at("cpu").at("free_bytes").get<uint64_t>(), kHttpSegmentCapacityBytes);
    EXPECT_DOUBLE_EQ(capacityUsageJson.at("cpu").at("usage_ratio").get<double>(), kHttpCpuUsageRatioExpected);

    auto segmentRemainingResponse = WaitForResponse(client, "/api/v1/capacity/segment_remaining");
    ASSERT_NE(segmentRemainingResponse, nullptr);
    auto segmentRemainingJson = nlohmann::json::parse(segmentRemainingResponse->body);
    EXPECT_TRUE(segmentRemainingJson.at("data_source_ready").get<bool>());
    EXPECT_FALSE(segmentRemainingJson.at("degraded").get<bool>());
    ASSERT_EQ(segmentRemainingJson.at("segments").size(), kHttpExpectedSegmentCount);
    EXPECT_EQ(segmentRemainingJson.at("segments").at(kHttpFirstItemIndex).at("segment_name"), kHttpHbmSegmentName);
    EXPECT_EQ(segmentRemainingJson.at("segments").at(kHttpSecondItemIndex).at("segment_name"), kHttpDramSegmentName);

    auto removeAllKeysResponse = client.Delete("/all_keys");
    ASSERT_NE(removeAllKeysResponse, nullptr);
    auto removeAllKeysJson = nlohmann::json::parse(removeAllKeysResponse->body);
    EXPECT_TRUE(removeAllKeysJson.at("success").get<bool>());
    EXPECT_EQ(removeAllKeysJson.at("message"), "all keys deleted");

    auto allKeysAfterRemoveAllResponse = WaitForResponse(client, "/get_all_keys");
    ASSERT_NE(allKeysAfterRemoveAllResponse, nullptr);
    EXPECT_EQ(allKeysAfterRemoveAllResponse->body, "");

    // Wait for async blob cleanup from RemoveAll to finish
    usleep(200000U);

    PrepareAllocatedKey();

    auto removeKeyResponse = client.Delete(std::string("/key?key=") + kHttpAllocKey);
    ASSERT_NE(removeKeyResponse, nullptr);
    auto removeKeyJson = nlohmann::json::parse(removeKeyResponse->body);
    EXPECT_TRUE(removeKeyJson.at("success").get<bool>());
    EXPECT_EQ(removeKeyJson.at("message"), "key deleted");

    auto queryRemovedKeyResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryRemovedKeyResponse, nullptr);
    auto queryRemovedKeyJson = nlohmann::json::parse(queryRemovedKeyResponse->body);
    EXPECT_FALSE(queryRemovedKeyJson.at("success").get<bool>());
    EXPECT_EQ(queryRemovedKeyJson.at("error_message"), "Key not found");

    auto drainJobResponse = client.Post("/api/v1/drain_jobs", "{}", "application/json");
    ASSERT_NE(drainJobResponse, nullptr);
    auto drainJobJson = nlohmann::json::parse(drainJobResponse->body);
    EXPECT_FALSE(drainJobJson.at("success").get<bool>());
    EXPECT_EQ(drainJobJson.at("error_message"), "Missing or invalid 'node_label' in request body");

    auto deleteMetadataResponse = client.Delete(std::string("/metadata?key=") + kHttpMetaKey);
    ASSERT_NE(deleteMetadataResponse, nullptr);
    EXPECT_EQ(deleteMetadataResponse->body, "metadata deleted");

    auto missingMetadataResponse = WaitForResponse(client, std::string("/metadata?key=") + kHttpMetaKey);
    ASSERT_NE(missingMetadataResponse, nullptr);
    auto missingMetadataJson = nlohmann::json::parse(missingMetadataResponse->body);
    EXPECT_FALSE(missingMetadataJson.at("success").get<bool>());
    EXPECT_EQ(missingMetadataJson.at("error_message"), "Metadata key not found");
}

TEST_F(MmcMetaServiceHttpTest, MetricsContract)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    auto metricsResponse = WaitForResponse(client, "/metrics");
    ASSERT_NE(metricsResponse, nullptr);
    EXPECT_NE(metricsResponse->body.find("memcache_alloc_requests_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_alloc_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_get_requests_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_get_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_get_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_get_requests_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_get_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_get_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_stored_keys"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_segment_capacity_bytes"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_get_all_keys_requests_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_get_all_keys_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_total_capacity_bytes"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_query_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_query_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_query_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_query_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_remove_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_remove_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_remove_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_remove_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_remove_all_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_update_state_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_update_state_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_update_state_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_update_state_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_exist_key_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_exist_key_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_exist_key_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_batch_exist_key_not_found_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_mount_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_unmount_successes_total"), std::string::npos);
    EXPECT_NE(metricsResponse->body.find("memcache_local_first_fallback_total"), std::string::npos);

    const MmcMetaMetricSnapshot snapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    std::ostringstream expectedSummary;
    expectedSummary
        << "keys=" << kHttpExpectedBlobCount << " evict=" << snapshot.evictCount << " rewarm=" << snapshot.rewarmCount
        << " rewarm_fail=" << snapshot.rewarmFailCount << " rewarm_bytes_total=" << snapshot.rewarmBytesCount
        << " rewarm_bytes_current=" << snapshot.rewarmBytesCurrent << " flush_blobs=" << snapshot.asyncFlushBlobAdded
        << " flush_bytes=" << snapshot.asyncFlushBlobBytes << " get_hit_dram=" << snapshot.getHitDramCount
        << " get_hit_ssd=" << snapshot.getHitSsdCount << " query_hit_keys=" << snapshot.queryHitKeysCount
        << " hbm_used=" << FormatUsageHuman(SIZE_32K, kHttpSegmentCapacityBytes)
        << " dram_used=" << FormatUsageHuman(kHttpZeroUsedBytes, kHttpSegmentCapacityBytes)
        << " ssd_used=" << FormatUsageHuman(kHttpZeroUsedBytes, kHttpZeroUsedBytes)
        << " alloc_req=" << snapshot.allocRequestCount << " alloc_success=" << snapshot.allocSuccessCount
        << " alloc_fail=" << snapshot.allocFailureCount << " local_first_fallback=" << snapshot.localFirstFallbackCount
        << " batch_alloc_req=" << snapshot.batchAllocRequestCount
        << " batch_alloc_success=" << snapshot.batchAllocSuccessCount
        << " batch_alloc_fail=" << snapshot.batchAllocFailureCount << " get_req=" << snapshot.getRequestCount
        << " get_success=" << snapshot.getSuccessCount << " get_fail=" << snapshot.getFailureCount
        << " get_not_found=" << snapshot.getNotFoundCount << " batch_get_req=" << snapshot.batchGetRequestCount
        << " batch_get_success=" << snapshot.batchGetSuccessCount << " batch_get_fail=" << snapshot.batchGetFailureCount
        << " batch_get_not_found=" << snapshot.batchGetNotFoundCount << " remove_req=" << snapshot.removeRequestCount
        << " remove_success=" << snapshot.removeSuccessCount << " remove_fail=" << snapshot.removeFailureCount
        << " remove_not_found=" << snapshot.removeNotFoundCount
        << " batch_remove_req=" << snapshot.batchRemoveRequestCount
        << " batch_remove_success=" << snapshot.batchRemoveSuccessCount
        << " batch_remove_fail=" << snapshot.batchRemoveFailureCount
        << " batch_remove_not_found=" << snapshot.batchRemoveNotFoundCount
        << " remove_all_req=" << snapshot.removeAllRequestCount
        << " remove_all_success=" << snapshot.removeAllSuccessCount
        << " remove_all_fail=" << snapshot.removeAllFailureCount
        << " update_state_req=" << snapshot.updateStateRequestCount
        << " update_state_success=" << snapshot.updateStateSuccessCount
        << " update_state_fail=" << snapshot.updateStateFailureCount
        << " update_state_not_found=" << snapshot.updateStateNotFoundCount
        << " batch_update_state_req=" << snapshot.batchUpdateStateRequestCount
        << " batch_update_state_success=" << snapshot.batchUpdateStateSuccessCount
        << " batch_update_state_fail=" << snapshot.batchUpdateStateFailureCount
        << " batch_update_state_not_found=" << snapshot.batchUpdateStateNotFoundCount
        << " query_req=" << snapshot.queryRequestCount << " query_success=" << snapshot.querySuccessCount
        << " query_fail=" << snapshot.queryFailureCount << " query_not_found=" << snapshot.queryNotFoundCount
        << " batch_query_req=" << snapshot.batchQueryRequestCount
        << " batch_query_success=" << snapshot.batchQuerySuccessCount
        << " batch_query_fail=" << snapshot.batchQueryFailureCount
        << " batch_query_not_found=" << snapshot.batchQueryNotFoundCount
        << " get_all_keys_req=" << snapshot.getAllKeysRequestCount
        << " get_all_keys_success=" << snapshot.getAllKeysSuccessCount
        << " get_all_keys_fail=" << snapshot.getAllKeysFailureCount
        << " exist_key_req=" << snapshot.existKeyRequestCount << " exist_key_success=" << snapshot.existKeySuccessCount
        << " exist_key_fail=" << snapshot.existKeyFailureCount
        << " exist_key_not_found=" << snapshot.existKeyNotFoundCount
        << " batch_exist_key_req=" << snapshot.batchExistKeyRequestCount
        << " batch_exist_key_success=" << snapshot.batchExistKeySuccessCount
        << " batch_exist_key_fail=" << snapshot.batchExistKeyFailureCount
        << " batch_exist_key_not_found=" << snapshot.batchExistKeyNotFoundCount
        << " mount_req=" << snapshot.mountRequestCount << " mount_success=" << snapshot.mountSuccessCount
        << " mount_fail=" << snapshot.mountFailureCount << " unmount_req=" << snapshot.unmountRequestCount
        << " unmount_success=" << snapshot.unmountSuccessCount << " unmount_fail=" << snapshot.unmountFailureCount;

    auto summaryResponse = WaitForResponse(client, "/metrics/summary");
    ASSERT_NE(summaryResponse, nullptr);
    EXPECT_NE(summaryResponse->body.find(expectedSummary.str()), std::string::npos);
}

TEST_F(MmcMetaServiceHttpTest, QueryHitKeysCountsSingleBatchAndExports)
{
    constexpr uint64_t expectedHits = 3;
    const auto before = MmcMetaMetricManager::GetInstance().GetSnapshot();
    QueryRequest missingRequest("query-hit-missing");
    QueryResponse missingResponse;
    EXPECT_EQ(metaMgrProxy_->Query(missingRequest, missingResponse), MMC_UNMATCHED_KEY);
    EXPECT_EQ(MmcMetaMetricManager::GetInstance().GetSnapshot().queryHitKeysCount, before.queryHitKeysCount);
    QueryRequest singleRequest(kHttpAllocKey);
    singleRequest.flag_ = GET_KEY_INFO_FOR_LAYER_WISE;
    QueryResponse singleResponse;
    ASSERT_EQ(metaMgrProxy_->Query(singleRequest, singleResponse), MMC_OK);
    ASSERT_TRUE(singleResponse.queryInfo_.valid_);
    BatchQueryRequest batchRequest({kHttpAllocKey, "query-hit-missing", kHttpAllocKey});
    batchRequest.flag_ = GET_KEY_INFO_FOR_LAYER_WISE;
    BatchQueryResponse batchResponse;
    ASSERT_EQ(metaMgrProxy_->BatchQuery(batchRequest, batchResponse), MMC_OK);
    ASSERT_EQ(batchResponse.batchQueryInfos_.size(), batchRequest.keys_.size());
    EXPECT_TRUE(batchResponse.batchQueryInfos_[kHttpFirstItemIndex].valid_);
    EXPECT_FALSE(batchResponse.batchQueryInfos_[kHttpSecondItemIndex].valid_);
    const auto after = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(after.queryHitKeysCount, before.queryHitKeysCount + expectedHits);
    EXPECT_EQ(after.getHitDramCount, before.getHitDramCount);
    EXPECT_EQ(after.getHitSsdCount, before.getHitSsdCount);

    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    const auto summary = WaitForResponse(client, "/metrics/summary");
    ASSERT_NE(summary, nullptr);
    EXPECT_NE(summary->body.find(" query_hit_keys=" + std::to_string(after.queryHitKeysCount)), std::string::npos);
    const auto prometheus = WaitForResponse(client, "/metrics");
    ASSERT_NE(prometheus, nullptr);
    EXPECT_NE(prometheus->body.find("memcache_query_hit_keys_total " + std::to_string(after.queryHitKeysCount)),
              std::string::npos);
}

TEST_F(MmcMetaServiceHttpTest, BusinessCountersIgnoreInternalEndpoints)
{
    constexpr uint64_t queryRequestDelta = 3;
    constexpr uint64_t querySuccessDelta = 2;
    constexpr uint64_t notFoundDelta = 1;
    constexpr uint64_t batchRequestDelta = 1;
    constexpr uint64_t getAllKeysRequestDelta = 1;

    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    MmcMetaMetricSnapshot beforeSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();

    auto queryKeyResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryKeyResponse, nullptr);
    auto batchQueryResponse =
        WaitForResponse(client, std::string("/batch_query_keys?keys=") + kHttpAllocKey + ",missing-key");
    ASSERT_NE(batchQueryResponse, nullptr);
    auto allKeysResponse = WaitForResponse(client, "/get_all_keys");
    ASSERT_NE(allKeysResponse, nullptr);
    auto allSegmentsResponse = WaitForResponse(client, "/get_all_segments");
    ASSERT_NE(allSegmentsResponse, nullptr);
    auto querySegmentResponse = WaitForResponse(client, std::string("/query_segment?segment=") + kHttpHbmSegmentName);
    ASSERT_NE(querySegmentResponse, nullptr);

    MmcMetaMetricSnapshot afterBusinessSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterBusinessSnapshot.queryRequestCount, beforeSnapshot.queryRequestCount + queryRequestDelta);
    EXPECT_EQ(afterBusinessSnapshot.querySuccessCount, beforeSnapshot.querySuccessCount + querySuccessDelta);
    EXPECT_EQ(afterBusinessSnapshot.queryFailureCount, beforeSnapshot.queryFailureCount);
    EXPECT_EQ(afterBusinessSnapshot.queryNotFoundCount, beforeSnapshot.queryNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterBusinessSnapshot.batchQueryRequestCount, beforeSnapshot.batchQueryRequestCount + batchRequestDelta);
    EXPECT_EQ(afterBusinessSnapshot.batchQuerySuccessCount, beforeSnapshot.batchQuerySuccessCount + batchRequestDelta);
    EXPECT_EQ(afterBusinessSnapshot.batchQueryNotFoundCount, beforeSnapshot.batchQueryNotFoundCount);
    EXPECT_EQ(afterBusinessSnapshot.batchQueryFailureCount, beforeSnapshot.batchQueryFailureCount);
    EXPECT_EQ(afterBusinessSnapshot.getAllKeysRequestCount,
              beforeSnapshot.getAllKeysRequestCount + getAllKeysRequestDelta);
    EXPECT_EQ(afterBusinessSnapshot.getAllKeysSuccessCount,
              beforeSnapshot.getAllKeysSuccessCount + getAllKeysRequestDelta);
    EXPECT_EQ(afterBusinessSnapshot.getAllKeysFailureCount, beforeSnapshot.getAllKeysFailureCount);

    auto segmentStatusResponse =
        WaitForResponse(client, std::string("/api/v1/segments/status?segment=") + kHttpHbmSegmentName);
    ASSERT_NE(segmentStatusResponse, nullptr);
    auto capacityUsageResponse = WaitForResponse(client, "/api/v1/capacity/usage");
    ASSERT_NE(capacityUsageResponse, nullptr);
    auto segmentRemainingResponse = WaitForResponse(client, "/api/v1/capacity/segment_remaining");
    ASSERT_NE(segmentRemainingResponse, nullptr);
    auto metricsResponse = WaitForResponse(client, "/metrics");
    ASSERT_NE(metricsResponse, nullptr);
    auto summaryResponse = WaitForResponse(client, "/metrics/summary");
    ASSERT_NE(summaryResponse, nullptr);
    auto ptracerResponse = WaitForResponse(client, "/metrics/ptracer");
    ASSERT_NE(ptracerResponse, nullptr);
    auto healthResponse = WaitForResponse(client, "/health");
    ASSERT_NE(healthResponse, nullptr);
    auto roleResponse = WaitForResponse(client, "/role");
    ASSERT_NE(roleResponse, nullptr);
    auto haStatusResponse = WaitForResponse(client, "/ha_status");
    ASSERT_NE(haStatusResponse, nullptr);
    auto leaderResponse = WaitForResponse(client, "/leader");
    ASSERT_NE(leaderResponse, nullptr);

    MmcMetaMetricSnapshot afterInternalSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterInternalSnapshot.queryRequestCount, afterBusinessSnapshot.queryRequestCount);
    EXPECT_EQ(afterInternalSnapshot.queryFailureCount, afterBusinessSnapshot.queryFailureCount);
    EXPECT_EQ(afterInternalSnapshot.querySuccessCount, afterBusinessSnapshot.querySuccessCount);
    EXPECT_EQ(afterInternalSnapshot.queryNotFoundCount, afterBusinessSnapshot.queryNotFoundCount);
    EXPECT_EQ(afterInternalSnapshot.batchQueryRequestCount, afterBusinessSnapshot.batchQueryRequestCount);
    EXPECT_EQ(afterInternalSnapshot.batchQuerySuccessCount, afterBusinessSnapshot.batchQuerySuccessCount);
    EXPECT_EQ(afterInternalSnapshot.batchQueryNotFoundCount, afterBusinessSnapshot.batchQueryNotFoundCount);
    EXPECT_EQ(afterInternalSnapshot.batchQueryFailureCount, afterBusinessSnapshot.batchQueryFailureCount);
    EXPECT_EQ(afterInternalSnapshot.getAllKeysRequestCount, afterBusinessSnapshot.getAllKeysRequestCount);
    EXPECT_EQ(afterInternalSnapshot.getAllKeysSuccessCount, afterBusinessSnapshot.getAllKeysSuccessCount);
    EXPECT_EQ(afterInternalSnapshot.getAllKeysFailureCount, afterBusinessSnapshot.getAllKeysFailureCount);
}

TEST_F(MmcMetaServiceHttpTest, BatchQueryKeysIgnoresTrailingComma)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // Trailing comma: "http-contract-key," should resolve to exactly one key, not two.
    auto response = WaitForResponse(client, std::string("/batch_query_keys?keys=") + kHttpAllocKey + ",");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_TRUE(json.at("success").get<bool>());
    ASSERT_EQ(json.at("data").size(), kHttpExpectedBlobCountSize)
        << "Trailing comma should not produce an extra empty-key entry";
    EXPECT_EQ(json.at("data").at(kHttpFirstItemIndex).at("key"), kHttpAllocKey);
    EXPECT_TRUE(json.at("data").at(kHttpFirstItemIndex).at("valid").get<bool>());
}

TEST_F(MmcMetaServiceHttpTest, ProxyDuplicateAllocCountersTrackFailures)
{
    constexpr uint64_t requestDelta = 1;
    constexpr size_t batchDuplicateItemCount = 1U;
    const AllocOptions duplicateAllocOptions(SIZE_32K, kHttpExpectedBlobCount, MEDIA_HBM, {kHttpRankId},
                                             kHttpAllocOffset);

    MmcMetaMetricSnapshot beforeSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();

    AllocResponse duplicateAllocResponse;
    const AllocRequest duplicateAllocRequest(kHttpAllocKey, duplicateAllocOptions, GenerateOperateId(kHttpRankId),
                                             kHttpRankId);
    EXPECT_EQ(metaMgrProxy_->Alloc(duplicateAllocRequest, duplicateAllocResponse), MMC_DUPLICATED_OBJECT);

    MmcMetaMetricSnapshot afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.allocRequestCount, beforeSnapshot.allocRequestCount + requestDelta);
    EXPECT_EQ(afterSnapshot.allocSuccessCount, beforeSnapshot.allocSuccessCount);
    EXPECT_EQ(afterSnapshot.allocFailureCount, beforeSnapshot.allocFailureCount + requestDelta);

    beforeSnapshot = afterSnapshot;
    const std::vector<std::string> batchKeys{kHttpAllocKey};
    const std::vector<AllocOptions> batchOptions{duplicateAllocOptions};
    BatchAllocResponse batchAllocResponse;
    const BatchAllocRequest batchAllocRequest(batchKeys, batchOptions, 0, GenerateOperateId(kHttpRankId), kHttpRankId);
    EXPECT_EQ(metaMgrProxy_->BatchAlloc(batchAllocRequest, batchAllocResponse), MMC_OK);
    ASSERT_EQ(batchAllocResponse.results_.size(), batchDuplicateItemCount);
    EXPECT_EQ(batchAllocResponse.results_.at(kHttpFirstItemIndex), MMC_DUPLICATED_OBJECT);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.batchAllocRequestCount, beforeSnapshot.batchAllocRequestCount + requestDelta);
    EXPECT_EQ(afterSnapshot.batchAllocSuccessCount, beforeSnapshot.batchAllocSuccessCount);
    EXPECT_EQ(afterSnapshot.batchAllocFailureCount, beforeSnapshot.batchAllocFailureCount + requestDelta);
    EXPECT_EQ(afterSnapshot.allocRequestCount, beforeSnapshot.allocRequestCount + requestDelta);
    EXPECT_EQ(afterSnapshot.allocSuccessCount, beforeSnapshot.allocSuccessCount);
    EXPECT_EQ(afterSnapshot.allocFailureCount, beforeSnapshot.allocFailureCount + requestDelta);
}

TEST_F(MmcMetaServiceHttpTest, AllocAndBatchAllocDoNotRequireSeparatedStorageLookup)
{
    const std::string allocKey = "http-pure-alloc-key";
    const std::string batchAllocKey = "http-pure-batch-alloc-key";
    // Fixture 已在 HBM 中预分配一个 32 KiB blob；这里改用空闲的 DRAM，避免两次新增分配耗尽 64 KiB HBM。
    const AllocOptions options(SIZE_32K, kHttpExpectedBlobCount, MEDIA_DRAM, {kHttpRankId},
                               ALLOC_FLAGS_GVA_MALLOC_MASK);
    std::vector<std::pair<std::string, MmcMemBlobDesc>> storageBlobs;
    ASSERT_EQ(metaManager_->Mount({{kHttpRankId, MEDIA_DRAM}}, {{kHttpInitInfoRankId, kHttpSegmentCapacityBytes}},
                                  storageBlobs, StorageOptions{true, true}),
              MMC_OK);

    AllocRequest allocRequest(allocKey, options, GenerateOperateId(kHttpRankId), kHttpRankId);
    AllocResponse allocResponse;
    ASSERT_EQ(metaMgrProxy_->Alloc(allocRequest, allocResponse), MMC_OK);
    ASSERT_EQ(allocResponse.blobs_.size(), kHttpExpectedBlobCountSize);
    EXPECT_EQ(allocResponse.blobs_.front().size_, SIZE_32K);

    BatchAllocRequest batchAllocRequest({batchAllocKey}, {options}, ALLOC_FLAGS_GVA_MALLOC_MASK,
                                        GenerateOperateId(kHttpRankId), kHttpRankId);
    BatchAllocResponse batchAllocResponse;
    ASSERT_EQ(metaMgrProxy_->BatchAlloc(batchAllocRequest, batchAllocResponse), MMC_OK);
    ASSERT_EQ(batchAllocResponse.results_.size(), kHttpExpectedBlobCountSize);
    EXPECT_EQ(batchAllocResponse.results_.front(), MMC_OK);
    ASSERT_EQ(batchAllocResponse.blobs_.size(), kHttpExpectedBlobCountSize);
    ASSERT_EQ(batchAllocResponse.blobs_.front().size(), kHttpExpectedBlobCountSize);
    EXPECT_EQ(batchAllocResponse.blobs_.front().front().size_, SIZE_32K);

    EXPECT_EQ(metaManager_->Remove(allocKey), MMC_OK);
    EXPECT_EQ(metaManager_->Remove(batchAllocKey), MMC_OK);
}

TEST_F(MmcMetaServiceHttpTest, ProxyGetCountersTrackAttempts)
{
    constexpr uint64_t getRequestDelta = 4;
    constexpr uint64_t getSuccessDelta = 2;
    constexpr uint64_t getNotFoundDelta = 2;
    constexpr uint64_t batchGetRequestDelta = 1;

    const MmcMetaMetricSnapshot beforeSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();

    const std::string missingGetKey = "http-contract-missing-get-key";
    AllocResponse getResponse;
    const GetRequest getRequest(kHttpAllocKey, kHttpRankId, GenerateOperateId(kHttpRankId), true);
    EXPECT_EQ(metaMgrProxy_->Get(getRequest, getResponse), MMC_OK);

    AllocResponse missingGetResponse;
    const GetRequest missingGetRequest(missingGetKey, kHttpRankId, GenerateOperateId(kHttpRankId), true);
    EXPECT_EQ(metaMgrProxy_->Get(missingGetRequest, missingGetResponse), MMC_UNMATCHED_KEY);

    BatchAllocResponse batchGetResponse;
    const std::string missingBatchGetKey = "http-contract-missing-batch-get-key";
    const BatchGetRequest batchGetRequest({kHttpAllocKey, missingBatchGetKey}, kHttpRankId,
                                          GenerateOperateId(kHttpRankId));
    EXPECT_EQ(metaMgrProxy_->BatchGet(batchGetRequest, batchGetResponse), MMC_OK);
    ASSERT_EQ(batchGetResponse.results_.size(), kHttpExpectedSegmentCount);
    EXPECT_EQ(batchGetResponse.results_.at(kHttpFirstItemIndex), MMC_OK);
    EXPECT_EQ(batchGetResponse.results_.at(kHttpSecondItemIndex), MMC_UNMATCHED_KEY);

    const MmcMetaMetricSnapshot afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.getRequestCount, beforeSnapshot.getRequestCount + getRequestDelta);
    EXPECT_EQ(afterSnapshot.getSuccessCount, beforeSnapshot.getSuccessCount + getSuccessDelta);
    EXPECT_EQ(afterSnapshot.getFailureCount, beforeSnapshot.getFailureCount);
    EXPECT_EQ(afterSnapshot.getNotFoundCount, beforeSnapshot.getNotFoundCount + getNotFoundDelta);
    EXPECT_EQ(afterSnapshot.batchGetRequestCount, beforeSnapshot.batchGetRequestCount + batchGetRequestDelta);
    EXPECT_EQ(afterSnapshot.batchGetSuccessCount, beforeSnapshot.batchGetSuccessCount + batchGetRequestDelta);
    EXPECT_EQ(afterSnapshot.batchGetNotFoundCount, beforeSnapshot.batchGetNotFoundCount);
    EXPECT_EQ(afterSnapshot.batchGetFailureCount, beforeSnapshot.batchGetFailureCount);
}

TEST_F(MmcMetaServiceHttpTest, ProxySingleOpsTrackCounters)
{
    constexpr uint64_t pairRequestDelta = 2;
    constexpr uint64_t successDelta = 1;
    constexpr uint64_t notFoundDelta = 1;
    constexpr uint64_t singleRequestDelta = 1;

    const std::string missingExistKey = "http-contract-missing-exist-key";
    const std::string missingQueryKey = "http-contract-missing-query-key";
    const std::string missingRemoveKey = "http-contract-missing-remove-key";
    const std::string missingUpdateKey = "http-contract-missing-update-key";

    MmcMetaMetricSnapshot beforeSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();

    IsExistResponse existResponse;
    EXPECT_EQ(metaMgrProxy_->ExistKey(IsExistRequest(kHttpAllocKey), existResponse), MMC_OK);

    IsExistResponse missingExistResponse;
    EXPECT_EQ(metaMgrProxy_->ExistKey(IsExistRequest(missingExistKey), missingExistResponse), MMC_UNMATCHED_KEY);

    MmcMetaMetricSnapshot afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.existKeyRequestCount, beforeSnapshot.existKeyRequestCount + pairRequestDelta);
    EXPECT_EQ(afterSnapshot.existKeySuccessCount, beforeSnapshot.existKeySuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.existKeyNotFoundCount, beforeSnapshot.existKeyNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.existKeyFailureCount, beforeSnapshot.existKeyFailureCount);

    beforeSnapshot = afterSnapshot;
    QueryResponse queryResponse;
    EXPECT_EQ(metaMgrProxy_->Query(QueryRequest(kHttpAllocKey), queryResponse), MMC_OK);

    QueryResponse missingQueryResponse;
    EXPECT_EQ(metaMgrProxy_->Query(QueryRequest(missingQueryKey), missingQueryResponse), MMC_UNMATCHED_KEY);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.queryRequestCount, beforeSnapshot.queryRequestCount + pairRequestDelta);
    EXPECT_EQ(afterSnapshot.querySuccessCount, beforeSnapshot.querySuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.queryNotFoundCount, beforeSnapshot.queryNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.queryFailureCount, beforeSnapshot.queryFailureCount);

    beforeSnapshot = afterSnapshot;
    const uint64_t updateOperateId = GenerateOperateId(kHttpRankId);
    AllocResponse updateGetResponse;
    EXPECT_EQ(metaMgrProxy_->Get(GetRequest(kHttpAllocKey, kHttpRankId, updateOperateId, true), updateGetResponse),
              MMC_OK);

    Response updateResponse;
    EXPECT_EQ(
        metaMgrProxy_->UpdateState(
            UpdateRequest(MMC_READ_FINISH, kHttpAllocKey, kHttpRankId, MEDIA_HBM, updateOperateId), updateResponse),
        MMC_OK);
    EXPECT_EQ(updateResponse.ret_, MMC_OK);

    Response missingUpdateResponse;
    EXPECT_EQ(metaMgrProxy_->UpdateState(UpdateRequest(MMC_READ_FINISH, missingUpdateKey, kHttpRankId, MEDIA_HBM,
                                                       GenerateOperateId(kHttpRankId)),
                                         missingUpdateResponse),
              MMC_OK);
    EXPECT_EQ(missingUpdateResponse.ret_, MMC_UNMATCHED_KEY);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.updateStateRequestCount, beforeSnapshot.updateStateRequestCount + pairRequestDelta);
    EXPECT_EQ(afterSnapshot.updateStateSuccessCount, beforeSnapshot.updateStateSuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.updateStateNotFoundCount, beforeSnapshot.updateStateNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.updateStateFailureCount, beforeSnapshot.updateStateFailureCount);

    beforeSnapshot = afterSnapshot;
    Response removeResponse;
    EXPECT_EQ(metaMgrProxy_->Remove(RemoveRequest(missingRemoveKey), removeResponse), MMC_UNMATCHED_KEY);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.removeRequestCount, beforeSnapshot.removeRequestCount + singleRequestDelta);
    EXPECT_EQ(afterSnapshot.removeSuccessCount, beforeSnapshot.removeSuccessCount);
    EXPECT_EQ(afterSnapshot.removeNotFoundCount, beforeSnapshot.removeNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.removeFailureCount, beforeSnapshot.removeFailureCount);

    beforeSnapshot = afterSnapshot;
    EXPECT_EQ(metaMgrProxy_->Remove(RemoveRequest(kHttpAllocKey), removeResponse), MMC_OK);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.removeRequestCount, beforeSnapshot.removeRequestCount + singleRequestDelta);
    EXPECT_EQ(afterSnapshot.removeSuccessCount, beforeSnapshot.removeSuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.removeNotFoundCount, beforeSnapshot.removeNotFoundCount);
    EXPECT_EQ(afterSnapshot.removeFailureCount, beforeSnapshot.removeFailureCount);
}

TEST_F(MmcMetaServiceHttpTest, ProxyBatchOpsTrackCounters)
{
    constexpr uint64_t batchSubcallDelta = 2;
    constexpr uint64_t successDelta = 1;
    constexpr uint64_t notFoundDelta = 1;
    constexpr uint64_t batchRequestDelta = 1;

    const std::string missingBatchExistKey = "http-contract-missing-batch-exist-key";
    const std::string missingBatchQueryKey = "http-contract-missing-batch-query-key";
    const std::string missingBatchRemoveKey = "http-contract-missing-batch-remove-key";

    MmcMetaMetricSnapshot beforeSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();

    BatchIsExistResponse batchExistResponse;
    EXPECT_EQ(
        metaMgrProxy_->BatchExistKey(BatchIsExistRequest({kHttpAllocKey, missingBatchExistKey}), batchExistResponse),
        MMC_OK);
    ASSERT_EQ(batchExistResponse.results_.size(), kHttpExpectedSegmentCount);
    EXPECT_EQ(batchExistResponse.results_.at(kHttpFirstItemIndex), MMC_OK);
    EXPECT_EQ(batchExistResponse.results_.at(kHttpSecondItemIndex), MMC_UNMATCHED_KEY);

    MmcMetaMetricSnapshot afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.existKeyRequestCount, beforeSnapshot.existKeyRequestCount + batchSubcallDelta);
    EXPECT_EQ(afterSnapshot.existKeySuccessCount, beforeSnapshot.existKeySuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.existKeyNotFoundCount, beforeSnapshot.existKeyNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.existKeyFailureCount, beforeSnapshot.existKeyFailureCount);
    EXPECT_EQ(afterSnapshot.batchExistKeyRequestCount, beforeSnapshot.batchExistKeyRequestCount + batchRequestDelta);
    EXPECT_EQ(afterSnapshot.batchExistKeySuccessCount, beforeSnapshot.batchExistKeySuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.batchExistKeyNotFoundCount, beforeSnapshot.batchExistKeyNotFoundCount);
    EXPECT_EQ(afterSnapshot.batchExistKeyFailureCount, beforeSnapshot.batchExistKeyFailureCount);

    beforeSnapshot = afterSnapshot;
    BatchQueryResponse batchQueryResponse;
    EXPECT_EQ(metaMgrProxy_->BatchQuery(BatchQueryRequest({kHttpAllocKey, missingBatchQueryKey}), batchQueryResponse),
              MMC_OK);
    ASSERT_EQ(batchQueryResponse.batchQueryInfos_.size(), kHttpExpectedSegmentCount);
    EXPECT_TRUE(batchQueryResponse.batchQueryInfos_.at(kHttpFirstItemIndex).valid_);
    EXPECT_FALSE(batchQueryResponse.batchQueryInfos_.at(kHttpSecondItemIndex).valid_);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.queryRequestCount, beforeSnapshot.queryRequestCount + batchSubcallDelta);
    EXPECT_EQ(afterSnapshot.querySuccessCount, beforeSnapshot.querySuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.queryNotFoundCount, beforeSnapshot.queryNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.queryFailureCount, beforeSnapshot.queryFailureCount);
    EXPECT_EQ(afterSnapshot.batchQueryRequestCount, beforeSnapshot.batchQueryRequestCount + batchRequestDelta);
    EXPECT_EQ(afterSnapshot.batchQuerySuccessCount, beforeSnapshot.batchQuerySuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.batchQueryNotFoundCount, beforeSnapshot.batchQueryNotFoundCount);
    EXPECT_EQ(afterSnapshot.batchQueryFailureCount, beforeSnapshot.batchQueryFailureCount);

    beforeSnapshot = afterSnapshot;
    BatchRemoveResponse batchRemoveResponse;
    EXPECT_EQ(
        metaMgrProxy_->BatchRemove(BatchRemoveRequest({kHttpAllocKey, missingBatchRemoveKey}), batchRemoveResponse),
        MMC_OK);
    ASSERT_EQ(batchRemoveResponse.results_.size(), kHttpExpectedSegmentCount);
    EXPECT_EQ(batchRemoveResponse.results_.at(kHttpFirstItemIndex), MMC_OK);
    EXPECT_EQ(batchRemoveResponse.results_.at(kHttpSecondItemIndex), MMC_UNMATCHED_KEY);

    afterSnapshot = MmcMetaMetricManager::GetInstance().GetSnapshot();
    EXPECT_EQ(afterSnapshot.removeRequestCount, beforeSnapshot.removeRequestCount + batchSubcallDelta);
    EXPECT_EQ(afterSnapshot.removeSuccessCount, beforeSnapshot.removeSuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.removeNotFoundCount, beforeSnapshot.removeNotFoundCount + notFoundDelta);
    EXPECT_EQ(afterSnapshot.removeFailureCount, beforeSnapshot.removeFailureCount);
    EXPECT_EQ(afterSnapshot.batchRemoveRequestCount, beforeSnapshot.batchRemoveRequestCount + batchRequestDelta);
    EXPECT_EQ(afterSnapshot.batchRemoveSuccessCount, beforeSnapshot.batchRemoveSuccessCount + successDelta);
    EXPECT_EQ(afterSnapshot.batchRemoveNotFoundCount, beforeSnapshot.batchRemoveNotFoundCount);
    EXPECT_EQ(afterSnapshot.batchRemoveFailureCount, beforeSnapshot.batchRemoveFailureCount);
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_WithoutLocations_RemovesKey)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // /memory/evict without locations → RemoveKey (global delete)
    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    // No "locations" field → should trigger RemoveKey

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "success");
    EXPECT_EQ(responseJson.at("num_evicted").get<size_t>(), 1u);

    // Wait for async operation
    usleep(100000U);

    // Verify key is removed
    auto queryResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryResponse, nullptr);
    auto queryJson = nlohmann::json::parse(queryResponse->body);
    EXPECT_FALSE(queryJson.at("success").get<bool>());
    EXPECT_EQ(queryJson.at("error_message"), "Key not found");
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_WithLocations_EvictsKey)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // /memory/evict with locations → EvictKeys (move down one tier)
    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["locations"] = {"LocalCPUBackend"};

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "success");
    EXPECT_EQ(responseJson.at("num_evicted").get<size_t>(), 1u);

    // Wait for async operation
    usleep(100000U);
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_NullLocations_RemovesKey)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // /memory/evict with locations=null → RemoveKey (global delete)
    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["locations"] = nullptr;

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "success");

    usleep(100000U);
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_InvalidJson_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    auto response = client.Post("/memory/evict", "not valid json", "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_FALSE(responseJson.at("success").get<bool>());
    EXPECT_EQ(responseJson.at("error_message"), "Invalid JSON body");
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_MissingChunkHashes_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["locations"] = {"LocalCPUBackend"};
    // Missing "chunk_hashes"

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_FALSE(responseJson.at("success").get<bool>());
    EXPECT_EQ(responseJson.at("error_message"), "Missing 'chunk_hashes' in request body");
}

TEST_F(MmcMetaServiceHttpTest, MemoryPrefetch_ReturnsPrefetchStarted)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["lookup_id"] = "test_lookup_001";

    auto response = client.Post("/memory/prefetch", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "prefetch_started");
    EXPECT_EQ(responseJson.at("lookup_id"), "test_lookup_001");
    EXPECT_EQ(responseJson.at("num_chunks").get<size_t>(), 1u);

    // Wait for async operation
    usleep(100000U);
}

TEST_F(MmcMetaServiceHttpTest, MemoryPrefetch_WithoutLookupId_ReturnsEmptyLookupId)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    // No "lookup_id" field

    auto response = client.Post("/memory/prefetch", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "prefetch_started");
    EXPECT_EQ(responseJson.at("lookup_id"), "");
    EXPECT_EQ(responseJson.at("num_chunks").get<size_t>(), 1u);

    usleep(100000U);
}

TEST_F(MmcMetaServiceHttpTest, MemoryPrefetch_InvalidJson_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    auto response = client.Post("/memory/prefetch", "not valid json", "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_FALSE(responseJson.at("success").get<bool>());
    EXPECT_EQ(responseJson.at("error_message"), "Invalid JSON body");
}

TEST_F(MmcMetaServiceHttpTest, MemoryPrefetch_MissingChunkHashes_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["lookup_id"] = "test_lookup_002";
    // Missing "chunk_hashes"

    auto response = client.Post("/memory/prefetch", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_FALSE(responseJson.at("success").get<bool>());
    EXPECT_EQ(responseJson.at("error_message"), "Missing 'chunk_hashes' in request body");
}

TEST_F(MmcMetaServiceHttpTest, RemoveKey_LazyFlagKeepsKeyUntilEvicted)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // flags=MMC_REMOVE_FLAG_LAZY：只做 Demote，key 仍可查询
    auto lazyResponse =
        client.Delete(std::string("/key?key=") + kHttpAllocKey + "&flags=" + std::to_string(MMC_REMOVE_FLAG_LAZY));
    ASSERT_NE(lazyResponse, nullptr);
    ASSERT_EQ(lazyResponse->status, kHttpStatusOk);
    auto lazyJson = nlohmann::json::parse(lazyResponse->body);
    EXPECT_TRUE(lazyJson.at("success").get<bool>());
    EXPECT_EQ(lazyJson.at("message"), "key deleted");

    auto queryResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryResponse, nullptr);
    auto queryJson = nlohmann::json::parse(queryResponse->body);
    EXPECT_TRUE(queryJson.at("valid").get<bool>());
}

TEST_F(MmcMetaServiceHttpTest, RemoveKey_InvalidFlags_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // 未知标志位：明确报错，且 key 不被删除
    constexpr uint32_t unknownFlags = 0x8U;
    auto unknownResponse =
        client.Delete(std::string("/key?key=") + kHttpAllocKey + "&flags=" + std::to_string(unknownFlags));
    ASSERT_NE(unknownResponse, nullptr);
    ASSERT_EQ(unknownResponse->status, kHttpStatusOk);
    auto unknownJson = nlohmann::json::parse(unknownResponse->body);
    EXPECT_FALSE(unknownJson.at("success").get<bool>());
    EXPECT_EQ(unknownJson.at("error_message"), "Invalid 'flags' parameter");

    // 非数字取值：同样在入口被拦截
    auto malformedResponse = client.Delete(std::string("/key?key=") + kHttpAllocKey + "&flags=abc");
    ASSERT_NE(malformedResponse, nullptr);
    ASSERT_EQ(malformedResponse->status, kHttpStatusOk);
    auto malformedJson = nlohmann::json::parse(malformedResponse->body);
    EXPECT_FALSE(malformedJson.at("success").get<bool>());
    EXPECT_EQ(malformedJson.at("error_message"), "Invalid 'flags' parameter");

    auto queryResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryResponse, nullptr);
    auto queryJson = nlohmann::json::parse(queryResponse->body);
    EXPECT_TRUE(queryJson.at("valid").get<bool>());
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_FlagsWithLocations_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["locations"] = {"LocalCPUBackend"};
    requestBody["flags"] = MMC_REMOVE_FLAG_LAZY;

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_FALSE(responseJson.at("success").get<bool>());
    EXPECT_EQ(responseJson.at("error_message"), "'flags' is only supported when 'locations' is absent");
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_ZeroFlagsWithLocations_EvictsKeys)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["locations"] = {"LocalCPUBackend"};
    // 显式传 flags=0 等价于不传，不应与 locations 冲突
    requestBody["flags"] = 0;

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "success");
    EXPECT_EQ(responseJson.at("num_evicted").get<size_t>(), 1u);

    usleep(100000U);
}

TEST_F(MmcMetaServiceHttpTest, MemoryEvict_LazyFlag_ReportsMarkedInsteadOfEvicted)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["flags"] = MMC_REMOVE_FLAG_LAZY;

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "success");
    // 懒删除只做标记，内存尚未释放，不计入 num_evicted
    EXPECT_EQ(responseJson.at("num_evicted").get<size_t>(), 0u);
    EXPECT_EQ(responseJson.at("num_marked").get<size_t>(), 1u);

    // 懒删除后 key 仍可访问
    auto queryResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryResponse, nullptr);
    auto queryJson = nlohmann::json::parse(queryResponse->body);
    EXPECT_TRUE(queryJson.at("valid").get<bool>());
}

// SSD-only key 上的懒删除会退化为立即全量删除：必须按实际结果计入 num_evicted，而不是 num_marked
TEST_F(MmcMetaServiceHttpTest, MemoryEvict_LazyFlagOnSsdOnlyKey_ReportsEvicted)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);

    // 制造 SSD-only key：补 SSD 副本后按 KEEP_SSD 停泊出内存层
    ASSERT_EQ(metaManager_->AddSsdBlob(kHttpAllocKey, MmcMemBlobDesc{0, 0, SIZE_32K, MEDIA_SSD, READABLE, 0}), MMC_OK);
    ASSERT_EQ(metaManager_->Remove(kHttpAllocKey, MMC_REMOVE_FLAG_KEEP_SSD), MMC_OK);
    usleep(100000U);

    nlohmann::json requestBody;
    requestBody["chunk_hashes"] = {kHttpAllocKey};
    requestBody["flags"] = MMC_REMOVE_FLAG_LAZY;

    auto response = client.Post("/memory/evict", requestBody.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    ASSERT_EQ(response->status, kHttpStatusOk);
    auto responseJson = nlohmann::json::parse(response->body);
    EXPECT_EQ(responseJson.at("status"), "success");
    EXPECT_EQ(responseJson.at("num_evicted").get<size_t>(), 1u);
    EXPECT_EQ(responseJson.at("num_marked").get<size_t>(), 0u);

    // key 已被真实删除
    auto queryResponse = WaitForResponse(client, std::string("/query_key?key=") + kHttpAllocKey);
    ASSERT_NE(queryResponse, nullptr);
    auto queryJson = nlohmann::json::parse(queryResponse->body);
    EXPECT_FALSE(queryJson.at("success").get<bool>());
    EXPECT_EQ(queryJson.at("error_message"), "Key not found");
}

// ==================== drain job endpoints ====================

TEST_F(MmcMetaServiceHttpTest, DrainJob_InvalidJson_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    auto response = client.Post("/api/v1/drain_jobs", "not valid json", "application/json");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_FALSE(json.at("success").get<bool>());
    EXPECT_EQ(json.at("error_message"), "Invalid JSON body");
}

TEST_F(MmcMetaServiceHttpTest, DrainJob_TargetLabelsMustBeStringArray)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    nlohmann::json body;
    body["node_label"] = "node-a";
    body["target_node_labels"] = "not-an-array";
    auto response = client.Post("/api/v1/drain_jobs", body.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_FALSE(json.at("success").get<bool>());
    EXPECT_EQ(json.at("error_message"), "'target_node_labels' must be an array of strings");
}

TEST_F(MmcMetaServiceHttpTest, DrainJob_MaxConcurrencyMustBeInteger)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    nlohmann::json body;
    body["node_label"] = "node-a";
    body["max_concurrency"] = 1.5;
    auto response = client.Post("/api/v1/drain_jobs", body.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_FALSE(json.at("success").get<bool>());
    EXPECT_EQ(json.at("error_message"), "'max_concurrency' must be an integer no greater than UINT32_MAX");
}

// An unknown source label is a client error even when the request body is valid.
TEST_F(MmcMetaServiceHttpTest, DrainJob_UnknownNodeLabel_ReturnsError)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    nlohmann::json body;
    body["node_label"] = "no-such-node";
    auto response = client.Post("/api/v1/drain_jobs", body.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    EXPECT_EQ(response->status, kHttpStatusBadRequest);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_FALSE(json.at("success").get<bool>());
    EXPECT_NE(json.at("error_message").get<std::string>().find("no rank matches node_label"), std::string::npos);
}

// Both source and target labels must fit the registration buffer, including when another target is valid.
TEST_F(MmcMetaServiceHttpTest, DrainJob_InvalidLabelRejectedBeforeRankLookup)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    const std::string prefix(PROTOCOL_SIZE - 1, 'a');
    for (const auto &invalid : {prefix + "x", std::string("a\0b", 3)}) {
        for (const auto &body : {nlohmann::json{{"node_label", invalid}},
                                 nlohmann::json{{"node_label", prefix}, {"target_node_labels", {"valid", invalid}}}}) {
            auto response = client.Post("/api/v1/drain_jobs", body.dump(), "application/json");
            ASSERT_NE(response, nullptr);
            EXPECT_EQ(response->status, kHttpStatusBadRequest);
            EXPECT_EQ(nlohmann::json::parse(response->body).at("error_message"), NODE_LABEL_REQUIREMENT);
        }
    }
}

TEST_F(MmcMetaServiceHttpTest, DrainJob_QueryBeforeAnyDrain_ReturnsEmptyDrainingRanks)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    auto response = WaitForResponse(client, "/api/v1/drain_jobs/query");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_TRUE(json.at("success").get<bool>());
    EXPECT_TRUE(json.at("draining_ranks").is_array());
    EXPECT_EQ(json.at("count").get<uint64_t>(), 0);
}

// 正常路径：两个 rank 都注册，把 rank0 上的 key 迁到 rank1，随后 query 能读到同一份统计
TEST_F(MmcMetaServiceHttpTest, DrainJob_CancelUnknownId_ReturnsNotFound)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    nlohmann::json body;
    body["drain_id"] = "no-such-drain-id";
    auto response = client.Post("/api/v1/drain_jobs/cancel", body.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_FALSE(json.at("success").get<bool>());
    EXPECT_NE(json.at("error_message").get<std::string>().find("drain job not found"), std::string::npos);
}

TEST_F(MmcMetaServiceHttpTest, DrainJob_CancelWithoutId_ReturnsBadRequest)
{
    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    nlohmann::json body;
    body["node_label"] = "node-a"; // 缺少 drain_id
    auto response = client.Post("/api/v1/drain_jobs/cancel", body.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    EXPECT_FALSE(json.at("success").get<bool>());
    EXPECT_NE(json.at("error_message").get<std::string>().find("drain_id"), std::string::npos);
}

// 请求远大于迁移池大小的 concurrency，任务仍应正常完成并返回正确统计。
TEST_F(MmcMetaServiceHttpTest, DrainJob_MovesKeyAndQueryReturnsStats)
{
    constexpr uint32_t kDstRankId = 1;
    std::vector<MmcLocation> dstLocations{MmcLocation{kDstRankId, MEDIA_HBM}, MmcLocation{kDstRankId, MEDIA_DRAM}};
    std::vector<MmcLocalMemlInitInfo> dstInfos{MmcLocalMemlInitInfo{kHttpInitInfoRankId, kHttpSegmentCapacityBytes},
                                               MmcLocalMemlInitInfo{kHttpInitInfoRankId, kHttpSegmentCapacityBytes}};
    std::vector<std::pair<std::string, MmcMemBlobDesc>> dstBlobMap;
    ASSERT_EQ(metaManager_->Mount(dstLocations, dstInfos, dstBlobMap, StorageOptions{}), MMC_OK);

    ASSERT_EQ(metaManager_->RegisterRank(kHttpRankId, "node-a", "be-0", {MEDIA_HBM, MEDIA_DRAM}, false, "writer"),
              MMC_OK);
    ASSERT_EQ(metaManager_->RegisterRank(kDstRankId, "node-b", "be-1", {MEDIA_HBM, MEDIA_DRAM}, false, "writer"),
              MMC_OK);

    MockMmcHttpClient client(kHttpLocalHost, httpPort_);
    nlohmann::json body;
    body["node_label"] = "node-a";
    body["target_node_labels"] = {std::to_string(kDstRankId)};
    auto invalidTarget = client.Post("/api/v1/drain_jobs", body.dump(), "application/json");
    ASSERT_NE(invalidTarget, nullptr);
    EXPECT_EQ(invalidTarget->status, 400);
    EXPECT_EQ(nlohmann::json::parse(invalidTarget->body).at("error_message"), "no rank matches target_node_labels");
    body["target_node_labels"] = {"node-b"};
    constexpr uint32_t requestedConcurrency = 100000;
    body["max_concurrency"] = requestedConcurrency;
    auto response = client.Post("/api/v1/drain_jobs", body.dump(), "application/json");
    ASSERT_NE(response, nullptr);
    auto json = nlohmann::json::parse(response->body);
    ASSERT_TRUE(json.at("success").get<bool>()) << response->body;
    // 异步提交：POST 立即返回 submitted + drain_id，统计要按 uuid 轮询 query
    EXPECT_EQ(json.at("status").get<std::string>(), "submitted");
    const std::string drainId = json.at("drain_id").get<std::string>();
    EXPECT_FALSE(drainId.empty());

    constexpr int kMaxPollTimes = 100;
    constexpr int kPollIntervalMs = 100;
    nlohmann::json drainStats;
    for (int i = 0; i < kMaxPollTimes && drainStats.is_null(); ++i) {
        auto queryResponse = WaitForResponse(client, "/api/v1/drain_jobs/query?drain_id=" + drainId);
        ASSERT_NE(queryResponse, nullptr);
        auto queryJson = nlohmann::json::parse(queryResponse->body);
        ASSERT_TRUE(queryJson.at("success").get<bool>());
        // 按 uuid 查询时字段是平铺的
        const std::string status = queryJson.value("status", "");
        if (status == "done" || status == "failed") {
            drainStats = queryJson;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
    }
    ASSERT_FALSE(drainStats.is_null()) << "drain job did not finish in time";
    EXPECT_EQ(drainStats.value("status", ""), "done");

    const auto &result = drainStats;
    const uint64_t totalKeys = result.at("total_keys").get<uint64_t>();
    const uint64_t totalBlobs = result.at("total_blobs").get<uint64_t>();
    EXPECT_GE(totalKeys, static_cast<uint64_t>(1));
    EXPECT_GE(totalBlobs, totalKeys); // 一个 key 至少一份源副本
    // Each planned key contributes to exactly one final outcome.
    EXPECT_EQ(result.at("successful_keys").get<uint64_t>() + result.at("skipped_keys").get<uint64_t>() +
                  result.at("failed_keys").get<uint64_t>() + result.at("oom_keys").get<uint64_t>() +
                  result.at("evicted_keys").get<uint64_t>() + result.at("cancelled_keys").get<uint64_t>(),
              totalKeys);
    // blob 级：成功搬迁的 blob 数不超过计划搬迁数（一个 task 搬一个 blob）
    EXPECT_LE(result.at("moved_blobs").get<uint64_t>(), totalBlobs);

    // 查询：drain 后源 rank 保持 draining 状态
    auto queryResponse = WaitForResponse(client, "/api/v1/drain_jobs/query");
    ASSERT_NE(queryResponse, nullptr);
    auto queryJson = nlohmann::json::parse(queryResponse->body);
    ASSERT_TRUE(queryJson.at("success").get<bool>());
    const auto drainingRanks = queryJson.at("draining_ranks").get<std::vector<uint32_t>>();
    EXPECT_NE(std::find(drainingRanks.begin(), drainingRanks.end(), kHttpRankId), drainingRanks.end());
}

// 48 KiB 待迁数据遇到 OOM：按冷序释放源和目标上各 32 KiB，保留范围外及更热的 key。
TEST_F(MmcMetaServiceHttpTest, DrainRetriesOomBlobsInLruOrder)
{
    constexpr uint32_t dst = 1;
    constexpr uint32_t other = 2;
    constexpr uint16_t highWatermark = 100;
    ASSERT_EQ(metaManager_->UpdateConfig(0, highWatermark, kHttpEvictThresholdLow), MMC_OK);
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobMap;
    ASSERT_EQ(metaManager_->Mount({{dst, MEDIA_DRAM}, {dst, MEDIA_HBM}},
                                  {{0, kHttpSegmentCapacityBytes}, {0, kHttpSegmentCapacityBytes}}, blobMap, {}),
              MMC_OK);
    ASSERT_EQ(metaManager_->Mount({{other, MEDIA_DRAM}}, {{0, 2 * kHttpSegmentCapacityBytes}}, blobMap, {}), MMC_OK);

    auto writeDram = [&](const std::string &key, uint32_t rank, uint64_t size = SIZE_32K) {
        const auto id = GenerateOperateId(rank);
        AllocOptions options(size, 1, MEDIA_DRAM, {rank}, ALLOC_FORCE_BY_RANK);
        AllocResponse allocated;
        ASSERT_EQ(metaMgrProxy_->Alloc(AllocRequest(key, options, id, rank), allocated), MMC_OK);
        Response updated;
        ASSERT_EQ(metaMgrProxy_->UpdateState(UpdateRequest(MMC_WRITE_OK, key, rank, MEDIA_DRAM, id), updated), MMC_OK);
        ASSERT_EQ(updated.ret_, MMC_OK);
    };
    ASSERT_NO_FATAL_FAILURE(writeDram("outside-1", other));
    ASSERT_NO_FATAL_FAILURE(writeDram("outside-2", other));
    ASSERT_NO_FATAL_FAILURE(writeDram("cold-source", kHttpRankId));
    ASSERT_NO_FATAL_FAILURE(writeDram("cold-target", dst));
    ASSERT_NO_FATAL_FAILURE(writeDram("warm-target", dst));
    ASSERT_NO_FATAL_FAILURE(writeDram("warm-source", kHttpRankId, SIZE_32K / 2));

    auto client = MmcMakeRef<MetaNetClient>(metaServiceConfig_.discoveryURL, "drainTarget");
    NetEngineOptions options;
    options.name = "drainTarget";
    options.threadCount = 2;
    options.rankId = dst;
    options.startListener = false;
    options.tlsOption.tlsEnable = false;
    client->RegisterRetryHandler(
        nullptr, nullptr, [](const std::string &, const MmcMemBlobDesc &, const MmcMemBlobDesc &) { return MMC_OK; });
    ASSERT_EQ(client->Start(options), MMC_OK);
    ASSERT_EQ(client->Connect(metaServiceConfig_.discoveryURL), MMC_OK);

    std::string id;
    ASSERT_EQ(metaManager_->SubmitDrain({dst}, {kHttpRankId}, 2, id), MMC_OK);
    const auto stats = metaManager_->GetDrainStats(id);
    ASSERT_NE(stats, nullptr);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (stats->status.load() == MmcDrainStats::SUBMITTED && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kHttpWaitIntervalMs));
    }
    ASSERT_EQ(stats->status.load(), MmcDrainStats::DONE);
    EXPECT_EQ(stats->evictedKeys.load(), 0U);    // Cold source and resident target were never moved.
    EXPECT_EQ(stats->successfulKeys.load(), 2U); // warm-source 和夹具预置的 HBM key
    EXPECT_EQ(stats->movedBlobs.load(), 2U);
    EXPECT_EQ(stats->skippedKeys.load(), 1U);
    EXPECT_EQ(stats->oomKeys.load(), 0U);
    EXPECT_NE(metaManager_->ExistKey("cold-source"), MMC_OK);
    EXPECT_NE(metaManager_->ExistKey("cold-target"), MMC_OK);
    EXPECT_EQ(metaManager_->ExistKey("warm-source"), MMC_OK);
    EXPECT_EQ(metaManager_->ExistKey("warm-target"), MMC_OK);
    EXPECT_EQ(metaManager_->ExistKey("outside-1"), MMC_OK);
    EXPECT_EQ(metaManager_->ExistKey("outside-2"), MMC_OK);
}

// A fills the target, then the OOM retry for B evicts the copy of A just moved by this Drain.
TEST_F(MmcMetaServiceHttpTest, DrainCountsMovedThenEvictedKey)
{
    constexpr uint32_t src = 1;
    constexpr uint32_t dst = 2;
    constexpr uint16_t highWatermark = 100;
    constexpr uint64_t sizeA = SIZE_32K;
    constexpr uint64_t sizeB = SIZE_32K / 2;
    ASSERT_EQ(metaManager_->UpdateConfig(0, highWatermark, kHttpEvictThresholdLow), MMC_OK);
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobMap;
    ASSERT_EQ(metaManager_->Mount({{src, MEDIA_DRAM}, {dst, MEDIA_DRAM}}, {{0, kHttpSegmentCapacityBytes}, {0, sizeA}},
                                  blobMap, {}),
              MMC_OK);
    // CollectDrainTasks groups keys in lexical order. One worker moves the older A first.
    for (const auto &[key, bytes] : std::vector<std::pair<std::string, uint64_t>>{{"A", sizeA}, {"B", sizeB}}) {
        const auto id = GenerateOperateId(src);
        MmcMemMetaDesc desc;
        ASSERT_EQ(metaManager_->Alloc(key, {bytes, 1, MEDIA_DRAM, {src}, ALLOC_FORCE_BY_RANK}, id, 0, desc), MMC_OK);
        ASSERT_EQ(metaManager_->UpdateState(key, {src, MEDIA_DRAM}, MMC_WRITE_OK, id), MMC_OK);
    }
    auto client = MmcMakeRef<MetaNetClient>(metaServiceConfig_.discoveryURL, "drainTarget");
    NetEngineOptions options;
    options.name = "drainTarget";
    options.threadCount = 2;
    options.rankId = dst;
    options.startListener = false;
    options.tlsOption.tlsEnable = false;
    client->RegisterRetryHandler(
        nullptr, nullptr, [](const std::string &, const MmcMemBlobDesc &, const MmcMemBlobDesc &) { return MMC_OK; });
    ASSERT_EQ(client->Start(options), MMC_OK);
    ASSERT_EQ(client->Connect(metaServiceConfig_.discoveryURL), MMC_OK);

    auto stats = std::make_shared<MmcDrainStats>();
    ASSERT_EQ(metaManager_->Drain({dst}, {src}, 1, stats), MMC_OK);
    EXPECT_EQ(stats->status.load(), MmcDrainStats::DONE);
    EXPECT_EQ(stats->totalKeys.load(), 2U);
    EXPECT_EQ(stats->successfulKeys.load(), 1U);
    EXPECT_EQ(stats->evictedKeys.load(), 1U);
    EXPECT_EQ(stats->movedBlobs.load(), 2U);
    EXPECT_EQ(stats->movedBytes.load(), sizeA + sizeB);
    EXPECT_NE(metaManager_->ExistKey("A"), MMC_OK);
    EXPECT_EQ(metaManager_->ExistKey("B"), MMC_OK);
}

// 省略目标时使用剩余 rank。源和满目标的副本都有租约时，应结束重试并保留两个副本。
TEST_F(MmcMetaServiceHttpTest, DrainReportsOomWhenAllColdBlobsAreLeased)
{
    constexpr uint32_t dst = 1;
    constexpr uint16_t highWatermark = 100;
    constexpr uint64_t leaseTtlMs = 60000;
    constexpr char resident[] = "leased-target";
    ASSERT_EQ(metaManager_->UpdateConfig(leaseTtlMs, highWatermark, kHttpEvictThresholdLow), MMC_OK);
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobMap;
    ASSERT_EQ(metaManager_->Mount({{dst, MEDIA_HBM}}, {{0, SIZE_32K}}, blobMap, {}), MMC_OK);
    MmcMemMetaDesc desc;
    const auto id = GenerateOperateId(dst);
    ASSERT_EQ(metaManager_->Alloc(resident, {SIZE_32K, 1, MEDIA_HBM, {dst}, ALLOC_FORCE_BY_RANK}, id, leaseTtlMs, desc),
              MMC_OK);
    ASSERT_EQ(metaManager_->UpdateState(resident, {dst, MEDIA_HBM}, MMC_WRITE_OK, id), MMC_OK);
    MemObjQueryInfo query;
    ASSERT_EQ(metaManager_->AddLease(resident, GenerateOperateId(dst), leaseTtlMs, query), MMC_OK);
    ASSERT_EQ(metaManager_->AddLease(kHttpAllocKey, GenerateOperateId(kHttpRankId), leaseTtlMs, query), MMC_OK);

    std::string drainId;
    ASSERT_EQ(metaManager_->SubmitDrain({}, {kHttpRankId}, 1, drainId), MMC_OK);
    const auto stats = metaManager_->GetDrainStats(drainId);
    ASSERT_NE(stats, nullptr);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (stats->status.load() == MmcDrainStats::SUBMITTED && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kHttpWaitIntervalMs));
    }
    ASSERT_EQ(stats->status.load(), MmcDrainStats::DONE);
    EXPECT_EQ(stats->oomKeys.load(), 1U);
    EXPECT_EQ(stats->movedBlobs.load(), 0U);
    EXPECT_EQ(metaManager_->ExistKey(kHttpAllocKey), MMC_OK);
    EXPECT_EQ(metaManager_->ExistKey(resident), MMC_OK);
}

// A zero-capacity writer releases its frozen rank on disconnect. A new owner stays frozen until its last medium leaves.
TEST_F(MmcMetaServiceHttpTest, DrainFreezeFollowsRankRegistration)
{
    constexpr uint32_t rank = kHttpRankId + 1;
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobs;
    const std::vector<uint32_t> expectedRanks{rank};
    auto drain = [&]() {
        std::string id;
        ASSERT_EQ(metaManager_->SubmitDrain({}, expectedRanks, 1, id), MMC_OK);
        const auto stats = metaManager_->GetDrainStats(id);
        ASSERT_NE(stats, nullptr);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (stats->status.load() == MmcDrainStats::SUBMITTED && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        ASSERT_EQ(stats->status.load(), MmcDrainStats::DONE);
        EXPECT_EQ(metaManager_->GetDrainingRanks(), expectedRanks);
    };

    ASSERT_EQ(metaService_->BmRegister(rank, {}, {}, {}, blobs, {}, "", "old-writer"), MMC_OK);
    ASSERT_NO_FATAL_FAILURE(drain());
    ASSERT_EQ(metaService_->ClearResource(rank), MMC_OK);
    EXPECT_TRUE(metaManager_->GetDrainingRanks().empty());

    ASSERT_EQ(metaService_->BmRegister(rank, {MEDIA_HBM, MEDIA_DRAM}, {0, 0}, {SIZE_32K, SIZE_32K}, blobs, {}, "",
                                       "new-worker"),
              MMC_OK);
    EXPECT_TRUE(metaManager_->GetDrainingRanks().empty());
    ASSERT_NO_FATAL_FAILURE(drain());
    ASSERT_EQ(metaService_->BmUnregister(rank, MEDIA_HBM), MMC_OK);
    EXPECT_EQ(metaManager_->GetDrainingRanks(), expectedRanks);
    ASSERT_EQ(metaService_->BmUnregister(rank, MEDIA_DRAM), MMC_OK);
    EXPECT_TRUE(metaManager_->GetDrainingRanks().empty());
}

TEST_F(MmcMetaServiceHttpTest, RegistrationRpcLatchesSeparationAndRejectsConflictingRank)
{
    constexpr uint32_t clientThreadCount = 2;
    constexpr uint32_t conflictingRankOffset = 1;
    constexpr int32_t timeoutMs = 30000;
    auto client = MmcMakeRef<MetaNetClient>(metaServiceConfig_.discoveryURL, "metadataRegistrationTest");
    NetEngineOptions options;
    options.name = "metadataRegistrationTest";
    options.threadCount = clientThreadCount;
    options.rankId = kHttpRankId;
    options.startListener = false;
    options.tlsOption.tlsEnable = false;
    ASSERT_EQ(client->Start(options), MMC_OK);
    ASSERT_EQ(client->Connect(metaServiceConfig_.discoveryURL), MMC_OK);
    BmRegisterRequest request;
    request.rank_ = kHttpRankId;
    request.mediaType_ = {MEDIA_DRAM};
    request.addr_ = {kHttpInitInfoRankId};
    request.capacity_ = {kHttpSegmentCapacityBytes};
    request.ssdMetadataSeparated_ = false;
    Response response;
    ASSERT_EQ(client->SyncCall(request, response, timeoutMs), MMC_OK);
    ASSERT_EQ(response.ret_, MMC_OK);
    EXPECT_EQ(metaManager_->ValidateSsdMetadataSeparation(false), MMC_OK);
    EXPECT_EQ(metaManager_->ValidateSsdMetadataSeparation(true), MMC_OK);
    request.storageEnabled_ = true;
    request.ssdMetadataSeparated_ = true;
    ASSERT_EQ(client->SyncCall(request, response, timeoutMs), MMC_OK);
    ASSERT_EQ(response.ret_, MMC_OK);
    EXPECT_EQ(metaManager_->ValidateSsdMetadataSeparation(false), MMC_INVALID_PARAM);
    EXPECT_TRUE(metaManager_->IsSsdMetadataSeparated());
    ASSERT_EQ(client->SyncCall(request, response, timeoutMs), MMC_OK);
    EXPECT_EQ(response.ret_, MMC_OK);
    request.rank_ = kHttpRankId + conflictingRankOffset;
    request.ssdMetadataSeparated_ = false;
    ASSERT_EQ(client->SyncCall(request, response, timeoutMs), MMC_OK);
    EXPECT_EQ(response.ret_, MMC_INVALID_PARAM);
    EXPECT_FALSE(metaManager_->IsSsdAvailable(request.rank_));
    EXPECT_EQ(metaManager_->ValidateSsdMetadataSeparation(false), MMC_INVALID_PARAM);
    EXPECT_TRUE(metaManager_->IsSsdMetadataSeparated());
    client->Stop();
}

TEST_F(MmcMetaServiceHttpTest, ConcurrentConflictingStorageRegistrationsAcceptOneSeparation)
{
    constexpr uint32_t localRank = 3;
    constexpr uint32_t sharedRank = 5;
    constexpr uint64_t memoryGva = 4096;
    ASSERT_EQ(metaManager_->ValidateSsdMetadataSeparation(false), MMC_OK);
    ASSERT_EQ(metaManager_->ValidateSsdMetadataSeparation(true), MMC_OK);
    std::promise<void> ready;
    auto gate = ready.get_future().share();
    auto registerStorage = [&](uint32_t rank, bool separated) {
        gate.wait();
        std::vector<std::pair<std::string, MmcMemBlobDesc>> blobs;
        return metaService_->BmRegister(rank, {MEDIA_DRAM}, {memoryGva}, {SIZE_32K}, blobs,
                                        StorageOptions{true, separated});
    };
    auto local = std::async(std::launch::async, registerStorage, localRank, false);
    auto shared = std::async(std::launch::async, registerStorage, sharedRank, true);
    ready.set_value();
    const auto localResult = local.get();
    const auto sharedResult = shared.get();
    EXPECT_TRUE((localResult == MMC_OK && sharedResult == MMC_INVALID_PARAM) ||
                (sharedResult == MMC_OK && localResult == MMC_INVALID_PARAM));
    const bool separated = sharedResult == MMC_OK;
    EXPECT_EQ(metaManager_->IsSsdMetadataSeparated(), separated);
    EXPECT_EQ(metaManager_->ValidateSsdMetadataSeparation(!separated), MMC_INVALID_PARAM);
    EXPECT_EQ(metaManager_->IsSsdAvailable(localRank), localResult == MMC_OK);
    EXPECT_EQ(metaManager_->IsSsdAvailable(sharedRank), sharedResult == MMC_OK);
}
