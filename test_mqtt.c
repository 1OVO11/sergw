/* test_mqtt.c - mqtt 编码器单元测试（纯函数，不碰网络）
 *
 * 覆盖三件事：
 *   1. 剩余长度变长编码的全部边界值 + 往返一致
 *   2. 各类报文的**逐字节**比对
 *   3. 解包：整包 / 半包 / 粘包 / 容量不足
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>

#include "mqtt.h"

static int g_pass = 0;
static int g_fail = 0;

static void ok(const char *name)
{
    printf("  [ OK ] %s\n", name);
    g_pass++;
}

static void bad(const char *name, const char *why)
{
    printf("  [FAIL] %s  (%s)\n", name, why);
    g_fail++;
}

static void dump(const char *label, const uint8_t *b, size_t n)
{
    size_t i;

    printf("           %s (%lu 字节):", label, (unsigned long)n);
    for (i = 0; i < n; i++) {
        printf(" %02X", b[i]);
    }
    printf("\n");
}

/* 逐字节比对 */
static void expect_bytes(const char *name,
                         const uint8_t *got, size_t gotn,
                         const uint8_t *want, size_t wantn)
{
    if (gotn == wantn && (wantn == 0u || memcmp(got, want, wantn) == 0)) {
        ok(name);
        return;
    }
    bad(name, "字节序列不一致");
    dump("实际", got, gotn);
    dump("期望", want, wantn);
}

static void expect_int(const char *name, long got, long want)
{
    if (got == want) {
        ok(name);
        return;
    }
    printf("  [FAIL] %s  (实际 %ld，期望 %ld)\n", name, got, want);
    g_fail++;
}

/* ============ 1. 剩余长度编码 ============ */

static void test_remaining_length(void)
{
    uint8_t    buf[8];
    uint32_t   back;
    int        n;
    int        i;

    static const struct {
        uint32_t v;
        uint8_t  enc[4];
        int      len;
    } cases[] = {
        { 0u,          { 0x00 },               1 },
        { 127u,        { 0x7F },               1 },
        { 128u,        { 0x80, 0x01 },         2 },
        { 16383u,      { 0xFF, 0x7F },         2 },
        { 16384u,      { 0x80, 0x80, 0x01 },   3 },
        { 2097151u,    { 0xFF, 0xFF, 0x7F },   3 },
        { 2097152u,    { 0x80, 0x80, 0x80, 0x01 }, 4 },
        { 268435455u,  { 0xFF, 0xFF, 0xFF, 0x7F }, 4 },
    };

    printf("\n--- 剩余长度编码 ---\n");

    for (i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        n = mqtt_encode_remaining_length(buf, cases[i].v);
        expect_int("encode 字节数", n, cases[i].len);
        expect_bytes("encode 内容", buf, (size_t)n,
                     cases[i].enc, (size_t)cases[i].len);

        /* 往返 */
        n = mqtt_decode_remaining_length(buf, (size_t)cases[i].len, &back);
        expect_int("decode 消耗字节数", n, cases[i].len);
        if (back == cases[i].v) {
            ok("往返一致");
        } else {
            bad("往返一致", "解出来的值不对");
        }
    }

    /* 超上限必须拒绝 */
    expect_int("len 超上限返回 -1",
               mqtt_encode_remaining_length(buf, 268435456u), -1);

    /* 解码：数据不够 */
    buf[0] = 0x80;      /* 最高位为 1，说明还有后续，但只剩 1 字节 */
    expect_int("decode 数据不够返回 -1",
               mqtt_decode_remaining_length(buf, 1, &back), -1);

    /* 解码：5 个字节还没结束 —— 非法 */
    memset(buf, 0x80, sizeof buf);
    expect_int("decode 超过 4 字节返回 -1",
               mqtt_decode_remaining_length(buf, 5, &back), -1);
}

/* ============ 2. 组包逐字节比对 ============ */

static void test_connect(void)
{
    uint8_t buf[64];
    int     n;

    /* client_id="sergw01"(7) keepalive=60 clean=1
     * 可变头 10 + 载荷 9 = 剩余长度 19 = 0x13，总长 21 */
    static const uint8_t want[] = {
        0x10, 0x13,
        0x00, 0x04, 'M', 'Q', 'T', 'T',
        0x04, 0x02, 0x00, 0x3C,
        0x00, 0x07, 's', 'e', 'r', 'g', 'w', '0', '1'
    };

    printf("\n--- CONNECT ---\n");

    n = mqtt_build_connect(buf, sizeof buf, "sergw01", 60u, 1);
    expect_int("返回总长度", n, 21);
    expect_bytes("逐字节一致", buf, (size_t)n, want, sizeof want);

    /* 容量刚好差 1 字节 -> 必须失败 */
    expect_int("容量不足返回 -1",
               mqtt_build_connect(buf, 20u, "sergw01", 60u, 1), -1);
}

static void test_publish(void)
{
    uint8_t buf[128];
    int     n;

    static const uint8_t want_qos0[] = {
        0x30, 0x14,
        0x00, 0x0D, 'g','w','/','d','e','v','0','1','/','d','a','t','a',
        'h','e','l','l','o'
    };
    static const uint8_t want_qos1[] = {
        0x32, 0x16,
        0x00, 0x0D, 'g','w','/','d','e','v','0','1','/','d','a','t','a',
        0x12, 0x34,
        'h','e','l','l','o'
    };

    printf("\n--- PUBLISH ---\n");

    /* QoS0：剩余长度 = 2 + 13 + 5 = 20 = 0x14，总长 22 */
    n = mqtt_build_publish(buf, sizeof buf, "gw/dev01/data",
                           (const uint8_t *)"hello", 5u, 0, 0u);
    expect_int("QoS0 总长度", n, 22);
    expect_bytes("QoS0 逐字节一致", buf, (size_t)n, want_qos0, sizeof want_qos0);

    /* QoS1：多 2 字节包 ID，剩余长度 22 = 0x16，总长 24 */
    n = mqtt_build_publish(buf, sizeof buf, "gw/dev01/data",
                           (const uint8_t *)"hello", 5u, 1, 0x1234u);
    expect_int("QoS1 总长度", n, 24);
    expect_bytes("QoS1 逐字节一致", buf, (size_t)n, want_qos1, sizeof want_qos1);

    /* 空载荷 */
    n = mqtt_build_publish(buf, sizeof buf, "a", NULL, 0u, 0, 0u);
    expect_int("空载荷总长度", n, 5);       /* 0x30 0x03 0x00 0x01 'a' */

    /* 非法参数 */
    expect_int("QoS2 返回 -1",
               mqtt_build_publish(buf, sizeof buf, "t", (const uint8_t *)"x",
                                  1u, 2, 1u), -1);
    expect_int("空主题返回 -1",
               mqtt_build_publish(buf, sizeof buf, "", (const uint8_t *)"x",
                                  1u, 0, 0u), -1);
    expect_int("容量不足返回 -1",
               mqtt_build_publish(buf, 20u, "gw/dev01/data",
                                  (const uint8_t *)"hello", 5u, 0, 0u), -1);
}

static void test_simple(void)
{
    uint8_t buf[8];

    static const uint8_t want_ping[] = { 0xC0, 0x00 };
    static const uint8_t want_disc[] = { 0xE0, 0x00 };

    printf("\n--- PINGREQ / DISCONNECT ---\n");

    expect_int("PINGREQ 长度", mqtt_build_pingreq(buf, sizeof buf), 2);
    expect_bytes("PINGREQ 内容", buf, 2u, want_ping, sizeof want_ping);

    expect_int("DISCONNECT 长度", mqtt_build_disconnect(buf, sizeof buf), 2);
    expect_bytes("DISCONNECT 内容", buf, 2u, want_disc, sizeof want_disc);

    expect_int("PINGREQ 容量不足", mqtt_build_pingreq(buf, 1u), -1);
}

/* ============ 3. 解包 ============ */

static void test_parse(void)
{
    uint8_t  pub[128];
    size_t   used;
    int      n;
    int      len;
    uint16_t pid;
    uint8_t  rc;
    uint8_t  sp;

    static const uint8_t connack[] = { 0x20, 0x02, 0x00, 0x00 };
    static const uint8_t puback[]  = { 0x40, 0x02, 0x12, 0x34 };

    printf("\n--- 解包 ---\n");

    len = mqtt_build_publish(pub, sizeof pub, "gw/dev01/data",
                             (const uint8_t *)"hello", 5u, 0, 0u);
    expect_int("准备一个 PUBLISH", len, 22);

    /* 整包 */
    n = mqtt_parse_fixed_header(pub, (size_t)len, &used);
    expect_int("整包 -> 类型 PUBLISH", n, MQTT_PUBLISH);
    expect_int("整包 -> 总长度", (long)used, 22);

    /* 半包：只给 10 字节 */
    n = mqtt_parse_fixed_header(pub, 10u, &used);
    expect_int("半包 -> 返回 0（继续等）", n, 0);
    expect_int("半包 -> 总长度仍是 22", (long)used, 22);

    /* 连固定头都不完整 */
    n = mqtt_parse_fixed_header(pub, 1u, &used);
    expect_int("只有 1 字节 -> 返回 0", n, 0);
    expect_int("只有 1 字节 -> used 为 0", (long)used, 0);

    /* 粘包：两个 PUBLISH 拼在一起，第一次只应切出第一个 */
    n = mqtt_parse_fixed_header(pub, (size_t)len, &used);   /* 先确认 22 */
    memcpy(pub + 22, pub, 22u);
    n = mqtt_parse_fixed_header(pub, 44u, &used);
    expect_int("粘包 -> 类型 PUBLISH", n, MQTT_PUBLISH);
    expect_int("粘包 -> 只切第一个", (long)used, 22);

    /* 类型越界 */
    pub[0] = 0xF0;      /* 类型 15 不存在 */
    n = mqtt_parse_fixed_header(pub, 44u, &used);
    expect_int("类型 15 -> 返回 -1", n, -1);

    /* 超过 512 字节上限 */
    pub[0] = 0x30;
    pub[1] = 0xFF;      /* 剩余长度…… 需要 2 字节，先构造 0xFF 0xFF 0x03 */
    pub[2] = 0xFF;
    pub[3] = 0x03;      /* => 剩余长度 65535+... 超过 512 */
    n = mqtt_parse_fixed_header(pub, 44u, &used);
    expect_int("超过 512 上限 -> 返回 -1", n, -1);

    /* CONNACK */
    expect_int("CONNACK 解析", mqtt_parse_connack(connack, sizeof connack, &rc, &sp), 0);
    expect_int("CONNACK 返回码 0", rc, 0);
    expect_int("CONNACK session present 0", sp, 0);
    expect_int("CONNACK 数据不足", mqtt_parse_connack(connack, 3u, &rc, &sp), -1);

    /* PUBACK */
    expect_int("PUBACK 解析", mqtt_parse_puback(puback, sizeof puback, &pid), 0);
    expect_int("PUBACK 包 ID", pid, 0x1234);
    expect_int("PUBACK 数据不足", mqtt_parse_puback(puback, 3u, &pid), -1);
}

int main(void)
{
    printf("=== mqtt 编码器单元测试 ===\n");

    test_remaining_length();
    test_connect();
    test_publish();
    test_simple();
    test_parse();

    printf("\n=== %d 通过，%d 失败 ===\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
