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

#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <ctime>

#include "nlohmann/json.hpp"

#include "mmc_logger.h"
#include "mmc_tls_util.h"
#include "common/mmc_functions.h"

#include "mmc_http_server.h"

// REST 管理面并发度：drain 是同步 handler，会独占一个 worker，这里按 16 放宽，
// 避免 2 个长耗时迁移就把 /health、/metrics 一起堵住
constexpr uint32_t kHttpWorkerCount = 16;
constexpr uint32_t kDefaultDrainConcurrency = 8;
constexpr char kContentTypeJsonUtf8[] = "application/json; charset=utf-8";
constexpr char kContentTypeTextUtf8[] = "text/plain; charset=utf-8";
constexpr char kContentTypePrometheus[] = "text/plain; version=0.0.4";
constexpr char kMetadataUpdatedText[] = "metadata updated";
constexpr char kMetadataDeletedText[] = "metadata deleted";
constexpr char K_KEY_DELETED_TEXT[] = "key deleted";
constexpr char K_ALL_KEYS_DELETED_TEXT[] = "all keys deleted";
constexpr char kErrorInternalServer[] = "Internal server error";
constexpr char kErrorKeyNotFound[] = "Key not found";
constexpr char kErrorSegmentNotFound[] = "Segment not found";
constexpr char kErrorMetadataNotFound[] = "Metadata key not found";
constexpr char kErrorInvalidRemoveFlags[] = "Invalid 'flags' parameter";

namespace {

uint64_t CurrentTimestamp()
{
    return static_cast<uint64_t>(std::time(nullptr));
}

std::string BuildMissingParameterMessage(const std::string &paramName)
{
    return "Missing '" + paramName + "' parameter";
}

std::string BodyToString(ock::acc::AccHttpRequestContext &ctx)
{
    if (ctx.BodyPtr() != nullptr && ctx.BodyLen() > 0) {
        return std::string(static_cast<const char *>(ctx.BodyPtr()), ctx.BodyLen());
    }
    return {};
}

int ReplyTextOk(ock::acc::AccHttpRequestContext &ctx, const std::string &body,
                const char *contentType = kContentTypeTextUtf8)
{
    return ctx.Reply(ock::acc::AccHttpStatusCode::OK, contentType, body);
}

int ReplyJsonOk(ock::acc::AccHttpRequestContext &ctx, const nlohmann::json &body)
{
    return ctx.Reply(ock::acc::AccHttpStatusCode::OK, kContentTypeJsonUtf8, body.dump());
}

int ReplyJsonError200(ock::acc::AccHttpRequestContext &ctx, const std::string &message)
{
    nlohmann::json errorBody;
    errorBody["success"] = false;
    errorBody["error_message"] = message;
    errorBody["timestamp"] = CurrentTimestamp();
    return ReplyJsonOk(ctx, errorBody);
}

/**
 * @brief 统一错误响应：body 结构与 200 错误一致（success=false + error_message + timestamp），
 *        仅 HTTP 状态码不同，便于调用方用同一套解析逻辑。
 */
int ReplyJsonError(ock::acc::AccHttpRequestContext &ctx, ock::acc::AccHttpStatusCode statusCode,
                   const std::string &message)
{
    nlohmann::json errorBody;
    errorBody["success"] = false;
    errorBody["error_message"] = message;
    errorBody["timestamp"] = CurrentTimestamp();
    return ctx.Reply(statusCode, kContentTypeJsonUtf8, errorBody.dump());
}

/** @brief 客户端错误（请求体/参数非法）统一返回 400 */
int ReplyJsonError400(ock::acc::AccHttpRequestContext &ctx, const std::string &message)
{
    return ReplyJsonError(ctx, ock::acc::AccHttpStatusCode::BAD_REQUEST, message);
}

bool GetRequiredParam(ock::acc::AccHttpRequestContext &ctx, const std::string &paramName, std::string &value)
{
    const auto params = ctx.Params();
    const auto paramIt = params.find(paramName);
    if (paramIt == params.end()) {
        ReplyJsonError200(ctx, BuildMissingParameterMessage(paramName));
        return false;
    }
    value = paramIt->second;
    return true;
}

bool GetOptionalUint32Param(ock::acc::AccHttpRequestContext &ctx, const std::string &paramName, uint32_t &value)
{
    const auto params = ctx.Params();
    const auto paramIt = params.find(paramName);
    if (paramIt == params.end()) {
        return true; // 未传该参数时保持调用方默认值
    }
    constexpr int decimalBase = 10;
    const std::string &raw = paramIt->second;
    char *end = nullptr;
    errno = 0;
    const unsigned long parsed = std::strtoul(raw.c_str(), &end, decimalBase);
    if (raw.empty() || !std::isdigit(static_cast<unsigned char>(raw[0])) || errno != 0 || end == raw.c_str() ||
        *end != '\0' || parsed > UINT32_MAX) {
        ReplyJsonError200(ctx, "Invalid '" + paramName + "' parameter");
        return false;
    }
    value = static_cast<uint32_t>(parsed);
    return true;
}

bool GetStringArray(const nlohmann::json &array, std::vector<std::string> &items)
{
    items.clear();
    for (const auto &element : array) {
        if (!element.is_string()) {
            return false;
        }
        items.push_back(element.get<std::string>());
    }
    return true;
}

void SplitCommaSeparated(const std::string &source, std::vector<std::string> &items)
{
    items.clear();
    size_t start = 0;
    while (start <= source.size()) {
        const size_t end = source.find(',', start);
        if (end == std::string::npos) {
            std::string item = source.substr(start);
            if (!item.empty()) {
                items.push_back(std::move(item));
            }
            return;
        }
        std::string item = source.substr(start, end - start);
        if (!item.empty()) {
            items.push_back(std::move(item));
        }
        start = end + 1;
    }
}

} // namespace

namespace ock {
namespace mmc {

MmcHttpServer::~MmcHttpServer()
{
    Stop();
}

void MmcHttpServer::RegisterUrls()
{
    RegisterHealthCheckEndpoint();
    RegisterDataManagementEndpoints();
    RegisterSegmentManagementEndpoints();
    RegisterDrainJobEndpoints();
    RegisterMetricsEndpoint();
    RegisterMfClusterStatusEndpoint();
}

void MmcHttpServer::RegisterHealthCheckEndpoint()
{
    auto healthHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyJsonOk(ctx, restApiFacade_->BuildHealth(IsRunning()));
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/health", healthHandler);

    auto livezHandler = [](acc::AccHttpRequestContext &ctx) -> int32_t {
        return ctx.Reply(acc::AccHttpStatusCode::OK, kContentTypeTextUtf8, "ok");
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/livez", livezHandler);

    auto roleHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, restApiFacade_->GetRole());
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/role", roleHandler);

    auto haStatusHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, restApiFacade_->GetHaStatus());
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/ha_status", haStatusHandler);

    auto leaderHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyJsonOk(ctx, restApiFacade_->BuildLeader());
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/leader", leaderHandler);

    auto kvEventsHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyJsonOk(ctx, restApiFacade_->BuildKvEventsStatus());
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/kv_events/status", kvEventsHandler);
}

Result MmcHttpServer::RemoveEvictedKeys(const std::vector<std::string> &keys, uint32_t flags, size_t &numEvicted,
                                        size_t &numMarked)
{
    Result ret = MMC_OK;
    for (const auto &k : keys) {
        MmcMetaManager::RemoveOutcome outcome = MmcMetaManager::RemoveOutcome::kRemoved;
        ret = restApiFacade_->RemoveKey(k, flags, &outcome);
        if (ret == MMC_OK) {
            if (outcome == MmcMetaManager::RemoveOutcome::kMarkedLazy) {
                ++numMarked;
            } else if (outcome == MmcMetaManager::RemoveOutcome::kRemoved) {
                ++numEvicted;
            }
            // kNoop：key 已在目标层（如 SSD-only 上再次请求 KEEP_SSD），不产生实际释放
            continue;
        }
        // MMC_UNMATCHED_KEY 说明 key 已被上层（如 LRU 淘汰）清除，属预期结果，
        // 与 MMC_OK 一样可继续处理后续 key；其余错误终止处理。
        if (ret != MMC_UNMATCHED_KEY) {
            break;
        }
    }
    return ret;
}

static const char *ParseEvictFlags(const nlohmann::json &body, bool hasLocations, uint32_t &flags)
{
    if (body.contains("flags") && !body["flags"].is_null()) {
        if (!body["flags"].is_number_unsigned() || body["flags"].get<uint64_t>() > UINT32_MAX) {
            return kErrorInvalidRemoveFlags;
        }
        flags = static_cast<uint32_t>(body["flags"].get<uint64_t>());
        if (hasLocations && flags != 0) {
            // flags 只作用于删除路径（无 locations），带 locations 时静默忽略会隐藏调用方错误；
            // 显式传 flags=0 等价于不传，保持兼容
            return "'flags' is only supported when 'locations' is absent";
        }
    }
    return nullptr;
}

static const char *ParseChunkKeys(acc::AccHttpRequestContext &ctx, nlohmann::json &body, std::vector<std::string> &keys)
{
    try {
        body = nlohmann::json::parse(BodyToString(ctx));
    } catch (const nlohmann::json::parse_error &) {
        return "Invalid JSON body";
    }
    if (!body.contains("chunk_hashes") || !body["chunk_hashes"].is_array()) {
        return "Missing 'chunk_hashes' in request body";
    }
    if (!GetStringArray(body["chunk_hashes"], keys)) {
        return "'chunk_hashes' must be an array of strings";
    }
    return nullptr;
}

int32_t MmcHttpServer::HandlePrefetch(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    nlohmann::json body;
    std::vector<std::string> keys;
    if (const char *error = ParseChunkKeys(ctx, body, keys)) {
        return ReplyJsonError200(ctx, error);
    }

    std::string lookupId = body.value("lookup_id", "");
    const Result ret = restApiFacade_->PrefetchKeys(keys);
    if (ret != MMC_OK) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    return ReplyJsonOk(ctx, {{"status", "prefetch_started"}, {"lookup_id", lookupId}, {"num_chunks", keys.size()}});
}

int32_t MmcHttpServer::HandleEvict(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    nlohmann::json body;
    std::vector<std::string> keys;
    if (const char *error = ParseChunkKeys(ctx, body, keys)) {
        return ReplyJsonError200(ctx, error);
    }
    const bool hasLocations = body.contains("locations") && !body["locations"].is_null();
    uint32_t flags = 0;
    if (const char *error = ParseEvictFlags(body, hasLocations, flags)) {
        return ReplyJsonError200(ctx, error);
    }
    // 按实际执行结果统计：懒删除只把 key 标记为优先淘汰，内存尚未释放，计入 num_marked；
    // 其余真实释放了内存层的情况（含 SSD-only key 上懒删除退化为全量删除）计入 num_evicted
    size_t numEvicted = 0;
    size_t numMarked = 0;
    Result ret = MMC_OK;
    if (!hasLocations) {
        ret = RemoveEvictedKeys(keys, flags, numEvicted, numMarked);
    } else {
        ret = restApiFacade_->EvictKeys(keys);
        if (ret == MMC_OK) {
            numEvicted = keys.size();
        }
    }
    // MMC_UNMATCHED_KEY 视为成功（key 已被清除），静默通过；仅真实失败才返回错误
    if (ret != MMC_OK && ret != MMC_UNMATCHED_KEY) {
        if (ret == MMC_INVALID_PARAM) {
            return ReplyJsonError200(ctx, kErrorInvalidRemoveFlags);
        }
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    return ReplyJsonOk(ctx, {{"status", "success"}, {"num_evicted", numEvicted}, {"num_marked", numMarked}});
}

int32_t MmcHttpServer::HandleBatchQueryKeys(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string keyString;
    if (!GetRequiredParam(ctx, "keys", keyString)) {
        return acc::ACC_OK;
    }

    std::vector<std::string> keys;
    SplitCommaSeparated(keyString, keys);
    nlohmann::json result;
    const Result ret = restApiFacade_->BatchQueryKeys(keys, result);
    if (ret != MMC_OK) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    return ReplyJsonOk(ctx, result);
}

int32_t MmcHttpServer::HandleQueryKey(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string key;
    if (!GetRequiredParam(ctx, "key", key)) {
        return acc::ACC_OK;
    }

    nlohmann::json result;
    const Result ret = restApiFacade_->QueryKey(key, result);
    if (ret != MMC_OK) {
        const std::string message = ret == MMC_UNMATCHED_KEY ? kErrorKeyNotFound : kErrorInternalServer;
        return ReplyJsonError200(ctx, message);
    }
    return ReplyJsonOk(ctx, result);
}

int32_t MmcHttpServer::HandleGetAllKeys(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string result;
    const Result ret = restApiFacade_->GetAllKeysText(result);
    if (ret != MMC_OK) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    return ReplyTextOk(ctx, result);
}

int32_t MmcHttpServer::HandleDeleteAllKeys(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    const Result ret = restApiFacade_->RemoveAllKeys();
    if (ret != MMC_OK) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    nlohmann::json body;
    body["success"] = true;
    body["message"] = K_ALL_KEYS_DELETED_TEXT;
    return ReplyJsonOk(ctx, body);
}

int32_t MmcHttpServer::HandleDeleteKey(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string key;
    if (!GetRequiredParam(ctx, "key", key)) {
        return acc::ACC_OK;
    }

    uint32_t flags = 0;
    if (!GetOptionalUint32Param(ctx, "flags", flags)) {
        return acc::ACC_OK;
    }

    const Result ret = restApiFacade_->RemoveKey(key, flags);
    if (ret != MMC_OK) {
        if (ret == MMC_INVALID_PARAM) {
            return ReplyJsonError200(ctx, kErrorInvalidRemoveFlags);
        }
        const std::string message = ret == MMC_UNMATCHED_KEY ? kErrorKeyNotFound : kErrorInternalServer;
        return ReplyJsonError200(ctx, message);
    }
    nlohmann::json body;
    body["success"] = true;
    body["message"] = K_KEY_DELETED_TEXT;
    return ReplyJsonOk(ctx, body);
}

int32_t MmcHttpServer::HandleDeleteMetadata(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string key;
    if (!GetRequiredParam(ctx, "key", key)) {
        return acc::ACC_OK;
    }

    const Result ret = restApiFacade_->DeleteMetadata(key);
    if (ret != MMC_OK) {
        const std::string message =
            ret == ock::smem::StoreErrorCode::NOT_EXIST ? kErrorMetadataNotFound : kErrorInternalServer;
        return ReplyJsonError200(ctx, message);
    }
    return ReplyTextOk(ctx, kMetadataDeletedText);
}

int32_t MmcHttpServer::HandlePutMetadata(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string key;
    if (!GetRequiredParam(ctx, "key", key)) {
        return acc::ACC_OK;
    }

    const std::string body = BodyToString(ctx);
    const Result ret = restApiFacade_->PutMetadata(key, body);
    if (ret != MMC_OK) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    return ReplyTextOk(ctx, kMetadataUpdatedText);
}

int32_t MmcHttpServer::HandleGetMetadata(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string key;
    if (!GetRequiredParam(ctx, "key", key)) {
        return acc::ACC_OK;
    }

    std::string value;
    const Result ret = restApiFacade_->GetMetadata(key, value);
    if (ret != MMC_OK) {
        const std::string message =
            ret == ock::smem::StoreErrorCode::NOT_EXIST ? kErrorMetadataNotFound : kErrorInternalServer;
        return ReplyJsonError200(ctx, message);
    }
    return ReplyTextOk(ctx, value);
}

void MmcHttpServer::RegisterDataManagementEndpoints()
{
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/metadata",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleGetMetadata(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::PUT, "/metadata",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandlePutMetadata(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::DELETE, "/metadata",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleDeleteMetadata(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::DELETE, "/key",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleDeleteKey(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::DELETE, "/all_keys",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleDeleteAllKeys(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/get_all_keys",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleGetAllKeys(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/query_key",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleQueryKey(ctx); });
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/batch_query_keys",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleBatchQueryKeys(ctx); });

    // /memory/evict — JSON body: {"chunk_hashes": [...], "locations": [...]}
    // locations absent/null → RemoveKey (global delete); otherwise → EvictKeys (move down one tier)
    server_->RegisterHttpHandler(acc::AccHttpMethod::POST, "/memory/evict",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleEvict(ctx); });

    // /memory/prefetch — JSON body: {"chunk_hashes": [...], "lookup_id": "..."}
    server_->RegisterHttpHandler(acc::AccHttpMethod::POST, "/memory/prefetch",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandlePrefetch(ctx); });
}

int32_t MmcHttpServer::HandleQuerySegment(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string segmentId;
    if (!GetRequiredParam(ctx, "segment", segmentId)) {
        return acc::ACC_OK;
    }

    RestSegmentSnapshot segment;
    const Result ret = restApiFacade_->QuerySegment(segmentId, segment);
    if (ret != MMC_OK) {
        const std::string message = ret == MMC_UNMATCHED_KEY ? kErrorSegmentNotFound : kErrorInternalServer;
        return ReplyJsonError200(ctx, message);
    }
    return ReplyJsonOk(ctx, restApiFacade_->BuildSegment(segment));
}

void MmcHttpServer::RegisterCapacityEndpoints()
{
    auto capacityUsageHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        nlohmann::json result;
        const Result ret = restApiFacade_->BuildCapacityUsage(result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyJsonOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/api/v1/capacity/usage", capacityUsageHandler);

    auto segmentRemainingHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        nlohmann::json result;
        const Result ret = restApiFacade_->BuildSegmentRemaining(result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyJsonOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/api/v1/capacity/segment_remaining",
                                 segmentRemainingHandler);
}
void MmcHttpServer::RegisterSegmentManagementEndpoints()
{
    auto getAllSegmentsHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        std::string result;
        const Result ret = restApiFacade_->GetAllSegmentsText(result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/get_all_segments", getAllSegmentsHandler);

    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/query_segment",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleQuerySegment(ctx); });

    auto segmentStatusHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        std::string segmentId;
        if (!GetRequiredParam(ctx, "segment", segmentId)) {
            return acc::ACC_OK;
        }

        nlohmann::json result;
        const Result ret = restApiFacade_->BuildSegmentStatus(segmentId, result);
        if (ret != MMC_OK) {
            const std::string message = ret == MMC_UNMATCHED_KEY ? kErrorSegmentNotFound : kErrorInternalServer;
            return ReplyJsonError200(ctx, message);
        }
        return ReplyJsonOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/api/v1/segments/status", segmentStatusHandler);

    RegisterCapacityEndpoints();
}

static const char *ParseDrainConcurrency(const nlohmann::json &body, uint32_t &maxConcurrency)
{
    if (body.contains("max_concurrency") && !body["max_concurrency"].is_null()) {
        const auto &value = body["max_concurrency"];
        if (!value.is_number_integer() || (value.is_number_unsigned() && value.get<uint64_t>() > UINT32_MAX)) {
            return "'max_concurrency' must be an integer no greater than UINT32_MAX";
        }
        maxConcurrency =
            !value.is_number_unsigned() && value.get<int64_t>() < 1 ? 1U : std::max(1U, value.get<uint32_t>());
    }
    return nullptr;
}

static const char *ParseDrainLabels(const nlohmann::json &body, std::string &nodeLabel,
                                    std::vector<std::string> &targetNodeLabels)
{
    if (!body.contains("node_label") || !body["node_label"].is_string() ||
        body["node_label"].get<std::string>().empty()) {
        return "Missing or invalid 'node_label' in request body";
    }
    nodeLabel = body["node_label"].get<std::string>();
    if (body.contains("target_node_labels") && !body["target_node_labels"].is_null()) {
        if (!body["target_node_labels"].is_array() || !GetStringArray(body["target_node_labels"], targetNodeLabels)) {
            return "'target_node_labels' must be an array of strings";
        }
    }

    if (!IsValidNodeLabel(nodeLabel) ||
        !std::all_of(targetNodeLabels.begin(), targetNodeLabels.end(), IsValidNodeLabel)) {
        return NODE_LABEL_REQUIREMENT;
    }
    return nullptr;
}

int32_t MmcHttpServer::HandleCancelDrain(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    nlohmann::json body;
    try {
        body = nlohmann::json::parse(BodyToString(ctx));
    } catch (const nlohmann::json::parse_error &) {
        return ReplyJsonError400(ctx, "Invalid JSON body");
    }
    if (!body.contains("drain_id") || !body["drain_id"].is_string() || body["drain_id"].get<std::string>().empty()) {
        return ReplyJsonError400(ctx, "Missing or invalid 'drain_id' in request body");
    }
    const std::string drainId = body["drain_id"].get<std::string>();

    nlohmann::json result;
    const Result ret = restApiFacade_->CancelDrainJob(drainId, result);
    if (ret == MMC_INVALID_PARAM) {
        return ReplyJsonError400(ctx, result.value("message", "invalid drain_id"));
    }
    if (ret == MMC_UNMATCHED_KEY) {
        return ReplyJsonError(ctx, acc::AccHttpStatusCode::NOT_FOUND, result.value("message", "drain job not found"));
    }
    if (ret != MMC_OK) {
        return ReplyJsonError(ctx, acc::AccHttpStatusCode::CONFLICT,
                              result.value("message", "drain job already finished"));
    }
    return ReplyJsonOk(ctx, result);
}

int32_t MmcHttpServer::HandleQueryDrain(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }

    std::string drainId;
    (void)ctx.Param("drain_id", drainId);
    nlohmann::json result;
    const Result ret = restApiFacade_->QueryDrainJob(drainId, result);
    if (ret == MMC_UNMATCHED_KEY) {
        return ReplyJsonError(ctx, acc::AccHttpStatusCode::NOT_FOUND, result.value("message", "drain job not found"));
    }
    if (ret != MMC_OK) {
        return ReplyJsonError200(ctx, result.value("message", kErrorInternalServer));
    }
    return ReplyJsonOk(ctx, result);
}

int32_t MmcHttpServer::HandleSubmitDrain(acc::AccHttpRequestContext &ctx)
{
    if (restApiFacade_ == nullptr) {
        return ReplyJsonError200(ctx, kErrorInternalServer);
    }
    nlohmann::json body;
    try {
        body = nlohmann::json::parse(BodyToString(ctx));
    } catch (const nlohmann::json::parse_error &) {
        return ReplyJsonError400(ctx, "Invalid JSON body");
    }

    std::string nodeLabel;
    std::vector<std::string> targetNodeLabels;
    if (const char *error = ParseDrainLabels(body, nodeLabel, targetNodeLabels)) {
        return ReplyJsonError400(ctx, error);
    }

    uint32_t maxConcurrency = kDefaultDrainConcurrency;
    if (const char *error = ParseDrainConcurrency(body, maxConcurrency)) {
        return ReplyJsonError400(ctx, error);
    }
    nlohmann::json result;
    const Result ret = restApiFacade_->DrainJob(nodeLabel, targetNodeLabels, maxConcurrency, result);
    if (ret != MMC_OK) {
        // 请求本身不成立（label 解析不到 / 参数非法）→ 400；其余视为运行期失败，仍回 200 + success=false
        const bool clientError = ret == MMC_INVALID_PARAM || ret == MMC_UNMATCHED_KEY || ret == MMC_OBJECT_NOT_EXISTS;
        if (clientError) {
            return ReplyJsonError400(ctx, result.value("message", "drain failed, ret=" + std::to_string(ret)));
        }
        return ReplyJsonError200(ctx, result.value("message", "drain failed, ret=" + std::to_string(ret)));
    }
    return ReplyJsonOk(ctx, result);
}

void MmcHttpServer::RegisterDrainJobEndpoints()
{
    // POST /api/v1/drain_jobs 异步提交 Drain，返回 drain_id。
    // target_node_labels 省略时自动选目标。迁移进度与结果通过 query 获取。
    server_->RegisterHttpHandler(acc::AccHttpMethod::POST, "/api/v1/drain_jobs",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleSubmitDrain(ctx); });

    // GET /api/v1/drain_jobs/query —— 返回当前处于 draining 的 rank 列表（无 job manager，查询设计待重构）
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/api/v1/drain_jobs/query",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleQueryDrain(ctx); });

    // POST /api/v1/drain_jobs/cancel —— 取消一个进行中的 drain（协作式：只置标志，异步生效）
    //   body: {"drain_id": "<uuid>"}
    //   响应：200 {"status":"cancelling"} / 400 缺 drain_id / 404 未找到 / 409 已结束
    server_->RegisterHttpHandler(acc::AccHttpMethod::POST, "/api/v1/drain_jobs/cancel",
                                 [this](acc::AccHttpRequestContext &ctx) { return HandleCancelDrain(ctx); });
}

void MmcHttpServer::RegisterMfClusterStatusEndpoint()
{
    auto mfClusterStatusHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        bool includeUnstable = false;
        const auto params = ctx.Params();
        const auto paramIt = params.find("unstable");
        if (paramIt != params.end() && paramIt->second == "true") {
            includeUnstable = true;
        }
        nlohmann::json result;
        const Result ret = restApiFacade_->BuildMfClusterStatus(result, includeUnstable);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyJsonOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/api/v1/mf/cluster_status", mfClusterStatusHandler);
}

void MmcHttpServer::RegisterTraceMetricsEndpoints()
{
    auto ptracerHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        std::string result;
        const Result ret = restApiFacade_->GetPtracerText(result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/metrics/ptracer", ptracerHandler);

    auto allocFreeLatencyHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        std::string result;
        const Result ret = restApiFacade_->GetAllocFreeLatencyText(result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/api/v1/analysis/alloc_free_latency",
                                 allocFreeLatencyHandler);
}

void MmcHttpServer::RegisterMetricsEndpoint()
{
    auto metricsHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        std::string result;
        const Result ret = restApiFacade_->BuildPrometheusMetrics(IsRunning(), result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, result, kContentTypePrometheus);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/metrics", metricsHandler);

    auto metricsSummaryHandler = [this](acc::AccHttpRequestContext &ctx) -> int32_t {
        if (restApiFacade_ == nullptr) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }

        std::string result;
        const Result ret = restApiFacade_->BuildMetricsSummary(IsRunning(), result);
        if (ret != MMC_OK) {
            return ReplyJsonError200(ctx, kErrorInternalServer);
        }
        return ReplyTextOk(ctx, result);
    };
    server_->RegisterHttpHandler(acc::AccHttpMethod::GET, "/metrics/summary", metricsSummaryHandler);

    RegisterTraceMetricsEndpoints();
}

bool MmcHttpServer::Start()
{
    if (running_.load()) {
        return true;
    }

    if (server_ == nullptr) {
        MMC_LOG_ERROR("HTTP server is null");
        return false;
    }

    server_->RegisterLinkBrokenHandler([](const acc::AccTcpLinkComplexPtr &) -> int32_t { return acc::ACC_OK; });

    if (!SetupTls()) {
        return false;
    }

    acc::AccHttpServerOptions opts;
    opts.enableListener = true;
    opts.listenIp = host_;
    opts.listenPort = port_;
    opts.workerCount = kHttpWorkerCount;

    const auto ret = server_->Start(opts, tlsOption_);
    if (ret != acc::ACC_OK) {
        MMC_LOG_ERROR("Failed to start HTTP server on " << host_ << ":" << port_);
        return false;
    }

    running_ = true;
    MMC_LOG_TRACE("HTTP server started on " << host_ << ":" << port_);
    return true;
}

bool MmcHttpServer::SetupTls()
{
    if (!tlsOption_.enableTls) {
        return true;
    }
    if (sslLibPath_.empty()) {
        MMC_LOG_ERROR("sslLibPath is empty when TLS is enabled");
        return false;
    }
    const auto loadRet = server_->LoadDynamicLib(sslLibPath_);
    if (loadRet != acc::ACC_OK) {
        MMC_LOG_ERROR("Failed to load openssl dynamic library from " << sslLibPath_);
        return false;
    }
    if (!tlsOption_.tlsPkPwd.empty()) {
        if (decrypterLibPath_.empty()) {
            MMC_LOG_WARN("No decrypter provided, using default decrypter handler");
            server_->RegisterDecryptHandler(MmcTlsUtil::DefaultDecrypter);
        } else {
            const auto decrypter = MmcTlsUtil::LoadDecryptFunction(decrypterLibPath_.c_str());
            if (decrypter == nullptr) {
                MMC_LOG_ERROR("Failed to load customized decrypt function from " << decrypterLibPath_);
                return false;
            }
            server_->RegisterDecryptHandler(decrypter);
        }
    }
    return true;
}

void MmcHttpServer::Stop()
{
    server_->Stop();
    running_ = false;
    MMC_LOG_TRACE("HTTP server stopped");
}

} // namespace mmc
} // namespace ock
