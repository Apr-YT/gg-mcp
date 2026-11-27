# hwBreakpointProc_module 不变量与验证清单

本文件只记「改这里必须守住的约束」和「还没被验证的假设」。改动前先读。

## 1. 锁与上下文

- 全局只有一把锁：`g_hwbp_lock`（`raw_spinlock`）。句柄表 `g_hwbp_handles[16]`
  与进程句柄表 `g_pid_handles[16]` 用不同锁，互不嵌套。
- **持有 `g_hwbp_lock` 期间禁止**：`vmalloc/vfree`、`kmalloc`、`mutex`、
  `register/unregister_hw_breakpoint`、`put_pid`。以上都可能在内部睡眠，
  而锁是 raw 的（关抢占、关中断）。
- `hwbp_handler` 运行在 ARM64 调试异常上下文。它内部只允许：读写调试寄存器、
  `memcpy` 到预分配的 `hit_arr`、取单调时钟。**不要**在这里调 perf API。
- 结论式规则：装/卸（会睡眠）一律在进程上下文完成；回调只记录。

## 2. 进程句柄 cookie

- `OPEN_PROCESS` 返回 `u64`，布局：`magic(0x5049, 高 16) | tag(随机 32) | (slot+1)`。
- 表项持有 `find_get_pid()` 的那一份引用，`CLOSE_PROCESS` 时 `put_pid`。
- 任何拿 `param1` 的地方，**必须先 `pid_handle_lookup/cookie 校验`**，
  禁止再出现 `(struct pid *)hdr->param1`。这是本模块历史上最严重的洞
  （任意内核地址 `put_pid`）。
- `tag` 用 `get_random_u32()` 而非槽位号，防止客户端猜槽位关掉别人的句柄。

## 3. 断点句柄归属（owner_file）

- `INST_*` 把发起调用的 `filp` 记进 `owner_file`；`release` 只回收匹配项
  （`clean_hwbp_owner`，swap-remove）。
- 匿名通道没有 file 上下文 ⇒ `owner_file == NULL` ⇒ 不会被任何 release 回收，
  只能显式 `UNINST` 或模块卸载时清。**这是刻意的取舍，不要"顺手"改回全清。**
- 存裸 `struct file *` 安全的前提：每条记录都在它自己的 release 里被清掉，
  指针不会活得比 file 对象久。

## 4. hook_pc 作用域

- 优先级：`handle->hook_pc` > `g_hook_pc_default`（0 表示不劫持）。
- 命中后先记录、再改 `regs->pc`。**顺序不能反**：旧实现先读全局就 `return`,
  导致设了 hook_pc 之后命中统计全瞎。
- `SET_HOOK_PC`：`param1 = pc`、`param2 = bp`。`param2 == 0` 就是旧全局语义。

## 5. 命令码

1 OPEN / 2 CLOSE / 3 GET_NUM_BRPS / 4 GET_NUM_WRPS / 5 INST / 6 UNINST /
7 SUSPEND / 8 RESUME / 9 HIT_COUNT / 10 HIT_DETAIL / 11 SET_HOOK_PC /
12 HIDE / 13 INST_ALL / 14 UNHIDE / 15 ANON_GET_FD / 16 CLEAR_HIT_BUF

与 `agentd/driver.h` 的 `RWBP_CMD_*` 一一对应。**加新命令只能往后追加**，
改号等于让对端发错命令（历史上 cmd=1 偏移曾直接导致 `put_pid((struct pid*)1)`）。

## 6. 还没被验证的假设（★）

| # | 假设 | 影响面 | 怎么验 |
|---|---|---|---|
| 1 | `perf_event_alloc` 里 `event->hw.target = get_task_struct(task)` 仍存在（6.12 GKI） | 若不存在，注册后我们 put 掉最后一个引用 → 断点目标悬空 | 断点装上后杀掉目标进程，看 dmesg 有没有 UAF/oops |
| 2 | `__stack_chk_guard` 是内核 EXPORT_SYMBOL，删掉本文件的自定义不会导致 insmod 失败 | 影响「能不能加载」 | `grep __stack_chk_guard /proc/kallsyms` 有导出即可删 |
| 3 | `readelf --debug-dump` 能读到命令集（`-g0` 是否真的生效） | 暴露面 | `readelf -S *.ko \| grep debug_` 应为空 |

## 7. 构建与冒烟

```bash
cd <内核源码树>
make M=/mnt/d/project/workbuddy/GG-mcp/build/rwProcMem33/hwBreakpointProcModule/hwBreakpointProc_module modules
```

必须按顺序验：

1. `modinfo -F vermagic *.ko` = `6.12.69-android16-6-4k`；`readelf -S` 无 debug 段。
2. 只读探针：`GET_NUM_BRPS` → 6。
3. **P0**：`CLOSE_PROCESS` 传垃圾 `param1` → `-EINVAL`，不 oops。
4. **P0**：同一 handle `CLOSE` 两次 → 第二次 `-EINVAL`。
5. 主链路：OPEN → INST → HIT_COUNT → HIT_DETAIL → CLEAR_HIT_BUF → UNINST。
6. **归属**：A 装 → B 装 → A 关 fd → B 的断点仍在。
7. **hook_pc**：两个断点设不同 PC，各跳各的；对别人的 bp 设置 → `-EINVAL`。
8. `GET_HWBP_HIT_DETAIL` 传 `buf_size=0xFFFFFFFFFFFFFFFF` → `-EINVAL`。

## 8. W/R（数据/读）观察点的 step-over 不变量（2026-11-27，P0）

改 `hwbp_handler` 的数据断点分支之前必须读完这节。违反任意一条的后果都是
**目标进程永久冻死**（不是"多记几条"，是 store 永不提交、进程再无进展）。

- **命中时访存指令还没执行**。数据观察点是同步异常，ELR 停在访存指令上。
  回调只记录就返回 ⇒ 同一条指令无限重入（内核 `if (!step) return 0;` 直接放行）。
- **必须自己做 step-over**：摘使能 → 单步一条（`TIF_SINGLESTEP` + `SPSR.SS`）→
  在用户单步钩子里把使能装回。不要指望内核 `reinstall_suspended_bps()` 帮忙 ——
  它只在 `debug_info->wps_disabled` 为 1 时工作，而我们**够不到那个字段**。
- **禁止读写 `current->thread.debug`（或任何 `task_struct`/`thread_struct` 字段）**。
  本模块按 AOSP GKI 头编译，设备内核是 Xiaomi 6.12.69-…-4k，两者 `task_struct`
  布局不同（`CONFIG_SCHED_CLASS_EXT`/`EXT_GROUP_SCHED`/`ANDROID_WRAPFD` 等）。
  实测把 `wps_disabled` 写到「头文件算出的偏移」会落到别的字段：单步异常被内核
  判成「不是它的」→ SIGTRAP 打死目标（命中数停在 1）。可用且安全的是：
  `current`、`thread_info`（offset 0）、调试寄存器、`task_pid_nr()` 等内核函数。
- **摘/装使能要按地址整组做**（`wr_slots_toggle(wr_addr, ...)`），不能「找到第一个
  WVR 相等的槽就改它」：同一地址允许注册多个断点，只改一个 ⇒ 其余槽继续命中 ⇒
  又是冻死（实测同地址 4 个断点：3.18M 次命中、靶子挂住）。
- **不许静默失败**：找不到槽位 / EL1 侧 uaccess / 单步钩子不可用 / 调试器在单步，
  都必须置 `GG_HWBP_FLAG_DEGRADED`（经 `GET_HWBP_HIT_COUNT` 第三个 u64 回给上层），
  并且**必须保证指令能往下走**（`pc += 4` 或摘使能放行），不允许「什么都不做」。
- **`SET_HOOK_PC` 不是修法**：它把 `pc` 直接改成目标地址，等于跳过 store 本身，
  写全丢。保持它的劫持语义，别混用。
- 回归：W len8/4/1 与非对齐、R len8/4 都要求 `命中数 == 访问次数` 且数据真正落盘；
  X 型 5/5 不得回归。探针见 `AGENTS.driver.md` 第 59/63 条。
