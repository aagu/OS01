/* @os01-test
 * id: test_fb_backend_remap
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: fb-backend-remap
 * scenarios: [display.fb.backend_remap]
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

/* Simulated backing buffers for slot 0 and slot 1 */
static uint8_t g_slot0_buf[256 * 1024];
static uint8_t g_slot1_buf[512 * 1024];

struct fake_backend_ctx {
    enum fb_backend_result next_result;
    struct fb_mode_result  next_out;
    int apply_calls;
    int post_commit_calls;
    int post_commit_true_calls;
    int post_commit_false_calls;
    bool check_pos_in_post_commit;
    uint32_t *expected_va_at_post_commit;
    uint64_t  expected_pa_at_post_commit;
    uint64_t  expected_len_at_post_commit;
    bool pos_matched_at_post_commit;
};

static uint32_t fake_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                  uint64_t mapped_size,
                                  struct fb_info out[FB_MAX_MODES])
{
    (void)ctx;
    (void)caps;
    (void)mapped_size;
    /* Small modes that fit our host test buffers */
    out[0] = (struct fb_info){ .width = 160, .height = 120, .stride = 160 * 4, .bpp = 32, .format = FB_FORMAT_RGB32 };
    out[1] = (struct fb_info){ .width = 200, .height = 150, .stride = 200 * 4, .bpp = 32, .format = FB_FORMAT_RGB32 };
    out[2] = (struct fb_info){ .width = 320, .height = 240, .stride = 320 * 4, .bpp = 32, .format = FB_FORMAT_RGB32 };
    return 3;
}

static enum fb_backend_result fake_apply_mode(void *ctx,
                                              const struct fb_info *target,
                                              struct fb_mode_result *out)
{
    struct fake_backend_ctx *f = (struct fake_backend_ctx *)ctx;
    (void)target;
    f->apply_calls++;
    *out = f->next_out;
    return f->next_result;
}

static void fake_post_commit(void *ctx, bool committed)
{
    struct fake_backend_ctx *f = (struct fake_backend_ctx *)ctx;
    f->post_commit_calls++;
    if (committed) {
        f->post_commit_true_calls++;
    } else {
        f->post_commit_false_calls++;
    }
    if (f->check_pos_in_post_commit) {
        f->pos_matched_at_post_commit =
            (Pos.FB_addr == f->expected_va_at_post_commit) &&
            ((uint64_t)(uintptr_t)Pos.Phy_addr == f->expected_pa_at_post_commit) &&
            (Pos.FB_length == f->expected_len_at_post_commit);
    }
}

static const struct fb_backend_ops g_fake_ops = {
    .name = "fake-remap",
    .filter_modes = fake_filter_modes,
    .apply_mode = fake_apply_mode,
    .post_commit = fake_post_commit,
};

static void setup_boot_with_fake_backend(struct fake_backend_ctx *f, uint32_t flags,
                                         uint32_t init_w, uint32_t init_h,
                                         uint32_t init_stride, uint64_t init_mapped_size)
{
    fb_resolution_runtime_reset();
    memset(f, 0, sizeof(*f));
    memset(g_slot0_buf, 0xAA, sizeof(g_slot0_buf));
    memset(g_slot1_buf, 0x55, sizeof(g_slot1_buf));

    struct fb_info init_info = {
        .width = init_w,
        .height = init_h,
        .stride = init_stride,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    fb_bootstrap_state(0x10000000ULL, init_mapped_size, &init_info);
    Pos.Phy_addr = (uint32_t *)(uintptr_t)0x10000000ULL;
    fb_publish_initial_mapping((uint32_t *)g_slot0_buf, init_mapped_size);

    fb_backend_caps_t caps = {
        .vram_bytes = 512 * 1024,
        .max_width = 320,
        .max_height = 240,
        .max_bpp = 32,
        .flags = flags,
    };
    CHECK_TRUE(!fb_has_backend());
    CHECK_EQ(0, fb_install_backend_ops(&g_fake_ops, f, &caps,
                                       (uint32_t *)g_slot0_buf, init_mapped_size));
    CHECK_TRUE(fb_has_backend());
}

TEST_FUNC(test_duplicate_install_and_has_backend)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    fb_backend_caps_t caps = {
        .vram_bytes = 512 * 1024,
        .max_width = 320,
        .max_height = 240,
        .max_bpp = 32,
        .flags = 0,
    };
    CHECK_EQ(-EBUSY, fb_install_backend_ops(&g_fake_ops, &f, &caps,
                                            (uint32_t *)g_slot0_buf, 128 * 1024));
    CHECK_TRUE(fb_has_backend());

    /* Verify fb_sync_initial_stride updates non-tight stride safely */
    fb_sync_initial_stride(176 * 4);
    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(176 * 4, st.info.stride);

    /* Unaligned or too-small stride is ignored */
    fb_sync_initial_stride(160 * 4 - 4);
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(176 * 4, st.info.stride);

    fb_mark_failed();
    CHECK_TRUE(!fb_has_backend());
}

TEST_FUNC(test_same_pa_non_tight_stride_and_post_commit)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 256 * 1024);

    /* Non-tight stride: 200 width, 208*4 = 832 bytes stride */
    f.next_result = FB_BACKEND_APPLIED;
    f.next_out.info = (struct fb_info){
        .width = 200,
        .height = 150,
        .stride = 208 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0;
    f.next_out.mapped_addr = NULL;
    f.next_out.mapped_size = 0;

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_calls);
    CHECK_EQ(1, f.post_commit_true_calls);
    CHECK_EQ(0, f.post_commit_false_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(200, st.info.width);
    CHECK_EQ(150, st.info.height);
    CHECK_EQ(208 * 4, st.info.stride);
    CHECK_EQ(2, st.generation);

    /* Active bytes (208*4*150 = 124800) cleared, beyond untouched */
    CHECK_EQ(0x00, g_slot0_buf[0]);
    CHECK_EQ(0x00, g_slot0_buf[208 * 4 * 150 - 1]);
    CHECK_EQ(0xAA, g_slot0_buf[208 * 4 * 150]);
}

TEST_FUNC(test_dynamic_remap_success_updates_pos_before_post_commit)
{
    struct fake_backend_ctx f;
    /* Initial mapped_size (128 KiB) is smaller than 320x240x4 (307200 B);
     * DYNAMIC_REMAP allows switching because target_size <= vram_bytes (512 KiB). */
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    f.next_result = FB_BACKEND_APPLIED;
    f.next_out.info = (struct fb_info){
        .width = 320,
        .height = 240,
        .stride = 320 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0x20000000ULL;
    f.next_out.mapped_addr = (uint32_t *)g_slot1_buf;
    f.next_out.mapped_size = 320 * 1024;
    f.check_pos_in_post_commit = true;
    f.expected_va_at_post_commit = (uint32_t *)g_slot1_buf;
    f.expected_pa_at_post_commit = 0x20000000ULL;
    f.expected_len_at_post_commit = 320 * 1024;

    struct fb_set_mode_req req = { .width = 320, .height = 240, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_true_calls);
    CHECK_TRUE(f.pos_matched_at_post_commit);

    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_PTR_EQ(g_slot1_buf, snap.addr);
    CHECK_EQ(320 * 1024, snap.mapped_size);
    CHECK_EQ(320, snap.state.info.width);
    CHECK_EQ(240, snap.state.info.height);
    CHECK_EQ(0x00, g_slot1_buf[0]);
    CHECK_EQ(0x00, g_slot1_buf[320 * 240 * 4 - 1]);
    CHECK_EQ(0x55, g_slot1_buf[320 * 240 * 4]);
}

TEST_FUNC(test_rollback_with_new_pa_commits_and_calls_post_commit_true)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    f.next_result = FB_BACKEND_ROLLED_BACK;
    f.next_out.info = (struct fb_info){
        .width = 160,
        .height = 120,
        .stride = 176 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0x24000000ULL;
    f.next_out.mapped_addr = (uint32_t *)g_slot1_buf;
    f.next_out.mapped_size = 128 * 1024;
    f.check_pos_in_post_commit = true;
    f.expected_va_at_post_commit = (uint32_t *)g_slot1_buf;
    f.expected_pa_at_post_commit = 0x24000000ULL;
    f.expected_len_at_post_commit = 128 * 1024;

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_true_calls);
    CHECK_EQ(0, f.post_commit_false_calls);
    CHECK_TRUE(f.pos_matched_at_post_commit);

    /* Coordinator must remain operational (not marked failed) */
    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_PTR_EQ(g_slot1_buf, snap.addr);
    CHECK_EQ(176 * 4, snap.state.info.stride);
    CHECK_EQ(2, snap.state.generation);
    CHECK_EQ(0x00, g_slot1_buf[176 * 4 * 120 - 1]);
    CHECK_EQ(0x55, g_slot1_buf[176 * 4 * 120]);
}

TEST_FUNC(test_rollback_same_pa_clears_old_stride_and_calls_post_commit_false)
{
    struct fake_backend_ctx f;
    /* Old mode has non-tight stride = 176 * 4 = 704 bytes */
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 176 * 4, 128 * 1024);

    f.next_result = FB_BACKEND_ROLLED_BACK;
    memset(&f.next_out, 0, sizeof(f.next_out));

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(0, f.post_commit_true_calls);
    CHECK_EQ(1, f.post_commit_false_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(160, st.info.width);
    CHECK_EQ(176 * 4, st.info.stride);
    CHECK_EQ(2, st.generation);
    /* Cleared by old_stride * old_height (176 * 4 * 120 = 84480) */
    CHECK_EQ(0x00, g_slot0_buf[0]);
    CHECK_EQ(0x00, g_slot0_buf[176 * 4 * 120 - 1]);
    CHECK_EQ(0xAA, g_slot0_buf[176 * 4 * 120]);
}

TEST_FUNC(test_invalid_result_and_failed_backend_trip_fuse)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    /* Case A: FB_BACKEND_APPLIED with stride * height > mapped_size trips fuse */
    f.next_result = FB_BACKEND_APPLIED;
    f.next_out.info = (struct fb_info){
        .width = 200,
        .height = 150,
        .stride = 200 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0x20000000ULL;
    f.next_out.mapped_addr = (uint32_t *)g_slot1_buf;
    f.next_out.mapped_size = 100 * 1024; /* Too small for 200*150*4 = 120000 */

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_false_calls);
    CHECK_EQ(0, f.post_commit_true_calls);

    struct fb_state st;
    CHECK_EQ(-EIO, fb_get_state(&st));

    /* Case B: FB_BACKEND_FAILED calls post_commit(false) and trips fuse */
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);
    f.next_result = FB_BACKEND_FAILED;
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_false_calls);
    CHECK_EQ(-EIO, fb_get_state(&st));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_duplicate_install_and_has_backend),
    TEST_ENTRY(test_same_pa_non_tight_stride_and_post_commit),
    TEST_ENTRY(test_dynamic_remap_success_updates_pos_before_post_commit),
    TEST_ENTRY(test_rollback_with_new_pa_commits_and_calls_post_commit_true),
    TEST_ENTRY(test_rollback_same_pa_clears_old_stride_and_calls_post_commit_false),
    TEST_ENTRY(test_invalid_result_and_failed_backend_trip_fuse),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    if (g_failed > 0) {
        printf("test_fb_backend_remap: %d failures\n", g_failed);
        return 1;
    }
    return 0;
}
