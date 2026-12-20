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

static void queue_client_frame(wm_server_t *srv, uint32_t client_idx,
                               uint16_t type, uint32_t object_id,
                               const void *payload, uint32_t payload_len)
{
    if (!srv || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use || c->drop_requested) {
        return;
    }
    size_t needed = sizeof(wm_msg_hdr_t) + payload_len;
    if (c->tx_len + needed > WM_CLIENT_TX_CAP) {
        /* Try flushing once before declaring slow-client overflow */
        wm_server_flush_client(srv, client_idx);
        if (!c->in_use || c->drop_requested || c->tx_len + needed > WM_CLIENT_TX_CAP) {
            c->drop_requested = true;
            return;
        }
    }
    size_t out_len = 0;
    if (wm_proto_encode_frame(c->tx_buf + c->tx_len,
                              WM_CLIENT_TX_CAP - c->tx_len,
                              type, object_id, payload, payload_len,
                              &out_len) == 0) {
        c->tx_len += out_len;
    }
}

static void send_error(wm_server_t *srv, uint32_t client_idx,
                       uint32_t object_id, wm_err_t code,
                       uint32_t req_type, uint32_t detail)
{
    wm_evt_error_t err = {
        .code = (uint32_t)code,
        .req_type = req_type,
        .detail = detail,
        .reserved = 0,
    };
    queue_client_frame(srv, client_idx, WM_EVT_ERROR, object_id, &err, sizeof(err));
}

/* Scene callbacks */
static void ops_emit_configure(void *ctx, const wm_window_t *win,
                               const wm_evt_configure_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    queue_client_frame(srv, win->client_idx, WM_EVT_CONFIGURE,
                       win->surface_id, evt, sizeof(*evt));
}

static void ops_emit_key(void *ctx, const wm_window_t *win,
                         const wm_evt_key_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    queue_client_frame(srv, win->client_idx, WM_EVT_KEY,
                       win->surface_id, evt, sizeof(*evt));
}

static void ops_emit_pointer(void *ctx, const wm_window_t *win,
                             const wm_evt_pointer_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    queue_client_frame(srv, win->client_idx, WM_EVT_POINTER,
                       win->surface_id, evt, sizeof(*evt));
}

static void ops_emit_focus(void *ctx, const wm_window_t *win,
                           const wm_evt_focus_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    queue_client_frame(srv, win->client_idx, WM_EVT_FOCUS,
                       win->surface_id, evt, sizeof(*evt));
}

static void ops_emit_grab_state(void *ctx, const wm_window_t *win,
                                const wm_evt_grab_state_t *evt)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    queue_client_frame(srv, win->client_idx, WM_EVT_GRAB_STATE,
                       win->surface_id, evt, sizeof(*evt));
}

static void ops_emit_close(void *ctx, const wm_window_t *win)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    queue_client_frame(srv, win->client_idx, WM_EVT_CLOSE,
                       win->surface_id, NULL, 0);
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

static void ops_on_scale_request(void *ctx, uint32_t new_scale_pct)
{
    wm_server_t *srv = (wm_server_t *)ctx;
    (void)wm_server_set_scale(srv, new_scale_pct);
}

void wm_server_init_scaled(wm_server_t *srv, int32_t phys_w, int32_t phys_h,
                           uint32_t scale_pct)
{
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    srv->tcp_listen_fd = -1;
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
        .on_scale_request = ops_on_scale_request,
    };
    wm_scene_init_scaled(&srv->scene, phys_w, phys_h, scale_pct, &ops, srv);
}

void wm_server_init(wm_server_t *srv, int32_t screen_w, int32_t screen_h)
{
    wm_server_init_scaled(srv, screen_w, screen_h, WM_SCALE_PCT_100);
}

bool wm_server_set_scale(wm_server_t *srv, uint32_t new_scale_pct)
{
    if (!srv || !wm_scene_set_scale(&srv->scene, new_scale_pct)) {
        return false;
    }

    wm_evt_output_scale_t sev = {
        .scale_pct = srv->scene.scale_pct,
        .logical_width = (uint32_t)srv->scene.screen_w,
        .logical_height = (uint32_t)srv->scene.screen_h,
        .phys_width = (uint32_t)srv->scene.phys_w,
        .phys_height = (uint32_t)srv->scene.phys_h,
        .reserved = 0u,
    };
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        wm_client_conn_t *c = &srv->clients[i];
        if (c->in_use && c->greeted && !c->drop_requested &&
            (c->capabilities & WM_CAP_SCALE) != 0u) {
            queue_client_frame(srv, i, WM_EVT_OUTPUT_SCALE, 0u,
                               &sev, sizeof(sev));
        }
    }

    uint32_t max_w = srv->scene.screen_w < (int32_t)WM_MAX_SURFACE_DIM
                         ? (uint32_t)srv->scene.screen_w
                         : WM_MAX_SURFACE_DIM;
    uint32_t max_h = srv->scene.screen_h < (int32_t)WM_MAX_SURFACE_DIM
                         ? (uint32_t)srv->scene.screen_h
                         : WM_MAX_SURFACE_DIM;
    if (max_w < (uint32_t)WM_MIN_CONTENT_W) {
        max_w = (uint32_t)WM_MIN_CONTENT_W;
    }
    if (max_h < (uint32_t)WM_MIN_CONTENT_H) {
        max_h = (uint32_t)WM_MIN_CONTENT_H;
    }

    for (uint32_t i = 0; i < WM_MAX_WINDOWS; ++i) {
        wm_window_t *w = &srv->scene.windows[i];
        if (!w->in_use || !w->mapped || w->client_idx >= WM_MAX_CLIENTS) {
            continue;
        }
        wm_client_conn_t *c = &srv->clients[w->client_idx];
        if (!c->in_use || !c->greeted || c->drop_requested) {
            continue;
        }
        uint32_t target_w = w->content_w;
        uint32_t target_h = w->content_h;
        bool clamped = false;
        if ((w->flags & WM_SURFACE_FLAG_RESIZABLE) != 0u) {
            if (target_w > max_w) {
                target_w = max_w;
                clamped = true;
            }
            if (target_h > max_h) {
                target_h = max_h;
                clamped = true;
            }
        }
        if (clamped || (c->capabilities & WM_CAP_SCALE) != 0u) {
            srv->scene.next_serial++;
            if (srv->scene.next_serial == 0u) {
                srv->scene.next_serial = 1u;
            }
            w->pending_cfg_serial = srv->scene.next_serial;
            wm_evt_configure_t cfg = {
                .serial = w->pending_cfg_serial,
                .width = target_w,
                .height = target_h,
                .state_flags = (srv->scene.focused_win == w->handle)
                                   ? WM_STATE_ACTIVATED
                                   : 0u,
                .reserved0 = 0u,
                .reserved1 = 0u,
            };
            queue_client_frame(srv, w->client_idx, WM_EVT_CONFIGURE,
                               w->surface_id, &cfg, sizeof(cfg));
        }
    }

    return true;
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
    }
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

    close_all_rx_fds(c);
    if (c->fd >= 0) {
        close(c->fd);
    }
    free(c->v2_rx_buf);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static bool has_nul_terminated(const char *s, size_t max_len)
{
    for (size_t i = 0; i < max_len; ++i) {
        if (s[i] == '\0') {
            return true;
        }
    }
    return false;
}

static void handle_attach_shm(wm_server_t *srv, uint32_t client_idx,
                              wm_window_t *win, const uint8_t *payload,
                              uint32_t length)
{
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (c->is_tcp) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PERMISSION,
                   WM_REQ_ATTACH_SHM, 0u);
        return;
    }
    if (length != sizeof(wm_req_attach_shm_t)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_ATTACH_SHM, length);
        return;
    }
    wm_req_attach_shm_t req;
    memcpy(&req, payload, sizeof(req));

    if (req.buffer_id >= 2u || req.buffer_gen == 0u || req.reserved != 0u ||
        !has_nul_terminated(req.shm_name, sizeof(req.shm_name))) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM, req.buffer_id);
        return;
    }

    if (wm_proto_validate_shm_name(req.shm_name, c->peer_pid) != 0 ||
        wm_proto_validate_surface_dims(req.width, req.height, req.stride,
                                       req.format, req.byte_size) != 0) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM, req.buffer_id);
        return;
    }

    char posix_name[WM_SHM_NAME_MAX + 2u];
    int n = snprintf(posix_name, sizeof(posix_name), "/%s", req.shm_name);
    if (n <= 1 || (size_t)n >= sizeof(posix_name)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM, req.buffer_id);
        return;
    }

    int shm_fd = shm_open(posix_name, O_RDONLY, 0);
    if (shm_fd < 0) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM, (uint32_t)errno);
        return;
    }
    /* Immediately unlink regardless of subsequent fstat/mmap outcome */
    shm_unlink(posix_name);

    struct stat st;
    memset(&st, 0, sizeof(st));
    if (fstat(shm_fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size < (uint64_t)req.byte_size) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM, req.buffer_id);
        return;
    }

    void *addr = mmap(NULL, req.byte_size, PROT_READ, MAP_SHARED, shm_fd, 0);
    close(shm_fd);
    if (addr == MAP_FAILED) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM, (uint32_t)errno);
        return;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    wm_shm_slot_t new_slot = {
        .mapped = true,
        .is_inline = false,
        .buffer_gen = req.buffer_gen,
        .width = req.width,
        .height = req.height,
        .stride = req.stride,
        .format = req.format,
        .byte_size = req.byte_size,
        .addr = addr,
    };

    bool slot_is_active = wst->has_active && wst->active_slot == req.buffer_id;
    if (slot_is_active) {
        /* Preserve active front-buffer for redraws until new COMMIT; prevent leak on repeated resize */
        unmap_slot_acct(&wst->pending_slots[req.buffer_id], c);
        wst->pending_slots[req.buffer_id] = new_slot;
    } else {
        unmap_slot_acct(&wst->slots[req.buffer_id], c);
        wst->slots[req.buffer_id] = new_slot;
    }
}

static void handle_attach_shm_fd(wm_server_t *srv, uint32_t client_idx,
                                 const wm_msg_hdr_t *hdr, const uint8_t *payload,
                                 int shm_fd)
{
    wm_client_conn_t *c = &srv->clients[client_idx];

    if (!c->greeted) {
        close(shm_fd);
        send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                   WM_REQ_ATTACH_SHM_FD, 0);
        c->drop_requested = true;
        return;
    }

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                       hdr->object_id);
    if (!win) {
        close(shm_fd);
        send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                   WM_REQ_ATTACH_SHM_FD, hdr->object_id);
        return;
    }

    if (hdr->length != sizeof(wm_req_attach_shm_t)) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_ATTACH_SHM_FD, hdr->length);
        return;
    }

    wm_req_attach_shm_t req;
    memcpy(&req, payload, sizeof(req));

    if (req.buffer_id >= 2u || req.buffer_gen == 0u || req.reserved != 0u ||
        req.shm_name[0] != '\0' ||
        wm_proto_validate_surface_dims(req.width, req.height, req.stride,
                                       req.format, req.byte_size) != 0) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_SHM_FD, req.buffer_id);
        return;
    }

    int seals = fcntl(shm_fd, F_GET_SEALS);
    if (seals < 0 || (seals & F_SEAL_SHRINK) == 0) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM_FD, req.buffer_id);
        return;
    }

    struct stat st;
    memset(&st, 0, sizeof(st));
    if (fstat(shm_fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size < (uint64_t)req.byte_size) {
        close(shm_fd);
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM_FD, req.buffer_id);
        return;
    }

    void *addr = mmap(NULL, req.byte_size, PROT_READ, MAP_SHARED, shm_fd, 0);
    close(shm_fd);
    if (addr == MAP_FAILED) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_SHM_FAILED,
                   WM_REQ_ATTACH_SHM_FD, (uint32_t)errno);
        return;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    wm_shm_slot_t new_slot = {
        .mapped = true,
        .is_inline = false,
        .buffer_gen = req.buffer_gen,
        .width = req.width,
        .height = req.height,
        .stride = req.stride,
        .format = req.format,
        .byte_size = req.byte_size,
        .addr = addr,
    };

    bool slot_is_active = wst->has_active && wst->active_slot == req.buffer_id;
    if (slot_is_active) {
        unmap_slot_acct(&wst->pending_slots[req.buffer_id], c);
        wst->pending_slots[req.buffer_id] = new_slot;
    } else {
        unmap_slot_acct(&wst->slots[req.buffer_id], c);
        wst->slots[req.buffer_id] = new_slot;
    }
}

static void handle_attach_inline(wm_server_t *srv, uint32_t client_idx,
                                 wm_window_t *win, const uint8_t *payload,
                                 uint32_t length)
{
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->is_tcp) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PERMISSION,
                   WM_REQ_ATTACH_INLINE, 0u);
        return;
    }
    if (length != sizeof(wm_req_attach_inline_t)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_ATTACH_INLINE, length);
        return;
    }

    wm_req_attach_inline_t req;
    memcpy(&req, payload, sizeof(req));
    if (req.buffer_id >= 2u || req.buffer_gen == 0u ||
        wm_proto_validate_surface_dims(req.width, req.height, req.stride,
                                       req.format, req.byte_size) != 0) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_ATTACH_INLINE, req.buffer_id);
        return;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    bool slot_is_active = wst->has_active && wst->active_slot == req.buffer_id;
    wm_shm_slot_t *target = slot_is_active ? &wst->pending_slots[req.buffer_id]
                                           : &wst->slots[req.buffer_id];

    uint64_t reclaim = (target->mapped && target->is_inline)
                           ? (uint64_t)target->byte_size
                           : 0u;
    uint64_t projected = (c->inline_bytes_total >= reclaim)
                             ? (c->inline_bytes_total - reclaim)
                             : 0u;
    if (projected + (uint64_t)req.byte_size > (uint64_t)WM_CLIENT_MAX_INLINE_BYTES) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_ATTACH_INLINE, req.byte_size);
        return;
    }

    void *addr = mmap(NULL, req.byte_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (addr == MAP_FAILED) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_NO_MEMORY,
                   WM_REQ_ATTACH_INLINE, (uint32_t)errno);
        return;
    }

    unmap_slot_acct(target, c);
    *target = (wm_shm_slot_t){
        .mapped = true,
        .is_inline = true,
        .buffer_gen = req.buffer_gen,
        .width = req.width,
        .height = req.height,
        .stride = req.stride,
        .format = req.format,
        .byte_size = req.byte_size,
        .addr = addr,
    };
    c->inline_bytes_total += (uint64_t)req.byte_size;
}

static void handle_put_pixels(wm_server_t *srv, uint32_t client_idx,
                              wm_window_t *win, const uint8_t *payload,
                              uint32_t length)
{
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->is_tcp) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PERMISSION,
                   WM_REQ_PUT_PIXELS, 0u);
        return;
    }
    if (length < sizeof(wm_req_put_pixels_t)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_PUT_PIXELS, length);
        return;
    }

    wm_req_put_pixels_t req;
    memcpy(&req, payload, sizeof(req));
    if (req.buffer_id >= 2u || req.buffer_gen == 0u ||
        req.w == 0u || req.h == 0u ||
        (length - (uint32_t)sizeof(req)) != req.payload_bytes) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req.buffer_id);
        return;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    wm_shm_slot_t *slot = NULL;
    if (wst->pending_slots[req.buffer_id].mapped &&
        wst->pending_slots[req.buffer_id].is_inline &&
        wst->pending_slots[req.buffer_id].buffer_gen == req.buffer_gen) {
        slot = &wst->pending_slots[req.buffer_id];
    } else if (wst->slots[req.buffer_id].mapped &&
               wst->slots[req.buffer_id].is_inline &&
               wst->slots[req.buffer_id].buffer_gen == req.buffer_gen) {
        slot = &wst->slots[req.buffer_id];
    }
    if (!slot || !slot->addr) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req.buffer_id);
        return;
    }

    if (req.x >= slot->width || req.y >= slot->height ||
        req.w > slot->width - req.x || req.h > slot->height - req.y) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req.x);
        return;
    }

    uint64_t expected_raw = (uint64_t)req.w * (uint64_t)req.h * 4u;
    if (expected_raw == 0u || expected_raw > (uint64_t)WM_PIXEL_TILE_MAX_RAW ||
        (uint64_t)req.raw_bytes != expected_raw) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req.raw_bytes);
        return;
    }

    const uint8_t *src_pixels = NULL;
    const uint8_t *wire_data = payload + sizeof(req);
    if (req.encoding == WM_PIXEL_ENC_RAW) {
        if (req.payload_bytes != req.raw_bytes) {
            send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                       WM_REQ_PUT_PIXELS, req.payload_bytes);
            return;
        }
        src_pixels = wire_data;
    } else if (req.encoding == WM_PIXEL_ENC_LZ4) {
        int dlen = wm_proto_lz4_decompress(wire_data, req.payload_bytes,
                                           g_wm_lz4_scratch, req.raw_bytes);
        if (dlen < 0 || (uint32_t)dlen != req.raw_bytes) {
            send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                       WM_REQ_PUT_PIXELS, req.payload_bytes);
            return;
        }
        src_pixels = g_wm_lz4_scratch;
    } else {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_PUT_PIXELS, req.encoding);
        return;
    }

    uint32_t row_bytes = req.w * 4u;
    for (uint32_t row = 0; row < req.h; ++row) {
        uint8_t *dst_row = (uint8_t *)slot->addr +
                           (size_t)(req.y + row) * (size_t)slot->stride +
                           (size_t)req.x * 4u;
        memcpy(dst_row, src_pixels + (size_t)row * (size_t)row_bytes, row_bytes);
    }

    wm_irect_t ir = {
        (int32_t)req.x,
        (int32_t)req.y,
        (int32_t)req.w,
        (int32_t)req.h,
    };
    wm_rect_list_push(wst->pending_damage, &wst->pending_damage_count,
                      WM_WIN_DAMAGE_CAP, ir,
                      (int32_t)WM_MAX_SURFACE_DIM,
                      (int32_t)WM_MAX_SURFACE_DIM);
}

static void handle_damage(wm_server_t *srv, uint32_t client_idx,
                          wm_window_t *win, const uint8_t *payload,
                          uint32_t length)
{
    if (length < sizeof(wm_req_damage_t)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_DAMAGE, length);
        return;
    }
    wm_req_damage_t hdr;
    memcpy(&hdr, payload, sizeof(hdr));
    if (hdr.count == 0u || hdr.count > WM_MAX_DAMAGE_RECTS || hdr.reserved != 0u ||
        length != sizeof(wm_req_damage_t) + hdr.count * sizeof(wm_rect_t)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_DAMAGE, hdr.count);
        return;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    const uint8_t *rects_ptr = payload + sizeof(wm_req_damage_t);
    for (uint32_t i = 0; i < hdr.count; ++i) {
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
}

static void handle_commit(wm_server_t *srv, uint32_t client_idx,
                          wm_window_t *win, const uint8_t *payload,
                          uint32_t length)
{
    wm_client_conn_t *c = &srv->clients[client_idx];

    if (length != sizeof(wm_req_commit_t)) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_PROTOCOL,
                   WM_REQ_COMMIT, length);
        return;
    }
    wm_req_commit_t req;
    memcpy(&req, payload, sizeof(req));
    if (req.buffer_id >= 2u || req.buffer_gen == 0u || req.flags != 0u) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_COMMIT, req.buffer_id);
        return;
    }

    wm_win_shm_state_t *wst = &srv->win_shm[win->handle - 1u];
    bool in_pending = wst->pending_slots[req.buffer_id].mapped &&
                      wst->pending_slots[req.buffer_id].buffer_gen == req.buffer_gen;
    bool in_slots = wst->slots[req.buffer_id].mapped &&
                    wst->slots[req.buffer_id].buffer_gen == req.buffer_gen;
    if (!in_pending && !in_slots) {
        send_error(srv, client_idx, win->surface_id, WM_ERR_INVALID_ARG,
                   WM_REQ_COMMIT, req.buffer_id);
        return;
    }

    if (wst->has_active &&
        (wst->active_slot != req.buffer_id || wst->active_gen != req.buffer_gen)) {
        queue_release_event(wst, wst->active_slot, wst->active_gen);
    }

    if (in_pending) {
        unmap_slot_acct(&wst->slots[req.buffer_id], c);
        wst->slots[req.buffer_id] = wst->pending_slots[req.buffer_id];
        memset(&wst->pending_slots[req.buffer_id], 0,
               sizeof(wst->pending_slots[req.buffer_id]));
    }

    /* Promote any other pending slot from the same resize (same gen or matching dims) */
    uint32_t other = 1u - req.buffer_id;
    if (wst->pending_slots[other].mapped &&
        (wst->pending_slots[other].buffer_gen == req.buffer_gen ||
         (wst->pending_slots[other].width == wst->slots[req.buffer_id].width &&
          wst->pending_slots[other].height == wst->slots[req.buffer_id].height))) {
        unmap_slot_acct(&wst->slots[other], c);
        wst->slots[other] = wst->pending_slots[other];
        memset(&wst->pending_slots[other], 0, sizeof(wst->pending_slots[other]));
    }

    wst->has_active = true;
    wst->active_slot = req.buffer_id;
    wst->active_gen = req.buffer_gen;

    uint32_t bscale = wm_scale_is_valid(wst->pending_buffer_scale_pct)
                          ? wst->pending_buffer_scale_pct
                          : WM_SCALE_PCT_100;
    wst->slots[wst->active_slot].buffer_scale_pct = bscale;

    const wm_shm_slot_t *active = &wst->slots[wst->active_slot];
    uint32_t exp_pw = wm_scale_to_phys_u32(win->content_w, bscale);
    uint32_t exp_ph = wm_scale_to_phys_u32(win->content_h, bscale);
    if (active->width != exp_pw || active->height != exp_ph) {
        uint32_t new_lw = wm_scale_to_logical_round_u32(active->width, bscale);
        uint32_t new_lh = wm_scale_to_logical_round_u32(active->height, bscale);
        if (new_lw == 0u) {
            new_lw = 1u;
        }
        if (new_lh == 0u) {
            new_lh = 1u;
        }
        if (new_lw != win->content_w || new_lh != win->content_h) {
            wm_scene_apply_commit_size(&srv->scene, win->handle, new_lw, new_lh);
        }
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
            wm_scene_damage_buffer(&srv->scene, win->handle,
                                   wst->pending_damage[i],
                                   active->width, active->height);
        }
    }
    wst->pending_damage_count = 0u;
}

static void dispatch_frame(wm_server_t *srv, uint32_t client_idx,
                           const wm_msg_hdr_t *hdr, const uint8_t *payload)
{
    wm_client_conn_t *c = &srv->clients[client_idx];

    if (!c->greeted) {
        if (hdr->type != WM_REQ_HELLO || hdr->object_id != 0u ||
            hdr->length != sizeof(wm_req_hello_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       hdr->type, 0);
            c->drop_requested = true;
            return;
        }
        wm_req_hello_t hello;
        memcpy(&hello, payload, sizeof(hello));
        if (hello.client_version != WM_PROTO_VERSION &&
            hello.client_version != WM_PROTO_VERSION_V2) {
            send_error(srv, client_idx, 0, WM_ERR_PROTOCOL,
                       WM_REQ_HELLO, hello.client_version);
            c->drop_requested = true;
            return;
        }
        if (!c->is_tcp && hello.client_version != WM_PROTO_VERSION) {
            send_error(srv, client_idx, 0, WM_ERR_PROTOCOL,
                       WM_REQ_HELLO, hello.client_version);
            c->drop_requested = true;
            return;
        }
        c->greeted = true;
        c->capabilities = hello.capabilities;
        wm_evt_welcome_t welcome = {
            .server_version = c->is_tcp ? WM_PROTO_VERSION_V2 : WM_PROTO_VERSION,
            .capabilities = c->is_tcp
                                ? (hello.capabilities &
                                   (WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS |
                                    WM_CAP_LZ4_PIXELS | WM_CAP_SCALE))
                                : (WM_CAP_SHM_FD | WM_CAP_CLIPBOARD |
                                   (hello.capabilities & WM_CAP_SCALE)),
            .screen_width = (uint32_t)srv->scene.screen_w,
            .screen_height = (uint32_t)srv->scene.screen_h,
            .format = WM_FORMAT_XRGB8888,
            .scale_pct = srv->scene.scale_pct,
        };
        queue_client_frame(srv, client_idx, WM_EVT_WELCOME, 0,
                           &welcome, sizeof(welcome));
        return;
    }

    switch (hdr->type) {
    case WM_REQ_HELLO:
        send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                   WM_REQ_HELLO, 0);
        c->drop_requested = true;
        return;

    case WM_REQ_PING: {
        if (hdr->object_id != 0u || hdr->length != sizeof(wm_req_ping_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_PING, hdr->length);
            return;
        }
        wm_req_ping_t ping;
        memcpy(&ping, payload, sizeof(ping));
        if (ping.reserved != 0u) {
            send_error(srv, client_idx, 0, WM_ERR_INVALID_ARG,
                       WM_REQ_PING, ping.reserved);
            return;
        }
        wm_evt_pong_t pong = {.serial = ping.serial, .reserved = 0};
        queue_client_frame(srv, client_idx, WM_EVT_PONG, 0,
                           &pong, sizeof(pong));
        return;
    }

    case WM_REQ_CLIPBOARD_SET: {
        if ((c->capabilities & WM_CAP_CLIPBOARD) == 0u) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_CLIPBOARD_SET, 0u);
            return;
        }
        if (hdr->object_id != 0u || hdr->length < sizeof(wm_req_clipboard_set_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_CLIPBOARD_SET, hdr->length);
            return;
        }
        wm_req_clipboard_set_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.reserved != 0u ||
            req.mime_type != WM_CLIP_MIME_TEXT_UTF8 ||
            req.byte_len > WM_CLIPBOARD_MAX_BYTES ||
            (hdr->length - (uint32_t)sizeof(req)) != req.byte_len) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_CLIPBOARD_SET, req.byte_len);
            return;
        }
        if (req.byte_len > 0u) {
            memcpy(srv->clipboard_data, payload + sizeof(req), req.byte_len);
        }
        srv->clipboard_len = req.byte_len;
        srv->clipboard_mime = req.mime_type;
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
            if (i == client_idx) {
                continue;
            }
            wm_client_conn_t *other = &srv->clients[i];
            if (other->in_use && other->greeted && !other->drop_requested &&
                (other->capabilities & WM_CAP_CLIPBOARD) != 0u) {
                queue_client_frame(srv, i, WM_EVT_CLIPBOARD_CHANGED, 0u,
                                   &changed, sizeof(changed));
            }
        }
        return;
    }

    case WM_REQ_CLIPBOARD_GET: {
        if ((c->capabilities & WM_CAP_CLIPBOARD) == 0u) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_CLIPBOARD_GET, 0u);
            return;
        }
        if (hdr->object_id != 0u || hdr->length != sizeof(wm_req_clipboard_get_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_CLIPBOARD_GET, hdr->length);
            return;
        }
        wm_req_clipboard_get_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.reserved != 0u) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_CLIPBOARD_GET, req.reserved);
            return;
        }
        uint8_t out_buf[sizeof(wm_evt_clipboard_data_t) + WM_CLIPBOARD_MAX_BYTES];
        wm_evt_clipboard_data_t ev = {
            .serial = req.serial,
            .mime_type = srv->clipboard_mime,
            .byte_len = srv->clipboard_len,
            .generation = srv->clipboard_gen,
        };
        memcpy(out_buf, &ev, sizeof(ev));
        if (srv->clipboard_len > 0u) {
            memcpy(out_buf + sizeof(ev), srv->clipboard_data, srv->clipboard_len);
        }
        queue_client_frame(srv, client_idx, WM_EVT_CLIPBOARD_DATA, 0u,
                           out_buf, (uint32_t)(sizeof(ev) + srv->clipboard_len));
        return;
    }

    case WM_REQ_CREATE_SURFACE: {
        if (hdr->length != sizeof(wm_req_create_surface_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_CREATE_SURFACE, hdr->length);
            return;
        }
        wm_req_create_surface_t req;
        memcpy(&req, payload, sizeof(req));
        uint32_t allowed_flags = WM_SURFACE_FLAG_DECORATED |
                                 WM_SURFACE_FLAG_RESIZABLE |
                                 WM_SURFACE_FLAG_BACKGROUND;
        if (req.surface_id == 0u ||
            (hdr->object_id != 0u && hdr->object_id != req.surface_id) ||
            req.width == 0u || req.width > WM_MAX_SURFACE_DIM ||
            req.height == 0u || req.height > WM_MAX_SURFACE_DIM ||
            (req.flags & ~allowed_flags) != 0u ||
            req.reserved0 != 0u || req.reserved1 != 0u ||
            !has_nul_terminated(req.title, sizeof(req.title))) {
            send_error(srv, client_idx, req.surface_id, WM_ERR_INVALID_ARG,
                       WM_REQ_CREATE_SURFACE, req.surface_id);
            return;
        }
        if (wm_scene_find_by_client_surface(&srv->scene, client_idx, req.surface_id)) {
            send_error(srv, client_idx, req.surface_id, WM_ERR_PROTOCOL,
                       WM_REQ_CREATE_SURFACE, req.surface_id);
            return;
        }
        uint32_t win_flags = req.flags;
        if ((win_flags & WM_SURFACE_FLAG_BACKGROUND) != 0u) {
            win_flags &= ~(WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE);
        }
        wm_window_t *w = wm_scene_create_window(&srv->scene, client_idx,
                                                req.surface_id, req.width,
                                                req.height, win_flags, req.title);
        if (!w) {
            send_error(srv, client_idx, req.surface_id, WM_ERR_NO_MEMORY,
                       WM_REQ_CREATE_SURFACE, req.surface_id);
            return;
        }
        return;
    }

    case WM_REQ_DESTROY_SURFACE: {
        if (hdr->length != 0u) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_DESTROY_SURFACE, hdr->length);
            return;
        }
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_DESTROY_SURFACE, hdr->object_id);
            return;
        }
        wm_scene_destroy_window(&srv->scene, w->handle);
        return;
    }

    case WM_REQ_SET_TITLE: {
        if (hdr->length != sizeof(wm_req_set_title_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_SET_TITLE, hdr->length);
            return;
        }
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_SET_TITLE, hdr->object_id);
            return;
        }
        wm_req_set_title_t req;
        memcpy(&req, payload, sizeof(req));
        if (!has_nul_terminated(req.title, sizeof(req.title))) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_SET_TITLE, 0);
            return;
        }
        wm_scene_set_title(&srv->scene, w->handle, req.title);
        return;
    }

    case WM_REQ_ATTACH_SHM: {
        if (c->is_tcp) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PERMISSION,
                       WM_REQ_ATTACH_SHM, 0u);
            return;
        }
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_ATTACH_SHM, hdr->object_id);
            return;
        }
        handle_attach_shm(srv, client_idx, w, payload, hdr->length);
        return;
    }

    case WM_REQ_ATTACH_INLINE: {
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_ATTACH_INLINE, hdr->object_id);
            return;
        }
        handle_attach_inline(srv, client_idx, w, payload, hdr->length);
        return;
    }

    case WM_REQ_PUT_PIXELS: {
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_PUT_PIXELS, hdr->object_id);
            return;
        }
        handle_put_pixels(srv, client_idx, w, payload, hdr->length);
        return;
    }

    case WM_REQ_DAMAGE: {
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_DAMAGE, hdr->object_id);
            return;
        }
        handle_damage(srv, client_idx, w, payload, hdr->length);
        return;
    }

    case WM_REQ_COMMIT: {
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_COMMIT, hdr->object_id);
            return;
        }
        handle_commit(srv, client_idx, w, payload, hdr->length);
        return;
    }

    case WM_REQ_ACK_CONFIGURE: {
        if (hdr->length != sizeof(wm_req_ack_configure_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_ACK_CONFIGURE, hdr->length);
            return;
        }
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_ACK_CONFIGURE, hdr->object_id);
            return;
        }
        wm_req_ack_configure_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.serial == 0u || req.reserved != 0u) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_ACK_CONFIGURE, req.serial);
            return;
        }
        w->acked_cfg_serial = req.serial;
        return;
    }

    case WM_REQ_REQUEST_GRAB: {
        if (hdr->length != sizeof(wm_req_grab_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_REQUEST_GRAB, hdr->length);
            return;
        }
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_REQUEST_GRAB, hdr->object_id);
            return;
        }
        wm_req_grab_t req;
        memcpy(&req, payload, sizeof(req));
        if (wm_scene_request_grab(&srv->scene, w->handle,
                                  req.grab_mask, req.flags) != 0) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_REQUEST_GRAB, req.grab_mask);
        }
        return;
    }

    case WM_REQ_SET_SCALE: {
        if (c->is_tcp) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PERMISSION,
                       WM_REQ_SET_SCALE, 0u);
            return;
        }
        if (hdr->object_id != 0u || hdr->length != sizeof(wm_req_set_scale_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_SET_SCALE, hdr->length);
            return;
        }
        wm_req_set_scale_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.reserved != 0u || !wm_scale_is_valid(req.scale_pct)) {
            send_error(srv, client_idx, 0u, WM_ERR_INVALID_ARG,
                       WM_REQ_SET_SCALE, req.scale_pct);
            return;
        }
        (void)wm_server_set_scale(srv, req.scale_pct);
        return;
    }

    case WM_REQ_SET_BUFFER_SCALE: {
        if (hdr->length != sizeof(wm_req_set_buffer_scale_t)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                       WM_REQ_SET_BUFFER_SCALE, hdr->length);
            return;
        }
        wm_window_t *w = wm_scene_find_by_client_surface(&srv->scene, client_idx,
                                                         hdr->object_id);
        if (!w) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_OBJECT,
                       WM_REQ_SET_BUFFER_SCALE, hdr->object_id);
            return;
        }
        wm_req_set_buffer_scale_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.reserved != 0u || !wm_scale_is_valid(req.scale_pct)) {
            send_error(srv, client_idx, hdr->object_id, WM_ERR_INVALID_ARG,
                       WM_REQ_SET_BUFFER_SCALE, req.scale_pct);
            return;
        }
        srv->win_shm[w->handle - 1u].pending_buffer_scale_pct = req.scale_pct;
        return;
    }

    default:
        send_error(srv, client_idx, hdr->object_id, WM_ERR_PROTOCOL,
                   hdr->type, 0);
        return;
    }
}

static void handle_client_read_tcp(wm_server_t *srv, uint32_t client_idx)
{
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->v2_rx_buf || c->v2_rx_cap == 0u) {
        wm_server_drop_client(srv, client_idx);
        return;
    }

    for (;;) {
        if (c->rx_len >= c->v2_rx_cap) {
            wm_server_drop_client(srv, client_idx);
            return;
        }

        ssize_t n = recv(c->fd, c->v2_rx_buf + c->rx_len,
                         c->v2_rx_cap - c->rx_len, MSG_DONTWAIT);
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
            int rc = wm_proto_try_decode_frame_ex(c->v2_rx_buf + offset,
                                                  c->rx_len - offset,
                                                  WM_V2_MAX_PAYLOAD_BYTES,
                                                  &hdr, &payload, &consumed);
            if (rc == 0) {
                break;
            }
            if (rc < 0) {
                send_error(srv, client_idx, 0, WM_ERR_PROTOCOL, 0, 0);
                c->drop_requested = true;
                break;
            }
            if (hdr.type == WM_REQ_ATTACH_SHM_FD) {
                send_error(srv, client_idx, hdr.object_id, WM_ERR_PERMISSION,
                           WM_REQ_ATTACH_SHM_FD, 0u);
            } else {
                dispatch_frame(srv, client_idx, &hdr, payload);
            }
            offset += consumed;
        }

        if (offset > 0 && offset < c->rx_len) {
            memmove(c->v2_rx_buf, c->v2_rx_buf + offset, c->rx_len - offset);
        }
        c->rx_len -= offset;

        if (c->drop_requested) {
            wm_server_flush_client(srv, client_idx);
            wm_server_drop_client(srv, client_idx);
            return;
        }
    }
}

void wm_server_handle_client_read(wm_server_t *srv, uint32_t client_idx)
{
    if (!srv || client_idx >= WM_MAX_CLIENTS) {
        return;
    }
    wm_client_conn_t *c = &srv->clients[client_idx];
    if (!c->in_use) {
        return;
    }
    if (c->is_tcp) {
        handle_client_read_tcp(srv, client_idx);
        return;
    }

    for (;;) {
        if (c->rx_len >= WM_CLIENT_RX_CAP) {
            wm_server_drop_client(srv, client_idx);
            return;
        }

        size_t recv_start = c->rx_len;
        struct iovec iov = {
            .iov_base = c->rx_buf + c->rx_len,
            .iov_len = WM_CLIENT_RX_CAP - c->rx_len,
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

        ssize_t n = recvmsg(c->fd, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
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

        bool cmsg_err = (msg.msg_flags & MSG_CTRUNC) != 0;
        for (struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
             cm != NULL;
             cm = CMSG_NXTHDR(&msg, cm)) {
            if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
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
            send_error(srv, client_idx, 0, WM_ERR_PROTOCOL, 0, 0);
            c->drop_requested = true;
            wm_server_flush_client(srv, client_idx);
            wm_server_drop_client(srv, client_idx);
            return;
        }

        c->rx_len += (size_t)n;

        size_t offset = 0;
        while (offset < c->rx_len && !c->drop_requested) {
            wm_msg_hdr_t hdr;
            const uint8_t *payload = NULL;
            size_t consumed = 0;
            int rc = wm_proto_try_decode_frame(c->rx_buf + offset,
                                               c->rx_len - offset,
                                               &hdr, &payload, &consumed);
            if (rc == 0) {
                break;
            }
            if (rc < 0) {
                close_all_rx_fds(c);
                send_error(srv, client_idx, 0, WM_ERR_PROTOCOL, 0, 0);
                c->drop_requested = true;
                break;
            }
            size_t frame_start = offset;
            size_t frame_end = offset + consumed;
            if (hdr.type == WM_REQ_ATTACH_SHM_FD) {
                int shm_fd = pop_rx_fd_for_frame(c, frame_start);
                if (shm_fd < 0) {
                    close_all_rx_fds(c);
                    send_error(srv, client_idx, hdr.object_id, WM_ERR_PROTOCOL,
                               WM_REQ_ATTACH_SHM_FD, 0);
                    c->drop_requested = true;
                    break;
                }
                handle_attach_shm_fd(srv, client_idx, &hdr, payload, shm_fd);
            } else {
                dispatch_frame(srv, client_idx, &hdr, payload);
            }
            offset = frame_end;
        }

        if (offset > 0 && offset < c->rx_len) {
            memmove(c->rx_buf, c->rx_buf + offset, c->rx_len - offset);
        }
        c->rx_len -= offset;
        if (offset > 0u) {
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
        if (!c->drop_requested && c->rx_len == 0u && c->rx_fd_count > 0u) {
            close_all_rx_fds(c);
            send_error(srv, client_idx, 0, WM_ERR_PROTOCOL, 0, 0);
            c->drop_requested = true;
        }

        if (c->drop_requested) {
            wm_server_flush_client(srv, client_idx);
            wm_server_drop_client(srv, client_idx);
            return;
        }
    }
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
        if (!w->in_use) {
            continue;
        }
        wm_win_shm_state_t *wst = &srv->win_shm[i];
        for (size_t ri = 0; ri < wst->pending_release_count; ++ri) {
            queue_client_frame(srv, w->client_idx, WM_EVT_BUFFER_RELEASE,
                               w->surface_id, &wst->pending_release[ri],
                               sizeof(wst->pending_release[ri]));
        }
        wst->pending_release_count = 0u;
    }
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
