/*
 * user/setscale/setscale.c — Unified runtime HiDPI scale switcher for OS01.
 *
 * Usage:
 *   setscale get [--wm | --tty | --all] [--socket <wm>] [--ctl-socket <tty>]
 *   setscale <100|125|150|200|up|down|reset> [--wm | --tty | --all | --osc]
 *            [--socket <wm>] [--ctl-socket <tty>]
 */

#include <wm/wm.h>
#include <wm/wm_scale.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define SETSCALE_DEFAULT_TTY_SOCK "/tmp/terminal-tty1.sock"

typedef enum {
    TARGET_AUTO = 0,
    TARGET_WM,
    TARGET_TTY,
    TARGET_ALL,
    TARGET_OSC
} setscale_target_t;

typedef enum {
    ACTION_GET = 0,
    ACTION_SET,
    ACTION_UP,
    ACTION_DOWN,
    ACTION_RESET
} setscale_action_t;

static void print_usage(FILE *out)
{
    fprintf(out,
            "Usage:\n"
            "  setscale get [--wm | --tty | --all] [--socket <wm>] [--ctl-socket <tty>]\n"
            "  setscale <100|125|150|200|up|down|reset> [--wm | --tty | --all | --osc]\n"
            "           [--socket <wm>] [--ctl-socket <tty>]\n");
}

static bool tty_ctl_exchange(const char *sock_path, const char *req,
                             char *resp, size_t resp_cap)
{
    if (!sock_path || !req || !resp || resp_cap < 2u) return false;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(sock_path);
    if (plen >= sizeof(addr.sun_path)) {
        close(fd);
        return false;
    }
    memcpy(addr.sun_path, sock_path, plen + 1u);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return false;
    }

    size_t rlen = strlen(req);
    size_t off = 0u;
    while (off < rlen) {
        ssize_t w = write(fd, req + off, rlen - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        off += (size_t)w;
    }

    size_t got = 0u;
    while (got + 1u < resp_cap) {
        ssize_t r = read(fd, resp + got, resp_cap - 1u - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (r == 0) break;
        got += (size_t)r;
        if (memchr(resp, '\n', got) != NULL) break;
    }
    close(fd);
    resp[got] = '\0';
    while (got > 0u && (resp[got - 1u] == '\n' || resp[got - 1u] == '\r')) {
        resp[--got] = '\0';
    }
    return got > 0u;
}

static bool apply_tty(const char *tty_sock, setscale_action_t action,
                      const char *raw_arg, bool quiet_not_found)
{
    char req[64];
    char resp[128];
    if (action == ACTION_GET) {
        snprintf(req, sizeof(req), "get\n");
    } else {
        snprintf(req, sizeof(req), "scale %s\n", raw_arg);
    }

    if (!tty_ctl_exchange(tty_sock, req, resp, sizeof(resp))) {
        if (!quiet_not_found) {
            fprintf(stderr, "setscale: tty control socket unavailable (%s)\n", tty_sock);
        }
        return false;
    }

    if (strncmp(resp, "ok ", 3) == 0) {
        printf("tty: %s\n", resp + 3);
        return true;
    }
    fprintf(stderr, "setscale: tty error: %s\n", resp);
    return false;
}

static uint32_t resolve_wm_scale(uint32_t current_pct, setscale_action_t action, uint32_t explicit_pct)
{
    switch (action) {
    case ACTION_SET:   return explicit_pct;
    case ACTION_UP:    return wm_scale_step(current_pct, +1);
    case ACTION_DOWN:  return wm_scale_step(current_pct, -1);
    case ACTION_RESET: return WM_SCALE_PCT_100;
    default:           return current_pct;
    }
}

static bool apply_wm(const char *wm_sock, setscale_action_t action,
                     uint32_t explicit_pct, bool quiet_not_found)
{
    wm_client_t *c = wm_connect(wm_sock, NULL, NULL);
    if (!c) {
        if (!quiet_not_found) {
            fprintf(stderr, "setscale: wm socket unavailable (%s)\n",
                    wm_sock ? wm_sock : WM_DEFAULT_SOCKET_PATH);
        }
        return false;
    }

    wm_screen_info_t info;
    wm_client_get_screen_info(c, &info);
    uint32_t cur_pct = wm_scale_is_valid(info.scale_pct) ? info.scale_pct : WM_SCALE_PCT_100;

    if (action == ACTION_GET) {
        printf("wm: %u %ux%u\n", cur_pct, info.width, info.height);
        wm_disconnect(c);
        return true;
    }

    uint32_t target_pct = resolve_wm_scale(cur_pct, action, explicit_pct);
    int rc = wm_client_set_scale(c, target_pct);
    if (rc != 0) {
        fprintf(stderr, "setscale: wm_client_set_scale(%u) failed (%d)\n", target_pct, rc);
        wm_disconnect(c);
        return false;
    }
    /* Wait briefly for server to process before disconnecting cleanly. */
    (void)wm_client_roundtrip(c, 500);
    printf("wm: %u\n", target_pct);
    wm_disconnect(c);
    return true;
}

static bool apply_osc(const char *raw_arg)
{
    printf("\x1b]701;scale=%s\x07", raw_arg);
    fflush(stdout);
    return true;
}

int setscale_main(int argc, char **argv)
{
    setscale_target_t target = TARGET_AUTO;
    const char *wm_sock = NULL;
    const char *tty_sock = SETSCALE_DEFAULT_TTY_SOCK;
    const char *cmd = NULL;

    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            print_usage(stdout);
            return 0;
        } else if (strcmp(a, "--wm") == 0) {
            target = TARGET_WM;
        } else if (strcmp(a, "--tty") == 0) {
            target = TARGET_TTY;
        } else if (strcmp(a, "--all") == 0) {
            target = TARGET_ALL;
        } else if (strcmp(a, "--osc") == 0) {
            target = TARGET_OSC;
        } else if (strcmp(a, "--socket") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "setscale: --socket requires a path\n");
                return 2;
            }
            wm_sock = argv[++i];
        } else if (strcmp(a, "--ctl-socket") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "setscale: --ctl-socket requires a path\n");
                return 2;
            }
            tty_sock = argv[++i];
        } else if (a[0] == '-') {
            fprintf(stderr, "setscale: unknown option '%s'\n", a);
            print_usage(stderr);
            return 2;
        } else if (!cmd) {
            cmd = a;
        } else {
            fprintf(stderr, "setscale: unexpected argument '%s'\n", a);
            return 2;
        }
    }

    if (!cmd) {
        print_usage(stderr);
        return 2;
    }

    setscale_action_t action = ACTION_GET;
    uint32_t explicit_pct = 0u;
    const char *raw_arg = cmd;

    if (strcmp(cmd, "get") == 0) {
        action = ACTION_GET;
    } else if (strcmp(cmd, "up") == 0) {
        action = ACTION_UP;
    } else if (strcmp(cmd, "down") == 0) {
        action = ACTION_DOWN;
    } else if (strcmp(cmd, "reset") == 0) {
        action = ACTION_RESET;
    } else if (wm_scale_parse(cmd, &explicit_pct)) {
        action = ACTION_SET;
    } else {
        fprintf(stderr, "setscale: invalid scale '%s' (expected 100|125|150|200|up|down|reset|get)\n", cmd);
        return 2;
    }

    if (target == TARGET_OSC) {
        if (action == ACTION_GET) {
            fprintf(stderr, "setscale: --osc does not support 'get'\n");
            return 2;
        }
        return apply_osc(raw_arg) ? 0 : 1;
    }

    if (target == TARGET_WM) {
        return apply_wm(wm_sock, action, explicit_pct, false) ? 0 : 1;
    }

    if (target == TARGET_TTY) {
        return apply_tty(tty_sock, action, raw_arg, false) ? 0 : 1;
    }

    if (target == TARGET_ALL) {
        bool ok_wm = apply_wm(wm_sock, action, explicit_pct, true);
        bool ok_tty = apply_tty(tty_sock, action, raw_arg, true);
        if (!ok_wm && !ok_tty) {
            fprintf(stderr, "setscale: neither wm nor tty control socket is reachable\n");
            return 1;
        }
        return 0;
    }

    /* TARGET_AUTO: try WM first, then TTY control socket */
    if (apply_wm(wm_sock, action, explicit_pct, true)) {
        return 0;
    }
    if (apply_tty(tty_sock, action, raw_arg, true)) {
        return 0;
    }
    fprintf(stderr, "setscale: no active wm or tty control socket found\n");
    return 1;
}

#ifndef SETSCALE_NO_MAIN
int main(int argc, char **argv)
{
    return setscale_main(argc, argv);
}
#endif
