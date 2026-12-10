# DSV4-Flash+A5单机PD分离

## 概述

[MemCache](https://gitcode.com/Ascend/memcache) 是针对AI推理场景设计的高性能分布式KVCache缓存系统，针对昇腾超节点、服务器的实现了精细化性能调优，提供较好的High Availability能力，同时对接到vllm-ascend、sglang、mindie等开源推理框架。

DeepSeek-V4 拥有百万字超长上下文，在 Agent 能力、世界知识和推理性能上均实现国内与开源领域的领先。相比 DeepSeek-V4-Pro，DeepSeek-V4-Flash 在世界知识储备方面稍逊一筹，但展现出了接近的推理能力。而由于模型参数和激活更小，相较之下 V4-Flash 能够提供更加快捷、经济的 API 服务。使用MemCache作为vLLM KV Pool后端，可以实现高效的KV Cache存储和请求间复用，从而大幅优化长文本、高复用（prefix cache）场景下的TTFT和吞吐水平。

## 部署准备

### 前置要求

【硬件规格】：Atlas 650E单机

【A5机型和传输协议】：A5机型和传输协议支持列表，请参考 [MemFabric Hybrid 硬件支持 - A5](https://memfabric-hybrid.readthedocs.io/zh-cn/latest/wiki/user_guide/basic_configuration/hardware_support/#a5)。

【驱动固件】：25.6.rc3.1 （注意： 驱动要能配套A5 server机型）

【OS版本】openEuler 24.03 LTS SP3

【vLLM Ascend版本】0.30.0

### 环境准备

DeepSeek-V4-Flash-0731 权重下载地址：
[*https://www.modelscope.cn/models/deepseek-ai/DeepSeek-V4-Flash-0731*](https://www.modelscope.cn/models/deepseek-ai/DeepSeek-V4-Flash-0731)

将权重下载到宿主机 `/data/deepseek-ai/DeepSeek-V4-Flash-0731`。该目录通过下文的容器 `/data` 挂载映射进容器，容器内路径保持一致；如需放到其他位置，请同步修改启动脚本中 `vllm serve` 的权重路径。

```shell
mkdir -p /data/deepseek-ai
modelscope download --model deepseek-ai/DeepSeek-V4-Flash-0731 --local_dir /data/deepseek-ai/DeepSeek-V4-Flash-0731
```

拉取 vLLM 镜像：

```shell
docker pull quay.io/ascend/vllm-ascend:v0.30.0-a5
```

以下保存为 start_docker.sh 脚本

```
#!/bin/bash
IMAGES_ID="$1"
NAME="$2"

# 检查参数数量（需要2个：镜像ID和容器名）
if [ $# -ne 2 ]; then
    echo "error: 需要传入2个参数，格式：$0 <镜像ID> <容器名>"
    exit 1
fi

# 检查镜像是否存在
if ! docker images --format "{{.ID}}" | grep -q "^${IMAGES_ID:0:12}$"; then
    echo "error: 镜像ID $IMAGES_ID 不存在"
    exit 1
fi

# 启动容器（变量加引号，避免特殊字符问题）
docker run --name "${NAME}" -it -d --net=host --shm-size=512g \
    --privileged=true \
    -w /data/30.0-dsv4-0731-deploy \
    --device /dev/davinci0 \
    --device /dev/davinci1 \
    --device /dev/davinci2 \
    --device /dev/davinci3 \
    --device /dev/davinci4 \
    --device /dev/davinci5 \
    --device /dev/davinci6 \
    --device /dev/davinci7 \
    --device /dev/davinci_manager \
    --device /dev/hisi_hdc \
    --device /dev/ummu \
    --device /dev/uburma \
    -v /usr/local/Ascend/driver:/usr/local/Ascend/driver \
    -v /etc/ascend_install.info:/etc/ascend_install.info \
    -v /usr/local/sbin:/usr/local/sbin \
    -v /usr/local/dcmi:/usr/local/dcmi \
    -v /usr/local/bin/npu-smi:/usr/local/bin/npu-smi \
    -v /usr/local/sbin/npu-smi:/usr/local/sbin/npu-smi \
    -v /etc/hccn.conf:/etc/hccn.conf \
    -v /home:/home \
    -v /mnt:/mnt \
    -v /tmp:/tmp \
    -v /data:/data \
    -v /usr/share/zoneinfo/Asia/Shanghai:/etc/localtime \
    -e LC_TIME=C \
    "${IMAGES_ID}" bash
```

执行以下命令创建容器：

```bash
bash start_docker.sh b2270f65059e dsv4-0731-30
```

执行以下命令进入创建完成的容器：

```bash
docker exec -it dsv4-0731-30 bash
```

## MemCache

### 安装

vllm-ascend官方镜像中已安装memcache及其配套，可通过如下方式查询已有版本：

```shell
pip list | grep mem
```

目前推荐的稳定版本为1.3.1，安装命令为：

```shell
pip install memfabric_hybrid==1.3.1
pip install memcache_hybrid==1.3.1
```

如果因网络原因无法在线安装，可以在 [PyPI · The Python Package Index](https://pypi.org/) 下载安装包离线安装。

下载链接：

[memfabric](https://pypi.org/project/memfabric-hybrid/#history)

[memcache](https://pypi.org/project/memcache-hybrid/#history)

安装其他非正式发布版可以直接源码编译安装，参考 [官方编译文档](https://gitcode.com/Ascend/memcache/blob/master/docs/zh/install_run.md) 即可。

### 修改MemCache配置文件

**步骤一：获取配置文件路径**

启动时MetaService、LocalService的配置由各自配置文件导入，默认配置文件在memcache的whl包config目录下。

```
# 获取python路径
which python
/usr/local/python3.12.16/bin/python
则配置文件路径为：
/usr/local/python3.12.16/lib/python3.12/site-packages/memcache_hybrid/config/mmc-meta.conf
/usr/local/python3.12.16/lib/python3.12/site-packages/memcache_hybrid/config/mmc-local.conf

# 将配置文件复制到当前的工作路径
mkdir -p /data/30.0-dsv4-0731-deploy
cp /usr/local/python3.12.16/lib/python3.12/site-packages/memcache_hybrid/config/mmc-meta.conf /data/30.0-dsv4-0731-deploy/mmc-meta.conf
cp /usr/local/python3.12.16/lib/python3.12/site-packages/memcache_hybrid/config/mmc-local.conf /data/30.0-dsv4-0731-deploy/mmc-local.conf
```

**步骤二：修改配置文件**
在本节点（IP记为**P0_node_ip**）拉起MetaService，需将mmc-meta.conf、mmc-local.conf配置文件做如下修改。

> <span style="color:red">**⚠️ 必须使用高速网卡 IP：`P0_node_ip` 必须是承载节点间数据面通信的高速网卡（如 bond0、data0 等）的 IP，严禁使用管理网卡（BMC/带外管理口、管理平面）IP，否则会导致带宽不足、性能下降甚至通信失败。**</span>

修改MetaService 配置文件：
`vim /data/30.0-dsv4-0731-deploy/mmc-meta.conf`
进行如下内容修改：

```
## Meta service start-up url
ock.mmc.meta_service_url = tcp://<P0_node_ip>:5000
## IP 需要修改为MetaService启动节点IP

## Config store url
ock.mmc.meta_service.config_store_url = tcp://<P0_node_ip>:6000
## IP 需要修改为MetaService启动节点IP

## HTTP service url
ock.mmc.meta_service.metrics_url = http://<P0_node_ip>:8000
## IP 需要修改为MetaService启动节点IP

## Log level: debug, info, warn, error
ock.mmc.log_level = info
```

注意：以上3处 127.0.0.1 需改为启动meta_service服务节点IP。
**修改LocalService 配置文件：**
`vim /data/30.0-dsv4-0731-deploy/mmc-local.conf`
进行如下内容修改：

```
## Meta service start-up url
## Keep consistent with the same name configuration in mmc-meta.conf
ock.mmc.meta_service_url = tcp://<P0_node_ip>:5000
## 配置为MetaService启动节点IP

## Config store url
## Keep consistent with the same name configuration in mmc-meta.conf
ock.mmc.local_service.config_store_url = tcp://<P0_node_ip>:6000
## 配置为MetaService启动节点IP

## Log level: debug, info, warn, error
ock.mmc.log_level = info

## The maximum supported rank count; once ranks are connected, no further modifications are allowed — a meta restart is required
ock.mmc.local_service.world_size = 256

## Data transfer protocol options
ock.mmc.local_service.protocol = device_urma
## A5设备使用device_urma

## DRAM space usage
ock.mmc.local_service.dram.size = 128GB
```

注意：其中2处 127.0.0.1 需改为启动meta_service服务节点IP

### 所有节点清理缓存空间

**若部署服务前已reboot重启过节点，则可跳过此步骤。**

系统缓存空间中可能占用了部分memcache可用内存地址，执行free -h命令可查看系统缓存空间占用情况，需执行以下命令清理缓存，给memcache分配更多的可用空间。注意：若出现之前拉起模型服务速度快，清理缓存后拉起模型服务的速度变慢属于正常现象，因为缓存中的模型权重被清空，需重新加载，时间变长。

```bash
echo 3 > /proc/sys/vm/drop_caches
```

清理完成后，可执行 `free -h` 查看 buff/cache 值是否降低。

或通过脚本扫描可用空间，请参考以下链接
[memfabric-hybrid - Wiki - AtomGit](https://gitcode.com/Ascend/memfabric_hybrid/wiki/FAQ.md#2-%E8%B0%83%E7%94%A8halmemcreate%E8%BF%94%E5%9B%9E%E9%94%99%E8%AF%AF%E7%A0%81-6)

### 启动主进程

注意：本操作只需在MetaService启动节点上执行，启动一个MetaService服务即可，不需指定具体目录执行。以下保存为start_meta_memcache.sh脚本

```
#!/bin/bash
source /root/.bashrc
unset http_proxy https_proxy HTTP_PROXY HTTPS_PROXY
export INSTALL_PATH=/usr/local/python3.12.16/lib/python3.12/site-packages
export LD_LIBRARY_PATH="$INSTALL_PATH/memcache_hybrid/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export MMC_META_CONFIG_PATH=/data/30.0-dsv4-0731-deploy/mmc-meta.conf
export PYTHONHASHSEED=0
nohup python3 -c 'from memcache_hybrid import MetaService; MetaService.main()' > /data/30.0-dsv4-0731-deploy/mmc-meta.log 2>&1 &
```

执行以下命令启动 MetaService：

```bash
bash start_meta_memcache.sh
```

## 部署dsv4-flash-0731服务

依次参照以下章节顺序，进行 deepseek-v4-flash-0731 的 vLLM 服务配置单机 A5 PD 分离部署，建议涉及脚本统一放置，如/data/30.0-dsv4-0731-deploy，以下操作均在/data/30.0-dsv4-0731-deploy目录下执行

### 本节点容器中准备脚本launch_online_dp.py

```
import argparse
import multiprocessing
import os
import subprocess
import sys

parser = argparse.ArgumentParser()
parser.add_argument("--script", required=True, help="Prefill or Decode startup script.")
parser.add_argument("--dp-size", type=int, required=True)
parser.add_argument("--tp-size", type=int, default=1)
parser.add_argument("--pcp-size", type=int, default=1)
parser.add_argument("--dp-size-local", type=int, default=-1)
parser.add_argument("--dp-rank-start", type=int, default=0)
parser.add_argument("--dp-address", required=True)
parser.add_argument("--dp-rpc-port", default="12345")
parser.add_argument("--vllm-start-port", type=int, default=9000)
args = parser.parse_args()

if args.dp_size_local == -1:
    args.dp_size_local = args.dp_size


def run_command(visible_devices, dp_rank, port):
    script_args = [
        visible_devices,
        str(port),
        str(args.dp_size),
        str(dp_rank),
        args.dp_address,
        args.dp_rpc_port,
        str(args.tp_size),
        str(args.pcp_size),
    ]

    if args.dp_size == 1:
        with open(args.script, encoding="utf-8") as f:
            script = f.read()
        script = "\n".join(
            line for line in script.splitlines()
            if "--data-parallel-rank" not in line
            and "--data-parallel-external-lb" not in line
        )
        command = ["bash", "-o", "pipefail", "-c", script, args.script, *script_args]
    else:
        command = ["bash", "-o", "pipefail", args.script, *script_args]

    subprocess.run(command, check=True)


if __name__ == "__main__":
    if not os.path.isfile(args.script):
        sys.exit(f"Cannot find {args.script}")

    processes = []
    devices_per_rank = args.tp_size * args.pcp_size

    for i in range(args.dp_size_local):
        visible_devices = ",".join(
            str(x)
            for x in range(i * devices_per_rank, (i + 1) * devices_per_rank)
        )
        process = multiprocessing.Process(
            target=run_command,
            args=(
                visible_devices,
                args.dp_rank_start + i,
                args.vllm_start_port + i,
            ),
        )
        processes.append(process)
        process.start()

    for process in processes:
        process.join()

    sys.exit(1 if any(p.exitcode != 0 for p in processes) else 0)
```

### 准备部署脚本vllm_0731_serve_p1.sh和vllm_0731_serve_d1.sh

> 脚本中的 `nic_name` 和 `local_ip` 需按实际环境修改：`nic_name` 通过 `ifconfig` 查询实际网卡名，`local_ip` 填本节点实际 IP（与配置章节中的 `P0_node_ip` 保持一致）。下文脚本里的 `bond0`、`100.100.135.85` 均为示例值，直接影响 HCCL/Gloo 初始化，照抄会导致启动失败或连接超时。
>
> <span style="color:red">**⚠️ 必须使用高速网卡：`nic_name` 必须填承载节点间数据面通信的高速网卡（如 bond0、data0 等），`local_ip` 必须填该高速网卡上的 IP；严禁使用管理网卡（BMC/带外管理口、管理平面）的 IP，否则会导致带宽不足、性能下降甚至通信失败。**</span>

P节点vllm_0731_serve_p1.sh

```
#!/bin/bash
source /root/.bashrc
unset ftp_proxy
unset https_proxy
unset http_proxy
unset HCCL_INTRA_ROCE_ENABLE

# 修改为实际网卡名与本节点IP，此处为示例
nic_name=bond0
local_ip=100.100.135.85
export VLLM_VERSION=0.30.0
export VLLM_USE_V2_MODEL_RUNNER=1
export VLLM_USE_FASTOKENS=1
export MEMCACHE_CONFIG_DIR=/data/30.0-dsv4-0731-deploy
export INSTALL_PATH=/usr/local/python3.12.16/lib/python3.12/site-packages
export MMC_LOCAL_CONFIG_PATH="$MEMCACHE_CONFIG_DIR/mmc-local.conf"
export LD_LIBRARY_PATH="$INSTALL_PATH/memcache_hybrid/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

export HCCL_IF_IP="$local_ip"
export GLOO_SOCKET_IFNAME="$nic_name"
export TP_SOCKET_IFNAME="$nic_name"
export HCCL_SOCKET_IFNAME="$nic_name"

export ASCEND_LOCAL_COMM_RES='{"version":"1.3"}'

export VLLM_EXECUTE_MODEL_TIMEOUT_SECONDS=3000
export HCCL_EXEC_TIMEOUT=204
export HCCL_CONNECT_TIMEOUT=120
export HCCL_BUFFSIZE=1024
export HCCL_OP_EXPANSION_MODE=CCU_SCHED

export OMP_PROC_BIND=false
export OMP_NUM_THREADS=10
export PYTORCH_NPU_ALLOC_CONF=expandable_segments:True

export TASK_QUEUE_ENABLE=1

export ASCEND_RT_VISIBLE_DEVICES=0,1,2,3,4,5,6,7
export PYTHONHASHSEED=0


# 修改权重路径为实际路径，此处为示例
vllm serve /data/deepseek-ai/DeepSeek-V4-Flash-0731 \
    --host "$local_ip" \
    --port "$2" \
    --device-ids "$1" \
    --data-parallel-size "$3" \
    --data-parallel-rank "$4" \
    --data-parallel-address "$5" \
    --data-parallel-rpc-port "$6" \
    --tensor-parallel-size "$7" \
    --prefill-context-parallel-size "$8" \
    --max-model-len 1048576 \
    --max-num-batched-tokens 8192 \
    --served-model-name dsv4_1P1D \
    --gpu-memory-utilization 0.9 \
    --enable-expert-parallel \
    --max-num-seqs 16 \
    --block-size 32 \
    --kv-cache-dtype fp8 \
    --attention_config.indexer_kv_dtype fp8 \
    --seed 1024 \
    --model-loader-extra-config '{"enable_multithread_load":true,"num_threads":128}' \
    --enable-prefix-caching \
    --tokenizer-mode deepseek_v4 \
    --tool-call-parser deepseek_v4 \
    --enable-auto-tool-choice \
    --reasoning-parser deepseek_v4 \
    --trust-remote-code \
    --enforce-eager \
    --no-disable-hybrid-kv-cache-manager \
    --speculative-config '{"method":"dspark","num_speculative_tokens":5,"enforce_eager":true}' \
    --kv-transfer-config '{
        "kv_connector": "MultiConnector",
        "kv_role": "kv_producer",
        "kv_connector_extra_config": {
            "connectors": [
                {
                    "kv_connector": "MooncakeConnectorV2",
                    "kv_role": "kv_producer",
                    "kv_port": "30000",
                    "kv_connector_extra_config": {
                        "prefill": {
                            "dp_size": 1,
                            "tp_size": 1
                        },
                        "decode": {
                            "dp_size": 4,
                            "tp_size": 1
                        }
                    }
                },
                {
                    "kv_connector": "AscendStoreConnector",
                    "kv_role": "kv_producer",
                    "kv_connector_extra_config": {
                        "backend": "memcache",
                        "use_layerwise": true,
                        "layerwise_prefetch_layers": 3
                    }
                }
            ]
        }
    }' \
    --additional-config '{"enable_cpu_binding":true,"enable_fused_mc2":0, "multistream_overlap_shared_expert": true, "enable_shared_expert_dp":true}' \
    2>&1 | tee "/data/30.0-dsv4-0731-deploy/dsv4_1P1D_p_memcache.log"
```

D节点vllm_0731_serve_d1.sh

```
#!/bin/bash
source /root/.bashrc
unset ftp_proxy
unset https_proxy
unset http_proxy
unset HCCL_INTRA_ROCE_ENABLE


# 修改为实际网卡名与本节点IP，此处为示例
nic_name=bond0
local_ip=100.100.135.85
export VLLM_VERSION=0.30.0
export VLLM_USE_V2_MODEL_RUNNER=1
export VLLM_USE_FASTOKENS=1
export MEMCACHE_CONFIG_DIR=/data/30.0-dsv4-0731-deploy
export INSTALL_PATH=/usr/local/python3.12.16/lib/python3.12/site-packages
export MMC_LOCAL_CONFIG_PATH="$MEMCACHE_CONFIG_DIR/mmc-local.conf"
export LD_LIBRARY_PATH="$INSTALL_PATH/memcache_hybrid/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

export HCCL_IF_IP="$local_ip"
export GLOO_SOCKET_IFNAME="$nic_name"
export TP_SOCKET_IFNAME="$nic_name"
export HCCL_SOCKET_IFNAME="$nic_name"
export ASCEND_LOCAL_COMM_RES='{"version":"1.3"}'

export VLLM_EXECUTE_MODEL_TIMEOUT_SECONDS=3000
export HCCL_EXEC_TIMEOUT=204
export HCCL_CONNECT_TIMEOUT=120
export HCCL_BUFFSIZE=1024
export OMP_PROC_BIND=false
export OMP_NUM_THREADS=10
export PYTORCH_NPU_ALLOC_CONF=expandable_segments:True
export TASK_QUEUE_ENABLE=1

export ASCEND_RT_VISIBLE_DEVICES=0,1,2,3,4,5,6,7

export PYTHONHASHSEED=0


# 修改权重路径为实际路径，此处为示例
vllm serve /data/deepseek-ai/DeepSeek-V4-Flash-0731 \
    --host "$local_ip" \
    --port "$2" \
    --device-ids "$(( $1 + 4 ))" \
    --data-parallel-size "$3" \
    --data-parallel-rank "$4" \
    --data-parallel-address "$5" \
    --data-parallel-rpc-port "$6" \
    --tensor-parallel-size "$7" \
    --prefill-context-parallel-size "$8" \
    --max-model-len 1048576 \
    --max-num-batched-tokens 1024 \
    --served-model-name dsv4_1P1D \
    --gpu-memory-utilization 0.9 \
    --enable-expert-parallel \
    --async-scheduling \
    --max-num-seqs 56 \
    --block-size 32 \
    --kv-cache-dtype fp8 \
    --attention_config.indexer_kv_dtype fp8 \
    --seed 1024 \
    --model-loader-extra-config '{"enable_multithread_load":true,"num_threads":128}' \
    --no-enable-prefix-caching \
    --tokenizer-mode deepseek_v4 \
    --tool-call-parser deepseek_v4 \
    --enable-auto-tool-choice \
    --reasoning-parser deepseek_v4 \
    --trust-remote-code \
    --compilation-config '{"cudagraph_mode":"FULL_DECODE_ONLY"}' \
    --no-disable-hybrid-kv-cache-manager \
    --speculative-config '{"method":"dspark","num_speculative_tokens":5,"enforce_eager":false}' \
    --kv-transfer-config '{
        "kv_connector": "MultiConnector",
        "kv_role": "kv_consumer",
        "kv_connector_extra_config": {
            "connectors": [
                {
                    "kv_connector": "MooncakeConnectorV2",
                    "kv_role": "kv_consumer",
                    "kv_port": "30100",
                    "kv_connector_extra_config": {
                        "prefill": {
                            "dp_size": 1,
                            "tp_size": 1
                        },
                        "decode": {
                            "dp_size": 4,
                            "tp_size": 1
                        }
                    }
                },
                {
                    "kv_connector": "AscendStoreConnector",
                    "kv_role": "kv_consumer",
                    "kv_connector_extra_config": {
                        "backend": "memcache"
                    }
                }
            ]
        }
    }' \
    --additional-config '{
        "ascend_compilation_config": {"enable_npugraph_ex": true,"enable_static_kernel": false},
        "enable_cpu_binding": true,"multistream_overlap_shared_expert": true,"recompute_scheduler_enable": true,"enable_shared_expert_dp": true,"combine_quant_mode": 4
    }' \
    2>&1 | tee "/data/30.0-dsv4-0731-deploy/dsv4_1P1D_d_memcache_dp${4}.log"
```

### 准备启动脚本start_p_memcache_0.30.sh和start_d_memcache_0.30.sh

> 脚本中的 `--dp-address 100.100.135.85` 需替换为本节点实际 IP（与部署脚本中的 `local_ip` 一致），否则 P/D 进程间无法建立连接。

P节点start_p_memcache_0.30.sh

```
#!/bin/bash
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)" || exit 1
cd "$SCRIPT_DIR" || exit 1
export MEMCACHE_CONFIG_DIR=/data/30.0-dsv4-0731-deploy
export INSTALL_PATH=/usr/local/python3.12.16/lib/python3.12/site-packages
export MMC_LOCAL_CONFIG_PATH="$MEMCACHE_CONFIG_DIR/mmc-local.conf"
export LD_LIBRARY_PATH="$INSTALL_PATH/memcache_hybrid/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PYTHONHASHSEED=0
nohup python3 "$SCRIPT_DIR/launch_online_dp.py" \
    --script "$SCRIPT_DIR/vllm_0731_serve_p1.sh" \
    --dp-size 1 --tp-size 1 --pcp-size 4 --dp-size-local 1 --dp-rank-start 0 \
    --dp-address 100.100.135.85 --dp-rpc-port 12321 --vllm-start-port 9000 \
    > "$SCRIPT_DIR/dsv4_1P1D_p_memcache.launcher.log" 2>&1 &

```

D节点start_d_memcache_0.30.sh

```
#!/bin/bash
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)" || exit 1
cd "$SCRIPT_DIR" || exit 1
export MEMCACHE_CONFIG_DIR=/data/30.0-dsv4-0731-deploy
export INSTALL_PATH=/usr/local/python3.12.16/lib/python3.12/site-packages
export MMC_LOCAL_CONFIG_PATH="$MEMCACHE_CONFIG_DIR/mmc-local.conf"
export LD_LIBRARY_PATH="$INSTALL_PATH/memcache_hybrid/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PYTHONHASHSEED=0
nohup python3 "$SCRIPT_DIR/launch_online_dp.py" \
    --script "$SCRIPT_DIR/vllm_0731_serve_d1.sh" \
    --dp-size 4 --tp-size 1 --pcp-size 1 --dp-size-local 4 --dp-rank-start 0 \
    --dp-address 100.100.135.85 --dp-rpc-port 12325 --vllm-start-port 9001 \
    > "$SCRIPT_DIR/dsv4_1P1D_d_memcache.launcher.log" 2>&1 &
```

### 依次启动推理服务

执行以下命令启动 PD 分离推理服务：

```bash
bash start_p_memcache_0.30.sh
bash start_d_memcache_0.30.sh
```

### 通过proxy对外提供服务ip和端口

脚本从容器中的/vllm-workspace路径下的版本文件中中获取：

```
root@localhost:/vllm-workspace# find -name load_balance_proxy_server_example.py
./vllm-ascend/examples/disaggregated_prefill_v1/load_balance_proxy_server_example.py
```

创建proxy_0731_1p1d.sh脚本，拉起代理转发服务，脚本内容如下：

> 脚本中的 `--host`、`--prefiller-hosts`、`--decoder-hosts` 均为本节点实际 IP，需替换为与 `local_ip` 一致的值（此项为单机部署，P/D 共用一个 IP）。

```
#!/bin/bash

nohup python3 /vllm-workspace/vllm-ascend/examples/disaggregated_prefill_v1/load_balance_proxy_server_example.py \
    --port 3999 \
    --host 100.100.135.85 \
    --prefiller-hosts \
        100.100.135.85 \
    --prefiller-ports \
        9000 \
    --decoder-hosts \
        100.100.135.85 100.100.135.85 100.100.135.85 100.100.135.85 \
    --decoder-ports \
        9001 9002 9003 9004 \
    > /data/30.0-dsv4-0731-deploy/proxy_memcache.log 2>&1 &

```

P/D 的 launcher 通过 `nohup ... &` 后台启动，命令返回时模型仍在加载。proxy 仅按 `--max-waiting-retries`（默认 3 次）和 `--waiting-retry-interval`（默认 10s）轮询后端 `/models`，未就绪的后端会被丢弃且不再重试，因此需先等待 P 的 9000 与 D 的 9001-9004 全部就绪，再拉起 proxy。可在容器内执行以下命令等待：

```bash
local_ip=100.100.135.85  # 修改为实际节点IP
for port in 9000 9001 9002 9003 9004; do
    until curl -sf "http://$local_ip:$port/models" > /dev/null; do
        echo "waiting for port $port ..."
        sleep 10
    done
done
```

创建好脚本后，执行以下命令拉起代理服务：

```bash
bash proxy_0731_1p1d.sh
```

## 性能测试

在650E单机上，基于DeepSeek-V4-Flash-0731模型、PD分离架构（4卡 Prefill + 4卡 Decode），对MemCache前缀缓存进行了4组场景的性能测试。有缓存测试数据的前缀数量种类是并发数量一半，90%前缀重复，--dp 1预热前缀测试，模拟多用户多种前缀AI Coding场景。主要结果：

| 场景         | Input Len | 实际 并发 | 有无缓存   | TTFT(ms) | TTFT降幅 | 输出吞吐(token/s) | 输出吞吐提升 |
| ------------ | --------- | --------- | ---------- | -------- | -------- | ----------------- | ------------ |
| 64K × 20CC   | 65536     | 17.49     | 无缓存     | 42,698   | /        | 372.9             | /            |
| 64K × 20CC   | 65536     | 18.19     | **有缓存** | 2,983    | 93.0%    | 1647.7            | 341.9%       |
| 64K   × 30CC | 65536     | 26.58     | 无缓存     | 61,202   | /        | 410.4             | /            |
| 64K  × 30CC  | 65536     | 26.79     | **有缓存** | 4,514    | 92.6%    | 2076.3            | 405.9%       |
| 128K × 20CC  | 131072    | 17.70     | 无缓存     | 96,390   | /        | 179.2             | /            |
| 128K × 20CC  | 131072    | 18.21     | **有缓存** | 12,419   | 87.1%    | 1035.9            | 478.1%       |
| 128K  × 30CC | 131072    | 26.23     | 无缓存     | 135,694  | /        | 191.0             | /            |
| 128K  × 30CC | 131072    | 26.77     | **有缓存** | 18,677   | 86.2%    | 1038.9            | 444.0%     |

作者：张贵楠、余弦
