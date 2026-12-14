#include "wm_render.h"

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
#define WM_CURSOR_OUTLINE       0x00101418u
#define WM_CURSOR_FILL          0x00FFFFFFu

#define WM_CURSOR_W 12
#define WM_CURSOR_H 16

/* Compact 8x8 1-bpp ASCII bitmap font (printable ASCII 0x20..0x7E) */
static const uint8_t *ascii_glyph_8x8(unsigned char ch)
{
    static const uint8_t space[8] = {0};
    static const uint8_t qmark[8] = {0x3C, 0x66, 0x06, 0x1C, 0x18, 0x00, 0x18, 0x00};
    /* Minimal crisp 8x8 glyphs for digits, A-Z, a-z, and common punctuation */
    static const struct {
        unsigned char ch;
        uint8_t rows[8];
    } table[] = {
        {'-', {0x00, 0x00, 0x00, 0x7E, 0x00, 0x00, 0x00, 0x00}},
        {'_', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF}},
        {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0x18, 0x00}},
        {':', {0x00, 0x18, 0x18, 0x00, 0x18, 0x18, 0x00, 0x00}},
        {'/', {0x06, 0x0C, 0x18, 0x30, 0x60, 0x40, 0x00, 0x00}},
        {'0', {0x3C, 0x66, 0x6E, 0x76, 0x66, 0x66, 0x3C, 0x00}},
        {'1', {0x18, 0x38, 0x18, 0x18, 0x18, 0x18, 0x7E, 0x00}},
        {'2', {0x3C, 0x66, 0x06, 0x1C, 0x30, 0x60, 0x7E, 0x00}},
        {'3', {0x3C, 0x66, 0x06, 0x1C, 0x06, 0x66, 0x3C, 0x00}},
        {'4', {0x0C, 0x1C, 0x3C, 0x6C, 0x7E, 0x0C, 0x0C, 0x00}},
        {'5', {0x7E, 0x60, 0x7C, 0x06, 0x06, 0x66, 0x3C, 0x00}},
        {'6', {0x3C, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x3C, 0x00}},
        {'7', {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x30, 0x30, 0x00}},
        {'8', {0x3C, 0x66, 0x66, 0x3C, 0x66, 0x66, 0x3C, 0x00}},
        {'9', {0x3C, 0x66, 0x66, 0x3E, 0x06, 0x0C, 0x38, 0x00}},
        {'A', {0x18, 0x3C, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x00}},
        {'B', {0x7C, 0x66, 0x66, 0x7C, 0x66, 0x66, 0x7C, 0x00}},
        {'C', {0x3C, 0x66, 0x60, 0x60, 0x60, 0x66, 0x3C, 0x00}},
        {'D', {0x78, 0x6C, 0x66, 0x66, 0x66, 0x6C, 0x78, 0x00}},
        {'E', {0x7E, 0x60, 0x60, 0x78, 0x60, 0x60, 0x7E, 0x00}},
        {'F', {0x7E, 0x60, 0x60, 0x78, 0x60, 0x60, 0x60, 0x00}},
        {'G', {0x3C, 0x66, 0x60, 0x6E, 0x66, 0x66, 0x3E, 0x00}},
        {'H', {0x66, 0x66, 0x66, 0x7E, 0x66, 0x66, 0x66, 0x00}},
        {'I', {0x3C, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00}},
        {'J', {0x1E, 0x0C, 0x0C, 0x0C, 0x6C, 0x6C, 0x38, 0x00}},
        {'K', {0x66, 0x6C, 0x78, 0x70, 0x78, 0x6C, 0x66, 0x00}},
        {'L', {0x60, 0x60, 0x60, 0x60, 0x60, 0x60, 0x7E, 0x00}},
        {'M', {0x63, 0x77, 0x7F, 0x6B, 0x63, 0x63, 0x63, 0x00}},
        {'N', {0x66, 0x76, 0x7E, 0x7E, 0x6E, 0x66, 0x66, 0x00}},
        {'O', {0x3C, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00}},
        {'P', {0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60, 0x60, 0x00}},
        {'Q', {0x3C, 0x66, 0x66, 0x66, 0x6A, 0x6C, 0x36, 0x00}},
        {'R', {0x7C, 0x66, 0x66, 0x7C, 0x6C, 0x66, 0x66, 0x00}},
        {'S', {0x3C, 0x66, 0x60, 0x3C, 0x06, 0x66, 0x3C, 0x00}},
        {'T', {0x7E, 0x18, 0x18, 0x18, 0x18, 0x18, 0x18, 0x00}},
        {'U', {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x00}},
        {'V', {0x66, 0x66, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00}},
        {'W', {0x63, 0x63, 0x63, 0x6B, 0x7F, 0x77, 0x63, 0x00}},
        {'X', {0x66, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x66, 0x00}},
        {'Y', {0x66, 0x66, 0x66, 0x3C, 0x18, 0x18, 0x18, 0x00}},
        {'Z', {0x7E, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x7E, 0x00}},
        {'a', {0x00, 0x00, 0x3C, 0x06, 0x3E, 0x66, 0x3E, 0x00}},
        {'b', {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x7C, 0x00}},
        {'c', {0x00, 0x00, 0x3C, 0x60, 0x60, 0x60, 0x3C, 0x00}},
        {'d', {0x06, 0x06, 0x3E, 0x66, 0x66, 0x66, 0x3E, 0x00}},
        {'e', {0x00, 0x00, 0x3C, 0x66, 0x7E, 0x60, 0x3C, 0x00}},
        {'f', {0x1C, 0x30, 0x7C, 0x30, 0x30, 0x30, 0x30, 0x00}},
        {'g', {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x3C}},
        {'h', {0x60, 0x60, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00}},
        {'i', {0x18, 0x00, 0x38, 0x18, 0x18, 0x18, 0x3C, 0x00}},
        {'j', {0x0C, 0x00, 0x1C, 0x0C, 0x0C, 0x6C, 0x38, 0x00}},
        {'k', {0x60, 0x60, 0x66, 0x6C, 0x78, 0x6C, 0x66, 0x00}},
        {'l', {0x38, 0x18, 0x18, 0x18, 0x18, 0x18, 0x3C, 0x00}},
        {'m', {0x00, 0x00, 0x76, 0x7F, 0x6B, 0x63, 0x63, 0x00}},
        {'n', {0x00, 0x00, 0x7C, 0x66, 0x66, 0x66, 0x66, 0x00}},
        {'o', {0x00, 0x00, 0x3C, 0x66, 0x66, 0x66, 0x3C, 0x00}},
        {'p', {0x00, 0x00, 0x7C, 0x66, 0x66, 0x7C, 0x60, 0x60}},
        {'q', {0x00, 0x00, 0x3E, 0x66, 0x66, 0x3E, 0x06, 0x06}},
        {'r', {0x00, 0x00, 0x7C, 0x66, 0x60, 0x60, 0x60, 0x00}},
        {'s', {0x00, 0x00, 0x3E, 0x60, 0x3C, 0x06, 0x7C, 0x00}},
        {'t', {0x30, 0x30, 0x7C, 0x30, 0x30, 0x36, 0x1C, 0x00}},
        {'u', {0x00, 0x00, 0x66, 0x66, 0x66, 0x66, 0x3E, 0x00}},
        {'v', {0x00, 0x00, 0x66, 0x66, 0x66, 0x3C, 0x18, 0x00}},
        {'w', {0x00, 0x00, 0x63, 0x63, 0x6B, 0x7F, 0x36, 0x00}},
        {'x', {0x00, 0x00, 0x66, 0x3C, 0x18, 0x3C, 0x66, 0x00}},
        {'y', {0x00, 0x00, 0x66, 0x66, 0x3E, 0x06, 0x3C, 0x00}},
        {'z', {0x00, 0x00, 0x7E, 0x0C, 0x18, 0x30, 0x7E, 0x00}},
    };

    if (ch == ' ') {
        return space;
    }
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        if (table[i].ch == ch) {
            return table[i].rows;
        }
    }
    return qmark;
}

static void draw_text_8x8(gfx_handle_t *gfx, int32_t x, int32_t y,
                          const char *text, int32_t max_right, uint32_t fg)
{
    int32_t cx = x;
    for (size_t i = 0; text[i] != '\0'; ++i) {
        if (cx + 8 > max_right) {
            break;
        }
        const uint8_t *rows = ascii_glyph_8x8((unsigned char)text[i]);
        gfx_draw_glyph(gfx, cx, y, rows, 1, 8, 8, fg, 0, false);
        cx += 9;
    }
}

static void draw_cursor(gfx_handle_t *gfx, int32_t px, int32_t py)
{
    static const uint16_t outline[WM_CURSOR_H] = {
        0x8000, 0xC000, 0xE000, 0xF000,
        0xF800, 0xFC00, 0xFE00, 0xFF00,
        0xFF80, 0xFFC0, 0xFE00, 0xEF00,
        0xCF00, 0x8780, 0x0780, 0x0300,
    };
    static const uint16_t fill[WM_CURSOR_H] = {
        0x0000, 0x4000, 0x6000, 0x7000,
        0x7800, 0x7C00, 0x7E00, 0x7F00,
        0x7F80, 0x7C00, 0x6C00, 0x4600,
        0x0600, 0x0300, 0x0300, 0x0000,
    };

    uint8_t out_bytes[WM_CURSOR_H * 2];
    uint8_t fill_bytes[WM_CURSOR_H * 2];
    for (int i = 0; i < WM_CURSOR_H; ++i) {
        out_bytes[i * 2] = (uint8_t)(outline[i] >> 8);
        out_bytes[i * 2 + 1] = (uint8_t)(outline[i] & 0xFFu);
        fill_bytes[i * 2] = (uint8_t)(fill[i] >> 8);
        fill_bytes[i * 2 + 1] = (uint8_t)(fill[i] & 0xFFu);
    }
    gfx_draw_glyph(gfx, px, py, out_bytes, 2, WM_CURSOR_W, WM_CURSOR_H,
                   WM_CURSOR_OUTLINE, 0, false);
    gfx_draw_glyph(gfx, px, py, fill_bytes, 2, WM_CURSOR_W, WM_CURSOR_H,
                   WM_CURSOR_FILL, 0, false);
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
    draw_text_8x8(gfx, cb.x + 6, cb.y + 5, "X", cb.x + cb.w, WM_SSD_CLOSE_FG);

    /* Title text (fallback to "OS01 Window" if empty) */
    const char *title = (w->title[0] != '\0') ? w->title : "OS01 Window";
    draw_text_8x8(gfx, fr.x + 8, fr.y + 8, title, cb.x - 6, WM_SSD_TITLE_TEXT);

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
    }
}

void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs)
{
    if (!gfx || !srv || !rs) {
        return;
    }

    wm_scene_t *scene = &srv->scene;
    wm_irect_t cur_cursor = {
        .x = scene->ptr_x,
        .y = scene->ptr_y,
        .w = WM_CURSOR_W,
        .h = WM_CURSOR_H,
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

    /* Collect all mapped window frame rectangles in Z-order */
    wm_irect_t frames[WM_MAX_WINDOWS];
    const wm_window_t *mapped_wins[WM_MAX_WINDOWS];
    size_t mapped_n = 0;
    for (uint32_t zi = 0; zi < scene->z_count; ++zi) {
        const wm_window_t *w = wm_scene_get_window_const(scene, scene->z_order[zi]);
        if (w && w->mapped) {
            mapped_wins[mapped_n] = w;
            frames[mapped_n] = wm_irect_clamp(wm_window_frame_rect(w),
                                              scene->screen_w, scene->screen_h);
            mapped_n++;
        }
    }

    /* 1. Wallpaper layer: dirty minus all mapped window frames */
    wm_irect_t bg_rects[GFX_PRESENT_RECTS_MAX];
    size_t bg_n = wm_occlude_rects(dirty, dirty_count, frames, mapped_n,
                                   bg_rects, GFX_PRESENT_RECTS_MAX);
    gfx_set_clip(gfx, 0, 0, (uint32_t)scene->screen_w, (uint32_t)scene->screen_h);
    for (size_t i = 0; i < bg_n; ++i) {
        gfx_fill_rect(gfx, bg_rects[i].x, bg_rects[i].y,
                      (uint32_t)bg_rects[i].w, (uint32_t)bg_rects[i].h,
                      WM_WALLPAPER_COLOR);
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
            wm_irect_t r = vis[vi];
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

    /* 3. Compositor cursor layer */
    gfx_set_clip(gfx, 0, 0, (uint32_t)scene->screen_w, (uint32_t)scene->screen_h);
    draw_cursor(gfx, scene->ptr_x, scene->ptr_y);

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
