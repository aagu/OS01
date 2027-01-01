#include "wm_server.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#if defined(__has_include)
#if __has_include(<netinet/tcp.h>)
#include <netinet/tcp.h>
#endif
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef EWOULDBLOCK
#define EWOULDBLOCK EAGAIN
#endif

static uint8_t g_wm_lz4_scratch[WM_PIXEL_TILE_MAX_RAW];

typedef struct wm_srv_dispatch_ctx {
    wm_server_t *srv;
    uint32_t     client_idx;
} wm_srv_dispatch_ctx_t;

static int parse_ipv4(const char *str, struct in_addr *out)
{
    uint32_t octets[4];
    const char *p = str;

    if (!str || !out) {
        return -1;
    }
    if (strcmp(str, "localhost") == 0) {
        out->s_addr = htonl(INADDR_LOOPBACK);
        return 0;
    }
    for (int i = 0; i < 4; ++i) {
        unsigned val = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            val = val * 10u + (unsigned)(*p - '0');
            if (val > 255u) {
                return -1;
            }
            p++;
            digits++;
        }
        if (digits == 0) {
            return -1;
        }
        octets[i] = val;
        if (i < 3) {
            if (*p != '.') {
                return -1;
            }
            p++;
        }
    }
    if (*p != '\0') {
        return -1;
    }
    out->s_addr = htonl((octets[0] << 24) | (octets[1] << 16) |
                        (octets[2] << 8) | octets[3]);
    return 0;
}

static void unmap_slot_acct(wm_shm_slot_t *s, wm_client_conn_t *c)
{
    if (s && s->mapped) {
        if (s->is_inline && c) {
            if (c->inline_bytes_total >= (uint64_t)s->byte_size) {
                c->inline_bytes_total -= (uint64_t)s->byte_size;
            } else {
                c->inline_bytes_total = 0u;
            }
        }
        if (s->addr && s->byte_size > 0u) {
            munmap(s->addr, s->byte_size);
        }
    }
    if (s) {
        memset(s, 0, sizeof(*s));
    }
}

static void unmap_window_shm(wm_win_shm_state_t *st, wm_client_conn_t *c)
{
    if (!st) {
        return;
    }
    unmap_slot_acct(&st->slots[0], c);
    unmap_slot_acct(&st->slots[1], c);
    unmap_slot_acct(&st->pending_slots[0], c);
    unmap_slot_acct(&st->pending_slots[1], c);
    memset(st, 0, sizeof(*st));
}

static void close_all_rx_fds(wm_client_conn_t *c)
{
    if (!c) {
        return;
    }
    for (size_t i = 0; i < c->rx_fd_count; ++i) {
        if (c->rx_fds[i].fd >= 0) {
            close(c->rx_fds[i].fd);
            c->rx_fds[i].fd = -1;
        }
    }
    c->rx_fd_count = 0u;
}

static int pop_rx_fd_for_frame(wm_client_conn_t *c, size_t frame_start)
{
    if (!c || c->rx_fd_count == 0u) {
        return -1;
    }
    /* On SOCK_STREAM (POSIX/Linux/OS01), an SCM_RIGHTS fd arrives at or
     * before byte 0 of its frame (preceding non-fd bytes may coalesce into
     * the same recvmsg), never after frame_start. */
    if (c->rx_fds[0].rx_offset > frame_start) {
        return -1;
    }
    int fd = c->rx_fds[0].fd;
    if (c->rx_fd_count > 1u) {
        memmove(&c->rx_fds[0], &c->rx_fds[1],
                (c->rx_fd_count - 1u) * sizeof(c->rx_fds[0]));
    }
    c->rx_fd_count--;
    return fd;
}

static void queue_release_event(wm_win_shm_state_t *st, uint32_t buffer_id, uint32_t buffer_gen)
{
    if (!st || buffer_gen == 0u) {
        return;
    }
    for (size_t i = 0; i < st->pending_release_count; ++i) {
        if (st->pending_release[i].buffer_id == buffer_id &&
            st->pending_release[i].buffer_gen == buffer_gen) {
            return;
        }
    }
    if (st->pending_release_count < WM_PENDING_RELEASE_CAP) {
        st->pending_release[st->pending_release_count++] = (wm_evt_buffer_release_t){
            .buffer_id = buffer_id,
            .buffer_gen = buffer_gen,
        };
    }
}

static uint16_t client_tx_version(const wm_client_conn_t *c)
{
    return (c && c->chan.negotiated_version == WM_PROTO_VERSION_V2)
               ? WM_PROTO_VERSION_V2
               : WM_PROTO_VERSION;
}

static void queue_raw_frame(wm_server_t *srv, uint32_t client_idx,
                            const uint8_t *frame, size_t frame_len)
{
    if (!srv || !frame || frame_len == 0u || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use || c->drop_requested) {
        return;
    }
    if (c->tx_len + frame_len > WM_CLIENT_TX_CAP) {
        /* Try flushing once before declaring slow-client overflow */
        wm_server_flush_client(srv, client_idx);
        if (!c->in_use || c->drop_requested || c->tx_len + frame_len > WM_CLIENT_TX_CAP) {
            c->drop_requested = true;
            return;
        }
    }
    memcpy(c->tx_buf + c->tx_len, frame, frame_len);
    c->tx_len += frame_len;
}

static void send_error(wm_server_t *srv, uint32_t client_idx,
                       uint32_t object_id, wm_err_t code,
                       uint32_t req_type, uint32_t detail)
{
    if (!srv || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    wm_evt_error_t err = {
        .code = (uint32_t)code,
        .req_type = req_type,
        .detail = detail,
        .reserved = 0,
    };
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_error(frame, sizeof(frame), client_tx_version(c),
                                  object_id, &err, &out_len) == 0) {
        queue_raw_frame(srv, client_idx, frame, out_len);
    }
}

/* Scene callbacks */
static void ops_emit_configure(void *ctx, const wm_window_t *win,
                               const wm_evt_configure_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || !evt || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_configure(frame, sizeof(frame),
                                      client_tx_version(&srv->clients[win->client_idx]),
                                      win->surface_id, evt, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

static void ops_emit_key(void *ctx, const wm_window_t *win,
                         const wm_evt_key_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || !evt || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_key(frame, sizeof(frame),
                                client_tx_version(&srv->clients[win->client_idx]),
                                win->surface_id, evt, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

static void ops_emit_pointer(void *ctx, const wm_window_t *win,
                             const wm_evt_pointer_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || !evt || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_pointer(frame, sizeof(frame),
                                    client_tx_version(&srv->clients[win->client_idx]),
                                    win->surface_id, evt, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

static void ops_emit_focus(void *ctx, const wm_window_t *win,
                           const wm_evt_focus_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || !evt || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_focus(frame, sizeof(frame),
                                  client_tx_version(&srv->clients[win->client_idx]),
                                  win->surface_id, evt, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

static void ops_emit_grab_state(void *ctx, const wm_window_t *win,
                                const wm_evt_grab_state_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || !evt || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_grab_state(frame, sizeof(frame),
                                       client_tx_version(&srv->clients[win->client_idx]),
                                       win->surface_id, evt, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

static void ops_emit_close(void *ctx, const wm_window_t *win)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    uint8_t frame[32];
    size_t out_len = 0;
    if (wm_proto_encode_evt_close(frame, sizeof(frame),
                                  client_tx_version(&srv->clients[win->client_idx]),
                                  win->surface_id, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

static void ops_emit_dismiss(void *ctx, const wm_window_t *win, uint32_t reason)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || !win || win->client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_evt_dismiss_t ev = {
        .reason = reason,
        .reserved = 0u,
    };
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_evt_dismiss_t)];
    size_t out_len = 0;
    if (wm_proto_encode_evt_dismiss(frame, sizeof(frame),
                                    client_tx_version(&srv->clients[win->client_idx]),
                                    win->surface_id, &ev, &out_len) == 0) {
        queue_raw_frame(srv, win->client_idx, frame, out_len);
    }
}

_Static_assert((uint32_t)WM_SHELL_MODE_FLOATING    == (uint32_t)WM_WIN_MODE_FLOATING,    "mode enum");
_Static_assert((uint32_t)WM_SHELL_MODE_MAXIMIZED   == (uint32_t)WM_WIN_MODE_MAXIMIZED,   "mode enum");
_Static_assert((uint32_t)WM_SHELL_MODE_TILED_LEFT  == (uint32_t)WM_WIN_MODE_TILED_LEFT,  "mode enum");
_Static_assert((uint32_t)WM_SHELL_MODE_TILED_RIGHT == (uint32_t)WM_WIN_MODE_TILED_RIGHT, "mode enum");
_Static_assert((uint32_t)WM_SHELL_MODE_FULLSCREEN  == (uint32_t)WM_WIN_MODE_FULLSCREEN,  "mode enum");
_Static_assert((uint32_t)WM_SHELL_HK_LAUNCHER      == (uint32_t)WM_SHELL_HOTKEY_LAUNCHER, "hotkey enum");
_Static_assert((uint32_t)WM_SHELL_HK_OVERVIEW      == (uint32_t)WM_SHELL_HOTKEY_OVERVIEW, "hotkey enum");

static void ops_on_shell_hotkey(void *ctx, wm_shell_hotkey_t hk)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv || srv->shell_client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[srv->shell_client_idx];
    if (!c->in_use || !c->greeted || c->drop_requested ||
        (c->chan.negotiated_caps & WM_CAP_SHELL_MGMT) == 0u) {
        return;
    }
    wm_evt_shell_hotkey_t ev = {
        .hotkey = (uint32_t)hk,
        .reserved = 0u,
    };
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_evt_shell_hotkey_t)];
    size_t out_len = 0;
    if (wm_proto_encode_evt_shell_hotkey(frame, sizeof(frame),
                                         client_tx_version(c), 0u,
                                         &ev, &out_len) == 0) {
        queue_raw_frame(srv, srv->shell_client_idx, frame, out_len);
    }
}

static void ops_on_shell_windows_changed(void *ctx)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (!srv) {
        return;
    }
    if (srv->shell_client_idx < WM_MAX_CLIENTS) {
        srv->shell_list_dirty = true;
    }
}

static void ops_on_window_destroy(void *ctx, wm_window_t *win)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    if (win->handle >= 1u && win->handle <= WM_MAX_WINDOWS) {
        wm_client_conn_t *c = (win->client_idx < WM_MAX_CLIENTS)
                                  ? &srv->clients[win->client_idx]
                                  : NULL;
        unmap_window_shm(&srv->win_shm[win->handle - 1u], c);
    }
}

static void send_theme_changed_to(wm_server_t *srv, uint32_t client_idx)
{
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use || !c->greeted || c->drop_requested ||
        (c->chan.negotiated_caps & WM_CAP_THEME) == 0u) {
        return;
    }
    wm_evt_theme_changed_t ev = {
        .generation    = srv->theme_generation,
        .theme_seed    = srv->scene.theme_seed,
        .dark_mode     = srv->scene.dark_mode ? 1u : 0u,
        .scale_pct     = srv->scene.scale_pct,
        .form_factor   = (uint32_t)srv->scene.form_factor,
        .focus_ring_dp = (uint32_t)srv->scene.focus_ring_dp,
    };
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_evt_theme_changed_t)];
    size_t out_len = 0u;
    if (wm_proto_encode_evt_theme_changed(frame, sizeof(frame),
                                          client_tx_version(c), 0u,
                                          &ev, &out_len) == 0) {
        queue_raw_frame(srv, client_idx, frame, out_len);
    }
}

static void broadcast_theme_changed(wm_server_t *srv)
{
    if (!srv) {
        return;
    }
    srv->theme_generation++;
    if (srv->theme_generation == 0u) {
        srv->theme_generation = 1u;
    }
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        send_theme_changed_to(srv, i);
    }
}

static void ops_on_scale_request(void *ctx, uint32_t new_scale_pct)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    (void)wm_server_set_scale(srv, new_scale_pct);
}

bool wm_server_set_scale(wm_server_t *srv, uint32_t new_scale_pct)
{
    if (!srv || !wm_scene_set_scale(&srv->scene, new_scale_pct)) {
        return false;
    }

    uint32_t lw = wm_scale_to_logical_floor_u32((uint32_t)srv->scene.screen_w,
                                               srv->scene.scale_pct);
    uint32_t lh = wm_scale_to_logical_floor_u32((uint32_t)srv->scene.screen_h,
                                               srv->scene.scale_pct);
    wm_evt_output_scale_t sev = {
        .scale_pct = srv->scene.scale_pct,
        .logical_width = lw,
        .logical_height = lh,
        .phys_width = (uint32_t)srv->scene.screen_w,
        .phys_height = (uint32_t)srv->scene.screen_h,
        .reserved = 0u,
    };
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        wm_client_conn_t *c = &srv->clients[i];
        if (!c->in_use || !c->greeted || c->drop_requested ||
            (c->chan.negotiated_caps & WM_CAP_SCALE) == 0u) {
            continue;
        }
        uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_evt_output_scale_t)];
        size_t out_len = 0u;
        if (wm_proto_encode_evt_output_scale(frame, sizeof(frame),
                                             client_tx_version(c), 0u,
                                             &sev, &out_len) == 0) {
            queue_raw_frame(srv, i, frame, out_len);
        }
    }
    broadcast_theme_changed(srv);
    srv->shell_list_dirty = true;
    return true;
}

void wm_server_init_scaled(wm_server_t *srv, int32_t phys_w, int32_t phys_h,
                           uint32_t scale_pct)
{
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    srv->tcp_listen_fd = -1;
    srv->shell_client_idx = WM_MAX_CLIENTS;
    srv->theme_generation = 1u;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        srv->clients[i].fd = -1;
    }
    wm_scene_ops_t ops = {
        .emit_configure = ops_emit_configure,
        .emit_key = ops_emit_key,
        .emit_pointer = ops_emit_pointer,
        .emit_focus = ops_emit_focus,
        .emit_grab_state = ops_emit_grab_state,
        .emit_close = ops_emit_close,
        .on_window_destroy = ops_on_window_destroy,
        .on_shell_hotkey = ops_on_shell_hotkey,
        .emit_dismiss = ops_emit_dismiss,
        .on_shell_windows_changed = ops_on_shell_windows_changed,
        .on_scale_request = ops_on_scale_request,
    };
    wm_scene_init_scaled(&srv->scene, phys_w, phys_h, scale_pct, &ops, srv);
}

void wm_server_init(wm_server_t *srv, int32_t screen_w, int32_t screen_h)
{
    wm_server_init_scaled(srv, screen_w, screen_h, WM_SCALE_PCT_100);
}

int wm_server_listen(wm_server_t *srv, const char *sock_path)
{
    if (!srv || !sock_path || sock_path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    size_t plen = strlen(sock_path);
    struct sockaddr_un addr;
    if (plen >= sizeof(addr.sun_path) || plen >= sizeof(srv->sock_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    unlink(sock_path);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, plen + 1u);

    if (bind(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 16) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }

    srv->listen_fd = fd;
    memcpy(srv->sock_path, sock_path, plen + 1u);
    return 0;
}

int wm_server_listen_tcp(wm_server_t *srv, const char *host_port)
{
    if (!srv || !host_port || host_port[0] == '\0') {
        errno = EINVAL;
        return -1;
    }

    const char *colon = strrchr(host_port, ':');
    if (!colon || colon == host_port || colon[1] == '\0') {
        errno = EINVAL;
        return -1;
    }

    char host[64];
    size_t host_len = (size_t)(colon - host_port);
    if (host_len >= sizeof(host)) {
        errno = EINVAL;
        return -1;
    }
    memcpy(host, host_port, host_len);
    host[host_len] = '\0';

    unsigned long port_ul = 0;
    for (const char *p = colon + 1; *p != '\0'; ++p) {
        if (*p < '0' || *p > '9') {
            errno = EINVAL;
            return -1;
        }
        port_ul = port_ul * 10u + (unsigned long)(*p - '0');
        if (port_ul > 65535u) {
            errno = EINVAL;
            return -1;
        }
    }

    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)port_ul);
    if (parse_ipv4(host, &sin.sin_addr) != 0) {
        errno = EINVAL;
        return -1;
    }

    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    if (bind(fd, (const struct sockaddr *)&sin, sizeof(sin)) != 0 ||
        listen(fd, 16) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }

    struct sockaddr_in bound;
    socklen_t blen = sizeof(bound);
    memset(&bound, 0, sizeof(bound));
    if (getsockname(fd, (struct sockaddr *)&bound, &blen) == 0) {
        srv->tcp_listen_port = ntohs(bound.sin_port);
    } else {
        srv->tcp_listen_port = (uint16_t)port_ul;
    }

    if (srv->tcp_listen_fd >= 0) {
        close(srv->tcp_listen_fd);
    }
    srv->tcp_listen_fd = fd;
    strncpy(srv->tcp_bind_addr, host_port, sizeof(srv->tcp_bind_addr) - 1u);
    srv->tcp_bind_addr[sizeof(srv->tcp_bind_addr) - 1u] = '\0';
    return 0;
}

void wm_server_shutdown(wm_server_t *srv)
{
    if (!srv) {
        return;
    }
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (srv->clients[i].in_use) {
            wm_server_drop_client(srv, i);
        }
    }
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    if (srv->tcp_listen_fd >= 0) {
        close(srv->tcp_listen_fd);
        srv->tcp_listen_fd = -1;
    }
    srv->tcp_listen_port = 0u;
    srv->tcp_bind_addr[0] = '\0';
    if (srv->sock_path[0] != '\0') {
        unlink(srv->sock_path);
        srv->sock_path[0] = '\0';
    }
}

void wm_server_accept_pending(wm_server_t *srv)
{
    if (!srv || srv->listen_fd < 0) {
        return;
    }
    for (;;) {
        int cfd = accept(srv->listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;
            }
            break;
        }

        int fl = fcntl(cfd, F_GETFL, 0);
        if (fl >= 0) {
            (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
        }
        (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);

        struct ucred cred;
        socklen_t clen = sizeof(cred);
        memset(&cred, 0, sizeof(cred));
        if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0 ||
            cred.pid <= 0) {
            close(cfd);
            continue;
        }

        uint32_t slot = WM_MAX_CLIENTS;
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (!srv->clients[i].in_use) {
                slot = i;
                break;
            }
        }
        if (slot == WM_MAX_CLIENTS) {
            close(cfd);
            continue;
        }

        wm_client_conn_t *c = &srv->clients[slot];
        memset(c, 0, sizeof(*c));
        c->in_use = true;
        c->is_tcp = false;
        c->fd = cfd;
        c->peer_pid = (uint32_t)cred.pid;
        c->rx_ptr = c->rx_buf;
        c->rx_cap = WM_CLIENT_RX_CAP;
        c->chan.transport = WM_PROTO_TRANSPORT_UNIX;
        c->chan.greeted = 0u;
        c->chan.negotiated_version = WM_PROTO_VERSION;
        c->chan.negotiated_caps = 0u;
    }
}

void wm_server_accept_tcp_pending(wm_server_t *srv)
{
    if (!srv || srv->tcp_listen_fd < 0) {
        return;
    }
    for (;;) {
        int cfd = accept(srv->tcp_listen_fd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;
            }
            break;
        }

        int fl = fcntl(cfd, F_GETFL, 0);
        if (fl >= 0) {
            (void)fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
        }
        (void)fcntl(cfd, F_SETFD, FD_CLOEXEC);
#ifdef TCP_NODELAY
        {
            int one = 1;
            (void)setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        }
#endif

        uint32_t slot = WM_MAX_CLIENTS;
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (!srv->clients[i].in_use) {
                slot = i;
                break;
            }
        }
        if (slot == WM_MAX_CLIENTS) {
            close(cfd);
            continue;
        }

        uint8_t *rx_buf = (uint8_t *)malloc(WM_CLIENT_V2_RX_CAP);
        if (!rx_buf) {
            close(cfd);
            continue;
        }

        wm_client_conn_t *c = &srv->clients[slot];
        memset(c, 0, sizeof(*c));
        c->in_use = true;
        c->is_tcp = true;
        c->fd = cfd;
        c->peer_pid = 0u;
        c->v2_rx_buf = rx_buf;
        c->v2_rx_cap = WM_CLIENT_V2_RX_CAP;
        c->rx_ptr = rx_buf;
        c->rx_cap = WM_CLIENT_V2_RX_CAP;
        c->chan.transport = WM_PROTO_TRANSPORT_TCP;
        c->chan.greeted = 0u;
        c->chan.negotiated_version = WM_PROTO_VERSION;
        c->chan.negotiated_caps = 0u;
    }
}

bool wm_server_fd_is_stream_socket(int fd)
{
    if (fd < 0) {
        return false;
    }
#ifdef SO_TYPE
    int stype = 0;
    socklen_t slen = sizeof(stype);
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &stype, &slen) == 0) {
        return stype == SOCK_STREAM;
    }
    if (errno != ENOPROTOOPT
#ifdef EOPNOTSUPP
        && errno != EOPNOTSUPP
#endif
    ) {
        return false;
    }
#endif
#ifdef SO_PEERCRED
    struct ucred cred;
    socklen_t clen = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0) {
        return true;
    }
    if (errno != ENOPROTOOPT
#ifdef EOPNOTSUPP
        && errno != EOPNOTSUPP
#endif
    ) {
        return false;
    }
#endif
    int so_err = 0;
    socklen_t elen = sizeof(so_err);
    return getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0;
}

int wm_server_attach_privileged_fd(wm_server_t *srv, int fd)
{
    if (!srv || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (srv->shell_client_idx != WM_MAX_CLIENTS) {
        errno = EBUSY;
        return -1;
    }
    if (!wm_server_fd_is_stream_socket(fd)) {
        errno = ENOTSOCK;
        return -1;
    }
    uint32_t slot = WM_MAX_CLIENTS;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (!srv->clients[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot == WM_MAX_CLIENTS) {
        errno = EMFILE;
        return -1;
    }

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    uint32_t peer_pid = 0u;
    struct ucred cred;
    socklen_t clen = sizeof(cred);
    memset(&cred, 0, sizeof(cred));
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0 && cred.pid > 0) {
        peer_pid = (uint32_t)cred.pid;
    }

    wm_client_conn_t *c = &srv->clients[slot];
    memset(c, 0, sizeof(*c));
    c->in_use = true;
    c->is_tcp = false;
    c->is_privileged_shell = true;
    c->fd = fd;
    c->peer_pid = peer_pid;
    c->rx_ptr = c->rx_buf;
    c->rx_cap = WM_CLIENT_RX_CAP;
    c->chan.transport = WM_PROTO_TRANSPORT_UNIX;
    c->chan.greeted = 0u;
    c->chan.negotiated_version = WM_PROTO_VERSION;
    c->chan.negotiated_caps = 0u;
    srv->shell_client_idx = slot;
    srv->shell_list_dirty = false;
    return 0;
}

void wm_server_flush_shell_events(wm_server_t *srv)
{
    if (!srv || !srv->shell_list_dirty || srv->shell_client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[srv->shell_client_idx];
    if (!c->in_use || !c->greeted || c->drop_requested ||
        (c->chan.negotiated_caps & WM_CAP_SHELL_MGMT) == 0u) {
        return;
    }

    wm_scene_t *sc = &srv->scene;
    wm_shell_window_info_v2_t infos_v2[WM_SHELL_MAX_WINDOWS];
    uint32_t count = 0u;
    bool any_show_desktop = false;

    for (uint32_t i = sc->z_count; i > 0u && count < WM_SHELL_MAX_WINDOWS; --i) {
        wm_win_handle_t h = sc->z_order[i - 1u];
        const wm_window_t *w = wm_scene_get_window_const(sc, h);
        if (!w || !w->in_use || !w->mapped || w->layer != WM_LAYER_NORMAL) {
            continue;
        }
        if (w->show_desktop_hidden) {
            any_show_desktop = true;
        }
        wm_shell_window_info_v2_t *dst = &infos_v2[count++];
        memset(dst, 0, sizeof(*dst));
        dst->handle = w->handle;
        dst->pid = (w->client_idx < WM_MAX_CLIENTS) ? srv->clients[w->client_idx].peer_pid : 0u;
        dst->layer = w->layer;
        dst->mode = (uint32_t)w->mode;
        uint32_t wf = 0u;
        if (sc->focused_win == w->handle) {
            wf |= WM_SHELL_WIN_FOCUSED;
        }
        if (w->minimized) {
            wf |= WM_SHELL_WIN_MINIMIZED;
        }
        if ((w->flags & WM_SURFACE_FLAG_RESIZABLE) != 0u) {
            wf |= WM_SHELL_WIN_RESIZABLE;
        }
        if ((w->flags & WM_SURFACE_FLAG_DECORATED) != 0u) {
            wf |= WM_SHELL_WIN_DECORATED;
        }
        if (w->fixed_size) {
            wf |= WM_SHELL_WIN_FIXED_SIZE;
        }
        dst->flags = wf;
        wm_irect_t fr = wm_window_frame_rect(w);
        dst->frame_x = fr.x;
        dst->frame_y = fr.y;
        dst->frame_w = fr.w > 0 ? (uint32_t)fr.w : 0u;
        dst->frame_h = fr.h > 0 ? (uint32_t)fr.h : 0u;
        memcpy(dst->title, w->title, sizeof(dst->title));
        dst->title[sizeof(dst->title) - 1u] = '\0';
        memcpy(dst->app_id, w->app_id, sizeof(dst->app_id));
        dst->app_id[sizeof(dst->app_id) - 1u] = '\0';
    }

    uint32_t focused_normal = 0u;
    if (sc->focused_win != 0u) {
        const wm_window_t *fw = wm_scene_get_window_const(sc, sc->focused_win);
        if (fw && fw->in_use && fw->mapped && fw->layer == WM_LAYER_NORMAL) {
            focused_normal = fw->handle;
        }
    }

    srv->shell_list_gen++;
    if (srv->shell_list_gen == 0u) {
        srv->shell_list_gen = 1u;
    }

    uint32_t sflags = 0u;
    if (sc->compact_split) {
        sflags |= WM_SHELL_STATE_COMPACT_SPLIT;
    }
    if (sc->dark_mode) {
        sflags |= WM_SHELL_STATE_DARK_MODE;
    }
    if (any_show_desktop) {
        sflags |= WM_SHELL_STATE_SHOW_DESKTOP;
    }

    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_evt_shell_window_list_v2_t) +
                  WM_SHELL_MAX_WINDOWS * sizeof(wm_shell_window_info_v2_t)];
    size_t out_len = 0;
    bool send_v2 = (c->chan.negotiated_caps & WM_CAP_APP_ID) != 0u;
    int enc_rc = -1;
    if (send_v2) {
        wm_evt_shell_window_list_v2_t ev = {
            .generation = srv->shell_list_gen,
            .focused_handle = focused_normal,
            .form_factor = (uint32_t)sc->form_factor,
            .scale_pct = sc->scale_pct,
            .flags = sflags,
            .count = count,
        };
        enc_rc = wm_proto_encode_evt_shell_window_list_v2(frame, sizeof(frame),
                                                          client_tx_version(c), 0u,
                                                          &ev,
                                                          count > 0u ? infos_v2 : NULL,
                                                          &out_len);
    } else {
        wm_shell_window_info_t infos[WM_SHELL_MAX_WINDOWS];
        for (uint32_t i = 0u; i < count; ++i) {
            memset(&infos[i], 0, sizeof(infos[i]));
            infos[i].handle = infos_v2[i].handle;
            infos[i].pid = infos_v2[i].pid;
            infos[i].layer = infos_v2[i].layer;
            infos[i].mode = infos_v2[i].mode;
            infos[i].flags = infos_v2[i].flags;
            infos[i].frame_x = infos_v2[i].frame_x;
            infos[i].frame_y = infos_v2[i].frame_y;
            infos[i].frame_w = infos_v2[i].frame_w;
            infos[i].frame_h = infos_v2[i].frame_h;
            memcpy(infos[i].title, infos_v2[i].title, sizeof(infos[i].title));
        }
        wm_evt_shell_window_list_t ev = {
            .generation = srv->shell_list_gen,
            .focused_handle = focused_normal,
            .form_factor = (uint32_t)sc->form_factor,
            .scale_pct = sc->scale_pct,
            .flags = sflags,
            .count = count,
        };
        enc_rc = wm_proto_encode_evt_shell_window_list(frame, sizeof(frame),
                                                       client_tx_version(c), 0u,
                                                       &ev,
                                                       count > 0u ? infos : NULL,
                                                       &out_len);
    }
    if (enc_rc == 0) {
        queue_raw_frame(srv, srv->shell_client_idx, frame, out_len);
    }
    srv->shell_list_dirty = false;
}

void wm_server_drop_client(wm_server_t *srv, uint32_t client_idx)
{
    if (!srv || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use) {
        return;
    }

    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &srv->scene.windows[i];
        if (w->in_use && w->client_idx == client_idx) {
            wm_scene_destroy_window(&srv->scene, w->handle);
        }
    }

    if (client_idx == srv->shell_client_idx) {
        srv->shell_client_idx = WM_MAX_CLIENTS;
        srv->shell_list_dirty = false;
    }
    close_all_rx_fds(c);
    if (c->fd >= 0) {
        close(c->fd);
    }
    free(c->v2_rx_buf);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static bool layer_size_matches(const wm_window_t *win,
                               uint32_t width, uint32_t height)
{
    if (!win) {
        return false;
    }
    if (win->fixed_size) {
        return win->content_w == width && win->content_h == height;
    }
    if (win->layer == WM_LAYER_NORMAL) {
        return true;
    }
    if (win->layer == WM_LAYER_BACKGROUND && !win->passive) {
        return true;
    }
    return win->content_w == width && win->content_h == height;
}

/* -------------------------------------------------------------------------
 * Generated IDL request callbacks (wm_proto_req_ops_t)
 * ------------------------------------------------------------------------- */

static int srv_on_hello(void *user_ctx, const wm_msg_hdr_t *hdr,
                        const wm_req_hello_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];
    (void)hdr;

    if (!c->is_tcp && req->client_version != WM_PROTO_VERSION) {
        send_error(srv, client_idx, 0u, WM_ERR_PROTOCOL,
                   WM_REQ_HELLO, req->client_version);
        c->drop_requested = true;
        return 0;
    }

    c->greeted = true;
    c->chan.greeted = 1u;
    c->chan.negotiated_version = c->is_tcp ? WM_PROTO_VERSION_V2 : WM_PROTO_VERSION;

    uint32_t welcome_caps = c->is_tcp
                                ? (req->capabilities &
                                   (WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS))
                                : (WM_CAP_SHM_FD | WM_CAP_CLIPBOARD);
    if ((req->capabilities & WM_CAP_LAYERS) != 0u) {
        welcome_caps |= WM_CAP_LAYERS;
        if ((req->capabilities & WM_CAP_LAYER_V2) != 0u) {
            welcome_caps |= WM_CAP_LAYER_V2;
        }
    }
    if (!c->is_tcp && c->is_privileged_shell &&
        (req->capabilities & WM_CAP_SHELL_MGMT) != 0u) {
        welcome_caps |= WM_CAP_SHELL_MGMT;
    }
    if ((req->capabilities & WM_CAP_SCALE) != 0u) {
        welcome_caps |= WM_CAP_SCALE;
    }
    if ((req->capabilities & WM_CAP_THEME) != 0u) {
        welcome_caps |= WM_CAP_THEME;
    }
    if ((req->capabilities & WM_CAP_CURSOR) != 0u) {
        welcome_caps |= WM_CAP_CURSOR;
    }
    if (!c->is_tcp && (req->capabilities & WM_CAP_APP_ID) != 0u) {
        welcome_caps |= WM_CAP_APP_ID;
    }
    c->chan.negotiated_caps = welcome_caps & req->capabilities;
    c->capabilities = c->chan.negotiated_caps;

    wm_evt_welcome_t welcome = {
        .server_version = c->chan.negotiated_version,
        .capabilities = welcome_caps,
        .screen_width = (uint32_t)srv->scene.screen_w,
        .screen_height = (uint32_t)srv->scene.screen_h,
        .format = WM_FORMAT_XRGB8888,
        .scale_pct = (c->chan.negotiated_caps & WM_CAP_SCALE) != 0u
                         ? srv->scene.scale_pct
                         : 0u,
    };
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_welcome(frame, sizeof(frame), client_tx_version(c),
                                    0u, &welcome, &out_len) == 0) {
        queue_raw_frame(srv, client_idx, frame, out_len);
    }
    if ((c->chan.negotiated_caps & WM_CAP_THEME) != 0u) {
        send_theme_changed_to(srv, client_idx);
    }
    if ((c->chan.negotiated_caps & WM_CAP_SHELL_MGMT) != 0u) {
        srv->shell_list_dirty = true;
        wm_server_flush_shell_events(srv);
    }
    return 0;
}

static int srv_on_ping(void *user_ctx, const wm_msg_hdr_t *hdr,
                       const wm_req_ping_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];
    (void)hdr;

    wm_evt_pong_t pong = {
        .serial = req->serial,
        .reserved = 0u,
    };
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_pong(frame, sizeof(frame), client_tx_version(c),
                                 0u, &pong, &out_len) == 0) {
        queue_raw_frame(srv, client_idx, frame, out_len);
    }
    return 0;
}

static void srv_replace_clipboard_mime(wm_server_t *srv, const uint8_t *data,
                                       uint32_t len, uint32_t mime,
                                       uint32_t source)
{
    if (len > WM_CLIPBOARD_MAX_BYTES) {
        return;
    }
    if (len > 0u && data) {
        memcpy(srv->clipboard_data, data, len);
    }
    srv->clipboard_len = len;
    srv->clipboard_mime = mime;
    srv->clipboard_gen++;
    if (srv->clipboard_gen == 0u) {
        srv->clipboard_gen = 1u;
    }

    wm_evt_clipboard_changed_t changed = {
        .generation = srv->clipboard_gen,
        .mime_type = srv->clipboard_mime,
        .byte_len = srv->clipboard_len,
        .reserved = 0u,
    };
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (source != UINT32_MAX && i == source) {
            continue;
        }
        wm_client_conn_t *other = &srv->clients[i];
        if (other->in_use && other->greeted && !other->drop_requested &&
            (other->chan.negotiated_caps & WM_CAP_CLIPBOARD) != 0u) {
            uint8_t frame[64];
            size_t out_len = 0;
            if (wm_proto_encode_evt_clipboard_changed(frame, sizeof(frame),
                                                      client_tx_version(other),
                                                      0u, &changed, &out_len) == 0) {
                queue_raw_frame(srv, i, frame, out_len);
            }
        }
    }
}

void wm_server_replace_clipboard(wm_server_t *srv, const uint8_t *data,
                                 uint32_t len, uint32_t source)
{
    if (!srv) {
        return;
    }
    srv_replace_clipboard_mime(srv, data, len, 0u, source);
}

int wm_server_control_resize(wm_server_t *srv, uint32_t width, uint32_t height)
{
    if (!srv) {
        return -ENOENT;
    }
    wm_window_t *w = wm_scene_get_window(&srv->scene, srv->scene.focused_win);
    if (!w || !w->in_use || !w->mapped) {
        return -ENOENT;
    }
    if (w->client_idx >= WM_MAX_CLIENTS) {
        return -EPIPE;
    }
    wm_client_conn_t *c = &srv->clients[w->client_idx];
    if (!c->in_use || c->drop_requested || c->fd < 0) {
        return -EPIPE;
    }
    if (c->is_tcp || w->layer != WM_LAYER_NORMAL ||
        (w->flags & (WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE)) !=
            (WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE)) {
        return -EOPNOTSUPP;
    }
    if (srv->scene.interact_mode != WM_INTERACT_NONE ||
        srv->scene.pointer_grab_win != 0u ||
        srv->scene.keyboard_grab_win != 0u) {
        return -EBUSY;
    }

    uint32_t max_w = 0, max_h = 0;
    wm_scene_resize_limits(&srv->scene, w, &max_w, &max_h);
    if (width < (uint32_t)WM_MIN_CONTENT_W || height < (uint32_t)WM_MIN_CONTENT_H ||
        width > max_w || height > max_h) {
        return -ERANGE;
    }
    uint64_t bytes = (uint64_t)width * (uint64_t)height * 4ULL;
    if (bytes > (uint64_t)WM_CLIENT_MAX_INLINE_BYTES) {
        return -ERANGE;
    }

    uint32_t serial = srv->scene.next_serial + 1u;
    if (serial == 0u) {
        serial = 1u;
    }
    wm_evt_configure_t cfg = {
        .serial = serial,
        .width = width,
        .height = height,
        .state_flags = WM_STATE_ACTIVATED,
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    uint8_t frame[64];
    size_t out_len = 0;
    if (wm_proto_encode_evt_configure(frame, sizeof(frame),
                                      client_tx_version(c),
                                      w->surface_id, &cfg, &out_len) != 0) {
        return -EIO;
    }
    if (out_len > WM_CLIENT_TX_CAP || c->tx_len > WM_CLIENT_TX_CAP - out_len) {
        return -EAGAIN;
    }
    memcpy(c->tx_buf + c->tx_len, frame, out_len);
    c->tx_len += out_len;
    srv->scene.next_serial = serial;
    w->pending_cfg_serial = serial;
    return 0;
}

static int srv_on_clipboard_set(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_clipboard_set_view_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    (void)hdr;

    srv_replace_clipboard_mime(srv, req->data, req->hdr.byte_len,
                               req->hdr.mime_type, client_idx);
    return 0;
}

static int srv_on_clipboard_get(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_clipboard_get_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];
    (void)hdr;

    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_evt_clipboard_data_t) +
                  WM_CLIPBOARD_MAX_BYTES];
    wm_evt_clipboard_data_t ev = {
        .serial = req->serial,
        .mime_type = srv->clipboard_mime,
        .byte_len = srv->clipboard_len,
        .generation = srv->clipboard_gen,
    };
    size_t out_len = 0;
    if (wm_proto_encode_evt_clipboard_data(frame, sizeof(frame), client_tx_version(c),
                                           0u, &ev, srv->clipboard_data,
                                           &out_len) == 0) {
        queue_raw_frame(srv, client_idx, frame, out_len);
    }
    return 0;
}

static int srv_on_create_surface(void *user_ctx, const wm_msg_hdr_t *hdr,
                                 const wm_req_create_surface_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    (void)hdr;

    if (wm_scene_find_by_client_surface(&srv->scene, client_idx, req->surface_id)) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_CREATE_SURFACE, req->surface_id);
        return 0;
    }
    uint32_t win_flags = req->flags;
    if ((win_flags & WM_SURFACE_FLAG_BACKGROUND) != 0u) {
        win_flags &= ~(WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE);
    }
    wm_window_t *w = wm_scene_create_window(&srv->scene, client_idx,
                                            req->surface_id, req->width,
                                            req->height, win_flags, req->title);
    if (!w) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_CREATE_SURFACE, req->surface_id);
    }
    return 0;
}

static int srv_on_create_layer_surface(void *user_ctx, const wm_msg_hdr_t *hdr,
                                       const wm_req_create_layer_surface_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    (void)hdr;

    if (wm_proto_validate_layer(req,
                                (uint32_t)srv->scene.screen_w,
                                (uint32_t)srv->scene.screen_h) != 0) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_CREATE_LAYER_SURFACE, req->surface_id);
        return 0;
    }
    if (wm_scene_find_by_client_surface(&srv->scene, client_idx, req->surface_id)) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_CREATE_LAYER_SURFACE, req->surface_id);
        return 0;
    }
    if (wm_scene_validate_layer_v1(&srv->scene, req) != 0) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_CREATE_LAYER_SURFACE, req->exclusive_zone);
        return 0;
    }
    wm_window_t *w = wm_scene_create_layer_window(&srv->scene, client_idx, req);
    if (!w) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_CREATE_LAYER_SURFACE, req->surface_id);
    }
    return 0;
}

static int srv_on_create_layer_surface_v2(void *user_ctx, const wm_msg_hdr_t *hdr,
                                          const wm_req_create_layer_surface_v2_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    (void)hdr;

    if (wm_proto_validate_layer_v2(req,
                                   (uint32_t)srv->scene.screen_w,
                                   (uint32_t)srv->scene.screen_h) != 0) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_CREATE_LAYER_SURFACE_V2, req->surface_id);
        return 0;
    }
    if (wm_scene_find_by_client_surface(&srv->scene, client_idx, req->surface_id)) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_CREATE_LAYER_SURFACE_V2, req->surface_id);
        return 0;
    }
    if (wm_scene_validate_layer_v2(&srv->scene, req) != 0) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_CREATE_LAYER_SURFACE_V2, req->surface_id);
        return 0;
    }
    wm_window_t *w = wm_scene_create_layer_window_v2(&srv->scene, client_idx, req);
    if (!w) {
        send_error(srv, client_idx, req->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_CREATE_LAYER_SURFACE_V2, req->surface_id);
    }
    return 0;
}

static int srv_on_destroy_surface(void *user_ctx, const wm_msg_hdr_t *hdr)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                     hdr->object_id);
    if (!w) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_DESTROY_SURFACE, hdr->object_id);
        return 0;
    }
    wm_scene_destroy_window(&srv->scene, w->handle);
    return 0;
}

static int srv_on_set_title(void *user_ctx, const wm_msg_hdr_t *hdr,
                            const wm_req_set_title_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                     hdr->object_id);
    if (!w) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_SET_TITLE, hdr->object_id);
        return 0;
    }
    wm_scene_set_title(&srv->scene, w->handle, req->title);
    return 0;
}

static int srv_on_set_app_id(void *user_ctx, const wm_msg_hdr_t *hdr,
                             const wm_req_set_app_id_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                     hdr->object_id);
    if (!w) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_SET_APP_ID, hdr->object_id);
        return 0;
    }
    if (wm_scene_set_app_id(&srv->scene, w->handle, req->app_id) != 0) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                   WM_REQ_SET_APP_ID, w->handle);
    }
    return 0;
}

static int srv_on_attach_shm(void *user_ctx, const wm_msg_hdr_t *hdr,
                             const wm_req_attach_shm_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_ATTACH_SHM, hdr->object_id);
        return 0;
    }

    if (wm_proto_validate_shm_name(req->shm_name, c->peer_pid) != 0 ||
        wm_proto_validate_surface_dims(req->width, req->height, req->stride,
                                       req->format, req->byte_size) != 0 ||
        !layer_size_matches(win, req->width, req->height)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM, req->buffer_id);
        return 0;
    }

    char posix_name[WM_SHM_NAME_MAX + 2u];
    int n = snprintf(posix_name, sizeof(posix_name), "/%s", req->shm_name);
    if (n <= 1 || (size_t)n >= sizeof(posix_name)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM, req->buffer_id);
        return 0;
    }

    int shm_fd = shm_open(posix_name, O_RDONLY, 0);
    if (shm_fd < 0) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM, (uint32_t)errno);
        return 0;
    }
    /* Immediately unlink regardless of subsequent fstat/mmap outcome */
    shm_unlink(posix_name);

    struct stat st;
    memset(&st, 0, sizeof(st));
    if (fstat(shm_fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size < (uint64_t)req->byte_size) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM, req->buffer_id);
        return 0;
    }

    void *addr = mmap(NULL, req->byte_size, PROT_READ, MAP_SHARED, shm_fd, 0);
    close(shm_fd);
    if (addr == MAP_FAILED) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM, (uint32_t)errno);
        return 0;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    wm_shm_slot_t new_slot = {
        .mapped = true,
        .is_inline = false,
        .buffer_gen = req->buffer_gen,
        .width = req->width,
        .height = req->height,
        .stride = req->stride,
        .format = req->format,
        .byte_size = req->byte_size,
        .addr = addr,
    };

    bool slot_is_active = wst->has_active && wst->active_slot == req->buffer_id;
    if (slot_is_active) {
        /* Preserve active front-buffer for redraws until new COMMIT; prevent leak on repeated resize */
        unmap_slot_acct(&wst->pending_slots[req->buffer_id], c);
        wst->pending_slots[req->buffer_id] = new_slot;
    } else {
        unmap_slot_acct(&wst->slots[req->buffer_id], c);
        wst->slots[req->buffer_id] = new_slot;
    }
    return 0;
}

static int srv_on_attach_shm_fd(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_attach_shm_t *req, int shm_fd)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        close(shm_fd);
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_ATTACH_SHM_FD, hdr->object_id);
        return 0;
    }

    if (wm_proto_validate_surface_dims(req->width, req->height, req->stride,
                                       req->format, req->byte_size) != 0 ||
        !layer_size_matches(win, req->width, req->height)) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM_FD, req->buffer_id);
        return 0;
    }

    int seals = fcntl(shm_fd, F_GET_SEALS);
    if (seals < 0 || (seals & F_SEAL_SHRINK) == 0) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM_FD, req->buffer_id);
        return 0;
    }

    struct stat st;
    memset(&st, 0, sizeof(st));
    if (fstat(shm_fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size < (uint64_t)req->byte_size) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM_FD, req->buffer_id);
        return 0;
    }

    void *addr = mmap(NULL, req->byte_size, PROT_READ, MAP_SHARED, shm_fd, 0);
    close(shm_fd);
    if (addr == MAP_FAILED) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM_FD, (uint32_t)errno);
        return 0;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    wm_shm_slot_t new_slot = {
        .mapped = true,
        .is_inline = false,
        .buffer_gen = req->buffer_gen,
        .width = req->width,
        .height = req->height,
        .stride = req->stride,
        .format = req->format,
        .byte_size = req->byte_size,
        .addr = addr,
    };

    bool slot_is_active = wst->has_active && wst->active_slot == req->buffer_id;
    if (slot_is_active) {
        unmap_slot_acct(&wst->pending_slots[req->buffer_id], c);
        wst->pending_slots[req->buffer_id] = new_slot;
    } else {
        unmap_slot_acct(&wst->slots[req->buffer_id], c);
        wst->slots[req->buffer_id] = new_slot;
    }
    return 0;
}

static int srv_on_attach_inline(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_attach_inline_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_ATTACH_INLINE, hdr->object_id);
        return 0;
    }

    if (wm_proto_validate_surface_dims(req->width, req->height, req->stride,
                                       req->format, req->byte_size) != 0 ||
        !layer_size_matches(win, req->width, req->height)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_INLINE, req->buffer_id);
        return 0;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    bool slot_is_active = wst->has_active && wst->active_slot == req->buffer_id;
    wm_shm_slot_t *target = slot_is_active ? &wst->pending_slots[req->buffer_id]
                                           : &wst->slots[req->buffer_id];

    uint64_t reclaim = (target->mapped && target->is_inline)
                           ? (uint64_t)target->byte_size
                           : 0u;
    uint64_t projected = (c->inline_bytes_total >= reclaim)
                             ? (c->inline_bytes_total - reclaim)
                             : 0u;
    if (projected + (uint64_t)req->byte_size > (uint64_t)WM_CLIENT_MAX_INLINE_BYTES) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_ATTACH_INLINE, req->byte_size);
        return 0;
    }

    void *addr = mmap(NULL, req->byte_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (addr == MAP_FAILED) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_ATTACH_INLINE, (uint32_t)errno);
        return 0;
    }

    unmap_slot_acct(target, c);
    *target = (wm_shm_slot_t){
        .mapped = true,
        .is_inline = true,
        .buffer_gen = req->buffer_gen,
        .width = req->width,
        .height = req->height,
        .stride = req->stride,
        .format = req->format,
        .byte_size = req->byte_size,
        .addr = addr,
    };
    c->inline_bytes_total += (uint64_t)req->byte_size;
    return 0;
}

static int srv_on_put_pixels(void *user_ctx, const wm_msg_hdr_t *hdr,
                             const wm_req_put_pixels_view_t *view)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_PUT_PIXELS, hdr->object_id);
        return 0;
    }

    const wm_req_put_pixels_t *req = &view->hdr;
    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    wm_shm_slot_t *slot = NULL;
    if (wst->pending_slots[req->buffer_id].mapped &&
        wst->pending_slots[req->buffer_id].is_inline &&
        wst->pending_slots[req->buffer_id].buffer_gen == req->buffer_gen) {
        slot = &wst->pending_slots[req->buffer_id];
    } else if (wst->slots[req->buffer_id].mapped &&
               wst->slots[req->buffer_id].is_inline &&
               wst->slots[req->buffer_id].buffer_gen == req->buffer_gen) {
        slot = &wst->slots[req->buffer_id];
    }
    if (!slot || !slot->addr) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req->buffer_id);
        return 0;
    }

    if (req->x >= slot->width || req->y >= slot->height ||
        req->w > slot->width - req->x || req->h > slot->height - req->y) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req->x);
        return 0;
    }

    uint64_t expected_raw = (uint64_t)req->w * (uint64_t)req->h * 4u;
    if (expected_raw == 0u || expected_raw > (uint64_t)WM_PIXEL_TILE_MAX_RAW ||
        (uint64_t)req->raw_bytes != expected_raw) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req->raw_bytes);
        return 0;
    }

    const uint8_t *src_pixels = NULL;
    const uint8_t *wire_data = view->data;
    if (req->encoding == WM_PIXEL_ENC_RAW) {
        if (req->payload_bytes != req->raw_bytes) {
            send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                       WM_REQ_PUT_PIXELS, req->payload_bytes);
            return 0;
        }
        src_pixels = wire_data;
    } else if (req->encoding == WM_PIXEL_ENC_LZ4) {
        int dlen = wm_proto_lz4_decompress(wire_data, req->payload_bytes,
                                           g_wm_lz4_scratch, req->raw_bytes);
        if (dlen < 0 || (uint32_t)dlen != req->raw_bytes) {
            send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                       WM_REQ_PUT_PIXELS, req->payload_bytes);
            return 0;
        }
        src_pixels = g_wm_lz4_scratch;
    } else {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req->encoding);
        return 0;
    }

    uint32_t row_bytes = req->w * 4u;
    for (uint32_t row = 0; row < req->h; ++row) {
        uint8_t *dst_row = (uint8_t *)slot->addr +
                           (size_t)(req->y + row) * (size_t)slot->stride +
                           (size_t)req->x * 4u;
        memcpy(dst_row, src_pixels + (size_t)row * (size_t)row_bytes, row_bytes);
    }

    wm_irect_t ir = {
        (int32_t)req->x,
        (int32_t)req->y,
        (int32_t)req->w,
        (int32_t)req->h,
    };
    wm_rect_list_push(wst->pending_damage, &wst->pending_damage_count,
                      WM_WIN_DAMAGE_CAP, ir,
                      (int32_t)WM_MAX_SURFACE_DIM,
                      (int32_t)WM_MAX_SURFACE_DIM);
    return 0;
}

static int srv_on_damage(void *user_ctx, const wm_msg_hdr_t *hdr,
                         const wm_req_damage_view_t *view)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_DAMAGE, hdr->object_id);
        return 0;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    const uint8_t *rects_ptr = (const uint8_t *)view->rects;
    for (uint32_t i = 0; i < view->hdr.count; ++i) {
        wm_rect_t r;
        memcpy(&r, rects_ptr + i * sizeof(wm_rect_t), sizeof(r));
        if (r.w == 0u || r.h == 0u) {
            continue;
        }
        int32_t x = r.x > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)r.x;
        int32_t y = r.y > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)r.y;
        int32_t w = r.w > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)r.w;
        int32_t h = r.h > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)r.h;
        wm_irect_t ir = {x, y, w, h};
        wm_rect_list_push(wst->pending_damage, &wst->pending_damage_count,
                          WM_WIN_DAMAGE_CAP, ir,
                          (int32_t)WM_MAX_SURFACE_DIM,
                          (int32_t)WM_MAX_SURFACE_DIM);
    }
    return 0;
}

static int srv_on_commit(void *user_ctx, const wm_msg_hdr_t *hdr,
                         const wm_req_commit_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_COMMIT, hdr->object_id);
        return 0;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    bool in_pending = wst->pending_slots[req->buffer_id].mapped &&
                      wst->pending_slots[req->buffer_id].buffer_gen == req->buffer_gen;
    bool in_slots = wst->slots[req->buffer_id].mapped &&
                    wst->slots[req->buffer_id].buffer_gen == req->buffer_gen;
    if (!in_pending && !in_slots) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_COMMIT, req->buffer_id);
        return 0;
    }

    if (wst->has_active &&
        (wst->active_slot != req->buffer_id || wst->active_gen != req->buffer_gen)) {
        queue_release_event(wst, wst->active_slot, wst->active_gen);
    }

    if (in_pending) {
        unmap_slot_acct(&wst->slots[req->buffer_id], c);
        wst->slots[req->buffer_id] = wst->pending_slots[req->buffer_id];
        memset(&wst->pending_slots[req->buffer_id], 0,
               sizeof(wst->pending_slots[req->buffer_id]));
    }

    /* Promote any other pending slot from the same resize (same gen or matching dims) */
    uint32_t other = 1u - req->buffer_id;
    if (wst->pending_slots[other].mapped &&
        (wst->pending_slots[other].buffer_gen == req->buffer_gen ||
         (wst->pending_slots[other].width == wst->slots[req->buffer_id].width &&
          wst->pending_slots[other].height == wst->slots[req->buffer_id].height))) {
        unmap_slot_acct(&wst->slots[other], c);
        wst->slots[other] = wst->pending_slots[other];
        memset(&wst->pending_slots[other], 0, sizeof(wst->pending_slots[other]));
    }

    wst->has_active = true;
    wst->active_slot = req->buffer_id;
    wst->active_gen = req->buffer_gen;

    uint32_t bscale = wm_scale_is_valid(wst->pending_buffer_scale_pct)
                          ? wst->pending_buffer_scale_pct
                          : WM_SCALE_PCT_100;
    wst->slots[wst->active_slot].buffer_scale_pct = bscale;

    const wm_shm_slot_t *active = &wst->slots[wst->active_slot];
    bool size_changed = (active->width != win->content_w ||
                         active->height != win->content_h);
    if (size_changed) {
        wm_scene_apply_commit_size(&srv->scene, win->handle,
                                   active->width, active->height);
    }

    bool first_map = !win->mapped;
    if (first_map) {
        wm_scene_mark_mapped(&srv->scene, win->handle);
    } else if (wst->pending_damage_count == 0u) {
        wm_scene_damage_content(&srv->scene, win->handle,
                                (wm_irect_t){0, 0,
                                             (int32_t)win->content_w,
                                             (int32_t)win->content_h});
    } else {
        for (size_t i = 0; i < wst->pending_damage_count; ++i) {
            wm_scene_damage_content(&srv->scene, win->handle,
                                    wst->pending_damage[i]);
        }
    }
    wst->pending_damage_count = 0u;
    return 0;
}

static int srv_on_ack_configure(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_ack_configure_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                     hdr->object_id);
    if (!w) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_ACK_CONFIGURE, hdr->object_id);
        return 0;
    }
    w->acked_cfg_serial = req->serial;
    return 0;
}

static int srv_on_request_grab(void *user_ctx, const wm_msg_hdr_t *hdr,
                               const wm_req_grab_t *req)
{
    wm_srv_dispatch_ctx_t *d = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = d->srv;
    uint32_t client_idx = d->client_idx;

    wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                     hdr->object_id);
    if (!w) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_REQUEST_GRAB, hdr->object_id);
        return 0;
    }
    if (wm_scene_request_grab(&srv->scene, w->handle,
                              req->grab_mask, req->flags) != 0) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                   WM_REQ_REQUEST_GRAB, req->grab_mask);
    }
    return 0;
}

static int srv_on_set_input_rect(void *user_ctx, const wm_msg_hdr_t *hdr,
                                 const wm_req_set_input_rect_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    uint32_t client_idx = dctx->client_idx;

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx, hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_SET_INPUT_RECT, hdr->object_id);
        return 0;
    }
    bool custom = ((req->flags & WM_INPUT_RECT_CUSTOM) != 0u);
    if (wm_scene_set_input_rect(&srv->scene, win->handle, custom,
                                req->x, req->y, req->w, req->h) != 0) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                   WM_REQ_SET_INPUT_RECT, req->flags);
    }
    return 0;
}

static int srv_on_shell_list_windows(void *user_ctx, const wm_msg_hdr_t *hdr,
                                     const wm_req_shell_list_windows_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    (void)hdr;
    (void)req;
    srv->shell_list_dirty = true;
    wm_server_flush_shell_events(srv);
    return 0;
}

static int srv_on_shell_window_action(void *user_ctx, const wm_msg_hdr_t *hdr,
                                      const wm_req_shell_window_action_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    uint32_t client_idx = dctx->client_idx;
    (void)hdr;

    switch (req->action) {
    case WM_SHELL_ACT_SHOW_DESKTOP:
    case WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT:
    case WM_SHELL_ACT_CLOSE_ALL:
        if (req->target_handle != 0u) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_SHELL_WINDOW_ACTION, req->target_handle);
            return 0;
        }
        if (req->action == WM_SHELL_ACT_SHOW_DESKTOP) {
            wm_scene_toggle_show_desktop(&srv->scene);
        } else if (req->action == WM_SHELL_ACT_TOGGLE_COMPACT_SPLIT) {
            if (srv->scene.form_factor == WM_FORM_COMPACT) {
                wm_scene_toggle_compact_split(&srv->scene);
            }
        } else {
            wm_win_handle_t handles[WM_MAX_WINDOWS];
            uint32_t n = 0u;
            for (uint32_t i = 0u; i < srv->scene.z_count && n < WM_MAX_WINDOWS; ++i) {
                wm_win_handle_t h = srv->scene.z_order[i];
                const wm_window_t *w = wm_scene_get_window_const(&srv->scene, h);
                if (w && w->in_use && w->mapped && w->layer == WM_LAYER_NORMAL) {
                    handles[n++] = h;
                }
            }
            for (uint32_t i = 0u; i < n; ++i) {
                const wm_window_t *w = wm_scene_get_window_const(&srv->scene, handles[i]);
                if (w && w->in_use && w->mapped) {
                    ops_emit_close(srv, w);
                }
            }
        }
        return 0;

    case WM_SHELL_ACT_ACTIVATE:
    case WM_SHELL_ACT_MINIMIZE:
    case WM_SHELL_ACT_RESTORE:
    case WM_SHELL_ACT_TOGGLE_MAXIMIZE:
    case WM_SHELL_ACT_TOGGLE_FULLSCREEN:
    case WM_SHELL_ACT_TILE_LEFT:
    case WM_SHELL_ACT_TILE_RIGHT:
    case WM_SHELL_ACT_CLOSE: {
        if (req->target_handle == 0u) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_SHELL_WINDOW_ACTION, 0u);
            return 0;
        }
        wm_window_t *w = wm_scene_get_window(&srv->scene, req->target_handle);
        if (!w || !w->mapped) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_OBJECT,
                       WM_REQ_SHELL_WINDOW_ACTION, req->target_handle);
            return 0;
        }
        if (w->layer != WM_LAYER_NORMAL) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_SHELL_WINDOW_ACTION, req->target_handle);
            return 0;
        }
        int rc = 0;
        switch (req->action) {
        case WM_SHELL_ACT_ACTIVATE:
            if (w->minimized) {
                rc = wm_scene_restore_window(&srv->scene, w->handle);
            } else {
                wm_scene_raise(&srv->scene, w->handle);
                wm_scene_set_focus(&srv->scene, w->handle);
            }
            break;
        case WM_SHELL_ACT_MINIMIZE:
            rc = wm_scene_set_minimized(&srv->scene, w->handle, true);
            break;
        case WM_SHELL_ACT_RESTORE:
            if (w->minimized) {
                rc = wm_scene_restore_window(&srv->scene, w->handle);
            } else if (w->mode != WM_WIN_MODE_FLOATING) {
                rc = wm_scene_set_window_mode(&srv->scene, w->handle, WM_WIN_MODE_FLOATING);
            } else {
                wm_scene_raise(&srv->scene, w->handle);
                wm_scene_set_focus(&srv->scene, w->handle);
            }
            break;
        case WM_SHELL_ACT_TOGGLE_MAXIMIZE:
            rc = wm_scene_toggle_maximize(&srv->scene, w->handle);
            break;
        case WM_SHELL_ACT_TOGGLE_FULLSCREEN:
            rc = wm_scene_toggle_fullscreen(&srv->scene, w->handle);
            break;
        case WM_SHELL_ACT_TILE_LEFT:
            rc = wm_scene_set_window_mode(&srv->scene, w->handle, WM_WIN_MODE_TILED_LEFT);
            break;
        case WM_SHELL_ACT_TILE_RIGHT:
            rc = wm_scene_set_window_mode(&srv->scene, w->handle, WM_WIN_MODE_TILED_RIGHT);
            break;
        case WM_SHELL_ACT_CLOSE:
            ops_emit_close(srv, w);
            break;
        default:
            rc = -1;
            break;
        }
        if (rc != 0) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_SHELL_WINDOW_ACTION, req->target_handle);
        }
        return 0;
    }

    default:
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SHELL_WINDOW_ACTION, req->action);
        return 0;
    }
}

static int srv_on_shell_set_config(void *user_ctx, const wm_msg_hdr_t *hdr,
                                   const wm_req_shell_set_config_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    uint32_t client_idx = dctx->client_idx;
    (void)hdr;

    if (req->field_mask == 0u) {
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SHELL_SET_CONFIG, 0u);
        return 0;
    }
    if ((req->field_mask & WM_SHELL_CFG_SCALE) != 0u &&
        !wm_scale_is_valid(req->scale_pct)) {
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SHELL_SET_CONFIG, req->scale_pct);
        return 0;
    }
    if ((req->field_mask & WM_SHELL_CFG_THEME_SEED) != 0u &&
        req->theme_seed > 3u) {
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SHELL_SET_CONFIG, req->theme_seed);
        return 0;
    }
    if ((req->field_mask & WM_SHELL_CFG_DARK_MODE) != 0u &&
        req->dark_mode > 1u) {
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SHELL_SET_CONFIG, req->dark_mode);
        return 0;
    }
    if ((req->field_mask & WM_SHELL_CFG_FOCUS_RING) != 0u &&
        req->focus_ring_dp > 2u) {
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SHELL_SET_CONFIG, req->focus_ring_dp);
        return 0;
    }

    bool theme_updated = false;
    if ((req->field_mask & WM_SHELL_CFG_THEME_SEED) != 0u) {
        srv->scene.theme_seed = req->theme_seed;
        theme_updated = true;
    }
    if ((req->field_mask & WM_SHELL_CFG_DARK_MODE) != 0u) {
        srv->scene.dark_mode = (req->dark_mode != 0u);
        srv->scene.ssd_style.dark_shadow = srv->scene.dark_mode ? 1u : 0u;
        theme_updated = true;
    }
    if ((req->field_mask & WM_SHELL_CFG_FOCUS_RING) != 0u) {
        srv->scene.focus_ring_dp = (uint8_t)req->focus_ring_dp;
        theme_updated = true;
    }
    if ((req->field_mask & WM_SHELL_CFG_SCALE) != 0u) {
        (void)wm_server_set_scale(srv, req->scale_pct);
    } else {
        if (theme_updated) {
            broadcast_theme_changed(srv);
        }
        wm_scene_damage_screen(&srv->scene,
                               (wm_irect_t){0, 0, srv->scene.screen_w, srv->scene.screen_h});
    }
    srv->shell_list_dirty = true;
    return 0;
}

static int srv_on_shell_set_theme(void *user_ctx, const wm_msg_hdr_t *hdr,
                                  const wm_req_shell_set_theme_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    (void)hdr;

    srv->scene.theme_seed = req->theme_seed;
    srv->scene.dark_mode = (req->dark_mode != 0u);
    srv->scene.focus_ring_dp = (uint8_t)req->focus_ring_dp;

    wm_ssd_style_t style = {
        .bg_surface           = req->bg_surface,
        .frame_bg             = req->frame_bg,
        .titlebar_active_bg   = req->titlebar_active_bg,
        .titlebar_inactive_bg = req->titlebar_inactive_bg,
        .titlebar_active_fg   = req->titlebar_active_fg,
        .titlebar_inactive_fg = req->titlebar_inactive_fg,
        .border_color         = req->border_color,
        .resize_grip_color    = req->resize_grip_color,
        .focus_ring_color     = req->focus_ring_color,
        .btn_bg               = req->btn_bg,
        .btn_fg               = req->btn_fg,
        .btn_hover_bg         = req->btn_hover_bg,
        .btn_hover_fg         = req->btn_hover_fg,
        .btn_active_bg        = req->btn_active_bg,
        .btn_active_fg        = req->btn_active_fg,
        .btn_close_hover_bg   = req->btn_close_hover_bg,
        .btn_close_hover_fg   = req->btn_close_hover_fg,
        .corner_radius_dp     = req->corner_radius_dp,
        .titlebar_h_dp        = req->titlebar_h_dp,
        .btn_size_dp          = req->btn_size_dp,
        .btn_size_compact_dp  = req->btn_size_compact_dp,
        .pressed_alpha        = req->pressed_alpha,
        .dark_shadow          = req->dark_shadow,
    };
    wm_scene_apply_ssd_style(&srv->scene, &style);
    broadcast_theme_changed(srv);
    srv->shell_list_dirty = true;
    return 0;
}

static int srv_on_set_scale(void *user_ctx, const wm_msg_hdr_t *hdr,
                            const wm_req_set_scale_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    uint32_t client_idx = dctx->client_idx;
    wm_client_conn_t *c = &srv->clients[client_idx];
    (void)hdr;

    if (c->is_tcp) {
        send_error(srv, client_idx, 0u, WM_ERR_PERMISSION,
                   WM_REQ_SET_SCALE, 0u);
        return 0;
    }
    if (!wm_scale_is_valid(req->scale_pct)) {
        send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                   WM_REQ_SET_SCALE, req->scale_pct);
        return 0;
    }
    (void)wm_server_set_scale(srv, req->scale_pct);
    return 0;
}

static int srv_on_set_buffer_scale(void *user_ctx, const wm_msg_hdr_t *hdr,
                                   const wm_req_set_buffer_scale_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    uint32_t client_idx = dctx->client_idx;

    wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                     hdr->object_id);
    if (!w) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_SET_BUFFER_SCALE, hdr->object_id);
        return 0;
    }
    if (!wm_scale_is_valid(req->scale_pct)) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                   WM_REQ_SET_BUFFER_SCALE, req->scale_pct);
        return 0;
    }
    srv->win_shm[w->handle - 1u].pending_buffer_scale_pct = req->scale_pct;
    return 0;
}

static int srv_on_set_cursor(void *user_ctx, const wm_msg_hdr_t *hdr,
                             const wm_req_set_cursor_t *req)
{
    wm_srv_dispatch_ctx_t *dctx = (wm_srv_dispatch_ctx_t *)user_ctx;
    wm_server_t *srv = dctx->srv;
    uint32_t client_idx = dctx->client_idx;

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx, hdr->object_id);
    if (!win) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_SET_CURSOR, hdr->object_id);
        return 0;
    }
    if (wm_scene_set_window_cursor(&srv->scene, win->handle,
                                   (wm_cursor_shape_t)req->shape) != 0) {
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                   WM_REQ_SET_CURSOR, req->shape);
    }
    return 0;
}

static const wm_proto_req_ops_t s_wm_srv_req_ops = {
    .on_hello                = srv_on_hello,
    .on_create_surface       = srv_on_create_surface,
    .on_destroy_surface      = srv_on_destroy_surface,
    .on_set_title            = srv_on_set_title,
    .on_set_app_id           = srv_on_set_app_id,
    .on_attach_shm           = srv_on_attach_shm,
    .on_damage               = srv_on_damage,
    .on_commit               = srv_on_commit,
    .on_ack_configure        = srv_on_ack_configure,
    .on_request_grab         = srv_on_request_grab,
    .on_ping                 = srv_on_ping,
    .on_attach_shm_fd        = srv_on_attach_shm_fd,
    .on_clipboard_set        = srv_on_clipboard_set,
    .on_clipboard_get        = srv_on_clipboard_get,
    .on_attach_inline        = srv_on_attach_inline,
    .on_put_pixels           = srv_on_put_pixels,
    .on_create_layer_surface = srv_on_create_layer_surface,
    .on_create_layer_surface_v2 = srv_on_create_layer_surface_v2,
    .on_set_input_rect          = srv_on_set_input_rect,
    .on_shell_list_windows      = srv_on_shell_list_windows,
    .on_shell_window_action     = srv_on_shell_window_action,
    .on_shell_set_config        = srv_on_shell_set_config,
    .on_set_scale               = srv_on_set_scale,
    .on_set_buffer_scale        = srv_on_set_buffer_scale,
    .on_shell_set_theme         = srv_on_shell_set_theme,
    .on_set_cursor              = srv_on_set_cursor,
};

/* -------------------------------------------------------------------------
 * Unified AF_UNIX + TCP client read & framing loop
 * ------------------------------------------------------------------------- */

void wm_server_handle_client_read(wm_server_t *srv, uint32_t client_idx)
{
    if (!srv || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use) {
        return;
    }
    if (!c->rx_ptr || c->rx_cap == 0u) {
        wm_server_drop_client(srv, client_idx);
        return;
    }

    uint32_t max_body = c->is_tcp ? WM_V2_MAX_PAYLOAD_BYTES : WM_MAX_PAYLOAD_BYTES;

    for (;;) {
        if (c->rx_len >= c->rx_cap) {
            wm_server_drop_client(srv, client_idx);
            return;
        }

        size_t recv_start = c->rx_len;
        ssize_t n = 0;

        if (c->is_tcp) {
            n = recv(c->fd, c->rx_ptr + c->rx_len,
                     c->rx_cap - c->rx_len, MSG_DONTWAIT);
        } else {
            struct iovec iov = {
                .iov_base = c->rx_ptr + c->rx_len,
                .iov_len = c->rx_cap - c->rx_len,
            };
            union {
                char buf[CMSG_SPACE(sizeof(int) * 8u)];
                struct cmsghdr align;
            } cbuf;
            memset(&cbuf, 0, sizeof(cbuf));

            struct msghdr msg;
            memset(&msg, 0, sizeof(msg));
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = cbuf.buf;
            msg.msg_controllen = sizeof(cbuf.buf);

            n = recvmsg(c->fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
            if (n > 0) {
                bool cmsg_err = (msg.msg_flags & MSG_CTRUNC) != 0;
                for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
                     cm != NULL;
                     cm = CMSG_NXTHDR(&msg, cm)) {
                    if (cm->cmsg_level == SOL_SOCKET &&
                        cm->cmsg_type == SCM_RIGHTS &&
                        cm->cmsg_len >= CMSG_LEN(0)) {
                        size_t data_len = (size_t)cm->cmsg_len - (size_t)CMSG_LEN(0);
                        size_t fd_cnt = data_len / sizeof(int);
                        const unsigned char *data = CMSG_DATA(cm);
                        for (size_t i = 0; i < fd_cnt; ++i) {
                            int rfd = -1;
                            memcpy(&rfd, data + i * sizeof(int), sizeof(int));
                            if (cmsg_err || c->rx_fd_count >= WM_SERVER_MAX_RX_FDS) {
                                if (rfd >= 0) {
                                    close(rfd);
                                }
                                cmsg_err = true;
                            } else if (rfd >= 0) {
                                c->rx_fds[c->rx_fd_count].fd = rfd;
                                c->rx_fds[c->rx_fd_count].rx_offset = recv_start;
                                c->rx_fd_count++;
                            }
                        }
                    }
                }
                if (cmsg_err) {
                    close_all_rx_fds(c);
                    send_error(srv, client_idx, 0u, WM_ERR_PROTOCOL, 0u, 0u);
                    c->drop_requested = true;
                    wm_server_flush_client(srv, client_idx);
                    wm_server_drop_client(srv, client_idx);
                    return;
                }
            }
        }

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            wm_server_drop_client(srv, client_idx);
            return;
        }
        if (n == 0) {
            wm_server_drop_client(srv, client_idx);
            return;
        }

        c->rx_len += (size_t)n;

        size_t offset = 0;
        while (offset < c->rx_len && !c->drop_requested) {
            wm_msg_hdr_t hdr;
            const uint8_t *payload = NULL;
            size_t consumed = 0;
            int rc = wm_proto_try_decode_frame_ex(c->rx_ptr + offset,
                                                  c->rx_len - offset,
                                                  max_body,
                                                  &hdr, &payload, &consumed);
            if (rc == 0) {
                break;
            }
            if (rc < 0 || (!c->is_tcp && hdr.version != WM_PROTO_VERSION)) {
                close_all_rx_fds(c);
                send_error(srv, client_idx, 0u, WM_ERR_PROTOCOL, 0u, 0u);
                c->drop_requested = true;
                break;
            }

            size_t frame_start = offset;
            int attached_fd = -1;
            if (!c->is_tcp && hdr.type == WM_REQ_ATTACH_SHM_FD) {
                attached_fd = pop_rx_fd_for_frame(c, frame_start);
            }

            wm_srv_dispatch_ctx_t dctx = {
                .srv = srv,
                .client_idx = client_idx,
            };
            wm_proto_dispatch_err_t derr;
            memset(&derr, 0, sizeof(derr));
            int drc = wm_proto_dispatch_req(&c->chan, &hdr, payload, attached_fd,
                                            &s_wm_srv_req_ops, &dctx, &derr);
            if (drc != 0) {
                if (attached_fd >= 0) {
                    close(attached_fd);
                }
                send_error(srv, client_idx, derr.object_id, derr.code,
                           derr.req_type, derr.detail);
                if (derr.fatal_drop ||
                    (!c->is_tcp && hdr.type == WM_REQ_ATTACH_SHM_FD && attached_fd < 0)) {
                    close_all_rx_fds(c);
                    c->drop_requested = true;
                    break;
                }
            }
            offset += consumed;
        }

        if (offset > 0 && offset < c->rx_len) {
            memmove(c->rx_ptr, c->rx_ptr + offset, c->rx_len - offset);
        }
        c->rx_len -= offset;
        if (!c->is_tcp && offset > 0u) {
            for (size_t i = 0; i < c->rx_fd_count; ++i) {
                if (c->rx_fds[i].rx_offset >= offset) {
                    c->rx_fds[i].rx_offset -= offset;
                } else {
                    c->rx_fds[i].rx_offset = 0u;
                }
            }
        }
        /* Any fd still queued after draining all complete frames with no
         * partial frame remaining is a stray/unmatched fd -> protocol error. */
        if (!c->is_tcp && !c->drop_requested && c->rx_len == 0u && c->rx_fd_count > 0u) {
            close_all_rx_fds(c);
            send_error(srv, client_idx, 0u, WM_ERR_PROTOCOL, 0u, 0u);
            c->drop_requested = true;
        }

        if (c->drop_requested) {
            close_all_rx_fds(c);
            wm_server_flush_client(srv, client_idx);
            wm_server_drop_client(srv, client_idx);
            wm_server_flush_shell_events(srv);
            return;
        }
    }
    wm_server_flush_shell_events(srv);
}

void wm_server_flush_client(wm_server_t *srv, uint32_t client_idx)
{
    if (!srv || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use || c->tx_len == 0u) {
        return;
    }

    size_t sent_total = 0;
    while (sent_total < c->tx_len) {
        ssize_t n = send(c->fd, c->tx_buf + sent_total,
                         c->tx_len - sent_total, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            wm_server_drop_client(srv, client_idx);
            return;
        }
        if (n == 0) {
            break;
        }
        sent_total += (size_t)n;
    }

    if (sent_total > 0u) {
        if (sent_total < c->tx_len) {
            memmove(c->tx_buf, c->tx_buf + sent_total, c->tx_len - sent_total);
        }
        c->tx_len -= sent_total;
    }
}

void wm_server_flush_all(wm_server_t *srv)
{
    if (!srv) {
        return;
    }
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (srv->clients[i].in_use) {
            wm_server_flush_client(srv, i);
        }
    }
}

void wm_server_drain_releases(wm_server_t *srv)
{
    if (!srv) {
        return;
    }
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &srv->scene.windows[i];
        if (!w->in_use || w->client_idx >= WM_MAX_CLIENTS) {
            continue;
        }
        wm_win_shm_state_t *wst = &srv->win_shm[i];
        wm_client_conn_t *c = &srv->clients[w->client_idx];
        for (size_t ri = 0; ri < wst->pending_release_count; ++ri) {
            uint8_t frame[64];
            size_t out_len = 0;
            if (wm_proto_encode_evt_buffer_release(frame, sizeof(frame),
                                                   client_tx_version(c),
                                                   w->surface_id,
                                                   &wst->pending_release[ri],
                                                   &out_len) == 0) {
                queue_raw_frame(srv, w->client_idx, frame, out_len);
            }
        }
        wst->pending_release_count = 0u;
    }
    wm_server_flush_shell_events(srv);
}

const wm_shm_slot_t *wm_server_get_active_slot(const wm_server_t *srv,
                                                wm_win_handle_t h)
{
    if (!srv || h == 0 || h > WM_MAX_WINDOWS) {
        return NULL;
    }
    const wm_win_shm_state_t *wst = &srv->win_shm[h - 1u];
    if (!wst->has_active) {
        return NULL;
    }
    const wm_shm_slot_t *s = &wst->slots[wst->active_slot];
    return s->mapped ? s : NULL;
}

uint32_t wm_server_client_count(const wm_server_t *srv)
{
    if (!srv) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (srv->clients[i].in_use) {
            count++;
        }
    }
    return count;
}

uint32_t wm_server_mapped_window_count(const wm_server_t *srv)
{
    if (!srv) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        if (srv->scene.windows[i].in_use && srv->scene.windows[i].mapped) {
            count++;
        }
    }
    return count;
}

bool wm_server_mapped_passive_background(const wm_server_t *srv, uint32_t *out_pid)
{
    if (out_pid) {
        *out_pid = 0u;
    }
    if (!srv) {
        return false;
    }
    const wm_scene_t *sc = &srv->scene;
    for (uint32_t i = sc->z_count; i > 0; --i) {
        const wm_window_t *w = wm_scene_get_window_const(sc, sc->z_order[i - 1u]);
        if (!w || !w->mapped || !w->passive || w->layer != WM_LAYER_BACKGROUND) {
            continue;
        }
        if (out_pid && w->client_idx < WM_MAX_CLIENTS &&
            srv->clients[w->client_idx].in_use) {
            *out_pid = srv->clients[w->client_idx].peer_pid;
        }
        return true;
    }
    return false;
}
