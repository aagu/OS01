#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <wm/wm.h>
#include <wm/wm_proto.h>

#include "wm_wallpaper.h"

#define WM_WALLPAPER_BG_COLOR 0x001B2838u

static volatile int g_stop = 0;

static void handle_stop_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}

typedef struct wp_client_state {
    bool error_seen;
    bool disconnected;
    wm_evt_error_t last_error;
} wp_client_state_t;

static void on_error(wm_client_t *client, uint32_t object_id,
                     const wm_evt_error_t *ev, void *user_data)
{
    (void)client;
    (void)object_id;
    wp_client_state_t *st = (wp_client_state_t *)user_data;
    if (st) {
        st->error_seen = true;
        if (ev) {
            st->last_error = *ev;
        }
    }
}

static void on_disconnect(wm_client_t *client, int err, void *user_data)
{
    (void)client;
    (void)err;
    wp_client_state_t *st = (wp_client_state_t *)user_data;
    if (st) {
        st->disconnected = true;
    }
}

int main(int argc, char **argv)
{
    const char *socket_path = NULL;
    const char *wallpaper_path = WM_DEFAULT_WALLPAPER_PATH;
    const char *mode_str = "cover";
    bool explicit_path = false;
    int parent_fd = -1;
    wm_wallpaper_mode_t mode = WM_WALLPAPER_COVER;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            socket_path = argv[++i];
        } else if (strcmp(argv[i], "--wallpaper") == 0 && i + 1 < argc) {
            wallpaper_path = argv[++i];
        } else if (strcmp(argv[i], "--wallpaper-mode") == 0 && i + 1 < argc) {
            mode_str = argv[++i];
        } else if (strcmp(argv[i], "--explicit") == 0) {
            explicit_path = true;
        } else if (strcmp(argv[i], "--parent-fd") == 0 && i + 1 < argc) {
            char *end = NULL;
            errno = 0;
            long v = strtol(argv[++i], &end, 10);
            if (errno == ERANGE || end == argv[i] || *end != '\0' || v < 0 || v > INT_MAX) {
                fprintf(stderr, "wm_wallpaper: invalid --parent-fd\n");
                return 1;
            }
            parent_fd = (int)v;
        } else {
            fprintf(stderr, "wm_wallpaper: unknown argument '%s'\n", argv[i]);
            return 1;
        }
    }

    if (!socket_path || socket_path[0] == '\0') {
        const char *env_socket = getenv("WM_SOCKET");
        socket_path = (env_socket && env_socket[0] != '\0')
                          ? env_socket
                          : WM_DEFAULT_SOCKET_PATH;
    }
    if (strncmp(socket_path, "tcp://", 6) == 0) {
        fprintf(stderr, "wm_wallpaper: TCP endpoints are not supported\n");
        return 1;
    }
    if (wm_wallpaper_parse_mode(mode_str, &mode) != 0) {
        fprintf(stderr, "wm_wallpaper: invalid mode '%s'\n", mode_str);
        return 1;
    }
    if (parent_fd >= 0) {
        struct pollfd pfd = { .fd = parent_fd, .events = POLLIN };
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 0);
        if (pr < 0 && errno != EINTR) {
            return 1;
        }
        if (pr > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, handle_stop_sig);
    signal(SIGTERM, handle_stop_sig);

    wp_client_state_t st;
    memset(&st, 0, sizeof(st));
    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_error = on_error;
    cbs.on_disconnect = on_disconnect;

    wm_client_t *cli = wm_connect(socket_path, &cbs, &st);
    if (!cli) {
        if (explicit_path) {
            fprintf(stderr, "wm_wallpaper: failed to connect '%s' (errno=%d)\n",
                    socket_path, errno);
        }
        return 1;
    }

    if (!wm_client_has_capability(cli, WM_CAP_LAYERS)) {
        if (explicit_path) {
            fprintf(stderr, "wm_wallpaper: server does not support WM_CAP_LAYERS\n");
        }
        wm_disconnect(cli);
        return 1;
    }

    wm_screen_info_t info;
    if (wm_client_get_screen_info(cli, &info) != 0 ||
        info.width == 0u || info.height == 0u) {
        wm_disconnect(cli);
        return 1;
    }

    wm_wallpaper_t wp;
    wm_wallpaper_init(&wp);
    if (wm_wallpaper_load_file(&wp, wallpaper_path, info.width, info.height,
                               mode, WM_WALLPAPER_BG_COLOR) != 0) {
        if (explicit_path) {
            fprintf(stderr, "wm_wallpaper: failed to load '%s'\n", wallpaper_path);
        }
        wm_wallpaper_free(&wp);
        wm_disconnect(cli);
        return 1;
    }

    wm_surface_t *surf = wm_surface_create_layer(cli, info.width, info.height,
                                                 0u, WM_LAYER_BACKGROUND, 0u,
                                                 "Wallpaper");
    if (!surf) {
        if (explicit_path) {
            fprintf(stderr, "wm_wallpaper: failed to create background surface (errno=%d)\n",
                    errno);
        }
        wm_wallpaper_free(&wp);
        wm_disconnect(cli);
        return 1;
    }

    if (wm_client_roundtrip(cli, 5000) != 0 || st.error_seen || st.disconnected) {
        if (explicit_path) {
            fprintf(stderr, "wm_wallpaper: surface creation rejected (err=%u)\n",
                    st.last_error.code);
        }
        wm_wallpaper_free(&wp);
        wm_surface_destroy(surf);
        wm_disconnect(cli);
        return 1;
    }

    wm_buffer_t buf;
    if (wm_surface_acquire_buffer(surf, &buf) != 0) {
        wm_wallpaper_free(&wp);
        wm_surface_destroy(surf);
        wm_disconnect(cli);
        return 1;
    }

    uint32_t row_bytes = info.width * 4u;
    for (uint32_t y = 0; y < info.height; ++y) {
        uint8_t *dst_row = (uint8_t *)buf.pixels + (size_t)y * (size_t)buf.stride;
        const uint8_t *src_row = (const uint8_t *)wp.pixels + (size_t)y * (size_t)row_bytes;
        memcpy(dst_row, src_row, row_bytes);
    }
    wm_wallpaper_free(&wp);

    wm_rect_t full = { 0u, 0u, info.width, info.height };
    (void)wm_surface_damage(surf, &full, 1u);
    if (wm_surface_commit(surf, &buf) != 0 || wm_client_flush(cli) != 0) {
        wm_surface_destroy(surf);
        wm_disconnect(cli);
        return 1;
    }

    while (!g_stop && !st.disconnected && !st.error_seen && wm_client_is_connected(cli)) {
        struct pollfd pfds[2];
        nfds_t nfds = 1;
        memset(pfds, 0, sizeof(pfds));
        pfds[0].fd = wm_client_get_fd(cli);
        pfds[0].events = POLLIN | (wm_client_has_pending_tx(cli) ? POLLOUT : 0);
        if (parent_fd >= 0) {
            pfds[1].fd = parent_fd;
            pfds[1].events = POLLIN;
            nfds = 2;
        }

        int pr = poll(pfds, nfds, -1);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (parent_fd >= 0 && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0) {
            if (pfds[1].revents & POLLIN) {
                char drain;
                if (read(parent_fd, &drain, 1) <= 0) {
                    break;
                }
            } else {
                break;
            }
        }
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            break;
        }
        if ((pfds[0].revents & POLLOUT) != 0) {
            if (wm_client_flush(cli) < 0 && errno != EAGAIN) {
                break;
            }
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            if (wm_client_dispatch(cli) < 0) {
                break;
            }
        }
    }

    wm_surface_destroy(surf);
    wm_disconnect(cli);
    return (st.error_seen) ? 1 : 0;
}
