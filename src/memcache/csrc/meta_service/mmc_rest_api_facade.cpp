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

#include "mmc_rest_api_facade.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <ctime>
#include <sstream>

#include "ptracer.h"

#include "smem_acc_api.h"

#include "mmc_logger.h"
#include "mmc_functions.h"
#include "mmc_meta_metric_manager.h"
#include "mmc_client_metric_store.h"

namespace {

constexpr char kStatusOk[] = "ok";
constexpr int kStatusOkCode = 1;
constexpr char kUnknownValue[] = "unknown";
constexpr char kHaStateUnknown[] = "unknown";
constexpr char kLowerMediumHbm[] = "hbm";
constexpr char kLowerMediumDram[] = "dram";
constexpr char kLowerMediumSsd[] = "ssd";
constexpr char kPtracerAllocName[] = "TP_MMC_META_ALLOC";
constexpr char kPtracerRemoveName[] = "TP_MMC_META_REMOVE";

std::string ToLower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) { return std::tolower(ch); });
    return value;
}

void AppendMetricHeader(std::ostringstream &oss, const std::string &metricName, const std::string &help,
                        const std::string &type)
{
    oss << "# HELP " << metricName << ' ' << help << '\n';
    oss << "# TYPE " << metricName << ' ' << type << '\n';
}

void AppendMetricValue(std::ostringstream &oss, const std::string &metricName, uint64_t value)
{
    oss << metricName << ' ' << value << '\n';
}

void AppendLabeledMetricValue(std::ostringstream &oss, const std::string &metricName, const std::string &labelName,
                              const std::string &labelValue, uint64_t value)
{
    oss << metricName << '{' << labelName << "=\"" << labelValue << "\"} " << value << '\n';
}

std::string BuildUsedText(const ock::mmc::RestUsageSnapshot &usage)
{
    // 摘要面向人读：容量按 free -h 风格展示并附使用率（如 26GiB/4.1TiB (0.6%)）；
    // 需要精确字节请走 /metrics。
    return ock::mmc::FormatUsageHuman(usage.usedBytes, usage.totalBytes);
}

void AppendPerRankText(std::ostringstream &oss, const std::string &name,
                       const std::unordered_map<uint32_t, uint64_t> &rankMap)
{
    for (const auto &[rank, val] : rankMap) {
        if (val == 0 || rank == UINT32_MAX) {
            continue;
        }
        oss << ' ' << name << '_' << rank << '=' << val;
    }
}

void AppendPerRankPrometheus(std::ostringstream &oss, const std::string &metricName,
                             const std::unordered_map<uint32_t, uint64_t> &rankMap)
{
    for (const auto &[rank, val] : rankMap) {
        if (val == 0 || rank == UINT32_MAX) {
            continue;
        }
        oss << metricName << "{rank=\"" << rank << "\"} " << val << '\n';
    }
}

void AppendOperationMetrics(std::ostringstream &oss, const std::string &metricName, const std::string &helpName,
                            uint64_t requestCount, uint64_t successCount, uint64_t failureCount,
                            bool hasNotFoundCount = false, uint64_t notFoundCount = 0)
{
    const std::string requestMetricName = "memcache_" + metricName + "_requests_total";
    const std::string successMetricName = "memcache_" + metricName + "_successes_total";
    const std::string failureMetricName = "memcache_" + metricName + "_failures_total";
    AppendMetricHeader(oss, requestMetricName, "Total number of " + helpName + " requests", "counter");
    AppendMetricValue(oss, requestMetricName, requestCount);
    AppendMetricHeader(oss, successMetricName, "Total number of " + helpName + " successes", "counter");
    AppendMetricValue(oss, successMetricName, successCount);
    AppendMetricHeader(oss, failureMetricName, "Total number of " + helpName + " failures", "counter");
    AppendMetricValue(oss, failureMetricName, failureCount);
    if (hasNotFoundCount) {
        const std::string notFoundMetricName = "memcache_" + metricName + "_not_found_total";
        AppendMetricHeader(oss, notFoundMetricName, "Total number of " + helpName + " not found results", "counter");
        AppendMetricValue(oss, notFoundMetricName, notFoundCount);
    }
}

void AppendClientStale(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &allViews,
                       std::vector<ock::mmc::RankMetricView> &freshViews)
{
    AppendMetricHeader(oss, "memcache_metric_stale", "Client metric stale status (1 = stale, 0 = fresh)", "gauge");
    for (const auto &view : allViews) {
        if (view.rank == UINT32_MAX) {
            continue;
        }
        oss << "memcache_metric_stale{rank=\"" << view.rank << "\"} " << (view.stale ? 1 : 0) << '\n';
    }
    for (const auto &view : allViews) {
        if (view.rank != UINT32_MAX && !view.stale) {
            freshViews.push_back(view);
        }
    }
}

void AppendBandwidthWindowGauges(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &freshViews)
{
    AppendMetricHeader(oss, "memcache_bandwidth_bytes", "Client bandwidth window bytes transferred", "gauge");
    for (const auto &view : freshViews) {
        const std::string r = std::to_string(view.rank);
        for (size_t opIdx = 0; opIdx < static_cast<size_t>(ock::mmc::MetricOp::COUNT); ++opIdx) {
            if (view.bandwidths[opIdx].cumTotalBytes == 0) {
                continue;
            }
            oss << "memcache_bandwidth_bytes{rank=\"" << r << "\",operation=\"" << ock::mmc::K_METRIC_OP_LABEL[opIdx]
                << "\"} " << view.bandwidths[opIdx].totalBytes << '\n';
        }
    }

    AppendMetricHeader(oss, "memcache_bandwidth_duration_ms", "Client bandwidth window duration in milliseconds",
                       "gauge");
    for (const auto &view : freshViews) {
        const std::string r = std::to_string(view.rank);
        for (size_t opIdx = 0; opIdx < static_cast<size_t>(ock::mmc::MetricOp::COUNT); ++opIdx) {
            oss << "memcache_bandwidth_duration_ms{rank=\"" << r << "\",operation=\""
                << ock::mmc::K_METRIC_OP_LABEL[opIdx] << "\"} " << view.bandwidths[opIdx].totalDurationMs << '\n';
        }
    }
}

void AppendBandwidthCumulativeCounters(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &freshViews)
{
    AppendMetricHeader(oss, "memcache_bandwidth_bytes_cum_total", "Client bandwidth cumulative bytes transferred",
                       "counter");
    for (const auto &view : freshViews) {
        const std::string r = std::to_string(view.rank);
        for (size_t opIdx = 0; opIdx < static_cast<size_t>(ock::mmc::MetricOp::COUNT); ++opIdx) {
            if (view.bandwidths[opIdx].cumTotalBytes == 0) {
                continue;
            }
            oss << "memcache_bandwidth_bytes_cum_total{rank=\"" << r << "\",operation=\""
                << ock::mmc::K_METRIC_OP_LABEL[opIdx] << "\"} " << view.bandwidths[opIdx].cumTotalBytes << '\n';
        }
    }

    AppendMetricHeader(oss, "memcache_bandwidth_duration_ms_cum_total",
                       "Client bandwidth cumulative duration in milliseconds", "counter");
    for (const auto &view : freshViews) {
        const std::string r = std::to_string(view.rank);
        for (size_t opIdx = 0; opIdx < static_cast<size_t>(ock::mmc::MetricOp::COUNT); ++opIdx) {
            oss << "memcache_bandwidth_duration_ms_cum_total{rank=\"" << r << "\",operation=\""
                << ock::mmc::K_METRIC_OP_LABEL[opIdx] << "\"} " << view.bandwidths[opIdx].cumTotalDurationMs << '\n';
        }
    }
}

void AppendBandwidthLatency(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &freshViews)
{
    AppendMetricHeader(oss, "memcache_bandwidth_latency_seconds", "Client bandwidth operation latency in seconds",
                       "gauge");
    for (const auto &view : freshViews) {
        const std::string r = std::to_string(view.rank);
        for (size_t opIdx = 0; opIdx < static_cast<size_t>(ock::mmc::MetricOp::COUNT); ++opIdx) {
            const auto &bw = view.bandwidths[opIdx];
            const char *op = ock::mmc::K_METRIC_OP_LABEL[opIdx];
            oss << "memcache_bandwidth_latency_seconds{rank=\"" << r << "\",operation=\"" << op
                << "\",quantile=\"P50\"} " << bw.latencyP50 << '\n';
            oss << "memcache_bandwidth_latency_seconds{rank=\"" << r << "\",operation=\"" << op
                << "\",quantile=\"P90\"} " << bw.latencyP90 << '\n';
            oss << "memcache_bandwidth_latency_seconds{rank=\"" << r << "\",operation=\"" << op
                << "\",quantile=\"P99\"} " << bw.latencyP99 << '\n';
            oss << "memcache_bandwidth_latency_seconds{rank=\"" << r << "\",operation=\"" << op
                << "\",quantile=\"Avg\"} " << bw.latencyAvg << '\n';
        }
    }
}

void AppendBandwidthBytesPerSec(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &freshViews)
{
    AppendMetricHeader(oss, "memcache_bandwidth_bytes_per_sec", "Client bandwidth instantaneous bytes per second",
                       "gauge");
    for (const auto &view : freshViews) {
        const std::string r = std::to_string(view.rank);
        for (size_t opIdx = 0; opIdx < static_cast<size_t>(ock::mmc::MetricOp::COUNT); ++opIdx) {
            if (view.bandwidths[opIdx].cumTotalBytes == 0) {
                continue;
            }
            oss << "memcache_bandwidth_bytes_per_sec{rank=\"" << r << "\",operation=\""
                << ock::mmc::K_METRIC_OP_LABEL[opIdx] << "\"} " << view.bandwidths[opIdx].bytesPerSec << '\n';
        }
    }
}

void AppendUbsIoAggregate(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &freshViews)
{
    AppendMetricHeader(oss, "memcache_ubs_io_disk_capacity_bytes", "Client UBS IO SSD total capacity in bytes",
                       "gauge");
    for (const auto &view : freshViews) {
        oss << "memcache_ubs_io_disk_capacity_bytes{rank=\"" << view.rank << "\"} " << view.ubsIo.diskCap << '\n';
    }
    AppendMetricHeader(oss, "memcache_ubs_io_disk_used_bytes", "Client UBS IO SSD used bytes", "gauge");
    for (const auto &view : freshViews) {
        oss << "memcache_ubs_io_disk_used_bytes{rank=\"" << view.rank << "\"} " << view.ubsIo.diskUsed << '\n';
    }
    AppendMetricHeader(oss, "memcache_ubs_io_mem_capacity_bytes", "Client UBS IO memory total capacity in bytes",
                       "gauge");
    for (const auto &view : freshViews) {
        oss << "memcache_ubs_io_mem_capacity_bytes{rank=\"" << view.rank << "\"} " << view.ubsIo.memCap << '\n';
    }
    AppendMetricHeader(oss, "memcache_ubs_io_mem_used_bytes", "Client UBS IO memory used bytes", "gauge");
    for (const auto &view : freshViews) {
        oss << "memcache_ubs_io_mem_used_bytes{rank=\"" << view.rank << "\"} " << view.ubsIo.memUsed << '\n';
    }
    AppendMetricHeader(oss, "memcache_ubs_io_disk_num", "Client UBS IO total disk count", "gauge");
    for (const auto &view : freshViews) {
        oss << "memcache_ubs_io_disk_num{rank=\"" << view.rank << "\"} " << view.ubsIo.diskNum << '\n';
    }
    AppendMetricHeader(oss, "memcache_ubs_io_fault_disk_num", "Client UBS IO fault disk count", "gauge");
    for (const auto &view : freshViews) {
        oss << "memcache_ubs_io_fault_disk_num{rank=\"" << view.rank << "\"} " << view.ubsIo.faultDiskNum << '\n';
    }
}

void AppendUbsIoPerDisk(std::ostringstream &oss, const std::vector<ock::mmc::RankMetricView> &freshViews)
{
    auto out = [&oss, &freshViews](const char *metric, const char *help,
                                   uint64_t (*v)(const ock::mmc::UbsIoPerDiskMetric &)) {
        AppendMetricHeader(oss, metric, help, "gauge");
        for (const auto &view : freshViews) {
            const std::string r = std::to_string(view.rank);
            uint32_t n = (view.ubsIo.perDiskCount < UBSIO_RESOURCE_MAX_DISK_NUM) ? view.ubsIo.perDiskCount
                                                                                 : UBSIO_RESOURCE_MAX_DISK_NUM;
            for (uint32_t i = 0; i < n; ++i) {
                const auto &d = view.ubsIo.perDisk[i];
                const std::string p(d.path, strnlen(d.path, sizeof(d.path)));
                oss << metric << "{rank=\"" << r << "\",disk_path=\"" << p << "\"} " << v(d) << '\n';
            }
        }
    };
    out("memcache_ubs_io_disk_status", "Client UBS IO per-disk status (0=normal, non-zero=fault)",
        [](const auto &d) -> uint64_t { return d.status; });
    out("memcache_ubs_io_disk_read_bandwidth_bytes_per_sec", "Client UBS IO per-disk read bandwidth",
        [](const auto &d) -> uint64_t { return d.readBandwidth; });
    out("memcache_ubs_io_disk_write_bandwidth_bytes_per_sec", "Client UBS IO per-disk write bandwidth",
        [](const auto &d) -> uint64_t { return d.writeBandwidth; });
    out("memcache_ubs_io_disk_total_bandwidth_bytes_per_sec", "Client UBS IO per-disk total bandwidth",
        [](const auto &d) -> uint64_t { return d.totalBandwidth; });
}

// SSD 数据由 ubsio 管理，SSD 不是 allocator segment，usage 从客户端上报的 ubsIo 统计聚合
ock::mmc::Result BuildSsdUsageFromUbsIo(ock::mmc::RestUsageSnapshot &usage)
{
    usage = ock::mmc::RestUsageSnapshot{};
    const auto views =
        ock::mmc::MmcClientMetricStore::GetInstance().GetAll(ock::mmc::CLIENT_METRIC_STALE_THRESHOLD_SECONDS);
    for (const auto &view : views) {
        if (view.stale) {
            continue;
        }
        usage.totalBytes += view.ubsIo.diskCap;
        usage.usedBytes += view.ubsIo.diskUsed;
    }
    usage.freeBytes = usage.totalBytes >= usage.usedBytes ? (usage.totalBytes - usage.usedBytes) : 0;
    usage.usageRatio = usage.totalBytes == 0 ? 0.0 : static_cast<double>(usage.usedBytes) / usage.totalBytes;
    return ock::mmc::MMC_OK;
}

} // namespace

namespace ock {
namespace mmc {

MmcRestApiFacade::MmcRestApiFacade(MmcMetaService *metaService, const MmcMetaMgrProxyPtr &metaMgrProxy,
                                   const HaSnapshotProvider &haSnapshotProvider)
    : metaService_(metaService), metaMgrProxy_(metaMgrProxy), haSnapshotProvider_(haSnapshotProvider)
{
    if (metaMgrProxy_ != nullptr) {
        metaManager_ = metaMgrProxy_->GetMetaManager();
    }
}

Result MmcRestApiFacade::GetMetadata(const std::string &key, std::string &value) const
{
    MMC_VALIDATE_RETURN(metaService_ != nullptr, "meta service is nullptr", MMC_NOT_INITIALIZED);
    return metaService_->GetMetadata(key, value, 0);
}

Result MmcRestApiFacade::PutMetadata(const std::string &key, const std::string &value) const
{
    MMC_VALIDATE_RETURN(metaService_ != nullptr, "meta service is nullptr", MMC_NOT_INITIALIZED);
    return metaService_->PutMetadata(key, value);
}

Result MmcRestApiFacade::DeleteMetadata(const std::string &key) const
{
    MMC_VALIDATE_RETURN(metaService_ != nullptr, "meta service is nullptr", MMC_NOT_INITIALIZED);
    return metaService_->DeleteMetadata(key);
}

Result MmcRestApiFacade::RemoveKey(const std::string &key, uint32_t flags, MmcMetaManager::RemoveOutcome *outcome) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    RemoveRequest request(key, flags);
    Response response;
    return metaMgrProxy_->Remove(request, response, outcome);
}

Result MmcRestApiFacade::RemoveAllKeys() const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    RemoveAllRequest request;
    Response response;
    return metaMgrProxy_->RemoveAll(request, response);
}

std::string MmcRestApiFacade::GetRole() const
{
    return GetHaSnapshot().role;
}

std::string MmcRestApiFacade::GetHaStatus() const
{
    return GetHaSnapshot().haState;
}

nlohmann::json MmcRestApiFacade::BuildHealth(bool serviceReady) const
{
    const RestHaSnapshot haSnapshot = GetHaSnapshot();
    nlohmann::json result;
    result["status"] = kStatusOk;
    result["role"] = haSnapshot.role;
    result["ha_state"] = haSnapshot.haState;
    result["service_ready"] = serviceReady;
    result["leader_address"] = haSnapshot.leaderAddress;
    result["view_version"] = haSnapshot.viewVersion;
    return result;
}

nlohmann::json MmcRestApiFacade::BuildLeader() const
{
    const RestHaSnapshot haSnapshot = GetHaSnapshot();
    nlohmann::json result;
    result["present"] = haSnapshot.leaderPresent;
    result["leader_address"] = haSnapshot.leaderAddress;
    result["view_version"] = haSnapshot.viewVersion;
    return result;
}

void StripUnstableLinksDetail(nlohmann::json &clusterArray)
{
    if (!clusterArray.is_array()) {
        return;
    }
    for (auto &storeView : clusterArray) {
        if (!storeView.is_object()) {
            continue;
        }
        auto serverIt = storeView.find("server");
        if (serverIt == storeView.end() || !serverIt->is_object()) {
            continue;
        }
        auto gmIt = serverIt->find("groupManager");
        if (gmIt == serverIt->end() || !gmIt->is_object()) {
            continue;
        }
        gmIt->erase("unstableLinks");
        gmIt->erase("unstableTruncated");
    }
}

Result MmcRestApiFacade::BuildMfClusterStatus(nlohmann::json &result, bool includeUnstable) const
{
    std::string raw;
    const int32_t mfRet = MFAccApi::GetClusterStatus(raw);
    // SMEM_NOT_EXIST：本进程内无 config store，语义为"空集群"而非错误（与下层调用失败必须可区分）
    if (mfRet == MFAccApi::kClusterStatusNoStore) {
        result["status"] = kStatusOk;
        result["mf_cluster"] = nlohmann::json::array();
        return MMC_OK;
    }
    if (mfRet != MMC_OK) {
        MMC_LOG_ERROR("mf cluster status query failed, mfRet: " << mfRet);
        return MMC_ERROR;
    }
    nlohmann::json parsed = nlohmann::json::parse(raw, nullptr, false);
    if (parsed.is_discarded()) {
        MMC_LOG_ERROR("mf cluster status json parse failed, len: " << raw.size());
        return MMC_ERROR;
    }
    if (!includeUnstable) {
        StripUnstableLinksDetail(parsed);
    }
    result["status"] = kStatusOk;
    result["mf_cluster"] = parsed;
    return MMC_OK;
}

Result MmcRestApiFacade::QueryKey(const std::string &key, nlohmann::json &result) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    QueryRequest request(key);
    QueryResponse response;
    Result ret = metaMgrProxy_->Query(request, response);
    if (ret != MMC_OK) {
        return ret;
    }
    result = response.queryInfo_.toJson(key);
    return MMC_OK;
}

Result MmcRestApiFacade::BatchQueryKeys(const std::vector<std::string> &keys, nlohmann::json &result) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    BatchQueryRequest request(keys);
    BatchQueryResponse response;
    Result ret = metaMgrProxy_->BatchQuery(request, response);
    if (ret != MMC_OK) {
        return ret;
    }

    nlohmann::json data = nlohmann::json::array();
    for (size_t i = 0; i < keys.size(); ++i) {
        if (i < response.batchQueryInfos_.size()) {
            data.push_back(response.batchQueryInfos_[i].toJson(keys[i]));
        } else {
            MemObjQueryInfo queryInfo;
            data.push_back(queryInfo.toJson(keys[i]));
        }
    }

    result["success"] = true;
    result["data"] = data;
    return MMC_OK;
}

Result MmcRestApiFacade::EvictKeys(const std::vector<std::string> &keys, MediaType srcMedia, MediaType dstMedia,
                                   uint32_t flags) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    return metaMgrProxy_->EvictKeys(keys, srcMedia, dstMedia, flags);
}

Result MmcRestApiFacade::PrefetchKeys(const std::vector<std::string> &keys, MediaType srcMedia, MediaType dstMedia,
                                      uint32_t flags) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    return metaMgrProxy_->PrefetchKeys(keys, srcMedia, dstMedia, flags);
}

Result MmcRestApiFacade::GetKeyCount(size_t &count) const
{
    MMC_VALIDATE_RETURN(metaManager_ != nullptr, "meta manager is nullptr", MMC_NOT_INITIALIZED);
    return metaManager_->GetKeyCount(count);
}

Result MmcRestApiFacade::GetAllKeysText(std::string &result) const
{
    std::vector<std::string> keys;
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    Result ret = metaMgrProxy_->GetAllKeys(keys);
    if (ret != MMC_OK) {
        return ret;
    }
    result = JoinLines(keys);
    return MMC_OK;
}

Result MmcRestApiFacade::GetAllSegmentSnapshots(std::vector<RestSegmentSnapshot> &segments) const
{
    nlohmann::json segmentInfo;
    Result ret = GetSegmentInfoJson(segmentInfo);
    if (ret != MMC_OK) {
        return ret;
    }

    if (!segmentInfo.is_array()) {
        MMC_LOG_ERROR("Segment info is not an array");
        return MMC_ERROR;
    }

    segments.clear();
    for (size_t i = 0; i < segmentInfo.size(); ++i) {
        const nlohmann::json &item = segmentInfo.at(i);
        if (!item.is_object()) {
            MMC_LOG_ERROR("Segment info item is not an object, index=" << i);
            return MMC_ERROR;
        }

        const uint32_t rank = item.value("rank", UINT32_MAX);
        const std::string medium = item.value("medium", std::string(kUnknownValue));
        const uint64_t totalBytes = item.value("capacity", static_cast<uint64_t>(0));
        const uint64_t usedBytes = item.value("allocatedSize", static_cast<uint64_t>(0));
        const uint64_t remainingBytes = totalBytes >= usedBytes ? (totalBytes - usedBytes) : 0;
        const uint64_t fragmentationBytes = item.value("fragmentationBytes", static_cast<uint64_t>(0));
        const double remainingRatio = totalBytes == 0 ? 0.0 : static_cast<double>(remainingBytes) / totalBytes;

        RestSegmentSnapshot snapshot;
        snapshot.segmentName = BuildSegmentId(rank, medium);
        snapshot.medium = medium;
        snapshot.totalBytes = totalBytes;
        snapshot.usedBytes = usedBytes;
        snapshot.remainingBytes = remainingBytes;
        snapshot.fragmentationBytes = fragmentationBytes;
        snapshot.remainingRatio = remainingRatio;
        segments.push_back(snapshot);
    }
    return MMC_OK;
}

Result MmcRestApiFacade::GetAllSegmentsText(std::string &result) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    nlohmann::json segmentInfo;
    Result ret = metaMgrProxy_->GetAllSegmentInfo(segmentInfo);
    if (ret != MMC_OK) {
        return ret;
    }

    if (!segmentInfo.is_array()) {
        MMC_LOG_ERROR("Segment info is not an array");
        return MMC_ERROR;
    }

    std::vector<std::string> segmentNames;
    segmentNames.reserve(segmentInfo.size());
    for (size_t i = 0; i < segmentInfo.size(); ++i) {
        const nlohmann::json &item = segmentInfo.at(i);
        if (!item.is_object()) {
            MMC_LOG_ERROR("Segment info item is not an object, index=" << i);
            return MMC_ERROR;
        }
        const uint32_t rank = item.value("rank", UINT32_MAX);
        const std::string medium = item.value("medium", std::string(kUnknownValue));
        segmentNames.push_back(BuildSegmentId(rank, medium));
    }
    result = JoinLines(segmentNames);
    return MMC_OK;
}

Result MmcRestApiFacade::QuerySegment(const std::string &segmentId, RestSegmentSnapshot &segment) const
{
    MMC_VALIDATE_RETURN(metaMgrProxy_ != nullptr, "meta manager proxy is nullptr", MMC_NOT_INITIALIZED);
    nlohmann::json segmentInfo;
    Result ret = metaMgrProxy_->QuerySegment(segmentId, segmentInfo);
    if (ret != MMC_OK) {
        return ret;
    }

    if (!segmentInfo.is_object()) {
        MMC_LOG_ERROR("Segment info item is not an object");
        return MMC_ERROR;
    }

    const uint32_t rank = segmentInfo.value("rank", UINT32_MAX);
    const std::string medium = segmentInfo.value("medium", std::string(kUnknownValue));
    segment.segmentName = BuildSegmentId(rank, medium);
    segment.medium = medium;
    segment.totalBytes = segmentInfo.value("capacity", static_cast<uint64_t>(0));
    segment.usedBytes = segmentInfo.value("allocatedSize", static_cast<uint64_t>(0));
    segment.remainingBytes = segment.totalBytes >= segment.usedBytes ? (segment.totalBytes - segment.usedBytes) : 0;
    segment.fragmentationBytes = segmentInfo.value("fragmentationBytes", static_cast<uint64_t>(0));
    segment.remainingRatio =
        segment.totalBytes == 0 ? 0.0 : static_cast<double>(segment.remainingBytes) / segment.totalBytes;
    return MMC_OK;
}

nlohmann::json MmcRestApiFacade::BuildSegment(const RestSegmentSnapshot &segment) const
{
    nlohmann::json result;
    result["segment"] = segment.segmentName;
    result["medium"] = segment.medium;
    result["total_bytes"] = segment.totalBytes;
    result["used_bytes"] = segment.usedBytes;
    result["remaining_bytes"] = segment.remainingBytes;
    result["fragmentation_bytes"] = segment.fragmentationBytes;
    result["remaining_ratio"] = segment.remainingRatio;
    return result;
}

Result MmcRestApiFacade::BuildSegmentStatus(const std::string &segmentId, nlohmann::json &result) const
{
    std::vector<RestSegmentSnapshot> segments;
    Result ret = GetAllSegmentSnapshots(segments);
    if (ret != MMC_OK) {
        return ret;
    }

    RestSegmentSnapshot segment;
    bool found = false;
    for (size_t i = 0; i < segments.size(); ++i) {
        if (segments[i].segmentName == segmentId) {
            segment = segments[i];
            found = true;
            break;
        }
    }
    if (!found) {
        return MMC_UNMATCHED_KEY;
    }

    result["success"] = true;
    result["segment"] = segment.segmentName;
    result["status"] = kStatusOkCode;
    result["status_name"] = "OK";
    return MMC_OK;
}

Result MmcRestApiFacade::BuildCapacityUsage(nlohmann::json &result) const
{
    std::vector<RestSegmentSnapshot> segments;
    Result ret = GetAllSegmentSnapshots(segments);
    if (ret != MMC_OK) {
        return ret;
    }

    RestUsageSnapshot hbmUsage;
    RestUsageSnapshot dramUsage;
    ret = BuildUsageFromMedium(segments, kLowerMediumHbm, hbmUsage);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("BuildUsageFromMedium HBM failed in BuildCapacityUsage, ret=" << ret);
        return ret;
    }
    ret = BuildUsageFromMedium(segments, kLowerMediumDram, dramUsage);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("BuildUsageFromMedium DRAM failed in BuildCapacityUsage, ret=" << ret);
        return ret;
    }

    result["timestamp"] = CurrentTimestamp();
    result["data_source_ready"] = true;
    result["degraded"] = false;
    result["npu"] = {
        {"total_bytes", hbmUsage.totalBytes},
        {"used_bytes", hbmUsage.usedBytes},
        {"free_bytes", hbmUsage.freeBytes},
        {"usage_ratio", hbmUsage.usageRatio},
    };
    result["cpu"] = {
        {"total_bytes", dramUsage.totalBytes},
        {"used_bytes", dramUsage.usedBytes},
        {"free_bytes", dramUsage.freeBytes},
        {"usage_ratio", dramUsage.usageRatio},
    };
    return MMC_OK;
}

Result MmcRestApiFacade::BuildSegmentRemaining(nlohmann::json &result) const
{
    std::vector<RestSegmentSnapshot> segments;
    Result ret = GetAllSegmentSnapshots(segments);
    if (ret != MMC_OK) {
        return ret;
    }

    nlohmann::json segmentArray = nlohmann::json::array();
    for (size_t i = 0; i < segments.size(); ++i) {
        nlohmann::json item;
        item["segment_name"] = segments[i].segmentName;
        item["medium"] = segments[i].medium;
        item["total_bytes"] = segments[i].totalBytes;
        item["used_bytes"] = segments[i].usedBytes;
        item["remaining_bytes"] = segments[i].remainingBytes;
        item["fragmentation_bytes"] = segments[i].fragmentationBytes;
        item["remaining_ratio"] = segments[i].remainingRatio;
        segmentArray.push_back(item);
    }

    result["timestamp"] = CurrentTimestamp();
    result["data_source_ready"] = true;
    result["degraded"] = false;
    result["segments"] = segmentArray;
    return MMC_OK;
}

namespace {
std::vector<uint32_t> ResolveDrainTargets(const MmcMetaMgrProxyPtr &metaMgrProxy,
                                          const std::vector<std::string> &targetNodeLabels)
{
    // 目标节点：可传多个 label，取并集；为空则由 manager 自动选择
    std::vector<uint32_t> dstRanks;
    for (const auto &target : targetNodeLabels) {
        std::vector<uint32_t> ranks;
        Result targetRet = metaMgrProxy->ResolveRanksByNodeLabel(target, ranks);
        if (targetRet != MMC_OK) {
            MMC_LOG_WARN("DrainJob: target node_label[" << target << "] resolve failed, ret=" << targetRet);
            continue;
        }
        dstRanks.insert(dstRanks.end(), ranks.begin(), ranks.end());
    }
    std::sort(dstRanks.begin(), dstRanks.end());
    dstRanks.erase(std::unique(dstRanks.begin(), dstRanks.end()), dstRanks.end());
    return dstRanks;
}

Result ResolveDrainSource(const MmcMetaMgrProxyPtr &metaMgrProxy, const std::string &nodeLabel,
                          std::vector<uint32_t> &srcRanks, nlohmann::json &result)
{
    const Result ret = metaMgrProxy->ResolveRanksByNodeLabel(nodeLabel, srcRanks);
    if (ret != MMC_OK || srcRanks.empty()) {
        const Result errRet = (ret == MMC_OK) ? static_cast<Result>(MMC_UNMATCHED_KEY) : ret;
        MMC_LOG_WARN("DrainJob: no rank matches node_label[" << nodeLabel << "], ret=" << errRet);
        result["success"] = false;
        result["message"] = "no rank matches node_label[" + nodeLabel + "]";
        return errRet;
    }
    return MMC_OK;
}
} // namespace

Result MmcRestApiFacade::DrainJob(const std::string &nodeLabel, const std::vector<std::string> &targetNodeLabels,
                                  uint32_t maxConcurrency, nlohmann::json &result)
{
    if (metaService_ == nullptr || metaService_->GetMetaMgrProxy() == nullptr) {
        result["status"] = "error";
        result["message"] = "meta service unavailable";
        return MMC_NOT_INITIALIZED;
    }
    if (nodeLabel.empty()) {
        result["status"] = "error";
        result["message"] = "node_label is empty";
        return MMC_INVALID_PARAM;
    }
    const auto &metaMgrProxy = metaService_->GetMetaMgrProxy();

    // 选源：只按 node_label 精确匹配
    std::vector<uint32_t> srcRanks;
    Result ret = ResolveDrainSource(metaMgrProxy, nodeLabel, srcRanks, result);
    if (ret != MMC_OK) {
        return ret;
    }

    const auto dstRanks = ResolveDrainTargets(metaMgrProxy, targetNodeLabels);

    if (!targetNodeLabels.empty() && dstRanks.empty()) {
        result["message"] = "no rank matches target_node_labels";
        return MMC_INVALID_PARAM;
    }
    const uint32_t concurrency = std::max(1U, maxConcurrency);
    MMC_LOG_INFO("DrainJob submit: node_label[" << nodeLabel << "], srcRanks=" << srcRanks.size()
                                                << ", dstRanks=" << dstRanks.size() << ", concurrency=" << concurrency);
    // 异步：只提交任务并返回 uuid，立即返回；进度与结果由 GET /api/v1/drain_jobs/query?drain_id=<uuid> 轮询
    std::string drainId;
    ret = metaMgrProxy->SubmitDrain(dstRanks, srcRanks, concurrency, drainId);
    result["success"] = (ret == MMC_OK);
    result["status"] = (ret == MMC_OK) ? "submitted" : "error";
    result["drain_id"] = drainId;
    result["src_ranks"] = srcRanks;
    result["dst_ranks"] = dstRanks;
    if (ret != MMC_OK) {
        result["message"] = "submit drain failed, ret=" + std::to_string(ret);
        result["ret"] = ret;
    }
    return ret;
}

namespace {
/* drain 状态 -> REST 字符串 */
const char *DrainStatusToString(ock::mmc::MmcDrainStats::DrainStatus status)
{
    switch (status) {
        case ock::mmc::MmcDrainStats::SUBMITTED:
            return "submitted";
        case ock::mmc::MmcDrainStats::DONE:
            return "done";
        case ock::mmc::MmcDrainStats::FAILED:
            return "failed";
        case ock::mmc::MmcDrainStats::CANCELLED:
            return "cancelled";
        default:
            return "unknown";
    }
}

nlohmann::json DrainStatsToJson(const ock::mmc::MmcDrainStats &stats)
{
    nlohmann::json item;
    item["drain_id"] = stats.id;
    item["status"] = DrainStatusToString(stats.status.load());
    item["total_keys"] = stats.totalKeys.load();
    item["successful_keys"] = stats.successfulKeys.load();
    item["evicted_keys"] = stats.evictedKeys.load();
    item["skipped_keys"] = stats.skippedKeys.load();
    item["failed_keys"] = stats.failedKeys.load();
    item["cancelled_keys"] = stats.cancelledKeys.load();
    item["oom_keys"] = stats.oomKeys.load();
    item["total_blobs"] = stats.totalBlobs.load();
    item["moved_blobs"] = stats.movedBlobs.load();
    item["moved_bytes"] = stats.movedBytes.load();
    return item;
}
} // namespace

Result MmcRestApiFacade::CancelDrainJob(const std::string &drainId, nlohmann::json &result) const
{
    if (metaService_ == nullptr || metaService_->GetMetaMgrProxy() == nullptr) {
        result["status"] = "error";
        result["message"] = "meta service unavailable";
        return MMC_NOT_INITIALIZED;
    }
    if (drainId.empty()) {
        result["status"] = "error";
        result["message"] = "missing 'drain_id' in request body";
        return MMC_INVALID_PARAM;
    }
    const Result ret = metaService_->GetMetaMgrProxy()->CancelDrain(drainId);
    if (ret == MMC_UNMATCHED_KEY) {
        result["status"] = "error";
        result["message"] = "drain job not found, drain_id=" + drainId;
        return ret;
    }
    if (ret != MMC_OK) {
        result["status"] = "error";
        result["message"] = "drain job already finished, drain_id=" + drainId;
        return ret;
    }
    // 只表示"取消请求已受理"：迁移线程会在下一个 blob 边界退出，结果用 query 轮询到 cancelled
    result["success"] = true;
    result["status"] = "cancelling";
    result["drain_id"] = drainId;
    return MMC_OK;
}

Result MmcRestApiFacade::QueryDrainJob(const std::string &drainId, nlohmann::json &result) const
{
    if (metaService_ == nullptr || metaService_->GetMetaMgrProxy() == nullptr) {
        result["status"] = "error";
        result["message"] = "meta service unavailable";
        return MMC_NOT_INITIALIZED;
    }
    const auto &proxy = metaService_->GetMetaMgrProxy();
    if (!drainId.empty()) {
        // 按 uuid 精确查询：直接把该任务的每个字段平铺返回（对齐 Mooncake 的 query=uuid 用法）
        const auto stats = proxy->GetDrainStats(drainId);
        if (stats == nullptr) {
            result["status"] = "error";
            result["message"] = "drain job not found, drain_id=" + drainId;
            return MMC_UNMATCHED_KEY;
        }
        result = DrainStatsToJson(*stats);
        result["success"] = true;
        return MMC_OK;
    }

    // 不带 drain_id：返回全部任务 + 当前 draining 的 rank 列表
    nlohmann::json drains = nlohmann::json::array();
    for (const auto &stats : proxy->GetDrainStats()) {
        if (stats != nullptr) {
            drains.push_back(DrainStatsToJson(*stats));
        }
    }
    result["success"] = true;
    result["draining_ranks"] = proxy->GetDrainingRanks();
    result["count"] = result["draining_ranks"].size();
    result["drains"] = drains;
    return MMC_OK;
}

struct MmcRestApiFacade::MetricsData {
    std::vector<RestSegmentSnapshot> segments;
    size_t keyCount{0};
    MmcMetaMetricSnapshot snapshot;
    RestUsageSnapshot hbmUsage;
    RestUsageSnapshot dramUsage;
    RestUsageSnapshot ssdUsage;
};

Result MmcRestApiFacade::CollectMetrics(MetricsData &data, const char *caller) const
{
    Result ret = GetAllSegmentSnapshots(data.segments);
    if (ret != MMC_OK) {
        return ret;
    }

    ret = GetKeyCount(data.keyCount);
    if (ret != MMC_OK) {
        return ret;
    }

    MmcMetaMetricManager &metricManager = MmcMetaMetricManager::GetInstance();
    metricManager.SetKeyCount(data.keyCount);
    data.snapshot = metricManager.GetSnapshot();
    ret = BuildUsageFromMedium(data.segments, kLowerMediumHbm, data.hbmUsage);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("BuildUsageFromMedium HBM failed in " << caller << ", ret=" << ret);
        return ret;
    }
    ret = BuildUsageFromMedium(data.segments, kLowerMediumDram, data.dramUsage);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("BuildUsageFromMedium DRAM failed in " << caller << ", ret=" << ret);
        return ret;
    }
    // SSD usage 可能为空（未配置 SSD），不阻塞流程
    ret = BuildSsdUsageFromUbsIo(data.ssdUsage);
    if (ret != MMC_OK) {
        MMC_LOG_WARN("BuildSsdUsageFromUbsIo failed in " << caller << ", ret=" << ret);
    }
    return MMC_OK;
}

namespace {
void AppendObjectOperationSummary(std::ostringstream &oss, const MmcMetaMetricSnapshot &metricSnapshot)
{
    oss << " alloc_req=" << metricSnapshot.allocRequestCount << " alloc_success=" << metricSnapshot.allocSuccessCount
        << " alloc_fail=" << metricSnapshot.allocFailureCount
        << " local_first_fallback=" << metricSnapshot.localFirstFallbackCount
        << " batch_alloc_req=" << metricSnapshot.batchAllocRequestCount
        << " batch_alloc_success=" << metricSnapshot.batchAllocSuccessCount
        << " batch_alloc_fail=" << metricSnapshot.batchAllocFailureCount
        << " get_req=" << metricSnapshot.getRequestCount << " get_success=" << metricSnapshot.getSuccessCount
        << " get_fail=" << metricSnapshot.getFailureCount << " get_not_found=" << metricSnapshot.getNotFoundCount
        << " batch_get_req=" << metricSnapshot.batchGetRequestCount
        << " batch_get_success=" << metricSnapshot.batchGetSuccessCount
        << " batch_get_fail=" << metricSnapshot.batchGetFailureCount
        << " batch_get_not_found=" << metricSnapshot.batchGetNotFoundCount
        << " remove_req=" << metricSnapshot.removeRequestCount
        << " remove_success=" << metricSnapshot.removeSuccessCount
        << " remove_fail=" << metricSnapshot.removeFailureCount
        << " remove_not_found=" << metricSnapshot.removeNotFoundCount
        << " batch_remove_req=" << metricSnapshot.batchRemoveRequestCount
        << " batch_remove_success=" << metricSnapshot.batchRemoveSuccessCount
        << " batch_remove_fail=" << metricSnapshot.batchRemoveFailureCount
        << " batch_remove_not_found=" << metricSnapshot.batchRemoveNotFoundCount
        << " remove_all_req=" << metricSnapshot.removeAllRequestCount
        << " remove_all_success=" << metricSnapshot.removeAllSuccessCount
        << " remove_all_fail=" << metricSnapshot.removeAllFailureCount
        << " update_state_req=" << metricSnapshot.updateStateRequestCount
        << " update_state_success=" << metricSnapshot.updateStateSuccessCount
        << " update_state_fail=" << metricSnapshot.updateStateFailureCount
        << " update_state_not_found=" << metricSnapshot.updateStateNotFoundCount
        << " batch_update_state_req=" << metricSnapshot.batchUpdateStateRequestCount
        << " batch_update_state_success=" << metricSnapshot.batchUpdateStateSuccessCount
        << " batch_update_state_fail=" << metricSnapshot.batchUpdateStateFailureCount
        << " batch_update_state_not_found=" << metricSnapshot.batchUpdateStateNotFoundCount;
}

void AppendLookupSummary(std::ostringstream &oss, const MmcMetaMetricSnapshot &metricSnapshot)
{
    oss << " query_req=" << metricSnapshot.queryRequestCount << " query_success=" << metricSnapshot.querySuccessCount
        << " query_fail=" << metricSnapshot.queryFailureCount
        << " query_not_found=" << metricSnapshot.queryNotFoundCount
        << " batch_query_req=" << metricSnapshot.batchQueryRequestCount
        << " batch_query_success=" << metricSnapshot.batchQuerySuccessCount
        << " batch_query_fail=" << metricSnapshot.batchQueryFailureCount
        << " batch_query_not_found=" << metricSnapshot.batchQueryNotFoundCount
        << " get_all_keys_req=" << metricSnapshot.getAllKeysRequestCount
        << " get_all_keys_success=" << metricSnapshot.getAllKeysSuccessCount
        << " get_all_keys_fail=" << metricSnapshot.getAllKeysFailureCount
        << " exist_key_req=" << metricSnapshot.existKeyRequestCount
        << " exist_key_success=" << metricSnapshot.existKeySuccessCount
        << " exist_key_fail=" << metricSnapshot.existKeyFailureCount
        << " exist_key_not_found=" << metricSnapshot.existKeyNotFoundCount
        << " batch_exist_key_req=" << metricSnapshot.batchExistKeyRequestCount
        << " batch_exist_key_success=" << metricSnapshot.batchExistKeySuccessCount
        << " batch_exist_key_fail=" << metricSnapshot.batchExistKeyFailureCount
        << " batch_exist_key_not_found=" << metricSnapshot.batchExistKeyNotFoundCount
        << " mount_req=" << metricSnapshot.mountRequestCount << " mount_success=" << metricSnapshot.mountSuccessCount
        << " mount_fail=" << metricSnapshot.mountFailureCount << " unmount_req=" << metricSnapshot.unmountRequestCount
        << " unmount_success=" << metricSnapshot.unmountSuccessCount
        << " unmount_fail=" << metricSnapshot.unmountFailureCount;
}

void AppendRankMetrics(std::ostringstream &oss, const MmcMetaMetricSnapshot &metricSnapshot)
{
    // per-rank internal counters (SimplePerRankCounter, not in registry)
    if (MmcMetaMetricManager::IsPerRankEnabled()) {
        AppendPerRankPrometheus(oss, "memcache_evict_operations_total", metricSnapshot.evictCountByRank);
        AppendPerRankPrometheus(oss, "memcache_get_hits_dram_total", metricSnapshot.getHitDramCountByRank);
        AppendPerRankPrometheus(oss, "memcache_get_hits_ssd_total", metricSnapshot.getHitSsdCountByRank);
        AppendPerRankPrometheus(oss, "memcache_rewarm_total", metricSnapshot.rewarmCountByRank);
        AppendPerRankPrometheus(oss, "memcache_flush_blobs_total", metricSnapshot.asyncFlushBlobAddedByRank);
        AppendPerRankPrometheus(oss, "memcache_flush_bytes_total", metricSnapshot.asyncFlushBlobBytesByRank);
        AppendPerRankPrometheus(oss, "memcache_rewarm_failed_total", metricSnapshot.rewarmFailCountByRank);
        AppendPerRankPrometheus(oss, "memcache_rewarm_bytes_total", metricSnapshot.rewarmBytesByRank);
        AppendPerRankPrometheus(oss, "memcache_rewarm_bytes_current", metricSnapshot.rewarmBytesCurrentByRank);
    }

    // per-rank REST API counters (RankedOpMetrics, not in registry)
    if (MmcMetaMetricManager::IsPerRankEnabled()) {
        MmcMetaMetricManager::GetInstance().AppendRestApiPerRankMetrics(oss);
    }
}

void AppendSegmentMetrics(std::ostringstream &oss, const std::vector<RestSegmentSnapshot> &segments)
{
    AppendMetricHeader(oss, "memcache_segment_capacity_bytes", "Segment total capacity in bytes", "gauge");
    for (size_t i = 0; i < segments.size(); ++i) {
        AppendLabeledMetricValue(oss, "memcache_segment_capacity_bytes", "segment", segments[i].segmentName,
                                 segments[i].totalBytes);
    }
    AppendMetricHeader(oss, "memcache_segment_allocated_bytes", "Segment allocated bytes", "gauge");
    for (size_t i = 0; i < segments.size(); ++i) {
        AppendLabeledMetricValue(oss, "memcache_segment_allocated_bytes", "segment", segments[i].segmentName,
                                 segments[i].usedBytes);
    }
    AppendMetricHeader(oss, "memcache_segment_fragmentation_bytes",
                       "Segment internal fragmentation bytes (chunked minus requested)", "gauge");
    for (size_t i = 0; i < segments.size(); ++i) {
        AppendLabeledMetricValue(oss, "memcache_segment_fragmentation_bytes", "segment", segments[i].segmentName,
                                 segments[i].fragmentationBytes);
    }
}

void AppendMediumMetrics(std::ostringstream &oss, const RestUsageSnapshot &hbmUsage, const RestUsageSnapshot &dramUsage,
                         const RestUsageSnapshot &ssdUsage)
{
    AppendMetricHeader(oss, "memcache_total_capacity_bytes", "Total capacity by medium in bytes", "gauge");
    AppendLabeledMetricValue(oss, "memcache_total_capacity_bytes", "medium", kLowerMediumHbm, hbmUsage.totalBytes);
    AppendLabeledMetricValue(oss, "memcache_total_capacity_bytes", "medium", kLowerMediumDram, dramUsage.totalBytes);
    if (ssdUsage.totalBytes > 0 || ssdUsage.usedBytes > 0) {
        AppendLabeledMetricValue(oss, "memcache_total_capacity_bytes", "medium", kLowerMediumSsd, ssdUsage.totalBytes);
    }
    AppendMetricHeader(oss, "memcache_allocated_bytes", "Allocated bytes by medium", "gauge");
    AppendLabeledMetricValue(oss, "memcache_allocated_bytes", "medium", kLowerMediumHbm, hbmUsage.usedBytes);
    AppendLabeledMetricValue(oss, "memcache_allocated_bytes", "medium", kLowerMediumDram, dramUsage.usedBytes);
    if (ssdUsage.totalBytes > 0 || ssdUsage.usedBytes > 0) {
        AppendLabeledMetricValue(oss, "memcache_allocated_bytes", "medium", kLowerMediumSsd, ssdUsage.usedBytes);
    }
}

void AppendObjectOperationMetrics(std::ostringstream &oss, const MmcMetaMetricSnapshot &metricSnapshot)
{
    AppendOperationMetrics(oss, "alloc", "Alloc", metricSnapshot.allocRequestCount, metricSnapshot.allocSuccessCount,
                           metricSnapshot.allocFailureCount);
    AppendMetricHeader(oss, "memcache_local_first_fallback_total",
                       "Total number of Alloc fallbacks when local-first ranks unavailable", "counter");
    AppendMetricValue(oss, "memcache_local_first_fallback_total", metricSnapshot.localFirstFallbackCount);
    AppendOperationMetrics(oss, "batch_alloc", "BatchAlloc", metricSnapshot.batchAllocRequestCount,
                           metricSnapshot.batchAllocSuccessCount, metricSnapshot.batchAllocFailureCount);
    AppendOperationMetrics(oss, "get", "Get", metricSnapshot.getRequestCount, metricSnapshot.getSuccessCount,
                           metricSnapshot.getFailureCount, true, metricSnapshot.getNotFoundCount);
    AppendOperationMetrics(oss, "batch_get", "BatchGet", metricSnapshot.batchGetRequestCount,
                           metricSnapshot.batchGetSuccessCount, metricSnapshot.batchGetFailureCount, true,
                           metricSnapshot.batchGetNotFoundCount);
    AppendOperationMetrics(oss, "remove", "Remove", metricSnapshot.removeRequestCount,
                           metricSnapshot.removeSuccessCount, metricSnapshot.removeFailureCount, true,
                           metricSnapshot.removeNotFoundCount);
    AppendOperationMetrics(oss, "batch_remove", "BatchRemove", metricSnapshot.batchRemoveRequestCount,
                           metricSnapshot.batchRemoveSuccessCount, metricSnapshot.batchRemoveFailureCount, true,
                           metricSnapshot.batchRemoveNotFoundCount);
    AppendOperationMetrics(oss, "remove_all", "RemoveAll", metricSnapshot.removeAllRequestCount,
                           metricSnapshot.removeAllSuccessCount, metricSnapshot.removeAllFailureCount);
    AppendOperationMetrics(oss, "update_state", "UpdateState", metricSnapshot.updateStateRequestCount,
                           metricSnapshot.updateStateSuccessCount, metricSnapshot.updateStateFailureCount, true,
                           metricSnapshot.updateStateNotFoundCount);
    AppendOperationMetrics(oss, "batch_update_state", "BatchUpdateState", metricSnapshot.batchUpdateStateRequestCount,
                           metricSnapshot.batchUpdateStateSuccessCount, metricSnapshot.batchUpdateStateFailureCount,
                           true, metricSnapshot.batchUpdateStateNotFoundCount);
}

void AppendLookupMetrics(std::ostringstream &oss, const MmcMetaMetricSnapshot &metricSnapshot)
{
    AppendOperationMetrics(oss, "query", "Query", metricSnapshot.queryRequestCount, metricSnapshot.querySuccessCount,
                           metricSnapshot.queryFailureCount, true, metricSnapshot.queryNotFoundCount);
    AppendOperationMetrics(oss, "batch_query", "BatchQuery", metricSnapshot.batchQueryRequestCount,
                           metricSnapshot.batchQuerySuccessCount, metricSnapshot.batchQueryFailureCount, true,
                           metricSnapshot.batchQueryNotFoundCount);
    AppendOperationMetrics(oss, "get_all_keys", "GetAllKeys", metricSnapshot.getAllKeysRequestCount,
                           metricSnapshot.getAllKeysSuccessCount, metricSnapshot.getAllKeysFailureCount);
    AppendOperationMetrics(oss, "exist_key", "ExistKey", metricSnapshot.existKeyRequestCount,
                           metricSnapshot.existKeySuccessCount, metricSnapshot.existKeyFailureCount, true,
                           metricSnapshot.existKeyNotFoundCount);
    AppendOperationMetrics(oss, "batch_exist_key", "BatchExistKey", metricSnapshot.batchExistKeyRequestCount,
                           metricSnapshot.batchExistKeySuccessCount, metricSnapshot.batchExistKeyFailureCount, true,
                           metricSnapshot.batchExistKeyNotFoundCount);
    AppendOperationMetrics(oss, "mount", "Mount", metricSnapshot.mountRequestCount, metricSnapshot.mountSuccessCount,
                           metricSnapshot.mountFailureCount);
    AppendOperationMetrics(oss, "unmount", "Unmount", metricSnapshot.unmountRequestCount,
                           metricSnapshot.unmountSuccessCount, metricSnapshot.unmountFailureCount);
}

void AppendCacheMetrics(std::ostringstream &oss, const MmcMetaMetricSnapshot &metricSnapshot, size_t keyCount,
                        const MmcMetaManagerPtr &metaManager)
{
    AppendMetricHeader(oss, "memcache_evict_operations_total", "Total number of eviction operations", "counter");
    AppendMetricValue(oss, "memcache_evict_operations_total", metricSnapshot.evictCount);
    AppendMetricHeader(oss, "memcache_evict_running", "Whether eviction (GC) is currently running (1=yes, 0=no)",
                       "gauge");
    AppendMetricValue(oss, "memcache_evict_running", metaManager != nullptr && metaManager->IsEvictRunning() ? 1 : 0);
    AppendMetricHeader(oss, "memcache_flush_blobs_total", "Total number of SSD blobs registered via async flush",
                       "counter");
    AppendMetricValue(oss, "memcache_flush_blobs_total", metricSnapshot.asyncFlushBlobAdded);
    AppendMetricHeader(oss, "memcache_flush_bytes_total", "Total bytes flushed to SSD via async flush", "counter");
    AppendMetricValue(oss, "memcache_flush_bytes_total", metricSnapshot.asyncFlushBlobBytes);
    AppendMetricHeader(oss, "memcache_get_hits_dram_total", "Total number of Get hits served from DRAM", "counter");
    AppendMetricValue(oss, "memcache_get_hits_dram_total", metricSnapshot.getHitDramCount);
    AppendMetricHeader(oss, "memcache_get_hits_ssd_total",
                       "Total number of Get hits served from SSD (direct read or rewarm)", "counter");
    AppendMetricValue(oss, "memcache_get_hits_ssd_total", metricSnapshot.getHitSsdCount);
    AppendMetricHeader(oss, "memcache_query_hit_keys_total", "Total number of keys hit by Query and BatchQuery",
                       "counter");
    AppendMetricValue(oss, "memcache_query_hit_keys_total", metricSnapshot.queryHitKeysCount);
    AppendMetricHeader(oss, "memcache_rewarm_total", "Total number of SSD->DRAM rewarm operations", "counter");
    AppendMetricValue(oss, "memcache_rewarm_total", metricSnapshot.rewarmCount);
    AppendMetricHeader(oss, "memcache_rewarm_failed_total", "Total number of failed SSD->DRAM rewarm operations",
                       "counter");
    AppendMetricValue(oss, "memcache_rewarm_failed_total", metricSnapshot.rewarmFailCount);
    AppendMetricHeader(oss, "memcache_rewarm_bytes_total", "Total bytes rewarmed from SSD to DRAM", "counter");
    AppendMetricValue(oss, "memcache_rewarm_bytes_total", metricSnapshot.rewarmBytesCount);
    AppendMetricHeader(oss, "memcache_rewarm_bytes_current", "Current bytes occupied by rewarmed data", "gauge");
    AppendMetricValue(oss, "memcache_rewarm_bytes_current", metricSnapshot.rewarmBytesCurrent);
    AppendMetricHeader(oss, "memcache_stored_keys", "Current number of stored keys", "gauge");
    AppendMetricValue(oss, "memcache_stored_keys", keyCount);
}

void AppendKvEventMetrics(std::ostringstream &oss, const kv_event::KvEventStats &kvStats)
{
    AppendMetricHeader(oss, "memcache_kv_events_published_total", "Total KV cache events published", "counter");
    AppendMetricValue(oss, "memcache_kv_events_published_total", kvStats.publishedEvents);
    AppendMetricHeader(oss, "memcache_kv_events_published_by_type_total",
                       "Total KV cache events published by event type", "counter");
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_type_total", "type", "stored",
                             kvStats.publishedStoredEvents);
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_type_total", "type", "removed",
                             kvStats.publishedRemovedEvents);
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_type_total", "type", "cleared",
                             kvStats.publishedClearedEvents);
    AppendMetricHeader(oss, "memcache_kv_events_published_by_medium_total",
                       "Total KV cache events published by storage medium", "counter");
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_medium_total", "medium", kLowerMediumHbm,
                             kvStats.publishedHbmEvents);
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_medium_total", "medium", kLowerMediumDram,
                             kvStats.publishedDramEvents);
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_medium_total", "medium", kLowerMediumSsd,
                             kvStats.publishedSsdEvents);
    AppendLabeledMetricValue(oss, "memcache_kv_events_published_by_medium_total", "medium", "unknown",
                             kvStats.publishedUnknownMediumEvents);
    AppendMetricHeader(oss, "memcache_kv_events_dropped_total", "Total KV cache events dropped on queue pressure",
                       "counter");
    AppendMetricValue(oss, "memcache_kv_events_dropped_total", kvStats.droppedEvents);
    AppendMetricHeader(oss, "memcache_kv_events_dropped_stored_total",
                       "Total KV cache stored events dropped on full queue", "counter");
    AppendMetricValue(oss, "memcache_kv_events_dropped_stored_total", kvStats.droppedStoredEvents);
    AppendMetricHeader(oss, "memcache_kv_events_dropped_high_priority_total",
                       "Total KV cache removed or cleared events dropped after hard queue limit", "counter");
    AppendMetricValue(oss, "memcache_kv_events_dropped_high_priority_total", kvStats.droppedHighPriorityEvents);
    AppendMetricHeader(oss, "memcache_kv_events_skipped_unparsed_total",
                       "Total KV cache events that could not derive block_hashes from object key", "counter");
    AppendMetricValue(oss, "memcache_kv_events_skipped_unparsed_total", kvStats.skippedUnparsedKeys);
    AppendMetricHeader(oss, "memcache_kv_events_queue_size", "Current KV cache event queue size", "gauge");
    AppendMetricValue(oss, "memcache_kv_events_queue_size", kvStats.queueSize);
    AppendMetricHeader(oss, "memcache_kv_events_queue_capacity", "Configured KV cache event soft queue capacity",
                       "gauge");
    AppendMetricValue(oss, "memcache_kv_events_queue_capacity", kvStats.queueCapacity);
    AppendMetricHeader(oss, "memcache_kv_events_publisher_active", "Whether KV event publishing is active", "gauge");
    AppendMetricValue(oss, "memcache_kv_events_publisher_active", kvStats.publisherActive ? 1 : 0);
    AppendMetricHeader(oss, "memcache_kv_events_last_sequence", "Last published KV event ZMQ sequence", "gauge");
    AppendMetricValue(oss, "memcache_kv_events_last_sequence", kvStats.lastSequence);
}
} // namespace

Result MmcRestApiFacade::BuildMetricsSummary(bool serviceReady, std::string &result) const
{
    (void)serviceReady;
    MetricsData data;
    const Result ret = CollectMetrics(data, __func__);
    if (ret != MMC_OK) {
        return ret;
    }
    const auto &metricSnapshot = data.snapshot;
    std::ostringstream oss;
    oss << "keys=" << data.keyCount << " evict=" << metricSnapshot.evictCount
        << " rewarm=" << metricSnapshot.rewarmCount << " rewarm_fail=" << metricSnapshot.rewarmFailCount
        << " rewarm_bytes_total=" << metricSnapshot.rewarmBytesCount
        << " rewarm_bytes_current=" << metricSnapshot.rewarmBytesCurrent
        << " flush_blobs=" << metricSnapshot.asyncFlushBlobAdded
        << " flush_bytes=" << metricSnapshot.asyncFlushBlobBytes << " get_hit_dram=" << metricSnapshot.getHitDramCount
        << " get_hit_ssd=" << metricSnapshot.getHitSsdCount << " query_hit_keys=" << metricSnapshot.queryHitKeysCount
        << " hbm_used=" << BuildUsedText(data.hbmUsage) << " dram_used=" << BuildUsedText(data.dramUsage)
        << " ssd_used=" << BuildUsedText(data.ssdUsage);
    AppendObjectOperationSummary(oss, metricSnapshot);
    AppendLookupSummary(oss, metricSnapshot);
    if (MmcMetaMetricManager::IsPerRankEnabled()) {
        AppendPerRankText(oss, "evict_by_rank", metricSnapshot.evictCountByRank);
        AppendPerRankText(oss, "get_hit_dram_by_rank", metricSnapshot.getHitDramCountByRank);
        AppendPerRankText(oss, "get_hit_ssd_by_rank", metricSnapshot.getHitSsdCountByRank);
        AppendPerRankText(oss, "rewarm_by_rank", metricSnapshot.rewarmCountByRank);
        AppendPerRankText(oss, "rewarm_fail_by_rank", metricSnapshot.rewarmFailCountByRank);
        AppendPerRankText(oss, "rewarm_bytes_by_rank", metricSnapshot.rewarmBytesByRank);
        AppendPerRankText(oss, "rewarm_bytes_current_by_rank", metricSnapshot.rewarmBytesCurrentByRank);
        AppendPerRankText(oss, "flush_blobs_by_rank", metricSnapshot.asyncFlushBlobAddedByRank);
        AppendPerRankText(oss, "flush_bytes_by_rank", metricSnapshot.asyncFlushBlobBytesByRank);
    }
    result = oss.str();
    return MMC_OK;
}

Result MmcRestApiFacade::BuildPrometheusMetrics(bool serviceReady, std::string &result) const
{
    (void)serviceReady;
    MetricsData data;
    const Result ret = CollectMetrics(data, __func__);
    if (ret != MMC_OK) {
        return ret;
    }
    const auto &metricSnapshot = data.snapshot;
    std::ostringstream oss;
    AppendRankMetrics(oss, metricSnapshot);
    AppendSegmentMetrics(oss, data.segments);
    AppendMediumMetrics(oss, data.hbmUsage, data.dramUsage, data.ssdUsage);
    AppendObjectOperationMetrics(oss, metricSnapshot);
    AppendLookupMetrics(oss, metricSnapshot);
    AppendCacheMetrics(oss, metricSnapshot, data.keyCount, metaManager_);
    const kv_event::KvEventStats kvStats =
        metaManager_ != nullptr ? metaManager_->GetKvEventStats() : kv_event::KvEventStats{};
    AppendKvEventMetrics(oss, kvStats);
    AppendClientMetrics(oss);

    result = oss.str();
    return MMC_OK;
}

void MmcRestApiFacade::AppendClientMetrics(std::ostringstream &oss) const
{
    const auto clientViews = MmcClientMetricStore::GetInstance().GetAll(CLIENT_METRIC_STALE_THRESHOLD_SECONDS);
    if (clientViews.empty()) {
        return;
    }

    std::vector<RankMetricView> freshViews;
    AppendClientStale(oss, clientViews, freshViews);
    if (freshViews.empty()) {
        return;
    }

    AppendBandwidthWindowGauges(oss, freshViews);
    AppendBandwidthCumulativeCounters(oss, freshViews);
    AppendBandwidthLatency(oss, freshViews);
    AppendBandwidthBytesPerSec(oss, freshViews);
    AppendUbsIoAggregate(oss, freshViews);
    AppendUbsIoPerDisk(oss, freshViews);
}

nlohmann::json MmcRestApiFacade::BuildKvEventsStatus() const
{
    nlohmann::json body;
    const bool enabled = metaManager_ != nullptr && metaManager_->KvEventsEnabled();
    const kv_event::KvEventStats stats =
        metaManager_ != nullptr ? metaManager_->GetKvEventStats() : kv_event::KvEventStats{};
    body["enabled"] = enabled;
    body["published_batches"] = stats.publishedBatches;
    body["published_events"] = stats.publishedEvents;
    body["dropped_events"] = stats.droppedEvents;
    body["dropped_stored_events"] = stats.droppedStoredEvents;
    body["dropped_high_priority_events"] = stats.droppedHighPriorityEvents;
    body["skipped_unparsed_keys"] = stats.skippedUnparsedKeys;
    body["queue_size"] = stats.queueSize;
    body["queue_capacity"] = stats.queueCapacity;
    body["publisher_active"] = stats.publisherActive;
    body["last_sequence"] = stats.lastSequence;
    body["published_by_type"] = {
        {"stored", stats.publishedStoredEvents},
        {"removed", stats.publishedRemovedEvents},
        {"cleared", stats.publishedClearedEvents},
    };
    body["published_by_medium"] = {
        {"hbm", stats.publishedHbmEvents},
        {"dram", stats.publishedDramEvents},
        {"ssd", stats.publishedSsdEvents},
        {"unknown", stats.publishedUnknownMediumEvents},
    };
    return body;
}

Result MmcRestApiFacade::GetPtracerText(std::string &result) const
{
    const char *ptracerText = ptracer_get_all_tp_string();
    if (ptracerText == nullptr) {
        MMC_LOG_ERROR("ptracer_get_all_tp_string failed");
        return MMC_ERROR;
    }
    result = ptracerText;
    return MMC_OK;
}

Result MmcRestApiFacade::GetAllocFreeLatencyText(std::string &result) const
{
    std::string ptracerText;
    Result ret = GetPtracerText(ptracerText);
    if (ret != MMC_OK) {
        return ret;
    }

    std::istringstream iss(ptracerText);
    std::ostringstream oss;
    std::string line;
    bool firstLine = true;
    while (std::getline(iss, line)) {
        if (firstLine) {
            oss << line << '\n';
            firstLine = false;
            continue;
        }
        if (line.find(kPtracerAllocName) != std::string::npos || line.find(kPtracerRemoveName) != std::string::npos) {
            oss << line << '\n';
        }
    }
    result = oss.str();
    return MMC_OK;
}

RestHaSnapshot MmcRestApiFacade::GetHaSnapshot() const
{
    if (!haSnapshotProvider_) {
        return RestHaSnapshot{};
    }
    return haSnapshotProvider_();
}

Result MmcRestApiFacade::GetSegmentInfoJson(nlohmann::json &result) const
{
    MMC_VALIDATE_RETURN(metaManager_ != nullptr, "meta manager is nullptr", MMC_NOT_INITIALIZED);
    result = metaManager_->GetAllSegmentInfo();
    return MMC_OK;
}

Result MmcRestApiFacade::BuildUsageFromMedium(const std::vector<RestSegmentSnapshot> &segments,
                                              const std::string &medium, RestUsageSnapshot &usage) const
{
    usage = RestUsageSnapshot{};
    const std::string targetMedium = ToLower(medium);
    for (size_t i = 0; i < segments.size(); ++i) {
        if (ToLower(segments[i].medium) != targetMedium) {
            continue;
        }
        usage.totalBytes += segments[i].totalBytes;
        usage.usedBytes += segments[i].usedBytes;
    }
    usage.freeBytes = usage.totalBytes >= usage.usedBytes ? (usage.totalBytes - usage.usedBytes) : 0;
    usage.usageRatio = usage.totalBytes == 0 ? 0.0 : static_cast<double>(usage.usedBytes) / usage.totalBytes;
    return MMC_OK;
}

std::string MmcRestApiFacade::BuildSegmentId(uint32_t rank, const std::string &medium)
{
    return std::string("rank-") + std::to_string(rank) + "-" + ToLower(medium);
}

std::string MmcRestApiFacade::JoinLines(const std::vector<std::string> &items)
{
    std::ostringstream oss;
    for (size_t i = 0; i < items.size(); ++i) {
        oss << items[i] << '\n';
    }
    return oss.str();
}

uint64_t MmcRestApiFacade::CurrentTimestamp()
{
    return static_cast<uint64_t>(std::time(nullptr));
}

} // namespace mmc
} // namespace ock
