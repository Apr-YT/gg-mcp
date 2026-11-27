# PROJECT_MAP.md — 现状唯一入口

> 基线：`3de08a2`（2026-11-27）｜数字口径见本文 §7（怎么测）｜本文性质：**现状**
>
> 本文只描述**当前实际状态**。行数是逐文件 `Measure-Object -Line`，工具数取
> `check_dispatch_consistency.py` 输出，命令数取 `shared/wire_protocol.h` 枚举。
> `archive/` 里的数字是当时的，不要拿来对现状；与 `ARCHITECTURE.md` 冲突处以本文为准。

## 1. 一句话定位

PC 上的 MCP 服务器 + 安卓 root 端 agentd + 内核 KO 驱动，让 AI agent 通过标准 MCP 工具
读写安卓游戏进程内存。**只走 KO 内核驱动通道**，不依赖 KPM，没有用户态降级链。

## 2. 进程边界与代码量（13,554 行）

| 层 | 产物 | 语言 | 运行位置 | 代码量 |
|---|---|---|---|---|
| PC 侧 | `gg-ghost-mcp.exe` | C++17 | Windows | 3,606 行 / 14 文件 |
| PC 界面 | `gg-ui.exe` | C++17（imgui） | Windows | 见 `GG_UI.md`（独立构建） |
| 设备侧 | `gg-agentd` | C（NDK arm64） | Android root | 9,695 行 / 32 文件 |
| 协议 | `shared/wire_protocol.h` | 纯 C | 双端共用 | 253 行 / 1 文件 |
| 内核侧 | `build/ko/*.ko` | 预编译二进制 | Android kernel | 2 模块（内存 / 断点） |
| 内核源码 | `ko/rwProcMem33/**` | C | 仓库快照 | 跟踪 190 项，185 个源文件与 `build/rwProcMem33/` 一致（护栏校验） |

设备侧约占 72%，是真正的重心；PC 侧只是协议面与参数收敛层。

## 3. 通信链路

```
MCP client ──JSON-RPC──▶ gg-ghost-mcp ──20B 帧头 + JSON 负载──▶ adb forward tcp:34127
                              │                                        │
                              │                                        ▼
                              │                                   gg-agentd
                              │                                        │
                              │                      /proc/<key>/<key> 33B 头 + read()
                              │                      （AUTH 后可升级为匿名 inode fd + mmap 环）
                              │                                        ▼
                              │                         rwNova33（内存）/ rwNova（断点）
                              │                       insmod 加载；页表遍历直读物理内存，
                              │                        不走 process_vm_readv、不 attach 目标
                              └────────── 响应 {"r":{}} / 错误 {"e":{}} ┘
```

**没有降级链。** 节点打不开、自检回环失败或驱动报错，`kernel_status` 返回
`state=4 (unavailable)`，读写直接报错 —— 既不回落 `process_vm_readv` 也不回落
`/proc/pid/mem`（`check_kernel_only.py` 守这条）。hook / dev / qx 三型后端已于 2026-10-21
删除，理由见 `DRIVER_MATRIX.md` §4。

## 4. 模块职责

### PC 侧 `server/`（14 文件 / 3,606 行）

| 文件 | 行数 | 职责 |
|---|---:|---|
| `session.cpp` | 1342 | 全部工具 handler（表驱动 `kTools[]`）+ 参数规范化 + save_to 落盘 |
| `device/wire.cpp` | 647 | 帧收发、失败语义七态、整体截止时间、分片重组、adb forward 管理 |
| `mcp/schema.cpp` | 596 | 工具 schema（与 handler 的单一对齐点，护栏校验） |
| `main.cpp` | 210 | 入口、配置加载与校验、stdio/HTTP 双传输 |
| `annotations.cpp` | 169 | 标注库（纯本地，不经设备） |
| `mcp/protocol.cpp` | 139 | JSON-RPC 分层、错误码、批量请求 |
| `proxy-server.cpp` | 49 | 独立代理进程（与主链路无关） |
| 头文件 7 个 | 454 | `shared_ctx.h` 154 / `session.h` 108 / `device/wire.h` 67 / `net_guard.h` 54 / `annotations.h` 40 / `protocol.h` 16 / `schema.h` 15 |

`net_guard.h` 与 `shared_ctx.h` 是 header-only，前者可单测（`test_net_guard`）。

### 设备侧 `agentd/`（32 文件 / 9,695 行）

| 文件 | 行数 | 职责 |
|---|---:|---|
| `search.c` | 1887 | 精确/区间/AoB/模糊搜索，位图 + 快照 + 两套 undo 栈 + 过滤/直方图/指针扫描 |
| `driver.c` | 918 | rwproc33 单通道（节点发现 / 33B 头读写 / 匿名 fd + 环 / GG-TOUCH / 硬件断点）+ 自检；**无降级** |
| `cmd_analyze.c` | 674 | disasm / watch 四合一 / aob_resolve / module_base / calc_offset / pointer_scan / pointer_path |
| `main.c` | 650 | dispatch（AUTH 门 / 地址闸门 / safe_mode 闸门 / 快速通道）+ 连接生命周期 |
| `cmd_search.c` | 634 | 搜索域 handler + 结果集读写（save/load/refresh）+ 过滤 |
| `cmd_mem.c` | 517 | 读写 / 冻结（含 save/load）/ 暂停恢复 / region dump+restore 的 handler 薄壳 |
| `dump.c` | 411 | 区域快照纯函数层：32B 头 packing、流式 FNV、分块循环、diff 状态机 |
| `watch.c` | 393 | 硬件断点监视（perf_event 路径 + ptrace 兜底）+ 命中 enrich |
| `process.c` | 389 | 进程枚举、maps 解析与 4 槽缓存、`process_starttime()` |
| `cmd_view.c` | 282 | 结构化内存查看 / 符号解析 / 指针链 |
| `cmd_proc.c` | 282 | 会话域（attach/detach/session_guard） |
| `freeze.c` | 252 | 冻结注册表 + 100ms 全量重写循环 + pid 复用守卫 |
| `wire_io.c` | 233 | 出站帧 + 分片 + 全局发送锁 + frag 注册表 |
| `elfsym.c` | 220 | ELF `.dynsym`/`.symtab` 最近符号（有界读取 + 字符串表上限） |
| `screen.c` | 215 | screencap raw → ROI 灰度降采样（不做 OCR） |
| `wire_auth.c` | 154 | 常量时间比较、临时密钥落盘、AUTH handler |
| `cmd_shell.c` | 145 | 白名单 argv 直执行（fork+execvp，双超时） |
| `version.c` | 102 | 版本族匹配、KO 文件名版本提取 |
| `cmd_status.c` | 86 | kernel_status / device_info（无锁快速通道） |
| `disasm.c` | 80 | Capstone ARM64 封装 + 注释启发式 |
| `cmd_touch.c` | 63 | 内核虚拟触摸（tap/swipe） |

头文件 11 个（1,108 行）：`search.h` 264 / `engine_internal.h` 203 / `driver.h` 182 /
`dump.h` 136 / `watch.h` 91 / `process.h` 64 / `freeze.h` 57 / `elfsym.h` 34 /
`shell_util.h` 33 / `version.h` 27 / `disasm.h` 17。

> `engine_internal.h` 是 main.c 拆分后的**唯一跨文件声明源**。新增 handler 一律在这里声明，
> 不要在 `cmd_*.c` 里重复前置声明（拆分期留下过重复，与头文件不一致时编译器不报错）。

## 5. 工具面（62 个）

数字以 `tests/unit/check_dispatch_consistency.py` 输出为准 —— 它比对 `schema.cpp` 与
`session.cpp` 两份清单，任一新增/改名只改一边就会失败（2026-11-27 实测：schema 62 / session 62）。

| 分组 | 数量 | 工具 |
|---|---:|---|
| 进程/会话 | 5 | list_processes, attach, detach, target_info, module_list |
| 搜索/结果集 | 18 | search, search_unknown_init, search_refine, search_undo, filter_results, screen_diff, screen_watch_refine, search_range, result_count, get_results, clear_results, results_save, results_load, results_refresh, region_dump, region_restore, dump_list, region_diff |
| 读写/冻结 | 11 | read, read_bytes, hex_dump, view_memory, write, set_results, freeze, unfreeze, freeze_results, freeze_save, freeze_load |
| 地址解析 | 9 | module_base, calc_offset, aob_resolve, pointer_scan, pointer_chain, pointer_path, resolve_symbol, pause, resume |
| 内核/驱动 | 2 | self_test, kernel_status |
| 硬件断点 | 4 | watch_set, watch_poll, watch_inject, watch_clear |
| 反汇编 | 1 | disassemble |
| 设备/系统 | 3 | status, shell, device_info |
| 标注（PC 本地） | 5 | annotate_add, annotate_list, annotate_get, annotate_remove, annotate_context |
| 虚拟触摸 | 2 | ghost_tap, ghost_swipe |
| UI 联动（PC 本地） | 2 | context, ui_command |

62 个工具里 8 个纯 PC 本地实现（标注 5 + `status` + `ui_command` + `context` 读本地文件），
其余 54 个下发到 agentd。

**wire 枚举 57 项**（含哨兵 `GGCMD_MAX`，即 56 条命令值），其中 5 条是已删占位
（28 `LOAD_GG`、29 `CORE_VERSIONS`、37 `SUBSCRIBE_EVENTS`、38 `UNSUBSCRIBE_EVENTS`、
39 `RELAY_EVENT`，调用返回 `BAD_REQUEST`），**有效命令 51 条**。命令数少于工具数是因为
多工具共用命令（`read_bytes`/`hex_dump` 共用 `READ_BYTES`，`watch_*` 共用 `WATCH`，
`search_undo` 复用 `SEARCH_REFINE` 的 `op=undo`）。

## 6. 驱动命令项（`agentd/driver.h`，护栏 `check_kernel_cmd_sync.py` 三方核对）

内存模块 `RWPROC_CMD_*` 1–16：1 INIT_DEVICE_INFO、2 OPEN、3 READ、4 WRITE、5 CLOSE、
6–12 未接入（maps/pid/rss/cmdline 等，全仓无调用点）、13 HIDE_KERNEL_MODULE、
14 ANON_GET_FD、15 GGTOUCH_TAP、16 GGTOUCH_SWIPE。

断点模块 `RWBP_CMD_*` 1–16：1 OPEN、2 CLOSE、3 GET_NUM_BRPS、4 GET_NUM_WRPS、
5 INST、6 UNINST、7 SUSPEND、8 RESUME、9 HIT_COUNT、10 HIT_DETAIL、11 SET_HOOK_PC、
12 HIDE_KERNEL_MODULE、13 INST_PROCESS_HWBP_ALL、14 UNHIDE_KERNEL_MODULE、
15 ANON_GET_FD、16 CLEAR_HIT_BUF。

- `ko/` 快照基线**不含 GG-TOUCH 补丁**，所以 mem 15/16 在快照里是 UNHIDE/(无)；
  设备上实际驱动把 15/16 当触摸用。护栏把这条登记为已知分叉，不计 ERR。
- 14 UNHIDE / 13 INST_ALL / 6–12 里的多数命令在 agentd 侧只有声明、无调用点，
  护栏按 WARN 报出，不阻断。

## 7. 构建与验证能力（2026-11-27 复跑）

| 能力 | 状态 | 说明 |
|---|---|---|
| PC 端编译 | ✅ | MinGW g++ 16.2.0，`scripts\build_pc.bat` |
| agentd 编译 | ✅ | NDK r30 + capstone 5.0.1，`build_ndk.bat`，`-Wall` 零告警 |
| PC 端单测 | ✅ | 19 个源：18 个可执行 + `test_wire_posix_syntax` 仅 `-fsyntax-only` |
| 结构护栏 | ✅ | 9 道，任一失败 `run_tests.bat` 直接退出（§8） |
| 真机集成测试 | ✅ | `run_itest.ps1`；2026-11-27 连跑 5 轮、每轮 67 条断言全绿 |
| 性能基准 | ❌ | 仓内无基准源码，`benchmark.bat` 会明确报错退出 |
| MCP 冒烟 | ✅ | stdio 起真进程 → `tools/list` 与 schema 同源，62 项 |

当前产物：`gg-ghost-mcp.exe` 1,507,511 B；`gg-ui.exe` 4,551,034 B；
`gg-agentd` 2,534,824 B（ELF64 AArch64 PIE，仅 NEEDED `libc.so`/`libdl.so`）；
`build/ko/rwNova33_6.12.69.ko` 312,784 B。

⚠️ 判设备端行为前先 `deploy.ps1`：`run_itest.ps1` 用的是**自带 itest 二进制**（链 `driver.c`），
它绿了不代表设备上跑的 agentd 是新版。

## 8. 测试覆盖

- **unit**（18 可执行 + 1 语法检查）：`test_wire`（头布局）、`test_wire_io`（真 socket 假
  agentd，验失败语义 d1–d3）、`test_session`（枚举校验 / 地址规范化 / force 拒绝）、
  `test_tool_payloads`（真 `call_tool` → 假 agentd，校验真正上线的参数）、`test_net_guard`、
  `test_protocol`（JSON-RPC batch）、`test_results_page`、`test_search`、`test_aob`、
  `test_parallel`、`test_process_maps`、`test_freeze`、`test_dump`、`test_watch`、
  `test_elfsym`、`test_version`、`test_shell_security`、`test_async_runner`（gg-ui 异步队列）。
- **结构护栏 9 道**（`run_tests.bat` 自动跑）：
  1. `check_dispatch_consistency.py` — schema ↔ session 工具表一一对应
  2. `check_kernel_only.py` — `driver.c` 无用户态回退
  3. `check_rwproc_locking.py` — `rwproc_buf` 拷贝在临界区内
  4. `check_hwbp_detail.py` — `GET_HWBP_HIT_DETAIL` 的 `buf_size` 非 0
  5. `check_scalar_cmd.py` — 标量返回命令不许走 `call_ex`
  6. `check_tool_params.py` — schema 声明的键与 handler 实读的键互相覆盖
  7. `check_kernel_cmd_sync.py` — `ko/` 头文件 = `ko/` 实现 = `agentd/driver.h`
  8. `check_key_plaintext.py` — 运行期读真 key（env 或 `configs/agentd.local.conf`）
     扫已跟踪文件，key 明文出现即失败；取不到 key 打印 `[SKIP]`（不降级为 PASS）
  9. `scripts/check_ko_src_sync.py` — `ko/` 快照与 `build/rwProcMem33/` 不漂移
- **integration**：`run_itest.ps1` + `itest.c`（需真机 + root）。
- **regression**：`test_api.bat`、`test_stdio_smoke.py`。

`CallOutcome` 七态（ConnectFailed / SendFailed / ResponseTimeout / OutcomeUnknown /
ProtocolError / RemoteError / Ok）有真 socket 回归；只有 `ConnectFailed` 允许重放一次。

未被任何脚本引用的遗留：`tests/bptest.c`、`tests/watchtest.c`、`tests/unit/wtest.cpp`。

## 9. 已知债务与限制（当前）

| 项 | 状态 |
|---|---|
| 单帧 1MiB / 重组 8MiB | 硬上限。`get_results` 10000 条约 610–740KB，余量不大；上调 limit 前先看 `GGWM_MAX_REASSEMBLED` |
| wire 负载混淆 | 滚动 XOR，seed 固定 `0xA5`。**是混淆不是加密** —— JSON 明文前缀就是已知明文 |
| `force=1` 永久禁用 | `is_force_read` 在本机内核会 panic。schema 已不声明该参数，传了直接 BAD_REQUEST |
| 冻结容量 | 256 槽，100ms 全量重写（≈2560 次驱动写/秒）；与搜索共用 `rwproc_mtx`，满载互相拖慢 |
| 多客户端共享结果集 | 设备端 `g_eng` 是单例，PC 端用会话锁串行化整次工具调用；`gg_screen_watch_refine` 阻塞会连带排队（上限已收到 10s） |
| KO 源码双份 | `ko/` 是快照、`build/rwProcMem33/` 是工作副本（含未推送提交）。漂移由护栏发现，改完须 `sync_ko_src.py` |
| pagemap 驻留筛选 | 只在真机生效；Windows 单测跑的是逐页探测的 fallback 分支 |
| 硬件断点 | 默认先探测模块命令码基准（`GET_NUM_BRPS==6` 才放行），afei prebuilt 返回 4 会被拒 |
| wire 头结构体内存布局 | 无显式 encode/decode，依赖两端同为小端 |
| 32 位目标 | 不支持，attach 直接 `GGERR_ARCH_UNSUPPORTED` |
| `gg_pointer_path` 真机链质量 | 只在单测里覆盖过链构造，真机耗时/噪声未记录 |
| `build/ko` 产物不全 | 当前目录只有 `rwNova33_6.12.69.ko`；断点模块 `rwNova_6.12.69.ko` 需按 `TOOLCHAIN.md` §7 重编后才在 |

## 10. 建议的推进顺序

1. **真机 itest 保持绿** —— 后续设备端改动仍需复跑，别拿编译绿灯当行为证据。
2. **`gg_pointer_path` 真机验证** —— 选一个 UE4 游戏，`depth=2, module="libUE4.so"`，
   用 `gg_pointer_chain` 重走 `expr` 确认可复现（见 `POINTER_PATH.md` §四）。
3. **靶场回归** —— 登山赛车实战已抓出 4 个缺陷，继续在真实用例上跑比扩功能更能暴露问题。
4. **wire 头显式编解码** —— 要两端同步改，收益小于前三项。

---

*数字均为 2026-11-27 在 HEAD `3de08a2` 上的实测值；取法见每节标注。*
