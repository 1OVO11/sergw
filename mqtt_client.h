#ifndef MQTT_CLINET_H
#define MQTT_CLINET_H

#include "mqtt.h"

#include <stddef.h>
#include <stdint.h>

#define MQTT_RX_BUF 1024 // 接收缓冲区大小

typedef struct {
  int fd;
  uint16_t next_packet_id; // 下一个报文标识符，用于Qos1与PUBACK配对
  uint8_t rx[MQTT_RX_BUF]; // 接收缓冲区
  size_t rx_len;           // 接收缓冲区有效长度
  uint8_t connected;       // 连接状态
} mqtt_client_t;

// 建立TCP连接并发送MQTT CONNECT报文，等待CONNACK报文返回
int mqtt_client_connect(mqtt_client_t *c, const char *host, uint16_t port,
                        const char *client_id, uint16_t kepppalive_sec,
                        int timeout_ms);
// 发送MQTT PUBLISH报文，等待PUBACK报文返回，向指定主题发布消息
int mqtt_client_publish(mqtt_client_t *c, const char *topic,
                        const uint8_t *payload, size_t plen, int qos,
                        int timeout_ms);
// 轮询接收MQTT报文，处理PINGRESP、PUBLISH、PUBACK等报文
int mqtt_client_poll(mqtt_client_t *c, int timeout_ms);
// 关闭MQTT客户端连接，释放资源
void mqtt_client_close(mqtt_client_t *c);

#endif