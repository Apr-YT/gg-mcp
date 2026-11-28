#ifndef ANON_CHANNEL_H_
#define ANON_CHANNEL_H_
/* ============================================================================
 * anon_channel.h —— 匿名 inode 通信通道（AFEI same/paradise 同款移植）
 *
 * 【2026-10-23 从 rwProcMem33 模块复制】两者 DispatchCommand(hdr, buf) 签名与
 * 33 字节请求头完全一致，所以实现可以逐字复用。分开各持一份的原因：
 * 模块各自独立编译、static 符号不共享；改一份时另一份要同步（改动点很少）。
 *
 * ── 来源与依据 ────────────────────────────────────────────────────────────
 * 逆向样本：阿飞2.01 / assets/same-sdk36-6.12.ko
 *   same_anon_fops     @ .rodata+0xfc0（file_operations 表）
 *   same_anon_open     @ .text+0x00f8
 *   same_anon_ioctl    @ .text+0x0254   ← 真正的命令分发入口
 *   same_anon_release  @ .text+0x0490
 *   same_install_fd    @ .text+0x0038   ← 把 fd 装进目标进程
 *   same_install_fd_tw_func @ .text+0x0664（task_work 回调）
 *   same_get_file_private   @ .text+0x0004
 *   外部依赖：anon_inode_getfile（内核导出）、task_work_add（内核导出）
 *
 * ── AFEI 原始实现（反汇编还原）────────────────────────────────────────────
 *   same_anon_open(filp):
 *       ctx = kmalloc(0xCC0, GFP_KERNEL)          // 0xCC0 = 3264 字节会话上下文
 *       ctx->... = kzalloc(4, ...)                 // 首字段是个 4 字节小对象
 *       filp->private_data = ctx
 *       return 0                                    // 失败返回 -ENOMEM(-12)
 *
 *   same_anon_ioctl(filp, cmd, arg):
 *       取 filp->private_data 作为 ctx
 *       按 cmd 分发到各个 do_* 服务例程
 *       （对应符号：do_read_physical_memory / do_write_physical_memory /
 *         do_find_process / do_hide_process / do_list_processes /
 *         do_get_module_base / do_is_process_alive / do_config_gyro_hook …）
 *
 *   same_install_fd(pid):
 *       fd = find unused fd 区域（AFEI 日志 "failed to get unused fd"）
 *       file = anon_inode_getfile("same", &same_anon_fops, NULL, O_RDWR)
 *              （O_RDWR=2，即 mov w3,#2 后 movk #8,lsl16 → 0x80002）
 *       same_anon_open(file)                        // 手工初始化上下文
 *       task_work_add(target_task, tw, TWA_RESUME)   // 让目标进程自己收 fd
 *       日志 "same_install_fd: failed to create anon inode file"
 *            "same_install_fd: failed to write fd to user space, closing fd"
 *
 * ── 为什么匿名 inode 比 /proc 节点隐蔽 ─────────────────────────────────────
 *   1) 不创建任何 /proc 或 /sys 目录项 ⇒ 遍历 /proc 查不到痕迹。
 *   2) 匿名 inode 的 fd 在 /proc/<pid>/fd/N 里显示为
 *      "anon_inode:same"，看起来像 epoll/eventfd 之类常见内核对象。
 *   3) 权限完全由驱动自己控制，不经过 procfs 的 VFS 权限检查。
 *   4) 所有命令走 ioctl（不是 read），语义上是"设备控制"，
 *      与 AFEI 在 rwProcMem 里看到的 read(33+size) 完全不同形态。
 *
 * ── 移植差异 ──────────────────────────────────────────────────────────────
 *   ★本移植**不替换**你现有 /proc 通道，而是**并存**：
 *     由 ver_control.h 的 CONFIG_USE_ANON_CHANNEL 控制是否启用。
 *     两者共用同一套 DispatchCommand 语义，命令码一致 ⇒ 用户态无感。
 *   ★上下文结构体只保留本模块实际需要的字段（AFEI 的 0xCC0 里有很多
 *     gyro/ptebp 等本模块没有的东西），大小按需裁剪，不盲目照抄。
 *   ★fd 交付：AFEI 是"驱动主动往目标进程塞 fd"；
 *     本移植提供**两种**模式：
 *       (a) 驱动主动塞（同 AFEI，需 task_work_add）
 *       (b) 把自己进程 open 到的 fd 交给用户态自己 dup（更简单、更安全）
 *     默认走 (b)，因为你的调用方式本来就是"自己进程开 fd 再 read/ioctl"。
 * ==========================================================================*/

#include "ver_control.h"

#ifdef CONFIG_USE_ANON_CHANNEL

#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/anon_inodes.h>
#include <linux/slab.h>
#include <linux/uaccess.h>

#include "api_proxy.h"
#include "rw_symbol_lookup.h"

/* 与 /proc 通道共用的命令头（保持二进制兼容，用户态无需区分两条通道）*/
#pragma pack(push,1)
struct anon_ioctl_request {
	char     cmd;
	uint64_t param1;
	uint64_t param2;
	uint64_t param3;
	uint64_t buf_size;
};
#pragma pack(pop)

/* 匿名通道会话上下文（按需裁剪，不做 AFEI 的 0xCC0 全量拷贝）*/
struct anon_channel_ctx {
	u32 magic;              /* 用于私有数据校验，防止 fd 混用 */
	void *priv;             /* 对应 AFEI 的 4 字节小对象 */
};

/* ★模块专属 magic（2026-11-28）：本模块用 "NOVA"，内存模块仍是 "AFEI"。
 *
 * ★先说清它**挡不住什么**（这一条容易读错）：magic 挡不住「命令发到别的模块的
 *   匿名 fd」这一类。ctx 由 fd 的属主模块自己创建、自己校验自己的 magic ——
 *   一个内存模块的 fd 里存的必然是内存模块的 magic，断点模块的 cmd=3 发过去
 *   在 magic 这一步必然通过，然后被内存模块按它自己的命令表当成
 *   READ_PROCESS_MEMORY 执行（这正是 commit 24a0cfd 修的那个 -EFAULT）。
 *   那类 bug 的防护在用户态：agentd 的 rwproc_call_ex 按 fd 号分流 mem/bp，
 *   而不是另开一个"取哪个匿名 fd"的变量（见 agentd/driver.c 的注释）。
 *
 * ★它实际挡的是**外来 anon fd**：别的模块或内核对象造出来的匿名 inode 文件
 *   被误送进本 fops 时，private_data 布局与 anon_channel_ctx 不符，在 magic
 *   这一步就 -EINVAL，不会把未知结构当 ctx 解引用。属纵深防御，不是上面那类
 *   bug 的修复。
 *
 * ★内存模块那份拷贝保持 "AFEI" 不动：它已上机在跑，改它要连带重编重部署，
 *   而两者不等就够了。★本文件与内存模块的同名文件自此**有意分叉**（magic、
 *   owner 传递、release 回调），同步改动要人工对齐，不能再整体覆盖。 */
#define ANON_CHANNEL_MAGIC 0x4E4F5641u   /* "NOVA"（断点模块专属） */

/* release 回调：由调用模块注入，用来回收「装在这条通道上」的资源。
 * 参数是发起 close 的那个 file —— 与 INST 时记下的 owner 是同一个指针。
 * 注入后 anon_channel_release() 会先回调它、再释放 ctx。 */
typedef void (*anon_release_fn)(void *owner);
static anon_release_fn g_anon_release;

/* --------------------------------------------------------------------------
 * open：分配会话上下文
 * 对应 AFEI same_anon_open @0xf8
 * ------------------------------------------------------------------------*/
static int anon_channel_open(struct inode *inode, struct file *filp)
{
	struct anon_channel_ctx *ctx;

	(void)inode;

	ctx = x_kmalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return -ENOMEM;

	ctx->magic = ANON_CHANNEL_MAGIC;
	ctx->priv  = x_kmalloc(4, GFP_KERNEL);
	if (!ctx->priv) {
		kfree(ctx);
		return -ENOMEM;      /* AFEI 此处也是返回 -12 */
	}

	filp->private_data = ctx;
	return 0;
}

/* --------------------------------------------------------------------------
 * release：先让模块回收通道上的资源，再释放会话上下文
 * 对应 AFEI same_anon_release @0x490
 *
 * ★顺序不可颠倒：回收逻辑拿 filp 当归属键（clean_hwbp_owner(filp)），
 *   而 ctx 被 kfree 之后 filp->private_data 已经悬空。
 * ★这条回调是「关 fd 即回收断点」的唯一实现点 —— anon fd 的 release 是本
 *   函数，不是 hwBreakpointProc_release()，不回调就等于断点泄漏到卸载模块。
 * ------------------------------------------------------------------------*/
static int anon_channel_release(struct inode *inode, struct file *filp)
{
	struct anon_channel_ctx *ctx = filp->private_data;

	(void)inode;

	if (g_anon_release)
		g_anon_release(filp);

	if (ctx) {
		if (ctx->priv)
			kfree(ctx->priv);
		kfree(ctx);
		filp->private_data = NULL;
	}
	return 0;
}

/* --------------------------------------------------------------------------
 * ioctl：命令分发
 * 对应 AFEI same_anon_ioctl @0x254
 *
 * ★这里刻意**不**实现具体业务，只做分发转接 ——
 *   实际业务由 hwBreakpointProc_module.c 的 DispatchCommand 处理，
 *   保证 /proc 通道与匿名通道走同一套命令实现，不重复代码。
 *   由 anon_channel_set_dispatcher() 在 init 时注入。
 *
 * ★owner 参数（2026-11-28）：传发起本次 ioctl 的 filp，**不再是 NULL**。
 *   每条通道由 anon_channel_install_fd() 各自 anon_inode_getfile() 造出来，
 *   所以 filp 天然「每条通道唯一」，不是通配句柄：两个客户端各开一个 fd，
 *   各自装的断点互不可见（CLEAR_HIT_BUF / SET_HOOK_PC 的越权判断靠它）。
 *   传 NULL 会把 2026-11-27 收紧的归属隔离重新放开，务必不要回退。
 *
 * ★size 参数（2026-11-28）：就是 ioctl 的 cmd，用户态传「本次请求可用的缓冲区
 *   总长度」（含 33 字节头）。/proc 路径的 read(fd, buf, size) 也是这个语义，
 *   分发层用它做 `buf_size > size - sizeof(req)` 的回绕安全比较，与 proc 路径
 *   同一条判据。之前这里只传 sizeof(req)，第二条比较永远不成立 —— 通道一换
 *   就少一道闸门，别退回固定 33。
 * ------------------------------------------------------------------------*/
typedef long (*anon_dispatch_fn)(struct anon_ioctl_request *req,
                                 char __user *buf, void *owner, size_t size);

static anon_dispatch_fn g_anon_dispatcher;

static void anon_channel_set_dispatcher(anon_dispatch_fn fn)
{
	g_anon_dispatcher = fn;
}

static void anon_channel_set_release(anon_release_fn fn)
{
	g_anon_release = fn;
}

static long anon_channel_ioctl(struct file *filp, unsigned int cmd,
                               unsigned long arg)
{
	struct anon_channel_ctx *ctx = filp->private_data;
	struct anon_ioctl_request req;
	char __user *ubuf;

	/* 私有数据校验：防止别的匿名 inode fd 误进这里 */
	if (!ctx || ctx->magic != ANON_CHANNEL_MAGIC)
		return -EINVAL;

	/*
	 * 约定：cmd 传入本次请求可用的缓冲区总长度（>= 请求头），arg 是用户态
	 * 缓冲区基址。用户态布局 = [struct anon_ioctl_request][payload...]
	 * （与 /proc 通道的 read(fd, buf, size) 完全一致，便于复用）。
	 */
	if (cmd < sizeof(req))
		return -EINVAL;

	ubuf = (char __user *)arg;
	if (!ubuf)
		return -EINVAL;

	if (x_copy_from_user(&req, ubuf, sizeof(req)))
		return -EFAULT;

	if (!g_anon_dispatcher)
		return -ENOSYS;

	/* filp 就是这条通道的身份：INST 时记成 owner_file，release 时拿它回收。 */
	return g_anon_dispatcher(&req, ubuf + sizeof(req), filp, (size_t)cmd);
}

/* 对应 AFEI same_anon_fops @.rodata+0xfc0 */
static const struct file_operations anon_channel_fops = {
	.owner          = THIS_MODULE,
	.open           = anon_channel_open,
	.release        = anon_channel_release,
	.unlocked_ioctl = anon_channel_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl   = anon_channel_ioctl,
#endif
};

/* --------------------------------------------------------------------------
 * anon_channel_install_fd —— 在【当前进程】上下文里装一个匿名通道 fd
 *
 * ★★ 2026-10-10 真机实测纠正（重要设计缺陷修复）：
 *   原实现在驱动 init() 里调本函数，fd 会装进 **insmod 进程**的 fd 表。
 *   insmod 执行完 init_module 立刻退出 ⇒ 该 fd 随进程回收，
 *   通道当场消失。真机验证：全系统扫 `/proc/<pid>/fd` 找不到任何
 *   `anon_inode:rwproc`。
 *
 *   正解：`fd_install()` 装的是**发起该系统调用的进程**的 fd 表。
 *   因此本函数只能在"用户态主动触发的路径"里调用 ——
 *   即由用户态 ioctl 进来，这样 fd 落在用户态自己的进程里。
 *   见 rwProcMem_module.c 里 CMD_ANON_GET_FD 的处理。
 *
 *   本函数只管"造 file + 装 fd"，不作业务判断，供上层复用。
 * ------------------------------------------------------------------------*/
static int anon_channel_install_fd(void)
{
	struct file *file;
	int fd;

	fd = get_unused_fd_flags(O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printk_debug(KERN_INFO "[rwanon] failed to get unused fd\n");
		return fd;
	}

	/*
	 * anon_inode_getfile(name, fops, priv, flags)
	 * AFEI 用的名字是 "same"，这里用 "rwproc" —— 会显示在
	 * /proc/<pid>/fd/N -> anon_inode:rwproc，看起来像内核对象。
	 */
	/* 名字会显示成 /proc/<pid>/fd/N -> anon_inode:<name>。
	 * "[eventpoll]"：内核里 epoll 的匿名 inode 名就是这个，readlink 出来
	 * 与真实 epoll fd 逐字符一致（方括号是内核命名习惯，别去掉）。
	 * 之前用 "dmabuf" 是站不住的伪装——真正的 dma-buf fd 来自
	 * /dev/dma_heap 或 /dev/kgsl，readlink 是设备路径，永远不会是
	 * anon_inode:dmabuf，名字比对一扫就露馅（详见内存模块 anon_channel.h
	 * 2026-10-24 的修正说明）。★只骗过名字比对，行为探测仍会暴露。 */
	file = anon_inode_getfile("[eventpoll]", &anon_channel_fops, NULL, O_RDWR);
	if (IS_ERR(file)) {
		put_unused_fd(fd);
		printk_debug(KERN_INFO "[rwanon] failed to create anon inode file\n");
		return PTR_ERR(file);
	}

	/* 手动走一遍 open 初始化上下文（同 AFEI 手工调 same_anon_open）*/
	{
		int r = anon_channel_open(file_inode(file), file);
		if (r) {
			fput(file);
			put_unused_fd(fd);
			return r;
		}
	}

	fd_install(fd, file);
	printk_debug(KERN_INFO "[rwanon] fd installed: %d\n", fd);
	return fd;
}

static void anon_channel_destroy(void)
{
	/* 匿名 fd 归属用户进程，随其 close/退出自动 release，这里无需清理。
	 * 若曾在 init 里误装过 fd，那属于 bug，已在上面说明并移除。 */
	printk_debug(KERN_INFO "[rwanon] anon channel destroyed\n");
}

#endif /* CONFIG_USE_ANON_CHANNEL */
#endif /* ANON_CHANNEL_H_ */
