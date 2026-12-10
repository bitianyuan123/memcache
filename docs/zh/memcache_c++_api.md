# MemCache API

## C++接口列表

C++语言接口功能齐全，基于面向对象设计，提供统一的 `ObjectStore` 抽象基类，封装了实例管理、缓冲区注册、数据操作、批量处理及分层张量等功能。

### 1. 实例创建与生命周期管理接口

#### local_config

`local_config` 是 `Setup` 接口使用的本地配置类型，定义位于 `src/memcache/include/mmc.h`。

> [!NOTE] 说明
> 建议先通过 `create_default_local_config()` 获取带默认值的配置对象，再按需覆盖字段。

**常用字段**

- `meta_service_url`：元数据服务地址。
- `config_store_url`：配置存储服务地址。
- `log_level`：日志级别，如 `debug`、`info`、`warn`、`error`。
- `world_size`：最大 rank 数。
- `protocol`：数据传输协议 token，如 `host_rdma`、`host_urma`、`host_tcp`、`host_shm`、`device_rdma`、`device_urma`、`device_sdma`。分层协议使用冒号从外到内排列，支持多层，如 `host_shm:device_rdma`、`host_shm:device_rdma:device_urma`。
- `hcom_url`：HCOM 服务地址。
- `dram_size` / `hbm_size`：本地服务 DRAM / HBM 容量。
- `max_dram_size` / `max_hbm_size`：所有本地进程可使用的 DRAM / HBM 总上限。
- `deployment_mode`：部署模式，融合部署`in_process`(默认)、独立部署`standalone`。独立部署时 `dram_size > 0` 且 `hbm_size = 0` 的进程推导为 memory provider，`dram_size = 0` 的进程推导为 proxy，且 `hbm_size` 必须为 0。

#### create_default_local_config

```c++
local_config create_default_local_config();
```

**功能**

创建一个带内置默认值的 `local_config` 对象，便于用户只覆盖必要配置项。

**返回值**

返回默认初始化后的 `local_config`。

#### ObjectStore::CreateObjectStore

```c++
static std::shared_ptr<ObjectStore> CreateObjectStore();
```

**功能**

创建一个分布式内存缓存存储实例。

**返回值**

返回 std::shared_ptr 管理的智能指针，确保资源自动释放，非空 shared_ptr 表示成功。

#### Setup

```c++
virtual int Setup(const local_config &config);
```

**功能**

初始化并校验本地配置，供后续 `Init` 使用。

**参数**

`config`：本地配置（`local_config`）。

**返回值**

- `0`：成功
- 其他：失败

**推荐调用顺序**

```c++
auto store = ock::mmc::ObjectStore::CreateObjectStore();
local_config config = create_default_local_config();

// 可按需覆盖默认配置，或仅设置 config_path 指向配置文件
int ret = store->Setup(config);
if (ret != 0) {
    return ret;
}

ret = store->Init(0, true);
if (ret != 0) {
    return ret;
}
```

#### Init

```c++
virtual int Init(const uint32_t deviceId, bool initBm = true) = 0;
```

**功能**

初始化当前存储实例，绑定到指定设备。

**参数**

- `deviceId`：目标设备ID。
- `initBm`：是否初始化BM提供内存，默认值为 true。设 false 时将启动纯client模式，不支持数据读写操作。

**返回值**

- `0`：成功
- 其他：失败

#### TearDown

```c++
virtual int TearDown() = 0;
```

**功能**

释放当前实例占用的所有资源，断开与元数据服务和本地服务的连接。

**返回值**

- `0`：成功
- 其他：失败

### 2. 缓冲区注册接口

#### RegisterBuffer

```c++
virtual int RegisterBuffer(void *buffer, size_t size) = 0;
```

**功能**

将用户分配的内存区域注册到系统中，以启用 RDMA 或零拷贝传输。

**参数**

- `buffer`：内存起始地址。
- `size`：缓冲区字节大小。

**返回值**

- `0`：成功
- 其他：失败

#### UnRegisterBuffer

```c++
virtual int UnRegisterBuffer(void *buffer, size_t size) = 0;
```

**功能**

注销已注册的内存区域。

**参数**

- `buffer`：内存起始地址。
- `size`：缓冲区字节大小。

**返回值**

- `0`：成功
- 其他：失败

### 3. 数据操作接口

#### GetInto

```c++
virtual int GetInto(const std::string &key, void *buffer, size_t size, const int32_t direct = 2) = 0;
```

**功能**

将指定键的数据读入预分配的 buffer 中。

**参数**

- `key`：数据键（长度 <= 256 字节）。
- `buffer`：目标内存地址。
- `size`：缓冲区容量。
- `direct`：数据流向。

**返回值**

- `0`：成功
- 其他：失败

#### PutFrom

```c++
virtual int PutFrom(const std::string &key, void *buffer, size_t size, const int32_t direct = 3,
                        const ReplicateConfig &replicateConfig = {}) = 0;
```

**功能**

将 buffer 中的数据写入缓存并关联到 key。

**参数**

- `key`：数据键（长度 <= 256 字节）。
- `buffer`：目标内存地址。
- `size`：缓冲区容量。
- `direct`：数据流向。
- `replicateConfig`：副本策略配置。

**返回值**

- `0`：成功
- 其他：失败

#### Remove

```c++
virtual int Remove(const std::string &key, uint32_t flags = 0) = 0;
```

**功能**

删除指定键的数据对象。

**参数**

- `key`：数据键，非空且长度 `<= 256` 字节。
- `flags`：删除标志位，默认 `0`，含未知位返回 `MMC_INVALID_PARAM`：
  - `0`（默认）：立即摘除索引，底层内存与已登记 SSD 副本在后台异步释放（有活跃租约时等待释放或超时）。
  - `MMC_REMOVE_FLAG_LAZY`（`1`）：懒删除。不立即摘除索引，仅标记为优先淘汰（按首次懒删除先后顺序）。
    - 期间 `GetInto`/`IsExist`/`GetKeyInfo`/`BatchAddLease` 等访问会恢复热度并取消标记。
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

#### IsExist

```c++
virtual int IsExist(const std::string &key) = 0;
```

**功能**

检查键是否存在。

**参数**

`key`：数据键（长度 <= 256 字节）。

**返回值**

- `1`：存在
- `0`：不存在
- 其他：失败

#### GetKeyInfo

```c++
virtual KeyInfo GetKeyInfo(const std::string &key, uint32_t flag = 0) = 0;
```

**功能**

获取键的元信息。

**参数**

- `key`：数据的键，长度 <= 256 字节。
- `flag`：查询标志，默认值为 `0`。

**返回值**

返回 KeyInfo，包含：

- `size_`：数据字节数。
- `blobNum_`：数据副本数。
- `loc_`：数据副本所在位置列表。
- `type_`：数据副本所在介质类型列表。
- `gva_`：数据副本对应的 GVA 列表。

> [!NOTE] 补充说明
>
> - `GetKeyInfo` 和 `BatchGetKeyInfo` 在 `flag=0` 时只查询元数据。在 SSD 元数据分离模式下，如果 key 只存在于 shared SSD，返回对象大小和一条 SSD 位置。该位置的 rank 为执行本次查询的节点，GVA 为 `0`。
> - `KeyInfo` 除 `size_`、`blobNum_`、`loc_`、`type_` 外，还包含 `gva_`，用于描述每个 blob 对应的 GVA 列表。

### 4. 批量操作接口

#### BatchGetInto

```c++
virtual std::vector<int> BatchGetInto(const std::vector<std::string> &keys, const std::vector<void *> &buffers,
                                          const std::vector<size_t> &sizes, const int32_t direct = 2) = 0;
```

**功能**

批量读取多个键到各自缓冲区。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `buffers`：目标内存地址列表，必须与keys一一对应。
- `sizes`：缓冲区容量列表，必须与buffers长度一致。
- `direct`：数据流向。

**返回值**

返回每个键对应的处理结果列表，每个元素 `0` 表示成功，负数表示失败。

#### BatchPutFrom

```c++
virtual std::vector<int> BatchPutFrom(const std::vector<std::string> &keys, const std::vector<void *> &buffers,
                                          const std::vector<size_t> &sizes, const int32_t direct = 3,
                                          const ReplicateConfig &replicateConfig = {}) = 0;
```

**功能**

批量写入多个键。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `buffers`：目标内存地址列表，必须与keys一一对应。
- `sizes`：缓冲区容量列表，必须与buffers长度一致。
- `direct`：数据流向。
- `replicateConfig`：副本策略配置。

**返回值**

返回每个键对应的处理结果列表，每个元素 `0` 表示成功，负数表示失败。

#### BatchRemove

```c++
virtual std::vector<int> BatchRemove(const std::vector<std::string> &keys, uint32_t flags = 0) = 0;
```

**功能**

按顺序批量删除多个键（服务端逐 key 处理，不保证整批原子性）。

**参数**

- `keys`：数据键列表，每个键非空且长度 `<= 256` 字节；为空时直接返回空列表。
- `flags`：删除标志位，默认 `0`，含义与 `Remove` 一致；含未知位时服务端逐 key 返回 `MMC_INVALID_PARAM`：
  - `0`：立即摘除索引，底层内存与已登记 SSD 副本异步释放（有活跃租约时等待释放或超时）。
  - `MMC_REMOVE_FLAG_LAZY`（`1`）：懒删除（优先淘汰，访问取消标记；SSD-only 退化为默认删除；详见 `Remove`）。
  - `MMC_REMOVE_FLAG_KEEP_SSD`（`2`）：仅释放内存层并保留 SSD 副本；无 SSD 副本时退化为默认删除。
  - `MMC_REMOVE_FLAG_LAZY | MMC_REMOVE_FLAG_KEEP_SSD`（`3`）：内存层懒删除，淘汰时保留 SSD 副本。

**说明**

- **SSD 边界**：`aggregated` 仅异步尽力删已登记 SSD 副本（刷盘在途未登记不触发）；`separated` 仅清内存层，不删 UBS IO。
- **部分非法 key**：空串或超长（`> 256` 字节）key 本地过滤并填 `MMC_INVALID_PARAM`，不影响同批合法 key。
- **本地缓存**：返回 `0` 的 key 会清理本进程 GVA 追踪记录（含懒删除成功）。

**返回值**

与 `keys` 等长的结果列表（`keys` 为空返回空列表）：

- 单个元素 `0` 表示成功，负错误码表示失败（如 `MMC_INVALID_PARAM`、`MMC_UNMATCHED_KEY`）。
- 客户端未初始化或整批 RPC 失败时，整个列表填同一负错误码（本地内存分配失败时全填 `-1`）。

#### RemoveAll

```c++
virtual int RemoveAll() = 0;
```

**功能**

清空 MetaService 当前管理的全部键值对元数据，并异步释放关联数据。

**说明**

- **不支持 `flags`**：无懒删除或保留 SSD 选项，直接清除索引内全部 key（含已标记懒删除的 key）。
- **异步释放**：返回 `0` 仅表示索引已清、本进程 GVA 追踪已清且后台任务已提交；有活跃租约时会等待释放或超时。
- **SSD 边界**：`aggregated` 仅异步尽力删已登记 SSD 副本（刷盘在途未登记不触发，失败仅告警）；`separated` 不删 UBS IO。
- **并发语义**：`lruType=sharded_lru` 下逐分片加锁清空，不保证并发写入时的全局原子快照。

**返回值**

- `0`：清空请求完成（不含后台异步释放及 SSD 删除结果；客户端在 RPC 成功后即返回 `0`）
- 其他：失败（客户端未初始化或 RPC 失败）

#### BatchIsExist

```c++
virtual std::vector<int> BatchIsExist(const std::vector<std::string> &keys) = 0;
```

**功能**

批量存在性检查。

**参数**

`keys`：数据键列表（每个键长度 <= 256 字节）。

**返回值**

- `1`：存在
- `0`：不存在
- 其他：失败

#### BatchGetKeyInfo

```c++
virtual std::vector<KeyInfo> BatchGetKeyInfo(const std::vector<std::string> &keys, uint32_t flag = 0) = 0;
```

**功能**

批量查询元信息。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `flag`：查询标志，默认值为 `0`。

**返回值**

返回KeyInfo列表，每个KeyInfo包含：

- `size_`：数据字节数。
- `blobNum_`：数据副本数。
- `loc_`：数据副本所在位置列表。
- `type_`：数据副本所在介质类型列表。
- `gva_`：数据副本对应的 GVA 列表。

#### PrefetchKeys

```c++
virtual int PrefetchKeys(std::vector<std::string> keys, uint8_t srcMedia = MMC_MEDIA_SSD,
                         uint8_t dstMedia = MMC_MEDIA_DRAM, uint32_t flags = 0) = 0;
```

**功能**

将指定 keys 从源介质回温到目标介质。当前仅支持 SSD→DRAM（`MMC_MEDIA_SSD` → `MMC_MEDIA_DRAM`），其他 src/dst 组合暂不支持，会返回 `MMC_INVALID_PARAM`。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `srcMedia`：源介质类型（`MMC_MEDIA_HBM`=0/`MMC_MEDIA_DRAM`=1/`MMC_MEDIA_SSD`=2），默认 `MMC_MEDIA_SSD`，预留参数。
- `dstMedia`：目标介质类型，默认 `MMC_MEDIA_DRAM`，预留参数。
- `flags`：预留标志，必须为 `0`。

**返回值**

- `0`：成功
- 其他：失败

#### EvictKeys

```c++
virtual int EvictKeys(std::vector<std::string> keys, uint8_t srcMedia = MMC_MEDIA_DRAM,
                      uint8_t dstMedia = MMC_MEDIA_SSD, uint32_t flags = 0) = 0;
```

**功能**

将指定 keys 从源介质驱逐到目标介质。当前仅支持 DRAM→SSD（`MMC_MEDIA_DRAM` → `MMC_MEDIA_SSD`），其他 src/dst 组合暂不支持，会返回 `MMC_INVALID_PARAM`。当 SSD 不可用或 DRAM 使用率高于回温水线时，DRAM 上的 blob 会被直接删除。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `srcMedia`：源介质类型（`MMC_MEDIA_HBM`=0/`MMC_MEDIA_DRAM`=1/`MMC_MEDIA_SSD`=2），默认 `MMC_MEDIA_DRAM`，预留参数。
- `dstMedia`：目标介质类型，默认 `MMC_MEDIA_SSD`，预留参数。
- `flags`：预留标志，必须为 `0`。

**返回值**

- `0`：成功
- 其他：失败

#### BatchAddLease

```c++
virtual std::vector<int> BatchAddLease(const std::vector<std::string> &keys, uint64_t leaseTtlMs = 0) = 0;
```

**功能**

批量为多个 key 增加读租约，并记录后续 GVA 读取所需的读租约状态。

**参数**

- `keys`：要增加读租约的 key 列表（每个键长度 <= 256 字节），不能为空。
- `leaseTtlMs`：要增加的租约时间，单位为毫秒，默认为 `0`。为 `0` 时使用 meta 侧配置项 `ock.mmc.meta.lease_ttl_ms`。

**返回值**

`std::vector<int>`：每个元素表示对应 key 的处理结果，`0` 表示成功，其他值表示失败。返回列表长度与 `keys` 一致。

**使用说明**

- 该接口返回每个 key 的错误码，不返回 `KeyInfo`。
- 该接口为非事务接口；某个 key 失败不会回滚其他 key 已经成功增加的读租约。
- `leaseTtlMs` 为 `0` 时，meta 侧使用配置项 `ock.mmc.meta.lease_ttl_ms` 的值增加租约。
- 调用方应只对返回值为 `0` 的 key 继续执行后续基于 GVA 的读取流程。
- 典型用法是先通过 `BatchGetKeyInfo(keys)` 获取 GVA，再调用 `BatchAddLease(keys)`，为后续基于 GVA 的读取流程建立读租约状态。
- 同一进程对同一 key 重复调用时，会复用当前进程中已有的读租约并在 meta 侧续租；完成读取后调用一次 `BatchRemoveLease` 即可释放。

#### BatchRemoveLease

```c++
virtual int BatchRemoveLease(const std::vector<std::string> &keys) = 0;
```

**功能**

批量移除多个 key 的读租约，并清理当前进程中对应的 GVA 读取状态。

**参数**

`keys`：要移除读租约的 key 列表（每个键长度 <= 256 字节），不能为空。

**返回值**

- `int`：`0` 表示本地读租约检查通过并已触发移除租约请求发送流程。
- 其他值表示失败。

**使用说明**

调用方完成基于 GVA 的读取后，应调用该接口显式释放由 `BatchAddLease` 建立的读租约。

#### BatchMalloc

```c++
virtual std::vector<uintptr_t> BatchMalloc(const std::vector<std::string> &keys, const std::vector<size_t> &sizes,
                                               uint16_t media, uint64_t leaseTtlMs = 0,
                                               const ReplicateConfig &replicateConfig = {}) = 0;
```

**功能**

批量为多个 key 申请全局内存，并返回每个 key 对应的起始 GVA。

**参数**

- `keys`：要申请内存的 key 列表，长度必须与 `sizes` 一致。
- `sizes`：每个 key 对应的数据大小列表。
- `media`：申请的介质类型，如 `MMC_MEDIA_HBM` 或 `MMC_MEDIA_DRAM`。
- `leaseTtlMs`：要增加的租约时间，单位为毫秒，默认为 `0`。为 `0` 时使用 meta 侧配置项 `ock.mmc.meta.lease_ttl_ms`。

- `replicateConfig`：可选分配配置，`replicaNum` 必须为 1；通过 `sessionIds` 指定逐 key Session 亲和。

**返回值**

- `std::vector<uintptr_t>`：每个元素为一个 key 对应的起始 GVA。
- 可读 SSD 命中且没有可用内存 GVA 时，对应元素为 `UINT64_MAX`，调用方跳过该 key 的写入。
- 申请失败或参数非法时，对应元素为 `0`。
- 调用方必须过滤这两个值，仅对有效 GVA 执行拷贝和写完成通知。

#### BatchCopy

```c++
virtual int BatchCopy(std::vector<void *> &gvas, std::vector<void *> &buffers, std::vector<size_t> &sizes,
                          const int32_t direct = 3, uint32_t flag = 0) = 0;
```

**功能**

批量在 GVA 地址与本地缓冲区之间执行数据拷贝。

> [!NOTE] 说明
> 写方向（如 `SMEMB_COPY_L2G`/`SMEMB_COPY_H2G`）只拷贝数据，**不会**将 GVA 对应的 blob 状态翻转为 READABLE；调用方必须再调用 `MmcacheStore::BatchWriteFinish` 显式通知写完成，blob 才会进入可读状态。

**参数**

- `gvas`：GVA 地址列表。
- `buffers`：本地缓冲区列表，必须与 `gvas` 一一对应。
- `sizes`：每次拷贝的大小列表，长度必须与 `gvas` 一致。
- `direct`：数据拷贝方向，取值参见 `smem_bm_copy_type`，常用值包括 `SMEMB_COPY_L2G`、`SMEMB_COPY_G2L`、`SMEMB_COPY_G2H`、`SMEMB_COPY_H2G`。
- `flag`：拷贝标志位，默认 0。读方向设置 `GET_DATA_FOR_LAYER_WISE` 可跳过 GVA tracker 合法性校验，直接执行 DMA 拷贝。

**返回值**

- `0`：成功
- 其他：失败

#### BatchWriteFinish

```c++
virtual std::vector<int> BatchWriteFinish(const std::vector<std::string> &keys,
                                         const std::vector<int32_t> &writeResults) = 0;
```

**功能**

显式通知 MetaService 给定 key 的写入已完成。

> [!NOTE] 说明
> 调用方在 `BatchCopy` 写方向完成后必须调用此接口，MetaService 才会将对应 blob 从 `ALLOCATED` 翻转为 `READABLE`，此后其他进程才能通过 `BatchGetKeyInfo` / `BatchCopy` 读方向读到数据。对于已处于 `READABLE` 的 key，再次调用为幂等并直接返回成功；对未分配过的 key 返回 `MMC_UNMATCHED_KEY`。

**参数**

- `keys`：已写入完成的键列表，每个键长度 <= 256 字节。
- `writeResults`：与 `keys` 等长的每键写入结果，`0` 表示成功（对应 `MMC_WRITE_OK`，blob 翻为 `READABLE`），非 `0` 表示失败（对应 `MMC_WRITE_FAIL`，MetaService 会移除该 blob）。

**返回值**

`std::vector<int>`：与 `keys` 等长，每个元素为 MetaService 对该键的实际更新结果；`0` 表示成功。

> [!NOTE] 典型 GVA 跨进程读取流程：
>
> - 写进程：`BatchMalloc -> BatchCopy`（写入数据）-> `BatchWriteFinish` 显式通知写完成，blob 翻为 READABLE。
> - 读进程：`BatchGetKeyInfo(keys, 0)` 获取 GVA -> `BatchAddLease(...)` 增加读租约并准备 GVA 读取状态 -> `BatchCopy`（读取）-> `BatchRemoveLease(...)` 显式释放读租约。

### 5. 分层张量操作

#### PutFromLayers

```c++
virtual int PutFromLayers(const std::string &key, const std::vector<void *> &buffers,
                              const std::vector<size_t> &sizes, const int32_t direct = 3,
                              const ReplicateConfig &replicateConfig = {}) = 0;

```

**功能**

将多个内存块（layers）拼接后作为一个逻辑对象写入缓存，并关联到指定键。

**参数**

- `key`：数据键（长度 <= 256 字节）。
- `buffers`：多层内存地址列表。
- `sizes`：每层缓冲区容量大小列表，必须与buffers长度一致。
- `direct`：数据流向。
- `replicateConfig`：副本策略配置。

**返回值**

- `0`：成功
- 其他：失败

#### GetIntoLayers

```c++
virtual int GetIntoLayers(const std::string &key, const std::vector<void *> &buffers,
                              const std::vector<size_t> &sizes, const int32_t direct = 2) = 0;
```

**功能**

从缓存中读取指定键的逻辑对象，并按预定义大小分发到多个目标缓冲区。

**参数**

- `key`：数据键（长度 <= 256 字节）。
- `buffers`：多层内存地址列表。
- `sizes`：每层缓冲区容量大小列表，必须与buffers长度一致。
- `direct`：数据流向。

**返回值**

- `0`：成功
- 其他：失败

#### BatchPutFromLayers

```c++
virtual std::vector<int> BatchPutFromLayers(const std::vector<std::string> &keys,
                                                const std::vector<std::vector<void *>> &buffers,
                                                const std::vector<std::vector<size_t>> &sizes, const int32_t direct = 3,
                                                const ReplicateConfig &replicateConfig = {}) = 0;
```

**功能**

批量将多个逻辑对象（每个由多层内存块组成）写入缓存。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `buffers`：多层内存地址列表，必须与keys一一对应。
- `sizes`：每层缓冲区容量大小列表，必须与buffers长度一致。
- `direct`：数据流向。
- `replicateConfig`：副本策略配置。

**返回值**

返回每个键对应的处理结果列表，每个元素 `0` 表示成功，负数表示失败。

#### BatchGetIntoLayers

```c++
virtual std::vector<int> BatchGetIntoLayers(const std::vector<std::string> &keys,
                                                const std::vector<std::vector<void *>> &buffers,
                                                const std::vector<std::vector<size_t>> &sizes,
                                                const int32_t direct = 2) = 0;
```

**功能**

批量从缓存中读取多个逻辑对象，并分别分发到各自的多层缓冲区。

**参数**

- `keys`：数据键列表（每个键长度 <= 256 字节）。
- `buffers`：多层内存地址列表，必须与keys一一对应。
- `sizes`：每层缓冲区容量大小列表，必须与buffers长度一致。
- `direct`：数据流向。

**返回值**

返回每个键对应的处理结果列表，每个元素 `0` 表示成功，负数表示失败。

### 6. 辅助接口

#### GetLocalServiceId

```c++
virtual int GetLocalServiceId(uint32_t &localServiceId) = 0;
```

**功能**

获取当前实例关联的本地服务 ID（用于调试或日志追踪）。

**参数**

`localServiceId`：输出参数。

**返回值**

- `0`：成功
- 其他：失败

## 数据结构

### ReplicateConfig

副本策略配置，包含以下字段：

- `replicaNum`：副本数，默认1，最大8。
- `preferredLocalServiceIDs`：优先分配的本地服务 ID 列表，列表大小必须小于或等于replicaNum。
- `sessionIds`：可选的逐 key Session ID 字符串列表。默认 `[]` 表示全部使用原分配策略；非空时长度必须与本次 keys 数量一致，单 key 写入时长度为 1。每个字符串最多 128 字节且不能包含 `\0`，空字符串表示对应 key 使用原策略，可在同一 batch 中混用。

**使用注意事项：**

- 只使用 Session 亲和时，填写 `sessionIds` 即可，其它字段保持默认值。
- Session 亲和优先于 `preferredLocalServiceIDs`，适用于 put 类接口和 `BatchMalloc`；对应 key 的 Session ID 为空时，使用原分配策略。

### KeyInfo

键元信息结构体，包含以下字段：

- `size_`：数据字节数。
- `blobNum_`：数据副本数。
- `loc_`：数据副本所在位置列表。
- `type_`：数据副本所在介质类型列表。
- `gva_`：数据副本的全局虚拟地址列表。

## smem_bm_copy_type 枚举类型

| 类型 | 值 | 说明 |
| ------------------- | ---- | -------------------- |
| SMEMB_COPY_L2G | 0 | 从卡上内存复制到全局内存 |
| SMEMB_COPY_G2L | 1 | 从全局内存复制到卡上内存 |
| SMEMB_COPY_G2H | 2 | 从全局内存复制到主机内存 |
| SMEMB_COPY_H2G | 3 | 从主机内存复制到全局内存 |
| SMEMB_COPY_L2GH | 4 | 从卡上内存复制到全局主机内存 |
| SMEMB_COPY_GH2L | 5 | 从全局主机内存复制到卡上内存 |
| SMEMB_COPY_GH2H | 6 | 从全局主机内存复制到主机内存 |
| SMEMB_COPY_H2GH | 7 | 从主机内存复制到全局主机内存 |
| SMEMB_COPY_G2G | 8 | 从全局内存复制到全局内存 |
| SMEMB_COPY_AUTO | 9 | 自动选择数据拷贝方向 |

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

- 所有键必须非空且长度 <= 256 字节。
- 支持同步和异步两种操作模式。
- 批量操作可以提高处理效率。
