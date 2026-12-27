/* @os01-test
 * id: test_wm_m3_ssd_render
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.m3_ssd_render]
 */
/* GUI-6B Phase 3: Material 3 SSD rendering, bridge, buttons, shadows, and layering tests. */
#define HOSTTEST_SUITE_ID wm_m3_ssd_render
#include "test_framework.h"

#include <gfx.h>
#include <gfx_m3.h>
#include <gfx_tokens.h>
#include "internal.h"
#include "wm_render.h"
#include "wm_scene.h"
#include "wm_server.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define M3T_W 640u
#define M3T_H 400u

static void init_fb(gfx_handle_t *gfx, uint32_t *pixels, uint32_t w, uint32_t h)
{
    memset(gfx, 0, sizeof(*gfx));
    memset(pixels, 0, (size_t)w * (size_t)h * 4u);
    gfx->fd = -1;
    gfx->info.width = w;
    gfx->info.height = h;
    gfx->info.stride = w * 4u;
    gfx->pixels = pixels;
    gfx->pixels_bytes = (size_t)w * (size_t)h * 4u;
    gfx->clip_x = 0;
    gfx->clip_y = 0;
    gfx->clip_w = w;
    gfx->clip_h = h;
}

static void attach_buf(wm_server_t *srv, wm_win_handle_t h,
                       uint32_t *buf, uint32_t w, uint32_t h_px)
{
    wm_win_shm_state_t *ws = &srv->win_shm[h - 1u];
    memset(ws, 0, sizeof(*ws));
    ws->has_active = true;
    ws->active_slot = 0u;
    ws->active_gen = 1u;
    ws->slots[0].mapped = true;
    ws->slots[0].buffer_gen = 1u;
    ws->slots[0].width = w;
    ws->slots[0].height = h_px;
    ws->slots[0].stride = w * 4u;
    ws->slots[0].format = WM_FORMAT_XRGB8888;
    ws->slots[0].byte_size = w * h_px * 4u;
    ws->slots[0].addr = buf;
}

typedef struct bridge_cb_ctx {
    uint32_t *src;
    uint32_t  w;
    uint32_t  h;
} bridge_cb_ctx_t;

static void bridge_blit_cb(gfx_surface_t *s, void *ctx_ptr)
{
    const bridge_cb_ctx_t *ctx = (const bridge_cb_ctx_t *)ctx_ptr;
    gfx_m3_blit_xrgb(s, 10, 12, ctx->src, ctx->w * 4u, ctx->w, ctx->h);
}

static void test_m3_bridge_and_clipping(void)
{
    uint32_t *fb = (uint32_t *)calloc(64u * 64u, sizeof(uint32_t));
    uint32_t *src = (uint32_t *)calloc(16u * 16u, sizeof(uint32_t));
    assert_not_null(fb);
    assert_not_null(src);

    for (uint32_t i = 0; i < 16u * 16u; ++i) {
        src[i] = 0x00123456u + i;
    }

    gfx_handle_t gfx;
    init_fb(&gfx, fb, 64u, 64u);
    gfx_set_clip(&gfx, 12, 14, 4, 4);

    bridge_cb_ctx_t ctx = { .src = src, .w = 16u, .h = 16u };
    assert_eq(gfx_handle_draw_m3(&gfx, bridge_blit_cb, &ctx), 0);

    /* Inside clip [12..16) x [14..18) must match src[(y-12)*16 + (x-10)] */
    assert_eq(fb[14u * 64u + 12u], src[2u * 16u + 2u]);
    assert_eq(fb[17u * 64u + 15u], src[5u * 16u + 5u]);
    /* Outside clip must remain 0 */
    assert_eq(fb[13u * 64u + 12u], 0u);
    assert_eq(fb[14u * 64u + 11u], 0u);
    assert_eq(fb[18u * 64u + 12u], 0u);

    free(src);
    free(fb);
}

static void test_ssd_colors_rounded_corners_and_focus_ring(void)
{
    uint32_t *fb = (uint32_t *)calloc((size_t)M3T_W * M3T_H, sizeof(uint32_t));
    uint32_t *client = (uint32_t *)calloc(240u * 140u, sizeof(uint32_t));
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(fb);
    assert_not_null(client);
    assert_not_null(srv);

    for (uint32_t i = 0; i < 240u * 140u; ++i) {
        client[i] = 0x00336699u;
    }

    gfx_handle_t gfx;
    init_fb(&gfx, fb, M3T_W, M3T_H);
    wm_server_init(srv, (int32_t)M3T_W, (int32_t)M3T_H);
    wm_scene_set_form_factor_override(&srv->scene, true, WM_FORM_DESKTOP);
    srv->scene.ptr_x = (int32_t)M3T_W - 1;
    srv->scene.ptr_y = (int32_t)M3T_H - 1;

    wm_render_state_t rs;
    wm_render_init(&rs);

    wm_window_t *w = wm_scene_create_window(&srv->scene, 0, 1, 240, 140,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                            "OS01 终端");
    assert_not_null(w);
    w->frame_x = 80;
    w->frame_y = 60;
    attach_buf(srv, w->handle, client, 240u, 140u);
    wm_scene_mark_mapped(&srv->scene, w->handle);
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, (int32_t)M3T_W, (int32_t)M3T_H});

    wm_render_frame(&gfx, srv, &rs);

    const gfx_color_scheme_t *sc = gfx_palette_get(GFX_SEED_SAGE, 0);
    uint32_t bg_xrgb = sc->surface & 0x00FFFFFFu;
    uint32_t title_focused_xrgb = sc->surface_container_high & 0x00FFFFFFu;
    uint32_t primary_xrgb = sc->primary & 0x00FFFFFFu;

    /* Outer top-left corner of rounded 8dp frame must NOT be black (blended over bg/shadow). */
    uint32_t corner_px = fb[(uint32_t)w->frame_y * M3T_W + (uint32_t)w->frame_x];
    assert_true(corner_px != 0u);
    /* Far background pixel matches Sage Light surface. */
    assert_eq(fb[10u * M3T_W + 10u], bg_xrgb);

    /* Titlebar interior pixel (away from text/buttons) matches focused surface_container_low. */
    uint32_t tb_px = fb[(uint32_t)(w->frame_y + 4) * M3T_W + (uint32_t)(w->frame_x + 120)] & 0x00FFFFFFu;
    assert_eq(tb_px, title_focused_xrgb);

    /* Default focus_ring_dp == 0: border pixel is NOT primary. */
    uint32_t border_px = fb[(uint32_t)w->frame_y * M3T_W + (uint32_t)(w->frame_x + 120)] & 0x00FFFFFFu;
    assert_true(border_px != primary_xrgb);

    /* Client content pixel matches client buffer. */
    wm_irect_t cr = wm_window_content_rect(w);
    assert_eq(fb[(uint32_t)(cr.y + 20) * M3T_W + (uint32_t)(cr.x + 20)], 0x00336699u);

    /* Opt-in focus_ring_dp = 2 draws primary ring along top border. */
    srv->scene.focus_ring_dp = 2;
    wm_scene_damage_screen(&srv->scene, wm_window_frame_rect(w));
    wm_render_frame(&gfx, srv, &rs);
    uint32_t ring_px = fb[(uint32_t)(w->frame_y + 1) * M3T_W + (uint32_t)(w->frame_x + 120)] & 0x00FFFFFFu;
    assert_eq(ring_px, primary_xrgb);

    wm_render_destroy(&rs);
    wm_server_shutdown(srv);
    free(srv);
    free(client);
    free(fb);
}

static void test_shadow_bounds_zero_ghosting(void)
{
    uint32_t *fb = (uint32_t *)calloc((size_t)M3T_W * M3T_H, sizeof(uint32_t));
    uint32_t *client = (uint32_t *)calloc(180u * 120u, sizeof(uint32_t));
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(fb);
    assert_not_null(client);
    assert_not_null(srv);

    for (uint32_t i = 0; i < 180u * 120u; ++i) {
        client[i] = 0x00AABBCCu;
    }

    gfx_handle_t gfx;
    init_fb(&gfx, fb, M3T_W, M3T_H);
    wm_server_init(srv, (int32_t)M3T_W, (int32_t)M3T_H);
    wm_scene_set_form_factor_override(&srv->scene, true, WM_FORM_DESKTOP);
    srv->scene.ptr_x = (int32_t)M3T_W - 1;
    srv->scene.ptr_y = (int32_t)M3T_H - 1;

    wm_render_state_t rs;
    wm_render_init(&rs);

    wm_window_t *w = wm_scene_create_window(&srv->scene, 0, 1, 180, 120,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                            "ShadowWin");
    assert_not_null(w);
    w->frame_x = 60;
    w->frame_y = 60;
    attach_buf(srv, w->handle, client, 180u, 120u);
    wm_scene_mark_mapped(&srv->scene, w->handle);
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, (int32_t)M3T_W, (int32_t)M3T_H});
    wm_render_frame(&gfx, srv, &rs);

    const gfx_color_scheme_t *sc = gfx_palette_get(GFX_SEED_SAGE, 0);
    uint32_t bg_xrgb = sc->surface & 0x00FFFFFFu;

    /* Shadow should darken pixels just below the window frame. */
    wm_irect_t old_fr = wm_window_frame_rect(w);
    wm_irect_t old_sb = wm_window_shadow_bounds(&srv->scene, w);
    assert_true(old_sb.w > old_fr.w && old_sb.h > old_fr.h);
    uint32_t shadow_px = fb[(uint32_t)(old_fr.y + old_fr.h + 2) * M3T_W + (uint32_t)(old_fr.x + 60)];
    assert_true(shadow_px != bg_xrgb);

    /* Move window far to the right via titlebar drag -> old shadow area must be 100% clean bg. */
    int32_t drag_x = old_fr.x + 40;
    int32_t drag_y = old_fr.y + 20;
    wm_scene_handle_pointer_at(&srv->scene, drag_x, drag_y, 1u, 1u, 0, 100u);
    wm_scene_handle_pointer_at(&srv->scene, drag_x + 280, drag_y + 120, 1u, 0u, 0, 120u);
    wm_scene_handle_pointer_at(&srv->scene, drag_x + 280, drag_y + 120, 0u, 1u, 0, 140u);
    wm_render_frame(&gfx, srv, &rs);

    uint32_t restored_px = fb[(uint32_t)(old_fr.y + old_fr.h + 2) * M3T_W + (uint32_t)(old_fr.x + 60)];
    assert_eq(restored_px, bg_xrgb);

    wm_render_destroy(&rs);
    wm_server_shutdown(srv);
    free(srv);
    free(client);
    free(fb);
}

typedef struct btn_capture {
    uint32_t close_count;
    wm_win_handle_t closed_win;
} btn_capture_t;

static void on_close_cb(void *ctx, const wm_window_t *win)
{
    btn_capture_t *c = (btn_capture_t *)ctx;
    c->close_count++;
    c->closed_win = win->handle;
}

static void test_buttons_hover_partial_damage_and_dblclick(void)
{
    wm_scene_t sc;
    btn_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    wm_scene_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.emit_close = on_close_cb;
    wm_scene_init(&sc, 1280, 720, &ops, &cap);

    wm_window_t *w = wm_scene_create_window(&sc, 0, 1, 400, 300,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                            "Buttons");
    assert_not_null(w);
    wm_scene_mark_mapped(&sc, w->handle);
    wm_scene_clear_damage(&sc);

    /* Hovering close button damages ONLY the close button rect (not full frame). */
    wm_irect_t cb = wm_window_close_btn_rect(w);
    wm_scene_handle_pointer_at(&sc, cb.x + cb.w / 2, cb.y + cb.h / 2, 0u, 0u, 0, 100u);
    assert_eq(sc.btn_hover_win, w->handle);
    assert_eq(sc.btn_hover_zone, WM_HIT_CLOSE_BTN);
    assert_true(sc.damage_count > 0u);
    assert_true(sc.damage[0].w <= cb.w && sc.damage[0].h <= cb.h);

    /* Click max button -> toggles MAXIMIZED. */
    wm_irect_t mb = wm_window_max_btn_rect(w);
    wm_scene_handle_pointer_at(&sc, mb.x + mb.w / 2, mb.y + mb.h / 2, 1u, 1u, 0, 200u);
    wm_scene_handle_pointer_at(&sc, mb.x + mb.w / 2, mb.y + mb.h / 2, 0u, 1u, 0, 220u);
    assert_eq(w->mode, WM_WIN_MODE_MAXIMIZED);

    /* Click max button again -> restores FLOATING. */
    mb = wm_window_max_btn_rect(w);
    wm_scene_handle_pointer_at(&sc, mb.x + mb.w / 2, mb.y + mb.h / 2, 1u, 1u, 0, 300u);
    wm_scene_handle_pointer_at(&sc, mb.x + mb.w / 2, mb.y + mb.h / 2, 0u, 1u, 0, 320u);
    assert_eq(w->mode, WM_WIN_MODE_FLOATING);

    /* Titlebar double-click within 400ms -> toggles MAXIMIZED. */
    wm_irect_t fr = wm_window_frame_rect(w);
    int32_t tx = fr.x + 60;
    int32_t ty = fr.y + 20;
    wm_scene_handle_pointer_at(&sc, tx, ty, 1u, 1u, 0, 1000u);
    wm_scene_handle_pointer_at(&sc, tx, ty, 0u, 1u, 0, 1020u);
    assert_eq(w->mode, WM_WIN_MODE_FLOATING);
    wm_scene_handle_pointer_at(&sc, tx, ty, 1u, 1u, 0, 1250u);
    wm_scene_handle_pointer_at(&sc, tx, ty, 0u, 1u, 0, 1270u);
    assert_eq(w->mode, WM_WIN_MODE_MAXIMIZED);

    /* Slow second click (>400ms) does NOT toggle. */
    fr = wm_window_frame_rect(w);
    wm_scene_handle_pointer_at(&sc, fr.x + 60, fr.y + 20, 1u, 1u, 0, 2000u);
    wm_scene_handle_pointer_at(&sc, fr.x + 60, fr.y + 20, 0u, 1u, 0, 2020u);
    assert_eq(w->mode, WM_WIN_MODE_MAXIMIZED);

    /* Click min button -> minimizes window. */
    wm_irect_t minb = wm_window_min_btn_rect(w);
    wm_scene_handle_pointer_at(&sc, minb.x + minb.w / 2, minb.y + minb.h / 2, 1u, 1u, 0, 2500u);
    wm_scene_handle_pointer_at(&sc, minb.x + minb.w / 2, minb.y + minb.h / 2, 0u, 1u, 0, 2520u);
    assert_true(w->minimized);

    /* Unminimize and click close button -> fires on_close. */
    wm_scene_set_minimized(&sc, w->handle, false);
    cb = wm_window_close_btn_rect(w);
    wm_scene_handle_pointer_at(&sc, cb.x + cb.w / 2, cb.y + cb.h / 2, 1u, 1u, 0, 3000u);
    wm_scene_handle_pointer_at(&sc, cb.x + cb.w / 2, cb.y + cb.h / 2, 0u, 1u, 0, 3020u);
    assert_eq(cap.close_count, 1u);
    assert_eq(cap.closed_win, w->handle);
}

static void test_fullscreen_above_top_under_overlay(void)
{
    uint32_t *fb = (uint32_t *)calloc((size_t)M3T_W * M3T_H, sizeof(uint32_t));
    uint32_t *bar_px = (uint32_t *)calloc((size_t)M3T_W * 32u, sizeof(uint32_t));
    uint32_t *fs_px = (uint32_t *)calloc((size_t)M3T_W * M3T_H, sizeof(uint32_t));
    uint32_t *ov_px = (uint32_t *)calloc(80u * 60u, sizeof(uint32_t));
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(fb);
    assert_not_null(bar_px);
    assert_not_null(fs_px);
    assert_not_null(ov_px);
    assert_not_null(srv);

    for (uint32_t i = 0; i < M3T_W * 32u; ++i) bar_px[i] = 0x0011AA22u;
    for (uint32_t i = 0; i < M3T_W * M3T_H; ++i) fs_px[i] = 0x002244DDu;
    for (uint32_t i = 0; i < 80u * 60u; ++i) ov_px[i] = 0x00EE3344u;

    gfx_handle_t gfx;
    init_fb(&gfx, fb, M3T_W, M3T_H);
    wm_server_init(srv, (int32_t)M3T_W, (int32_t)M3T_H);
    wm_scene_set_form_factor_override(&srv->scene, true, WM_FORM_DESKTOP);
    srv->scene.ptr_x = (int32_t)M3T_W - 1;
    srv->scene.ptr_y = (int32_t)M3T_H - 1;

    wm_render_state_t rs;
    wm_render_init(&rs);

    wm_req_create_layer_surface_t top_req = {
        .surface_id = 1, .width = M3T_W, .height = 32, .flags = 0,
        .layer = WM_LAYER_TOP, .exclusive_zone = 32, .title = "Bar",
    };
    wm_req_create_layer_surface_t ov_req = {
        .surface_id = 1, .width = 80, .height = 60, .flags = 0,
        .layer = WM_LAYER_OVERLAY, .exclusive_zone = 0, .title = "Ov",
    };
    wm_window_t *bar = wm_scene_create_layer_window(&srv->scene, 1, &top_req);
    wm_window_t *ov = wm_scene_create_layer_window(&srv->scene, 2, &ov_req);
    wm_window_t *win = wm_scene_create_window(&srv->scene, 3, 1, 200, 120,
                                              WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                              "FS");
    assert_not_null(bar);
    assert_not_null(ov);
    assert_not_null(win);

    attach_buf(srv, bar->handle, bar_px, M3T_W, 32u);
    attach_buf(srv, ov->handle, ov_px, 80u, 60u);
    attach_buf(srv, win->handle, fs_px, M3T_W, M3T_H);
    wm_scene_mark_mapped(&srv->scene, bar->handle);
    wm_scene_mark_mapped(&srv->scene, ov->handle);
    wm_scene_mark_mapped(&srv->scene, win->handle);
    wm_scene_set_window_mode(&srv->scene, win->handle, WM_WIN_MODE_FULLSCREEN);

    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, (int32_t)M3T_W, (int32_t)M3T_H});
    wm_render_frame(&gfx, srv, &rs);

    /* Top bar row (y=10) must be covered by FULLSCREEN window, NOT bar_px. */
    assert_eq(fb[10u * M3T_W + 10u], 0x002244DDu);
    /* Centered OVERLAY must still render ABOVE FULLSCREEN. */
    assert_eq(fb[(M3T_H / 2u) * M3T_W + (M3T_W / 2u)], 0x00EE3344u);

    wm_render_destroy(&rs);
    wm_server_shutdown(srv);
    free(srv);
    free(ov_px);
    free(fs_px);
    free(bar_px);
    free(fb);
}

HOST_CASE(wm_m3_ssd_render, bridge_and_clipping, NULL, test_m3_bridge_and_clipping, NULL);
HOST_CASE(wm_m3_ssd_render, ssd_colors_rounded_corners_and_focus_ring, NULL, test_ssd_colors_rounded_corners_and_focus_ring, NULL);
HOST_CASE(wm_m3_ssd_render, shadow_bounds_zero_ghosting, NULL, test_shadow_bounds_zero_ghosting, NULL);
HOST_CASE(wm_m3_ssd_render, buttons_hover_partial_damage_and_dblclick, NULL, test_buttons_hover_partial_damage_and_dblclick, NULL);
HOST_CASE(wm_m3_ssd_render, fullscreen_above_top_under_overlay, NULL, test_fullscreen_above_top_under_overlay, NULL);

HOST_CASE_MAIN("hosttests")
