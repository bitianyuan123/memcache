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
#ifndef MEM_FABRIC_MMC_MEM_OBJ_META_H
#define MEM_FABRIC_MMC_MEM_OBJ_META_H

#include <vector>
#include <atomic>
#include <mutex>
#include <list>
#include <chrono>
#include <condition_variable>
#include <string>

#include "mmc_logger.h"
#include "mmc_mem_blob.h"
#include "mmc_meta_lease_manager.h"
#include "mmc_montotonic.h"
#include "mmc_msg_packer.h"
#include "mmc_ref.h"
#include "mmc_spinlock.h"
#include "mmc_global_allocator.h"

namespace ock {
namespace mmc {

class MmcRankBlobIndex;

class MmcMemObjMeta : public MmcReferable {
public:
    MmcMemObjMeta() = default;
    MmcMemObjMeta(uint16_t prot, uint8_t priority, std::vector<MmcMemBlobPtr> blobs, uint64_t size)
        : prot_(prot), priority_(priority)
    {
        for (auto &blob : blobs) {
            AddBlob(blob);
        }
    }
    ~MmcMemObjMeta() override = default;

    // Set only before publication; ownership remains immutable while the object is resident.
    void SetSessionId(const std::string &sessionId)
    {
        sessionId_ = sessionId;
    }

    const std::string &SessionId() const
    {
        return sessionId_;
    }

    /**
     * @brief Add blob info into the mem object,
     * for replicated blob on different rank ids
     *
     * @param blob         [in] blob pointer to be added
     */
    /**
     * @brief 追加 blob 入 blobs_，并按参数决定是否同步挂入 (rank, media) 反向索引链。
     * 调用方须持有本对象 Mutex。
     * @param attachToIndex 发布态 meta 的常规路径保持默认 true（与 blobs_ 挂接原子完成）；
     * 容器插入前的在途创建路径（Alloc/回温/RebuildMeta）传 false，仅入 blobs_，
     * 挂链延后至发布成功的 AttachLinkedBlobs()——结构性保证"链上 blob ⇒ 其 meta 已发布"，
     * 断链清理（drain）不可能看到未发布对象，规避 GVA 提前回收与 blobs_ 并发写。
     */
    Result AddBlob(const MmcMemBlobPtr &blob, bool attachToIndex = true);

    /**
     * @brief 把本 meta 中已入 blobs_ 但未挂链的 blob 补挂入反向索引（自带对象锁，幂等）。
     * 在途创建路径必须在容器 Insert 发布成功后调用；挂链前检查 blob 所属 rank 是否已 stop，
     * 已 stop 时摘除 blobs_ 并返回 MMC_NOT_ENOUGH_MEMORY，由调用方撤回容器条目并归还空间。
     * 未注入索引时为 no-op。
     */
    Result AttachLinkedBlobs();

    /**
     * @brief Detach blobs from blobs_ list by filter (caller must hold Mutex)
     * @param filter blob filter, nullptr for all
     * @return detached blobs
     */
    std::vector<MmcMemBlobPtr> DetachBlobs(const MmcBlobFilterPtr &filter = nullptr);

    /**
     * @brief Finalize detached blobs: BackupRemove, UpdateState, Free (no lock held)
     * @param blobs blobs to finalize
     */
    void FinalizeBlobs(const std::string &key, MmcGlobalAllocatorPtr &allocator, std::vector<MmcMemBlobPtr> &blobs,
                       bool doBackupRemove = true, bool triggerSsdPreFree = false);

    /**
     * @brief Get the prot
     * @return prot
     */
    uint16_t Prot();

    /**
     * @brief Get the priority
     * @return priority
     */
    uint8_t Priority();

    /**
     * @brief Get the number of blobs
     * @return number of blobs
     */
    uint16_t NumBlobs();

    /**
     * @brief 标记「淘汰时保留 SSD 副本」：LAZY|KEEP_SSD 组合请求下，key 仍按懒删除优先淘汰，
     *        但淘汰时只释放内存层，SSD 副本始终保留
     */
    void SetKeepSsdOnEvict(bool keepSsdOnEvict);

    /**
     * @brief 是否需要在淘汰时保留 SSD 副本
     */
    bool KeepSsdOnEvict() const;

    /**
     * @brief Get blobs with filter
     * @return blobs passing the filter
     */
    std::vector<MmcMemBlobPtr> GetBlobs(const MmcBlobFilterPtr &filter = nullptr, bool revert = false);

    void GetBlobsDesc(std::vector<MmcMemBlobDesc> &blobsDesc, const MmcBlobFilterPtr &filter = nullptr,
                      bool revert = false);

    Result UpdateBlobsState(const std::string &key, const MmcBlobFilterPtr &filter, uint64_t operateId,
                            BlobActionResult actRet);

    /**
     * @brief Get the size
     * @return size
     */
    uint64_t Size();

    /**
     * @brief move to next level
     * @return size
     */
    MediaType MoveTo(bool down);

    MediaType GetBlobType();

    /**
     * @brief 注入 (rank, media) 反向索引。必须在首次 AddBlob 之前调用；
     * 未注入时 AddBlob/DetachBlobs 不维护索引，行为与旧版本一致（降级为全表扫描清理）。
     */
    void SetRankBlobIndex(MmcRankBlobIndex *rankBlobIndex)
    {
        rankBlobIndex_ = rankBlobIndex;
    }

    /**
     * @brief 记录 key（own copy）。断链 drain 清理需凭 key 收尾容器删除与 FinalizeBlobs。
     * 容器以 string_view 指向本串，故只允许在入容器前设置一次：二次赋值会释放/改写原缓冲，
     * 让容器内已存视图悬空，这里直接拒绝并告警。
     */
    void SetKey(const std::string &key)
    {
        if (!key_.empty()) {
            MMC_LOG_ERROR("SetKey rejected: key already set, existing:" << key_ << ", incoming:" << key);
            return;
        }
        key_ = key;
    }

    const std::string &Key() const
    {
        return key_;
    }

    inline std::mutex &Mutex()
    {
        return mutex_;
    }

    // P7: 等待本 key 满足给定条件（默认等待出现任一 READABLE blob）
    template<typename Rep, typename Period, typename Predicate>
    bool WaitUntil(std::unique_lock<std::mutex> &guard, const std::chrono::duration<Rep, Period> &timeout,
                   Predicate pred)
    {
        return cv_.wait_for(guard, timeout, pred);
    }

    // P7: 通知本 key 的等待者（回温完成、状态 READABLE 等）
    void NotifyReadable()
    {
        cv_.notify_all();
    }

    friend std::ostream &operator<<(std::ostream &os, const MmcMemObjMeta &obj)
    {
        os << "MmcMemObjMeta{numBlobs=" << static_cast<int>(obj.numBlobs_) << ",size=" << obj.size_
           << ",priority=" << static_cast<int>(obj.priority_) << ",prot=" << obj.prot_ << "}";

        for (const auto &blob : obj.blobs_) {
            os << blob;
        }

        return os;
    }

    friend std::ostream &operator<<(std::ostream &os, const MmcRef<MmcMemObjMeta> &obj)
    {
        return os << *obj.Get();
    }

private:
    Result RemoveBlobs(const MmcBlobFilterPtr &filter = nullptr, bool revert = false);

private:
    /* make sure the size of this class is 64 bytes */
    std::string sessionId_;
    uint16_t prot_{0};                        /* prot of the mem object, i.e. accessibility */
    uint8_t priority_{0};                     /* priority of the memory object, used for eviction */
    uint8_t numBlobs_{0};                     /* number of blob that the memory object, i.e. replica count */
    std::atomic<bool> keepSsdOnEvict_{false}; /* 淘汰时仅释放内存层，保留 SSD 副本（LAZY|KEEP_SSD） */
    std::list<MmcMemBlobPtr> blobs_;          /* 24 bytes */
    uint64_t size_{0};                        /* byteSize of each blob */
    std::mutex mutex_;                        /* must lock before read/write this meta */
    mutable std::condition_variable cv_;      /* key-level: 回温/状态变化时唤醒等待中的并发 Get() */
    /* rankBlobIndex_/key_ 为 (rank, media) 反向索引引入的附加字段：
     * key_ 为容器 key 的自有拷贝——断链 drain 清理在 blob 摘除后才收尾容器删除，
     * 且并发场景下不能依赖容器节点内 key 的生命周期 */
    MmcRankBlobIndex *rankBlobIndex_{nullptr}; /* not owned; injected by MmcMetaManager at creation */
    std::string key_;                          /* own copy of container key, for index-based cleanup */
};

using MmcMemObjMetaPtr = MmcRef<MmcMemObjMeta>;

struct BackupReadLease {
    std::string key;
    MmcMemObjMetaPtr object;
    uint32_t sequence{0};
};

inline uint16_t MmcMemObjMeta::Prot()
{
    return prot_;
}

inline uint8_t MmcMemObjMeta::Priority()
{
    return priority_;
}

inline void MmcMemObjMeta::SetKeepSsdOnEvict(bool keepSsdOnEvict)
{
    keepSsdOnEvict_.store(keepSsdOnEvict, std::memory_order_relaxed);
}

inline bool MmcMemObjMeta::KeepSsdOnEvict() const
{
    return keepSsdOnEvict_.load(std::memory_order_relaxed);
}

inline uint16_t MmcMemObjMeta::NumBlobs()
{
    return numBlobs_;
}

inline uint64_t MmcMemObjMeta::Size()
{
    return size_;
}

} // namespace mmc
} // namespace ock

#endif // MEM_FABRIC_MMC_MEM_OBJ_META_H
