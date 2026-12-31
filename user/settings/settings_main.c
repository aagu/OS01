/*
 * user/settings/settings_main.c — libui.so WM client for /bin/settings (GUI-7D)
 */
#include "settings_cli.h"
#include "settings_model.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ui/wm_bridge.h>
#include <unistd.h>
#include <wm/wm.h>

extern uint64_t settings_ui_monotonic_ms(void);
extern void settings_ui_build(ui_ctx_t *ctx, settings_model_t *m);

static volatile int g_stop = 0;

static void on_stop_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct settings_app {
    settings_cli_config_t cli;
    settings_model_t      model;
    ui_wm_app_t          *wm_app;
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

static void on_job_fd(ui_wm_app_t *app, int fd, short revents, void *user_data)
{
    (void)app;
    (void)fd;
    (void)revents;
    settings_app_t *sa = (settings_app_t *)user_data;
    if (!sa) return;
    (void)settings_model_poll_job(&sa->model, settings_ui_monotonic_ms());
}

static void on_build_frame(ui_ctx_t *ctx, void *user_data)
{
    settings_app_t *sa = (settings_app_t *)user_data;
    if (!sa) return;
    settings_ui_build(ctx, &sa->model);
    if (sa->model.dirty) {
        sa->model.dirty = false;
        write_probe(sa);
    }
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

    ui_wm_app_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.title = "Settings";
    cfg.width = app.cli.width;
    cfg.height = app.cli.height;
    cfg.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    cfg.socket_path = app.cli.socket_path;
    cfg.extra_fd = -1;

    app.wm_app = ui_wm_app_create(&cfg);
    if (!app.wm_app) {
        fprintf(stderr, "settings: failed to connect to WM (%s)\n", app.cli.socket_path);
        settings_model_shutdown(&app.model);
        return 1;
    }

    ui_ctx_t *ctx = ui_wm_app_ctx(app.wm_app);
    ui_set_theme(ctx, (ui_seed_t)app.model.cfg.theme_seed, app.model.cfg.dark_mode);
    ui_set_scale_pct(ctx, app.model.cfg.scale_pct);

    while (!g_stop) {
        uint64_t now_ms = settings_ui_monotonic_ms();
        settings_model_tick(&app.model, now_ms);

        if (app.model.pending_wm_scale) {
            app.model.pending_wm_scale = false;
            wm_client_t *wc = ui_wm_app_wm_client(app.wm_app);
            if (wc) {
                (void)wm_client_set_scale(wc, app.model.pending_wm_scale_pct);
            }
        }

        if (app.model.dirty) {
            ui_wm_app_mark_dirty(app.wm_app);
        }

        int job_fd = (app.model.job.active && app.model.job.pipe_fd >= 0)
                         ? app.model.job.pipe_fd
                         : -1;
        ui_wm_app_set_extra_fd(app.wm_app, job_fd, job_fd >= 0 ? on_job_fd : NULL, &app);

        int timeout_ms = (app.model.job.active || app.model.snackbar_visible) ? 100 : -1;
        int rc = ui_wm_app_step_once(app.wm_app, timeout_ms, on_build_frame, &app);
        if (rc <= 0) {
            break;
        }
    }

    ui_wm_app_destroy(app.wm_app);
    settings_model_shutdown(&app.model);
    return 0;
}
