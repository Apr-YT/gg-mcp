#ifndef VER_CONTROL_H_
#define VER_CONTROL_H_
#include <linux/version.h>

// 独立内核模块入口模式
#define CONFIG_MODULE_GUIDE_ENTRY

// 生成proc用户层交互节点文件
#define CONFIG_USE_PROC_FILE_NODE
// 隐蔽通信密钥
/* 节点 key 不再编译期定义：改由 insmod 参数 nk=<hex> 传入（proc_key 兼容别名）
 * （见 brk_driver.c 的 module_param_string）。不要再放默认值。 */

// 调试打印模式
//#define CONFIG_DEBUG_PRINTK

// 动态寻址模式
#define CONFIG_KALLSYMS_LOOKUP_NAME

// 精准命中记录模式
// ★ 关闭：开启后命中回调里会 modify_user_hw_breakpoint（进 perf_event ctx->mutex），
//   而回调本身运行在调试异常上下文；W/R 监视点不需要它，X 断点才用得上。
//#define CONFIG_MODIFY_HIT_NEXT_MODE

// 反PTRACE侦测模式
// ★ 关闭：它要接管 g_hwbp_handle_info_mutex/_arr（已改为静态数组 + raw_spinlock），
//   且内部 kprobe 路径在本内核上有崩溃风险（见 docs/archive/RWPROC33_PORTING.md §10.4）。
#define CONFIG_ANTI_PTRACE_DETECTION_MODE

/* ============================================================================
 * 【AFEI 移植】运行时 CFI 绕过开关
 *
 * 与 rwProcMem 模块同源（cfi_bypass.h / rw_symbol_lookup.h 两份拷贝）。
 * hwBreakpointProc 大量使用 perf_event 函数指针（register_user_hw_breakpoint
 * 的回调、overflow handler），在 CONFIG_CFI_CLANG=y 的内核上，一旦某处
 * 函数原型与 CFI 记录的类型不匹配，就会走 __cfi_check_fail →
 * __ubsan_handle_cfi_check_fail_abort → panic。
 *
 * ★默认开启。关闭时不影响其它功能。
 * ==========================================================================*/
#define CONFIG_ENABLE_CFI_BYPASS

/* ── 【对标 AFEI】默认隐身 ────────────────────────────────────────────────
 * 与 rwProcMem 同样的改动：AFEI 的 hide_module() 在 init_module 里默认调用，
 * 使 lsmod / /proc/modules / /sys/module 三处从一开始就看不到驱动。
 * 我方原先只在用户态主动发 CMD_HIDE_KERNEL_MODULE 时才隐藏。
 * 本开关（默认开）让 init 末尾自动执行同样的隐藏。调试期可注释掉。 */
/* ── 匿名 inode 通道：**启用**（2026-11-28；推翻了 11-12 的「长期关闭」判定）──
 *
 * 【先说清楚：11-12 那段「根因是 AnonDispatchThunk 与 cfi_bypass 相互作用」
 *   是误诊，不要照着它再关回去】。证据链（完整版见 AGENTS.driver.md 第 65 条）：
 *
 *   1) 那条「GET_NUM_BRPS(=3) 返回 -1」不是命令的返回值，而是 **ioctl() 系统
 *      调用的 -1**（errno=EFAULT）。getCpuNumBrps() 是
 *      ((read_cpuid(ID_AA64DFR0_EL1)>>12)&0xf)+1，纯位运算，值域 1..16，
 *      物理上不可能为负。
 *   2) 同一个症状、同一个根因在 commit 24a0cfd（2026-10-23 01:51）已经定案并
 *      修复：agentd 的 rwproc_call_ex 把「取哪个匿名 fd」写死成内存模块的，
 *      断点模块的 cmd=3 被发到内存模块的匿名 fd 上，内存模块按命令枚举把它
 *      当成 READ_PROCESS_MEMORY 执行，空句柄返回 -EFAULT。修好后当天就上机
 *      通过（gg_watch_set active=true、bps=16/threads=16，fd 表里两个模块
 *      都是 anon_inode，没有任何 /proc/<key>/<key> 链接，ITEST ALL PASS）。
 *   3) 关掉本开关「就恢复」是因为 bp 压根没有匿名 fd 了、命令退回 bp 自己的
 *      proc 节点走 read() —— 这条二分被同一个 agentd bug 解释，证明不了驱动有问题。
 *   4) 二进制层直接反证「CFI 相互作用」：anon_channel_ioctl 里那个间接调用点
 *      带 kCFI 内联校验，期望 type id = 0xb6d2c64e，而 AnonDispatchThunk 入口
 *      前 4 字节正是 0xb6d2c64e —— 两者相等，b.eq 直接 blr，`brk #0x8228`
 *      那条失败路径根本不执行，cfi_bypass 的 patch 在这条路上无从参与。
 *      内存模块的同一函数是逐字节相同的序列、同一个 type id，而它一直开着
 *      匿名通道在线上正常跑。
 *
 * 【启用前补齐的三处（2026-11-28，均为「匿名路径 vs proc 路径」的差异）】
 *   a) magic 改模块专属（"NOVA"，内存模块仍 "AFEI"）：为的是挡住「外来 anon fd
 *      被误送进本 fops」——private_data 布局不符时立刻 -EINVAL。**它挡不住
 *      24a0cfd 那类「命令发到别的模块的 fd」**：那个 fd 校验的是它自己属主模块
 *      的 magic，必然通过；那类 bug 的防护在 agentd 的 fd 归属分流（详见
 *      anon_channel.h 的 magic 注释）。
 *   b) AnonDispatchThunk 补 HWBP_MAX_IO 闸门，与 proc 路径同值同错误码。
 *   c) 新增 release 回调 AnonReleaseThunk → clean_hwbp_owner(filp)：anon fd 的
 *      release 是 anon_channel_release()，不接回调则关 fd 不回收断点
 *      （agentd 崩溃/重连后 W 断点会一直挂在目标线程上）。
 *   owner 也从 NULL 改成「这条通道的 filp」，CLEAR_HIT_BUF / SET_HOOK_PC 的
 *   归属隔离保持 2026-11-27 的收紧语义，没有退化成通配。
 *
 * 代价的消除：bp 的 /proc fd 不再常驻 agentd fd 表（升级成 anon fd 后即 close），
 *   check_stealth.sh 的「fd 表有节点链接」那项从 FAIL 变 PASS。 */
#define CONFIG_USE_ANON_CHANNEL

#define CONFIG_HIDE_BY_DEFAULT

#ifndef KERNEL_VERSION
#define KERNEL_VERSION(a,b,c) (((a) << 16) + ((b) << 8) + (c))
#endif
#ifndef MY_LINUX_VERSION_CODE 
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(3,10,0)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(3,10,84)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(3,18,71)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(3,18,140)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,4,21)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,4,78)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,4,153)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,4,192)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,9,112)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,9,186)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,14,83)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,14,117)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,14,141)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,19,81)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(4,19,113)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(5,4,61)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(5,10,43)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(5,15,41)
//#define MY_LINUX_VERSION_CODE KERNEL_VERSION(6,1,75)
// 目标设备：25102RKBEC / myron / Android 16，uname -r = 6.12.23-android16-5-...
//   源码里版本分支最高阈值 6.6.30，6.12.23 走 >= 分支，与 6.6.30 代码路径相同。
#define MY_LINUX_VERSION_CODE KERNEL_VERSION(6,12,23)
#endif

#ifdef CONFIG_DEBUG_PRINTK
#define printk_debug printk
#else
static inline void printk_debug(char *fmt, ...) {}
#endif

#endif /* VER_CONTROL_H_ */
