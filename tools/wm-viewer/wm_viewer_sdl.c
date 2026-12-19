#include "wm_viewer_core.h"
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

typedef struct sdl_win_slot {
    bool          in_use;
    uint32_t      viewer_win_id;
    uint32_t      sdl_win_id;
    SDL_Window   *window;
    SDL_Renderer *renderer;
    SDL_Texture  *texture;
    uint32_t      tex_w;
    uint32_t      tex_h;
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

    Uint32 sdl_flags = SDL_WINDOW_SHOWN;
    if (flags & WM_SURFACE_FLAG_RESIZABLE) sdl_flags |= SDL_WINDOW_RESIZABLE;
    if (!(flags & WM_SURFACE_FLAG_DECORATED)) sdl_flags |= SDL_WINDOW_BORDERLESS;

    const char *win_title = (title && title[0] != '\0') ? title : "OS01 Remote Window";
    SDL_Window *win = SDL_CreateWindow(win_title,
                                       SDL_WINDOWPOS_CENTERED,
                                       SDL_WINDOWPOS_CENTERED,
                                       (int)width, (int)height,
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
    if (slot && slot->window && title) {
        SDL_SetWindowTitle(slot->window, title);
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

    SDL_RenderClear(slot->renderer);
    SDL_RenderCopy(slot->renderer, slot->texture, NULL, NULL);
    SDL_RenderPresent(slot->renderer);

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
        wm_evt_pointer_t pev;
        memset(&pev, 0, sizeof(pev));
        pev.x = ev->motion.x;
        pev.y = ev->motion.y;
        pev.kind = WM_POINTER_MOTION;
        pev.buttons = slot->buttons;
        pev.serial = ++slot->pointer_serial;
        (void)wm_viewer_send_pointer(b->core, slot->viewer_win_id, &pev);
        break;
    }

    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        sdl_win_slot_t *slot = find_by_sdl_id(b, ev->button.windowID);
        if (!slot) break;
        uint8_t bit = sdl_button_bit(ev->button.button);
        if (bit == 0) break;
        if (ev->type == SDL_MOUSEBUTTONDOWN) slot->buttons |= bit;
        else                                 slot->buttons &= (uint8_t)~bit;
        wm_evt_pointer_t pev;
        memset(&pev, 0, sizeof(pev));
        pev.x = ev->button.x;
        pev.y = ev->button.y;
        pev.kind = WM_POINTER_BUTTON;
        pev.buttons = slot->buttons;
        pev.changed_buttons = bit;
        pev.serial = ++slot->pointer_serial;
        (void)wm_viewer_send_pointer(b->core, slot->viewer_win_id, &pev);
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
        pev.buttons = slot->buttons;
        pev.wheel = (int8_t)dy;
        pev.serial = ++slot->pointer_serial;
        (void)wm_viewer_send_pointer(b->core, slot->viewer_win_id, &pev);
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
            (void)wm_viewer_send_focus(b->core, slot->viewer_win_id, true);
            break;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            (void)wm_viewer_send_focus(b->core, slot->viewer_win_id, false);
            break;
        case SDL_WINDOWEVENT_SIZE_CHANGED:
            if (ev->window.data1 > 0 && ev->window.data2 > 0) {
                (void)wm_viewer_send_configure(b->core, slot->viewer_win_id,
                                               (uint32_t)ev->window.data1,
                                               (uint32_t)ev->window.data2,
                                               WM_STATE_ACTIVATED | WM_STATE_RESIZING,
                                               NULL);
            }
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
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "wm-viewer: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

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
