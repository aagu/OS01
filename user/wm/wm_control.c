#include "wm_control.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

_Static_assert(WM_CTL_CLIP_MAX == WM_CLIPBOARD_MAX_BYTES,
               "WM_CTL_CLIP_MAX must match WM_CLIPBOARD_MAX_BYTES");

static void reply_clear(wm_ctl_msg_t *msg, int32_t status)
{
    msg->status = status;
    msg->len = 0u;
    msg->reserved = 0u;
    memset(msg->data, 0, sizeof(msg->data));
}

static int parse_u32_strict(const uint8_t *s, uint32_t n, uint32_t *out)
{
    if (!s || n == 0u || !out) {
        return -EINVAL;
    }
    if (s[0] == '0') {
        return -EINVAL; /* reject 0 and leading zeros */
    }
    uint64_t val = 0u;
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t ch = s[i];
        if (ch < '0' || ch > '9') {
            return -EINVAL;
        }
        val = val * 10u + (uint64_t)(ch - '0');
        if (val > 0xFFFFFFFFULL) {
            return -ERANGE;
        }
    }
    if (val == 0u) {
        return -EINVAL;
    }
    *out = (uint32_t)val;
    return 0;
}

static int parse_resize_cmd(const uint8_t *buf, uint32_t len,
                            uint32_t *out_w, uint32_t *out_h)
{
    if (!buf || len == 0u || len > WM_CTL_SIZE_MAX || !out_w || !out_h) {
        return -EINVAL;
    }
    if (buf[len - 1u] == '\n') {
        len--;
    }
    if (len == 0u) {
        return -EINVAL;
    }

    uint32_t space = len;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t ch = buf[i];
        if (ch == ' ') {
            if (space != len) {
                return -EINVAL; /* more than one space */
            }
            space = i;
        } else if (ch < '0' || ch > '9') {
            return -EINVAL;
        }
    }
    if (space == 0u || space >= len - 1u) {
        return -EINVAL;
    }

    int rc = parse_u32_strict(buf, space, out_w);
    if (rc < 0) {
        return rc;
    }
    return parse_u32_strict(buf + space + 1u, len - space - 1u, out_h);
}

static int control_get_size(wm_server_t *srv, wm_ctl_msg_t *msg)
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

    char line[WM_CTL_SIZE_MAX + 1u];
    int n = snprintf(line, sizeof(line), "%u %u\n", w->content_w, w->content_h);
    if (n <= 0 || (uint32_t)n > WM_CTL_SIZE_MAX) {
        return -EIO;
    }
    memset(msg->data, 0, sizeof(msg->data));
    memcpy(msg->data, line, (size_t)n);
    msg->status = 0;
    msg->len = (uint32_t)n;
    msg->reserved = 0u;
    return 0;
}

void wm_control_dispatch(wm_server_t *srv, wm_ctl_msg_t *msg)
{
    if (!srv || !msg) {
        return;
    }

    uint64_t epoch = msg->epoch;
    uint64_t id = msg->id;
    uint32_t op = msg->op;

    switch (op) {
    case WM_CTL_GET_SIZE: {
        int rc = control_get_size(srv, msg);
        if (rc < 0) {
            reply_clear(msg, rc);
        }
        break;
    }
    case WM_CTL_SET_SIZE: {
        uint32_t w = 0u, h = 0u;
        int rc = parse_resize_cmd(msg->data, msg->len, &w, &h);
        if (rc == 0) {
            rc = wm_server_control_resize(srv, w, h);
        }
        reply_clear(msg, rc);
        break;
    }
    case WM_CTL_GET_CLIP: {
        uint32_t len = srv->clipboard_len;
        if (len > WM_CTL_CLIP_MAX) {
            reply_clear(msg, -EIO);
            break;
        }
        memset(msg->data, 0, sizeof(msg->data));
        if (len > 0u) {
            memcpy(msg->data, srv->clipboard_data, len);
        }
        msg->status = 0;
        msg->len = len;
        msg->reserved = 0u;
        break;
    }
    case WM_CTL_SET_CLIP: {
        if (msg->len > WM_CTL_CLIP_MAX) {
            reply_clear(msg, -EINVAL);
            break;
        }
        wm_server_replace_clipboard(srv, msg->data, msg->len, UINT32_MAX);
        reply_clear(msg, 0);
        break;
    }
    case WM_CTL_CLEAR_CLIP: {
        wm_server_replace_clipboard(srv, NULL, 0u, UINT32_MAX);
        reply_clear(msg, 0);
        break;
    }
    default:
        reply_clear(msg, -EINVAL);
        break;
    }

    msg->epoch = epoch;
    msg->id = id;
    msg->op = op;
}

int wm_control_drain(wm_server_t *srv, int fd)
{
    static wm_ctl_msg_t s_ctl_msg;
    if (!srv || fd < 0) {
        errno = EINVAL;
        return -1;
    }

    for (int i = 0; i < 8; ++i) {
        memset(&s_ctl_msg, 0, sizeof(s_ctl_msg));
        if (ioctl(fd, GFX_WM_TAKE, (uint64_t)(uintptr_t)&s_ctl_msg) < 0) {
            if (errno == EAGAIN) {
                return 0;
            }
            if (errno == ESTALE) {
                continue;
            }
            return -1;
        }

        wm_control_dispatch(srv, &s_ctl_msg);

        if (ioctl(fd, GFX_WM_REPLY, (uint64_t)(uintptr_t)&s_ctl_msg) < 0) {
            if (errno == ESTALE) {
                continue;
            }
            return -1;
        }
    }
    return 0;
}
