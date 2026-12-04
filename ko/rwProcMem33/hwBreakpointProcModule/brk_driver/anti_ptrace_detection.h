#ifndef _ANTI_PTRACE_DETECTION_H_
#define _ANTI_PTRACE_DETECTION_H_
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/hw_breakpoint.h>
#include <linux/kprobes.h>
#include <linux/uaccess.h>

#define PTRACE_GETREGSET   0x4204
#define NT_ARM_HW_BREAK	0x402		/* ARM hardware breakpoint registers */
#define NT_ARM_HW_WATCH	0x403		/* ARM hardware watchpoint registers */

struct hook_ptrace_data {
    struct iovec iov;
};

/*
 * 反侦测原理：反作弊用 PTRACE_GETREGSET(NT_ARM_HW_WATCH/BREAK) 读自己的
 * 调试寄存器，能看到我们下的观察点。这里在 arch_ptrace 返回时把属于
 * 本模块句柄的 bp_addr 从回给用户态的 hwdebug_state 里摘掉。
 *
 * 2026-12-03 重写：原版依赖 cvector + struct mutex，而当前模块早把句柄表
 * 改成静态数组 g_hwbp_handles[] + g_hwbp_lock（raw spinlock）——
 * cvector 已不存在，照原样调用会解引用空指针。这里直接读静态数组。
 * 锁用 raw spinlock irqsave：kretprobe handler 可能跑在原子上下文，
 * mutex_lock 会睡眠。
 */
static bool is_my_hwbp_handle_addr(size_t addr)
{
	int i;
	unsigned long flags;
	bool found = false;

	if (!addr)
		return false;

	raw_spin_lock_irqsave(&g_hwbp_lock, flags);
	for (i = 0; i < g_hwbp_nhandle; i++) {
		if (g_hwbp_handles[i].original_attr.bp_addr == addr) {
			found = true;
			break;
		}
	}
	raw_spin_unlock_irqrestore(&g_hwbp_lock, flags);
	return found;
}

static int entry_ptrace_handler(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	long request = regs->regs[1];
	unsigned long addr = (unsigned long)regs->regs[2];
	struct hook_ptrace_data *data = (struct hook_ptrace_data *)ri->data;

	data->iov.iov_base = 0;
	data->iov.iov_len = 0;
	if (request == PTRACE_GETREGSET &&
	    (addr == NT_ARM_HW_WATCH || addr == NT_ARM_HW_BREAK)) {
		unsigned long iov_user_ptr = regs->regs[3];
		if (!iov_user_ptr)
			return 0;
		if (x_copy_from_user(&data->iov,
				     (struct iovec __user *)iov_user_ptr,
				     sizeof(struct iovec)) != 0) {
			data->iov.iov_base = 0;
			data->iov.iov_len = 0;
		}
	}
	return 0;
}

static int ret_ptrace_handler(struct kretprobe_instance *ri, struct pt_regs *regs)
{
	struct hook_ptrace_data *data = (struct hook_ptrace_data *)ri->data;
	struct user_hwdebug_state old_hw_state;
	struct user_hwdebug_state new_hw_state;
	size_t copy_size;
	int i, y = 0;

	if (!data->iov.iov_base || !data->iov.iov_len)
		return 0;
	if (!access_ok((void __user *)data->iov.iov_base, data->iov.iov_len))
		return 0;

	copy_size = min_t(size_t, data->iov.iov_len, sizeof(old_hw_state));
	if (copy_size < sizeof(old_hw_state))
		return 0;
	if (x_copy_from_user(&old_hw_state,
			     (void __user *)data->iov.iov_base, copy_size) != 0)
		return 0;

	memcpy(&new_hw_state, &old_hw_state, sizeof(new_hw_state));
	memset(new_hw_state.dbg_regs, 0, sizeof(new_hw_state.dbg_regs));
	for (i = 0; i < ARRAY_SIZE(old_hw_state.dbg_regs); i++) {
		if (!is_my_hwbp_handle_addr(old_hw_state.dbg_regs[i].addr))
			memcpy(&new_hw_state.dbg_regs[y++],
			       &old_hw_state.dbg_regs[i],
			       sizeof(old_hw_state.dbg_regs[i]));
	}

	if (x_copy_to_user((void __user *)data->iov.iov_base,
			   &new_hw_state, copy_size) != 0)
		return 0;
	return 0;
}

static struct kretprobe kretp_ptrace = {
	.kp.symbol_name    = "arch_ptrace",
	.data_size         = sizeof(struct hook_ptrace_data),
	.entry_handler     = entry_ptrace_handler,
	.handler           = ret_ptrace_handler,
	.maxactive         = 20,
};

static bool anti_ptrace_started;

static bool start_anti_ptrace_detection(void)
{
	int ret;

	if (anti_ptrace_started)
		return true;
	ret = register_kretprobe(&kretp_ptrace);
	if (ret < 0) {
		printk_debug("hwbp: anti-ptrace kretprobe failed: %d\n", ret);
		return false;
	}
	anti_ptrace_started = true;
	printk_debug("hwbp: anti-ptrace armed on %s\n", kretp_ptrace.kp.symbol_name);
	return true;
}

static void stop_anti_ptrace_detection(void)
{
	if (!anti_ptrace_started)
		return;
	unregister_kretprobe(&kretp_ptrace);
	anti_ptrace_started = false;
}

#endif
