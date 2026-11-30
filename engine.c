#include "engine.h"
#include "ringbuf.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#define RING_CAP (32u * 1024u)
#define READ_CHUNK 512u

// volatile sig_atomic_t g_stop = 0;

_Atomic int g_stop = 0;

typedef struct {
  const engine_io_t *io; // 指向engine_t的指针
  ringbuf_t *rb;         // 指向环形缓冲区的指针
  pthread_mutex_t mtx;   // 互斥锁
  pthread_cond_t cv;     // 条件变量
  engine_stats_t *st;    // 指向engine_stats_t的指针
} engine_ctx_t;

static uint8_t g_storage[RING_CAP];
static ringbuf_t g_rb;

// 采集线程，负责从IO读取数据，写入环形缓冲区，唤醒消费线程
static void *capture_fn(void *arg) {
  engine_ctx_t *c = (engine_ctx_t *)arg;
  uint8_t buf[READ_CHUNK]; // 单次读取的临时缓冲区

  while (!g_stop) {
    ssize_t n = c->io->read(c->io->read_ud, buf, sizeof buf);
    c->st->io_reads++;

    if (n > 0) { // 读到有效数据，n为字节数
      size_t w = ringbuf_write(c->rb, buf, (size_t)n);

      c->st->bytes_read += (unsigned long long)n;
      c->st->bytes_buffered += (unsigned long long)w;

      if (w < (size_t)n) {
        c->st->bytes_dropped += (unsigned long long)((size_t)n - w);
      }
      // 更新环形缓冲区历史最大占用峰值
      {
        size_t used = ringbuf_used(c->rb);
        if (used > c->st->ring_peak) {
          c->st->ring_peak = (unsigned long long)used;
        }
      }
      // 加锁，发送条件信号，唤醒一个等待在cv上的消费线程
      pthread_mutex_lock(&c->mtx);
      pthread_cond_signal(&c->cv);
      pthread_mutex_unlock(&c->mtx);
    } else if (n == 0) { // 超时
      c->st->io_timeouts++;
    } else if (errno == EINTR) { // 被信号中断
      c->st->io_eintr++;
    } else if (errno == EAGAIN ||
               errno == EWOULDBLOCK) { // 非阻塞IO，当前无数据
      continue;
    } else {
      c->st->io_errors++;
      fprintf(stderr, "[error] source read: %s\n", strerror(errno));
      g_stop = 1;
      break;
    }
    pthread_mutex_lock(&c->mtx);
    pthread_cond_broadcast(&c->cv);
    pthread_mutex_unlock(&c->mtx);
  }
  return NULL;
}
// 消费线程，阻塞等待缓冲区数据，取出字节交给上层回调on_byte
static void *parse_fn(void *arg) {
  engine_ctx_t *c = (engine_ctx_t *)arg;
  uint8_t buf[READ_CHUNK];

  for (;;) {
    size_t used;  // 当前缓冲区一使用字节数
    int stopping; // 是否收到停止标记

    pthread_mutex_lock(&c->mtx);
    // 必须 while 而不是 if ， 虚假唤醒会让 if 漏过去
    while (ringbuf_used(c->rb) == 0 && !g_stop) {
      pthread_cond_wait(&c->cv, &c->mtx);
    }
    used = ringbuf_used(c->rb);
    stopping = (g_stop != 0);
    pthread_mutex_unlock(&c->mtx);

    if (used == 0 && stopping) {
      break;
    }

    {
      size_t got = ringbuf_read(c->rb, buf, sizeof buf); // 实际读到数据
      size_t i;

      if (got == 0) {
        if (stopping) { // 停止+读不到数据，退出
          break;
        }
        continue;
      }
      // 统计消费字节数
      c->st->bytes_consumed += (unsigned long long)got;
      for (i = 0; i < got; i++) { // 逐字节回调交给上层处理
        c->io->on_byte(c->io->byte_ud, buf[i]);
      }
    }
  }
  return NULL;
}
// 引擎主入口，初始化资源+启动采集，消费+加等待线程结束+回收资源
int engine_run(const engine_io_t *io, engine_stats_t *out) {
  static engine_ctx_t c;
  pthread_t th_cap; // 采集线程句柄
  pthread_t th_par; // 消费线程句柄
  int cap_ok = 0;   // 采集线程是否创建成功
  int par_ok = 0;   // 消费线程是否创建成功

  if (io == NULL || out == NULL || io->read == NULL || io->on_byte == NULL) {
    return -1;
  }
  // 初始化结构体
  memset(out, 0, sizeof *out);
  // 重置全局停止标志
  g_stop = 0;
  // 初始化全局环形缓冲区
  if (ringbuf_init(&g_rb, g_storage, RING_CAP) != 0) {
    return -1;
  }
  // 填充上下文，IO接口，环形缓冲，统计输出
  c.io = io;
  c.rb = &g_rb;
  c.st = out;

  pthread_mutex_init(&c.mtx, NULL);
  pthread_cond_init(&c.cv, NULL); // 初始化条件变量
  // 创建采集线程
  if (pthread_create(&th_cap, NULL, capture_fn, &c) == 0) {
    cap_ok = 1;
  } else {
    fprintf(stderr, "[error] pthread_create(capture) failed\n");
  }
  // 采集线程创建成功，才创建解析线程
  if (cap_ok) {
    if (pthread_create(&th_par, NULL, parse_fn, &c) == 0) {
      par_ok = 1;
    } else {
      fprintf(stderr, "[error] pthread_create(parse) failed\n");
      g_stop = 1; // 让采集线程也停
      // 广播唤醒等待的线程
      pthread_mutex_lock(&c.mtx);
      pthread_cond_broadcast(&c.cv);
      pthread_mutex_unlock(&c.mtx);
    }
  }
  // 阻塞等待采集线程退出
  if (cap_ok) {
    pthread_join(th_cap, NULL);
  }
  // 阻塞等待解析线程退出
  if (par_ok) {
    pthread_join(th_par, NULL);
  }

  pthread_cond_destroy(&c.cv);   // 销毁条件变量
  pthread_mutex_destroy(&c.mtx); // 销毁锁

  out->full_events = g_rb.full_events;
  // 检查两个线程是否都能正常创建
  return (cap_ok && par_ok) ? 0 : -1;
}