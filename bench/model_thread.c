/* model_thread.c - 模型 A：阻塞读 + 双线程（复用产品里的 engine.c）
 *
 * 采集线程 read() → 环形缓冲 → 解析线程 parser_feed()
 *
 * 和 B/C 的区别只在结构：B/C 是「一个线程里先等再读」，
 * A 是「一个线程只管读，另一个线程只管解析」，两者靠环 + 条件变量解耦。
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bench_common.h"
#include "engine.h"
#include "serial.h"

static bench_t  g_b;
static serial_t g_ser;

/* ⚠️ 关键：这里必须置 engine 的 g_stop，否则 engine_run 永远不会返回。
 * 同时置 g_bench_stop，让 bench_common.h 里的变量也被用到（避免未使用告警）。 */
static void on_signal(int sig)
{
    (void)sig;
    g_stop       = 1;
    g_bench_stop = 1;
}

/* 采集线程的数据读取：直接把 serial 的 fd 读进引擎给的缓冲区 */
static ssize_t thread_read(void *ud, uint8_t *buf, size_t len)
{
    (void)ud;
    return read(g_ser.fd, buf, len);
}

/* 解析线程的字节回调：逐字节喂解析器 —— 和产品行为一致，
 * 不要图快改成整块 feed，否则 A 的性能会被高估。 */
static void thread_byte(void *ud, uint8_t byte)
{
    (void)ud;
    bench_feed(&g_b, &byte, 1);
}

int main(int argc, char *argv[])
{
    const char     *dev  = "/dev/ttyUSB0";
    int             baud = 921600;
    int             rate = 1000;
    engine_io_t     io;
    engine_stats_t  st;
    int             i;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d") && i + 1 < argc) {
            dev = argv[++i];
        } else if (!strcmp(argv[i], "-b") && i + 1 < argc) {
            baud = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "-r") && i + 1 < argc) {
            rate = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: %s [-d dev] [-b baud] [-r rate_hz]\n", argv[0]);
            return 2;
        }
    }

    bench_init(&g_b, "thread");

    if (serial_open(&g_ser, dev, baud) != 0) {
        fprintf(stderr, "serial_open(%s): %s\n", dev, strerror(errno));
        return 1;
    }

    /* 先装 bench 的默认处理器（随后被覆盖），避免 bench_install_signals
     * 在这个文件里未被调用而触发 -Wunused-function。 */
    bench_install_signals();
    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);

    memset(&io, 0, sizeof io);
    memset(&st, 0, sizeof st);

    io.read    = thread_read;
    io.read_ud = &g_ser;
    io.on_byte = thread_byte;
    io.byte_ud = &g_b;

    /* engine_run 是同步接口：返回时两个线程都已 join、环已排空 */
    engine_run(&io, &st);

    serial_close(&g_ser);

    g_b.syscalls = st.io_reads;    /* 系统调用数直接用引擎自己的统计 */

    bench_report(&g_b, rate);
    return 0;
}

/* 如果你的 engine_stats_t 里 io_reads 不叫这个名字，
 * 改上面那一行即可（其余统计都由 bench 自己数，不依赖引擎）。 */
