/* @os01-test
 * id: test_testchan
 * layer: host
 * subsystem: test-framework
 * timing: strict
 * tier: pr
 * link: testchan
 * scenarios: [test_framework.testchan.replay_and_framing]
 */
#include "test_framework.h"
#include <driver/testchan.h>
#include <os01/test_proto.h>
#include <errno.h>
#include <string.h>

static char g_sink[8192];
static size_t g_sink_len = 0u;

static int mock_write(const void *buf, size_t len)
{
    if (g_sink_len + len > sizeof(g_sink) - 1u)
        return -ENOSPC;
    memcpy(g_sink + g_sink_len, buf, len);
    g_sink_len += len;
    g_sink[g_sink_len] = '\0';
    return 0;
}

static const struct testchan_backend g_mock_backend = {
    .name        = "mock",
    .write_bytes = mock_write,
    .write_panic = mock_write,
};

TEST_FUNC(test_early_buffer_replay)
{
    testchan_reset_for_test();
    g_sink_len = 0u;
    g_sink[0] = '\0';

    assert_eq(0, testchan_has_backend());
    assert_eq(0, testchan_emit_json("{\"ev\":\"start\",\"suite\":\"boot\"}", 29));
    assert_eq(0, testchan_emit_json("{\"ev\":\"metric\",\"k\":\"x\",\"v\":1}", 29));
    assert_eq(0u, g_sink_len);
    assert_eq(2u, testchan_current_seq());

    assert_eq(0, testchan_register_backend(&g_mock_backend));
    assert_eq(1, testchan_has_backend());
    assert_true(g_sink_len > 0u);
    assert_true(strstr(g_sink, "@OS01EV v=2 seq=0 crc=") != NULL);
    assert_true(strstr(g_sink, "@OS01EV v=2 seq=1 crc=") != NULL);

    /* Subsequent writes go straight to backend with seq=2 */
    assert_eq(0, testchan_emit_event("pass", "\"id\":\"early\""));
    assert_true(strstr(g_sink, "@OS01EV v=2 seq=2 crc=") != NULL);
    assert_true(strstr(g_sink, "\"ev\":\"pass\",\"id\":\"early\"") != NULL);
}

TEST_FUNC(test_rejects_invalid_and_oversize)
{
    testchan_reset_for_test();
    assert_eq(0, testchan_register_backend(&g_mock_backend));

    assert_eq(-EINVAL, testchan_emit_json(NULL, 10));
    assert_eq(-EINVAL, testchan_emit_json("", 0));
    assert_eq(-EINVAL, testchan_emit_json("not json", 8));
    assert_eq(-EINVAL, testchan_emit_json("{\"a\":\"\nb\"}", 10));

    char big[OS01_TEST_MAX_PAYLOAD + 10u];
    memset(big, 'x', sizeof(big));
    big[0] = '{';
    big[sizeof(big) - 1u] = '}';
    assert_eq(-EMSGSIZE, testchan_emit_json(big, sizeof(big)));
}

TEST_FUNC(test_panic_emit)
{
    testchan_reset_for_test();
    g_sink_len = 0u;
    g_sink[0] = '\0';
    assert_eq(0, testchan_register_backend(&g_mock_backend));
    assert_eq(0, testchan_emit_panic_json("{\"ev\":\"panic\",\"msg\":\"boom\"}", 27));
    assert_true(strstr(g_sink, "\"ev\":\"panic\",\"msg\":\"boom\"") != NULL);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_early_buffer_replay),
    TEST_ENTRY(test_rejects_invalid_and_oversize),
    TEST_ENTRY(test_panic_emit),
TEST_LIST_END

TEST_MAIN()
