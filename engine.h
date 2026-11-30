#ifndef ENGINE_H
#define ENGINE_H

// #include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

// extern volatile sig_atomic_t g_stop;
extern _Atomic int g_stop; // 全局停止标志

// 读回调函数类型
typedef ssize_t (*engine_read_fn)(void *ud, uint8_t *buf, size_t len);

// 单字节回调函数类型
typedef void (*engine_byte_fn)(void *ud, uint8_t b);

// IO配置结构体
typedef struct {
  engine_read_fn read;    // 底层读接口回调
  void *read_ud;          // 给reads回调使用的用户数据
  engine_byte_fn on_byte; // 单字节分发回调
  void *byte_ud;          // 给on_byte回调使用的用户数据
} engine_io_t;

typedef struct {
  unsigned long long io_reads;    // 读调用总次数
  unsigned long long io_timeouts; // 读超时次数
  unsigned long long io_eintr;    // 读被信号中断次数
  unsigned long long io_errors;   // IO错误次数
  unsigned long long bytes_read;  // 底层累计读取字节总数

  unsigned long long bytes_buffered; // 当前缓冲区缓存字节数
  unsigned long long bytes_dropped;  // 缓冲区满时丢弃的字节总数
  unsigned long long full_events;    // 缓冲区满触发事件次数
  unsigned long long ring_peak;      // 缓冲区历史最高占用峰值
  unsigned long long bytes_consumed; // 上层回调消费的字节总数
} engine_stats_t;

// 引擎主运行入口
int engine_run(const engine_io_t *io, engine_stats_t *out);

#endif // ENGINE_H
