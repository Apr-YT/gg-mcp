# BACKLOG.md — 未闭环待办

> 只留现在仍然成立的条目。已完成批次的历史与实测数据在
> [../archive/DELIVERY_LOG_2026H2.md](../archive/DELIVERY_LOG_2026H2.md)。
> 优先级：P0 收益明确且改动小；P1 收益明确但成本中等；P2 需要架构级权衡。

## 已闭环 · 内核虚拟触摸（2026-12-06）

`memko_ghost_tap` / `memko_ghost_swipe` 已全链路落地并真机验证：命令码
`MC_TOUCH_TAP=53` / `MC_TOUCH_SWIPE=59`，agentd `driver_touch_*` 真发命令，
`getevent` 抓到完整 DOWN/UP 事件流。实现细节、坐标口径与验收记录见 [TOUCH.md](TOUCH.md)。

第二版改为**不注册 input 设备**：复用真实触屏 `focaltech_ts` 的 `input_dev` 注入
B 协议事件，多设备枚举面的四处痕迹全部消失；虚拟设备只作降级路径。改动已编译通过，
真机判据见 [TOUCH.md](TOUCH.md) §9.1。

## P1 · 驱动读路径合并连续物理页

现状：`fast_read_linear` 每页一次 `kmap_local_page` + `memcpy`，物理读部分 559ns/页。
pagemap 在本机能读到真实 pfn（未被屏蔽）。

做法：用 pagemap 的 pfn 判断连续物理页，一次 `memcpy` 跨多页。预期物理读 1.5~2×
（全量搜索 0.19s → 0.12s 量级）。

**风险高**：这块是"设备重启"和"静默漏读"两次事故的现场。改完必须跑 `check_stealth` +
`run_itest` + 64KB 区间集合比对，且要在驱动侧改（`ko/` 与工作副本同步）。

## 已闭环 · `memko_pointer_path` 真机验证

真机在 `com.tencent.tmgp.pubgmhd`（libUE4.so 基址 `0x73e0809000`）验过：
从 libUE4.so rw 段取真实指针作 target，`depth=2, module="libUE4.so", lookback=4096`
出 11 条链、anchors=7、耗时 0.6–0.7s；`memko_read` 值与链一致，
`memko_pointer_chain` 从锚点正走落到同一 target，重跑 `expr` 不变。细节见
[POINTER_PATH.md](POINTER_PATH.md) §4。

## P2 · 驱动主动塞 fd（彻底去掉 proc 节点）

proc 节点必须保留（`fd_install` 只能由用户态触发，节点是唯一入口与重连入口），
key 也因此不能随机化。

做法：模块参数传 pid，init 时 `task_work_add` 往目标进程塞 fd，节点建完即删。
代价：agentd 重启后 pid 变了就失效，必须重新 insmod（隐藏模块 rmmod 不了，只能装不同
模块名的副本）。**这是换一种运维约束，不是纯收益。**

## P2 · 触摸坐标倍率取整偏差

驱动里 `raw = display * (RAW_MAX / DISPLAY_MAX)`，`119999/1200` 与 `260799/2608` 都是
整数除法得 99（不是 100）。实测 `x=600 → 59400`、`x=900 → 89100`，右边缘 1199 落在
118701，按真实触屏比例应约 119900，末端约 1% 系统性偏小。

点击目标通常 ≥100px，目前不影响命中；要精确改成 `min(x * 100, RAW_MAX)` 即可，
代价是重编 KO + 重新部署 + 重启（隐藏模块 rmmod 不了）。优先级低。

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
