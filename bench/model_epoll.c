/* model_epoll.c - 模型 C：epoll 单线程
 *
 * 和 model_select.c 结构完全一样，只把「事件等待」换成 epoll_wait。
 * 目的：让表格里 B 和 C 的差异只反映事件机制本身，不掺别的。
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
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
    int         epfd;
    int         i;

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
    bench_init(&b, "epoll");

    if (serial_open(&ser, dev, baud) != 0) {
        fprintf(stderr, "serial_open(%s): %s\n", dev, strerror(errno));
        return 1;
    }

    /* ---- epoll 的初始化（对应 select 版里每次循环重建 fd_set 的那部分）---- */
    epfd = epoll_create1(0);
    if (epfd < 0) {
        perror("epoll_create1");
        serial_close(&ser);
        return 1;
    }

    {
        struct epoll_event ev;

        memset(&ev, 0, sizeof ev);
        ev.events  = EPOLLIN;
        ev.data.fd = ser.fd;

        if (epoll_ctl(epfd, EPOLL_CTL_ADD, ser.fd, &ev) < 0) {
            perror("epoll_ctl");
            close(epfd);
            serial_close(&ser);
            return 1;
        }
    }

    while (!g_bench_stop) {
        struct epoll_event events[1];
        int                r;

        /* 200ms 超时：只为能被信号打断后及时退出，不是为了收数据 */
        r = epoll_wait(epfd, events, 1, 200);
        b.syscalls++;

        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("epoll_wait");
            break;
        }
        if (r == 0) {
            continue;                    /* 超时，没数据 */
        }

        /* epoll 会把错误和挂断也当成"就绪"报回来，必须显式处理 */
        if (events[0].events & (EPOLLHUP | EPOLLERR)) {
            break;
        }

        if (events[0].events & EPOLLIN) {
            ssize_t n = read(ser.fd, buf, sizeof buf);
            b.syscalls++;

            if (n > 0) {
                bench_feed(&b, buf, (size_t)n);
            } else if (n < 0) {
                if (errno != EINTR) {
                    perror("read");
                    break;
                }
            } else {
                break;                   /* 可读却读到 0：设备挂断 */
            }
        }
    }

    close(epfd);
    serial_close(&ser);
    bench_report(&b, rate);
    return 0;
}
