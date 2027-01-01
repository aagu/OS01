/* user/gui_catalog_probe/gui_catalog_probe.c — sample GUI app for catalog E2E. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gfx.h>
#include <wm/wm.h>

static volatile int g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static void write_state(int ready, const char *reason, int argc, char **argv,
                        const char *sock, const char *shell_fd_env, int fd_leak,
                        const char *scale, const char *seed, const char *dark,
                        int id_rc1, int id_rc2)
{
    const char *tmp = "/tmp/sample.state.tmp";
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        return;
    }
    fprintf(fp,
            "ready=%d\n"
            "reason=%s\n"
            "pid=%ld\n"
            "argc=%d\n"
            "argv0=%s\n"
            "argv1=%s\n"
            "wm_socket=%s\n"
            "wm_shell_fd_env=%s\n"
            "fd_leak=%d\n"
            "scale=%s\n"
            "theme_seed=%s\n"
            "theme_dark=%s\n"
            "app_id_rc1=%d\n"
            "app_id_rc2=%d\n"
            "app_id_error=%d\n"
            "title1=sh\n"
            "title2=other\n"
            "mapped=%d\n",
            ready,
            reason ? reason : "",
            (long)getpid(),
            argc,
            (argc > 0 && argv && argv[0]) ? argv[0] : "",
            (argc > 1 && argv && argv[1]) ? argv[1] : "",
            sock ? sock : "",
            shell_fd_env ? "set" : "unset",
            fd_leak,
            scale ? scale : "",
            seed ? seed : "",
            dark ? dark : "",
            id_rc1,
            id_rc2,
            (id_rc1 != 0 || id_rc2 != 0) ? 1 : 0,
            ready ? 1 : 0);
    fclose(fp);
    (void)rename(tmp, "/tmp/sample.state");
}

int main(int argc, char **argv)
{
    const char *sock = getenv("WM_SOCKET");
    if (!sock || sock[0] == '\0') {
        sock = "/tmp/wm.sock";
    }
    const char *shell_fd_env = getenv("WM_SHELL_FD");
    const char *scale = getenv("OS01_SCALE");
    const char *seed = getenv("OS01_THEME_SEED");
    const char *dark = getenv("OS01_THEME_DARK");

    /* Pre-connect isolation check: no privileged or inherited fd >= 3. */
    int fd_leak = 0;
    for (int fd = 3; fd < 64; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) {
            fd_leak++;
        }
    }

    (void)signal(SIGPIPE, SIG_IGN);
    (void)signal(SIGTERM, on_signal);
    (void)signal(SIGINT, on_signal);

    wm_client_t *client = wm_connect(sock, NULL, NULL);
    if (!client) {
        write_state(0, "connect", argc, argv, sock, shell_fd_env, fd_leak,
                    scale, seed, dark, -1, -1);
        return 1;
    }

    wm_surface_t *s1 = wm_surface_create(client, 320u, 180u,
                                         WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                         "sample-probe");
    wm_surface_t *s2 = wm_surface_create(client, 300u, 160u,
                                         WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                         "sample-probe");
    if (!s1 || !s2) {
        write_state(0, "surface", argc, argv, sock, shell_fd_env, fd_leak,
                    scale, seed, dark, -3, -3);
        wm_disconnect(client);
        return 1;
    }

    int rc1 = wm_surface_set_app_id(s1, "sample");
    int rc2 = wm_surface_set_app_id(s2, "sample");
    (void)wm_surface_set_title(s1, "sh");
    (void)wm_surface_set_title(s2, "other");

    wm_buffer_t buf;
    if (wm_surface_acquire_buffer(s1, &buf) == 0) {
        (void)wm_surface_commit(s1, &buf);
    }
    if (wm_surface_acquire_buffer(s2, &buf) == 0) {
        (void)wm_surface_commit(s2, &buf);
    }
    (void)wm_client_roundtrip(client, 2000);

    write_state(1, "ok", argc, argv, sock, shell_fd_env, fd_leak,
                scale, seed, dark, rc1, rc2);

    while (!g_stop && wm_client_is_connected(client)) {
        int fd = wm_client_get_fd(client);
        if (fd < 0) {
            break;
        }
        if (wm_client_has_pending_tx(client)) {
            (void)wm_client_flush(client);
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 200);
        if (pr > 0) {
            if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                break;
            }
            if ((pfd.revents & POLLIN) != 0) {
                if (wm_client_dispatch(client) != 0) {
                    break;
                }
            }
        }
    }

    wm_surface_destroy(s1);
    wm_surface_destroy(s2);
    if (wm_client_is_connected(client)) {
        (void)wm_client_flush(client);
    }
    wm_disconnect(client);
    return 0;
}
