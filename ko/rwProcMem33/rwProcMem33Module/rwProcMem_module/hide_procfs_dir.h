#ifndef _HIDE_PROCFS_DIR_H_
#define _HIDE_PROCFS_DIR_H_

#include "ver_control.h"

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/moduleparam.h>
#include <linux/fs.h>
#include <linux/string.h>

static char g_hide_dir_name[256] = {0};

/* ── 原实现的问题（2026-11-12 修；2026-11-27 从断点模块逐字移植到本模块）─────
 * 旧版只有一个全局 `static filldir_t old_filldir;`：
 *   pre_handler 里 `old_filldir = ctx->actor` 覆盖它，然后 `ctx->actor = my_filldir`。
 * 两台 CPU 同时 readdir（procps 轮询、agentd 都在扫 /proc）时，CPU1 会把
 * CPU0 刚存下的原 actor 覆盖掉；CPU0 的 my_filldir 随后拿着 CPU1 的值去调用，
 * 参数还是 CPU0 的 ctx —— actor 与 ctx 错配，轻则目录内容错乱，重则跳进
 * 错误函数指针。
 * 修法：把「原 actor」按 dir_context 指针记在小表里，每个并发 readdir 各占
 * 一格，互不影响。表满时轮转覆盖最旧的一格。
 *
 * ★移植说明（2026-11-27）：本段与
 *   hwBreakpointProcModule/hwBreakpointProc_module/hide_procfs_dir.h 逐字一致，
 *   只保留本模块原有的 start/stop 注释差异；不要在这里单独改语义。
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
         * 只有在同一时刻超过 HIDE_CTX_SLOTS 个 readdir 并发、且本 ctx 恰好被
         * 轮转掉时才会走到这里；代价是这一次枚举不隐藏目录，但不会截断列表。
         * 注意 actor 类别差异：6.12 里 filldir(32 位 getdents)、compat_filldir、
         * filldir64 原型同为 filldir_t，但写回的 dirent 布局不同；32 位进程与
         * 64 位进程交叉并发时，这个回退可能拿到异类 actor。属于已知残余风险，
         * 移植时保持与断点模块一致，未另做类别标记。 */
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

#if MY_LINUX_VERSION_CODE < KERNEL_VERSION(6,1,0)
static int my_filldir(struct dir_context *ctx,
                      const char *name,
                      int namelen,
                      loff_t offset,
                      u64 ino,
                      unsigned int d_type)
{
    filldir_t old;

    if (namelen == strlen(g_hide_dir_name) &&
        !strncmp(name, g_hide_dir_name, namelen))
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
    if (namelen == strlen(g_hide_dir_name) &&
        !strncmp(name, g_hide_dir_name, namelen))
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

static bool start_hide_procfs_dir(const char* hide_dir_name)
{
	//这里原理上可以换成SKRoot的汇编写法。避免kprobe。
    int ret;
    /*【本地新增·6.12 适配】strlcpy -> strscpy
     * 依据 2026-08-18 日志（L350）：6.10+ 内核移除了 strlcpy。
     * strscpy 是内核自带的安全拷贝（include/linux/string.h），
     * 会强制检查并保证 NUL 结尾，语义与 strlcpy 一致。
     *
     * ⚠ strscpy 是**函数**，签名 ssize_t strscpy(char *, const char *, size_t)，
     *   三个参数缺一不可。这里原先写着「内核 strscpy 宏用 sizeof(dst)」并只传两参 ——
     *   那个说法是错的，6.12 上照样编译失败（too few arguments）。
     *   hwBreakpointProc_module 的同一份文件一直是三参，两边不一致正好说明这点。
     */
    strscpy(g_hide_dir_name, hide_dir_name, sizeof(g_hide_dir_name));
    ret = register_kprobe(&kp_hide_procfs_dir);
    if (ret) {
        printk_debug("[hide_procfs_dir] register_kprobe failed: %d\n", ret);
        return false;
    }
    printk_debug("[hide_procfs_dir] kprobe installed, hiding \"%s\"\n", g_hide_dir_name);
    return true;
}

static void stop_hide_procfs_dir(void)
{
    unregister_kprobe(&kp_hide_procfs_dir);
    printk_debug("[hide_procfs_dir] kprobe removed\n");
}

#endif  // _HIDE_PROCFS_DIR_H_
