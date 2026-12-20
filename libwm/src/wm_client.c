#include "wm_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#if defined(__has_include)
#if __has_include(<netinet/tcp.h>)
#include <netinet/tcp.h>
#endif
#endif
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static bool wm_is_wouldblock(int err) {
#ifdef EWOULDBLOCK
    return err == EAGAIN || err == EWOULDBLOCK;
#else
    return err == EAGAIN;
#endif
}

static uint8_t *wm_client_tx_ptr(wm_client_t *client) {
    return client->tx_dyn_buf ? client->tx_dyn_buf : client->tx_buf;
}

static size_t wm_client_tx_cap(const wm_client_t *client) {
    return client->tx_dyn_buf ? client->tx_cap : WM_TX_BUF_CAP;
}

static int wm_poll_once(int fd, short events, int timeout_ms) {
    struct pollfd pfd;
    int rc;

    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;

    do {
        rc = poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);

    if (rc < 0) {
        return -1;
    }
    if (rc == 0) {
        errno = ETIMEDOUT;
        return -1;
    }
    if (pfd.revents & POLLNVAL) {
        errno = EBADF;
        return -1;
    }
    return (int)pfd.revents;
}

static int wm_parse_ipv4(const char *str, struct in_addr *out) {
    uint32_t octets[4];
    const char *p = str;
    if (!str || !out) {
        return -1;
    }
    for (int i = 0; i < 4; i++) {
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

static int wm_parse_endpoint(const char *endpoint,
                             wm_transport_kind_t *out_transport,
                             const char **out_unix_path,
                             struct sockaddr_in *out_sin) {
    if (!endpoint || endpoint[0] == '\0' || !out_transport ||
        !out_unix_path || !out_sin) {
        errno = EINVAL;
        return -1;
    }

    if (strncmp(endpoint, "tcp://", 6) == 0) {
        const char *host_start = endpoint + 6;
        const char *colon = strrchr(host_start, ':');
        char host[64];
        size_t host_len;
        unsigned long port_ul = 0;
        const char *p;

        if (!colon || colon == host_start || colon[1] == '\0') {
            errno = EINVAL;
            return -1;
        }
        host_len = (size_t)(colon - host_start);
        if (host_len >= sizeof(host)) {
            errno = EINVAL;
            return -1;
        }
        memcpy(host, host_start, host_len);
        host[host_len] = '\0';

        for (p = colon + 1; *p != '\0'; p++) {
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
        if (port_ul == 0u) {
            errno = EINVAL;
            return -1;
        }

        memset(out_sin, 0, sizeof(*out_sin));
        out_sin->sin_family = AF_INET;
        out_sin->sin_port = htons((uint16_t)port_ul);
        if (strcmp(host, "localhost") == 0) {
            out_sin->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        } else if (wm_parse_ipv4(host, &out_sin->sin_addr) != 0) {
            errno = EINVAL;
            return -1;
        }

        *out_transport = WM_TRANSPORT_TCP;
        *out_unix_path = NULL;
        return 0;
    }

    if (strncmp(endpoint, "unix://", 7) == 0) {
        if (endpoint[7] == '\0') {
            errno = EINVAL;
            return -1;
        }
        *out_transport = WM_TRANSPORT_UNIX;
        *out_unix_path = endpoint + 7;
        return 0;
    }

    if (strstr(endpoint, "://") != NULL) {
        errno = EINVAL;
        return -1;
    }

    *out_transport = WM_TRANSPORT_UNIX;
    *out_unix_path = endpoint;
    return 0;
}

void wm_client_mark_disconnected(wm_client_t *client, int err) {
    if (!client) {
        return;
    }
    client->connected = false;
    if (!client->disconnect_notified) {
        client->disconnect_notified = true;
        if (client->callbacks.on_disconnect) {
            client->callbacks.on_disconnect(client, err, client->user_data);
        }
    }
}

int wm_client_register_surface(wm_client_t *client, wm_surface_t *surface) {
    if (!client || !surface) {
        errno = EINVAL;
        return -1;
    }
    for (size_t i = 0; i < WM_MAX_SURFACES; i++) {
        if (!client->surfaces[i]) {
            client->surfaces[i] = surface;
            return 0;
        }
    }
    errno = ENOSPC;
    return -1;
}

void wm_client_unregister_surface(wm_client_t *client, wm_surface_t *surface) {
    if (!client || !surface) {
        return;
    }
    for (size_t i = 0; i < WM_MAX_SURFACES; i++) {
        if (client->surfaces[i] == surface) {
            client->surfaces[i] = NULL;
            return;
        }
    }
}

wm_surface_t *wm_client_find_surface(wm_client_t *client, uint32_t surface_id) {
    if (!client || surface_id == 0u) {
        return NULL;
    }
    for (size_t i = 0; i < WM_MAX_SURFACES; i++) {
        if (client->surfaces[i] && client->surfaces[i]->id == surface_id) {
            return client->surfaces[i];
        }
    }
    return NULL;
}

int wm_client_flush(wm_client_t *client) {
    uint8_t *tx_buf;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }

    tx_buf = wm_client_tx_ptr(client);
    while (client->tx_off < client->tx_len) {
        size_t rem = client->tx_len - client->tx_off;
        ssize_t n = send(client->fd, tx_buf + client->tx_off, rem,
                         MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            client->tx_off += (size_t)n;
            if (client->tx_off == client->tx_len) {
                client->tx_off = 0;
                client->tx_len = 0;
            }
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && wm_is_wouldblock(errno)) {
            return 0;
        }
        int saved = (n < 0) ? errno : EPIPE;
        wm_client_mark_disconnected(client, saved);
        errno = saved;
        return -1;
    }

    return 0;
}

int wm_client_send_msg(wm_client_t *client,
                       uint16_t type,
                       uint32_t object_id,
                       const void *payload,
                       uint32_t payload_len) {
    uint8_t *tx_buf;
    size_t tx_cap;
    size_t need;
    size_t encoded_len = 0;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }
    if (payload_len > WM_MAX_PAYLOAD_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }

    tx_buf = wm_client_tx_ptr(client);
    tx_cap = wm_client_tx_cap(client);
    need = sizeof(wm_msg_hdr_t) + (size_t)payload_len;
    if (client->tx_len - client->tx_off + need > tx_cap) {
        if (wm_client_flush(client) < 0) {
            return -1;
        }
    }

    if (client->tx_off > 0u) {
        size_t pending = client->tx_len - client->tx_off;
        if (pending > 0u) {
            memmove(tx_buf, tx_buf + client->tx_off, pending);
        }
        client->tx_off = 0;
        client->tx_len = pending;
    }

    if (tx_cap - client->tx_len < need) {
        errno = EAGAIN;
        return -1;
    }

    if (wm_proto_encode_frame(tx_buf + client->tx_len,
                              tx_cap - client->tx_len,
                              type, object_id, payload, payload_len,
                              &encoded_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    client->tx_len += encoded_len;

    if (wm_client_flush(client) < 0) {
        return -1;
    }
    return 0;
}

int wm_client_send_msg_v2(wm_client_t *client,
                          uint16_t type,
                          uint32_t object_id,
                          const void *payload,
                          uint32_t payload_len) {
    uint8_t *tx_buf;
    size_t tx_cap;
    size_t need;
    size_t encoded_len = 0;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }
    if (payload_len > WM_V2_MAX_PAYLOAD_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }

    tx_buf = wm_client_tx_ptr(client);
    tx_cap = wm_client_tx_cap(client);
    need = sizeof(wm_msg_hdr_t) + (size_t)payload_len;
    if (need > tx_cap) {
        errno = EMSGSIZE;
        return -1;
    }

    while (client->tx_len - client->tx_off + need > tx_cap) {
        if (wm_client_flush(client) < 0) {
            return -1;
        }
        if (client->tx_len - client->tx_off + need > tx_cap) {
            int rev = wm_poll_once(client->fd, POLLOUT, WM_HANDSHAKE_TIMEOUT_MS);
            if (rev <= 0) {
                if (rev < 0) {
                    return -1;
                }
                wm_client_mark_disconnected(client, ETIMEDOUT);
                errno = ETIMEDOUT;
                return -1;
            }
            if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
                wm_client_mark_disconnected(client, EPIPE);
                errno = EPIPE;
                return -1;
            }
        }
    }

    if (client->tx_off > 0u) {
        size_t pending = client->tx_len - client->tx_off;
        if (pending > 0u) {
            memmove(tx_buf, tx_buf + client->tx_off, pending);
        }
        client->tx_off = 0;
        client->tx_len = pending;
    }

    if (wm_proto_encode_frame_ex(tx_buf + client->tx_len,
                                 tx_cap - client->tx_len,
                                 WM_PROTO_VERSION_V2, type, object_id,
                                 payload, payload_len,
                                 &encoded_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    client->tx_len += encoded_len;

    if (wm_client_flush(client) < 0) {
        return -1;
    }
    return 0;
}

int wm_client_send_msg_fd(wm_client_t *client,
                          uint16_t type,
                          uint32_t object_id,
                          const void *payload,
                          uint32_t payload_len,
                          int fd) {
    uint8_t frame[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    size_t encoded_len = 0;
    uint8_t *tx_buf;
    size_t tx_cap;

    if (!client || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }
    if (payload_len > WM_MAX_PAYLOAD_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }

    /* Drain any queued plain bytes first so the fd attaches to byte 0 of this frame. */
    while (client->tx_off < client->tx_len) {
        if (wm_client_flush(client) < 0) {
            return -1;
        }
        if (client->tx_off < client->tx_len) {
            int rev = wm_poll_once(client->fd, POLLOUT, WM_HANDSHAKE_TIMEOUT_MS);
            if (rev < 0) {
                return -1;
            }
            if (rev & (POLLERR | POLLHUP)) {
                wm_client_mark_disconnected(client, EPIPE);
                errno = EPIPE;
                return -1;
            }
        }
    }

    if (wm_proto_encode_frame(frame, sizeof(frame),
                              type, object_id, payload, payload_len,
                              &encoded_len) != 0) {
        errno = EINVAL;
        return -1;
    }

    struct iovec iov;
    iov.iov_base = frame;
    iov.iov_len = encoded_len;

    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cbuf;
    memset(&cbuf, 0, sizeof(cbuf));

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cbuf.buf;
    msg.msg_controllen = sizeof(cbuf.buf);

    struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &fd, sizeof(int));

    ssize_t n;
    for (;;) {
        n = sendmsg(client->fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            break;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && wm_is_wouldblock(errno)) {
            int rev = wm_poll_once(client->fd, POLLOUT, WM_HANDSHAKE_TIMEOUT_MS);
            if (rev < 0) {
                return -1;
            }
            if (rev & (POLLERR | POLLHUP)) {
                wm_client_mark_disconnected(client, EPIPE);
                errno = EPIPE;
                return -1;
            }
            continue;
        }
        int saved = (n < 0) ? errno : EPIPE;
        wm_client_mark_disconnected(client, saved);
        errno = saved;
        return -1;
    }

    tx_buf = wm_client_tx_ptr(client);
    tx_cap = wm_client_tx_cap(client);
    if ((size_t)n < encoded_len) {
        size_t rem = encoded_len - (size_t)n;
        if (rem > tx_cap) {
            wm_client_mark_disconnected(client, EMSGSIZE);
            errno = EMSGSIZE;
            return -1;
        }
        memcpy(tx_buf, frame + (size_t)n, rem);
        client->tx_off = 0;
        client->tx_len = rem;
        if (wm_client_flush(client) < 0) {
            return -1;
        }
    }

    return 0;
}

static int wm_client_handle_frame(wm_client_t *client,
                                  const wm_msg_hdr_t *hdr,
                                  const uint8_t *payload) {
    wm_surface_t *surf = NULL;

    switch (hdr->type) {
    case WM_EVT_WELCOME:
        if (hdr->length != sizeof(wm_evt_welcome_t)) {
            return -1;
        }
        return 0;

    case WM_EVT_ERROR: {
        wm_evt_error_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        if (client->callbacks.on_error) {
            client->callbacks.on_error(client, hdr->object_id, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_CONFIGURE: {
        wm_evt_configure_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf && client->callbacks.on_configure) {
            client->callbacks.on_configure(surf, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_BUFFER_RELEASE: {
        wm_evt_buffer_release_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf) {
            wm_surface_handle_buffer_release(surf, ev.buffer_id, ev.buffer_gen);
        }
        return 0;
    }

    case WM_EVT_KEY: {
        wm_evt_key_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf && client->callbacks.on_key) {
            client->callbacks.on_key(surf, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_POINTER: {
        wm_evt_pointer_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf && client->callbacks.on_pointer) {
            client->callbacks.on_pointer(surf, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_FOCUS: {
        wm_evt_focus_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf && client->callbacks.on_focus) {
            client->callbacks.on_focus(surf, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_GRAB_STATE: {
        wm_evt_grab_state_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf && client->callbacks.on_grab_state) {
            client->callbacks.on_grab_state(surf, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_CLOSE:
        if (hdr->length != 0u) {
            return -1;
        }
        surf = wm_client_find_surface(client, hdr->object_id);
        if (surf && client->callbacks.on_close) {
            client->callbacks.on_close(surf, client->user_data);
        }
        return 0;

    case WM_EVT_PONG: {
        wm_evt_pong_t ev;
        if (hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        client->last_pong_serial = ev.serial;
        return 0;
    }

    case WM_EVT_CLIPBOARD_DATA: {
        wm_evt_clipboard_data_t ev;
        if (hdr->object_id != 0u || hdr->length < sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        if (ev.byte_len > WM_CLIPBOARD_MAX_BYTES ||
            (hdr->length - (uint32_t)sizeof(ev)) != ev.byte_len) {
            return -1;
        }
        if (client->callbacks.on_clipboard_data) {
            const uint8_t *data = (ev.byte_len > 0u) ? (payload + sizeof(ev)) : NULL;
            client->callbacks.on_clipboard_data(client, &ev, data, client->user_data);
        }
        return 0;
    }

    case WM_EVT_CLIPBOARD_CHANGED: {
        wm_evt_clipboard_changed_t ev;
        if (hdr->object_id != 0u || hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        if (client->callbacks.on_clipboard_changed) {
            client->callbacks.on_clipboard_changed(client, &ev, client->user_data);
        }
        return 0;
    }

    case WM_EVT_OUTPUT_SCALE: {
        wm_evt_output_scale_t ev;
        if (hdr->object_id != 0u || hdr->length != sizeof(ev)) {
            return -1;
        }
        memcpy(&ev, payload, sizeof(ev));
        if (!wm_scale_is_valid(ev.scale_pct) ||
            ev.logical_width == 0u || ev.logical_height == 0u) {
            return -1;
        }
        client->screen.scale_pct = ev.scale_pct;
        client->screen.width = ev.logical_width;
        client->screen.height = ev.logical_height;
        if (client->callbacks.on_output_scale) {
            client->callbacks.on_output_scale(client, &ev, client->user_data);
        }
        return 0;
    }

    default:
        /* Unknown event type: ignore forward-compatible event if framing was valid. */
        return 0;
    }
}

static int wm_client_drain_rx_frames(wm_client_t *client) {
    size_t offset = 0;

    while (offset < client->rx_len) {
        wm_msg_hdr_t hdr;
        const uint8_t *payload = NULL;
        size_t consumed = 0;
        int rc = wm_proto_try_decode_frame_ex(client->rx_buf + offset,
                                              client->rx_len - offset,
                                              WM_MAX_PAYLOAD_BYTES,
                                              &hdr, &payload, &consumed);
        if (rc == 0) {
            break;
        }
        if (rc < 0) {
            wm_client_mark_disconnected(client, EPROTO);
            errno = EPROTO;
            return -1;
        }
        if (wm_client_handle_frame(client, &hdr, payload) < 0) {
            wm_client_mark_disconnected(client, EPROTO);
            errno = EPROTO;
            return -1;
        }
        offset += consumed;
        if (!client->connected) {
            break;
        }
    }

    if (offset > 0u) {
        size_t rem = client->rx_len - offset;
        if (rem > 0u) {
            memmove(client->rx_buf, client->rx_buf + offset, rem);
        }
        client->rx_len = rem;
    }

    return client->connected ? 0 : -1;
}

int wm_client_dispatch(wm_client_t *client) {
    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }

    if (wm_client_flush(client) < 0) {
        return -1;
    }

    /* Drain any frames already buffered (e.g., piggybacked on WELCOME). */
    if (client->rx_len > 0u) {
        if (wm_client_drain_rx_frames(client) < 0) {
            return -1;
        }
    }

    for (;;) {
        if (!client->connected) {
            errno = EPIPE;
            return -1;
        }
        if (client->rx_len < WM_RX_BUF_CAP) {
            ssize_t n = recv(client->fd,
                             client->rx_buf + client->rx_len,
                             WM_RX_BUF_CAP - client->rx_len,
                             MSG_DONTWAIT);
            if (n > 0) {
                client->rx_len += (size_t)n;
                if (wm_client_drain_rx_frames(client) < 0) {
                    return -1;
                }
                continue;
            }
            if (n == 0) {
                wm_client_mark_disconnected(client, EPIPE);
                errno = EPIPE;
                return -1;
            }
            if (errno == EINTR) {
                continue;
            }
            if (wm_is_wouldblock(errno)) {
                break;
            }
            int saved = errno;
            wm_client_mark_disconnected(client, saved);
            errno = saved;
            return -1;
        } else {
            /* Buffer full without a decodable frame -> protocol error. */
            wm_client_mark_disconnected(client, EPROTO);
            errno = EPROTO;
            return -1;
        }
    }

    return 0;
}

int wm_client_roundtrip(wm_client_t *client, int timeout_ms) {
    wm_req_ping_t ping;
    uint32_t serial;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }

    serial = ++client->next_ping_serial;
    if (serial == 0u) {
        serial = ++client->next_ping_serial;
    }

    ping.serial = serial;
    ping.reserved = 0u;
    if (wm_client_send_msg(client, WM_REQ_PING, 0u, &ping, sizeof(ping)) < 0) {
        return -1;
    }

    int step_timeout = (timeout_ms <= 0) ? WM_HANDSHAKE_TIMEOUT_MS : timeout_ms;
    while (client->connected && client->last_pong_serial != serial) {
        short events = POLLIN;
        if (wm_client_has_pending_tx(client)) {
            events |= POLLOUT;
        }
        int rev = wm_poll_once(client->fd, events, step_timeout);
        if (rev < 0) {
            return -1;
        }
        if (rev & POLLOUT) {
            if (wm_client_flush(client) < 0) {
                return -1;
            }
        }
        if (rev & (POLLIN | POLLHUP | POLLERR)) {
            if (wm_client_dispatch(client) < 0) {
                return -1;
            }
        }
    }

    if (!client->connected) {
        errno = EPIPE;
        return -1;
    }
    return 0;
}

static int wm_client_handshake(wm_client_t *client) {
    wm_req_hello_t hello;
    memset(&hello, 0, sizeof(hello));
    if (client->transport == WM_TRANSPORT_TCP) {
        hello.client_version = WM_PROTO_VERSION_V2;
        hello.capabilities = WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS;
    } else {
        hello.client_version = WM_PROTO_VERSION;
        hello.capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD;
    }
    if (client->callbacks.on_output_scale != NULL) {
        hello.capabilities |= WM_CAP_SCALE;
    }

    if (wm_client_send_msg(client, WM_REQ_HELLO, 0u, &hello, sizeof(hello)) < 0) {
        return -1;
    }

    while (client->connected) {
        if (wm_client_has_pending_tx(client)) {
            int rev = wm_poll_once(client->fd, POLLOUT | POLLIN, WM_HANDSHAKE_TIMEOUT_MS);
            if (rev < 0) {
                return -1;
            }
            if (rev & POLLOUT) {
                if (wm_client_flush(client) < 0) {
                    return -1;
                }
            }
        } else {
            int rev = wm_poll_once(client->fd, POLLIN, WM_HANDSHAKE_TIMEOUT_MS);
            if (rev < 0) {
                return -1;
            }
        }

        ssize_t n = recv(client->fd,
                         client->rx_buf + client->rx_len,
                         WM_RX_BUF_CAP - client->rx_len,
                         MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR || wm_is_wouldblock(errno)) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            errno = EPIPE;
            return -1;
        }
        client->rx_len += (size_t)n;

        wm_msg_hdr_t hdr;
        const uint8_t *payload = NULL;
        size_t consumed = 0;
        int rc = wm_proto_try_decode_frame_ex(client->rx_buf, client->rx_len,
                                              WM_MAX_PAYLOAD_BYTES,
                                              &hdr, &payload, &consumed);
        if (rc == 0) {
            continue;
        }
        if (rc < 0) {
            errno = EPROTO;
            return -1;
        }

        if (hdr.type != WM_EVT_WELCOME || hdr.length != sizeof(wm_evt_welcome_t)) {
            errno = EPROTO;
            return -1;
        }

        wm_evt_welcome_t welcome;
        memcpy(&welcome, payload, sizeof(welcome));
        if ((welcome.server_version != WM_PROTO_VERSION &&
             welcome.server_version != WM_PROTO_VERSION_V2) ||
            welcome.screen_width == 0u || welcome.screen_height == 0u) {
            errno = EPROTO;
            return -1;
        }
        if (client->transport == WM_TRANSPORT_TCP &&
            (welcome.capabilities & WM_CAP_INLINE_PIXELS) == 0u) {
            errno = EPROTO;
            return -1;
        }

        client->screen.width = welcome.screen_width;
        client->screen.height = welcome.screen_height;
        client->screen.format = welcome.format;
        client->screen.capabilities = welcome.capabilities;
        client->screen.server_version = welcome.server_version;
        client->screen.scale_pct = wm_scale_is_valid(welcome.scale_pct)
                                       ? welcome.scale_pct
                                       : WM_SCALE_PCT_100;

        if (client->transport == WM_TRANSPORT_TCP) {
            client->tx_dyn_buf = (uint8_t *)malloc(WM_V2_TX_BUF_CAP);
            client->v2_tile_raw = (uint8_t *)malloc(WM_PIXEL_TILE_MAX_RAW);
            client->v2_tile_pkt = (uint8_t *)malloc(sizeof(wm_req_put_pixels_t) +
                                                    WM_PIXEL_TILE_MAX_RAW);
            if (!client->tx_dyn_buf || !client->v2_tile_raw || !client->v2_tile_pkt) {
                free(client->tx_dyn_buf);
                free(client->v2_tile_raw);
                free(client->v2_tile_pkt);
                client->tx_dyn_buf = NULL;
                client->v2_tile_raw = NULL;
                client->v2_tile_pkt = NULL;
                errno = ENOMEM;
                return -1;
            }
            client->tx_cap = WM_V2_TX_BUF_CAP;
        }

        size_t rem = client->rx_len - consumed;
        if (rem > 0u) {
            memmove(client->rx_buf, client->rx_buf + consumed, rem);
        }
        client->rx_len = rem;
        return 0;
    }

    errno = EPIPE;
    return -1;
}

static int wm_connect_fd_nonblock(int fd, const struct sockaddr *sa, socklen_t salen) {
    if (connect(fd, sa, salen) < 0) {
        if (errno != EINPROGRESS) {
            return -1;
        }
        int rev = wm_poll_once(fd, POLLOUT, WM_HANDSHAKE_TIMEOUT_MS);
        if (rev < 0) {
            return -1;
        }
        if (rev & (POLLERR | POLLHUP)) {
            errno = ECONNREFUSED;
            return -1;
        }
#ifdef SO_ERROR
        {
            int so_err = 0;
            socklen_t so_len = sizeof(so_err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &so_len) < 0 || so_err != 0) {
                errno = (so_err != 0) ? so_err : errno;
                return -1;
            }
        }
#endif
    }
    return 0;
}

wm_client_t *wm_connect(const char *socket_path,
                        const wm_callbacks_t *callbacks,
                        void *user_data) {
    const char *path = socket_path;
    wm_transport_kind_t transport = WM_TRANSPORT_UNIX;
    const char *unix_path = NULL;
    struct sockaddr_in sin;
    int fd = -1;
    wm_client_t *client = NULL;

    if (!path || path[0] == '\0') {
        path = getenv("WM_SOCKET");
    }
    if (!path || path[0] == '\0') {
        path = WM_DEFAULT_SOCKET_PATH;
    }

    if (wm_parse_endpoint(path, &transport, &unix_path, &sin) < 0) {
        return NULL;
    }

    if (transport == WM_TRANSPORT_TCP) {
        /* OS01 kernel AF_INET has no nonblocking-connect completion; connect
         * synchronously, then switch the descriptor to nonblocking. */
        fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            return NULL;
        }
#ifdef TCP_NODELAY
        {
            int one = 1;
            (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        }
#endif
        if (connect(fd, (const struct sockaddr *)&sin, sizeof(sin)) < 0) {
            int saved = errno;
            close(fd);
            errno = saved;
            return NULL;
        }
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
            int saved = errno;
            close(fd);
            errno = saved;
            return NULL;
        }
    } else {
        struct sockaddr_un addr;
        size_t path_len = strlen(unix_path);
        if (path_len == 0u || path_len >= sizeof(addr.sun_path)) {
            errno = ENAMETOOLONG;
            return NULL;
        }

        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            return NULL;
        }

        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, unix_path, path_len + 1u);

        if (wm_connect_fd_nonblock(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
            int saved = errno;
            close(fd);
            errno = saved;
            return NULL;
        }
    }

    client = (wm_client_t *)calloc(1, sizeof(*client));
    if (!client) {
        close(fd);
        errno = ENOMEM;
        return NULL;
    }

    client->fd = fd;
    client->transport = transport;
    client->connected = true;
    if (callbacks) {
        client->callbacks = *callbacks;
    }
    client->user_data = user_data;

    if (wm_client_handshake(client) < 0) {
        int saved = errno;
        free(client->tx_dyn_buf);
        free(client->v2_tile_raw);
        free(client->v2_tile_pkt);
        close(client->fd);
        free(client);
        errno = saved;
        return NULL;
    }

    return client;
}

void wm_disconnect(wm_client_t *client) {
    if (!client) {
        return;
    }
    for (size_t i = 0; i < WM_MAX_SURFACES; i++) {
        if (client->surfaces[i]) {
            wm_surface_t *surf = client->surfaces[i];
            client->surfaces[i] = NULL;
            wm_surface_unmap_all_slots(surf);
            surf->client = NULL;
            surf->alive = false;
            free(surf);
        }
    }
    if (client->fd >= 0) {
        close(client->fd);
        client->fd = -1;
    }
    free(client->tx_dyn_buf);
    free(client->v2_tile_raw);
    free(client->v2_tile_pkt);
    client->tx_dyn_buf = NULL;
    client->v2_tile_raw = NULL;
    client->v2_tile_pkt = NULL;
    client->connected = false;
    free(client);
}

int wm_client_get_fd(const wm_client_t *client) {
    if (!client) {
        return -1;
    }
    return client->fd;
}

bool wm_client_is_connected(const wm_client_t *client) {
    return client != NULL && client->connected;
}

bool wm_client_has_pending_tx(const wm_client_t *client) {
    return client != NULL && client->tx_len > client->tx_off;
}

int wm_client_get_screen_info(const wm_client_t *client, wm_screen_info_t *out_info) {
    if (!client || !out_info) {
        errno = EINVAL;
        return -1;
    }
    *out_info = client->screen;
    return 0;
}

bool wm_client_has_capability(const wm_client_t *client, uint32_t cap) {
    if (!client || !client->connected) {
        return false;
    }
    return (client->screen.capabilities & cap) == cap;
}

int wm_client_set_scale(wm_client_t *client, uint32_t scale_pct) {
    wm_req_set_scale_t req;

    if (!client || !wm_scale_is_valid(scale_pct)) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    req.scale_pct = scale_pct;
    req.reserved = 0u;
    return wm_client_send_msg(client, WM_REQ_SET_SCALE, 0u,
                              &req, (uint32_t)sizeof(req));
}

int wm_clipboard_set_text(wm_client_t *client, const char *utf8, size_t len) {
    uint8_t payload[sizeof(wm_req_clipboard_set_t) + WM_CLIPBOARD_MAX_BYTES];
    wm_req_clipboard_set_t hdr;
    uint32_t serial;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if ((client->screen.capabilities & WM_CAP_CLIPBOARD) == 0u) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (len > WM_CLIPBOARD_MAX_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }
    if (len > 0u && !utf8) {
        errno = EINVAL;
        return -1;
    }

    serial = ++client->next_clipboard_serial;
    if (serial == 0u) {
        serial = ++client->next_clipboard_serial;
    }

    hdr.mime_type = WM_CLIP_MIME_TEXT_UTF8;
    hdr.byte_len = (uint32_t)len;
    hdr.serial = serial;
    hdr.reserved = 0u;
    memcpy(payload, &hdr, sizeof(hdr));
    if (len > 0u) {
        memcpy(payload + sizeof(hdr), utf8, len);
    }

    return wm_client_send_msg(client, WM_REQ_CLIPBOARD_SET, 0u,
                              payload, (uint32_t)(sizeof(hdr) + len));
}

int wm_clipboard_request(wm_client_t *client, uint32_t *out_serial) {
    wm_req_clipboard_get_t req;
    uint32_t serial;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if ((client->screen.capabilities & WM_CAP_CLIPBOARD) == 0u) {
        errno = EOPNOTSUPP;
        return -1;
    }

    serial = ++client->next_clipboard_serial;
    if (serial == 0u) {
        serial = ++client->next_clipboard_serial;
    }

    req.serial = serial;
    req.reserved = 0u;
    if (wm_client_send_msg(client, WM_REQ_CLIPBOARD_GET, 0u,
                           &req, (uint32_t)sizeof(req)) < 0) {
        return -1;
    }
    if (out_serial) {
        *out_serial = serial;
    }
    return 0;
}
