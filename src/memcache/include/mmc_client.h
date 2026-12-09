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
#ifndef __MEMFABRIC_MMC_CLIENT_H__
#define __MEMFABRIC_MMC_CLIENT_H__

#include <stddef.h>

#include "mmc_def.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize client of Distributed Memory Cache with config, which is a singleton
 *
 * @param config           [in] config of client
 * @return 0 if successful
 */
int32_t mmcc_init(mmc_client_config_t *config);

/**
 * @brief Un-initialize client
 */
void mmcc_uninit(void);

/**
 * @brief register into bm, support sdma
 *
 * @param addr              [in] register addr
 * @param size              [in] register size
 */
int32_t mmcc_register_buffer(uint64_t addr, uint64_t size);

/**
 * @brief unregister from bm, support sdma
 *
 * @param addr              [in] unregister addr
 * @param size              [in] unregister size
 */
int32_t mmcc_unregister_buffer(uint64_t addr, uint64_t size);

/**
 * @brief Put data of object with key into Distributed Memory Cache
 * This data operation supports both sync and async
 *
 * @param key              [in] key of data, less than 256
 * @param buf              [in] data to be put
 * @param options          [in] Put options; sessionIdCount is 0 or 1
 * @param flags            [in] optional flags, reserved
 * @return 0 if successful
 */
int32_t mmcc_put(const char *key, mmc_buffer *buf, mmc_put_options options, uint32_t flags);

/**
 * @brief query localServiceId
 *
 * @param localServiceId     [out] localServiceId
 * @return 0 if successful
 */
int32_t mmcc_local_service_id(uint32_t *localServiceId);

/**
 * @brief Get data of object by key from Distributed Memory Cache
 * This data operation supports both sync and async
 *
 * @param key              [in] key of data, less than 256
 * @param buf              [in] data to be gotten
 * @param flags            [in] optional flags, reserved
 * @return 0 if successful
 */
int32_t mmcc_get(const char *key, mmc_buffer *buf, uint32_t flags);

/**
 * @brief Get data info of object by key from Distributed Memory Cache
 * This data operation supports both sync and async
 *
 * @param key              [in] key of data, less than 256
 * @param info             [in] data to be gotten
 * @param flags            [in] optional flags, reserved
 * @return 0 if successful
 */
int32_t mmcc_query(const char *key, mmc_data_info *info, uint32_t flags);

/**
 * @brief query blob info with key
 *
 * @param keys             [in] keys of data, less than 256
 * @param keys_count       [in] Count of keys
 * @param info             [out] Blob info of keys
 * @param flags            [in] Flags for the operation
 * @return 0 if successfully
 */
int32_t mmcc_batch_query(const char **keys, size_t keys_count, mmc_data_info *info, uint32_t flags);

/**
 * @brief Add read leases for multiple keys
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @param lease_ttl_ms     [in] Lease time to add, in milliseconds. If 0, use meta service configured lease TTL
 * @param results          [out] Results of each add lease operation
 * @return 0 if successfully
 */
int32_t mmcc_batch_add_lease(const char **keys, uint32_t keys_count, uint64_t lease_ttl_ms, int32_t *results);

/**
 * @brief Remove read leases for multiple keys
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @return 0 if local remove-lease handling succeeds
 */
int32_t mmcc_batch_remove_lease(const char **keys, uint32_t keys_count);

/**
 * @brief Allocate GVA blobs for multiple keys
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @param sizes            [in] Size of each GVA blob
 * @param options          [in] Allocation options; sessionIdCount is 0 or matches keys_count
 * @param lease_ttl_ms     [in] Lease time to add, in milliseconds. If 0, use meta service configured lease TTL
 * @param gvas             [out] GVA of each key; 0 for allocation failures, UINT64_MAX for readable SSD-only hits
 * @return 0 if successfully
 */
int32_t mmcc_batch_malloc(const char **keys, uint32_t keys_count, const size_t *sizes, mmc_put_options options,
                          uint64_t lease_ttl_ms, uint64_t *gvas);

/**
 * @brief Copy data between GVA addresses and local buffers
 *
 * @param gvas             [in] GVA addresses
 * @param buffers          [in/out] Local buffers
 * @param sizes            [in] Copy size of each GVA range
 * @param count            [in] Count of GVA ranges
 * @param direct           [in] Copy direction
 * @param flag             [in] Copy flag, e.g. GET_DATA_FOR_LAYER_WISE to skip GVA tracker validation
 * @return 0 if successfully
 */
int32_t mmcc_batch_copy(const uint64_t *gvas, void **buffers, const size_t *sizes, uint32_t count, int32_t direct,
                        uint32_t flag);

/**
 * @brief Notify meta service that the writes for the given keys are finished
 *
 * Caller must invoke this after writing data via mmcc_batch_copy (write direction) so that
 * the corresponding blobs transition from ALLOCATED to READABLE. Keys whose writeResult is 0
 * (MMC_OK) are marked READABLE; non-zero writeResult triggers MMC_WRITE_FAIL and the blob is
 * removed from meta service. Re-invoking on an already-finished key is idempotent.
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @param writeResults     [in] Write result per key, 0 means OK and non-zero means FAIL
 * @param outResults       [out] Meta service update result per key
 * @return 0 if the batch RPC succeeds
 */
int32_t mmcc_batch_write_finish(const char **keys, uint32_t keys_count, const int32_t *writeResults,
                                int32_t *outResults);

/**
 * @brief Remove the object with key from Distributed Memory Cache
 * This data operation supports both sync and async
 *
 * @param key              [in] key of data, less than 256
 * @param flags            [in] remove flags: MMC_REMOVE_FLAG_LAZY for lazy removal,
 *                          MMC_REMOVE_FLAG_KEEP_SSD to keep the SSD copy (with LAZY: lazy-evict
 *                          the memory tier and keep the SSD copy),
 *                          0 for immediate full removal
 * @return  0 if successful
 */
int32_t mmcc_remove(const char *key, uint32_t flags);

/**
 * @brief Remove multiple keys from the BM
 *
 * @param keys             [in] List of keys to be removed from the BM
 * @param keys_count       [in] Count of keys
 * @param remove_results   [out] Results of each removal operation
 * @param flags            [in] Flags for the operation
 * @return 0 if successfully, positive value if error happens
 */
int32_t mmcc_batch_remove(const char **keys, uint32_t keys_count, int32_t *remove_results, uint32_t flags);

/**
 * @brief Determine whether the key is within the BM
 *
 * @param key              [in] key of data, less than 256
 * @return 0 if successfully
 */
int32_t mmcc_exist(const char *key, uint32_t flags);

/**
 * @brief Determine whether the list of keys is within the BM
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @param exist_results    [out] existence status list of keys in BM
 * @return 0 if successfully
 */
int32_t mmcc_batch_exist(const char **keys, uint32_t keys_count, int32_t *exist_results, uint32_t flags);

/**
 * @brief Prefetch keys from one medium to another. Currently only supports SSD to DRAM.
 *        src_media/dst_media/flags are reserved params for multi-level prefetch.
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @param src_media        [in] Source media type (MMC_MEDIA_HBM/DRAM/SSD), pass MMC_MEDIA_SSD for default behavior
 * @param dst_media        [in] Destination media type (MMC_MEDIA_HBM/DRAM/SSD), pass MMC_MEDIA_DRAM for default
 * @param flags            [in] Reserved flags
 * @return 0 if successfully
 */
int32_t mmcc_prefetch_keys(const char **keys, uint32_t keys_count, uint16_t src_media, uint16_t dst_media,
                           uint32_t flags);

/**
 * @brief Evict keys from one medium to another. Currently only supports DRAM to SSD.
 *        src_media/dst_media/flags are reserved params for multi-level evict.
 *
 * @param keys             [in] keys of data, the length of key is less than 256
 * @param keys_count       [in] Count of keys
 * @param src_media        [in] Source media type (MMC_MEDIA_HBM/DRAM/SSD), pass MMC_MEDIA_DRAM for default behavior
 * @param dst_media        [in] Destination media type (MMC_MEDIA_HBM/DRAM/SSD), pass MMC_MEDIA_SSD for default
 * @param flags            [in] Reserved flags
 * @return 0 if successfully
 */
int32_t mmcc_evict_keys(const char **keys, uint32_t keys_count, uint16_t src_media, uint16_t dst_media, uint32_t flags);

/**
 * @brief Put multiple data objects into Distributed Memory Cache
 * This data operation supports both sync and async
 *
 * @param keys           [in] Array of keys for the data objects
 * @param keys_count     [in] Number of keys in the array
 * @param bufs           [in] Array of data buffers to be put
 * @param options        [in] Non-null put options; sessionIdCount is 0 or matches keys_count
 * @param flags          [in] Optional flags, reserved
 * @return 0 if successful
 */
int32_t mmcc_batch_put(const char **keys, uint32_t keys_count, const mmc_buffer *bufs, const mmc_put_options *options,
                       uint32_t flags, int *results);

/**
 * @brief Get multiple data objects by keys from Distributed Memory Cache
 * This data operation supports both sync and async
 *
 * @param keys           [in] Array of keys for the data objects
 * @param keys_count     [in] Number of keys in the array
 * @param bufs           [out] Array of data buffers to store the retrieved data
 * @param flags          [in] Optional flags, reserved
 * @return 0 if successful
 */
int32_t mmcc_batch_get(const char **keys, uint32_t keys_count, mmc_buffer *bufs, uint32_t flags, int *results);

#ifdef __cplusplus
}
#endif

#endif //__MEMFABRIC_MMC_CLIENT_H__
