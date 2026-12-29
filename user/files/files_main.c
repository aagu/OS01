/*
 * user/files/files_main.c — Standalone /bin/files WM client (GUI-6F)
 */
#include "files_cli.h"
#include "files_fs.h"
#include "files_layout.h"
#include "files_model.h"
#include "files_render.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <gui/gui_m3_widgets.h>
#include <gui/gui_resource.h>
#include <wm/wm.h>

static volatile int g_quit = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_quit = 1;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

typedef struct files_app {
    files_cli_config_t cfg;
    gui_m3_theme_t     theme;
    files_model_t      model;
    files_layout_t     layout;

    wm_client_t       *client;
    wm_surface_t      *surface;
    uint32_t           surf_w;
    uint32_t           surf_h;
    bool               running;
    bool               probe_written;

    int32_t            last_click_row;
    uint64_t           last_click_ms;
} files_app_t;

static void write_probe(files_app_t *app)
{
    if (!app->cfg.probe_path || app->cfg.probe_path[0] == '\0') {
        return;
    }
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", app->cfg.probe_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        return;
    }
    FILE *fp = fopen(tmp, "w");
    if (!fp) {
        return;
    }
    fprintf(fp,
            "ready=1\n"
            "width=%u\n"
            "height=%u\n"
            "scale=%u\n"
            "seed=%s\n"
            "dark=%d\n"
            "cwd=%s\n"
            "entries=%zu\n",
            (unsigned)app->surf_w,
            (unsigned)app->surf_h,
            (unsigned)app->theme.scale_pct,
            files_cli_seed_name(app->theme.seed),
            app->theme.dark_mode,
            app->model.cwd,
            app->model.visible_count);
    fclose(fp);
    (void)rename(tmp, app->cfg.probe_path);
    app->probe_written = true;
}

static void spawn_terminal_in_cwd(files_app_t *app, uint64_t now_ms)
{
    pid_t pid = fork();
    if (pid < 0) {
        files_model_show_snackbar(&app->model, "无法启动终端", now_ms);
        return;
    }
    if (pid > 0) {
        return;
    }
    sigset_t empty;
    sigemptyset(&empty);
    (void)sigprocmask(SIG_SETMASK, &empty, NULL);
    (void)signal(SIGINT, SIG_DFL);
    (void)signal(SIGTERM, SIG_DFL);
    (void)signal(SIGCHLD, SIG_DFL);
    (void)signal(SIGPIPE, SIG_DFL);

    for (int fd = 3; fd < 256; fd++) {
        (void)close(fd);
    }
    if (chdir(app->model.cwd) != 0) {
        _exit(126);
    }

    char scale_buf[16];
    snprintf(scale_buf, sizeof(scale_buf), "%u", (unsigned)app->theme.scale_pct);
    if (app->cfg.socket_path && app->cfg.socket_path[0] != '\0') {
        (void)setenv("WM_SOCKET", app->cfg.socket_path, 1);
    }
    (void)setenv("OS01_SCALE", scale_buf, 1);
    (void)setenv("OS01_THEME_SEED", files_cli_seed_name(app->theme.seed), 1);
    (void)setenv("OS01_THEME_DARK", app->theme.dark_mode ? "1" : "0", 1);

    char *const argv[] = { "/bin/terminal", NULL };
    execv("/bin/terminal", argv);
    _exit(127);
}

static void handle_click(files_app_t *app, int32_t px, int32_t py, uint64_t now_ms)
{
    files_model_t *m = &app->model;
    const files_layout_t *lay = &app->layout;

    /* 1. Modal dialog captures pointer */
    if (m->dialog_kind != FILES_DIALOG_NONE) {
        if (files_rect_hit(lay->dialog_confirm, px, py)) {
            (void)files_model_confirm_dialog(m, now_ms);
        } else if (files_rect_hit(lay->dialog_cancel, px, py)) {
            files_model_close_dialog(m);
        }
        return;
    }

    /* 2. Toolbar */
    if (files_rect_hit(lay->search_bar, px, py)) {
        m->search_focused = true;
        m->dirty = true;
        return;
    }
    if (m->search_focused) {
        m->search_focused = false;
        m->dirty = true;
    }
    if (files_rect_hit(lay->btn_back, px, py)) {
        (void)files_model_go_back(m);
        return;
    }
    if (files_rect_hit(lay->btn_up, px, py)) {
        (void)files_model_go_up(m);
        return;
    }
    if (files_rect_hit(lay->btn_places, px, py)) {
        m->places_drawer_open = !m->places_drawer_open;
        m->dirty = true;
        return;
    }
    if (files_rect_hit(lay->btn_refresh, px, py)) {
        (void)files_model_refresh(m);
        files_model_refresh_mounts(m);
        return;
    }
    if (files_rect_hit(lay->btn_mkdir, px, py)) {
        files_model_open_dialog(m, FILES_DIALOG_MKDIR);
        return;
    }
    if (files_rect_hit(lay->btn_terminal, px, py)) {
        files_model_request_open_terminal(m);
        return;
    }

    /* 3. Status bar actions */
    if (files_rect_hit(lay->btn_copy_path, px, py)) {
        files_model_request_copy_path(m, now_ms);
        return;
    }
    if (files_rect_hit(lay->btn_paste, px, py)) {
        (void)files_model_paste(m, now_ms);
        return;
    }
    if (files_rect_hit(lay->btn_delete, px, py)) {
        files_model_open_dialog(m, FILES_DIALOG_DELETE);
        return;
    }

    /* 4. Sidebar places & mounts */
    if (files_rect_hit(lay->sidebar, px, py)) {
        for (size_t i = 0; i < FILES_PLACES_COUNT; i++) {
            if (files_rect_hit(lay->place_rects[i], px, py)) {
                if (files_model_open_dir(m, g_files_places[i].path, true) != 0) {
                    files_model_show_snackbar(m, "目录不存在", now_ms);
                }
                return;
            }
        }
        for (size_t i = 0; i < lay->mount_rect_count; i++) {
            if (files_rect_hit(lay->unmount_rects[i], px, py)) {
                (void)files_model_unmount(m, i, now_ms);
                return;
            }
            if (files_rect_hit(lay->mount_rects[i], px, py)) {
                if (files_model_open_dir(m, m->mounts[i].mountpoint, true) != 0) {
                    files_model_show_snackbar(m, "无法打开挂载点", now_ms);
                }
                return;
            }
        }
        return;
    }

    /* 5. Preview panel close */
    if (m->preview_open && files_rect_hit(lay->preview_panel, px, py)) {
        if (files_rect_hit(lay->preview_close, px, py)) {
            m->preview_open = false;
            m->dirty = true;
        }
        return;
    }

    /* 6. File list row selection / double-click */
    if (files_rect_hit(lay->list_body, px, py) && lay->row_h > 0) {
        int32_t row = m->scroll_row + (py - lay->list_body.y) / lay->row_h;
        if (row >= 0 && (size_t)row < m->visible_count) {
            bool dbl = (row == app->last_click_row && (now_ms - app->last_click_ms) < 400ULL);
            files_model_select(m, row);
            if (dbl) {
                app->last_click_row = -1;
                app->last_click_ms = 0ULL;
                files_model_activate_selected(m, now_ms);
            } else {
                app->last_click_row = row;
                app->last_click_ms = now_ms;
            }
        }
    }
}

static void cb_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud)
{
    files_app_t *app = (files_app_t *)ud;
    if (!app || !ev) {
        return;
    }
    (void)wm_surface_ack_configure(s, ev->serial);
    if (ev->width >= FILES_MIN_WIDTH && ev->height >= FILES_MIN_HEIGHT &&
        (ev->width != app->surf_w || ev->height != app->surf_h)) {
        uint64_t bytes = (uint64_t)ev->width * (uint64_t)ev->height * 4ULL;
        if (bytes <= GUI_SURFACE_BUDGET_BYTES &&
            wm_surface_resize(s, ev->width, ev->height) == 0) {
            app->surf_w = ev->width;
            app->surf_h = ev->height;
            app->model.dirty = true;
        }
    }
}

static void cb_key(wm_surface_t *s, const wm_evt_key_t *ev, void *ud)
{
    (void)s;
    files_app_t *app = (files_app_t *)ud;
    if (!app || !ev) {
        return;
    }
    bool pressed = (ev->action == WM_KEY_DOWN || ev->action == WM_KEY_REPEAT);
    (void)files_model_handle_key(&app->model, ev->physical_key,
                                 ev->modifiers, ev->codepoint,
                                 pressed, monotonic_ms());
}

static void cb_pointer(wm_surface_t *s, const wm_evt_pointer_t *ev, void *ud)
{
    (void)s;
    files_app_t *app = (files_app_t *)ud;
    if (!app || !ev) {
        return;
    }
    if (ev->kind == WM_POINTER_WHEEL && ev->wheel != 0) {
        int32_t wheel = ev->wheel;
        if (wheel > 100) wheel = 100;
        if (wheel < -100) wheel = -100;
        int32_t next = app->model.scroll_row - wheel * 3;
        if (next < 0) next = 0;
        if (app->model.visible_count > 0u && (size_t)next >= app->model.visible_count) {
            next = (int32_t)(app->model.visible_count - 1u);
        }
        if (next != app->model.scroll_row) {
            app->model.scroll_row = next;
            app->model.dirty = true;
        }
        return;
    }
    if (ev->kind == WM_POINTER_BUTTON && (ev->changed_buttons & 1u) != 0u &&
        (ev->buttons & 1u) != 0u) {
        handle_click(app, ev->x, ev->y, monotonic_ms());
    }
}

static void cb_close(wm_surface_t *s, void *ud)
{
    (void)s;
    files_app_t *app = (files_app_t *)ud;
    if (app) {
        app->running = false;
    }
}

static void cb_disconnect(wm_client_t *c, int err, void *ud)
{
    (void)c;
    (void)err;
    files_app_t *app = (files_app_t *)ud;
    if (app) {
        app->running = false;
    }
}

static void render_and_commit(files_app_t *app)
{
    files_layout_compute(&app->model, (int32_t)app->surf_w, (int32_t)app->surf_h,
                         app->theme.scale_pct, &app->layout);
    app->model.visible_rows = app->layout.visible_rows;
    wm_buffer_t buf;
    if (wm_surface_acquire_buffer(app->surface, &buf) != 0 || !buf.pixels) {
        return;
    }
    gfx_surface_t surf;
    gfx_surface_init(&surf, buf.pixels, (int32_t)buf.width, (int32_t)buf.height,
                     (int32_t)(buf.stride / 4u));
    files_render(&surf, &app->theme, &app->model, &app->layout);

    wm_rect_t dmg = { 0, 0, buf.width, buf.height };
    (void)wm_surface_damage(app->surface, &dmg, 1u);
    (void)wm_surface_commit(app->surface, &buf);
    app->model.dirty = false;

    if (!app->probe_written) {
        write_probe(app);
    }
}

int main(int argc, char **argv)
{
    files_app_t app;
    memset(&app, 0, sizeof(app));
    app.last_click_row = -1;

    if (files_cli_parse(argc, argv, &app.cfg) != 0) {
        fprintf(stderr, "Usage: files [--seed sage|slate|orchid|clay] [--dark|--light] "
                        "[--scale 100..300] [--socket path] [--width W] [--height H] "
                        "[--title str] [--instance N] [--probe path] [dir]\n");
        return 2;
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)signal(SIGINT, on_sig);
    (void)signal(SIGTERM, on_sig);

    gui_m3_theme_init(&app.theme, app.cfg.seed, app.cfg.dark_mode, app.cfg.scale_pct);
    files_model_init(&app.model, app.cfg.start_dir);

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_configure  = cb_configure;
    cbs.on_key        = cb_key;
    cbs.on_pointer    = cb_pointer;
    cbs.on_close      = cb_close;
    cbs.on_disconnect = cb_disconnect;

    app.client = wm_connect(app.cfg.socket_path, &cbs, &app);
    if (!app.client) {
        fprintf(stderr, "files: failed to connect to WM at %s\n", app.cfg.socket_path);
        return 1;
    }

    uint32_t init_phys_w = (uint32_t)files_dp((int32_t)app.cfg.width, app.theme.scale_pct);
    uint32_t init_phys_h = (uint32_t)files_dp((int32_t)app.cfg.height, app.theme.scale_pct);
    uint32_t req_log_w = app.cfg.width;
    uint32_t req_log_h = app.cfg.height;
    if ((uint64_t)init_phys_w * (uint64_t)init_phys_h * 4ULL > GUI_SURFACE_BUDGET_BYTES) {
        req_log_w = FILES_DEFAULT_WIDTH;
        req_log_h = FILES_DEFAULT_HEIGHT;
    }

    char title[64];
    files_cli_format_title(&app.cfg, title, sizeof(title));
    app.surface = wm_surface_create_scaled(app.client, req_log_w, req_log_h,
                                           app.theme.scale_pct,
                                           WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                           title);
    if (!app.surface) {
        wm_disconnect(app.client);
        return 1;
    }
    app.surf_w = wm_surface_get_width(app.surface);
    app.surf_h = wm_surface_get_height(app.surface);

    app.running = true;
    app.model.dirty = true;
    render_and_commit(&app);

    while (app.running && !g_quit && wm_client_is_connected(app.client)) {
        /* Drain side-effect intents */
        if (app.model.want_wm_clip_copy) {
            app.model.want_wm_clip_copy = false;
            (void)wm_clipboard_set_text(app.client, app.model.wm_clip_text,
                                        strlen(app.model.wm_clip_text));
        }
        if (app.model.want_open_terminal) {
            app.model.want_open_terminal = false;
            spawn_terminal_in_cwd(&app, monotonic_ms());
        }

        /* Reap any exited terminal children */
        int st = 0;
        while (waitpid(-1, &st, WNOHANG) > 0) {}

        if (app.model.dirty) {
            render_and_commit(&app);
        }
        if (wm_client_has_pending_tx(app.client)) {
            (void)wm_client_flush(app.client);
        }

        struct pollfd pfd;
        pfd.fd = wm_client_get_fd(app.client);
        pfd.events = POLLIN | (wm_client_has_pending_tx(app.client) ? POLLOUT : 0);
        pfd.revents = 0;

        int timeout = app.model.snackbar_visible ? 250 : -1;
        int rc = poll(&pfd, 1, timeout);
        if (rc < 0 && errno != EINTR) {
            break;
        }
        if (rc > 0) {
            if ((pfd.revents & POLLIN) != 0) {
                if (wm_client_dispatch(app.client) < 0) {
                    break;
                }
            }
            if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
                break;
            }
        }
        files_model_tick(&app.model, monotonic_ms());
    }

    wm_surface_destroy(app.surface);
    wm_disconnect(app.client);
    return 0;
}
