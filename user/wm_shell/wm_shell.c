#include "shell_apps.h"
#include "shell_cli.h"
#include "shell_wm_bridge.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static volatile int g_stop = 0;
static volatile int g_child_exited = 0;

static void on_stop_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void on_sigchld(int sig)
{
    (void)sig;
    g_child_exited = 1;
}

static int is_again_err(int err)
{
#ifdef EWOULDBLOCK
    return err == EAGAIN || err == EWOULDBLOCK;
#else
    return err == EAGAIN;
#endif
}

static uint64_t now_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ull;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000l);
}

int main(int argc, char **argv)
{
    shell_cli_config_t cfg;
    char sock_path[SHELL_SOCKET_MAX];
    int priv_fd = -1;
    int fd_rc;

    if (shell_cli_parse(argc, argv, &cfg) != 0) {
        fprintf(stderr,
                "usage: wm_shell [--shell-fd <N> | --socket <path>] "
                "[--seed <sage|slate|orchid|clay>] [--dark|--light] "
                "[--high-contrast] [--wallpaper <path>|--no-wallpaper] "
                "[--wallpaper-mode <cover|contain|center|stretch>] [--probe <path>]\n");
        return 1;
    }

    fd_rc = shell_cli_resolve_shell_fd(&cfg, getenv("WM_SHELL_FD"), &priv_fd);
    if (fd_rc < 0) {
        fprintf(stderr, "wm_shell: invalid --shell-fd / WM_SHELL_FD\n");
        return 1;
    }

    sock_path[0] = '\0';
    if (shell_cli_resolve_socket(&cfg, getenv("WM_SOCKET"), sock_path, sizeof(sock_path)) != 0) {
        fprintf(stderr, "wm_shell: invalid WM socket path\n");
        return 1;
    }

    uint32_t scale_pct = shell_cli_resolve_scale_pct(getenv("OS01_SCALE"));

    signal(SIGINT, on_stop_signal);
    signal(SIGTERM, on_stop_signal);
    signal(SIGCHLD, on_sigchld);
    signal(SIGPIPE, SIG_IGN);

    shell_wm_bridge_t bridge;
    if (shell_wm_bridge_init(&bridge, &cfg, priv_fd, sock_path, scale_pct,
                             SHELL_BUDGET_MAX_BYTES) != 0) {
        fprintf(stderr, "wm_shell: failed to connect to WM (errno=%d)\n", errno);
        return 1;
    }

    uint64_t last_sys_ms = 0ull;
    while (!g_stop && !bridge.disconnected && wm_client_is_connected(bridge.client)) {
        uint64_t now_ms = now_monotonic_ms();
        if (last_sys_ms == 0ull || now_ms - last_sys_ms >= 2000ull) {
            shell_wm_bridge_refresh_system(&bridge, now_ms);
            last_sys_ms = now_ms;
        }
        if (g_child_exited) {
            g_child_exited = 0;
            bool app_exit_127 = false;
            (void)shell_apps_reap_children(&app_exit_127);
            if (app_exit_127) {
                shell_state_show_snackbar(&bridge.state, "应用退出（127）", now_ms);
            }
        }
        if (shell_wm_bridge_step(&bridge, now_ms) != 0) {
            break;
        }

        int wfd = wm_client_get_fd(bridge.client);
        if (wfd < 0) {
            break;
        }
        struct pollfd pfd;
        pfd.fd = wfd;
        pfd.events = POLLIN | (wm_client_has_pending_tx(bridge.client) ? POLLOUT : 0);
        pfd.revents = 0;

        int prc = poll(&pfd, 1, 500);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (prc > 0) {
            if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                break;
            }
            if ((pfd.revents & POLLOUT) != 0) {
                if (wm_client_flush(bridge.client) != 0 && !is_again_err(errno)) {
                    break;
                }
            }
            if ((pfd.revents & POLLIN) != 0) {
                if (wm_client_dispatch(bridge.client) != 0 && !is_again_err(errno)) {
                    break;
                }
            }
        }
    }

    shell_wm_bridge_shutdown(&bridge);
    bool ignored_127 = false;
    (void)shell_apps_reap_children(&ignored_127);
    return 0;
}
