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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define WM_NO_DEADLINE INT64_MAX

static int64_t wm_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return -1;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000L);
}

static int64_t wm_deadline_after_ms(int timeout_ms) {
    int ms = (timeout_ms <= 0) ? WM_HANDSHAKE_TIMEOUT_MS : timeout_ms;
    int64_t now = wm_now_ms();
    if (now < 0) {
        return -1;
    }
    return now + (int64_t)ms;
}

static int wm_deadline_remaining_ms(int64_t deadline) {
    if (deadline == WM_NO_DEADLINE) {
        return 0x7FFFFFFF;
    }
    int64_t now = wm_now_ms();
    if (now < 0) {
        return -1;
    }
    int64_t rem = deadline - now;
    if (rem <= 0) {
        return 0;
    }
    if (rem > 0x7FFFFFFF) {
        return 0x7FFFFFFF;
    }
    return (int)rem;
}

static int wm_poll_deadline(int fd, short events, int64_t deadline) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = events;

    for (;;) {
        int rem = wm_deadline_remaining_ms(deadline);
        if (rem < 0) {
            return -1;
        }
        if (rem == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        pfd.revents = 0;
        int rc = poll(&pfd, 1, rem);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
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
}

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

void wm_client_stage_begin(wm_client_t *client, uint32_t object_id, uint16_t req_type) {
    if (!client) {
        return;
    }
    client->stage_active = true;
    client->stage_object_id = object_id;
    client->stage_req_type = req_type;
    client->stage_error_seen = false;
    client->stage_error_code = 0u;
    client->stage_error_req_type = 0u;
    client->stage_error_object_id = 0u;
}

void wm_client_stage_end(wm_client_t *client) {
    if (!client) {
        return;
    }
    client->stage_active = false;
    client->stage_object_id = 0u;
    client->stage_req_type = 0u;
}

bool wm_client_stage_take_error(wm_client_t *client, uint32_t *out_code,
                                uint32_t *out_req_type, uint32_t *out_object_id) {
    if (!client || !client->stage_error_seen) {
        return false;
    }
    if (out_code) *out_code = client->stage_error_code;
    if (out_req_type) *out_req_type = client->stage_error_req_type;
    if (out_object_id) *out_object_id = client->stage_error_object_id;
    return true;
}

int wm_client_errno_from_wm(uint32_t code) {
    switch (code) {
    case WM_ERR_PERMISSION:    return EACCES;
    case WM_ERR_INVALID_ARG:   return EINVAL;
    case WM_ERR_NO_MEMORY:     return ENOMEM;
    case WM_ERR_PROTOCOL:      return EPROTO;
    case WM_ERR_INVALID_OBJECT:return ENOENT;
    case WM_ERR_SHM_FAILED:    return EIO;
    default:                   return EIO;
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

int wm_client_queue_frame(wm_client_t *client,
                          const uint8_t *frame,
                          size_t frame_len,
                          bool blocking_drain) {
    uint8_t *tx_buf;
    size_t tx_cap;

    if (!client || !frame || frame_len == 0u) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }

    tx_buf = wm_client_tx_ptr(client);
    tx_cap = wm_client_tx_cap(client);
    if (frame_len > tx_cap) {
        errno = EMSGSIZE;
        return -1;
    }

    if (blocking_drain) {
        int64_t deadline = wm_deadline_after_ms(WM_HANDSHAKE_TIMEOUT_MS);
        if (deadline < 0) {
            return -1;
        }
        while (client->tx_len - client->tx_off + frame_len > tx_cap) {
            if (wm_client_flush(client) < 0) {
                return -1;
            }
            if (client->tx_len - client->tx_off + frame_len > tx_cap) {
                int rev = wm_poll_deadline(client->fd, POLLOUT, deadline);
                if (rev < 0) {
                    return -1;
                }
                if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
                    wm_client_mark_disconnected(client, EPIPE);
                    errno = EPIPE;
                    return -1;
                }
            }
        }
    } else if (client->tx_len - client->tx_off + frame_len > tx_cap) {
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

    if (tx_cap - client->tx_len < frame_len) {
        errno = EAGAIN;
        return -1;
    }

    memcpy(tx_buf + client->tx_len, frame, frame_len);
    client->tx_len += frame_len;

    if (wm_client_flush(client) < 0) {
        return -1;
    }
    return 0;
}

int wm_client_send_frame_fd(wm_client_t *client,
                            const uint8_t *frame,
                            size_t frame_len,
                            int fd) {
    uint8_t *tx_buf;
    size_t tx_cap;

    if (!client || !frame || frame_len == 0u || fd < 0) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }
    int64_t deadline = wm_deadline_after_ms(WM_HANDSHAKE_TIMEOUT_MS);
    if (deadline < 0) {
        return -1;
    }

    /* Drain any queued plain bytes first so the fd attaches to byte 0 of this frame. */
    while (client->tx_off < client->tx_len) {
        if (wm_client_flush(client) < 0) {
            return -1;
        }
        if (client->tx_off < client->tx_len) {
            int rev = wm_poll_deadline(client->fd, POLLOUT, deadline);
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

    struct iovec iov;
    iov.iov_base = (void *)(uintptr_t)frame;
    iov.iov_len = frame_len;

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
            int rev = wm_poll_deadline(client->fd, POLLOUT, deadline);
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
    if ((size_t)n < frame_len) {
        size_t rem = frame_len - (size_t)n;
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

static int wm_cli_on_error(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_error_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (client->stage_active && !client->stage_error_seen &&
        (client->stage_object_id == 0u ||
         client->stage_object_id == hdr->object_id) &&
        (client->stage_req_type == 0u ||
         client->stage_req_type == ev->req_type)) {
        client->stage_error_seen = true;
        client->stage_error_code = ev->code;
        client->stage_error_req_type = ev->req_type;
        client->stage_error_object_id = hdr->object_id;
    }
    if (client->callbacks.on_error) {
        client->callbacks.on_error(client, hdr->object_id, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_configure(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_configure_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_configure) {
        client->callbacks.on_configure(surf, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_buffer_release(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_buffer_release_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf) {
        wm_surface_handle_buffer_release(surf, ev->buffer_id, ev->buffer_gen);
    }
    return 0;
}

static int wm_cli_on_key(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_key_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_key) {
        client->callbacks.on_key(surf, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_pointer(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_pointer_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_pointer) {
        client->callbacks.on_pointer(surf, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_focus(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_focus_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_focus) {
        client->callbacks.on_focus(surf, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_grab_state(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_grab_state_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_grab_state) {
        client->callbacks.on_grab_state(surf, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_close(void *user_ctx, const wm_msg_hdr_t *hdr) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_close) {
        client->callbacks.on_close(surf, client->user_data);
    }
    return 0;
}

static int wm_cli_on_pong(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_pong_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    client->last_pong_serial = ev->serial;
    return 0;
}

static int wm_cli_on_clipboard_data(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_clipboard_data_view_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (client->callbacks.on_clipboard_data) {
        const uint8_t *data = (ev->hdr.byte_len > 0u) ? ev->data : NULL;
        client->callbacks.on_clipboard_data(client, &ev->hdr, data, client->user_data);
    }
    return 0;
}

static int wm_cli_on_clipboard_changed(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_clipboard_changed_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (client->callbacks.on_clipboard_changed) {
        client->callbacks.on_clipboard_changed(client, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_dismiss(void *user_ctx, const wm_msg_hdr_t *hdr, const wm_evt_dismiss_t *ev) {
    wm_client_t *client = (wm_client_t *)user_ctx;
    wm_surface_t *surf = wm_client_find_surface(client, hdr->object_id);
    if (surf && client->callbacks.on_dismiss) {
        client->callbacks.on_dismiss(surf, ev->reason, client->user_data);
    }
    return 0;
}

static int wm_cli_on_shell_window_list(void *user_ctx,
                                       const wm_msg_hdr_t *hdr,
                                       const wm_evt_shell_window_list_view_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (client->callbacks.on_shell_window_list) {
        wm_shell_window_info_t aligned_windows[WM_SHELL_MAX_WINDOWS];
        const wm_shell_window_info_t *win_ptr = NULL;
        if (ev->hdr.count > 0u && ev->hdr.count <= WM_SHELL_MAX_WINDOWS && ev->windows) {
            memcpy(aligned_windows, ev->windows,
                   (size_t)ev->hdr.count * sizeof(wm_shell_window_info_t));
            win_ptr = aligned_windows;
        }
        client->callbacks.on_shell_window_list(client, &ev->hdr, win_ptr, client->user_data);
    }
    return 0;
}

static int wm_cli_on_shell_window_list_v2(void *user_ctx,
                                          const wm_msg_hdr_t *hdr,
                                          const wm_evt_shell_window_list_v2_view_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (!client || !ev) {
        return -1;
    }
    if ((client->chan.negotiated_caps & WM_CAP_APP_ID) == 0u) {
        return -1;
    }
    if (ev->hdr.count > WM_SHELL_MAX_WINDOWS) {
        return -1;
    }
    wm_shell_window_info_v2_t aligned_v2[WM_SHELL_MAX_WINDOWS];
    const wm_shell_window_info_v2_t *v2_ptr = NULL;
    if (ev->hdr.count > 0u) {
        if (!ev->windows) {
            return -1;
        }
        memcpy(aligned_v2, ev->windows,
               (size_t)ev->hdr.count * sizeof(wm_shell_window_info_v2_t));
        v2_ptr = aligned_v2;
    }
    if (client->shell_window_list_v2_callback) {
        client->shell_window_list_v2_callback(client, &ev->hdr, v2_ptr,
                                              client->shell_window_list_v2_user_data);
        return 0;
    }
    if (!client->callbacks.on_shell_window_list) {
        return 0;
    }
    wm_evt_shell_window_list_t old_hdr;
    memset(&old_hdr, 0, sizeof(old_hdr));
    old_hdr.generation = ev->hdr.generation;
    old_hdr.focused_handle = ev->hdr.focused_handle;
    old_hdr.form_factor = ev->hdr.form_factor;
    old_hdr.scale_pct = ev->hdr.scale_pct;
    old_hdr.flags = ev->hdr.flags;
    old_hdr.count = ev->hdr.count;
    wm_shell_window_info_t aligned[WM_SHELL_MAX_WINDOWS];
    const wm_shell_window_info_t *win_ptr = NULL;
    if (ev->hdr.count > 0u) {
        memset(aligned, 0, (size_t)ev->hdr.count * sizeof(aligned[0]));
        for (uint32_t i = 0; i < ev->hdr.count; ++i) {
            const wm_shell_window_info_v2_t *src = &aligned_v2[i];
            aligned[i].handle = src->handle;
            aligned[i].pid = src->pid;
            aligned[i].layer = src->layer;
            aligned[i].mode = src->mode;
            aligned[i].flags = src->flags;
            aligned[i].frame_x = src->frame_x;
            aligned[i].frame_y = src->frame_y;
            aligned[i].frame_w = src->frame_w;
            aligned[i].frame_h = src->frame_h;
            memcpy(aligned[i].title, src->title, sizeof(aligned[i].title));
        }
        win_ptr = aligned;
    }
    client->callbacks.on_shell_window_list(client, &old_hdr, win_ptr,
                                           client->user_data);
    return 0;
}

static int wm_cli_on_shell_hotkey(void *user_ctx,
                                  const wm_msg_hdr_t *hdr,
                                  const wm_evt_shell_hotkey_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (client->callbacks.on_shell_hotkey) {
        client->callbacks.on_shell_hotkey(client, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_output_scale(void *user_ctx,
                                  const wm_msg_hdr_t *hdr,
                                  const wm_evt_output_scale_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (!client || !ev || !wm_scale_is_valid(ev->scale_pct)) {
        return -1;
    }
    client->screen.scale_pct = ev->scale_pct;
    if (client->callbacks.on_output_scale) {
        client->callbacks.on_output_scale(client, ev, client->user_data);
    }
    return 0;
}

static int wm_cli_on_theme_changed(void *user_ctx,
                                   const wm_msg_hdr_t *hdr,
                                   const wm_evt_theme_changed_t *ev) {
    (void)hdr;
    wm_client_t *client = (wm_client_t *)user_ctx;
    if (!client || !ev) {
        return -1;
    }
    if (client->callbacks.on_theme_changed) {
        client->callbacks.on_theme_changed(client, ev, client->user_data);
    }
    return 0;
}

static const wm_proto_evt_ops_t s_wm_client_evt_ops = {
    .on_welcome = NULL,
    .on_error = wm_cli_on_error,
    .on_configure = wm_cli_on_configure,
    .on_buffer_release = wm_cli_on_buffer_release,
    .on_key = wm_cli_on_key,
    .on_pointer = wm_cli_on_pointer,
    .on_focus = wm_cli_on_focus,
    .on_grab_state = wm_cli_on_grab_state,
    .on_close = wm_cli_on_close,
    .on_pong = wm_cli_on_pong,
    .on_clipboard_data = wm_cli_on_clipboard_data,
    .on_clipboard_changed = wm_cli_on_clipboard_changed,
    .on_shell_window_list = wm_cli_on_shell_window_list,
    .on_shell_window_list_v2 = wm_cli_on_shell_window_list_v2,
    .on_shell_hotkey = wm_cli_on_shell_hotkey,
    .on_dismiss = wm_cli_on_dismiss,
    .on_output_scale = wm_cli_on_output_scale,
    .on_theme_changed = wm_cli_on_theme_changed,
};

static int wm_client_handle_frame(wm_client_t *client,
                                  const wm_msg_hdr_t *hdr,
                                  const uint8_t *payload) {
    return wm_proto_dispatch_evt(&client->chan, hdr, payload,
                                 &s_wm_client_evt_ops, client);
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

static int wm_client_dispatch_budget(wm_client_t *client, int64_t deadline) {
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
        if (deadline != WM_NO_DEADLINE) {
            int rem = wm_deadline_remaining_ms(deadline);
            if (rem < 0) {
                return -1;
            }
            if (rem == 0) {
                errno = ETIMEDOUT;
                return -1;
            }
        }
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

int wm_client_dispatch(wm_client_t *client) {
    return wm_client_dispatch_budget(client, WM_NO_DEADLINE);
}

int wm_client_roundtrip(wm_client_t *client, int timeout_ms) {
    wm_req_ping_t ping;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_ping_t)];
    size_t frame_len = 0u;
    uint32_t serial;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = EPIPE;
        return -1;
    }

    int64_t deadline = wm_deadline_after_ms(timeout_ms);
    if (deadline < 0) {
        return -1;
    }

    serial = ++client->next_ping_serial;
    if (serial == 0u) {
        serial = ++client->next_ping_serial;
    }

    ping.serial = serial;
    ping.reserved = 0u;
    if (wm_proto_encode_req_ping(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                 &ping, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (wm_client_queue_frame(client, frame, frame_len, false) < 0) {
        return -1;
    }

    while (client->connected && client->last_pong_serial != serial) {
        int rem = wm_deadline_remaining_ms(deadline);
        if (rem < 0) {
            return -1;
        }
        if (rem == 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        short events = POLLIN;
        if (wm_client_has_pending_tx(client)) {
            events |= POLLOUT;
        }
        int rev = wm_poll_deadline(client->fd, events, deadline);
        if (rev < 0) {
            return -1;
        }
        if (rev & POLLOUT) {
            if (wm_client_flush(client) < 0) {
                return -1;
            }
        }
        if (rev & (POLLIN | POLLHUP | POLLERR)) {
            if (wm_client_dispatch_budget(client, deadline) < 0) {
                if (errno == ETIMEDOUT && client->last_pong_serial == serial) {
                    break;
                }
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

static int wm_client_handshake(wm_client_t *client, bool request_shell_mgmt) {
    wm_req_hello_t hello;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_hello_t)];
    size_t frame_len = 0u;

    client->chan.transport = (client->transport == WM_TRANSPORT_TCP)
                                 ? WM_PROTO_TRANSPORT_TCP
                                 : WM_PROTO_TRANSPORT_UNIX;
    client->chan.negotiated_version = WM_PROTO_VERSION;
    client->chan.negotiated_caps = 0u;
    client->chan.max_payload = WM_MAX_PAYLOAD_BYTES;
    client->chan.greeted = 0u;

    memset(&hello, 0, sizeof(hello));
    if (client->transport == WM_TRANSPORT_TCP) {
        hello.client_version = WM_PROTO_VERSION_V2;
        hello.capabilities = WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS |
                             WM_CAP_LZ4_PIXELS | WM_CAP_LAYERS |
                             WM_CAP_LAYER_V2 | WM_CAP_CURSOR;
    } else {
        hello.client_version = WM_PROTO_VERSION;
        hello.capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD | WM_CAP_LAYERS |
                             WM_CAP_LAYER_V2 | WM_CAP_CURSOR | WM_CAP_APP_ID |
                             (request_shell_mgmt ? WM_CAP_SHELL_MGMT : 0u);
    }

    if (client->callbacks.on_output_scale != NULL) {
        hello.capabilities |= WM_CAP_SCALE;
    }
    if (client->callbacks.on_theme_changed != NULL) {
        hello.capabilities |= WM_CAP_THEME;
    }

    int64_t deadline = wm_deadline_after_ms(WM_HANDSHAKE_TIMEOUT_MS);
    if (deadline < 0) {
        return -1;
    }
    if (wm_proto_encode_req_hello(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                  &hello, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (wm_client_queue_frame(client, frame, frame_len, false) < 0) {
        return -1;
    }

    while (client->connected) {
        if (wm_client_has_pending_tx(client)) {
            int rev = wm_poll_deadline(client->fd, POLLOUT | POLLIN, deadline);
            if (rev < 0) {
                return -1;
            }
            if (rev & POLLOUT) {
                if (wm_client_flush(client) < 0) {
                    return -1;
                }
            }
        } else {
            int rev = wm_poll_deadline(client->fd, POLLIN, deadline);
            if (rev < 0) {
                return -1;
            }
        }

        ssize_t n = recv(client->fd,
                         client->rx_buf + client->rx_len,
                         WM_RX_BUF_CAP - client->rx_len,
                         MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (wm_is_wouldblock(errno)) {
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

        wm_evt_welcome_t welcome;
        if (hdr.type != WM_EVT_WELCOME || hdr.object_id != 0u ||
            wm_proto_decode_evt_welcome(payload, hdr.length, &welcome) != 0) {
            errno = EPROTO;
            return -1;
        }
        if (welcome.screen_width == 0u || welcome.screen_height == 0u) {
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

        client->chan.negotiated_version = welcome.server_version;
        client->chan.negotiated_caps = welcome.capabilities;
        client->chan.max_payload = (welcome.server_version == WM_PROTO_VERSION_V2)
                                       ? WM_V2_MAX_PAYLOAD_BYTES
                                       : WM_MAX_PAYLOAD_BYTES;
        client->chan.greeted = 1u;

        if (client->transport == WM_TRANSPORT_TCP) {
            size_t pkt_cap = sizeof(wm_msg_hdr_t) + sizeof(wm_req_put_pixels_t) +
                             WM_PIXEL_TILE_MAX_RAW;
            client->tx_dyn_buf = (uint8_t *)malloc(WM_V2_TX_BUF_CAP);
            client->v2_tile_raw = (uint8_t *)malloc(WM_PIXEL_TILE_MAX_RAW);
            client->v2_tile_comp = (uint8_t *)malloc(WM_PIXEL_TILE_MAX_RAW);
            client->v2_tile_pkt = (uint8_t *)malloc(pkt_cap);
            if (!client->tx_dyn_buf || !client->v2_tile_raw ||
                !client->v2_tile_comp || !client->v2_tile_pkt) {
                free(client->tx_dyn_buf);
                free(client->v2_tile_raw);
                free(client->v2_tile_comp);
                free(client->v2_tile_pkt);
                client->tx_dyn_buf = NULL;
                client->v2_tile_raw = NULL;
                client->v2_tile_comp = NULL;
                client->v2_tile_pkt = NULL;
                client->v2_tile_pkt_cap = 0u;
                errno = ENOMEM;
                return -1;
            }
            client->tx_cap = WM_V2_TX_BUF_CAP;
            client->v2_tile_pkt_cap = pkt_cap;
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
        int64_t deadline = wm_deadline_after_ms(WM_HANDSHAKE_TIMEOUT_MS);
        if (deadline < 0) {
            return -1;
        }
        int rev = wm_poll_deadline(fd, POLLOUT, deadline);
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

static void wm_log_connect_error(const char *path, const char *reason, int err) {
    int saved = errno;
    fprintf(stderr, "libwm: failed to connect to '%s': %s (%s)\n",
            path ? path : "(null)", reason, strerror(err));
    errno = saved;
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
        wm_log_connect_error(path,
            "invalid endpoint (expected unix path, unix://path, or tcp://host:port)",
            errno);
        return NULL;
    }

    if (transport == WM_TRANSPORT_TCP) {
        /* OS01 kernel AF_INET has no nonblocking-connect completion; connect
         * synchronously, then switch the descriptor to nonblocking. */
        fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            wm_log_connect_error(path, "socket failed", errno);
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
            wm_log_connect_error(path, "connect failed", saved);
            close(fd);
            errno = saved;
            return NULL;
        }
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
            int saved = errno;
            wm_log_connect_error(path, "fcntl O_NONBLOCK failed", saved);
            close(fd);
            errno = saved;
            return NULL;
        }
    } else {
        struct sockaddr_un addr;
        size_t path_len = strlen(unix_path);
        if (path_len == 0u || path_len >= sizeof(addr.sun_path)) {
            errno = ENAMETOOLONG;
            wm_log_connect_error(path, "invalid unix socket path", errno);
            return NULL;
        }

        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            wm_log_connect_error(path, "socket failed", errno);
            return NULL;
        }

        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, unix_path, path_len + 1u);

        if (wm_connect_fd_nonblock(fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
            int saved = errno;
            wm_log_connect_error(path, "connect failed", saved);
            close(fd);
            errno = saved;
            return NULL;
        }
    }

    client = (wm_client_t *)calloc(1, sizeof(*client));
    if (!client) {
        close(fd);
        errno = ENOMEM;
        wm_log_connect_error(path, "out of memory", errno);
        return NULL;
    }

    client->fd = fd;
    client->transport = transport;
    client->connected = true;
    if (callbacks) {
        client->callbacks = *callbacks;
    }
    client->user_data = user_data;

    if (wm_client_handshake(client, false) < 0) {
        int saved = errno;
        wm_log_connect_error(path, "handshake failed", saved);
        free(client->tx_dyn_buf);
        free(client->v2_tile_raw);
        free(client->v2_tile_comp);
        free(client->v2_tile_pkt);
        close(client->fd);
        free(client);
        errno = saved;
        return NULL;
    }

    return client;
}

wm_client_t *wm_connect_fd(int fd,
                           const wm_callbacks_t *callbacks,
                           void *user_data) {
    if (fd < 0) {
        errno = EINVAL;
        return NULL;
    }

    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) {
        return NULL;
    }
    if (fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        return NULL;
    }
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) {
        (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    }

    wm_client_t *client = (wm_client_t *)calloc(1, sizeof(*client));
    if (!client) {
        errno = ENOMEM;
        return NULL;
    }

    client->fd = fd;
    client->transport = WM_TRANSPORT_UNIX;
    client->connected = true;
    if (callbacks) {
        client->callbacks = *callbacks;
    }
    client->user_data = user_data;

    if (wm_client_handshake(client, true) < 0) {
        int saved = errno;
        free(client->tx_dyn_buf);
        free(client->v2_tile_raw);
        free(client->v2_tile_comp);
        free(client->v2_tile_pkt);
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
    free(client->v2_tile_comp);
    free(client->v2_tile_pkt);
    client->tx_dyn_buf = NULL;
    client->v2_tile_raw = NULL;
    client->v2_tile_comp = NULL;
    client->v2_tile_pkt = NULL;
    client->v2_tile_pkt_cap = 0u;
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
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_set_scale_t)];
    size_t frame_len = 0u;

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
    if (wm_proto_encode_req_set_scale(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                      &req, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    return wm_client_queue_frame(client, frame, frame_len, false);
}

int wm_clipboard_set_text(wm_client_t *client, const char *utf8, size_t len) {
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_clipboard_set_t) + WM_CLIPBOARD_MAX_BYTES];
    size_t frame_len = 0u;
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

    if (wm_proto_encode_req_clipboard_set(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                          &hdr, (const uint8_t *)utf8, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    return wm_client_queue_frame(client, frame, frame_len, false);
}

int wm_clipboard_request(wm_client_t *client, uint32_t *out_serial) {
    wm_req_clipboard_get_t req;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_clipboard_get_t)];
    size_t frame_len = 0u;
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
    if (wm_proto_encode_req_clipboard_get(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                          &req, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (wm_client_queue_frame(client, frame, frame_len, false) < 0) {
        return -1;
    }
    if (out_serial) {
        *out_serial = serial;
    }
    return 0;
}

int wm_shell_set_window_list_v2_callback(wm_client_t *client,
                                         wm_shell_window_list_v2_fn callback,
                                         void *user_data) {
    if (!client) {
        errno = EINVAL;
        return -1;
    }
    client->shell_window_list_v2_callback = callback;
    client->shell_window_list_v2_user_data = user_data;
    return 0;
}

int wm_shell_list_windows(wm_client_t *client, uint32_t serial) {
    wm_req_shell_list_windows_t req;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_shell_list_windows_t)];
    size_t frame_len = 0u;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if ((client->screen.capabilities & WM_CAP_SHELL_MGMT) == 0u) {
        errno = ENOTSUP;
        return -1;
    }

    req.serial = serial;
    req.reserved = 0u;
    if (wm_proto_encode_req_shell_list_windows(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                               &req, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    return wm_client_queue_frame(client, frame, frame_len, false);
}

int wm_shell_window_action(wm_client_t *client,
                           uint32_t target_handle,
                           wm_shell_action_t action) {
    wm_req_shell_window_action_t req;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_shell_window_action_t)];
    size_t frame_len = 0u;

    if (!client) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if ((client->screen.capabilities & WM_CAP_SHELL_MGMT) == 0u) {
        errno = ENOTSUP;
        return -1;
    }

    req.target_handle = target_handle;
    req.action = (uint32_t)action;
    req.reserved0 = 0u;
    req.reserved1 = 0u;
    if (wm_proto_encode_req_shell_window_action(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                                &req, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    return wm_client_queue_frame(client, frame, frame_len, false);
}

int wm_shell_set_config(wm_client_t *client,
                        const wm_req_shell_set_config_t *cfg) {
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_shell_set_config_t)];
    size_t frame_len = 0u;

    if (!client || !cfg) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if ((client->screen.capabilities & WM_CAP_SHELL_MGMT) == 0u) {
        errno = ENOTSUP;
        return -1;
    }

    if (wm_proto_encode_req_shell_set_config(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                             cfg, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    return wm_client_queue_frame(client, frame, frame_len, false);
}

int wm_shell_set_theme(wm_client_t *client,
                       const wm_req_shell_set_theme_t *req) {
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wm_req_shell_set_theme_t)];
    size_t frame_len = 0u;

    if (!client || !req) {
        errno = EINVAL;
        return -1;
    }
    if (!client->connected || client->fd < 0) {
        errno = ENOTCONN;
        return -1;
    }
    if ((client->screen.capabilities & WM_CAP_SHELL_MGMT) == 0u) {
        errno = ENOTSUP;
        return -1;
    }

    if (wm_proto_encode_req_shell_set_theme(frame, sizeof(frame), WM_PROTO_VERSION, 0u,
                                            req, &frame_len) != 0) {
        errno = EINVAL;
        return -1;
    }
    return wm_client_queue_frame(client, frame, frame_len, false);
}
