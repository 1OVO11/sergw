/* mqtt.h - 最小 MQTT 3.1.1 报文编码/解析
 *
 * 只实现 publish 场景需要的部分：CONNECT / PUBLISH / PINGREQ / DISCONNECT
 * 以及 CONNACK / PUBACK / PINGRESP 的解码。
 *
 * 约束（spec C4.2）：所有缓冲区由调用方提供，本模块内部零 malloc。
 */
#ifndef MQTT_H
#define MQTT_H

#include <stddef.h>
#include <stdint.h>

/* 单条报文最大 512 字节（spec F4.8 + C4.2） */
#define MQTT_MAX_PACKET 512

/* 报文类型（固定头高 4 位） */
#define MQTT_CONNECT 1     // 客户端发起连接
#define MQTT_CONNACK 2     // 服务端应答连接
#define MQTT_PUBLISH 3     // 发布消息
#define MQTT_PUBACK 4      // QoS1 发布的应答
#define MQTT_PINGREQ 12    // 心跳请求（我还活着）
#define MQTT_PINGRESP 13   // 服务端心跳应答
#define MQTT_DISCONNECT 14 // 客户端正常断开

/* 剩余长度上限：4 字节 × 7 位 */
#define MQTT_MAX_REMAINING 268435455u // 0x0FFFFFFFu

/* CONNACK 返回码 */
#define MQTT_CONNACK_OK 0x00           // 连接成功
#define MQTT_CONNACK_BAD_PROTOCOL 0x01 // 协议版本不支持（不是 3.1.1）
#define MQTT_CONNACK_BAD_CLIENTID 0x02   // ClientID 非法
#define MQTT_CONNACK_UNAVAILABLE 0x03    // 服务端不可用
#define MQTT_CONNACK_BAD_AUTH 0x04       // 用户名密码错误
#define MQTT_CONNACK_NOT_AUTHORIZED 0x05 // 没有权限

/* ---------- 剩余长度变长编码 ---------- */

/* 编码。buf 至少 4 字节。
 * 成功返回写入字节数（1~4），len 超上限返回 -1。 */
int mqtt_encode_remaining_length(uint8_t *buf, uint32_t len);

/* 解码。avail 是 buf 的可读字节数。
 * 成功返回消耗的字节数（1~4）并写 *out；
 * 数据不够或超过 4 字节返回 -1。 */
int mqtt_decode_remaining_length(const uint8_t *buf, size_t avail,
                                 uint32_t *out);

/* ---------- 组包（C→S） ---------- */

/* CONNECT。client_id 可为 NULL/空串；keepalive_sec 为 0 表示不发心跳。
 * 成功返回报文总长度，失败（容量不足/参数非法）返回 -1。 */
int mqtt_build_connect(uint8_t *buf, size_t cap, const char *client_id,
                       uint16_t keepalive_sec, int clean_session);

/* PUBLISH。qos 只支持 0 和 1；qos=0 时 packet_id 被忽略。
 * 成功返回报文总长度，失败返回 -1。 */
int mqtt_build_publish(uint8_t *buf, size_t cap, const char *topic,
                       const uint8_t *payload, size_t plen, int qos,
                       uint16_t packet_id);

/* PINGREQ（2 字节）。成功返回 2，失败 -1。 */
int mqtt_build_pingreq(uint8_t *buf, size_t cap);

/* DISCONNECT（2 字节）。成功返回 2，失败 -1。 */
int mqtt_build_disconnect(uint8_t *buf, size_t cap);

/* ---------- 解包（S→C） ---------- */

/* 从字节流里判断一个完整报文。
 *   返回 >0  = 报文类型（1~14），*consumed 已写入整包长度
 *   返回  0  = 数据还不够一个完整包，调用方应继续 recv
 *   返回 -1  = 格式非法（类型越界 / 剩余长度异常 / 超过 512 字节）
 *
 * 注意：返回 0 时 *consumed 可能为 0（连固定头都没解完），
 *       也可能是一个大于 avail 的总长度（包体还没收全）。
 *       调用方拿 *consumed 和已存字节数比较即可。 */
int mqtt_parse_fixed_header(const uint8_t *buf, size_t avail, size_t *consumed);

/* 解析 CONNACK（固定头+可变头共 4 字节）。
 * 成功返回 0 并写 *return_code 和 *session_present；失败 -1。 */
int mqtt_parse_connack(const uint8_t *buf, size_t avail, uint8_t *return_code,
                       uint8_t *session_present);

/* 解析 PUBACK（4 字节）。成功返回 0 并写 *packet_id；失败 -1。 */
int mqtt_parse_puback(const uint8_t *buf, size_t avail, uint16_t *packet_id);

#endif /* MQTT_H */
