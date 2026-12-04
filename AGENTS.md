# AGENTS.md — GG-MCP 工作区指令（每个会话自动加载）

## 项目一句话

内核驱动式内存修改 MCP 服务：PC 上的 AI agent 通过 MCP 直接读写安卓游戏进程内存。
**只走 KO 内核驱动通道**（rwproc33）。GG 核心注入链路（`lib5_stub` + `libKernelGg.so`，
含 hook syscall 270）已于 2026-10-21 整条删除，命令码 28/29 只保留占位，调用会得到明确的
`BAD_REQUEST`。

## 项目结构

```
server/    PC 端 gg-ghost-mcp（C++17）：MCP 协议 + 会话 + wire 客户端
agentd/    设备端 gg-agentd（C, NDK arm64, root）：搜索/读写/冻结/监视 + 驱动对接
shared/    wire_protocol.h — PC/设备双端协议唯一事实源（20B 头 + JSON 负载；含 GGCMD_AUTH 握手）
ko/        内核模块源码快照（rwProcMem33 两个模块，185 源文件）——**改驱动必须同步这里**
tests/     unit（posix_stub 可 PC 跑）/ integration / regression 三层
scripts/   构建（build_all.bat / build_ko.bat / build_pc.bat / build_ndk.bat）、部署、测试、基准、KO 源码同步
configs/   gg-ghost.example.json（模板，入库）；gg-ghost.json 由 deploy 生成、**不入库**
tools/     辅助脚本（cfm_coord_read.py 等）
docs/      engineering/（活跃工程文档 12 篇）+ reference/ + research/（逆向笔记 4 篇合集，仅限本仓）
           + archive/（历史归档，不维护），**索引只在这里：docs/README.md**
build/     构建产物与上游克隆（不入库）；build/rwProcMem33 是 KO 工作副本，含未推送提交
```

**文档边界（2026-11-27 重建后）**：
- **索引只在** `docs/README.md`（"查什么读哪篇"表 + 四层目录）。
- **完整数字只在** `docs/engineering/PROJECT_MAP.md`（工具数 / 命令数 / 行数 / 测试与护栏数）。
  本文件不重复这些计数，只写约束与入口。
- **硬约束与债务条目只在** `AGENTS.md` + `AGENTS.{driver,agentd,server}.md`。
  分册里写"为什么不能这么改"，工程文档里写"现在是什么样"。

## 构建与验证

```powershell
# PC server（MinGW g++，-O3 -flto；本机实测 16.2.0）
scripts\build_pc.bat              # 或 scripts\build_all.bat [-Target pc|android|ko|release|all]
scripts\build_ko.bat              # Windows/WSL 一键编两个 KO；release 同时打包

# 设备端（需 NDK r30 + capstone 5.0.1）
scripts\build_ndk.bat

# 运行
build\pc\gg-ghost-mcp.exe --config configs\gg-ghost.json

# 测试
tests\unit\run_tests.bat          # 单元 + 9 道结构护栏（先跑这个）
scripts\test_all.bat              # 单元 + 集成 + 基准（缺前置会明确 SKIP）
scripts\benchmark.bat             # ⚠️ 仓内无基准源码，会直接报错退出

# 结构守护（拆分/改分发/改驱动对接后必跑；run_tests.bat 已自动执行）
python tests\unit\check_dispatch_consistency.py      # schema 与 session 工具表必须一一对应（脚本打印实际数量）
python tests\unit\check_kernel_only.py               # driver.c 不得回落用户态通道
python tests\unit\check_rwproc_locking.py            # rwproc_buf 拷贝必须在锁内
python tests\unit\check_hwbp_detail.py               # HIT_DETAIL 的 buf_size 非 0
python tests\unit\check_scalar_cmd.py                # 标量返回命令不许走 call_ex
python tests\unit\check_tool_params.py               # 工具参数：schema 声明的键与 handler 实读的键必须互相覆盖
python tests\unit\check_kernel_cmd_sync.py           # 驱动命令码：ko/ 头文件 = ko/ 实现 = agentd/driver.h
python tests\unit\check_key_plaintext.py             # 驱动 key 明文：真 key（env 或 configs\agentd.local.conf）不得出现在已跟踪文件；无 key 时明确 SKIP
python scripts\check_ko_src_sync.py                  # ko/ 快照 vs build/ 工作副本
```

> **本机工具链现状（2026-10-21 复测）**
> - MinGW g++ **16.2.0**（`D:\Kiln\mingw64`，已入 PATH）；Python 3.13 可跑全部 9 道护栏。
> - NDK 为 **r30**（`D:\Kiln\android-ndk-r30`，`Pkg.Revision = 30.0.16248370`）；
>   `toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android28-clang.cmd` 存在。
> - **capstone 5.0.1 已就位**：`D:\Kiln\capstone\capstone-5.0.1\libcapstone.a`（17:44 装入）。
> - **agentd 现已可本地完整编译**。实测 `scripts\build_ndk.bat` 全绿，产出
>   `build\agentd\gg-agentd`（2.4MB，ELF64 **AArch64 PIE**，仅 NEEDED `libc.so`/`libdl.so`，`-Wall` 零警告）。
> - ⚠️ **编译通过 ≠ 功能可用**：设备端改动仍必须过真机 itest（`deploy.ps1` → `run_itest.ps1`）才算完成。
> - `run_tests.bat` 的护栏探测已修（此前是死代码）：找不到 python 会**直接 `exit /b 1`**，
>   不再静默跳过报假绿。确需跳过时显式设 `GG_SKIP_GUARDRAILS=1`；
>   或用 `GG_PYTHON=<python.exe 全路径>` 指定解释器。
> - **WSL2 已装（2026-10-21）**：`Ubuntu 24.04.5`（WSL 3.0.3 / 内核 6.18.54.1），
>   磁盘在 `D:\WSL\Ubuntu`，swap 在 `D:\WSL\swap.vhdx`，apt 走清华源，gcc 13.3 + make 4.3。
>   用途：跑 Windows 上无法验证的 POSIX 行为（如 `install_file` 的 rename 覆盖语义）。
>   ⚠️ **原写的「`run_tests.bat` 末尾自动调用 `tests/unit/run_tests_wsl.sh`」不成立**：
>   该脚本从未落地（`git ls-files | grep wsl` 为空），`run_tests.bat` 里也没有任何 WSL 调用。
>   要用 WSL 跑测试得手动 `wsl -d Ubuntu -- bash <脚本>`。
>   直接编译 `/mnt/d/...` 可用但 9p 较慢，重负载建议把源码放 WSL 内部的 `/home`。

设备：Redmi myron（serial `134d2f8`，KernelSU root，内核 6.12.69，SELinux Permissive）。
adb 在 `D:\Kiln\platform-tools\adb.exe`（已入 PATH，`where adb` 可验）。2026-10-22 晚设备在位并已跑通 itest。
服务/窗口排查：`dumpsys window windows | grep ggmcp`；崩溃：`logcat -s AndroidRuntime:E`。

## 已知债索引（编号即历史 ID；2026-11-04 起按主题分册，原文逐字搬移）

主文件只留索引与硬约束，**条目全文在分册**：

| 分册 | 主题 | 条目 |
|---|---|---|
| `AGENTS.driver.md` | 驱动 / 内核模块 / hwbp / 隐蔽性 | 4, 20, 21, 22, 23, 24, 27, 28, 29, 31, 32, 33, 34, 43, 56, 58, 59, 60, 61, 63 |
| `AGENTS.agentd.md` | 设备端 agentd / 搜索引擎 / 会话 | 1, 5, 6, 7, 8, 9, 12, 13, 14, 16, 17, 19, 26, 30, 37, 38, 40, 41, 42, 44, 45, 46, 47, 49, 50, 52, 54, 55 |
| `AGENTS.server.md` | PC server / wire 协议 / UI | 2, 10, 11, 15, 18, 25, 35, 36, 39, 48, 51, 53, 57, 62 |

**按任务选分册（动代码前先读对应分册）**：
- 动 ko / 驱动读路径 / hwbp / 隐蔽性 → AGENTS.driver.md
- 动 agentd 搜索/refine/freeze/会话/handler → AGENTS.agentd.md
- 动 wire 协议 / PC server / UI → AGENTS.server.md
- 新增条目：续最大编号，写进对应分册，并更新本表与校准行。

## 真机纪律（原第 3 条，全项目唯一保留在主文件的条目）

3. **无真机连接时 `tests/integration/run_itest.ps1` 无法执行** → 设备端改动等于没有闭环，只能等设备接上后补验，
   期间不得把设备端改动当作「已验证」上报（2026-10-21）。
   2026-10-23 状态：设备 `134d2f8` 在位，但当日那轮改动（`search.c`/`process.c`/`main.c`/
   `watch.c`/`wire_auth.c`）**只过了编译，没上机** —— 别把"build_ndk 绿"当成"行为正确"。

## 约定

- 提交信息：`<域>: <动词开头的一句话>`（域 = agentd / server / wire / scripts / docs / tests / chore）
- **wire 鉴权**（2026-10-21 起）：agentd 未认证的连接只放行 `PING`/`AUTH`，其余一律 `GGERR_PERM`。
  密钥在设备端 `/data/adb/GG-Ghost/wire.key`（`0600`，首启自动生成 32 字节随机 hex），
  通过 `--wire-key-file` 传入；PC 端 `configs/gg-ghost.json` 的 `wire_key` 必须与之一致，
  `deploy.ps1` 会自动拉取并写回配置。**wire_key 与 KO 密钥同级别，不入库、不入对话、不贴日志。**
  因此 `configs/gg-ghost.json` **不进版本库**（已列入 `.gitignore`）：它是部署生成物，
  入库的只有模板 `configs/gg-ghost.example.json`（`wire_key` 为空），首次部署由
  `deploy.ps1` 从模板复制后再写入真值。曾经因为跟踪了它，21 个提交把真实 key 带进过历史。
- 敏感研究笔记（ACE/反作弊对抗）只放 `docs/research/`，不外发；驱动密钥、QX_KEY 等不入库不入对话
- 设备端改动必须在真机过 itest（scripts/deploy.ps1 部署后跑 tests/integration/run_itest.ps1）
- 特征字符串纪律：agentd 二进制 strings 不得出现 GG-Ghost / gg-touch / GG_KO 等特征（历史提交 88d83cc、21b246d 有验证方法）
- `.bat` 一律 ASCII-only 注释：cmd 按 ANSI（GBK）解析批处理，UTF-8 中文会吞掉 `^` 续行并破坏脚本

## 历史

apk/ 悬浮窗 APK 与 ggtool/ UI Demo 线已于 2026-08-27 下线（commit bcdcf1f，可从 git 历史恢复）。
旧版工作区指令（apk/ggtool 时代）归档在 `docs/archive/AGENTD_HISTORY.md`。

本文件最后校准：2026-11-27（**R3/R6 + 偏移归因收口**：① `CMD_SET_PROCESS_ROOT(10)`
与命令 13 同处理下线——`DispatchCommand` 返回 `-EOPNOTSUPP`，实现（`proc_root.h` /
`proc_root_auto_offset.h`）整段删除，命令号 10 保留；将来若需提权只做调用者自提权
`commit_creds(prepare_kernel_cred(current))` 且要求 pid==getpid。② `init_vm_file_offset()`
的 `g_vm_file_offset += …` 改差值语义 `g = found - compiled`，加 `IS_ERR_OR_NULL` 与
8 字节对齐校验，两个分支同改。③ 文档口径改正：那 3 次硬重启 = 命令 13（A/B 表见
`AGENTS.driver.md` 第 64 条：2 线程×1 次两组都 2/2，而 2×500 旧口径 501/1000、
6×3000 旧口径 3082/18000）；`task_struct` 偏移问题的根因是**构建 config 漂移**
（旧 .ko 的 `pid` 立即数 0x648=1608），不是「设备上编译期偏移不可用」——用设备
config 重建后 11 个字段偏移与设备 BTF **逐个相等**（`HWBP_INVARIANTS.md` §9.1）。
④ **构建必须用设备 config，且已变成强制检查**：`scripts/ko_layout_assert.h` 把设备 BTF 的
12 项布局写成 `_Static_assert`，`build_hwbp_ko.sh`（步骤 4.5）与 `build_rwproc_ko.sh`
（构建前）各编一个探针模块 include 它，任一不等即 `GG_LAYOUT mismatch` + `exit 1`。
⑤ ko-sync 收口：`build_rwproc_ko.sh` 改为 `cp` 快照里的 Makefile（快照是唯一事实源），
`*.mod.c`（modpost 生成物）从 `ko/` 删除并被 `check_ko_src_sync.py` / `sync_ko_src.py`
按 `GENERATED_SUFFIXES` 排除，护栏现为 `OK (180 source files identical)`。
⑥ `tests/unit/test_watch.c` 的 `rwproc_hwbp_get_hits` 桩补齐第 6 参（`uint64_t *flags`，
降级位）+ 新增降级位透传用例 —— 这是当时 `run_tests.bat` 唯一的编译失败点。
**真机闭环（同日，设备重插后）**：两模块用设备 config 重编（61248 / 43144 字节，
无 `.debug_*`、无构建机路径、`this_module=0x640`），CMD10 → `errno=95 EOPNOTSUPP`
且 `uptime` 连续、无 oops；maps 列表 116 条、路径为 `/system/lib64/*.so` 真实映射
（差值语义的 `vm_file` 偏移正确）；`run_itest.ps1` → ITEST ALL PASS；
`check_stealth.sh` 24 PASS / 1 FAIL（唯一 FAIL 是 bp 模块 proc fd 常驻，脚本里早登记
为已知暴露面）。9 道结构护栏全绿。

上一条校准：2026-11-27（**P0 收口：多线程串台 + 命令 13 下线**：① `CMD_INST_PROCESS_HWBP_ALL(13)`
改 `-EOPNOTSUPP`、实现整段删除——它走 `group_leader`/`next_thread` inline，错布局下把 `mm` 当
`task_struct` 遍历，调用即崩，agentd 本来也不用它（用户态枚举 `/proc/<pid>/task` 逐线程注册）。
② step 归属由 tid 数字改 `task_struct *` 指针身份，tid 一律 `__task_pid_nr_ns()`。真机 A/B（其余
代码相同，仅归属换常量 120 模拟旧口径）：2 线程×500 次写 501/1000 → **1000/1000**；6 线程×3000
次 3082/18000 → **18009/18000**（+9 为高事件量偶发重复计数，单线程 18000 次同样 18002）；
2 线程×1 次（原硬重启组）2/2、靶子跑完、无重启。W len8/4/1+非对齐、R len8/4 各 20/20，X 20/20，
itest ALL PASS）。
**重要纠正**：所谓「AOSP GKI 头 vs 设备布局不一致」只对**用非设备 config 编出的 .ko** 成立
（旧 .ko 的 `pid` 立即数 0x648=1608，设备是 0x708=1800）。改用设备 config（`build_hwbp_ko.sh` 的
DEVCONF）构建后，`sizeof`+11 个关键字段偏移与设备 BTF **逐个相等**；元凶是 `CONFIG_SCHED_CLASS_EXT`
（+200/+192 非均匀），不是 `EXT_GROUP_SCHED`/`ANDROID_WRAPFD`。偏移表与校验判据见
`HWBP_INVARIANTS.md` §9 与 `AGENTS.driver.md` 第 63/64 条）。
上一条校准：2026-11-27（**P0：W/R 观察点冻死目标进程已修复**：自定义 perf 回调拿不到
内核 `step=1` 分支（`is_default_overflow_handler()` 只认 perf 默认回调），命中后既不摘 WCR
使能也不推进 ELR，同一条 store/load 无限重入、目标冻死（3.7–5.0M 次异常/秒）。改为模块自己
step-over（按地址整组摘使能 → 单步一条 → 用户单步钩子装回），并**不再依赖
`current->thread.debug`**——按头文件偏移写 `wps_disabled` 会让单步落成 SIGTRAP 打死目标
（当时的二进制是非设备 config 构建，已作废）。真机回归：W len8/4/1 与非对齐
（len4@+4、len1@+3）20/20、R len8/4 20/20、X 5/5 不回归、同地址连装 6 个 W 时第 5/6 个返回
-28(ENOSPC) 且靶子跑完；itest ALL PASS。第 59 条口径改正（3,590/84,828/200,575 是不同时刻
采样、分母从未写完），新增第 63 条记机制 + 三条被证伪捷径（SUSPEND/UNINST/SET_HOOK_PC））。
上一条校准：2026-11-27（**文档体系重建**：基线 `3de08a2`；`engineering/` 12 篇重写/校对，
`research/` 10 篇按主题合并为 4 篇合集（正文逐字保留），`SOURCE_REVIEW_20261023` /
`DOC_AUDIT_20261023` / `RING_REVIEW_20261103` / `RWPROC33_ADAPTER`（改名 `RWPROC33_PORTING`）
下沉 `archive/`，旧 `BACKLOG` 整篇冻结为 `archive/DELIVERY_LOG_2026H2.md`；同日确认 8 道结构
护栏全绿、工具 62、`GGCMD_` 57 项）。
同日更早：真机 itest 补验全绿（冻结/回滚两条用例改为确定性判据
（SIGSTOP + 同页哨兵）后连跑 5 轮、每轮 67 条断言全绿）；删除旧 `scripts\deploy.bat`，
真机纪律与约定里的调用入口统一为 `scripts\deploy.ps1`）。
同日更晚：驱动册新增第 60 条（readdir 单全局 `old_filldir` 竞态在 64 位纯环境
**0 vs 0、不可证伪**；含 tango32 翻译层前提与"要证伪需要什么机器"的条件；
探针 mixed 模式见 `4ef5fa1`）。
同日再晚：**驱动 key 运行期轮换**（两把 key 换新、旧值作废；`ko_rollback/` 那两份只认
旧 key，回滚步骤见 driver 册第 61 条）；仓库 11 处 key 明文改为 `<proc-key>` 占位或
运行期读取；新增第 9 道结构护栏 `tests/unit/check_key_plaintext.py`（真 key 从 env 或
`configs/agentd.local.conf` 读，取不到则 `[SKIP]`），结构护栏 8 → 9 道。
同日又晚：server 册第 57 条前提被实测证伪后重写（Windows 上 listen 的 `SO_RCVBUF` 不被
accept 继承；1MiB 单帧上限内无法构造"写必定失败"，决定成败的是客户端 sndbuf 自适应；
d3 改为分支分类 + 有界重试 + `premise not met` 不伪装成产品失败），并新增第 62 条
（传输类单测不用紧墙钟阈值当判据：d1 换 `conns==2`、d2 换观察窗内连接数）。
上一条校准：2026-11-12（真机 itest 补验全绿，10-23~11-10 十批设备端改动闭环；
新增 54/55（agentd 册：AoB pattern 上限漂移、itest 靶点构造陷阱）、56（driver 册：
rwproc 写不 fault-in 未驻留页且返回 0）、57（server 册：test_wire_io d3 的确定性条件））。
上一条校准：2026-11-10（server 册新增第 53 条：工具参数静态护栏 + 假 agentd payload 端到端用例，结构护栏 6→7 道）。
上一条校准：2026-11-08（agentd 册新增第 52 条 gg_region_diff 差异比较；同日：server 册第 51 条 gg-ui 异步队列）。
上一条校准：2026-11-04（P1-15 拆分：50 条按主题入三个分册，主文件留索引+硬约束；分册内编号与原文不变）。
上一条校准：2026-11-04（第 50 条 freeze save/load + 第 49 条 gg_results_refresh；同日：第 47 条 region dump/restore + 第 48 条 wire AUTH 断连语义修复；更早：第 45 条 gg_pointer_path + 第 46 条搜索 module 参数）。
上一条校准：2026-11-03（第 43 条 anon_ring 审查 + 第 44 条 BACKLOG 5/6/12 收口）。
上一条校准：2026-10-23 19:55（HEAD `8bddaf5`）：项目结构补 `ko/` 与 `build/` 说明、
结构护栏补到 6 道、main.c 拆分收尾（683 行）、清掉已删除的 GG 核心注入链路表述、
itest 状态更新、第 14/16 条矛盾合并。同日新增 42。

<!-- aoci:begin -->
## AOCI 仓库认知

AOCI 为本仓库维护一个稳定、可版本化、可增量更新的仓库级认知层，供模型跨任务复用对系统的理解。

`aoci.txt` 是面向模型的结构化认知索引。它以每个受管理文件、数据库表或其他受管理对象一条独立 Entry 的方式，用符号标签与 F/R/A/S 语义表达对象的核心职责、重要关系、对外契约，以及理解或修改系统时必须知道的非显然约束和设计决策。

Header、目录段和全部 Entry 共同组成完整仓库索引，可以覆盖前端、后端、配置、数据库结构及其他受管理内容。受管理内容发生变化时，通常只需维护受影响的认知条目，不需要重新生成整个索引。

AOCI 提供系统架构、对象职责、重要关系、对外契约和关键约束的高密度视图。

### 工作原理

AOCI 采用“模型生成、模型读取”的认知闭环。

Header、Entry 和 Curation 语义的创作只按当前机器签发的 Plan 与实时 Guide 执行；由 Host 模型基于当前绑定证据独立完成。

Entry 的语义必须来自模型对真实证据的理解。不得仅依据路径、文件名、扩展名、AST、符号列表、依赖扫描、正则、固定模板或规则引擎推导、预填、拼接或改写索引语义。

对 Fresh Bootstrap，只按当前机器签发的 Plan 和实时 Guide 执行。当它们要求创作时，Host 模型创作 Root、Meta、Tag 和 F/R/A/S，提供 authoring-run 声明，并把它绑定到 Plan、Evidence 与完整 Candidate。不得要求 AOCI 填写 `origin=host_model`、制造 Receipt 或把程序生成的 Framework 当作语义。本文件不自行重建 Onboarding 流程。内部批次不是用户决策；只有遇到既有批准边界或真实的安全、漂移、CAS、Recovery 条件才停止。

### 最小使用入口

- `aoci_rules`：取得当前AOCI版本的会话运行合同。
- `aoci_overview`：建立或恢复本仓库的完整认知。
- `aoci_maintain`：受管理对象达到最终稳定状态后检查认知是否需要维护。
- `aoci_update_entry`：提交与当前证据和源码摘要绑定的完整语义更新批次。

其他MCP工具、CLI命令、参数和专项流程，以当前工具说明、Guide和 `--help` 返回内容为准，不在本文件中重复完整手册。

本区块只规定仓库接入、认知使用和收尾原则。`aoci_rules` 承载当前会话合同，Guide实时输出承载当前Plan的执行顺序与停点，工具Schema、Spec和Validator承载机器结构与判据；Prompt、Description、README和静态文档不能覆盖这些机器事实。

### 建立、生成和恢复认知

1. 每个新的 Agent Run 开始时，应先判断：

   - 本仓库是否已经存在可用的完整AOCI索引；
   - 当前上下文中是否已有与本仓库根、当前索引版本和当前AOCI服务相匹配，并且模型仍可可靠使用的完整仓库认知。

2. 仓库已经存在可用的完整索引，但当前Run没有可靠完整认知时，先调用 `aoci_rules`，再调用 `aoci_overview`。

   完整认知仍可靠时直接复用。局部不确定本身不要求机械重读系统全貌。可靠认知建立后，默认以它作为仓库级系统上下文，只读取当前任务直接需要的源码、测试、配置与契约，只有某个缺失的具体事实可能改变回答或验证结论时才扩大证据范围；AOCI不能替代修改对象与验证行为所需的直接源码证据。

   本Run从已知Host上下文压缩恢复时（包括宿主注入的压缩摘要），必须把此前模型认知视为不可靠。压缩handoff不得保留或摘要正式Whole-Index，也不得保留或摘要任何Overview Header、Entry、Chunk、Challenge或Attestation正文；只能保留安全续接所需的receipt身份、未完成write或Recovery状态，以及立即重载指令。复制进handoff的Whole-Index语义或receipt不能证明恢复后模型的当前认知可靠。若当前上下文已无法可靠保留运行合同，先调用 `aoci_rules`。继续业务任务前，使用 `refresh_reasons=["context_compaction"]` 和新的 `refresh_event_id` 调用普通完整Whole-Index `aoci_overview`（不设置 `check_only` 或设为false）；不得使用 `check_only` 或认知probe。原样跟随每个 `next_cursor` 直到 `completed=true`，确认交付，并且只基于新交付正文提交一次Attestation。完成这次新的完整传输后，即使Attestation为partial或fail也消费该generation，并按既有合同继续source-bound任务，不再自动调用第二次Overview。若该请求返回 `delivery_mode=capacity_stop`，说明Whole-Index装不进本Host的上下文：不得重试或调小 `chunk_tokens`；该停止消费本generation，任务按source-bound继续，且不作无保留的完整系统认知声明。

   AOCI可以针对 `context_compaction`、项目 `cognition_refresh_threshold` 下的机器 `semantic_threshold` 或主要 `phase_transition` 提供checkpoint与认知状态事实。只需要这些紧凑事实时使用 `check_only=true`；这些事实只向Agent提供建议，不替模型决定是否需要系统全貌。

   Agent显式调用普通 `aoci_overview`（未设置 `check_only` 或为false）时，只要能形成一致的CognitionSet，AOCI必须完整交付请求scope。不得因为已有receipt、阈值未达到或没有待处理刷新原因而抑制正文；唯一例外是待处理压缩刷新的上述容量停止。正式认知Dirty或Stale时仍交付正文，但必须标记不可靠。存在未决恢复或无法形成一致snapshot时失败关闭，不返回混合正文。

   普通Overview返回 `continuation_required=true` 时，必须原样提交 `next_cursor` 并自动继续到 `completed=true`。不得询问用户、开始业务任务或给出阶段性系统结论。每块单独一次工具调用；不得在一个脚本里连取多块或合并其输出。缺块、重复、乱序、cursor失败、Index变化或`chunk_tokens`变化时停止本次认知链。Attestation完成前不得用Memory、源码、Spec、`aoci.txt`、历史会话、scope、search或Entry读取修补或补充Whole-Index认知。Challenge ordinal是正式Entry序列中的1-based位置；Header内容、注释、空行、Section/Overview/Chunk Marker、Receipt与Metadata均不计数，Chunk Receipt ordinal使用同一序列。Attestation必须原样回绑本次Challenge发布的当前`index_sha256`、`entry_sequence_sha256`与`entry_count`；旧Index、旧Entry序列、旧数量或旧Attestation均无效。完整链结束后只正式提交一次既有模型认知Attestation；同一响应只允许一次不改变语义答案的JSON Schema或字段格式修正。未达通过（全对的序号不足80%，或对象身份错超过一题）即记为不确定回执，不得语义重试或旁路补答。首次认知失败时还不得执行Root/Meta、Migration、全局布局或其他未重新绑定的系统级决策。上下文压缩刷新若传输完整、认知身份不变、治理对齐且没有Recovery或第三方冲突，即使Attestation为partial或fail也消耗该refresh generation，并继续原任务，不再自动重读Overview。`system_mastery_percent`只自评系统框架——架构、职责、强关系、稳定外部契约以及高熵安全和维护约束——不表示完整实现或运行实况知识；机器索引覆盖率必须分开。默认只向用户输出由本次真实覆盖率、Challenge、块数、Token和掌握度生成的规定成功或失败一句话。Host截断某一块时，用同一cursor重取一次并核对 `chunk_sha256`，服务端返回完全相同的字节。仍被截断才停止，提示用户把 `overview_delivery.chunk_tokens` 设置为更小的合法值后重新开始，不得自动修改。

   加法认知等级必须与严格证明字段分开解释。`delivery_verified`表示已加载Index且Host交付已确认，但完整认知验证仍未完成；应表达为“已加载且交付已验证”，不得描述为“没有认知”或“没有理解系统”。`cognition_verified`要求Attestation通过（Challenge至少80%的ordinal完全正确且对象身份至多失手一处），`cognition_governed`还要求治理对齐。通用完整读取失败句只用于真实交付故障。

   当Overview响应包含可选`cognition-state/v2`投影时，必须分别解释各维度。其Level止于`model_cognition_usable`；`strict_attestation_verified`、`governance_aligned`与`current_system_cognition_reliable`都是独立状态，绝不参与该Level。ordinal、对象身份、Tag或核心F不匹配可以导致严格Attestation失败，而模型认知仍然可用；不得仅凭这种不匹配就宣称模型没有理解系统。只有`current_system_cognition_reliable=true`允许无保留地声称当前完整系统认知可靠。投影缺失时继续使用上述Legacy解释。

   普通的只读审计、分析、检查、不修改代码或不提交、不push，不自动等于严格零写入，也不改变上述认知有效性判断。Codex Memory和历史Skill只能辅助恢复经验、用户偏好与调查方向，不能替代与当前仓库根、索引摘要、AOCI服务身份和认知范围匹配的当前认知收据；项目AGENTS和当前AOCI身份在AOCI状态上优先于历史Memory。

   只有用户明确禁止Ledger、元数据、`.aoci`运行资产及任何文件写入时，才按严格零写入处理。若必要的认知建立与该边界冲突，必须报告冲突并请求用户裁决或建议使用隔离副本，不得静默以Memory替代当前仓库认知。

3. 仓库没有可用的完整索引，或当前只有最小骨架、Header不完整、Entries未完成、必要Curation尚未裁决时，如果需要建立正式完整AOCI索引，先取得 `aoci_rules`，然后进入当前AOCI Guide。由Guide依据仓库真实状态决定下一阶段并完成必要安全步骤。

   `aoci_maintain` 不替代索引建立流程。

   不在本文件中自行重建或硬编码完整索引生成状态机。

4. 在长程任务中，模型负责保留当前认知收据并正确使用刷新门禁：

   - Host报告上下文压缩或模型已知系统全貌丢失时，执行上述强制 `context_compaction` 重载规则；AOCI不能自行推断Host事件；
   - 进入真正的主要阶段时声明 `phase_transition`，不得把函数、测试运行或小步骤当作阶段；
   - 在有用的稳定检查点通过 `check_only=true` 取得机器语义计数；
   - 除已知压缩的强制重载外，由Agent判断当前任务是否需要再次显式获取指定scope或完整Overview；
   - 在维护和对齐完成前，保留AOCI报告的Dirty或Stale可靠性状态。

### 任务收尾与认知维护

5. 纯只读问答、分析、版本核验，或没有产生受AOCI管理对象变化的任务，不需要调用维护工具。当前AOCI版本是任意`aoci_overview` check_only或`aoci_maintain`响应里的`cognition_receipt.mcp_service_version`；二进制路径是项目`.mcp.json`里的`command`，CLI不必在PATH上。

6. 发生受AOCI管理对象变化时，待其达到本次任务的最终稳定状态后，只调用一次 `aoci_maintain`。不要在每次中间修改后逐文件维护。

7. 若维护结果返回真实语义候选，Host 模型必须基于每个候选绑定的对象和必要证据，独立创作完整标签与F/R/A/S更新。通过 `aoci_update_entry` 一次提交当前机器签发批次的完整候选集合，同时原样保留每项路径与对应domain批次身份；`source_sha256` 与 `candidate_id` 可以省略，由服务端按签发的批次取得。`max_entries`只限制单次请求和原子事务，不限制logical plan、Whole-Index或Managed Scope。`remaining`非零时，在当前批次成功Apply后重新调用Maintain并从新preimage继续；绝不能为满足transport上限缩减Index覆盖或自行截取返回批次。

   没有足够证据时不得猜写、套用模板或为消除待办而生成缺乏证据的认知；自0.2.0起 `aoci_report` 不再写入，改由 `aoci_maintain` 的 findings 与 Guide 承载这类不确定性。

8. 必须遵守工具返回的结构化状态和安全边界：

   - `repair_required`：`aoci_maintain` 返回 `status=repair_required` 且 `result=authoring_required` 是领取待创作批次的正常状态（不是失败）；只有 `aoci_update_entry` 返回带 `findings` 的 `repair_required` 才表示写入被拒，此时只修复明确命中的候选并重提当前机器签发的完整批次；
   - `stopped`：结束当前写入尝试并检查 `failed_step`、错误、正式写入证据与Recovery。auto模式下，已证明零写入则记录closure并重新Plan；完整Intent和可证明postimage则Resume；策略要求Rollback且preimage可证明则精确恢复后重新Plan。只有证据不足、第三方正式字节冲突、需要审批或外部动作，或命中其他真实安全边界时，才停止整个用户任务；
   - 冲突、审批、人工裁决、权限和安全信号不得忽略；
   - 已经对齐后不得重复维护或重复写入；`refresh_ready_for_overview` 是checkpoint事实，由Agent决定是否为下一阶段请求普通完整Overview。

   维护完成后如果又修改了任何受管理对象，之前的维护结果失效，应在新的最终稳定状态重新完成收尾。

9. 用户只限制业务文件范围，但没有明确禁止仓库托管资产时，AOCI托管资产可以在收尾阶段为保持认知一致而更新，并应在审计和提交中与业务文件区分。

   用户明确禁止修改 `aoci.txt`、`.aoci`、元数据或任何额外文件时，以用户限制为准，不得写入，并如实报告剩余不一致。

### 专项流程

初始化、完整索引生成、Header生成、Entries生成、数据库结构索引、Curation、人工评审和故障恢复，只按当前AOCI Guide或工具在对应阶段返回的指令、命令和安全停点执行。

不预加载、不猜测，也不自行重建这些专项流程。平台调用方式、请求格式、批次上限、审批规则、索引格式细节和恢复步骤由对应Guide、工具说明、模型Prompt和CLI帮助按需提供。
<!-- aoci:end -->
