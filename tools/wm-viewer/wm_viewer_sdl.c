#include "wm_viewer_core.h"
#include "wm_viewer_chrome.h"
#include "wm_viewer_keymap.h"

#include <gfx_cjk_font.h>
#include <gfx_icon.h>
#include <gfx_m3.h>
#include <gfx_tokens.h>

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct wm_viewer_run_opts {
    const char *bind_ip;
    uint16_t    port;
    uint32_t    screen_w;
    uint32_t    screen_h;
    bool        headless;
    const char *dump_ppm_dir;
    uint32_t    max_frames;
    uint32_t    scale_pct;
    uint32_t    theme_seed;
    bool        dark_mode;
    uint8_t     focus_ring_dp;
} wm_viewer_run_opts_t;

int wm_viewer_run_sdl(const wm_viewer_run_opts_t *opts);
extern volatile sig_atomic_t g_stop;

#ifndef WM_VIEWER_HEADLESS_ONLY

typedef struct sdl_win_slot {
    bool          in_use;
    uint32_t      viewer_win_id;
    uint32_t      sdl_win_id;
    SDL_Window   *window;
    SDL_Renderer *renderer;
    SDL_Texture  *texture;
    SDL_Texture  *titlebar_tex;
    uint32_t      titlebar_w;
    uint32_t      titlebar_h;
    uint32_t      tex_w;
    uint32_t      tex_h;
    uint32_t      flags;
    uint32_t      outer_w;
    uint32_t      outer_h;
    uint32_t      cfg_w;
    uint32_t      cfg_h;
    char          title[WM_TITLE_MAX];
    bool          focused;
    bool          maximized;
    wm_viewer_chrome_hit_t hover_hit;
    wm_viewer_chrome_hit_t last_hit;
    wm_cursor_shape_t      client_cursor;
    bool          redraw;
    bool          chrome_dirty;
    bool          dragging;
    bool          resizing;
    int32_t       drag_dx;
    int32_t       drag_dy;
    int32_t       resize_start_w;
    int32_t       resize_start_h;
    int32_t       resize_start_gx;
    int32_t       resize_start_gy;
    uint8_t       buttons;
    uint32_t      pointer_serial;
    uint32_t      scale_pct;
    gfx_seed_t    theme_seed;
    bool          dark_mode;
    uint8_t       focus_ring_dp;
} sdl_win_slot_t;

typedef struct sdl_backend {
    wm_viewer_core_t *core;
    sdl_win_slot_t    wins[WM_VIEWER_MAX_SURFACES];
    const char       *dump_ppm_dir;
    uint32_t          frame_count;
    uint32_t          max_frames;
    bool              quit;
    bool              suppress_clip_echo;
    uint32_t          scale_pct;
    gfx_seed_t        theme_seed;
    bool              dark_mode;
    uint8_t           focus_ring_dp;
    SDL_Cursor       *sys_cursors[9];
    wm_cursor_shape_t active_cursor;
    bool              active_cursor_set;
} sdl_backend_t;

static SDL_SystemCursor sdl_sys_cursor_for(wm_cursor_shape_t shape)
{
    switch (shape) {
    case WM_CURSOR_TEXT:        return SDL_SYSTEM_CURSOR_IBEAM;
    case WM_CURSOR_POINTER:     return SDL_SYSTEM_CURSOR_HAND;
    case WM_CURSOR_RESIZE_NWSE: return SDL_SYSTEM_CURSOR_SIZENWSE;
    case WM_CURSOR_RESIZE_NESW: return SDL_SYSTEM_CURSOR_SIZENESW;
    case WM_CURSOR_RESIZE_EW:   return SDL_SYSTEM_CURSOR_SIZEWE;
    case WM_CURSOR_RESIZE_NS:   return SDL_SYSTEM_CURSOR_SIZENS;
    case WM_CURSOR_MOVE:        return SDL_SYSTEM_CURSOR_SIZEALL;
    case WM_CURSOR_NOT_ALLOWED: return SDL_SYSTEM_CURSOR_NO;
    case WM_CURSOR_ARROW:
    default:                    return SDL_SYSTEM_CURSOR_ARROW;
    }
}

static void apply_sdl_cursor(sdl_backend_t *b, wm_cursor_shape_t shape)
{
    if (!b) return;
    uint32_t idx = ((uint32_t)shape <= (uint32_t)WM_CURSOR_NOT_ALLOWED)
                       ? (uint32_t)shape : 0u;
    wm_cursor_shape_t norm = (wm_cursor_shape_t)idx;
    if (b->active_cursor_set && b->active_cursor == norm) {
        return;
    }
    if (!b->sys_cursors[idx]) {
        b->sys_cursors[idx] = SDL_CreateSystemCursor(sdl_sys_cursor_for(norm));
    }
    if (b->sys_cursors[idx]) {
        SDL_SetCursor(b->sys_cursors[idx]);
        b->active_cursor = norm;
        b->active_cursor_set = true;
    }
}

static wm_cursor_shape_t effective_slot_cursor(const sdl_win_slot_t *slot)
{
    if (!slot) return WM_CURSOR_ARROW;
    if (slot->resizing) return WM_CURSOR_RESIZE_NWSE;
    if (slot->dragging) return WM_CURSOR_MOVE;
    switch (slot->last_hit) {
    case WM_VIEWER_CHROME_HIT_RESIZE_BR:
        return WM_CURSOR_RESIZE_NWSE;
    case WM_VIEWER_CHROME_HIT_MIN:
    case WM_VIEWER_CHROME_HIT_MAX:
    case WM_VIEWER_CHROME_HIT_CLOSE:
        return WM_CURSOR_POINTER;
    case WM_VIEWER_CHROME_HIT_CLIENT:
        return slot->client_cursor;
    default:
        return WM_CURSOR_ARROW;
    }
}

static void destroy_sdl_cursors(sdl_backend_t *b)
{
    if (!b) return;
    for (uint32_t i = 0u; i < 9u; i++) {
        if (b->sys_cursors[i]) {
            SDL_FreeCursor(b->sys_cursors[i]);
            b->sys_cursors[i] = NULL;
        }
    }
    b->active_cursor_set = false;
}

static void set_draw_color(SDL_Renderer *renderer, uint32_t rgb)
{
    SDL_SetRenderDrawColor(renderer,
                           (Uint8)((rgb >> 16) & 0xFFu),
                           (Uint8)((rgb >> 8) & 0xFFu),
                           (Uint8)(rgb & 0xFFu),
                           255u);
}

static void fill_rect(SDL_Renderer *renderer, int32_t x, int32_t y,
                      int32_t w, int32_t h, uint32_t rgb)
{
    if (w <= 0 || h <= 0) return;
    set_draw_color(renderer, rgb);
    SDL_Rect r = { x, y, w, h };
    SDL_RenderFillRect(renderer, &r);
}

static sdl_win_slot_t *find_by_viewer_id(sdl_backend_t *b, uint32_t viewer_win_id)
{
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (b->wins[i].in_use && b->wins[i].viewer_win_id == viewer_win_id) {
            return &b->wins[i];
        }
    }
    return NULL;
}

static sdl_win_slot_t *find_by_sdl_id(sdl_backend_t *b, uint32_t sdl_win_id)
{
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (b->wins[i].in_use && b->wins[i].sdl_win_id == sdl_win_id) {
            return &b->wins[i];
        }
    }
    return NULL;
}

static void destroy_sdl_slot(sdl_win_slot_t *slot)
{
    if (!slot || !slot->in_use) return;
    if (slot->titlebar_tex) SDL_DestroyTexture(slot->titlebar_tex);
    if (slot->texture)  SDL_DestroyTexture(slot->texture);
    if (slot->renderer) SDL_DestroyRenderer(slot->renderer);
    if (slot->window)   SDL_DestroyWindow(slot->window);
    memset(slot, 0, sizeof(*slot));
}

static bool ensure_texture(sdl_win_slot_t *slot, uint32_t w, uint32_t h)
{
    if (slot->texture && slot->tex_w == w && slot->tex_h == h) return true;
    if (slot->texture) {
        SDL_DestroyTexture(slot->texture);
        slot->texture = NULL;
    }
    slot->texture = SDL_CreateTexture(slot->renderer,
                                      SDL_PIXELFORMAT_XRGB8888,
                                      SDL_TEXTUREACCESS_STREAMING,
                                      (int)w, (int)h);
    if (!slot->texture) return false;
    slot->tex_w = w;
    slot->tex_h = h;
    return true;
}

static void slot_layout(const sdl_win_slot_t *slot,
                        wm_viewer_chrome_layout_t *layout)
{
    wm_viewer_chrome_layout_for_outer_scaled(slot->outer_w, slot->outer_h,
                                             slot->flags, slot->scale_pct,
                                             layout);
}

static void draw_m3_title_button(gfx_surface_t *s,
                                 const gfx_color_scheme_t *sc,
                                 const wm_viewer_chrome_rect_t *br,
                                 wm_viewer_chrome_hit_t hit,
                                 wm_viewer_chrome_hit_t hover_hit,
                                 gfx_icon_id_t icon_id,
                                 uint32_t scale_pct)
{
    if (!br || br->w <= 0 || br->h <= 0) return;
    bool hovered = (hover_hit == hit);
    uint32_t bg = sc->surface_container_highest;
    uint32_t fg = sc->on_surface_variant;
    if (hit == WM_VIEWER_CHROME_HIT_CLOSE && hovered) {
        bg = sc->error;
        fg = sc->on_error;
    } else if (hovered) {
        bg = sc->secondary_container;
        fg = sc->on_secondary_container;
    }
    int32_t rad = br->w / 2;
    gfx_m3_fill_rrect(s, br->x, br->y, br->w, br->h, rad, bg);
    int32_t icon_px = gui_dp_to_px(14, scale_pct);
    if (icon_px > br->w - 4) icon_px = br->w - 4;
    if (icon_px < 8) icon_px = 8;
    int32_t ix = br->x + (br->w - icon_px) / 2;
    int32_t iy = br->y + (br->h - icon_px) / 2;
    gfx_draw_icon(s, icon_id, ix, iy, icon_px, fg);
}

static bool ensure_titlebar_texture(sdl_win_slot_t *slot,
                                    const wm_viewer_chrome_layout_t *layout)
{
    if (!slot || !slot->renderer || !layout || !layout->decorated) return false;
    uint32_t w = slot->outer_w;
    uint32_t h = layout->title_h;
    if (w == 0u || h == 0u) return false;
    if (slot->titlebar_tex && slot->titlebar_w == w && slot->titlebar_h == h &&
        !slot->chrome_dirty) {
        return true;
    }

    size_t count = (size_t)w * (size_t)h;
    uint32_t *pixels = (uint32_t *)malloc(count * sizeof(uint32_t));
    if (!pixels) return false;

    gfx_seed_t seed = slot->theme_seed < GFX_SEED_COUNT ? slot->theme_seed : GFX_SEED_SAGE;
    const gfx_color_scheme_t *sc = &g_m3_palettes[seed][slot->dark_mode ? 1 : 0];
    uint32_t scale = gui_clamp_scale_pct(slot->scale_pct);
    uint32_t border = layout->border;
    uint32_t tb_col = slot->focused ? sc->surface_container_high
                                    : sc->surface_container;

    gfx_surface_t s;
    gfx_surface_init(&s, pixels, (int32_t)w, (int32_t)h, (int32_t)w);
    gfx_m3_fill_rect(&s, 0, 0, (int32_t)w, (int32_t)h, tb_col);

    /* Subtle top-corner rounding highlight (no transparent black corners in SDL window). */
    int32_t rad = slot->maximized ? 0 : (int32_t)layout->radius;
    if (rad > 0) {
        gfx_m3_fill_rect(&s, 0, 0, (int32_t)w, (int32_t)h, sc->outline_variant);
        gfx_m3_fill_rrect(&s, 0, 0, (int32_t)w, (int32_t)h + rad, rad, tb_col);
    }

    /* Bottom divider hairline */
    if (border > 0u) {
        gfx_m3_fill_rect(&s, 0, (int32_t)(h - border), (int32_t)w, (int32_t)border,
                         sc->outline_variant);
    }

    /* Right-side 3 M3 capsule icon buttons */
    draw_m3_title_button(&s, sc, &layout->min_btn, WM_VIEWER_CHROME_HIT_MIN,
                         slot->hover_hit, GFX_ICON_MINIMIZE, scale);
    draw_m3_title_button(&s, sc, &layout->max_btn, WM_VIEWER_CHROME_HIT_MAX,
                         slot->hover_hit,
                         slot->maximized ? GFX_ICON_RESTORE : GFX_ICON_MAXIMIZE,
                         scale);
    draw_m3_title_button(&s, sc, &layout->close_btn, WM_VIEWER_CHROME_HIT_CLOSE,
                         slot->hover_hit, GFX_ICON_CLOSE, scale);

    /* Left-aligned UTF-8 title (CJK + ASCII) clipped before leftmost button */
    const char *title = (slot->title[0] != '\0')
                            ? slot->title : "OS01 Remote Window";
    int32_t pad_l = gui_dp_to_px(14, scale);
    int32_t pad_r = gui_dp_to_px(8, scale);
    int32_t text_max_x = layout->min_btn.x - pad_r;
    if (text_max_x > pad_l) {
        int32_t glyph_h = gui_dp_to_px(16, scale);
        int32_t text_y = ((int32_t)h - glyph_h) / 2;
        if (text_y < 0) text_y = 0;
        uint32_t fg = slot->focused ? sc->on_surface : sc->on_surface_variant;
        gfx_set_clip_rect(&s, pad_l, 0, text_max_x - pad_l, (int32_t)h);
        gfx_cjk_draw_text(&s, title, pad_l, text_y, scale, fg);
    }

    if (!slot->titlebar_tex || slot->titlebar_w != w || slot->titlebar_h != h) {
        if (slot->titlebar_tex) SDL_DestroyTexture(slot->titlebar_tex);
        slot->titlebar_tex = SDL_CreateTexture(slot->renderer,
                                               SDL_PIXELFORMAT_ARGB8888,
                                               SDL_TEXTUREACCESS_STREAMING,
                                               (int)w, (int)h);
        slot->titlebar_w = w;
        slot->titlebar_h = h;
        if (!slot->titlebar_tex) {
            free(pixels);
            return false;
        }
    }
    bool ok = SDL_UpdateTexture(slot->titlebar_tex, NULL, pixels, (int)(w * 4u)) == 0;
    free(pixels);
    if (ok) slot->chrome_dirty = false;
    return ok;
}

static void render_slot(sdl_win_slot_t *slot)
{
    if (!slot || !slot->in_use || !slot->window || !slot->renderer) return;
    wm_viewer_chrome_layout_t layout;
    slot_layout(slot, &layout);

    gfx_seed_t seed = slot->theme_seed < GFX_SEED_COUNT ? slot->theme_seed : GFX_SEED_SAGE;
    const gfx_color_scheme_t *sc = &g_m3_palettes[seed][slot->dark_mode ? 1 : 0];

    SDL_Renderer *ren = slot->renderer;
    set_draw_color(ren, sc->surface_container_low);
    SDL_RenderClear(ren);

    if (slot->texture && layout.content.w > 0 && layout.content.h > 0) {
        SDL_Rect dst = {
            layout.content.x, layout.content.y,
            layout.content.w, layout.content.h
        };
        SDL_RenderCopy(ren, slot->texture, NULL, &dst);
    }

    if (layout.decorated) {
        uint32_t border_px = layout.border;
        uint32_t border_col = sc->outline_variant;
        if (slot->focused && slot->focus_ring_dp > 0u) {
            border_col = sc->primary;
            border_px = (uint32_t)gui_dp_to_px((int32_t)slot->focus_ring_dp,
                                               slot->scale_pct);
            if (border_px == 0u) border_px = 1u;
        }
        if (ensure_titlebar_texture(slot, &layout)) {
            SDL_Rect dst = { 0, 0, (int)slot->outer_w, (int)layout.title_h };
            SDL_RenderCopy(ren, slot->titlebar_tex, NULL, &dst);
        }

        int32_t body_y = (int32_t)layout.title_h;
        int32_t body_h = (int32_t)slot->outer_h - body_y;
        fill_rect(ren, 0, body_y, (int32_t)border_px, body_h, border_col);
        fill_rect(ren, (int32_t)slot->outer_w - (int32_t)border_px,
                  body_y, (int32_t)border_px, body_h, border_col);
        fill_rect(ren, 0, (int32_t)slot->outer_h - (int32_t)border_px,
                  (int32_t)slot->outer_w, (int32_t)border_px, border_col);
        if (slot->focused && slot->focus_ring_dp > 0u) {
            fill_rect(ren, 0, 0, (int32_t)slot->outer_w, (int32_t)border_px, border_col);
            fill_rect(ren, 0, 0, (int32_t)border_px, (int32_t)layout.title_h, border_col);
            fill_rect(ren, (int32_t)slot->outer_w - (int32_t)border_px, 0,
                      (int32_t)border_px, (int32_t)layout.title_h, border_col);
        }

        if (layout.resize_grip.w > 0 && layout.resize_grip.h > 0) {
            wm_viewer_chrome_rect_t rg = layout.resize_grip;
            fill_rect(ren, rg.x + 4, rg.y + rg.h - 4, 6, 2,
                      sc->on_surface_variant);
            fill_rect(ren, rg.x + rg.w - 4, rg.y + 4, 2, 6,
                      sc->on_surface_variant);
        }
    }

    SDL_RenderPresent(ren);
    slot->redraw = false;
}

static void apply_outer_size(sdl_backend_t *b, sdl_win_slot_t *slot,
                             uint32_t w, uint32_t h, bool send_configure)
{
    if (!slot || !slot->in_use || w == 0u || h == 0u) return;
    if (slot->outer_w != w || slot->outer_h != h) {
        slot->outer_w = w;
        slot->outer_h = h;
        slot->chrome_dirty = true;
    }
    uint32_t cw = 0u, ch = 0u;
    if (send_configure &&
        wm_viewer_chrome_content_from_outer(w, h, slot->flags, &cw, &ch) &&
        (cw != slot->cfg_w || ch != slot->cfg_h)) {
        slot->cfg_w = cw;
        slot->cfg_h = ch;
        (void)wm_viewer_send_configure(b->core, slot->viewer_win_id,
                                       cw, ch,
                                       WM_STATE_ACTIVATED | WM_STATE_RESIZING,
                                       NULL);
    }
    slot->redraw = true;
}

static void cb_surface_created(wm_viewer_core_t *core,
                               uint32_t viewer_win_id,
                               uint32_t width,
                               uint32_t height,
                               uint32_t flags,
                               const char *title,
                               void *user_data)
{
    (void)core;
    sdl_backend_t *b = (sdl_backend_t *)user_data;
    sdl_win_slot_t *slot = NULL;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (!b->wins[i].in_use) {
            slot = &b->wins[i];
            break;
        }
    }
    if (!slot) return;

    wm_viewer_chrome_layout_t layout;
    wm_viewer_chrome_layout_for_content_scaled(width, height, flags,
                                               b->scale_pct, &layout);
    Uint32 sdl_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_BORDERLESS;
    if (flags & WM_SURFACE_FLAG_RESIZABLE) sdl_flags |= SDL_WINDOW_RESIZABLE;

    const char *win_title = (title && title[0] != '\0') ? title : "OS01 Remote Window";
    SDL_Window *win = SDL_CreateWindow(win_title,
                                       SDL_WINDOWPOS_CENTERED,
                                       SDL_WINDOWPOS_CENTERED,
                                       (int)layout.outer_w,
                                       (int)layout.outer_h,
                                       sdl_flags);
    if (!win) return;

    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) {
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!ren) {
        SDL_DestroyWindow(win);
        return;
    }

    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    slot->viewer_win_id = viewer_win_id;
    slot->sdl_win_id = SDL_GetWindowID(win);
    slot->window = win;
    slot->renderer = ren;
    slot->flags = flags;
    slot->outer_w = layout.outer_w;
    slot->outer_h = layout.outer_h;
    slot->cfg_w = width;
    slot->cfg_h = height;
    slot->scale_pct = b->scale_pct;
    slot->theme_seed = b->theme_seed;
    slot->dark_mode = b->dark_mode;
    slot->focus_ring_dp = b->focus_ring_dp;
    snprintf(slot->title, sizeof(slot->title), "%s", win_title);
    slot->focused = (SDL_GetWindowFlags(win) & SDL_WINDOW_INPUT_FOCUS) != 0;
    slot->redraw = true;
    slot->chrome_dirty = true;
    (void)ensure_texture(slot, width, height);
}

static void cb_surface_destroyed(wm_viewer_core_t *core,
                                 uint32_t viewer_win_id,
                                 void *user_data)
{
    (void)core;
    sdl_backend_t *b = (sdl_backend_t *)user_data;
    sdl_win_slot_t *slot = find_by_viewer_id(b, viewer_win_id);
    if (slot) destroy_sdl_slot(slot);
}

static void cb_surface_title(wm_viewer_core_t *core,
                             uint32_t viewer_win_id,
                             const char *title,
                             void *user_data)
{
    (void)core;
    sdl_backend_t *b = (sdl_backend_t *)user_data;
    sdl_win_slot_t *slot = find_by_viewer_id(b, viewer_win_id);
    if (slot && title) {
        snprintf(slot->title, sizeof(slot->title), "%s", title);
        if (slot->window) {
            SDL_SetWindowTitle(slot->window, title);
        }
        slot->chrome_dirty = true;
        slot->redraw = true;
    }
}

static void cb_surface_cursor(wm_viewer_core_t *core,
                              uint32_t viewer_win_id,
                              wm_cursor_shape_t shape,
                              void *user_data)
{
    (void)core;
    sdl_backend_t *b = (sdl_backend_t *)user_data;
    sdl_win_slot_t *slot = find_by_viewer_id(b, viewer_win_id);
    if (!slot) return;
    slot->client_cursor = shape;
    if (slot->last_hit == WM_VIEWER_CHROME_HIT_CLIENT &&
        !slot->dragging && !slot->resizing &&
        slot->window && SDL_GetMouseFocus() == slot->window) {
        apply_sdl_cursor(b, shape);
    }
}

static void cb_surface_commit(wm_viewer_core_t *core,
                              uint32_t viewer_win_id,
                              const uint32_t *pixels,
                              uint32_t width,
                              uint32_t height,
                              uint32_t stride,
                              const wm_rect_t *damage,
                              uint32_t damage_count,
                              void *user_data)
{
    (void)core;
    sdl_backend_t *b = (sdl_backend_t *)user_data;
    b->frame_count++;

    if (b->dump_ppm_dir && b->dump_ppm_dir[0] != '\0') {
        char path[512];
        snprintf(path, sizeof(path), "%s/win%u_frame%u.ppm",
                 b->dump_ppm_dir, viewer_win_id, b->frame_count);
        (void)wm_viewer_write_ppm(path, pixels, width, height, stride);
    }

    sdl_win_slot_t *slot = find_by_viewer_id(b, viewer_win_id);
    if (!slot || !slot->renderer) return;

    bool resized = (!slot->texture || slot->tex_w != width || slot->tex_h != height);
    if (!ensure_texture(slot, width, height)) return;

    if (resized || !damage || damage_count == 0u) {
        SDL_UpdateTexture(slot->texture, NULL, pixels, (int)stride);
    } else {
        const uint8_t *base = (const uint8_t *)pixels;
        for (uint32_t i = 0; i < damage_count; i++) {
            const wm_rect_t *r = &damage[i];
            if (r->w == 0 || r->h == 0 || r->x >= width || r->y >= height) continue;
            uint32_t rw = (r->w > width - r->x) ? (width - r->x) : r->w;
            uint32_t rh = (r->h > height - r->y) ? (height - r->y) : r->h;
            SDL_Rect sr = { (int)r->x, (int)r->y, (int)rw, (int)rh };
            const uint8_t *src = base + (size_t)r->y * stride + (size_t)r->x * 4u;
            SDL_UpdateTexture(slot->texture, &sr, src, (int)stride);
        }
    }

    render_slot(slot);

    if (b->max_frames > 0 && b->frame_count >= b->max_frames) {
        b->quit = true;
    }
}

static void cb_clipboard_set(wm_viewer_core_t *core,
                             const char *utf8,
                             size_t len,
                             void *user_data)
{
    (void)core;
    sdl_backend_t *b = (sdl_backend_t *)user_data;
    char buf[WM_CLIPBOARD_MAX_BYTES + 1u];
    if (len > WM_CLIPBOARD_MAX_BYTES) len = WM_CLIPBOARD_MAX_BYTES;
    if (len > 0 && utf8) memcpy(buf, utf8, len);
    buf[len] = '\0';
    b->suppress_clip_echo = true;
    (void)SDL_SetClipboardText(buf);
}

static uint8_t sdl_button_bit(Uint8 btn)
{
    switch (btn) {
    case SDL_BUTTON_LEFT:   return 1u << 0;
    case SDL_BUTTON_RIGHT:  return 1u << 1;
    case SDL_BUTTON_MIDDLE: return 1u << 2;
    default:                return 0u;
    }
}

static void send_pointer_event(sdl_backend_t *b, sdl_win_slot_t *slot,
                               wm_evt_pointer_t *pev)
{
    pev->buttons = slot->buttons;
    pev->serial = ++slot->pointer_serial;
    (void)wm_viewer_send_pointer(b->core, slot->viewer_win_id, pev);
}

static void end_pointer_drag(sdl_win_slot_t *slot)
{
    if (!slot) return;
    if (!slot->dragging && !slot->resizing) return;
    slot->dragging = false;
    slot->resizing = false;
    (void)SDL_CaptureMouse(SDL_FALSE);
}

static sdl_win_slot_t *find_active_drag(sdl_backend_t *b)
{
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (b->wins[i].in_use &&
            (b->wins[i].dragging || b->wins[i].resizing)) {
            return &b->wins[i];
        }
    }
    return NULL;
}

static void handle_sdl_event(sdl_backend_t *b, const SDL_Event *ev)
{
    switch (ev->type) {
    case SDL_QUIT:
        b->quit = true;
        break;

    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        sdl_win_slot_t *slot = find_by_sdl_id(b, ev->key.windowID);
        if (!slot) break;
        uint16_t ps2 = wm_viewer_sdl_scancode_to_ps2(ev->key.keysym.scancode);
        if (ps2 == 0) break;
        uint16_t mods = wm_viewer_sdl_mods_to_os01(ev->key.keysym.mod);
        bool ctrl_alt = (mods & (WM_VIEWER_MOD_LCTRL | WM_VIEWER_MOD_RCTRL |
                                 WM_VIEWER_MOD_LALT | WM_VIEWER_MOD_RALT)) != 0u;
        wm_evt_key_t kev;
        memset(&kev, 0, sizeof(kev));
        kev.physical_key = ps2;
        kev.modifiers = mods;
        if (ev->type == SDL_KEYUP) {
            kev.action = WM_KEY_UP;
            kev.codepoint = 0u;
        } else {
            kev.action = ev->key.repeat ? WM_KEY_REPEAT : WM_KEY_DOWN;
            kev.codepoint = ctrl_alt ? 0u : wm_viewer_ps2_to_ascii(ps2, mods);
        }
        (void)wm_viewer_send_key(b->core, slot->viewer_win_id, &kev);
        break;
    }

    case SDL_MOUSEMOTION: {
        sdl_win_slot_t *slot = find_by_sdl_id(b, ev->motion.windowID);
        if (!slot) break;
        if (slot->dragging) {
            apply_sdl_cursor(b, WM_CURSOR_MOVE);
            int gx = 0, gy = 0;
            Uint32 mstate = SDL_GetGlobalMouseState(&gx, &gy);
            if ((mstate & SDL_BUTTON_LMASK) == 0u) {
                end_pointer_drag(slot);
                break;
            }
            SDL_SetWindowPosition(slot->window, gx - slot->drag_dx, gy - slot->drag_dy);
            break;
        }
        if (slot->resizing) {
            apply_sdl_cursor(b, WM_CURSOR_RESIZE_NWSE);
            int gx = 0, gy = 0;
            Uint32 mstate = SDL_GetGlobalMouseState(&gx, &gy);
            if ((mstate & SDL_BUTTON_LMASK) == 0u) {
                end_pointer_drag(slot);
                break;
            }
            int32_t nw = slot->resize_start_w + (gx - slot->resize_start_gx);
            int32_t nh = slot->resize_start_h + (gy - slot->resize_start_gy);
            wm_viewer_chrome_layout_t layout;
            slot_layout(slot, &layout);
            int32_t min_w = 1, min_h = 1;
            if (layout.decorated) {
                min_w = WM_VIEWER_CHROME_MIN_CONTENT_W + 2 * (int32_t)layout.border;
                min_h = WM_VIEWER_CHROME_MIN_CONTENT_H +
                        (int32_t)layout.title_h + (int32_t)layout.border;
            }
            if (nw < min_w) nw = min_w;
            if (nh < min_h) nh = min_h;
            if ((uint32_t)nw != slot->outer_w || (uint32_t)nh != slot->outer_h) {
                SDL_SetWindowSize(slot->window, nw, nh);
                apply_outer_size(b, slot, (uint32_t)nw, (uint32_t)nh, true);
                render_slot(slot);
            }
            break;
        }
        wm_viewer_chrome_layout_t layout;
        slot_layout(slot, &layout);
        wm_viewer_chrome_hit_t hit =
            wm_viewer_chrome_hit_test(&layout, ev->motion.x, ev->motion.y);
        slot->last_hit = hit;
        apply_sdl_cursor(b, effective_slot_cursor(slot));
        wm_viewer_chrome_hit_t btn_hover =
            (hit == WM_VIEWER_CHROME_HIT_MIN ||
             hit == WM_VIEWER_CHROME_HIT_MAX ||
             hit == WM_VIEWER_CHROME_HIT_CLOSE) ? hit : WM_VIEWER_CHROME_HIT_NONE;
        if (slot->hover_hit != btn_hover) {
            slot->hover_hit = btn_hover;
            slot->chrome_dirty = true;
            slot->redraw = true;
        }
        if (hit != WM_VIEWER_CHROME_HIT_CLIENT && slot->buttons == 0u) {
            break;
        }
        int32_t cx = 0, cy = 0;
        wm_viewer_chrome_to_content(&layout, ev->motion.x, ev->motion.y, &cx, &cy);
        wm_evt_pointer_t pev;
        memset(&pev, 0, sizeof(pev));
        pev.x = cx;
        pev.y = cy;
        pev.kind = WM_POINTER_MOTION;
        send_pointer_event(b, slot, &pev);
        break;
    }

    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        sdl_win_slot_t *slot = find_by_sdl_id(b, ev->button.windowID);
        uint8_t bit = sdl_button_bit(ev->button.button);
        if (bit == 0) break;
        if (!slot) {
            if (ev->type == SDL_MOUSEBUTTONUP && bit == (1u << 0)) {
                end_pointer_drag(find_active_drag(b));
            }
            break;
        }

        if (ev->type == SDL_MOUSEBUTTONDOWN) {
            wm_viewer_chrome_layout_t layout;
            slot_layout(slot, &layout);
            wm_viewer_chrome_hit_t hit =
                wm_viewer_chrome_hit_test(&layout, ev->button.x, ev->button.y);
            if (bit == (1u << 0) && hit == WM_VIEWER_CHROME_HIT_MIN) {
                SDL_MinimizeWindow(slot->window);
                break;
            }
            if (bit == (1u << 0) && hit == WM_VIEWER_CHROME_HIT_MAX) {
                if (slot->maximized) {
                    SDL_RestoreWindow(slot->window);
                    slot->maximized = false;
                } else {
                    SDL_MaximizeWindow(slot->window);
                    slot->maximized = true;
                }
                slot->chrome_dirty = true;
                slot->redraw = true;
                break;
            }
            if (bit == (1u << 0) && hit == WM_VIEWER_CHROME_HIT_CLOSE) {
                (void)wm_viewer_send_close(b->core, slot->viewer_win_id);
                break;
            }
            if (bit == (1u << 0) && hit == WM_VIEWER_CHROME_HIT_TITLEBAR) {
                int gx = 0, gy = 0, wx = 0, wy = 0;
                (void)SDL_GetGlobalMouseState(&gx, &gy);
                SDL_GetWindowPosition(slot->window, &wx, &wy);
                slot->dragging = true;
                slot->drag_dx = gx - wx;
                slot->drag_dy = gy - wy;
                (void)SDL_CaptureMouse(SDL_TRUE);
                break;
            }
            if (bit == (1u << 0) && hit == WM_VIEWER_CHROME_HIT_RESIZE_BR) {
                int gx = 0, gy = 0, ww = 0, wh = 0;
                (void)SDL_GetGlobalMouseState(&gx, &gy);
                SDL_GetWindowSize(slot->window, &ww, &wh);
                slot->resizing = true;
                slot->resize_start_w = ww;
                slot->resize_start_h = wh;
                slot->resize_start_gx = gx;
                slot->resize_start_gy = gy;
                (void)SDL_CaptureMouse(SDL_TRUE);
                break;
            }
            if (hit != WM_VIEWER_CHROME_HIT_CLIENT) {
                break;
            }
            slot->buttons |= bit;
            int32_t cx = 0, cy = 0;
            wm_viewer_chrome_to_content(&layout, ev->button.x, ev->button.y, &cx, &cy);
            wm_evt_pointer_t pev;
            memset(&pev, 0, sizeof(pev));
            pev.x = cx;
            pev.y = cy;
            pev.kind = WM_POINTER_BUTTON;
            pev.changed_buttons = bit;
            send_pointer_event(b, slot, &pev);
            break;
        }

        /* Button up */
        if (bit == (1u << 0) && slot->dragging) {
            end_pointer_drag(slot);
            break;
        }
        if (bit == (1u << 0) && slot->resizing) {
            end_pointer_drag(slot);
            break;
        }
        if ((slot->buttons & bit) == 0u) {
            break;
        }
        slot->buttons &= (uint8_t)~bit;
        wm_viewer_chrome_layout_t layout;
        slot_layout(slot, &layout);
        int32_t cx = 0, cy = 0;
        wm_viewer_chrome_to_content(&layout, ev->button.x, ev->button.y, &cx, &cy);
        wm_evt_pointer_t pev;
        memset(&pev, 0, sizeof(pev));
        pev.x = cx;
        pev.y = cy;
        pev.kind = WM_POINTER_BUTTON;
        pev.changed_buttons = bit;
        send_pointer_event(b, slot, &pev);
        break;
    }

    case SDL_MOUSEWHEEL: {
        sdl_win_slot_t *slot = find_by_sdl_id(b, ev->wheel.windowID);
        if (!slot) break;
        int dy = ev->wheel.y;
        if (dy > 127) dy = 127;
        if (dy < -128) dy = -128;
        wm_evt_pointer_t pev;
        memset(&pev, 0, sizeof(pev));
        pev.kind = WM_POINTER_WHEEL;
        pev.wheel = (int8_t)dy;
        send_pointer_event(b, slot, &pev);
        break;
    }

    case SDL_WINDOWEVENT: {
        sdl_win_slot_t *slot = find_by_sdl_id(b, ev->window.windowID);
        if (!slot) break;
        switch (ev->window.event) {
        case SDL_WINDOWEVENT_CLOSE:
            (void)wm_viewer_send_close(b->core, slot->viewer_win_id);
            break;
        case SDL_WINDOWEVENT_FOCUS_GAINED:
            slot->focused = true;
            slot->chrome_dirty = true;
            slot->redraw = true;
            (void)wm_viewer_send_focus(b->core, slot->viewer_win_id, true);
            break;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            slot->focused = false;
            slot->chrome_dirty = true;
            slot->redraw = true;
            (void)wm_viewer_send_focus(b->core, slot->viewer_win_id, false);
            break;
        case SDL_WINDOWEVENT_SIZE_CHANGED:
            if (ev->window.data1 > 0 && ev->window.data2 > 0) {
                apply_outer_size(b, slot, (uint32_t)ev->window.data1,
                                 (uint32_t)ev->window.data2, true);
            }
            break;
        case SDL_WINDOWEVENT_LEAVE:
            slot->last_hit = WM_VIEWER_CHROME_HIT_NONE;
            if (!slot->dragging && !slot->resizing) {
                SDL_Window *mf = SDL_GetMouseFocus();
                if (!mf || mf == slot->window) {
                    apply_sdl_cursor(b, WM_CURSOR_ARROW);
                }
            }
            break;
        case SDL_WINDOWEVENT_EXPOSED:
        case SDL_WINDOWEVENT_SHOWN:
            slot->redraw = true;
            break;
        default:
            break;
        }
        break;
    }

    case SDL_CLIPBOARDUPDATE: {
        if (b->suppress_clip_echo) {
            b->suppress_clip_echo = false;
            break;
        }
        char *text = SDL_GetClipboardText();
        if (text) {
            size_t len = strlen(text);
            if (len > WM_CLIPBOARD_MAX_BYTES) len = WM_CLIPBOARD_MAX_BYTES;
            (void)wm_viewer_set_clipboard(b->core, text, len);
            SDL_free(text);
        }
        break;
    }

    default:
        break;
    }
}

int wm_viewer_run_sdl(const wm_viewer_run_opts_t *opts)
{
#if defined(__linux__)
    /* SDL2 Wayland cannot move a borderless xdg_toplevel from client code
     * (SDL_SetWindowPosition is a no-op), so titlebar dragging requires the
     * X11/XWayland backend when DISPLAY is available.  An explicit
     * SDL_VIDEODRIVER always wins. */
    if (!SDL_getenv("SDL_VIDEODRIVER") && SDL_getenv("DISPLAY") &&
        SDL_getenv("WAYLAND_DISPLAY")) {
        (void)SDL_SetHint(SDL_HINT_VIDEODRIVER, "x11");
    }
#endif
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "wm-viewer: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    fprintf(stderr, "wm-viewer: SDL video driver=%s\n",
            SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");

    sdl_backend_t backend;
    memset(&backend, 0, sizeof(backend));
    backend.dump_ppm_dir = opts->dump_ppm_dir;
    backend.max_frames = opts->max_frames;
    backend.scale_pct = opts->scale_pct ? opts->scale_pct : 100u;
    backend.theme_seed = (opts->theme_seed < GFX_SEED_COUNT)
                             ? (gfx_seed_t)opts->theme_seed : GFX_SEED_SAGE;
    backend.dark_mode = opts->dark_mode;
    backend.focus_ring_dp = opts->focus_ring_dp;

    wm_viewer_callbacks_t cbs = {
        .on_surface_created   = cb_surface_created,
        .on_surface_destroyed = cb_surface_destroyed,
        .on_surface_title     = cb_surface_title,
        .on_surface_commit    = cb_surface_commit,
        .on_clipboard_set     = cb_clipboard_set,
        .on_surface_cursor    = cb_surface_cursor,
    };

    backend.core = wm_viewer_core_create(opts->screen_w, opts->screen_h, &cbs, &backend);
    if (!backend.core) {
        fprintf(stderr, "wm-viewer: failed to allocate core\n");
        SDL_Quit();
        return 1;
    }

    if (wm_viewer_core_listen_tcp(backend.core, opts->bind_ip, opts->port) != 0) {
        perror("wm-viewer: listen_tcp");
        wm_viewer_core_destroy(backend.core);
        SDL_Quit();
        return 1;
    }

    fprintf(stderr, "wm-viewer: listening on %s:%u (SDL2 mode)\n",
            opts->bind_ip ? opts->bind_ip : "127.0.0.1",
            (unsigned)wm_viewer_core_get_port(backend.core));

    while (!backend.quit && !g_stop) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            handle_sdl_event(&backend, &ev);
        }
        if (backend.quit || g_stop) break;
        if (wm_viewer_core_poll_once(backend.core, 8) < 0) {
            break;
        }
        for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
            if (backend.wins[i].in_use && backend.wins[i].redraw) {
                render_slot(&backend.wins[i]);
            }
        }
    }

    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        destroy_sdl_slot(&backend.wins[i]);
    }
    destroy_sdl_cursors(&backend);
    wm_viewer_core_destroy(backend.core);
    SDL_Quit();
    return 0;
}

#else /* WM_VIEWER_HEADLESS_ONLY */

int wm_viewer_run_sdl(const wm_viewer_run_opts_t *opts)
{
    (void)opts;
    fprintf(stderr, "wm-viewer: built without SDL2 (WM_VIEWER_HEADLESS_ONLY); pass --headless\n");
    return 1;
}

#endif /* WM_VIEWER_HEADLESS_ONLY */
