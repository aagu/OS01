#include "wm_render.h"

#include <gui/gui_resource.h>
#include <string.h>

#define WM_WALLPAPER_COLOR      0x001B2838u
#define WM_SSD_BORDER_ACTIVE    0x005294E2u
#define WM_SSD_BORDER_INACTIVE  0x00454D59u
#define WM_SSD_TITLE_ACTIVE     0x002B4C7Eu
#define WM_SSD_TITLE_INACTIVE   0x002D333Bu
#define WM_SSD_TITLE_TEXT       0x00F4F6F9u
#define WM_SSD_CLOSE_BG         0x00C84B4Bu
#define WM_SSD_CLOSE_FG         0x00FFFFFFu
#define WM_SSD_GRIP_COLOR       0x008A95A5u

#define WM_GLYPH_MAX_DIM  32u
#define WM_CURSOR_MAX_DIM 32u

static void draw_text_builtin(gfx_handle_t *gfx, int32_t x, int32_t y,
                              const char *text, int32_t max_right, uint32_t fg)
{
    int32_t cx = x;
    for (size_t i = 0; text[i] != '\0'; ++i) {
        gui_builtin_ascii_glyph_t g;
        if (!gui_builtin_ascii_glyph(GUI_THEME_FONT_LABEL, (uint8_t)text[i], &g)) {
            break;
        }
        int32_t adv = (int32_t)g.advance;
        if (adv <= 0) {
            adv = (int32_t)g.width + 1;
        }
        if (cx + adv > max_right) {
            break;
        }
        if (g.bitmap && g.width > 0u && g.height > 0u &&
            g.width <= WM_GLYPH_MAX_DIM && g.height <= WM_GLYPH_MAX_DIM) {
            int32_t gx = cx + g.bearing_x;
            int32_t gy = y + g.ascender - g.bearing_y;
            gfx_draw_glyph_alpha(gfx, gx, gy, g.bitmap, g.width,
                                 g.width, g.height, fg);
        }
        cx += adv;
    }
}

static void draw_cursor(gfx_handle_t *gfx, int32_t px, int32_t py)
{
    const gui_bitmap_argb8888_t *icon = gui_cursor_icon_get();
    if (!icon || !icon->pixels || icon->width == 0u || icon->height == 0u ||
        icon->width > WM_CURSOR_MAX_DIM || icon->height > WM_CURSOR_MAX_DIM) {
        return;
    }

    gfx_sprite_blit_argb(gfx, px, py, icon->pixels,
                         icon->width * 4u, icon->width, icon->height);
}

static void draw_window_ssd(gfx_handle_t *gfx, const wm_window_t *w, bool is_focused)
{
    if ((w->flags & WM_SURFACE_FLAG_DECORATED) == 0u) {
        return;
    }
    wm_irect_t fr = wm_window_frame_rect(w);
    uint32_t border_col = is_focused ? WM_SSD_BORDER_ACTIVE : WM_SSD_BORDER_INACTIVE;
    uint32_t title_col = is_focused ? WM_SSD_TITLE_ACTIVE : WM_SSD_TITLE_INACTIVE;

    /* Outer border & titlebar fill */
    gfx_fill_rect(gfx, fr.x, fr.y, (uint32_t)fr.w, WM_SSD_TITLE_H, title_col);
    gfx_fill_rect(gfx, fr.x, fr.y + WM_SSD_TITLE_H, WM_SSD_BORDER,
                  (uint32_t)(fr.h - WM_SSD_TITLE_H), border_col);
    gfx_fill_rect(gfx, fr.x + fr.w - WM_SSD_BORDER, fr.y + WM_SSD_TITLE_H,
                  WM_SSD_BORDER, (uint32_t)(fr.h - WM_SSD_TITLE_H), border_col);
    gfx_fill_rect(gfx, fr.x, fr.y + fr.h - WM_SSD_BORDER,
                  (uint32_t)fr.w, WM_SSD_BORDER, border_col);
    gfx_rect(gfx, fr.x, fr.y, (uint32_t)fr.w, (uint32_t)fr.h, border_col);

    /* Close button */
    wm_irect_t cb = wm_window_close_btn_rect(w);
    gfx_fill_rect(gfx, cb.x, cb.y, (uint32_t)cb.w, (uint32_t)cb.h, WM_SSD_CLOSE_BG);
    draw_text_builtin(gfx, cb.x + 5, cb.y + 3, "X", cb.x + cb.w, WM_SSD_CLOSE_FG);

    /* Title text (fallback to "OS01 Window" if empty) */
    const char *title = (w->title[0] != '\0') ? w->title : "OS01 Window";
    draw_text_builtin(gfx, fr.x + 8, fr.y + 5, title, cb.x - 6, WM_SSD_TITLE_TEXT);

    /* Resize grip marker on bottom-right corner */
    if ((w->flags & WM_SURFACE_FLAG_RESIZABLE) != 0u) {
        wm_irect_t rg = wm_window_resize_grip_rect(w);
        gfx_fill_rect(gfx, rg.x + 4, rg.y + rg.h - 4, 6, 2, WM_SSD_GRIP_COLOR);
        gfx_fill_rect(gfx, rg.x + rg.w - 4, rg.y + 4, 2, 6, WM_SSD_GRIP_COLOR);
    }
}

void wm_render_init(wm_render_state_t *rs)
{
    if (rs) {
        memset(rs, 0, sizeof(*rs));
        wm_wallpaper_init(&rs->wallpaper);
    }
}

void wm_render_destroy(wm_render_state_t *rs)
{
    if (rs) {
        wm_wallpaper_free(&rs->wallpaper);
    }
}

int wm_render_load_wallpaper(wm_render_state_t *rs,
                             const char *path,
                             wm_wallpaper_mode_t mode,
                             uint32_t screen_w,
                             uint32_t screen_h)
{
    if (!rs || !path || path[0] == '\0') {
        return -1;
    }
    return wm_wallpaper_load_file(&rs->wallpaper, path, screen_w, screen_h,
                                  mode, WM_WALLPAPER_COLOR);
}

void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs)
{
    if (!gfx || !srv || !rs) {
        return;
    }

    wm_scene_t *scene = &srv->scene;
    const gui_bitmap_argb8888_t *cursor = gui_cursor_icon_get();
    wm_irect_t cur_cursor = {
        .x = scene->ptr_x,
        .y = scene->ptr_y,
        .w = cursor ? (int32_t)cursor->width : 0,
        .h = cursor ? (int32_t)cursor->height : 0,
    };
    wm_irect_t cur_cursor_clamped = wm_irect_clamp(cur_cursor, scene->screen_w, scene->screen_h);

    bool cursor_moved = !rs->has_prev_cursor ||
                        rs->prev_cursor_rect.x != cur_cursor_clamped.x ||
                        rs->prev_cursor_rect.y != cur_cursor_clamped.y;

    if (scene->damage_count == 0u && !cursor_moved) {
        return;
    }

    wm_irect_t dirty[GFX_PRESENT_RECTS_MAX];
    size_t dirty_count = 0;
    for (size_t i = 0; i < scene->damage_count; ++i) {
        wm_rect_list_push(dirty, &dirty_count, GFX_PRESENT_RECTS_MAX,
                          scene->damage[i], scene->screen_w, scene->screen_h);
    }
    if (cursor_moved) {
        if (rs->has_prev_cursor) {
            wm_rect_list_push(dirty, &dirty_count, GFX_PRESENT_RECTS_MAX,
                              rs->prev_cursor_rect, scene->screen_w, scene->screen_h);
        }
        wm_rect_list_push(dirty, &dirty_count, GFX_PRESENT_RECTS_MAX,
                          cur_cursor_clamped, scene->screen_w, scene->screen_h);
    }

    if (dirty_count == 0u) {
        wm_scene_clear_damage(scene);
        rs->has_prev_cursor = wm_irect_valid(cur_cursor_clamped);
        rs->prev_cursor_rect = cur_cursor_clamped;
        return;
    }

    wm_rect_list_finalize_disjoint(dirty, &dirty_count, GFX_PRESENT_RECTS_MAX);

    /* Collect all mapped window visible frame rectangles in Z-order */
    wm_irect_t frames[WM_MAX_WINDOWS];
    const wm_window_t *mapped_wins[WM_MAX_WINDOWS];
    size_t mapped_n = 0;
    for (uint32_t zi = 0; zi < scene->z_count; ++zi) {
        const wm_window_t *w = wm_scene_get_window_const(scene, scene->z_order[zi]);
        if (w && w->mapped) {
            wm_irect_t vf = wm_scene_visible_frame(scene, w);
            if (!wm_irect_valid(vf)) {
                continue;
            }
            mapped_wins[mapped_n] = w;
            frames[mapped_n] = vf;
            mapped_n++;
        }
    }

    /* 1. Wallpaper layer: dirty minus all mapped window frames */
    wm_irect_t bg_rects[GFX_PRESENT_RECTS_MAX];
    size_t bg_n = wm_occlude_rects(dirty, dirty_count, frames, mapped_n,
                                   bg_rects, GFX_PRESENT_RECTS_MAX);
    gfx_set_clip(gfx, 0, 0, (uint32_t)scene->screen_w, (uint32_t)scene->screen_h);
    for (size_t i = 0; i < bg_n; ++i) {
        wm_irect_t r = bg_rects[i];
        if (rs->wallpaper.pixels &&
            rs->wallpaper.width == (uint32_t)scene->screen_w &&
            rs->wallpaper.height == (uint32_t)scene->screen_h) {
            const uint32_t *src = rs->wallpaper.pixels +
                                  (size_t)r.y * (size_t)rs->wallpaper.width +
                                  (size_t)r.x;
            gfx_sprite_blit(gfx, r.x, r.y, src,
                            rs->wallpaper.width * 4u,
                            (uint32_t)r.w, (uint32_t)r.h, false, 0);
        } else {
            gfx_fill_rect(gfx, r.x, r.y,
                          (uint32_t)r.w, (uint32_t)r.h,
                          WM_WALLPAPER_COLOR);
        }
    }

    /* 2. Window layer (bottom -> top) with opaque upper-window occlusion culling */
    for (size_t wi = 0; wi < mapped_n; ++wi) {
        const wm_window_t *w = mapped_wins[wi];
        wm_irect_t fr = frames[wi];
        if (!wm_irect_valid(fr)) {
            continue;
        }

        wm_irect_t win_dirty[GFX_PRESENT_RECTS_MAX];
        size_t wd_n = 0;
        for (size_t di = 0; di < dirty_count; ++di) {
            wm_irect_t inter;
            if (wm_irect_intersect(dirty[di], fr, &inter)) {
                wm_rect_list_push(win_dirty, &wd_n, GFX_PRESENT_RECTS_MAX,
                                  inter, scene->screen_w, scene->screen_h);
            }
        }
        if (wd_n == 0u) {
            continue;
        }

        wm_irect_t vis[GFX_PRESENT_RECTS_MAX];
        size_t vis_n = wm_occlude_rects(win_dirty, wd_n,
                                        frames + wi + 1u,
                                        mapped_n - wi - 1u,
                                        vis, GFX_PRESENT_RECTS_MAX);
        if (vis_n == 0u) {
            /* Fully occluded by upper opaque windows: skip all drawing & shm copy */
            continue;
        }

        const wm_shm_slot_t *slot = wm_server_get_active_slot(srv, w->handle);
        wm_irect_t cr = wm_window_content_rect(w);
        bool is_focused = (scene->focused_win == w->handle);

        for (size_t vi = 0; vi < vis_n; ++vi) {
            wm_irect_t r;
            if (!wm_irect_intersect(vis[vi], fr, &r)) {
                continue;
            }
            gfx_set_clip(gfx, r.x, r.y, (uint32_t)r.w, (uint32_t)r.h);
            draw_window_ssd(gfx, w, is_focused);

            wm_irect_t c;
            if (slot && slot->addr && wm_irect_intersect(r, cr, &c)) {
                int32_t src_x = c.x - cr.x;
                int32_t src_y = c.y - cr.y;
                if (src_x >= 0 && src_y >= 0 &&
                    (uint32_t)(src_x + c.w) <= slot->width &&
                    (uint32_t)(src_y + c.h) <= slot->height) {
                    const uint8_t *base = (const uint8_t *)slot->addr;
                    const uint32_t *src_ptr = (const uint32_t *)(
                        base + (size_t)src_y * (size_t)slot->stride +
                        (size_t)src_x * 4u);
                    gfx_sprite_blit(gfx, c.x, c.y, src_ptr, slot->stride,
                                    (uint32_t)c.w, (uint32_t)c.h, false, 0);
                }
            }
        }
    }

    /* 3. Compositor cursor layer — clip strictly to dirty rects that overlap
     * the cursor so semi-transparent edge pixels are only alpha-blended once
     * over freshly repainted background/windows, never accumulated across
     * unrelated damage frames. */
    if (wm_irect_valid(cur_cursor_clamped)) {
        for (size_t i = 0; i < dirty_count; ++i) {
            wm_irect_t inter;
            if (wm_irect_intersect(dirty[i], cur_cursor_clamped, &inter)) {
                gfx_set_clip(gfx, inter.x, inter.y, (uint32_t)inter.w, (uint32_t)inter.h);
                draw_cursor(gfx, scene->ptr_x, scene->ptr_y);
            }
        }
    }

    /* 4. Single atomic batch present */
    gfx_rect_t present_rects[GFX_PRESENT_RECTS_MAX];
    for (size_t i = 0; i < dirty_count; ++i) {
        present_rects[i] = (gfx_rect_t){
            .x = (uint32_t)dirty[i].x,
            .y = (uint32_t)dirty[i].y,
            .w = (uint32_t)dirty[i].w,
            .h = (uint32_t)dirty[i].h,
        };
    }
    uint32_t completed = 0;
    (void)gfx_present_rects(gfx, present_rects, (uint32_t)dirty_count, &completed);

    wm_scene_clear_damage(scene);
    rs->has_prev_cursor = wm_irect_valid(cur_cursor_clamped);
    rs->prev_cursor_rect = cur_cursor_clamped;
}
