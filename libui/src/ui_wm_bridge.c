/* libui/src/ui_wm_bridge.c — Event-driven libwm bridge (poll + double-buffer dirty union).
 *
 * Zero 60fps busy-spin, zero /dev/fb direct draw, hard 16 MiB surface budget,
 * automatic WM_EVT_THEME_CHANGED & WM_EVT_OUTPUT_SCALE synchronization, and
 * double-buffer dirty union (curr_dirty U prev_frame_dirty) preserving
 * prev_frame_dirty across idle frames and resetting on resize.
 */
#include <ui/wm_bridge.h>

#include <errno.h>
#include <gfx_m3.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <wm/wm.h>

struct ui_wm_app {
    wm_client_t      *client;
    wm_surface_t     *surface;
    ui_ctx_t         *ctx;

    uint32_t          width;
    uint32_t          height;
    uint32_t          scale_pct;
    wm_cursor_shape_t last_cursor;
    bool              cursor_synced;
    bool              running;
    bool              needs_frame;
    bool              first_presented;

    /* Double-buffer previous-frame dirty rects (retained across idle frames) */
    ui_rect_t         prev_dirty[UI_MAX_DIRTY_RECTS];
    uint32_t          prev_dirty_count;

    int               extra_fd;
    ui_wm_extra_fd_fn extra_fd_cb;
    void             *extra_fd_user;
    ui_wm_close_fn    on_close_cb;
    void             *on_close_user;
};

bool ui_wm_app_surface_budget_ok(uint32_t width, uint32_t height)
{
    if (width == 0u || height == 0u) return false;
    uint64_t bytes = (uint64_t)width * (uint64_t)height * 4u * 2u;
    return bytes <= (uint64_t)UI_SURFACE_BUDGET_BYTES;
}

static void reset_prev_dirty_full(ui_wm_app_t *app)
{
    if (!app) return;
    if (app->width > 0u && app->height > 0u) {
        app->prev_dirty[0] = (ui_rect_t){ 0, 0, (int32_t)app->width, (int32_t)app->height };
        app->prev_dirty_count = 1u;
    } else {
        app->prev_dirty_count = 0u;
    }
}

/* ── libwm Event Callbacks ───────────────────────────────────────── */

static void on_wm_configure(wm_surface_t *surface,
                            const wm_evt_configure_t *ev,
                            void *user_data)
{
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !ev) return;

    (void)wm_surface_ack_configure(surface, ev->serial);

    if (ev->width > 0u && ev->height > 0u &&
        (ev->width != app->width || ev->height != app->height) &&
        ui_wm_app_surface_budget_ok(ev->width, ev->height)) {
        if (wm_surface_resize(surface, ev->width, ev->height) == 0) {
            app->width = ev->width;
            app->height = ev->height;
            ui_input_event_t uev;
            memset(&uev, 0, sizeof(uev));
            uev.kind = UI_INPUT_RESIZE;
            uev.width = (int32_t)ev->width;
            uev.height = (int32_t)ev->height;
            ui_push_input(app->ctx, &uev);
            reset_prev_dirty_full(app);
            app->needs_frame = true;
        }
    }
}

static void on_wm_pointer(wm_surface_t *surface,
                          const wm_evt_pointer_t *ev,
                          void *user_data)
{
    (void)surface;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !ev) return;

    ui_input_event_t uev;
    memset(&uev, 0, sizeof(uev));
    uev.x = ev->x;
    uev.y = ev->y;
    uev.buttons = ev->buttons;
    uev.changed_buttons = ev->changed_buttons;
    uev.wheel = (int32_t)ev->wheel;

    switch ((wm_pointer_kind_t)ev->kind) {
    case WM_POINTER_ENTER:
    case WM_POINTER_MOTION:
        uev.kind = UI_INPUT_POINTER_MOVE;
        break;
    case WM_POINTER_LEAVE:
        uev.kind = UI_INPUT_POINTER_MOVE;
        uev.x = -1;
        uev.y = -1;
        app->last_cursor = WM_CURSOR_ARROW;
        app->cursor_synced = (app->surface &&
                              wm_surface_set_cursor(app->surface, WM_CURSOR_ARROW) == 0);
        break;
    case WM_POINTER_BUTTON:
        uev.kind = UI_INPUT_POINTER_BUTTON;
        break;
    case WM_POINTER_WHEEL:
        uev.kind = UI_INPUT_POINTER_WHEEL;
        break;
    default:
        return;
    }

    ui_push_input(app->ctx, &uev);
    app->needs_frame = true;
}

static void on_wm_key(wm_surface_t *surface,
                      const wm_evt_key_t *ev,
                      void *user_data)
{
    (void)surface;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !ev) return;

    ui_input_event_t uev;
    memset(&uev, 0, sizeof(uev));
    uev.kind = UI_INPUT_KEY;
    uev.key = ev->physical_key;
    uev.modifiers = ev->modifiers;
    uev.codepoint = ev->codepoint;
    uev.action = ev->action;
    ui_push_input(app->ctx, &uev);
    app->needs_frame = true;
}

static void on_wm_focus(wm_surface_t *surface,
                        const wm_evt_focus_t *ev,
                        void *user_data)
{
    (void)surface;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !ev) return;

    ui_input_event_t uev;
    memset(&uev, 0, sizeof(uev));
    uev.kind = UI_INPUT_FOCUS;
    uev.focused = (ev->focused != 0u);
    ui_push_input(app->ctx, &uev);
    app->needs_frame = true;
}

static void on_wm_close(wm_surface_t *surface, void *user_data)
{
    (void)surface;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app) return;

    if (app->on_close_cb) {
        if (app->on_close_cb(app, app->on_close_user)) {
            app->running = false;
        }
    } else {
        app->running = false;
    }
}

static void on_wm_disconnect(wm_client_t *client, int err, void *user_data)
{
    (void)client;
    (void)err;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app) return;
    app->running = false;
}

static void on_wm_output_scale(wm_client_t *client,
                               const wm_evt_output_scale_t *ev,
                               void *user_data)
{
    (void)client;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !ev) return;

    uint32_t s = ui_clamp_scale_pct(ev->scale_pct);
    if (s != app->scale_pct) {
        app->scale_pct = s;
        if (app->surface) {
            (void)wm_surface_set_buffer_scale(app->surface, s);
        }
        ui_input_event_t uev;
        memset(&uev, 0, sizeof(uev));
        uev.kind = UI_INPUT_SCALE;
        uev.scale_pct = s;
        ui_push_input(app->ctx, &uev);
        reset_prev_dirty_full(app);
        app->needs_frame = true;
    }
}

static void on_wm_theme_changed(wm_client_t *client,
                                const wm_evt_theme_changed_t *ev,
                                void *user_data)
{
    (void)client;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !ev) return;

    ui_seed_t seed = (ev->theme_seed < (uint32_t)UI_SEED_COUNT)
        ? (ui_seed_t)ev->theme_seed
        : UI_SEED_SAGE;
    bool dark = (ev->dark_mode != 0u);

    ui_input_event_t uev;
    memset(&uev, 0, sizeof(uev));
    uev.kind = UI_INPUT_THEME;
    uev.theme_seed = seed;
    uev.theme_dark = dark;
    ui_push_input(app->ctx, &uev);

    if (ev->scale_pct > 0u) {
        uint32_t s = ui_clamp_scale_pct(ev->scale_pct);
        if (s != app->scale_pct) {
            app->scale_pct = s;
            ui_set_scale_pct(app->ctx, s);
        }
    }

    reset_prev_dirty_full(app);
    app->needs_frame = true;
}

static void on_wm_clipboard_data(wm_client_t *client,
                                 const wm_evt_clipboard_data_t *ev,
                                 const uint8_t *data,
                                 void *user_data)
{
    (void)client;
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !app->ctx || !ev || !data || ev->byte_len == 0u) return;
    if (ev->mime_type != WM_CLIP_MIME_TEXT_UTF8) return;

    ui_input_event_t uev;
    memset(&uev, 0, sizeof(uev));
    uev.kind = UI_INPUT_CLIPBOARD;
    uev.clip_utf8 = (const char *)data;
    uev.clip_len = ev->byte_len;
    ui_push_input(app->ctx, &uev);
    app->needs_frame = true;
}

static void bridge_clip_set_text(const char *utf8, size_t len, void *user_data)
{
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !app->client || !utf8 || len == 0u) return;
    (void)wm_clipboard_set_text(app->client, utf8, len);
}

static void bridge_clip_request_paste(void *user_data)
{
    ui_wm_app_t *app = (ui_wm_app_t *)user_data;
    if (!app || !app->client) return;
    (void)wm_clipboard_request(app->client, NULL);
}

/* ── Lifecycle ───────────────────────────────────────────────────── */

ui_wm_app_t *ui_wm_app_create(const ui_wm_app_config_t *cfg)
{
    if (!cfg) {
        errno = EINVAL;
        return NULL;
    }
    if (!ui_wm_app_surface_budget_ok(cfg->width, cfg->height)) {
        errno = ENOMEM;
        return NULL;
    }

    ui_wm_app_t *app = (ui_wm_app_t *)calloc(1, sizeof(ui_wm_app_t));
    if (!app) return NULL;

    app->width = cfg->width;
    app->height = cfg->height;
    app->scale_pct = 100u;
    app->running = true;
    app->needs_frame = true;
    app->extra_fd = cfg->extra_fd;
    app->extra_fd_cb = cfg->extra_fd_cb;
    app->extra_fd_user = cfg->extra_fd_user;
    app->on_close_cb = cfg->on_close_cb;
    app->on_close_user = cfg->on_close_user;

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_configure = on_wm_configure;
    cbs.on_pointer = on_wm_pointer;
    cbs.on_key = on_wm_key;
    cbs.on_focus = on_wm_focus;
    cbs.on_close = on_wm_close;
    cbs.on_disconnect = on_wm_disconnect;
    cbs.on_output_scale = on_wm_output_scale;
    cbs.on_theme_changed = on_wm_theme_changed;
    cbs.on_clipboard_data = on_wm_clipboard_data;

    app->client = wm_connect(cfg->socket_path, &cbs, app);
    if (!app->client) {
        free(app);
        return NULL;
    }

    wm_screen_info_t info;
    if (wm_client_get_screen_info(app->client, &info) == 0 && info.scale_pct > 0u) {
        app->scale_pct = ui_clamp_scale_pct(info.scale_pct);
    }

    app->surface = wm_surface_create(app->client,
                                     cfg->width,
                                     cfg->height,
                                     cfg->flags,
                                     cfg->title ? cfg->title : "OS01 App");
    if (!app->surface) {
        wm_disconnect(app->client);
        free(app);
        return NULL;
    }

    ui_config_t ucfg;
    memset(&ucfg, 0, sizeof(ucfg));
    ucfg.viewport_w = (int32_t)cfg->width;
    ucfg.viewport_h = (int32_t)cfg->height;
    ucfg.scale_pct = app->scale_pct;
    ucfg.arena_bytes = cfg->arena_bytes;
    ucfg.state_cap = cfg->state_cap;
    ucfg.theme_seed = UI_SEED_SAGE;
    ucfg.theme_dark = false;

    app->ctx = ui_ctx_create(&ucfg);
    if (!app->ctx) {
        wm_surface_destroy(app->surface);
        wm_disconnect(app->client);
        free(app);
        return NULL;
    }

    ui_clipboard_hooks_t chooks;
    memset(&chooks, 0, sizeof(chooks));
    chooks.set_text = bridge_clip_set_text;
    chooks.request_paste = bridge_clip_request_paste;
    chooks.user_data = app;
    ui_set_clipboard_hooks(app->ctx, &chooks);

    reset_prev_dirty_full(app);
    return app;
}

void ui_wm_app_destroy(ui_wm_app_t *app)
{
    if (!app) return;
    if (app->ctx) ui_ctx_destroy(app->ctx);
    if (app->surface) wm_surface_destroy(app->surface);
    if (app->client) wm_disconnect(app->client);
    free(app);
}

/* ── Double-Buffer Present Helper ────────────────────────────────── */

static wm_cursor_shape_t map_ui_cursor_to_wm(ui_cursor_shape_t shape)
{
    switch (shape) {
    case UI_CURSOR_TEXT:        return WM_CURSOR_TEXT;
    case UI_CURSOR_POINTER:     return WM_CURSOR_POINTER;
    case UI_CURSOR_RESIZE_NWSE: return WM_CURSOR_RESIZE_NWSE;
    case UI_CURSOR_RESIZE_NESW: return WM_CURSOR_RESIZE_NESW;
    case UI_CURSOR_RESIZE_EW:   return WM_CURSOR_RESIZE_EW;
    case UI_CURSOR_RESIZE_NS:   return WM_CURSOR_RESIZE_NS;
    case UI_CURSOR_MOVE:        return WM_CURSOR_MOVE;
    case UI_CURSOR_NOT_ALLOWED: return WM_CURSOR_NOT_ALLOWED;
    case UI_CURSOR_ARROW:
    default:                    return WM_CURSOR_ARROW;
    }
}

static void present_frame(ui_wm_app_t *app, ui_build_fn build_cb, void *user_data)
{
    if (!app || !app->ctx || !app->surface || !build_cb) return;

    ui_begin_frame(app->ctx);
    build_cb(app->ctx, user_data);
    (void)ui_end_frame(app->ctx);

    wm_cursor_shape_t want_cursor = map_ui_cursor_to_wm(ui_get_cursor(app->ctx));
    if (!app->cursor_synced || want_cursor != app->last_cursor) {
        (void)wm_surface_set_cursor(app->surface, want_cursor);
        app->last_cursor = want_cursor;
        app->cursor_synced = true;
    }

    uint32_t curr_count = 0u;
    const ui_rect_t *curr = ui_dirty_rects(app->ctx, &curr_count);

    /* Idle frame: skip acquire/render/commit, and RETAIN prev_dirty intact */
    if (curr_count == 0u && app->first_presented) {
        app->needs_frame = false;
        return;
    }

    wm_buffer_t buf;
    if (wm_surface_acquire_buffer(app->surface, &buf) != 0) {
        /* Both slots busy: keep needs_frame = true to retry on next WM event */
        return;
    }

    gfx_surface_t surf;
    gfx_surface_init(&surf, buf.pixels, (int)buf.width, (int)buf.height, (int)(buf.stride / 4u));

    /* Rasterize curr_dirty U prev_frame_dirty into the back buffer */
    ui_rect_t render_list[UI_MAX_DIRTY_RECTS * 2u];
    uint32_t render_count = 0u;
    for (uint32_t i = 0; i < app->prev_dirty_count && render_count < UI_MAX_DIRTY_RECTS * 2u; i++) {
        render_list[render_count++] = app->prev_dirty[i];
    }
    for (uint32_t i = 0; i < curr_count && render_count < UI_MAX_DIRTY_RECTS * 2u; i++) {
        render_list[render_count++] = curr[i];
    }

    if (render_count > 0u) {
        ui_render_rects(app->ctx, &surf, render_list, render_count);
    }

    /* Submit minimal curr_dirty damage to compositor */
    if (curr_count > 0u) {
        wm_rect_t dmg[UI_MAX_DIRTY_RECTS];
        uint32_t dmg_count = 0u;
        for (uint32_t i = 0; i < curr_count && dmg_count < UI_MAX_DIRTY_RECTS; i++) {
            if (curr[i].w <= 0 || curr[i].h <= 0) continue;
            dmg[dmg_count].x = (uint32_t)(curr[i].x < 0 ? 0 : curr[i].x);
            dmg[dmg_count].y = (uint32_t)(curr[i].y < 0 ? 0 : curr[i].y);
            dmg[dmg_count].w = (uint32_t)curr[i].w;
            dmg[dmg_count].h = (uint32_t)curr[i].h;
            dmg_count++;
        }
        if (dmg_count > 0u) {
            (void)wm_surface_damage(app->surface, dmg, dmg_count);
        }
    }

    if (wm_surface_commit(app->surface, &buf) == 0) {
        app->first_presented = true;
        app->needs_frame = false;
        /* Update prev_dirty = curr_dirty */
        app->prev_dirty_count = (curr_count <= UI_MAX_DIRTY_RECTS) ? curr_count : UI_MAX_DIRTY_RECTS;
        for (uint32_t i = 0; i < app->prev_dirty_count; i++) {
            app->prev_dirty[i] = curr[i];
        }
    }
}

/* ── Event-Driven poll() Loop ────────────────────────────────────── */

int ui_wm_app_step_once(ui_wm_app_t *app,
                        int timeout_ms,
                        ui_build_fn build_cb,
                        void *user_data)
{
    if (!app || !app->client) return -1;
    if (!app->running || !wm_client_is_connected(app->client)) return 0;

    if (app->needs_frame) {
        present_frame(app, build_cb, user_data);
    }

    if (wm_client_has_pending_tx(app->client)) {
        if (wm_client_flush(app->client) < 0 && errno != EAGAIN) {
            app->running = false;
            return -1;
        }
    }

    struct pollfd pfds[2];
    nfds_t nfds = 0u;

    int wm_fd = wm_client_get_fd(app->client);
    if (wm_fd < 0) {
        app->running = false;
        return -1;
    }

    pfds[nfds].fd = wm_fd;
    pfds[nfds].events = POLLIN | (wm_client_has_pending_tx(app->client) ? POLLOUT : 0);
    pfds[nfds].revents = 0;
    nfds++;

    int extra_idx = -1;
    if (app->extra_fd >= 0) {
        extra_idx = (int)nfds;
        pfds[nfds].fd = app->extra_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;
    }

    int pr = poll(pfds, nfds, timeout_ms);
    if (pr < 0) {
        if (errno == EINTR) return app->running ? 1 : 0;
        return -1;
    }

    if (pr > 0) {
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            app->running = false;
            return 0;
        }
        if ((pfds[0].revents & POLLOUT) != 0) {
            (void)wm_client_flush(app->client);
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            if (wm_client_dispatch(app->client) < 0 && errno != EAGAIN) {
                app->running = false;
                return -1;
            }
        }
        if (extra_idx >= 0 && pfds[extra_idx].revents != 0 && app->extra_fd_cb) {
            app->extra_fd_cb(app, app->extra_fd, pfds[extra_idx].revents, app->extra_fd_user);
            app->needs_frame = true;
        }
    }

    if (app->running && app->needs_frame) {
        present_frame(app, build_cb, user_data);
        if (wm_client_has_pending_tx(app->client)) {
            (void)wm_client_flush(app->client);
        }
    }

    return app->running ? 1 : 0;
}

int ui_wm_app_run(ui_wm_app_t *app, ui_build_fn build_cb, void *user_data)
{
    if (!app || !build_cb) return -1;
    while (app->running) {
        int rc = ui_wm_app_step_once(app, -1, build_cb, user_data);
        if (rc < 0) return -1;
        if (rc == 0) break;
    }
    return 0;
}

int ui_wm_app_set_app_id(ui_wm_app_t *app, const char *id)
{
    if (!app || !app->surface) {
        errno = EINVAL;
        return -1;
    }
    return wm_surface_set_app_id(app->surface, id);
}

void ui_wm_app_request_quit(ui_wm_app_t *app)
{
    if (app) app->running = false;
}

void ui_wm_app_mark_dirty(ui_wm_app_t *app)
{
    if (app) app->needs_frame = true;
}

void ui_wm_app_set_extra_fd(ui_wm_app_t *app,
                            int fd,
                            ui_wm_extra_fd_fn cb,
                            void *user_data)
{
    if (!app) return;
    app->extra_fd = fd;
    app->extra_fd_cb = cb;
    app->extra_fd_user = user_data;
}

struct wm_client *ui_wm_app_wm_client(ui_wm_app_t *app)
{
    return app ? (struct wm_client *)app->client : NULL;
}

ui_ctx_t *ui_wm_app_ctx(ui_wm_app_t *app)
{
    return app ? app->ctx : NULL;
}

const ui_color_scheme_t *ui_wm_app_theme(const ui_wm_app_t *app)
{
    return (app && app->ctx) ? ui_get_theme(app->ctx) : ui_theme_palette_get(UI_SEED_SAGE, 0);
}
