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
#ifndef MEMFABRIC_MMC_MSG_BASE_H
#define MEMFABRIC_MMC_MSG_BASE_H

#include "mmc_common_includes.h"
#include "mmc_msg_packer.h"

namespace ock {
namespace mmc {
struct MsgBase {
    int16_t msgVer = 0;
    int16_t msgId = -1;
    uint32_t destRankId = 0;

    MsgBase() = default;
    MsgBase(int16_t ver, int16_t op, uint32_t dst) : msgVer(ver), msgId(op), destRankId(dst) {}
    virtual Result Serialize(NetMsgPacker &packer) const = 0;
    virtual Result Deserialize(NetMsgUnpacker &packer) = 0;

    virtual ~MsgBase() = default;
};

enum LOCAL_META_OPCODE_REQ : int16_t {
    ML_PING_REQ = 0,                /* ping request between client/service and service to service */
    ML_ALLOC_REQ = 1,               /* allocate an object by key and size */
    ML_UPDATE_REQ = 2,              /* update an object */
    ML_GET_REQ = 3,                 /* get object info by key */
    ML_REMOVE_REQ = 4,              /* remove object by key */
    ML_BM_REGISTER_REQ = 5,         /* register local bm to meta service */
    LM_PING_REQ = 6,                /* duplicated */
    LM_META_REPLICATE_REQ = 7,      /* get replicate list of object by key */
    ML_IS_EXIST_REQ = 8,            /* check if object exists */
    ML_BATCH_IS_EXIST_REQ = 9,      /* check if objects exist in batch */
    ML_BATCH_REMOVE_REQ = 10,       /* remove objects by keys in batch */
    ML_BM_UNREGISTER_REQ = 11,      /* unregister local bm to meta service */
    ML_BATCH_GET_REQ = 12,          /* get object info by keys in batch */
    ML_QUERY_REQ = 13,              /* query a key to meta service to get blob info */
    ML_BATCH_QUERY_REQ = 14,        /* query keys to meta service to get blob info */
    ML_BATCH_ALLOC_REQ = 15,        /* allocate batch of objects by key and size */
    ML_BATCH_UPDATE_REQ = 16,       /* update batch of objects by key and size */
    LM_BLOB_COPY_REQ = 17,          /* copy blob for other rank */
    LM_REMOVE_ALL_REQ = 18,         /* remove all keys */
    ML_BATCH_UPDATE_BLOB_REQ = 19,  /* update blob action by gva, for write path */
    LM_BLOB_DELETE_REQ = 20,        /* delete SSD blob data */
    LM_BATCH_BLOB_COPY_REQ = 21,    /* batch copy blobs for rewarm by rank */
    ML_UBSIO_META_DELETE_REQ = 23,  /* UBS IO DELETE metadata event from LS to MS */
    ML_BATCH_UPDATE_LEASE_REQ = 24, /* add or remove read leases by keys in batch */
    ML_STATS_REPORT_REQ = 25,       /* client→meta metric report */
    ML_PREFETCH_REQ = 26,           /* prefetch keys from SSD to DRAM */
    ML_EVICT_REQ = 27,              /* evict keys from DRAM to SSD */
    ML_BATCH_PROMOTE_REQ = 28,      /* promote keys in LRU without blob access */
    LM_BATCH_STORAGE_STAT_REQ = 29, /* query UBSIO file status, size and Session ID by keys in batch */
    ML_OPCODE_REQ_COUNT,
};

enum LOCAL_META_OPCODE_RESP : int16_t {
    ML_PING_RESP = 0,
    ML_ALLOC_RESP = 1,
    ML_UPDATE_RESP = 2,
    ML_BM_REGISTER_RESP = 3,
    ML_IS_EXIST_RESP = 4, /* unused */
    ML_BATCH_IS_EXIST_RESP = 5,
    ML_BATCH_REMOVE_RESP = 6,
    ML_BM_UNREGISTER_RESP = 7, /* unused */
    ML_BATCH_ALLOC_RESP = 8,
    ML_QUERY_RESP = 9,
    ML_BATCH_QUERY_RESP = 10,
    ML_BATCH_UPDATE_RESP = 11,
    ML_BATCH_UPDATE_LEASE_RESP = 12,
    LM_BLOB_DELETE_RSP = 20,         /* delete SSD blob data response */
    LM_BATCH_BLOB_COPY_RSP = 21,     /* batch copy blobs response */
    ML_UBSIO_META_DELETE_RESP = 23,  /* UBS IO DELETE metadata event response */
    ML_STATS_REPORT_RESP = 25,       /* stats report response */
    ML_PREFETCH_RESP = 26,           /* prefetch keys response */
    ML_EVICT_RESP = 27,              /* evict keys response */
    ML_BATCH_PROMOTE_RESP = 28,      /* batch promote response */
    LM_BATCH_STORAGE_STAT_RESP = 29, /* response to the UBSIO batch status query */
};
} // namespace mmc
} // namespace ock

#endif // MEMFABRIC_MMC_MSG_BASE_H
