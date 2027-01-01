#include "wm_viewer_core.h"

#include <wm/wm_proto_server_gen.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define WM_VIEWER_RX_CAP (WM_V2_MAX_PAYLOAD_BYTES + sizeof(wm_msg_hdr_t) + 4096u)
#define WM_VIEWER_TX_CAP (65536u)

typedef struct viewer_slot {
    bool      attached;
    uint32_t  buffer_gen;
    uint32_t  width;
    uint32_t  height;
    uint32_t  stride;
    uint32_t  byte_size;
    uint32_t *pixels;
} viewer_slot_t;

typedef struct viewer_surface {
    bool          in_use;
    uint32_t      viewer_win_id;
    uint32_t      client_idx;
    uint32_t      surface_id;
    uint32_t      width;
    uint32_t      height;
    uint32_t      flags;
    char          title[WM_TITLE_MAX];
    viewer_slot_t slots[2];
    viewer_slot_t pending_slots[2];
    int           displayed_slot; /* -1 = none, 0 or 1 */
    wm_rect_t     pending_damage[WM_MAX_DAMAGE_RECTS];
    uint32_t      pending_damage_count;
    bool              full_damage_pending;
    wm_cursor_shape_t cursor_shape;
} viewer_surface_t;

typedef struct viewer_client {
    bool                   in_use;
    int                    fd;
    wm_proto_channel_ctx_t chan;
    uint64_t               inline_bytes_total;
    uint8_t               *rx_buf;
    size_t                 rx_len;
    size_t                 rx_cap;
    uint8_t               *tx_buf;
    size_t                 tx_len;
    size_t                 tx_cap;
} viewer_client_t;

struct wm_viewer_core {
    int                   listen_fd;
    uint16_t              listen_port;
    uint32_t              screen_w;
    uint32_t              screen_h;
    uint32_t              next_win_id;
    uint32_t              next_serial;
    wm_viewer_callbacks_t cb;
    void                 *user_data;
    viewer_client_t       clients[WM_VIEWER_MAX_CLIENTS];
    viewer_surface_t      surfaces[WM_VIEWER_MAX_SURFACES];
    char                  clipboard[WM_CLIPBOARD_MAX_BYTES];
    size_t                clipboard_len;
    uint32_t              clipboard_gen;
    uint8_t               lz4_scratch[WM_PIXEL_TILE_MAX_RAW];
};

static int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

static void viewer_slot_release(viewer_client_t *c, viewer_slot_t *slot)
{
    if (!slot || !slot->attached) return;
    if (slot->pixels) {
        free(slot->pixels);
        slot->pixels = NULL;
    }
    if (c && c->inline_bytes_total >= slot->byte_size) {
        c->inline_bytes_total -= slot->byte_size;
    } else if (c) {
        c->inline_bytes_total = 0;
    }
    memset(slot, 0, sizeof(*slot));
}

static uint16_t viewer_client_out_ver(const viewer_client_t *c)
{
    return (c && c->chan.negotiated_version == WM_PROTO_VERSION_V2)
           ? WM_PROTO_VERSION_V2
           : WM_PROTO_VERSION;
}

static int viewer_client_queue_encoded(viewer_client_t *c,
                                       const uint8_t *frame,
                                       size_t len)
{
    if (!c || !c->in_use || c->fd < 0) return -1;
    if (c->tx_len + len > c->tx_cap) {
        while (c->tx_len > 0) {
            ssize_t n = send(c->fd, c->tx_buf, c->tx_len, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n > 0) {
                if ((size_t)n < c->tx_len) {
                    memmove(c->tx_buf, c->tx_buf + n, c->tx_len - (size_t)n);
                }
                c->tx_len -= (size_t)n;
            } else {
                break;
            }
        }
        if (c->tx_len + len > c->tx_cap) {
            errno = EAGAIN;
            return -1;
        }
    }
    memcpy(c->tx_buf + c->tx_len, frame, len);
    c->tx_len += len;
    return 0;
}

static int viewer_client_flush_tx(viewer_client_t *c)
{
    if (!c || !c->in_use || c->fd < 0) return -1;
    while (c->tx_len > 0) {
        ssize_t n = send(c->fd, c->tx_buf, c->tx_len, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            if ((size_t)n < c->tx_len) {
                memmove(c->tx_buf, c->tx_buf + n, c->tx_len - (size_t)n);
            }
            c->tx_len -= (size_t)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }
    return 0;
}

static void viewer_send_error(viewer_client_t *c,
                              uint32_t object_id,
                              wm_err_t code,
                              uint32_t req_type,
                              uint32_t detail)
{
    wm_evt_error_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.code = (uint32_t)code;
    ev.req_type = req_type;
    ev.detail = detail;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(ev)];
    size_t written = 0;
    if (wm_proto_encode_evt_error(frame, sizeof(frame), viewer_client_out_ver(c),
                                  object_id, &ev, &written) == 0) {
        (void)viewer_client_queue_encoded(c, frame, written);
    }
}

static viewer_surface_t *find_surface_by_client_id(wm_viewer_core_t *core,
                                                   uint32_t client_idx,
                                                   uint32_t surface_id)
{
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        viewer_surface_t *s = &core->surfaces[i];
        if (s->in_use && s->client_idx == client_idx && s->surface_id == surface_id) {
            return s;
        }
    }
    return NULL;
}

static viewer_surface_t *find_surface_by_win_id(wm_viewer_core_t *core,
                                                uint32_t viewer_win_id)
{
    if (!core || viewer_win_id == 0) return NULL;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        viewer_surface_t *s = &core->surfaces[i];
        if (s->in_use && s->viewer_win_id == viewer_win_id) {
            return s;
        }
    }
    return NULL;
}

static void destroy_surface(wm_viewer_core_t *core, viewer_surface_t *s, bool notify)
{
    if (!core || !s || !s->in_use) return;
    uint32_t win_id = s->viewer_win_id;
    viewer_client_t *c = (s->client_idx < WM_VIEWER_MAX_CLIENTS)
                         ? &core->clients[s->client_idx]
                         : NULL;
    for (int i = 0; i < 2; i++) {
        viewer_slot_release(c, &s->slots[i]);
        viewer_slot_release(c, &s->pending_slots[i]);
    }
    memset(s, 0, sizeof(*s));
    s->displayed_slot = -1;
    if (notify && core->cb.on_surface_destroyed) {
        core->cb.on_surface_destroyed(core, win_id, core->user_data);
    }
}

static void drop_client(wm_viewer_core_t *core, uint32_t idx)
{
    if (!core || idx >= WM_VIEWER_MAX_CLIENTS) return;
    viewer_client_t *c = &core->clients[idx];
    if (!c->in_use) return;

    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (core->surfaces[i].in_use && core->surfaces[i].client_idx == idx) {
            destroy_surface(core, &core->surfaces[i], true);
        }
    }

    if (c->fd >= 0) close(c->fd);
    free(c->rx_buf);
    free(c->tx_buf);
    memset(c, 0, sizeof(*c));
    c->fd = -1;
}

static void broadcast_clipboard_changed(wm_viewer_core_t *core, int skip_client_idx)
{
    wm_evt_clipboard_changed_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.generation = core->clipboard_gen;
    ev.mime_type = WM_CLIP_MIME_TEXT_UTF8;
    ev.byte_len = (uint32_t)core->clipboard_len;

    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        if ((int)i == skip_client_idx) continue;
        viewer_client_t *c = &core->clients[i];
        if (!c->in_use || !c->chan.greeted) continue;
        if ((c->chan.negotiated_caps & WM_CAP_CLIPBOARD) == 0u) continue;
        uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(ev)];
        size_t written = 0;
        if (wm_proto_encode_evt_clipboard_changed(frame, sizeof(frame),
                                                  viewer_client_out_ver(c),
                                                  0u, &ev, &written) == 0) {
            (void)viewer_client_queue_encoded(c, frame, written);
        }
    }
}

static void record_surface_damage(viewer_surface_t *s,
                                  uint32_t x, uint32_t y,
                                  uint32_t w, uint32_t h)
{
    if (s->full_damage_pending) return;
    if (s->pending_damage_count >= WM_MAX_DAMAGE_RECTS) {
        s->full_damage_pending = true;
        s->pending_damage_count = 0;
        return;
    }
    wm_rect_t *r = &s->pending_damage[s->pending_damage_count++];
    r->x = x;
    r->y = y;
    r->w = w;
    r->h = h;
}

typedef struct viewer_dispatch_ctx {
    wm_viewer_core_t *core;
    uint32_t          client_idx;
} viewer_dispatch_ctx_t;

static int viewer_on_hello(void *user_ctx, const wm_msg_hdr_t *hdr,
                           const wm_req_hello_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    viewer_client_t *c = &core->clients[d->client_idx];

    if (req->client_version != WM_PROTO_VERSION &&
        req->client_version != WM_PROTO_VERSION_V2) {
        viewer_send_error(c, 0u, WM_ERR_PROTOCOL, hdr->type, req->client_version);
        return -1;
    }
    c->chan.greeted = 1u;
    c->chan.negotiated_version = req->client_version;
    uint32_t server_caps = WM_CAP_CLIPBOARD | WM_CAP_INLINE_PIXELS | WM_CAP_LZ4_PIXELS | WM_CAP_CURSOR;
    c->chan.negotiated_caps = req->capabilities & server_caps;

    wm_evt_welcome_t wel;
    memset(&wel, 0, sizeof(wel));
    wel.server_version = c->chan.negotiated_version;
    wel.capabilities = c->chan.negotiated_caps;
    wel.screen_width = core->screen_w;
    wel.screen_height = core->screen_h;
    wel.format = WM_FORMAT_XRGB8888;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(wel)];
    size_t written = 0;
    if (wm_proto_encode_evt_welcome(frame, sizeof(frame), viewer_client_out_ver(c),
                                    0u, &wel, &written) == 0) {
        (void)viewer_client_queue_encoded(c, frame, written);
    }
    return 0;
}

static int viewer_on_ping(void *user_ctx, const wm_msg_hdr_t *hdr,
                          const wm_req_ping_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    viewer_client_t *c = &d->core->clients[d->client_idx];
    (void)hdr;

    wm_evt_pong_t pong;
    memset(&pong, 0, sizeof(pong));
    pong.serial = req->serial;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(pong)];
    size_t written = 0;
    if (wm_proto_encode_evt_pong(frame, sizeof(frame), viewer_client_out_ver(c),
                                 0u, &pong, &written) == 0) {
        (void)viewer_client_queue_encoded(c, frame, written);
    }
    return 0;
}

static int viewer_on_create_surface(void *user_ctx, const wm_msg_hdr_t *hdr,
                                    const wm_req_create_surface_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];

    if (find_surface_by_client_id(core, client_idx, req->surface_id)) {
        viewer_send_error(c, req->surface_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }
    viewer_surface_t *s = NULL;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (!core->surfaces[i].in_use) {
            s = &core->surfaces[i];
            break;
        }
    }
    if (!s) {
        viewer_send_error(c, req->surface_id, WM_ERR_NO_MEMORY, hdr->type, 0u);
        return 0;
    }
    memset(s, 0, sizeof(*s));
    s->in_use = true;
    s->viewer_win_id = ++core->next_win_id;
    s->client_idx = client_idx;
    s->surface_id = req->surface_id;
    s->width = req->width;
    s->height = req->height;
    s->flags = req->flags;
    s->displayed_slot = -1;
    s->full_damage_pending = true;
    memcpy(s->title, req->title, WM_TITLE_MAX);
    s->title[WM_TITLE_MAX - 1u] = '\0';

    if (core->cb.on_surface_created) {
        core->cb.on_surface_created(core, s->viewer_win_id,
                                    s->width, s->height, s->flags,
                                    s->title, core->user_data);
    }

    wm_evt_configure_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.serial = ++core->next_serial;
    cfg.width = s->width;
    cfg.height = s->height;
    cfg.state_flags = WM_STATE_ACTIVATED;
    {
        uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(cfg)];
        size_t written = 0;
        if (wm_proto_encode_evt_configure(frame, sizeof(frame), viewer_client_out_ver(c),
                                          s->surface_id, &cfg, &written) == 0) {
            (void)viewer_client_queue_encoded(c, frame, written);
        }
    }

    wm_evt_focus_t foc;
    memset(&foc, 0, sizeof(foc));
    foc.focused = 1u;
    {
        uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(foc)];
        size_t written = 0;
        if (wm_proto_encode_evt_focus(frame, sizeof(frame), viewer_client_out_ver(c),
                                      s->surface_id, &foc, &written) == 0) {
            (void)viewer_client_queue_encoded(c, frame, written);
        }
    }
    return 0;
}

static int viewer_on_destroy_surface(void *user_ctx, const wm_msg_hdr_t *hdr)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];

    viewer_surface_t *s = find_surface_by_client_id(core, client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }
    destroy_surface(core, s, true);
    return 0;
}

static int viewer_on_set_title(void *user_ctx, const wm_msg_hdr_t *hdr,
                               const wm_req_set_title_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];

    viewer_surface_t *s = find_surface_by_client_id(core, client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }
    memcpy(s->title, req->title, WM_TITLE_MAX);
    s->title[WM_TITLE_MAX - 1u] = '\0';
    if (core->cb.on_surface_title) {
        core->cb.on_surface_title(core, s->viewer_win_id, s->title, core->user_data);
    }
    return 0;
}

static int viewer_on_attach_inline(void *user_ctx, const wm_msg_hdr_t *hdr,
                                   const wm_req_attach_inline_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];

    viewer_surface_t *s = find_surface_by_client_id(core, client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }
    if (wm_proto_validate_surface_dims(req->width, req->height, req->stride,
                                       req->format, req->byte_size) != 0) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_ARG, hdr->type, req->buffer_id);
        return 0;
    }

    bool use_pending = (s->displayed_slot >= 0) &&
                       (req->width != s->width || req->height != s->height);
    viewer_slot_t *target = use_pending ? &s->pending_slots[req->buffer_id]
                                        : &s->slots[req->buffer_id];

    uint64_t reclaim = target->attached ? (uint64_t)target->byte_size : 0u;
    uint64_t next_total = c->inline_bytes_total - reclaim + (uint64_t)req->byte_size;
    if (next_total > WM_VIEWER_INLINE_BUDGET_BYTES) {
        viewer_send_error(c, hdr->object_id, WM_ERR_NO_MEMORY, hdr->type, req->byte_size);
        return 0;
    }

    uint32_t *buf = (uint32_t *)calloc(1u, req->byte_size);
    if (!buf) {
        viewer_send_error(c, hdr->object_id, WM_ERR_NO_MEMORY, hdr->type, req->byte_size);
        return 0;
    }

    viewer_slot_release(c, target);
    target->attached = true;
    target->buffer_gen = req->buffer_gen;
    target->width = req->width;
    target->height = req->height;
    target->stride = req->stride;
    target->byte_size = req->byte_size;
    target->pixels = buf;
    c->inline_bytes_total += (uint64_t)req->byte_size;

    if (!use_pending && s->displayed_slot < 0) {
        s->width = req->width;
        s->height = req->height;
    }
    return 0;
}

static int viewer_on_put_pixels(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_put_pixels_view_t *view)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];
    const wm_req_put_pixels_t *req = &view->hdr;

    viewer_surface_t *s = find_surface_by_client_id(core, client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }

    viewer_slot_t *slot = NULL;
    if (s->pending_slots[req->buffer_id].attached &&
        s->pending_slots[req->buffer_id].buffer_gen == req->buffer_gen) {
        slot = &s->pending_slots[req->buffer_id];
    } else if (s->slots[req->buffer_id].attached &&
               s->slots[req->buffer_id].buffer_gen == req->buffer_gen) {
        slot = &s->slots[req->buffer_id];
    }
    if (!slot || !slot->pixels) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, req->buffer_id);
        return 0;
    }

    if (req->x > slot->width || req->y > slot->height ||
        req->w > slot->width - req->x || req->h > slot->height - req->y) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_ARG, hdr->type, 0u);
        return 0;
    }

    uint64_t expected_raw = (uint64_t)req->w * (uint64_t)req->h * 4u;
    if (expected_raw == 0 || expected_raw > WM_PIXEL_TILE_MAX_RAW ||
        req->raw_bytes != (uint32_t)expected_raw) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_ARG, hdr->type, req->raw_bytes);
        return 0;
    }

    const uint8_t *wire_pixels = view->data;
    const uint8_t *src_pixels = NULL;

    if (req->encoding == WM_PIXEL_ENC_RAW) {
        if (req->payload_bytes != req->raw_bytes) {
            viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_ARG, hdr->type, req->payload_bytes);
            return 0;
        }
        src_pixels = wire_pixels;
    } else if (req->encoding == WM_PIXEL_ENC_LZ4) {
        int dec = wm_proto_lz4_decompress(wire_pixels, req->payload_bytes,
                                          core->lz4_scratch, req->raw_bytes);
        if (dec < 0 || (uint32_t)dec != req->raw_bytes) {
            viewer_send_error(c, hdr->object_id, WM_ERR_PROTOCOL, hdr->type, req->payload_bytes);
            return 0;
        }
        src_pixels = core->lz4_scratch;
    } else {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_ARG, hdr->type, req->encoding);
        return 0;
    }

    uint32_t row_bytes = req->w * 4u;
    uint8_t *dst_base = (uint8_t *)slot->pixels;
    for (uint32_t row = 0; row < req->h; row++) {
        uint8_t *dst = dst_base + (size_t)(req->y + row) * slot->stride + (size_t)req->x * 4u;
        memcpy(dst, src_pixels + (size_t)row * row_bytes, row_bytes);
    }

    record_surface_damage(s, req->x, req->y, req->w, req->h);
    return 0;
}

static int viewer_on_damage(void *user_ctx, const wm_msg_hdr_t *hdr,
                            const wm_req_damage_view_t *view)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];

    viewer_surface_t *s = find_surface_by_client_id(core, client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }
    const uint8_t *rects_ptr = (const uint8_t *)view->rects;
    for (uint32_t i = 0; i < view->hdr.count; i++) {
        wm_rect_t r;
        memcpy(&r, rects_ptr + i * sizeof(wm_rect_t), sizeof(r));
        record_surface_damage(s, r.x, r.y, r.w, r.h);
    }
    return 0;
}

static int viewer_on_commit(void *user_ctx, const wm_msg_hdr_t *hdr,
                            const wm_req_commit_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    uint32_t client_idx = d->client_idx;
    viewer_client_t *c = &core->clients[client_idx];

    viewer_surface_t *s = find_surface_by_client_id(core, client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, 0u);
        return 0;
    }

    int prev_slot = s->displayed_slot;
    uint32_t prev_gen = (prev_slot >= 0 && s->slots[prev_slot].attached)
                        ? s->slots[prev_slot].buffer_gen
                        : 0u;

    bool promoted = false;
    if (s->pending_slots[req->buffer_id].attached &&
        s->pending_slots[req->buffer_id].buffer_gen == req->buffer_gen) {
        uint32_t new_w = s->pending_slots[req->buffer_id].width;
        uint32_t new_h = s->pending_slots[req->buffer_id].height;

        viewer_slot_release(c, &s->slots[req->buffer_id]);
        s->slots[req->buffer_id] = s->pending_slots[req->buffer_id];
        memset(&s->pending_slots[req->buffer_id], 0, sizeof(viewer_slot_t));

        uint32_t other = req->buffer_id ^ 1u;
        if (s->pending_slots[other].attached &&
            s->pending_slots[other].width == new_w &&
            s->pending_slots[other].height == new_h) {
            viewer_slot_release(c, &s->slots[other]);
            s->slots[other] = s->pending_slots[other];
            memset(&s->pending_slots[other], 0, sizeof(viewer_slot_t));
        }
        s->width = new_w;
        s->height = new_h;
        s->full_damage_pending = true;
        promoted = true;
    }

    viewer_slot_t *active = &s->slots[req->buffer_id];
    if (!active->attached || active->buffer_gen != req->buffer_gen || !active->pixels) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT, hdr->type, req->buffer_id);
        return 0;
    }

    s->displayed_slot = (int)req->buffer_id;

    wm_rect_t full_rect = { 0, 0, active->width, active->height };
    const wm_rect_t *dmg = s->pending_damage;
    uint32_t dmg_count = s->pending_damage_count;
    if (s->full_damage_pending || dmg_count == 0u) {
        dmg = &full_rect;
        dmg_count = 1u;
    }

    if (core->cb.on_surface_commit) {
        core->cb.on_surface_commit(core, s->viewer_win_id,
                                   active->pixels,
                                   active->width, active->height, active->stride,
                                   dmg, dmg_count, core->user_data);
    }

    s->pending_damage_count = 0;
    s->full_damage_pending = false;

    if (!promoted && prev_slot >= 0 && prev_slot != (int)req->buffer_id) {
        wm_evt_buffer_release_t rel;
        rel.buffer_id = (uint32_t)prev_slot;
        rel.buffer_gen = prev_gen;
        uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(rel)];
        size_t written = 0;
        if (wm_proto_encode_evt_buffer_release(frame, sizeof(frame),
                                               viewer_client_out_ver(c),
                                               s->surface_id, &rel, &written) == 0) {
            (void)viewer_client_queue_encoded(c, frame, written);
        }
    }
    return 0;
}

static int viewer_on_ack_configure(void *user_ctx, const wm_msg_hdr_t *hdr,
                                   const wm_req_ack_configure_t *req)
{
    (void)user_ctx;
    (void)hdr;
    (void)req;
    return 0;
}

static int viewer_on_request_grab(void *user_ctx, const wm_msg_hdr_t *hdr,
                                  const wm_req_grab_t *req)
{
    (void)user_ctx;
    (void)hdr;
    (void)req;
    return 0;
}

static int viewer_on_clipboard_set(void *user_ctx, const wm_msg_hdr_t *hdr,
                                   const wm_req_clipboard_set_view_t *view)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    (void)hdr;

    if (view->hdr.byte_len > 0u) {
        memcpy(core->clipboard, view->data, view->hdr.byte_len);
    }
    core->clipboard_len = view->hdr.byte_len;
    core->clipboard_gen++;
    if (core->cb.on_clipboard_set) {
        core->cb.on_clipboard_set(core, core->clipboard, core->clipboard_len, core->user_data);
    }
    broadcast_clipboard_changed(core, (int)d->client_idx);
    return 0;
}

static int viewer_on_clipboard_get(void *user_ctx, const wm_msg_hdr_t *hdr,
                                   const wm_req_clipboard_get_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    viewer_client_t *c = &core->clients[d->client_idx];
    (void)hdr;

    wm_evt_clipboard_data_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.serial = req->serial;
    ev.mime_type = WM_CLIP_MIME_TEXT_UTF8;
    ev.byte_len = (uint32_t)core->clipboard_len;
    ev.generation = core->clipboard_gen;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(ev) + WM_CLIPBOARD_MAX_BYTES];
    size_t written = 0;
    if (wm_proto_encode_evt_clipboard_data(frame, sizeof(frame),
                                           viewer_client_out_ver(c), 0u,
                                           &ev, (const uint8_t *)core->clipboard,
                                           &written) == 0) {
        (void)viewer_client_queue_encoded(c, frame, written);
    }
    return 0;
}

static int viewer_on_set_cursor(void *user_ctx, const wm_msg_hdr_t *hdr,
                                const wm_req_set_cursor_t *req)
{
    viewer_dispatch_ctx_t *d = (viewer_dispatch_ctx_t *)user_ctx;
    wm_viewer_core_t *core = d->core;
    viewer_client_t *c = &core->clients[d->client_idx];

    viewer_surface_t *s = find_surface_by_client_id(core, d->client_idx, hdr->object_id);
    if (!s) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_OBJECT,
                          WM_REQ_SET_CURSOR, hdr->object_id);
        return 0;
    }
    if ((uint32_t)req->shape > (uint32_t)WM_CURSOR_NOT_ALLOWED) {
        viewer_send_error(c, hdr->object_id, WM_ERR_INVALID_ARG,
                          WM_REQ_SET_CURSOR, req->shape);
        return 0;
    }
    s->cursor_shape = (wm_cursor_shape_t)req->shape;
    if (core->cb.on_surface_cursor) {
        core->cb.on_surface_cursor(core, s->viewer_win_id, s->cursor_shape, core->user_data);
    }
    return 0;
}

static const wm_proto_req_ops_t s_viewer_req_ops = {
    .on_hello                = viewer_on_hello,
    .on_ping                 = viewer_on_ping,
    .on_create_surface       = viewer_on_create_surface,
    .on_destroy_surface      = viewer_on_destroy_surface,
    .on_attach_shm           = NULL,
    .on_attach_shm_fd        = NULL,
    .on_attach_inline        = viewer_on_attach_inline,
    .on_put_pixels           = viewer_on_put_pixels,
    .on_damage               = viewer_on_damage,
    .on_commit               = viewer_on_commit,
    .on_set_title            = viewer_on_set_title,
    .on_ack_configure        = viewer_on_ack_configure,
    .on_request_grab         = viewer_on_request_grab,
    .on_clipboard_set        = viewer_on_clipboard_set,
    .on_clipboard_get        = viewer_on_clipboard_get,
    .on_create_layer_surface    = NULL,
    .on_create_layer_surface_v2 = NULL,
    .on_set_input_rect          = NULL,
    .on_shell_list_windows      = NULL,
    .on_shell_window_action     = NULL,
    .on_shell_set_config        = NULL,
    .on_set_cursor              = viewer_on_set_cursor,
};

static int handle_frame(wm_viewer_core_t *core,
                        uint32_t client_idx,
                        const wm_msg_hdr_t *hdr,
                        const uint8_t *payload)
{
    viewer_client_t *c = &core->clients[client_idx];
    viewer_dispatch_ctx_t dctx = { .core = core, .client_idx = client_idx };
    wm_proto_dispatch_err_t derr;
    memset(&derr, 0, sizeof(derr));
    int rc = wm_proto_dispatch_req(&c->chan, hdr, payload, -1,
                                   &s_viewer_req_ops, &dctx, &derr);
    if (rc < 0) {
        if (derr.code != WM_ERR_OK) {
            viewer_send_error(c, derr.object_id, derr.code,
                              derr.req_type, derr.detail);
        }
        return derr.fatal_drop ? -1 : 0;
    }
    return rc;
}

static void accept_pending(wm_viewer_core_t *core)
{
    if (core->listen_fd < 0) return;
    for (;;) {
        int fd = accept(core->listen_fd, NULL, NULL);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) break;
            break;
        }

        int slot_idx = -1;
        for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
            if (!core->clients[i].in_use) {
                slot_idx = (int)i;
                break;
            }
        }
        if (slot_idx < 0) {
            close(fd);
            continue;
        }

        (void)set_nonblock(fd);
        int one = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        uint8_t *rx = (uint8_t *)malloc(WM_VIEWER_RX_CAP);
        uint8_t *tx = (uint8_t *)malloc(WM_VIEWER_TX_CAP);
        if (!rx || !tx) {
            free(rx);
            free(tx);
            close(fd);
            continue;
        }

        viewer_client_t *c = &core->clients[slot_idx];
        memset(c, 0, sizeof(*c));
        c->in_use = true;
        c->fd = fd;
        c->chan.transport = WM_PROTO_TRANSPORT_TCP;
        c->chan.max_payload = WM_V2_MAX_PAYLOAD_BYTES;
        c->rx_buf = rx;
        c->rx_cap = WM_VIEWER_RX_CAP;
        c->tx_buf = tx;
        c->tx_cap = WM_VIEWER_TX_CAP;
    }
}

static void read_and_dispatch_client(wm_viewer_core_t *core, uint32_t idx)
{
    viewer_client_t *c = &core->clients[idx];
    if (!c->in_use || c->fd < 0) return;

    for (;;) {
        if (c->rx_len < c->rx_cap) {
            ssize_t n = recv(c->fd, c->rx_buf + c->rx_len,
                             c->rx_cap - c->rx_len, MSG_DONTWAIT);
            if (n > 0) {
                c->rx_len += (size_t)n;
            } else if (n == 0) {
                drop_client(core, idx);
                return;
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                drop_client(core, idx);
                return;
            }
        } else {
            break;
        }
    }

    while (c->in_use && c->rx_len > 0) {
        wm_msg_hdr_t hdr;
        const uint8_t *payload = NULL;
        size_t consumed = 0;
        int rc = wm_proto_try_decode_frame_ex(c->rx_buf, c->rx_len,
                                              WM_V2_MAX_PAYLOAD_BYTES,
                                              &hdr, &payload, &consumed);
        if (rc == 0) break;
        if (rc < 0) {
            drop_client(core, idx);
            return;
        }
        int hrc = handle_frame(core, idx, &hdr, payload);
        if (!c->in_use) return;
        if (consumed < c->rx_len) {
            memmove(c->rx_buf, c->rx_buf + consumed, c->rx_len - consumed);
        }
        c->rx_len -= consumed;
        if (hrc < 0) {
            (void)viewer_client_flush_tx(c);
            drop_client(core, idx);
            return;
        }
    }

    if (c->in_use && c->tx_len > 0) {
        if (viewer_client_flush_tx(c) != 0) {
            drop_client(core, idx);
        }
    }
}

wm_viewer_core_t *wm_viewer_core_create(uint32_t screen_w,
                                        uint32_t screen_h,
                                        const wm_viewer_callbacks_t *callbacks,
                                        void *user_data)
{
    wm_viewer_core_t *core = (wm_viewer_core_t *)calloc(1u, sizeof(*core));
    if (!core) return NULL;
    core->listen_fd = -1;
    core->screen_w = screen_w ? screen_w : 1920u;
    core->screen_h = screen_h ? screen_h : 1080u;
    if (callbacks) core->cb = *callbacks;
    core->user_data = user_data;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        core->clients[i].fd = -1;
    }
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        core->surfaces[i].displayed_slot = -1;
    }
    return core;
}

void wm_viewer_core_destroy(wm_viewer_core_t *core)
{
    if (!core) return;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        if (core->clients[i].in_use) {
            drop_client(core, i);
        }
    }
    if (core->listen_fd >= 0) {
        close(core->listen_fd);
        core->listen_fd = -1;
    }
    free(core);
}

int wm_viewer_core_listen_tcp(wm_viewer_core_t *core,
                              const char *bind_ip,
                              uint16_t port)
{
    if (!core) {
        errno = EINVAL;
        return -1;
    }
    if (core->listen_fd >= 0) {
        close(core->listen_fd);
        core->listen_fd = -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!bind_ip || bind_ip[0] == '\0' || strcmp(bind_ip, "localhost") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    } else if (strcmp(bind_ip, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
        errno = EINVAL;
        return -1;
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (set_nonblock(fd) != 0) {
        close(fd);
        return -1;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 16) != 0) {
        close(fd);
        return -1;
    }

    struct sockaddr_in bound;
    socklen_t blen = sizeof(bound);
    if (getsockname(fd, (struct sockaddr *)&bound, &blen) == 0) {
        core->listen_port = ntohs(bound.sin_port);
    } else {
        core->listen_port = port;
    }
    core->listen_fd = fd;
    return 0;
}

uint16_t wm_viewer_core_get_port(const wm_viewer_core_t *core)
{
    return core ? core->listen_port : 0u;
}

int wm_viewer_core_get_listen_fd(const wm_viewer_core_t *core)
{
    return core ? core->listen_fd : -1;
}

int wm_viewer_core_poll_once(wm_viewer_core_t *core, int timeout_ms)
{
    if (!core) {
        errno = EINVAL;
        return -1;
    }

    struct pollfd pfds[1u + WM_VIEWER_MAX_CLIENTS];
    int pfd_client[1u + WM_VIEWER_MAX_CLIENTS];
    nfds_t nfds = 0;

    if (core->listen_fd >= 0) {
        pfds[nfds].fd = core->listen_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        pfd_client[nfds] = -1;
        nfds++;
    }

    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        viewer_client_t *c = &core->clients[i];
        if (!c->in_use || c->fd < 0) continue;
        pfds[nfds].fd = c->fd;
        pfds[nfds].events = POLLIN | (c->tx_len > 0 ? POLLOUT : 0);
        pfds[nfds].revents = 0;
        pfd_client[nfds] = (int)i;
        nfds++;
    }

    if (nfds == 0) return 0;

    int rc = poll(pfds, nfds, timeout_ms);
    if (rc < 0) {
        if (errno == EINTR) return 0;
        return -1;
    }
    if (rc == 0) return 0;

    for (nfds_t i = 0; i < nfds; i++) {
        if (pfds[i].revents == 0) continue;
        if (pfd_client[i] < 0) {
            if (pfds[i].revents & POLLIN) {
                accept_pending(core);
            }
            continue;
        }
        uint32_t cidx = (uint32_t)pfd_client[i];
        viewer_client_t *c = &core->clients[cidx];
        if (!c->in_use) continue;

        if (pfds[i].revents & (POLLERR | POLLNVAL)) {
            drop_client(core, cidx);
            continue;
        }
        if (pfds[i].revents & POLLOUT) {
            if (viewer_client_flush_tx(c) != 0) {
                drop_client(core, cidx);
                continue;
            }
        }
        if (pfds[i].revents & (POLLIN | POLLHUP)) {
            read_and_dispatch_client(core, cidx);
        }
    }
    return rc;
}

int wm_viewer_send_key(wm_viewer_core_t *core,
                       uint32_t viewer_win_id,
                       const wm_evt_key_t *ev)
{
    if (!core || !ev) {
        errno = EINVAL;
        return -1;
    }
    viewer_surface_t *s = find_surface_by_win_id(core, viewer_win_id);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    viewer_client_t *c = &core->clients[s->client_idx];
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(*ev)];
    size_t written = 0;
    if (wm_proto_encode_evt_key(frame, sizeof(frame), viewer_client_out_ver(c),
                                s->surface_id, ev, &written) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (viewer_client_queue_encoded(c, frame, written) != 0) {
        return -1;
    }
    return viewer_client_flush_tx(c);
}

int wm_viewer_send_pointer(wm_viewer_core_t *core,
                           uint32_t viewer_win_id,
                           const wm_evt_pointer_t *ev)
{
    if (!core || !ev) {
        errno = EINVAL;
        return -1;
    }
    viewer_surface_t *s = find_surface_by_win_id(core, viewer_win_id);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    viewer_client_t *c = &core->clients[s->client_idx];
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(*ev)];
    size_t written = 0;
    if (wm_proto_encode_evt_pointer(frame, sizeof(frame), viewer_client_out_ver(c),
                                    s->surface_id, ev, &written) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (viewer_client_queue_encoded(c, frame, written) != 0) {
        return -1;
    }
    return viewer_client_flush_tx(c);
}

int wm_viewer_send_configure(wm_viewer_core_t *core,
                             uint32_t viewer_win_id,
                             uint32_t width,
                             uint32_t height,
                             uint32_t state_flags,
                             uint32_t *out_serial)
{
    if (!core || width == 0 || height == 0 ||
        width > WM_MAX_SURFACE_DIM || height > WM_MAX_SURFACE_DIM) {
        errno = EINVAL;
        return -1;
    }
    viewer_surface_t *s = find_surface_by_win_id(core, viewer_win_id);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    viewer_client_t *c = &core->clients[s->client_idx];
    wm_evt_configure_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.serial = ++core->next_serial;
    cfg.width = width;
    cfg.height = height;
    cfg.state_flags = state_flags;
    if (out_serial) *out_serial = cfg.serial;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(cfg)];
    size_t written = 0;
    if (wm_proto_encode_evt_configure(frame, sizeof(frame), viewer_client_out_ver(c),
                                      s->surface_id, &cfg, &written) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (viewer_client_queue_encoded(c, frame, written) != 0) {
        return -1;
    }
    return viewer_client_flush_tx(c);
}

int wm_viewer_send_focus(wm_viewer_core_t *core,
                         uint32_t viewer_win_id,
                         bool focused)
{
    if (!core) {
        errno = EINVAL;
        return -1;
    }
    viewer_surface_t *s = find_surface_by_win_id(core, viewer_win_id);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    viewer_client_t *c = &core->clients[s->client_idx];
    wm_evt_focus_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.focused = focused ? 1u : 0u;
    uint8_t frame[sizeof(wm_msg_hdr_t) + sizeof(ev)];
    size_t written = 0;
    if (wm_proto_encode_evt_focus(frame, sizeof(frame), viewer_client_out_ver(c),
                                  s->surface_id, &ev, &written) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (viewer_client_queue_encoded(c, frame, written) != 0) {
        return -1;
    }
    return viewer_client_flush_tx(c);
}

int wm_viewer_send_close(wm_viewer_core_t *core,
                         uint32_t viewer_win_id)
{
    if (!core) {
        errno = EINVAL;
        return -1;
    }
    viewer_surface_t *s = find_surface_by_win_id(core, viewer_win_id);
    if (!s) {
        errno = ENOENT;
        return -1;
    }
    viewer_client_t *c = &core->clients[s->client_idx];
    uint8_t frame[sizeof(wm_msg_hdr_t)];
    size_t written = 0;
    if (wm_proto_encode_evt_close(frame, sizeof(frame), viewer_client_out_ver(c),
                                  s->surface_id, &written) != 0) {
        errno = EINVAL;
        return -1;
    }
    if (viewer_client_queue_encoded(c, frame, written) != 0) {
        return -1;
    }
    return viewer_client_flush_tx(c);
}

int wm_viewer_set_clipboard(wm_viewer_core_t *core,
                            const char *utf8,
                            size_t len)
{
    if (!core || (!utf8 && len > 0) || len > WM_CLIPBOARD_MAX_BYTES) {
        errno = EINVAL;
        return -1;
    }
    if (len > 0) memcpy(core->clipboard, utf8, len);
    core->clipboard_len = len;
    core->clipboard_gen++;
    broadcast_clipboard_changed(core, -1);
    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        if (core->clients[i].in_use && core->clients[i].tx_len > 0) {
            (void)viewer_client_flush_tx(&core->clients[i]);
        }
    }
    return 0;
}

int wm_viewer_get_clipboard(const wm_viewer_core_t *core,
                            char *out_buf,
                            size_t cap,
                            size_t *out_len)
{
    if (!core) {
        errno = EINVAL;
        return -1;
    }
    if (out_len) *out_len = core->clipboard_len;
    if (out_buf && cap > 0) {
        size_t n = core->clipboard_len;
        if (n >= cap) n = cap - 1u;
        if (n > 0) memcpy(out_buf, core->clipboard, n);
        out_buf[n] = '\0';
    }
    return 0;
}

uint32_t wm_viewer_core_client_count(const wm_viewer_core_t *core)
{
    if (!core) return 0u;
    uint32_t n = 0;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        if (core->clients[i].in_use) n++;
    }
    return n;
}

uint32_t wm_viewer_core_surface_count(const wm_viewer_core_t *core)
{
    if (!core) return 0u;
    uint32_t n = 0;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        if (core->surfaces[i].in_use) n++;
    }
    return n;
}

uint64_t wm_viewer_core_total_inline_bytes(const wm_viewer_core_t *core)
{
    if (!core) return 0u;
    uint64_t total = 0;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_CLIENTS; i++) {
        if (core->clients[i].in_use) total += core->clients[i].inline_bytes_total;
    }
    return total;
}

const uint32_t *wm_viewer_core_get_surface_pixels(const wm_viewer_core_t *core,
                                                  uint32_t viewer_win_id,
                                                  uint32_t *out_w,
                                                  uint32_t *out_h,
                                                  uint32_t *out_stride)
{
    if (!core || viewer_win_id == 0) return NULL;
    for (uint32_t i = 0; i < WM_VIEWER_MAX_SURFACES; i++) {
        const viewer_surface_t *s = &core->surfaces[i];
        if (!s->in_use || s->viewer_win_id != viewer_win_id) continue;
        if (s->displayed_slot < 0) return NULL;
        const viewer_slot_t *slot = &s->slots[s->displayed_slot];
        if (!slot->attached || !slot->pixels) return NULL;
        if (out_w) *out_w = slot->width;
        if (out_h) *out_h = slot->height;
        if (out_stride) *out_stride = slot->stride;
        return slot->pixels;
    }
    return NULL;
}

int wm_viewer_write_ppm(const char *path,
                        const uint32_t *pixels,
                        uint32_t width,
                        uint32_t height,
                        uint32_t stride)
{
    if (!path || !pixels || width == 0 || height == 0 || stride < width * 4u) {
        errno = EINVAL;
        return -1;
    }
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    if (fprintf(fp, "P6\n%u %u\n255\n", width, height) < 0) {
        fclose(fp);
        return -1;
    }
    uint8_t *row_rgb = (uint8_t *)malloc((size_t)width * 3u);
    if (!row_rgb) {
        fclose(fp);
        errno = ENOMEM;
        return -1;
    }
    const uint8_t *base = (const uint8_t *)pixels;
    int rc = 0;
    for (uint32_t y = 0; y < height; y++) {
        const uint32_t *src = (const uint32_t *)(base + (size_t)y * stride);
        for (uint32_t x = 0; x < width; x++) {
            uint32_t px = src[x];
            row_rgb[x * 3u + 0u] = (uint8_t)((px >> 16) & 0xFFu);
            row_rgb[x * 3u + 1u] = (uint8_t)((px >> 8) & 0xFFu);
            row_rgb[x * 3u + 2u] = (uint8_t)(px & 0xFFu);
        }
        if (fwrite(row_rgb, 1u, (size_t)width * 3u, fp) != (size_t)width * 3u) {
            rc = -1;
            break;
        }
    }
    free(row_rgb);
    if (fclose(fp) != 0) rc = -1;
    return rc;
}
