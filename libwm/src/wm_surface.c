#include "wm_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static void wm_shm_slot_unmap(wm_shm_slot_t *slot) {
    if (slot && slot->pixels && slot->byte_size > 0u) {
        munmap(slot->pixels, slot->byte_size);
    }
    if (slot) {
        memset(slot, 0, sizeof(*slot));
    }
}

void wm_surface_unmap_all_slots(wm_surface_t *surface) {
    if (!surface) {
        return;
    }
    for (uint32_t i = 0; i < WM_BUFFER_SLOTS; i++) {
        wm_shm_slot_unmap(&surface->slots[i]);
    }
}

static uint32_t wm_surface_next_gen(wm_surface_t *surface) {
    uint32_t gen = ++surface->next_buffer_gen;
    if (gen == 0u) {
        gen = ++surface->next_buffer_gen;
    }
    return gen;
}

static int wm_surface_alloc_pair(wm_surface_t *surface,
                                 uint32_t width,
                                 uint32_t height,
                                 wm_shm_slot_t out_slots[WM_BUFFER_SLOTS]) {
    uint32_t stride;
    uint32_t byte_size;
    pid_t pid;

    memset(out_slots, 0, sizeof(wm_shm_slot_t) * WM_BUFFER_SLOTS);

    if (width == 0u || height == 0u ||
        width > WM_MAX_SURFACE_DIM || height > WM_MAX_SURFACE_DIM) {
        errno = EINVAL;
        return -1;
    }
    stride = width * 4u;
    if ((uint64_t)stride * (uint64_t)height > (uint64_t)WM_MAX_SHM_BYTES) {
        errno = EINVAL;
        return -1;
    }
    byte_size = stride * height;
    if (wm_proto_validate_surface_dims(width, height, stride,
                                       WM_FORMAT_XRGB8888, byte_size) != 0) {
        errno = EINVAL;
        return -1;
    }

    if (surface->client->transport == WM_TRANSPORT_TCP) {
        for (uint32_t slot = 0; slot < WM_BUFFER_SLOTS; slot++) {
            uint32_t gen = wm_surface_next_gen(surface);
            void *addr = mmap(NULL, byte_size, PROT_READ | PROT_WRITE,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (addr == MAP_FAILED) {
                goto fail;
            }

            wm_req_attach_inline_t req;
            memset(&req, 0, sizeof(req));
            req.buffer_id = slot;
            req.buffer_gen = gen;
            req.width = width;
            req.height = height;
            req.stride = stride;
            req.format = WM_FORMAT_XRGB8888;
            req.byte_size = byte_size;

            if (wm_client_send_msg_v2(surface->client, WM_REQ_ATTACH_INLINE,
                                      surface->id, &req, (uint32_t)sizeof(req)) < 0) {
                int saved = errno;
                munmap(addr, byte_size);
                errno = saved;
                goto fail;
            }

            out_slots[slot].pixels = (uint32_t *)addr;
            out_slots[slot].byte_size = byte_size;
            out_slots[slot].width = width;
            out_slots[slot].height = height;
            out_slots[slot].stride = stride;
            out_slots[slot].gen = gen;
            out_slots[slot].busy = false;
            out_slots[slot].valid = true;
            out_slots[slot].is_inline = true;
            out_slots[slot].pending_damage_count = 0u;
            out_slots[slot].full_damage_pending = true;
        }
        return 0;
    }

    pid = getpid();
    if (pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    bool use_shm_fd = (surface->client->screen.capabilities & WM_CAP_SHM_FD) != 0u;

    for (uint32_t slot = 0; slot < WM_BUFFER_SLOTS; slot++) {
        uint32_t gen = 0u;
        void *addr = MAP_FAILED;

        if (use_shm_fd) {
            int fd = memfd_create("wm-surface", MFD_CLOEXEC | MFD_ALLOW_SEALING);
            if (fd < 0 && errno == ENOSYS) {
                use_shm_fd = false;
            } else if (fd < 0) {
                goto fail;
            } else {
                gen = wm_surface_next_gen(surface);
                if (ftruncate(fd, (off_t)byte_size) < 0 ||
                    fcntl(fd, F_ADD_SEALS,
                          F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0) {
                    int saved = errno;
                    close(fd);
                    errno = saved;
                    goto fail;
                }

                addr = mmap(NULL, byte_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                if (addr == MAP_FAILED) {
                    int saved = errno;
                    close(fd);
                    errno = saved;
                    goto fail;
                }

                wm_req_attach_shm_t req;
                memset(&req, 0, sizeof(req));
                req.buffer_id = slot;
                req.buffer_gen = gen;
                req.width = width;
                req.height = height;
                req.stride = stride;
                req.format = WM_FORMAT_XRGB8888;
                req.byte_size = byte_size;
                req.reserved = 0u;
                req.shm_name[0] = '\0';

                int rc = wm_client_send_msg_fd(surface->client, WM_REQ_ATTACH_SHM_FD,
                                               surface->id, &req, sizeof(req), fd);
                int saved = errno;
                close(fd);
                if (rc < 0) {
                    munmap(addr, byte_size);
                    errno = saved;
                    goto fail;
                }
            }
        }

        if (!use_shm_fd) {
            char wire_name[WM_SHM_NAME_MAX];
            char posix_name[WM_SHM_NAME_MAX + 2];
            int fd = -1;

            for (uint32_t attempt = 0; attempt < WM_SHM_CREATE_RETRIES; attempt++) {
                int n;
                gen = wm_surface_next_gen(surface);
                n = snprintf(wire_name, sizeof(wire_name), "wm_%u_%u_%u_%u",
                             (unsigned)pid, (unsigned)surface->id,
                             (unsigned)gen, (unsigned)slot);
                if (n <= 0 || (size_t)n >= sizeof(wire_name)) {
                    errno = ENAMETOOLONG;
                    goto fail;
                }
                posix_name[0] = '/';
                memcpy(posix_name + 1, wire_name, (size_t)n + 1u);

                fd = shm_open(posix_name, O_RDWR | O_CREAT | O_EXCL, 0600);
                if (fd >= 0) {
                    break;
                }
                if (errno != EEXIST) {
                    goto fail;
                }
            }

            if (fd < 0) {
                errno = EEXIST;
                goto fail;
            }

            if (ftruncate(fd, (off_t)byte_size) < 0) {
                int saved = errno;
                close(fd);
                shm_unlink(posix_name);
                errno = saved;
                goto fail;
            }

            addr = mmap(NULL, byte_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            int map_err = errno;
            close(fd);
            if (addr == MAP_FAILED) {
                shm_unlink(posix_name);
                errno = map_err;
                goto fail;
            }

            wm_req_attach_shm_t req;
            memset(&req, 0, sizeof(req));
            req.buffer_id = slot;
            req.buffer_gen = gen;
            req.width = width;
            req.height = height;
            req.stride = stride;
            req.format = WM_FORMAT_XRGB8888;
            req.byte_size = byte_size;
            req.reserved = 0u;
            strncpy(req.shm_name, wire_name, sizeof(req.shm_name) - 1u);
            req.shm_name[sizeof(req.shm_name) - 1u] = '\0';

            if (wm_client_send_msg(surface->client, WM_REQ_ATTACH_SHM, surface->id,
                                   &req, sizeof(req)) < 0) {
                int saved = errno;
                munmap(addr, byte_size);
                shm_unlink(posix_name);
                errno = saved;
                goto fail;
            }
        }

        out_slots[slot].pixels = (uint32_t *)addr;
        out_slots[slot].byte_size = byte_size;
        out_slots[slot].width = width;
        out_slots[slot].height = height;
        out_slots[slot].stride = stride;
        out_slots[slot].gen = gen;
        out_slots[slot].busy = false;
        out_slots[slot].valid = true;
        out_slots[slot].is_inline = false;
    }

    return 0;

fail:
    {
        int saved = errno;
        for (uint32_t i = 0; i < WM_BUFFER_SLOTS; i++) {
            wm_shm_slot_unmap(&out_slots[i]);
        }
        errno = saved;
        return -1;
    }
}

static wm_surface_t *wm_surface_create_common(wm_client_t *client,
                                              uint32_t width,
                                              uint32_t height,
                                              uint32_t flags,
                                              bool is_layer,
                                              uint32_t layer,
                                              uint32_t exclusive_zone,
                                              const char *title) {
    wm_surface_t *surface;
    uint32_t id;

    if (!client || !client->connected) {
        errno = client ? EPIPE : EINVAL;
        return NULL;
    }
    if (width == 0u || height == 0u ||
        width > WM_MAX_SURFACE_DIM || height > WM_MAX_SURFACE_DIM) {
        errno = EINVAL;
        return NULL;
    }

    if (is_layer) {
        if ((client->screen.capabilities & WM_CAP_LAYERS) == 0u) {
            errno = ENOTSUP;
            return NULL;
        }
        wm_req_create_layer_surface_t lreq;
        memset(&lreq, 0, sizeof(lreq));
        lreq.surface_id = 1u;
        lreq.width = width;
        lreq.height = height;
        lreq.flags = flags;
        lreq.layer = layer;
        lreq.exclusive_zone = exclusive_zone;
        if (title) {
            strncpy(lreq.title, title, sizeof(lreq.title) - 1u);
            lreq.title[sizeof(lreq.title) - 1u] = '\0';
        }
        if (wm_proto_validate_layer(&lreq,
                                    client->screen.width,
                                    client->screen.height) != 0) {
            errno = EINVAL;
            return NULL;
        }
        if (client->transport == WM_TRANSPORT_TCP) {
            uint64_t pair_bytes = (uint64_t)width * 4u * (uint64_t)height *
                                  (uint64_t)WM_BUFFER_SLOTS;
            if (pair_bytes > (uint64_t)WM_MAX_SHM_BYTES) {
                errno = ENOMEM;
                return NULL;
            }
        }
    }

    surface = (wm_surface_t *)calloc(1, sizeof(*surface));
    if (!surface) {
        errno = ENOMEM;
        return NULL;
    }

    id = ++client->next_surface_id;
    if (id == 0u) {
        id = ++client->next_surface_id;
    }

    surface->client = client;
    surface->id = id;
    surface->width = width;
    surface->height = height;
    surface->flags = flags;
    surface->alive = true;
    surface->fixed_size = is_layer && (layer != WM_LAYER_NORMAL);

    if (wm_client_register_surface(client, surface) < 0) {
        free(surface);
        return NULL;
    }

    int send_rc;
    if (is_layer) {
        wm_req_create_layer_surface_t req;
        memset(&req, 0, sizeof(req));
        req.surface_id = id;
        req.width = width;
        req.height = height;
        req.flags = flags;
        req.layer = layer;
        req.exclusive_zone = exclusive_zone;
        if (title) {
            strncpy(req.title, title, sizeof(req.title) - 1u);
            req.title[sizeof(req.title) - 1u] = '\0';
        }
        send_rc = wm_client_send_msg(client, WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                     &req, sizeof(req));
    } else {
        wm_req_create_surface_t req;
        memset(&req, 0, sizeof(req));
        req.surface_id = id;
        req.width = width;
        req.height = height;
        req.flags = flags;
        if (title) {
            strncpy(req.title, title, sizeof(req.title) - 1u);
            req.title[sizeof(req.title) - 1u] = '\0';
        }
        send_rc = wm_client_send_msg(client, WM_REQ_CREATE_SURFACE, 0u,
                                     &req, sizeof(req));
    }

    if (send_rc < 0) {
        int saved = errno;
        wm_client_unregister_surface(client, surface);
        free(surface);
        errno = saved;
        return NULL;
    }

    if (wm_surface_alloc_pair(surface, width, height, surface->slots) < 0) {
        int saved = errno;
        if (client->connected &&
            wm_client_send_msg(client, WM_REQ_DESTROY_SURFACE, id, NULL, 0u) < 0) {
            wm_client_mark_disconnected(client, errno);
        }
        wm_surface_unmap_all_slots(surface);
        wm_client_unregister_surface(client, surface);
        free(surface);
        errno = saved;
        return NULL;
    }

    return surface;
}

wm_surface_t *wm_surface_create(wm_client_t *client,
                                uint32_t width,
                                uint32_t height,
                                uint32_t flags,
                                const char *title) {
    return wm_surface_create_common(client, width, height, flags,
                                    false, WM_LAYER_NORMAL, 0u, title);
}

wm_surface_t *wm_surface_create_layer(wm_client_t *client,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t flags,
                                      uint32_t layer,
                                      uint32_t exclusive_zone,
                                      const char *title) {
    return wm_surface_create_common(client, width, height, flags,
                                    true, layer, exclusive_zone, title);
}

void wm_surface_destroy(wm_surface_t *surface) {
    if (!surface) {
        return;
    }
    if (surface->client) {
        if (surface->alive && surface->client->connected) {
            (void)wm_client_send_msg(surface->client, WM_REQ_DESTROY_SURFACE,
                                     surface->id, NULL, 0u);
        }
        wm_client_unregister_surface(surface->client, surface);
    }
    wm_surface_unmap_all_slots(surface);
    surface->alive = false;
    surface->client = NULL;
    free(surface);
}

uint32_t wm_surface_get_id(const wm_surface_t *surface) {
    return surface ? surface->id : 0u;
}

uint32_t wm_surface_get_width(const wm_surface_t *surface) {
    return surface ? surface->width : 0u;
}

uint32_t wm_surface_get_height(const wm_surface_t *surface) {
    return surface ? surface->height : 0u;
}

int wm_surface_set_title(wm_surface_t *surface, const char *title) {
    wm_req_set_title_t req;

    if (!surface || !surface->alive || !surface->client) {
        errno = EINVAL;
        return -1;
    }
    memset(&req, 0, sizeof(req));
    if (title) {
        strncpy(req.title, title, sizeof(req.title) - 1u);
        req.title[sizeof(req.title) - 1u] = '\0';
    }
    return wm_client_send_msg(surface->client, WM_REQ_SET_TITLE, surface->id,
                              &req, sizeof(req));
}

int wm_surface_ack_configure(wm_surface_t *surface, uint32_t serial) {
    wm_req_ack_configure_t req;

    if (!surface || !surface->alive || !surface->client) {
        errno = EINVAL;
        return -1;
    }
    req.serial = serial;
    req.reserved = 0u;
    return wm_client_send_msg(surface->client, WM_REQ_ACK_CONFIGURE, surface->id,
                              &req, sizeof(req));
}

int wm_surface_resize(wm_surface_t *surface, uint32_t width, uint32_t height) {
    wm_shm_slot_t new_slots[WM_BUFFER_SLOTS];

    if (!surface || !surface->alive || !surface->client || surface->fixed_size) {
        errno = EINVAL;
        return -1;
    }
    if (!surface->client->connected) {
        errno = EPIPE;
        return -1;
    }

    if (wm_surface_alloc_pair(surface, width, height, new_slots) < 0) {
        return -1;
    }

    wm_surface_unmap_all_slots(surface);
    memcpy(surface->slots, new_slots, sizeof(surface->slots));
    surface->width = width;
    surface->height = height;
    surface->next_acquire_slot = 0u;
    return 0;
}

int wm_surface_acquire_buffer(wm_surface_t *surface, wm_buffer_t *out_buf) {
    if (!surface || !surface->alive || !out_buf) {
        errno = EINVAL;
        return -1;
    }

    for (uint32_t i = 0; i < WM_BUFFER_SLOTS; i++) {
        uint32_t idx = (surface->next_acquire_slot + i) % WM_BUFFER_SLOTS;
        wm_shm_slot_t *slot = &surface->slots[idx];
        if (slot->valid && !slot->busy) {
            out_buf->pixels = slot->pixels;
            out_buf->width = slot->width;
            out_buf->height = slot->height;
            out_buf->stride = slot->stride;
            out_buf->buffer_id = idx;
            out_buf->buffer_gen = slot->gen;
            return 0;
        }
    }

    errno = EAGAIN;
    return -1;
}

static bool wm_clip_rect(const wm_rect_t *in, uint32_t max_w, uint32_t max_h, wm_rect_t *out) {
    if (!in || in->w == 0u || in->h == 0u || in->x >= max_w || in->y >= max_h) {
        return false;
    }
    uint32_t w = in->w;
    uint32_t h = in->h;
    if (w > max_w - in->x) {
        w = max_w - in->x;
    }
    if (h > max_h - in->y) {
        h = max_h - in->y;
    }
    if (w == 0u || h == 0u) {
        return false;
    }
    out->x = in->x;
    out->y = in->y;
    out->w = w;
    out->h = h;
    return true;
}

static void wm_slot_append_damage(wm_shm_slot_t *slot, const wm_rect_t *r) {
    if (!slot || !slot->valid || slot->full_damage_pending) {
        return;
    }
    if (slot->pending_damage_count >= WM_MAX_DAMAGE_RECTS) {
        slot->full_damage_pending = true;
        slot->pending_damage_count = 0u;
        return;
    }
    slot->pending_damage[slot->pending_damage_count++] = *r;
}

int wm_surface_damage(wm_surface_t *surface, const wm_rect_t *rects, uint32_t count) {
    uint8_t payload[sizeof(wm_req_damage_t) + WM_MAX_DAMAGE_RECTS * sizeof(wm_rect_t)];
    wm_req_damage_t hdr;
    uint32_t payload_len;

    if (!surface || !surface->alive || !surface->client) {
        errno = EINVAL;
        return -1;
    }
    if (!rects || count == 0u || count > WM_MAX_DAMAGE_RECTS) {
        errno = EINVAL;
        return -1;
    }

    if (surface->client->transport == WM_TRANSPORT_TCP) {
        for (uint32_t i = 0; i < count; i++) {
            wm_rect_t clipped;
            if (!wm_clip_rect(&rects[i], surface->width, surface->height, &clipped)) {
                continue;
            }
            for (uint32_t s = 0; s < WM_BUFFER_SLOTS; s++) {
                wm_slot_append_damage(&surface->slots[s], &clipped);
            }
        }
        return 0;
    }

    hdr.count = count;
    hdr.reserved = 0u;
    memcpy(payload, &hdr, sizeof(hdr));
    memcpy(payload + sizeof(hdr), rects, count * sizeof(wm_rect_t));
    payload_len = (uint32_t)(sizeof(hdr) + count * sizeof(wm_rect_t));

    return wm_client_send_msg(surface->client, WM_REQ_DAMAGE, surface->id,
                              payload, payload_len);
}

static int wm_surface_send_inline_rect(wm_surface_t *surface,
                                       const wm_shm_slot_t *slot,
                                       uint32_t buffer_id,
                                       const wm_rect_t *rect) {
    wm_client_t *client = surface->client;
    wm_rect_t r;
    uint32_t row_bytes;
    uint32_t band_h;
    bool use_lz4;

    if (!wm_clip_rect(rect, slot->width, slot->height, &r)) {
        return 0;
    }
    if (!client->v2_tile_raw || !client->v2_tile_pkt) {
        errno = ENOMEM;
        return -1;
    }

    row_bytes = r.w * 4u;
    band_h = WM_PIXEL_TILE_MAX_RAW / row_bytes;
    if (band_h == 0u) {
        band_h = 1u;
    }
    use_lz4 = (client->screen.capabilities & WM_CAP_LZ4_PIXELS) != 0u;

    for (uint32_t dy = 0; dy < r.h; ) {
        uint32_t cur_h = r.h - dy;
        if (cur_h > band_h) {
            cur_h = band_h;
        }
        uint32_t raw_bytes = row_bytes * cur_h;
        uint32_t y_off = r.y + dy;

        for (uint32_t row = 0; row < cur_h; row++) {
            const uint8_t *src_row =
                (const uint8_t *)slot->pixels +
                (size_t)(y_off + row) * (size_t)slot->stride +
                (size_t)r.x * 4u;
            memcpy(client->v2_tile_raw + (size_t)row * (size_t)row_bytes,
                   src_row, row_bytes);
        }

        uint8_t *pkt_data = client->v2_tile_pkt + sizeof(wm_req_put_pixels_t);
        uint32_t encoding = WM_PIXEL_ENC_RAW;
        uint32_t payload_bytes = raw_bytes;

        if (use_lz4) {
            int clen = wm_proto_lz4_compress(client->v2_tile_raw, raw_bytes,
                                             pkt_data, raw_bytes);
            if (clen > 0 && (uint32_t)clen < raw_bytes) {
                encoding = WM_PIXEL_ENC_LZ4;
                payload_bytes = (uint32_t)clen;
            }
        }
        if (encoding == WM_PIXEL_ENC_RAW) {
            memcpy(pkt_data, client->v2_tile_raw, raw_bytes);
        }

        wm_req_put_pixels_t hdr;
        hdr.buffer_id = buffer_id;
        hdr.buffer_gen = slot->gen;
        hdr.x = r.x;
        hdr.y = y_off;
        hdr.w = r.w;
        hdr.h = cur_h;
        hdr.encoding = encoding;
        hdr.raw_bytes = raw_bytes;
        hdr.payload_bytes = payload_bytes;
        memcpy(client->v2_tile_pkt, &hdr, sizeof(hdr));

        if (wm_client_send_msg_v2(client, WM_REQ_PUT_PIXELS, surface->id,
                                  client->v2_tile_pkt,
                                  (uint32_t)(sizeof(hdr) + payload_bytes)) < 0) {
            return -1;
        }
        dy += cur_h;
    }

    return 0;
}

int wm_surface_commit(wm_surface_t *surface, const wm_buffer_t *buf) {
    wm_req_commit_t req;
    wm_shm_slot_t *slot;

    if (!surface || !surface->alive || !surface->client || !buf) {
        errno = EINVAL;
        return -1;
    }
    if (buf->buffer_id >= WM_BUFFER_SLOTS) {
        errno = EINVAL;
        return -1;
    }

    slot = &surface->slots[buf->buffer_id];
    if (!slot->valid || slot->gen != buf->buffer_gen || slot->busy) {
        errno = EINVAL;
        return -1;
    }

    if (slot->is_inline) {
        if (slot->full_damage_pending || slot->pending_damage_count == 0u) {
            wm_rect_t full = { 0u, 0u, slot->width, slot->height };
            if (wm_surface_send_inline_rect(surface, slot, buf->buffer_id, &full) < 0) {
                return -1;
            }
        } else {
            for (uint32_t i = 0; i < slot->pending_damage_count; i++) {
                if (wm_surface_send_inline_rect(surface, slot, buf->buffer_id,
                                                &slot->pending_damage[i]) < 0) {
                    return -1;
                }
            }
        }
    }

    req.buffer_id = buf->buffer_id;
    req.buffer_gen = buf->buffer_gen;
    req.flags = 0u;

    slot->busy = true;
    if (wm_client_send_msg(surface->client, WM_REQ_COMMIT, surface->id,
                           &req, sizeof(req)) < 0) {
        slot->busy = false;
        return -1;
    }

    if (slot->is_inline) {
        slot->pending_damage_count = 0u;
        slot->full_damage_pending = false;
    }

    surface->next_acquire_slot = (buf->buffer_id + 1u) % WM_BUFFER_SLOTS;
    return 0;
}

int wm_surface_request_grab(wm_surface_t *surface, uint32_t grab_mask, uint32_t flags) {
    wm_req_grab_t req;

    if (!surface || !surface->alive || !surface->client) {
        errno = EINVAL;
        return -1;
    }
    if ((grab_mask & ~(WM_GRAB_POINTER | WM_GRAB_KEYBOARD)) != 0u) {
        errno = EINVAL;
        return -1;
    }

    req.grab_mask = grab_mask;
    req.flags = flags;
    return wm_client_send_msg(surface->client, WM_REQ_REQUEST_GRAB, surface->id,
                              &req, sizeof(req));
}

void wm_surface_handle_buffer_release(wm_surface_t *surface,
                                      uint32_t buffer_id,
                                      uint32_t buffer_gen) {
    if (!surface || buffer_id >= WM_BUFFER_SLOTS) {
        return;
    }
    wm_shm_slot_t *slot = &surface->slots[buffer_id];
    if (slot->valid && slot->gen == buffer_gen) {
        slot->busy = false;
    }
}
