/* hwbp_smoke.c — hwBreakpointProc_module 的 /proc 节点裸请求冒烟测试
 *
 * 为什么不用 agentd：agentd/driver.h 只定义到 RWBP_CMD_15，CMD_CLEAR_HIT_BUF(16)
 * 与 SET_HOOK_PC(11) 在 agentd 里既无常量也无调用点；伪造 cookie、超大 buf_size、
 * 双 fd 归属、并发 readdir 这些断言也必须直发节点才能覆盖。所以这里直接按
 * `struct ioctl_request` 的 33 字节头 + 数据区，用 read() 发命令。
 *
 * 对应 HWBP_INVARIANTS.md §7 的 8 步：
 *   1 modinfo/-g0       → 不能用用户态验证，见 §7 与本文件无关（构建期检查）
 *   2 GET_NUM_BRPS      → T02  3 伪造 cookie → -EINVAL → T05
 *   4 重复 CLOSE        → T06  5 主链路 OPEN→INST→COUNT→DETAIL→CLEAR→UNINST → T04/T09/T12
 *   6 双 fd 归属        → T10  7 hook_pc 作用域 → T08
 *   8 buf_size 回绕     → T07
 * 额外：并发 readdir（hide_procfs_dir 的 filldir 表）→ T11
 *
 * 新旧 KO 区分：新版 OPEN_PROCESS 返回 magic|tag|slot 的 cookie（高 16 位 0x5049）；
 * 旧版返回 struct pid* 内核指针（0xffff....）。凡"旧版会崩或本来就该失败"的用例
 * 一律 SKIP，避免在旧 KO 上把内核打崩 —— 旧 KO 的 param1 就是裸指针，
 * 喂伪造值等于 put_pid(任意地址)。
 *
 * 输出：每条断言一行 PASS/FAIL/SKIP，含原始返回值与 errno；退出码 0=无 FAIL。
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../agentd/driver.h"    /* RWBP_CMD_* / rwproc_request_t / HW_BP_TYPE_W */

#define REQ_HDR_SZ      ((size_t)sizeof(rwproc_request_t))   /* 33 */
#define MAX_IO          (1024u * 1024u)
/* 节点 key 不在这里硬编码（2026-11-27 轮换）：从 --key=<hex> 或 GG_BP_KEY 取，
 * 两处都没有就退出码 2。换 key 后硬编码只会得到误导性的 open failed。 */
#define NEW_KO_MAGIC    0x5049ULL    /* 高 16 位 = "PI" */

/* 命令码统一引用 agentd/driver.h，不在这里另立一份数值（避免与驱动表漂移）。 */
#define CMD_OPEN_PROCESS        RWBP_CMD_OPEN_PROCESS
#define CMD_CLOSE_PROCESS       RWBP_CMD_CLOSE_PROCESS
#define CMD_GET_NUM_BRPS        RWBP_CMD_GET_NUM_BRPS
#define CMD_INST_PROCESS_HWBP   RWBP_CMD_INST_PROCESS_HWBP
#define CMD_UNINST_PROCESS_HWBP RWBP_CMD_UNINST_PROCESS_HWBP
#define CMD_SUSPEND_PROCESS_HWBP RWBP_CMD_SUSPEND_PROCESS_HWBP
#define CMD_GET_HIT_COUNT       RWBP_CMD_GET_HWBP_HIT_COUNT
#define CMD_GET_HIT_DETAIL      RWBP_CMD_GET_HWBP_HIT_DETAIL
#define CMD_SET_HOOK_PC         RWBP_CMD_SET_HOOK_PC
#define CMD_CLEAR_HIT_BUF       RWBP_CMD_CLEAR_HIT_BUF
#define CMD_ANON_GET_FD         RWBP_CMD_ANON_GET_FD

#define PARAM3(len, type) ((uint64_t)((len) & 0xFF) | ((uint64_t)(type) << 8))
#define HIT_ITEM_SZ 312u             /* HWBP_HIT_ITEM: 3×u64 + my_user_pt_regs(36×u64) */

/* 被断点的目标：自己进程里的两个全局。只在本进程写，命中回调落到当前 task。 */
static volatile uint64_t g_ta;
static volatile uint64_t g_tb;
static volatile uint64_t g_hook_pc_target;

static char g_node[256];
/* 节点 key（只在本次进程内存在，不打印、不落盘） */
static const char *g_key;
static uint32_t g_pass, g_fail, g_skip;
static int g_last_errno;
static int g_new_ko;                 /* 1=新版（cookie），0=旧版（裸指针） */
static int g_no_readdir;             /* --no-readdir：跳过 T11，便于快速定位其它用例 */

static uint8_t g_buf[REQ_HDR_SZ + MAX_IO + 64];

/* 发一条命令。返回 >=0 为内核 read 的返回值，<0 为 -errno。
 * out 非空时把数据区（buf+33）拷出 out_cap 字节。 */
static ssize_t bp_call(int fd, int cmd, uint64_t p1, uint64_t p2, uint64_t p3,
                       size_t buf_size, size_t arg_size, void *out, size_t out_cap)
{
    rwproc_request_t h;
    size_t need = REQ_HDR_SZ + (buf_size > out_cap ? buf_size : out_cap);
    ssize_t r;
    int e;

    if (arg_size == 0) arg_size = need;
    if (arg_size > sizeof(g_buf)) arg_size = sizeof(g_buf);

    memset(&h, 0, sizeof(h));
    h.cmd = (char)cmd;
    h.param1 = p1; h.param2 = p2; h.param3 = p3;
    h.buf_size = (uint64_t)buf_size;

    memset(g_buf, 0, arg_size);
    memcpy(g_buf, &h, REQ_HDR_SZ);

    errno = 0;
    r = read(fd, g_buf, arg_size);
    e = errno;
    g_last_errno = e;
    if (r < 0) return -(ssize_t)e;
    if (out && out_cap) memcpy(out, g_buf + REQ_HDR_SZ, out_cap);
    return r;
}

static int chk(int idx, const char *label, int cond, long rv, const char *detail)
{
    if (cond) {
        g_pass++;
        printf("PASS  T%02d %-44s | rv=%ld errno=%d %s\n",
               idx, label, rv, g_last_errno, detail ? detail : "");
        return 1;
    }
    g_fail++;
    printf("FAIL  T%02d %-44s | rv=%ld errno=%d %s\n",
           idx, label, rv, g_last_errno, detail ? detail : "");
    return 0;
}

static void skip(int idx, const char *label, const char *why)
{
    g_skip++;
    printf("SKIP  T%02d %-44s | %s\n", idx, label, why);
}

/* GET_HWBP_HIT_COUNT：数据区是 {hit_total_count, hit_item_arr_count} */
static int hit_counts(int fd, uint64_t bp, uint64_t *total, uint64_t *items)
{
    uint64_t c[2] = {0, 0};
    ssize_t r = bp_call(fd, CMD_GET_HIT_COUNT, bp, 0, 0, 16, 0, c, 16);
    if (total) *total = c[0];
    if (items) *items = c[1];
    return (int)r;
}

/* 匿名通道版本：同一条命令走 ioctl。
 * cmd 传「本次可用缓冲区总长度」（REQ_HDR_SZ + payload），与 proc 的 read(fd,buf,size)
 * 同语义 —— 驱动侧用它做 `buf_size > size - 头` 的回绕安全比较。传死 33 会让
 * 带 payload 的命令在驱动侧直接 -EINVAL。 */
static ssize_t anon_call(int fd, int cmd, uint64_t p1, uint64_t p2, uint64_t p3,
                         size_t buf_size, void *out, size_t out_cap)
{
    rwproc_request_t h;
    size_t cap = (buf_size > out_cap) ? buf_size : out_cap;
    size_t total = REQ_HDR_SZ + cap;
    long r;
    int e;

    if (total > sizeof(g_buf)) return -EINVAL;

    memset(&h, 0, sizeof(h));
    h.cmd = (char)cmd;
    h.param1 = p1; h.param2 = p2; h.param3 = p3;
    h.buf_size = (uint64_t)buf_size;

    memset(g_buf, 0, total);
    memcpy(g_buf, &h, REQ_HDR_SZ);

    errno = 0;
    r = ioctl(fd, (unsigned long)total, g_buf);
    e = errno;
    g_last_errno = e;
    if (r < 0) return -(ssize_t)e;
    if (out && out_cap) memcpy(out, g_buf + REQ_HDR_SZ, out_cap);
    return r;
}

static int anon_hit_counts(int fd, uint64_t bp, uint64_t *total, uint64_t *items)
{
    uint64_t c[2] = {0, 0};
    ssize_t r = anon_call(fd, CMD_GET_HIT_COUNT, bp, 0, 0, 16, c, 16);
    if (total) *total = c[0];
    if (items) *items = c[1];
    return (int)r;
}

/* 同 wait_hits，走匿名通道 */
static void anon_wait_hits(int fd, uint64_t bp, uint64_t *total, uint64_t *items)
{
    for (int i = 0; i < 60; i++) {
        anon_hit_counts(fd, bp, total, items);
        if (*items > 0) break;
        usleep(50000);
    }
}

/* 靶子进程：断裂点绝不能装在"发命令的同一个 task"上 —— 实测（新旧 KO 都一样）
 * 该 task 写被监视地址后会卡死在调试异常里（20 分钟无进展、几乎不耗 CPU）。
 * agentd/itest 的真实用法也都是"父进程发命令、子进程被监视并写"，这里照做。
 * 子进程 fork 后持有同一虚拟地址（COW 副本），父进程按 child pid 注册。 */
static pid_t g_child = -1;
static int g_go[2] = {-1, -1};
static int g_done[2] = {-1, -1};

/* 靶子里的两个函数：用执行断点（X）打它们，每次调用恰好 1 次命中。
 * 为什么不用写断点统计命中：W 断点在本驱动上会出现"命中风暴"（一次 store
 * 数千次异常，见驱动册第 59 条），计数不可判定，只能用来观察、不能用来断言。 */
__attribute__((noinline)) static void child_hit_fn(void)  { g_ta = g_ta + 1; }
__attribute__((noinline)) static void child_hit_fn2(void) { g_tb = g_tb + 1; }

static void child_main(void)
{
    char c;
    for (;;) {
        if (read(g_go[0], &c, 1) != 1) _exit(0);
        if (c == 'x') {
            for (int i = 0; i < 5; i++) child_hit_fn();
        } else if (c == 'y') {
            for (int i = 0; i < 5; i++) child_hit_fn2();
        } else if (c == 'a') {
            for (int i = 0; i < 20; i++) g_ta = (uint64_t)(i + 1);
        } else if (c == 'b') {
            for (int i = 0; i < 20; i++) g_tb = (uint64_t)(i + 1);
        } else {
            _exit(0);
        }
        /* 写完回一个字节：命中风暴会让同一 store 长时间重入，父进程必须等
         * 这一轮真正结束再读计数，否则会把"还在写"误判成"没命中"。 */
        (void)!write(g_done[1], "d", 1);
    }
}

static int start_child(void)
{
    if (pipe(g_go) != 0 || pipe(g_done) != 0) return -1;
    g_child = fork();
    if (g_child == 0) { child_main(); _exit(0); }
    return g_child > 0 ? 0 : -1;
}

static void kill_child(void)
{
    if (g_child > 0) {
        char c = 'q';
        (void)!write(g_go[1], &c, 1);
        kill(g_child, SIGKILL);
        waitpid(g_child, NULL, 0);
        g_child = -1;
    }
}

static int wait_child_done(void);

/* 让靶子写一轮并**阻塞到写完**；所有调用点都依赖这个同步语义 */
static void poke_child(char what)
{
    (void)!write(g_go[1], &what, 1);
    (void)wait_child_done();
}

/* 阻塞等靶子把这一轮 20 次写做完（写完才回字节） */
static int wait_child_done(void)
{
    char d;
    return read(g_done[0], &d, 1) == 1 ? 0 : -1;
}

/* 等命中真正落地（靶子进程已写完一轮），最多 3s */
static void wait_hits(int fd, uint64_t bp, uint64_t *total, uint64_t *items)
{
    for (int i = 0; i < 60; i++) {
        hit_counts(fd, bp, total, items);
        if (*items > 0) break;
        usleep(50000);
    }
}

/* ---------- T11 并发 readdir ---------- */
/* 每轮列举 /proc 会触发 ~1000 次 filldir kprobe（模块的隐藏钩子），4 线程
 * 争用同一把锁时单轮就要秒级；25 轮曾实测 20 分钟。8 轮已足够让 4 路
 * readdir 真正重叠，同时把整个用例压到分钟级。 */
#define RD_THREADS 4
#define RD_ITERS   8
#define RD_MAX_ENT 4096

struct rd_arg {
    int idx;
    int bad_key;     /* 看见了本该隐藏的目录 */
    int dup;         /* 单次列举里出现重复项 */
    int missing;     /* 少了稳定项 */
    int err;         /* opendir/readdir 报错次数 */
    int entries_min;
};

static int cmp_name(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

static int name_in(const char *list, size_t cnt, const char *s)
{
    for (size_t i = 0; i < cnt; i++)
        if (strcmp(list + i * 64, s) == 0) return 1;
    return 0;
}

static void *rd_worker(void *arg)
{
    struct rd_arg *a = (struct rd_arg *)arg;
    char *names = (char *)malloc(RD_MAX_ENT * 64);
    static const char *must[] = {"self", "version", "uptime", "meminfo"};
    if (!names) { a->err++; return NULL; }

    for (int it = 0; it < RD_ITERS; it++) {
        DIR *d = opendir("/proc");
        struct dirent *e;
        size_t n = 0;
        if (!d) { a->err++; continue; }
        while ((e = readdir(d)) != NULL) {
            if (n >= RD_MAX_ENT) break;
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            snprintf(names + n * 64, 64, "%s", e->d_name);
            n++;
        }
        closedir(d);

        if (!a->entries_min || (int)n < a->entries_min) a->entries_min = (int)n;
        if (name_in(names, n, g_key))
            a->bad_key++;
        /* 排序后比相邻：O(n log n)，n 可能上千（/proc 里有大量 pid 目录） */
        qsort(names, n, 64, cmp_name);
        for (size_t i = 1; i < n; i++)
            if (strcmp(names + (i - 1) * 64, names + i * 64) == 0) a->dup++;
        for (size_t k = 0; k < sizeof(must) / sizeof(must[0]); k++)
            if (!name_in(names, n, must[k])) a->missing++;
    }
    free(names);
    return NULL;
}

static void test_readdir(void)
{
    pthread_t th[RD_THREADS];
    struct rd_arg args[RD_THREADS];
    int bad_key = 0, dup = 0, missing = 0, err = 0, emin = 1 << 30;

    memset(args, 0, sizeof(args));
    for (int i = 0; i < RD_THREADS; i++) {
        args[i].idx = i;
        pthread_create(&th[i], NULL, rd_worker, &args[i]);
    }
    for (int i = 0; i < RD_THREADS; i++) pthread_join(th[i], NULL);
    for (int i = 0; i < RD_THREADS; i++) {
        bad_key += args[i].bad_key;
        dup     += args[i].dup;
        missing += args[i].missing;
        err     += args[i].err;
        if (args[i].entries_min < emin) emin = args[i].entries_min;
    }
    {
        char det[160];
        snprintf(det, sizeof(det),
                 "threads=%d iters=%d visible=%d hidden_key_seen=%d dup=%d missing=%d err=%d",
                 RD_THREADS, RD_ITERS, emin, bad_key, dup, missing, err);
        chk(11, "concurrent readdir (/proc, no crosstalk)",
            bad_key == 0 && dup == 0 && missing == 0 && err == 0 && emin > 50,
            0, det);
    }
}

int main(int argc, char **argv)
{
    const char *key = getenv("GG_BP_KEY");
    int i;

    for (i = 1; i < argc; i++)
        if (strncmp(argv[i], "--key=", 6) == 0) key = argv[i] + 6;
    if (!key || !*key) {
        printf("FAIL  no node key: set GG_BP_KEY=<hex> or pass --key=<hex>\n");
        return 2;
    }
    g_key = key;
    snprintf(g_node, sizeof(g_node), "/proc/%s/%s", key, key);

    setvbuf(stdout, NULL, _IOLBF, 0);
    _Static_assert(sizeof(rwproc_request_t) == 33, "request header must be 33 bytes");
    {
        int no_readdir = (argc > 1 && strcmp(argv[1], "--no-readdir") == 0);
        printf("== hwbp raw smoke ==\n");
        printf("   node: /proc/<key>/<key> (key len %zu)\n", strlen(g_key));
        g_no_readdir = no_readdir;
    }
    if (start_child() != 0) {
        printf("FAIL  target child fork failed\n");
        return 2;
    }

    /* T01 节点可打开 */
    int fd = open(g_node, O_RDONLY);
    chk(1, "open /proc node", fd >= 0, fd, fd >= 0 ? "" : "无法打开节点（KO 未加载或 key 不符）");
    if (fd < 0) {
        printf("== 汇总: pass=%u fail=%u skip=%u ==\n", g_pass, g_fail, g_skip);
        return 2;
    }

    /* T02 只读自检 */
    {
        ssize_t rv = bp_call(fd, CMD_GET_NUM_BRPS, 0, 0, 0, 0, 0, NULL, 0);
        char det[64];
        snprintf(det, sizeof(det), "brps=%zd", rv);
        chk(2, "GET_NUM_BRPS returns slots", rv > 0, (long)rv, det);
    }

    /* T03 OPEN 句柄 + 判定新旧 KO */
    {
        uint64_t cookie = 0;
        ssize_t rv = bp_call(fd, CMD_OPEN_PROCESS, (uint64_t)getpid(), 0, 0, 8, 0,
                             &cookie, 8);
        char det[96];
        int ok = (rv == 0 && cookie != 0);
        g_new_ko = ok && ((cookie >> 48) == NEW_KO_MAGIC);
        snprintf(det, sizeof(det), "handle=0x%llx (%s KO)",
                 (unsigned long long)cookie, g_new_ko ? "new/cookie" : "old/raw-ptr");
        chk(3, "OPEN_PROCESS returns handle", ok, (long)rv, det);
        if (ok) {
            ssize_t rc = bp_call(fd, CMD_CLOSE_PROCESS, cookie, 0, 0, 0, 0, NULL, 0);
            chk(4, "CLOSE_PROCESS basic", rc == 0, (long)rc, "");
        }
    }

    /* T05 主链路：OPEN→INST→写→COUNT→DETAIL→UNINST */
    {
        uint64_t cookie = 0, bp = 0, total = 0, items = 0;

        ssize_t rv = bp_call(fd, CMD_OPEN_PROCESS, (uint64_t)g_child, 0, 0, 8, 0,
                             &cookie, 8);
        if (!chk(5, "chain: OPEN", rv == 0 && cookie != 0, (long)rv, ""))
            goto chain_done;

        rv = bp_call(fd, CMD_INST_PROCESS_HWBP, cookie,
                     (uint64_t)(uintptr_t)&child_hit_fn, PARAM3(4, HW_BP_TYPE_X), 8, 0,
                     &bp, 8);
        {
            char det[64];
            snprintf(det, sizeof(det), "bp=0x%llx", (unsigned long long)bp);
            if (!chk(6, "chain: INST exec bp", rv == 0 && bp != 0, (long)rv, det))
                goto chain_close;
        }

        poke_child('x');
        wait_hits(fd, bp, &total, &items);

        /* 存在性探针：SUSPEND 找不到句柄时返回 -EFAULT。用来区分
         * 「命中为 0」到底是没命中，还是 bp 指针压根不在句柄表里
         * （后者是 harness 取错返回值，不是驱动问题）。 */
        {
            ssize_t sus = bp_call(fd, CMD_SUSPEND_PROCESS_HWBP, bp, 0, 0, 0, 0, NULL, 0);
            char det[64];
            snprintf(det, sizeof(det), "suspend=%lld (0=句柄在表内)", (long long)sus);
            chk(7, "chain: bp handle is registered", sus == 0, (long)sus, det);
            if (sus == 0)
                bp_call(fd, RWBP_CMD_RESUME_PROCESS_HWBP, bp, 0, 0, 0, 0, NULL, 0);
        }
        {
            char det[80];
            snprintf(det, sizeof(det), "total=%llu items=%llu",
                     (unsigned long long)total, (unsigned long long)items);
            chk(8, "chain: hits recorded", items > 0 && total > 0, items, det);
        }

        {
            uint8_t out[HIT_ITEM_SZ * 2];
            ssize_t d = bp_call(fd, CMD_GET_HIT_DETAIL, bp, 0, 0, sizeof(out), 0,
                                out, sizeof(out));
            char det[64];
            snprintf(det, sizeof(det), "bytes=%zd", d);
            chk(8, "chain: GET_HIT_DETAIL", d > 0 && (d % (ssize_t)HIT_ITEM_SZ) == 0,
                (long)d, det);
            d = bp_call(fd, CMD_GET_HIT_DETAIL, bp, 0, 0, 0, 0, NULL, 0);
            chk(9, "chain: DETAIL buf_size=0 -> -EINVAL", d == -EINVAL, (long)d, "");
        }

        rv = bp_call(fd, CMD_UNINST_PROCESS_HWBP, bp, 0, 0, 0, 0, NULL, 0);
        chk(10, "chain: UNINST", rv == 0, (long)rv, "");

chain_close:
        bp_call(fd, CMD_CLOSE_PROCESS, cookie, 0, 0, 0, 0, NULL, 0);
    }
chain_done:

    /* T12 旧 KO 上"喂伪造 cookie"等于 put_pid(任意内核地址)：必须跳过 */
    if (!g_new_ko) {
        skip(12, "forged cookie rejected", "需要新版 KO（旧版 param1 是裸 pid 指针，喂伪造值可崩内核）");
        skip(13, "expired slot rejected", "需要新版 KO（同上）");
        skip(14, "replay after CLOSE rejected", "需要新版 KO（旧版重复 CLOSE 会 double put_pid）");
        skip(15, "buf_size wrap rejected", "需要新版 KO（旧版无上限，会真的走 vmalloc）");
        skip(16, "SET_HOOK_PC per-handle scope", "需要新版 KO（旧版 param2 被忽略，全局生效且无归属校验）");
        skip(17, "CLEAR_HIT_BUF(16)", "需要新版 KO（旧版无 16 号命令）");
        skip(18, "dual-fd ownership", "需要新版 KO（旧版 release 无条件清空全部句柄）");
    } else {
        /* T12 伪造 cookie：随机 tag / 槽位越界 / 槽位 0 */
        {
            uint64_t bad[3];
            int ok = 1;
            char det[220] = {0};
            bad[0] = (NEW_KO_MAGIC << 48) | (0xdeadbeefULL << 16) | 1;
            bad[1] = (NEW_KO_MAGIC << 48) | (0x1234ULL << 16) | 99;   /* slot 越界 */
            bad[2] = (NEW_KO_MAGIC << 48) | (0x5678ULL << 16) | 0;    /* slot 0 非法 */
            for (int i = 0; i < 3; i++) {
                ssize_t r1 = bp_call(fd, CMD_CLOSE_PROCESS, bad[i], 0, 0, 0, 0, NULL, 0);
                ssize_t r2 = bp_call(fd, CMD_INST_PROCESS_HWBP, bad[i],
                                     (uint64_t)(uintptr_t)&g_ta, PARAM3(8, HW_BP_TYPE_W),
                                     8, 0, NULL, 0);
                char t[64];
                snprintf(t, sizeof(t), "[%d]c=%lld,i=%lld ", i, (long long)r1, (long long)r2);
                strncat(det, t, sizeof(det) - strlen(det) - 1);
                if (r1 != -EINVAL || r2 != -EINVAL) ok = 0;
            }
            chk(12, "forged cookie rejected", ok, 0, det);
        }

        /* T13 过期 slot：open 拿到 slot，close 后再用该 cookie 的 INST */
        {
            uint64_t c = 0;
            ssize_t r0 = bp_call(fd, CMD_OPEN_PROCESS, (uint64_t)getpid(), 0, 0, 8, 0,
                                 &c, 8);
            ssize_t r1 = bp_call(fd, CMD_CLOSE_PROCESS, c, 0, 0, 0, 0, NULL, 0);
            ssize_t r2 = bp_call(fd, CMD_INST_PROCESS_HWBP, c,
                                 (uint64_t)(uintptr_t)&g_ta, PARAM3(8, HW_BP_TYPE_W),
                                 8, 0, NULL, 0);
            char det[96];
            snprintf(det, sizeof(det), "open=%lld close=%lld stale_inst=%lld",
                     (long long)r0, (long long)r1, (long long)r2);
            chk(13, "expired slot rejected", r0 == 0 && r1 == 0 && r2 == -EINVAL,
                0, det);
        }

        /* T14 重复 CLOSE */
        {
            uint64_t c = 0;
            bp_call(fd, CMD_OPEN_PROCESS, (uint64_t)getpid(), 0, 0, 8, 0, &c, 8);
            ssize_t r1 = bp_call(fd, CMD_CLOSE_PROCESS, c, 0, 0, 0, 0, NULL, 0);
            ssize_t r2 = bp_call(fd, CMD_CLOSE_PROCESS, c, 0, 0, 0, 0, NULL, 0);
            char det[64];
            snprintf(det, sizeof(det), "first=%lld second=%lld", (long long)r1,
                     (long long)r2);
            chk(14, "replay after CLOSE rejected", r1 == 0 && r2 == -EINVAL, 0, det);
        }

        /* T15 buf_size 回绕 / 超上限 */
        {
            uint64_t huge = ~(uint64_t)0;
            ssize_t r1 = bp_call(fd, CMD_GET_HIT_COUNT, 0, 0, 0, (size_t)huge, 0, NULL, 0);
            ssize_t r2 = bp_call(fd, CMD_GET_HIT_COUNT, 0, 0, 0, 2u * MAX_IO, 0, NULL, 0);
            char det[96];
            snprintf(det, sizeof(det), "u64max=%lld 2MiB=%lld", (long long)r1, (long long)r2);
            chk(15, "buf_size wrap rejected", r1 == -EINVAL && r2 == -EINVAL, 0, det);
        }

        /* T16/T17 用两个 fd：hook_pc 归属 + CLEAR_HIT_BUF */
        {
            int f1 = open(g_node, O_RDONLY);
            int f2 = open(g_node, O_RDONLY);
            uint64_t c1 = 0, c2 = 0, bp1 = 0, bp2 = 0, total = 0, items = 0;
            char det[192];

            bp_call(f1, CMD_OPEN_PROCESS, (uint64_t)g_child, 0, 0, 8, 0, &c1, 8);
            bp_call(f2, CMD_OPEN_PROCESS, (uint64_t)g_child, 0, 0, 8, 0, &c2, 8);
            bp_call(f1, CMD_INST_PROCESS_HWBP, c1, (uint64_t)(uintptr_t)&child_hit_fn,
                    PARAM3(4, HW_BP_TYPE_X), 8, 0, &bp1, 8);
            bp_call(f2, CMD_INST_PROCESS_HWBP, c2, (uint64_t)(uintptr_t)&child_hit_fn2,
                    PARAM3(4, HW_BP_TYPE_X), 8, 0, &bp2, 8);

            /* 自己的断点可设；别人的断点被拒；param2==0 仍走全局 */
            ssize_t own   = bp_call(f1, CMD_SET_HOOK_PC, (uint64_t)(uintptr_t)&g_hook_pc_target,
                                    bp1, 0, 0, 0, NULL, 0);
            ssize_t cross = bp_call(f1, CMD_SET_HOOK_PC, (uint64_t)(uintptr_t)&g_hook_pc_target,
                                    bp2, 0, 0, 0, NULL, 0);
            ssize_t glob  = bp_call(f1, CMD_SET_HOOK_PC, 0, 0, 0, 0, 0, NULL, 0);
            /* 必须把 bp1 的 hook_pc 清回 0：否则 T17 让靶子写 g_ta 时，
             * 内核会把靶子的 PC 改成 g_hook_pc_target，靶子当场被打死，
             * 后面的 T18 就会因为"靶子已死"而假 FAIL。 */
            ssize_t unset = bp_call(f1, CMD_SET_HOOK_PC, 0, bp1, 0, 0, 0, NULL, 0);
            snprintf(det, sizeof(det), "own=%lld other_fd=%lld global=%lld unset=%lld bp1=0x%llx bp2=0x%llx",
                     (long long)own, (long long)cross, (long long)glob, (long long)unset,
                     (unsigned long long)bp1, (unsigned long long)bp2);
            chk(16, "SET_HOOK_PC per-handle scope",
                own == 0 && cross == -EINVAL && glob == 0 && unset == 0 &&
                bp1 != 0 && bp2 != 0, 0, det);
            /* 关键：hook_pc 已置位期间绝不能写 g_ta/g_tb，否则本进程会被改 PC */

            /* CLEAR：param1=0 清本 fd 全部、param1!=0 只清指定断点；
             * hit_total_count 保持累计 */
            poke_child('x');
            wait_hits(f1, bp1, &total, &items);
            uint64_t t_before = total;
            uint64_t i_before = items;
            ssize_t clr0 = bp_call(f1, CMD_CLEAR_HIT_BUF, 0, 0, 0, 0, 0, NULL, 0);
            uint64_t t2 = 0, i2 = 0;
            hit_counts(f1, bp1, &t2, &i2);
            ssize_t clr_bad = bp_call(f1, CMD_CLEAR_HIT_BUF, 0xdeadbeefULL, 0, 0,
                                      0, 0, NULL, 0);
            /* 再打一轮，验证按 bp 清除同样有效 */
            poke_child('x');
            uint64_t t4 = 0, i4 = 0;
            wait_hits(f1, bp1, &t4, &i4);
            ssize_t clr_bp = bp_call(f1, CMD_CLEAR_HIT_BUF, bp1, 0, 0, 0, 0, NULL, 0);
            uint64_t t5 = 0, i5 = 0;
            hit_counts(f1, bp1, &t5, &i5);
            snprintf(det, sizeof(det),
                     "before(t=%llu,i=%llu) clear0=%lld after(t=%llu,i=%llu) clear_bad=%lld "
                     "again=%llu clear_bp=%lld final_i=%llu",
                     (unsigned long long)t_before, (unsigned long long)i_before,
                     (long long)clr0, (unsigned long long)t2, (unsigned long long)i2,
                     (long long)clr_bad, (unsigned long long)i4, (long long)clr_bp,
                     (unsigned long long)i5);
            chk(17, "CLEAR_HIT_BUF clears items, keeps total",
                i_before > 0 && clr0 == 0 && i2 == 0 && t2 == t_before &&
                clr_bad == -EINVAL && i4 > 0 && clr_bp == 0 && i5 == 0 &&
                t5 >= t_before, 0, det);

            /* 关 f1 之前先证明 bp2 是活的（否则"关掉后还在"无从判定） */
            poke_child('y');
            uint64_t tb = 0, ib = 0;
            wait_hits(f2, bp2, &tb, &ib);
            chk(18, "dual-fd: bp2 alive before close",
                ib > 0, 0, "items>0 说明 bp2 正常命中");

            /* 清掉 bp2 的命中，再关 f1，然后再让靶子调 child_hit_fn2 */
            bp_call(f2, CMD_CLEAR_HIT_BUF, bp2, 0, 0, 0, 0, NULL, 0);
            close(f1);
            poke_child('y');
            uint64_t t3 = 0, i3 = 0;
            wait_hits(f2, bp2, &t3, &i3);
            snprintf(det, sizeof(det), "after_close_f1: total=%llu items=%llu",
                     (unsigned long long)t3, (unsigned long long)i3);
            chk(19, "dual-fd ownership (other fd survives)", i3 > 0, 0, det);

            bp_call(f2, CMD_UNINST_PROCESS_HWBP, bp2, 0, 0, 0, 0, NULL, 0);
            bp_call(f2, CMD_CLOSE_PROCESS, c2, 0, 0, 0, 0, NULL, 0);

            /* ---------- T20-T22：匿名通道双 fd（owner 隔离 + release 回收）----------
             * 这两条是「B1 是前置条件」的验收：owner 必须是每条通道唯一的令牌
             * （anon_inode_getfile 造出的 filp），不能是 NULL/通配。
             * 判据只有一句：两个通道各装断点，A 清不掉 B 的。 */
            {
                int f3 = open(g_node, O_RDONLY);
                ssize_t a1 = bp_call(f2, CMD_ANON_GET_FD, 0, 0, 0, 0, 0, NULL, 0);
                ssize_t a2 = (f3 >= 0) ? bp_call(f3, CMD_ANON_GET_FD, 0, 0, 0, 0, 0, NULL, 0) : -1;
                char det[224];

                snprintf(det, sizeof(det), "a1=%zd a2=%zd", a1, a2);
                chk(20, "anon: two independent channels",
                    a1 >= 0 && a2 >= 0 && a1 != a2, 0, det);

                if (a1 >= 0 && a2 >= 0) {
                    uint64_t h1 = 0, h2 = 0, bp1a = 0, bp2a = 0;
                    anon_call((int)a1, CMD_OPEN_PROCESS, (uint64_t)g_child, 0, 0, 8, &h1, 8);
                    anon_call((int)a2, CMD_OPEN_PROCESS, (uint64_t)g_child, 0, 0, 8, &h2, 8);
                    anon_call((int)a1, CMD_INST_PROCESS_HWBP, h1,
                              (uint64_t)(uintptr_t)&child_hit_fn,
                              PARAM3(4, HW_BP_TYPE_X), 8, &bp1a, 8);
                    anon_call((int)a2, CMD_INST_PROCESS_HWBP, h2,
                              (uint64_t)(uintptr_t)&child_hit_fn2,
                              PARAM3(4, HW_BP_TYPE_X), 8, &bp2a, 8);

                    /* 越权：a1 去清 a2 的 hook_pc。param1=0 是"清除"，误成功也无害，
                     * 不会把靶子的 PC 改到别处。 */
                    ssize_t cross = anon_call((int)a1, CMD_SET_HOOK_PC, 0, bp2a, 0, 0, NULL, 0);

                    poke_child('x');
                    uint64_t t1 = 0, i1 = 0;
                    anon_wait_hits((int)a1, bp1a, &t1, &i1);
                    poke_child('y');
                    uint64_t t2 = 0, i2 = 0;
                    anon_wait_hits((int)a2, bp2a, &t2, &i2);

                    /* a1 清自己全部：a2 的命中条目必须原样留着 */
                    anon_call((int)a1, CMD_CLEAR_HIT_BUF, 0, 0, 0, 0, NULL, 0);
                    uint64_t t1b = 0, i1b = 0, t2b = 0, i2b = 0;
                    anon_hit_counts((int)a1, bp1a, &t1b, &i1b);
                    anon_hit_counts((int)a2, bp2a, &t2b, &i2b);
                    snprintf(det, sizeof(det),
                             "cross=%lld i1=%llu i2=%llu after(a1:i1=%llu a2:i2=%llu)",
                             (long long)cross, (unsigned long long)i1, (unsigned long long)i2,
                             (unsigned long long)i1b, (unsigned long long)i2b);
                    chk(21, "anon dual-fd: A cannot clear B",
                        cross == -EINVAL && i1 > 0 && i2 > 0 && i1b == 0 && i2b > 0, 0, det);

                    /* 关 a1：它的断点该被 release 回收，a2 的不能被误伤 */
                    close((int)a1);
                    poke_child('y');
                    uint64_t t3 = 0, i3 = 0;
                    anon_wait_hits((int)a2, bp2a, &t3, &i3);
                    uint64_t t4 = 0, i4 = 0;
                    anon_hit_counts((int)a2, bp2a, &t4, &i4);
                    snprintf(det, sizeof(det), "after_close_a1: total=%llu items=%llu",
                             (unsigned long long)t4, (unsigned long long)i4);
                    chk(22, "anon release: other channel survives", i3 > 0, 0, det);

                    anon_call((int)a2, CMD_UNINST_PROCESS_HWBP, bp2a, 0, 0, 0, NULL, 0);
                    anon_call((int)a2, CMD_CLOSE_PROCESS, h2, 0, 0, 0, NULL, 0);
                    close((int)a2);
                }
                if (f3 >= 0) close(f3);
            }

            close(f2);
        }
    }

    if (g_no_readdir) skip(11, "concurrent readdir (/proc, no crosstalk)", "--no-readdir");
    else test_readdir();

    close(fd);
    kill_child();
    printf("== summary: pass=%u fail=%u skip=%u ==\n", g_pass, g_fail, g_skip);
    return g_fail ? 1 : 0;
}
