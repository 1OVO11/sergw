/* mqtt.c - 最小 MQTT 3.1.1 报文编码/解析
 *
 * 零 malloc：所有输出写入调用方给的 buf。
 * 零外部依赖：只 include <string.h>。
 */
#include <string.h>

#include "mqtt.h"

/* ---------- 内部工具 ---------- */

/* 在 pos 处写 16 位大端。容量不够返回 -1。 */
static int put_u16(uint8_t *buf, size_t cap, size_t pos, uint16_t v) {
  if (pos + 2u > cap) {
    return -1;
  }
  buf[pos] = (uint8_t)(v >> 8);
  buf[pos + 1u] = (uint8_t)(v & 0xFFu);
  return 0;
}

/* 读 16 位大端。调用方保证 avail >= 2。 */
static uint16_t get_u16(const uint8_t *p) {
  return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/* ---------- 剩余长度 ---------- */

int mqtt_encode_remaining_length(uint8_t *buf, uint32_t len) {
  int n = 0;

  if (buf == NULL || len > MQTT_MAX_REMAINING) {
    return -1;
  }

  /* 每字节 7 位有效，最高位表示"后面还有"。
   * 0~127 → 1 字节；128~16383 → 2 字节；……最多 4 字节。 */
  do {
    uint8_t digit = (uint8_t)(len % 128u);

    len /= 128u;
    if (len > 0u) {
      digit |= 0x80u;
    }
    buf[n++] = digit;
  } while (len > 0u && n < 4);

  return n;
}

int mqtt_decode_remaining_length(const uint8_t *buf, size_t avail,
                                 uint32_t *out) {
  uint32_t value = 0;
  uint32_t mult = 1;
  size_t i;

  if (buf == NULL || out == NULL) {
    return -1;
  }

  for (i = 0; i < avail && i < 4u; i++) {
    uint8_t digit = buf[i];

    value += (uint32_t)(digit & 0x7Fu) * mult;
    if ((digit & 0x80u) == 0u) {
      *out = value;
      return (int)(i + 1u);
    }
    mult *= 128u;
  }

  return -1; /* 字节不够，或第 5 字节还没结束（非法） */
}

/* ---------- 组包 ---------- */

int mqtt_build_connect(uint8_t *buf, size_t cap, const char *client_id,
                       uint16_t keepalive_sec, int clean_session) {
  size_t cid_len;
  size_t rem;
  size_t pos;
  int n;

  if (buf == NULL) {
    return -1;
  }
  cid_len = (client_id != NULL) ? strlen(client_id) : 0u;
  if (cid_len > 65535u) {
    return -1;
  }

  /* 可变头固定 10 字节：协议名(2+4) + 级别(1) + 标志(1) + keepalive(2)
   * 载荷：client_id 长度(2) + 内容 */
  rem = 10u + (cid_len > 0u ? 2u + cid_len : 0u);

  /* 固定头最多 5 字节（1 类型 + 4 剩余长度） */
  if (1u + 4u + rem > cap) {
    return -1;
  }

  pos = 0;
  buf[pos++] = 0x10; /* CONNECT，标志位全 0 */
  n = mqtt_encode_remaining_length(buf + pos, (uint32_t)rem);
  if (n < 0) {
    return -1;
  }
  pos += (size_t)n;

  /* 协议名：长度 4 + "MQTT" */
  buf[pos++] = 0x00;
  buf[pos++] = 0x04;
  buf[pos++] = 'M';
  buf[pos++] = 'Q';
  buf[pos++] = 'T';
  buf[pos++] = 'T';

  buf[pos++] = 0x04; /* 协议级别 4 = MQTT 3.1.1 */

  /* 连接标志：bit1 = Clean Session。其余（遗嘱/用户名/密码）都不用 */
  buf[pos++] = clean_session ? 0x02 : 0x00;

  if (put_u16(buf, cap, pos, keepalive_sec) != 0) {
    return -1;
  }
  pos += 2;

  if (cid_len > 0u) {
    if (put_u16(buf, cap, pos, (uint16_t)cid_len) != 0) {
      return -1;
    }
    pos += 2;
    memcpy(buf + pos, client_id, cid_len);
    pos += cid_len;
  }

  return (int)pos;
}

int mqtt_build_publish(uint8_t *buf, size_t cap, const char *topic,
                       const uint8_t *payload, size_t plen, int qos,
                       uint16_t packet_id) {
  size_t tlen;
  size_t rem;
  size_t pos;
  int n;

  if (buf == NULL || topic == NULL) {
    return -1;
  }
  if (qos != 0 && qos != 1) {
    return -1; /* QoS2 不支持 */
  }
  if (payload == NULL && plen > 0u) {
    return -1;
  }

  tlen = strlen(topic);
  if (tlen == 0u || tlen > 65535u) {
    return -1;
  }

  /* 可变头：主题长度(2) + 主题 + 包 ID(2，仅 QoS>0)
   * 载荷：实际数据 */
  rem = 2u + tlen + (qos > 0 ? 2u : 0u) + plen;
  if (rem > MQTT_MAX_REMAINING) {
    return -1;
  }
  if (1u + 4u + rem > cap) {
    return -1;
  }

  pos = 0;
  /* 固定头首字节：0x30 = PUBLISH；
   * bit1 = QoS 低位，所以 QoS1 是 0x32 */
  buf[pos++] = (uint8_t)(0x30u | ((unsigned)qos << 1));

  n = mqtt_encode_remaining_length(buf + pos, (uint32_t)rem);
  if (n < 0) {
    return -1;
  }
  pos += (size_t)n;

  if (put_u16(buf, cap, pos, (uint16_t)tlen) != 0) {
    return -1;
  }
  pos += 2;
  memcpy(buf + pos, topic, tlen);
  pos += tlen;

  if (qos > 0) {
    if (put_u16(buf, cap, pos, packet_id) != 0) {
      return -1;
    }
    pos += 2;
  }

  if (plen > 0u) {
    memcpy(buf + pos, payload, plen);
    pos += plen;
  }

  return (int)pos;
}

int mqtt_build_pingreq(uint8_t *buf, size_t cap) {
  if (buf == NULL || cap < 2u) {
    return -1;
  }
  buf[0] = 0xC0; /* PINGREQ */
  buf[1] = 0x00; /* 剩余长度 0 */
  return 2;
}

int mqtt_build_disconnect(uint8_t *buf, size_t cap) {
  if (buf == NULL || cap < 2u) {
    return -1;
  }
  buf[0] = 0xE0; /* DISCONNECT */
  buf[1] = 0x00;
  return 2;
}

/* ---------- 解包 ---------- */

int mqtt_parse_fixed_header(const uint8_t *buf, size_t avail,
                            size_t *consumed) {
  uint32_t rem = 0;
  size_t total;
  unsigned type;
  int n;

  if (buf == NULL || consumed == NULL) {
    return -1;
  }
  *consumed = 0;

  if (avail < 2u) {
    return 0; /* 连类型+长度都没收全 */
  }

  n = mqtt_decode_remaining_length(buf + 1u, avail - 1u, &rem);
  if (n < 0) {
    /* 长度字段最多 4 字节。不足 4 字节就再等等；
     * 已经给了 4 字节还解不出来，说明最高位一直为 1 —— 非法。 */
    return (avail - 1u < 4u) ? 0 : -1;
  }

  total = 1u + (size_t)n + (size_t)rem;
  if (total > MQTT_MAX_PACKET) {
    return -1; /* 超过我们愿意处理的上限 */
  }

  type = (unsigned)(buf[0] >> 4);
  if (type < 1u || type > 14u) {
    return -1;
  }

  *consumed = total;
  if (avail < total) {
    return 0; /* 包体还没收全 */
  }

  return (int)type;
}

int mqtt_parse_connack(const uint8_t *buf, size_t avail, uint8_t *return_code,
                       uint8_t *session_present) {
  if (buf == NULL || return_code == NULL || session_present == NULL) {
    return -1;
  }
  if (avail < 4u) {
    return -1;
  }
  if ((buf[0] & 0xF0u) != 0x20u) { /* 类型必须是 CONNACK */
    return -1;
  }
  if (buf[1] != 0x02u) { /* 剩余长度必须是 2 */
    return -1;
  }
  *session_present = (uint8_t)(buf[2] & 0x01u);
  *return_code = buf[3];
  return 0;
}

int mqtt_parse_puback(const uint8_t *buf, size_t avail, uint16_t *packet_id) {
  if (buf == NULL || packet_id == NULL) {
    return -1;
  }
  if (avail < 4u) {
    return -1;
  }
  if ((buf[0] & 0xF0u) != 0x40u) { /* 类型必须是 PUBACK */
    return -1;
  }
  if (buf[1] != 0x02u) {
    return -1;
  }
  *packet_id = get_u16(buf + 2u);
  return 0;
}
