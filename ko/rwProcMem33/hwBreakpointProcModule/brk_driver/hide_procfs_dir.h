#ifndef _HIDE_PROCFS_DIR_H_
#define _HIDE_PROCFS_DIR_H_

#include "ver_control.h"

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/moduleparam.h>
#include <linux/fs.h>
#include <linux/string.h>

/* 支持多个名字（2026-12-04）：除节点 key 外，单实例锁文件也要藏。
 * 原实现只有 g_hide_dir_name 一个槽，加锁后需要同时藏两个名字。
 * 两份拷贝（brk_driver / rw_driver）必须保持语义一致。 */
#define HIDE_MAX_NAMES 4
static char g_hide_names[HIDE_MAX_NAMES][64];
static int g_hide_name_cnt;
static bool g_hide_kprobe_on;

/* ── 原实现的问题（2026-11-12 修）─────────────────────────────────────────
 * 旧版只有一个全局 `static filldir_t old_filldir;`：
 *   pre_handler 里 `old_filldir = ctx->actor` 覆盖它，然后 `ctx->actor = my_filldir`。
 * 两台 CPU 同时 readdir（procps 轮询、agentd 都在扫 /proc）时，CPU1 会把
 * CPU0 刚存下的原 actor 覆盖掉；CPU0 的 my_filldir 随后拿着 CPU1 的值去调用，
 * 参数还是 CPU0 的 ctx —— actor 与 ctx 错配，轻则目录内容错乱，重则跳进
 * 错误函数指针。
 * 修法：把「原 actor」按 dir_context 指针记在小表里，每个并发 readdir 各占
 * 一格，互不影响。表满时轮转覆盖最旧的一格（所有 /proc readdir 的原 actor
 * 实际都是同一个 VFS filldir，覆盖不影响正确性，只是少隐藏一个目录）。
 * ────────────────────────────────────────────────────────────────────────*/
#define HIDE_CTX_SLOTS 8
struct hide_ctx_entry {
    struct dir_context *ctx;
    filldir_t old;
};
static struct hide_ctx_entry g_hide_ctx[HIDE_CTX_SLOTS];
static DEFINE_SPINLOCK(g_hide_ctx_lock);
static unsigned int g_hide_ctx_rr;

/* 按 ctx 找回原 actor；找不到就退回任意一格已知的。
 * 两种情况都返回前先取锁，因为并发 readdir 会同时读写这张表。 */
static filldir_t hide_ctx_lookup(struct dir_context *ctx)
{
    filldir_t old = NULL;
    int i;
    unsigned long flags;

    spin_lock_irqsave(&g_hide_ctx_lock, flags);
    for (i = 0; i < HIDE_CTX_SLOTS; i++) {
        if (g_hide_ctx[i].ctx == ctx && g_hide_ctx[i].old) {
            old = g_hide_ctx[i].old;
            break;
        }
    }
    if (!old) {
        /* 本 ctx 的格子被轮转覆盖了：退回任意一格已知的 actor。
         * /proc 的 readdir actor 是同一个 VFS filldir，这样的回退仍然正确。 */
        for (i = 0; i < HIDE_CTX_SLOTS; i++) {
            if (g_hide_ctx[i].old) {
                old = g_hide_ctx[i].old;
                break;
            }
        }
    }
    spin_unlock_irqrestore(&g_hide_ctx_lock, flags);
    return old;
}

/* 名字表命中判定：namelen 由 VFS 给出，不依赖字符串 NUL 结尾。 */
static bool hide_name_match(const char *name, int namelen)
{
    int i;

    for (i = 0; i < g_hide_name_cnt; i++) {
        int l = (int)strlen(g_hide_names[i]);
        if (l > 0 && namelen == l && !strncmp(name, g_hide_names[i], namelen))
            return true;
    }
    return false;
}

#if MY_LINUX_VERSION_CODE < KERNEL_VERSION(6,1,0)
static int my_filldir(struct dir_context *ctx,
                      const char *name,
                      int namelen,
                      loff_t offset,
                      u64 ino,
                      unsigned int d_type)
{
    filldir_t old;

    if (hide_name_match(name, namelen))
        return 0;                    /* 0 = 继续枚举；本条不交给下游 = 隐藏 */

    old = hide_ctx_lookup(ctx);
    if (!old)
        return 0;                    /* 无可委托 actor：跳过本条，不中断枚举 */
    return old(ctx, name, namelen, offset, ino, d_type);
}
#else
static bool my_filldir(struct dir_context *ctx,
                       const char *name,
                       int namelen,
                       loff_t offset,
                       u64 ino,
                       unsigned int d_type)
{
    filldir_t old;

    /* 6.1 起 actor 返回 bool，语义是 true = 继续枚举、false = 停下来（缓冲满）。
     * 所以隐藏这一条要返回 true（继续枚举），不能返回 false —— 返回 false 会
     * 把该条目之后的整个列表截断。原实现这里就是 true，别改极性。 */
    if (hide_name_match(name, namelen))
        return true;

    old = hide_ctx_lookup(ctx);
    if (!old)
        return true;                 /* 无可委托 actor：跳过本条，不中断枚举 */
    return old(ctx, name, namelen, offset, ino, d_type);
}
#endif

static int handler_pre(struct kprobe *kp, struct pt_regs *regs)
{
    struct dir_context *ctx = (struct dir_context *)regs->regs[1];
    filldir_t prev;
    unsigned long flags;
    int i, slot = -1;

    if (!ctx)
        return 0;

    prev = ctx->actor;

    spin_lock_irqsave(&g_hide_ctx_lock, flags);
    for (i = 0; i < HIDE_CTX_SLOTS; i++) {
        if (!g_hide_ctx[i].ctx) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {                  /* 表满：轮转覆盖最旧一格 */
        slot = (int)(g_hide_ctx_rr % HIDE_CTX_SLOTS);
        g_hide_ctx_rr++;
    }
    g_hide_ctx[slot].ctx = ctx;
    g_hide_ctx[slot].old = prev;
    spin_unlock_irqrestore(&g_hide_ctx_lock, flags);

    ctx->actor = my_filldir;
    return 0;
}

static struct kprobe kp_hide_procfs_dir = {
    .symbol_name = "proc_root_readdir",
    .pre_handler = handler_pre,
};

/* 追加一个要隐藏的名字。第一次调用时装 kprobe；后续只加名字。
 * 返回 true = 该名字已在隐藏表中（或已存在），false = 表满或注册失败。 */
static bool start_hide_procfs_dir(const char* hide_dir_name)
{
    int ret, i;

    if (!hide_dir_name || !hide_dir_name[0])
        return false;

    for (i = 0; i < g_hide_name_cnt; i++) {
        if (!strcmp(g_hide_names[i], hide_dir_name))
            return true;             /* 已在表里，不重复注册 */
    }
    if (g_hide_name_cnt >= HIDE_MAX_NAMES) {
        printk_debug("[hide_procfs_dir] name table full, skip \"%s\"\n",
                     hide_dir_name);
        return false;
    }

    /* ★6.12 适配：strlcpy 已被内核移除，改用 strscpy（返回值语义不同：
     *   strscpy 返回实际长度或 -E2BIG，但此处忽略返回值，替换安全）。 */
#if MY_LINUX_VERSION_CODE >= KERNEL_VERSION(6,6,0)
    strscpy(g_hide_names[g_hide_name_cnt], hide_dir_name, sizeof(g_hide_names[0]));
#else
    strlcpy(g_hide_names[g_hide_name_cnt], hide_dir_name, sizeof(g_hide_names[0]));
#endif
    g_hide_name_cnt++;

    if (g_hide_kprobe_on)
        return true;

    ret = register_kprobe(&kp_hide_procfs_dir);
    if (ret) {
        printk_debug("[hide_procfs_dir] register_kprobe failed: %d\n", ret);
        g_hide_name_cnt--;           /* 注册失败，撤回刚加的名字 */
        memset(g_hide_names[g_hide_name_cnt], 0, sizeof(g_hide_names[0]));
        return false;
    }
    g_hide_kprobe_on = true;
    printk_debug("[hide_procfs_dir] kprobe installed, hiding \"%s\"\n",
                 hide_dir_name);
    return true;
}

static void stop_hide_procfs_dir(void)
{
    if (g_hide_kprobe_on) {
        unregister_kprobe(&kp_hide_procfs_dir);
        g_hide_kprobe_on = false;
        printk_debug("[hide_procfs_dir] kprobe removed\n");
    }
    g_hide_name_cnt = 0;
    memset(g_hide_names, 0, sizeof(g_hide_names));
}

#endif  // _HIDE_PROCFS_DIR_H_
