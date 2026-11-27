#ifndef _HWBP_PROC_H_
#define _HWBP_PROC_H_
#include <linux/module.h>
#include <linux/types.h>
#include <linux/fs.h>
#include <linux/errno.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/vmalloc.h>
#include <linux/pid.h>
#include <linux/init.h>
#include <asm/io.h>
#include <asm/uaccess.h>
#include <asm/compat.h>
#include <linux/uaccess.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/kallsyms.h>
#include <linux/perf_event.h>
#include <linux/hw_breakpoint.h>
#include <linux/ksm.h>
#include <linux/mutex.h>
#include <linux/ktime.h>
#include <linux/pid.h>
#include <linux/slab.h> //kmalloc与kfree
#include "ver_control.h"
#include "arm64_register_helper.h"
#include "cvector.h"
/* ── 【AFEI 移植】运行时 CFI 绕过 ──────────────────────────────────────────
 * 顺序有依赖：rw_symbol_lookup 被 cfi_bypass 依赖。
 * ────────────────────────────────────────────────────────────────────────*/
#include "rw_symbol_lookup.h"
#include "cfi_bypass.h"
#ifdef CONFIG_USE_PROC_FILE_NODE
#include <linux/proc_fs.h>
#include "hide_procfs_dir.h"
#endif
//////////////////////////////////////////////////////////////////

/* 命令码必须与 agentd/driver.h 的 RWBP_CMD_* 一一对应。
 *
 * ★ 上游这里首项没有赋值（从 0 起），而 rwProcMem 模块首项是
 *   `CMD_INIT_DEVICE_INFO = 1` —— 两个模块基准不同。afei 的 prebuilt 按 0 起编译，
 *   agentd 按 1 起始发送，于是 cmd=1（以为 OPEN_PROCESS）实际执行
 *   CMD_CLOSE_PROCESS → put_pid((struct pid*)1) 解引用野指针 → 内核崩。
 *   这里显式从 1 起始，消除该偏移。
 *
 * ★ UNHIDE 从 12 挪到 14，把 13 留给 INST_PROCESS_HWBP_ALL —— 否则它会与
 *   agentd 的批量注册命令撞号。
 */
enum {
	CMD_OPEN_PROCESS = 1, 			// 打开进程
	CMD_CLOSE_PROCESS, 				// 关闭进程
	CMD_GET_NUM_BRPS, 				// 获取CPU硬件执行断点支持数量
	CMD_GET_NUM_WRPS, 				// 获取CPU硬件访问断点支持数量
	CMD_INST_PROCESS_HWBP,			// 安装进程硬件断点
	CMD_UNINST_PROCESS_HWBP,		// 卸载进程硬件断点
	CMD_SUSPEND_PROCESS_HWBP,		// 暂停进程硬件断点
	CMD_RESUME_PROCESS_HWBP,		// 恢复进程硬件断点
	CMD_GET_HWBP_HIT_COUNT,			// 获取硬件断点命中地址数量
	CMD_GET_HWBP_HIT_DETAIL,		// 获取硬件断点命中详细信息
	CMD_SET_HOOK_PC,				// 设置无条件Hook跳转
	CMD_HIDE_KERNEL_MODULE,			// 隐藏驱动
	CMD_INST_PROCESS_HWBP_ALL,		// 13: 【已下线】恒返回 -EOPNOTSUPP（保留号位，见下）
	CMD_UNHIDE_KERNEL_MODULE,		// 14: 【AFEI·逃生舱】恢复模块可见性
	CMD_ANON_GET_FD,				// 15: 在当前进程装一个匿名通道 fd（返回 fd 号）
	CMD_CLEAR_HIT_BUF,				// 16: 清命中缓冲（param1=0 清本 fd 全部，=bp 只清一条）
};

struct hwBreakpointProcDev {
#ifdef CONFIG_USE_PROC_FILE_NODE
	struct proc_dir_entry *proc_parent;
	struct proc_dir_entry *proc_entry;
#endif
	bool is_hidden_module; //是否已经隐藏过驱动列表了
};
static struct hwBreakpointProcDev *g_hwBreakpointProc_devp;

static ssize_t hwBreakpointProc_read(struct file* filp, char __user* buf, size_t size, loff_t* ppos);
static int hwBreakpointProc_release(struct inode *inode, struct file *filp);
static const struct proc_ops hwBreakpointProc_proc_ops = {
    .proc_read    = hwBreakpointProc_read,
	.proc_release = hwBreakpointProc_release,
};

#pragma pack(1)
struct my_user_pt_regs {
	uint64_t regs[31];
	uint64_t sp;
	uint64_t pc;
	uint64_t pstate;
	uint64_t orig_x0;
	uint64_t syscallno;
};
struct HWBP_HIT_ITEM {
	uint64_t task_id;
	uint64_t hit_addr;
	uint64_t hit_time;
	struct my_user_pt_regs regs_info;
};
#pragma pack()

/* GET_HWBP_HIT_COUNT 数据区第三个 u64（旧客户端只申请前 16 字节，模块按
 * hdr->buf_size 截断回写）。agentd 侧的镜像定义在 agentd/driver.h 的
 * RWBP_HIT_FLAG_*，改这里必须同步过去。 */
#define GG_HWBP_FLAG_STEPOVER	(1ULL << 0)	/* 至少成功执行过一次 W/R step-over */
#define GG_HWBP_FLAG_DEGRADED	(1ULL << 1)	/* 出现过降级：有命中无法 step-over */

struct HWBP_HANDLE_INFO {
	uint64_t task_id;
	struct perf_event * sample_hbp;
	struct perf_event_attr original_attr;
	bool is_32bit_task;
	/* 断点挪位状态：bp_addr 为 0 表示断点就在原地址；非 0 表示当前被
	 * 临时挪到该地址（执行断点要跨过自身那条指令）。挪位改为直接写
	 * BVR，不再依赖 CONFIG_MODIFY_HIT_NEXT_MODE（那条路走 perf API，
	 * 在调试异常上下文里会拿 mutex 睡眠）。*/
	struct perf_event_attr next_instruction_attr;
	size_t hit_total_count;
	/* 命中缓冲：INST 时一次性 vmalloc MIN_LEN 条（进程上下文，可睡眠）；
	 * 命中回调只往 hit_arr[hit_count++] 里 memcpy，不做任何分配。
	 * 原来用 cvector，pushback 内部 vmalloc —— 在 perf_event 溢出回调
	 * （中断上下文）里会 scheduling while atomic。 */
	struct HWBP_HIT_ITEM *hit_arr;
	u32 hit_count;
	/* 暂停标志：SUSPEND 置 1 后回调只跳过记录，不碰硬件属性
	 * （原来靠 modify_user_hw_breakpoint，要进 perf_event 的 mutex）。 */
	int suspended;
	/* 归属 fd：句柄由哪个 open 装进来的。release 只回收自己的槽位，
	 * 否则客户端 A 退出会把 B 的断点一起带走。
	 * 存裸 file* 是安全的：每一条记录都在其 release 里被清掉，指针不会
	 * 活得比文件对象久，后续 open 复用同一地址只会绑定新记录。
	 * 匿名通道没有 file 上下文，owner_file == NULL（只由显式 UNINST 回收）。 */
	struct file *owner_file;
	/* 本断点专属的跳转 PC。0 表示不劫持（回落到全局默认 g_hook_pc_default）。
	 * 原来是全局单值，多断点必然互相踩。 */
	uint64_t hook_pc;
	/* ── W/R 观察点 step-over 状态（2026-11-27）─────────────────────────────
	 * 数据观察点命中时访存指令**尚未提交**，回调若只记录就返回，内核
	 * watchpoint_handler 因 is_default_overflow_handler()==false 判定 step=0，
	 * 既不摘 WCR 使能也不 arm 单步、ELR 不变 → 同一条 store/load 无限重入，
	 * 目标进程冻死。修法复刻内核 step=1 分支：摘本槽使能 + wps_disabled=1
	 * + 单步，装回由内核 reinstall_suspended_bps 在单步异常里完成。
	 * wr_addr = perf 真正写进 WVR 的地址（calc_hw_addr 结果），用来校验槽位；
	 * wr_slot/x_slot = 最近一次命中定位到的硬件槽位（-1 = 未缓存）。 */
	uint64_t wr_addr;
	int wr_slot;
	int x_slot;	/* 「已摘使能、等这条指令单步过去再装回」的挂起状态。
	 * 不用 current->thread.debug.wps_disabled 记录：只要构建树不是设备 config，
	 * task_struct 位移就会静默变成 AOSP 默认布局（pid 1608 vs 设备 1800，
	 * thread 3296 vs 3488；sched_class +200、其后 +192，非均匀），写进去是别的字段。
	 * 认领本 handle 的单步用 task_struct 指针身份（step_task == current），
	 * 不比 tid 数字：旧实现依赖 task_pid_nr()，它是 static inline
	 * `return tsk->pid`，构建 config 一漂移就恒读到 pushable_tasks.prio（120），
	 * 多线程下所有线程共用同一「tid」→ 互相认领对方挂起的单步（实测 2 线程
	 * 各 500 次写只记到 501 次；6 线程各 3000 次只记到 3082/18000）。 */
	int step_pending;
	struct task_struct *step_task;
	uint64_t status_flags;	/* GG_HWBP_FLAG_* */
	uint64_t degrade_count;	/* 退化：跳过命中 / 只能摘使能的次数 */
};

#endif /* _HWBP_PROC_H_ */