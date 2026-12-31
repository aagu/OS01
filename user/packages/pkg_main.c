/*
 * user/packages/pkg_main.c — Standalone /bin/packages libui.so WM client (GUI-7D)
 */
#include "pkg_cli.h"
#include "pkg_model.h"
#include "pkg_proc.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <ui/widgets.h>
#include <ui/wm_bridge.h>
#include <wm/wm.h>

typedef struct pkg_ui_state {
    pkg_model_t          *model;
    ui_textfield_state_t  search_tf;
    uint64_t              now_ms;
    bool                  want_quit;
} pkg_ui_state_t;

extern void pkg_ui_build(ui_ctx_t *ctx, pkg_ui_state_t *ui);

static volatile int g_quit = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_quit = 1;
}

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

typedef struct pkg_app {
    pkg_cli_config_t  cfg;
    pkg_model_t       model;
    pkg_proc_t        proc;
    pkg_ui_state_t    ui;
    ui_wm_app_t      *wm_app;
    uint32_t          scale_pct;
    bool              probe_written;
} pkg_app_t;

static void write_probe_atomic(const pkg_app_t *app)
{
    if (!app || !app->cfg.probe_path[0]) return;
    char tmp[PKG_PATH_MAX + 16u];
    snprintf(tmp, sizeof(tmp), "%s.tmp", app->cfg.probe_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "ready=1\napp=packages\nwidth=%u\nheight=%u\nscale=%u\ncount=%zu\n",
            (unsigned)app->cfg.width, (unsigned)app->cfg.height,
            (unsigned)app->scale_pct, app->model.list.count);
    fclose(f);
    (void)rename(tmp, app->cfg.probe_path);
}

static void on_proc_line(void *user, const char *line, bool is_stderr)
{
    pkg_app_t *app = (pkg_app_t *)user;
    pkg_model_on_proc_line(&app->model, line, is_stderr);
}

static void on_proc_done(void *user, pkg_job_kind_t kind, const char *target_pkg,
                         int exit_code, const char *stdout_buf, size_t stdout_len)
{
    (void)stdout_len;
    pkg_app_t *app = (pkg_app_t *)user;
    pkg_model_on_proc_done(&app->model, kind, target_pkg, exit_code,
                           stdout_buf, monotonic_ms());
}

static void dispatch_pending_job(pkg_app_t *app)
{
    if (!app->model.has_pending_job || app->proc.running) return;
    pkg_job_kind_t kind = app->model.pending_kind;
    char target[PKG_NAME_MAX];
    strncpy(target, app->model.pending_pkg, sizeof(target) - 1u);
    target[sizeof(target) - 1u] = '\0';
    app->model.has_pending_job = false;

    const char *root = app->cfg.has_root_dir ? app->cfg.root_dir : NULL;
    if (pkg_proc_spawn(&app->proc, app->cfg.ospkg_bin, root, kind, target) == 0) {
        pkg_model_on_proc_started(&app->model, kind, app->proc.cmd_label);
    } else {
        pkg_model_show_snackbar(&app->model, "Failed to spawn ospkg", true, monotonic_ms());
    }
}

static ui_seed_t map_seed_argb(uint32_t seed_argb, bool is_set)
{
    if (!is_set) return UI_SEED_SAGE;
    if (seed_argb == 0xFF3E6373u || seed_argb == 1u) return UI_SEED_SLATE;
    if (seed_argb == 0xFF6B4C7Au || seed_argb == 2u) return UI_SEED_ORCHID;
    if (seed_argb == 0xFF8C5346u || seed_argb == 3u) return UI_SEED_CLAY;
    return UI_SEED_SAGE;
}

static void on_proc_fd(ui_wm_app_t *wm_app, int fd, short revents, void *user_data)
{
    (void)wm_app;
    (void)fd;
    (void)revents;
    pkg_app_t *app = (pkg_app_t *)user_data;
    if (!app) return;
    (void)pkg_proc_poll_io(&app->proc);
}

static void on_build_frame(ui_ctx_t *ctx, void *user_data)
{
    pkg_app_t *app = (pkg_app_t *)user_data;
    if (!app) return;
    app->ui.now_ms = monotonic_ms();
    pkg_ui_build(ctx, &app->ui);
    app->model.dirty = false;
    if (!app->probe_written) {
        app->probe_written = true;
        write_probe_atomic(app);
    }
}

int main(int argc, char **argv)
{
    pkg_app_t app;
    memset(&app, 0, sizeof(app));

    char err[128] = {0};
    if (pkg_cli_parse(argc, argv, &app.cfg, err, sizeof(err)) != 0) {
        fprintf(stderr, "packages: %s\n", err);
        return 1;
    }
    if (app.cfg.show_help) {
        printf("Usage: packages [--socket PATH] [--probe PATH] [--ospkg-bin PATH] [--root DIR]\n"
               "                [--width N] [--height N] [--scale PCT] [--seed HEX] [--dark|--light]\n");
        return 0;
    }

    (void)signal(SIGINT, on_signal);
    (void)signal(SIGTERM, on_signal);
    (void)signal(SIGPIPE, SIG_IGN);

    pkg_model_init(&app.model);
    pkg_proc_init(&app.proc, on_proc_line, on_proc_done, &app);
    app.ui.model = &app.model;
    app.scale_pct = ui_clamp_scale_pct(app.cfg.scale_pct);

    char title[PKG_PATH_MAX + 32];
    pkg_cli_format_title(&app.cfg, title, sizeof(title));

    uint32_t win_w = app.cfg.width;
    uint32_t win_h = app.cfg.height;
    if (!ui_wm_app_surface_budget_ok(win_w, win_h)) {
        win_w = PKG_DEFAULT_WIDTH;
        win_h = PKG_DEFAULT_HEIGHT;
    }

    ui_wm_app_config_t wcfg;
    memset(&wcfg, 0, sizeof(wcfg));
    wcfg.title = title;
    wcfg.width = win_w;
    wcfg.height = win_h;
    wcfg.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    wcfg.socket_path = app.cfg.socket_path;
    wcfg.extra_fd = -1;

    app.wm_app = ui_wm_app_create(&wcfg);
    if (!app.wm_app) {
        fprintf(stderr, "packages: failed to connect to WM at %s\n", app.cfg.socket_path);
        pkg_proc_destroy(&app.proc);
        return 1;
    }

    ui_ctx_t *ctx = ui_wm_app_ctx(app.wm_app);
    ui_seed_t seed = map_seed_argb(app.cfg.theme_seed, app.cfg.theme_seed_set);
    bool dark = (app.cfg.dark_mode_set && app.cfg.dark_mode);
    ui_set_theme(ctx, seed, dark);
    ui_set_scale_pct(ctx, app.scale_pct);

    /* Auto-load package list on startup */
    pkg_model_request_job(&app.model, PKG_JOB_LIST, "");
    dispatch_pending_job(&app);

    while (!g_quit && !app.ui.want_quit) {
        dispatch_pending_job(&app);

        if (app.proc.running) {
            (void)pkg_proc_poll_io(&app.proc);
            app.model.anim_tick++;
            app.model.dirty = true;
        }
        pkg_model_tick_snackbar(&app.model, monotonic_ms());

        if (app.model.dirty) {
            ui_wm_app_mark_dirty(app.wm_app);
        }

        int io_fd = (app.proc.running && app.proc.stdout_fd >= 0) ? app.proc.stdout_fd : -1;
        ui_wm_app_set_extra_fd(app.wm_app, io_fd, io_fd >= 0 ? on_proc_fd : NULL, &app);

        int timeout_ms = -1;
        if (app.proc.running) {
            timeout_ms = 100;
        } else if (app.model.snackbar_text[0]) {
            uint64_t now = monotonic_ms();
            if (app.model.snackbar_until_ms > now) {
                uint64_t rem = app.model.snackbar_until_ms - now;
                timeout_ms = (rem > 500ULL) ? 500 : (int)rem;
            } else {
                timeout_ms = 10;
            }
        }

        int rc = ui_wm_app_step_once(app.wm_app, timeout_ms, on_build_frame, &app);
        if (rc <= 0) {
            break;
        }
    }

    pkg_proc_destroy(&app.proc);
    ui_wm_app_destroy(app.wm_app);
    return 0;
}
