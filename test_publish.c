/* test_publish.c - 第 3 步冒烟测试：连上 broker，发 QoS0 + QoS1 消息
 *
 * 用法：
 *   ./test_publish                              # 默认 127.0.0.1:1883
 *   ./test_publish 192.168.1.100 1883
 *   ./test_publish 127.0.0.1 1883 my/topic
 *
 * 成功判据（三处都要看）：
 *   1. 本程序打印 "PUBACK ok"，且 next_pid 逐次递增
 *   2. 终端 A 的 mosquitto_sub 收到 5 条消息（2 条 qos0-* + 3 条 qos1-*）
 *   3. tcpdump 里能看到 "32 ... 00 01" 和 "40 02 00 01" 成对出现
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mqtt_client.h"

int main(int argc, char **argv) {
  const char *host = (argc > 1) ? argv[1] : "127.0.0.1";
  int port = (argc > 2) ? atoi(argv[2]) : 1883;
  const char *topic = (argc > 3) ? argv[3] : "gw/dev01/data";
  mqtt_client_t c;
  int i;

  printf("connecting to %s:%d ...\n", host, port);

  if (mqtt_client_connect(&c, host, (uint16_t)port, "sergw01", 60u, 3000) !=
      0) {
    fprintf(stderr, "connect failed: %s (errno=%d)\n", strerror(errno), errno);
    return 1;
  }

  printf("CONNACK ok, connected as sergw01 (fd=%d)\n", c.fd);
  printf("topic = %s\n\n", topic);

  /* ------------------------------------------------------------
   * QoS0：发完就返回，不等任何确认，也不推进包 ID
   * ------------------------------------------------------------ */
  printf("[QoS0] 发完即返回，不等确认\n");
  for (i = 0; i < 2; i++) {
    char msg[32];
    int n = snprintf(msg, sizeof msg, "qos0-%d", i);

    if (mqtt_client_publish(&c, topic, (const uint8_t *)msg, (size_t)n, 0,
                            3000) != 0) {
      fprintf(stderr, "publish qos0[%d] failed: %s (errno=%d)\n", i,
              strerror(errno), errno);
      mqtt_client_close(&c);
      return 1;
    }
    printf("  ok  payload=\"%-10s\"  next_pid=%u (应保持 1)\n", msg,
           (unsigned)c.next_packet_id);
  }

  /* ------------------------------------------------------------
   * QoS1：等 PUBACK，收到确认后才推进包 ID
   * ------------------------------------------------------------ */
  printf("\n[QoS1] 等 PUBACK，确认后包 ID 递增\n");
  for (i = 0; i < 3; i++) {
    char msg[32];
    int n = snprintf(msg, sizeof msg, "qos1-%d", i);
    uint16_t before = c.next_packet_id;

    if (mqtt_client_publish(&c, topic, (const uint8_t *)msg, (size_t)n, 1,
                            3000) != 0) {
      fprintf(stderr, "publish qos1[%d] failed: %s (errno=%d)\n", i,
              strerror(errno), errno);
      mqtt_client_close(&c);
      return 1;
    }
    printf("  PUBACK ok  payload=\"%-10s\"  pid=%u -> next_pid=%u\n", msg,
           (unsigned)before, (unsigned)c.next_packet_id);
  }

  mqtt_client_close(&c);
  printf("\ndisconnected\n");
  return 0;
}