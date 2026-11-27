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
scripts/   构建（build_pc.bat / build_ndk.bat / build_all.bat）、部署、测试、基准、KO 源码同步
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
scripts\build_pc.bat              # 或 scripts\build_all.bat [-Target pc|android|all]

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
