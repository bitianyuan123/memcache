# MemCache API

## C接口列表

C语言接口功能齐全，包含metaservice/localservice服务启停接口、客户端初始化和反初始化接口、数据操作接口和日志设置接口。

### 1. 服务启动停止接口

#### mmcs_meta_service_start

```c
mmc_meta_service_t mmcs_meta_service_start(mmc_meta_service_config_t *config);
```

**功能**

启动分布式内存缓存的元数据服务，该服务是全局的。

**参数**

`config`：元数据服务配置信息。

**返回值**

`mmc_meta_service_t`：元数据服务句柄（成功），NULL（失败）。

#### mmcs_meta_service_stop

```c
void mmcs_meta_service_stop(mmc_meta_service_t handle);
```

**功能**

停止分布式内存缓存的元数据服务。

**参数**

`handle`：元数据服务句柄。

#### mmcs_local_service_start

```c
mmc_local_service_t mmcs_local_service_start(mmc_local_service_config_t *config);
```

**功能**

启动分布式内存缓存的本地服务，负责本地内存对象的管理。

**参数**

`config`：本地服务配置信息。

**返回值**

`mmc_local_service_t`：本地服务句柄（成功），NULL（失败）。

#### mmcs_local_service_stop

```c
void mmcs_local_service_stop(mmc_local_service_t handle);
```

**功能**

停止分布式内存缓存的本地服务。

**参数**

`handle`：本地服务句柄。

### 2. SDK初始化和反初始化

#### mmc_setup

```c
int32_t mmc_setup(const local_config *config);
```

**功能**

初始化并校验本地配置，供后续 `mmc_init` 使用。

**参数**

`config`：本地配置（`local_config`）。

`local_config` 中与节点亲和相关的字段：

  - `backend_id`：kv_event 后端标识（如 Pod IP），为空时回退到环境变量 `MMC_LOCAL_SERVICE_BACKEND_ID`。
  - `node_label`：Drain 节点标签，最多 63 字节，以 NUL 结尾。空值回退到 `MMC_LOCAL_SERVICE_NODE_LABEL`。
  - `role`：节点角色，`writer`（P 侧，默认）/ `memory`（D 侧，只做内存）；留空表示不覆盖配置层取值（配置项 `ock.mmc.local_service.role` > 环境变量 `MMC_LOCAL_SERVICE_ROLE` > `writer`）。

**返回值**

- `0`：成功
- 其他：失败

#### mmc_init

```c
int32_t mmc_init(const mmc_init_config *config);
```

**功能**

初始化MemCache运行环境（只读客户端和可选local service）。

**参数**

`config`：初始化参数（`mmc_init_config`）。

  - `deviceId`：设备ID。
  - `initBm`：是否初始化本地服务并提供内存（`true` 启用，`false` 只读客户端）。

**返回值**

- `0`：成功
- 其他：失败

#### mmc_uninit

```c
void mmc_uninit(void);
```

**功能**

反初始化MemCache运行环境，释放相关资源。

### 3. 客户端底层初始化和反初始化（兼容接口）

#### mmcc_init

```c
int32_t mmcc_init(mmc_client_config_t *config);
```

**功能**

初始化分布式内存缓存客户端，这是一个单例模式。

**参数**

`config`：客户端配置信息。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_uninit

```c
void mmcc_uninit(void);
```

**功能**

反初始化客户端，释放相关资源。

### 4. 数据操作接口

#### mmcc_register_buffer

```c
int32_t mmcc_register_buffer(uint64_t addr, uint64_t size);
```

**功能**

将指定地址和大小的内存缓冲区注册到BM中，以加速device RDMA操作。

**参数**

- `addr`：要注册的内存缓冲区地址。
- `size`：要注册的内存缓冲区大小。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_unregister_buffer

```c
int32_t mmcc_unregister_buffer(uint64_t addr, uint64_t size);
```

**功能**

从BM中注销指定地址和大小的内存缓冲区。

**参数**

- `addr`：要注销的内存缓冲区地址。
- `size`：要注销的内存缓冲区大小。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_local_service_id

```c
int32_t mmcc_local_service_id(uint32_t *localServiceId);
```

**功能**

获取本地服务的实例ID。

**参数**

`localServiceId`：本地服务的实例ID。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_put

```c
int32_t mmcc_put(const char *key, mmc_buffer *buf, mmc_put_options options, uint32_t flags);
```

**功能**

将指定 key 的数据放入分布式内存缓存中。

**参数**

- `key`：数据的键，长度 <= 256 字节。
- `buf`：要放入的数据缓冲区。
- `options`：放置操作选项。`sessionIdCount` 为 `0` 或 `1`。
- `flags`：可选标志，保留字段。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_get

```c
int32_t mmcc_get(const char *key, mmc_buffer *buf, uint32_t flags);
```

**功能**

从分布式内存缓存中获取指定 key 的数据。

**参数**

- `key`：数据的键，长度 <= 256 字节。
- `buf`：存储获取数据的缓冲区。
- `flags`：可选标志，保留字段。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_query

```c
int32_t mmcc_query(const char *key, mmc_data_info *info, uint32_t flags);
```

**功能**

查询分布式内存缓存中指定 key 的数据信息。

**参数**

- `key`：数据的键，长度 <= 256 字节。
- `info`：存储数据信息的结构体。
- `flags`：可选标志，保留字段。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_remove

```c
int32_t mmcc_remove(const char *key, uint32_t flags);
```

**功能**

从分布式内存缓存中删除指定 key 的对象。

**参数**

- `key`：数据的键，非空且长度 `<= 256` 字节。
- `flags`：删除标志位，默认 `0`，含未知位返回 `MMC_INVALID_PARAM`：
  - `0`（默认）：立即摘除索引，底层内存与已登记 SSD 副本在后台异步释放（有活跃租约时等待释放或超时）。
  - `MMC_REMOVE_FLAG_LAZY`（`1`）：懒删除。标记为优先淘汰（按首次懒删除先后顺序），淘汰前访问会取消标记。
    - 淘汰降级到低层后按普通数据对待；SSD-only key（未置 `KEEP_SSD`）退化为默认删除。
    - `lruType=sharded_lru` 下仅保证同分片内先后顺序，跨分片及候选列表路径不保证全局 FIFO。
  - `MMC_REMOVE_FLAG_KEEP_SSD`（`2`）：仅释放内存层并保留 SSD 副本；无 SSD 副本时退化为默认删除。
  - `MMC_REMOVE_FLAG_LAZY | MMC_REMOVE_FLAG_KEEP_SSD`（`3`）：内存层懒删除，淘汰时保留 SSD 副本；仅 SSD 副本时直接返回成功。

**说明**

- **UBS IO / SSD 删除边界**：仅对 MetaService 已登记的 `MEDIA_SSD` 副本发起异步尽力删除（失败仅告警、不重试）。
  - `metadata_mode=aggregated`：已完成刷盘并回填元数据的 SSD 副本会异步删除；刷盘在途未登记时不触发 UBS IO 删除。
  - `metadata_mode=separated`：MetaService 不登记 SSD 元数据，默认删除与 `KEEP_SSD` 均只清内存层，不删 UBS IO / SSD 数据。
- **本地缓存**：返回 `0` 时清理本进程 GVA 追踪记录（含懒删除成功）。

**返回值**

- `0`：成功（不含后台异步释放与 SSD 删除结果）
- 其他：负错误码（如 `MMC_INVALID_PARAM`、`MMC_UNMATCHED_KEY`）

#### mmcc_exist

```c
int32_t mmcc_exist(const char *key, uint32_t flags);
```

**功能**

判断指定 key 是否存在于分布式内存缓存中。

key 在内存层（HBM/DRAM）存在可读副本，或仅存于 SSD，均判定为存在；元数据存在但无任何可读副本时判定为不存在。key 仅存于 SSD 且预取特性开启时，会异步触发 SSD→DRAM 回温，该动作不影响本接口返回结果。

**参数**

- `key`：数据的键，长度 <= 256 字节。
- `flags`：可选标志，保留字段。

**返回值**

- `MMC_OK`（`0`）：key 存在。
- `MMC_UNMATCHED_KEY`（`-3102`）：key 不存在（正常结果，非错误）。
- 其他：失败，如 `MMC_INVALID_PARAM`（`-3000`，key 为空、超长或指针为空）、`MMC_CLIENT_NOT_INIT`（`-3019`）。

#### mmcc_batch_query

```c
int32_t mmcc_batch_query(const char **keys, size_t keys_count, mmc_data_info *info, uint32_t flags);
```

**功能**

批量查询指定 keys 的 blob 信息。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `info`：输出的键的 Blob 信息。
- `flags`：操作标志。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_batch_add_lease

```c
int32_t mmcc_batch_add_lease(const char **keys, uint32_t keys_count, uint64_t lease_ttl_ms, int32_t *results);
```

**功能**

批量增加多个 key 的读租约，并记录后续 GVA 读取所需的读租约状态。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `lease_ttl_ms`：要增加的租约时间，单位为毫秒；为 `0` 时使用 MetaService 配置的默认租期。
- `results`：每个增加租约操作的结果，`0` 表示成功，其他值表示失败。

**返回值**

- `0`：调用成功，逐 key 结果见 `results`。
- 其他：失败。

#### mmcc_batch_remove_lease

```c
int32_t mmcc_batch_remove_lease(const char **keys, uint32_t keys_count);
```

**功能**

批量移除多个 key 的读租约，并清理当前进程中对应的 GVA 读取状态。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。

**返回值**

- `0`：本地读租约检查通过并已触发移除租约请求发送流程。
- 其他：失败。

#### mmcc_batch_malloc

```c
int32_t mmcc_batch_malloc(const char **keys, uint32_t keys_count, const size_t *sizes,
                          mmc_put_options options, uint64_t lease_ttl_ms, uint64_t *gvas);
```

**功能**

批量为多个 key 申请 GVA blob。该接口仅支持单副本，调用时须将 `options.replicaNum` 设为 `1`。每个 key 只登记并返回第一个内存副本的 GVA 起始地址。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `sizes`：每个 key 对应的 GVA blob 大小。
- `options`：申请 GVA blob 的选项。`sessionIdCount` 为 `0` 或 `keys_count`。
- `lease_ttl_ms`：要增加的租约时间，单位为毫秒；为 `0` 时使用 MetaService 配置的默认租期。
- `gvas`：输出的 GVA 起始地址数组；申请失败时为 `0`，可读 SSD 命中且没有可用内存 GVA 时为 `UINT64_MAX`。
  `0` 和 `UINT64_MAX` 都不能用于拷贝或写完成通知；仅对有效 GVA 执行后续写入。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_batch_copy

```c
int32_t mmcc_batch_copy(const uint64_t *gvas, void **buffers, const size_t *sizes,
                        uint32_t count, int32_t direct, uint32_t flag);
```

**功能**

批量在 GVA 地址和本地 buffer 之间进行数据拷贝。

> [!NOTE] 注意
> 写方向（如 `SMEMB_COPY_L2G`/`SMEMB_COPY_H2G`）只拷贝数据，**不会**将 GVA 对应的 blob 状态翻转为 READABLE；调用方必须再调用 `mmcc_batch_write_finish` 显式通知写完成。

**参数**

- `gvas`：GVA 起始地址数组。
- `buffers`：本地 buffer 地址数组。
- `sizes`：每段 GVA 地址要拷贝的数据大小。
- `count`：GVA 地址段数量。
- `direct`：数据拷贝方向。
- `flag`：拷贝标志位，默认 0。读方向设置 `GET_DATA_FOR_LAYER_WISE` 可跳过 GVA tracker 合法性校验，直接执行 DMA 拷贝。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_batch_write_finish

```c
int32_t mmcc_batch_write_finish(const char **keys, uint32_t keys_count,
                                const int32_t *writeResults, int32_t *outResults);
```

**功能**

显式通知 MetaService 给定 key 的写入已完成。

> [!NOTE] 说明
>
> - 调用方在 `mmcc_batch_copy` 写方向完成后必须调用此接口，MetaService 才会将对应 blob 从 `ALLOCATED` 翻转为 `READABLE`，此后其他进程才能通过 `mmcc_query` / `mmcc_batch_copy` 读方向读到数据。
> - 对于已处于 `READABLE` 的 key，再次调用为幂等并直接返回成功。
> - 对未分配过的 key 返回 `MMC_UNMATCHED_KEY`。

**参数**

- `keys`：已写入完成的键列表，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `writeResults`：与 `keys` 等长的每键写入结果，`0` 表示成功（对应 `MMC_WRITE_OK`，blob 翻为 `READABLE`），非 `0` 表示失败（对应 `MMC_WRITE_FAIL`，MetaService 会移除该 blob）。
- `outResults`：与 `keys` 等长的输出数组，每个元素为 MetaService 对该键的实际更新结果。

**返回值**

- `0`：批量 RPC 调用本身成功。
- 其他：RPC 调用失败（此时 `outResults` 中对应位置为错误码）。

#### mmcc_batch_remove

```c
int32_t mmcc_batch_remove(const char **keys, uint32_t keys_count, int32_t *remove_results, uint32_t flags);
```

**功能**

按顺序批量删除多个键（服务端逐 key 处理，不保证整批原子性）。

**参数**

- `keys`：键数组，不可为 `NULL` 且元素不可为 `NULL`；单键需非空且 `<= 256` 字节。
- `keys_count`：键数量，必须大于 `0`。
- `remove_results`：输出数组（不可为 `NULL`），逐项记录结果（`0` 成功，负错误码失败）。
- `flags`：删除标志位，默认 `0`，含义与 `mmcc_remove` 一致；含未知位时服务端逐 key 返回 `MMC_INVALID_PARAM`：
  - `0`：立即摘除索引，底层内存与已登记 SSD 副本异步释放（有活跃租约时等待释放或超时）。
  - `MMC_REMOVE_FLAG_LAZY`（`1`）：懒删除（优先淘汰，访问取消标记；SSD-only 退化为默认删除；详见 `mmcc_remove`）。
  - `MMC_REMOVE_FLAG_KEEP_SSD`（`2`）：仅释放内存层并保留 SSD 副本；无 SSD 副本时退化为默认删除。
  - `MMC_REMOVE_FLAG_LAZY | MMC_REMOVE_FLAG_KEEP_SSD`（`3`）：内存层懒删除，淘汰时保留 SSD 副本。

**说明**

- **部分非法 key**：空串或超长（`> 256` 字节）key 本地过滤并在 `remove_results` 填 `MMC_INVALID_PARAM`，不影响其他键。
- **SSD 边界**：`aggregated` 仅异步尽力删已登记 SSD 副本（刷盘在途未登记不触发）；`separated` 仅清内存层，不删 UBS IO。
- **本地缓存**：`remove_results[i] == 0` 的键会清理本进程 GVA 追踪记录（含懒删除成功）。

**返回值**

- `0`：入参校验与批量 RPC 调用成功（单键结果需逐项检查 `remove_results`）。
- 负错误码：整批失败（未初始化、`NULL` 指针、`keys_count == 0`、RPC 失败或回包长度不匹配）。

#### mmcc_batch_exist

```c
int32_t mmcc_batch_exist(const char **keys, uint32_t keys_count, int32_t *exist_results, uint32_t flags);
```

**功能**

批量判断多个键是否存在于分布式内存缓存中，存在性判定口径与 `mmcc_exist` 一致。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `exist_results`：输出的存在状态数组，由调用方分配，长度不小于 `keys_count`；每个元素取值如下：
    - `MMC_OK`（`0`）：存在
    - `MMC_UNMATCHED_KEY`（`-3102`）：不存在
    - `MMC_INVALID_PARAM`（`-3000`）：对应键非法（为空或超长）
- `flags`：可选标志，保留字段。

**返回值**

- `MMC_OK`（`0`）：请求处理成功，逐键存在状态见 `exist_results`
- 其他：失败，如 `MMC_INVALID_PARAM`（`-3000`）、`MMC_CLIENT_NOT_INIT`（`-3019`）

#### mmcc_prefetch_keys

```c
int32_t mmcc_prefetch_keys(const char **keys, uint32_t keys_count, uint16_t src_media, uint16_t dst_media,
                           uint32_t flags);
```

**功能**

将指定 keys 从源介质回温到目标介质。当前仅支持 SSD→DRAM，其他 src/dst 组合暂不支持，会返回 `MMC_INVALID_PARAM`。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `src_media`：源介质类型（`MMC_MEDIA_HBM`/`MMC_MEDIA_DRAM`/`MMC_MEDIA_SSD`），默认行为传 `MMC_MEDIA_SSD`，预留参数。
- `dst_media`：目标介质类型，默认行为传 `MMC_MEDIA_DRAM`，预留参数。
- `flags`：预留标志，必须为 `0`。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_evict_keys

```c
int32_t mmcc_evict_keys(const char **keys, uint32_t keys_count, uint16_t src_media, uint16_t dst_media,
                        uint32_t flags);
```

**功能**

将指定 keys 从源介质驱逐到目标介质。当前仅支持 DRAM→SSD，其他 src/dst 组合暂不支持，会返回 `MMC_INVALID_PARAM`。

**参数**

- `keys`：数据键数组，每个键长度 <= 256 字节。
- `keys_count`：键的数量。
- `src_media`：源介质类型（`MMC_MEDIA_HBM`/`MMC_MEDIA_DRAM`/`MMC_MEDIA_SSD`），默认行为传 `MMC_MEDIA_DRAM`，预留参数。
- `dst_media`：目标介质类型，默认行为传 `MMC_MEDIA_SSD`，预留参数。
- `flags`：预留标志，必须为 `0`。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_batch_put

```c
int32_t mmcc_batch_put(const char **keys, uint32_t keys_count, const mmc_buffer *bufs,
                       const mmc_put_options *options, uint32_t flags, int *results);
```

**功能**

批量将多个数据对象放入分布式内存缓存中。

**参数**

- `keys`：数据对象的键数组，每个键长度 <= 256 字节。
- `keys_count`：数组中键的数量。
- `bufs`：要放入的数据缓冲区数组。
- `options`：批量放置操作选项指针，不能为 `NULL`。`sessionIdCount` 为 `0` 或 `keys_count`。
- `flags`：可选标志，保留字段。
- `results`：每个放置操作的结果。

**返回值**

- `0`：成功
- 其他：失败

#### mmcc_batch_get

```c
int32_t mmcc_batch_get(const char **keys, uint32_t keys_count, mmc_buffer *bufs, uint32_t flags, int *results);
```

**功能**

批量从分布式内存缓存中获取多个数据对象。

**参数**

- `keys`：数据对象的键数组，每个键长度 <= 256 字节。
- `keys_count`：数组中键的数量。
- `bufs`：存储检索数据的数据缓冲区数组。
- `flags`：可选标志，保留字段。
- `results`：每个获取操作的结果。

**返回值**

- `0`：成功
- 其他：失败

### 5. 日志设置接口

#### mmc_set_extern_logger

```c
int32_t mmc_set_extern_logger(void (*func)(int level, const char *msg));
```

**功能**

设置外部日志函数，用户可以设置自定义的日志记录函数。在自定义的日志记录函数中，用户可以使用统一的日志工具，这样日志消息就可以写入与调用者相同的日志文件中。如果未设置，日志消息将被打印到标准输出。

日志级别说明：

- `0`：DEBUG
- `1`：INFO
- `2`：WARN
- `3`：ERROR

**参数**

`func`：外部日志记录函数。

**返回值**

- `0`：成功
- 其他：失败

#### mmc_set_log_level

```c
int32_t mmc_set_log_level(int level);
```

**功能**

设置日志打印级别。

**参数**

`level`：日志级别。

- 0：debug
- 1：info
- 2：warn
- 3：error

**返回值**

- `0`：成功
- 其他：失败

### smem_bm_copy_type 枚举类型

用于指定数据拷贝方向的枚举类型：

- `SMEMB_COPY_L2G` (0)：从卡上内存到全局内存。
- `SMEMB_COPY_G2L` (1)：从全局内存到卡上内存。
- `SMEMB_COPY_G2H` (2)：从全局内存到主机内存。
- `SMEMB_COPY_H2G` (3)：从主机内存到全局内存。
- `SMEMB_COPY_L2GH` (4)：从卡上内存到全局主机内存。
- `SMEMB_COPY_GH2L` (5)：从全局主机内存到卡上内存。
- `SMEMB_COPY_GH2H` (6)：从全局主机内存到主机内存。
- `SMEMB_COPY_H2GH` (7)：从主机内存到全局主机内存。
- `SMEMB_COPY_G2G` (8)：从全局内存到全局内存。
- `SMEMB_COPY_AUTO` (9)：自动选择数据拷贝方向。

## 数据结构

### mmc_client_config_t

客户端配置结构体，包含以下字段：

- `discoveryURL`：发现服务URL。
- `rankId`：Rank ID。
- `rpcRetryTimeOut`：RPC重试超时时间。
- `timeOut`：超时时间。
- `readThreadPoolNum`：读线程池线程数。
- `aggregateIO`：是否聚合IO，默认true。
- `writeThreadPoolNum`：写线程池线程数。
- `logLevel`：日志级别。
- `logFunc`：外部日志函数。
- `tlsConfig`：TLS配置。
- `configStoreURL`：配置存储的URL，取值来源优先为 `ock.mmc.meta_service.config_store_url`，未配置时回退到兼容别名 `ock.mmc.local_service.config_store_url`（两个键都配置时以 meta 键为准）。etcd HA 模式下，仅持有元数据、不创建 BM 的客户端（`init_bm=False`）依赖该 URL 发现动态端口的 MetaService；为空或非 `etcd://` 时不启用该发现，回退为按 `discoveryURL` 直连。
- `configStoreTlsConfig`：配置存储的TLS配置，与 `ock.mmc.local_service.config_store_tls.*` 同源；etcd HA 发现需要，缺失会导致 TLS 集群下发现失败。
- `worldSize`：世界大小，取值来源为 `ock.mmc.local_service.world_size`（默认 256）；用于创建 client-only 的配置存储。

### ReplicateConfig

副本配置结构体，包含以下字段：

- `replicaNum`：副本数，最大为8，默认为1。
- `preferredLocalServiceIDs`：强制分配的实例id列表，列表大小必须小于或等于replicaNum。

### mmc_meta_service_config_t

元数据服务配置结构体，包含以下字段：

- `discoveryURL`：发现服务URL。
- `configStoreURL`：config store URL。
- `httpURL`：HTTP服务URL。
- `haEnable`：是否使能高可用。
- `logLevel`：日志级别。
- `logPath`：日志文件保存路径。
- `logRotationFileSize`：轮转日志文件大小。
- `logRotationFileCount`：轮转日志文件个数。
- `evictThresholdHigh`：高水位驱逐阈值。
- `evictThresholdLow`：低水位驱逐阈值。
- `evictCheckIntervalSeconds`：周期驱逐检查间隔，单位秒；设置为0时禁用周期检查；HA模式下仅选举出的Master执行周期检查，Standby和角色未知节点不执行。
- `accTlsConfig`：元数据服务TLS配置。
- `configStoreTlsConfig`：config store的TLS配置。
- `metricsTlsConfig`：metrics HTTP 服务的 mTLS 配置。
- `enableMaxValueMode`：是否启用max-value分配模式（分配时padding到全局最大对齐值），全网统一，由MetaService统一管理；仅在BmRegister注册时生效，不可动态热更。
- `netPoolBase`：MetaService网络异步线程池线程数，有效范围[4, 256]，默认16；`0`表示使用默认值，MetaService重启后生效。

### mmc_local_service_config_t

本地服务配置结构体，包含以下字段：

- `discoveryURL`：发现服务URL。
- `deviceId`：设备ID。
- `rankId`：BM全局统一编号。
- `worldSize`：本地服务的总数。
- `bmIpPort`：BM IP端口。
- `bmHcomUrl`：BM HCOM URL。
- `backendId`：kv_event的后端标识（如Pod IP）；为空时回退到环境变量`MMC_LOCAL_SERVICE_BACKEND_ID`。
- `nodeLabel`：Drain 节点标签，最多 63 字节，以 NUL 结尾。有效配置和环境变量均为空时，该 rank 不参与按标签匹配。
- `ptraceDumpPath`：性能打点（ptracer）落盘目录，只读，由配置项 `ock.mmc.ptracer_path` 在 `mmc_init` / `mmc_setup` 阶段填充，未配置时为 `/var/log/memcache_hybrid/ptrace`；该配置项仅接受绝对路径，配置为相对路径时配置校验失败，进程启动中止。
- `createId`：创建ID。
- `dataOpType`：数据操作类型。
- `localDRAMSize`：本地DRAM大小。
- `localMaxDRAMSize`：所有本地进程DRAM大小的最大值，各本地进程DRAM大小不一致时必填。
- `localHBMSize`：本地HBM大小。
- `localMaxHBMSize`：所有本地进程HBM大小的最大值，各本地进程HBM大小不一致时必填。
- `storageEnabled`：是否启用本地SSD存储。
- `flags`：标志。
- `accTlsConfig`：本地服务的TLS配置。
- `logLevel`：日志级别。
- `logFunc`：外部日志函数。
- `hcomTlsConfig`：HCOM的TLS配置。
- `configStoreTlsConfig`：config store的TLS配置。
- `dynamicConfigEnable`：是否开启动态配置。
- `dynamicConfigInterval`：动态配置的刷新间隔（秒）。
- `configFilePath`：配置文件路径。
- `bmIpPortDomain`：BM IP端口的原始域名形式，用于周期性重新解析。
- `tag`：标签。

### mmc_buffer

内存缓冲区结构体，包含内存地址、类型和长度信息。

- `addr`：内存地址。
- `type`：介质类型，参考MediaType。
- `offset`：偏移。
- `len`：缓冲区长度。

### mmc_put_options

写入及分配选项，供 `mmcc_put`、`mmcc_batch_put`、`mmcc_batch_malloc` 共用：

```c
typedef struct {
    uint16_t mediaType;
    affinity_policy policy;
    uint16_t replicaNum;
    int32_t preferredLocalServiceIDs[MAX_BLOB_COPIES];
    const char *const *sessionIds;
    size_t sessionIdCount;
} mmc_put_options;
```

- `mediaType`：介质类型，实际分配行为以各接口说明为准。
- `policy`：亲和策略。
- `replicaNum`：副本数，最大支持 8 副本；layerwise 分配使用 1 副本。
- `preferredLocalServiceIDs`：优先本地服务 ID；不指定时将所有项设为 `-1`。
- `sessionIds`：可选的逐 key C 字符串数组。每个字符串以 `\0` 结尾，长度最多 128 字节。数组中的 `NULL` 或空串表示对应 key 使用原分配策略。数组及字符串需在调用返回前保持有效。
- `sessionIdCount`：数组项数。整批不提供 Session 时，将 `sessionIds` 设为 `NULL`，`sessionIdCount` 设为 `0`。数组、数量或长度校验失败时返回 `MMC_INVALID_PARAM`。

非空 Session 的分配优先于 `preferredLocalServiceIDs`；空 Session 使用原分配策略。相同 Session 的数据尽可能存储在同一节点，空间不足时可分配到其它节点。

### mmc_data_info

数据信息结构体，包含大小、保护标志、blob数量和有效性标志。

- `size`：数据大小。
- `prot`：保护标志。
- `numBlobs`：blob数量。
- `valid`：有效性标志。
- `ranks`：各blob所在设备列表。
- `types`：各blob所在介质类型。

### mmc_tls_config

TLS配置结构体，包含以下字段：

- `tlsEnable`：TLS启用标志。
- `caPath`：根证书文件路径。
- `crlPath`：证书吊销列表文件路径。
- `certPath`：证书文件路径。
- `keyPath`：私钥文件路径。
- `keyPassPath`：私钥加密密码（口令）文件路径。
- `packagePath`：openssl动态库路径。
- `decrypterLibPath`：自定义口令解密算法动态库路径。

## 错误码

| 值     | 说明        |
|-------|-----------|
| 0     | 操作成功      |
| -1    | 一般错误      |
| -3000 | 参数无效      |
| -3001 | 内存分配失败    |
| -3002 | 对象创建失败    |
| -3003 | 服务未启动     |
| -3004 | 操作超时      |
| -3005 | 重复调用      |
| -3006 | 对象已存在     |
| -3007 | 对象不存在     |
| -3008 | 未初始化      |
| -3009 | 网络序列号重复   |
| -3010 | 网络序列号未找到  |
| -3011 | 已通知       |
| -3012 | 内部错误      |
| -3013 | 超出容量限制    |
| -3014 | 连接未找到     |
| -3015 | 网络请求句柄未找到 |
| -3016 | 内存不足      |
| -3017 | 未连接到元数据服务 |
| -3018 | 未连接到本地服务  |
| -3019 | 客户端未初始化   |
| -3101 | 状态不匹配     |
| -3102 | 键不匹配      |
| -3103 | 返回值不匹配    |
| -3104 | 租约未到期     |
| -3105 | 元数据备份失败   |

## 注意事项

- 推荐调用顺序：`mmc_setup` -> `mmc_init` -> 数据读写接口 -> `mmc_uninit`。
- 所有键必须非空且长度 <= 256 字节。
- 批量操作可以提高处理效率。
