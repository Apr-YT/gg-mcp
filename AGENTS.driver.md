# AGENTS.driver.md — 驱动 / 内核模块 / hwbp / 隐蔽性（AGENTS.md 分册）

> 2026-11-04 从 AGENTS.md 拆出（原 50 条/963 行，见 BACKLOG P1-15）。
> **编号沿用主文件历史顺序，不重排**（条目间互引"见第 N 条"依赖原编号）。
> 跨文件引用请回主文件《已知债索引》查条目所在分册。

4. **rwproc33 崩内核的四点修复（2026-10-22）—— 现状见第 27 条**。
   根因在驱动侧：`__pa(si.totalram)` 当物理地址上界、`get_proc_phy_addr` 不判 pmd 大页、
   `__va()` 后无 pfn 有效性守卫、页表遍历在 `mmap_lock` 外。四处都改在
   `build/rwProcMem33` 源码里。
   ⚠️ 第四点「加守卫」当时的实现写错了地址基准（`PHYS_PFN(cur - PAGE_OFFSET)` 少减
   `memstart_addr`），反而引入"部分页静默丢弃"的回归；真因分析与修法见第 27 条。
   「不能用 totalram 当上界」这条本身成立：真机实测合法 paddr 可达 0xaffffefff
   （末端 bank），而 RAM 只有 11.6GB（PA_BITS=48）。

20. **两个内核模块都改过名**（2026-10-22 改 hwbp，2026-10-23 改内存模块）。
   改法一致：模块目录的 Makefile 换 `obj-m`，源文件名保持不变。

   | 原模块名 | 现模块名 | 产物 | 改法 |
   |---|---|---|---|
   | `hwBreakpointProc_module` | **rwNova** | `rwNova_6.12.69.ko` | `obj-m += rwNova.o` / `rwNova-y := hwBreakpointProc_module.o` |
   | `rwProcMem_module` | **rwNova33** | `rwNova33_6.12.69.ko` | `obj-m += rwNova33.o` / `rwNova33-y := rwProcMem_module.o` |

   **两个名字不能相同** —— 同名模块第二个 `insmod` 直接 `-EEXIST`。

   ⚠️ **`build/rwProcMem33/` 是上游克隆，本身不入库**（`.gitignore` 的 `build/*`，它带自己的
   `.git`、未推送提交和本地修复，`git add` 会把它当 gitlink）。**源码快照已入库 `ko/rwProcMem33/`**
   （2026-10-23，184 个源文件），`obj-m` 改名也已在快照里；两边漂移由
   `scripts/check_ko_src_sync.py` 发现，改完工作副本用 `scripts/sync_ko_src.py` 回写快照。
   换机器/重新 clone 后：用 `ko/rwProcMem33/` 的源码，或把它 cp 到 `build/rwProcMem33/`
   （编译脚本按后者路径找文件）。反向（快照→工作副本）没有脚本，手动 cp 前先
   `git -C build/rwProcMem33 status` 看清会不会覆盖本地修改。
   - `build/rwProcMem33/rwProcMem33Module/rwProcMem_module/Makefile`：
     `obj-m += rwNova33.o` / `rwNova33-y := rwProcMem_module.o`
   - 编出的 `rwNova33.ko` → 放 `build/ko/rwNova33_<内核版本>.ko`
   编译要用 `/root/gki`（有完整 `modules` 目标），且必须跑
   `build/ko/_dev/fix_modc.py` 修 `__version_ext_names[] = ;` 那个上游缺陷，
   见 RWPROC33_ADAPTER.md §10.4.1。
   **proc 节点名不受影响**：它来自 `CONFIG_PROC_NODE_AUTH_KEY`
   （内存 `e84523…` / 断点 `dce377…`），跟模块名无关，所以 agentd 的探测路径照旧。

   原来
   `build_hwbp_ko.sh` 里做了 `obj-m += rwNova.o` + `rwNova-y := hwBreakpointProc_module.o`
   （源文件名不变，只改加载名与产物名）。**proc 节点名不受影响** —— 它来自
   insmod 参数 `proc_key=<proc-key>`（2026-11-27 起运行期传入，源码与文档都不留
   真值），所以 agentd 的探测路径照旧。

   **改这里最容易出事的一点**：原来 `build/ko/` 里的 afei prebuilt 靠「与自编译版
   **同名覆盖**」被消灭。改名后不再同名 → prebuilt 会以 `hwBreakpointProc_*.ko`
   留在 staging，而 `install_ko.sh` 会遍历目录里所有 `.ko` 逐个 insmod →
   **那份 prebuilt 一加载就可能打崩整机**（枚举从 0 起始、命中回调用 mutex）。
   `deploy.ps1` 现在显式 `Remove-Item $Stage\ko\hwBreakpointProc_*.ko`，别删这行。
   同理 push 要按 **staging 目录**遍历，不能按 `$koFiles`（rwNova 是后补进 staging 的）。

21. **hwbp 曾被误判为「不可用」**（2026-10-22，已改判）。当时把 `GET_NUM_BRPS=-1`
   直接写成「模块命令码不一致」，实际是 bp 节点错指到了内存模块。**以第 22/23/24 条为准**，
   别再照旧文案去重编模块。

22. **两个模块的 proc 节点长得一样，光看路径分不出谁是谁**（2026-10-22 修）。
   都是 `/proc/<auth_key>/<auth_key>`（mem `e84523…` / bp `dce377…`），
   把 `--rwproc-bp-key` 写成 mem 的 key 时，open 会**成功**，然后 GET_NUM_BRPS
   打到内存模块上返回 -1 —— 表现和"模块命令码不对"一模一样。
   现在 `driver.c` 的 `rwproc_open_node` 带类型校验：打开后先发一次
   `GET_NUM_BRPS`，`read>0` 判为断点模块、`read<=0` 判为内存模块，不匹配就
   关掉并明确报「is the memory module, not breakpoint — key 配反了」。
   **探测只有这一条命令是安全的**：内存模块的 cmd4 是 WRITE_PROCESS_MEMORY、
   cmd5 是 CLOSE_PROCESS，拿它们试探会在真正的断点上写内存 / put_pid。

   **自动扫描（不传 key）实测在真机上是无效的**：模块 `hide_procfs_dir` 之后
   `readdir("/proc")` 列不出 key 目录、`access()` 也失败 → 「memory module node
   not found」。所以 `start_agentd.sh` 里那两行显式 key 是**必需**的，别当成冗余删掉。
   扫描分支留着只为模块未隐藏的场景（本地调试）。

23. **hwbp 在 `[stack]` 最后一页（紧邻栈顶 4KB）注册会 `EINVAL`**（2026-10-22 实测）。
   同一 vma 里 0x…df000 成功、0x…ff000~0x…fff00 全部 `errno=22`，
   与进程无关（换 pid 一样），换 type/len 也一样。设断点时避开栈顶那一页。
   **排查时别被 `no thread registered` 带偏**：`start_all` 把每个线程的失败原因
   全吞了，地址不合法和进程不可注册报的是同一句话。用
   `build/ko/_dev/hwbp_inject.c` 逐步打印 OPEN/INST/UNINST 的返回值与 errno。
   另外 `HWBP_MAX_HANDLES=16`（模块静态句柄表，`hwBreakpointProc_module.c:28/288`）：
   已注册 16 个断点时再 INST 由模块直接回 `ENOSPC`。这是正常语义，但它同时意味着
   **watch 对一个进程最多只覆盖前 16 个线程**（`start_all` 按 `/proc/<pid>/task`
   顺序注册，第 17 个起全部 ENOSPC 被 `continue` 跳过）。systemui 这种 200+ 线程的
   进程，只有前 16 个线程的命中能被看到 —— 别把"没命中"当成"地址不对"。

24. **hwbp 命中链路已真机验证**（2026-10-22 夜，`hits=64` + 寄存器/反汇编都对）。
   验证用自建靶子而不是猜地址：`build/ko/_dev/bp_target.c`（每秒写 1000 次全局变量，
   打印 `&g_var` 和 `tick` 的地址，`-static` 非 PIE 所以地址稳定），
   `hwbp_hits.c` 直连模块看 COUNT/DETAIL。游戏进程会冻结、栈地址又挑不出稳定可写点，
   拿它们验证命中率纯靠运气。

   **踩到的真 bug（`driver.c` 的 `rwproc_hwbp_get_hits`）**：33 字节请求头里的
   `buf_size` 才是内核决定回写多少的字段，`resp_cap`（read() 的 count）不进协议头。
   原来 DETAIL 调用传的是 `NULL, 0, bytes`（data_size=0）→ 模块
   `if (size < sizeof(HWBP_HIT_ITEM)) return -EINVAL;` 恒失败 →
   **watch_poll 永远 0 条**，而 COUNT 正常（它不检查 size），所以表面上
   "断点能注册、就是没命中"。已改为 `NULL, bytes, bytes`,并加了结构护栏
   `tests/unit/check_hwbp_detail.py`（`run_tests.bat` 会自动跑，正反两向验过）。

   **能力边界**：模块 `hit_arr` 只在 `hit_count < HWBP_HIT_CAP(1024)` 时写入
   （`record_hit_details`），满了就不再记录 —— 高频断点看到的是**最早 1024 次**
   命中，游标推完就永远 0。watch 适合低频事件（某函数被调用、某变量被改几次），
   不适合监控高频写。

27. **KO 版本谱系 + 读路径的 memstart_addr 陷阱**（2026-10-23 两次实测定案）。

   **现役 KO**：`rwNova33_6.12.69.ko`（305824 = 内存读写）+ `rwNova_6.12.69.ko`
   （359504 = 硬件断点），都由 `scripts/build_rwproc_ko.sh` 从当前源码重编，
   ITEST ALL PASS、全量搜索 3.3s / 20698 条不崩。

   | 文件 | 大小 | 状态 |
   |---|---|---|
   | `rwNova33_6.12.69.ko` | 305824 | **现役**（含 memstart_addr 修复 + 隐藏项） |
   | `rwNova_6.12.69.ko` | 359504 | **现役**（hwbp，加 `ccflags-y += -Wno-error` 后可编） |
   | `rwproc_v2.ko` | 307640 | 历史最好的旧版，保留备查 |
   | `rwProcMem_gki.ko` | 307584 | 读全 0，弃用 |
   | `_dev/rwproc_dbg.ko` | 330712 | 唯一带 `CONFIG_DEBUG_PRINTK`，只用来抓页表日志 |
   | `prebuilt/rwProcMem_slim.ko` | 39552 | **vermagic 不匹配**，insmod 直接 Exec format error |

   ### 读路径的真实根因（推翻此前两次结论）

   现象：`driver self-test` 读**自身进程**时好时坏（"both reads FAILED, r=4 但内容 0"），
   部分页静默读不到；跨进程读低地址却正常。

   此前写过两个错误结论，都废弃：~~"virt_addr_valid 把合法 pfn 判成非法"~~、
   ~~"paddr 越界"~~（paddr 0x89b68124c 落在 0x880000000–0x8af8fdfff 段内，合法）。

   **真因**：`phy_mem_fast.h` 的守卫算 pfn 时用了
   `PHYS_PFN((unsigned long)cur - PAGE_OFFSET)` —— 少减了 `memstart_addr`。
   arm64 线性映射是 `__va(p) = p - memstart_addr + PAGE_OFFSET`，所以
   `cur - PAGE_OFFSET = p - memstart_addr`，**不是 p**。本机 memstart_addr ≈ 2GB
   （0x80000 页）。诊断版实测同一次读：

   ```
   rwdbg[0] pfn_calc=0xa6238e   ← PHYS_PFN(cur - PAGE_OFFSET)，少了 2GB
            pfn_v2p =0xae238e   ← virt_to_pfn(cur)，正确
   ```

   后果：真实 paddr 有效、但错位的 pfn 落进 MMIO 空洞时 `pfn_to_online_page` 返回
   NULL → 整页静默丢弃。**每页是否被丢取决于地址，所以表现为"时好时坏"，
   而不是稳定失败 —— 这是它查了两轮才揪出来的原因。**

   修法（已落地）：两处守卫改成 `pfn_to_online_page(virt_to_pfn((void *)cur))`，
   `virt_to_pfn` 内部走 `__virt_to_phys`，已扣 memstart_addr。

   **修复前后实测（同一台设备、同一进程类型）**：全量搜索 count 13681 → **20698
   （+51%）**，耗时 3.3s 基本不变 —— 也就是说**之前约三分之一的页根本没被读到**，
   搜索结果是"漏"的。这条对所有读写路径生效，不只是 self-test。

   **部署源**：`build/ko/rwNova33_6.12.69.ko` 已入库（`build/ko/*.ko` 是早期就被
   跟踪的少数文件）；`build/ko_built/` 未跟踪、只在本机。换机器先 `ls -la` 对大小。

28. **「一个驱动变成两个」的根因：deploy 的 staging 目录从不清理**（2026-10-23 修）。

   `deploy.ps1` 把 `build\ko\*.ko` 拷到 `%TEMP%\ggmcp_stage\ko\`，再**按 staging
   目录遍历推送**（这是为了不漏掉后补进去的 rwNova）。但 staging **跨次保留且从未
   清空** —— 2026-10-21 首次部署时 `build\ko\` 里那个 `apr_dlkm.ko`（rwProcMem 的
   原始编译名，`build_rwproc_ko.sh` 的产物就叫这个）被拷进去后再没出来，
   而 `build\ko\` 后来改用了 `rwProcMem_<内核版本>.ko` 命名，
   于是这份 10-21 的旧文件每次部署都被推到设备上。

   后果：设备上 `apr_dlkm.ko`（39552）与 `rwProcMem_6.12.69.ko` 并存。两个都是
   rwProcMem、模块名不同（`apr_dlkm` / `rwProcMem_module`）所以都能 insmod，
   但 proc 节点只有一个 —— 先加载的占住 `/proc/<key>/<key>`，后加载的
   `proc_mkdir` 失败 fallback 到 /proc 根（`strings apr_dlkm.ko` 里能看到这句日志）。
   **agentd 永远打开先加载那个**，于是「换了 KO 但行为没变」就成了灵异现象。

   已修：`deploy.ps1` 每次部署前 `Remove-Item "$Stage\ko\*"`。
   若再看到设备上出现 `apr_dlkm.ko`，说明 staging 又被污染了 —— 直接删掉即可
   （它没有任何独立功能，就是 rwProcMem 的别名）。

29. **隐蔽性基线（2026-10-23 落地，动驱动前先读这条）**。

   两个内核模块原本各 10 处裸 `printk`（含 `Hello/Goodbye <设备名>`、
   `[rwProcMem] module hidden by default`），dmesg 里 `grep -i rwproc` 能直接看到；
   proc 节点权限是 `S_IRUGO|S_IWUGO`（0666）。**任何 App 都能打开它**，等于
   "藏了个地址但没锁门"。现在：

   | 项 | 改法 |
   |---|---|
   | 20 处裸 `printk` | → `printk_debug`（受 `CONFIG_DEBUG_PRINTK`，当前关闭＝空函数） |
   | 4 处 `proc_create` 权限 | `S_IRUGO\|S_IWUGO` → `S_IRUSR\|S_IWUSR`（0600） |

   真机实测（重启后干净状态）：`dmesg` 里 rwproc/rwnova **0 条**；节点 `-rw-------`；
   非 root 打开 → `Permission denied`；`ls /proc` / `/proc/modules` / `/sys/module`
   均查不到。**改完必须同时验证这三条，缺一条就是没生效。**

   **仍是暴露面，按性价比排**（要动之前先确认目标）：
   - `CONFIG_PROC_NODE_AUTH_KEY` 是**编译期固定值**（内存 `e84523…` / 断点 `dce377…`），
     全设备同一把钥匙 —— .ko 一旦外流就永久失效。`strings` 能直接读出来。
   - 目录项只在 readdir 里被过滤（kprobe hook `proc_root_readdir`），
     **知道路径就能 open**。真正的"不存在"要靠 `anon_channel.h`（匿名 inode，不建
     proc 节点），代码已写好但 `ver_control.h` 里是 `//#define CONFIG_USE_ANON_CHANNEL`。
   - `cfi_bypass.h` 只 patch、**没有 restore**，内核 text 长期处于被改状态，
     完整性自检能抓到。
   - debugfs 挂上后 `/sys/kernel/debug/kprobes/list` 会列出 `proc_root_readdir` 探针。

   **hwbp 编不过的坑（已解）**：`anti_ptrace_detection.h` 里两个未引用的 static 函数
   被完整 GKI 树的 `-Werror` 判死，`KCFLAGS=-Wno-error` **压不住**（那是内核自带的），
   必须用模块级 `ccflags-y += -Wno-error`。另外 `hwbp_proc.c` **不参与编译**
   （Makefile 只有 `obj-m += hwBreakpointProc_module.o`），里面的 cdev/`/dev` 节点
   全是死代码 —— 别照着它找 `/dev/rwNova`。

31. **匿名 inode 通道已启用（2026-10-23）—— 但"节点不建"做不到，别被这个说法误导**。

   现状：`CONFIG_USE_ANON_CHANNEL` 打开后，agentd attach 时通过 proc 通道发
   `CMD_ANON_GET_FD(14)`，驱动在当前进程 `fd_install()` 一个
   `anon_inode:rwproc`，之后**内存模块的所有命令改走 `ioctl(fd, 33, buf)`**。
    实测：`ls -l /proc/<agentd>/fd` 里是 `6 -> anon_inode:rwproc`；
    搜索/读写/refine 全部正常（ioctl 路径与 read 路径耗时持平，0.11~0.18s）。

   **为什么不能"纯匿名、proc 节点完全不建"**（这条别再去试，会白做一轮）：
   `fd_install()` 装的是**发起该系统调用的进程**的 fd 表。它只能在用户态
   触发的路径里执行，而用户态第一次触发的唯一入口就是 proc 节点
   （`anon_channel_install_fd()` 的注释里有 2026-10-10 的真机验证：
   放 init 里只会装进 insmod 进程，insmod 一退 fd 就没了）。
   所以 proc 节点必须保留 —— 它是 bootstrap，也是 agentd 崩溃重启后的重连入口。

   **改动要点**（`agentd/driver.c`）：
   - `rwproc_call_ex` 内部判断 `use_anon = (rwproc_anon_fd >= 0 && fd == rwproc_mem_fd)`，
     命中就换 fd + 走 ioctl；**断点模块仍走 proc read**（只有内存模块启用了匿名），
     两个 fd 不能混用。
   - 取 fd 用 `rwproc_call`（out=NULL）而不是 `rwproc_call_ex`：驱动返回值就是
     fd 号，而 call_ex 的 out 长度校验会把 "r=fd号" 当成回写长度，fd 号大一点
     就误报 `result overflow`。
   - `ioctl` 的 cmd 必须 ≥ 33（驱动用它做布局校验），arg 指向 `[33B 头][payload]`。
   - 拿不到时只记日志、继续用 proc read —— 不致命。

   **仍然存在的暴露面**：proc 节点还在（0600 + readdir 隐藏），知道 key 就能开。
   想再进一步只能接受"agentd 不能重启"（删节点 = 断了重连入口），或者
   让驱动主动往指定 pid 塞 fd（`task_work_add`，但 pid 要在 insmod 时传）。

   **修正（2026-11-28）**：上面「断点模块仍走 proc read」只在一段时间内成立
   （2026-11-12 断点模块的开关被关掉之后）。2026-11-28 起断点模块的匿名通道
   重新打开（根因见第 65 条），两个模块又都走 ioctl；agentd 的分流判据是
   「按 fd 归属分别取 mem / bp 的匿名 fd」，不是原来的单一 `rwproc_anon_fd`。

32. **fd 表才是最大的暴露面；两个模块现在都走匿名通道**（2026-10-23 定案）。

   ### fd 表比节点本身更容易被命中

   agentd 的 `/proc/<pid>/fd` 里，proc 节点的 fd 会显示成
   `N -> /proc/<key>/<key>` —— **扫一遍 fd 表就能发现节点，不需要知道 key**。
   之前几轮都在优化"怎么藏节点"，没看"谁还开着它"。

   现在两个模块都升级到匿名 inode：

   | 模块 | 通信 | fd 表显示 |
   |---|---|---|
   | rwNova33（内存） | ioctl | `anon_inode:dmabuf` |
   | rwNova（断点） | ioctl | `anon_inode:dmabuf` |

   拿不到匿名 fd 时才退回 proc read（`pmfd<0` 式兜底，不影响功能）。

   **修正（2026-11-28）**：上表在 2026-11-12 ~ 11-28 之间**不成立**（断点模块
   被关掉、退回 proc read，fd 表里留下 `N -> /proc/<key>/<key>`）。11-28 起因
   第 65 条重新打开，表格恢复成立；`check_stealth.sh` 第 6 项的期望值同步从
   「>=1 个匿名 fd」改成「>=2 个」（内存 + 断点各一个）。

   ### 三个改动点（按踩坑顺序）

   1. **匿名 inode 名字 `"rwproc"` → `"dmabuf"`**：原名等于在 fd 表里写着
      "内存读写通道"，dmabuf 是 Android 上极常见的内核对象。
   2. **拿到匿名 fd 后立刻 close 掉 proc fd**（`rwproc_anon_upgrade()`）：
      节点路径从 fd 表消失；`rwproc_mem_fd` 直接改指匿名 fd，所有
      `rwproc_mem_fd < 0` 的判断照旧成立，调用点不用改。
   3. **⭐ 按 fd 归属取匿名 fd**（这是 hwbp 的 bug，害我排查了两轮）：

      ```c
      // 错：不管哪个模块都取内存模块的 fd
      int anon_fd = use_anon ? d->rwproc_anon_fd : -1;
      // 对：
      if (d->rwproc_anon_fd >= 0 && fd == d->rwproc_anon_fd)      anon_fd = d->rwproc_anon_fd;
      else if (d->rwproc_bp_anon_fd >= 0 && fd == d->rwproc_bp_anon_fd) anon_fd = d->rwproc_bp_anon_fd;
      ```

      症状极具误导性：断点模块的命令被发到内存模块的匿名 fd 上，
      `GET_NUM_BRPS(3)` 被当成 `READ_PROCESS_MEMORY` 执行，返回 **-14 (EFAULT)**
      （空句柄），表现为 `ioctl(cmd=3) failed: Bad address`。
      而 `getCpuNumBrps()` 是纯位运算 `((read_cpuid(ID_AA64DFR0_EL1)>>12)&0xf)+1`，
      根本不可能返回负数 —— 这个矛盾就是定位的突破口。

   ### 排查工具（`build/ko/_dev/`，不入库）

   - `anon_probe.c`：单模块 —— 分别测 proc read / 取 anon fd / anon ioctl 三步。
   - `anon_two.c`：复现 agentd 的双模块 fd 序列，打印每个 anon fd 上 `cmd=3`
     的返回值，**一眼看出 fd 归属**（返回 6 = 断点模块，返回 -14 = 内存模块）。
   下次怀疑"fd 发错模块"，先跑 `anon_two`，别再靠日志猜。

   ### 仍然做不到的（架构限制，别硬试）

   - **proc 节点不能删**：`fd_install()` 装的是发起系统调用的进程的 fd 表，
     只能在用户态触发的路径里执行；而用户态第一次触发的唯一入口就是 proc 节点。
     节点同时是 agentd 崩溃重启的重连入口。
   - **key 不能随机化**：key 是路径名，agentd 靠它 open；而 readdir 又被
     `hide_procfs_dir` 过滤掉了，随机化后 agentd 无从发现（死锁）。
     要突破只能让驱动用 `task_work_add` 主动往指定 pid 塞 fd，pid 得在 insmod
     时传、agentd 重启即失效 —— 那是换一种运维约束，不是"修好"。

   ### 测 hwbp 的坑

   ARM64 只有 6 个硬件断点槽。`gg_watch_set` 之后**必须 `gg_watch_clear`**，
   否则后续 itest 的 `hwbp INST` 返回 -1（表现为"代码坏了"，实际是槽被占）。
   另：itest 的 hwbp 段在探测失败时会打 `[skip]` 然后继续，
   **`ITEST ALL PASS` 不等于 hwbp 验过** —— 必须看有没有 `bp id` 那两行。

33. **隐藏性自检脚本 `scripts/check_stealth.sh`**（2026-10-23）。

   改完驱动或 agentd 的通信层，**先跑这个再谈"改好了"**：

   ```
   adb push scripts/check_stealth.sh /data/local/tmp/cs.sh
   su -c 'cp /data/local/tmp/cs.sh /data/adb/GG-Ghost/check_stealth.sh
          chmod 755 /data/adb/GG-Ghost/check_stealth.sh
          sh /data/adb/GG-Ghost/check_stealth.sh'
   ```

   12 项检查，任一 FAIL 退出码 1：

   | # | 检查项 | 判据 |
   |---|---|---|
   | 1 | dmesg | 无 rwproc/rwnova/rwproc33 字样 |
   | 2 | /proc/modules | 查不到模块 |
   | 3 | /sys/module | 查不到模块 |
   | 4 | ls /proc | 查不到两个 key 目录 |
   | 5 | 节点权限 | `-rw-------` |
   | 6 | agentd fd 表 | 无 `/proc/<key>/<key>` 链接 |
   | 7 | 匿名 fd 数 | ≥2（两个模块都升级） |
   | 8 | fd 名 | 无 `anon_inode:rwproc`（应为 dmabuf） |
   | 9 | kallsyms | 无 `[rwNova` 符号 |
   | 10 | debugfs kprobe | 未挂载 或 无 proc_root_readdir 探针 |
   | 11 | 非 root 打开 | 必须被拒 |
   | 12 | 功能 | agentd 日志有 `channel OK`（隐藏不能以功能为代价） |

   第 12 项是刻意加的：**只验"看不见"不验"还能用"，很容易把驱动改瘸了还庆祝隐藏成功**
   （本轮 hwbp 的 fd 归属 bug 就是这样 —— 隐藏全过、功能全挂）。

   当前实测：**PASS=12 FAIL=0**。

34. **CFI 补丁无法消除（别再试编译期方案）**（2026-10-23 论证）。

   `cfi_bypass.h` 干的事：用 `aarch64_insn_write` 逐 4 字节把
   **`__cfi_check_fail` / `__cfi_slowpath` / `__ubsan_handle_cfi_check_fail_abort`**
   这几个失败处理函数改成空操作。它不碰检查逻辑本身，只让"检查失败"不 panic。

   为什么必须这么做：内核开 `CONFIG_CFI_CLANG=y` 后，**所有间接调用点**都插了
   `__cfi_check()`。hwbp 把 handler 注册成 perf_event 回调，内核在**自己的调用点**
   用函数指针调它 —— 这个检查在调用方，不在模块里。

   所以**编译期关掉模块的 KCFI 插桩（`-fno-sanitize=kcfi`）解决不了**：
   模块自己少插几个检查，内核侧的检查照旧，回调一进来就 panic。
   真要用编译期方案得连内核一起改（不现实）。

   现状风险：patch 常驻 → 内核 text 与磁盘 Image 不一致，理论上完整性自检能抓到。
   判据是"需要 root + 主动算 text hash"，比 dmesg/fd 表那类被动暴露面高得多。
   **做隐藏性优化时不要动这块** —— 关掉直接 panic，且没有替代路径。

   顺带：`disable_kprobe_blacklist()` 也在同一个 `#ifdef` 里，它是给
   `rw_sym_lookup` 探敏感符号用的（`modules` 链表等），关掉会让 UNHIDE 逃生舱失效。

43. **共享内存控制环（anon_ring）：审查已过，真机未验（2026-11-03）**。
   工作区那批未提交改动 = 内核 `anon_ring.h`（mmap 数据面，去 ioctl 足迹）
   + agentd `--ring` 对端 + 两模块 fd 改名 `[eventpoll]`。对抗性审查结论、
   修复与真机验收清单见 **`docs/engineering/RING_REVIEW_20261103.md`**，要点：

   - **已修的 P0**：环超时后不得复用（同一 seq 会让新命令静默拿到旧命令的
     结果）—— submit 超时/STOPPED 返回 -2，call_ex 拆环回落 ioctl，重连才重建。
   - **改环/动这段前先读那份报告的"遗留观察"**：R-4（handler 定长回写无视
     buf_size）是有意不修，理由在报告里。
   -    真机验收 5 步在第 5 步要**同步改 `check_stealth.sh` 第 8 项判据**
     （fd 名 dmabuf → [eventpoll]）。当前设备上的 .ko 没有 .mmap，`--ring`
     会自动回落 ioctl——这条本身就是一条回归验证路径，别当成故障排查。

56. **rwproc 写不 fault-in 未驻留页：返回 0、不报错（2026-11-12 真机实证）**

   `OnCmdWriteProcessMemory` 在 `is_force_write=false`（agentd 恒传 0，因为
   强写会 panic，见第 27 条）时逐页走 `get_proc_phy_addr`：**页表项不存在
   （页从未被访问过）时返回 0，循环 `break`，最终返回已写字节数**。
   于是"往一块刚 mmap、还没碰过的内存写 4KB"会得到 `wr == 0` 且
   `last_error` 为空 —— 看起来像成功，实际一个字节都没写。

   - 调用方必须按**返回长度**判定成败（agentd handler 和 itest 都是这么写的），
     不能只看"没有负值"。
   - 需要写未驻留页时，唯一安全路径是让目标进程自己先把那页 touched
     （用例 15 的种子页就是这么修的，见 agentd 册第 55 条）。
   - 读路径同理：`force=0` 读未驻留页会短读，所以 dump 遇短读即失败
     （"残缺即失败"），补零备份比不备份更危险。

58. **自监视自触发会挂死：同一 task 同时是断点目标和写入者（2026-11-27 真机实证）**

   复现范围（写准确，别扩大）：在旧 KO（2026-10-23，367,112 B，md5 `3fe1c198…`）与
   自构建的 153,928 B 版（`-g0`，md5 `c43556…`）上均实测复现；**2026-11-27 上机的
   部署版（62,760 B，md5 `e7518117…`）未单独复现这一条**——换成 fork 靶子后的冒烟
   不再走自监视路径，该版是否同样卡死未验证，不要写成"三版都复现"。
   与 11-12 的两个改动（`CONFIG_ANON_RING` 关闭、key 改 `module_param_string`）无关。

   ```
   pid   = getpid()
   cookie = /proc/<key>/<key>  CMD_OPEN_PROCESS(pid)
   bp     = CMD_INST_PROCESS_HWBP(cookie, &g_var, param3=8|W<<8)   // 0 返回，句柄正常
   g_var  = 1;                                                    // 首次写即卡住
   ```

   现象：进程永久停在第一个 store 上，`/proc/<pid>/stat` 状态 `R`，
   `utime+stime ≈ 0.05s`（20 分钟累计），`nonvoluntary_ctxt_switches ≈ 72k`；
   内核无 oops、无 hung task、`dmesg` 干净，`/proc` 节点对其它进程仍秒回，
   agentd 与系统其余部分正常。**不是内核 panic，是单进程卡死**。
   上述读数在两版上一致，可直接用 `HWBP_INVARIANTS.md` 的冒烟清单复现。

   - **规避形态**：断点必须装在另一个 task 上。fork 一个靶子进程，父进程
     OPEN(子 pid) → INST → 通过管道命令子进程写目标地址 → 父进程查命中。
     这正是 agentd 与 itest 的真实形态（`install`/`watch` 都是对目标 pid 操作），
     所以业务链路不受此条影响，只有自测/自监视写法会踩到。
   - **未定位到具体内核路径**：`printk_debug` 编译期关闭、`/sys/fs/pstore` 为空，
     拿不到异常现场；可能是 ARM64 调试异常在 store 提交前反复重入，也可能是
     perf 覆盖回调与 raw_spinlock 的自锁。**在查清前不要把"自监视"当成可用用法**，
     也不要因为它"在旧版也这样"就判定无害。

59. **W/R 型观察点命中后指令永不返回，目标进程冻死（2026-11-27 根因确认并已修复）**

   **真结论（口径以此为准）**：W/R 型（数据/读）硬件观察点命中后，本模块的回调
   只记录、不推进 ELR、也不摘 WCR 使能，异常返回后 CPU 重试**同一条**访存指令，
   于是无限重入 —— **不是"风暴/放大"，是目标进程永久冻死**：store 从未提交
   （MAP_SHARED 里读到的值恒为旧值），进程再无任何进展。机制与三条被证伪的规避
   捷径见第 63 条。

   **旧的「3,590 / 84,828 / 200,575」怎么读**（早前把它写成"约 3,600 次异常/次 store"，
   分母是错的，这里改正）：
   - 这三个数是**不同时刻的采样值**。`hit_total_count` 一直在涨，读数只是"采样窗口
     结束那一刻累计了多少次陷入"；分母（20 次写）**从来没写完**——20 次 store 一次
     都没提交成功，这个分母根本不存在。
   - 实测陷入速率 **3.7–5.0 M 次异常/秒**（单线程单核同样复现）。采到 71,826 还是
     200,575 只取决于哪一刻停止采样，与"放大倍数"无关。
   - `hit_item_arr_count` 恒为 1024（`HWBP_HIT_CAP` 封顶），`GET_HWBP_HIT_DETAIL` 里
     最早的 1024 条时间戳集中在极短窗口内，按命中序列还原行为**必然失真**。
   - 所以修复前 **W/R 型的 `hit_total_count` 不能当"目标写入次数"用**；X 型不受影响
     （5 次调用 = total 5 / items 5，且数据照常落盘）。

   **修复后真机读数**（同一探针、20 次访问；`sh /data/local/tmp/run_wregress.sh`）：

   | 用例 | total | 靶子完成 | 数据是否真正落盘 | 状态位 |
   |---|---|---|---|---|
   | W len8 对齐 | 20 | 是 | 末值=20 | 0x1 STEPOVER |
   | W len4 / len1 对齐 | 20 / 20 | 是 | 末值=20 | 0x1 |
   | W len4 @+4（非对齐） | 20 | 是 | 末值=20 | 0x1 |
   | W len1 @+3（非对齐） | 20 | 是 | 末值=20 | 0x1 |
   | R len8 / len4 | 20 / 20 | 是 | 读回原值 | 0x1 |
   | X 型 5 次调用 | 5 | 是 | — | 0x0（X 不走 step-over） |
   | 槽位不足（连装 6 个 W） | 20 | 是 | 末值=20 | 第 5/6 个 INST 返回 -28(ENOSPC) |

   旧口径的遗留要求（"计数类断言一律用 X 型"）**已解除**：W/R 现在也是 1:1，可直接断言。
   复测资产：`tests/integration/hwbp_smoke.c`（T08 打印 total/items）；修复验证探针
   见第 63 条。

60. **readdir 竞态（单全局 `old_filldir`）在本机不可证伪：0 vs 0（2026-11-27 真机实测）**

   背景：内存模块 `hide_procfs_dir.h` 旧实现只有一个 `static filldir_t old_filldir;`——
   `handler_pre` 每次命中都覆盖它，`my_filldir` 每次委托都读它。理论上 32 位进程
   （compat_getdents → `compat_filldir`，写 `compat_linux_dirent`）与 64 位进程
   （getdents64 → `filldir64`，写 `linux_dirent64`）并发 readdir 时会串用 actor，
   一方拿到异类布局写出坏条目。2026-11-27 已把断点模块那套「按 `dir_context` 指针
   索引的小表 + spinlock」逐字移植过来（`76a008e`），但**真机没跑出差异**：

   | 模块 | 参数 | 32 位 errors | 64 位 errors |
   |---|---|---|---|
   | 旧 42,256 B（md5 `b5056496`，单全局） | 8 线程 × 2000 轮，两进程同时跑 | **0** | **0** |
   | 旧 42,256 B（同上） | mixed：同进程内 legacy getdents + getdents64 对撞 | **0** | **0** |
   | 新 44,224 B（md5 `2311b3fc`，ctx 小表） | 同上两组 | **0** | **0** |

   **结论原样记录：0 vs 0，不可证伪。不要写成「修复已验证」。**

   原因（这条比结论本身更有用）：Redmi myron 是 64 位纯环境 ——
   `ro.product.cpu.abilist` 只有 **arm64-v8a**，32 位二进制由
   `/system_ext/bin/tango_translator` + 内核 `tango32` 模块翻译执行
   （`/proc/<pid>/exe -> /system_ext/bin/tango_translator`、`personality=0`，
   `tango32` 自带 `filldir64`）。所以 32 位那侧的 readdir 在内核里同样落到
   `filldir64` 一族，与 64 位同族：旧实现的全局永远只被写成同一个值，
   跨 actor 串扰**构造不出来**。旁证：32 位那侧耗时是 64 位的 4~6 倍（翻译层开销）。

   - 探针：`tests/integration/proc_readdir_race.c`（`mixed` 模式 + start/end 时间戳）。
     32 位必须用 legacy `getdents(2)`，64 位用 `getdents64`；**别拿 getdents64 做
     跨 ABI 对照**（32/64 位都走 `filldir64`，v1 因此误报过 16000 errors）。
   - **要证伪这条缺陷需要什么机器**：真正的 AArch32 EL0 + `CONFIG_COMPAT`，
     `ro.product.cpu.abilist` 含 `armeabi-v7a`，且 `/proc/<pid>/exe` 就是 32 位 ELF
     本身（不是 translator）。满足后并发跑 `proc_readdir_race32 8 2000 mixed` 与
     `proc_readdir_race64 8 2000`：旧版应出现非 0 errors，新版应为 0。
   - 判定纪律：基线跑不出错时只能说「本环境不可证伪」，不能反推「代码没问题」——
     单全局读写的竞态在源码层面是确定的（反汇编可见每次委托都 `ldr` 该全局）。

61. **驱动 key 已轮换成运行期传参：`ko_rollback/` 只认旧 key，回滚不是随手能退（2026-11-27）**
   key 不再是编译期常量 —— `insmod proc_key=<hex>` 传入，设备真值只在
   `/data/adb/GG-Ghost/agentd.conf`（0600）；PC 侧副本 `configs/agentd.local.conf`
   （gitignore，仅给第 9 道护栏读）。2026-11-27 两把 key 全部换新，旧值作废。

   **回滚路径因此变窄，动手前先读这段**：
   - `/data/adb/GG-Ghost/ko_rollback/` 那两份 `.ko` 是**旧 key** 编出来的
     （`rwNova33` md5 `dced27b4…`、`rwNova` md5 `3fe1c198…`，编译期
     `CONFIG_PROC_NODE_AUTH_KEY`）。用当前 `agentd.conf` 的 key 加载它们，节点名对不上，
     agentd 探测必然失败——那不代表回滚版坏了。
   - 真要回滚：临时把 `RWPROC_MEM_KEY`/`RWPROC_BP_KEY` 改回旧值（并重启 agentd），
     或者直接 `insmod proc_key=<旧 key>`；**旧 key 不许写回仓库或任何入库文件**，
     用完立刻换回新值。**别以为 `ko_rollback/` 是「随时可退」的安全网。**
   - **换完/重载完 KO，agentd 手里的 proc/anon fd 全部指向已死 inode，命令会一直失败**。
     两条出路：重启 agentd，或调 `gg_kernel_status{"op":"reconnect"}` 热重连
     （内部 `driver_close()` → `rwproc_attach()` → 自检 → anon fd 存活校验；
     失败回 `GGERR_NOT_FOUND/INTERNAL` 并带明确原因，不静默降级）。热重连不动
     `session_pid`，目标进程还活着时重连后命令直接可用；但**已装载的 hwbp 属于旧模块
     实例，重连后要重新 `gg_watch set`**。⚠️ PC 侧工具目前不转发 `op` 参数
     （`server/session.cpp` 的 `tool_kernel_status` 发的是空参数），要么先补一行
     `if (a.contains("op")) c.params["op"] = a["op"];`，要么用 wire 直连发
     `{"p":{"op":"reconnect"}}`。
   - 旧 key 曾以明文散在 11 处已跟踪文件里（AGENTS.driver.md、`docs/archive/` 五处、
     `ko/rwProcMem33/docs-afei/` 三处、`tests/bptest.c`、`tests/integration/hwbp_smoke.c`），
     2026-11-27 全部改成 `<proc-key>` 占位或运行期读取（env / argv / 设备 conf），
     并由 `tests/unit/check_key_plaintext.py` 守着。
   - **git 历史不重写**：旧 key 已作废，历史里留着无实际风险；多会话共用仓库，
     改写历史的风险大于收益。

63. **W/R 观察点必须由模块自己 step-over：自定义 handler → step=0 → 不摘断点不推进 PC（2026-11-27）**

   第 59 条的机制落在这里。想改数据/执行断点命中分支之前，先读完这条。

   **内核侧事实链**（`arch/arm64/kernel/hw_breakpoint.c`，6.12.69 与设备同源）：
   - 数据观察点是**同步异常**，命中时 ELR 仍停在**尚未提交**的访存指令上
     （实测：风暴期间 MAP_SHARED 里的值恒为旧值；UNINST 后立刻出现正确值）。
   - `watchpoint_handler` 用 `step = is_default_overflow_handler(wp)` 决定要不要替用户
     单步过去；该判定（`include/linux/perf_event.h:1406`）只认
     `perf_event_output_forward/backward`，也就是 perf 自己的默认溢出回调。
   - 本模块用的是自定义 `hwbp_handler` → `step = 0` → 内核在
     `if (!step) return 0;`（同文件 810 行）直接返回：**不撤 WCR 使能、不 arm 单步、
     不动 ELR**。于是同一条 store/load 无限重入，目标冻死（速率 3.7–5.0M 次/秒）。
   - 内核自己的 step=1 分支做四件事：`toggle_bp_registers(WCR, EL0, 0)` 摘使能 →
     `debug_info->wps_disabled = 1` →（未在单步时）`user_enable_single_step()` 置
     `TIF_SINGLESTEP` + `SPSR.SS` → 单步异常里 `reinstall_suspended_bps()` 把使能装回。
     第 59 条的修复就是复刻这四步。

   **修复实现**（`ko/rwProcMem33/hwBreakpointProcModule/.../hwBreakpointProc_module.c`）：
   - 命中 → 记录 → `wr_slots_toggle(wr_addr, 0)` 把**该地址上所有 WVR 相等的槽**一起摘使能
     →（用户态）置 `TIF_SINGLESTEP` + `regs->pstate |= DBG_SPSR_SS` → 单步一条。
   - 「装回」由模块自己注册的**用户单步钩子**完成（`register_user_step_hook`，
     kallsyms 解析，非 EXPORT_SYMBOL）：把该地址的 WCR 使能位装回、清 `TIF_SINGLESTEP`、
     清 `SPSR.SS`，返回 `DBG_HOOK_HANDLED` 让内核不发 SIGTRAP。
   - **为什么不照抄内核的 `wps_disabled`：模块不该依赖 task_struct 的编译期偏移**。
     2026-11-27 的失败二进制作废后复盘：那份 .ko 是用**非设备 config** 的构建树编的
     （`pid` 读 0x648=1608、`group_leader` 读 1672，是 AOSP 默认布局），而设备是
     `pid` 1800 / `group_leader` 1864 / `thread` 3488。`sched_class` 848→1048（+200）、
     其后字段整体 +192，**位移非均匀**；元凶是 `CONFIG_SCHED_CLASS_EXT`（`dl_server`+`scx`），
     不是 `EXT_GROUP_SCHED`/`ANDROID_WRAPFD`（实测不改布局）。用**设备 config** 重建后，
     12 个关键偏移与设备 BTF 逐个相等（表见 `HWBP_INVARIANTS.md` §9）。
     实测症状（错布局构建）：写 `wps_disabled` 后内核 `reinstall_suspended_bps()` 仍判 0
     → 单步异常直接落成 SIGTRAP（用户态 handler 都没跑到）→ 目标被打死，命中数停在 1。
     **现在的纪律**：step-over 只用 `current`（per-cpu）、`thread_info`（offset 0）、
     调试寄存器、导出函数；需要 tid 用 `__task_pid_nr_ns(t, PIDTYPE_PID, NULL)`。
     `task_pid_nr()` 是 `static inline return tsk->pid`，config 一漂移就静默读错字段
     （错布局构建实测读到 `pushable_tasks.prio`，普通线程恒 120）。
   - 为什么不是「找到自己的槽、只改那一个」：同一地址允许注册成多个断点（按线程各一份
     就会），硬件里会有多个 WVR 相同的槽；只改第一个匹配槽 → 其余槽继续命中 → 又是
     一次卡死（实测同地址连装 4 个 W：3.18M 次命中、靶子挂住）。所以按**地址**整组摘/装，
     同地址多断点共享一次 step-over。
   - 降级（**绝不允许退化成卡死**）：
     - 找不到槽位 → `regs->pc += 4` 跳过这条指令（丢一次命中），置 `GG_HWBP_FLAG_DEGRADED`；
     - EL1 侧访问（uaccess，例如目标 `read()` 往被监视缓冲里写）→ 只摘使能，指令重试时
       不再命中；断点在下一次任务切换被 perf 重装时恢复，期间命中丢失（同样置降级位）；
     - 单步钩子解析不到 / 调试器正在单步 → 只摘使能，不抢单步（置降级位）。
     - 状态位通过 `CMD_GET_HWBP_HIT_COUNT` 数据区**第三个 u64**（`GG_HWBP_FLAG_*`，
       `bit0=做过 step-over`、`bit1=出现过降级`）回给 agentd，最终出现在 `gg_watch` 的
       `watch poll` 响应字段 `degraded`。回包按 `hdr->buf_size` 截断：老 agentd 的
       `data_size` 传 0，只回前 16 字节（模块侧对 0 做兼容）。
   - **三条被证伪的捷径**（都试过，别再用）：
     1. `SUSPEND`（`CMD_SUSPEND_PROCESS_HWBP`）——只跳过记录，回调照样不摘使能也不推进
        PC；旧实现里 `suspended` 甚至在 X/W 分支之前就 `break`，实测「计数停了但进程
        死锁」。现在 `suspended` 只跳过记录，step-over 照做。
     2. `UNINST`（临时卸载再装回）——确实立刻放行（实测 UNINST 后共享值马上变 20），但
        卸载/重装走 ioctl，只能事后由另一个进程做；作为修法等于关掉监视。
     3. `SET_HOOK_PC` 到 `pc+4`——命中变 1:1 看似成立，但**写全丢**（跳过了 store 本身），
        与「观察真实写入」的目的直接冲突。保持它原本的劫持语义，**不要拿它当 W/R 的修法**。
     另外「把断点挪到 `pc+4` 装 X 断点」这条路也不通：回调里只能直接写 BVR/BCR，perf 的
     `bp_on_reg[]` 不认这种手改，内核 breakpoint handler 找不到对应 event；走 perf API
     （`modify_user_hw_breakpoint`）会拿 mutex，在调试异常上下文里必然 scheduling while atomic。
   - **实测读数**（`/data/local/tmp/run_wregress.sh` 驱动，汇总见第 59 条表格）：
     W len8/4/1 + 非对齐（len4@+4、len1@+3）= 20/20 且末值=20；R len8/len4 = 20/20 且读回
     原值；X 5/5 不回归；同地址连装 6 个 W → 前 4 个各 20/20、第 5/6 个 INST 返回
     `-28(ENOSPC)`、靶子照常跑完。
   - **降级路径怎么验**：默认不定义 `GG_TEST_FORCE_WR_DEGRADE`。要验降级不卡死，用
     `make ... KCFLAGS=-DGG_TEST_FORCE_WR_DEGRADE` 单独编一份（**不要**把它编进发布件），
     装上去后 W/R 应表现为：靶子照常跑完、`total=命中次数`、`flags=0x2 DEGRADED`、
     写入值不落盘（`pc+=4` 跳过了 store），X 型不受影响。实测即为此形态。
   - 单步期间的漏检窗口：arm 到单步之间是**零窗口**（指令还没执行）；只有上面三条降级
     分支会丢命中，且都置 `DEGRADED`。没有采用 `irq_work` 方案：它要等中断上下文才装回，
     紧凑循环里的后续 store 会成片漏检，且任务迁移后可能改到别的 task 的调试寄存器。

64. **多线程收口：CMD 13 下线（EOPNOTSUPP）+ step 归属改指针身份，附 A/B 读数（2026-11-27）**

   本节回答「那 3 次硬重启是什么」以及「`task_pid_nr()` 到底错没错」。

   **R1：`CMD_INST_PROCESS_HWBP_ALL(13)` 永久下线**
   - 实现走 `task->group_leader` + `next_thread()`（`thread_group` 链表）枚举线程组。
     这两个都是编译期偏移的 inline：错布局构建下 `group_leader`(1672) 在设备上读到
     `mm`(1672)、`thread_node`(1784) 读进 `restart_block+40` —— 把 `mm_struct` 当
     `task_struct` 遍历并 `get_task_struct`，必崩。**因此命令 13 只要被调用就会
     造成 oops/整机重启**；旧探针 `wstorm -k mt`（`-a` 组）走的正是它。
   - 处理：**不保留任何替代实现**，`DispatchCommand` 里直接 `return -EOPNOTSUPP`，
     函数体整段删除。理由：agentd 从不发送 13（`rwproc_hwbp_start_all` 在用户态枚举
     `/proc/<pid>/task` 后逐线程 `OPEN→INST→CLOSE`），perf_event 本身是 per-task，
     效果等价；而任何驱动内替代都仍要 inline 线程遍历或跨进程 fd 传递，收益为零。
   - 真机读数：`CMD13 rv=-95 (EOPNOTSUPP)`，调用前后 `uptime` 连续、无 oops。

   **R2：step 归属改 `task_struct *` 身份 + `__task_pid_nr_ns()`**
   - `step_tid` → `step_task`（`h->step_task == current` 比较指针）；`task_id` 一律
     `__task_pid_nr_ns(t, PIDTYPE_PID, NULL)`。原因见第 63 条：`task_pid_nr()` 在
     错布局构建下恒读 `pushable_tasks.prio`（120），全部线程共用一个「tid」。
   - **A/B**（同一份修复代码，仅把归属换成常量 120 模拟旧口径；用设备 config 构建，
     `mtprobe` 逐线程注册、含对照组）：
     | 场景 | 模拟旧口径 | 当前实现 |
     |---|---|---|
     | 1 线程 × 1 次（对照） | 1/1 | 1/1 |
     | 2 线程 × 1 次（原硬重启组） | 2/2 | 2/2 |
     | 2 线程 × 500 次 | **501/1000** | 1000/1000 |
     | 6 线程 × 3000 次 | **3082/18000** | 18009/18000 |
     丢失机制：命中线程看到「别人挂起的单步」就 `return`（不再 arm 自己的单步），
     而它的 WCR 已在 `wr_slots_toggle` 里被摘掉 → 后续访问不再命中，直到任务切走
     被 perf 重装。多线程下这是**成片漏检**，不是丢一两条。
   - 6×3000 的 18009 是 +9（0.05%）重复计数：单线程 18000 次写同样得到 18002，
     与多线程无关，不作串台判据；小规模回归按 20/20 判。
   - 重启归因：R1 的 CMD13 是 3 次硬重启的直接原因（调用即崩）；R2 的表现是漏检
     而非重启。两者都在本轮真机闭环，`run_wregress` 8 项全 PASS、itest ALL PASS。
   - **前提纠正**：以上「错布局」只对**用非设备 config 编出的 .ko** 成立。用设备
     config 构建时，12 个关键偏移与设备 BTF 逐个相等（`HWBP_INVARIANTS.md` §9）。
     旧 .ko（66496B）里 `pid` 立即数是 0x648=1608，就是错布局构建的物证。
     改模块前先按 §9 校验构建配置，别把「构建树配置漂移」当成设备限制。

   **R3：`CMD_SET_PROCESS_ROOT(10)` 与命令 13 同处理下线（2026-11-27）**
   - 原实现（`proc_root.h` + `proc_root_auto_offset.h`）按编译期 `&task->real_cred +
     g_real_cred_offset` 定位 cred，偏移靠「comm 字符串扫描 + `real_cred == cred`
     相消」猜。两个前提在布局漂移下都不成立：comm 扫描会把任意 16 字节字符串命中
     当真；`real_cred == cred` 在 `override_creds()` 期间必然不等。猜错的结果是
     **直接改目标进程 cred 的 uid/gid/cap_\***，不报错。
   - 处理：`DispatchCommand` 里 `case CMD_SET_PROCESS_ROOT: return -EOPNOTSUPP;`，
     `OnCmdSetProcessRoot()`、`init_proc_root_offset()` 调用与两个头文件一并删除
     （全仓已核：除被注释的 `test.h` 两行外无其他调用点），命令号 10 保留不复用。
   - 将来若确实需要提权：只做**调用者自提权**——
     `commit_creds(prepare_kernel_cred(current))`，并要求 pid==getpid，**不做任意 pid**。
     两者都是 `EXPORT_SYMBOL`；且 6.12 的 `prepare_kernel_cred(NULL)` 会
     `WARN_ON_ONCE(!daemon)` 直接返回 NULL，所以实参必须是 `current`。
   - agentd 侧只有 `RWPROC_CMD_SET_PROCESS_ROOT = 10` 的声明、无调用点（护栏按 WARN 报）。

   **R6：`init_vm_file_offset()` 改差值语义（2026-11-27）**
   - 旧实现在命中的瞬间对**扫描变量** `g_vm_file_offset` 累加
     （`g += 2*8 + vm_pgoff_offset + 8`）——「扫描位置」和「结果」是同一个变量，
     命中一次就把 for 的递增/上界语义破坏掉；而 `g_init_vm_file_offset_success`
     已经置位，于是静默缓存一个错偏移，后续 `get_vm_file()` 按错位读指针。
   - 现在抽出 `accept_vm_file_offset()`：先算候选的绝对偏移
     `found = accurate_offset + 2*8 + vm_pgoff_offset + 8`，再取差值
     `g_vm_file_offset = found - compiled`（`compiled = &vma->vm_file - vma`，
     正是消费侧 `get_vm_file()` 需要的修正量）；校验 `IS_ERR_OR_NULL(found)`
     与 8 字节对齐，不过就继续扫下一个候选、不污染 g。
   - 两个分支（6.1.75+ 的 `VMA_ITERATOR` 与旧的 `mm->mmap` 链）同改，避免只修一半。
   - **真机读数（2026-11-27，重插设备后闭环）**：
     - `CMD10` 经串口探针 `r36probe <node> raw 10` → `ret=-1 errno=95(EOPNOTSUPP)`；
       调用前后 `uptime` 同一秒、load average 不变，`dmesg | tail` 无 oops。
     - maps 列表（走 `get_vm_file()` → 差值语义的 `g_vm_file_offset`）：
       `MAPS_COUNT=116`、`MAPS_LIST=116`，条目里的路径是
       `/system/lib64/libc++.so`、`/system/lib64/libnetd_client.so` 等真实映射，
       无野指针、无 oops。说明 `g = found - compiled` 与旧累加语义在设备上等价，
       但不再破坏扫描变量的递增语义。
     - `run_itest.ps1` → `ITEST ALL PASS`；`check_stealth.sh` 24 PASS / 1 FAIL，
       唯一 FAIL 是 `agentd fd 表有 1 个节点链接`（bp 模块的 proc fd 常驻，
       脚本第 6 项注释里早已登记为已知暴露面，本轮无变化）。

   **构建 config 强制检查：已落地（2026-11-27）**
   - 新增 `scripts/ko_layout_assert.h`：把设备 BTF 的 12 项布局（`sizeof(task_struct)`
     + 11 个关键字段偏移）写成 `_Static_assert`。
   - `build_hwbp_ko.sh`（步骤 4.5）与 `build_rwproc_ko.sh`（构建前）都会编一个探针
     模块 include 该头文件：任一项不等即编译失败，脚本打印 `GG_LAYOUT mismatch`
     并 `exit 1` —— **配置漂移不再能编出 .ko**。本次两模块构建均打印
     `OK: 12 项布局与设备 BTF 一致`。
   - 探针是完整模块（`MODULE_LICENSE("GPL")`），否则 modpost 会以
     `missing MODULE_LICENSE()` 报错，看起来像布局校验失败（已踩过一次）。
   - 换设备/换内核版本时，先用设备 `/sys/kernel/btf/vmlinux` 取新值改这个头文件。

   **ko-sync：Makefile 与生成物收口（2026-11-27）**
   - `build_rwproc_ko.sh` 不再自己 `printf` 一份 Makefile，改成从 `ko/rwProcMem33/`
     快照 `cp` —— 快照是唯一事实源。历史上「脚本写一份、快照一份」使
     `check_ko_src_sync.py` 常态报 Makefile 漂移（实际 flags 完全一致，只差注释）。
   - `*.mod.c` 是 modpost 生成物，已从 `ko/` 删除；`check_ko_src_sync.py` 与
     `sync_ko_src.py` 都加 `GENERATED_SUFFIXES = (".mod.c", ".mod.o")` 排除。
     现在护栏输出 `OK (180 source files identical)`。

65. **断点模块匿名通道已启用；「AnonDispatchThunk × cfi_bypass」是误诊（2026-11-28）**

   背景：`ver_control.h` 的 `CONFIG_USE_ANON_CHANNEL` 从 2026-11-12 起一直关着，
   注释把原因记成「AnonDispatchThunk 的间接调用与 cfi_bypass 的 text patch 相互
   作用（内存模块同一套代码正常，差异未查清）」。代价是断点模块的 `/proc` fd
   常驻 agentd fd 表 —— `check_stealth.sh` 唯一的 FAIL。本轮查清：**那条因果链
   不成立**，症状是 agentd 的 bug，2026-10-23 就已经定案并修好了。

   ### 证据链（按可复现性排序）

   1. **`-1` 不是命令返回值。** `getCpuNumBrps()` 是
      `((read_cpuid(ID_AA64DFR0_EL1) >> 12) & 0xf) + 1`（`arm64_register_helper.h`），
      纯位运算，值域 1..16。日志里的 `GET_NUM_BRPS=-1` 是 `ioctl()` 的 **-1**
      （errno 才是真原因），所以问题必然在「请求没到那个 case」。
   2. **同一症状已定案并修复**：commit `24a0cfd`（2026-10-23 01:51）标题就是
      `fix(agentd): 断点模块命令被发到内存模块的匿名 fd（-14 EFAULT）`，
      message 里有同一条 `hwbp probe: GET_NUM_BRPS=-1` 和
      `rwproc ioctl(cmd=3) failed: Bad address`。
      根因：`rwproc_call_ex` 里取 fd 写死成 `anon_fd = use_anon ? d->rwproc_anon_fd : -1`
      —— 断点模块的 cmd=3 被发到**内存模块**的匿名 fd，内存模块按自己的命令枚举
      把它当 `READ_PROCESS_MEMORY`，空句柄返回 `-EFAULT`。
   3. **修好之后开着匿名通道上机通过**：同 commit 验证记录 `gg_watch_set →
      active=true / bps=16 / threads=16`、fd 表里两个模块都是 `anon_inode:*`、
      没有任何 `/proc/<key>/<key>` 链接、`ITEST ALL PASS`。物证：那一轮的
      `build/ko_good_20261023/rwNova_6.12.69.ko`（断点模块）里有
      `AnonDispatchThunk` / `anon_channel_ioctl` / `U anon_inode_getfile`。
   4. **「关掉开关就恢复」证明不了驱动有问题**：关掉后断点模块根本没有匿名 fd，
      命令退回它自己的 proc 节点走 `read()`。这条二分被同一个 agentd bug 完整解释。
   5. **二进制层直接反证「CFI 相互作用」**：`anon_channel_ioctl` 里那个间接调用点
      带 kCFI 内联校验 —— `ldur w16,[x8,#-4]` 取 callee 入口前 4 字节的 type id，
      与调用点的期望值比较，不等才走 `brk #0x8228`（内核 BRK handler →
      `__cfi_slowpath`，也就是 cfi_bypass patch 的那个函数）。实测两者**相等**：
      10-23 那份是两个参数 → `0xb6d2c64e`；本轮改成三参数 → `0xf81ce53e`，
      入口前 4 字节与期望值逐字节相同 ⇒ `b.eq` 直接 `blr`，**失败路径根本不执行**。
      另外内存模块的同一函数是逐字节相同的序列、同一个 type id，而它一直开着
      匿名通道在线上跑。

   ### 本轮改动（都在 `hwBreakpointProc_module`）

   | 改动 | 位置 | 为什么 |
   |---|---|---|
   | magic 改模块专属 `"NOVA"`（内存模块仍 `"AFEI"`） | `anon_channel.h` | 纵深防御：**外来 anon fd**（别的模块或内核对象的 `private_data`）误进本 fops 时，布局不符立刻 `-EINVAL`，不会把未知结构当 `anon_channel_ctx` 解引用。**它挡不住 24a0cfd 那类「命令发到别的模块的 fd」**——见下方「magic 的边界」 |
   | `AnonDispatchThunk` 的 buf_size 闸门与 proc 路径**逐条对齐** | `hwBreakpointProc_module.c` + `anon_channel.h` + `agentd/driver.c` | proc 是两条：`buf_size > HWBP_MAX_IO` 与 `buf_size > size - 头`（减法比较防 size_t 回绕），错误码同为 `-EINVAL`。匿名路径原先一条都没有。对齐需要两处：驱动把 ioctl 的 `cmd`（本次可用缓冲区总长）传进分发层；agentd 把 `ioctl(fd, 33, ...)` 改成 `ioctl(fd, rd, ...)`，`rd` 与 proc 的 `read(fd, buf, rd)` 是同一个值。传死 33 会让带 payload 的命令在驱动侧直接 `-EINVAL` |
   | 新增 release 回调 `AnonReleaseThunk → clean_hwbp_owner(filp)` | 两处 + `anon_channel_release` | anon fd 的 release 是 `anon_channel_release()`，不是 `hwBreakpointProc_release()`。不接回调 ⇒ 关 fd 不回收断点，agentd 崩溃/重连后 W 断点一直挂在目标线程上（直到卸载模块） |
   | owner 从 `NULL` 改成「这条通道的 filp」 | `anon_channel.h` + thunk | 每条通道各自 `anon_inode_getfile()`，filp 天然唯一。传 NULL 会把 2026-11-27 收紧的归属隔离退化成通配：A 能清/改 B 的断点 |

   **归属隔离的自问自答**（改完必须能说清）：两个客户端各开一条匿名 fd、各装断点，
   则 A 的 `CLEAR_HIT_BUF` / `SET_HOOK_PC` 只作用于 `owner_file == A_filp` 的条目，
   碰不到 B 的；A 关 fd 只回收自己那条。**唯一例外**：`UNINST_PROCESS_HWBP` 按
   perf_event 指针删除、不校验 owner（历史行为，本轮未改）—— 要删别人的断点必须
   先知道那个内核指针。

   **验收要分清哪一层**（2026-11-28 核对，别混为一谈）：

   - **驱动层（两个独立 fd）**：A 清不掉 B 的 —— `SET_HOOK_PC` 越权返回 `-EINVAL`
     （`hwbp_smoke` T16），关掉 A 的 fd 后 B 的断点仍能命中（T18/T19）。
   - **agentd 层（两个 MCP 客户端）**：agentd 是单进程、只有**一个** bp 匿名 fd
     （`d->rwproc_bp_anon_fd` 单值，`rwproc_attach` 里一次性升级）。所有 wire 客户端
     共用这一个 fd，驱动看到的 owner 是同一个 —— **A 的 `CLEAR_HIT_BUF` 能清 B 的**。
     要让这一层也成立，得给每个连接各取一次 `CMD_ANON_GET_FD`、把断点句柄按连接
     记账，属架构改动，本轮未做。报告时不要拿驱动层的 T16/T18 去证明 agentd 层。

   ### magic 的边界（别把它当 24a0cfd 的修复）

   `anon_channel_ioctl` 校验的是 `filp->private_data->magic`，而 ctx 由 **fd 的属主
   模块**创建。所以：

   - 内存模块的匿名 fd 里存的必然是内存模块自己的 magic，断点模块的 cmd=3 发过去
     **必然通过 magic 校验**，随后被内存模块按它自己的命令枚举执行 —— 原样复现
     24a0cfd 的 `-EFAULT`。magic 在这条路上完全不参与。
   - 唯一被 magic 拦下的是「外来文件描述符」：某个非本模块造的 anon inode 被送进
     本 fops，此时 `private_data` 不是 `anon_channel_ctx`，magic 不匹配 → `-EINVAL`。
     这是防误用/防解引用的纵深防御，不解决"发错 fd"。

   发错 fd 的防线只有一条，在用户态：`rwproc_call_ex` 按 fd 号判定归属
   （mem-proc / mem-anon / bp-proc / bp-anon），不再用单独的"当前 anon fd"变量
   （24a0cfd 改的就是这里）。

   ### 静态验证（已做，可复现）

   - 两套配置都编过、零 warning，都走 `scripts/build_hwbp_ko.sh`（设备 config +
     布局强校验 `OK: 12 项`）：开关关 → **61248B**；开关开 → **65080B**。
     产物 `build/ko_built/rwNova_6.12.69.ko` 不带 `.debug_*` 段。
   - 反汇编核对：`AnonDispatchThunk`（64 字节）两道闸门都在 ——
     `ldur x9,[x0,#0x19]`（buf_size，偏移 25）+ `cmp x9,#0x100000` + `b.hi`，
     `sub x10,x3,#0x21`（size 减 33 字节头）+ `cmp x9,x10` + `b.hi`，失败均
     `mov x0,#-22`；之后 `bl DispatchCommand` 且 x2（owner）原样透传。
     `AnonReleaseThunk`（28 字节）`bl clean_hwbp_owner`；
     `anon_channel_ioctl` 里 `mov w10,#0x5641` + `movk w10,#0x4e4f,lsl16` = `0x4E4F5641`。
   - `check_ko_src_sync.py .` → `OK (180 source files identical)`；
     `tests/unit/run_tests.bat` 全绿（含 9 道结构护栏）。

   ### 上机实测（2026-11-28，Redmi myron / 6.12.69 / GET_NUM_BRPS=6）

   - `deploy.ps1` insmod 两个模块成功（`rwNova33` 43144B、`rwNova` 65080B，
     SELinux 临时 Permissive 后恢复 Enforcing）。
   - agentd 起来后两条通道都升级成功：`mem anon channel ready: fd=6`、
     `bp anon channel ready: fd=4`、`anon fd map: mem=6 bp=4`，
     `driver self-test: channel OK`、`hwbp probe: GET_NUM_BRPS=6 (expect 6)`。
     （升级前那条 `bp anon channel unavailable ... cmd=15 EINVAL` 是**旧模块**
     还在内存里 —— 该模块是 11-12 关开关那版编的，没有 `CMD_ANON_GET_FD`。
     隐藏模块 `rmmod` 按名找不到，必须重启后再 insmod。）
   - `run_itest.ps1` → `ITEST ALL PASS`（hwbp INST / GET_HIT_COUNT / UNINST 真实执行）。

   ⚠ 上面这组读数来自 **B2 对齐之前**那一版（agentd 传 `ioctl(fd, 33, …)`、驱动只有
   一条闸门）。对齐之后（驱动两条比较 + agentd 传 `rd`）**尚未上机**，需要重跑
   `deploy.ps1` → `run_itest.ps1` → `run_hwbp_smoke.ps1`，重点看：
   T19（proc 双 fd 关一个另一个存活）、T20–T22（匿名双 fd：两条通道独立、
   A 清不掉 B、关 A 后 B 仍能命中）。T20–T22 是本轮新增用例，代码已编译通过，
   但没有上机结果就不算验证。
   - `run_hwbp_smoke.ps1` → T01–T18 全 PASS（含 T15 `buf_size` 回绕、T16
     `SET_HOOK_PC` per-handle 作用域、T17 CLEAR_HIT_BUF、T18 双 fd）；
     **T19 未取得结果** —— 该轮跑到 T18 后设备从 adb 掉线，T19（关一个 fd 后另一个
     仍存活）与后续用例待重跑，不能算已验证。

   ### 上机验证清单（逐条读数为准）

   1. **B1 的核心证据（断点回收是否生效）**：装 W 断点 → `kill -9` agentd →
      **重启** agentd → 对同一 pid 重新 INST。预期一次成功。
      泄漏的表现是 `-ENOSPC`（agentd 日志里的 `cmd=5`）：旧的 perf_event 仍挂在目标
      线程上、硬件槽位仍被占，本机 6 个槽位，连做几轮就满。
      **不要用"目标进程是否解冻"判**：`SUSPEND/RESUME_PROCESS_HWBP` 只改
      `suspended` 标志决定是否记录命中，从不冻结线程 —— 进程一直是在跑的，
      "冻死"这个现象在本模块里不会出现（写这条时把 suspend 当成了 SIGSTOP）。
   2. 两个 fd 各装断点互不干扰：fd1 装 A、fd2 装 B → fd1 发 `CLEAR_HIT_BUF(param1=0)`
      → B 的 `GET_HIT_COUNT` 不变；`SET_HOOK_PC` 同理只改自己那条。
      （`hwbp_smoke` 的 T16/T18 已覆盖 proc 通道的同款语义。）
   3. 发错模块的 fd：把断点模块的 cmd=3 发到内存模块的匿名 fd，**预期仍是
      `-1 / errno=EFAULT`**（内存模块把它当 `READ_PROCESS_MEMORY`）——
      这条用例的作用是确认 magic **没有**兜住它，从而证明防线必须在 agentd 侧。
      若这里真拿到 `-EINVAL`，说明 fd 归属判断已经错了（拿到了不属于该命令的 fd）。
   4. `check_stealth.sh`：期望匿名 fd `>=2`、「agentd fd 表无 proc 节点链接」转 PASS
      （总 PASS 数应从 24 升到 26）。
   5. ITEST ALL PASS（含 hwbp INST / GET_HIT_COUNT / UNINST 真实执行）。

   ### 给别人留的判据

   - 再看「某条命令返回 -1」时，先分清楚是**命令返回值**还是**syscall 返回值**
     （看 errno）。本条的两次误判都出在这一步。
   - `rwproc_node_kind()` 的判据**不需要改**：它在 proc fd 上、升级成匿名 fd 之前
     执行，magic 变更影响不到它。
   - 别把「magic 不同」当成跨模块命令的最后一道关：每个 fd 校验的是自己属主模块的
     magic，发错 fd 只有 agentd 侧的归属分流能挡（见「magic 的边界」）。


