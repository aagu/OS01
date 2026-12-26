#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include <wm/wm_proto.h>

#include "desktop_apps.h"
#include "desktop_registry.h"
#include "desktop_shell.h"
#include "desktop_state.h"
#include "shell_cli.h"
#include "shell_content.h"
#include "shell_taskbar.h"
#include "shell_topbar.h"
#include "shell_window.h"

#define TOPBAR_H 32u
#define TASKBAR_H 96u
#define WINDOW_CONFIRM_TIMEOUT_MS 2000u
#define WINDOW_CLOSE_TIMEOUT_MS 1000u

static volatile int g_stop_signal = 0;

static void on_stop_signal(int sig)
{
    (void)sig;
    g_stop_signal = 1;
}

typedef struct shell_app shell_app_t;

typedef struct shell_key_ctx {
    shell_app_t *app;
    bool is_content;
    gui_input_t *input;
} shell_key_ctx_t;

typedef struct shell_app {
    desktop_shell_t *shell;
    char socket_path[SHELL_SOCKET_MAX];
    gui_screen_info_t screen;
    shell_window_t topbar;
    shell_window_t taskbar;
    shell_window_t content;
    gui_widget_t top_root;
    gui_widget_t top_clock;
    gui_widget_t top_exit;
    gui_widget_t task_root;
    gui_widget_t content_root;
    time_t last_clock_minute;
    bool last_clock_24h;
    bool has_clock_sample;
    shell_key_ctx_t top_key;
    shell_key_ctx_t task_key;
    shell_key_ctx_t content_key;
    pid_t wallpaper_pid;
    int parent_pipe_write;
    bool failed;
} shell_app_t;

static time_t wall_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (time_t)ts.tv_sec;
    }
    return time(NULL);
}

static bool shell_app_key_handler(const gui_key_event_t *ev, void *userdata)
{
    shell_key_ctx_t *ctx = (shell_key_ctx_t *)userdata;
    if (!ctx || !ctx->app || !ctx->app->shell || !ev) {
        return false;
    }
    if (ev->action != GUI_KEY_DOWN) {
        return false;
    }
    desktop_shell_t *shell = ctx->app->shell;
    bool ctrl = (ev->modifiers & (uint16_t)(GUI_MOD_LCTRL | GUI_MOD_RCTRL)) != 0u;
    if (ctrl && (ev->physical_key == 0x10u || ev->codepoint == 'q' ||
                 ev->codepoint == 'Q')) {
        desktop_shell_request_quit(shell);
        return true;
    }
    if (ev->physical_key == 0x0Fu) { /* Tab */
        if (ctx->input) {
            bool forward =
                (ev->modifiers & (uint16_t)(GUI_MOD_LSHIFT | GUI_MOD_RSHIFT)) == 0u;
            (void)gui_focus_move(ctx->input,
                                 forward ? GUI_FOCUS_FORWARD : GUI_FOCUS_BACKWARD);
            return true;
        }
    }
    bool is_esc = (ev->physical_key == 0x01u || ev->codepoint == 0x1Bu);
    if (ctx->is_content && desktop_shell_state(shell) == DESKTOP_STATE_APP) {
        if (desktop_app_handle_key(shell, ev)) {
            return true;
        }
    }
    if (is_esc) {
        desktop_shell_request(shell, DESKTOP_INTENT_ESC, NULL);
        return true;
    }
    return false;
}

static bool content_window_open(shell_app_t *app, const char *title)
{
    desktop_shell_t *shell = app->shell;
    gui_window_role_t role;
    memset(&role, 0, sizeof(role));
    role.layer = GUI_WINDOW_LAYER_NORMAL;
    role.anchor = GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT |
                  GUI_WINDOW_ANCHOR_BOTTOM | GUI_WINDOW_ANCHOR_RIGHT;
    role.margin_top = TOPBAR_H;
    role.margin_bottom = TASKBAR_H;
    role.keyboard = GUI_WINDOW_KEYBOARD_ON_DEMAND;
    uint32_t work_h = app->screen.height - TOPBAR_H - TASKBAR_H;

    bool uncertain = false;
    if (!shell_window_open(&app->content, app->socket_path, title,
                           app->screen.width, work_h, &role, &app->screen,
                           &uncertain, shell_app_key_handler, &app->content_key)) {
        if (uncertain) {
            app->failed = true;
        }
        return false;
    }
    app->content_key.app = app;
    app->content_key.is_content = true;
    app->content_key.input = app->content.input;

    desktop_shell_bind_window(shell, app->content.platform, app->content.input);
    gui_widget_t root = GUI_WIDGET_NONE;
    bool built = shell_content_build(app->content.platform, app->content.input,
                                     shell, &root);
    if (!built) {
        int rc = shell_window_close(&app->content, WINDOW_CLOSE_TIMEOUT_MS);
        if (rc != 0) {
            app->failed = true;
        }
        app->content_root = GUI_WIDGET_NONE;
        return false;
    }
    app->content.root = root;
    app->content_root = root;
    if (!shell_window_confirm(&app->content, WINDOW_CONFIRM_TIMEOUT_MS)) {
        int rc = shell_window_close(&app->content, WINDOW_CLOSE_TIMEOUT_MS);
        if (rc != 0) {
            app->failed = true;
        }
        app->content_root = GUI_WIDGET_NONE;
        return false;
    }
    return true;
}

static void content_window_close(shell_app_t *app)
{
    if (!app->content.platform) {
        return;
    }
    int rc = shell_window_close(&app->content, WINDOW_CLOSE_TIMEOUT_MS);
    if (rc != 0) {
        app->failed = true;
    }
    app->content_root = GUI_WIDGET_NONE;
}

static const char *content_title_for_state(desktop_shell_t *shell, char *buf, size_t len)
{
    if (desktop_shell_state(shell) == DESKTOP_STATE_DRAWER) {
        return "Drawer";
    }
    desktop_app_id_t id = desktop_shell_current_app_id(shell);
    const desktop_app_info_t *info = desktop_app_info(id);
    const char *name = info ? info->name : desktop_shell_current_app(shell);
    snprintf(buf, len, "App: %s", name);
    return buf;
}

static pid_t spawn_wallpaper(shell_app_t *app, const shell_cli_config_t *cfg)
{
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return 0;
    }
    fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return 0;
    }
    if (pid == 0) {
        sigset_t empty;
        sigemptyset(&empty);
        sigprocmask(SIG_SETMASK, &empty, NULL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        close(pipefd[1]);
        int pfd = pipefd[0];
        if (pfd != 3) {
            if (dup2(pfd, 3) < 0) _exit(127);
            close(pfd);
        }
        for (int fd = 4; fd < 64; fd++) {
            close(fd);
        }
        char fdbuf[16];
        snprintf(fdbuf, sizeof(fdbuf), "%d", 3);
        int argc = 0;
        char *args[16];
        args[argc++] = (char *)"wm_wallpaper";
        args[argc++] = (char *)"--socket";
        args[argc++] = (char *)app->socket_path;
        if (cfg->wallpaper_explicit) {
            args[argc++] = (char *)"--wallpaper";
            args[argc++] = (char *)cfg->wallpaper_path;
            if (cfg->mode_explicit) {
                args[argc++] = (char *)"--wallpaper-mode";
                args[argc++] = (char *)cfg->wallpaper_mode;
            }
            args[argc++] = (char *)"--explicit";
        } else {
            args[argc++] = (char *)"--wallpaper-mode";
            args[argc++] = (char *)cfg->wallpaper_mode;
        }
        args[argc++] = (char *)"--parent-fd";
        args[argc++] = fdbuf;
        args[argc] = NULL;
        execv("/bin/wm_wallpaper", args);
        _exit(127);
    }
    close(pipefd[0]);
    app->parent_pipe_write = pipefd[1];
    app->wallpaper_pid = pid;
    return pid;
}

static void terminate_wallpaper(shell_app_t *app)
{
    if (app->parent_pipe_write >= 0) {
        close(app->parent_pipe_write);
        app->parent_pipe_write = -1;
    }
    if (app->wallpaper_pid <= 0) {
        return;
    }
    pid_t pid = app->wallpaper_pid;
    (void)kill(pid, SIGTERM);
    pid_t r = 0;
    for (int i = 0; i < 50; i++) {
        r = waitpid(pid, NULL, WNOHANG);
        if (r == pid || (r < 0 && errno != EINTR)) {
            break;
        }
        struct timespec pause = { .tv_sec = 0, .tv_nsec = 10000000L };
        (void)nanosleep(&pause, NULL);
    }
    if (r != pid) {
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {
        }
    }
    app->wallpaper_pid = 0;
}

static void reap_wallpaper(shell_app_t *app)
{
    if (app->wallpaper_pid <= 0) {
        return;
    }
    int status = 0;
    pid_t r;
    while ((r = waitpid(app->wallpaper_pid, &status, WNOHANG)) < 0 && errno == EINTR) {
    }
    if (r == app->wallpaper_pid) {
        if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
            fprintf(stderr, "shell: wm_wallpaper exited with status %d\n",
                    WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            fprintf(stderr, "shell: wm_wallpaper killed by signal %d\n",
                    WTERMSIG(status));
        }
        app->wallpaper_pid = 0;
    }
}

static bool role_top(uint32_t anchor, uint32_t zone, uint32_t edge,
                     gui_window_role_t *out)
{
    memset(out, 0, sizeof(*out));
    out->layer = GUI_WINDOW_LAYER_TOP;
    out->anchor = anchor;
    out->exclusive_zone = zone;
    out->zone_edge = edge;
    out->keyboard = GUI_WINDOW_KEYBOARD_ON_DEMAND;
    return true;
}

int main(int argc, char **argv)
{
    shell_cli_config_t cfg;
    if (shell_cli_parse(argc, argv, &cfg) != 0) {
        fprintf(stderr, "desktop: invalid arguments\n");
        return 1;
    }
    shell_app_t app;
    memset(&app, 0, sizeof(app));
    app.parent_pipe_write = -1;
    if (shell_cli_resolve_socket(&cfg, getenv("WM_SOCKET"), app.socket_path,
                                 sizeof(app.socket_path)) != 0) {
        fprintf(stderr, "desktop: invalid socket\n");
        return 1;
    }

    if (gui_query_screen(app.socket_path, &app.screen) != 0) {
        fprintf(stderr, "desktop: cannot query wm (errno=%d)\n", errno);
        return 1;
    }
    if (!app.screen.supports_layers || !app.screen.supports_layer_v2) {
        fprintf(stderr, "desktop: wm lacks layered surface v2 capability\n");
        return 1;
    }
    if (app.screen.width < WM_MIN_WORK_AREA_W ||
        app.screen.height <= TOPBAR_H + TASKBAR_H ||
        app.screen.height - TOPBAR_H - TASKBAR_H < WM_MIN_WORK_AREA_H) {
        fprintf(stderr, "desktop: screen too small for shell layout\n");
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    app.shell = desktop_shell_create_detached();
    if (!app.shell) {
        fprintf(stderr, "desktop: cannot create shell state\n");
        return 1;
    }

    app.top_key.app = &app;
    app.task_key.app = &app;
    app.content_key.app = &app;

    gui_window_role_t top_role;
    role_top(GUI_WINDOW_ANCHOR_TOP | GUI_WINDOW_ANCHOR_LEFT |
             GUI_WINDOW_ANCHOR_RIGHT, TOPBAR_H, GUI_WINDOW_ANCHOR_TOP, &top_role);
    bool uncertain = false;
    if (!shell_window_open(&app.topbar, app.socket_path, "TopBar",
                           app.screen.width, TOPBAR_H, &top_role, &app.screen,
                           &uncertain, shell_app_key_handler, &app.top_key)) {
        fprintf(stderr, "desktop: cannot create TopBar (errno=%d)\n", errno);
        desktop_shell_destroy(app.shell);
        return 1;
    }
    app.top_key.is_content = false;
    app.top_key.input = app.topbar.input;
    if (!shell_topbar_build(app.topbar.platform, app.topbar.input, app.shell,
                            &app.top_root, &app.top_clock, &app.top_exit) ||
        !shell_window_confirm(&app.topbar, WINDOW_CONFIRM_TIMEOUT_MS)) {
        fprintf(stderr, "desktop: TopBar build/confirm failed (errno=%d)\n", errno);
        (void)shell_window_close(&app.topbar, WINDOW_CLOSE_TIMEOUT_MS);
        desktop_shell_destroy(app.shell);
        return 1;
    }

    gui_window_role_t task_role;
    role_top(GUI_WINDOW_ANCHOR_BOTTOM | GUI_WINDOW_ANCHOR_LEFT |
             GUI_WINDOW_ANCHOR_RIGHT, TASKBAR_H, GUI_WINDOW_ANCHOR_BOTTOM, &task_role);
    if (!shell_window_open(&app.taskbar, app.socket_path, "TaskBar",
                           app.screen.width, TASKBAR_H, &task_role, &app.screen,
                           &uncertain, shell_app_key_handler, &app.task_key)) {
        fprintf(stderr, "desktop: cannot create TaskBar (errno=%d)\n", errno);
        (void)shell_window_close(&app.topbar, WINDOW_CLOSE_TIMEOUT_MS);
        desktop_shell_destroy(app.shell);
        return 1;
    }
    app.task_key.is_content = false;
    app.task_key.input = app.taskbar.input;
    if (!shell_taskbar_build(app.taskbar.platform, app.taskbar.input, app.shell,
                             &app.task_root) ||
        !shell_window_confirm(&app.taskbar, WINDOW_CONFIRM_TIMEOUT_MS)) {
        fprintf(stderr, "desktop: TaskBar build/confirm failed (errno=%d)\n", errno);
        (void)shell_window_close(&app.taskbar, WINDOW_CLOSE_TIMEOUT_MS);
        (void)shell_window_close(&app.topbar, WINDOW_CLOSE_TIMEOUT_MS);
        desktop_shell_destroy(app.shell);
        return 1;
    }

    desktop_shell_bind_window(app.shell, app.taskbar.platform, app.taskbar.input);
    if (shell_cli_wallpaper_enabled(&cfg)) {
        (void)spawn_wallpaper(&app, &cfg);
    }

    int exit_rc = 0;
    while (!g_stop_signal && !desktop_shell_should_quit(app.shell) && !app.failed) {
        struct pollfd pfds[3];
        shell_window_t *mods[3];
        int nfds = 0;
        if (app.topbar.platform) {
            int n = gui_input_get_pollfds(app.topbar.input, &pfds[nfds]);
            if (n > 0) { mods[nfds] = &app.topbar; nfds++; }
        }
        if (app.taskbar.platform) {
            int n = gui_input_get_pollfds(app.taskbar.input, &pfds[nfds]);
            if (n > 0) { mods[nfds] = &app.taskbar; nfds++; }
        }
        if (app.content.platform) {
            int n = gui_input_get_pollfds(app.content.input, &pfds[nfds]);
            if (n > 0) { mods[nfds] = &app.content; nfds++; }
        }
        int pr = poll(pfds, (nfds_t)nfds, 50);
        if (pr < 0 && errno == EINTR) {
            continue;
        }
        if (pr > 0) {
            for (int i = 0; i < nfds; i++) {
                if (pfds[i].revents == 0) continue;
                struct pollfd one = pfds[i];
                (void)gui_input_dispatch(mods[i]->input, &one, 1);
            }
        }
        for (int i = 0; i < nfds; i++) {
            shell_window_t *w = mods[i];
            uint32_t delay = 0;
            gui_status_t st = gui_platform_step(w->platform, &delay);
            if (st == GUI_STATUS_OK || st == GUI_STATUS_EAGAIN) {
                continue;
            }
            if (w == &app.content) {
                content_window_close(&app);
                desktop_shell_set_state_for_build(app.shell, DESKTOP_STATE_HOME, NULL);
                desktop_shell_bind_window(app.shell, app.taskbar.platform,
                                          app.taskbar.input);
            } else {
                app.failed = true;
                goto loop_done;
            }
            (void)st;
            goto loop_done_step;
        }
    loop_done_step:;
        bool state_changed = false;
        bool clock_changed = false;
        bool density_changed = false;
        (void)desktop_shell_apply_pending_windowed(app.shell, &state_changed,
                                                   &clock_changed,
                                                   &density_changed);
        if (state_changed) {
            content_window_close(&app);
            desktop_state_t state = desktop_shell_state(app.shell);
            if (state != DESKTOP_STATE_HOME) {
                char title_buf[64];
                const char *title = content_title_for_state(app.shell, title_buf,
                                                            sizeof(title_buf));
                if (!content_window_open(&app, title)) {
                    if (app.failed) {
                        goto loop_done;
                    }
                    desktop_shell_set_state_for_build(app.shell, DESKTOP_STATE_HOME, NULL);
                    desktop_shell_bind_window(app.shell, app.taskbar.platform,
                                              app.taskbar.input);
                }
            } else {
                desktop_shell_bind_window(app.shell, app.taskbar.platform,
                                          app.taskbar.input);
            }
        }
        if (density_changed && app.content.platform) {
            /* Rebuild content window to apply density-dependent metrics. */
            desktop_state_t state = desktop_shell_state(app.shell);
            if (state != DESKTOP_STATE_HOME) {
                content_window_close(&app);
                char title_buf[64];
                const char *title = content_title_for_state(app.shell, title_buf,
                                                            sizeof(title_buf));
                if (!content_window_open(&app, title)) {
                    if (app.failed) goto loop_done;
                    desktop_shell_set_state_for_build(app.shell, DESKTOP_STATE_HOME, NULL);
                    desktop_shell_bind_window(app.shell, app.taskbar.platform,
                                              app.taskbar.input);
                }
            }
        }
        bool clock_24h = true;
        desktop_shell_get_settings(app.shell, NULL, NULL, &clock_24h);
        time_t now = wall_now();
        time_t minute = now / 60;
        if (!app.has_clock_sample || minute != app.last_clock_minute ||
            clock_24h != app.last_clock_24h) {
            if (shell_topbar_refresh(app.topbar.platform, app.top_clock, now,
                                     clock_24h)) {
                app.last_clock_minute = minute;
                app.last_clock_24h = clock_24h;
                app.has_clock_sample = true;
            }
        }
        if (desktop_shell_state(app.shell) == DESKTOP_STATE_APP && app.content.platform) {
            desktop_app_refresh(app.shell);
        }
        reap_wallpaper(&app);
        (void)clock_changed;
    }
loop_done:
    terminate_wallpaper(&app);
    if (app.content.platform) {
        content_window_close(&app);
    }
    if (app.taskbar.platform) {
        if (shell_window_close(&app.taskbar, WINDOW_CLOSE_TIMEOUT_MS) != 0) {
            app.failed = true;
        }
    }
    if (app.topbar.platform) {
        if (shell_window_close(&app.topbar, WINDOW_CLOSE_TIMEOUT_MS) != 0) {
            app.failed = true;
        }
    }
    if (app.failed) {
        exit_rc = 1;
    }
    desktop_shell_bind_window(app.shell, NULL, NULL);
    desktop_shell_destroy(app.shell);
    return exit_rc;
}
