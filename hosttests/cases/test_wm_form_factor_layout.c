/* @os01-test
 * id: test_wm_form_factor_layout
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.form_factor]
 */
/* GUI-6B Phase 2: Three-form-factor responsive layout engine unit tests. */
#define HOSTTEST_SUITE_ID wm_form_factor_layout
#include "test_framework.h"

#include "wm_scene.h"

#include <stdint.h>
#include <string.h>

typedef struct ff_capture {
    uint32_t           cfg_count;
    wm_win_handle_t    last_cfg_win;
    wm_evt_configure_t last_cfg;
} ff_capture_t;

static void ff_cap_configure(void *ctx, const wm_window_t *win,
                             const wm_evt_configure_t *evt)
{
    ff_capture_t *c = (ff_capture_t *)ctx;
    c->cfg_count++;
    c->last_cfg_win = win->handle;
    c->last_cfg = *evt;
}

static void init_ff_scene(wm_scene_t *sc, ff_capture_t *cap, int32_t w, int32_t h)
{
    memset(cap, 0, sizeof(*cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_configure = ff_cap_configure;
    wm_scene_init(sc, w, h, &ops, cap);
}

static void test_form_factor_detection_boundaries(void)
{
    TEST_SUITE("Pure-integer logical width form-factor detection");
    /* Desktop >= 1024 dp */
    assert_eq(wm_scene_detect_form_factor(1024, 100), WM_FORM_DESKTOP);
    assert_eq(wm_scene_detect_form_factor(1280, 100), WM_FORM_DESKTOP);
    assert_eq(wm_scene_detect_form_factor(1920, 150), WM_FORM_DESKTOP); /* 1280 dp */

    /* Compact 600..1023 dp */
    assert_eq(wm_scene_detect_form_factor(1280, 150), WM_FORM_COMPACT); /* 853 dp (RPi 5 7") */
    assert_eq(wm_scene_detect_form_factor(1023, 100), WM_FORM_COMPACT);
    assert_eq(wm_scene_detect_form_factor(600, 100), WM_FORM_COMPACT);

    /* Mobile < 600 dp */
    assert_eq(wm_scene_detect_form_factor(599, 100), WM_FORM_MOBILE);
    assert_eq(wm_scene_detect_form_factor(390, 100), WM_FORM_MOBILE);
    assert_eq(wm_scene_detect_form_factor(1080, 200), WM_FORM_MOBILE);  /* 540 dp */
}

static void test_desktop_edge_snap_and_tearoff(void)
{
    TEST_SUITE("Desktop edge snap (left/right/top) and tear-off restore");
    wm_scene_t sc;
    ff_capture_t cap;
    init_ff_scene(&sc, &cap, 1280, 720);
    assert_eq(sc.form_factor, WM_FORM_DESKTOP);

    wm_window_t *w = wm_scene_create_window(
        &sc, 1, 1, 400, 300,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "SnapWin");
    wm_scene_mark_mapped(&sc, w->handle);
    w->frame_x = 200;
    w->frame_y = 100;

    /* Grab titlebar and release near left edge -> TILED_LEFT */
    wm_scene_handle_pointer(&sc, 250, 115, 1u, 1u, 0);
    assert_eq(sc.interact_mode, WM_INTERACT_MOVE);
    wm_scene_handle_pointer(&sc, 5, 200, 1u, 0u, 0);
    wm_scene_handle_pointer(&sc, 5, 200, 0u, 1u, 0);
    assert_eq(w->mode, WM_WIN_MODE_TILED_LEFT);
    assert_eq(w->frame_x, 0);
    wm_scene_apply_commit_size(&sc, w->handle, cap.last_cfg.width, cap.last_cfg.height);

    /* Tear-off from TILED_LEFT titlebar by dragging > 8dp */
    wm_scene_handle_pointer(&sc, 100, 15, 1u, 1u, 0);
    assert_eq(sc.interact_mode, WM_INTERACT_TEAROFF);
    /* Small jitter <= 8dp stays TILED_LEFT */
    wm_scene_handle_pointer(&sc, 104, 17, 1u, 0u, 0);
    assert_eq(w->mode, WM_WIN_MODE_TILED_LEFT);
    /* Drag > 8dp restores FLOATING and enters MOVE */
    wm_scene_handle_pointer(&sc, 130, 40, 1u, 0u, 0);
    assert_eq(w->mode, WM_WIN_MODE_FLOATING);
    assert_eq(sc.interact_mode, WM_INTERACT_MOVE);

    /* Release near right edge -> TILED_RIGHT */
    wm_scene_handle_pointer(&sc, 1275, 200, 1u, 0u, 0);
    wm_scene_handle_pointer(&sc, 1275, 200, 0u, 1u, 0);
    assert_eq(w->mode, WM_WIN_MODE_TILED_RIGHT);
    assert_eq(w->frame_x, 640);

    /* Restore floating, drag to top edge -> MAXIMIZED */
    assert_eq(wm_scene_set_window_mode(&sc, w->handle, WM_WIN_MODE_FLOATING), 0);
    wm_scene_apply_commit_size(&sc, w->handle, 400, 300);
    w->frame_x = 300;
    w->frame_y = 200;
    wm_scene_handle_pointer(&sc, 350, 215, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, 500, 4, 1u, 0u, 0);
    wm_scene_handle_pointer(&sc, 500, 4, 0u, 1u, 0);
    assert_eq(w->mode, WM_WIN_MODE_MAXIMIZED);
}

static void test_compact_single_and_split_layout(void)
{
    TEST_SUITE("Compact 7\" single-window, split 2-slot & auto-expand");
    wm_scene_t sc;
    ff_capture_t cap;
    init_ff_scene(&sc, &cap, 1280, 720);
    wm_scene_set_scale(&sc, 150);
    assert_eq(sc.form_factor, WM_FORM_COMPACT);

    wm_window_t *w1 = wm_scene_create_window(
        &sc, 1, 1, 400, 300,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "Term");
    wm_window_t *w2 = wm_scene_create_window(
        &sc, 2, 2, 400, 300,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "Notes");
    wm_window_t *w3 = wm_scene_create_window(
        &sc, 3, 3, 400, 300,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "Files");

    wm_scene_mark_mapped(&sc, w1->handle);
    /* Single window in Compact: 6dp pad @ 150% = 9px, 30dp btn @ 150% = 45px */
    assert_eq(w1->frame_x, 9);
    assert_eq(w1->frame_y, 9);
    assert_eq(w1->ssd.btn_size_px, 45);
    assert_eq(w1->ssd.resize_grip_px, 0);
    assert_true(wm_scene_window_is_visible(&sc, w1));

    wm_scene_mark_mapped(&sc, w2->handle);
    wm_scene_mark_mapped(&sc, w3->handle);
    /* Single-window mode: only focused top window w3 is visible */
    assert_true(wm_scene_window_is_visible(&sc, w3));
    assert_false(wm_scene_window_is_visible(&sc, w2));
    assert_false(wm_scene_window_is_visible(&sc, w1));

    /* Enable compact_split: 2 slots visible side-by-side, 3rd hidden */
    wm_scene_toggle_compact_split(&sc);
    assert_true(sc.compact_split);
    assert_true(sc.compact_slots[0] != 0 && sc.compact_slots[1] != 0);
    wm_window_t *s0 = wm_scene_get_window(&sc, sc.compact_slots[0]);
    wm_window_t *s1 = wm_scene_get_window(&sc, sc.compact_slots[1]);
    assert_true(wm_scene_window_is_visible(&sc, s0));
    assert_true(wm_scene_window_is_visible(&sc, s1));
    assert_true(s0->frame_x < s1->frame_x);
    assert_false(wm_scene_window_is_visible(&sc, w1));

    /* Minimize w1 and s1 so only 1 window remains -> auto-expands full width */
    assert_eq(wm_scene_set_minimized(&sc, w1->handle, true), 0);
    assert_eq(wm_scene_set_minimized(&sc, s1->handle, true), 0);
    assert_eq(sc.compact_slots[0], s0->handle);
    assert_eq(sc.compact_slots[1], 0u);
    assert_eq(s0->frame_x, 9);
    assert_true(cap.last_cfg.width > 1200u);
}

static void test_mobile_borderless_and_dynamic_override(void)
{
    TEST_SUITE("Mobile borderless fullscreen & dynamic form-factor switch");
    wm_scene_t sc;
    ff_capture_t cap;
    init_ff_scene(&sc, &cap, 390, 844);
    assert_eq(sc.form_factor, WM_FORM_MOBILE);

    wm_window_t *w1 = wm_scene_create_window(
        &sc, 1, 1, 300, 400,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "MobileApp");
    wm_scene_mark_mapped(&sc, w1->handle);
    assert_eq(w1->ssd.title_h_px, 0);
    assert_eq(w1->ssd.border_px, 0);
    assert_eq(w1->ssd.radius_px, 0);
    assert_eq(w1->frame_x, 0);
    assert_eq(w1->frame_y, 0);
    assert_eq(cap.last_cfg.width, 390u);
    assert_eq(cap.last_cfg.height, 844u);

    /* Override to Desktop: restores SSD chrome */
    wm_scene_set_form_factor_override(&sc, true, WM_FORM_DESKTOP);
    assert_eq(sc.form_factor, WM_FORM_DESKTOP);
    assert_eq(w1->ssd.title_h_px, GFX_CHROME_TITLEBAR_H);
    assert_eq(w1->ssd.radius_px, GFX_RADIUS_WINDOW);
}

HOST_CASE(wm_form_factor_layout, form_factor_detection_boundaries, NULL,
          test_form_factor_detection_boundaries, NULL);
HOST_CASE(wm_form_factor_layout, desktop_edge_snap_and_tearoff, NULL,
          test_desktop_edge_snap_and_tearoff, NULL);
HOST_CASE(wm_form_factor_layout, compact_single_and_split_layout, NULL,
          test_compact_single_and_split_layout, NULL);
HOST_CASE(wm_form_factor_layout, mobile_borderless_and_dynamic_override, NULL,
          test_mobile_borderless_and_dynamic_override, NULL);

HOST_CASE_MAIN("hosttests")
