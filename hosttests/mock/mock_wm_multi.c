#include "mock_wm_multi.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <wm/wm_proto.h>

typedef struct mock_conn {
    int fd;
    bool greeted;
    bool surface_created;
    uint32_t surface_id;
    uint32_t layer;
    uint32_t width;
    uint32_t height;
    uint32_t anchor;
    uint32_t exclusive_zone;
    uint32_t zone_edge;
    uint32_t keyboard_interactivity;
    uint32_t margin_top;
    uint32_t margin_left;
    uint32_t margin_bottom;
    uint32_t margin_right;
    uint32_t surface_flags;
    uint32_t input_rect_count;
    uint32_t last_input_rect_flags;
    uint32_t last_input_rect_x;
    uint32_t last_input_rect_y;
    uint32_t last_input_rect_w;
    uint32_t last_input_rect_h;
    char title[MOCK_WM_TITLE_MAX];
    uint32_t attach_count;
    uint32_t commit_count;
    uint32_t destroy_count;
    uint32_t destroy_error_count;
    uint32_t ping_count;
    uint32_t pong_count;
    uint32_t error_count;
    uint16_t last_error_req;
    uint32_t last_error_code;
    uint16_t order[MOCK_WM_ORDER_MAX];
    uint32_t order_count;
    uint8_t rx[4096];
    size_t rx_len;
} mock_conn_t;

typedef struct mock_impl {
    int listen_fd;
    char sock_path[108];
    pthread_t thread;
    pthread_mutex_t mu;
    bool stop;
    bool running;
    uint32_t screen_w;
    uint32_t screen_h;
    int nconns;
    mock_conn_t conns[MOCK_WM_MAX_CONN];
    uint32_t fail_create_code;
    int fail_attach_at;
    uint32_t fail_attach_code;
    uint32_t fail_destroy_code;
    uint32_t fail_commit_code;
    bool drop_pong;
    bool flood_events;
} mock_impl_t;

_Static_assert(sizeof(mock_impl_t) <= sizeof(mock_wm_multi_t),
               "mock_wm_multi storage too small");

static mock_impl_t *impl(mock_wm_multi_t *srv)
{
    return (mock_impl_t *)srv->storage;
}

static int send_frame(int fd, uint16_t type, uint32_t obj,
                      const void *payload, uint32_t len)
{
    uint8_t buf[sizeof(wm_msg_hdr_t) + 256];
    size_t out = 0;
    if (len > 256u) {
        return -1;
    }
    if (wm_proto_encode_frame(buf, sizeof(buf), type, obj, payload, len, &out) != 0) {
        return -1;
    }
    size_t off = 0;
    while (off < out) {
        ssize_t n = send(fd, buf + off, out - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void send_error(mock_conn_t *c, uint32_t obj, uint16_t req_type, uint32_t code)
{
    wm_evt_error_t ev = {
        .code = code,
        .req_type = req_type,
        .detail = 0u,
        .reserved = 0u,
    };
    c->error_count++;
    c->last_error_req = req_type;
    c->last_error_code = code;
    (void)send_frame(c->fd, WM_EVT_ERROR, obj, &ev, sizeof(ev));
}

static void record_order(mock_conn_t *c, uint16_t type)
{
    if (c->order_count < MOCK_WM_ORDER_MAX) {
        c->order[c->order_count++] = type;
    }
}

static void handle_frame(mock_impl_t *m, mock_conn_t *c,
                         const wm_msg_hdr_t *hdr, const uint8_t *payload)
{
    record_order(c, hdr->type);
    switch (hdr->type) {
    case WM_REQ_HELLO: {
        if (hdr->length != sizeof(wm_req_hello_t)) {
            send_error(c, 0u, WM_REQ_HELLO, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_hello_t hello;
        memcpy(&hello, payload, sizeof(hello));
        uint32_t caps = hello.capabilities & (WM_CAP_CLIPBOARD | WM_CAP_LAYERS |
                                              WM_CAP_LAYER_V2);
        if ((hello.capabilities & WM_CAP_LAYERS) == 0u) {
            caps &= ~WM_CAP_LAYER_V2;
        }
        wm_evt_welcome_t w = {
            .server_version = WM_PROTO_VERSION,
            .capabilities = caps,
            .screen_width = m->screen_w,
            .screen_height = m->screen_h,
            .format = WM_FORMAT_XRGB8888,
            .scale_pct = 0u,
        };
        c->greeted = true;
        (void)send_frame(c->fd, WM_EVT_WELCOME, 0u, &w, sizeof(w));
        break;
    }
    case WM_REQ_CREATE_LAYER_SURFACE_V2: {
        if (hdr->length != sizeof(wm_req_create_layer_surface_v2_t)) {
            send_error(c, hdr->object_id, WM_REQ_CREATE_LAYER_SURFACE_V2, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_create_layer_surface_v2_t req;
        memcpy(&req, payload, sizeof(req));
        if (m->fail_create_code != 0u) {
            send_error(c, req.surface_id, WM_REQ_CREATE_LAYER_SURFACE_V2,
                       m->fail_create_code);
            break;
        }
        c->surface_id = req.surface_id;
        c->layer = req.layer;
        c->width = req.width;
        c->height = req.height;
        c->anchor = req.anchor;
        c->exclusive_zone = req.exclusive_zone;
        c->zone_edge = req.zone_edge;
        c->keyboard_interactivity = req.keyboard_interactivity;
        c->margin_top = req.margin_top;
        c->margin_left = req.margin_left;
        c->margin_bottom = req.margin_bottom;
        c->margin_right = req.margin_right;
        c->surface_flags = req.flags;
        memset(c->title, 0, sizeof(c->title));
        memcpy(c->title, req.title, sizeof(c->title) - 1u);
        c->surface_created = true;
        c->attach_count = 0u;
        c->commit_count = 0u;
        c->destroy_count = 0u;
        c->destroy_error_count = 0u;
        break;
    }
    case WM_REQ_CREATE_LAYER_SURFACE: {
        if (hdr->length != sizeof(wm_req_create_layer_surface_t)) {
            send_error(c, hdr->object_id, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_create_layer_surface_t req;
        memcpy(&req, payload, sizeof(req));
        if (m->fail_create_code != 0u) {
            send_error(c, req.surface_id, hdr->type, m->fail_create_code);
            break;
        }
        c->surface_id = req.surface_id;
        c->layer = req.layer;
        c->width = req.width;
        c->height = req.height;
        c->exclusive_zone = req.exclusive_zone;
        memset(c->title, 0, sizeof(c->title));
        memcpy(c->title, req.title, sizeof(c->title) - 1u);
        c->surface_created = true;
        c->attach_count = 0u;
        c->commit_count = 0u;
        c->destroy_count = 0u;
        break;
    }
    case WM_REQ_CREATE_SURFACE: {
        if (hdr->length != sizeof(wm_req_create_surface_t)) {
            send_error(c, hdr->object_id, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_create_surface_t req;
        memcpy(&req, payload, sizeof(req));
        c->surface_id = req.surface_id;
        c->layer = WM_LAYER_NORMAL;
        c->width = req.width;
        c->height = req.height;
        memset(c->title, 0, sizeof(c->title));
        memcpy(c->title, req.title, sizeof(c->title) - 1u);
        c->surface_created = true;
        c->attach_count = 0u;
        c->commit_count = 0u;
        break;
    }
    case WM_REQ_ATTACH_SHM: {
        if (hdr->length != sizeof(wm_req_attach_shm_t)) {
            send_error(c, hdr->object_id, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_attach_shm_t req;
        memcpy(&req, payload, sizeof(req));
        c->attach_count++;
        if (m->fail_attach_at > 0 && (int)c->attach_count == m->fail_attach_at) {
            send_error(c, hdr->object_id, hdr->type, m->fail_attach_code);
            break;
        }
        char posix[WM_SHM_NAME_MAX + 2];
        snprintf(posix, sizeof(posix), "/%s", req.shm_name);
        int sfd = shm_open(posix, O_RDONLY, 0);
        if (sfd >= 0) {
            shm_unlink(posix);
            close(sfd);
        }
        break;
    }
    case WM_REQ_ATTACH_SHM_FD: {
        if (hdr->length != sizeof(wm_req_attach_shm_t)) {
            send_error(c, hdr->object_id, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        c->attach_count++;
        if (m->fail_attach_at > 0 && (int)c->attach_count == m->fail_attach_at) {
            send_error(c, hdr->object_id, hdr->type, m->fail_attach_code);
            break;
        }
        break;
    }
    case WM_REQ_ATTACH_INLINE: {
        if (hdr->length != sizeof(wm_req_attach_inline_t)) {
            send_error(c, hdr->object_id, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        c->attach_count++;
        if (m->fail_attach_at > 0 && (int)c->attach_count == m->fail_attach_at) {
            send_error(c, hdr->object_id, hdr->type, m->fail_attach_code);
            break;
        }
        break;
    }
    case WM_REQ_COMMIT: {
        if (hdr->length != sizeof(wm_req_commit_t)) {
            send_error(c, hdr->object_id, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_commit_t req;
        memcpy(&req, payload, sizeof(req));
        c->commit_count++;
        if (m->fail_commit_code != 0u) {
            send_error(c, hdr->object_id, hdr->type, m->fail_commit_code);
            break;
        }
        wm_evt_buffer_release_t rel = {
            .buffer_id = req.buffer_id,
            .buffer_gen = req.buffer_gen,
        };
        (void)send_frame(c->fd, WM_EVT_BUFFER_RELEASE, hdr->object_id,
                         &rel, sizeof(rel));
        break;
    }
    case WM_REQ_DESTROY_SURFACE: {
        c->destroy_count++;
        if (m->fail_destroy_code != 0u) {
            c->destroy_error_count++;
            send_error(c, hdr->object_id, hdr->type, m->fail_destroy_code);
            break;
        }
        c->surface_created = false;
        break;
    }
    case WM_REQ_SET_INPUT_RECT: {
        if (hdr->length != sizeof(wm_req_set_input_rect_t)) {
            send_error(c, hdr->object_id, WM_REQ_SET_INPUT_RECT, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_set_input_rect_t req;
        memcpy(&req, payload, sizeof(req));
        c->input_rect_count++;
        c->last_input_rect_flags = req.flags;
        c->last_input_rect_x = req.x;
        c->last_input_rect_y = req.y;
        c->last_input_rect_w = req.w;
        c->last_input_rect_h = req.h;
        break;
    }
    case WM_REQ_PING: {
        if (hdr->length != sizeof(wm_req_ping_t)) {
            send_error(c, 0u, hdr->type, WM_ERR_PROTOCOL);
            break;
        }
        wm_req_ping_t req;
        memcpy(&req, payload, sizeof(req));
        c->ping_count++;
        if (!m->drop_pong) {
            wm_evt_pong_t pong = { .serial = req.serial, .reserved = 0u };
            c->pong_count++;
            (void)send_frame(c->fd, WM_EVT_PONG, 0u, &pong, sizeof(pong));
        }
        break;
    }
    default:
        break;
    }
}

static void close_conn(mock_conn_t *c)
{
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->rx_len = 0;
}

static void *mock_main(void *arg)
{
    mock_impl_t *m = (mock_impl_t *)arg;
    for (;;) {
        pthread_mutex_lock(&m->mu);
        if (m->stop) {
            pthread_mutex_unlock(&m->mu);
            break;
        }
        struct pollfd pfds[MOCK_WM_MAX_CONN + 1];
        int idx[MOCK_WM_MAX_CONN + 1];
        int nf = 0;
        pfds[nf].fd = m->listen_fd;
        pfds[nf].events = POLLIN;
        pfds[nf].revents = 0;
        idx[nf] = -1;
        nf++;
        for (int i = 0; i < m->nconns; i++) {
            if (m->conns[i].fd < 0) continue;
            pfds[nf].fd = m->conns[i].fd;
            pfds[nf].events = POLLIN;
            pfds[nf].revents = 0;
            idx[nf] = i;
            nf++;
        }
        int pr = poll(pfds, (nfds_t)nf, 10);
        if (pr > 0) {
            for (int i = 0; i < nf; i++) {
                if ((pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
                if (idx[i] == -1) {
                    for (;;) {
                        int cfd = accept(m->listen_fd, NULL, NULL);
                        if (cfd < 0) break;
                        int slot = -1;
                        for (int j = 0; j < m->nconns; j++) {
                            if (m->conns[j].fd < 0) {
                                slot = j;
                                break;
                            }
                        }
                        if (slot < 0 && m->nconns < MOCK_WM_MAX_CONN) {
                            slot = m->nconns++;
                        }
                        if (slot < 0) {
                            close(cfd);
                            continue;
                        }
                        mock_conn_t *c = &m->conns[slot];
                        memset(c, 0, sizeof(*c));
                        c->fd = cfd;
                    }
                    continue;
                }
                mock_conn_t *c = &m->conns[idx[i]];
                if (c->fd < 0) continue;
                bool closed = false;
                for (;;) {
                    if (c->rx_len >= sizeof(c->rx)) {
                        closed = true;
                        break;
                    }
                    ssize_t n = recv(c->fd, c->rx + c->rx_len,
                                     sizeof(c->rx) - c->rx_len, MSG_DONTWAIT);
                    if (n == 0) {
                        closed = true;
                        break;
                    }
                    if (n < 0) {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        closed = true;
                        break;
                    }
                    c->rx_len += (size_t)n;
                    size_t off = 0;
                    while (off < c->rx_len) {
                        wm_msg_hdr_t h;
                        const uint8_t *payload = NULL;
                        size_t consumed = 0;
                        int rc = wm_proto_try_decode_frame(c->rx + off,
                                                           c->rx_len - off,
                                                           &h, &payload, &consumed);
                        if (rc == 0) break;
                        if (rc < 0) {
                            closed = true;
                            break;
                        }
                        handle_frame(m, c, &h, payload);
                        off += consumed;
                    }
                    if (off > 0u) {
                        memmove(c->rx, c->rx + off, c->rx_len - off);
                        c->rx_len -= off;
                    }
                    if (closed) break;
                }
                if (closed) {
                    close_conn(c);
                }
            }
        }
        if (m->flood_events && !m->drop_pong) {
            wm_evt_key_t kev = {
                .physical_key = 0x1Eu, .modifiers = 0u,
                .codepoint = 'x', .action = WM_KEY_DOWN, .reserved = 0u,
            };
            for (int i = 0; i < m->nconns; i++) {
                mock_conn_t *c = &m->conns[i];
                if (c->fd >= 0) {
                    (void)send_frame(c->fd, WM_EVT_KEY, c->surface_id,
                                     &kev, sizeof(kev));
                }
            }
        }
        pthread_mutex_unlock(&m->mu);
        /* Give the controller thread a chance to acquire the lock between
         * short poll cycles instead of starving on the mutex. */
        usleep(500);
    }
    return NULL;
}

int mock_wm_multi_start(mock_wm_multi_t *srv, uint32_t width, uint32_t height,
                        const char *tag)
{
    if (!srv) return -1;
    mock_impl_t *m = impl(srv);
    memset(m, 0, sizeof(*m));
    m->listen_fd = -1;
    for (int i = 0; i < MOCK_WM_MAX_CONN; i++) m->conns[i].fd = -1;
    m->screen_w = width;
    m->screen_h = height;
    pthread_mutex_init(&m->mu, NULL);
    snprintf(m->sock_path, sizeof(m->sock_path), "/tmp/os01_mock_wm_%d_%s.sock",
             (int)getpid(), tag ? tag : "x");
    unlink(m->sock_path);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", m->sock_path);
    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(lfd, 8) != 0) {
        close(lfd);
        unlink(m->sock_path);
        pthread_mutex_destroy(&m->mu);
        return -1;
    }
    int fl = fcntl(lfd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(lfd, F_SETFL, fl | O_NONBLOCK);
    }
    m->listen_fd = lfd;
    m->running = true;
    if (pthread_create(&m->thread, NULL, mock_main, m) != 0) {
        close(lfd);
        unlink(m->sock_path);
        pthread_mutex_destroy(&m->mu);
        m->running = false;
        return -1;
    }
    return 0;
}

void mock_wm_multi_stop(mock_wm_multi_t *srv)
{
    if (!srv) return;
    mock_impl_t *m = impl(srv);
    if (!m->running) return;
    pthread_mutex_lock(&m->mu);
    m->stop = true;
    pthread_mutex_unlock(&m->mu);
    pthread_join(m->thread, NULL);
    for (int i = 0; i < m->nconns; i++) {
        close_conn(&m->conns[i]);
    }
    if (m->listen_fd >= 0) {
        close(m->listen_fd);
        m->listen_fd = -1;
    }
    unlink(m->sock_path);
    pthread_mutex_destroy(&m->mu);
    m->running = false;
}

const char *mock_wm_multi_socket(const mock_wm_multi_t *srv)
{
    return impl((mock_wm_multi_t *)srv)->sock_path;
}

void mock_wm_multi_set_create_error(mock_wm_multi_t *srv, uint32_t wm_code)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    m->fail_create_code = wm_code;
    pthread_mutex_unlock(&m->mu);
}

void mock_wm_multi_set_attach_error(mock_wm_multi_t *srv, int attach_at,
                                    uint32_t wm_code)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    m->fail_attach_at = attach_at;
    m->fail_attach_code = wm_code;
    pthread_mutex_unlock(&m->mu);
}

void mock_wm_multi_set_destroy_error(mock_wm_multi_t *srv, uint32_t wm_code)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    m->fail_destroy_code = wm_code;
    pthread_mutex_unlock(&m->mu);
}

void mock_wm_multi_set_commit_error(mock_wm_multi_t *srv, uint32_t wm_code)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    m->fail_commit_code = wm_code;
    pthread_mutex_unlock(&m->mu);
}

void mock_wm_multi_set_drop_pong(mock_wm_multi_t *srv, bool drop)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    m->drop_pong = drop;
    pthread_mutex_unlock(&m->mu);
}

void mock_wm_multi_set_flood_events(mock_wm_multi_t *srv, bool flood)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    m->flood_events = flood;
    pthread_mutex_unlock(&m->mu);
}

int mock_wm_multi_active_count(mock_wm_multi_t *srv)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    int n = 0;
    for (int i = 0; i < m->nconns; i++) {
        if (m->conns[i].fd >= 0) n++;
    }
    pthread_mutex_unlock(&m->mu);
    return n;
}

int mock_wm_multi_snapshot(mock_wm_multi_t *srv,
                           mock_wm_multi_conn_snapshot_t *out, int cap)
{
    mock_impl_t *m = impl(srv);
    if (!out || cap <= 0) return 0;
    pthread_mutex_lock(&m->mu);
    int n = 0;
    for (int i = 0; i < m->nconns && n < cap; i++) {
        mock_conn_t *c = &m->conns[i];
        if (c->fd < 0) continue;
        mock_wm_multi_conn_snapshot_t *s = &out[n++];
        memset(s, 0, sizeof(*s));
        s->active = true;
        s->conn_index = i;
        s->greeted = c->greeted;
        s->surface_created = c->surface_created;
        s->surface_id = c->surface_id;
        s->layer = c->layer;
        s->width = c->width;
        s->height = c->height;
        s->anchor = c->anchor;
        s->exclusive_zone = c->exclusive_zone;
        s->zone_edge = c->zone_edge;
        s->keyboard_interactivity = c->keyboard_interactivity;
        s->margin_top = c->margin_top;
        s->margin_left = c->margin_left;
        s->margin_bottom = c->margin_bottom;
        s->margin_right = c->margin_right;
        s->surface_flags = c->surface_flags;
        s->input_rect_count = c->input_rect_count;
        s->last_input_rect_flags = c->last_input_rect_flags;
        s->last_input_rect_x = c->last_input_rect_x;
        s->last_input_rect_y = c->last_input_rect_y;
        s->last_input_rect_w = c->last_input_rect_w;
        s->last_input_rect_h = c->last_input_rect_h;
        memcpy(s->title, c->title, sizeof(s->title));
        s->attach_count = c->attach_count;
        s->commit_count = c->commit_count;
        s->destroy_count = c->destroy_count;
        s->destroy_error_count = c->destroy_error_count;
        s->ping_count = c->ping_count;
        s->pong_count = c->pong_count;
        s->error_count = c->error_count;
        s->last_error_req = c->last_error_req;
        s->last_error_code = c->last_error_code;
        s->order_count = c->order_count;
        memcpy(s->order, c->order,
               (size_t)(c->order_count < MOCK_WM_ORDER_MAX ? c->order_count : MOCK_WM_ORDER_MAX) *
                   sizeof(uint16_t));
    }
    pthread_mutex_unlock(&m->mu);
    return n;
}

int mock_wm_multi_send_key(mock_wm_multi_t *srv, int conn_idx,
                           uint16_t physical_key, uint32_t codepoint)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    int rc = -1;
    if (conn_idx >= 0 && conn_idx < m->nconns && m->conns[conn_idx].fd >= 0) {
        wm_evt_key_t ev = {
            .physical_key = physical_key,
            .modifiers = 0u,
            .codepoint = codepoint,
            .action = WM_KEY_DOWN,
            .reserved = 0u,
        };
        rc = send_frame(m->conns[conn_idx].fd, WM_EVT_KEY,
                        m->conns[conn_idx].surface_id, &ev, sizeof(ev));
    }
    pthread_mutex_unlock(&m->mu);
    return rc;
}

int mock_wm_multi_send_pointer(mock_wm_multi_t *srv, int conn_idx,
                               int32_t x, int32_t y, uint8_t buttons,
                               uint8_t changed_buttons)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    int rc = -1;
    if (conn_idx >= 0 && conn_idx < m->nconns && m->conns[conn_idx].fd >= 0) {
        wm_evt_pointer_t ev = {
            .x = x, .y = y,
            .kind = (changed_buttons != 0u) ? WM_POINTER_BUTTON : WM_POINTER_MOTION,
            .buttons = buttons,
            .changed_buttons = changed_buttons,
            .wheel = 0,
        };
        rc = send_frame(m->conns[conn_idx].fd, WM_EVT_POINTER,
                        m->conns[conn_idx].surface_id, &ev, sizeof(ev));
    }
    pthread_mutex_unlock(&m->mu);
    return rc;
}

int mock_wm_multi_send_dismiss(mock_wm_multi_t *srv, int conn_idx,
                               uint32_t reason)
{
    mock_impl_t *m = impl(srv);
    pthread_mutex_lock(&m->mu);
    int rc = -1;
    if (conn_idx >= 0 && conn_idx < m->nconns && m->conns[conn_idx].fd >= 0) {
        wm_evt_dismiss_t ev = {
            .reason = reason,
            .reserved = 0u,
        };
        rc = send_frame(m->conns[conn_idx].fd, WM_EVT_DISMISS,
                        m->conns[conn_idx].surface_id, &ev, sizeof(ev));
    }
    pthread_mutex_unlock(&m->mu);
    return rc;
}
