/* @os01-test
 * id: test_wm_state_machine
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.state_machine]
 */
/* GUI-6B Phase 1: WM orthogonal window state machine & Z-order unit tests. */
#define HOSTTEST_SUITE_ID wm_state_machine
#include "test_framework.h"

#include "wm_scene.h"

#include <stdint.h>
#include <string.h>

typedef struct sm_capture {
    uint32_t           cfg_count;
    wm_win_handle_t    last_cfg_win;
    wm_evt_configure_t last_cfg;
    uint32_t           focus_count;
    wm_win_handle_t    last_focus_win;
    uint32_t           last_focused;
    uint32_t           grab_count;
    wm_evt_grab_state_t last_grab;
} sm_capture_t;

static void cap_configure(void *ctx, const wm_window_t *win,
                          const wm_evt_configure_t *evt)
{
    sm_capture_t *c = (sm_capture_t *)ctx;
    c->cfg_count++;
    c->last_cfg_win = win->handle;
    c->last_cfg = *evt;
}

static void cap_focus(void *ctx, const wm_window_t *win,
                      const wm_evt_focus_t *evt)
{
    sm_capture_t *c = (sm_capture_t *)ctx;
    c->focus_count++;
    c->last_focus_win = win->handle;
    c->last_focused = evt->focused;
}

static void cap_grab(void *ctx, const wm_window_t *win,
                     const wm_evt_grab_state_t *evt)
{
    (void)win;
    sm_capture_t *c = (sm_capture_t *)ctx;
    c->grab_count++;
    c->last_grab = *evt;
}

static void init_scene(wm_scene_t *sc, sm_capture_t *cap, int32_t w, int32_t h)
{
    memset(cap, 0, sizeof(*cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_configure = cap_configure;
    ops.emit_focus = cap_focus;
    ops.emit_grab_state = cap_grab;
    wm_scene_init(sc, w, h, &ops, cap);
}

static int z_index_of(const wm_scene_t *sc, wm_win_handle_t h)
{
    for (uint32_t i = 0; i < sc->z_count; ++i) {
        if (sc->z_order[i] == h) {
            return (int)i;
        }
    }
    return -1;
}

static void test_mode_transitions_and_snapshots(void)
{
    TEST_SUITE("WM state machine transitions, saved_floating & pre_fullscreen_mode");
    wm_scene_t sc;
    sm_capture_t cap;
    init_scene(&sc, &cap, 1280, 720);

    /* Add a 36px top bar so work_area is [0, 36, 1280, 684] */
    wm_req_create_layer_surface_t top_req;
    memset(&top_req, 0, sizeof(top_req));
    top_req.surface_id = 1;
    top_req.width = 1280;
    top_req.height = 36;
    top_req.layer = WM_LAYER_TOP;
    top_req.exclusive_zone = 36;
    wm_window_t *topbar = wm_scene_create_layer_window(&sc, 0, &top_req);
    assert_true(topbar != NULL);
    wm_scene_mark_mapped(&sc, topbar->handle);

    wm_window_t *w = wm_scene_create_window(
        &sc, 1, 10, 400, 300,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "App");
    assert_true(w != NULL);
    wm_scene_mark_mapped(&sc, w->handle);
    int32_t orig_x = w->frame_x;
    int32_t orig_y = w->frame_y;

    /* FLOATING -> MAXIMIZED */
    assert_eq(wm_scene_set_window_mode(&sc, w->handle, WM_WIN_MODE_MAXIMIZED), 0);
    assert_eq(w->mode, WM_WIN_MODE_MAXIMIZED);
    assert_true(w->saved_floating.valid);
    assert_eq(w->saved_floating.frame_x, orig_x);
    assert_eq(w->saved_floating.frame_y, orig_y);
    assert_eq(w->saved_floating.content_w, 400u);
    assert_eq(w->saved_floating.content_h, 300u);
    assert_eq(w->frame_x, 0);
    assert_eq(w->frame_y, 36);
    assert_eq(w->ssd.radius_px, 0);
    assert_true((cap.last_cfg.state_flags & WM_STATE_MAXIMIZED) != 0u);
    assert_eq(cap.last_cfg.width, (uint32_t)(1280 - 2 * w->ssd.border_px));
    assert_eq(cap.last_cfg.height, (uint32_t)(684 - w->ssd.title_h_px - w->ssd.border_px));

    /* MAXIMIZED -> TILED_LEFT must NOT overwrite saved_floating */
    assert_eq(wm_scene_set_window_mode(&sc, w->handle, WM_WIN_MODE_TILED_LEFT), 0);
    assert_eq(w->mode, WM_WIN_MODE_TILED_LEFT);
    assert_eq(w->saved_floating.content_w, 400u);
    assert_eq(w->frame_x, 0);
    assert_eq(w->frame_y, 36);
    assert_true((cap.last_cfg.state_flags & WM_STATE_TILED_LEFT) != 0u);
    assert_eq(cap.last_cfg.width, (uint32_t)(640 - 2 * w->ssd.border_px));

    /* TILED_LEFT -> FULLSCREEN -> toggle back restores TILED_LEFT */
    assert_eq(wm_scene_toggle_fullscreen(&sc, w->handle), 0);
    assert_eq(w->mode, WM_WIN_MODE_FULLSCREEN);
    assert_eq(w->pre_fullscreen_mode, WM_WIN_MODE_TILED_LEFT);
    assert_eq(w->ssd.title_h_px, 0);
    assert_eq(w->ssd.border_px, 0);
    assert_eq(w->frame_x, 0);
    assert_eq(w->frame_y, 0);
    assert_eq(cap.last_cfg.width, 1280u);
    assert_eq(cap.last_cfg.height, 720u);
    assert_true((cap.last_cfg.state_flags & WM_STATE_FULLSCREEN) != 0u);

    /* Apply commit size and verify FULLSCREEN visible frame covers full screen */
    wm_scene_apply_commit_size(&sc, w->handle, 1280, 720);
    wm_irect_t vf = wm_scene_visible_frame(&sc, w);
    assert_eq(vf.x, 0);
    assert_eq(vf.y, 0);
    assert_eq(vf.w, 1280);
    assert_eq(vf.h, 720);

    assert_eq(wm_scene_toggle_fullscreen(&sc, w->handle), 0);
    assert_eq(w->mode, WM_WIN_MODE_TILED_LEFT);

    /* TILED_LEFT -> TILED_RIGHT -> FLOATING restores original saved_floating */
    assert_eq(wm_scene_set_window_mode(&sc, w->handle, WM_WIN_MODE_TILED_RIGHT), 0);
    assert_eq(w->frame_x, 640);
    assert_true((cap.last_cfg.state_flags & WM_STATE_TILED_RIGHT) != 0u);

    assert_eq(wm_scene_set_window_mode(&sc, w->handle, WM_WIN_MODE_FLOATING), 0);
    assert_eq(w->mode, WM_WIN_MODE_FLOATING);
    assert_eq(w->frame_x, orig_x);
    assert_eq(w->frame_y, orig_y);
    assert_eq(cap.last_cfg.width, 400u);
    assert_eq(cap.last_cfg.height, 300u);
    assert_eq(w->ssd.radius_px, GFX_RADIUS_WINDOW);
}

static void test_fullscreen_zorder_vs_top_and_overlay(void)
{
    TEST_SUITE("FULLSCREEN Z-order above TOP and below OVERLAY");
    wm_scene_t sc;
    sm_capture_t cap;
    init_scene(&sc, &cap, 1280, 720);

    wm_req_create_layer_surface_t top_req;
    memset(&top_req, 0, sizeof(top_req));
    top_req.surface_id = 1;
    top_req.width = 1280;
    top_req.height = 36;
    top_req.layer = WM_LAYER_TOP;
    top_req.exclusive_zone = 36;
    wm_window_t *topbar = wm_scene_create_layer_window(&sc, 0, &top_req);
    wm_scene_mark_mapped(&sc, topbar->handle);

    wm_req_create_layer_surface_t ov_req;
    memset(&ov_req, 0, sizeof(ov_req));
    ov_req.surface_id = 2;
    ov_req.width = 200;
    ov_req.height = 100;
    ov_req.layer = WM_LAYER_OVERLAY;
    wm_window_t *overlay = wm_scene_create_layer_window(&sc, 0, &ov_req);
    wm_scene_mark_mapped(&sc, overlay->handle);

    wm_window_t *w = wm_scene_create_window(
        &sc, 1, 10, 400, 300,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "Game");
    wm_scene_mark_mapped(&sc, w->handle);

    assert_true(z_index_of(&sc, w->handle) < z_index_of(&sc, topbar->handle));
    assert_true(z_index_of(&sc, topbar->handle) < z_index_of(&sc, overlay->handle));

    /* Enter FULLSCREEN: above TOP, below OVERLAY */
    assert_eq(wm_scene_toggle_fullscreen(&sc, w->handle), 0);
    wm_scene_apply_commit_size(&sc, w->handle, 1280, 720);
    assert_true(z_index_of(&sc, w->handle) > z_index_of(&sc, topbar->handle));
    assert_true(z_index_of(&sc, w->handle) < z_index_of(&sc, overlay->handle));

    /* Hit test at (10, 10) hits FULLSCREEN window, NOT topbar */
    wm_win_handle_t hit = 0;
    wm_hit_zone_t z = wm_scene_hit_test(&sc, 10, 10, &hit);
    assert_eq(z, WM_HIT_CLIENT);
    assert_eq(hit, w->handle);

    /* Minimize FULLSCREEN window: drops below TOP, hit test sees topbar again */
    assert_eq(wm_scene_set_minimized(&sc, w->handle, true), 0);
    assert_eq(w->mode, WM_WIN_MODE_FULLSCREEN);
    assert_true(z_index_of(&sc, w->handle) < z_index_of(&sc, topbar->handle));
    z = wm_scene_hit_test(&sc, 10, 10, &hit);
    assert_eq(hit, topbar->handle);

    /* Restore FULLSCREEN window: re-elevated above TOP, below OVERLAY */
    assert_eq(wm_scene_restore_window(&sc, w->handle), 0);
    assert_eq(w->mode, WM_WIN_MODE_FULLSCREEN);
    assert_true(z_index_of(&sc, w->handle) > z_index_of(&sc, topbar->handle));
    assert_true(z_index_of(&sc, w->handle) < z_index_of(&sc, overlay->handle));
}

static void test_minimized_orthogonality_and_rejects(void)
{
    TEST_SUITE("Orthogonal minimized semantics & fixed/layer rejections");
    wm_scene_t sc;
    sm_capture_t cap;
    init_scene(&sc, &cap, 1280, 720);

    wm_window_t *w1 = wm_scene_create_window(
        &sc, 1, 1, 300, 200,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W1");
    wm_window_t *w2 = wm_scene_create_window(
        &sc, 2, 2, 300, 200,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W2");
    wm_window_t *fixed = wm_scene_create_window(
        &sc, 3, 3, 240, 160, WM_SURFACE_FLAG_DECORATED, "Fixed");
    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);
    wm_scene_mark_mapped(&sc, fixed->handle);

    /* Non-resizable NORMAL rejects mode change but allows minimize */
    assert_eq(wm_scene_set_window_mode(&sc, fixed->handle, WM_WIN_MODE_MAXIMIZED), -1);
    assert_eq(wm_scene_set_minimized(&sc, fixed->handle, true), 0);
    assert_true(fixed->minimized);
    assert_false(wm_scene_window_is_visible(&sc, fixed));

    /* Maximize w2, acquire grab, then minimize */
    wm_scene_set_focus(&sc, w2->handle);
    assert_eq(wm_scene_toggle_maximize(&sc, w2->handle), 0);
    assert_eq(wm_scene_request_grab(&sc, w2->handle, WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(sc.keyboard_grab_win, w2->handle);

    assert_eq(wm_scene_set_minimized(&sc, w2->handle, true), 0);
    assert_true(w2->minimized);
    assert_eq(w2->mode, WM_WIN_MODE_MAXIMIZED);
    assert_eq(sc.keyboard_grab_win, 0u);
    assert_eq(sc.focused_win, w1->handle);
    assert_false(wm_scene_window_is_visible(&sc, w2));

    /* Restore preserves MAXIMIZED and regains focus */
    assert_eq(wm_scene_restore_window(&sc, w2->handle), 0);
    assert_false(w2->minimized);
    assert_eq(w2->mode, WM_WIN_MODE_MAXIMIZED);
    assert_eq(sc.focused_win, w2->handle);

    /* TOP layer rejects mode change and minimize */
    wm_req_create_layer_surface_t top_req;
    memset(&top_req, 0, sizeof(top_req));
    top_req.surface_id = 99;
    top_req.width = 1280;
    top_req.height = 32;
    top_req.layer = WM_LAYER_TOP;
    wm_window_t *top = wm_scene_create_layer_window(&sc, 4, &top_req);
    wm_scene_mark_mapped(&sc, top->handle);
    assert_eq(wm_scene_set_window_mode(&sc, top->handle, WM_WIN_MODE_MAXIMIZED), -1);
    assert_eq(wm_scene_set_minimized(&sc, top->handle, true), -1);
}

static void test_cycle_focus_and_show_desktop_and_narrow_wa(void)
{
    TEST_SUITE("Cycle focus (0/1/N), show desktop & narrow work_area clamp");
    wm_scene_t sc;
    sm_capture_t cap;
    init_scene(&sc, &cap, 800, 120);

    /* 0 windows */
    assert_eq(wm_scene_cycle_focus(&sc, false), 0u);
    assert_eq(wm_scene_cycle_focus(&sc, true), 0u);

    /* Narrow work area: top bar 30px -> wa.h = 90 (WM_MIN_WORK_AREA_H) */
    wm_req_create_layer_surface_t top_req;
    memset(&top_req, 0, sizeof(top_req));
    top_req.surface_id = 1;
    top_req.width = 800;
    top_req.height = 30;
    top_req.layer = WM_LAYER_TOP;
    top_req.exclusive_zone = 30;
    wm_window_t *top = wm_scene_create_layer_window(&sc, 0, &top_req);
    assert_true(top != NULL);
    wm_scene_mark_mapped(&sc, top->handle);

    wm_window_t *a = wm_scene_create_window(
        &sc, 1, 10, 200, 100,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "A");
    wm_scene_mark_mapped(&sc, a->handle);

    /* Maximize in narrow wa.h=90: 90 - 42 - 1 = 47 (< 64), must not underflow */
    assert_eq(wm_scene_toggle_maximize(&sc, a->handle), 0);
    assert_eq(cap.last_cfg.height, 47u);
    assert_eq(wm_scene_toggle_maximize(&sc, a->handle), 0);

    /* 1 window cycle is stable */
    assert_eq(wm_scene_cycle_focus(&sc, false), a->handle);
    assert_eq(wm_scene_cycle_focus(&sc, true), a->handle);

    /* 3 windows cycle forward & reverse */
    wm_window_t *b = wm_scene_create_window(
        &sc, 2, 11, 200, 100,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "B");
    wm_window_t *c = wm_scene_create_window(
        &sc, 3, 12, 200, 100,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "C");
    wm_scene_mark_mapped(&sc, b->handle);
    wm_scene_mark_mapped(&sc, c->handle);
    /* Stack bottom->top: A, B, C (C focused) */
    assert_eq(sc.focused_win, c->handle);
    assert_eq(wm_scene_cycle_focus(&sc, false), a->handle);
    assert_eq(wm_scene_cycle_focus(&sc, false), b->handle);
    assert_eq(wm_scene_cycle_focus(&sc, false), c->handle);

    assert_eq(wm_scene_cycle_focus(&sc, true), b->handle);
    assert_eq(wm_scene_cycle_focus(&sc, true), a->handle);
    assert_eq(wm_scene_cycle_focus(&sc, true), c->handle);

    /* Show desktop minimizes all, second call restores all */
    wm_scene_toggle_show_desktop(&sc);
    assert_true(a->minimized && b->minimized && c->minimized);
    wm_scene_toggle_show_desktop(&sc);
    assert_false(a->minimized || b->minimized || c->minimized);
}

HOST_CASE(wm_state_machine, mode_transitions_and_snapshots, NULL,
          test_mode_transitions_and_snapshots, NULL);
HOST_CASE(wm_state_machine, fullscreen_zorder_vs_top_and_overlay, NULL,
          test_fullscreen_zorder_vs_top_and_overlay, NULL);
HOST_CASE(wm_state_machine, minimized_orthogonality_and_rejects, NULL,
          test_minimized_orthogonality_and_rejects, NULL);
static void test_key_target_focus_grab_and_destroy_transitions(void)
{
    TEST_SUITE("wm_scene_key_target across focus, keyboard grab, minimize & destroy");
    assert_eq(wm_scene_key_target(NULL), 0u);

    wm_scene_t sc;
    sm_capture_t cap;
    init_scene(&sc, &cap, 1280, 720);
    assert_eq(wm_scene_key_target(&sc), 0u);

    wm_window_t *w1 = wm_scene_create_window(
        &sc, 1, 10, 300, 200,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W1");
    wm_window_t *w2 = wm_scene_create_window(
        &sc, 2, 11, 300, 200,
        WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE, "W2");
    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);
    assert_eq(wm_scene_key_target(&sc), w2->handle);

    /* Keyboard grab on w2 keeps w2 as key target; focus switch to w1 releases grab and updates target. */
    assert_eq(wm_scene_request_grab(&sc, w2->handle, WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(wm_scene_key_target(&sc), w2->handle);
    wm_scene_set_focus(&sc, w1->handle);
    assert_eq(sc.keyboard_grab_win, 0u);
    assert_eq(wm_scene_key_target(&sc), w1->handle);

    /* When keyboard_grab_win differs from focused_win, grab window takes precedence. */
    sc.keyboard_grab_win = w2->handle;
    assert_eq(wm_scene_key_target(&sc), w2->handle);
    wm_scene_release_all_grabs(&sc);
    assert_eq(wm_scene_key_target(&sc), w1->handle);

    /* Destroying focused window updates key target to remaining window, then 0. */
    wm_scene_destroy_window(&sc, w1->handle);
    assert_eq(wm_scene_key_target(&sc), w2->handle);
    wm_scene_destroy_window(&sc, w2->handle);
    assert_eq(wm_scene_key_target(&sc), 0u);
}

HOST_CASE(wm_state_machine, cycle_focus_and_show_desktop_and_narrow_wa, NULL,
          test_cycle_focus_and_show_desktop_and_narrow_wa, NULL);
HOST_CASE(wm_state_machine, key_target_focus_grab_and_destroy_transitions, NULL,
          test_key_target_focus_grab_and_destroy_transitions, NULL);

HOST_CASE_MAIN("hosttests")
