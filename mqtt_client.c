/* mqtt_client.c - MQTT 客户端：TCP 连接 + 收发
 *
 * 第 2 步（已完成）：connect / CONNACK / close
 * 第 3 步（已完成）：publish QoS0 / QoS1 + PUBACK
 * 第 4 步（待写）：poll 里的粘包切分 + 心跳
 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "mqtt_client.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* 某些平台没有这个标志，退化为 0 */
#endif

/* ============================================================
 * 工具函数
 * ============================================================ */

/* 循环发送，直到 len 字节全部发出。
 * 为什么必须循环：send 可能只发一部分（内核发送缓冲区满了），
 * 返回值是"实际发出去的字节数"，不是"成功/失败"。 */
static int send_all(int fd, const uint8_t *buf, size_t len) {
  size_t off = 0;

  while (off < len) {
    ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);

    if (n < 0) {
      if (errno == EINTR) {
        continue; /* 被信号打断，重试 */
      }
      return -1;
    }
    if (n == 0) {
      errno = EPIPE; /* 对端已关闭 */
      return -1;
    }
    off += (size_t)n;
  }
  return 0;
}

/* 带超时的 TCP 连接。
 *
 * 为什么需要它：connect() 到一个"路由不可达"的地址，内核默认会重试
 * 1~2 分钟才返回。程序看起来就是卡死，M5 的断线重连会因此失效。
 *
 * 做法：先设非阻塞 → connect 返回 EINPROGRESS → poll 等 POLLOUT →
 *       用 SO_ERROR 拿真实结果 → 还原成阻塞模式。 */
static int connect_with_timeout(const char *host, uint16_t port,
                                int timeout_ms) {
  struct addrinfo hints;
  struct addrinfo *res = NULL;
  struct addrinfo *p;
  char portstr[8];
  int fd = -1;
  int saved = ECONNREFUSED;
  int rc;

  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;     /* 允许 IPv4 / IPv6 */
  hints.ai_socktype = SOCK_STREAM; /* TCP */

  snprintf(portstr, sizeof portstr, "%u", (unsigned)port);

  rc = getaddrinfo(host, portstr, &hints, &res);
  if (rc != 0 || res == NULL) {
    errno = EHOSTUNREACH;
    return -1;
  }

  for (p = res; p != NULL; p = p->ai_next) {
    int flags;

    fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd < 0) {
      saved = errno;
      continue;
    }

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
      saved = errno;
      close(fd);
      fd = -1;
      continue;
    }
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    rc = connect(fd, p->ai_addr, p->ai_addrlen);

    if (rc < 0 && errno == EINPROGRESS) {
      struct pollfd pfd;
      int pr;

      pfd.fd = fd;
      pfd.events = POLLOUT;
      pfd.revents = 0;

      do {
        pr = poll(&pfd, 1, timeout_ms);
      } while (pr < 0 && errno == EINTR);

      if (pr == 0) {
        saved = ETIMEDOUT;
        close(fd);
        fd = -1;
        continue;
      }
      if (pr < 0) {
        saved = errno;
        close(fd);
        fd = -1;
        continue;
      }

      {
        int soerr = 0;
        socklen_t slen = sizeof soerr;

        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) < 0) {
          saved = errno;
          close(fd);
          fd = -1;
          continue;
        }
        if (soerr != 0) {
          saved = soerr;
          close(fd);
          fd = -1;
          continue;
        }
      }
    } else if (rc < 0) {
      saved = errno;
      close(fd);
      fd = -1;
      continue;
    }

    /* 连上了：还原成阻塞模式，后续 send/recv 语义更直观 */
    (void)fcntl(fd, F_SETFL, flags);
    break;
  }

  freeaddrinfo(res);

  if (fd < 0) {
    errno = saved;
    return -1;
  }

  /* MQTT 报文通常只有几十字节，Nagle 算法会把它们攒起来再发，
   * 在我们 1kHz 的场景下最多引入 40ms 延迟。
   * TCP_NODELAY 关掉它 —— 小报文高频发送必须设。 */
  {
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
  }

  return fd;
}

/* 阻塞收满 need 字节，带超时。
 * 单用 recv 不行：TCP 是字节流，可能只给你一半。 */
static int recv_exact(int fd, uint8_t *buf, size_t need, int timeout_ms) {
  size_t got = 0;

  while (got < need) {
    struct pollfd pfd;
    int pr;
    ssize_t n;

    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    do {
      pr = poll(&pfd, 1, timeout_ms);
    } while (pr < 0 && errno == EINTR);

    if (pr == 0) {
      errno = ETIMEDOUT;
      return -1;
    }
    if (pr < 0) {
      return -1;
    }

    n = recv(fd, buf + got, need - got, 0);
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    if (n == 0) {
      /* ⚠️ TCP 里 recv 返回 0 表示「对端正常关闭」，
       * 不是超时（串口里 read 返回 0 才是超时）。 */
      errno = ECONNRESET;
      return -1;
    }
    got += (size_t)n;
  }
  return 0;
}

/* ============================================================
 * 公开接口
 * ============================================================ */

int mqtt_client_connect(mqtt_client_t *c, const char *host, uint16_t port,
                        const char *client_id, uint16_t keepalive_sec,
                        int timeout_ms) {
  uint8_t buf[MQTT_MAX_PACKET];
  uint8_t rc = 0xFF;
  uint8_t sp = 0;
  int fd;
  int len;

  if (c == NULL || host == NULL) {
    errno = EINVAL;
    return -1;
  }

  memset(c, 0, sizeof *c);
  c->fd = -1;
  c->next_packet_id = 1;

  /* broker 断开后 send 会触发 SIGPIPE，默认行为是【杀掉整个进程】。
   * 必须忽略掉，让它返回 EPIPE 由我们自己处理。 */
#ifdef SIGPIPE
  signal(SIGPIPE, SIG_IGN);
#endif

  fd = connect_with_timeout(host, port, timeout_ms);
  if (fd < 0) {
    return -1;
  }
  c->fd = fd;

  len = mqtt_build_connect(buf, sizeof buf, client_id, keepalive_sec, 1);
  if (len < 0) {
    mqtt_client_close(c);
    errno = EINVAL;
    return -1;
  }

  if (send_all(fd, buf, (size_t)len) != 0) {
    mqtt_client_close(c);
    return -1;
  }

  /* CONNACK 固定 4 字节：20 02 <session present> <return code> */
  if (recv_exact(fd, buf, 4u, timeout_ms) != 0) {
    mqtt_client_close(c);
    return -1;
  }

  if (mqtt_parse_connack(buf, 4u, &rc, &sp) != 0) {
    mqtt_client_close(c);
    errno = EPROTO;
    return -1;
  }

  if (rc != MQTT_CONNACK_OK) {
    mqtt_client_close(c);
    switch (rc) {
    case MQTT_CONNACK_BAD_PROTOCOL:
      errno = EPROTO;
      break;
    case MQTT_CONNACK_BAD_CLIENTID:
      errno = EINVAL;
      break;
    default:
      errno = EACCES;
      break;
    }
    return -1;
  }

  c->connected = 1;
  return 0;
}

void mqtt_client_close(mqtt_client_t *c) {
  if (c == NULL || c->fd < 0) {
    return;
  }

  if (c->connected) {
    uint8_t buf[2];
    int len = mqtt_build_disconnect(buf, sizeof buf);

    if (len > 0) {
      (void)send_all(c->fd, buf, (size_t)len); /* 尽力而为 */
    }
    c->connected = 0;
  }

  (void)close(c->fd);
  c->fd = -1;
  c->rx_len = 0;
}

/* ============================================================
 * 第 3 / 4 步：publish / poll
 * ============================================================ */

/* 从 socket 收出【一个完整报文】。
 *
 * 为什么不能直接 recv_exact(4)：TCP 是字节流，一次 recv 可能拿到
 * 半个包、一个半包、或两个包粘在一起。必须靠"剩余长度"切分。
 *
 * 返回：报文类型（1~14），*plen 写整包总字节数
 *       超时 / 断连 / 格式错 → -1
 */
static int recv_one_packet(mqtt_client_t *c, int timeout_ms, size_t *plen) {
  size_t have = 0;

  for (;;) {
    size_t consumed = 0;
    int type;

    /* ① 试着从已有字节里切出一个完整报文 */
    type = mqtt_parse_fixed_header(c->rx, have, &consumed);

    if (type < 0) {
      errno = EPROTO; /* 剩余长度非法 / 类型越界 */
      return -1;
    }
    if (type > 0 && consumed <= have) {
      *plen = consumed; /* 切出来了 */
      return type;
    }

    /* ② 还不够（固定头没全，或包体没收到）→ 继续收 */
    if (have >= sizeof c->rx) {
      errno = EMSGSIZE;
      return -1;
    }

    {
      struct pollfd pfd;
      int pr;
      ssize_t n;

      pfd.fd = c->fd;
      pfd.events = POLLIN;
      pfd.revents = 0;

      do {
        pr = poll(&pfd, 1, timeout_ms);
      } while (pr < 0 && errno == EINTR);

      if (pr == 0) {
        errno = ETIMEDOUT;
        return -1;
      }
      if (pr < 0) {
        return -1;
      }

      n = recv(c->fd, c->rx + have, sizeof c->rx - have, 0);

      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        return -1;
      }
      if (n == 0) {
        /* ⚠️ TCP 里 recv 返回 0 = 对端关闭，不是超时 */
        errno = ECONNRESET;
        return -1;
      }
      have += (size_t)n;
    }
  }
}

int mqtt_client_publish(mqtt_client_t *c, const char *topic,
                        const uint8_t *payload, size_t plen, int qos,
                        int timeout_ms) {
  uint8_t buf[MQTT_MAX_PACKET];
  uint16_t pid;
  int len;

  /* ---- 参数检查 ---- */
  if (c == NULL || c->fd < 0 || c->connected == 0) {
    errno = ENOTCONN;
    return -1;
  }
  if (topic == NULL) {
    errno = EINVAL;
    return -1;
  }
  if (qos != 0 && qos != 1) {
    errno = EINVAL;
    return -1;
  }
  if (payload == NULL && plen > 0u) {
    errno = EINVAL;
    return -1;
  }

  /* 组包前把包 ID 存下来，后面要拿它跟 PUBACK 比对 */
  pid = c->next_packet_id;

  /* ---- 组包 ---- */
  len = mqtt_build_publish(buf, sizeof buf, topic, payload, plen, qos, pid);
  if (len < 0) {
    errno = EINVAL;
    return -1;
  }

  /* ---- 发包 ---- */
  if (send_all(c->fd, buf, (size_t)len) != 0) {
    return -1;
  }

  /* ---- QoS0：发完就完事，不动包 ID ---- */
  if (qos == 0) {
    return 0;
  }

  /* ---- QoS1：等 PUBACK ---- */
  for (;;) {
    size_t pkt_len = 0;
    uint16_t ack_pid = 0;
    int type;

    type = recv_one_packet(c, timeout_ms, &pkt_len);
    if (type < 0) {
      return -1; /* 超时 / 断连 */
    }

    if (type != MQTT_PUBACK) {
      continue; /* PINGRESP 等，跳过继续等 */
    }

    if (mqtt_parse_puback(c->rx, pkt_len, &ack_pid) != 0) {
      errno = EPROTO;
      return -1;
    }
    if (ack_pid == pid) {
      break; /* 等到了 */
    }
    /* 包 ID 不匹配：不是这一条的确认，继续等 */
  }

  /* 确认之后才推进包 ID，且跳过 0（0 是保留值） */
  c->next_packet_id++;
  if (c->next_packet_id == 0) {
    c->next_packet_id = 1;
  }
  return 0;
}

int mqtt_client_poll(mqtt_client_t *c, int timeout_ms) {
  (void)c;
  (void)timeout_ms;
  errno = ENOSYS;
  return -1; /* TODO: 第 4 步（心跳 + 粘包统一到 rx_len） */
}