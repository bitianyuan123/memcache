# Session 亲和分配设计文档

**作者 (Authors)** @yyang728<br>
**创建日期 (Created)** 2026-12-05<br>
**更新日期 (Updated)** 2026-12-05<br>
**状态 (Status)** 已在 `master_session` 实现，本文对应提交 `6f34e8d6`<br>
**相关 Issue/PR** [RFC #430](https://gitcode.com/Ascend/memcache/issues/430) · [MemCache PR #740](https://gitcode.com/Ascend/memcache/pull/740)

***

## 1. 概述

### 1.1 简介

Session 亲和将同一会话的 KV block 优先写入同一 backend，再将这些 block 分散到该 backend 的多个 rank。backend ID 标识节点，rank 标识实际提供内存的 LocalService。上层用 Session ID 标识跨轮次的会话，用 request ID 标识单次请求。各轮请求可以由不同的写入方发起，只需为同一会话传递稳定的 Session ID。

### 1.2 动机

MemCache 按 key 分配空间，vLLM-Ascend 按连续前缀复用 KV block。随机分配时，多个会话都可能在同一节点上存有靠前的 block。该节点故障后，即使后续 block 仍可读，这些会话可复用的前缀也会缩短。将同一会话优先放在同一节点，可以让其他节点承载的会话保留完整前缀。

### 1.3 目标

- 在单副本、拓扑稳定且容量充足时，即使 request ID 或写入方改变，同一 Session 的新 block 仍落在同一 backend。不同 Session 在节点间分布，同一节点内的各 rank 共同承载写入。
- 首选 rank 或节点容量不足时，继续利用池内其他可分配空间。
- 对仅保存在 shared SSD 上的对象，支持仅凭 key 发起回温，并恢复按 Session 选点的能力。省略 Session 的调用方可以继续使用原分配策略。

## 2. 用例分析（需求分析）

| 用例 | 条件 | 预期行为 |
| --- | --- | --- |
| 跨轮次写入 | 同一 Session 的两个请求分别写入新 key，首选节点有空间 | 两个 key 落在同一 backend，可以落到不同 rank |
| 混合批量写入 | 同一批 key 含多个 Session，也含空 Session | 逐 key 应用对应策略，空 Session 的 key 沿用原分配逻辑 |
| 节点内、节点间回退 | 首选 rank 或整个首选 backend 放不下当前 block | 优先尝试同 backend 的其他 rank，再按节点顺序回退 |
| shared SSD 回温 | 最后一个内存副本已淘汰，调用方只知道 key | 取回对象大小和 Session ID，按当前拓扑分配 DRAM，读回原值 |

## 3. 方案设计

### 3.1 总体方案

LocalService 注册可分配的内存及其 backend ID。vLLM-Ascend 连接器把 block 所属的 Session 随写入请求传给 MemCache 客户端。MetaService 负责选节点和分配 rank，客户端拿到目标 rank 和全局虚拟地址（GVA）后，通过 MemFabric 写入数据，再向 MetaService 上报结果。对象仍按 key 查询和删除。

#### 3.1.1 PUT 写入时序

下图以单副本、首次写入一个 key 为例。假设 Session 的节点顺序为 A、B，A 包含 rank 0 和 1，B 包含 rank 2 和 3。图中的 rank 顺序是本次随机打乱的一种结果。

```mermaid
sequenceDiagram
    participant V as vLLM-Ascend 连接器
    participant C as MemCache 客户端
    participant M as MetaService
    participant A as 全局分配器（Meta 内）
    participant D as MemFabric 数据面

    V->>C: PUT（key、value、Session ID）
    C->>M: Alloc（key、大小、Session ID）
    M->>M: 读取当前介质的 backend 拓扑
    M->>M: 用 Session ID 计算各 backend 的 HRW 得分<br/>本次节点顺序为 A、B
    M->>M: 随机打乱 A 内的 rank<br/>本次顺序为 1、0
    M->>A: 按顺序尝试 rank 1、0
    alt A 有可分配的 rank
        A-->>M: 返回首个成功的 rank 和 GVA
    else A 的两个 rank 均放不下
        A-->>M: 本轮候选无法完成分配
        M->>M: 回退到 B，随机打乱 B 的 rank
        M->>A: 将 B 的 rank 追加到候选序列并重试
        A-->>M: 返回目标 rank 和 GVA，或分配失败
    end
    alt 已分配
        M-->>C: 返回目标 blob 描述（rank、GVA）
        C->>D: 将 value 写入目标 GVA
        D-->>C: 返回拷贝结果
        C->>M: 上报 WRITE_OK 或 WRITE_FAIL
        M-->>C: 确认状态更新结果
        C-->>V: 返回 PUT 结果
    else 分配最终失败
        M-->>C: 返回分配错误
        C-->>V: 返回 PUT 失败
    end
```

同一 Session 的下一个 key 在拓扑不变时仍先尝试 A，但会重新打乱 A 内的 rank。因此，连续两次 PUT 可以分别落在 A 的 rank 1 和 rank 0。

### 3.2 技术选型

| 分配策略 | 决定节点的输入 | 多轮对话中的放置行为 |
| --- | --- | --- |
| 随机打散（`random`） | 每次分配的随机选择 | 同一会话的各 block 可分布于多个节点 |
| 节点亲和（`local_first`） | 写入方所在节点及节点分布表 | 写入方按分布表选择目标 backend，同一会话的后续请求可能选中其他节点 |
| Session 亲和 | Session ID、当前介质的候选 backend ID | 同一会话可由任意写入方重算相同节点顺序，回温也能复用此规则 |

### 3.3 功能与性能设计

#### 3.3.1 拓扑与分配算法

每个 LocalService 注册时上报全局 rank 和 backend ID。同一节点的各 rank 应上报相同 ID，不同节点应使用不同 ID。LocalService 优先使用显式配置的 `ock.mmc.local_service.backend_id`，其次读取环境变量 `MMC_LOCAL_SERVICE_BACKEND_ID`，最后尝试使用本机 IP。MetaService 在注册、注销时更新拓扑，按内存介质生成只读的 `backend ID → rank 列表` 快照。分离元数据模式下，已注册存储 rank 时，候选集合只包含具备相应内存介质的存储 rank。

MetaService 使用最高随机权重哈希（HRW，也称 Rendezvous Hashing）对候选 backend 排序。每个节点的得分只依赖 Session ID 和该节点的 backend ID，与写入请求来自哪个 rank 无关。

```text
输入字节串 = Session ID 字节长度的十进制表示 + ":" + Session ID + backend ID
节点得分   = XXH3_64bits(输入字节串)
```

1. **确定节点顺序。** 按 64 位得分从高到低排列，得分相同时按 backend ID 的无符号字节序升序排列。各节点独立计分，节点退出后，剩余节点之间的相对顺序保持稳定。
2. **在首选节点内分配。** 对该节点的候选 rank 随机打乱，依次尝试。一个 rank 无法容纳当前 block 时，继续尝试同节点的其他可分配 rank。每个 key 独立打乱，因此同一 Session 可以在一个节点内利用多个 rank 的容量。
3. **按节点回退。** 首选节点无法满足分配时，按 HRW 顺序逐个加入后续节点并尝试分配，仅在用到该节点时才打乱其 rank。正在 drain 的 rank 会被跳过。候选耗尽后向调用方返回分配失败。

批量分配共用一份拓扑快照，按介质和 Session ID 分组。若目标介质有 B 个候选 backend，每组只计算 B 个哈希并排序一次，各 key 复用该顺序并独立选择 rank。MetaService 无需维护跨请求的 Session 到节点映射表。

#### 3.3.2 SSD 元数据与重建

启用 LocalService 存储后，MemCache 根据 UBS-IO 初始化上报的 UnderFS 类型识别 SSD 元数据模式。两种模式都支持在首次写入时按 Session 选点，区别在于内存副本淘汰后，系统如何找到数据并决定回温位置。

| 对象生命周期 | 聚合元数据（`local`） | 分离元数据（`shared`） |
| --- | --- | --- |
| 写入内存 | 请求中的 Session ID 用于选点。MetaService 对象和 LocalService 备份中的 Session 字符串留空，保留成员本身的固定空间。 | MetaService 为带 Session 的对象保存 ID，并随内存副本元数据向 LocalService 备份。 |
| 刷盘并淘汰最后一个内存副本 | MemCache 保留 SSD 副本描述及所属 rank。LocalService 保存描述，UBS-IO 的本地文件无需记录 Session。 | MemCache 移除内存中的对象元数据。UBS-IO 将 Session 和 value 发布到同一个共享文件，文件可由多个存储 rank 访问。 |
| SSD 回温到 DRAM | 取 SSD 描述中的 rank，在该 rank 分配 DRAM 并读回数据，无需查询 Session。 | 按 key 向 UBS-IO 查询对象大小和 Session。对于非空 Session，按当前 DRAM 拓扑重新计算节点顺序，再从共享文件读回数据。 |
| 重建 | LocalService 向 MetaService 上报备份的副本描述，Session 列表为空。 | LocalService 重连时，将本地备份中的 key、内存副本描述和对应的 Session ID 发给 MetaService。整套服务冷启动后，共享目录中的 SSD-only 对象按 key 查询，可直接预取。 |

#### 3.3.3 shared 文件格式

Session ID 随 UBS-IO 写缓存（WCache）中的数据一起流转。查询命中 WCache 时，可直接从缓存条目取得 Session。使用 BDM 盘持久化 WCache 元数据时，Session 也随条目持久化和恢复。对象淘汰至共享文件系统后，文件尾承担这项职责。

shared v1 使用固定的 142 字节文件尾。按 key 即可定位共享文件，尾部保存恢复亲和所需的 Session ID，免去对文件系统扩展属性的依赖。

| 字段（按文件顺序） | 长度 | 内容 |
| --- | ---: | --- |
| value | 对象实际大小 | KV 数据 |
| Session 槽位 | 128 字节 | Session ID 的原始字节，其余位置补零 |
| magic | 5 字节 | ASCII 字符串 `UBSF1` |
| value 长度 | 8 字节 | 小端无符号整数 |
| Session 长度 | 1 字节 | 有效长度 0～128，0 表示未提供 Session |

写入时，UBS-IO 把 value 与尾部作为两段缓冲区，用 `pwritev` 一起提交给临时文件，再发布到最终路径。尾部的构造只需要拷贝 Session。对于只需要大小的文件查询，通过文件长度减去 142 即可得到 value 长度。回温需要 Session 时，按固定偏移读取尾部，并校验 magic、长度及 Session 内容。这条路径无需读取整个 value 来做分配决策。

#### 3.3.4 查询与回温时序

- **普通查询。** `get_key_info` 和 `batch_get_key_info` 使用 `flag=0` 查询 shared 上的 SSD-only 对象时，只请求大小。命中后返回可读 SSD 描述，GVA 为 0，rank 表示执行本次存储查询的节点。该 rank 不能用于判定 Session 的 DRAM 落点。
- **回温。** 显式调用 `prefetch(keys)`，或使用触发预取的 layer-wise 查询时，分离模式可从文件恢复 Session。候选 backend 集合稳定且首选节点仍有容量时，原先位于首选节点的对象会回到该 backend。节点内 rank 会重新选择。首写曾因容量不足而回退的对象，本次也按当前可用容量重新选点。

下图以只剩 shared 文件的 key 为例。负责查询文件的存储 rank 和最终承载 DRAM 副本的 rank 可以不同。

```mermaid
sequenceDiagram
    participant C as MemCache 客户端
    participant M as MetaService
    participant S as 执行 stat 的 LocalService
    participant D as 目标 DRAM 所在 LocalService
    participant F as UBS-IO 共享文件系统
    C->>M: prefetch(keys)
    M->>S: 批量查询大小和 Session ID
    S->>F: 读取 shared 文件尾
    F-->>S: 对象大小、Session ID
    S-->>M: 逐 key 返回查询结果
    M->>M: 计算 backend 顺序并分配 DRAM
    M->>D: 将指定 key 读入已分配的 DRAM
    D->>F: 按 key 读取 value
    F-->>D: KV 数据
    D-->>M: 复制完成
    M-->>C: 返回预取结果
```

### 3.4 配置与调用接口

部署时用 `ock.mmc.local_service.backend_id` 标识节点。写入时由每个 key 的 Session ID 触发亲和选点，因此可以在 `ock.mmc.alloc_strategy = random` 的集群中逐请求启用。

Python 和 C++ 调用方通过 `ReplicateConfig.sessionIds` 逐 key 传入 Session ID。单 key 写入传一项，批量写入按 key 顺序传入等长列表。每项最多 128 字节，内容中不能包含 NUL。以下示例在已初始化的 `store` 上将前两个 block 关联到同一会话，第三个使用原分配策略。

```python
from memcache_hybrid import ReplicateConfig

config = ReplicateConfig()
config.sessionIds = ["chat-42", "chat-42", ""]
ret = store.put_batch(["block-a", "block-b", "block-c"], [b"a", b"b", b"c"], config)
```

非空 Session 对应的 key 优先使用 Session 亲和，包括调用方同时指定 `preferredLocalServiceIDs` 的情况。空字符串让该 key 沿用原有选点逻辑。省略 `sessionIds` 或传空列表时，整批沿用原策略，因此旧版上层可以继续使用原调用方式。C 接口通过 `mmc_put_options.sessionIds` 和 `sessionIdCount` 表达相同语义。[Python API](../../memcache_python_api.md) · [C++ API](../../memcache_c++_api.md) · [C API](../../memcache_c_api.md)

### 3.5 DFX 设计

#### 3.5.1 可靠性与故障恢复

- **单个 rank 或整个 backend 下线。** MetaService 清理故障 rank 并更新对应介质的拓扑。同一 backend 仍有可分配的 rank 时，新 block 仍优先落在该节点。该 backend 的全部候选 rank 都被摘除后，以它为首选的 Session 转向 HRW 顺序中的下一节点，其余 backend 的相对顺序保持稳定。对于已经写入且仅存于故障节点内存的单副本 block，上层需要重新计算缺失前缀。有可访问的 SSD 副本时，可从 SSD 读回。
- **分配与写入失败。** 同一轮分配若未凑齐请求的副本数，分配器释放本轮已申请的 blob，再按节点顺序扩大候选范围。最终分配失败时，客户端收到错误。PUT 拷贝成功并上报 `MMC_WRITE_OK` 后，副本才转为可读。MetaService 收到 `MMC_WRITE_FAIL` 时按 key 执行清理，避免读到部分写入的数据。
- **MetaService 重启。** 聚合模式根据 LocalService 上报的 SSD 副本描述恢复对象所在的 rank。分离模式下，如果 LocalService 仍在运行，它会在重连时把本地备份的内存副本描述和对应的 Session ID 发给 MetaService。MetaService 据此恢复每个 key 的内存位置和所属 Session。仅保存在 shared 文件中的对象，回温时按 key 从文件尾读取 Session ID。

#### 3.5.2 可观测性与可测试性

测试端记录每个 Session 对应的 key，并给各节点配置可区分的 backend ID。在容量充足且未触发淘汰时，通过 `get_all_keys` 枚举 key，再用 `batch_query_keys?keys=...` 查询可读 DRAM 副本的 rank。MetaService 的 DEBUG 日志 `Session topology mapping` 提供 rank 到 backend 的映射。按 Session 汇总这些 backend，即可检查跨轮次写入是否集中于同一节点，并看到节点内各 rank 的实际分布。

验证 shared 回温时，先记录写入后的 DRAM 落点，再驱逐测试 key。用 `batch_get_key_info(keys, flag=0)` 确认只剩 SSD 描述，随后只传 key 调用 `prefetch`。再次查询 DRAM rank 并映射到 backend，逐 key 对比驱逐前后的 backend，同时读回原值校验内容。[REST 查询接口](../../memcache_restful_api.md)

## 4. 实现状态与验证结果

### 4.1 A3 2P2D 单节点故障

测试采用 A3 2P2D 部署（2 个 Prefill 节点、2 个 Decode 节点），每个节点 4 个 rank，模型为 Qwen3-4B，每个 KV block 包含 128 个 token。随机策略按 key 打散，`local_first` 根据写入方和节点分布表选点，Session 亲和根据会话标识选点。三组均在跑测的同一时点终止 Decode 节点 D0，故障后持续采样 180 秒。表中箭头左、右分别为故障前、故障后。

| 指标 | 随机打散 | `local_first` | Session 亲和 |
| --- | ---: | ---: | ---: |
| 外部命中率 | 97.75% → 33.00% | 97.75% → 85.98% | 97.75% → 82.93% |
| TTFT P50（ms） | 421.59 → 477.32 | 430.35 → 447.10 | 411.08 → 429.54 |
| TTFT P95（ms） | 496.08 → 2,398.63 | 508.22 → 2,134.32 | 486.35 → 1,669.02 |
| TTFT P99（ms） | 1,436.86 → 3,166.95 | 1,375.95 → 2,712.11 | 1,503.83 → 2,350.06 |
| 输出吞吐（token/s） | 262.93 → 250.69 | 262.10 → 250.38 | 263.26 → 250.50 |
| 成功请求吞吐（req/s） | 2.908 → 2.794 | 2.898 → 2.791 | 2.911 → 2.792 |
| 成功请求 / 发送请求 | 540/540 → 540/540 | 540/540 → 540/540 | 540/540 → 540/540 |

故障后，Session 亲和的外部命中率比随机打散高 **49.93 个百分点**。首 token 时延（TTFT）的 P95 和 P99 分别降低 **729.61 ms（30.42%）** 和 **816.89 ms（25.79%）**。同一窗口内，`local_first` 的外部命中率最高（85.98%），Session 亲和的 P95 和 P99 最低。三组故障后输出吞吐均在 250.38～250.69 token/s，均完成 540/540 个请求。

### 4.2 20,000 个 Session 的节点与 rank 分布

部署 4 个 backend，每个 backend 8 个 rank。20,000 个 Session 各分配 32 个大小为 4 KiB 的 block，共 640,000 次分配。若负载均匀，每个节点的期望值为 5,000 个 Session、160,000 个 block，每个 rank 的期望值为 20,000 个 block。

| 节点（全局 rank） | Session 数 | Session 占比 | block 数 | 节点内 8 个 rank 的 block 数（按 rank 升序） |
| --- | ---: | ---: | ---: | --- |
| backend-0（0～7） | 5,096 | 25.48% | 163,072 | 20,188、20,391、20,452、20,296、20,514、20,359、20,499、20,373 |
| backend-1（8～15） | 4,975 | 24.88% | 159,200 | 19,870、19,752、20,153、19,909、19,896、19,829、20,066、19,725 |
| backend-2（16～23） | 4,966 | 24.83% | 158,912 | 20,153、19,865、19,816、19,882、19,758、19,660、19,911、19,867 |
| backend-3（24～31） | 4,963 | 24.82% | 158,816 | 19,837、19,815、19,916、19,932、19,806、19,995、19,818、19,697 |

四个节点各承载 24.82%～25.48% 的 Session，各节点的 block 数均等于该节点 Session 数乘以 32。32 个 rank 的实际分配量介于 19,660 和 20,514 个 block 之间，相对每 rank 20,000 个的期望值，偏差为 −1.70%～+2.57%。本次各 Session 写入的 block 数量和大小相同。实际业务中，长会话或 block 大小差异也会影响节点的字节占用。

## 5. 缺点和风险

- **容量回退会扩大故障影响面。** 当首选 backend 放不下新 block 时，该 Session 后续可能跨节点写入。首选节点恢复容量后，新 key 可以再次写回该节点，已经写入的 block 会保留在原位置。
- **节点标识决定亲和边界。** 如果两台物理机使用相同的 backend ID，它们的 rank 会被合并为一个候选节点。节点重启后更改 backend ID 也可能改变同一 Session 的首选节点。
- **长会话可能形成局部热点。** HRW 按 Session 计算节点顺序，单个长会话会持续占用首选节点的容量。故障发生时，该节点承载的会话仍可能需要重新计算缺失的前缀。

## 6. 未解决问题

本次故障试验记录了整体外部命中率、TTFT 和吞吐。要量化一次 D 节点故障具体影响了多少会话，还需要按 Session 记录故障前后的可命中前缀长度，并与故障前的 block 落点关联。

## 附录

| 关键代码入口 | 职责 |
| --- | --- |
| `MmcClientDefault::DoPut` | 携带 Session 申请目标 blob，写入数据并上报状态 |
| `BuildAffinityOrder` | 对候选 backend 计算 HRW 得分并排序 |
| `MmcMetaService::FillSessionAffinityOptions` | 展开节点对应的 rank 列表，记录节点边界，打乱首选节点的 rank |
| `MmcMetaManager::AllocWithNodeFallback` | 容量回退时打乱下一节点的 rank 并扩展候选序列 |
| `MmcLocalityStrategy::AssignByRankOrder` | 依次尝试候选 rank，跳过排除项并分配 blob |
| `MmcMetaManager::PrepareBatchRewarmBlob` | 在分离模式下为 SSD-only 对象分配回温目标，按实际 DRAM rank 组织读回 |
