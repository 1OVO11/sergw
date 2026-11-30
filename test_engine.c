/*
 * test_engine.c - 双线程引擎单测（不需要串口，不需要硬件）
 *
 * 用内存数据源模拟"1kHz 不断来数据"，验证四件事：
 *   1. 数据不丢：读到的字节全部被解析线程消费
 *   2. 顺序不乱：校验和一致
 *   3. 不丢唤醒：不会卡死在 cond_wait
 *   4. 统计自洽：bytes_buffered + bytes_dropped == bytes_read
 *
 * 这个测试能在任何平台跑，因为它绕开了 termios。
 */
/* nanosleep 属于 POSIX，-std=c11 会定义 __STRICT_ANSI__ 把它藏起来，
 * 必须显式开特性宏（和 main.c 里的 _DEFAULT_SOURCE 同一个道理） */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "engine.h"

static int g_fail = 0;
static int g_case = 0;

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      printf("    [FAIL] %s\n", (msg));                                        \
      g_fail++;                                                                \
    }                                                                          \
  } while (0)

static void begin(const char *name) {
  g_case++;
  printf("case %d: %s\n", g_case, name);
}

/* ------------------------------------------------------------ 内存数据源 */

typedef struct {
  const uint8_t *data;
  size_t len;
  size_t pos;
  int eintr_budget; /* 还要假装几次被信号打断 */
  int max_chunk;    /* 每次最多给多少字节 */
  /* 0 = 不节流（压力测试用）；>0 = 按这个速率给，模拟串口的波特率上限。
   * 必须用真实时间节流：sched_yield() 在 Linux 上只是提示，
   * 两个线程并行跑时生产者会瞬间压满环，测不出任何东西。 */
  int rate_kbps;
  size_t pace_acc; /* 累计待付费字节，攒够一批再睡一次 */
} memsrc_t;

static void pace_sleep(const memsrc_t *s, size_t n) {
  struct timespec ts;
  long us;

  if (s->rate_kbps <= 0) {
    return;
  }
  /* 攒够 4 KiB 再睡一次，避免每 37 字节一次系统调用的开销 */
  if (s->pace_acc + n < 4096u) {
    return;
  }
  us = (long)(((s->pace_acc + n) * 1000L) / s->rate_kbps);
  if (us <= 0) {
    return;
  }
  ts.tv_sec = us / 1000000L;
  ts.tv_nsec = (us % 1000000L) * 1000L;
  nanosleep(&ts, NULL);
}

static ssize_t memsrc_read(void *ud, uint8_t *buf, size_t want) {
  memsrc_t *s = (memsrc_t *)ud;
  size_t n;

  if (s->eintr_budget > 0) {
    s->eintr_budget--;
    errno = EINTR;
    return -1;
  }

  if (s->pos >= s->len) {
    g_stop = 1; /* 数据发完 = 模拟收到 SIGINT */
    return 0;   /* 返回 0 让采集线程走"超时"分支，再看到 g_stop */
  }

  n = s->len - s->pos;
  if (n > (size_t)s->max_chunk) {
    n = (size_t)s->max_chunk;
  }
  if (n > want) {
    n = want;
  }

  memcpy(buf, s->data + s->pos, n);
  s->pos += n;
  pace_sleep(s, n);
  s->pace_acc = (s->pace_acc + n) >= 4096u ? 0 : (s->pace_acc + n);

  return (ssize_t)n;
}

/* -------------------------------------------------------------- 逐字节端 */

typedef struct {
  unsigned long long count;
  uint32_t sum;
  uint32_t xorsum;
  int slow_every; /* 每 N 字节睡 1ms，制造消费变慢 */
} sink_t;

static void sink_byte(void *ud, uint8_t b) {
  sink_t *s = (sink_t *)ud;

  s->count++;
  s->sum += b;
  s->xorsum ^= b;

  if (s->slow_every > 0 &&
      (s->count % (unsigned long long)s->slow_every) == 0) {
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 1000000; /* 1 ms */
    nanosleep(&ts, NULL);
  }
}

static void make_data(uint8_t *p, size_t len) {
  uint32_t x = 0x2468ACE1u;
  size_t i;

  for (i = 0; i < len; i++) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    p[i] = (uint8_t)(x & 0xFFu);
  }
}

/* --------------------------------------------------------------- 用例 1 */

static void test_no_loss(void) {
  enum { N = 200 * 1024 };
  static uint8_t data[N];
  memsrc_t src;
  sink_t snk;
  engine_io_t io;
  engine_stats_t st;
  uint32_t expect_sum = 0;
  uint32_t expect_xor = 0;
  size_t i;
  int rc;

  begin("200 KiB 全量不丢、顺序不乱");

  make_data(data, sizeof data);
  for (i = 0; i < sizeof data; i++) {
    expect_sum += data[i];
    expect_xor ^= data[i];
  }

  memset(&src, 0, sizeof src);
  src.data = data;
  src.len = sizeof data;
  src.eintr_budget = 5; /* 假装被打断 5 次 */
  src.max_chunk = 37;   /* 每次只给 37 字节，强制多次 read */
  src.rate_kbps = 512;  /* 512 KB/s ≈ 115200 的 44 倍，仍远慢于消费 */

  memset(&snk, 0, sizeof snk);

  io.read = memsrc_read;
  io.read_ud = &src;
  io.on_byte = sink_byte;
  io.byte_ud = &snk;

  rc = engine_run(&io, &st);

  CHECK(rc == 0, "engine_run 应返回 0");
  CHECK(snk.count == N, "消费字节数应等于发送字节数");
  CHECK(snk.sum == expect_sum, "校验和应一致");
  CHECK(snk.xorsum == expect_xor, "异或校验应一致");
  CHECK(st.bytes_read == (unsigned long long)N, "bytes_read 应等于 N");
  CHECK(st.bytes_consumed == (unsigned long long)N, "bytes_consumed 应等于 N");
  CHECK(st.io_eintr == 5, "应记录到 5 次 EINTR");

  printf("    读到 %lu 字节，消费 %lu 字节，EINTR %lu 次，环峰值 %lu\n",
         (unsigned long)st.bytes_read, (unsigned long)st.bytes_consumed,
         (unsigned long)st.io_eintr, (unsigned long)st.ring_peak);
}

/* --------------------------------------------------------------- 用例 2 */

static void test_invariant_under_pressure(void) {
  enum { N = 256 * 1024 };
  static uint8_t data[N];
  memsrc_t src;
  sink_t snk;
  engine_io_t io;
  engine_stats_t st;
  int rc;

  begin("消费变慢时：统计自洽，不静默丢");

  make_data(data, sizeof data);

  memset(&src, 0, sizeof src);
  src.data = data;
  src.len = sizeof data;
  src.max_chunk = 512; /* 大块给，逼环接近满；不节流 = 极端压力 */
  src.rate_kbps = 0;

  memset(&snk, 0, sizeof snk);
  snk.slow_every = 4096; /* 每 4096 字节睡 1ms，消费追不上生产 */

  io.read = memsrc_read;
  io.read_ud = &src;
  io.on_byte = sink_byte;
  io.byte_ud = &snk;

  rc = engine_run(&io, &st);

  CHECK(rc == 0, "engine_run 应返回 0");
  /* 核心不变量：进来的字节 = 写进环的 + 丢掉的 */
  CHECK(st.bytes_buffered + st.bytes_dropped == st.bytes_read,
        "bytes_buffered + bytes_dropped 应等于 bytes_read");
  /* 环里读出的 = 写进去的（不重复不遗漏） */
  CHECK(st.bytes_consumed == st.bytes_buffered,
        "bytes_consumed 应等于 bytes_buffered");
  CHECK(snk.count == st.bytes_consumed, "回调次数应等于消费字节数");

  printf(
      "    读到 %lu，写环 %lu，丢弃 %lu，消费 %lu，满触发 %lu 次，峰值 %lu\n",
      (unsigned long)st.bytes_read, (unsigned long)st.bytes_buffered,
      (unsigned long)st.bytes_dropped, (unsigned long)st.bytes_consumed,
      (unsigned long)st.full_events, (unsigned long)st.ring_peak);
}

/* --------------------------------------------------------------- 用例 3 */

static void test_slow_source(void) {
  enum { N = 9000 }; /* 约 1 秒的 1kHz 数据量 */
  static uint8_t data[N];
  memsrc_t src;
  sink_t snk;
  engine_io_t io;
  engine_stats_t st;
  int rc;

  begin("数据零散到达（每次 1 字节）也能完整收齐");

  make_data(data, sizeof data);

  memset(&src, 0, sizeof src);
  src.data = data;
  src.len = sizeof data;
  src.max_chunk = 1; /* 一次一个字节，最坏情况 */
  src.rate_kbps = 0;

  memset(&snk, 0, sizeof snk);

  io.read = memsrc_read;
  io.read_ud = &src;
  io.on_byte = sink_byte;
  io.byte_ud = &snk;

  rc = engine_run(&io, &st);

  CHECK(rc == 0, "engine_run 应返回 0");
  CHECK(snk.count == N, "1 字节 1 次也应全部收到");
  CHECK(st.bytes_dropped == 0, "这种节奏不应该丢任何字节");

  printf("    1 字节/次 × %d 次，全部到达，丢弃 %lu\n", N,
         (unsigned long)st.bytes_dropped);
}

int main(void) {
  printf("=== engine unit tests (no hardware) ===\n");

  test_no_loss();
  test_invariant_under_pressure();
  test_slow_source();

  printf("=== %d cases, %d failed ===\n", g_case, g_fail);
  return (g_fail == 0) ? 0 : 1;
}