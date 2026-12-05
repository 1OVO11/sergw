/* test_connect.c - 第 2 步冒烟测试：连上 broker 再断开
 *
 * 用法：
 *   ./test_connect                       # 默认 127.0.0.1:1883
 *   ./test_connect 192.168.1.100 1883
 *
 * 成功判据（两处都要看）：
 *   1. 本程序打印 "CONNACK ok"
 *   2. broker 日志出现 "New client connected ... as sergw01"
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mqtt_client.h"

int main(int argc, char **argv)
{
    const char   *host = (argc > 1) ? argv[1] : "127.0.0.1";
    int           port = (argc > 2) ? atoi(argv[2]) : 1883;
    mqtt_client_t c;

    printf("connecting to %s:%d ...\n", host, port);

    if (mqtt_client_connect(&c, host, (uint16_t)port,
                            "sergw01", 60u, 3000) != 0) {
        fprintf(stderr, "connect failed: %s (errno=%d)\n",
                strerror(errno), errno);
        return 1;
    }

    printf("CONNACK ok, connected as sergw01\n");
    printf("fd=%d\n", c.fd);

    mqtt_client_close(&c);
    printf("disconnected\n");
    return 0;
}