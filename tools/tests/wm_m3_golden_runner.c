/*
 * tools/tests/wm_m3_golden_runner.c — GUI-6B Headless WM M3 Golden PPM Runner
 *
 * Renders canonical Desktop, Compact (split), and Mobile WM scenes using the
 * real compositor (wm_scene + wm_render + libgfx M3) into a memory-backed
 * framebuffer and writes binary P6 PPM output for SHA-256 golden verification.
 */
#include <gfx.h>
#include <ui/theme.h>
#include <gfx_cursor_icon.h>
#include "internal.h"
#include "wm_render.h"
#include "wm_scene.h"
#include "wm_server.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_cursor_px[1] = { 0xFFFFFFFFu };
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

static gfx_cursor_icon_t g_cursor_shape_icon = {
    .width = 1u,
    .height = 1u,
    .hot_x = 0u,
    .hot_y = 0u,
    .pixels = g_cursor_px,
};

const gfx_cursor_icon_t *gfx_cursor_get_scaled(gfx_cursor_shape_t shape,
                                               uint32_t scale_pct)
{
    (void)shape;
    (void)scale_pct;
    return &g_cursor_shape_icon;
}

const gfx_cursor_icon_t *gfx_cursor_get(gfx_cursor_shape_t shape)
{
    return gfx_cursor_get_scaled(shape, 100u);
}

static void init_mem_gfx(gfx_handle_t *gfx, uint32_t *pixels, uint32_t w, uint32_t h)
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

static void attach_solid_buf(wm_server_t *srv, wm_win_handle_t h,
                             uint32_t *buf, uint32_t w, uint32_t h_px,
                             uint32_t color_a, uint32_t color_b)
{
    for (uint32_t y = 0; y < h_px; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t c = (((x >> 4) + (y >> 4)) & 1u) ? color_a : color_b;
            buf[(size_t)y * (size_t)w + x] = c;
        }
    }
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

static int write_ppm(const char *path, const uint32_t *pixels, uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        perror("fopen");
        return -1;
    }
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3u);
    if (!row) {
        fclose(fp);
        return -1;
    }
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t px = pixels[(size_t)y * (size_t)w + x];
            row[x * 3u + 0u] = (uint8_t)((px >> 16) & 0xFFu);
            row[x * 3u + 1u] = (uint8_t)((px >> 8) & 0xFFu);
            row[x * 3u + 2u] = (uint8_t)(px & 0xFFu);
        }
        if (fwrite(row, 1u, (size_t)w * 3u, fp) != (size_t)w * 3u) {
            free(row);
            fclose(fp);
            return -1;
        }
    }
    free(row);
    fclose(fp);
    return 0;
}

int main(int argc, char **argv)
{
    const char *scene_name = NULL;
    const char *out_path = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) {
            scene_name = argv[++i];
        } else if (strcmp(argv[i], "--dump-ppm") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else {
            fprintf(stderr, "usage: %s --scene <desktop|compact_split|mobile> --dump-ppm <path>\n", argv[0]);
            return 1;
        }
    }
    if (!scene_name || !out_path) {
        fprintf(stderr, "missing --scene or --dump-ppm\n");
        return 1;
    }

    uint32_t w = 1280u, h = 720u;
    uint32_t scale_pct = 100u;
    ui_seed_t seed = UI_SEED_SAGE;
    bool dark = false;

    if (strcmp(scene_name, "desktop") == 0) {
        w = 1280u; h = 720u; scale_pct = 100u; seed = UI_SEED_SAGE; dark = false;
    } else if (strcmp(scene_name, "compact_split") == 0) {
        w = 1280u; h = 720u; scale_pct = 150u; seed = UI_SEED_SAGE; dark = true;
    } else if (strcmp(scene_name, "mobile") == 0) {
        w = 390u; h = 844u; scale_pct = 100u; seed = UI_SEED_SLATE; dark = false;
    } else {
        fprintf(stderr, "unknown scene '%s'\n", scene_name);
        return 1;
    }

    uint32_t *fb = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    wm_server_t *srv = (wm_server_t *)calloc(1u, sizeof(*srv));
    uint32_t *buf1 = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    uint32_t *buf2 = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    uint32_t *buf3 = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    uint32_t *bar_buf = (uint32_t *)calloc((size_t)w * 48u, sizeof(uint32_t));
    if (!fb || !srv || !buf1 || !buf2 || !buf3 || !bar_buf) {
        fprintf(stderr, "oom\n");
        return 1;
    }

    gfx_handle_t gfx;
    init_mem_gfx(&gfx, fb, w, h);
    wm_server_init(srv, (int32_t)w, (int32_t)h);
    srv->scene.theme_seed = (uint32_t)seed;
    srv->scene.dark_mode = dark;
    {
        ui_ssd_style_t st;
        ui_theme_resolve_ssd_style(seed, dark ? 1 : 0, srv->scene.focus_ring_dp, &st);
        wm_ssd_style_t wm_st = {
            .bg_surface           = st.bg_surface,
            .frame_bg             = st.frame_bg,
            .titlebar_active_bg   = st.titlebar_active_bg,
            .titlebar_inactive_bg = st.titlebar_inactive_bg,
            .titlebar_active_fg   = st.titlebar_active_fg,
            .titlebar_inactive_fg = st.titlebar_inactive_fg,
            .border_color         = st.border_color,
            .resize_grip_color    = st.resize_grip_color,
            .focus_ring_color     = st.focus_ring_color,
            .btn_bg               = st.btn_bg,
            .btn_fg               = st.btn_fg,
            .btn_hover_bg         = st.btn_hover_bg,
            .btn_hover_fg         = st.btn_hover_fg,
            .btn_active_bg        = st.btn_active_bg,
            .btn_active_fg        = st.btn_active_fg,
            .btn_close_hover_bg   = st.btn_close_hover_bg,
            .btn_close_hover_fg   = st.btn_close_hover_fg,
            .corner_radius_dp     = st.corner_radius_dp,
            .titlebar_h_dp        = st.titlebar_h_dp,
            .btn_size_dp          = st.btn_size_dp,
            .btn_size_compact_dp  = st.btn_size_compact_dp,
            .pressed_alpha        = st.pressed_alpha,
            .dark_shadow          = st.dark_shadow,
        };
        wm_scene_apply_ssd_style(&srv->scene, &wm_st);
    }
    wm_scene_set_scale(&srv->scene, scale_pct);
    srv->scene.ptr_x = (int32_t)w - 2;
    srv->scene.ptr_y = (int32_t)h - 2;

    wm_render_state_t rs;
    wm_render_init(&rs);

    if (strcmp(scene_name, "desktop") == 0) {
        wm_req_create_layer_surface_t top_req = {
            .surface_id = 1, .width = w, .height = 32, .flags = 0,
            .layer = WM_LAYER_TOP, .exclusive_zone = 32, .title = "TopBar",
        };
        wm_window_t *bar = wm_scene_create_layer_window(&srv->scene, 0, &top_req);
        attach_solid_buf(srv, bar->handle, bar_buf, w, 32u, 0x00DCE4D9u, 0x00DCE4D9u);
        wm_scene_mark_mapped(&srv->scene, bar->handle);

        wm_window_t *w1 = wm_scene_create_window(&srv->scene, 1, 1, 460, 320,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "System Monitor");
        w1->frame_x = 60; w1->frame_y = 72;
        attach_solid_buf(srv, w1->handle, buf1, w1->content_w, w1->content_h, 0x00243028u, 0x0029372Du);
        wm_scene_mark_mapped(&srv->scene, w1->handle);

        wm_window_t *w2 = wm_scene_create_window(&srv->scene, 2, 1, 480, 340,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "OS01 终端");
        w2->frame_x = 180; w2->frame_y = 140;
        attach_solid_buf(srv, w2->handle, buf2, w2->content_w, w2->content_h, 0x001B211Cu, 0x001E251Fu);
        wm_scene_mark_mapped(&srv->scene, w2->handle);

        wm_window_t *w3 = wm_scene_create_window(&srv->scene, 3, 1, 400, 300,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "Docs");
        wm_scene_mark_mapped(&srv->scene, w3->handle);
        wm_scene_set_window_mode(&srv->scene, w3->handle, WM_WIN_MODE_TILED_RIGHT);
        attach_solid_buf(srv, w3->handle, buf3, w3->content_w, w3->content_h, 0x00F6F9F4u, 0x00EFF4ECu);
        wm_scene_raise(&srv->scene, w2->handle); wm_scene_set_focus(&srv->scene, w2->handle);
    } else if (strcmp(scene_name, "compact_split") == 0) {
        wm_window_t *w1 = wm_scene_create_window(&srv->scene, 1, 1, 400, 300,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "Editor");
        wm_scene_mark_mapped(&srv->scene, w1->handle);
        wm_window_t *w2 = wm_scene_create_window(&srv->scene, 2, 1, 400, 300,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "终端");
        wm_scene_mark_mapped(&srv->scene, w2->handle);
        wm_scene_toggle_compact_split(&srv->scene);
        attach_solid_buf(srv, w1->handle, buf1, w1->content_w, w1->content_h, 0x001A201Au, 0x00202720u);
        attach_solid_buf(srv, w2->handle, buf2, w2->content_w, w2->content_h, 0x00141914u, 0x00191F19u);
    } else {
        wm_window_t *w1 = wm_scene_create_window(&srv->scene, 1, 1, 300, 500,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "OS01 Mobile");
        wm_scene_mark_mapped(&srv->scene, w1->handle);
        attach_solid_buf(srv, w1->handle, buf1, w1->content_w, w1->content_h, 0x00EEF1F8u, 0x00E4E9F4u);
    }

    wm_scene_damage_screen(&srv->scene, (wm_irect_t){0, 0, (int32_t)w, (int32_t)h});
    wm_render_frame(&gfx, srv, &rs);

    int rc = write_ppm(out_path, fb, w, h);

    wm_render_destroy(&rs);
    wm_server_shutdown(srv);
    free(bar_buf);
    free(buf3);
    free(buf2);
    free(buf1);
    free(srv);
    free(fb);
    return rc == 0 ? 0 : 1;
}
