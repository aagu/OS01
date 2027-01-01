/* @os01-test
 * id: test_framework_suite
 * layer: host
 * subsystem: test-framework
 * timing: strict
 * tier: pr
 * link: test-framework-suite
 * scenarios: [test_framework.proto_v2.framing, test_framework.testchan.replay_and_framing, test_framework.pvpanic.notify, test_framework.testd.plan_parse, test_framework.ktest.runtime_config, framework.mock.core]
 */
#include "test_framework.h"

/* ── Aggregated from test_test_proto.c ── */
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

/* ── Aggregated from test_testchan.c ── */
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

/* ── Aggregated from test_pvpanic.c ── */
#include <driver/pvpanic.h>

TEST_FUNC(test_pvpanic_absent_noop)
{
    pvpanic_reset_for_test();
    assert_eq(0, pvpanic_present());
    pvpanic_notify(PVPANIC_PANICKED);
    assert_eq(0, pvpanic_present());
}

TEST_FUNC(test_pvpanic_notify_masks_supported_bits)
{
    volatile uint8_t reg = PVPANIC_PANICKED | PVPANIC_CRASH_LOADED;
    pvpanic_set_mmio_for_test(&reg);
    assert_eq(1, pvpanic_present());

    reg = 0;
    pvpanic_notify(PVPANIC_PANICKED | PVPANIC_PANICKED_CRASH);
    assert_eq(PVPANIC_PANICKED, reg);

    reg = 0;
    pvpanic_notify(PVPANIC_PANICKED_CRASH);
    assert_eq(PVPANIC_PANICKED, reg);

    pvpanic_reset_for_test();
}

/* ── Aggregated from test_testd_plan.c ── */
#include "user/testd/plan_parse.h"
#include <string.h>

TEST_FUNC(test_parse_valid_plan)
{
    const char *src =
        "# Sample plan\n"
        "suite=smoke\n"
        "\n"
        "step id=echo_ok timeout=10 req=1 cmd=echo hello world\n"
        "step id=opt_step req=0 cmd=true\n";

    struct testd_plan plan;
    assert_eq(0, testd_parse_plan(src, strlen(src), &plan));
    assert_str_eq("smoke", plan.suite);
    assert_eq(0, plan.interactive);
    assert_eq(2, plan.step_count);
    assert_str_eq("echo_ok", plan.steps[0].id);
    assert_eq(10u, plan.steps[0].timeout_s);
    assert_eq(1, plan.steps[0].required);
    assert_str_eq("echo hello world", plan.steps[0].cmd);
    assert_str_eq("opt_step", plan.steps[1].id);
    assert_eq(30u, plan.steps[1].timeout_s);
    assert_eq(0, plan.steps[1].required);
    assert_str_eq("true", plan.steps[1].cmd);
}

TEST_FUNC(test_parse_interactive_mode)
{
    struct testd_plan plan;
    const char *src =
        "suite=gui_rpc\n"
        "mode=interactive\n";
    assert_eq(0, testd_parse_plan(src, strlen(src), &plan));
    assert_str_eq("gui_rpc", plan.suite);
    assert_eq(1, plan.interactive);
    assert_eq(0, plan.step_count);

    const char *src_plan = "suite=s\nmode=plan\n";
    assert_eq(0, testd_parse_plan(src_plan, strlen(src_plan), &plan));
    assert_eq(0, plan.interactive);
}

TEST_FUNC(test_parse_rejects_bad_lines)
{
    struct testd_plan plan;
    const char *missing_cmd = "step id=nocmd req=1\n";
    assert_eq(-1, testd_parse_plan(missing_cmd, strlen(missing_cmd), &plan));

    const char *bad_timeout = "step id=t timeout=0 cmd=true\n";
    assert_eq(-1, testd_parse_plan(bad_timeout, strlen(bad_timeout), &plan));

    const char *bad_req = "step id=r req=2 cmd=true\n";
    assert_eq(-1, testd_parse_plan(bad_req, strlen(bad_req), &plan));

    const char *bad_mode = "mode=unknown\n";
    assert_eq(-1, testd_parse_plan(bad_mode, strlen(bad_mode), &plan));
}

/* ── Aggregated from test_ktest_config.c ── */
#include <selftest/ktest.h>

TEST_FUNC(test_ktest_parse_and_failpoint)
{
    ktest_config_reset();
    assert_eq(0, KTEST_FAILPOINT("ahci_dma"));
    assert_eq(0, ktest_expect_panic());
    assert_null(ktest_suite_filter());
    assert_null(ktest_case_filter());
    assert_null(ktest_param_value());
    assert_eq(0, ktest_config_is_loaded());

    assert_eq(0, ktest_config_parse("ktest.fault=ahci_dma,ktest.suite=blk ktest.case=dma_oob ktest.param=iters=4 ktest.expect_panic=1"));
    assert_eq(1, KTEST_FAILPOINT("ahci_dma"));
    assert_eq(0, KTEST_FAILPOINT("nvme_irq"));
    assert_str_eq("ahci_dma", ktest_fault_name());
    assert_str_eq("blk", ktest_suite_filter());
    assert_str_eq("dma_oob", ktest_case_filter());
    assert_str_eq("iters=4", ktest_param_value());
    assert_eq(1, ktest_expect_panic());

    /* Wildcard activates all failpoints */
    assert_eq(0, ktest_config_parse("ktest.fault=*"));
    assert_eq(1, KTEST_FAILPOINT("anything"));

    /* Stage 1/2 init idempotency (host build has no fw_cfg backend) */
    assert_eq(0, ktest_config_init_early(NULL));
    assert_eq(0, ktest_config_init());
}

static int dummy_ktest_fn(void) { return 0; }

TEST_FUNC(test_ktest_runner_filter)
{
    struct ktest_case normal_tc = {
        .id = "smoke_basic",
        .suite = "core",
        .fn = dummy_ktest_fn,
        .phase = KTEST_PHASE_POST_DEVICES,
        .flags = KTEST_FLAG_NONE,
    };
    struct ktest_case destructive_tc = {
        .id = "panic_probe",
        .suite = "fault",
        .fn = dummy_ktest_fn,
        .phase = KTEST_PHASE_POST_DEVICES,
        .flags = KTEST_FLAG_DESTRUCTIVE,
    };

    /* Default (no filter): run non-destructive matching phase, skip destructive */
    ktest_config_reset();
    assert_eq(1, ktest_case_matches(&normal_tc, KTEST_PHASE_POST_DEVICES));
    assert_eq(0, ktest_case_matches(&normal_tc, KTEST_PHASE_PRE_SUBSYS));
    assert_eq(0, ktest_case_matches(&destructive_tc, KTEST_PHASE_POST_DEVICES));

    /* ktest.suite=all runs non-destructive, skips destructive */
    assert_eq(0, ktest_config_parse("ktest.suite=all"));
    assert_eq(1, ktest_case_matches(&normal_tc, KTEST_PHASE_POST_DEVICES));
    assert_eq(0, ktest_case_matches(&destructive_tc, KTEST_PHASE_POST_DEVICES));

    /* Explicit suite filter allows destructive cases in that suite */
    ktest_config_reset();
    assert_eq(0, ktest_config_parse("ktest.suite=fault"));
    assert_eq(0, ktest_case_matches(&normal_tc, KTEST_PHASE_POST_DEVICES));
    assert_eq(1, ktest_case_matches(&destructive_tc, KTEST_PHASE_POST_DEVICES));

    /* Explicit case filter selects only that case */
    ktest_config_reset();
    assert_eq(0, ktest_config_parse("ktest.case=panic_probe"));
    assert_eq(0, ktest_case_matches(&normal_tc, KTEST_PHASE_POST_DEVICES));
    assert_eq(1, ktest_case_matches(&destructive_tc, KTEST_PHASE_POST_DEVICES));

    /* NULL fn is rejected unless KTEST_FLAG_LATE_HOOK is set */
    struct ktest_case null_bad = {
        .id = "bad_null", .suite = "core", .fn = NULL,
        .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_NONE,
    };
    struct ktest_case late_hook = {
        .id = "aarch64_vfs", .suite = "aarch64", .fn = NULL,
        .phase = KTEST_PHASE_POST_SMP, .flags = KTEST_FLAG_LATE_HOOK,
    };
    ktest_config_reset();
    assert_eq(0, ktest_case_matches(&null_bad, KTEST_PHASE_POST_SMP));
    assert_eq(1, ktest_case_matches(&late_hook, KTEST_PHASE_POST_SMP));
}

/* ── fw_cfg protocol parser (transport mocked) ── */
#include <driver/fw_cfg.h>
#include <arch/fw_cfg.h>

struct fw_mock_slot {
    uint16_t sel;
    const uint8_t *data;
    uint32_t len;
};

static struct fw_mock_slot g_fw_slots[4];
static int g_fw_slot_count;
static int g_fw_active;
static uint32_t g_fw_pos;
static int g_fw_fail_sel = -1;

int arch_fw_cfg_select(uint16_t sel)
{
    if (g_fw_fail_sel >= 0 && sel == (uint16_t)g_fw_fail_sel)
        return -1;
    for (int i = 0; i < g_fw_slot_count; i++) {
        if (g_fw_slots[i].sel == sel) {
            g_fw_active = i;
            g_fw_pos = 0;
            return 0;
        }
    }
    return -1;
}

uint8_t arch_fw_cfg_read8(void)
{
    if (g_fw_active < 0 || g_fw_active >= g_fw_slot_count)
        return 0;
    if (g_fw_pos >= g_fw_slots[g_fw_active].len)
        return 0;
    return g_fw_slots[g_fw_active].data[g_fw_pos++];
}

static void fw_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void fw_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void fw_put_entry(uint8_t *ent, const char *name, uint16_t sel, uint32_t size)
{
    memset(ent, 0, 64);
    fw_put_be32(ent, size);
    fw_put_be16(ent + 4, sel);
    size_t n = strlen(name);
    if (n > 55u)
        n = 55u;
    memcpy(ent + 8, name, n);
}

TEST_FUNC(test_fw_cfg_parse_file)
{
    const char *payload = "ktest.fault=boot.irq_time";
    uint32_t plen = (uint32_t)strlen(payload);
    uint8_t payload_buf[32];
    memcpy(payload_buf, payload, plen);

    uint8_t sig[4] = { 'Q', 'E', 'M', 'U' };
    uint8_t dir[4 + 2 * 64];
    fw_put_be32(dir, 2);
    fw_put_entry(dir + 4, "opt/other", 0x20u, 3u);
    fw_put_entry(dir + 4 + 64, "opt/os01/test", 0x21u, plen);

    g_fw_slots[0] = (struct fw_mock_slot){ 0x0000u, sig, 4u };
    g_fw_slots[1] = (struct fw_mock_slot){ 0x0019u, dir, (uint32_t)sizeof(dir) };
    g_fw_slots[2] = (struct fw_mock_slot){ 0x0021u, payload_buf, plen };
    g_fw_slot_count = 3;
    g_fw_active = -1;
    g_fw_pos = 0;
    g_fw_fail_sel = -1;

    char out[32];
    memset(out, 0xAA, sizeof(out));

    /* NULL / zero-length arguments are rejected. */
    assert_eq(-1, arch_fw_cfg_read_file(NULL, out, sizeof(out)));
    assert_eq(-1, arch_fw_cfg_read_file("opt/os01/test", NULL, sizeof(out)));
    assert_eq(-1, arch_fw_cfg_read_file("opt/os01/test", out, 0));

    /* Full read skips the decoy entry and returns the matched item. */
    int n = arch_fw_cfg_read_file("opt/os01/test", out, sizeof(out));
    assert_eq((int)plen, n);
    assert_mem_eq(payload_buf, out, plen);

    /* max_len truncates the copy and reports bytes actually read. */
    memset(out, 0, sizeof(out));
    n = arch_fw_cfg_read_file("opt/os01/test", out, 8);
    assert_eq(8, n);
    assert_mem_eq(payload_buf, out, 8);
    assert_eq(0, out[8]);

    /* Missing directory entry. */
    assert_eq(-1, arch_fw_cfg_read_file("opt/missing", out, sizeof(out)));

    /* Wrong signature rejects the transport. */
    sig[0] = 'X';
    assert_eq(-1, arch_fw_cfg_read_file("opt/os01/test", out, sizeof(out)));
    sig[0] = 'Q';

    /* Selection failure at each stage propagates as absent. */
    g_fw_fail_sel = 0x0019;
    assert_eq(-1, arch_fw_cfg_read_file("opt/os01/test", out, sizeof(out)));
    g_fw_fail_sel = 0x0021;
    assert_eq(-1, arch_fw_cfg_read_file("opt/os01/test", out, sizeof(out)));
    g_fw_fail_sel = -1;

    /* No transport at all. */
    g_fw_slot_count = 0;
    g_fw_active = -1;
    assert_eq(-1, arch_fw_cfg_read_file("opt/os01/test", out, sizeof(out)));
}

/* ── Aggregated from test_mock_core.c ── */
#include <mock_core.h>

extern void *kmalloc(size_t size);
extern size_t kfree(void *addr);
extern int color_printk(unsigned int fr, unsigned int bk, const char *fmt, ...);
extern int serial_printk(const char *fmt, ...);
extern int g_log_level;
extern void _log_write(int level, const char *fmt, ...);
extern void _log_err_impl(const char *fmt, ...);
extern void _log_warn_impl(const char *fmt, ...);
extern void _log_info_impl(const char *fmt, ...);
extern void log_set_level(int level);
extern int log_get_level(void);

TEST_FUNC(test_kmalloc_counting_and_fail_next)
{
    mock_reset_all();
    assert_eq(0, mock_calls("kmalloc"));
    assert_eq(0, mock_calls("kfree"));

    void *p1 = kmalloc(32);
    assert_not_null(p1);
    assert_eq(1, mock_calls("kmalloc"));
    kfree(p1);
    assert_eq(1, mock_calls("kfree"));

    mock_fail_next("kmalloc", 1);
    void *p2 = kmalloc(64);
    assert_null(p2);
    assert_eq(2, mock_calls("kmalloc"));

    void *p3 = kmalloc(64);
    assert_not_null(p3);
    assert_eq(3, mock_calls("kmalloc"));
    kfree(p3);
}

TEST_FUNC(test_printk_capture)
{
    mock_reset_all();
    assert_str_eq("", mock_printk_last());

    serial_printk("hello %s %d", "serial", 42);
    assert_str_eq("hello serial 42", mock_printk_last());

    color_printk(0x00ffffff, 0x00000000, "color=%d", 7);
    assert_str_eq("color=7", mock_printk_last());
}

TEST_FUNC(test_reset_all_clears_state)
{
    mock_reset_all();
    void *p = kmalloc(16);
    assert_not_null(p);
    kfree(p);
    serial_printk("before reset");
    mock_fail_next("kmalloc", 2);

    mock_reset_all();
    assert_eq(0, mock_calls("kmalloc"));
    assert_eq(0, mock_calls("kfree"));
    assert_str_eq("", mock_printk_last());

    void *p2 = kmalloc(16);
    assert_not_null(p2);
    kfree(p2);
}

TEST_FUNC(test_log_noop_cluster)
{
    mock_reset_all();
    log_set_level(3);
    assert_eq(3, log_get_level());
    assert_eq(3, g_log_level);
    _log_write(3, "noop %d", 1);
    _log_err_impl("err %s", "msg");
    _log_warn_impl("warn");
    _log_info_impl("info");
}

HOST_CASE(framework_suite, test_crc16_vector, NULL, test_crc16_vector, NULL)
HOST_CASE(framework_suite, test_frame_format_basic, NULL, test_frame_format_basic, NULL)
HOST_CASE(framework_suite, test_frame_format_errors, NULL, test_frame_format_errors, NULL)
HOST_CASE(framework_suite, test_jbuf_json_escaping, NULL, test_jbuf_json_escaping, NULL)
HOST_CASE(framework_suite, test_jbuf_overflow, NULL, test_jbuf_overflow, NULL)
HOST_CASE(framework_suite, test_early_buffer_replay, NULL, test_early_buffer_replay, NULL)
HOST_CASE(framework_suite, test_rejects_invalid_and_oversize, NULL, test_rejects_invalid_and_oversize, NULL)
HOST_CASE(framework_suite, test_panic_emit, NULL, test_panic_emit, NULL)
HOST_CASE(framework_suite, test_pvpanic_absent_noop, NULL, test_pvpanic_absent_noop, NULL)
HOST_CASE(framework_suite, test_pvpanic_notify_masks_supported_bits, NULL, test_pvpanic_notify_masks_supported_bits, NULL)
HOST_CASE(framework_suite, test_parse_valid_plan, NULL, test_parse_valid_plan, NULL)
HOST_CASE(framework_suite, test_parse_interactive_mode, NULL, test_parse_interactive_mode, NULL)
HOST_CASE(framework_suite, test_parse_rejects_bad_lines, NULL, test_parse_rejects_bad_lines, NULL)
HOST_CASE(framework_suite, test_ktest_parse_and_failpoint, NULL, test_ktest_parse_and_failpoint, NULL)
HOST_CASE(framework_suite, test_ktest_runner_filter, NULL, test_ktest_runner_filter, NULL)
HOST_CASE(framework_suite, test_fw_cfg_parse_file, NULL, test_fw_cfg_parse_file, NULL)

HOST_CASE(framework_suite, test_kmalloc_counting_and_fail_next, NULL, test_kmalloc_counting_and_fail_next, NULL)
HOST_CASE(framework_suite, test_printk_capture, NULL, test_printk_capture, NULL)
HOST_CASE(framework_suite, test_reset_all_clears_state, NULL, test_reset_all_clears_state, NULL)
HOST_CASE(framework_suite, test_log_noop_cluster, NULL, test_log_noop_cluster, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
