/* proc_readdir_race.c — /proc readdir 并发正确性探针（2026-11-27）
 *
 * 目的：证明「hide_procfs_dir 用单个全局 old_filldir」在并发下会串 actor。
 *
 * 原理：arm64 设备上
 *   64 位进程 getdents64 → 内核 fs/readdir.c: filldir64
 *   32 位进程 getdents64 → CONFIG_COMPAT 路径 → compat_filldir（写 32 位 linux_dirent 布局）
 * 旧实现只有一个全局 old_filldir：两台 CPU 同时 readdir 时，32 位 ctx 可能被
 * 换成 filldir64，于是把 64 位 dirent 写进 32 位缓冲 —— 表现为 d_reclen/名字错乱。
 * 新实现按 ctx 查表，各用各的原 actor，不会串。
 *
 * 用法：
 *   proc_readdir_race <线程数> <每线程轮数>
 *   以 32 位与 64 位两份二进制同时跑（两个进程），看两边是否都 0 错误。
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

#define BUF_SZ 32768

static int g_err;
static long g_rounds;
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

/* 校验一条目录项。layout32=1 按 32 位 linux_dirent 解析，否则按 linux_dirent64。
 * 返回下一条的偏移；-1 表示坏条目。 */
static int check_entry(const unsigned char *buf, int n, int off, int layout32)
{
    unsigned short reclen;
    int name_off, i;

    if (off + (layout32 ? 10 : 19) > n) return -1;

    reclen = layout32
        ? *(const unsigned short *)(buf + off + 8)
        : *(const unsigned short *)(buf + off + 16);
    name_off = layout32 ? off + 10 : off + 19;

    if (reclen < (unsigned)(layout32 ? 10 : 19) || off + reclen > n) return -1;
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
    int layout32 = (sizeof(void *) == 4);

    (void)arg;

    buf = malloc(BUF_SZ);
    if (!buf) return NULL;

    for (long r = 0; r < rounds; r++) {
        int fd = open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) { report_bad(buf, 0, 0); break; }
        for (;;) {
            long n = syscall(SYS_getdents64, fd, buf, BUF_SZ);
            if (n < 0) { if (errno == EINTR) continue; report_bad(buf, 0, 0); break; }
            if (n == 0) break;
            int off = 0;
            while (off < n) {
                int next = check_entry(buf, (int)n, off, layout32);
                if (next < 0) { report_bad(buf, (int)n, off); break; }
                off = next;
            }
            if (off < 0 || off > n) break;
        }
        close(fd);
    }
    free(buf);
    return NULL;
}

int main(int argc, char **argv)
{
    int nthreads = argc > 1 ? atoi(argv[1]) : 4;
    long rounds  = argc > 2 ? atol(argv[2]) : 500;
    pthread_t th[64];

    g_rounds = rounds;
    if (nthreads < 1) nthreads = 1;
    if (nthreads > 64) nthreads = 64;

    printf("probe: %s-bit, threads=%d rounds=%ld\n",
           sizeof(void *) == 4 ? "32" : "64", nthreads, rounds);

    for (int i = 0; i < nthreads; i++)
        pthread_create(&th[i], NULL, worker, NULL);
    for (int i = 0; i < nthreads; i++)
        pthread_join(th[i], NULL);

    printf("errors=%d\n", g_err);
    return g_err ? 1 : 0;
}
