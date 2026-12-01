# BACKLOG.md — 未闭环待办

> 基线：`3de08a2`（2026-11-27）｜数字口径见 [PROJECT_MAP.md](PROJECT_MAP.md)｜本文性质：**待办（现状）**
>
> 只留**现在仍然成立**的条目。已完成的 2026-10-23 ~ 11-12 各批改动（含动机与实测数据）
> 整篇冻结在 [../archive/DELIVERY_LOG_2026H2.md](../archive/DELIVERY_LOG_2026H2.md)，
> 想查"当时为什么这么改"去那里，不要在本文补历史。
>
> 优先级：**P0** 收益明确且改动小；**P1** 收益明确但成本中等；**P2** 需要架构级权衡。

## 最近一次真机验证（2026-12-01，设备 134d2f8 / 25102RKBEC / Android 17 / 6.12.69）

环境：`install_ko.sh` 加载 rwNova33 + rwNova 成功（SELinux 临时 permissive 后已恢复），
`start_agentd.sh start` 拉起 `gdm`，`driver self-test OK`，监听 127.0.0.1:34127。

已验证通过（走 wire 协议实测）：

| 项 | 结果 |
|---|---|
| PING / AUTH（含 `frag:1` 协商、ENC 滚动 XOR） | `{"pong":true,"agentd":"1.0.0"}` / `{"authed":true,"frag":1}` |
| KERNEL_STATUS | `state=1 kernel-driver, ko_loaded=true, ko_version=rwProcMem33` |
| DEVICE_INFO | arm64 / root / kernel-driver |
| LIST_PROCESSES | 正常返回 pid/name/comm/uid |
| ATTACH | pid 1 与 system_server 均成功 |
| MODULE_BASE | `system/lib64/bootstrap/libc.so` base=0x7f896d9000 |
| SEARCH dword 12345 @system_server anonymous | count=165，truncated=false，degraded=false |
| GET_RESULTS + READ_BYTES 回读 | `39300000` = 0x3039 = 12345，与命中值一致 |
| 驱动页表直读 | attach agentd 自身读 gdm 头 16B = `7f454c4602010100...`（ELF64） |
| WRITE（PTE 已可写页） | 写回原值返回 `{"bytes":4}`；COW 只读 PTE 页写不进（P1-4） |
| FREEZE / UNFREEZE | 冻结 0xdeadbeef 后 1s 读回 `efbeadde`，解冻后保持该值 |
| SEARCH_UNKNOWN_INIT + REFINE | 4,677,632 元素 / 0.03s；`refine(changed)` 剩 1,569，结果物化正确 |
| SEARCH type=bytes（AOB） | `7f454c46` 在 agentd 全映射命中 13 处（各 .so 的 ELF 头） |
| POINTER_SCAN | 对 heap 页 `0x7525c37000` 精确扫描命中多个 container；`lookback=1MiB` 命中更多 |
| POINTER_CHAIN | `0x7525c37fd0` → `0x7525c37000`（mapped, at_base）→ 读得 0，`stopped=null_pointer` |
| DISASSEMBLE | 设备端 Capstone 在 ELF entry (`base+0xe82d0`) 解出 `bti j` / `mov x29,#0` / `mov x30,#0` |
| WATCH set/poll/clear | system_server 16 线程断点设置成功（`bps=16`），poll 0 命中，clear 回收 |
| MCP stdio 全链路 | `initialize` + `gg_kernel_status` + `gg_list_processes` 经 gg-ghost-mcp.exe 正常返回 |
| 真实游戏靶场（Shattered Pixel Dungeon） | unknown-init 67,108,864 元素/0.28s → refine 669→62 → 取址读 `1041ba08` → 写 `13371337` 生效 |

发现的问题：写入对 COW 页返回 0 字节（P1-4，范围已钉死为「PTE 已可写页正常」）。

工具：以上验证全部用 scripts/device_probe.py 完成（不经 MCP 直连 wire），子命令 ping / info / ls / attach / read / search / results / disasm / ptrscan / chain / freeze / unfreeze / watch；前置只有 agentd 在跑 + adb forward tcp:34127。

**真实游戏上的两个观察（2026-12-01，Shattered Pixel Dungeon v4.0.3）**：

- **模糊快照上限会漏扫大部分内存**：游戏进程约 900MB，`UNKNOWN_INIT` 只覆盖
  67,108,864 个 dword（~256MB），响应里明确报
  `skipped_bytes: 839962624 / skipped_from: 0x15aaf000`。也就是说大内存游戏上
  "模糊搜索搜不到"可能只是"没扫到"，靠 `GG_FUZZY_MAX_BYTES` 调大或分区域搜。
- **`device_probe.py --attach` 会清空结果集**：`attach` 走 `results_clear`，
  所以每次新连接都拿不到上一次的搜索结果。要连续做
  「init → refine → 取结果」必须在同一连接内完成。
- **触摸注入进不去 UI 时，键盘事件可以**：Shattered PD 是 libGDX，`input tap`
  在「选英雄」确认按钮上无效（`sendevent` 直写 `/dev/input/event6` 也不行），
  但 `input keyevent 66`（ENTER）能直接确认并进入游戏。跨引擎调试时先试键盘。
- **批量改值会遇到只读页**：`SET_RESULTS all=true` 对 214 个 `20;20` 命中写 1，
  返回 `written: 57 / skipped: 157` —— 一大半页的 PTE 不可写（见 P1-4），
  真实游戏上「改一批」的成功率天然受限，不是命令坏了。
- **改 HP 有界面证据**：战士初始 HP/HT=20，搜 20;20::4 得 214 个候选，
  SET_RESULTS all=true value=1 后左上角血条从 20/20 变成 **1/1**。
  但反向（搜 1;1::4 命中 1175 个、改回 20，written 116 / skipped 1059）
  没能把血条改回去 —— 说明命中很依赖「当前值恰好唯一/页恰好可写」，
  第一轮成功、第二轮不成功是真实的概率问题，不是命令不稳定。

**分片可达性（2026-12-01 修正，先前结论错了）**：`GET_RESULTS` 单页硬上限
10000 条（`cmd_search.c` 的 `if (limit > 10000) limit = 10000`），响应 510,028 字节，
确实够不到单帧 1MiB；但 **`TARGET_INFO` 够得到** —— system_server 有 10,193 个映射，
响应超过 1MiB，agentd 直接走 `GGWF_MORE` 分片。实测对照：不处理分片的客户端在第
1,048,568 字节处 JSON 解析失败（"Unterminated string"），而 PC 端 `read_full_frame`
正常拼装。

所以分片不是死路径，P2-6 的中断语义是活代码；触发它只需要一个 maps 很大的进程。

各命令响应体积实测（attached system_server，2026-12-01）：

| 命令 | 响应字节 | 帧数 |
|---|---|---|
| DEVICE_INFO | 94 | 1 |
| KERNEL_STATUS | 353 | 1 |
| RESULT_COUNT | 45 | 1 |
| LIST_PROCESSES | 78,886 | 1 |
| MODULE_LIST | 188,161 | 1 |
| HEX_DUMP 请求 256KB | 524,313 | 1 |
| HEX_DUMP 请求 512KB/1MB/2MB | 524,313 | 1（都被单次读上限钳到 256KB） |
| TARGET_INFO | 1,060,703 | **2** |

只有 TARGET_INFO 会分片：HEX_DUMP 被 256KB 钳住、GET_RESULTS 被 10000 条钳住，
都够不到 1MiB。

## P0

### 1. GG-TOUCH 驱动源码未入库（2026-12-01 登记，未闭环）

**实测结论（2026-12-01，设备 134d2f8）**：

- 设备 `/data/adb/GG-Ghost/ko/rwNova33_6.12.69.ko` 43,144 B，SHA256 与仓库
  `build/ko/`、`build/ko_built/` 同名文件**完全一致**（`9EAF1622...`）——
  仓库那份就是设备上跑的那份，不存在"设备版更新"。
- 两个 .ko（含 `rwNova_6.12.69.ko` 65,080 B）按字节搜 `gg-ghost` /
  `input_event` / `GGTOUCH` 全部 0 命中；`ko/` 快照与 `build/rwProcMem33/`
  工作副本也没有任何 `input_register_device` 调用。
- 设备上 agentd 未运行、34127 端口未监听、模块未加载（`lsmod` 无 rwNova）。

**命令号撞车（更严重）**：`RWPROC_CMD_GGTOUCH_TAP = 15`，而驱动头文件第 15 项是
`CMD_UNHIDE_KERNEL_MODULE`（恢复模块在链表/sysfs 的可见性）。所以现在调
`gg_ghost_tap` 不是"功能不可用"，而是**把触摸参数当成 UNHIDE 参数发出去**，
把隐藏模块暴露出来 —— 副作用与意图相反。

**处理进度**：

- [x] 止血（2026-12-01）：`agentd/driver.c` 的 `driver_touch_tap` / `driver_touch_swipe`
  加 `GGTOUCH_DRIVER_AVAILABLE` 开关，**默认 0**，直接返回错误并把原因写进
  `last_error`，不再把 15 号命令发出去；`cmd_touch.c` 原样透传成
  `GGERR_DEGRADED` 消息。放开条件写在函数上方注释里。
- [ ] 实现驱动侧补丁（见下面的规格），再用 `GGTOUCH_DRIVER_AVAILABLE=1` 放开。

**驱动补丁实现规格（未实现，上机时照做）**：

1. 命令号先解决撞车：15 现在被 `CMD_UNHIDE_KERNEL_MODULE` 占着，补丁要用
   15/16 就得把 UNHIDE 挪走（建议挪到 20 以后），否则永远是一条命令两种语义。
2. 注册 input 设备：模块 init 里 `input_allocate_device` + `input_register_device`，
   设备名 `gg-ghost`；需要 `ABS_X`/`ABS_Y` + `BTN_TOUCH`（单点）或
   `ABS_MT_POSITION_X/Y` + `ABS_MT_SLOT`/`TRACKING_ID`（多点）。
3. 坐标换算：入参是 display 坐标，驱动内换算成 raw（用设备的触摸范围配置）。
4. tap：`input_report_key(BTN_TOUCH,1)` → `input_sync` → 等 `hold_ms` → 抬起。
   **不能在 proc 写回调里 sleep**，要用 workqueue 或定时器排队。
5. swipe：按 `ms` 分段插值，每段 `input_report_abs` + `input_sync`，同样不能在
   回调里忙等。
6. 并发：proc 节点写入是单次调用，但两次 tap 可能并发，需要锁。
7. 验证顺序（缺一不可）：`getevent -pl` 能看到 `gg-ghost` 设备 →
   `dumpsys input` 里出现 → 真实点击能被应用收到 → 再放开宏。
   内核模块加载失败会 panic，先用能在本地复现的路径逐条验证。

护栏：`scripts/check_ko_src_sync.py` 的 `[ggtouch] WARN` 与
`tests/unit/check_kernel_cmd_sync.py` 的已知分叉登记（已写清后果）。

**实际影响（2026-12-01 靶场实测）**：想跑「自动点击进游戏 → attach 搜值 → 改值」这条
演练链时，`input tap` 与 `sendevent` 直接写 `/dev/input/event6` 都能让部分按钮生效
（`进入地牢`、选头像），但「选英雄」的确认按钮对注入触摸无响应。没有 GG-TOUCH 这类
内核级注入，UI 自动化不可靠 —— 靶场演练只能停在「手动点一次进游戏」这一步。

**开工前置评估（2026-12-01）**：

- vermagic 硬要求：`6.12.69-android16-6-4k SMP preempt mod_unload modversions aarch64`
  （`CONFIG_LOCALVERSION="-4k"`、`CONFIG_ARM64_4K_PAGES=y`、`CONFIG_MODVERSIONS=y`）。
  设备 `/proc/config.gz` 已提取存到 `D:\Kiln\tmp\ggmcp-kernel-20261201\config.gz`。
- 好消息：现有 `rwNova33_6.12.69.ko` 的 `__versions` 段**长度为 0**，说明加载时
  符号版本检查并不拦这种模块 —— 只要能编出 vermagic 匹配的 .ko，就不必复刻
  厂商内核的 Module.symvers。
- 坏消息：仍需 `6.12.69-android16-6` 的 GKI 源码树（out-of-tree 模块编译必须有
  KDIR）。实测网络：WSL Ubuntu 里 HTTPS 到 github / android.googlesource 均超时，
  Windows 侧同样超时（SSH 到 GitHub 通但 mirror 仓库 2GB+ 不适合走 SSH 慢速克隆）。
- 工具链：WSL 有 gcc / make / bc / flex / bison，clang 18.1.3；NDK r30 是 clang 21。
  设备内核用 clang 19.0.1 编的，vermagic 不含编译器版本，18/21 理论上都能编，
  但没实测过。

**结论**：卡在源码获取这一步。要么先配好能访问内核源码的网络/代理，要么本机
备一份 `android16-6.12` 源码树。在那之前不写补丁代码 —— 写了也编不了、验不了。

## P0 历史批次（已全部闭环）

2026-10-23 那批 P0 六条（UI 分页、批量写入、`hwbp_proc.c` 死文件标注、
`rwproc_call_ex` out 长度契约、`search_range` 值宽度、wire 断线重连）已全部闭环，
记录见归档日志。

## P1

### 1. 驱动读路径合并连续物理页

现状：`fast_read_linear` 每页一次 `kmap_local_page` + `memcpy`，实测 559ns/页（物理读部分）。
`/proc/<pid>/pagemap` 在本机能读到真实 pfn（未被屏蔽）。

做法：用 pagemap 的 pfn 判断连续物理页，一次 `memcpy` 跨多页。预期物理读部分 1.5~2×
（精确全量搜索 0.19s → ~0.12s 量级）。

**风险高**：这块是"设备重启"和"静默漏读"两次事故的现场。改完必须跑
`check_stealth` + `run_itest` + 64KB 区间集合比对，且要在驱动侧（`ko/` + `build/rwProcMem33/`
同步）改，不是 agentd 层能做的。

### 2. `gg_pointer_path` 真机验证

单测覆盖了链构造（三级链 offset 逐个核对），但**真机上的链质量与耗时没有记录**。
设备接上后按 `POINTER_PATH.md` §四 走一遍：UE4 游戏 → 搜稳定 dword → `depth=2,
module="libUE4.so"` → 用 `gg_pointer_chain` 从锚点重走 `expr` 确认可复现。

### 3. 断点模块产物缺失 — **已不成立（2026-12-01 复核）**

`build/ko/` 现在有两个产物：`rwNova33_6.12.69.ko`（43,144 B）与断点模块
`rwNova_6.12.69.ko`（61,248 B），均为 2026-11-27 23:31 产出；更早一份
`build/ko_built/rwNova_6.12.69.ko` 是 65,080 B（11-28 14:23）。
硬性验收仍要在真机上按 `TOOLCHAIN.md` §7 重跑一次才算数，但"产物不在"这一条
不再成立。

### 4. 写入对 COW 页返回 0 字节（2026-12-01 真机发现）

现象：`gg_write` 往 system_server 的匿名可写区（VMA 有 `VM_WRITE`、页也驻留）写 4 字节，
驱动返回 0 字节，agentd 报 `short write: 0 of 4 bytes`；同一地址 `READ_BYTES`
能读回 `39300000`。也就是 **VMA 可写、页驻留，但 PTE 是只读的 COW 页**。

根因（读源码确认）：`rwProcMem_module.c` 的 `OnCmdWriteProcessMemory` 在
`is_force_write == false` 时要求 `is_pte_can_write(pte)`，COW 页只读就 `break`，
`write_size` 停在 0；而 `agentd/driver.c` 的 `rwproc_write_mem` 固定传
`is_force = 0`，`h_write` 也没暴露 force。

**补充实测（范围钉死）**：对 agentd 自身 207 个映射逐个试读，找到第一个驻留的
rw 匿名页（`0x7525c37000`）写回原值，返回 `{"bytes":4}` 成功。说明**非 force 写在
「PTE 已可写」的页上完全正常**，写不进的只有 COW/只读 PTE 页。这是能力边界而不是
写功能损坏 —— 游戏里改「目标进程自己刚写过」的数值通常不受影响。

修法（**2026-12-01 已实现 + 真机验证**）：`agentd` 加了 `driver_write_force()`，
`h_write` 接受 `force` 字段（默认 0，与旧行为完全一致；冻结线程仍走非 force 路径）。

真机实测（134d2f8）：

- COW 页 `0x20dcd24`：非 force 写 `short write: 0 of 4`；`force=1` 写返回
  `{"bytes":4}` 成功，**设备未 panic、agentd 未重启**。
- agentd 自身可写页写 `0xcafebabe`，读回 `bebafeca`（小端），确认真的落盘，
  再 force 写回原值复原。

结论：force 写在这台内核上可用。**但样本只有两次**，且「force 读会 panic」的历史
记录仍在 —— force 只该由显式请求触发，不要设成默认值。PC 端 schema 暂未暴露 `force`
（保持接口不变），需要时再加。

## P2

### 5. 驱动主动塞 fd（彻底消除 proc 节点）

现状：proc 节点必须保留（`fd_install` 只能由用户态触发，节点是唯一入口 + 重连入口），
key 也因此不能随机化。

做法：模块参数传 pid，init 时 `task_work_add` 往目标进程塞 fd，节点建完即删。
代价：agentd 重启后 pid 变了就失效，必须重新 insmod（且隐藏模块 rmmod 不了，只能装不同
模块名的副本）。**这是换一种运维约束，不是纯收益。**

### 6. 失败语义：半帧 — **2026-12-01 闭环**

已定义并落地（`server/device/wire.cpp` 的 `read_full_frame` + `call`）：

- 分片中途 IO 失败返回专属码 `-5`，不再并回普通的 `-1/-2`；
- 对外回 `GGERR_NO_DEVICE`，`CallOutcome` 记 `OutcomeUnknown`（**不重放**）；
- `last_error` 带已重组字节数（`fragmented response broke at N bytes`）；
- 半截 payload 不交给上层；分片 seq/cmd 错位与累计超 8MiB 仍归 `ProtocolError`，
  但错误消息区分"分片非法"与"整帧非法"。

回归用例见 `tests/unit/test_wire_malformed.cpp` C7/C8/C9。

## 明确不做（附理由）

- **CFI 补丁还原**：检查在内核侧调用点，模块编译期管不到；关掉直接 panic。
- **搜索结果自动刷新值**：每帧重读几百个地址会让设备 IO 打满，且读会触发缺页干扰目标。
  要刷新用 `gg_results_refresh` 手动触发。
- **UI 里做 watch/断点面板**：低频操作，且 ARM64 只有 6 个断点槽，误点一下就把槽占满。
  这类操作留在 MCP 侧，带显式参数和清理步骤。
- **`benchmark.bat` 补源码**：当前收益不足以撑起一套稳定基准（设备 IO 抖动大于被测差异）。

## 数据留档（做优化前先看这些基线）

> 2026-10-23 ~ 11-12 在 `134d2f8` / 6.12.69 上实测，非本轮复测。

| 场景 | 当前 | 备注 |
|---|---|---|
| 精确全量搜索（341MB / systemui） | 0.19~0.22s | 结果 2 万条量级 |
| 精确全量搜索（585MB / 微信） | 0.24~0.46s | 结果 2000~2500 条（writable 0.31s） |
| 模糊首次扫描（256MB 快照） | 0.31s | 6710 万元素 |
| 模糊 refine | 0.26s | 全量重读，未按候选页优化 |
| wire 单点读写 | 0.44~0.46ms | 直连；修 Nagle 前是 40.0ms |
| wire 读 64KB / 256KB | 24ms / 93ms | 受 USB 带宽限制（~2.8MB/s），非驱动 |
| pointer_scan（2833 目标） | 1.1s | 修 pagemap 前 11.7s |
| get_results 分页 10000 条 | 89ms | 850KB JSON |
| 驱动单页成本 | walk 357ns + phys 559ns | 逐页 4KB |
| `gg_filter_results`（29230 条） | 23ms | 真机实测 |
| `gg_result_count(summary)`（21481 条） | 29.5ms | 真机实测 |
| `gg_screen_diff`（全屏 81×37） | 133~186ms | 首帧 1.07s 是 screencap 冷启动 |

**2026-12-01 复测（新基线，条件不同不可直接对比）**：目标 system_server（10,193 个映射），agentd 13458，同一台 134d2f8。

| 场景 | 数值 | 条件 |
|---|---|---|
| 精确全量搜索 region=all | 498ms（min 316ms） | dword 0xCAFEBABE 未见值，扫完不截断 |
| 精确全量搜索 region=writable | 291ms（min 225ms） | 同上 |
| 精确搜索命中截断（value 0） | 19.5ms | 到 100000 上限即停，不代表全量 |
| 模糊首次扫描 | 211ms | dword，匿名区 |
| get_results 10000 条 | 69ms | 本次 10000 条 |
| 读 4KB / 64KB | 2.3ms / 20.8ms | 单次，USB 转发 |
| pointer_scan 单目标 | 280ms | cap 5000 |
| TARGET_INFO（10193 regions） | 超过 1MiB，走分片 | 分片可达性的证据 |
