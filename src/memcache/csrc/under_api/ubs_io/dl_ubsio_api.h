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

#ifndef MEM_FABRIC_MMC_DL_UBS_IO_API_H
#define MEM_FABRIC_MMC_DL_UBS_IO_API_H

#include <cstdint>
#include <cstddef>
#include <mutex>
#include <string>
#include "mmc_types.h"
#include "mmc_functions.h"
#include "mmc_ubs_io_types.h"

namespace ock {
namespace mmc {

// UBS IO metadata event types (C ABI for cross-so stability)
enum UbsioMetaEventTypeC {
    UBSIO_META_RECOVER_C = 0,
    UBSIO_META_DELETE_C = 1,
};

typedef struct {
    int32_t type;
    const char *key;
    uint32_t keyLen;
} UbsioMetaEventC;

typedef struct {
    char key[UBSIO_KV_MAX_KEY_SIZE]; /* Null-terminated key; maximum key length is 256 bytes. */
    uint32_t keyLen;                 /* Key length in bytes, excluding the trailing null byte. */
    uint32_t reserved;               /* Reserved for ABI extension; callers must ignore it. */
    uint64_t valueLen;               /* Object value length in bytes. */
} UbsioKvKeyInfo;

using ubsioMetaEventCallbackFunc = void (*)(void *context, const UbsioMetaEventC *events, uint32_t count);
using ubsioClientInitFunc = int32_t (*)(int32_t);
using ubsioPutFunc = int32_t (*)(const char *, void *, size_t, uint32_t, const char *);
using ubsioGetFunc = int32_t (*)(const char *, void *, size_t, uint32_t);
using ubsioExistFunc = bool (*)(const char *, uint32_t);
using ubsioDeleteFunc = int32_t (*)(const char *, uint32_t);
using ubsioGetLengthFunc = int32_t (*)(const char *, size_t *, uint32_t);
using ubsioBatchPutFunc = int32_t (*)(const char **, uint32_t, void **, size_t *, int *, uint32_t, const char *const *);
using ubsioBatchGetFunc = int32_t (*)(const char **, uint32_t, void **, size_t *, int *, uint32_t);
using ubsioBatchGetWithHbmFunc = int32_t (*)(const char *const *, uint32_t, const uint8_t *, void *const *const *,
                                             const size_t *const *, const uint32_t *, int *);
using ubsioBatchExistFunc = int32_t (*)(const char **, uint32_t, bool *, uint32_t);
using ubsioBatchDeleteFunc = int32_t (*)(const char **, uint32_t, int32_t *, uint32_t);
using ubsioBatchGetLengthFunc = int32_t (*)(const char **, uint32_t, size_t *, int32_t *, uint32_t);
using ubsioBatchStatFunc = int32_t (*)(const char **, uint32_t, UbsioKvBatchStat *, uint32_t, char *const *);
using ubsioBatchFreeAddressFunc = int32_t (*)(void **, uint32_t);
using ubsioGetResourceInfoFunc = int32_t (*)(UbsioResourceInfo *);
using ubsioGetInitInfoFunc = int32_t (*)(UbsioInitInfo *);
using ubsioRegisterMemFunc = int32_t (*)(void *, size_t);
using ubsioUnregisterMemFunc = int32_t (*)(void *, size_t);
using ubsioRegisterMetaEventCallbackFunc = int32_t (*)(ubsioMetaEventCallbackFunc callback, void *context);
using ubsioKvCacheExitFunc = void (*)();
using ubsioScanKeyFunc = int32_t (*)(const UbsioKvKeyInfo **items, uint64_t *count, bool *hasMore);
using ubsioFreeScanKeyResultFunc = void (*)(const UbsioKvKeyInfo **items);

class DlUbsioApi {
public:
    static Result LoadLibrary();
    static void CleanupLibrary();

    static Result UbsioClientInit(int32_t deviceId, const std::string &confPath = "");

    static Result UbsioGetInitInfo(UbsioInitInfo &info)
    {
        return pUbsioGetInitInfo ? pUbsioGetInitInfo(&info) : MMC_NOT_INITIALIZED;
    }

    static inline Result UbsioPut(const char *key, void *buf, size_t length, uint32_t flags,
                                  const char *session = nullptr)
    {
        if (pUbsioPut == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioPut(key, buf, length, flags, session);
    }

    static inline Result UbsioGet(const char *key, void *buf, size_t length, uint32_t flags)
    {
        if (pUbsioGet == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioGet(key, buf, length, flags);
    }

    static inline bool UbsioExist(const char *key, uint32_t flags)
    {
        if (pUbsioExist == nullptr) {
            return false;
        }
        return pUbsioExist(key, flags);
    }

    static inline Result UbsioDelete(const char *key, uint32_t flags)
    {
        if (pUbsioDelete == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioDelete(key, flags);
    }

    static inline Result UbsioGetLength(const char *key, size_t *length, uint32_t flags)
    {
        if (pUbsioGetLength == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioGetLength(key, length, flags);
    }

    static inline Result UbsioBatchPut(const char **keys, uint32_t keys_count, void **bufs, size_t *lengths,
                                       int *results, uint32_t flags, const char *const *sessions = nullptr)
    {
        if (pUbsioBatchPut == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchPut(keys, keys_count, bufs, lengths, results, flags, sessions);
    }

    static inline Result UbsioBatchGet(const char **keys, uint32_t keys_count, void **bufs, size_t *lengths,
                                       int *results, uint32_t flags)
    {
        if (pUbsioBatchGet == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchGet(keys, keys_count, bufs, lengths, results, flags);
    }

    static Result UbsioBatchGetWithHBM(const char *const *keys, uint32_t keysCount, const uint8_t *ownerSlots,
                                       void *const *const *buffers, const size_t *const *lengths,
                                       const uint32_t *iovCounts, int *results)
    {
        return pUbsioBatchGetWithHBM
                   ? pUbsioBatchGetWithHBM(keys, keysCount, ownerSlots, buffers, lengths, iovCounts, results)
                   : MMC_NOT_INITIALIZED;
    }

    static inline Result UbsioBatchExist(const char **keys, uint32_t keys_count, bool *results, uint32_t flags)
    {
        if (pUbsioBatchExist == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchExist(keys, keys_count, results, flags);
    }

    static inline Result UbsioBatchDelete(const char **keys, uint32_t keys_count, int32_t *results, uint32_t flags)
    {
        if (pUbsioBatchDelete == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchDelete(keys, keys_count, results, flags);
    }

    static inline Result UbsioBatchGetLength(const char **keys, uint32_t keys_count, size_t *lengths, int32_t *results,
                                             uint32_t flags)
    {
        if (pUbsioBatchGetLength == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchGetLength(keys, keys_count, lengths, results, flags);
    }

    static inline Result UbsioBatchStat(const char **keys, uint32_t keysCount, UbsioKvBatchStat *stats, uint32_t flags,
                                        char *const *sessions = nullptr)
    {
        if (pUbsioBatchStat == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchStat(keys, keysCount, stats, flags, sessions);
    }

    static inline Result UbsioBatchFreeAddress(void **bufs, uint32_t keys_count)
    {
        if (pUbsioBatchFreeAddress == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioBatchFreeAddress(bufs, keys_count);
    }

    static inline Result UbsioRegisterMetaEventCallback(ubsioMetaEventCallbackFunc callback, void *context)
    {
        if (pUbsioRegisterMetaEventCallback == nullptr) {
            MMC_LOG_ERROR("UbsioRegisterMetaEventCallback not loaded");
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioRegisterMetaEventCallback(callback, context);
    }

    static inline Result UbsioGetResourceInfo(UbsioResourceInfo &info)
    {
        if (pUbsioGetResourceInfo == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioGetResourceInfo(&info);
    }

    static inline Result UbsioKvCacheScanKey(const UbsioKvKeyInfo **items, uint64_t *count, bool *hasMore)
    {
        if (pUbsioKvCacheScanKey == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioKvCacheScanKey(items, count, hasMore);
    }

    static inline void UbsioKvCacheFreeScanKeyResult(const UbsioKvKeyInfo **items)
    {
        if (pUbsioKvCacheFreeScanKeyResult == nullptr) {
            MMC_LOG_ERROR("UbsioKvCacheFreeScanKeyResult not loaded");
            return;
        }
        pUbsioKvCacheFreeScanKeyResult(items);
    }

    static inline Result UbsioRegisterMem(void *addr, size_t length)
    {
        if (pUbsioRegisterMem == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioRegisterMem(addr, length);
    }

    static inline Result UbsioUnregisterMem(void *addr, size_t length)
    {
        if (pUbsioUnregisterMem == nullptr) {
            return MMC_NOT_INITIALIZED;
        }
        return pUbsioUnregisterMem(addr, length);
    }

private:
    static std::mutex gMutex;
    static bool gLoaded;
    static void *ubsioHandle;
    static const std::string gUbsioLibName;

    static ubsioClientInitFunc pUbsioClientInit;
    static ubsioPutFunc pUbsioPut;
    static ubsioGetFunc pUbsioGet;
    static ubsioExistFunc pUbsioExist;
    static ubsioDeleteFunc pUbsioDelete;
    static ubsioGetLengthFunc pUbsioGetLength;
    static ubsioBatchPutFunc pUbsioBatchPut;
    static ubsioBatchGetFunc pUbsioBatchGet;
    static ubsioBatchGetWithHbmFunc pUbsioBatchGetWithHBM;
    static ubsioBatchExistFunc pUbsioBatchExist;
    static ubsioBatchDeleteFunc pUbsioBatchDelete;
    static ubsioBatchGetLengthFunc pUbsioBatchGetLength;
    static ubsioBatchStatFunc pUbsioBatchStat;
    static ubsioBatchFreeAddressFunc pUbsioBatchFreeAddress;
    static ubsioRegisterMetaEventCallbackFunc pUbsioRegisterMetaEventCallback;
    static ubsioKvCacheExitFunc pUbsioKvCacheExit;
    static ubsioGetResourceInfoFunc pUbsioGetResourceInfo;
    static ubsioGetInitInfoFunc pUbsioGetInitInfo;
    static ubsioScanKeyFunc pUbsioKvCacheScanKey;
    static ubsioFreeScanKeyResultFunc pUbsioKvCacheFreeScanKeyResult;
    static ubsioRegisterMemFunc pUbsioRegisterMem;
    static ubsioUnregisterMemFunc pUbsioUnregisterMem;
};
} // namespace mmc
} // namespace ock

#endif // MEM_FABRIC_MMC_DL_UBS_IO_API_H
