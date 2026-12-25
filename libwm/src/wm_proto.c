#include <wm/wm_proto.h>

#include <string.h>

static int wm_is_valid_shm_char(char c) {
    if (c >= 'A' && c <= 'Z') {
        return 1;
    }
    if (c >= 'a' && c <= 'z') {
        return 1;
    }
    if (c >= '0' && c <= '9') {
        return 1;
    }
    if (c == '_' || c == '.' || c == '-') {
        return 1;
    }
    return 0;
}

static size_t wm_format_u32_dec(uint32_t v, char *buf) {
    char rev[16];
    size_t n = 0;

    if (v == 0u) {
        buf[0] = '0';
        return 1;
    }
    while (v > 0u) {
        rev[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (size_t i = 0; i < n; i++) {
        buf[i] = rev[n - 1u - i];
    }
    return n;
}

int wm_proto_encode_frame_ex(uint8_t *dst, size_t dst_cap,
                             uint16_t version, uint16_t type,
                             uint32_t object_id,
                             const void *payload, uint32_t payload_len,
                             size_t *out_len) {
    wm_msg_hdr_t hdr;
    uint32_t max_payload;
    size_t total;

    if (!dst || !out_len) {
        return -1;
    }
    if (version == WM_PROTO_VERSION) {
        max_payload = WM_MAX_PAYLOAD_BYTES;
    } else if (version == WM_PROTO_VERSION_V2) {
        max_payload = WM_V2_MAX_PAYLOAD_BYTES;
    } else {
        return -1;
    }
    if (payload_len > max_payload) {
        return -1;
    }
    if (payload_len > 0u && !payload) {
        return -1;
    }

    total = sizeof(wm_msg_hdr_t) + (size_t)payload_len;
    if (dst_cap < total) {
        return -1;
    }

    hdr.magic = WM_PROTO_MAGIC;
    hdr.version = version;
    hdr.type = type;
    hdr.length = payload_len;
    hdr.object_id = object_id;

    memcpy(dst, &hdr, sizeof(hdr));
    if (payload_len > 0u) {
        memcpy(dst + sizeof(hdr), payload, payload_len);
    }

    *out_len = total;
    return 0;
}

int wm_proto_encode_frame(uint8_t *dst, size_t dst_cap,
                          uint16_t type, uint32_t object_id,
                          const void *payload, uint32_t payload_len,
                          size_t *out_len) {
    return wm_proto_encode_frame_ex(dst, dst_cap, WM_PROTO_VERSION,
                                    type, object_id, payload, payload_len,
                                    out_len);
}

int wm_proto_try_decode_frame_ex(const uint8_t *src, size_t src_len,
                                 uint32_t max_payload,
                                 wm_msg_hdr_t *out_hdr,
                                 const uint8_t **out_payload,
                                 size_t *out_consumed) {
    wm_msg_hdr_t hdr;
    uint32_t ver_cap;
    uint32_t eff_cap;
    size_t total;

    if (!src || !out_hdr || !out_consumed) {
        return -1;
    }
    if (src_len < sizeof(wm_msg_hdr_t)) {
        return 0;
    }

    memcpy(&hdr, src, sizeof(hdr));
    if (hdr.magic != WM_PROTO_MAGIC) {
        return -1;
    }
    if (hdr.version == WM_PROTO_VERSION) {
        ver_cap = WM_MAX_PAYLOAD_BYTES;
    } else if (hdr.version == WM_PROTO_VERSION_V2) {
        ver_cap = WM_V2_MAX_PAYLOAD_BYTES;
    } else {
        return -1;
    }

    eff_cap = (max_payload < ver_cap) ? max_payload : ver_cap;
    if (hdr.length > eff_cap) {
        return -1;
    }

    total = sizeof(wm_msg_hdr_t) + (size_t)hdr.length;
    if (src_len < total) {
        return 0;
    }

    *out_hdr = hdr;
    if (out_payload) {
        *out_payload = (hdr.length > 0u) ? (src + sizeof(wm_msg_hdr_t)) : NULL;
    }
    *out_consumed = total;
    return 1;
}

int wm_proto_try_decode_frame(const uint8_t *src, size_t src_len,
                              wm_msg_hdr_t *out_hdr,
                              const uint8_t **out_payload,
                              size_t *out_consumed) {
    wm_msg_hdr_t hdr;
    size_t total;

    if (!src || !out_hdr || !out_consumed) {
        return -1;
    }
    if (src_len < sizeof(wm_msg_hdr_t)) {
        return 0;
    }

    memcpy(&hdr, src, sizeof(hdr));
    if (hdr.magic != WM_PROTO_MAGIC ||
        hdr.version != WM_PROTO_VERSION ||
        hdr.length > WM_MAX_PAYLOAD_BYTES) {
        return -1;
    }

    total = sizeof(wm_msg_hdr_t) + (size_t)hdr.length;
    if (src_len < total) {
        return 0;
    }

    *out_hdr = hdr;
    if (out_payload) {
        *out_payload = (hdr.length > 0u) ? (src + sizeof(wm_msg_hdr_t)) : NULL;
    }
    *out_consumed = total;
    return 1;
}

int wm_proto_validate_shm_name(const char *name, uint32_t peer_pid) {
    size_t len = 0;
    char prefix[32];
    size_t prefix_len = 0;

    if (!name || peer_pid == 0u) {
        return -1;
    }

    while (len < WM_SHM_NAME_MAX && name[len] != '\0') {
        len++;
    }
    if (len == 0u || len >= WM_SHM_NAME_MAX) {
        return -1;
    }
    if (name[0] == '.') {
        return -1;
    }

    for (size_t i = 0; i < len; i++) {
        if (!wm_is_valid_shm_char(name[i])) {
            return -1;
        }
        if (name[i] == '.' && i + 1u < len && name[i + 1u] == '.') {
            return -1;
        }
    }

    prefix[prefix_len++] = 'w';
    prefix[prefix_len++] = 'm';
    prefix[prefix_len++] = '_';
    prefix_len += wm_format_u32_dec(peer_pid, prefix + prefix_len);
    prefix[prefix_len++] = '_';

    if (len <= prefix_len) {
        return -1;
    }
    if (memcmp(name, prefix, prefix_len) != 0) {
        return -1;
    }

    return 0;
}

int wm_proto_validate_surface_dims(uint32_t width, uint32_t height,
                                   uint32_t stride, uint32_t format,
                                   uint32_t byte_size) {
    uint64_t min_stride;
    uint64_t need_bytes;

    if (width == 0u || height == 0u ||
        width > WM_MAX_SURFACE_DIM || height > WM_MAX_SURFACE_DIM) {
        return -1;
    }
    if (format != WM_FORMAT_XRGB8888) {
        return -1;
    }

    min_stride = (uint64_t)width * 4u;
    if ((uint64_t)stride < min_stride || (stride & 3u) != 0u) {
        return -1;
    }

    need_bytes = (uint64_t)stride * (uint64_t)height;
    if (need_bytes == 0u || need_bytes > (uint64_t)WM_MAX_SHM_BYTES) {
        return -1;
    }
    if ((uint64_t)byte_size < need_bytes || byte_size > WM_MAX_SHM_BYTES) {
        return -1;
    }

    return 0;
}

int wm_proto_validate_layer(const wm_req_create_layer_surface_t *req,
                            uint32_t screen_w, uint32_t screen_h) {
    uint64_t stride;
    uint64_t byte_size;

    if (!req || screen_w == 0u || screen_h == 0u) {
        return -1;
    }
    if (req->surface_id == 0u) {
        return -1;
    }
    if (memchr(req->title, '\0', WM_TITLE_MAX) == NULL) {
        return -1;
    }
    if (req->width == 0u || req->height == 0u ||
        req->width > WM_MAX_SURFACE_DIM || req->height > WM_MAX_SURFACE_DIM) {
        return -1;
    }

    stride = (uint64_t)req->width * 4u;
    byte_size = stride * (uint64_t)req->height;
    if (byte_size > (uint64_t)WM_MAX_SHM_BYTES) {
        return -1;
    }
    if (wm_proto_validate_surface_dims(req->width, req->height,
                                       (uint32_t)stride, WM_FORMAT_XRGB8888,
                                       (uint32_t)byte_size) != 0) {
        return -1;
    }

    switch (req->layer) {
    case WM_LAYER_BACKGROUND:
        if (req->flags != 0u || req->exclusive_zone != 0u) {
            return -1;
        }
        if (req->width != screen_w || req->height != screen_h) {
            return -1;
        }
        return 0;

    case WM_LAYER_NORMAL:
        if ((req->flags & ~(WM_SURFACE_FLAG_RESIZABLE | WM_SURFACE_FLAG_DECORATED)) != 0u) {
            return -1;
        }
        if (req->exclusive_zone != 0u) {
            return -1;
        }
        return 0;

    case WM_LAYER_TOP:
        if (req->flags != 0u) {
            return -1;
        }
        if (req->width != screen_w || req->height > screen_h) {
            return -1;
        }
        if (req->exclusive_zone != 0u) {
            if (req->exclusive_zone != req->height) {
                return -1;
            }
            if (screen_h < WM_MIN_WORK_AREA_H ||
                req->exclusive_zone > screen_h - WM_MIN_WORK_AREA_H) {
                return -1;
            }
        }
        return 0;

    case WM_LAYER_OVERLAY:
        if (req->flags != 0u || req->exclusive_zone != 0u) {
            return -1;
        }
        if (req->width > screen_w || req->height > screen_h) {
            return -1;
        }
        return 0;

    default:
        return -1;
    }
}
