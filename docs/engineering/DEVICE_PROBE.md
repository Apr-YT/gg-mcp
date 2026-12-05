# DEVICE_PROBE.md — 不过 MCP 直接读设备内存

> 脚本 `scripts/device_probe.py`（只读语义：read / dump / search / ptrscan / chain / disasm
> 都不改目标）。配套 `scripts/mcp_probe.py` 走 MCP 层自检。

## 前置

1. 设备上 agentd 在跑（进程名被伪装成 `gdm`），两个模块已 insmod
2. `adb forward tcp:34127 tcp:34127`
3. 握手密钥：设备 `/data/adb/GG-Ghost/wire.key`（root 读）

```powershell
adb shell "su -c 'cp /data/adb/GG-Ghost/wire.key /data/local/tmp/wire.key'"
adb pull /data/local/tmp/wire.key D:\tmp\wire.key
```

## 三种粒度

**读一段**（确认值、看结构头）：

```powershell
python scripts/device_probe.py --key-file wire.key --attach <pid> read 0x7f896d9000 --len 64
```

返回 `{"hex":"7f454c46...","bytes":64}`。`bytes` 是实际读到的字节数，**读不到时是 0 并带
note**（页未驻留 / 非可读映射），不是全零。

**整片 dump**：

```powershell
python scripts/device_probe.py --key-file wire.key --attach <pid> dump 0x7f00000000 --len 1048576 --out D:\tmp\region.bin
```

按 4KB 分块读再拼文件。第一块读不到就停，打印 `read stopped at +0x...` 和原因。
USB 转发实测约 2.8MB/s：1MB 约 0.4 秒，100MB 要半分钟以上。

**定位结构**：

```powershell
# 精确搜（byte/word/dword/qword/float/double/bytes）
python scripts/device_probe.py --key-file wire.key --attach <pid> search 333 --type dword

# 组合搜索："20;20::4" = 两个相邻 dword 都是 20，窗口 4 字节
python scripts/device_probe.py --key-file wire.key --attach <pid> search "20;20::4" --type dword

# 反查引用
python scripts/device_probe.py --key-file wire.key --attach <pid> ptrscan 0x7525c37000 --lookback 1048576
python scripts/device_probe.py --key-file wire.key --attach <pid> chain 0x7525c37fd0 --depth 4
```

refine 只能走 wire 直连或 MCP——`device_probe` 的 search 子命令不带 refine。

## 辅助

```
info                       设备信息 + 内核状态（驱动是否 OK）
ls --filter system         进程列表（按名字过滤）
resolve 0x62bddb62d0       地址 → 模块/偏移/符号
disasm 0x62bde062d0 --len 32   ARM64 反汇编（设备端 Capstone）
```

## 批量

`device_probe` 是单次命令，批量在 Python 里直接调 `wire_probe.Client`：

```python
from wire_probe import Client
c = Client(timeout=300)
c.call(42, {"key": key, "frag": 1})                                   # AUTH
c.call(4, {"pid": pid})                                               # ATTACH
c.call(8, {"type": "dword", "value": "333", "region": "anonymous"})   # SEARCH
page = c.call(13, {"offset": 0, "limit": 100})[2]                     # GET_RESULTS
```

三条纪律：

- **一次连接内做完所有操作**。`attach` 会 `results_clear`，换连接重 attach 就清空了
  上一次的搜索结果。
- 读大区域用 4KB 分块循环，别一次要 1MB（单帧上限 1MiB，驱动单次读也有上限）。
- 读失败（`bytes==0`）说明该页未驻留或不可读，不是全零。

## 注意

- **模糊搜索有快照上限**（256MB）。大内存游戏上 `UNKNOWN_INIT` 会报 `skipped_bytes`，
  "搜不到"可能只是"没扫"。
- **联机游戏的数据是服务端权威**：实时值可能很快被同步覆盖，静态结构（地图、配置、
  对象布局）才是稳的。
- 上面这些操作都不写目标内存；要写就走 `memko_write` 那条有 safe_mode 与审计的路径。
