# BENCH.md — 端到端延迟基准

## 1. 测什么

AI 客户端调一个 MCP 工具，从发出到收到响应要多久。链路：

```
MCP client -> memko-mcp -> adb forward -> agentd -> KO -> 回程
```

测的是**整条链**，不是设备侧单函数耗时（那由 `tests/integration/lat_probe.py` 覆盖）。
选端到端的理由：AI 感知的就是这个数，中间任何一段变慢都会被算进去。

## 2. 怎么跑

```bat
scripts\benchmark.bat
```

前置：设备在线、agentd 在跑、`adb forward tcp:34127` 已建立（`deploy.ps1` 会建）。

```powershell
python tests\bench\bench_mcp.py              # 默认迭代次数
python tests\bench\bench_mcp.py --iters 50   # 改迭代次数
```

脚本输出英文表头：它会被 cmd（GBK）和 pwsh（UTF-8）两种终端调用，中文表头在
其中一边必然乱码。中文说明在本文。

## 3. 基线（2026-12-05）

环境：

- 设备 `134d2f8`，Redmi myron，内核 `6.12.69-android16-6-4k`
- `rw-driver.ko` `ED996D22…`、`brk-driver.ko` `7EC6203F…`、`memko-agentd` `41708B77…`

| tool | measures | n | ok | p50 | p95 | max |
|---|---|---:|---:|---:|---:|---:|
| `memko_kernel_status` | 驱动通道往返（每次带 KO 自检） | 100 | 100 | 1.1 ms | 2.2 ms | 3.7 ms |
| `memko_list_processes` | 进程枚举（读 `/proc`，不 attach） | 20 | 20 | 38.9 ms | 42.5 ms | 58.1 ms |

读法：

- `memko_kernel_status` 的 1 ms 是**驱动通道的下限**——只做一次 ioctl 往返加自检，
  不含任何搜索。AI 每轮对话的固定开销以此为底。
- `memko_list_processes` 的 39 ms 主要花在遍历 `/proc` 与读每个进程的 `cmdline`，
  与本机进程数正相关。设备上有 400+ 进程时属正常范围。

## 4. 已知缺口（没测，不假装测过）

| 指标 | 为什么没测 |
|---|---|
| 精确搜索 1 / 10 / 100 MB 耗时 | 需要 attach 一个稳定目标进程；仓库没有测试靶子，临时造的会留残留进程 |
| `get_results` 10000 条的耗时 | 同上（得先有搜索结果） |
| 冻结 256 槽满载时一轮重写耗时 | 同上（得先冻满 256 条） |
| `pointer_chain` 单次耗时 | 同上 |

`PROJECT_MAP` 记录了单帧上限（1 MiB）与 `get_results` 10000 条的体积（510–740 KB），
但**没有耗时**。补这一块要先解决「稳定测试靶子」：可行方向是让
`tests/integration/itest.c` 派生一个常驻子进程当目标，bench 复用它并负责杀掉。

## 5. 回归警戒

暂不设阈值。先积累几轮基线，确认同设备同 `.ko` 下的波动范围——当前重复跑
`memko_kernel_status`，p50 在 0.7–1.1 ms 之间浮动，属噪声。有了稳定基线再定警戒线，
否则阈值本身会成为假警报来源。
