/* model_select.c - 模型 B：select 单线程
 *
 * 结构最简单：一个循环，select 等可读，read 拿到字节立即喂解析器。
 * 没有环、没有线程、没有锁。
 *
 * 这份同时是 model_epoll.c 的模板 —— 改造点只有三处，见文件末尾注释。
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

#include "bench_common.h"
#include "serial.h"

#define READ_CHUNK 512

int main(int argc, char *argv[])
{
    const char *dev  = "/dev/ttyUSB0";
    int         baud = 921600;
    int         rate = 1000;
    bench_t     b;
    serial_t    ser;
    uint8_t     buf[READ_CHUNK];
    int         i;
    int         rc;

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

    bench_install_signals();
    bench_init(&b, "select");

    if (serial_open(&ser, dev, baud) != 0) {
        fprintf(stderr, "serial_open(%s): %s\n", dev, strerror(errno));
        return 1;
    }

    while (!g_bench_stop) {
        fd_set         rfds;
        struct timeval tv;
        int            r;

        FD_ZERO(&rfds);
        FD_SET(ser.fd, &rfds);

        /* 超时要有：所有 fd 都不活跃时，select 会永久阻塞，
         * 收到 SIGINT 后才能退出（默认 signal() 会打断 select） */
        tv.tv_sec  = 0;
        tv.tv_usec = 200000;   /* 200ms */

        r = select(ser.fd + 1, &rfds, NULL, NULL, &tv);
        b.syscalls++;

        if (r < 0) {
            if (errno == EINTR) {
                continue;              /* 被信号打断，回循环顶看 g_bench_stop */
            }
            perror("select");
            break;
        }
        if (r == 0) {
            continue;                  /* 超时，没数据 */
        }

        if (FD_ISSET(ser.fd, &rfds)) {
            ssize_t n = read(ser.fd, buf, sizeof buf);
            b.syscalls++;

            if (n > 0) {
                bench_feed(&b, buf, (size_t)n);
            } else if (n < 0) {
                if (errno != EINTR) {
                    perror("read");
                    break;
                }
            }
            /* n == 0：select 说可读却又读到 0，通常是设备挂断。
             * benchmark 工具不处理这种情况，直接结束并出统计。 */
            else {
                break;
            }
        }
    }

    serial_close(&ser);
    bench_report(&b, rate);
    rc = 0;
    return rc;
}

/* ============================================================
 * 改造成 model_epoll.c 只需要改三处：
 *
 * 【1】头文件
 *     #include <sys/epoll.h>
 *     去掉 <sys/select.h>
 *
 * 【2】循环外的准备（serial_open 之后）
 *     int epfd = epoll_create1(0);
 *     struct epoll_event ev;
 *     ev.events   = EPOLLIN;
 *     ev.data.fd  = ser.fd;
 *     epoll_ctl(epfd, EPOLL_CTL_ADD, ser.fd, &ev);
 *
 * 【3】循环体
 *     struct epoll_event events[1];
 *     int r = epoll_wait(epfd, events, 1, 200);   // 200ms 超时
 *     ...
 *     if (events[0].events & EPOLLIN) { read... }
 *     还要处理 EPOLLHUP / EPOLLERR：
 *       if (events[0].events & (EPOLLHUP | EPOLLERR)) break;
 *
 * 结束前：close(epfd);
 *
 * 注意：epoll_wait 返回的是「就绪的 fd 个数」，
 *       但内部仍是遍历就绪链表，所以这里 events 数组长度写 1 就够了（我们只监听一个 fd）。
 * ============================================================ */
