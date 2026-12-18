/* @os01-test
 * id: test_test_proto
 * layer: host
 * subsystem: test-framework
 * timing: strict
 * tier: pr
 * link: test-proto
 * scenarios: [test_framework.proto_v2.framing]
 */
#include "test_framework.h"
#include "os01/test_proto.h"

#include <string.h>

TEST_FUNC(test_crc16_vector)
{
    const char *vec = "123456789";
    uint16_t crc = os01_test_crc16(vec, strlen(vec));
    assert_eq(0x29B1u, crc);
}

TEST_FUNC(test_frame_format_basic)
{
    char out[OS01_TEST_MAX_FRAME_LEN];
    const char *payload = "{\"ev\":\"start\",\"suite\":\"unit\"}";
    int n = os01_test_frame_format(out, sizeof(out), 1u, payload, strlen(payload));
    assert_true(n > 0);
    assert_eq((size_t)n, strlen(out));
    assert_true(strncmp(out, "@OS01EV v=2 seq=1 crc=", 22) == 0);
    assert_eq('\n', out[n - 1]);

    /* Verify CRC in header matches payload CRC */
    uint16_t expect_crc = os01_test_crc16(payload, strlen(payload));
    char expect_hdr[64];
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, expect_hdr, sizeof(expect_hdr));
    os01_test_jbuf_puts(&jb, "@OS01EV v=2 seq=1 crc=");
    os01_test_jbuf_put_hex16(&jb, expect_crc);
    os01_test_jbuf_putc(&jb, ' ');
    assert_eq(0, jb.overflow);
    assert_true(strncmp(out, expect_hdr, jb.len) == 0);
    assert_true(strcmp(out + jb.len + strlen(payload), "\n") == 0);
}

TEST_FUNC(test_frame_format_errors)
{
    char out[128];
    char big[OS01_TEST_MAX_PAYLOAD + 1u];
    memset(big, 'a', sizeof(big));

    /* NULL / zero-length */
    assert_eq(-1, os01_test_frame_format(NULL, 128, 0, "{}", 2));
    assert_eq(-1, os01_test_frame_format(out, 0, 0, "{}", 2));
    assert_eq(-1, os01_test_frame_format(out, sizeof(out), 0, NULL, 2));
    assert_eq(-1, os01_test_frame_format(out, sizeof(out), 0, "{}", 0));

    /* Embedded LF / CR rejected */
    assert_eq(-1, os01_test_frame_format(out, sizeof(out), 0, "{\"a\":\"\n\"}", 9));
    assert_eq(-1, os01_test_frame_format(out, sizeof(out), 0, "{\"a\":\"\r\"}", 9));

    /* Oversized payload rejected */
    assert_eq(-2, os01_test_frame_format(out, sizeof(out), 0, big, sizeof(big)));

    /* Output buffer too small */
    char tiny[16];
    assert_eq(-3, os01_test_frame_format(tiny, sizeof(tiny), 0, "{}", 2));
}

TEST_FUNC(test_jbuf_json_escaping)
{
    char buf[128];
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, buf, sizeof(buf));
    os01_test_jbuf_put_json_str(&jb, "a\"b\\c\nd\re\tf\x01");
    assert_eq(0, jb.overflow);
    assert_str_eq("\"a\\\"b\\\\c\\nd\\re\\tf\\u0001\"", buf);
}

TEST_FUNC(test_jbuf_overflow)
{
    char buf[8];
    struct os01_test_jbuf jb;
    os01_test_jbuf_init(&jb, buf, sizeof(buf));
    os01_test_jbuf_puts(&jb, "0123456789");
    assert_eq(1, jb.overflow);
    assert_eq(7u, jb.len);
    assert_eq('\0', buf[7]);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_crc16_vector),
    TEST_ENTRY(test_frame_format_basic),
    TEST_ENTRY(test_frame_format_errors),
    TEST_ENTRY(test_jbuf_json_escaping),
    TEST_ENTRY(test_jbuf_overflow),
TEST_LIST_END

TEST_MAIN()
