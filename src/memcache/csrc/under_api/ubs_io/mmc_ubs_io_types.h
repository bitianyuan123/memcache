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

#ifndef MEM_FABRIC_MMC_UBS_IO_TYPES_H
#define MEM_FABRIC_MMC_UBS_IO_TYPES_H

#include <cstddef>
#include <cstdint>

constexpr uint32_t UBSIO_RESOURCE_DISK_PATH_MAX_SIZE = 256;
constexpr uint32_t UBSIO_RESOURCE_MAX_DISK_NUM = 16;

#ifndef UBSIO_UNDERFS_TYPE_DEFINED
#define UBSIO_UNDERFS_TYPE_DEFINED
typedef enum {
    UBSIO_UNDERFS_NONE = 0,
    UBSIO_UNDERFS_CEPH = 1,
    UBSIO_UNDERFS_HDFS = 2,
    UBSIO_UNDERFS_LOCAL = 3,
    UBSIO_UNDERFS_SHARED = 4,
    UBSIO_UNDERFS_BUTT
} UbsioUnderFsType;
#endif

#ifndef UBSIO_INIT_INFO_DEFINED
#define UBSIO_INIT_INFO_DEFINED
typedef struct {
    UbsioUnderFsType underFsType;
    uint8_t slot;
    uint8_t ndsEnable;
} UbsioInitInfo;
#endif

#ifndef UBSIO_KV_MAX_KEY_SIZE
constexpr uint32_t UBSIO_KV_MAX_KEY_SIZE = 257;
#endif

#ifndef UBSIO_KV_SESSION_LIMITS_DEFINED
#define UBSIO_KV_SESSION_LIMITS_DEFINED
enum { UBSIO_KV_MAX_SESSION_BYTES = 128, UBSIO_KV_SESSION_BUFFER_SIZE = UBSIO_KV_MAX_SESSION_BYTES + 1 };
#endif

#ifndef UBSIO_KV_BATCH_STAT_DEFINED
#define UBSIO_KV_BATCH_STAT_DEFINED
typedef struct {
    char key[UBSIO_KV_MAX_KEY_SIZE];
    uint32_t size;
    int32_t result;
} UbsioKvBatchStat;
#endif

typedef struct {
    uint16_t status;
    char path[UBSIO_RESOURCE_DISK_PATH_MAX_SIZE];
    uint64_t readBandwidth;
    uint64_t writeBandwidth;
    uint64_t totalBandwidth;
    uint8_t bandwidthValid;
    uint8_t reserved[7];
} UbsioDiskInfo;

typedef struct {
    uint64_t diskCap;
    uint64_t diskUsed;
    uint64_t memCap;
    uint64_t memUsed;
    uint32_t diskNum;
    uint32_t faultDiskNum;
    UbsioDiskInfo disks[UBSIO_RESOURCE_MAX_DISK_NUM];
} UbsioResourceInfo;

#endif // MEM_FABRIC_MMC_UBS_IO_TYPES_H
