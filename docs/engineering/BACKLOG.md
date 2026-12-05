# BACKLOG.md — 未闭环待办

> 只留现在仍然成立的条目。已完成批次的历史与实测数据在
> [../archive/DELIVERY_LOG_2026H2.md](../archive/DELIVERY_LOG_2026H2.md)。
> 优先级：P0 收益明确且改动小；P1 收益明确但成本中等；P2 需要架构级权衡。

## P0 · GG-TOUCH 驱动侧未实现（功能被止血）

现状：`memko_ghost_tap` / `memko_ghost_swipe` 在 agentd 侧被 `GGTOUCH_DRIVER_AVAILABLE=0` 挡住，
直接返回 `GGERR_DEGRADED` 并写清原因，**不会真的发命令**。

原因有两层：

1. 命令号撞车。`RWPROC_CMD_GGTOUCH_TAP = 15`，而驱动头文件第 15 项是
   `CMD_UNHIDE_KERNEL_MODULE`。放开就是把触摸参数当 UNHIDE 发出去，把隐藏模块暴露出来，
   副作用与意图相反。
2. 驱动里没有 input 设备。`ko/` 快照与工作副本都没有 `input_register_device` 调用，
   两个 .ko 按字节搜 `gg-ghost` / `input_event` / `GGTOUCH` 全 0 命中。

实现规格（上机时照做）：

1. 先把 UNHIDE 挪到 20 以后，腾出 15/16，否则永远是一条命令两种语义。
2. 模块 init 里 `input_allocate_device` + `input_register_device`，设备名 `gg-ghost`，
   需要 `ABS_X`/`ABS_Y` + `BTN_TOUCH`（单点）或 `ABS_MT_*`（多点）。
3. 入参是 display 坐标，驱动内换算 raw（按设备触摸范围配置）。
4. tap：`input_report_key` → `input_sync` → 等 `hold_ms` → 抬起。
   **不能在 proc 写回调里 sleep**，用 workqueue 或定时器排队。
5. swipe 按 `ms` 分段插值，每段 report + sync，同样不能忙等。
6. 两次 tap 可能并发，需要锁。
7. 验证顺序：`getevent -pl` 能看到设备 → `dumpsys input` 出现 → 应用真收到点击 → 再放开宏。

开工前置：vermagic 必须 `6.12.69-android16-6-4k ... aarch64`；现有 .ko 的 `__versions`
长度为 0，说明符号版本检查不拦这种模块，不必复刻厂商 `Module.symvers`；但 out-of-tree
编译仍需 `android16-6.12` 的 GKI 源码树（本机已备 `/root/kernel_common-android16-6.12`）。

实际影响：没有内核级注入时，libGDX 这类引擎的确认按钮对 `input tap` / `sendevent` 无响应
（键盘 `keyevent 66` 可以），靶场演练只能停在"手动点一次进游戏"。

## P1 · 驱动读路径合并连续物理页

现状：`fast_read_linear` 每页一次 `kmap_local_page` + `memcpy`，物理读部分 559ns/页。
pagemap 在本机能读到真实 pfn（未被屏蔽）。

做法：用 pagemap 的 pfn 判断连续物理页，一次 `memcpy` 跨多页。预期物理读 1.5~2×
（全量搜索 0.19s → 0.12s 量级）。

**风险高**：这块是"设备重启"和"静默漏读"两次事故的现场。改完必须跑 `check_stealth` +
`run_itest` + 64KB 区间集合比对，且要在驱动侧改（`ko/` 与工作副本同步）。

## P1 · `memko_pointer_path` 真机验证

单测覆盖了链构造（三级链 offset 逐个核对），真机上的链质量与耗时没有记录。
设备接上后按 [POINTER_PATH.md](POINTER_PATH.md) 走一遍：UE4 游戏 → 搜稳定 dword →
`depth=2, module="libUE4.so"` → 用 `memko_pointer_chain` 从锚点重走 `expr` 确认可复现。

## P2 · 驱动主动塞 fd（彻底去掉 proc 节点）

proc 节点必须保留（`fd_install` 只能由用户态触发，节点是唯一入口与重连入口），
key 也因此不能随机化。

做法：模块参数传 pid，init 时 `task_work_add` 往目标进程塞 fd，节点建完即删。
代价：agentd 重启后 pid 变了就失效，必须重新 insmod（隐藏模块 rmmod 不了，只能装不同
模块名的副本）。**这是换一种运维约束，不是纯收益。**

## P2 · 多结果集（多客户端各看各的）

现状 `g_eng` 单例：UI 一 attach 就把 AI 的模糊基线 `session_drop` 掉，
AI 侧表现为 `refine failed (search first?)`。要支持需要把结果集按连接记账，
属于引擎层改造。目前靠"用之前先跟人说别在 UI 里 attach"规避。

## 已闭环（留一行，细节见归档）

- **写 COW 页返回 0 字节**：`h_write` 接受 `force`（默认 0），`driver_write_force` 已实现并在
  真机验证——COW 页 `force=1` 写成功、设备不 panic。**但样本只有两次，force 只该由显式
  请求触发，不设默认值**；PC schema 暂不暴露。
- **分片半帧语义**：`read_full_frame` 分片中途失败返回专属码 `-5`，对外
  `GGERR_NO_DEVICE` + `OutcomeUnknown`（不重放），`last_error` 带已重组字节数。
  用例 `test_wire_malformed.cpp` C7/C8/C9。
- **断点模块产物缺失**：已不成立，`build/ko_built/` 两个 .ko 齐全。

## 明确不做

- **CFI 补丁还原**：检查在内核侧调用点，模块编译期管不到；关掉直接 panic。
- **搜索结果自动刷新值**：每帧重读几百个地址会打满设备 IO，且读会触发缺页干扰目标。
  要刷新用 `memko_results_refresh` 手动触发。
- **UI 做 watch/断点面板**：低频操作，ARM64 只有 6 个断点槽，误点一下就把槽占满。
- **`benchmark.bat` 补源码**：设备 IO 抖动大于被测差异，撑不起稳定基准。

## 性能基线（改优化前先看）

目标 system_server（10,193 个映射），设备 134d2f8 / 6.12.69：

| 场景 | 数值 | 条件 |
|---|---|---|
| 精确全量搜索 region=all | 498ms（min 316ms） | dword 不存在，扫完不截断 |
| 精确全量搜索 region=writable | 291ms（min 225ms） | 同上 |
| 精确搜索命中截断 | 19.5ms | 到 100000 上限即停，不代表全量 |
| 模糊首次扫描（256MB 快照） | 211~310ms | 6710 万元素 |
| 模糊 refine | 260ms | 全量重读，未按候选页优化 |
| get_results 10000 条 | 69~89ms | 约 850KB JSON |
| 读 4KB / 64KB / 256KB | 2.3 / 20.8 / 93ms | USB 转发，约 2.8MB/s |
| wire 单点读写 | 0.44~0.46ms | 修 Nagle 前是 40ms |
| pointer_scan 单目标 | 280ms | cap 5000；修 pagemap 前 11.7s |
| `filter_results`（29230 条） | 23ms | |
| `screen_diff`（81×37） | 133~186ms | 首帧 1.07s 是 screencap 冷启动 |
| 驱动单页成本 | walk 357ns + phys 559ns | 逐页 4KB |

响应体积：只有 `TARGET_INFO` 会触发分片（1,060,703 字节 / 2 帧）；`HEX_DUMP` 被 256KB
单次读上限钳住、`GET_RESULTS` 被 10000 条钳住，都够不到 1MiB。
