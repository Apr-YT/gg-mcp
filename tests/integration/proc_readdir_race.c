/* proc_readdir_race.c — /proc readdir 并发正确性探针（2026-11-27）
 *
 * 目的：证明「hide_procfs_dir 用单个全局 old_filldir」在并发下会串 actor。
 *
 * 原理：arm64 设备上
 *   64 位进程 getdents64 → 内核 fs/readdir.c: filldir64
 *   32 位进程 legacy getdents → CONFIG_COMPAT 路径 → compat_filldir
 *     （写 32 位 compat_linux_dirent 布局；注意 getdents64 在两种 ABI 下都是
 *      filldir64，不能拿它做跨 ABI 对照）
 * 旧实现只有一个全局 old_filldir：两台 CPU 同时 readdir 时，32 位 ctx 可能被
 * 换成 filldir64，于是把 64 位 dirent 写进 32 位缓冲 —— 表现为 d_reclen/名字错乱。
 * 新实现按 ctx 查表，各用各的原 actor，不会串。
 *
 * 用法：
 *   proc_readdir_race <线程数> <每线程轮数> [mixed]
 *   以 32 位与 64 位两份二进制同时跑（两个进程），看两边是否都 0 错误。
 *   mixed：同一进程里一半线程走 legacy getdents、一半走 getdents64，
 *          把两种 actor 塞进同一条内核路径，逼出「actor 按进程串」的竞态。
 *
 * ⚠ 真机陷阱（2026-11-27 实测，Redmi myron / 6.12.69）：这台机器
 *   ro.product.cpu.abilist = arm64-v8a，是 64 位纯环境，32 位二进制由
 *   /system_ext/bin/tango_translator + 内核 tango32 模块翻译执行
 *   （/proc/<pid>/exe 指向 tango_translator，personality=0，不是 compat 任务）。
 *   此时 32 位那侧的 readdir 在内核里同样落到 filldir64，跟 64 位同族，
 *   **跨 actor 的竞态根本构造不出来**，两边都只能报 0 错误。想在真机上
 *   证伪这个缺陷，必须有一台真正带 AArch32 EL0 + CONFIG_COMPAT 的设备
 *   （abilist 含 armeabi-v7a，且 exe 就是 32 位 ELF 本身）。
 *
 * 输出：每线程汇总 + 全局 ERR；有错时打印第一处坏条目的 hexdump，退出码 1。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* bionic 只在部分 ABI 头里给 SYS_getdents；aarch64 根本没有 legacy getdents，
 * 用 __NR_getdents 兜底（arm32 = 141），64 位构建走不到该分支。 */
#if !defined(SYS_getdents) && defined(__NR_getdents)
#define SYS_getdents __NR_getdents
#endif

#define BUF_SZ 32768

/* 三种 dirent 布局（按写回的内核 actor 区分）：
 *   LAYOUT_C32  compat_linux_dirent（32 位进程 legacy getdents → compat_filldir）
 *   LAYOUT_D64  linux_dirent64     （getdents64 → filldir64，两种 ABI 都是）
 *   LAYOUT_N32  linux_dirent       （64 位进程 legacy getdents → filldir）
 * 混合模式下同一进程里同时跑两种布局的线程，用来逼出「actor 按进程串」的竞态。 */
#define LAYOUT_C32 0
#define LAYOUT_D64 1
#define LAYOUT_N32 2

static int g_err;
static long g_rounds;
static long g_entries;          /* 累计枚举到的条目数（用于证明不是空列表） */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static void report_bad(const unsigned char *buf, int n, int off)
{
    char hex[3 * 64 + 1];
    int i, len = 0;
    pthread_mutex_lock(&g_lock);
    if (g_err++ == 0) {
        for (i = 0; i < 64 && off + i < n; i++)
            len += snprintf(hex + len, sizeof(hex) - len, "%02x ", buf[off + i]);
        fprintf(stderr, "BAD entry off=%d: %s\n", off, hex);
    }
    pthread_mutex_unlock(&g_lock);
}

/* 校验一条目录项。返回下一条的偏移；-1 表示坏条目。 */
static int check_entry(const unsigned char *buf, int n, int off, int layout)
{
    unsigned short reclen;
    int reclen_off, name_off, minlen, i;

    switch (layout) {
    case LAYOUT_C32: reclen_off = 8;  name_off = 10; minlen = 10; break;
    case LAYOUT_N32: reclen_off = 16; name_off = 18; minlen = 18; break;
    default:         reclen_off = 16; name_off = 19; minlen = 19; break;
    }

    if (off + minlen > n) return -1;

    reclen = *(const unsigned short *)(buf + off + reclen_off);
    name_off += off;

    if (reclen < (unsigned)minlen || off + reclen > n) return -1;
    if (reclen % 4) return -1;

    /* 名字必须是可打印 ASCII 且 NUL 结尾在 reclen 内 */
    for (i = name_off; i < off + reclen; i++) {
        if (buf[i] == 0) break;
        if (buf[i] < 0x20 || buf[i] > 0x7e) return -1;
    }
    if (i >= off + reclen) return -1;   /* 没找到 NUL */
    return off + reclen;
}

static void *worker(void *arg)
{
    long rounds = g_rounds;
    unsigned char *buf;
    int layout = (int)(long)arg;
    int legacy = (layout != LAYOUT_D64);

    buf = malloc(BUF_SZ);
    if (!buf) return NULL;

    for (long r = 0; r < rounds; r++) {
        long got = 0;
        int fd = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) { report_bad(buf, 0, 0); break; }
        for (;;) {
            /* 32 位进程必须用 legacy getdents(2)：arm64 上它走 compat_getdents →
             * compat_filldir（写 32 位 compat_linux_dirent）。
             * getdents64 无论 32/64 位都走 filldir64（写 linux_dirent64），
             * 用它做「跨 ABI」对照是无效的（踩过一次）。 */
            long n;
#if defined(SYS_getdents)
            n = legacy ? syscall(SYS_getdents, fd, buf, BUF_SZ)
                       : syscall(SYS_getdents64, fd, buf, BUF_SZ);
#else
            (void)legacy;            /* aarch64 没有 legacy getdents，混合模式退化为单一布局 */
            n = syscall(SYS_getdents64, fd, buf, BUF_SZ);
#endif
            if (n < 0) { if (errno == EINTR) continue; report_bad(buf, 0, 0); break; }
            if (n == 0) break;
            int off = 0;
            while (off < n) {
                int next = check_entry(buf, (int)n, off, layout);
                if (next < 0) { report_bad(buf, (int)n, off); break; }
                off = next;
                got++;
            }
            if (off < 0 || off > n) break;
        }
        close(fd);
        /* 空/近空列表同样是错：hide_ctx_lookup 失败时 my_filldir 会跳过所有条目，
         * 探针若只看"条目合法性"会把空列表误判成 0 错误。 */
        if (got < 20) report_bad(buf, 0, 0);
        pthread_mutex_lock(&g_lock);
        g_entries += got;
        pthread_mutex_unlock(&g_lock);
    }
    free(buf);
    return NULL;
}

int main(int argc, char **argv)
{
    int nthreads = argc > 1 ? atoi(argv[1]) : 4;
    long rounds  = argc > 2 ? atol(argv[2]) : 500;
    int mixed    = (argc > 3 && !strcmp(argv[3], "mixed"));
    pthread_t th[64];
    int layouts[64];
    long t0 = now_ms();
    int i;

    g_rounds = rounds;
    if (nthreads < 1) nthreads = 1;
    if (nthreads > 64) nthreads = 64;

    for (i = 0; i < nthreads; i++) {
        if (mixed && (i & 1))
            layouts[i] = LAYOUT_D64;
        else if (mixed)
            layouts[i] = sizeof(void *) == 4 ? LAYOUT_C32 : LAYOUT_N32;
        else
            layouts[i] = sizeof(void *) == 4 ? LAYOUT_C32 : LAYOUT_D64;
    }

    if (mixed && sizeof(void *) != 4) {
        /* aarch64 没有 legacy getdents(2)，64 位进程只能走 filldir64，
         * 混合布局在 64 位构建里无意义：退化为单一布局。 */
        for (i = 0; i < nthreads; i++)
            layouts[i] = LAYOUT_D64;
        mixed = 0;
    }

    printf("probe: %s-bit, threads=%d rounds=%ld mode=%s\n",
           sizeof(void *) == 4 ? "32" : "64", nthreads, rounds,
           mixed ? "mixed(legacy+getdents64)" : "uniform");

    for (i = 0; i < nthreads; i++)
        pthread_create(&th[i], NULL, worker, (void *)(long)layouts[i]);
    for (i = 0; i < nthreads; i++)
        pthread_join(th[i], NULL);

    printf("entries/round=%.1f errors=%d\n",
           (double)g_entries / (double)((long)nthreads * rounds), g_err);
    printf("layout=%d-bit start=%ld end=%ld\n", (int)(sizeof(void *) * 8), t0, now_ms());
    return g_err ? 1 : 0;
}
