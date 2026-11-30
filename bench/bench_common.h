/* bench_common.h - 三模型对比的共享测量代码
 *
 * 注意：这是 benchmark 工具，不是产品代码。
 * 可以 malloc、可以用大数组，不受 sergw 的「零 malloc」约束（C3.1 只管产品）。
 *
 * 统一测量口径：
 *   - 吞吐      = frames / wall
 *   - CPU 占用  = (utime + stime) / wall
 *   - 抖动 P50/P99 = |相邻两帧完成时间的间隔 - 理论间隔(1/rate)|
 *
 * 为什么用「帧完成间隔的抖动」而不是端到端延迟：
 *   双线程模型里，数据从"内核可读"到"被解析"跨越两个线程，
 *   时间戳要跟着字节一起穿过环形缓冲——侵入性太大，且改动会反过来影响被测性能。
 *   用「相邻帧完成时间的抖动」可以在不改动被测结构的前提下，
 *   同样捕捉到"排队等待"造成的突发/延迟，三种模型口径一致。
 */
#ifndef BENCH_COMMON_H
#define BENCH_COMMON_H

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "parser.h"

#define BENCH_MAX_SAMPLES 200000

typedef struct {
    parser_t p;

    unsigned long long frames;
    unsigned long long crc_err;
    unsigned long long invalid_len;
    unsigned long long bytes;
    unsigned long long syscalls;   /* 事件等待 + read 的系统调用次数 */

    long long ts[BENCH_MAX_SAMPLES];   /* 每帧完成时刻（微秒） */
    size_t    ts_n;

    long long      t_start;
    struct rusage  ru_start;
    const char    *name;
} bench_t;

static volatile sig_atomic_t g_bench_stop = 0;

static void bench_on_signal(int sig)
{
    (void)sig;
    g_bench_stop = 1;
}

static void bench_install_signals(void)
{
    signal(SIGINT,  bench_on_signal);
    signal(SIGTERM, bench_on_signal);
}

static long long bench_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000LL + (long long)(ts.tv_nsec / 1000);
}

static void bench_init(bench_t *b, const char *name)
{
    memset(b, 0, sizeof *b);
    b->name    = name;
    parser_init(&b->p);
    b->t_start = bench_now_us();
    getrusage(RUSAGE_SELF, &b->ru_start);
}

/* 喂字节流给解析器，同时记录每帧完成时刻 */
static void bench_feed(bench_t *b, const uint8_t *buf, size_t n)
{
    size_t i;

    b->bytes += (unsigned long long)n;

    for (i = 0; i < n; i++) {
        parser_event_t ev = parser_feed(&b->p, buf[i]);

        if (ev == EV_FRAME) {
            b->frames++;
            if (b->ts_n < BENCH_MAX_SAMPLES) {
                b->ts[b->ts_n++] = bench_now_us();
            }
        } else if (ev == EV_ERR_CRC) {
            b->crc_err++;
        } else if (ev == EV_ERR_LEN) {
            b->invalid_len++;
        }
    }
}

static int bench_cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a;
    long long y = *(const long long *)b;
    return (x > y) - (x < y);
}

static long long bench_pct(const long long *v, size_t n, double p)
{
    if (n == 0) {
        return 0;
    }
    return v[(size_t)(p * (double)(n - 1))];
}

/* 统一的输出格式 —— 三版必须完全一致，否则数据不可比 */
static void bench_report(bench_t *b, int rate_hz)
{
    struct rusage ru_end;
    long long t_end;
    long long wall_us;
    long long cpu_us;
    long long expect;
    size_t    i;
    size_t    jit_n = 0;
    static long long jit[BENCH_MAX_SAMPLES];

    t_end = bench_now_us();
    getrusage(RUSAGE_SELF, &ru_end);

    wall_us = t_end - b->t_start;
    cpu_us  = (ru_end.ru_utime.tv_sec  - b->ru_start.ru_utime.tv_sec)  * 1000000LL
            + (ru_end.ru_utime.tv_usec - b->ru_start.ru_utime.tv_usec)
            + (ru_end.ru_stime.tv_sec  - b->ru_start.ru_stime.tv_sec)  * 1000000LL
            + (ru_end.ru_stime.tv_usec - b->ru_start.ru_stime.tv_usec);

    expect = (rate_hz > 0) ? (1000000LL / rate_hz) : 0;
    for (i = 1; i < b->ts_n && jit_n < BENCH_MAX_SAMPLES; i++) {
        long long d = (b->ts[i] - b->ts[i - 1]) - expect;
        if (d < 0) {
            d = -d;
        }
        jit[jit_n++] = d;
    }
    qsort(jit, jit_n, sizeof jit[0], bench_cmp_ll);

    printf("=== model: %s ===\n", b->name);
    printf("frames=%llu  crc_err=%llu  invalid_len=%llu\n",
           b->frames, b->crc_err, b->invalid_len);
    printf("bytes=%llu  syscalls=%llu\n", b->bytes, b->syscalls);
    printf("wall_ms=%lld  cpu_ms=%lld  cpu_pct=%.2f\n",
           wall_us / 1000, cpu_us / 1000,
           wall_us > 0 ? (double)cpu_us * 100.0 / (double)wall_us : 0.0);
    printf("jitter_p50_us=%lld  jitter_p99_us=%lld\n",
           bench_pct(jit, jit_n, 0.50),
           bench_pct(jit, jit_n, 0.99));
}

#endif /* BENCH_COMMON_H */
