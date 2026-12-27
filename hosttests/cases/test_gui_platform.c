/* @os01-test
 * id: test_gui_platform
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * scenarios: [gui.gui.platform]
 */
#include "test_framework.h"
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include "gui_platform_private.h"
#include "gui_render_private.h"
#include <gui_tick.h>
#include "gui_test_runtime.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern bool gui_platform_checked_mul_size(size_t a, size_t b, size_t *out);
bool g_gui_test_tamper_header = false;

static void queue_dirty_rect(gui_platform_t *p, int32_t x, int32_t y, int32_t w, int32_t h)
{
    struct gui_platform *priv = (struct gui_platform *)p;
    priv->render_full_dirty = false;
    gui_platform_mark_dirty_rect(p, x, y, w, h);
}

TEST_FUNC(test_config_validation)
{
    gui_test_reset();

    /* NULL cfg -> onscreen default */
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);
    assert_eq(640, gui_platform_get_width(p));
    assert_eq(480, gui_platform_get_height(p));
    assert_eq(GUI_MODE_ONSCREEN, gui_platform_get_mode(p));
    gui_platform_destroy(p);

    /* Invalid mode */
    gui_config_t cfg = { .mode = (gui_mode_t)42 };
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EINVAL, errno);

    /* Offscreen zero dimensions */
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = 0;
    cfg.height = 100;
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EINVAL, errno);

    cfg.width = 100;
    cfg.height = 0;
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EINVAL, errno);

    /* Onscreen non-zero dimensions */
    cfg.mode = GUI_MODE_ONSCREEN;
    cfg.width = 100;
    cfg.height = 0;
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EINVAL, errno);

    cfg.width = 0;
    cfg.height = 100;
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EINVAL, errno);

    /* Width boundary: 16383 accepted, 16384 rejected */
    cfg.mode = GUI_MODE_OFFSCREEN;
    cfg.width = 16383;
    cfg.height = 10;
    cfg.buffer_lines = 10;
    p = gui_platform_create(&cfg);
    assert_not_null(p);
    gui_platform_destroy(p);

    cfg.width = 16384;
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EOVERFLOW, errno);

    /* Height boundary: 65535 accepted, 65536 rejected */
    cfg.width = 10;
    cfg.height = 65535;
    cfg.buffer_lines = 10;
    p = gui_platform_create(&cfg);
    assert_not_null(p);
    gui_platform_destroy(p);

    cfg.height = 65536;
    errno = 0;
    p = gui_platform_create(&cfg);
    assert_null(p);
    assert_eq(EOVERFLOW, errno);

    /* buffer_lines: 0 and UINT32_MAX accepted and clamped cleanly */
    cfg.width = 100;
    cfg.height = 25;
    cfg.buffer_lines = 0;
    p = gui_platform_create(&cfg);
    assert_not_null(p);
    assert_eq(100, gui_platform_get_width(p));
    assert_eq(25, gui_platform_get_height(p));
    gui_platform_destroy(p);

    cfg.buffer_lines = UINT32_MAX;
    p = gui_platform_create(&cfg);
    assert_not_null(p);
    assert_eq(100, gui_platform_get_width(p));
    assert_eq(25, gui_platform_get_height(p));
    gui_platform_destroy(p);
}

TEST_FUNC(test_capacity_and_header)
{
    gui_test_reset();

    /* Checked multiply overflow detection */
    size_t res = 0;
    assert_false(gui_platform_checked_mul_size(SIZE_MAX / 2, 3, &res));
    assert_true(gui_platform_checked_mul_size(320, 200, &res));
    assert_eq(64000, res);

    gui_config_t cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 320,
        .height = 240,
        .buffer_lines = 30
    };
    gui_platform_t *p = gui_platform_create(&cfg);
    assert_not_null(p);
    assert_eq(320, gui_platform_get_width(p));
    assert_eq(240, gui_platform_get_height(p));
    assert_not_null(p->shadow_canvas);
    assert_not_null(p->pool);
    gui_platform_destroy(p);
}

TEST_FUNC(test_rollback_each_stage)
{
    /* 1. calloc failure */
    gui_test_reset();
    g_gui_test_fail_calloc = true;
    errno = 0;
    gui_platform_t *p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(ENOMEM, errno);
    assert_eq(0, g_gui_test_counts.munmap);
    assert_eq(0, g_gui_test_counts.close);

    /* 2. fb open failure */
    gui_test_reset();
    g_gui_test_fail_fb_open = true;
    g_gui_test_fail_fb_open_errno = ENOENT;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(ENOENT, errno);

    /* 3. fb read failure */
    gui_test_reset();
    g_gui_test_fail_fb_read = true;
    g_gui_test_fail_fb_read_errno = EIO;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EIO, errno);

    /* 4. fb short read */
    gui_test_reset();
    g_gui_test_short_fb_read = true;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EINVAL, errno);

    /* 5. fb invalid zero dimensions */
    gui_test_reset();
    g_gui_test_fb_info.width = 0;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EINVAL, errno);

    /* 6. fb wrong format */
    gui_test_reset();
    g_gui_test_fb_info.format = 99;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EINVAL, errno);

    /* 7. initial clock failure */
    gui_test_reset();
    g_gui_test_fail_clock = true;
    g_gui_test_fail_clock_errno = EPERM;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EPERM, errno);

    /* 8. gfx open failure */
    gui_test_reset();
    g_gui_test_fail_gfx_open = true;
    g_gui_test_fail_gfx_open_errno = ENXIO;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(ENXIO, errno);

    /* 9. gfx info failure */
    gui_test_reset();
    g_gui_test_fail_gfx_info = true;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EINVAL, errno);
    assert_eq(1, g_gui_test_counts.close);

    /* 10. gfx info mismatch */
    gui_test_reset();
    g_gui_test_mismatch_gfx_info = true;
    g_gui_test_gfx_info_override = (gfx_info_t){
        .width = 100, .height = 100, .stride = 400, .format = GFX_FORMAT_RGB32
    };
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EINVAL, errno);
    assert_eq(1, g_gui_test_counts.close);

    /* 11. first mmap failure (MAP_FAILED must not be munmapped) */
    gui_test_reset();
    g_gui_test_fail_mmap_n = 1;
    errno = 0;
    p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(ENOMEM, errno);
    assert_eq(0, g_gui_test_counts.munmap);
    assert_eq(1, g_gui_test_counts.close);

    /* 12. second mmap failure in offscreen mode */
    gui_test_reset();
    g_gui_test_fail_mmap_n = 2;
    gui_config_t off_cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 240 };
    errno = 0;
    p = gui_platform_create(&off_cfg);
    assert_null(p);
    assert_eq(ENOMEM, errno);
    assert_eq(1, g_gui_test_counts.munmap);

    /* Create must never acquire */
    assert_eq(0, g_gui_test_counts.acquire);

    /* Verify a clean create works again */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    gui_platform_destroy(p);
}

TEST_FUNC(test_singleton_and_queries)
{
    gui_test_reset();

    gui_platform_t *p1 = gui_platform_create(NULL);
    assert_not_null(p1);

    /* Second create returns EBUSY */
    errno = 0;
    gui_platform_t *p2 = gui_platform_create(NULL);
    assert_null(p2);
    assert_eq(EBUSY, errno);

    /* Simulate tick callback latching EIO while p1 active */
    g_gui_test_fail_clock = true;
    g_gui_test_fail_clock_errno = EIO;
    uint32_t tk = gui_tick_get_cb();
    (void)tk;
    g_gui_test_fail_clock = false;

    /* Before step, second create still returns EBUSY with no device calls */
    uint32_t close_before = g_gui_test_counts.close;
    errno = 0;
    gui_platform_t *p3 = gui_platform_create(NULL);
    assert_null(p3);
    assert_eq(EBUSY, errno);
    assert_eq(close_before, g_gui_test_counts.close);

    /* Subsequent step on p1 returns ERROR and latched EIO */
    uint32_t delay = 0;
    errno = 0;
    gui_status_t st = gui_platform_step(p1, &delay);
    assert_eq(GUI_STATUS_ERROR, st);
    assert_eq(EIO, errno);

    /* Destroy NULL is safe */
    gui_platform_destroy(NULL);

    /* Destroy p1 */
    gui_platform_destroy(p1);

    /* Can create again after destroy */
    gui_platform_t *p4 = gui_platform_create(NULL);
    assert_not_null(p4);

    /* NULL getters */
    errno = 0;
    assert_eq(0, gui_platform_get_width(NULL));
    assert_eq(EINVAL, errno);

    errno = 0;
    assert_eq(0, gui_platform_get_height(NULL));
    assert_eq(EINVAL, errno);

    errno = 0;
    assert_eq(GUI_MODE_ONSCREEN, gui_platform_get_mode(NULL));
    assert_eq(EINVAL, errno);

    delay = 0;
    errno = 0;
    assert_eq(GUI_STATUS_ERROR, gui_platform_step(NULL, &delay));
    assert_eq(EINVAL, errno);
    assert_eq(100, delay);

    errno = 0;
    assert_eq(0xFFFFFFFFu, gui_platform_get_pixel(NULL, 0, 0));
    assert_eq(EINVAL, errno);

    /* get_pixel on onscreen mode returns 0xFFFFFFFF and EINVAL */
    errno = 0;
    assert_eq(0xFFFFFFFFu, gui_platform_get_pixel(p4, 0, 0));
    assert_eq(EINVAL, errno);
    gui_platform_destroy(p4);

    /* Offscreen get_pixel */
    gui_config_t off_cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 240, .buffer_lines = 40 };
    gui_platform_t *off = gui_platform_create(&off_cfg);
    assert_not_null(off);

    /* Out of bounds */
    errno = 0;
    assert_eq(0xFFFFFFFFu, gui_platform_get_pixel(off, 320, 0));
    assert_eq(EINVAL, errno);
    errno = 0;
    assert_eq(0xFFFFFFFFu, gui_platform_get_pixel(off, 0, 240));
    assert_eq(EINVAL, errno);

    /* Valid pixel sampling with high byte masked out */
    gui_platform_step(off, &delay);
    assert_eq(gui_theme_colors()->surface, gui_platform_get_pixel(off, 10, 10));
    off->shadow_canvas[10u * 320u + 10u] = 0xFFFFFFFFu;
    assert_eq(0x00FFFFFFu, gui_platform_get_pixel(off, 10, 10));

    gui_platform_destroy(off);
}

TEST_FUNC(test_terminal_policy)
{
    uint32_t delay = 0;

    /* acquire EBUSY */
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_acquire_errno = EBUSY;
    queue_dirty_rect(p, 0, 0, 11, 11);
    errno = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_ERROR, st);
    assert_eq(EBUSY, errno);

    /* 3 consecutive steps: no acquire, no present */
    for (int i = 0; i < 3; i++) {
        errno = 0;
        st = gui_platform_step(p, &delay);
        assert_eq(GUI_STATUS_ERROR, st);
        assert_eq(EBUSY, errno);
    }
    assert_eq(1, g_gui_test_counts.acquire);
    assert_eq(0, g_gui_test_counts.present);
    assert_eq(0, g_gui_test_counts.present_rects);
    gui_platform_destroy(p);
    assert_eq(1, g_gui_test_counts.close);

    /* acquire EIO */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_acquire_errno = EIO;
    queue_dirty_rect(p, 0, 0, 11, 11);
    errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_ERROR, st);
    assert_eq(EIO, errno);
    gui_platform_destroy(p);

    /* present EACCES */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_present_rects_errno = EACCES;
    queue_dirty_rect(p, 0, 0, 11, 11);
    errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_LOST_OWNERSHIP, st);
    assert_eq(EACCES, errno);
    gui_platform_destroy(p);

    /* present ESTALE */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_present_rects_errno = ESTALE;
    queue_dirty_rect(p, 0, 0, 11, 11);
    errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_DISPLAY_CHANGED, st);
    assert_eq(ESTALE, errno);
    gui_platform_destroy(p);

    /* present EIO */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_present_rects_errno = EIO;
    queue_dirty_rect(p, 0, 0, 11, 11);
    errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_ERROR, st);
    assert_eq(EIO, errno);
    gui_platform_destroy(p);

    /* Cleanup intentionally modifies errno, still returns original */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_present_rects_errno = ESTALE;
    g_gui_test_cleanup_change_errno = true;
    queue_dirty_rect(p, 0, 0, 11, 11);
    errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_DISPLAY_CHANGED, st);
    assert_eq(ESTALE, errno);
    gui_platform_destroy(p);
}

TEST_FUNC(test_retry_end_time)
{
    gui_test_reset();
    gui_test_set_now(100);

    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    g_gui_test_present_blocking_ms = 80; /* advances now from 100 to 180 */
    g_gui_test_fail_present_rects_errno = EAGAIN;

    queue_dirty_rect(p, 0, 0, 11, 11);

    uint32_t delay = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_EAGAIN, st);
    assert_eq(180, gui_test_get_now());
    assert_eq(1, g_gui_test_counts.present_rects);

    /* Deadline is 180 + 250 = 430 ms. At 429 ms, no present */
    gui_test_set_now(429);
    queue_dirty_rect(p, 0, 0, 11, 11);
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_EAGAIN, st);
    assert_eq(1, g_gui_test_counts.present_rects);

    /* At 430 ms, deadline reached -> presents */
    gui_test_set_now(430);
    g_gui_test_present_blocking_ms = 0;
    g_gui_test_fail_present_rects_errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_eq(2, g_gui_test_counts.present_rects);

    gui_platform_destroy(p);
}

TEST_FUNC(test_frame_submission)
{
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    /* Multiple dirty rects in one frame -> only 1 batch present */
    queue_dirty_rect(p, 0, 0, 6, 6);
    gui_platform_mark_dirty_rect(p, 6, 0, 5, 6);

    uint32_t delay = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_eq(0, g_gui_test_counts.present);
    assert_eq(1, g_gui_test_counts.present_rects);
    assert_eq(2u, g_gui_test_last_rects_count);
    assert_eq(0u, g_gui_test_last_rects[0].x);
    assert_eq(0u, g_gui_test_last_rects[0].y);
    assert_eq(6u, g_gui_test_last_rects[0].w);
    assert_eq(6u, g_gui_test_last_rects[0].h);
    assert_eq(6u, g_gui_test_last_rects[1].x);
    assert_eq(0u, g_gui_test_last_rects[1].y);
    assert_eq(5u, g_gui_test_last_rects[1].w);
    assert_eq(6u, g_gui_test_last_rects[1].h);

    /* No dirty rect -> no present */
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_eq(1, g_gui_test_counts.present_rects);

    gui_platform_destroy(p);
}

TEST_FUNC(test_wait_and_null_out)
{
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    uint32_t delay = 999;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_true(delay <= 100);

    /* out == NULL advances successfully */
    st = gui_platform_step(p, NULL);
    assert_eq(GUI_STATUS_OK, st);

    gui_platform_destroy(p);
}

TEST_FUNC(test_clock_failures)
{
    /* 1. Initial clock read fails during create */
    gui_test_reset();
    g_gui_test_fail_clock_after_n = 1;
    g_gui_test_fail_clock_errno = EIO;
    errno = 0;
    gui_platform_t *p = gui_platform_create(NULL);
    assert_null(p);
    assert_eq(EIO, errno);

    /* 2. Clock read fails before step */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_clock_after_n = 1;
    g_gui_test_fail_clock_errno = EIO;
    uint32_t delay = 0;
    errno = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_ERROR, st);
    assert_eq(EIO, errno);
    gui_platform_destroy(p);

    /* 3. Tick callback clock read fails, retains last tick, step returns ERROR */
    gui_test_reset();
    p = gui_platform_create(NULL);
    assert_not_null(p);
    g_gui_test_fail_clock = true;
    g_gui_test_fail_clock_errno = EIO;
    uint32_t t = gui_tick_get_cb();
    (void)t;
    g_gui_test_fail_clock = false;
    errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_ERROR, st);
    assert_eq(EIO, errno);
    gui_platform_destroy(p);

    /* 4. Tick wraparound */
    gui_test_reset();
    uint64_t wrap_base = 0xFFFFFFF0ULL;
    gui_test_set_now(wrap_base);
    p = gui_platform_create(NULL);
    assert_not_null(p);
    uint64_t now_val = 0;
    gui_tick_now_ms(&now_val);
    assert_eq(wrap_base, now_val);
    assert_eq((uint32_t)wrap_base, gui_tick_get_cb());

    /* Advance 32ms past 32-bit wrap */
    gui_test_set_now(wrap_base + 32ULL);
    gui_tick_now_ms(&now_val);
    assert_eq(wrap_base + 32ULL, now_val);
    assert_eq((uint32_t)(wrap_base + 32ULL), gui_tick_get_cb());

    gui_platform_destroy(p);
}

TEST_FUNC(test_status_reason)
{
    gui_test_reset();
    assert_str_eq("ok", gui_platform_status_reason(GUI_STATUS_OK));
    assert_str_eq("display busy, retrying",
                  gui_platform_status_reason(GUI_STATUS_EAGAIN));
    assert_str_eq("lost display foreground ownership",
                  gui_platform_status_reason(GUI_STATUS_LOST_OWNERSHIP));
    assert_str_eq("display mode changed, restart the app",
                  gui_platform_status_reason(GUI_STATUS_DISPLAY_CHANGED));
    assert_str_eq("display device failure",
                  gui_platform_status_reason(GUI_STATUS_ERROR));
}

/* ── Batch-present (GFX_PRESENT_RECTS) backend tests ── */

TEST_FUNC(test_platform_batch_retry_keeps_dirty)
{
    gui_test_reset();
    gui_test_set_now(100);
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    queue_dirty_rect(p, 0, 0, 10, 10);
    uint32_t delay = 0;

    /* First present fails EAGAIN, kernel-style k=1 reported. */
    g_gui_test_fail_present_rects_errno = EAGAIN;
    g_gui_test_present_rects_completed_k = 1;
    errno = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_EAGAIN, st);
    assert_eq(EAGAIN, errno);
    assert_eq(1, g_gui_test_counts.present_rects);
    assert_eq(0, g_gui_test_counts.present);

    /* More damage arrives while backing off; before the deadline the
     * step must neither drop it nor present. */
    gui_test_advance_now(10);
    queue_dirty_rect(p, 20, 0, 10, 10);
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_EAGAIN, st);
    assert_eq(1, g_gui_test_counts.present_rects);

    /* Deadline passes: the retry submits the union (both areas). */
    gui_test_advance_now(300);
    g_gui_test_fail_present_rects_errno = 0;
    st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_eq(2, g_gui_test_counts.present_rects);
    assert_eq(0, g_gui_test_counts.present);
    assert_eq(2u, g_gui_test_last_rects_count);
    assert_eq(0u,  g_gui_test_last_rects[0].x);
    assert_eq(20u, g_gui_test_last_rects[1].x);
    struct gui_platform *priv = (struct gui_platform *)p;
    assert_eq(0u, priv->dirty_count);
    assert_false(priv->dirty_overflow);

    gui_platform_destroy(p);
}

TEST_FUNC(test_platform_batch_overflow_falls_back_full)
{
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    struct gui_platform *priv = (struct gui_platform *)p;
    priv->render_full_dirty = false;
    /* 66 dirty rects: crosses GUI_DIRTY_MAX (64) -> overflow flag ->
     * the present point degrades to ONE full-view gfx_present. */
    for (uint32_t i = 0; i < 66; i++) {
        gui_platform_mark_dirty_rect(p, (int32_t)i, 0, 1, 4);
    }
    uint32_t delay = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_eq(1, g_gui_test_counts.present);
    assert_eq(0, g_gui_test_counts.present_rects);
    assert_eq(0u, priv->dirty_count);
    assert_false(priv->dirty_overflow);

    gui_platform_destroy(p);
}

TEST_FUNC(test_platform_offscreen_no_dirty)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 64, .height = 32 };
    gui_platform_t *p = gui_platform_create(&cfg);
    assert_not_null(p);

    queue_dirty_rect(p, 0, 0, 10, 10);
    uint32_t delay = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_OK, st);
    assert_eq(0, g_gui_test_counts.present);
    assert_eq(0, g_gui_test_counts.present_rects);
    struct gui_platform *priv = (struct gui_platform *)p;
    assert_eq(0u, priv->dirty_count);

    gui_platform_destroy(p);
}

TEST_FUNC(test_platform_terminal_state_resets_dirty)
{
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    queue_dirty_rect(p, 0, 0, 10, 10);
    uint32_t delay = 0;
    g_gui_test_fail_present_rects_errno = EACCES;   /* terminal verdict */
    errno = 0;
    gui_status_t st = gui_platform_step(p, &delay);
    assert_eq(GUI_STATUS_LOST_OWNERSHIP, st);
    struct gui_platform *priv = (struct gui_platform *)p;
    assert_eq(0u, priv->dirty_count);
    assert_false(priv->dirty_overflow);

    gui_platform_destroy(p);
}

TEST_FUNC(test_platform_batch_empty_pending_present_full)
{
    /* pending_present with an EMPTY list must degrade to a full
     * present, never a zero-count batch (kernel would EINVAL). */
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    struct gui_platform *priv = (struct gui_platform *)p;
    queue_dirty_rect(p, 0, 0, 6, 6);
    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    assert_eq(1, g_gui_test_counts.present_rects);

    /* Force the invariant directly: pending set, list empty. */
    priv->pending_present = true;
    priv->dirty_count = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(p, &delay));
    assert_eq(1, g_gui_test_counts.present);          /* full path */
    assert_eq(1, g_gui_test_counts.present_rects);    /* unchanged */
    assert_eq(0u, priv->dirty_count);

    gui_platform_destroy(p);
}

TEST_FUNC(test_platform_hidpi_scaling_offscreen_and_assets)
{
    gui_test_reset();

    /* Scaled cursor assets: 4 HiDPI sizes */
    const gui_bitmap_argb8888_t *c100 = gui_cursor_icon_get_scaled(100u);
    const gui_bitmap_argb8888_t *c125 = gui_cursor_icon_get_scaled(125u);
    const gui_bitmap_argb8888_t *c150 = gui_cursor_icon_get_scaled(150u);
    const gui_bitmap_argb8888_t *c200 = gui_cursor_icon_get_scaled(200u);
    assert_not_null(c100);
    assert_eq(16u, c100->width); assert_eq(24u, c100->height);
    assert_eq(20u, c125->width); assert_eq(30u, c125->height);
    assert_eq(24u, c150->width); assert_eq(36u, c150->height);
    assert_eq(32u, c200->width); assert_eq(48u, c200->height);

    /* Scaled builtin A8 ASCII glyphs strictly grow with scale */
    gui_builtin_ascii_glyph_t g100, g150, g200;
    assert_true(gui_builtin_ascii_glyph_scaled(GUI_THEME_FONT_BODY, 100u, 'A', &g100));
    assert_true(gui_builtin_ascii_glyph_scaled(GUI_THEME_FONT_BODY, 150u, 'A', &g150));
    assert_true(gui_builtin_ascii_glyph_scaled(GUI_THEME_FONT_BODY, 200u, 'A', &g200));
    assert_true(g150.line_height > g100.line_height);
    assert_true(g200.line_height > g150.line_height);
    assert_true(g200.advance > g100.advance);

    /* Offscreen platform logical vs physical dimensions across scale changes */
    gui_config_t cfg = {
        .mode = GUI_MODE_OFFSCREEN,
        .width = 120,
        .height = 80,
    };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_not_null(plat);
    assert_eq(100u, gui_platform_get_scale_pct(plat));
    assert_eq(120u, gui_platform_get_width(plat));
    assert_eq(80u, gui_platform_get_height(plat));
    assert_eq(120u, gui_platform_get_physical_width(plat));
    assert_eq(80u, gui_platform_get_physical_height(plat));

    /* Invalid scale rejected */
    errno = 0;
    assert_eq(-1, gui_platform_set_scale_pct(plat, 133u));
    assert_eq(EINVAL, errno);

    /* Switch to 150%: logical stays 120x80, physical becomes 180x120 */
    assert_eq(0, gui_platform_set_scale_pct(plat, 150u));
    assert_eq(150u, gui_platform_get_scale_pct(plat));
    assert_eq(120u, gui_platform_get_width(plat));
    assert_eq(80u, gui_platform_get_height(plat));
    assert_eq(180u, gui_platform_get_physical_width(plat));
    assert_eq(120u, gui_platform_get_physical_height(plat));

    uint32_t delay = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(plat, &delay));
    /* Physical pixels beyond 120x80 (e.g., 179,119) are readable; 180,0 is OOB */
    assert_true(gui_platform_get_pixel(plat, 179u, 119u) != 0xFFFFFFFFu);
    assert_eq(0xFFFFFFFFu, gui_platform_get_pixel(plat, 180u, 0u));

    /* Switch to 200%: physical becomes 240x160 */
    assert_eq(0, gui_platform_set_scale_pct(plat, 200u));
    assert_eq(240u, gui_platform_get_physical_width(plat));
    assert_eq(160u, gui_platform_get_physical_height(plat));
    assert_eq(GUI_STATUS_OK, gui_platform_step(plat, &delay));
    assert_true(gui_platform_get_pixel(plat, 239u, 159u) != 0xFFFFFFFFu);

    gui_platform_destroy(plat);
}

TEST_FUNC(test_onscreen_excludes_windowed_and_offscreen)
{
    gui_test_reset();
    gui_platform_t *p = gui_platform_create(NULL);
    assert_not_null(p);

    gui_config_t win_cfg = {
        .mode = GUI_MODE_WINDOWED,
        .width = 320,
        .height = 240,
        .wm_socket_path = "/tmp/should_not_be_touched.sock",
    };
    errno = 0;
    assert_null(gui_platform_create(&win_cfg));
    assert_eq(EBUSY, errno);
    assert_eq(0, g_gui_test_counts.close);
    assert_eq(0, g_gui_test_counts.open);

    gui_config_t off_cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 64, .height = 48 };
    errno = 0;
    assert_null(gui_platform_create(&off_cfg));
    assert_eq(EBUSY, errno);
    gui_platform_destroy(p);
}

HOST_CASE(gui_platform, test_platform_batch_retry_keeps_dirty, NULL, test_platform_batch_retry_keeps_dirty, NULL);
HOST_CASE(gui_platform, test_platform_batch_overflow_falls_back_full, NULL, test_platform_batch_overflow_falls_back_full, NULL);
HOST_CASE(gui_platform, test_platform_offscreen_no_dirty, NULL, test_platform_offscreen_no_dirty, NULL);
HOST_CASE(gui_platform, test_platform_terminal_state_resets_dirty, NULL, test_platform_terminal_state_resets_dirty, NULL);
HOST_CASE(gui_platform, test_platform_batch_empty_pending_present_full, NULL, test_platform_batch_empty_pending_present_full, NULL);
HOST_CASE(gui_platform, test_config_validation, NULL, test_config_validation, NULL);
HOST_CASE(gui_platform, test_capacity_and_header, NULL, test_capacity_and_header, NULL);
HOST_CASE(gui_platform, test_rollback_each_stage, NULL, test_rollback_each_stage, NULL);
HOST_CASE(gui_platform, test_singleton_and_queries, NULL, test_singleton_and_queries, NULL);
HOST_CASE(gui_platform, test_onscreen_excludes_windowed_and_offscreen, NULL, test_onscreen_excludes_windowed_and_offscreen, NULL);
HOST_CASE(gui_platform, test_terminal_policy, NULL, test_terminal_policy, NULL);
HOST_CASE(gui_platform, test_retry_end_time, NULL, test_retry_end_time, NULL);
HOST_CASE(gui_platform, test_frame_submission, NULL, test_frame_submission, NULL);
HOST_CASE(gui_platform, test_wait_and_null_out, NULL, test_wait_and_null_out, NULL);
HOST_CASE(gui_platform, test_clock_failures, NULL, test_clock_failures, NULL);
HOST_CASE(gui_platform, test_status_reason, NULL, test_status_reason, NULL);
HOST_CASE(gui_platform, test_platform_hidpi_scaling_offscreen_and_assets, NULL, test_platform_hidpi_scaling_offscreen_and_assets, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
