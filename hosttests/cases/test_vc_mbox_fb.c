/* @os01-test
 * id: test_vc_mbox_fb
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: vc-mbox-fb
 * scenarios: [display.fb.vc_mbox_fb]
 */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <test_framework.h>

#include "fb_resolution_runtime.h"
#include <core/printk.h>
#include <uapi/fb.h>
#include <driver/fb_backend.h>
#include <driver/fb_state.h>
#include <driver/vc_mbox_fb.h>

/* Log stubs required by <log/log.h> when linking vc_mbox_fb.c on host */
void _log_err_impl(const char *fmt, ...)  { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

/* Wrap fb_install_backend_ops to test probe cleanup on install failure */
int __real_fb_install_backend_ops(const struct fb_backend_ops *ops, void *ctx,
                                  const fb_backend_caps_t *caps,
                                  uint32_t *addr, uint64_t mapped_size);
static bool g_fail_next_install = false;

int __wrap_fb_install_backend_ops(const struct fb_backend_ops *ops, void *ctx,
                                  const fb_backend_caps_t *caps,
                                  uint32_t *addr, uint64_t mapped_size)
{
    if (g_fail_next_install) {
        g_fail_next_install = false;
        return -EIO;
    }
    return __real_fb_install_backend_ops(ops, ctx, caps, addr, mapped_size);
}

static int g_failed = 0;

#define CHECK_TRUE(cond) do { \
    if (!(cond)) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)

#define CHECK_EQ(exp, act) do { \
    long _e = (long)(exp); \
    long _a = (long)(act); \
    if (_e != _a) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s (expected %ld, got %ld)\n", __FILE__, __LINE__, #act, _e, _a); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)

#define CHECK_PTR_EQ(exp, act) do { \
    const void *_e = (const void *)(exp); \
    const void *_a = (const void *)(act); \
    if (_e != _a) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s (expected %p, got %p)\n", __FILE__, __LINE__, #act, _e, _a); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)

/* Host backing buffers for two ping-pong slots (large enough for 1920x1080x4 ~ 8 MiB) */
static uint8_t g_slot_bufs[2][10 * 1024 * 1024];

struct mock_mbox_reply {
    int      rc;
    uint32_t top_code;
    uint32_t phys_w, phys_h;
    uint32_t virt_w, virt_h;
    uint32_t depth;
    uint32_t pitch;
    uint32_t pixel_order;
    uint32_t alloc_bus;
    uint32_t alloc_size;
    bool     echo_requested_wh;
};

struct mock_vc_env {
    struct mock_mbox_reply probe_reply;
    struct mock_mbox_reply set_replies[4];
    int set_reply_count;
    int set_call_idx;

    /* Captured last 39-word request for protocol assertions */
    uint32_t last_req[VC_MBOX_FB_SET_MODE_WORDS];
    uint32_t last_req_words;
    uint32_t last_set_w;
    uint32_t last_set_h;

    /* Remap mock */
    int active_slot;
    int prepare_calls;
    int commit_calls;
    int abort_calls;
    bool fail_next_prepare;

    /* PA validator mock */
    uint64_t forbidden_pa_start;
    uint64_t forbidden_pa_end;
};

static int mock_property_call(void *ctx, uint32_t *words, uint32_t word_count)
{
    struct mock_vc_env *env = (struct mock_vc_env *)ctx;

    if (word_count == VC_MBOX_FB_PROBE_WORDS) {
        struct mock_mbox_reply *r = &env->probe_reply;
        if (r->rc != 0) {
            return r->rc;
        }
        words[1]  = r->top_code;
        words[4]  = VC_MBOX_TAG_RESP_BIT | 8U;
        words[5]  = r->phys_w;
        words[6]  = r->phys_h;
        words[9]  = VC_MBOX_TAG_RESP_BIT | 4U;
        words[10] = r->depth;
        words[13] = VC_MBOX_TAG_RESP_BIT | 4U;
        words[14] = r->pitch;
        words[17] = VC_MBOX_TAG_RESP_BIT | 4U;
        words[18] = r->pixel_order;
        return 0;
    }

    if (word_count == VC_MBOX_FB_SET_MODE_WORDS) {
        memcpy(env->last_req, words, sizeof(env->last_req));
        env->last_req_words = word_count;
        env->last_set_w = words[5];
        env->last_set_h = words[6];

        int idx = env->set_call_idx;
        if (idx >= env->set_reply_count) {
            idx = env->set_reply_count - 1;
        }
        env->set_call_idx++;
        struct mock_mbox_reply *r = &env->set_replies[idx];
        if (r->rc != 0) {
            return r->rc;
        }

        uint32_t rw = r->echo_requested_wh ? words[5] : r->phys_w;
        uint32_t rh = r->echo_requested_wh ? words[6] : r->phys_h;
        uint32_t rvw = r->echo_requested_wh ? words[10] : r->virt_w;
        uint32_t rvh = r->echo_requested_wh ? words[11] : r->virt_h;
        uint32_t rpitch = r->pitch ? r->pitch : (rw * 4U);

        words[1]  = r->top_code;
        words[4]  = VC_MBOX_TAG_RESP_BIT | 8U;
        words[5]  = rw;
        words[6]  = rh;
        words[9]  = VC_MBOX_TAG_RESP_BIT | 8U;
        words[10] = rvw;
        words[11] = rvh;
        words[14] = VC_MBOX_TAG_RESP_BIT | 8U;
        words[15] = 0U;
        words[16] = 0U;
        words[19] = VC_MBOX_TAG_RESP_BIT | 4U;
        words[20] = r->depth;
        words[23] = VC_MBOX_TAG_RESP_BIT | 4U;
        words[24] = r->pixel_order;
        words[27] = VC_MBOX_TAG_RESP_BIT | 4U;
        words[28] = VC_MBOX_ALPHA_MODE_IGNORED;
        words[31] = VC_MBOX_TAG_RESP_BIT | 8U;
        words[32] = r->alloc_bus;
        words[33] = r->alloc_size;
        words[36] = VC_MBOX_TAG_RESP_BIT | 4U;
        words[37] = rpitch;
        return 0;
    }

    return -EINVAL;
}

static int mock_remap_prepare(void *ctx, uint64_t new_pa, uint64_t new_len,
                              uint32_t **out_va, uint64_t *out_mapped_size)
{
    struct mock_vc_env *env = (struct mock_vc_env *)ctx;
    (void)new_pa;
    env->prepare_calls++;
    if (env->fail_next_prepare) {
        env->fail_next_prepare = false;
        return -ENOMEM;
    }
    uint64_t aligned = (new_len + 4095ULL) & ~4095ULL;
    if (aligned > sizeof(g_slot_bufs[0])) {
        return -ENOMEM;
    }
    int next = env->active_slot ^ 1;
    *out_va = (uint32_t *)g_slot_bufs[next];
    *out_mapped_size = aligned;
    return 0;
}

static void mock_remap_commit(void *ctx)
{
    struct mock_vc_env *env = (struct mock_vc_env *)ctx;
    env->commit_calls++;
    env->active_slot ^= 1;
}

static void mock_remap_abort(void *ctx)
{
    struct mock_vc_env *env = (struct mock_vc_env *)ctx;
    env->abort_calls++;
}

static bool mock_validate_pa(void *ctx, uint64_t pa, uint64_t size)
{
    struct mock_vc_env *env = (struct mock_vc_env *)ctx;
    if (env->forbidden_pa_end > env->forbidden_pa_start) {
        if (pa < env->forbidden_pa_end && (pa + size) > env->forbidden_pa_start) {
            return false;
        }
    }
    return true;
}

static const struct vc_mbox_transport_ops g_mock_transport = {
    .property_call = mock_property_call,
};

static const struct vc_fb_remap_ops g_mock_remap = {
    .prepare = mock_remap_prepare,
    .commit  = mock_remap_commit,
    .abort   = mock_remap_abort,
};

static struct vc_mbox_fb_config make_cfg(struct mock_vc_env *env, uint64_t max_fb_bytes)
{
    struct vc_mbox_fb_config cfg = {
        .transport      = &g_mock_transport,
        .transport_ctx  = env,
        .remap          = &g_mock_remap,
        .remap_ctx      = env,
        .max_fb_bytes   = max_fb_bytes,
        .validate_fb_pa = mock_validate_pa,
        .validate_ctx   = env,
    };
    return cfg;
}

static void bootstrap_gop(struct mock_vc_env *env,
                          uint32_t w, uint32_t h, uint32_t stride,
                          uint64_t phys_pa, uint64_t mapped_size)
{
    fb_resolution_runtime_reset();
    vc_mbox_fb_reset_for_test();
    memset(env, 0, sizeof(*env));
    g_fail_next_install = false;

    struct fb_info info = {
        .width  = w,
        .height = h,
        .stride = stride,
        .bpp    = 32,
        .format = FB_FORMAT_RGB32,
    };
    fb_bootstrap_state(phys_pa, mapped_size, &info);
    Pos.Phy_addr = (uint32_t *)(uintptr_t)phys_pa;
    fb_publish_initial_mapping((uint32_t *)g_slot_bufs[0], mapped_size);
}

TEST_FUNC(test_probe_rejects_16bpp_and_never_calls_remap)
{
    struct mock_vc_env env;
    bootstrap_gop(&env, 1920, 1080, 1920 * 4, 0x3E000000ULL, 1920 * 1080 * 4);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1920,
        .phys_h = 1080,
        .depth = 16,
        .pitch = 1920 * 2,
    };

    struct vc_mbox_fb_config cfg = make_cfg(&env, 64ULL * 1024 * 1024);
    CHECK_EQ(-ENODEV, vc_mbox_fb_probe(&cfg));
    CHECK_TRUE(!fb_has_backend());
    CHECK_EQ(0, env.prepare_calls);
    CHECK_EQ(0, env.commit_calls);
    CHECK_EQ(0, env.abort_calls);
}

TEST_FUNC(test_probe_install_failure_releases_transition_gate)
{
    struct mock_vc_env env;
    bootstrap_gop(&env, 1280, 720, 1280 * 4, 0x3E000000ULL, 1280 * 720 * 4);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1280,
        .phys_h = 720,
        .depth = 32,
        .pitch = 1280 * 4,
    };
    g_fail_next_install = true;

    struct vc_mbox_fb_config cfg = make_cfg(&env, 64ULL * 1024 * 1024);
    CHECK_EQ(-EIO, vc_mbox_fb_probe(&cfg));
    CHECK_TRUE(!fb_has_backend());

    /* Critical: g_transitioning must have been cleared by fb_transition_end() */
    fb_lease_t lease;
    CHECK_EQ(0, fb_writer_begin(&lease, 0));
    CHECK_TRUE(lease.held);
    fb_writer_end(&lease);
}

TEST_FUNC(test_probe_syncs_pitch_and_appends_native_mode)
{
    struct mock_vc_env env;
    /* Native mode 1366x768 is not in the 9 standard candidates; pitch is 1376*4 */
    bootstrap_gop(&env, 1366, 768, 1366 * 4, 0x3E000000ULL, 8 * 1024 * 1024);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1366,
        .phys_h = 768,
        .depth = 32,
        .pitch = 1376 * 4,
        .pixel_order = VC_MBOX_PIXEL_ORDER_BGR,
    };

    struct vc_mbox_fb_config cfg = make_cfg(&env, 64ULL * 1024 * 1024);
    CHECK_EQ(0, vc_mbox_fb_probe(&cfg));
    CHECK_TRUE(fb_has_backend());
    CHECK_EQ(0, env.prepare_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(1376 * 4, st.info.stride);

    struct fb_modes_req modes;
    CHECK_EQ(0, fb_get_modes(FB_MAX_MODES, &modes));
    bool found_native = false;
    for (uint32_t i = 0; i < modes.count; i++) {
        if (modes.modes[i].width == 1366 && modes.modes[i].height == 768) {
            found_native = true;
        }
    }
    CHECK_TRUE(found_native);
}

TEST_FUNC(test_39word_protocol_same_pa_updates_cur_and_non_tight_stride)
{
    struct mock_vc_env env;
    bootstrap_gop(&env, 1920, 1080, 1920 * 4, 0x3E000000ULL, 9 * 1024 * 1024);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1920,
        .phys_h = 1080,
        .depth = 32,
        .pitch = 1920 * 4,
    };

    struct vc_mbox_fb_config cfg = make_cfg(&env, 64ULL * 1024 * 1024);
    CHECK_EQ(0, vc_mbox_fb_probe(&cfg));

    /* Switch 1: 1280x720 keeping same PA 0x3E000000 (bus 0xFE000000), non-tight pitch 1312*4 */
    env.set_replies[0] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 1312 * 4,
        .alloc_bus = 0xFE000000U,
        .alloc_size = 1312 * 4 * 720,
    };
    env.set_reply_count = 1;

    struct fb_set_mode_req req1 = { .width = 1280, .height = 720, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req1));

    /* Assert exact 39-word protocol message */
    CHECK_EQ(39, env.last_req_words);
    CHECK_EQ(39 * 4, env.last_req[0]);
    CHECK_EQ(VC_MBOX_REQ_CODE, env.last_req[1]);
    CHECK_EQ(VC_MBOX_TAG_SET_PHYSICAL_WH, env.last_req[2]);
    CHECK_EQ(1280, env.last_req[5]);
    CHECK_EQ(720, env.last_req[6]);
    CHECK_EQ(VC_MBOX_TAG_SET_VIRTUAL_WH, env.last_req[7]);
    CHECK_EQ(VC_MBOX_TAG_SET_VIRTUAL_OFFSET, env.last_req[12]);
    CHECK_EQ(VC_MBOX_TAG_SET_DEPTH, env.last_req[17]);
    CHECK_EQ(32, env.last_req[20]);
    CHECK_EQ(VC_MBOX_TAG_SET_PIXEL_ORDER, env.last_req[21]);
    CHECK_EQ(VC_MBOX_PIXEL_ORDER_BGR, env.last_req[24]);
    CHECK_EQ(VC_MBOX_TAG_SET_ALPHA_MODE, env.last_req[25]);
    CHECK_EQ(VC_MBOX_ALPHA_MODE_IGNORED, env.last_req[28]);
    CHECK_EQ(VC_MBOX_TAG_ALLOCATE_BUFFER, env.last_req[29]);
    CHECK_EQ(8, env.last_req[30]);
    CHECK_EQ(4, env.last_req[31]);
    CHECK_EQ(4096, env.last_req[32]);
    CHECK_EQ(VC_MBOX_TAG_GET_PITCH, env.last_req[34]);
    CHECK_EQ(VC_MBOX_TAG_END, env.last_req[38]);

    CHECK_EQ(0, env.prepare_calls);
    CHECK_EQ(0, env.commit_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(1280, st.info.width);
    CHECK_EQ(720, st.info.height);
    CHECK_EQ(1312 * 4, st.info.stride);

    /* Verify s_cur was promoted to 1280x720: a failed switch to 800x600 must roll back to 1280x720 */
    env.set_call_idx = 0;
    env.set_replies[0] = (struct mock_mbox_reply){ .rc = -ETIMEDOUT };
    env.set_replies[1] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 1312 * 4,
        .alloc_bus = 0xFE000000U,
        .alloc_size = 1312 * 4 * 720,
    };
    env.set_reply_count = 2;

    struct fb_set_mode_req req2 = { .width = 800, .height = 600, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req2));
    CHECK_EQ(1280, env.last_set_w);
    CHECK_EQ(720, env.last_set_h);
}

TEST_FUNC(test_different_pa_success_and_remap_commit)
{
    struct mock_vc_env env;
    bootstrap_gop(&env, 800, 600, 800 * 4, 0x3E000000ULL, 2 * 1024 * 1024);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1920,
        .phys_h = 1080,
        .depth = 32,
        .pitch = 800 * 4,
    };

    struct vc_mbox_fb_config cfg = make_cfg(&env, 64ULL * 1024 * 1024);
    CHECK_EQ(0, vc_mbox_fb_probe(&cfg));

    /* Switch to 1280x720 at new PA 0x3D000000 (bus 0xFD000000) */
    env.set_replies[0] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 1280 * 4,
        .alloc_bus = 0xFD000000U,
        .alloc_size = 1280 * 720 * 4,
    };
    env.set_reply_count = 1;

    struct fb_set_mode_req req = { .width = 1280, .height = 720, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req));
    CHECK_EQ(1, env.prepare_calls);
    CHECK_EQ(1, env.commit_calls);
    CHECK_EQ(0, env.abort_calls);
    CHECK_EQ(0x3D000000ULL, (uint64_t)(uintptr_t)Pos.Phy_addr);
    CHECK_PTR_EQ(g_slot_bufs[1], Pos.FB_addr);
}

TEST_FUNC(test_reject_oversized_and_illegal_pa_triggers_rollback)
{
    struct mock_vc_env env;
    bootstrap_gop(&env, 1024, 768, 1024 * 4, 0x3E000000ULL, 4 * 1024 * 1024);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1920,
        .phys_h = 1080,
        .depth = 32,
        .pitch = 1024 * 4,
    };
    env.forbidden_pa_start = 0x00200000ULL;
    env.forbidden_pa_end   = 0x01000000ULL;

    struct vc_mbox_fb_config cfg = make_cfg(&env, 8ULL * 1024 * 1024);
    CHECK_EQ(0, vc_mbox_fb_probe(&cfg));

    /* Case 1: alloc_size > max_fb_bytes (9 MiB > 8 MiB) -> rollback to old PA */
    env.set_call_idx = 0;
    env.set_replies[0] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 800 * 4,
        .alloc_bus = 0xFD000000U,
        .alloc_size = 9 * 1024 * 1024,
    };
    env.set_replies[1] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 1024 * 4,
        .alloc_bus = 0xFE000000U,
        .alloc_size = 1024 * 768 * 4,
    };
    env.set_reply_count = 2;

    struct fb_set_mode_req req = { .width = 800, .height = 600, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(0, env.prepare_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(1024, st.info.width);

    /* Case 2: PA overlaps forbidden kernel image range -> rollback to NEW PA 0x3C000000 */
    env.set_call_idx = 0;
    env.set_replies[0] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 800 * 4,
        .alloc_bus = 0xC0400000U, /* PA 0x00400000 overlaps [0x200000, 0x1000000) */
        .alloc_size = 800 * 600 * 4,
    };
    env.set_replies[1] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 1024 * 4,
        .alloc_bus = 0xFC000000U, /* Rollback relocated to PA 0x3C000000 */
        .alloc_size = 1024 * 768 * 4,
    };
    env.set_reply_count = 2;

    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, env.prepare_calls);
    CHECK_EQ(1, env.commit_calls);
    CHECK_EQ(0x3C000000ULL, (uint64_t)(uintptr_t)Pos.Phy_addr);
    CHECK_PTR_EQ(g_slot_bufs[1], Pos.FB_addr);
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(1024, st.info.width);
}

TEST_FUNC(test_remap_prepare_failure_rolls_back_and_double_failure_fuses)
{
    struct mock_vc_env env;
    bootstrap_gop(&env, 1024, 768, 1024 * 4, 0x3E000000ULL, 4 * 1024 * 1024);
    env.probe_reply = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .phys_w = 1920,
        .phys_h = 1080,
        .depth = 32,
        .pitch = 1024 * 4,
    };

    struct vc_mbox_fb_config cfg = make_cfg(&env, 64ULL * 1024 * 1024);
    CHECK_EQ(0, vc_mbox_fb_probe(&cfg));

    /* Case A: prepare fails on new PA -> abort() + rollback to old PA */
    env.fail_next_prepare = true;
    env.set_call_idx = 0;
    env.set_replies[0] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 800 * 4,
        .alloc_bus = 0xFD000000U,
        .alloc_size = 800 * 600 * 4,
    };
    env.set_replies[1] = (struct mock_mbox_reply){
        .rc = 0,
        .top_code = VC_MBOX_RESP_OK,
        .echo_requested_wh = true,
        .depth = 32,
        .pitch = 1024 * 4,
        .alloc_bus = 0xFE000000U,
        .alloc_size = 1024 * 768 * 4,
    };
    env.set_reply_count = 2;

    struct fb_set_mode_req req = { .width = 800, .height = 600, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, env.prepare_calls);
    CHECK_EQ(1, env.abort_calls);
    CHECK_EQ(0, env.commit_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(1024, st.info.width);

    /* Case B: both target switch and rollback fail -> permanent fuse */
    env.set_call_idx = 0;
    env.set_replies[0] = (struct mock_mbox_reply){ .rc = -EIO };
    env.set_replies[1] = (struct mock_mbox_reply){ .rc = -EIO };
    env.set_reply_count = 2;

    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(-EIO, fb_get_state(&st));
    CHECK_TRUE(!fb_has_backend());
}

static void fold_g_failed_teardown(void)
{
    if (g_failed > 0) {
        __test_stats.total += g_failed;
        __test_stats.failed += g_failed;
        g_failed = 0;
    }
}

HOST_CASE(vc_mbox_fb, test_probe_rejects_16bpp_and_never_calls_remap, NULL, test_probe_rejects_16bpp_and_never_calls_remap, fold_g_failed_teardown);
HOST_CASE(vc_mbox_fb, test_probe_install_failure_releases_transition_gate, NULL, test_probe_install_failure_releases_transition_gate, fold_g_failed_teardown);
HOST_CASE(vc_mbox_fb, test_probe_syncs_pitch_and_appends_native_mode, NULL, test_probe_syncs_pitch_and_appends_native_mode, fold_g_failed_teardown);
HOST_CASE(vc_mbox_fb, test_39word_protocol_same_pa_updates_cur_and_non_tight_stride, NULL, test_39word_protocol_same_pa_updates_cur_and_non_tight_stride, fold_g_failed_teardown);
HOST_CASE(vc_mbox_fb, test_different_pa_success_and_remap_commit, NULL, test_different_pa_success_and_remap_commit, fold_g_failed_teardown);
HOST_CASE(vc_mbox_fb, test_reject_oversized_and_illegal_pa_triggers_rollback, NULL, test_reject_oversized_and_illegal_pa_triggers_rollback, fold_g_failed_teardown);
HOST_CASE(vc_mbox_fb, test_remap_prepare_failure_rolls_back_and_double_failure_fuses, NULL, test_remap_prepare_failure_rolls_back_and_double_failure_fuses, fold_g_failed_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
