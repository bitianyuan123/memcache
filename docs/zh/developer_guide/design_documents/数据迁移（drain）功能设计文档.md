# 数据迁移（drain）功能设计文档

**作者 (Authors):** @huawei_zixiqu<br>
**创建日期 (Created):** 2026-11-07<br>
**更新日期 (Updated):** 2026-11-24

***

# 1. 概述

## 1.1 简介

集群缩容、节点下电和硬件维保前，可提交 Drain 任务，将指定 `node_label` 的 HBM/DRAM 副本迁往其他 rank。提交后通过任务 ID 查询进度、结果或请求取消。源 rank 冻结后，已有可读副本仍可服务读取，新分配会避开这些 rank。

## 1.2 动机

直接卸载节点会移除节点上的缓存副本。Drain 让运维可以先迁移副本、查看剩余量，再决定何时下线。目标空间不足或并发删除等情况可能留下未迁移的数据，任务统计用于区分这些结果。

## 1.3 范围

Drain 通过 HTTP 管理接口执行。Meta 进程在内存中记录任务及统计。任务持久化、主备接管、迁移限速、批量 RPC、SSD 副本迁移与 Python Drain API 均留待后续实现。

# 2. 用例分析

| 用例 | 期望行为 |
| --- | --- |
| 指定源节点 | 按 `node_label` 精确匹配已注册的 rank。同一个标签可覆盖多个 rank |
| 指定目标节点 | 多个目标标签取 rank 并集。缺省、`null` 或空数组时自动选择 |
| 分配隔离 | 新分配避开 draining rank。强制在 draining rank 上分配时直接失败 |
| 提交和查询 | 提交立即返回 `drain_id`。查询可读取任务状态、搬迁进度和最终统计 |
| 取消 | 迁移线程在领取下一个 Blob 前检查取消标志，已完成的搬迁保留 |
| rank 注销 | 完整注销后清除冻结标记，包括 0G writer。复用同一个 rank 号的新进程可正常分配 |

# 3. 总体设计

## 3.1 模块与调用链

```text
POST /api/v1/drain_jobs → MmcHttpServer → MmcRestApiFacade::DrainJob
  → 精确解析源和目标标签 → MmcMetaMgrProxy::SubmitDrain
  → MmcMetaManager 登记任务 → Meta 通用线程池执行 Drain 协调任务
  → 独立 drain_pool 搬迁 Blob → 汇总任务状态和统计

GET /api/v1/drain_jobs/query → MmcRestApiFacade::QueryDrainJob → 查询任务统计和 draining ranks
POST /api/v1/drain_jobs/cancel → MmcRestApiFacade::CancelDrainJob → 设置任务的取消标志
```

`MmcMetaService` 处理 LocalService 注册和介质挂卸载，经 proxy 调用 manager。节点标签、backend ID、角色、介质和 SSD 能力统一登记在 manager 的 `MmcRankInfo`。manager 在元数据变更处发布 kv_event，并维护节点亲和分配所需的 rank 和 backend 索引。

## 3.2 关键数据结构

| 数据结构 | 用途 |
| --- | --- |
| `MmcRankInfo` | 保存 rank、节点标签、backend ID、角色、介质和 SSD 能力 |
| `MmcGlobalAllocator::drainingRanks_` | rank 级冻结集合，供分配和迁移选目标时检查 |
| `MmcDrainStats` | 保存任务 ID、取消标志、状态、计划数量、搬迁进度和最终统计 |
| `DrainBlobTask` | 每项对应一个待迁源 Blob，包含 key、源位置、大小和归属 key 的索引 |

## 3.3 draining 状态的生命周期

| 阶段 | 行为 |
| --- | --- |
| 进入 | 后台协调任务调用 `TryStartDraining`，一次领取尚未冻结的源 rank。相同 rank 只能被一个任务领取 |
| 维持 | 已冻结的 rank 在任务正常结束、失败或取消后仍保持 draining |
| 退出 | 整个 rank 注销时，`UnregisterRank` 调用 `StopDraining`。部分介质卸载时仍保持冻结，0G writer 注销也会清理 |

如果任务在领取源 rank 前已看到取消标志，直接以 `cancelled` 结束。若要让已冻结的节点重新提供分配，需要先注销整个 rank，再重新注册。

# 4. 详细设计

## 4.1 分配隔离

`MmcGlobalAllocator::Alloc` 将 draining rank 加入排除集合。`ALLOC_FORCE_BY_RANK` 指向 draining rank 时直接拒绝，`ALLOC_LOCAL_FIRST` 回退到随机分配时也重新应用排除集合。迁移的目标分配同样走这个入口。

## 4.2 淘汰与本地元数据备份

| 路径 | 实现 |
| --- | --- |
| 水位/LRU 淘汰 | 按 LRU 顺序淘汰，包括全部可读副本都位于 draining rank 的 key。有活跃租约时跳过该 key |
| 碎片强制淘汰 | 从碎片 rank 列表剔除 draining rank |
| 定时碎片整理 | 跳过 draining rank |
| LocalService 元数据备份 | manager 对源 rank 调用 `DrainRank`，清理待发备份队列并等待在途任务。该备份用于 LocalService 重连后重建元数据 |

快照中的源副本若被水位淘汰或被客户端删除，Drain 在迁移时发现源副本已消失，会将该 Blob 记为 `skipped`。SSD 用作 DRAM 的扩展缓存层。

## 4.3 `MmcMetaManager::Drain` 执行流程

1. 检查取消和源、目标 rank 列表。若同一任务的源与目标重合，后台任务以 `failed` 结束。
2. 原子领取源 rank 并冻结其分配及元数据备份。已被冻结的源 rank 会跳过，若全部已冻结则以 `done` 结束，统计为零。冻结后检查水位，必要时触发异步淘汰。
3. 通过 `IterateIf` 收集命中源 rank 的 key。逐 key 加锁读取副本，为每个源 HBM/DRAM Blob 生成一个迁移任务。
4. 按 HBM、DRAM 分别从已挂载的 rank 选目标，排除源 rank 和正在 draining 的 rank。显式指定目标时再与目标列表取交集。
5. 向独立线程池提交 worker，循环领取 Blob 任务。每个 worker 从候选中随机选目标，发现目标已进入 draining 就从自己的候选中移除并重选。排除已冻结的目标不消耗容量重试次数；该介质的目标全部冻结时，对应任务计为失败。`MMC_NOT_ENOUGH_MEMORY`（`-3016`）每个 Blob 每轮至多尝试 10 次（含首次），只有一个候选时也会重试。其他错误结束当前 Blob 的尝试。
6. 每轮 worker 退出后，按介质汇总 OOM 的 Blob 字节数，以其 105%（向上取整到字节）作为本轮释放目标。在目标 rank 和当前 draining rank 上按全局 LRU 顺序淘汰冷副本，跳过范围外或有活跃租约的副本。累计释放字节达到目标或候选耗尽后，仅重试 OOM 的 Blob，源副本已被淘汰时计为跳过。该介质释放量为零，或等待其他淘汰超过 1 秒时，再尝试最后一轮迁移。
7. 汇总 key 级结果。正常遍历结束为 `done`，其中可以有个别 key 失败或 OOM。取消生效时为 `cancelled`，已搬迁的数据保留。

`max_concurrency` 缺省为 8，小于 1 按 1 处理。单个 job 的 worker 数量上限为请求并发度、待迁 Blob 数、线程池大小三者的最小值。所有 job 共享 16 个迁移线程。Meta 正常停止时先停止接收提交并请求取消未结束的任务，再等待协调任务和迁移 worker 退出后销毁线程池。

## 4.4 与并行 `IterateIf` 的配合

注入 shard 线程池时，`MmcMetaContainerShardedLRU::IterateIf` 按 shard 并行执行只读谓词，每个 shard 写入自己的结果，完成后统一合并。碎片整理复用这一路径，先并行筛选，再串行构建索引。

## 4.5 迁移单个副本

`MoveBlob` 查找可读源副本，在同介质的目标 rank 上分配空间，再向目标 LocalService 发送 `CopyBlob` RPC。目标副本注册为可读后才摘除并释放源副本，随后发布 kv_event。分配或拷贝失败时保留源副本供后续处理。Drain 同介质换 rank 时传入 `updateLru=false`，保留 key 的 LRU 位置。

# 5. 接口契约

完整字段、示例和 HTTP 返回码见 [REST 接口文档](../../memcache_restful_api.md) 第 18–20 节。

## 5.1 提交

`POST /api/v1/drain_jobs`。最简请求体为 `{"node_label":"node-a"}`。标签按 UTF-8 编码最多 63 字节，禁止 NUL，按注册标签精确匹配。未知源标签、所有显式目标标签均未匹配、参数非法均返回 HTTP 400。提交成功返回 `status=submitted`、`drain_id`、`src_ranks` 和 `dst_ranks`。

## 5.2 查询

`GET /api/v1/drain_jobs/query?drain_id=<uuid>` 返回单个任务的平铺统计。省略 `drain_id` 时返回 `drains`、`draining_ranks` 和冻结 rank 数量 `count`。未知任务返回 HTTP 404。任务在排队和执行中均为 `submitted`，终态包括 `done`、`failed` 和 `cancelled`。

## 5.3 取消

`POST /api/v1/drain_jobs/cancel`，请求体为 `{"drain_id":"<uuid>"}`。收到 `cancelling` 后继续查询任务终态。worker 在 Blob 边界检查取消标志，在途 RPC 仍需返回。已经冻结的源 rank 保持 draining。未知任务返回 HTTP 404，已结束任务返回 HTTP 409。

# 6. 异常与边界

| 场景 | 行为 |
| --- | --- |
| 源副本在构建任务或迁移时消失 | 计入 `skipped_keys` |
| 某介质没有可用目标 | 对应 key 计入 `failed_keys`。流程正常跑完时任务状态仍为 `done` |
| 目标空间不足 | 重试耗尽计入 `oom_keys`。副本仍可能留在源 rank，`done` 仅表示任务跑完 |
| 部分目标标签无匹配 | 跳过未匹配的标签，使用其余有效目标。全部无匹配返回 HTTP 400 |
| 两个 job 共享源 rank | 每个 rank 只由先领取的 job 迁移 |
| 两个 job 共享目标 rank | 竞争同一目标容量和全局迁移线程池 |
| SSD 副本 | Drain 只迁 HBM/DRAM 副本。只有 SSD 副本的 key 不计入计划迁移 |
| SSD 回温 | 原地 SSD 回温路径若强制分配到 draining rank，会在分配阶段失败。SSD 元数据分离路径由 allocator 选择 DRAM rank，可以使用其他可用 rank |

# 7. 可维测

提交日志记录源标签、源和目标 rank 数量及请求并发度。迁移开始后记录快照 key 和 Blob 数，结束时记录迁移结果。目标分配空间不足时，单 Blob 重试记录 WARN。每轮 INFO 记录任务 ID、轮次、迁移成功和 OOM 的 Blob 数、OOM 字节数、淘汰 key 数和实际释放的分配字节数。查询统计将耗尽的 key 计入 `oom_keys`。

`total_keys` 和 `total_blobs` 在计划完成后确定，`moved_blobs`、`moved_bytes` 在执行中更新。正常完成或取消后，key 级结果将每个计划 key 计入一类。若取消使任一副本未执行首次迁移或后续 OOM 重试，该 key 计入 `cancelled_keys`，已搬完的 Blob 仍计入搬迁量。其余 key 按 OOM、其他失败、跳过、搬入后被淘汰、成功的顺序归类。按 key 名匹配本次任务已搬成功的 key 和每轮 OOM 重试从容器删除的 key。计划副本均已搬成功、随后被整键淘汰的计入 `evicted_keys`，每个 key 只计一次。仅释放部分副本时，key 仍保留；`moved_blobs` 和 `moved_bytes` 仍包含已经完成的搬运。

# 8. 性能

迁移按单 Blob 调用拷贝 RPC。各 worker 独立领取任务，每个 worker 串行处理自己领取的 Blob。拷贝 RPC 超时为 60 秒。线程池限制全局同时执行的迁移 worker 数。快照开销随元数据规模和命中 key 数变化。

4 MiB Blob 的两机测试中，并发 4 时 25,600 个 Blob 全部迁完，耗时 3.395 秒，成功迁移 100 GiB。显式并发 8 时成功迁移 95.23 GiB、耗时 1.977 秒，其中 1,222 个 key 因目标空间不足未迁完。上述吞吐来自短时压测，实际搬迁量取决于可用空间、源数据量及共享资源负载。

# 9. 测试

| 用例 | 覆盖点 |
| --- | --- |
| `TestMmcGlobalAllocator.DrainExcludesRanksFromAlloc` | 分配排除 draining rank，强制指定 draining rank 分配失败，local-first 回退继续排除 |
| `TestMmcGlobalAllocator.ForceUnmountKeepsRankDraining` | 单介质强制卸载保持 rank 冻结 |
| `MmcMetaServiceHttpTest.DrainFreezeFollowsRankRegistration` | 0G writer 注销清理、同号重入、最后一个介质卸载后解冻 |
| `MmcMetaServiceHttpTest.DrainJob_*` | 请求校验、查询、取消错误分支和异步迁移统计 |
| `TestMmcMetaManager.StopWaitsForCoordinatorsAndIndependentDrainWorkers` | 停止时先取消、等待协调任务，再销毁迁移线程池 |
| `TestMmcMetaContainerShardedLRU.IterateIfParallelMatchesSerial` | 并行遍历与串行结果一致 |
| `TestMmcConfiguration.NodeLabelBoundaries` | 标签的长度边界和非法输入拒绝 |

两机验证覆盖独立部署、共进程部署、标签重合、并发取消和目标空间不足。另用 `world_size=1` 验证 0G writer 注销后，新进程复用 rank 0 时可以正常 PUT/GET。合并版本全量 UT 为 867 通过和 2 跳过，行覆盖率 75.5%，分支覆盖率 45.0%。

# 10. 当前限制

任务记录随 Meta 进程或 manager 生命周期结束而丢失。取消停止迁移工作，已冻结 rank 继续等待注销。迁移范围为 HBM/DRAM。同介质搬迁每个 Blob 使用单独的 RPC，接口提供任务统计和日志。

`BmRegister` 在已有必填字段之后依次编码 `nodeLabel` 和 NDS 文件 slot。slot 为 0 时也编码，表示未设置文件 slot。更新时使用同一版本的 Meta 和 LocalService 并重启。

# 11. 关键代码位置

| 模块 | 文件 |
| --- | --- |
| HTTP 接口 | `src/memcache/csrc/meta_service/mmc_http_server.cpp` 的 `RegisterDrainJobEndpoints` |
| 标签解析、查询与取消 | `src/memcache/csrc/meta_service/mmc_rest_api_facade.cpp` |
| 任务、迁移与 rank 注册 | `src/memcache/csrc/meta_service/mmc_meta_manager.cpp` |
| 分配与冻结 | `src/memcache/csrc/meta_service/mmc_global_allocator.h` |
| rank 断链和介质卸载 | `src/memcache/csrc/meta_service/mmc_meta_service.cpp` |
| 本地元数据异步备份 | `src/memcache/csrc/meta_service/mmc_meta_backup_mgr_default.cpp` |
