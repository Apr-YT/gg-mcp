#include "brk_driver.h"
#include "proc_pid.h"
#include "api_proxy.h"
#include "anon_channel.h"
#include <linux/random.h>         /* get_random_u32 / get_random_long */
#include <linux/timekeeping.h>    /* ktime_get_mono_fast_ns：调试异常上下文里安全 */
#include <linux/math64.h>         /* div_u64 */
#include <asm/debug-monitors.h>   /* DBG_SPSR_SS / user_mode 单步语义 */


#pragma pack(push,1)
struct ioctl_request {
    char     cmd;        /* 1 字节命令 */
    uint64_t param1;     /* 参数1 */
    uint64_t param2;     /* 参数2 */
    uint64_t param3;     /* 参数3 */
    uint64_t buf_size;    /* 紧随其后的动态数据长度 */
};
#pragma pack(pop)
//////////////////////////////////////////////////////////////////

/* 全局默认跳转 PC：只给「老调用方式」兜底（SET_HOOK_PC 只传 param1，
 * param2=0）。一旦按 bp 指定，走 handle->hook_pc，互不干扰。0 = 不劫持。 */
static atomic64_t g_hook_pc_default;

/* ── 进程句柄表：用户态只拿 cookie，不再拿 struct pid* ───────────────────────
 * 病灶：OPEN_PROCESS 原先把 struct pid* 原样返回给用户态，CLOSE_PROCESS /
 * INST_* 再把 hdr->param1 强转成 struct pid* 直接 put_pid / pid_nr。param1
 * 完全由用户态给出，等于「任意内核地址 put_pid」——引用计数被减一次就可能
 * 让别的对象提前释放，是可利用的内核内存破坏原语，不只是健壮性问题。
 * 修法：cookie = magic | tag | (slot+1)，所有入口先查表换回真指针；查不到
 * 一律 -EINVAL。表项持有 find_get_pid 的那一份引用，CLOSE 时 put 掉。
 * tag 用随机数而非纯槽位号：防止客户端猜槽位关掉别人的句柄。
 * ───────────────────────────────────────────────────────────────────────────*/
#define PID_HANDLE_MAX   16
#define PID_HANDLE_MAGIC 0x5049ULL      /* bit63..48 = "PI" */
static DEFINE_RAW_SPINLOCK(g_pid_handle_lock);
static struct pid *g_pid_handles[PID_HANDLE_MAX];
static u32 g_pid_handle_tag[PID_HANDLE_MAX];

static u64 pid_handle_alloc(struct pid *p)
{
	unsigned long flags;
	int i;
	u64 cookie = 0;
	u32 tag;

	if (!p)
		return 0;
	tag = get_random_u32();   /* 锁外取熵，raw_spinlock 内不做可能阻塞的事 */

	raw_spin_lock_irqsave(&g_pid_handle_lock, flags);
	for (i = 0; i < PID_HANDLE_MAX; i++) {
		if (!g_pid_handles[i]) {
			g_pid_handles[i] = p;          /* 这份引用由表项持有 */
			g_pid_handle_tag[i] = tag;
			cookie = (PID_HANDLE_MAGIC << 48) | ((u64)tag << 16) | (u64)(i + 1);
			break;
		}
	}
	raw_spin_unlock_irqrestore(&g_pid_handle_lock, flags);
	return cookie;
}

/* 查表并额外取一个引用，调用方用完必须 pid_handle_put_extra()。
 * 不能只返回裸指针：CLOSE 可能在另一个 CPU 上同时把表项那份 put 掉。 */
static struct pid *pid_handle_lookup(u64 cookie)
{
	unsigned long flags;
	struct pid *p = NULL;
	u32 tag;
	int slot;

	if ((cookie >> 48) != PID_HANDLE_MAGIC)
		return NULL;
	slot = (int)(cookie & 0xFFFF) - 1;
	tag = (u32)((cookie >> 16) & 0xFFFFFFFF);
	if (slot < 0 || slot >= PID_HANDLE_MAX)
		return NULL;

	raw_spin_lock_irqsave(&g_pid_handle_lock, flags);
	if (g_pid_handles[slot] && g_pid_handle_tag[slot] == tag) {
		p = g_pid_handles[slot];
		get_pid(p);
	}
	raw_spin_unlock_irqrestore(&g_pid_handle_lock, flags);
	return p;
}

static void pid_handle_put_extra(struct pid *p)
{
	if (p)
		put_pid(p);
}

/* CLOSE：释放表项那份引用并清槽。重复 CLOSE / 伪造 cookie 一律 -EINVAL。 */
static int pid_handle_free(u64 cookie)
{
	unsigned long flags;
	struct pid *p = NULL;
	u32 tag;
	int slot;

	if ((cookie >> 48) != PID_HANDLE_MAGIC)
		return -EINVAL;
	slot = (int)(cookie & 0xFFFF) - 1;
	tag = (u32)((cookie >> 16) & 0xFFFFFFFF);
	if (slot < 0 || slot >= PID_HANDLE_MAX)
		return -EINVAL;

	raw_spin_lock_irqsave(&g_pid_handle_lock, flags);
	if (g_pid_handles[slot] && g_pid_handle_tag[slot] == tag) {
		p = g_pid_handles[slot];
		g_pid_handles[slot] = NULL;
		g_pid_handle_tag[slot] = 0;
	}
	raw_spin_unlock_irqrestore(&g_pid_handle_lock, flags);

	if (!p)
		return -EINVAL;
	put_pid(p);                  /* 锁外 put：put_pid 可能触发 release 路径 */
	return 0;
}


/* 句柄表改固定数组 + raw_spinlock：
 * 原实现是 cvector + struct mutex。cvector_pushback 内部 vmalloc，而命中回调
 * hwbp_handler 运行在 perf_event 溢出上下文（ARM64 调试异常，中断/抢占关闭），
 * 在那里 mutex_lock + vmalloc 会 scheduling while atomic → 整机挂死。
 * 现在：句柄表固定 64 槽（INST 写入、UNINST 用 swap-remove，全程 spinlock）；
 * 命中缓冲在 INST（进程上下文）一次性 vmalloc，回调只做 memcpy。
 *
 * 64 而不是 16：句柄是**每线程一个** —— agentd 侧给目标进程的每个线程
 * 都注册一次（线程多则游戏写入常来自工作线程，只挂 leader 命中率�� 0）。
 * 16 线程的单断点就已经占满原来的 16 槽，多断点根本挂不下第二个。
 * 64 槽 = 16 线程 × 4 个断点，或 64 线程 × 1 个断点。
 * 代价只是静态数组多占 48×sizeof(HWBP_HANDLE_INFO) 字节（指针+结构，
 * 约几 KB），命中缓冲仍是每个句柄单独 vmalloc，不受此上限影响。 */
#define HWBP_MAX_HANDLES 64
#define HWBP_HIT_CAP     1024   /* 每个断点最多缓存多少条命中（= 上游 MIN_LEN） */
/* 单条命令数据区上限。buf_size 由用户态给，若不设上限，GET_HWBP_HIT_DETAIL
 * 会直接拿它去 vmalloc —— 一条命令就能吃掉几个 GB。 */
#define HWBP_MAX_IO      (1024u * 1024u)

static DEFINE_RAW_SPINLOCK(g_hwbp_lock);
static struct HWBP_HANDLE_INFO g_hwbp_handles[HWBP_MAX_HANDLES];
static int g_hwbp_nhandle;

/* 反侦测要在上面三个符号定义之后 include：handler 直接读静态句柄表。 */
#include "anti_ptrace_detection.h"

static void record_hit_details(struct HWBP_HANDLE_INFO *info, struct pt_regs *regs) {
    struct HWBP_HIT_ITEM hit_item = {0};
	if (!info || !regs) {
        return;
    }
	hit_item.task_id = info->task_id;
    hit_item.hit_addr = regs->pc;
	/* 时间基准：单调时钟（自开机起的秒数），不再是墙上时钟。
	 * 原因：本函数在 hit_arr 写入路径上运行于 raw_spinlock + ARM64 调试异常
	 * 上下文，kinte_get_real_seconds() 走 tk_core 的 seqcount，在 NMI/调试异常
	 * 里既可能重试死循环也不保证安全；ktime_get_mono_fast_ns 才是 NMI-safe 的。
	 * 代价：hit_time 绝对值不再等于 epoch，跨重启不可比。客户端
	 * agentd 目前不读这个字段（driver.c 里无 hit_time 引用），改成单调不影响对端。 */
	hit_item.hit_time = div_u64(ktime_get_mono_fast_ns(), NSEC_PER_SEC);
    memcpy(&hit_item.regs_info.regs, regs->regs, sizeof(hit_item.regs_info.regs));
    hit_item.regs_info.sp = regs->sp;
    hit_item.regs_info.pc = regs->pc;
    hit_item.regs_info.pstate = regs->pstate;
    hit_item.regs_info.orig_x0 = regs->orig_x0;
    hit_item.regs_info.syscallno = regs->syscallno;
    /* 只做一次 memcpy —— 调用方已持 raw_spinlock，这里不能分配、不能睡眠 */
    if (info->hit_arr && info->hit_count < HWBP_HIT_CAP)
        info->hit_arr[info->hit_count++] = hit_item;
}

#ifdef CONFIG_MODIFY_HIT_NEXT_MODE
static bool arm64_move_bp_to_next_instruction(struct perf_event *bp, uint64_t next_instruction_addr, struct perf_event_attr *original_attr, struct perf_event_attr * next_instruction_attr) {
    int result;
	if (!bp || !original_attr || !next_instruction_attr || !next_instruction_addr) {
        return false;
    }
	memcpy(next_instruction_attr, original_attr, sizeof(struct perf_event_attr));
	next_instruction_attr->bp_addr = next_instruction_addr;
	next_instruction_attr->bp_len = HW_BREAKPOINT_LEN_4;
	next_instruction_attr->bp_type = HW_BREAKPOINT_X;
	next_instruction_attr->disabled = 0;
	result = x_modify_user_hw_breakpoint(bp, next_instruction_attr);
	if(result) {
		next_instruction_attr->bp_addr = 0;
		return false;
	}
	return true;
}

static bool arm64_recovery_bp_to_original(struct perf_event *bp, struct perf_event_attr *original_attr, struct perf_event_attr * next_instruction_attr) {
    int result;
	if (!bp || !original_attr || !next_instruction_attr) {
        return false;
    }
	result = x_modify_user_hw_breakpoint(bp, original_attr);
	if(result) {
		return false;
	}
	next_instruction_attr->bp_addr = 0;
	return true;
}
#endif

static void hwbp_hit_user_info_callback(struct perf_event *bp,
	struct perf_sample_data *data,
	struct pt_regs *regs, struct HWBP_HANDLE_INFO * hwbp_handle_info) {
	hwbp_handle_info->hit_total_count++;
	record_hit_details(hwbp_handle_info, regs);
}

/*
 * 定位「本 handle 自己的」硬件槽位。
 *
 * 原来是 set_bp_addr_directly()：按地址扫全部槽位、第一个 WVR 相等的就当自己
 * —— 同一地址被注册成两个断点（不同线程/重复 INST）时会改错别人的槽位；
 * 而且它根本不区分「这次命中的是哪个 handle」。
 *
 * 现在：handle 里缓存上次命中的槽位号，命中回调里先按缓存读值寄存器校验
 * （槽位会随 CPU 迁移/上下文切换被 perf 重新分配，缓存必须可证伪），校验
 * 失败才扫描。扫描仍以 WVR/BVR 内容为判据，但结果写回缓存，下次不再扫。
 * 返回 -1 表示没找到 —— 调用方必须走降级，绝不能「什么都不做」就返回。
 */
static int bp_slot_locate(int *cache, int val_reg, int max_slots, uint64_t expect)
{
	int i;

	if (*cache >= 0 && *cache < max_slots &&
	    read_wb_reg(val_reg, *cache) == expect)
		return *cache;

	for (i = 0; i < max_slots; i++) {
		if (read_wb_reg(val_reg, i) == expect) {
			*cache = i;
			return i;
		}
	}
	return -1;
}

/* X 断点挪位：只读写 BVR，绝不碰 perf 框架 API（会拿 mutex → 原子上下文睡眠）。
 * 返回 false 表示没找到槽位。 */
static bool bp_addr_move(struct HWBP_HANDLE_INFO *h, uint64_t cur_addr, uint64_t new_addr)
{
	int slot = bp_slot_locate(&h->x_slot, AARCH64_DBG_REG_BVR,
	                          getCpuNumBrps(), cur_addr);
	if (slot < 0)
		return false;
	write_wb_reg(AARCH64_DBG_REG_BVR, slot, new_addr);
	return true;
}

/*
 * 数据/读观察点命中后的 step-over —— 本文件最关键的修复（2026-11-27）。
 *
 * 事实链：ARM64 数据观察点是同步异常，命中时 ELR 仍停在**尚未执行**的访存
 * 指令上。内核 watchpoint_handler 用 `step = is_default_overflow_handler(wp)`
 * 决定要不要替用户单步过去；我们的回调是自定义 hwbp_handler，不是 perf 默认
 * 的 perf_event_output_forward，于是 step=0，内核在
 * `if (!step) return 0;`（arch/arm64/kernel/hw_breakpoint.c:810）直接返回：
 * 不摘 WCR 使能、不 arm 单步、不动 ELR。异常返回后 CPU 重试同一条指令，
 * 又命中 → 3.7–5.0M 次异常/秒，目标进程永久冻死（共享内存里的写值恒为旧值）。
 *
 * 修法：命中 → 记录 → 摘掉该地址上**所有** WRP 槽的使能 → 让原指令真正
 * 执行（TIF_SINGLESTEP + SPSR.SS 单步一条）→ 单步异常里把使能装回。
 * 「装回」由本模块自己的用户单步钩子 hwbp_user_step_hook 完成，不依赖
 * current->thread.debug.wps_disabled：
 *   ★实测（2026-11-27，两轮）：
 *     1) 用**非设备 config** 的构建树编出的 .ko，task_struct 是 AOSP 默认布局
 *        （pid 1608 / group_leader 1672 / thread 3296）；设备是 pid 1800 /
 *        group_leader 1864 / thread 3488（sched_class 848→1048 多 +200，其后
 *        字段整体 +192，**位移非均匀**）。按头文件偏移写 thread.debug.wps_disabled
 *        会落到别的字段 → 单步异常被内核判成「不是它的」→ SIGTRAP 打死目标。
 *     2) 用**设备 config**（build_hwbp_ko.sh 的 DEVCONF）构建后，sizeof 与 11 个
 *        关键字段偏移与设备 BTF **逐个相等**（清单与判据见 HWBP_INVARIANTS.md §9）。
 *   所以纪律不是「永不碰 task_struct」，而是「**必须用设备 config 构建，并校验偏移**」。
 *   本文件的 step-over 仍只用 current / thread_info(offset 0) / 调试寄存器 / 导出函数，
 *   因为这些与构建配置无关，省掉一层需要持续校验的依赖。
 *   ★不要用 task_pid_nr()：它是 static inline `return tsk->pid`，构建 config 一旦
 *     漂移就静默读错字段（旧 .ko 实测读到 pushable_tasks.prio，普通线程恒 120）；
 *     取 tid 一律用导出的 __task_pid_nr_ns(t, PIDTYPE_PID, NULL)。
 * 代价：多注册一个 step hook。单步窗口内若任务被杀/断点被卸，挂起标记会失效——
 * 钩子靠「该地址在硬件里已找不到槽」（wr_slots_toggle 返回 0）拒绝认领，
 * 把这条单步交回内核处理。
 */
static struct step_hook g_user_step_hook;
static void (*rw_register_user_step_hook)(struct step_hook *hook);
static void (*rw_unregister_user_step_hook)(struct step_hook *hook);
static int g_step_hook_ok;

/* 取 tid 的唯一入口：用导出的 __task_pid_nr_ns（真实偏移在运行期由内核自己
 * 算），不用 static inline 的 task_pid_nr() —— 后者在布局不一致的设备上会读
 * 到别的字段（见上方注释）。只在进程上下文用（命中回调里不需要 tid）。 */
static inline pid_t gg_task_tid(struct task_struct *t)
{
	return __task_pid_nr_ns(t, PIDTYPE_PID, NULL);
}

/* ── W/R 观察点：按「地址」而不是按「某个槽」摘/装使能 ──────────────────────
 * 为什么不是「找到自己的槽、只改它」：同一地址允许被注册成多个断点（本模块
 * 就是按线程各注册一份），此时硬件里会有多个人 WVR 相同的槽。按地址扫描取
 * 第一个匹配的槽，等于 4 个 handle 都去改同一个槽，其余 3 个槽的使能没摘掉
 * → 指令一返回又命中 → 重新变成卡死（2026-11-27 实测：-M 6 时 3.18M 次命中、
 * 靶子挂住）。
 * 正确做法：把**所有** WVR 等于本断点地址的槽一起摘掉，单步之后一起装回。
 * 同地址的多个断点因此共享同一个 step-over，各自的命中计数仍是 1:1。 */
static int wr_slots_toggle(u64 hw_addr, int enable)
{
	int i, n = 0, max_slots = getCpuNumWrps();

	for (i = 0; i < max_slots; i++) {
		u64 ctrl;

		if (read_wb_reg(AARCH64_DBG_REG_WVR, i) != hw_addr)
			continue;
		ctrl = read_wb_reg(AARCH64_DBG_REG_WCR, i);
		if (enable)
			ctrl |= 0x1ULL;
		else
			ctrl &= ~0x1ULL;
		write_wb_reg(AARCH64_DBG_REG_WCR, i, ctrl);
		n++;
	}
	return n;
}

/* 是否已有本 handle 之外的单步在等这条指令（同一次异常里多槽命中时，
 * 第一个回调负责 arm，其余只摘使能，不能重复 arm）。
 * 归属按 task_struct 指针比：单步异常必然在同一个任务上下文里发生。 */
static int wr_step_pending_for(struct task_struct *task)
{
	int i;

	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO *h = &g_hwbp_handles[i];
		if (h->step_pending && h->step_task == task)
			return 1;
	}
	return 0;
}

/* 用户单步钩子：本模块 arm 的单步在这里收尾 —— 把该地址上所有槽的 WCR 使能
 * 装回、关掉 TIF_SINGLESTEP、清 SPSR.SS，返回 HANDLED 让内核不要发 SIGTRAP。
 * 不认领（不是我们 arm 的）就返回 ERROR，交回内核原有语义（SIGTRAP）。 */
static int hwbp_user_step_hook(struct pt_regs *regs, unsigned long esr)
{
	unsigned long flags;
	int i, handled = 0;
	struct task_struct *cur = current;

	(void)esr;
	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO *h = &g_hwbp_handles[i];

		if (!h->step_pending || h->step_task != cur)
			continue;
		if (wr_slots_toggle(h->wr_addr, 1) == 0) {
			/* 断点已经不在硬件里（被 UNINST / 任务已换上下文）：
			 * 这一条单步不是我们能收尾的，清标记后交回内核。 */
			h->step_pending = 0;
			continue;
		}
		h->step_pending = 0;
		handled = 1;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	if (!handled)
		return DBG_HOOK_ERROR;
	/* TIF_SINGLESTEP 是我们自己置的（命中时不置就不 arm），这里清掉；
	 * SPSR.SS 也清掉，否则下一条指令继续单步。 */
	clear_thread_flag(TIF_SINGLESTEP);
	regs->pstate &= ~DBG_SPSR_SS;
	return DBG_HOOK_HANDLED;
}

static void wr_hit_step_over(struct HWBP_HANDLE_INFO *h, struct pt_regs *regs)
{
	int n;

#ifdef GG_TEST_FORCE_WR_DEGRADE
	/* 测试注入口（默认不定义）：把 -DGG_TEST_FORCE_WR_DEGRADE 打开编译，所有
	 * W/R 命中都当「找不到槽位」走降级分支。回归项 4「降级而非卡死」靠它
	 * 构造——否则要人为把 4 个 WRP 全占满才可能触发。 */
	n = 0;
#else
	n = wr_slots_toggle(h->wr_addr, 0);
#endif
	if (n == 0) {
		/* 一个槽都对不上：宁可跳过这条指令（丢一次命中），也不能冻死目标 */
		h->status_flags |= GG_HWBP_FLAG_DEGRADED;
		h->degrade_count++;
		regs->pc += 4;
		return;
	}
	h->wr_slot = 0;   /* 仅作诊断：该地址在当前 CPU 上有 n 个槽 */
	if (!user_mode(regs)) {
		/* uaccess（如目标进程 read() 往被监视缓冲里写）走内核态访问：
		 * 不做内核单步，只摘使能。返回后内核重试这条访存指令时不再命中、
		 * 正常提交；该断点在下一次任务切换被 perf 重装时恢复。降级但绝不冻死。 */
		h->status_flags |= GG_HWBP_FLAG_DEGRADED;
		h->degrade_count++;
		return;
	}

	if (wr_step_pending_for(current)) {
		/* 同一次异常里已有回调 arm 了单步（同地址多断点）：使能已摘，
		 * 让它一条单步带走，这里什么都不做，也不算降级。 */
		return;
	}

	if (test_thread_flag(TIF_SINGLESTEP) || !g_step_hook_ok) {
		/* 有人在单步（调试器）或单步钩子不可用：不抢单步，只摘使能。
		 * 指令会正常执行，命中在这段窗口里丢失（置降级位让上层可见）。 */
		h->status_flags |= GG_HWBP_FLAG_DEGRADED;
		h->degrade_count++;
		return;
	}

	/* 先登记再 arm，避免钩子抢在登记之前。 */
	h->step_task = current;
	h->step_pending = 1;
	test_and_set_thread_flag(TIF_SINGLESTEP);
	regs->pstate |= DBG_SPSR_SS;
	h->status_flags |= GG_HWBP_FLAG_STEPOVER;
}

static void hwbp_handler(struct perf_event *bp,
	struct perf_sample_data *data,
	struct pt_regs *regs) {
	int i;
	unsigned long flags;
	uint64_t hook_pc;
	int record;
	hook_pc = 0;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO * hwbp_handle_info = &g_hwbp_handles[i];
		if (hwbp_handle_info->sample_hbp != bp)
			continue;
		/* ★suspended 只跳过「记录」，不能跳过「让指令过去」。原来在 X 和
		 * 数据分支之前就 break，等于暂停期间既不挪断点也不 step-over ——
		 * 目标会立刻冻死（实测 SUSPEND 后计数停了但进程卡死）。 */
		record = !hwbp_handle_info->suspended;
		/* 劫持按 handle 判定。原来的实现先读全局 g_hook_pc 就 return，
		 * 两个后果：所有断点都跳同一个地址；且这条命中根本不进记录。
		 * 现在 per-bp 优先，没有则回落全局默认（见 g_hook_pc_default）。 */
		hook_pc = hwbp_handle_info->hook_pc;
		if (!hook_pc)
			hook_pc = (uint64_t)atomic64_read(&g_hook_pc_default);
		if (hook_pc) {
			if (record)
				hwbp_hit_user_info_callback(bp, data, regs, hwbp_handle_info);
			regs->pc = hook_pc;        /* 改 PC 即跳走，断点不会再重触发 */
			break;
		}
		if (hwbp_handle_info->original_attr.bp_type == HW_BREAKPOINT_X) {
			/* 执行断点：命中时 PC 仍停在断点指令上，原指令还没执行。
			 * perf 认为 event 仍然有效，会把断点写回硬件，于是同一条指令
			 * 被反复触发 —— 必须把断点临时挪到 pc+4，等原指令执行完、
			 * 在 pc+4 再次命中时再挪回来。全程只读写调试寄存器。 */
			if (hwbp_handle_info->next_instruction_attr.bp_addr == 0) {
				/* 首次命中：先记录，再挪到 pc+4 */
				if (record)
					hwbp_hit_user_info_callback(bp, data, regs, hwbp_handle_info);
				if (bp_addr_move(hwbp_handle_info, regs->pc, regs->pc + 4)) {
					hwbp_handle_info->next_instruction_attr.bp_addr = regs->pc + 4;
				} else {
					/* 挪不动就禁用断点：宁可少记录，也不能把进程锁死 */
					hwbp_handle_info->status_flags |= GG_HWBP_FLAG_DEGRADED;
					hwbp_handle_info->degrade_count++;
					toggle_bp_registers_directly(&hwbp_handle_info->original_attr,
					                             hwbp_handle_info->is_32bit_task, 0);
				}
			} else {
				/* 第二次命中（pc+4）：挪回原地址，这一次不记录 */
				if (bp_addr_move(hwbp_handle_info,
				                 hwbp_handle_info->next_instruction_attr.bp_addr,
				                 hwbp_handle_info->original_attr.bp_addr)) {
					hwbp_handle_info->next_instruction_attr.bp_addr = 0;
				}
			}
		} else {
			/* 数据/读观察点：访问**还没发生**，必须 step-over 才有下次命中，
			 * 否则同一条访存指令无限重入、目标冻死（见 wr_hit_step_over）。 */
			if (record)
				hwbp_hit_user_info_callback(bp, data, regs, hwbp_handle_info);
			wr_hit_step_over(hwbp_handle_info, regs);
		}
		break;
	}
	
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);
}



static ssize_t OnCmdOpenProcess(struct ioctl_request *hdr, char __user* buf) {
	uint64_t pid = hdr->param1, handle = 0;
	struct pid * proc_pid_struct = NULL;
	printk_debug(KERN_INFO "BC_OPEN_PROCESS\n");

	proc_pid_struct = get_proc_pid_struct(pid);      /* find_get_pid，持一份引用 */
	if (!proc_pid_struct) {
		return -EINVAL;
	}

	handle = pid_handle_alloc(proc_pid_struct);
	if (!handle) {
		/* 表满：这份引用没人接管，当场还回去，否则每失败一次漏一个 pid 引用 */
		put_pid(proc_pid_struct);
		return -ENOSPC;
	}

	if (!!x_copy_to_user((void*)buf, (void*)&handle, sizeof(handle))) {
		/* 用户态没拿到 cookie ⇒ 这张表项永远无人能关，立即回收 */
		pid_handle_free(handle);
		return -EINVAL;
	}
	return 0;
}

static ssize_t OnCmdCloseProcess(struct ioctl_request *hdr, char __user* buf) {
	printk_debug(KERN_INFO "BC_CLOSE_PROCESS\n");
	/* param1 是 cookie 不是指针：查表失败就拒绝，不再有 put_pid(任意地址) */
	return pid_handle_free(hdr->param1);
}

static ssize_t OnCmdGetCpuNumBrps(struct ioctl_request *hdr, char __user* buf) {
	printk_debug(KERN_INFO "BC_NUM_BRPS\n");
	return getCpuNumBrps();
}

static ssize_t OnCmdGetCpuNumWrps(struct ioctl_request *hdr, char __user* buf) {
	printk_debug(KERN_INFO "BC_NUM_WRPS\n");
	return getCpuNumWrps();
}

static ssize_t OnCmdInstProcessHwbp(struct ioctl_request *hdr, char __user* buf, struct file *owner) {
	struct pid * proc_pid_struct;
	uint64_t proc_virt_addr = hdr->param2;
	char hwbp_len  =  hdr->param3 & 0xFF;
	char hwbp_type = (hdr->param3 >> 8) & 0xFF;

	pid_t pid_val;
	struct task_struct *task;
	struct HWBP_HANDLE_INFO hwbp_handle_info = { 0 };
	unsigned long flags;
	ssize_t ret = 0;
	printk_debug(KERN_INFO "BC_INST_HWBP\n");

	/* param1 是 cookie：先查表换真指针，伪造/过期句柄直接 -EINVAL */
	proc_pid_struct = pid_handle_lookup(hdr->param1);
	if (!proc_pid_struct) {
		return -EINVAL;
	}

	pid_val = pid_nr(proc_pid_struct);

	/* pid_task 必须在 RCU 读锁内取，取到立刻 get_task_struct 保活：
	 * 否则目标线程在注册完成前退出 → task_struct 被回收（UAF）。 */
	rcu_read_lock();
	task = pid_task(proc_pid_struct, PIDTYPE_PID);
	if (task)
		get_task_struct(task);
	rcu_read_unlock();
	/* task 已单独持引用，pid 的临时引用到此可以还 */
	pid_handle_put_extra(proc_pid_struct);

	if (!pid_val || !task) {
		if (task)
			put_task_struct(task);
		return -EINVAL;
	}

	hwbp_handle_info.task_id = gg_task_tid(task);
	hwbp_handle_info.is_32bit_task = is_compat_thread(task_thread_info(task));
	ptrace_breakpoint_init(&hwbp_handle_info.original_attr);
	hwbp_handle_info.original_attr.bp_addr = proc_virt_addr;
	hwbp_handle_info.original_attr.bp_len = hwbp_len;
	hwbp_handle_info.original_attr.bp_type = hwbp_type;
	hwbp_handle_info.original_attr.disabled = 0;
	/* step-over 用的硬件地址 = perf 真正写进 WVR 的值（calc_hw_addr 与内核
	 * hw_breakpoint_arch_parse 的 `hw->address &= ~alignment_mask` 对齐规则
	 * 一致）；wr_slot/x_slot 缓存初值 -1 = 未定位。 */
	hwbp_handle_info.wr_addr = calc_hw_addr(&hwbp_handle_info.original_attr,
	                                        hwbp_handle_info.is_32bit_task);
	hwbp_handle_info.wr_slot = -1;
	hwbp_handle_info.x_slot = -1;

	hwbp_handle_info.sample_hbp = x_register_user_hw_breakpoint(&hwbp_handle_info.original_attr, hwbp_handler, NULL, task);
	if (IS_ERR((void __force *)hwbp_handle_info.sample_hbp)) {
		ret = PTR_ERR((void __force *)hwbp_handle_info.sample_hbp);
		goto out_task;
	}
	/* 命中缓冲在进程上下文预分配（可睡眠），回调里只用不申请 */
	hwbp_handle_info.hit_arr = vmalloc(HWBP_HIT_CAP * sizeof(struct HWBP_HIT_ITEM));
	if (!hwbp_handle_info.hit_arr) {
		x_unregister_hw_breakpoint(hwbp_handle_info.sample_hbp);
		ret = -ENOMEM;
		goto out_task;
	}
	hwbp_handle_info.hit_count = 0;

	/* 先把句柄交给用户态，再入表：拷贝失败时用户态拿不到 id、永远无法
	 * UNINST，必须当场回收 —— 旧实现在这里只 return -EINVAL，perf_event
	 * 和 1/16 槽位一起泄漏到 release 才清。 */
	if (x_copy_to_user((void*)buf, &hwbp_handle_info.sample_hbp, sizeof(uint64_t))) {
		x_unregister_hw_breakpoint(hwbp_handle_info.sample_hbp);
		vfree(hwbp_handle_info.hit_arr);
		ret = -EINVAL;
		goto out_task;
	}

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	if (g_hwbp_nhandle >= HWBP_MAX_HANDLES) {
		raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);
		vfree(hwbp_handle_info.hit_arr);
		x_unregister_hw_breakpoint(hwbp_handle_info.sample_hbp);
		ret = -ENOSPC;
		goto out_task;
	}
	hwbp_handle_info.owner_file = owner;   /* release 按 owner 回收 */
	g_hwbp_handles[g_hwbp_nhandle++] = hwbp_handle_info;
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

out_task:
	/* 注册成功后 perf_event 自己持有 task 引用（kernel/events/core.c 的
	 * perf_event_alloc：`event->hw.target = get_task_struct(task)`），
	 * 所以这里的 put 只回收「注册期间保活」那一份。
	 * ★未实机核验：本次改动无内核树可编，这条依赖需在目标内核上确认
	 *   该行仍存在（6.12 GKI）；若上游改成调用方负责持有，则这里会提前
	 *   drop 掉最后一个引用 → 断点目标悬空。 */
	put_task_struct(task);
	return ret;
}


static ssize_t OnCmdUninstProcessHwbp(struct ioctl_request *hdr, char __user* buf) {
	struct perf_event * sample_hbp = (struct perf_event *)hdr->param1;
	int i;
	unsigned long flags;
	bool found = false;
	struct HWBP_HIT_ITEM *freed_arr = NULL;
	printk_debug(KERN_INFO "BC_UNINST_HWBP\n");
	printk_debug(KERN_INFO "sample_hbp *:%px\n", sample_hbp);
	if(!sample_hbp) {
		return -EFAULT;
	}

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO * hwbp_handle_info = &g_hwbp_handles[i];
		if (hwbp_handle_info->sample_hbp != sample_hbp)
			continue;
		freed_arr = hwbp_handle_info->hit_arr;              /* vfree 放到锁外 */
		g_hwbp_handles[i] = g_hwbp_handles[--g_hwbp_nhandle]; /* swap-remove */
		found = true;
		break;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);
	if (freed_arr)
		vfree(freed_arr);            /* 可能睡眠，必须在锁外 */
	if(found) {
		x_unregister_hw_breakpoint(sample_hbp);
	}
	
	return 0;
}

static ssize_t OnCmdSuspendProcessHwbp(struct ioctl_request *hdr, char __user* buf) {
	struct perf_event * sample_hbp = (struct perf_event *)hdr->param1;
	bool found = false;
	int i;
	unsigned long flags;
	printk_debug(KERN_INFO "BC_SUSPEND_HWBP\n");
	if (!sample_hbp)
		return -EFAULT;

	/* 只改标志位：回调看到 suspended 就跳过记录。不去动 perf_event 属性 ——
	 * 那要进 perf_event 的 mutex，而本模块的锁已经是 raw_spinlock。 */
	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		if (g_hwbp_handles[i].sample_hbp != sample_hbp)
			continue;
		g_hwbp_handles[i].suspended = 1;
		found = true;
		break;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	return found ? 0 : -EFAULT;
}
static ssize_t OnCmdResumeProcessHwbp(struct ioctl_request *hdr, char __user* buf) {
	struct perf_event * sample_hbp = (struct perf_event *)hdr->param1;
	bool found = false;
	int i;
	unsigned long flags;
	printk_debug(KERN_INFO "BC_RESUME_HWBP\n");
	if (!sample_hbp)
		return -EFAULT;

	/* 只改标志位：回调看到 suspended 就跳过记录。不去动 perf_event 属性 ——
	 * 那要进 perf_event 的 mutex，而本模块的锁已经是 raw_spinlock。 */
	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		if (g_hwbp_handles[i].sample_hbp != sample_hbp)
			continue;
		g_hwbp_handles[i].suspended = 0;
		found = true;
		break;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	return found ? 0 : -EFAULT;
}
static ssize_t OnCmdGetHwbpHitCount(struct ioctl_request *hdr, char __user* buf) {
	#pragma pack(1)
	struct buf_layout {
		uint64_t hit_total_count;
		uint64_t hit_item_arr_count;
		/* 第三项：GG_HWBP_FLAG_*（bit0=做过 step-over，bit1=出现过降级）。
		 * 老客户端只申请 16 字节，下面按 hdr->buf_size 截断回写。 */
		uint64_t status_flags;
	};
	#pragma pack()
	struct perf_event *sample_hbp = (struct perf_event *)hdr->param1;
	struct buf_layout user_data = {0};
	size_t out_len = sizeof(user_data);
	int i;
	unsigned long flags;
	printk_debug(KERN_INFO "BC_HIT_COUNT\n");
	printk_debug(KERN_INFO "sample_hbp *:%px\n", sample_hbp);

	/* 回包长度按 hdr->buf_size 截断：老 agentd 的 data_size 传 0（只申请 16
	 * 字节），必须只回前两个 u64，多写会让 copy_to_user 溢出失败。 */
	if (hdr->buf_size == 0)
		out_len = 2 * sizeof(uint64_t);
	else if ((size_t)hdr->buf_size < out_len)
		out_len = (size_t)hdr->buf_size;
	if (out_len < 2 * sizeof(uint64_t))
		return -EINVAL;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO * hwbp_handle_info = &g_hwbp_handles[i];
		if (hwbp_handle_info->sample_hbp == sample_hbp && hwbp_handle_info->hit_arr) {
			user_data.hit_total_count = hwbp_handle_info->hit_total_count;
			user_data.hit_item_arr_count = hwbp_handle_info->hit_count;
			user_data.status_flags = hwbp_handle_info->status_flags;
			break;
		}
	}

	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	if (x_copy_to_user((void*)buf, &user_data, out_len)) {
		return -EINVAL;
	}
	return 0;
}

static ssize_t OnCmdGetHwbpHitDetail(struct ioctl_request *hdr, char __user* buf) {
	struct perf_event *sample_hbp = (struct perf_event *)hdr->param1;
	size_t size = hdr->buf_size;
	struct HWBP_HIT_ITEM *tmp;
	size_t taken = 0;
	unsigned long flags;
	int i;

	if (size < sizeof(struct HWBP_HIT_ITEM))
		return -EINVAL;

	/* 锁外分配临时缓冲：copy_to_user 可能缺页睡眠，raw_spinlock 内不能做；
	 * 锁内只把命中条目 memcpy 出来，锁外再交给用户态。 */
	tmp = vmalloc(size);
	if (!tmp)
		return -ENOMEM;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO * hwbp_handle_info = &g_hwbp_handles[i];
		if (hwbp_handle_info->sample_hbp != sample_hbp || !hwbp_handle_info->hit_arr)
			continue;
		taken = hwbp_handle_info->hit_count;
		if (taken > size / sizeof(struct HWBP_HIT_ITEM))
			taken = size / sizeof(struct HWBP_HIT_ITEM);
		memcpy(tmp, hwbp_handle_info->hit_arr, taken * sizeof(struct HWBP_HIT_ITEM));
		break;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	if (taken &&
	    x_copy_to_user((void*)buf, tmp, taken * sizeof(struct HWBP_HIT_ITEM))) {
		vfree(tmp);
		return -EINVAL;
	}
	vfree(tmp);
	/* 返回**字节数**（read() 惯例）。原来返回条目数，而 agentd 用
	 * rsize / sizeof(item) 折算条目数 → 条数 < 312 时恒为 0，永远取不到命中。 */
	return (ssize_t)(taken * sizeof(struct HWBP_HIT_ITEM));
}

/* SET_HOOK_PC：param1 = 跳转 PC，param2 = 目标断点（perf_event 句柄）。
 *
 * param2 == 0 时维持旧语义：写全局默认，所有未单独指定 hook_pc 的断点用它
 * （老客户端只传 param1，行为与改动前一致）。
 * param2 != 0 时只改那一个断点。没有 bp 标识就无法划分作用域 —— 这是原来
 * 「一个断点设 PC、全部断点跟着跳」的根因。
 * 带 owner 的调用只允许改自己装的断点（/proc 通道传节点 filp，匿名通道传
 * 匿名 fd 的 filp；两者都是「每条通道唯一」的句柄，不是通配）。 */
static ssize_t OnCmdSetHookPc(struct ioctl_request *hdr, char __user* buf, struct file *owner) {
	uint64_t pc = hdr->param1;
	struct perf_event *target = (struct perf_event *)hdr->param2;
	int i, found = 0;
	unsigned long flags;

	printk_debug(KERN_INFO "BC_SET_HOOK_PC pc:%px bp:%px\n", pc, target);

	if (!target) {
		atomic64_set(&g_hook_pc_default, (s64)pc);
		return 0;
	}

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO * info = &g_hwbp_handles[i];
		if (info->sample_hbp != target)
			continue;
		if (owner && info->owner_file != owner)
			break;          /* 别人的断点：不报错，只拒绝越权 */
		info->hook_pc = pc;
		found = 1;
		break;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);
	return found ? 0 : -EINVAL;
}

/* 命中缓冲满了 HWBP_HIT_CAP 条之后，回调里 `hit_count < HWBP_HIT_CAP` 不再成立，
 * 从此不再记录任何命中 —— 而原来没有任何命令能清零，等于跟踪一会儿就永久哑掉。
 *
 * param1 = 0            → 清本 fd 装的全部断点
 * param1 = perf_event   → 只清那一条
 * 带 owner 时只清自己的（/proc 与匿名通道都带 owner，各自只看自己那条通道）。
 * hit_total_count 不清：那是累计语义，清掉会让计数看起来「倒退」。 */
static ssize_t OnCmdClearHitBuf(struct ioctl_request *hdr, char __user *buf, struct file *owner) {
	struct perf_event *target = (struct perf_event *)hdr->param1;
	int i, n = 0;
	unsigned long flags;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		struct HWBP_HANDLE_INFO *info = &g_hwbp_handles[i];
		if (target && info->sample_hbp != target)
			continue;
		if (owner && info->owner_file != owner)
			continue;
		info->hit_count = 0;
		n++;
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	printk_debug(KERN_INFO "BC_CLEAR_HIT_BUF cleared %d handle(s)\n", n);
	return n ? 0 : -EINVAL;
}

static ssize_t OnCmdHideKernelModule(struct ioctl_request *hdr, char __user* buf) {
	printk_debug(KERN_INFO "BC_HIDE_MODULE\n");
	if (g_hwBreakpointProc_devp->is_hidden_module == false) {
		g_hwBreakpointProc_devp->is_hidden_module = true; 
		list_del_init(&__this_module.list);
		kobject_del(&THIS_MODULE->mkobj.kobj);
	}
	return 0;
}

/* ── 【对标 AFEI】init 阶段默认隐身（与 rwProcMem 同款改动）──────────────── */
#ifdef CONFIG_HIDE_BY_DEFAULT
static void hide_module_by_default(void) {
	if (g_hwBreakpointProc_devp->is_hidden_module == false) {
		g_hwBreakpointProc_devp->is_hidden_module = true;
		list_del_init(&__this_module.list);
		kobject_del(&THIS_MODULE->mkobj.kobj);
		printk_debug(KERN_INFO "[brk-driver] module hidden by default (init)\n");
	}
}
#endif

/* ── 【新增·逃生舱】恢复驱动可见性（与 rwProcMem 同款修复）────────────────────
 * 背景：hide 用 list_del_init(&__this_module.list) 把模块从内核 module 链表
 * 摘掉，导致 rmmod <name> 永远失败、module_exit 永不执行，进而 /proc 节点
 * 永久残留 —— 这正是 "already registered" WARN 的根因。
 * 本函数做逆向操作：重新挂回模块链表 + sysfs，让 rmmod 重新可用。
 * `modules` 链表头未导出，用 rw_sym_lookup 从 kallsyms 取；
 * kobject_add 已 EXPORT_SYMBOL，直接调用。
 * ────────────────────────────────────────────────────────────────────────────*/
static int unhide_module(void) {
	unsigned long modules_addr;
	struct list_head *modules_list;
	int ret;

	if (g_hwBreakpointProc_devp->is_hidden_module == false)
		return 0;   /* 本来就没藏 */

	ret = kobject_add(&THIS_MODULE->mkobj.kobj,
	                  THIS_MODULE->mkobj.kobj.parent,
	                  "%s", THIS_MODULE->name);
	if (ret)
		printk_debug(KERN_INFO "[brk-driver] unhide: kobject_add failed %d\n", ret);

	modules_addr = rw_sym_lookup("modules");
	if (modules_addr) {
		modules_list = (struct list_head *)modules_addr;
		list_add(&__this_module.list, modules_list);
		printk_debug(KERN_INFO "[brk-driver] module unhidden (list restored)\n");
	} else {
		printk_debug(KERN_INFO "[brk-driver] unhide: 'modules' symbol not found\n");
	}

	g_hwBreakpointProc_devp->is_hidden_module = false;
	return 0;
}

static ssize_t OnCmdUnhideKernelModule(struct ioctl_request *hdr, char __user* buf) {
	(void)hdr;
	(void)buf;
	return (ssize_t)unhide_module();
}

/* 前置声明：匿名通道桥接要调它，本体在文件更下方。
 * owner 是「这次调用的发起 fd」，用来给装上的断点打归属标记；
 * /proc 通道传节点的 filp，匿名通道传匿名 fd 的 filp（见 AnonDispatchThunk）。 */
static inline ssize_t DispatchCommand(struct ioctl_request *hdr, char __user* buf, struct file *owner);

/* 前置声明：anon fd 关闭时按 owner 回收断点，本体在 release 附近（文件下方）。 */
static void clean_hwbp_owner(struct file *owner);

#ifdef CONFIG_USE_ANON_CHANNEL
/* 在当前进程上下文里装一个匿名通道 fd（与 rw_driver.c 的同名逻辑一致）。
 * 必须在用户态主动调用的路径里执行 —— fd_install() 装的是发起本次系统调用的
 * 进程的 fd 表，放 init 里只会装进 insmod 进程。 */
static ssize_t OnCmdAnonGetFd(struct ioctl_request *hdr, char __user* buf) {
	int fd;
	int32_t out;

	(void)hdr;
	fd = anon_channel_install_fd();
	if (fd < 0)
		return fd;

	out = (int32_t)fd;
	if (x_copy_to_user((void *)buf, &out, sizeof(out)))
		return -EFAULT;
	return fd;
}

/* 匿名通道 -> 统一分发。布局与 /proc 通道的 read() 完全一致。
 *
 * owner 不再是 NULL（2026-11-28）：它是发起本次 ioctl 的匿名 fd 的 filp。
 * 每条通道各自 anon_inode_getfile()，filp 天然唯一 —— 传 NULL 会把归属隔离
 * 退化成"通配"，等于让任一客户端都能清/改别人装的断点。
 * 与 /proc 路径的 hwBreakpointProc_read() 保持同一语义：owner = 本次调用的 file。 */
static long AnonDispatchThunk(struct anon_ioctl_request *req, char __user *buf,
                              void *owner, size_t size) {
	BUILD_BUG_ON(sizeof(struct anon_ioctl_request) != sizeof(struct ioctl_request));

	/* 与 /proc 路径逐条对齐（hwBreakpointProc_read 里那两道判断，顺序与比较方式
	 * 完全一致，错误码同为 -EINVAL）：
	 *   1) 绝对上限 HWBP_MAX_IO —— buf_size 由用户态给，GET_HWBP_HIT_DETAIL
	 *      会直接拿它去 vmalloc；上限同时挡「一条命令申请几 GB」这类 DoS。
	 *   2) 相对上限 size - 头 —— 必须用减法比较，写成 `size < 头 + buf_size`
	 *      会在 size_t 上回绕（传 0xFFFFFFFFFFFFFFFF 就能骗过判断）。
	 * size 是 ioctl 的 cmd，由用户态传「本次请求可用缓冲区总长度」；
	 * anon_channel_ioctl 已保证 size >= sizeof(*req)，减法不下溢。
	 * ★只加第 1 条是不够的：那是本通道原先的写法，等于换条通道就少一道闸门。 */
	if (req->buf_size > HWBP_MAX_IO || req->buf_size > size - sizeof(*req))
		return -EINVAL;

	return (long)DispatchCommand((struct ioctl_request *)req, buf,
	                             (struct file *)owner);
}

/* anon fd 关闭 -> 回收挂在这条通道上的断点。
 * 与 hwBreakpointProc_release() 对 /proc fd 做的事完全一致：按 owner_file
 * 匹配，只摘自己装的。不接这个回调，agentd 崩溃/重连时匿名通道装的 W 断点
 * 会一直挂在目标线程上，直到卸载模块。 */
static void AnonReleaseThunk(void *owner) {
	clean_hwbp_owner((struct file *)owner);
}
#endif

static inline ssize_t DispatchCommand(struct ioctl_request *hdr, char __user* buf, struct file *owner) {
	switch (hdr->cmd) {
	case BC_OPEN_PROCESS:
		return OnCmdOpenProcess(hdr, buf);
	case BC_CLOSE_PROCESS:
		return OnCmdCloseProcess(hdr, buf);
	case BC_NUM_BRPS:
		return OnCmdGetCpuNumBrps(hdr, buf);
	case BC_NUM_WRPS:
		return OnCmdGetCpuNumWrps(hdr, buf);
	case BC_INST_HWBP:
		return OnCmdInstProcessHwbp(hdr, buf, owner);
	case BC_UNINST_HWBP:
		return OnCmdUninstProcessHwbp(hdr, buf);
	case BC_SUSPEND_HWBP:
		return OnCmdSuspendProcessHwbp(hdr, buf);
	case BC_RESUME_HWBP:
		return OnCmdResumeProcessHwbp(hdr, buf);
	case BC_HIT_COUNT:
		return OnCmdGetHwbpHitCount(hdr, buf);
	case BC_HIT_DETAIL:
		return OnCmdGetHwbpHitDetail(hdr, buf);
	case BC_SET_HOOK_PC:
		return OnCmdSetHookPc(hdr, buf, owner);
	case BC_HIDE_MODULE:
		return OnCmdHideKernelModule(hdr, buf);
	case BC_UNHIDE_MODULE:
		return OnCmdUnhideKernelModule(hdr, buf);
#ifdef CONFIG_USE_ANON_CHANNEL
	case BC_ANON_GET_FD:
		return OnCmdAnonGetFd(hdr, buf);
#endif
	case BC_CLEAR_HIT_BUF:
		return OnCmdClearHitBuf(hdr, buf, owner);
	default:
		return -EINVAL;
	}
	return -EINVAL;
}

static ssize_t hwBreakpointProc_read(struct file* filp,
                              char __user* buf,
                              size_t size,
                              loff_t* ppos) {
    struct ioctl_request hdr = {0};
    size_t header_size = sizeof(hdr);

    if (size < header_size) {
        return -EINVAL;
    }

    if (x_copy_from_user(&hdr, buf, header_size)) {
        return -EFAULT;
    }

    /* buf_size 由用户态给出，必须先卡上限、再用减法比较：
     * 「size < header_size + buf_size」在 size_t 上会回绕 —— 传
     * 0xFFFFFFFFFFFFFFFF 能让判断通过，后面 GET_HWBP_HIT_DETAIL 就拿它当
     * vmalloc 参数。上限同时挡住「一条命令申请几 GB」这类 DoS。 */
    if (hdr.buf_size > HWBP_MAX_IO || hdr.buf_size > size - header_size) {
        return -EINVAL;
    }

    return DispatchCommand(&hdr, buf + header_size, filp);
}

static void clean_hwbp(void) {
	struct perf_event *bps[HWBP_MAX_HANDLES];
	struct HWBP_HIT_ITEM *arrs[HWBP_MAX_HANDLES];
	int n = 0, i;
	unsigned long flags;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		bps[n] = g_hwbp_handles[i].sample_hbp;
		arrs[n] = g_hwbp_handles[i].hit_arr;
		n++;
	}
	g_hwbp_nhandle = 0;
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	/* unregister / vfree 都可能睡眠，一律在锁外 */
	for (i = 0; i < n; i++) {
		if (bps[i])
			x_unregister_hw_breakpoint(bps[i]);
		if (arrs[i])
			vfree(arrs[i]);
	}
}
/* 只回收归属本 fd 的槽位（swap-remove 到数组尾）。
 * 锁内只搬指针，unregister / vfree 一定在锁外 —— 两者都可能睡眠，
 * 而这里是 raw_spinlock 临界区。 */
static void clean_hwbp_owner(struct file *owner) {
	struct perf_event *bps[HWBP_MAX_HANDLES];
	struct HWBP_HIT_ITEM *arrs[HWBP_MAX_HANDLES];
	int n = 0, i = 0;
	unsigned long flags;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	while (i < g_hwbp_nhandle) {
		if (g_hwbp_handles[i].owner_file != owner) {
			i++;
			continue;
		}
		bps[n] = g_hwbp_handles[i].sample_hbp;
		arrs[n] = g_hwbp_handles[i].hit_arr;
		n++;
		g_hwbp_nhandle--;
		if (i != g_hwbp_nhandle)
			g_hwbp_handles[i] = g_hwbp_handles[g_hwbp_nhandle];
		/* 换过来的那条也要判一次，所以 i 不自增 */
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);

	for (i = 0; i < n; i++) {
		if (bps[i])
			x_unregister_hw_breakpoint(bps[i]);
		if (arrs[i])
			vfree(arrs[i]);
	}
}

static int hwBreakpointProc_release(struct inode *inode, struct file *filp) {
	/* 原来无条件 clean_hwbp()：一个客户端关 fd，别人装的断点全被摘。
	 * 现在按 owner_file 只回收自己装的那些。匿名通道的 fd 走的是
	 * anon_channel_release()，它会在释放 ctx 前回调 AnonReleaseThunk()，
	 * 最终同样落到这里 —— 两条通道的回收语义一致，谁都不会误伤别人。 */
	(void)inode;
	clean_hwbp_owner(filp);
	return 0;
}

/* ── proc 节点 key：运行期 insmod 参数，编译期不留任何默认值 ─────────────
 *   insmod brk-driver_<ver>.ko nk=<hex>
 * 缺失/过短在 dev_init 开头直接拒绝加载；参数缓冲用完立即清零。 */
/* 节点认证 key 的两个参数名：nk 是新名，proc_key 是兼容别名（旧开机脚本
 * 仍传 proc_key=）。两者都写进独立 buffer，init 时优先 nk。用完立即清零。 */
static char g_nk_param[80] = {0};
static char g_proc_key_param[80] = {0};
static char g_node_key[80] = {0};
module_param_string(nk, g_nk_param, sizeof(g_nk_param), 0);
module_param_string(proc_key, g_proc_key_param, sizeof(g_proc_key_param), 0);

/* ── 运行时功能开关（insmod 参数）───────────────────────────────────────────
 *
 * 这两项都会削弱内核的安全边界，所以做成**运行期可关**，而不是只留编译期
 * 宏 —— 出了事要能立刻在下一�� insmod 时关掉，不用重新编译内核模块。
 *
 *   no_cfi=1  不做 CFI 绕过。
 *            CFI 绕过把内核的 report_cfi_failure 改成返回 WARN —— 也就是把
 *            「函数原型不匹配」从「立刻 panic」降级成「打印告警后跳过」。
 *            代价是真正的类型错误也只留一行告警，掩盖问题。
 *            不需要时（内核没开 CONFIG_CFI_CLANG、或调试期想看真实 panic）就关掉。
 *
 *   noap=1   不装反 ptrace kretprobe。
 *            反侦测是在 arch_ptrace 返回时把本模块的观察点从用户态读到的
 *            hwdebug_state 里摘掉。代价是每次 ptrace 调用都要过一遍我们的
 *            handler（perf/kprobe 上下文，有开销），而且它拦的是别人的
 *            ptrace —— 需要连自己工具一起调试时反而碍事。
 *
 * 默认都是 0（两项都开），保持既有行为不变。
 */
static unsigned int g_no_cfi = 0;
static unsigned int g_noap = 0;
module_param_named(no_cfi, g_no_cfi, uint, 0644);
module_param_named(noap, g_noap, uint, 0644);

/* ── 单实例锁 ──────────────────────────────────────────────────────────────
 * 病灶（2026-12-04 实测）：hide_by_default 把模块摘出 modules 链表后，内核
 * 自己的重名检查（add_unformed_module → find_module）也跟着失效，同名模块
 * 可以反复 insmod。每份实例各有一套 g_hwbp_handles、一个 proc_root_readdir
 * kprobe；后加载的那份在 init 里 remove_proc_subtree(g_node_key) 会把先加载
 * 那份的 proc 节点删掉，先者的 proc_entry 从此悬空，却仍在 kprobe 链上响应。
 * 实测证据：debugfs 挂载后 kprobe 表里 proc_root_readdir 有 3 条，设计上
 * 只有 rw / brk 各 1 条。
 *
 * 内核没有别的去重锚点：find_module 走链表、kallsyms 的模块符号也走链表，
 * 摘链后都查不到。所以只能自建：在 /proc 根放一个固定空文件当锁。
 *   - 加载时打得开 ⇒ 已有活着的实例 ⇒ -EBUSY
 *   - module_exit 里删锁；exit 只在 unhide + rmmod 成功时执行，所以
 *     「锁残留」等价于「旧实例还活着」
 *   - 确实需要强载时用 force=1（先删锁再接管）
 * 锁名同时进 readdir 过滤，ls /proc 看不到它。
 * ────────────────────────────────────────────────────────────────────────*/
#define GG_LOCK_NAME "gg_lk"
static struct proc_dir_entry *g_gg_lock;
static unsigned int g_force = 0;
module_param_named(force, g_force, uint, 0444);

static int gg_lock_open(struct inode *inode, struct file *file) { return 0; }
static ssize_t gg_lock_read(struct file *file, char __user *buf,
			    size_t n, loff_t *pos) { return 0; }
static ssize_t gg_lock_write(struct file *file, const char __user *buf,
			     size_t n, loff_t *pos) { return -EINVAL; }
static int gg_lock_release(struct inode *inode, struct file *file) { return 0; }

static const struct proc_ops gg_lock_pops = {
	.proc_open    = gg_lock_open,
	.proc_read    = gg_lock_read,
	.proc_write   = gg_lock_write,
	.proc_release = gg_lock_release,
};

/* 打得开 = 有活着的实例。filp_open 走 lookup，不经过 readdir，
 * 所以锁文件被 hide_procfs_dir 过滤掉也照样能命中。
 * ★filp_open 在本设备 GKI 内核上**没有导出**（insmod 报 Unknown symbol
 *   filp_open），只能走 rw_sym_lookup 动态解析；解析不到时锁退化为不生效，
 *   但模块功能不受影响。fput 是导出符号，可以直接调。 */
typedef struct file *(*gg_filp_open_fn)(const char *, int, umode_t);
static gg_filp_open_fn g_gg_filp_open;

static bool gg_instance_alive(void)
{
	struct file *f;

	if (!g_gg_filp_open)
		g_gg_filp_open = (gg_filp_open_fn)rw_sym_lookup("filp_open");
	if (!g_gg_filp_open)
		return false;

	f = g_gg_filp_open("/proc/" GG_LOCK_NAME, O_RDONLY, 0);
	if (IS_ERR(f))
		return false;
	fput(f);
	return true;
}

static int gg_lock_install(void)
{
	if (gg_instance_alive()) {
		if (!g_force) {
			pr_err("gg: another instance is running, "
			       "insmod with force=1 to override\n");
			return -EBUSY;
		}
		printk_debug(KERN_INFO "[brk-driver] force=1: take over lock\n");
		remove_proc_entry(GG_LOCK_NAME, NULL);
	}
	g_gg_lock = proc_create(GG_LOCK_NAME, S_IRUSR, NULL, &gg_lock_pops);
	if (!g_gg_lock) {
		printk_debug(KERN_INFO "[brk-driver] lock create failed\n");
		return -ENOMEM;
	}
	return 0;
}

static void gg_lock_uninstall(void)
{
	if (g_gg_lock) {
		proc_remove(g_gg_lock);
		g_gg_lock = NULL;
	}
}

static int hwBreakpointProc_dev_init(void) {
	int lock_ret;
	gg_hide_debugfs_kprobes();	/* 摘掉 debugfs kprobes 表，探针本体不受影响 */
	{
		char *src = g_nk_param[0] ? g_nk_param : g_proc_key_param;
		size_t klen = strnlen(src, sizeof(g_nk_param));
		if (klen < 16 || klen >= sizeof(g_node_key)) {
			pr_err("node key missing or too short: insmod with nk=<hex>\n");
			return -EINVAL;
		}
		memcpy(g_node_key, src, klen + 1);
		memzero_explicit(g_nk_param, sizeof(g_nk_param));
		memzero_explicit(g_proc_key_param, sizeof(g_proc_key_param));
	}

	/* ── 【AFEI 移植 · 步骤0】运行时 CFI 绕过（必须最先）────────────────────
	 * 本模块大量使用 perf_event 回调等函数指针，CFI 检查失败会 panic。
	 * 必须在任何可能触发间接调用的操作之前完成 patch。
	 * 顺序：先清 kprobe 黑名单（这样后面 rw_sym_lookup 才能探到敏感符号），
	 *       再 cfi_bypass（其内部 rw_sym_lookup 依赖 kprobe 路径）。
	 * ────────────────────────────────────────────────────────────────────*/
#ifdef CONFIG_ENABLE_CFI_BYPASS
	if (g_no_cfi) {
		printk_debug(KERN_INFO "[brk-driver] CFI bypass disabled by no_cfi=1\n");
	} else {
		disable_kprobe_blacklist();
		cfi_bypass();
	}
#endif

#ifdef CONFIG_KALLSYMS_LOOKUP_NAME
	if(!init_kallsyms_lookup()) {
		printk_debug(KERN_EMERG "init_kallsyms_lookup failed\n");
		return -EBADF;
	}
#endif

	/* 单实例锁：放在 CFI 绕过之后（register 路径本身不需要 CFI 保护），
	 * 早于任何 proc 节点创建 —— 抢不到锁就不留任何可见痕迹。 */
	lock_ret = gg_lock_install();
	if (lock_ret) {
		printk_debug(KERN_INFO "[brk-driver] lock install failed %d\n", lock_ret);
		return lock_ret;
	}

	/* ── 用户单步钩子（W/R 观察点 step-over 的「装回」端）──────────────────
	 * register_user_step_hook 不是 EXPORT_SYMBOL，只能 kallsyms 解析。
	 * 解析不到不算致命：W/R 命中会退到「只摘使能、不单步」，命中在这段
	 * 窗口里丢失（HK 侧 flags 会置 DEGRADED），但目标进程绝不会冻死。 */
	rw_register_user_step_hook =
		(void *)rw_sym_lookup("register_user_step_hook");
	rw_unregister_user_step_hook =
		(void *)rw_sym_lookup("unregister_user_step_hook");
	if (rw_register_user_step_hook && rw_unregister_user_step_hook) {
		memset(&g_user_step_hook, 0, sizeof(g_user_step_hook));
		g_user_step_hook.fn = hwbp_user_step_hook;
		rw_register_user_step_hook(&g_user_step_hook);
		g_step_hook_ok = 1;
	} else {
		printk_debug(KERN_INFO "hwbp: user step hook not found, W/R watchpoint degraded\n");
	}
	/* 句柄表是静态数组（g_hwbp_handles / g_hwbp_nhandle），锁由
	 * DEFINE_RAW_SPINLOCK 静态初始化，这里只需清零计数。 */
	g_hwbp_nhandle = 0;

#ifdef CONFIG_ANTI_PTRACE_DETECTION_MODE
	/* 反侦测：arch_ptrace 返回时从用户态 hwdebug_state 里摘掉本模块的
	 * 观察点地址，防止外部 ptrace 枚举到我们的硬件断点。句柄表已改成
	 * 静态数组 + raw spinlock，anti_ptrace_detection.h 同步适配。
	 * noap=1 可关：反侦测会拦别人的 ptrace，调试自己的工具时反而碍事。 */
	if (g_noap) {
		printk_debug(KERN_INFO "[brk-driver] anti-ptrace disabled by noap=1\n");
	} else {
		start_anti_ptrace_detection();
	}
#endif

	g_hwBreakpointProc_devp = x_kmalloc(sizeof(struct hwBreakpointProcDev), GFP_KERNEL);
	if (!g_hwBreakpointProc_devp) {
		/* 原来不判空直接 memset：OOM 时在 init 路径上 NULL 解引用 */
		printk_debug(KERN_INFO "[brk-driver] kmalloc devp failed\n");
		gg_lock_uninstall();
		return -ENOMEM;
	}
	memset(g_hwBreakpointProc_devp, 0, sizeof(struct hwBreakpointProcDev));

#ifdef CONFIG_USE_PROC_FILE_NODE
	/* ── 【根因修复·幂等注册】先清残留，再注册 ────────────────────────────
	 * 与 rw_driver.c 同款修复。病灶：带 CONFIG_HIDE_BY_DEFAULT 的模块
	 * 加载后会被 list_del_init 摘出模块链表，令 rmmod 永久失败、module_exit
	 * 永不执行 ⇒ /proc/<KEY> 残留 ⇒ 下次 proc_mkdir 撞名 WARN 且注册失败。
	 * 修复：注册前无条件 remove_proc_subtree(KEY, NULL) 摘掉任何同名残留。
	 * ────────────────────────────────────────────────────────────────────*/
	remove_proc_subtree(g_node_key, NULL);

	g_hwBreakpointProc_devp->proc_parent = proc_mkdir(g_node_key, NULL);
	if (g_hwBreakpointProc_devp->proc_parent) {
		g_hwBreakpointProc_devp->proc_entry = proc_create(g_node_key, S_IRUSR | S_IWUSR, g_hwBreakpointProc_devp->proc_parent, &hwBreakpointProc_proc_ops);
	} else {
		printk_debug(KERN_INFO "[brk-driver] proc_mkdir failed, fallback to /proc root\n");
		g_hwBreakpointProc_devp->proc_entry = proc_create(g_node_key, S_IRUSR | S_IWUSR, NULL, &hwBreakpointProc_proc_ops);
	}
	if (g_hwBreakpointProc_devp->proc_entry) {
		/* 锁名先入表：首次调用装 kprobe，第二次只追加名字。
		 * 锁文件必须在 ls /proc 里同样不可见，否则它自己就是新指纹。 */
		if (g_gg_lock)
			start_hide_procfs_dir(GG_LOCK_NAME);
		start_hide_procfs_dir(g_node_key);
	} else {
		printk_debug(KERN_INFO "[brk-driver] proc_create failed\n");
	}
#endif

#ifdef DEBUG_PRINTK
	printk_debug(KERN_EMERG "Hello, %s debug\n", g_node_key);
	//test1();
	//test2();
	//test3();
	//test4();
#else
	printk_debug(KERN_EMERG "Hello\n");
#endif

	/* ── 【对标 AFEI】收尾：默认隐身 ──────────────────────────────────── */
#ifdef CONFIG_USE_ANON_CHANNEL
	/* 只注入分发函数，不创建 fd —— fd 必须由用户态触发（见 OnCmdAnonGetFd）。
	 * release 回调同样必须注入：anon fd 的 release 是 anon_channel_release()，
	 * 不是本文件的 hwBreakpointProc_release()，不接就等于关 fd 不回收断点。 */
	anon_channel_set_dispatcher(AnonDispatchThunk);
	anon_channel_set_release(AnonReleaseThunk);
#endif

#ifdef CONFIG_HIDE_BY_DEFAULT
	hide_module_by_default();
#endif
	return 0;
}

static void hwBreakpointProc_dev_exit(void) {
	
#ifdef CONFIG_ANTI_PTRACE_DETECTION_MODE
	stop_anti_ptrace_detection();
#endif

	/* 先摘单步钩子再清断点：钩子一旦还在链上而句柄表已清空，
	 * 任何单步异常都会走到我们的空循环（无害但没必要）。 */
	if (g_step_hook_ok && rw_unregister_user_step_hook) {
		rw_unregister_user_step_hook(&g_user_step_hook);
		g_step_hook_ok = 0;
	}

	clean_hwbp();
	
#ifdef CONFIG_USE_PROC_FILE_NODE
	if(g_hwBreakpointProc_devp->proc_entry) {
		proc_remove(g_hwBreakpointProc_devp->proc_entry);
		g_hwBreakpointProc_devp->proc_entry = NULL;
	}
	
	if(g_hwBreakpointProc_devp->proc_parent) {
		proc_remove(g_hwBreakpointProc_devp->proc_parent);
		g_hwBreakpointProc_devp->proc_parent = NULL;
	}

	/* 【根因修复·对称清理】兜底按名字摘掉整棵子树，避免节点泄漏 */
	remove_proc_subtree(g_node_key, NULL);

	/* 删锁必须在 stop_hide 之前：锁名还在过滤表里时删，/proc 枚举才是连续的 */
	gg_lock_uninstall();

	stop_hide_procfs_dir();
#endif
	kfree(g_hwBreakpointProc_devp);
	printk_debug(KERN_EMERG "Goodbye\n");
}

/* 定义在本文件末尾（为了让「是否删掉、改链内核导出」这件事保持单点可见），
 * 这里先声明，供 init_module 初始化。 */
extern unsigned long __stack_chk_guard;

int __init init_module(void) {
	/* 本文件末尾自造的 __stack_chk_guard 默认全 0。模块每个函数的序言都拿它
	 * 当栈金丝雀，而 0 是可预测值：攻击者覆盖保存的金丝雀为 0 即可绕过检查，
	 * 等于栈保护形同虚设。这里换成随机值。
	 * 只有 init_module 自身的序言读到 0 —— 它是最先执行的函数，无法更早。
	 * 之所以保留这个符号、不删掉改用内核导出版本：本机没有目标内核树，
	 * 无法确认 __stack_chk_guard 是否 EXPORT_SYMBOL；若未导出，删掉会让
	 * insmod 直接报 Unknown symbol。实机确认 kallsyms 里有它之后再删。 */
	__stack_chk_guard = get_random_long();
	return hwBreakpointProc_dev_init();
}

void __exit cleanup_module(void) {
    hwBreakpointProc_dev_exit();
}

#ifndef CONFIG_MODULE_GUIDE_ENTRY
//Hook:__cfi_check_fn
unsigned char* __check_(unsigned char* result, void *ptr, void *diag)
{
	printk_debug(KERN_EMERG "my__cfi_check_fn!!!\n");
	return result;
}

//Hook:__cfi_check_fail
unsigned char * __check_fail_(unsigned char *result)
{
	printk_debug(KERN_EMERG "my__cfi_check_fail!!!\n");
	return result;
}
#endif

unsigned long __stack_chk_guard;

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Linux");
MODULE_DESCRIPTION("Linux default module");

