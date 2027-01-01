/*
 * user/files/files_main.c — Standalone /bin/files libui.so WM client (GUI-7D)
 */
#include "files_cli.h"
#include "files_fs.h"
#include "files_model.h"

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <ui/widgets.h>
#include <ui/wm_bridge.h>
#include <unistd.h>
#include <wm/wm.h>

typedef struct files_ui_state {
    files_model_t        *model;
    ui_textfield_state_t  search_tf;
    ui_textfield_state_t  dlg_tf;
    files_dialog_kind_t   last_dlg_kind;
    uint64_t              now_ms;
    int32_t               last_click_row;
    uint64_t              last_click_ms;
    bool                  menu_open;
    ui_rect_t             menu_anchor;
} files_ui_state_t;

extern void files_ui_build(ui_ctx_t *ctx, files_ui_state_t *ui);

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
    files_model_t      model;
    files_ui_state_t   ui;
    ui_wm_app_t       *wm_app;
    uint32_t           scale_pct;
    bool               probe_written;
} files_app_t;

static void write_probe(files_app_t *app)
{
    if (app->cfg.probe_path[0] == '\0') {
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
            (unsigned)app->cfg.width,
            (unsigned)app->cfg.height,
            (unsigned)app->scale_pct,
            app_cli_seed_name((uint32_t)app->cfg.seed),
            app->cfg.dark_mode,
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
    snprintf(scale_buf, sizeof(scale_buf), "%u", (unsigned)app->scale_pct);
    if (app->cfg.socket_path && app->cfg.socket_path[0] != '\0') {
        (void)setenv("WM_SOCKET", app->cfg.socket_path, 1);
    }
    (void)setenv("OS01_SCALE", scale_buf, 1);
    (void)setenv("OS01_THEME_SEED", app_cli_seed_name((uint32_t)app->cfg.seed), 1);
    (void)setenv("OS01_THEME_DARK", app->cfg.dark_mode ? "1" : "0", 1);

    char *const argv[] = { "/bin/terminal", NULL };
    execv("/bin/terminal", argv);
    _exit(127);
}

static void on_build_frame(ui_ctx_t *ctx, void *user_data)
{
    files_app_t *app = (files_app_t *)user_data;
    if (!app) return;
    app->ui.now_ms = monotonic_ms();
    files_ui_build(ctx, &app->ui);
    app->model.dirty = false;
    if (!app->probe_written) {
        write_probe(app);
    }
}

int main(int argc, char **argv)
{
    files_app_t app;
    memset(&app, 0, sizeof(app));
    app.ui.last_click_row = -1;

    if (files_cli_parse(argc, argv, &app.cfg) != 0) {
        fprintf(stderr, "Usage: files [--seed sage|slate|orchid|clay] [--dark|--light] "
                        "[--scale 100..300] [--socket path] [--width W] [--height H] "
                        "[--title str] [--instance N] [--probe path] [dir]\n");
        return 2;
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)signal(SIGINT, on_sig);
    (void)signal(SIGTERM, on_sig);

    files_model_init(&app.model, app.cfg.start_dir);
    app.ui.model = &app.model;
    app.scale_pct = ui_clamp_scale_pct(app.cfg.scale_pct);

    char title[64];
    files_cli_format_title(&app.cfg, title, sizeof(title));

    uint32_t win_w = app.cfg.width;
    uint32_t win_h = app.cfg.height;
    if (!ui_wm_app_surface_budget_ok(win_w, win_h)) {
        win_w = FILES_DEFAULT_WIDTH;
        win_h = FILES_DEFAULT_HEIGHT;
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
        fprintf(stderr, "files: failed to connect to WM at %s\n", app.cfg.socket_path);
        return 1;
    }
    if (ui_wm_app_set_app_id(app.wm_app, "files") != 0 && errno != ENOTSUP) {
        fprintf(stderr, "files: failed to declare application id (%s)\n", strerror(errno));
        ui_wm_app_destroy(app.wm_app);
        return 1;
    }

    ui_ctx_t *ctx = ui_wm_app_ctx(app.wm_app);
    ui_set_theme(ctx, (ui_seed_t)app.cfg.seed, app.cfg.dark_mode != 0);
    ui_set_scale_pct(ctx, app.scale_pct);

    while (!g_quit) {
        if (app.model.want_wm_clip_copy) {
            app.model.want_wm_clip_copy = false;
            wm_client_t *wc = ui_wm_app_wm_client(app.wm_app);
            if (wc) {
                (void)wm_clipboard_set_text(wc, app.model.wm_clip_text,
                                            strlen(app.model.wm_clip_text));
            }
        }
        if (app.model.want_open_terminal) {
            app.model.want_open_terminal = false;
            spawn_terminal_in_cwd(&app, monotonic_ms());
        }

        int st = 0;
        while (waitpid(-1, &st, WNOHANG) > 0) {}

        files_model_tick(&app.model, monotonic_ms());
        if (app.model.dirty) {
            ui_wm_app_mark_dirty(app.wm_app);
        }

        int timeout_ms = app.model.snackbar_visible ? 250 : -1;
        int rc = ui_wm_app_step_once(app.wm_app, timeout_ms, on_build_frame, &app);
        if (rc <= 0) {
            break;
        }
    }

    ui_wm_app_destroy(app.wm_app);
    return 0;
}
