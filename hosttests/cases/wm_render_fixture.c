#include <gfx.h>
#include "internal.h"
#include <gfx_cursor_icon.h>
#include "wm_render.h"
#include <test_framework.h>

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define WMR_W 320u
#define WMR_H 200u
#define WMR_BG_COLOR     0x00F4F7F2u
#define WMR_BAR_COLOR    0x0022AA44u
#define WMR_POPUP_COLOR  0x00DD3355u
#define WMR_CURSOR_COLOR 0x00FFFFFFu

/* Minimal GUI resource stubs to isolate compositor rendering in host tests. */
static uint32_t g_cursor_px[1] = { 0xFF000000u | WMR_CURSOR_COLOR };
static gfx_bitmap_argb8888_t g_cursor_icon = {
    .width = 1u,
    .height = 1u,
    .pixels = g_cursor_px,
};

const gfx_bitmap_argb8888_t *gfx_cursor_icon_get(void)
{
    return &g_cursor_icon;
}

const gfx_bitmap_argb8888_t *gfx_cursor_icon_get_scaled(uint32_t scale_pct)
{
    (void)scale_pct;
    return &g_cursor_icon;
}

static uint32_t g_cursor_hot_px[25] = {
    0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR,
    0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR,
    0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR,
    0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR,
    0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR, 0xFF000000u | WMR_CURSOR_COLOR,
};
static gfx_cursor_icon_t g_cursor_arrow_icon = {
    .width = 1u,
    .height = 1u,
    .hot_x = 0u,
    .hot_y = 0u,
    .pixels = g_cursor_px,
};
static gfx_cursor_icon_t g_cursor_hot_icon = {
    .width = 5u,
    .height = 5u,
    .hot_x = 2u,
    .hot_y = 2u,
    .pixels = g_cursor_hot_px,
};

const gfx_cursor_icon_t *gfx_cursor_get_scaled(gfx_cursor_shape_t shape,
                                               uint32_t scale_pct)
{
    (void)scale_pct;
    return (shape == GFX_CURSOR_SHAPE_ARROW) ? &g_cursor_arrow_icon
                                             : &g_cursor_hot_icon;
}

const gfx_cursor_icon_t *gfx_cursor_get(gfx_cursor_shape_t shape)
{
    return gfx_cursor_get_scaled(shape, 100u);
}

/* Linker wrap to observe exact destination Y bounds of NORMAL window blits. */
static const uint32_t *g_watch_src = NULL;
static size_t g_watch_pixels = 0u;
static int32_t g_normal_blit_min_y = INT_MAX;
static int32_t g_normal_blit_max_y = INT_MIN;

extern int __real_gfx_sprite_blit(gfx_handle_t *h, int32_t x, int32_t y,
                                  const uint32_t *src, uint32_t src_stride,
                                  uint32_t w, uint32_t h_px,
                                  bool color_key_en, uint32_t key);

int __wrap_gfx_sprite_blit(gfx_handle_t *h, int32_t x, int32_t y,
                           const uint32_t *src, uint32_t src_stride,
                           uint32_t w, uint32_t h_px,
                           bool color_key_en, uint32_t key)
{
    if (g_watch_src && src && src >= g_watch_src &&
        src < g_watch_src + g_watch_pixels && h_px > 0u) {
        if (y < g_normal_blit_min_y) {
            g_normal_blit_min_y = y;
        }
        int32_t end_y = y + (int32_t)h_px - 1;
        if (end_y > g_normal_blit_max_y) {
            g_normal_blit_max_y = end_y;
        }
    }
    return __real_gfx_sprite_blit(h, x, y, src, src_stride, w, h_px, color_key_en, key);
}

static void init_mem_gfx(gfx_handle_t *gfx, uint32_t *pixels)
{
    memset(gfx, 0, sizeof(*gfx));
    memset(pixels, 0, (size_t)WMR_W * WMR_H * 4u);
    gfx->fd = -1;
    gfx->info.width = WMR_W;
    gfx->info.height = WMR_H;
    gfx->info.stride = WMR_W * 4u;
    gfx->pixels = pixels;
    gfx->pixels_bytes = (size_t)WMR_W * WMR_H * 4u;
    gfx->clip_x = 0;
    gfx->clip_y = 0;
    gfx->clip_w = WMR_W;
    gfx->clip_h = WMR_H;
}

static void attach_active_buffer(wm_server_t *srv, wm_win_handle_t h,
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

void test_wm_layer_render(void)
{
    TEST_SUITE("wm_render layer clipping, source offset, occlusion, and cursor");

    uint32_t *pixels = (uint32_t *)calloc((size_t)WMR_W * WMR_H, sizeof(uint32_t));
    uint32_t *source = (uint32_t *)calloc(120u * 100u, sizeof(uint32_t));
    uint32_t *bar_buf = (uint32_t *)calloc(WMR_W * 32u, sizeof(uint32_t));
    uint32_t *popup_buf = (uint32_t *)calloc(80u * 60u, sizeof(uint32_t));
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(pixels);
    assert_not_null(source);
    assert_not_null(bar_buf);
    assert_not_null(popup_buf);
    assert_not_null(srv);

    const uint32_t stride_px = 120u;
    for (uint32_t y = 0; y < 100u; ++y) {
        for (uint32_t x = 0; x < 120u; ++x) {
            source[y * stride_px + x] = 0x00010000u + (y << 8) + x;
        }
    }
    for (uint32_t i = 0; i < WMR_W * 32u; ++i) {
        bar_buf[i] = WMR_BAR_COLOR;
    }
    for (uint32_t i = 0; i < 80u * 60u; ++i) {
        popup_buf[i] = WMR_POPUP_COLOR;
    }

    gfx_handle_t gfx;
    init_mem_gfx(&gfx, pixels);
    wm_server_init(srv, (int32_t)WMR_W, (int32_t)WMR_H);
    wm_scene_set_form_factor_override(&srv->scene, true, WM_FORM_DESKTOP);
    wm_render_state_t rs;
    wm_render_init(&rs);

    /* Phase 1: NORMAL only, artificial work_top=32 to isolate clipping without TOP occlusion. */
    wm_window_t *normal = wm_scene_create_window(&srv->scene, 0, 1, 120, 100, 0u, "Norm");
    assert_not_null(normal);
    attach_active_buffer(srv, normal->handle, source, 120u, 100u);
    wm_scene_mark_mapped(&srv->scene, normal->handle);
    normal->frame_x = -4;
    normal->frame_y = 20;
    srv->scene.work_top = 32u;
    srv->scene.ptr_x = 319;
    srv->scene.ptr_y = 199;
    wm_scene_clear_damage(&srv->scene);
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, (int32_t)WMR_W, (int32_t)WMR_H});

    g_watch_src = source;
    g_watch_pixels = 120u * 100u;
    g_normal_blit_min_y = INT_MAX;
    g_normal_blit_max_y = INT_MIN;

    wm_render_frame(&gfx, srv, &rs);

    assert_eq(wm_scene_visible_frame(&srv->scene, normal).y, 32);
    assert_eq(g_normal_blit_min_y, 32);
    assert_eq(pixels[31u * WMR_W + 10u], WMR_BG_COLOR);
    assert_eq(pixels[32u * WMR_W + 10u], source[12u * stride_px + 14u]);

    /* Split damage islands must also remain clipped to work_top=32. */
    g_normal_blit_min_y = INT_MAX;
    wm_scene_clear_damage(&srv->scene);
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 10, 40, 20});
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 24, 40, 20});
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){80, 18, 30, 30});
    wm_render_frame(&gfx, srv, &rs);
    assert_true(g_normal_blit_min_y >= 32);
    assert_eq(pixels[31u * WMR_W + 10u], WMR_BG_COLOR);
    assert_eq(pixels[32u * WMR_W + 10u], source[12u * stride_px + 14u]);

    /* Phase 2: Full scene with TOP (32px, zone=32) and centered OVERLAY (80x60). */
    srv->scene.work_top = 0u;
    wm_req_create_layer_surface_t top_req = {
        .surface_id = 1, .width = WMR_W, .height = 32, .flags = 0,
        .layer = WM_LAYER_TOP, .exclusive_zone = 32, .title = "Bar",
    };
    wm_req_create_layer_surface_t ov_req = {
        .surface_id = 1, .width = 80, .height = 60, .flags = 0,
        .layer = WM_LAYER_OVERLAY, .exclusive_zone = 0, .title = "Popup",
    };
    wm_window_t *bar = wm_scene_create_layer_window(&srv->scene, 1, &top_req);
    wm_window_t *popup = wm_scene_create_layer_window(&srv->scene, 2, &ov_req);
    assert_not_null(bar);
    assert_not_null(popup);
    attach_active_buffer(srv, bar->handle, bar_buf, WMR_W, 32u);
    attach_active_buffer(srv, popup->handle, popup_buf, 80u, 60u);
    wm_scene_mark_mapped(&srv->scene, bar->handle);
    wm_scene_mark_mapped(&srv->scene, popup->handle);

    /* Re-inject overhanging NORMAL geometry after mapping to verify source offset under TOP. */
    normal->frame_x = -4;
    normal->frame_y = 20;
    wm_scene_clear_damage(&srv->scene);
    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, (int32_t)WMR_W, (int32_t)WMR_H});
    wm_render_frame(&gfx, srv, &rs);

    assert_eq(pixels[31u * WMR_W + 10u], WMR_BAR_COLOR);
    assert_eq(pixels[32u * WMR_W + 10u], source[12u * stride_px + 14u]);
    assert_eq(pixels[100u * WMR_W + 160u], WMR_POPUP_COLOR);

    /* Move cursor from (10, 32) to (12, 32): old restores source pixel, new is cursor color. */
    srv->scene.ptr_x = 10;
    srv->scene.ptr_y = 32;
    wm_render_frame(&gfx, srv, &rs);
    assert_eq(pixels[32u * WMR_W + 10u], WMR_CURSOR_COLOR);
    srv->scene.ptr_x = 12;
    srv->scene.ptr_y = 32;
    wm_render_frame(&gfx, srv, &rs);
    assert_eq(pixels[32u * WMR_W + 10u], source[12u * stride_px + 14u]);
    assert_eq(pixels[32u * WMR_W + 12u], WMR_CURSOR_COLOR);

    /* Remove OVERLAY -> underlying area restored to background color. */
    wm_scene_destroy_window(&srv->scene, popup->handle);
    wm_render_frame(&gfx, srv, &rs);
    assert_eq(pixels[100u * WMR_W + 160u], WMR_BG_COLOR);

    g_watch_src = NULL;
    g_watch_pixels = 0u;
    wm_render_destroy(&rs);
    wm_server_shutdown(srv);
    free(srv);
    free(popup_buf);
    free(bar_buf);
    free(source);
    free(pixels);
}
