# device_probe.py — 扒数据操作手册

> 用途：不经 MCP、不经面板，直接从 PC 读设备内存。**只读路线**，不改目标。
> 脚本：`scripts/device_probe.py`｜配套：`scripts/mcp_probe.py`（走 MCP 层自检）

## 前置

1. 设备上 agentd 在跑（`gdm` 进程），模块已 `insmod`
2. `adb forward tcp:34127 tcp:34127`
3. 拿到握手密钥：设备 `/data/adb/GG-Ghost/wire.key`（root 读），本地存一份

```powershell
# 取密钥（root）
adb shell "su -c 'cp /data/adb/GG-Ghost/wire.key /data/local/tmp/wire.key'"
adb pull /data/local/tmp/wire.key D:\tmp\wire.key
```

## 三种粒度

### 一、连读：读一段就够（确认值、看结构头）

```powershell
python scripts/device_probe.py --key-file wire.key --attach <pid> read 0x7f896d9000 --len 64
```

返回 `{"hex":"7f454c46...","bytes":64}`。`bytes` 是实际读到的字节数，
**读不到时是 0 并带 note**（页未驻留 / 非可读映射），不是全零。

### 二、整片 dump：把一段内存搬到本地

```powershell
python scripts/device_probe.py --key-file wire.key --attach <pid> dump 0x7f00000000 --len 1048576 --out D:\tmp\region.bin
```

内部按 4KB 分块读（单次读也有上限），拼成文件。遇到第一块读不到就停，
会打印 `read stopped at +0x...` 和原因。**大区域要算时间**：USB 转发实测约
2.8MB/s，1MB 约 0.4 秒，100MB 要半分钟以上。

### 三、定位结构：先搜值再收敛

```powershell
# 1) 精确搜（type: byte/word/dword/qword/float/double/bytes）
python scripts/device_probe.py --key-file wire.key --attach <pid> search 333 --type dword

# 2) 回游戏里动一下，再用 refine 收敛（changed/increased/decreased/unchanged）
#    注意：refine 只能用 wire_probe 或 MCP，device_probe 的 search 子命令不带 refine

# 3) 拿地址读周边
python scripts/device_probe.py --key-file wire.key --attach <pid> read 0x1fa1bdf --len 256
```

组合搜索（连续多个值，定位结构体字段）：

```powershell
# "20;20::4" = 两个相邻 dword 都是 20，窗口 4 字节
python scripts/device_probe.py --key-file wire.key --attach <pid> search "20;20::4" --type dword
```

反查引用（找"谁指向这个地址"）：

```powershell
python scripts/device_probe.py --key-file wire.key --attach <pid> ptrscan 0x7525c37000 --lookback 1048576
python scripts/device_probe.py --key-file wire.key --attach <pid> chain 0x7525c37fd0 --depth 4
```

## 辅助

```powershell
info                     # 设备信息 + 内核状态（驱动是否 OK）
ls --filter system       # 进程列表（按名字过滤）
resolve 0x62bddb62d0     # 地址 -> 模块/偏移/符号
disasm 0x62bde062d0 --len 32   # ARM64 反汇编（设备端 Capstone）
```

## 批量扒的写法

`device_probe` 是单次命令，批量要在 Python 里直接调 `wire_probe.Client`
（或复制 `device_probe.py` 里的 `Client` 类）。要点：

- **一次连接内做完所有操作**。`attach` 会 `results_clear`，换连接重 attach
  就把上一次的搜索结果清空了（踩过）。
- 读大区域用 4KB 分块循环，别一次要 1MB（单帧上限 1MiB，且驱动单次读有上限）。
- 读失败（`bytes==0`）说明该页未驻留或不可读，**不是全零**。

```python
from wire_probe import Client
c = Client(timeout=300)
c.call(42, {"key": key, "frag": 1})   # AUTH
c.call(4, {"pid": pid})                # ATTACH
c.call(8, {"type": "dword", "value": "333", "region": "anonymous"})   # SEARCH
page = c.call(13, {"offset": 0, "limit": 100})[2]                     # GET_RESULTS
```

## 注意

- **只读不写**就是安全的：`read` / `dump` / `search` / `ptrscan` / `chain` / `disasm`
  都不会改目标进程。
- **模糊搜索有快照上限**（默认 256MB）。大内存游戏上 `UNKNOWN_INIT` 会报
  `skipped_bytes`，说明有一大段没扫到 —— "搜不到"可能只是"没扫"。
- **联机游戏的数据是服务端权威**：扒下来的实时值可能很快被同步覆盖；
  静态结构（地图、配置、对象布局）是稳的。
- **`--attach` 会清空结果集**，连续做「搜 → 收敛 → 取结果」必须同一连接。
