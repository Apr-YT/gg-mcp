/* ko_layout_assert.h — 构建期强制校验：模块树的结构体布局必须等于设备真值
 *
 * 为什么需要它（2026-11-27 事故）：
 *   两个模块大量使用**编译期偏移**访问 task_struct / vm_area_struct 等结构体。
 *   只要构建树的 .config 与设备不一致，偏移就整体漂移，而内核不会报错 ——
 *   模块会静默读写错字段。本次事故是构建树被换成了 AOSP 默认 config，
 *   编出的 .ko 里 `task_struct.pid` 立即数是 0x648(1608)，设备真值是 0x708(1800)。
 *
 * 做法：把本头文件 include 进一个临时探针模块，用 `_Static_assert` 把设备 BTF
 *       (/sys/kernel/btf/vmlinux) 实测出来的偏移写死。任一项不等 → 编译期直接
 *       失败，构建脚本据此 `exit 1`（"不一致就拒绝构建"）。
 *
 * ⚠ 数值来源与刷新方式：
 *   - 来源：Redmi myron / 6.12.69-android16-6-4k 的 `/sys/kernel/btf/vmlinux`，
 *     用 `pahole -C task_struct dev.btf` 读出（见 HWBP_INVARIANTS.md §9.1）。
 *   - 换设备 / 换内核版本时：先用设备 BTF 取新值，改这里的数字，再跑一次构建。
 *     改完必须确认探针能过 —— 过不了说明构建树 config 又漂了。
 *
 * 注意：断言消息里的字段名是字符串字面量拼接，编译失败时看 GCC/clang 的
 *      "static assertion failed" 输出即可定位是哪一个字段。
 */
#ifndef GG_KO_LAYOUT_ASSERT_H
#define GG_KO_LAYOUT_ASSERT_H

#include <linux/sched.h>
#include <linux/mm.h>

#define GG_LAYOUT_ASSERT(name, expr, want)                                  \
	_Static_assert((unsigned long)(expr) == (unsigned long)(want),      \
	               "GG_LAYOUT mismatch: " name                          \
	               " != 设备真值；构建树 .config 与设备不一致，拒绝构建")

/* 16 项：task_struct 12 项 + vm_area_struct 4 项（与设备 BTF 真值一一对应） */
GG_LAYOUT_ASSERT("sizeof(struct task_struct)", sizeof(struct task_struct), 5184UL);
GG_LAYOUT_ASSERT("task_struct.pid",            offsetof(struct task_struct, pid),            1800UL);
GG_LAYOUT_ASSERT("task_struct.tgid",           offsetof(struct task_struct, tgid),           1804UL);
GG_LAYOUT_ASSERT("task_struct.tasks",          offsetof(struct task_struct, tasks),          1592UL);
GG_LAYOUT_ASSERT("task_struct.mm",             offsetof(struct task_struct, mm),             1672UL);
GG_LAYOUT_ASSERT("task_struct.real_cred",      offsetof(struct task_struct, real_cred),      2296UL);
GG_LAYOUT_ASSERT("task_struct.cred",           offsetof(struct task_struct, cred),           2304UL);
GG_LAYOUT_ASSERT("task_struct.comm",           offsetof(struct task_struct, comm),           2320UL);
GG_LAYOUT_ASSERT("task_struct.group_leader",   offsetof(struct task_struct, group_leader),   1864UL);
GG_LAYOUT_ASSERT("task_struct.thread_node",    offsetof(struct task_struct, thread_node),    1976UL);
GG_LAYOUT_ASSERT("task_struct.thread",         offsetof(struct task_struct, thread),         3488UL);
GG_LAYOUT_ASSERT("task_struct.sched_class",    offsetof(struct task_struct, sched_class),    1048UL);

/* ── vm_area_struct（2026-12-03 新增）─────────────────────────────────────
 * 病根：proc_maps.h 的 get_vm_file() 不用编译期偏移，而是在 -80..+80 之间
 * 运行时扫一个"修正量"猜 vm_file 位置。猜错时它返回一个野指针，d_path() 立刻
 * oops —— 实测三次整机重启（设备 CapEff=0，无法从用户态读 /proc/<pid>/maps
 * 交叉验证，只能靠这里钉死）。
 *
 * 真值来源：myron 设备 /sys/kernel/btf/vmlinux，pahole -C vm_area_struct：
 *     vm_start 0 / vm_end 8 / vm_mm 16 / vm_page_prot 24 / vm_flags 32
 *     vm_pgoff 80 / vm_file 88 / sizeof 256，且**没有 vm_next**（6.12 已改
 *     maple tree，只有 mm_mt）。
 * 断言通过后即可让 get_vm_file() 直接用编译期偏移，不再探测。 */
GG_LAYOUT_ASSERT("sizeof(struct vm_area_struct)",
                 sizeof(struct vm_area_struct), 256UL);
GG_LAYOUT_ASSERT("vm_area_struct.vm_mm",
                 offsetof(struct vm_area_struct, vm_mm), 16UL);
GG_LAYOUT_ASSERT("vm_area_struct.vm_pgoff",
                 offsetof(struct vm_area_struct, vm_pgoff), 80UL);
GG_LAYOUT_ASSERT("vm_area_struct.vm_file",
                 offsetof(struct vm_area_struct, vm_file), 88UL);

#endif /* GG_KO_LAYOUT_ASSERT_H */
