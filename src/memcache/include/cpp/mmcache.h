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
#ifndef __MM_CACHE_H__
#define __MM_CACHE_H__

#include <string>
#include <vector>
#include <iostream>
#include <memory>
#include <sstream>

#include "mmc.h"

namespace ock {
namespace mmc {

class KeyInfo {
public:
    KeyInfo(uint64_t size, uint32_t blobNum) : size_(size), blobNum_(blobNum) {};

    ~KeyInfo() = default;

    uint64_t Size()
    {
        return size_;
    }

    uint32_t GetBlobNum()
    {
        return blobNum_;
    }

    std::vector<int> &GetLocs()
    {
        return loc_;
    }

    std::vector<int> &GetTypes()
    {
        return type_;
    }

    std::vector<uint64_t> &GetGvas()
    {
        return gva_;
    }

    void AddType(int type)
    {
        type_.emplace_back(type);
    }

    void AddLoc(int loc)
    {
        loc_.emplace_back(loc);
    }

    void AddGva(uint64_t gva)
    {
        gva_.emplace_back(gva);
    }

    std::string ToString() const
    {
        std::stringstream desc;
        desc << "loc:";
        for (auto loc : loc_) {
            desc << std::to_string(loc) << ",";
        }
        desc << " type:";
        for (auto type : type_) {
            desc << std::to_string(type) << ",";
        }
        desc << " gva:";
        for (auto gva : gva_) {
            desc << std::to_string(gva) << ",";
        }

        desc << " blobNum:" << blobNum_;
        desc << ", size:" << size_;
        return desc.str();
    }

    friend std::ostream &operator<<(std::ostream &os, const KeyInfo &keyInfo)
    {
        os << "keyinfo{" << keyInfo.ToString() << "}";
        return os;
    }

private:
    uint64_t size_{}; // size <= 0， 表示key不存在或无效
    uint32_t blobNum_{};
    std::vector<int> loc_{};      // blob's location
    std::vector<int> type_{};     // blob's media type
    std::vector<uint64_t> gva_{}; // blob's gva
};

class ReplicateConfig {
public:
    uint16_t replicaNum{1u}; // Less than or equal to 8
    std::vector<int32_t> preferredLocalServiceIDs;
    // Optional per-key Session IDs, at most 128 bytes each; empty vector/entries use legacy placement.
    std::vector<std::string> sessionIds;
};

class ObjectStore {
public:
    ObjectStore() = default;
    virtual ~ObjectStore() = 0;

    // Deleted copy constructor and assignment (non-copyable by default)
    ObjectStore(const ObjectStore &) = delete;
    ObjectStore &operator=(const ObjectStore &) = delete;

    // Allow move semantics if needed (optional, can be deleted too)
    ObjectStore(ObjectStore &&) noexcept = default;
    ObjectStore &operator=(ObjectStore &&) noexcept = default;

    /**
     * @brief create a default object store
     * @return not null on success, null on error
     */
    static std::shared_ptr<ObjectStore> CreateObjectStore();

    /**
     * @brief setup local configuration before initialization
     * @param config local configuration
     * @return zero on success, other on error
     */
    virtual int Setup(const local_config &config) = 0;

    /**
     * @brief init the object store
     * @param deviceId the device id where the process is located
     * @param initBm client only if set false
     * @return zero on success, other on error
     */
    virtual int Init(const uint32_t deviceId, bool initBm = true) = 0;

    /**
     * @brief uninit the object store
     * @return 0 on success, other on error
     */
    virtual int TearDown() = 0;

    /**
     * @brief register buffer for zero-copy operations
     * @param buffer Pointer to the pre-allocated buffer
     * @param size Number of bytes
     * @return zero on success, other on error
     */
    virtual int RegisterBuffer(void *buffer, size_t size) = 0;

    /**
     * @brief unregister buffer for zero-copy operations
     * @param buffer Pointer to the pre-allocated buffer
     * @param size Number of bytes
     * @return zero on success, other on error
     */
    virtual int UnRegisterBuffer(void *buffer, size_t size) = 0;

    /**
     * @brief Get object data directly into a pre-allocated buffer
     * @param key Key of the object to get
     * @param buffer Pointer to the pre-allocated buffer
     * @param size size of the buffer
     * @param direct direct indicate the location of the buffer, for detailed meanings, refer to smem_bm_copy_type
     * @return zero on success, other on error
     */
    virtual int GetInto(const std::string &key, void *buffer, size_t size, const int32_t direct = 2) = 0;

    /**
     * @brief Get object data directly into pre-allocated buffers for multiple
     * keys (batch version)
     * @param keys Vector of keys of the objects to get
     * @param buffers Vector of pointers to the pre-allocated buffers
     * @param sizes Vector of sizes of the buffers
     * @param direct direct indicate the location of the data, for detailed meanings, refer to smem_bm_copy_type
     * @return Vector of integers, where each element is zero on success, or a
     * negative value on error
     */
    virtual std::vector<int> BatchGetInto(const std::vector<std::string> &keys, const std::vector<void *> &buffers,
                                          const std::vector<size_t> &sizes, const int32_t direct = 2) = 0;

    /**
     * @brief Get object data directly into a pre-allocated buffer
     * @param key Key of the object to get
     * @param buffer Pointer to the pre-allocated buffers, which belongs to the key
     * @param sizes Vector of sizes of the buffers
     * @param direct direct indicate the location of the data, for detailed meanings, refer to smem_bm_copy_type
     * @return zero on success, other on error
     */
    virtual int GetIntoLayers(const std::string &key, const std::vector<void *> &buffers,
                              const std::vector<size_t> &sizes, const int32_t direct = 2) = 0;

    /**
     * @brief Get object data directly into pre-allocated buffers for multiple
     * keys (batch version)
     * @param keys Vector of keys of the objects to get
     * @param buffers Vector of pointers to the pre-allocated buffers
     * @param sizes Vector of sizes of the buffers
     * @param direct direct indicate the location of the data, for detailed meanings, refer to smem_bm_copy_type
     * @return Vector of integers, where each element is zero on success, or a
     * negative value on error
     */
    virtual std::vector<int> BatchGetIntoLayers(const std::vector<std::string> &keys,
                                                const std::vector<std::vector<void *>> &buffers,
                                                const std::vector<std::vector<size_t>> &sizes,
                                                const int32_t direct = 2) = 0;

    /**
     * @brief Put object data directly from a pre-allocated buffer
     * @param key Key of the object to put
     * @param buffer Pointer to the buffer containing data
     * @param size size of the buffer
     * @param direct direct indicate the location of the buffer, for detailed meanings, refer to smem_bm_copy_type
     * @param replicateConfig Preferred rank for allocation
     * @return 0 on success, negative value on error
     */
    virtual int PutFrom(const std::string &key, void *buffer, size_t size, const int32_t direct = 3,
                        const ReplicateConfig &replicateConfig = {}) = 0;

    /**
     * @brief Get current service instance ID
     * @localServiceId current service instance ID
     * @return 0 on success, negative value on error
     */
    virtual int GetLocalServiceId(uint32_t &localServiceId) = 0;

    /**
     * @brief Put object data directly from pre-allocated buffers for multiple
     * keys (batch version)
     * @param keys Vector of keys of the objects to put
     * @param buffers Vector of pointers to the pre-allocated buffers
     * @param sizes Vector of sizes of the buffers
     * @param direct direct indicate the location of the data, for detailed meanings, refer to smem_bm_copy_type
     * @param replicateConfig Preferred rank for allocation
     * @return Vector of integers, where each element is 0 on success, or a
     * negative value on error
     */
    virtual std::vector<int> BatchPutFrom(const std::vector<std::string> &keys, const std::vector<void *> &buffers,
                                          const std::vector<size_t> &sizes, const int32_t direct = 3,
                                          const ReplicateConfig &replicateConfig = {}) = 0;

    /**
     * @brief Put object data directly from a pre-allocated buffer
     * @param key Key of the object to put
     * @param buffers Pointer to the buffer containing data
     * @param sizes Vector of sizes of the buffers
     * @param direct direct indicate the location of the data, for detailed meanings, refer to smem_bm_copy_type
     * @param replicateConfig Preferred rank for allocation
     * @return 0 on success, negative value on error
     */
    virtual int PutFromLayers(const std::string &key, const std::vector<void *> &buffers,
                              const std::vector<size_t> &sizes, const int32_t direct = 3,
                              const ReplicateConfig &replicateConfig = {}) = 0;

    /**
     * @brief Put object data directly from pre-allocated buffers for multiple
     * keys (batch version)
     * @param keys Vector of keys of the objects to put
     * @param buffers Vector of pointers to the pre-allocated buffers
     * @param sizes Vector of sizes of the buffers
     * @param direct direct indicate the location of the data, for detailed meanings, refer to smem_bm_copy_type
     * @param replicateConfig Preferred rank for allocation
     * @return Vector of integers, where each element is 0 on success, or a
     * negative value on error
     */
    virtual std::vector<int> BatchPutFromLayers(const std::vector<std::string> &keys,
                                                const std::vector<std::vector<void *>> &buffers,
                                                const std::vector<std::vector<size_t>> &sizes, const int32_t direct = 3,
                                                const ReplicateConfig &replicateConfig = {}) = 0;

    /**
     * @brief remove the object
     * @param key Key of the object to remove
     * @param flags Optional flags: MMC_REMOVE_FLAG_LAZY for lazy removal, MMC_REMOVE_FLAG_KEEP_SSD to keep the SSD copy
     * @return 0 on success, negative value on error
     */
    virtual int Remove(const std::string &key, uint32_t flags = 0) = 0;

    /**
     * @brief Remove objects with keys
     * @param keys Keys of the objects
     * @param flags Optional flags: MMC_REMOVE_FLAG_LAZY for lazy removal, MMC_REMOVE_FLAG_KEEP_SSD to keep the SSD copy
     * @return std::vector<int> Remove status for each key, 0 if success, -1 if error
     * exist
     */
    virtual std::vector<int> BatchRemove(const std::vector<std::string> &keys, uint32_t flags = 0) = 0;

    /**
     * @brief Remove all objects
     * @return 0 for success, other values for failure
     * exist
     */
    virtual int RemoveAll() = 0;

    /**
     * @brief Check if an object exists
     * @param key Key to check
     * @return 1 if exists, 0 if not exists, -1 if error
     */
    virtual int IsExist(const std::string &key) = 0;

    /**
     * @brief Check if multiple objects exist
     * @param keys Vector of keys to check
     * @return Vector of existence results: 1 if exists, 0 if not exists, -1 if
     * error
     */
    virtual std::vector<int> BatchIsExist(const std::vector<std::string> &keys) = 0;

    /**
     * @brief get object info
     * @param key key to get info
     * @return key info
     */
    virtual KeyInfo GetKeyInfo(const std::string &key, uint32_t flag = 0) = 0;

    /**
     * @brief get multiple objects info
     * @param keys Vector of keys to get info
     * @return Vector of key infos
     */
    virtual std::vector<KeyInfo> BatchGetKeyInfo(const std::vector<std::string> &keys, uint32_t flag = 0) = 0;

    /**
     * @brief Prefetch keys from source media to dest media. Currently only supports SSD to DRAM.
     * @param keys Vector of keys to prefetch
     * @param srcMedia Source media type (MMC_MEDIA_HBM=0/DRAM=1/SSD=2), default MMC_MEDIA_SSD, reserved
     * @param dstMedia Dest media type (MMC_MEDIA_HBM=0/DRAM=1/SSD=2), default MMC_MEDIA_DRAM, reserved
     * @param flags Reserved
     * @return 0 on success, negative value on error
     */
    virtual int PrefetchKeys(std::vector<std::string> keys, uint8_t srcMedia = MMC_MEDIA_SSD,
                             uint8_t dstMedia = MMC_MEDIA_DRAM, uint32_t flags = 0) = 0;

    /**
     * @brief Evict keys from source media to dest media. Currently only supports DRAM to SSD.
     * @param keys Vector of keys to evict
     * @param srcMedia Source media type (MMC_MEDIA_HBM=0/DRAM=1/SSD=2), default MMC_MEDIA_DRAM, reserved
     * @param dstMedia Dest media type (MMC_MEDIA_HBM=0/DRAM=1/SSD=2), default MMC_MEDIA_SSD, reserved
     * @param flags Reserved
     * @return 0 on success, negative value on error
     */
    virtual int EvictKeys(std::vector<std::string> keys, uint8_t srcMedia = MMC_MEDIA_DRAM,
                          uint8_t dstMedia = MMC_MEDIA_SSD, uint32_t flags = 0) = 0;

    /**
     * @brief Add read leases for keys and cache returned blob infos locally
     * @param keys Vector of keys to add lease
     * @param leaseTtlMs Lease time to add, in milliseconds. If 0, use meta service configured lease TTL
     * @return Vector of add-lease results for each key, 0 if success, negative value on error
     */
    virtual std::vector<int> BatchAddLease(const std::vector<std::string> &keys, uint64_t leaseTtlMs = 0) = 0;

    /**
     * @brief Remove read leases for keys and clear local GVA read state
     * @param keys Vector of keys to remove lease
     * @return 0 if local remove-lease handling succeeds, negative value on error
     */
    virtual int BatchRemoveLease(const std::vector<std::string> &keys) = 0;

    /**
     * @brief Allocate GVA blobs for keys
     * @param keys Vector of keys to allocate
     * @param sizes Vector of blob sizes, must have the same length as keys
     * @param media Media type of allocated blobs, such as MEDIA_HBM or MEDIA_DRAM
     * @param leaseTtlMs Lease time to add, in milliseconds. If 0, use meta service configured lease TTL
     * @param replicateConfig Replica/session configuration; BatchMalloc supports a single replica
     * @return GVA start addresses; 0 for allocation failures, UINT64_MAX for readable SSD-only hits
     */
    virtual std::vector<uintptr_t> BatchMalloc(const std::vector<std::string> &keys, const std::vector<size_t> &sizes,
                                               uint16_t media, uint64_t leaseTtlMs = 0,
                                               const ReplicateConfig &replicateConfig = {}) = 0;

    /**
     * @brief Copy data between GVA addresses and local buffers
     * @param gvas Vector of GVA addresses
     * @param buffers Vector of local buffer addresses
     * @param sizes Vector of copy sizes, must have the same length as gvas and buffers
     * @param direct Copy direction, such as SMEMB_COPY_L2G, SMEMB_COPY_H2G, SMEMB_COPY_G2L or SMEMB_COPY_G2H
     * @param flag Copy flag, e.g. GET_DATA_FOR_LAYER_WISE to skip GVA tracker validation on read path
     * @return 0 if success, negative value on error
     */
    virtual int BatchCopy(std::vector<void *> &gvas, std::vector<void *> &buffers, std::vector<size_t> &sizes,
                          const int32_t direct = 3, uint32_t flag = 0) = 0;

    /**
     * @brief Notify meta service that the writes for the given keys are finished
     *
     * Caller must invoke this after writing data via BatchCopy (write direction) so that the
     * corresponding blobs transition from ALLOCATED to READABLE. Re-invoking on an already-finished
     * key is idempotent.
     * @param keys Vector of keys whose writes are finished
     * @param writeResults Per-key write result, 0 means OK (MMC_WRITE_OK) and non-zero means FAIL
     *                     (MMC_WRITE_FAIL, meta service removes the blob)
     * @return Vector of meta service update result per key, 0 if success
     */
    virtual std::vector<int> BatchWriteFinish(const std::vector<std::string> &keys,
                                              const std::vector<int32_t> &writeResults) = 0;
};

} // namespace mmc
} // namespace ock
#endif
