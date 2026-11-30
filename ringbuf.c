/* ringbuf.c - 单生产者单消费者字节环（SPSC） */

#include "ringbuf.h"

#include <string.h>

static int is_pow2(size_t v) { return (v != 0) && ((v & (v - 1)) == 0); }

int ringbuf_init(ringbuf_t *rb, void *storage, size_t cap) {
  return ringbuf_init_ex(rb, storage, cap, RB_DROP_NEW);
}

int ringbuf_init_ex(ringbuf_t *rb, void *storage, size_t cap,
                    rb_policy_t policy) {
  if (rb == NULL || storage == NULL || !is_pow2(cap)) {
    return -1;
  }
  if (policy != RB_DROP_NEW && policy != RB_OVERWRITE) {
    return -1;
  }

  /* 重建 mutex 前先看是不是已初始化过（magic 只对零初始化的结构体可靠） */
  if (rb->magic == RB_MAGIC) {
    pthread_mutex_destroy(&rb->mtx);
    rb->magic = 0;
  }

  rb->buf = (uint8_t *)storage;
  rb->cap = cap;
  rb->mask = cap - 1;
  rb->policy = policy;
  rb->written = 0;
  rb->dropped = 0;
  rb->overwritten = 0;
  rb->full_events = 0;

  atomic_store_explicit(&rb->head, 0, memory_order_relaxed);
  atomic_store_explicit(&rb->tail, 0, memory_order_relaxed);

  if (pthread_mutex_init(&rb->mtx, NULL) != 0) {
    return -1;
  }
  rb->magic = RB_MAGIC;
  return 0;
}

void ringbuf_deinit(ringbuf_t *rb) {
  if (rb != NULL && rb->magic == RB_MAGIC) {
    pthread_mutex_destroy(&rb->mtx);
    rb->magic = 0;
  }
}

/* 把 [pos, pos+n) 这段环上地址拷出来（处理回绕） */
static void rb_copy_out(void *dst, const uint8_t *buf, size_t cap, size_t mask,
                        size_t pos, size_t n) {
  size_t off = pos & mask;
  size_t first = cap - off;

  if (first > n) {
    first = n;
  }
  memcpy((uint8_t *)dst, buf + off, first);
  if (n > first) {
    memcpy((uint8_t *)dst + first, buf, n - first);
  }
}

/* 把 src 的 n 字节写进环上 [pos, pos+n) */
static void rb_copy_in(uint8_t *buf, size_t cap, size_t mask, size_t pos,
                       const uint8_t *src, size_t n) {
  size_t off = pos & mask;
  size_t first = cap - off;

  if (first > n) {
    first = n;
  }
  memcpy(buf + off, src, first);
  if (n > first) {
    memcpy(buf, src + first, n - first);
  }
}

/* ------------------------------------------------- 丢弃新数据（无锁 SPSC） */

static size_t write_drop_new(ringbuf_t *rb, const uint8_t *s, size_t len) {
  size_t h;
  size_t t;
  size_t space;
  size_t n;

  /* head 只有我自己写，relaxed 够；tail 由读者写，必须 acquire
   * 才能保证"读到 tail 之后，读者腾出的空间是真可用的" */
  h = atomic_load_explicit(&rb->head, memory_order_relaxed);
  t = atomic_load_explicit(&rb->tail, memory_order_acquire);

  space = rb->cap - (h - t);

  if (space == 0) {
    rb->dropped += (unsigned long long)len;
    rb->full_events++;
    return 0;
  }

  /* 满时"写多少算多少"：字节流层面没有帧边界，只能部分写入。
   * 代价是下游会看到半帧 -> CRC 错误，但那正好是数据真的丢了的证据。 */
  n = (len < space) ? len : space;

  rb_copy_in(rb->buf, rb->cap, rb->mask, h, s, n);

  /* release：确保上面的数据拷贝对读者可见，才发布新的 head */
  atomic_store_explicit(&rb->head, h + n, memory_order_release);

  rb->written += (unsigned long long)n;
  if (n < len) {
    rb->dropped += (unsigned long long)(len - n);
    rb->full_events++;
  }
  return n;
}

static size_t read_drop_new(ringbuf_t *rb, uint8_t *d, size_t len) {
  size_t t;
  size_t h;
  size_t avail;
  size_t n;

  t = atomic_load_explicit(&rb->tail, memory_order_relaxed);
  h = atomic_load_explicit(&rb->head, memory_order_acquire);

  avail = h - t;
  if (avail == 0) {
    return 0; /* 空：不阻塞，由线程层负责等待 */
  }

  n = (len < avail) ? len : avail;
  rb_copy_out(d, rb->buf, rb->cap, rb->mask, t, n);
  atomic_store_explicit(&rb->tail, t + n, memory_order_release);

  return n;
}

/* --------------------------------------------------- 覆盖最旧（需加锁） */

static size_t write_overwrite(ringbuf_t *rb, const uint8_t *s, size_t len) {
  size_t h;
  size_t t;
  size_t space;
  size_t need;
  size_t ret;

  if (len == 0) {
    return 0;
  }

  pthread_mutex_lock(&rb->mtx);

  /* 单次写入超过容量：只保留最后 cap 字节，前面的直接算被覆盖 */
  if (len > rb->cap) {
    size_t skip = len - rb->cap;
    s += skip;
    len = rb->cap;
    rb->overwritten += (unsigned long long)skip;
    rb->full_events++;
  }

  h = atomic_load_explicit(&rb->head, memory_order_relaxed);
  t = atomic_load_explicit(&rb->tail, memory_order_relaxed);
  space = rb->cap - (h - t);

  if (space < len) {
    need = len - space;
    /* 写者推进 tail = 主动丢弃最旧数据。这一步正是"破坏 SPSC 前提"
     * 的地方，所以整个模式必须持锁。 */
    t = t + need;
    atomic_store_explicit(&rb->tail, t, memory_order_release);
    rb->overwritten += (unsigned long long)need;
    rb->full_events++;
  }

  rb_copy_in(rb->buf, rb->cap, rb->mask, h, s, len);
  atomic_store_explicit(&rb->head, h + len, memory_order_release);
  rb->written += (unsigned long long)len;

  ret = len;
  pthread_mutex_unlock(&rb->mtx);
  return ret;
}

static size_t read_overwrite(ringbuf_t *rb, uint8_t *d, size_t len) {
  size_t t;
  size_t h;
  size_t avail;
  size_t n;

  pthread_mutex_lock(&rb->mtx);

  t = atomic_load_explicit(&rb->tail, memory_order_relaxed);
  h = atomic_load_explicit(&rb->head, memory_order_relaxed);
  avail = h - t;

  if (avail == 0) {
    pthread_mutex_unlock(&rb->mtx);
    return 0;
  }

  n = (len < avail) ? len : avail;
  rb_copy_out(d, rb->buf, rb->cap, rb->mask, t, n);
  atomic_store_explicit(&rb->tail, t + n, memory_order_release);

  pthread_mutex_unlock(&rb->mtx);
  return n;
}

/* ------------------------------------------------------------- 对外接口 */

size_t ringbuf_write(ringbuf_t *rb, const void *src, size_t len) {
  if (rb == NULL || src == NULL || len == 0) {
    return 0;
  }
  if (rb->policy == RB_OVERWRITE) {
    return write_overwrite(rb, (const uint8_t *)src, len);
  }
  return write_drop_new(rb, (const uint8_t *)src, len);
}

size_t ringbuf_read(ringbuf_t *rb, void *dst, size_t len) {
  if (rb == NULL || dst == NULL || len == 0) {
    return 0;
  }
  if (rb->policy == RB_OVERWRITE) {
    return read_overwrite(rb, (uint8_t *)dst, len);
  }
  return read_drop_new(rb, (uint8_t *)dst, len);
}

size_t ringbuf_used(const ringbuf_t *rb) {
  size_t h;
  size_t t;

  if (rb == NULL) {
    return 0;
  }
  h = atomic_load_explicit(&rb->head, memory_order_acquire);
  t = atomic_load_explicit(&rb->tail, memory_order_acquire);
  return h - t;
}

size_t ringbuf_free_space(const ringbuf_t *rb) {
  if (rb == NULL) {
    return 0;
  }
  return rb->cap - ringbuf_used(rb);
}

size_t ringbuf_capacity(const ringbuf_t *rb) {
  return (rb == NULL) ? 0 : rb->cap;
}

rb_policy_t ringbuf_policy(const ringbuf_t *rb) {
  return (rb == NULL) ? RB_DROP_NEW : rb->policy;
}