#ifndef RINGBUF_H
#define RINGBUF_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  RB_DROP_NEW = 0, // 满时丢弃新数据（无锁）
  RB_OVERWRITE = 1 // 满时覆盖最旧数据（加锁）
} rb_policy_t; // 两种满策略：串口协议，流式解析用丢新，传感器，实时采集用覆旧

#define RB_MAGIC 0x52425350u // RBSP 命名，用于合理性检测

typedef struct {
  uint8_t *buf; // 上层给的内存
  size_t cap;   // 缓冲区容量，必须是 2 的幂
  size_t mask;  // cap - 1 ，用于取模运算
  rb_policy_t policy;

  _Atomic size_t head; // 累计写入字节数
  _Atomic size_t tail; // 累计读出/让出字节数

  pthread_mutex_t mtx; // 仅 RB_OVERWRITE 使用
  unsigned int magic;  // == RB_MAGIC 表示 mtx 已初始化

  /* 统计：写者修改 */
  unsigned long long written;     // 累计成功写入字节
  unsigned long long dropped;     // 丢新策略下丢弃的字节
  unsigned long long overwritten; // 覆盖策略下被覆盖的字节
  unsigned long long full_events; // 触发"满"的次数
} ringbuf_t;

int ringbuf_init(ringbuf_t *rb, void *storage, size_t cap); // 默认丢新

// 指定策略，rb 必须是零初始化或已用本函数初始化过的结构体
int ringbuf_init_ex(ringbuf_t *rb, void *storage, size_t cap,
                    rb_policy_t policy);

// 销毁内部资源（主要是 mutex）。调用后需重新 init 才能使用
void ringbuf_deinit(ringbuf_t *rb);

// 返回实际写入字节数。DROP_NEW 下可能小于 len；OVERWRITE 下总是 == len
size_t ringbuf_write(ringbuf_t *rb, const void *src, size_t len);

// 返回实际读出字节数
size_t ringbuf_read(ringbuf_t *rb, void *dst, size_t len);

size_t ringbuf_used(const ringbuf_t *rb);       // 已存字节
size_t ringbuf_free_space(const ringbuf_t *rb); // 剩余空间
size_t ringbuf_capacity(const ringbuf_t *rb);
rb_policy_t ringbuf_policy(const ringbuf_t *rb);

#endif /* RINGBUF_H */