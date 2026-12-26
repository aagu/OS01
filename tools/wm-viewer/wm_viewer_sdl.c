#include "wm_viewer_core.h"
#include "wm_viewer_chrome.h"
#include "wm_viewer_font.h"
#include "wm_viewer_keymap.h"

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
} wm_viewer_run_opts_t;

int wm_viewer_run_sdl(const wm_viewer_run_opts_t *opts);
extern volatile sig_atomic_t g_stop;

#ifndef WM_VIEWER_HEADLESS_ONLY

#define WM_VIEWER_TITLE_ACTIVE   0x002B4C7Eu
#define WM_VIEWER_TITLE_INACTIVE 0x002D333Bu
#define WM_VIEWER_BORDER_ACTIVE  0x005294E2u
#define WM_VIEWER_BORDER_INACTIVE 0x00454D59u
#define WM_VIEWER_TITLE_TEXT     0x00F4F6F9u
#define WM_VIEWER_CLOSE_BG       0x00C84B4Bu
#define WM_VIEWER_CLOSE_FG       0x00FFFFFFu
#define WM_VIEWER_GRIP_COLOR     0x008A95A5u

typedef struct sdl_win_slot {
    bool          in_use;
    uint32_t      viewer_win_id;
    uint32_t      sdl_win_id;
    SDL_Window   *window;
    SDL_Renderer *renderer;
    SDL_Texture  *texture;
    SDL_Texture  *titlebar_tex;
    uint32_t      titlebar_w;
    uint32_t      tex_w;
    uint32_t      tex_h;
    uint32_t      flags;
    uint32_t      outer_w;
    uint32_t      outer_h;
    uint32_t      cfg_w;
    uint32_t      cfg_h;
    char          title[WM_TITLE_MAX];
    bool          focused;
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
} sdl_win_slot_t;

typedef struct sdl_backend {
    wm_viewer_core_t *core;
    sdl_win_slot_t    wins[WM_VIEWER_MAX_SURFACES];
    const char       *dump_ppm_dir;
    uint32_t          frame_count;
    uint32_t          max_frames;
    bool              quit;
    bool              suppress_clip_echo;
} sdl_backend_t;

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

static void buffer_fill_rect(uint32_t *dst, uint32_t dst_w, uint32_t dst_h,
                             int32_t x, int32_t y, int32_t w, int32_t h,
                             uint32_t rgb)
{
    uint32_t argb = 0xFF000000u | (rgb & 0x00FFFFFFu);
    for (int32_t py = y; py < y + h; ++py) {
        if (py < 0 || (uint32_t)py >= dst_h) continue;
        for (int32_t px = x; px < x + w; ++px) {
            if (px < 0 || (uint32_t)px >= dst_w) continue;
            dst[(size_t)py * dst_w + (uint32_t)px] = argb;
        }
    }
}

static void buffer_draw_text_lcd(uint32_t *dst, uint32_t dst_w, uint32_t dst_h,
                                 int32_t x, int32_t y, const char *text,
                                 int32_t max_right, uint32_t bg_rgb,
                                 uint32_t fg_rgb)
{
    int32_t bg_r = (int32_t)((bg_rgb >> 16) & 0xFFu);
    int32_t bg_g = (int32_t)((bg_rgb >> 8) & 0xFFu);
    int32_t bg_b = (int32_t)(bg_rgb & 0xFFu);
    int32_t fg_r = (int32_t)((fg_rgb >> 16) & 0xFFu);
    int32_t fg_g = (int32_t)((fg_rgb >> 8) & 0xFFu);
    int32_t fg_b = (int32_t)(fg_rgb & 0xFFu);

    int32_t cx = x;
    const unsigned char *p = (const unsigned char *)text;
    for (; p && *p; ++p) {
        if (cx + WM_VIEWER_FONT_W > max_right) break;
        unsigned char ch = (*p >= 32u && *p < 127u) ? *p : (unsigned char)'?';
        const uint8_t (*glyph)[WM_VIEWER_FONT_W * 3] =
            k_wm_viewer_font_lcd[ch - 32u];
        for (int32_t gy = 0; gy < WM_VIEWER_FONT_H; ++gy) {
            int32_t py = y + gy;
            if (py < 0 || (uint32_t)py >= dst_h) continue;
            for (int32_t gx = 0; gx < WM_VIEWER_FONT_W; ++gx) {
                int32_t px = cx + gx;
                if (px < 0 || (uint32_t)px >= dst_w) continue;
                uint8_t cr = glyph[gy][gx * 3 + 0];
                uint8_t cg = glyph[gy][gx * 3 + 1];
                uint8_t cb = glyph[gy][gx * 3 + 2];
                if ((cr | cg | cb) == 0u) continue;
                int32_t rr = bg_r + ((fg_r - bg_r) * (int32_t)cr) / 255;
                int32_t gg = bg_g + ((fg_g - bg_g) * (int32_t)cg) / 255;
                int32_t bb = bg_b + ((fg_b - bg_b) * (int32_t)cb) / 255;
                dst[(size_t)py * dst_w + (uint32_t)px] =
                    0xFF000000u |
                    ((uint32_t)rr << 16) |
                    ((uint32_t)gg << 8) |
                    (uint32_t)bb;
            }
        }
        cx += WM_VIEWER_FONT_W;
    }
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
    wm_viewer_chrome_layout_for_outer(slot->outer_w, slot->outer_h,
                                      slot->flags, layout);
}

static bool ensure_titlebar_texture(sdl_win_slot_t *slot,
                                    const wm_viewer_chrome_layout_t *layout)
{
    if (!slot || !slot->renderer || !layout || !layout->decorated) return false;
    uint32_t w = slot->outer_w;
    uint32_t h = WM_VIEWER_CHROME_TITLE_H;
    if (w == 0u) return false;
    if (slot->titlebar_tex && slot->titlebar_w == w && !slot->chrome_dirty) {
        return true;
    }

    size_t count = (size_t)w * (size_t)h;
    uint32_t *pixels = (uint32_t *)malloc(count * sizeof(uint32_t));
    if (!pixels) return false;

    uint32_t title_col = slot->focused ? WM_VIEWER_TITLE_ACTIVE
                                       : WM_VIEWER_TITLE_INACTIVE;
    buffer_fill_rect(pixels, w, h, 0, 0, (int32_t)w, (int32_t)h, title_col);

    wm_viewer_chrome_rect_t cb = layout->close_btn;
    buffer_fill_rect(pixels, w, h, cb.x, cb.y, cb.w, cb.h, WM_VIEWER_CLOSE_BG);
    buffer_draw_text_lcd(pixels, w, h,
                         cb.x + (cb.w - WM_VIEWER_FONT_W) / 2,
                         cb.y + (cb.h - WM_VIEWER_FONT_H) / 2,
                         "X", cb.x + cb.w,
                         WM_VIEWER_CLOSE_BG, WM_VIEWER_CLOSE_FG);

    const char *title = (slot->title[0] != '\0')
                            ? slot->title : "OS01 Remote Window";
    buffer_draw_text_lcd(pixels, w, h, 8,
                         ((int32_t)WM_VIEWER_CHROME_TITLE_H - WM_VIEWER_FONT_H) / 2,
                         title, cb.x - 6,
                         title_col, WM_VIEWER_TITLE_TEXT);

    if (!slot->titlebar_tex || slot->titlebar_w != w) {
        if (slot->titlebar_tex) SDL_DestroyTexture(slot->titlebar_tex);
        slot->titlebar_tex = SDL_CreateTexture(slot->renderer,
                                               SDL_PIXELFORMAT_ARGB8888,
                                               SDL_TEXTUREACCESS_STREAMING,
                                               (int)w, (int)h);
        slot->titlebar_w = w;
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

    SDL_Renderer *ren = slot->renderer;
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);

    if (slot->texture && layout.content.w > 0 && layout.content.h > 0) {
        SDL_Rect dst = {
            layout.content.x, layout.content.y,
            layout.content.w, layout.content.h
        };
        SDL_RenderCopy(ren, slot->texture, NULL, &dst);
    }

    if (layout.decorated) {
        uint32_t border_col = slot->focused ? WM_VIEWER_BORDER_ACTIVE
                                            : WM_VIEWER_BORDER_INACTIVE;
        if (ensure_titlebar_texture(slot, &layout)) {
            SDL_Rect dst = { 0, 0, (int)slot->outer_w,
                             (int)WM_VIEWER_CHROME_TITLE_H };
            SDL_RenderCopy(ren, slot->titlebar_tex, NULL, &dst);
        }

        int32_t body_y = (int32_t)WM_VIEWER_CHROME_TITLE_H;
        int32_t body_h = (int32_t)slot->outer_h - body_y;
        fill_rect(ren, 0, body_y, (int32_t)WM_VIEWER_CHROME_BORDER, body_h,
                  border_col);
        fill_rect(ren, (int32_t)slot->outer_w - (int32_t)WM_VIEWER_CHROME_BORDER,
                  body_y, (int32_t)WM_VIEWER_CHROME_BORDER, body_h, border_col);
        fill_rect(ren, 0,
                  (int32_t)slot->outer_h - (int32_t)WM_VIEWER_CHROME_BORDER,
                  (int32_t)slot->outer_w, (int32_t)WM_VIEWER_CHROME_BORDER,
                  border_col);
        /* Outer 1px outline matching wm_render.c gfx_rect(). */
        fill_rect(ren, 0, 0, (int32_t)slot->outer_w, 1, border_col);
        fill_rect(ren, 0, (int32_t)slot->outer_h - 1, (int32_t)slot->outer_w, 1,
                  border_col);
        fill_rect(ren, 0, 0, 1, (int32_t)slot->outer_h, border_col);
        fill_rect(ren, (int32_t)slot->outer_w - 1, 0, 1,
                  (int32_t)slot->outer_h, border_col);

        if (layout.resize_grip.w > 0 && layout.resize_grip.h > 0) {
            wm_viewer_chrome_rect_t rg = layout.resize_grip;
            fill_rect(ren, rg.x + 4, rg.y + rg.h - 4, 6, 2,
                      WM_VIEWER_GRIP_COLOR);
            fill_rect(ren, rg.x + rg.w - 4, rg.y + 4, 2, 6,
                      WM_VIEWER_GRIP_COLOR);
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
    wm_viewer_chrome_layout_for_content(width, height, flags, &layout);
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
                min_w = WM_VIEWER_CHROME_MIN_CONTENT_W + 2 * WM_VIEWER_CHROME_BORDER;
                min_h = WM_VIEWER_CHROME_MIN_CONTENT_H +
                        WM_VIEWER_CHROME_TITLE_H + WM_VIEWER_CHROME_BORDER;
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

    wm_viewer_callbacks_t cbs = {
        .on_surface_created   = cb_surface_created,
        .on_surface_destroyed = cb_surface_destroyed,
        .on_surface_title     = cb_surface_title,
        .on_surface_commit    = cb_surface_commit,
        .on_clipboard_set     = cb_clipboard_set,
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
