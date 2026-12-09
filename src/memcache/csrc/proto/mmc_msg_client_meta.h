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

#ifndef MF_HYBRID_MMC_MSG_CLIENT_META_H
#define MF_HYBRID_MMC_MSG_CLIENT_META_H

#include "mmc_mem_blob.h"
#include "mmc_msg_base.h"
#include "mmc_msg_packer.h"
#include "mmc_client_metric_snapshot.h"

namespace ock {
namespace mmc {

struct AllocOptions {
    uint64_t blobSize_{0};
    uint32_t numBlobs_{0};
    uint16_t mediaType_{0};
    std::vector<uint32_t> preferredRank_{};
    uint32_t flags_{0}; // 0 ~ 7 位用来做分配策略；从第8位开始，做其他的flag标记，详见 AllocFlags

    std::string sessionId_;            // Serialized only for ALLOC_SESSION_AFFINITY.
    Result preparationResult_{MMC_OK}; // Meta-local topology/configuration validation result.
    // Meta-local allocation state; these fields are not serialized.
    std::vector<size_t> sessionNodeEnds_; // Exclusive offsets in preferredRank_ for each candidate node.
    bool sessionNodeProbe_{false};        // Intermediate node attempt; suppress the expected capacity warning.

    // 以下两个字段仅在 Meta 端本地填充（节点亲和 debug 用），不参与网络序列化：
    // callerRank_ 为发起分配请求的 rank，targetBackendId_ 为权重选中的目标 backendId。
    uint32_t callerRank_{UINT32_MAX};
    std::string targetBackendId_;

    AllocOptions() = default;
    AllocOptions(const uint64_t blobSize, const uint32_t numBlobs, const uint16_t mediaType,
                 const std::vector<uint32_t> &preferredRank, const uint32_t flags)
        : blobSize_(blobSize), numBlobs_(numBlobs), mediaType_(mediaType), preferredRank_(preferredRank), flags_(flags)
    {}

    Result Serialize(NetMsgPacker &packer) const
    {
        packer.Serialize(blobSize_);
        packer.Serialize(numBlobs_);
        packer.Serialize(mediaType_);
        packer.Serialize(preferredRank_);
        packer.Serialize(flags_);
        if ((flags_ & 0xFFU) == ALLOC_SESSION_AFFINITY) {
            packer.Serialize(sessionId_);
        }
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer)
    {
        packer.Deserialize(blobSize_);
        packer.Deserialize(numBlobs_);
        packer.Deserialize(mediaType_);
        packer.Deserialize(preferredRank_);
        MMC_RETURN_ERROR(packer.Deserialize(flags_), "Deserialize allocation flags failed.");
        sessionId_.clear();
        if ((flags_ & 0xFFU) == ALLOC_SESSION_AFFINITY) {
            MMC_RETURN_ERROR(packer.Deserialize(sessionId_), "Deserialize Session ID failed.");
            if (sessionId_.empty() || sessionId_.size() > MAX_SESSION_ID_BYTES) {
                MMC_LOG_ERROR("Invalid Session ID length, length:" << sessionId_.size() << ".");
                return MMC_INVALID_PARAM;
            }
        }
        return MMC_OK;
    }

    friend std::ostream &operator<<(std::ostream &os, const AllocOptions &obj)
    {
        os << "blobSize: " << obj.blobSize_ << ", numBlobs: " << obj.numBlobs_ << ", preferredRank: [";
        for (const uint32_t rank : obj.preferredRank_) {
            os << rank << ", ";
        }
        return os << "], " << "mediaType: " << obj.mediaType_ << ", flags: " << obj.flags_;
    }
};

struct PingMsg : public MsgBase {
    uint64_t num = UINT64_MAX;
    PingMsg() : MsgBase{0, ML_PING_REQ, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(num);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(num);
        return MMC_OK;
    }
};

struct AllocRequest : MsgBase {
    uint64_t operateId_;
    uint32_t rankId_; // caller rank，本地优先策略据此识别调用者所在节点
    std::string key_;
    AllocOptions options_;

    AllocRequest() : MsgBase{0, ML_ALLOC_REQ, 0}, operateId_{0}, rankId_{0} {}
    AllocRequest(const std::string &key, const AllocOptions &prot, uint64_t operateId, const uint32_t rankId)
        : MsgBase{0, ML_ALLOC_REQ, 0}, operateId_(operateId), rankId_(rankId), key_(key), options_(prot) {};

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(key_);
        packer.Serialize(rankId_);
        options_.Serialize(packer);
        packer.Serialize(operateId_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(key_);
        packer.Deserialize(rankId_);
        MMC_RETURN_ERROR(options_.Deserialize(packer), "Deserialize allocation options failed.");
        packer.Deserialize(operateId_);
        return MMC_OK;
    }
};

struct GetRequest : MsgBase {
    uint64_t operateId_;
    uint32_t rankId_;
    std::string key_;
    bool isGet_;

    GetRequest() : MsgBase{0, ML_GET_REQ, 0}, operateId_{0}, rankId_{0}, isGet_{false} {}
    explicit GetRequest(const std::string &key, uint32_t rankId, uint64_t operateId, bool isGet)
        : MsgBase{0, ML_GET_REQ, 0}, key_(key), rankId_(rankId), operateId_(operateId), isGet_(isGet) {};

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(operateId_);
        packer.Serialize(rankId_);
        packer.Serialize(isGet_);
        packer.Serialize(key_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(operateId_);
        packer.Deserialize(rankId_);
        packer.Deserialize(isGet_);
        packer.Deserialize(key_);
        return MMC_OK;
    }
};

struct BatchGetRequest : MsgBase {
    uint64_t operateId_;
    uint32_t rankId_;
    std::vector<std::string> keys_;
    uint16_t targetMediaType_{MEDIA_NONE};
    uint8_t slot_{0};

    BatchGetRequest() : MsgBase{0, ML_BATCH_GET_REQ, 0}, operateId_{0}, rankId_{0} {}
    explicit BatchGetRequest(const std::vector<std::string> &keys, uint32_t rankId, uint64_t operateId,
                             uint16_t targetMediaType = MEDIA_NONE)
        : MsgBase{0, ML_BATCH_GET_REQ, 0}, operateId_(operateId), rankId_(rankId), keys_(keys),
          targetMediaType_(targetMediaType)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(operateId_);
        packer.Serialize(rankId_);
        packer.Serialize(keys_);
        packer.Serialize(targetMediaType_);
        packer.Serialize(slot_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        MMC_RETURN_ERROR(packer.Deserialize(msgVer), "deserialize msgVer failed");
        MMC_RETURN_ERROR(packer.Deserialize(msgId), "deserialize msgId failed");
        MMC_RETURN_ERROR(packer.Deserialize(destRankId), "deserialize destRankId failed");
        MMC_RETURN_ERROR(packer.Deserialize(operateId_), "deserialize operateId failed");
        MMC_RETURN_ERROR(packer.Deserialize(rankId_), "deserialize rankId failed");
        MMC_RETURN_ERROR(packer.Deserialize(keys_), "deserialize keys failed");
        MMC_RETURN_ERROR(packer.Deserialize(targetMediaType_), "deserialize targetMediaType failed");
        MMC_RETURN_ERROR(packer.Deserialize(slot_), "deserialize slot failed");
        return MMC_OK;
    }
};

struct BatchUpdateRequest : MsgBase {
    std::vector<BlobActionResult> actionResults_;
    std::vector<std::string> keys_;
    std::vector<uint32_t> ranks_;
    std::vector<uint16_t> mediaTypes_;
    std::vector<uint64_t> operateIds_;

    BatchUpdateRequest() : MsgBase{0, ML_BATCH_UPDATE_REQ, 0} {}

    BatchUpdateRequest(const std::vector<BlobActionResult> &actionResults, const std::vector<std::string> &keys,
                       const std::vector<uint32_t> &ranks, const std::vector<uint16_t> &mediaTypes,
                       const std::vector<uint64_t> &operateIds)
        : MsgBase{0, ML_BATCH_UPDATE_REQ, 0}, actionResults_(actionResults), keys_(keys), ranks_(ranks),
          mediaTypes_(mediaTypes), operateIds_(operateIds)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(actionResults_);
        packer.Serialize(keys_);
        packer.Serialize(ranks_);
        packer.Serialize(mediaTypes_);
        packer.Serialize(operateIds_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(actionResults_);
        packer.Deserialize(keys_);
        packer.Deserialize(ranks_);
        packer.Deserialize(mediaTypes_);
        packer.Deserialize(operateIds_);
        return MMC_OK;
    }
};

struct BatchAllocRequest : MsgBase {
    std::vector<std::string> keys_;
    std::vector<AllocOptions> options_;
    uint32_t flags_;
    uint32_t rankId_; // caller rank，本地优先策略据此识别调用者所在节点
    uint64_t operateId_;
    uint64_t leaseTtlMs_{0};

    BatchAllocRequest() : MsgBase{0, ML_BATCH_ALLOC_REQ, 0}, flags_{0}, rankId_{0}, operateId_(0), leaseTtlMs_(0) {}

    BatchAllocRequest(const std::vector<std::string> &keys, const std::vector<AllocOptions> &options, uint32_t flags,
                      uint64_t operateId, const uint32_t rankId, uint64_t leaseTtlMs = 0)
        : MsgBase{0, ML_BATCH_ALLOC_REQ, 0}, keys_(keys), options_(options), flags_(flags), rankId_(rankId),
          operateId_(operateId), leaseTtlMs_(leaseTtlMs)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        MMC_ASSERT_LOG_AND_RETURN(keys_.size() == options_.size(),
                                  "keys_.size() = " << keys_.size() << ", options_.size() = " << options_.size(),
                                  MMC_ERROR);
        for (const auto &option : options_) {
            option.Serialize(packer);
        }
        packer.Serialize(flags_);
        packer.Serialize(rankId_);
        packer.Serialize(operateId_);
        packer.Serialize(leaseTtlMs_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(keys_);
        options_.clear();
        options_.assign(keys_.size(), AllocOptions());
        for (auto &option : options_) {
            MMC_RETURN_ERROR(option.Deserialize(packer), "Deserialize batch allocation options failed.");
        }
        packer.Deserialize(flags_);
        packer.Deserialize(rankId_);
        packer.Deserialize(operateId_);
        packer.Deserialize(leaseTtlMs_);
        return MMC_OK;
    }
};

struct BatchAllocResponse : MsgBase {
    std::vector<uint8_t> fileSlots_;
    std::vector<std::vector<MmcMemBlobDesc>> blobs_;
    std::vector<uint8_t> numBlobs_;
    std::vector<uint16_t> prots_;
    std::vector<uint8_t> priorities_;
    std::vector<uint64_t> leases_;
    std::vector<Result> results_;

    BatchAllocResponse() : MsgBase{0, ML_BATCH_ALLOC_RESP, 0} {}
    BatchAllocResponse(const std::vector<uint8_t> &numBlobs, const std::vector<uint16_t> &prot,
                       const std::vector<uint8_t> &priority, const std::vector<uint64_t> &lease,
                       const std::vector<std::vector<MmcMemBlobDesc>> &blobs, const std::vector<Result> &results)
        : MsgBase{0, ML_BATCH_ALLOC_RESP, 0}, numBlobs_(numBlobs), prots_(prot), priorities_(priority), leases_(lease),
          blobs_(blobs), results_(results)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(prots_);
        packer.Serialize(priorities_);
        packer.Serialize(leases_);
        packer.Serialize(numBlobs_);
        packer.Serialize(blobs_);
        packer.Serialize(results_);
        packer.Serialize(fileSlots_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        MMC_RETURN_ERROR(packer.Deserialize(msgVer), "deserialize msgVer failed");
        MMC_RETURN_ERROR(packer.Deserialize(msgId), "deserialize msgId failed");
        MMC_RETURN_ERROR(packer.Deserialize(destRankId), "deserialize destRankId failed");
        MMC_RETURN_ERROR(packer.Deserialize(prots_), "deserialize prots failed");
        MMC_RETURN_ERROR(packer.Deserialize(priorities_), "deserialize priorities failed");
        MMC_RETURN_ERROR(packer.Deserialize(leases_), "deserialize leases failed");
        MMC_RETURN_ERROR(packer.Deserialize(numBlobs_), "deserialize numBlobs failed");
        MMC_RETURN_ERROR(packer.Deserialize(blobs_), "deserialize blobs failed");
        MMC_RETURN_ERROR(packer.Deserialize(results_), "deserialize results failed");
        MMC_RETURN_ERROR(packer.Deserialize(fileSlots_), "deserialize fileSlots failed");
        return MMC_OK;
    }
};

struct RemoveRequest : MsgBase {
    std::string key_;
    uint32_t flags_{0};

    RemoveRequest() : MsgBase{0, ML_REMOVE_REQ, 0} {}
    explicit RemoveRequest(const std::string &key, uint32_t flags = 0)
        : MsgBase{0, ML_REMOVE_REQ, 0}, key_(key), flags_(flags) {};

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(key_);
        packer.Serialize(flags_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(key_);
        if (packer.Deserialize(flags_) != MMC_OK) {
            // 旧版本客户端报文不携带 flags 字段，按默认语义(0)处理，保证新旧版本互通
            flags_ = 0;
        }
        return MMC_OK;
    }
};

struct BatchRemoveRequest : MsgBase {
    std::vector<std::string> keys_;
    uint32_t flags_{0};

    BatchRemoveRequest() : MsgBase{0, ML_BATCH_REMOVE_REQ, 0} {}
    explicit BatchRemoveRequest(const std::vector<std::string> &keys, uint32_t flags = 0)
        : MsgBase{0, ML_BATCH_REMOVE_REQ, 0}, keys_(keys), flags_(flags)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        packer.Serialize(flags_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(keys_);
        if (packer.Deserialize(flags_) != MMC_OK) {
            // 旧版本客户端报文不携带 flags 字段，按默认语义(0)处理，保证新旧版本互通
            flags_ = 0;
        }
        return MMC_OK;
    }
};

struct BatchRemoveResponse : MsgBase {
    std::vector<Result> results_;

    BatchRemoveResponse() : MsgBase{0, ML_BATCH_REMOVE_RESP, 0} {}
    explicit BatchRemoveResponse(const std::vector<Result> &results)
        : MsgBase{0, ML_BATCH_REMOVE_RESP, 0}, results_(results)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(results_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(results_);
        return MMC_OK;
    }
};

struct AllocResponse : MsgBase {
    std::vector<MmcMemBlobDesc> blobs_; /* pointers of blobs */
    uint8_t numBlobs_{0};               /* number of blob that the memory object, i.e. replica count */
    uint16_t prot_{0};                  /* prot of the mem object, i.e. accessibility */
    uint8_t priority_{0};               /* priority of the memory object, used for eviction */
    Result result_{0};                  /* result of the operation */

    AllocResponse() : MsgBase{0, ML_ALLOC_RESP, 0} {}
    AllocResponse(const uint8_t &numBlobs, const uint16_t &prot, const uint8_t &priority)
        : MsgBase{0, ML_ALLOC_RESP, 0}, numBlobs_(numBlobs), prot_(prot), priority_(priority)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(prot_);
        packer.Serialize(priority_);
        packer.Serialize(numBlobs_);
        packer.Serialize(blobs_);
        packer.Serialize(result_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(prot_);
        packer.Deserialize(priority_);
        packer.Deserialize(numBlobs_);
        packer.Deserialize(blobs_);
        packer.Deserialize(result_);
        return MMC_OK;
    }
};

struct UpdateRequest : MsgBase {
    BlobActionResult actionResult_{};
    std::string key_{};
    uint32_t rank_{UINT32_MAX};
    uint16_t mediaType_{UINT16_MAX};
    uint64_t operateId_;

    UpdateRequest() : MsgBase{0, ML_UPDATE_REQ, 0}, operateId_(0) {}
    UpdateRequest(const BlobActionResult &result, const std::string &key, const uint64_t &rank,
                  const uint16_t &mediaType, const uint64_t &operateId)
        : MsgBase{0, ML_UPDATE_REQ, 0}, actionResult_(result), key_(key), rank_(rank), mediaType_(mediaType),
          operateId_(operateId) {};

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(actionResult_);
        packer.Serialize(key_);
        packer.Serialize(rank_);
        packer.Serialize(mediaType_);
        packer.Serialize(operateId_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(actionResult_);
        packer.Deserialize(key_);
        packer.Deserialize(rank_);
        packer.Deserialize(mediaType_);
        packer.Deserialize(operateId_);
        return MMC_OK;
    }

    bool operator==(const UpdateRequest &rhs) const
    {
        return this->key_ == rhs.key_ && this->rank_ == rhs.rank_ && this->mediaType_ == rhs.mediaType_ &&
               this->operateId_ == rhs.operateId_;
    }

    bool operator!=(const UpdateRequest &rhs) const
    {
        return !(*this == rhs);
    }
};

struct Response : MsgBase {
    Result ret_ = 0;
    std::vector<Result> keyResults_;

    Response() : MsgBase{0, ML_UPDATE_REQ, 0} {}
    explicit Response(const Result &ret) : MsgBase{0, ML_UPDATE_REQ, 0}, ret_(ret) {};

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        packer.Serialize(keyResults_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        packer.Deserialize(keyResults_);
        return MMC_OK;
    }
};

struct BatchUpdateResponse : MsgBase {
    std::vector<Result> results_;

    BatchUpdateResponse() : MsgBase{0, ML_BATCH_UPDATE_RESP, 0} {}

    explicit BatchUpdateResponse(const std::vector<Result> &results)
        : MsgBase{0, ML_BATCH_UPDATE_RESP, 0}, results_(results)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(results_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(results_);
        return MMC_OK;
    }
};

struct BmRegisterRequest : MsgBase {
    uint32_t rank_{UINT32_MAX};
    std::vector<std::string> sessionIds_;
    std::string backendId_{};
    // 节点标签：drain 的选源单位，与 kv_event 的 backendId 解耦
    std::string nodeLabel_{};
    std::string role_{}; // "writer"(P,写者) / "memory"(D,仅提供内存)，节点亲和分配用
    std::vector<uint16_t> mediaType_{};
    std::vector<uint64_t> addr_{};
    std::vector<uint64_t> capacity_{};
    std::vector<std::pair<std::string, MmcMemBlobDesc>> blobList_;
    bool storageEnabled_{false};
    bool ssdMetadataSeparated_{false};
    uint8_t slot_{0};

    BmRegisterRequest() : MsgBase{0, ML_BM_REGISTER_REQ, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(rank_);
        packer.Serialize(backendId_);
        packer.Serialize(role_);
        packer.Serialize(mediaType_);
        packer.Serialize(addr_);
        packer.Serialize(capacity_);
        packer.Serialize(blobList_);
        packer.Serialize(storageEnabled_);
        packer.Serialize(ssdMetadataSeparated_);
        packer.Serialize(nodeLabel_);
        packer.Serialize(slot_);
        packer.Serialize(sessionIds_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        MMC_RETURN_ERROR(packer.Deserialize(msgVer), "deserialize msgVer failed");
        MMC_RETURN_ERROR(packer.Deserialize(msgId), "deserialize msgId failed");
        MMC_RETURN_ERROR(packer.Deserialize(destRankId), "deserialize destRankId failed");
        MMC_RETURN_ERROR(packer.Deserialize(rank_), "deserialize rank failed");
        MMC_RETURN_ERROR(packer.Deserialize(backendId_), "deserialize backendId failed");
        MMC_RETURN_ERROR(packer.Deserialize(role_), "deserialize role failed");
        MMC_RETURN_ERROR(packer.Deserialize(mediaType_), "deserialize mediaType failed");
        MMC_RETURN_ERROR(packer.Deserialize(addr_), "deserialize addr failed");
        MMC_RETURN_ERROR(packer.Deserialize(capacity_), "deserialize capacity failed");
        MMC_RETURN_ERROR(packer.Deserialize(blobList_), "deserialize blobList failed");
        MMC_RETURN_ERROR(packer.Deserialize(storageEnabled_), "deserialize storageEnabled failed");
        MMC_RETURN_ERROR(packer.Deserialize(ssdMetadataSeparated_), "deserialize ssdMetadataSeparated failed");
        MMC_RETURN_ERROR(packer.Deserialize(nodeLabel_), "deserialize nodeLabel failed");
        MMC_RETURN_ERROR(packer.Deserialize(slot_), "deserialize slot failed");
        MMC_RETURN_ERROR(packer.Deserialize(sessionIds_), "Deserialize Session metadata failed.");
        if (!sessionIds_.empty() && sessionIds_.size() != blobList_.size()) {
            return MMC_INVALID_PARAM;
        }
        for (const auto &sessionId : sessionIds_) {
            if (sessionId.size() > MAX_SESSION_ID_BYTES) {
                return MMC_INVALID_PARAM;
            }
        }
        return MMC_OK;
    }
};

struct BmUnregisterRequest : public MsgBase {
    uint32_t rank_;
    std::vector<uint16_t> mediaType_{UINT16_MAX};

    BmUnregisterRequest() : MsgBase{0, ML_BM_UNREGISTER_REQ, 0}, rank_{0} {}
    explicit BmUnregisterRequest(uint32_t rank, uint16_t mediaType)
        : MsgBase{0, ML_BM_UNREGISTER_REQ, 0}, rank_(rank), mediaType_(mediaType)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(rank_);
        packer.Serialize(mediaType_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(rank_);
        packer.Deserialize(mediaType_);
        return MMC_OK;
    }
};

struct MetaReplicateRequest : public MsgBase {
    std::vector<uint32_t> ops_;
    std::vector<std::string> sessionIds_;
    std::vector<std::string> keys_;
    std::vector<MmcMemBlobDesc> blobs_; /* pointers of blobs */

    MetaReplicateRequest() : MsgBase{0, LM_META_REPLICATE_REQ, 0} {}
    MetaReplicateRequest(const std::vector<uint32_t> &ops, const std::vector<std::string> &keys,
                         const std::vector<MmcMemBlobDesc> &blobs)
        : MsgBase{0, LM_META_REPLICATE_REQ, 0}, ops_(ops), keys_(keys), blobs_(blobs)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ops_);
        packer.Serialize(keys_);
        packer.Serialize(blobs_);
        packer.Serialize(sessionIds_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        MMC_RETURN_ERROR(packer.Deserialize(msgVer), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(msgId), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(destRankId), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(ops_), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(keys_), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(blobs_), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(sessionIds_), "Deserialize Session metadata failed.");
        if (!sessionIds_.empty() && sessionIds_.size() != keys_.size()) {
            return MMC_INVALID_PARAM;
        }
        for (const auto &sessionId : sessionIds_) {
            if (sessionId.size() > MAX_SESSION_ID_BYTES) {
                return MMC_INVALID_PARAM;
            }
        }
        return MMC_OK;
    }

    std::string KeysString()
    {
        std::stringstream ss;
        ss << "[";
        for (size_t i = 0; i < keys_.size(); ++i) {
            ss << keys_[i];
            if (i != keys_.size() - 1) {
                ss << ", ";
            }
        }
        ss << "]";
        return ss.str();
    }
};

struct BlobCopyRequest : public MsgBase {
    std::string key_;
    MmcMemBlobDesc srcBlob_;
    MmcMemBlobDesc dstBlob_;

    BlobCopyRequest() : MsgBase{0, LM_BLOB_COPY_REQ, 0} {}
    BlobCopyRequest(const std::string &key, const MmcMemBlobDesc &src, const MmcMemBlobDesc &dst)
        : MsgBase{0, LM_BLOB_COPY_REQ, 0}, key_(key), srcBlob_(src), dstBlob_(dst)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(key_);
        packer.Serialize(srcBlob_);
        packer.Serialize(dstBlob_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(key_);
        packer.Deserialize(srcBlob_);
        packer.Deserialize(dstBlob_);
        return MMC_OK;
    }
};

struct BatchBlobCopyRequest : public MsgBase {
    std::vector<std::string> keys_;
    std::vector<MmcMemBlobDesc> srcBlobs_;
    std::vector<MmcMemBlobDesc> dstBlobs_;

    BatchBlobCopyRequest() : MsgBase{0, LM_BATCH_BLOB_COPY_REQ, 0} {}

    BatchBlobCopyRequest(std::vector<std::string> keys, std::vector<MmcMemBlobDesc> srcBlobs,
                         std::vector<MmcMemBlobDesc> dstBlobs)
        : MsgBase{0, LM_BATCH_BLOB_COPY_REQ, 0}, keys_(std::move(keys)), srcBlobs_(std::move(srcBlobs)),
          dstBlobs_(std::move(dstBlobs))
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        packer.Serialize(srcBlobs_);
        packer.Serialize(dstBlobs_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(keys_);
        packer.Deserialize(srcBlobs_);
        packer.Deserialize(dstBlobs_);
        return MMC_OK;
    }
};

struct BatchBlobCopyResponse : public MsgBase {
    std::vector<Result> results_;

    BatchBlobCopyResponse() : MsgBase{0, LM_BATCH_BLOB_COPY_RSP, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(results_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(results_);
        return MMC_OK;
    }
};

struct BatchStorageStatRequest : public MsgBase {
    std::vector<std::string> keys_;
    bool withSession_{true};

    BatchStorageStatRequest() : MsgBase{0, LM_BATCH_STORAGE_STAT_REQ, 0} {}
    explicit BatchStorageStatRequest(std::vector<std::string> keys, bool withSession = true)
        : MsgBase{0, LM_BATCH_STORAGE_STAT_REQ, 0}, keys_(std::move(keys)), withSession_(withSession)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        packer.Serialize(withSession_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        MMC_RETURN_ERROR(packer.Deserialize(msgVer), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(msgId), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(destRankId), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(keys_), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(withSession_), "Deserialize session query flag failed.");
        return MMC_OK;
    }
};

struct BatchStorageStatResponse : public MsgBase {
    std::vector<Result> results_;
    std::vector<uint64_t> sizes_;
    std::vector<std::string> sessionIds_;

    BatchStorageStatResponse() : MsgBase{0, LM_BATCH_STORAGE_STAT_RESP, 0} {}
    BatchStorageStatResponse(std::vector<Result> results, std::vector<uint64_t> sizes,
                             std::vector<std::string> sessionIds)
        : MsgBase{0, LM_BATCH_STORAGE_STAT_RESP, 0}, results_(std::move(results)), sizes_(std::move(sizes)),
          sessionIds_(std::move(sessionIds))
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(results_);
        packer.Serialize(sizes_);
        packer.Serialize(sessionIds_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        MMC_RETURN_ERROR(packer.Deserialize(msgVer), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(msgId), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(destRankId), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(results_), "Deserialize storage message field failed.");
        MMC_RETURN_ERROR(packer.Deserialize(sizes_), "Deserialize storage sizes failed.");
        sessionIds_.clear();
        MMC_RETURN_ERROR(packer.Deserialize(sessionIds_), "Deserialize storage Sessions failed.");
        if (sessionIds_.size() != sizes_.size()) {
            return MMC_INVALID_PARAM;
        }
        for (const auto &sessionId : sessionIds_) {
            if (sessionId.size() > MAX_SESSION_ID_BYTES) {
                return MMC_INVALID_PARAM;
            }
        }
        return MMC_OK;
    }
};

struct IsExistRequest : MsgBase {
    std::string key_;

    IsExistRequest() : MsgBase{0, ML_IS_EXIST_REQ, 0} {}
    explicit IsExistRequest(std::string key) : MsgBase{0, ML_IS_EXIST_REQ, 0}, key_(std::move(key)) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(key_);
        return MMC_OK;
    }
    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(key_);
        return MMC_OK;
    }
};

struct IsExistResponse : MsgBase {
    Result ret_ = -1;

    IsExistResponse() : MsgBase{0, ML_IS_EXIST_RESP, 0} {}
    explicit IsExistResponse(const Result &ret) : MsgBase{0, ML_IS_EXIST_RESP, 0}, ret_(ret) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        return MMC_OK;
    }
};

struct BatchIsExistRequest : MsgBase {
    std::vector<std::string> keys_;

    BatchIsExistRequest() : MsgBase{0, ML_BATCH_IS_EXIST_REQ, 0} {}
    explicit BatchIsExistRequest(const std::vector<std::string> &keys)
        : MsgBase{0, ML_BATCH_IS_EXIST_REQ, 0}, keys_(keys)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        return MMC_OK;
    }
    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(keys_);
        return MMC_OK;
    }
};

struct BatchIsExistResponse : MsgBase {
    std::vector<Result> results_;

    BatchIsExistResponse() : MsgBase{0, ML_BATCH_IS_EXIST_RESP, 0} {}
    explicit BatchIsExistResponse(const std::vector<Result> &results)
        : MsgBase{0, ML_BATCH_IS_EXIST_RESP, 0}, results_(results)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(results_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(results_);
        return MMC_OK;
    }
};

struct BatchPromoteRequest : MsgBase {
    std::vector<std::string> keys_;

    BatchPromoteRequest() : MsgBase{0, ML_BATCH_PROMOTE_REQ, 0} {}
    explicit BatchPromoteRequest(const std::vector<std::string> &keys)
        : MsgBase{0, ML_BATCH_PROMOTE_REQ, 0}, keys_(keys)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        return MMC_OK;
    }
    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(keys_);
        return MMC_OK;
    }
};

struct BatchPromoteResponse : MsgBase {
    std::vector<Result> results_;

    BatchPromoteResponse() : MsgBase{0, ML_BATCH_PROMOTE_RESP, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(results_);
        return MMC_OK;
    }
    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(results_);
        return MMC_OK;
    }
};

struct QueryRequest : MsgBase {
    uint64_t operateId_{0};
    uint32_t flag_{0};
    std::string key_;

    QueryRequest() : MsgBase{0, ML_QUERY_REQ, 0} {}
    explicit QueryRequest(const std::string &key, uint64_t operateId = 0, uint32_t flag = 0)
        : MsgBase{0, ML_QUERY_REQ, 0}, operateId_(operateId), flag_(flag), key_(key)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(operateId_);
        packer.Serialize(flag_);
        packer.Serialize(key_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(operateId_);
        packer.Deserialize(flag_);
        packer.Deserialize(key_);
        return MMC_OK;
    }
};

inline void SerializeMemObjQueryInfo(NetMsgPacker &packer, const MemObjQueryInfo &queryInfo)
{
    packer.Serialize(queryInfo.size_);
    packer.Serialize(queryInfo.prot_);
    packer.Serialize(queryInfo.numBlobs_);
    packer.Serialize(queryInfo.valid_);
    packer.Serialize(queryInfo.blobs_);
}

inline void DeserializeMemObjQueryInfo(NetMsgUnpacker &packer, MemObjQueryInfo &queryInfo)
{
    packer.Deserialize(queryInfo.size_);
    packer.Deserialize(queryInfo.prot_);
    packer.Deserialize(queryInfo.numBlobs_);
    packer.Deserialize(queryInfo.valid_);
    packer.Deserialize(queryInfo.blobs_);
}

struct QueryResponse : MsgBase {
    MemObjQueryInfo queryInfo_;

    QueryResponse() : MsgBase{0, ML_QUERY_RESP, 0} {}
    explicit QueryResponse(const MemObjQueryInfo &queryInfo) : MsgBase{0, ML_QUERY_RESP, 0}, queryInfo_(queryInfo) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        SerializeMemObjQueryInfo(packer, queryInfo_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        DeserializeMemObjQueryInfo(packer, queryInfo_);
        return MMC_OK;
    }
};

struct BatchQueryRequest : MsgBase {
    uint64_t operateId_{0};
    uint32_t flag_{0};
    std::vector<std::string> keys_;

    BatchQueryRequest() : MsgBase{0, ML_BATCH_QUERY_REQ, 0} {}
    explicit BatchQueryRequest(const std::vector<std::string> &keys, uint64_t operateId = 0, uint32_t flag = 0)
        : MsgBase{0, ML_BATCH_QUERY_REQ, 0}, operateId_(operateId), flag_(flag), keys_(keys)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(operateId_);
        packer.Serialize(flag_);
        packer.Serialize(keys_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(operateId_);
        packer.Deserialize(flag_);
        packer.Deserialize(keys_);
        return MMC_OK;
    }
};

struct BatchQueryResponse : MsgBase {
    std::vector<MemObjQueryInfo> batchQueryInfos_;

    BatchQueryResponse() : MsgBase{0, ML_BATCH_QUERY_RESP, 0} {}
    explicit BatchQueryResponse(const std::vector<MemObjQueryInfo> &batchQueryInfos)
        : MsgBase{0, ML_BATCH_QUERY_RESP, 0}, batchQueryInfos_(batchQueryInfos)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        const std::size_t size = batchQueryInfos_.size();
        packer.Serialize(size);
        for (const auto &queryInfo : batchQueryInfos_) {
            SerializeMemObjQueryInfo(packer, queryInfo);
        }
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        std::size_t size = 0;
        packer.Deserialize(size);
        if (size > MAX_CONTAINER_SIZE) {
            MMC_LOG_ERROR("container size: " << size << " exceeds limit: " << MAX_CONTAINER_SIZE);
            return MMC_ERROR;
        }
        batchQueryInfos_.clear();
        batchQueryInfos_.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
            MemObjQueryInfo queryInfo;
            DeserializeMemObjQueryInfo(packer, queryInfo);
            batchQueryInfos_.push_back(std::move(queryInfo));
        }
        return MMC_OK;
    }
};

struct BatchUpdateLeaseRequest : MsgBase {
    std::vector<uint64_t> operateIds_;
    uint64_t leaseTtlMs_{0};
    uint32_t flag_{0};
    std::vector<std::string> keys_;

    BatchUpdateLeaseRequest() : MsgBase{0, ML_BATCH_UPDATE_LEASE_REQ, 0} {}
    explicit BatchUpdateLeaseRequest(const std::vector<std::string> &keys, const std::vector<uint64_t> &operateIds = {},
                                     uint64_t leaseTtlMs = 0, uint32_t flag = 0)
        : MsgBase{0, ML_BATCH_UPDATE_LEASE_REQ, 0}, operateIds_(operateIds), leaseTtlMs_(leaseTtlMs), flag_(flag),
          keys_(keys)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(operateIds_);
        packer.Serialize(leaseTtlMs_);
        packer.Serialize(flag_);
        packer.Serialize(keys_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(operateIds_);
        packer.Deserialize(leaseTtlMs_);
        packer.Deserialize(flag_);
        packer.Deserialize(keys_);
        return MMC_OK;
    }
};

struct BatchUpdateLeaseResponse : MsgBase {
    Result ret_{MMC_OK};
    std::vector<Result> results_;
    std::vector<MemObjQueryInfo> batchQueryInfos_;

    BatchUpdateLeaseResponse() : MsgBase{0, ML_BATCH_UPDATE_LEASE_RESP, 0} {}
    explicit BatchUpdateLeaseResponse(Result ret, const std::vector<Result> &results,
                                      const std::vector<MemObjQueryInfo> &batchQueryInfos)
        : MsgBase{0, ML_BATCH_UPDATE_LEASE_RESP, 0}, ret_(ret), results_(results), batchQueryInfos_(batchQueryInfos)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        packer.Serialize(results_);
        const std::size_t size = batchQueryInfos_.size();
        packer.Serialize(size);
        for (const auto &queryInfo : batchQueryInfos_) {
            SerializeMemObjQueryInfo(packer, queryInfo);
        }
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        packer.Deserialize(results_);
        std::size_t size = 0;
        packer.Deserialize(size);
        if (size > MAX_CONTAINER_SIZE) {
            MMC_LOG_ERROR("container size: " << size << " exceeds limit: " << MAX_CONTAINER_SIZE);
            return MMC_ERROR;
        }
        batchQueryInfos_.clear();
        batchQueryInfos_.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
            MemObjQueryInfo queryInfo;
            DeserializeMemObjQueryInfo(packer, queryInfo);
            batchQueryInfos_.push_back(std::move(queryInfo));
        }
        return MMC_OK;
    }
};

struct RemoveAllRequest : MsgBase {
    RemoveAllRequest() : MsgBase{0, LM_REMOVE_ALL_REQ, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        return MMC_OK;
    }
};

struct BlobDeleteRequest : MsgBase {
    std::string key_;
    uint32_t rank_;
    MmcMemBlobDesc blob_;

    BlobDeleteRequest() : MsgBase{0, LM_BLOB_DELETE_REQ, 0}, rank_{0} {}
    BlobDeleteRequest(const std::string &key, uint32_t rank, const MmcMemBlobDesc &blob)
        : MsgBase{0, LM_BLOB_DELETE_REQ, 0}, key_(key), rank_(rank), blob_(blob)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(key_);
        packer.Serialize(rank_);
        packer.Serialize(blob_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(key_);
        packer.Deserialize(rank_);
        packer.Deserialize(blob_);
        return MMC_OK;
    }
};

struct BlobDeleteResponse : MsgBase {
    Result ret_ = MMC_ERROR;

    BlobDeleteResponse() : MsgBase{0, LM_BLOB_DELETE_RSP, 0} {}
    explicit BlobDeleteResponse(const Result &ret) : MsgBase{0, LM_BLOB_DELETE_RSP, 0}, ret_(ret) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        return MMC_OK;
    }
};
// UBS IO metadata event type (memcache internal, mirrors UbsioMetaEventTypeC)
enum UbsIoMetaEventType : int32_t {
    UBSIO_META_DELETE = 1,
};

// UBS IO DELETE metadata event: reported from LocalService to MetaService
struct UbsIoMetaDeleteRequest : MsgBase {
    uint32_t rank_{0};
    std::vector<std::string> keys_;

    UbsIoMetaDeleteRequest() : MsgBase{0, ML_UBSIO_META_DELETE_REQ, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(rank_);
        packer.Serialize(keys_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(rank_);
        packer.Deserialize(keys_);
        return MMC_OK;
    }
};

struct UbsIoMetaDeleteResponse : MsgBase {
    Result ret_ = MMC_ERROR;

    UbsIoMetaDeleteResponse() : MsgBase{0, ML_UBSIO_META_DELETE_RESP, 0} {}
    explicit UbsIoMetaDeleteResponse(const Result &ret) : MsgBase{0, ML_UBSIO_META_DELETE_RESP, 0}, ret_(ret) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        return MMC_OK;
    }
};

// client→meta metric 周期上报请求
struct StatsReportRequest : MsgBase {
    uint32_t rank_{UINT32_MAX};
    BandwidthMetricData bandwidths_[static_cast<size_t>(MetricOp::COUNT)]{};
    UbsIoMetricData ubsIo_{};

    StatsReportRequest() : MsgBase{0, ML_STATS_REPORT_REQ, 0} {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(rank_);
        for (const auto &bw : bandwidths_) {
            packer.Serialize(bw);
        }
        packer.Serialize(ubsIo_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(rank_);
        for (auto &bw : bandwidths_) {
            packer.Deserialize(bw);
        }
        packer.Deserialize(ubsIo_);
        return MMC_OK;
    }
};

struct StatsReportResponse : MsgBase {
    int32_t ret_{MMC_OK};

    StatsReportResponse() : MsgBase{0, ML_STATS_REPORT_RESP, 0} {}
    explicit StatsReportResponse(int32_t ret) : MsgBase{0, ML_STATS_REPORT_RESP, 0}, ret_(ret) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        return MMC_OK;
    }
};

// client→meta 请求：将 SSD 上的 blob 预取(rewarm)到 DRAM，不涉及 HBM
// srcMedia_/dstMedia_/flags_ 为预留参数，当前只支持 SSD→DRAM（src=MEDIA_SSD, dst=MEDIA_DRAM）
struct PrefetchRequest : MsgBase {
    std::vector<std::string> keys_;
    uint16_t srcMedia_;
    uint16_t dstMedia_;
    uint32_t flags_;

    PrefetchRequest() : MsgBase{0, ML_PREFETCH_REQ, 0}, srcMedia_(MEDIA_SSD), dstMedia_(MEDIA_DRAM), flags_(0) {}
    explicit PrefetchRequest(const std::vector<std::string> &keys, uint16_t srcMedia = MEDIA_SSD,
                             uint16_t dstMedia = MEDIA_DRAM, uint32_t flags = 0)
        : MsgBase{0, ML_PREFETCH_REQ, 0}, keys_(keys), srcMedia_(srcMedia), dstMedia_(dstMedia), flags_(flags)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        packer.Serialize(srcMedia_);
        packer.Serialize(dstMedia_);
        packer.Serialize(flags_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        std::size_t size = 0;
        packer.Deserialize(size);
        if (size > MAX_CONTAINER_SIZE) {
            MMC_LOG_ERROR("keys size: " << size << " exceeds limit: " << MAX_CONTAINER_SIZE);
            return MMC_ERROR;
        }
        keys_.clear();
        keys_.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
            std::string key;
            packer.Deserialize(key);
            keys_.emplace_back(std::move(key));
        }
        packer.Deserialize(srcMedia_);
        packer.Deserialize(dstMedia_);
        packer.Deserialize(flags_);
        return MMC_OK;
    }
};

struct PrefetchResponse : MsgBase {
    Result ret_{MMC_OK};

    PrefetchResponse() : MsgBase{0, ML_PREFETCH_RESP, 0} {}
    explicit PrefetchResponse(Result ret) : MsgBase{0, ML_PREFETCH_RESP, 0}, ret_(ret) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        return MMC_OK;
    }
};

// client→meta 请求：将 DRAM 上的 blob 淘汰(evict)到 SSD，不涉及 HBM
// srcMedia_/dstMedia_/flags_ 为预留参数，当前只支持 DRAM→SSD（src=MEDIA_DRAM, dst=MEDIA_SSD）
struct EvictRequest : MsgBase {
    std::vector<std::string> keys_;
    uint16_t srcMedia_;
    uint16_t dstMedia_;
    uint32_t flags_;

    EvictRequest() : MsgBase{0, ML_EVICT_REQ, 0}, srcMedia_(MEDIA_DRAM), dstMedia_(MEDIA_SSD), flags_(0) {}
    explicit EvictRequest(const std::vector<std::string> &keys, uint16_t srcMedia = MEDIA_DRAM,
                          uint16_t dstMedia = MEDIA_SSD, uint32_t flags = 0)
        : MsgBase{0, ML_EVICT_REQ, 0}, keys_(keys), srcMedia_(srcMedia), dstMedia_(dstMedia), flags_(flags)
    {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(keys_);
        packer.Serialize(srcMedia_);
        packer.Serialize(dstMedia_);
        packer.Serialize(flags_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        std::size_t size = 0;
        packer.Deserialize(size);
        if (size > MAX_CONTAINER_SIZE) {
            MMC_LOG_ERROR("keys size: " << size << " exceeds limit: " << MAX_CONTAINER_SIZE);
            return MMC_ERROR;
        }
        keys_.clear();
        keys_.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
            std::string key;
            packer.Deserialize(key);
            keys_.emplace_back(std::move(key));
        }
        packer.Deserialize(srcMedia_);
        packer.Deserialize(dstMedia_);
        packer.Deserialize(flags_);
        return MMC_OK;
    }
};

struct EvictResponse : MsgBase {
    Result ret_{MMC_OK};

    EvictResponse() : MsgBase{0, ML_EVICT_RESP, 0} {}
    explicit EvictResponse(Result ret) : MsgBase{0, ML_EVICT_RESP, 0}, ret_(ret) {}

    Result Serialize(NetMsgPacker &packer) const override
    {
        packer.Serialize(msgVer);
        packer.Serialize(msgId);
        packer.Serialize(destRankId);
        packer.Serialize(ret_);
        return MMC_OK;
    }

    Result Deserialize(NetMsgUnpacker &packer) override
    {
        packer.Deserialize(msgVer);
        packer.Deserialize(msgId);
        packer.Deserialize(destRankId);
        packer.Deserialize(ret_);
        return MMC_OK;
    }
};

} // namespace mmc
} // namespace ock
#endif // MF_HYBRID_MMC_MSG_CLIENT_META_H
