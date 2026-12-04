#ifndef _HIDE_DEBUGFS_KPROBES_H_
#define _HIDE_DEBUGFS_KPROBES_H_

#include "ver_control.h"

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/debugfs.h>

/* ── kprobe 表暴露的解法（2026-12-04）──────────────────────────────────────
 * 此前 check_stealth.sh 实测：挂载 debugfs 后
 * /sys/kernel/debug/kprobes/list 会列出本模块注册的探针
 * （proc_root_readdir、arch_ptrace）。这张表是 register_kprobe 必然
 * 入登记的，在探针参数层面藏不住 —— 但它的**唯一**暴露出口是 debugfs。
 *
 * 事实依据（本内核树核对）：
 *   kernel/kprobes.c: debugfs_kprobe_init() 用 debugfs_create_dir("kprobes",
 *   NULL) 建目录，内含 list / enabled / blacklist 三个查询文件，
 *   late_initcall 时建好 —— 目录树在内存里，与是否挂载无关。
 *
 * 解法：debugfs_lookup_and_remove("kprobes", NULL) 直接把整棵目录摘掉。
 *   - 该符号本内核导出（Module.symvers 有 CRC），无需 kallsyms 解析；
 *   - 不改任何内核 text、不需要 trampoline，无 CFI 面；
 *   - list/enabled/blacklist 只是查询与管理接口，不参与探针执行，
 *     摘掉后 kprobe 本体与 handler 功能完全不受影响；
 *   - 之后即使攻击者 mount -t debugfs，也看不到 kprobes 目录；
 *   - 幂等：第二个模块再调用时 lookup 返回 NULL，直接返回。
 * 两份拷贝（brk_driver / rw_driver）必须保持逐字一致（check_ko_shared 管辖）。
 * ──────────────────────────────────────────────────────────────────────*/
static void gg_hide_debugfs_kprobes(void)
{
	debugfs_lookup_and_remove("kprobes", NULL);
	printk_debug("[stealth] debugfs kprobes dir removed\n");
}

#endif /* _HIDE_DEBUGFS_KPROBES_H_ */
