/*
 * user/settings/settings_main.c — Single-threaded poll() WM client for /bin/settings (GUI-6G)
 */
#include "gui/gui_resource.h"
#include "settings_cli.h"
#include "settings_layout.h"
#include "settings_model.h"
#include "settings_render.h"
#include "wm/wm.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile int g_stop = 0;

static void on_stop_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint64_t now_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ull;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000l);
}

typedef struct settings_app {
    settings_cli_config_t cli;
    settings_model_t      model;
    settings_layout_t     layout;
    wm_client_t          *client;
    wm_surface_t         *surface;
    uint32_t              win_w;
    uint32_t              win_h;
    bool                  running;
} settings_app_t;

static void write_probe(const settings_app_t *app)
{
    if (!app || !app->cli.probe_explicit || app->cli.probe_path[0] == '\0') return;
    char tmp[SETTINGS_PATH_MAX + 32u];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", app->cli.probe_path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return;
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return;
    int ok = fprintf(fp,
                     "section=%s\n"
                     "scale_pct=%u\n"
                     "seed=%s\n"
                     "dark_mode=%d\n"
                     "focus_ring_dp=%u\n"
                     "tty_sync=%d\n"
                     "ssh_running=%d\n"
                     "mounts=%u\n",
                     settings_section_name(app->model.section),
                     (unsigned)app->model.cfg.scale_pct,
                     desktop_config_seed_to_str(app->model.cfg.theme_seed),
                     app->model.cfg.dark_mode ? 1 : 0,
                     (unsigned)app->model.cfg.focus_ring_dp,
                     app->model.cfg.tty_sync ? 1 : 0,
                     app->model.ssh.running ? 1 : 0,
                     (unsigned)app->model.mount_count);
    if (ok < 0 || fflush(fp) != 0) {
        (void)fclose(fp);
        (void)unlink(tmp);
        return;
    }
    if (fclose(fp) != 0) {
        (void)unlink(tmp);
        return;
    }
    if (rename(tmp, app->cli.probe_path) != 0) {
        (void)unlink(tmp);
    }
}

static void handle_hit(settings_app_t *app, settings_hit_result_t hit, uint64_t now_ms)
{
    static const uint32_t scales[4] = { 100u, 125u, 150u, 200u };
    switch (hit.kind) {
    case SETTINGS_HIT_NAV:
        settings_model_set_section(&app->model, (settings_section_t)hit.index);
        break;
    case SETTINGS_HIT_SEED:
        (void)settings_model_set_seed(&app->model, (uint32_t)hit.index, now_ms);
        break;
    case SETTINGS_HIT_DARK_TOGGLE:
        (void)settings_model_toggle_dark(&app->model, now_ms);
        break;
    case SETTINGS_HIT_FOCUS_RING:
        (void)settings_model_set_focus_ring(&app->model, (uint8_t)hit.index, now_ms);
        break;
    case SETTINGS_HIT_WALLPAPER:
        if (hit.index == 0) {
            (void)settings_model_select_wallpaper(&app->model, "none", now_ms);
        } else if ((size_t)(hit.index - 1) < app->model.wallpaper_count) {
            (void)settings_model_select_wallpaper(&app->model,
                                                  app->model.wallpapers[hit.index - 1],
                                                  now_ms);
        }
        break;
    case SETTINGS_HIT_SCALE:
        if (hit.index >= 0 && hit.index < 4) {
            (void)settings_model_set_scale(&app->model, scales[hit.index], now_ms);
        }
        break;
    case SETTINGS_HIT_TTY_SYNC:
        (void)settings_model_toggle_tty_sync(&app->model, now_ms);
        break;
    case SETTINGS_HIT_RES_MODE:
        if (hit.index >= 0 && (size_t)hit.index < app->model.display_modes.count) {
            sys_display_mode_t dm = app->model.display_modes.modes[hit.index];
            (void)settings_model_apply_resolution(&app->model, dm.width, dm.height, now_ms);
        }
        break;
    case SETTINGS_HIT_SSH_TOGGLE:
        (void)settings_model_toggle_ssh(&app->model, "/bin/dropbear", now_ms);
        break;
    case SETTINGS_HIT_REFRESH:
        settings_model_refresh_system(&app->model, "/proc", "/usr/share/wallpapers");
        settings_model_show_snackbar(&app->model, "System status refreshed", now_ms);
        break;
    case SETTINGS_HIT_BUGREPORT:
        (void)settings_model_run_bugreport(&app->model, now_ms);
        break;
    case SETTINGS_HIT_REBOOT:
        settings_model_request_confirm(&app->model, SETTINGS_CONFIRM_REBOOT);
        break;
    case SETTINGS_HIT_POWEROFF:
        settings_model_request_confirm(&app->model, SETTINGS_CONFIRM_POWEROFF);
        break;
    case SETTINGS_HIT_CONFIRM_OK:
        (void)settings_model_accept_confirm(&app->model, now_ms);
        break;
    case SETTINGS_HIT_CONFIRM_CANCEL:
        settings_model_cancel_confirm(&app->model);
        break;
    default:
        break;
    }
}

static void cb_on_pointer(wm_surface_t *s, const wm_evt_pointer_t *ev, void *ud)
{
    (void)s;
    settings_app_t *app = (settings_app_t *)ud;
    if (!app || !ev) return;
    if (ev->kind == WM_POINTER_BUTTON && (ev->changed_buttons & 1u) != 0u && (ev->buttons & 1u) != 0u) {
        settings_hit_result_t hit = settings_layout_hit_test(&app->model, &app->layout, ev->x, ev->y);
        handle_hit(app, hit, now_monotonic_ms());
    }
}

static void cb_on_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud)
{
    settings_app_t *app = (settings_app_t *)ud;
    if (!app || !ev) return;
    if (ev->width >= 240u && ev->height >= 240u) {
        uint64_t bytes = (uint64_t)ev->width * (uint64_t)ev->height * 4ull;
        if (bytes <= GUI_SURFACE_BUDGET_BYTES) {
            if (ev->width != app->win_w || ev->height != app->win_h) {
                if (wm_surface_resize(s, ev->width, ev->height) == 0) {
                    app->win_w = ev->width;
                    app->win_h = ev->height;
                }
            }
            app->model.dirty = true;
        }
    }
    (void)wm_surface_ack_configure(s, ev->serial);
}

static void cb_on_close(wm_surface_t *s, void *ud)
{
    (void)s;
    settings_app_t *app = (settings_app_t *)ud;
    if (app) app->running = false;
}

static void cb_on_disconnect(wm_client_t *c, int reason, void *ud)
{
    (void)c;
    (void)reason;
    settings_app_t *app = (settings_app_t *)ud;
    if (app) app->running = false;
}

static void render_if_dirty(settings_app_t *app)
{
    if (!app || !app->surface || !app->model.dirty) return;

    wm_buffer_t buf;
    memset(&buf, 0, sizeof(buf));
    if (wm_surface_acquire_buffer(app->surface, &buf) != 0 || !buf.pixels) {
        return;
    }

    settings_layout_compute(&app->model, buf.width, buf.height, app->model.cfg.scale_pct, &app->layout);

    gfx_surface_t gs;
    gfx_surface_init(&gs, (uint32_t *)buf.pixels,
                     (int32_t)buf.width, (int32_t)buf.height,
                     (int32_t)(buf.stride / 4u));

    settings_render_frame(&gs, &app->model, &app->layout);

    wm_rect_t dmg = { 0, 0, buf.width, buf.height };
    (void)wm_surface_damage(app->surface, &dmg, 1u);
    (void)wm_surface_commit(app->surface, &buf);
    app->model.dirty = false;
    write_probe(app);
}

int main(int argc, char **argv)
{
    settings_app_t app;
    memset(&app, 0, sizeof(app));

    if (settings_cli_parse(argc, argv, &app.cli) != 0) {
        fprintf(stderr,
                "usage: settings [--socket <path>] [--width <px>] [--height <px>] "
                "[--scale <100|125|150|200>] [--seed <sage|slate|orchid|clay>] "
                "[--dark|--light] [--config <path>] [--section <appearance|display|services|system>] "
                "[--probe <path>]\n");
        return 1;
    }

    const char *env_sock = getenv("WM_SOCKET");
    if (!app.cli.socket_explicit && env_sock && env_sock[0] != '\0') {
        const char *v = (strncmp(env_sock, "unix://", 7) == 0) ? (env_sock + 7) : env_sock;
        if (v[0] != '\0' && strlen(v) < sizeof(app.cli.socket_path)) {
            snprintf(app.cli.socket_path, sizeof(app.cli.socket_path), "%s", v);
        }
    }

    signal(SIGINT, on_stop_signal);
    signal(SIGTERM, on_stop_signal);
    signal(SIGPIPE, SIG_IGN);

    settings_model_init(&app.model, &app.cli);
    settings_model_refresh_system(&app.model, "/proc", "/usr/share/wallpapers");

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_pointer = cb_on_pointer;
    cbs.on_configure = cb_on_configure;
    cbs.on_close = cb_on_close;
    cbs.on_disconnect = cb_on_disconnect;

    app.client = wm_connect(app.cli.socket_path, &cbs, &app);
    if (!app.client) {
        fprintf(stderr, "settings: failed to connect to WM (%s)\n", app.cli.socket_path);
        settings_model_shutdown(&app.model);
        return 1;
    }

    app.win_w = app.cli.width;
    app.win_h = app.cli.height;
    app.surface = wm_surface_create(app.client, app.win_w, app.win_h,
                                    WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                    "Settings");
    if (!app.surface) {
        wm_disconnect(app.client);
        settings_model_shutdown(&app.model);
        return 1;
    }

    app.running = true;
    render_if_dirty(&app);
    (void)wm_client_flush(app.client);

    while (!g_stop && app.running && wm_client_is_connected(app.client)) {
        uint64_t now_ms = now_monotonic_ms();
        settings_model_tick(&app.model, now_ms);

        if (app.model.pending_wm_scale) {
            app.model.pending_wm_scale = false;
            (void)wm_client_set_scale(app.client, app.model.pending_wm_scale_pct);
        }

        render_if_dirty(&app);
        (void)wm_client_flush(app.client);

        int wfd = wm_client_get_fd(app.client);
        if (wfd < 0) break;

        struct pollfd pfds[2];
        nfds_t nfds = 1u;
        pfds[0].fd = wfd;
        pfds[0].events = POLLIN | (wm_client_has_pending_tx(app.client) ? POLLOUT : 0);
        pfds[0].revents = 0;

        if (app.model.job.active && app.model.job.pipe_fd >= 0) {
            pfds[1].fd = app.model.job.pipe_fd;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            nfds = 2u;
        }

        int timeout_ms = (app.model.job.active || app.model.snackbar_visible) ? 100 : -1;
        int prc = poll(pfds, nfds, timeout_ms);
        if (prc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (prc > 0) {
            if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) break;
            if ((pfds[0].revents & POLLOUT) != 0) {
                if (wm_client_flush(app.client) != 0 && errno != EAGAIN) break;
            }
            if ((pfds[0].revents & POLLIN) != 0) {
                if (wm_client_dispatch(app.client) != 0 && errno != EAGAIN) break;
            }
            if (nfds > 1u && (pfds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) != 0) {
                (void)settings_model_poll_job(&app.model, now_monotonic_ms());
            }
        }
    }

    wm_surface_destroy(app.surface);
    wm_disconnect(app.client);
    settings_model_shutdown(&app.model);
    return 0;
}
