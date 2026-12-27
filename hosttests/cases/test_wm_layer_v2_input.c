/* @os01-test
 * id: test_wm_layer_v2_input
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.layer_v2_input]
 */
/* GUI-6C Phase 2: Layer V2 input_rect hit-test/passthrough & Overlay AUTO_DISMISS tests. */
#define HOSTTEST_SUITE_ID wm_layer_v2_input
#include "test_framework.h"

#include "wm_scene.h"

#include <stdint.h>
#include <string.h>

typedef struct l2_capture {
    uint32_t dismiss_count;
    wm_win_handle_t dismiss_wins[8];
    uint32_t dismiss_reasons[8];

    uint32_t ptr_count;
    wm_win_handle_t ptr_wins[16];
    uint32_t ptr_kinds[16];
    uint8_t ptr_buttons[16];
    uint8_t ptr_changed[16];
} l2_capture_t;

static void cap_emit_dismiss(void *ctx, const wm_window_t *win, uint32_t reason)
{
    l2_capture_t *c = (l2_capture_t *)ctx;
    if (c->dismiss_count < 8u) {
        c->dismiss_wins[c->dismiss_count] = win->handle;
        c->dismiss_reasons[c->dismiss_count] = reason;
    }
    c->dismiss_count++;
}

static void cap_emit_pointer(void *ctx, const wm_window_t *win, const wm_evt_pointer_t *evt)
{
    l2_capture_t *c = (l2_capture_t *)ctx;
    if (c->ptr_count < 16u) {
        c->ptr_wins[c->ptr_count] = win->handle;
        c->ptr_kinds[c->ptr_count] = evt->kind;
        c->ptr_buttons[c->ptr_count] = evt->buttons;
        c->ptr_changed[c->ptr_count] = evt->changed_buttons;
    }
    c->ptr_count++;
}

static wm_window_t *make_overlay_v2(wm_scene_t *scene, uint32_t client_idx,
                                    uint32_t surf_id, uint32_t w, uint32_t h,
                                    uint32_t anchor, uint32_t flags)
{
    wm_req_create_layer_surface_v2_t req;
    memset(&req, 0, sizeof(req));
    req.surface_id = surf_id;
    req.width = w;
    req.height = h;
    req.flags = flags;
    req.layer = WM_LAYER_OVERLAY;
    req.anchor = anchor;
    req.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    snprintf(req.title, sizeof(req.title), "ov_%u", surf_id);
    return wm_scene_create_layer_window_v2(scene, client_idx, &req);
}

static void test_input_rect_passthrough_bounds_and_clamp(void)
{
    TEST_SUITE("Layer V2 input_rect hit-test, passthrough, hover sync & commit clamp");
    l2_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_pointer = cap_emit_pointer;

    wm_scene_t scene;
    wm_scene_init(&scene, 1280, 720, &ops, &cap);

    /* Decorated NORMAL window rejects set_input_rect */
    wm_window_t *app = wm_scene_create_window(&scene, 0u, 1u, 600u, 400u,
                                              WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                              "App");
    assert_not_null(app);
    wm_scene_mark_mapped(&scene, app->handle);
    assert_eq(-1, wm_scene_set_input_rect(&scene, app->handle, true, 0u, 0u, 100u, 100u));

    /* Undecorated NORMAL window accepts set_input_rect and clamps on commit shrink */
    wm_window_t *undec = wm_scene_create_window(&scene, 0u, 2u, 300u, 200u,
                                                WM_SURFACE_FLAG_RESIZABLE, "Undec");
    assert_not_null(undec);
    assert_eq(0, wm_scene_set_input_rect(&scene, undec->handle, true, 50u, 50u, 200u, 120u));
    wm_scene_mark_mapped(&scene, undec->handle);
    wm_scene_apply_commit_size(&scene, undec->handle, 120u, 100u);
    assert_true(undec->has_input_rect);
    assert_eq(50u, undec->input_rect.x);
    assert_eq(70u, undec->input_rect.w);
    assert_eq(50u, undec->input_rect.h);
    /* Shrink below origin -> collapses to 0x0 empty rect */
    wm_scene_apply_commit_size(&scene, undec->handle, 40u, 40u);
    assert_eq(0u, undec->input_rect.w);
    assert_eq(0u, undec->input_rect.h);
    wm_scene_destroy_window(&scene, undec->handle);

    /* BACKGROUND layer rejects set_input_rect */
    wm_req_create_layer_surface_v2_t bg_req;
    memset(&bg_req, 0, sizeof(bg_req));
    bg_req.surface_id = 3u;
    bg_req.width = 1280u;
    bg_req.height = 720u;
    bg_req.layer = WM_LAYER_BACKGROUND;
    wm_window_t *bg = wm_scene_create_layer_window_v2(&scene, 1u, &bg_req);
    assert_not_null(bg);
    assert_eq(-1, wm_scene_set_input_rect(&scene, bg->handle, true, 0u, 0u, 10u, 10u));

    /* Full-screen TOP overlay with local input_rect [100,100,200,100] */
    wm_window_t *ov = make_overlay_v2(&scene, 1u, 4u, 1280u, 720u,
                                      WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT, 0u);
    assert_not_null(ov);
    /* Allowed before map; uint32 overflow & out-of-bounds rejected */
    assert_eq(-1, wm_scene_set_input_rect(&scene, ov->handle, true, UINT32_MAX, 0u, 10u, 10u));
    assert_eq(-1, wm_scene_set_input_rect(&scene, ov->handle, true, 1200u, 0u, 100u, 10u));
    assert_eq(-1, wm_scene_set_input_rect(&scene, ov->handle, false, 1u, 0u, 0u, 0u));
    assert_eq(0, wm_scene_set_input_rect(&scene, ov->handle, true, 100u, 100u, 200u, 100u));
    wm_scene_mark_mapped(&scene, ov->handle);

    /* Inside input_rect hits overlay; outside passes through to app */
    wm_win_handle_t hit = 0;
    assert_eq((int)WM_HIT_CLIENT, (int)wm_scene_hit_test(&scene, 150, 150, &hit));
    assert_eq(ov->handle, hit);

    wm_irect_t app_cr = wm_window_content_rect(app);
    int32_t pass_x = app_cr.x + 350;
    int32_t pass_y = app_cr.y + 250;
    assert_eq((int)WM_HIT_CLIENT, (int)wm_scene_hit_test(&scene, pass_x, pass_y, &hit));
    assert_eq(app->handle, hit);

    /* Hover sync when dynamically updating input_rect to 0x0 empty passthrough */
    wm_scene_handle_pointer_at(&scene, 150, 150, 0u, 0u, 0, 10u);
    assert_eq(ov->handle, scene.hovered_win);
    cap.ptr_count = 0;
    assert_eq(0, wm_scene_set_input_rect(&scene, ov->handle, true, 0u, 0u, 0u, 0u));
    assert_true(scene.hovered_win != ov->handle);
    bool saw_leave = false;
    for (uint32_t i = 0; i < cap.ptr_count; ++i) {
        if (cap.ptr_wins[i] == ov->handle && cap.ptr_kinds[i] == WM_POINTER_LEAVE) {
            saw_leave = true;
        }
    }
    assert_true(saw_leave);

    /* Reset to full surface restores hit across entire overlay */
    assert_eq(0, wm_scene_set_input_rect(&scene, ov->handle, false, 0u, 0u, 0u, 0u));
    assert_eq((int)WM_HIT_CLIENT, (int)wm_scene_hit_test(&scene, pass_x, pass_y, &hit));
    assert_eq(ov->handle, hit);
}

static void test_overlay_auto_dismiss_and_paired_release_suppression(void)
{
    TEST_SUITE("Overlay AUTO_DISMISS outside click, paired release swallow & grab isolation");
    l2_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_pointer = cap_emit_pointer;
    ops.emit_dismiss = cap_emit_dismiss;

    wm_scene_t scene;
    wm_scene_init(&scene, 1280, 720, &ops, &cap);

    wm_window_t *app = wm_scene_create_window(&scene, 0u, 1u, 800u, 500u,
                                              WM_SURFACE_FLAG_DECORATED, "App");
    assert_not_null(app);
    wm_scene_mark_mapped(&scene, app->handle);

    /* Overlay anchored top-left [0..200, 0..150] with AUTO_DISMISS */
    wm_window_t *ov = make_overlay_v2(&scene, 1u, 10u, 200u, 150u,
                                      WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT,
                                      WM_SURFACE_FLAG_AUTO_DISMISS);
    assert_not_null(ov);
    assert_true(ov->auto_dismiss);
    wm_scene_mark_mapped(&scene, ov->handle);

    /* 1. Hover & wheel outside overlay must NOT trigger dismiss */
    wm_scene_handle_pointer_at(&scene, 500, 400, 0u, 0u, 0, 10u);
    wm_scene_handle_pointer_at(&scene, 500, 400, 0u, 0u, 1, 20u);
    assert_eq(0u, cap.dismiss_count);

    /* 2. Click inside overlay delivers button to overlay and does NOT dismiss */
    cap.ptr_count = 0;
    wm_scene_handle_pointer_at(&scene, 50, 50, 1u, 1u, 0, 30u);
    wm_scene_handle_pointer_at(&scene, 50, 50, 0u, 1u, 0, 40u);
    assert_eq(0u, cap.dismiss_count);
    bool ov_got_btn = false;
    for (uint32_t i = 0; i < cap.ptr_count; ++i) {
        if (cap.ptr_wins[i] == ov->handle && cap.ptr_kinds[i] == WM_POINTER_BUTTON) {
            ov_got_btn = true;
        }
    }
    assert_true(ov_got_btn);

    /* 3. Click outside overlay triggers WM_EVT_DISMISS(OUTSIDE_CLICK), swallows press AND paired release */
    wm_irect_t app_cr = wm_window_content_rect(app);
    int32_t out_x = app_cr.x + 300;
    int32_t out_y = app_cr.y + 250;
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 0u, 0u, 0, 50u);
    cap.ptr_count = 0;
    cap.dismiss_count = 0;
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 1u, 1u, 0, 60u);
    assert_eq(1u, cap.dismiss_count);
    assert_eq(ov->handle, cap.dismiss_wins[0]);
    assert_eq((uint32_t)WM_DISMISS_OUTSIDE_CLICK, cap.dismiss_reasons[0]);
    assert_eq(1u, scene.suppressed_buttons);
    /* Destroy overlay before release (simulating Shell async destroy on dismiss) */
    wm_scene_destroy_window(&scene, ov->handle);
    /* Release must be swallowed with zero button events reaching app */
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 0u, 1u, 0, 70u);
    assert_eq(0u, scene.suppressed_buttons);
    for (uint32_t i = 0; i < cap.ptr_count; ++i) {
        assert_true(!(cap.ptr_wins[i] == app->handle && cap.ptr_kinds[i] == WM_POINTER_BUTTON));
    }

    /* 4. Subsequent normal click on app works normally */
    cap.ptr_count = 0;
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 1u, 1u, 0, 80u);
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 0u, 1u, 0, 90u);
    uint32_t app_btns = 0;
    for (uint32_t i = 0; i < cap.ptr_count; ++i) {
        if (cap.ptr_wins[i] == app->handle && cap.ptr_kinds[i] == WM_POINTER_BUTTON) {
            app_btns++;
        }
    }
    assert_eq(2u, app_btns);

    /* 5. Pointer grab isolates AUTO_DISMISS */
    wm_window_t *ov2 = make_overlay_v2(&scene, 1u, 11u, 200u, 150u,
                                       WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT,
                                       WM_SURFACE_FLAG_AUTO_DISMISS);
    assert_not_null(ov2);
    wm_scene_mark_mapped(&scene, ov2->handle);
    assert_eq(0, wm_scene_request_grab(&scene, ov2->handle, WM_GRAB_POINTER, 0u));
    cap.dismiss_count = 0;
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 1u, 1u, 0, 100u);
    wm_scene_handle_pointer_at(&scene, out_x, out_y, 0u, 1u, 0, 110u);
    assert_eq(0u, cap.dismiss_count);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_input_rect_passthrough_bounds_and_clamp, NULL, test_input_rect_passthrough_bounds_and_clamp, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_overlay_auto_dismiss_and_paired_release_suppression, NULL, test_overlay_auto_dismiss_and_paired_release_suppression, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
