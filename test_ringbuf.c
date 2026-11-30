/*
 * test_ringbuf.c - 环形缓冲单元测试（不需要线程）
 *
 * 最关键的是第 6 项：拿一个"笨但显然正确"的参考实现对拍。
 * 两个独立实现同步跑 10 万次随机读写，结果必须逐字节一致 ——
 * 这比人工枚举边界情况更容易抓到回绕和满/空判定的错误。
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ringbuf.h"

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

/* ---------------- 1. 初始化参数校验 ---------------- */
static void test_init(void) {
  ringbuf_t rb;
  uint8_t storage[16];

  begin("初始化参数校验");

  CHECK(ringbuf_init(&rb, storage, 16) == 0, "容量 16 应当成功");
  CHECK(ringbuf_init(&rb, storage, 0) == -1, "容量 0 应当失败");
  CHECK(ringbuf_init(&rb, storage, 12) == -1, "非 2 的幂应当失败");
  CHECK(ringbuf_init(&rb, storage, 3) == -1, "非 2 的幂应当失败");
  CHECK(ringbuf_init(NULL, storage, 16) == -1, "rb 为 NULL 应当失败");
  CHECK(ringbuf_init(&rb, NULL, 16) == -1, "storage 为 NULL 应当失败");
}

/* ---------------- 2. 空缓冲读 ---------------- */
static void test_empty_read(void) {
  ringbuf_t rb;
  uint8_t storage[16];
  uint8_t out[8];

  begin("空缓冲读返回 0");
  (void)ringbuf_init(&rb, storage, 16);

  CHECK(ringbuf_read(&rb, out, sizeof out) == 0, "空读应为 0");
  CHECK(ringbuf_used(&rb) == 0, "used 应为 0");
  CHECK(ringbuf_free_space(&rb) == 16, "free 应为 16");
  CHECK(ringbuf_capacity(&rb) == 16, "capacity 应为 16");
}

/* ---------------- 3. 写满与丢弃计数 ---------------- */
static void test_full(void) {
  ringbuf_t rb;
  uint8_t storage[8];
  uint8_t in[5] = {1, 2, 3, 4, 5};

  begin("写满后丢弃，计数准确");
  (void)ringbuf_init(&rb, storage, 8);

  CHECK(ringbuf_write(&rb, in, 5) == 5, "第一次写 5");
  CHECK(ringbuf_write(&rb, in, 5) == 3, "空间只剩 3，应部分写入");
  CHECK(ringbuf_write(&rb, in, 5) == 0, "满了应为 0");

  CHECK(ringbuf_used(&rb) == 8, "used 应为 8");
  CHECK(rb.written == 8, "written 应为 8");
  CHECK(rb.dropped == (5u - 3u) + 5u, "dropped 应为 2 + 5");
  CHECK(rb.full_events == 2u, "full_events 应为 2");

  /* 不变量：尝试写入的总字节 = 成功 + 丢弃 */
  CHECK(5u + 5u + 5u == rb.written + rb.dropped,
        "written + dropped 应等于总尝试");
}

/* ---------------- 4. 回绕正确性 ---------------- */
static void test_wrap(void) {
  ringbuf_t rb;
  uint8_t storage[8];
  uint8_t out[8];
  char expect[8] = {'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L'};

  begin("指针回绕后数据顺序正确");
  (void)ringbuf_init(&rb, storage, 8);

  /* 写 6 读 4：head=6 tail=4 used=2（剩 E F） */
  CHECK(ringbuf_write(&rb, "ABCDEF", 6) == 6, "写 ABCDEF");
  CHECK(ringbuf_read(&rb, out, 4) == 4, "读 4");
  CHECK(memcmp(out, "ABCD", 4) == 0, "前 4 字节应为 ABCD");
  CHECK(ringbuf_used(&rb) == 2, "used 应为 2");

  /* 再写 6：6..11，跨过末尾回绕到开头 */
  CHECK(ringbuf_write(&rb, "GHIJKL", 6) == 6, "写入跨边界");

  /* 读出：应是 E F G H I J K L */
  CHECK(ringbuf_read(&rb, out, 8) == 8, "应读出 8 字节");
  CHECK(memcmp(out, expect, 8) == 0, "回绕后顺序错误");
  CHECK(ringbuf_used(&rb) == 0, "读完应为空");
}

/* ---------------- 5. 极小容量边界 ---------------- */
static void test_tiny(void) {
  ringbuf_t rb;
  uint8_t storage[2];
  uint8_t out[4];
  int i;

  begin("容量 1 与 2 的边界");
  (void)ringbuf_init(&rb, storage, 1);

  CHECK(ringbuf_write(&rb, "A", 1) == 1, "写满容量 1");
  CHECK(ringbuf_write(&rb, "B", 1) == 0, "满了应为 0");
  CHECK(ringbuf_read(&rb, out, 4) == 1, "读出 1 字节");
  CHECK(out[0] == 'A', "内容应为 A");

  for (i = 0; i < 10; i++) {
    CHECK(ringbuf_write(&rb, "X", 1) == 1, "反复写 1 字节");
    CHECK(ringbuf_read(&rb, out, 1) == 1, "反复读 1 字节");
    CHECK(out[0] == 'X', "内容一致");
  }

  (void)ringbuf_init(&rb, storage, 2);
  CHECK(ringbuf_write(&rb, "AB", 2) == 2, "写满容量 2");
  CHECK(ringbuf_read(&rb, out, 2) == 2, "读 2 字节");
  CHECK(memcmp(out, "AB", 2) == 0, "内容应为 AB");
}

/* ---------------- 6. 与参考实现对拍 ---------------- */
#define REF_CAP 64

static uint8_t g_ref[REF_CAP];
static size_t g_ref_head;
static size_t g_ref_tail;
static size_t g_ref_dropped;

static size_t ref_write(const uint8_t *s, size_t len) {
  size_t space = REF_CAP - (g_ref_head - g_ref_tail);
  size_t n = (len < space) ? len : space;
  size_t i;

  for (i = 0; i < n; i++) {
    g_ref[(g_ref_head + i) % REF_CAP] = s[i]; /* 故意用取模，写法"笨"但正确 */
  }
  g_ref_head += n;
  g_ref_dropped += len - n;
  return n;
}

static size_t ref_read(uint8_t *d, size_t len) {
  size_t avail = g_ref_head - g_ref_tail;
  size_t n = (len < avail) ? len : avail;
  size_t i;

  for (i = 0; i < n; i++) {
    d[i] = g_ref[(g_ref_tail + i) % REF_CAP];
  }
  g_ref_tail += n;
  return n;
}

static uint32_t g_seed = 0x12345678u;

static uint32_t xorshift(void) {
  g_seed ^= g_seed << 13;
  g_seed ^= g_seed >> 17;
  g_seed ^= g_seed << 5;
  return g_seed;
}

static void test_against_reference(void) {
  ringbuf_t rb;
  uint8_t storage[REF_CAP];
  int iter;
  int bad = 0;

  begin("随机读写 10 万次，与参考实现逐字节对拍");

  (void)ringbuf_init(&rb, storage, REF_CAP);
  g_ref_head = 0;
  g_ref_tail = 0;
  g_ref_dropped = 0;
  g_seed = 0x12345678u; /* 固定种子：失败可复现 */

  for (iter = 0; iter < 100000 && bad == 0; iter++) {
    if ((xorshift() & 1u) == 0u) {
      uint8_t src[32];
      size_t len = (size_t)(xorshift() % sizeof src) + 1u;
      size_t i;
      size_t a;
      size_t b;

      for (i = 0; i < len; i++) {
        src[i] = (uint8_t)(xorshift() & 0xFFu);
      }
      a = ringbuf_write(&rb, src, len);
      b = ref_write(src, len);
      if (a != b) {
        printf("    [FAIL] iter %d: write 返回 %lu, 参考 %lu\n", iter,
               (unsigned long)a, (unsigned long)b);
        bad = 1;
      }
    } else {
      uint8_t da[32];
      uint8_t db[32];
      size_t len = (size_t)(xorshift() % sizeof da) + 1u;
      size_t a;
      size_t b;

      memset(da, 0, sizeof da);
      memset(db, 0, sizeof db);

      a = ringbuf_read(&rb, da, len);
      b = ref_read(db, len);
      if (a != b) {
        printf("    [FAIL] iter %d: read 返回 %lu, 参考 %lu\n", iter,
               (unsigned long)a, (unsigned long)b);
        bad = 1;
      } else if (a > 0 && memcmp(da, db, a) != 0) {
        printf("    [FAIL] iter %d: 读出的 %lu 字节内容不一致\n", iter,
               (unsigned long)a);
        bad = 1;
      }
    }
  }

  CHECK(bad == 0, "对拍过程中出现分歧");
  CHECK(ringbuf_used(&rb) == g_ref_head - g_ref_tail, "结束时 used 不一致");
  CHECK(rb.dropped == (unsigned long long)g_ref_dropped,
        "结束时 dropped 不一致");
}
/* ---------------- 7. 覆盖最旧：满时保留最新数据 ---------------- */
static void test_overwrite_keeps_newest(void) {
  ringbuf_t rb = {0};
  uint8_t storage[8];
  uint8_t out[16];

  begin("覆盖最旧策略：满时保留最新数据");

  CHECK(ringbuf_init_ex(&rb, storage, 8, RB_OVERWRITE) == 0, "init 应成功");
  CHECK(ringbuf_policy(&rb) == RB_OVERWRITE, "策略应为 RB_OVERWRITE");

  CHECK(ringbuf_write(&rb, "ABCDEF", 6) == 6, "第一次写 6");
  /* 再写 6：容量只有 8，应覆盖最旧的 4 字节 */
  CHECK(ringbuf_write(&rb, "GHIJKL", 6) == 6, "覆盖模式下返回值总是 len");
  CHECK(rb.overwritten == 4, "overwritten 应为 4");
  CHECK(rb.full_events == 1, "full_events 应为 1");
  CHECK(ringbuf_used(&rb) == 8, "used 应为 8");

  CHECK(ringbuf_read(&rb, out, 16) == 8, "应读出 8 字节");
  CHECK(memcmp(out, "EFGHIJKL", 8) == 0, "应保留最新 8 字节 EFGHIJKL");

  ringbuf_deinit(&rb);
}

/* ---------------- 8. 覆盖最旧：单次写入超过容量 ---------------- */
static void test_overwrite_len_gt_cap(void) {
  ringbuf_t rb = {0};
  uint8_t storage[8];
  uint8_t out[8];

  begin("覆盖最旧策略：单次写入超过容量只保留末尾");

  CHECK(ringbuf_init_ex(&rb, storage, 8, RB_OVERWRITE) == 0, "init 应成功");

  CHECK(ringbuf_write(&rb, "0123456789ABCDEF", 16) == 8,
        "应只保留容量大小的字节");
  CHECK(rb.overwritten == 8, "overwritten 应为 8（前 8 字节被丢）");
  CHECK(ringbuf_used(&rb) == 8, "used 应为 8");

  CHECK(ringbuf_read(&rb, out, 8) == 8, "应读出 8 字节");
  CHECK(memcmp(out, "89ABCDEF", 8) == 0, "应保留最后 8 字节 89ABCDEF");

  ringbuf_deinit(&rb);
}

/* ---------------- 9. 两种策略的返回值语义差异 ---------------- */
static void test_policy_semantics(void) {
  ringbuf_t rb = {0};
  uint8_t storage[8];
  uint8_t in[5] = {1, 2, 3, 4, 5};

  begin("丢新 vs 覆盖：写满后的返回值语义不同");

  CHECK(ringbuf_init(&rb, storage, 8) == 0, "默认 init 应成功");
  CHECK(ringbuf_policy(&rb) == RB_DROP_NEW, "默认策略应为 RB_DROP_NEW");

  CHECK(ringbuf_write(&rb, in, 5) == 5, "第一次写 5");
  CHECK(ringbuf_write(&rb, in, 5) == 3, "丢新模式下应部分写入");
  CHECK(ringbuf_write(&rb, in, 5) == 0, "满了应返回 0");
  CHECK(rb.overwritten == 0, "丢新模式 overwritten 应始终为 0");
  CHECK(rb.dropped == (5u - 3u) + 5u, "丢新模式 dropped 应准确");

  ringbuf_deinit(&rb);
}

int main(void) {
  printf("=== ringbuf unit tests ===\n");

  test_init();
  test_empty_read();
  test_full();
  test_wrap();
  test_tiny();
  test_against_reference();
  test_overwrite_keeps_newest();
  test_overwrite_len_gt_cap();
  test_policy_semantics();

  printf("=== %d cases, %d failed ===\n", g_case, g_fail);
  return (g_fail == 0) ? 0 : 1;
}