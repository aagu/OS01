/* @os01-test
 * id: test_wm_suite
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-suite
 * framework: none
 * scenarios: [gui.wm.proto, gui.wm.client, gui.wm.compositor]
 */
/* Aggregated libwm & compositor host suite (proto + client + compositor). */
#define HOSTTEST_SUITE_ID wm_suite
#include "test_framework.h"

/* ══ Section 1: wm_proto ══ */
#include <test_framework.h>
#include <wm/wm_proto.h>
#include <wm/wm_scale.h>
#include <wm/wm_proto_server_gen.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void test_abi_sizes(void) {
    TEST_SUITE("wm_proto ABI sizes");
    assert_eq(sizeof(wm_msg_hdr_t), 16u);
    assert_eq(sizeof(wm_rect_t), 16u);
    assert_eq(sizeof(wm_req_hello_t), 16u);
    assert_eq(sizeof(wm_evt_welcome_t), 24u);
    assert_eq(sizeof(wm_evt_error_t), 16u);
    assert_eq(sizeof(wm_req_create_surface_t), 88u);
    assert_eq(sizeof(wm_req_set_title_t), 64u);
    assert_eq(sizeof(wm_req_attach_shm_t), 96u);
    assert_eq(sizeof(wm_req_attach_inline_t), 28u);
    assert_eq(sizeof(wm_req_put_pixels_t), 36u);
    assert_eq(sizeof(wm_req_damage_t), 8u);
    assert_eq(sizeof(wm_req_commit_t), 12u);
    assert_eq(sizeof(wm_req_ack_configure_t), 8u);
    assert_eq(sizeof(wm_req_grab_t), 8u);
    assert_eq(sizeof(wm_req_ping_t), 8u);
    assert_eq(sizeof(wm_evt_configure_t), 24u);
    assert_eq(sizeof(wm_evt_buffer_release_t), 8u);
    assert_eq(sizeof(wm_evt_key_t), 16u);
    assert_eq(sizeof(wm_evt_pointer_t), 24u);
    assert_eq(sizeof(wm_evt_focus_t), 8u);
    assert_eq(sizeof(wm_evt_grab_state_t), 8u);
    assert_eq(sizeof(wm_evt_pong_t), 8u);
    assert_true(sizeof(wm_req_put_pixels_t) + WM_PIXEL_TILE_MAX_RAW <= WM_V2_MAX_PAYLOAD_BYTES);
}

static void test_encode_decode_roundtrip_and_splitting(void) {
    TEST_SUITE("wm_proto encode/decode, partial reads, coalesced frames");
    uint8_t buf[256];
    size_t len1 = 0, len2 = 0;

    wm_req_ping_t ping = { .serial = 0x12345678u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_PING, 0u,
                                    &ping, sizeof(ping), &len1), 0);
    assert_eq(len1, sizeof(wm_msg_hdr_t) + sizeof(ping));

    /* Append a second zero-length frame (WM_EVT_CLOSE) into the same buffer. */
    assert_eq(wm_proto_encode_frame(buf + len1, sizeof(buf) - len1,
                                    WM_EVT_CLOSE, 42u, NULL, 0u, &len2), 0);
    assert_eq(len2, sizeof(wm_msg_hdr_t));

    /* Byte-by-byte partial decode of frame 1 must return 0 until complete. */
    wm_msg_hdr_t hdr;
    const uint8_t *payload = NULL;
    size_t consumed = 0;
    for (size_t i = 0; i < len1; i++) {
        assert_eq(wm_proto_try_decode_frame(buf, i, &hdr, &payload, &consumed), 0);
    }

    assert_eq(wm_proto_try_decode_frame(buf, len1 + len2, &hdr, &payload, &consumed), 1);
    assert_eq(consumed, len1);
    assert_eq(hdr.magic, WM_PROTO_MAGIC);
    assert_eq(hdr.version, WM_PROTO_VERSION);
    assert_eq(hdr.type, WM_REQ_PING);
    assert_eq(hdr.object_id, 0u);
    assert_eq(hdr.length, sizeof(ping));
    assert_not_null(payload);

    wm_req_ping_t decoded_ping;
    memcpy(&decoded_ping, payload, sizeof(decoded_ping));
    assert_eq(decoded_ping.serial, 0x12345678u);

    /* Second coalesced frame decodes cleanly from buf + consumed. */
    size_t consumed2 = 0;
    assert_eq(wm_proto_try_decode_frame(buf + consumed, len2, &hdr, &payload, &consumed2), 1);
    assert_eq(consumed2, len2);
    assert_eq(hdr.type, WM_EVT_CLOSE);
    assert_eq(hdr.object_id, 42u);
    assert_eq(hdr.length, 0u);
    assert_null(payload);
}

static void test_malformed_frames(void) {
    TEST_SUITE("wm_proto malformed frames & arg checks");
    uint8_t buf[64];
    size_t out_len = 0;
    wm_msg_hdr_t hdr;
    const uint8_t *payload = NULL;
    size_t consumed = 0;

    /* Encode rejections */
    assert_eq(wm_proto_encode_frame(NULL, sizeof(buf), WM_REQ_PING, 0u, NULL, 0u, &out_len), -1);
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_PING, 0u, NULL, 0u, NULL), -1);
    assert_eq(wm_proto_encode_frame(buf, 8u, WM_REQ_PING, 0u, NULL, 0u, &out_len), -1);
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_PING, 0u, NULL, 4u, &out_len), -1);
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_PING, 0u, buf,
                                    WM_MAX_PAYLOAD_BYTES + 1u, &out_len), -1);

    /* Bad magic */
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_EVT_CLOSE, 1u, NULL, 0u, &out_len), 0);
    buf[0] ^= 0xFFu;
    assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &payload, &consumed), -1);

    /* Bad version */
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_EVT_CLOSE, 1u, NULL, 0u, &out_len), 0);
    memcpy(&hdr, buf, sizeof(hdr));
    hdr.version = WM_PROTO_VERSION + 1u;
    memcpy(buf, &hdr, sizeof(hdr));
    assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &payload, &consumed), -1);

    /* Oversized payload length */
    assert_eq(wm_proto_encode_frame(buf, sizeof(buf), WM_EVT_CLOSE, 1u, NULL, 0u, &out_len), 0);
    memcpy(&hdr, buf, sizeof(hdr));
    hdr.length = WM_MAX_PAYLOAD_BYTES + 1u;
    memcpy(buf, &hdr, sizeof(hdr));
    assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &payload, &consumed), -1);
}
static void test_v2_framing_and_lz4(void) {
    TEST_SUITE("wm_proto v2 framing and embedded LZ4");

    /* v2 large frame (> 4 KiB, <= 64 KiB) */
    uint8_t *big_payload = (uint8_t *)malloc(WM_PIXEL_TILE_MAX_RAW);
    uint8_t *wire = (uint8_t *)malloc(sizeof(wm_msg_hdr_t) + WM_V2_MAX_PAYLOAD_BYTES);
    assert_not_null(big_payload);
    assert_not_null(wire);

    for (size_t i = 0; i < WM_PIXEL_TILE_MAX_RAW; i++) {
        big_payload[i] = (uint8_t)((i / 64u) & 0xFFu);
    }

    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame_ex(wire, sizeof(wm_msg_hdr_t) + WM_V2_MAX_PAYLOAD_BYTES,
                                       WM_PROTO_VERSION_V2, WM_REQ_PUT_PIXELS, 7u,
                                       big_payload, WM_PIXEL_TILE_MAX_RAW, &wlen), 0);
    assert_eq(wlen, sizeof(wm_msg_hdr_t) + WM_PIXEL_TILE_MAX_RAW);

    /* Strict v1 decoder must reject v2 frame */
    wm_msg_hdr_t hdr;
    const uint8_t *out_p = NULL;
    size_t consumed = 0u;
    assert_eq(wm_proto_try_decode_frame(wire, wlen, &hdr, &out_p, &consumed), -1);

    /* v2 decoder with v1 cap rejects oversized v2 frame */
    assert_eq(wm_proto_try_decode_frame_ex(wire, wlen, WM_MAX_PAYLOAD_BYTES,
                                           &hdr, &out_p, &consumed), -1);

    /* v2 decoder with v2 cap decodes cleanly */
    assert_eq(wm_proto_try_decode_frame_ex(wire, wlen, WM_V2_MAX_PAYLOAD_BYTES,
                                           &hdr, &out_p, &consumed), 1);
    assert_eq(consumed, wlen);
    assert_eq(hdr.version, WM_PROTO_VERSION_V2);
    assert_eq(hdr.type, WM_REQ_PUT_PIXELS);
    assert_eq(hdr.object_id, 7u);
    assert_eq(hdr.length, WM_PIXEL_TILE_MAX_RAW);
    assert_eq(memcmp(out_p, big_payload, WM_PIXEL_TILE_MAX_RAW), 0);

    /* Reject invalid version 3 and > WM_V2_MAX_PAYLOAD_BYTES */
    assert_eq(wm_proto_encode_frame_ex(wire, 128u, 3u, WM_REQ_PING, 0u, NULL, 0u, &wlen), -1);
    assert_eq(wm_proto_encode_frame_ex(wire, sizeof(wm_msg_hdr_t) + WM_V2_MAX_PAYLOAD_BYTES,
                                       WM_PROTO_VERSION_V2, WM_REQ_PUT_PIXELS, 1u,
                                       big_payload, WM_V2_MAX_PAYLOAD_BYTES + 1u, &wlen), -1);

    /* LZ4 round-trip on compressible UI pattern */
    uint8_t *comp = (uint8_t *)malloc(WM_PIXEL_TILE_MAX_RAW);
    uint8_t *decomp = (uint8_t *)malloc(WM_PIXEL_TILE_MAX_RAW);
    assert_not_null(comp);
    assert_not_null(decomp);

    int clen = wm_proto_lz4_compress(big_payload, WM_PIXEL_TILE_MAX_RAW,
                                     comp, WM_PIXEL_TILE_MAX_RAW);
    assert_true(clen > 0 && (size_t)clen < WM_PIXEL_TILE_MAX_RAW / 4u);

    int dlen = wm_proto_lz4_decompress(comp, (size_t)clen,
                                       decomp, WM_PIXEL_TILE_MAX_RAW);
    assert_eq(dlen, (int)WM_PIXEL_TILE_MAX_RAW);
    assert_eq(memcmp(decomp, big_payload, WM_PIXEL_TILE_MAX_RAW), 0);

    /* Corrupted LZ4 stream must be rejected cleanly */
    comp[0] = 0xFFu;
    comp[1] = 0xFFu;
    assert_eq(wm_proto_lz4_decompress(comp, (size_t)clen, decomp, 16u), -1);

    /* Incompressible pseudo-random data: compress into dst_cap == src_len fails or doesn't shrink */
    uint32_t rng = 0xDEADBEEFu;
    uint8_t noise[1024];
    for (size_t i = 0; i < sizeof(noise); i++) {
        rng = rng * 1664525u + 1013904223u;
        noise[i] = (uint8_t)(rng >> 24);
    }
    int nclen = wm_proto_lz4_compress(noise, sizeof(noise), comp, sizeof(noise));
    assert_true(nclen < 0 || (size_t)nclen >= sizeof(noise));

    /* Invalid LZ4 arguments */
    assert_eq(wm_proto_lz4_compress(NULL, 16u, comp, 16u), -1);
    assert_eq(wm_proto_lz4_compress(noise, 0u, comp, 16u), -1);
    assert_eq(wm_proto_lz4_decompress(NULL, 16u, decomp, 16u), -1);
    assert_eq(wm_proto_lz4_decompress(comp, 0u, decomp, 16u), -1);

    free(decomp);
    free(comp);
    free(wire);
    free(big_payload);
}


static void test_shm_name_validation(void) {
    TEST_SUITE("wm_proto_validate_shm_name");
    assert_eq(wm_proto_validate_shm_name("wm_1234_1_1_0", 1234u), 0);
    assert_eq(wm_proto_validate_shm_name("wm_42_9_100_1", 42u), 0);

    /* Cross-PID spoof rejected */
    assert_eq(wm_proto_validate_shm_name("wm_9999_1_1_0", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_12340_1_1_0", 1234u), -1);

    /* Leading slash / path traversal / illegal chars / empty / peer_pid==0 */
    assert_eq(wm_proto_validate_shm_name("/wm_1234_1_1_0", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_1234_../etc", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_1234_1..2", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_1234_a/b", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_1234_a b", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name(".wm_1234_1", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_1234_", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("", 1234u), -1);
    assert_eq(wm_proto_validate_shm_name(NULL, 1234u), -1);
    assert_eq(wm_proto_validate_shm_name("wm_0_1_1_0", 0u), -1);

    /* Non-NUL-terminated within WM_SHM_NAME_MAX */
    char long_name[WM_SHM_NAME_MAX + 8];
    memset(long_name, 'a', sizeof(long_name));
    memcpy(long_name, "wm_1234_", 8);
    long_name[WM_SHM_NAME_MAX + 7] = '\0';
    assert_eq(wm_proto_validate_shm_name(long_name, 1234u), -1);
}

static void test_surface_dims_validation(void) {
    TEST_SUITE("wm_proto_validate_surface_dims");
    assert_eq(wm_proto_validate_surface_dims(640u, 480u, 640u * 4u,
                                             WM_FORMAT_XRGB8888, 640u * 480u * 4u), 0);
    assert_eq(wm_proto_validate_surface_dims(1u, 1u, 4u, WM_FORMAT_XRGB8888, 4u), 0);

    /* Zero / oversized dims */
    assert_eq(wm_proto_validate_surface_dims(0u, 480u, 4u, WM_FORMAT_XRGB8888, 4096u), -1);
    assert_eq(wm_proto_validate_surface_dims(640u, 0u, 640u * 4u, WM_FORMAT_XRGB8888, 4096u), -1);
    assert_eq(wm_proto_validate_surface_dims(WM_MAX_SURFACE_DIM + 1u, 1u,
                                             (WM_MAX_SURFACE_DIM + 1u) * 4u,
                                             WM_FORMAT_XRGB8888, 65536u), -1);

    /* Bad format, short stride, unaligned stride, short byte_size, >64MiB overflow */
    assert_eq(wm_proto_validate_surface_dims(64u, 64u, 256u, 99u, 64u * 256u), -1);
    assert_eq(wm_proto_validate_surface_dims(64u, 64u, 252u, WM_FORMAT_XRGB8888, 64u * 256u), -1);
    assert_eq(wm_proto_validate_surface_dims(64u, 64u, 258u, WM_FORMAT_XRGB8888, 64u * 260u), -1);
    assert_eq(wm_proto_validate_surface_dims(64u, 64u, 256u, WM_FORMAT_XRGB8888, 64u * 256u - 4u), -1);
    assert_eq(wm_proto_validate_surface_dims(8192u, 8192u, 8192u * 4u,
                                             WM_FORMAT_XRGB8888, WM_MAX_SHM_BYTES), -1);
    assert_eq(wm_proto_validate_surface_dims(100u, 100u, 400u,
                                             WM_FORMAT_XRGB8888, WM_MAX_SHM_BYTES + 4u), -1);
}
static void test_clipboard_abi_and_framing(void) {
    TEST_SUITE("wm_proto_clipboard");
    assert_eq(sizeof(wm_req_clipboard_set_t), 16u);
    assert_eq(sizeof(wm_req_clipboard_get_t), 8u);
    assert_eq(sizeof(wm_evt_clipboard_data_t), 16u);
    assert_eq(sizeof(wm_evt_clipboard_changed_t), 16u);
    assert_true(sizeof(wm_req_clipboard_set_t) + WM_CLIPBOARD_MAX_BYTES <= WM_MAX_PAYLOAD_BYTES);

    const char *msg = "hello os01 workbench";
    size_t mlen = strlen(msg);
    uint8_t payload[sizeof(wm_req_clipboard_set_t) + 64];
    wm_req_clipboard_set_t req = {
        .mime_type = WM_CLIP_MIME_TEXT_UTF8,
        .byte_len = (uint32_t)mlen,
        .serial = 42u,
        .reserved = 0u,
    };
    memcpy(payload, &req, sizeof(req));
    memcpy(payload + sizeof(req), msg, mlen);

    uint8_t wire[sizeof(wm_msg_hdr_t) + sizeof(payload)];
    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame(wire, sizeof(wire), WM_REQ_CLIPBOARD_SET, 0u,
                                    payload, (uint32_t)(sizeof(req) + mlen), &wlen), 0);

    wm_msg_hdr_t hdr;
    const uint8_t *out_p = NULL;
    size_t consumed = 0u;
    assert_eq(wm_proto_try_decode_frame(wire, wlen, &hdr, &out_p, &consumed), 1);
    assert_eq(consumed, wlen);
    assert_eq(hdr.type, WM_REQ_CLIPBOARD_SET);
    assert_eq(hdr.object_id, 0u);
    assert_eq(hdr.length, (uint32_t)(sizeof(req) + mlen));

    wm_req_clipboard_set_t dec;
    memcpy(&dec, out_p, sizeof(dec));
    assert_eq(dec.mime_type, WM_CLIP_MIME_TEXT_UTF8);
    assert_eq(dec.byte_len, (uint32_t)mlen);
    assert_eq(dec.serial, 42u);
    assert_eq(memcmp(out_p + sizeof(dec), msg, mlen), 0);
}

/* ══ Section 2: wm_client ══ */
#include <test_framework.h>
#include <wm/wm.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* ── Host Mock WM Server ─────────────────────────────────────────────── */

typedef struct mock_slot {
    uint32_t *pixels;
    size_t byte_size;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t gen;
    char shm_name[WM_SHM_NAME_MAX];
    bool attached;
} mock_slot_t;

typedef struct mock_wm_server {
    char sock_path[108];
    int listen_fd;
    int client_fd;
    pthread_t thread;
    pthread_mutex_t mu;
    volatile bool stop;
    bool running;

    uint32_t peer_pid;
    uint32_t surface_id;
    char last_title[WM_TITLE_MAX];
    uint32_t last_ack_serial;
    uint32_t last_grab_mask;
    uint32_t damage_count;
    uint32_t commit_count;
    uint32_t last_commit_buf_id;
    uint32_t last_commit_buf_gen;
    uint32_t last_commit_pixel0;
    uint32_t last_commit_pixel_end;
    bool hold_release;
    mock_slot_t slots[2];
} mock_wm_server_t;

static int mock_send_frame(int fd, uint16_t type, uint32_t obj_id,
                           const void *payload, uint32_t len) {
    uint8_t frame[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    size_t total = 0;
    if (wm_proto_encode_frame(frame, sizeof(frame), type, obj_id, payload, len, &total) != 0) {
        return -1;
    }
    size_t off = 0;
    while (off < total) {
        ssize_t n = send(fd, frame + off, total - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void mock_unmap_slot(mock_slot_t *s) {
    if (s->pixels && s->byte_size > 0u) {
        munmap(s->pixels, s->byte_size);
    }
    memset(s, 0, sizeof(*s));
}

static void mock_handle_frame(mock_wm_server_t *srv,
                              const wm_msg_hdr_t *hdr,
                              const uint8_t *payload) {
    pthread_mutex_lock(&srv->mu);
    int cfd = srv->client_fd;

    switch (hdr->type) {
    case WM_REQ_HELLO: {
        wm_evt_welcome_t w = {
            .server_version = WM_PROTO_VERSION,
            .capabilities = 0u,
            .screen_width = 1024u,
            .screen_height = 768u,
            .format = WM_FORMAT_XRGB8888,
            .scale_pct = 0u,
        };
        mock_send_frame(cfd, WM_EVT_WELCOME, 0u, &w, sizeof(w));
        break;
    }
    case WM_REQ_CREATE_SURFACE: {
        wm_req_create_surface_t req;
        memcpy(&req, payload, sizeof(req));
        srv->surface_id = req.surface_id;
        memcpy(srv->last_title, req.title, sizeof(srv->last_title));
        break;
    }
    case WM_REQ_SET_TITLE: {
        wm_req_set_title_t req;
        memcpy(&req, payload, sizeof(req));
        memcpy(srv->last_title, req.title, sizeof(srv->last_title));
        break;
    }
    case WM_REQ_ATTACH_SHM: {
        wm_req_attach_shm_t req;
        memcpy(&req, payload, sizeof(req));
        if (req.buffer_id >= 2u ||
            wm_proto_validate_shm_name(req.shm_name, srv->peer_pid) != 0 ||
            wm_proto_validate_surface_dims(req.width, req.height, req.stride,
                                           req.format, req.byte_size) != 0) {
            wm_evt_error_t err = { .code = WM_ERR_INVALID_ARG, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        char posix_name[WM_SHM_NAME_MAX + 2];
        snprintf(posix_name, sizeof(posix_name), "/%s", req.shm_name);
        int fd = shm_open(posix_name, O_RDONLY, 0);
        if (fd < 0) {
            wm_evt_error_t err = { .code = WM_ERR_SHM_FAILED, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        /* Server-side immediate shm_unlink contract (Spec §3.5). */
        shm_unlink(posix_name);

        struct stat st;
        if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
            (uint64_t)st.st_size < (uint64_t)req.byte_size) {
            close(fd);
            wm_evt_error_t err = { .code = WM_ERR_SHM_FAILED, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        void *addr = mmap(NULL, req.byte_size, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (addr == MAP_FAILED) {
            wm_evt_error_t err = { .code = WM_ERR_SHM_FAILED, .req_type = hdr->type };
            mock_send_frame(cfd, WM_EVT_ERROR, hdr->object_id, &err, sizeof(err));
            break;
        }
        mock_unmap_slot(&srv->slots[req.buffer_id]);
        srv->slots[req.buffer_id].pixels = (uint32_t *)addr;
        srv->slots[req.buffer_id].byte_size = req.byte_size;
        srv->slots[req.buffer_id].width = req.width;
        srv->slots[req.buffer_id].height = req.height;
        srv->slots[req.buffer_id].stride = req.stride;
        srv->slots[req.buffer_id].gen = req.buffer_gen;
        memcpy(srv->slots[req.buffer_id].shm_name, req.shm_name, WM_SHM_NAME_MAX);
        srv->slots[req.buffer_id].attached = true;
        break;
    }
    case WM_REQ_DAMAGE: {
        wm_req_damage_t req;
        memcpy(&req, payload, sizeof(req));
        srv->damage_count += req.count;
        break;
    }
    case WM_REQ_COMMIT: {
        wm_req_commit_t req;
        memcpy(&req, payload, sizeof(req));
        srv->commit_count++;
        srv->last_commit_buf_id = req.buffer_id;
        srv->last_commit_buf_gen = req.buffer_gen;
        if (req.buffer_id < 2u && srv->slots[req.buffer_id].attached &&
            srv->slots[req.buffer_id].gen == req.buffer_gen) {
            mock_slot_t *s = &srv->slots[req.buffer_id];
            srv->last_commit_pixel0 = s->pixels[0];
            srv->last_commit_pixel_end = s->pixels[(s->byte_size / 4u) - 1u];
        }
        if (!srv->hold_release) {
            wm_evt_buffer_release_t rel = {
                .buffer_id = req.buffer_id,
                .buffer_gen = req.buffer_gen,
            };
            mock_send_frame(cfd, WM_EVT_BUFFER_RELEASE, hdr->object_id, &rel, sizeof(rel));
        }
        break;
    }
    case WM_REQ_ACK_CONFIGURE: {
        wm_req_ack_configure_t req;
        memcpy(&req, payload, sizeof(req));
        srv->last_ack_serial = req.serial;
        break;
    }
    case WM_REQ_REQUEST_GRAB: {
        wm_req_grab_t req;
        memcpy(&req, payload, sizeof(req));
        srv->last_grab_mask = req.grab_mask;
        wm_evt_grab_state_t gs = { .grab_mask = req.grab_mask, .active = (req.grab_mask != 0u) ? 1u : 0u };
        mock_send_frame(cfd, WM_EVT_GRAB_STATE, hdr->object_id, &gs, sizeof(gs));
        break;
    }
    case WM_REQ_PING: {
        wm_req_ping_t req;
        memcpy(&req, payload, sizeof(req));
        wm_evt_pong_t pong = { .serial = req.serial, .reserved = 0u };
        mock_send_frame(cfd, WM_EVT_PONG, 0u, &pong, sizeof(pong));
        break;
    }
    case WM_REQ_DESTROY_SURFACE:
        mock_unmap_slot(&srv->slots[0]);
        mock_unmap_slot(&srv->slots[1]);
        break;
    default:
        break;
    }

    pthread_mutex_unlock(&srv->mu);
}

static void *mock_server_main(void *arg) {
    mock_wm_server_t *srv = (mock_wm_server_t *)arg;
    uint8_t rx[16384];
    size_t rx_len = 0;

    while (!srv->stop) {
        struct pollfd pfd;
        if (srv->client_fd < 0) {
            pfd.fd = srv->listen_fd;
            pfd.events = POLLIN;
            int rc = poll(&pfd, 1, 20);
            if (rc > 0 && (pfd.revents & POLLIN)) {
                int cfd = accept(srv->listen_fd, NULL, NULL);
                if (cfd >= 0) {
                    struct ucred cred;
                    socklen_t clen = sizeof(cred);
                    memset(&cred, 0, sizeof(cred));
                    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0) {
                        pthread_mutex_lock(&srv->mu);
                        srv->peer_pid = (uint32_t)cred.pid;
                        srv->client_fd = cfd;
                        pthread_mutex_unlock(&srv->mu);
                    } else {
                        close(cfd);
                    }
                    rx_len = 0;
                }
            }
            continue;
        }

        pfd.fd = srv->client_fd;
        pfd.events = POLLIN;
        int rc = poll(&pfd, 1, 20);
        if (rc <= 0) {
            continue;
        }
        if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = recv(srv->client_fd, rx + rx_len, sizeof(rx) - rx_len, MSG_DONTWAIT);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
                    continue;
                }
                pthread_mutex_lock(&srv->mu);
                if (srv->client_fd >= 0) {
                    close(srv->client_fd);
                    srv->client_fd = -1;
                }
                pthread_mutex_unlock(&srv->mu);
                continue;
            }
            rx_len += (size_t)n;

            size_t off = 0;
            while (off < rx_len) {
                wm_msg_hdr_t hdr;
                const uint8_t *payload = NULL;
                size_t consumed = 0;
                int drc = wm_proto_try_decode_frame(rx + off, rx_len - off,
                                                    &hdr, &payload, &consumed);
                if (drc <= 0) {
                    break;
                }
                mock_handle_frame(srv, &hdr, payload);
                off += consumed;
            }
            if (off > 0u) {
                memmove(rx, rx + off, rx_len - off);
                rx_len -= off;
            }
        }
    }
    return NULL;
}

static int mock_server_start(mock_wm_server_t *srv) {
    memset(srv, 0, sizeof(*srv));
    srv->listen_fd = -1;
    srv->client_fd = -1;
    pthread_mutex_init(&srv->mu, NULL);

    snprintf(srv->sock_path, sizeof(srv->sock_path), "/tmp/os01_wm_client_test_%d.sock",
             (int)getpid());
    unlink(srv->sock_path);

    srv->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv->listen_fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, srv->sock_path, sizeof(addr.sun_path) - 1u);
    if (bind(srv->listen_fd, (const struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(srv->listen_fd);
        return -1;
    }
    if (listen(srv->listen_fd, 4) < 0) {
        close(srv->listen_fd);
        unlink(srv->sock_path);
        return -1;
    }
    srv->running = true;
    if (pthread_create(&srv->thread, NULL, mock_server_main, srv) != 0) {
        close(srv->listen_fd);
        unlink(srv->sock_path);
        return -1;
    }
    return 0;
}

static void mock_server_stop(mock_wm_server_t *srv) {
    srv->stop = true;
    if (srv->running) {
        pthread_join(srv->thread, NULL);
        srv->running = false;
    }
    mock_unmap_slot(&srv->slots[0]);
    mock_unmap_slot(&srv->slots[1]);
    if (srv->client_fd >= 0) close(srv->client_fd);
    if (srv->listen_fd >= 0) close(srv->listen_fd);
    unlink(srv->sock_path);
    pthread_mutex_destroy(&srv->mu);
}

/* ── Client Callback Recorder ────────────────────────────────────────── */

typedef struct cb_log {
    int configure_calls;
    wm_evt_configure_t last_cfg;
    int key_calls;
    wm_evt_key_t last_key;
    int pointer_calls;
    wm_evt_pointer_t last_ptr;
    int focus_calls;
    uint32_t last_focused;
    int grab_calls;
    wm_evt_grab_state_t last_grab;
    int close_calls;
    int error_calls;
    wm_evt_error_t last_err;
    int disconnect_calls;
    int last_disconnect_err;
} cb_log_t;

static void cb_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->configure_calls++;
    log->last_cfg = *ev;
}
static void cb_key(wm_surface_t *s, const wm_evt_key_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->key_calls++;
    log->last_key = *ev;
}
static void cb_pointer(wm_surface_t *s, const wm_evt_pointer_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->pointer_calls++;
    log->last_ptr = *ev;
}
static void cb_focus(wm_surface_t *s, const wm_evt_focus_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->focus_calls++;
    log->last_focused = ev->focused;
}
static void cb_grab(wm_surface_t *s, const wm_evt_grab_state_t *ev, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->grab_calls++;
    log->last_grab = *ev;
}
static void cb_close(wm_surface_t *s, void *ud) {
    (void)s;
    cb_log_t *log = (cb_log_t *)ud;
    log->close_calls++;
}
static void cb_error(wm_client_t *c, uint32_t obj, const wm_evt_error_t *ev, void *ud) {
    (void)c; (void)obj;
    cb_log_t *log = (cb_log_t *)ud;
    log->error_calls++;
    log->last_err = *ev;
}
static void cb_disconnect(wm_client_t *c, int err, void *ud) {
    (void)c;
    cb_log_t *log = (cb_log_t *)ud;
    log->disconnect_calls++;
    log->last_disconnect_err = err;
}

static void test_wm_client_end_to_end(void) {
    printf("=== test_wm_client ===\n");

    mock_wm_server_t srv;
    assert_eq(mock_server_start(&srv), 0);

    cb_log_t log;
    memset(&log, 0, sizeof(log));
    wm_callbacks_t cbs = {
        .on_configure = cb_configure,
        .on_key = cb_key,
        .on_pointer = cb_pointer,
        .on_focus = cb_focus,
        .on_grab_state = cb_grab,
        .on_close = cb_close,
        .on_error = cb_error,
        .on_disconnect = cb_disconnect,
    };

    TEST_SUITE("handshake & screen info");
    wm_client_t *client = wm_connect(srv.sock_path, &cbs, &log);
    assert_not_null(client);
    assert_true(wm_client_is_connected(client));
    assert_true(wm_client_get_fd(client) >= 0);

    wm_screen_info_t info;
    assert_eq(wm_client_get_screen_info(client, &info), 0);
    assert_eq(info.width, 1024u);
    assert_eq(info.height, 768u);
    assert_eq(info.format, WM_FORMAT_XRGB8888);
    assert_eq(info.server_version, WM_PROTO_VERSION);
    assert_eq(srv.peer_pid, (uint32_t)getpid());

    TEST_SUITE("surface create, server-side shm_unlink & pixel commit");
    wm_surface_t *surf = wm_surface_create(client, 64u, 48u,
                                           WM_SURFACE_FLAG_RESIZABLE | WM_SURFACE_FLAG_DECORATED,
                                           "Hello WM");
    assert_not_null(surf);
    assert_eq(wm_surface_get_width(surf), 64u);
    assert_eq(wm_surface_get_height(surf), 48u);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    /* Verify server attached both slots and unlinked shm immediately (re-open -> ENOENT). */
    pthread_mutex_lock(&srv.mu);
    assert_true(srv.slots[0].attached);
    assert_true(srv.slots[1].attached);
    assert_true(strcmp(srv.last_title, "Hello WM") == 0);
    char check_name0[WM_SHM_NAME_MAX + 2];
    char check_name1[WM_SHM_NAME_MAX + 2];
    snprintf(check_name0, sizeof(check_name0), "/%s", srv.slots[0].shm_name);
    snprintf(check_name1, sizeof(check_name1), "/%s", srv.slots[1].shm_name);
    uint32_t old_gen0 = srv.slots[0].gen;
    pthread_mutex_unlock(&srv.mu);

    errno = 0;
    assert_eq(shm_open(check_name0, O_RDONLY, 0), -1);
    assert_eq(errno, ENOENT);
    errno = 0;
    assert_eq(shm_open(check_name1, O_RDONLY, 0), -1);
    assert_eq(errno, ENOENT);

    wm_buffer_t buf0;
    assert_eq(wm_surface_acquire_buffer(surf, &buf0), 0);
    assert_eq(buf0.width, 64u);
    assert_eq(buf0.height, 48u);
    assert_eq(buf0.stride, 64u * 4u);
    buf0.pixels[0] = 0x00112233u;
    buf0.pixels[(64u * 48u) - 1u] = 0x00AABBCCu;

    wm_rect_t dmg = { 0u, 0u, 64u, 48u };
    assert_eq(wm_surface_damage(surf, &dmg, 1u), 0);
    assert_eq(wm_surface_commit(surf, &buf0), 0);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    pthread_mutex_lock(&srv.mu);
    assert_eq(srv.commit_count, 1u);
    assert_eq(srv.damage_count, 1u);
    assert_eq(srv.last_commit_pixel0, 0x00112233u);
    assert_eq(srv.last_commit_pixel_end, 0x00AABBCCu);
    pthread_mutex_unlock(&srv.mu);

    TEST_SUITE("double-buffer EAGAIN backpressure & release recovery");
    pthread_mutex_lock(&srv.mu);
    srv.hold_release = true;
    pthread_mutex_unlock(&srv.mu);

    wm_buffer_t b1, b2, b3;
    assert_eq(wm_surface_acquire_buffer(surf, &b1), 0);
    assert_eq(wm_surface_commit(surf, &b1), 0);
    assert_eq(wm_surface_acquire_buffer(surf, &b2), 0);
    assert_eq(wm_surface_commit(surf, &b2), 0);
    assert_true(b1.buffer_id != b2.buffer_id);

    errno = 0;
    assert_eq(wm_surface_acquire_buffer(surf, &b3), -1);
    assert_eq(errno, EAGAIN);

    /* Server releases b1 -> client recovers. */
    pthread_mutex_lock(&srv.mu);
    wm_evt_buffer_release_t rel1 = { .buffer_id = b1.buffer_id, .buffer_gen = b1.buffer_gen };
    mock_send_frame(srv.client_fd, WM_EVT_BUFFER_RELEASE, wm_surface_get_id(surf), &rel1, sizeof(rel1));
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    assert_eq(wm_surface_acquire_buffer(surf, &b3), 0);
    assert_eq(b3.buffer_id, b1.buffer_id);

    TEST_SUITE("configure -> resize -> ack_configure & stale buffer_gen ABA protection");
    pthread_mutex_lock(&srv.mu);
    wm_evt_configure_t cfg = {
        .serial = 77u, .width = 128u, .height = 96u, .state_flags = WM_STATE_ACTIVATED
    };
    mock_send_frame(srv.client_fd, WM_EVT_CONFIGURE, wm_surface_get_id(surf), &cfg, sizeof(cfg));
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_eq(log.configure_calls, 1);
    assert_eq(log.last_cfg.serial, 77u);
    assert_eq(log.last_cfg.width, 128u);
    assert_eq(log.last_cfg.height, 96u);

    assert_eq(wm_surface_resize(surf, 128u, 96u), 0);
    assert_eq(wm_surface_get_width(surf), 128u);
    assert_eq(wm_surface_get_height(surf), 96u);
    assert_eq(wm_surface_ack_configure(surf, 77u), 0);
    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_eq(srv.last_ack_serial, 77u);

    /* Occupy both resized slots (hold_release is still true). */
    wm_buffer_t nb0, nb1, nb_fail;
    assert_eq(wm_surface_acquire_buffer(surf, &nb0), 0);
    assert_eq(wm_surface_commit(surf, &nb0), 0);
    assert_eq(wm_surface_acquire_buffer(surf, &nb1), 0);
    assert_eq(wm_surface_commit(surf, &nb1), 0);

    /* Inject stale release with old_gen0 for slot 0 -> MUST be ignored! */
    pthread_mutex_lock(&srv.mu);
    wm_evt_buffer_release_t stale_rel = { .buffer_id = 0u, .buffer_gen = old_gen0 };
    mock_send_frame(srv.client_fd, WM_EVT_BUFFER_RELEASE, wm_surface_get_id(surf),
                    &stale_rel, sizeof(stale_rel));
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);

    errno = 0;
    assert_eq(wm_surface_acquire_buffer(surf, &nb_fail), -1);
    assert_eq(errno, EAGAIN);

    /* Now release with the current gen -> succeeds. */
    pthread_mutex_lock(&srv.mu);
    wm_evt_buffer_release_t cur_rel = { .buffer_id = nb0.buffer_id, .buffer_gen = nb0.buffer_gen };
    mock_send_frame(srv.client_fd, WM_EVT_BUFFER_RELEASE, wm_surface_get_id(surf),
                    &cur_rel, sizeof(cur_rel));
    srv.hold_release = false;
    pthread_mutex_unlock(&srv.mu);
    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_eq(wm_surface_acquire_buffer(surf, &nb_fail), 0);

    TEST_SUITE("input, focus, grab_state, close callbacks & server disconnect");
    assert_eq(wm_surface_set_title(surf, "Updated Title"), 0);
    assert_eq(wm_surface_request_grab(surf, WM_GRAB_POINTER, 0u), 0);

    pthread_mutex_lock(&srv.mu);
    wm_evt_key_t kev = { .physical_key = 30u, .modifiers = 1u, .codepoint = 'A', .action = WM_KEY_DOWN };
    wm_evt_pointer_t pev = { .x = 50, .y = 40, .kind = WM_POINTER_BUTTON, .buttons = 1u, .changed_buttons = 1u };
    wm_evt_focus_t fev = { .focused = 1u };
    mock_send_frame(srv.client_fd, WM_EVT_KEY, wm_surface_get_id(surf), &kev, sizeof(kev));
    mock_send_frame(srv.client_fd, WM_EVT_POINTER, wm_surface_get_id(surf), &pev, sizeof(pev));
    mock_send_frame(srv.client_fd, WM_EVT_FOCUS, wm_surface_get_id(surf), &fev, sizeof(fev));
    mock_send_frame(srv.client_fd, WM_EVT_CLOSE, wm_surface_get_id(surf), NULL, 0u);
    pthread_mutex_unlock(&srv.mu);

    assert_eq(wm_client_roundtrip(client, 1000), 0);
    assert_true(strcmp(srv.last_title, "Updated Title") == 0);
    assert_eq(log.grab_calls, 1);
    assert_eq(log.last_grab.grab_mask, WM_GRAB_POINTER);
    assert_eq(log.last_grab.active, 1u);
    assert_eq(log.key_calls, 1);
    assert_eq(log.last_key.codepoint, (uint32_t)'A');
    assert_eq(log.pointer_calls, 1);
    assert_eq(log.last_ptr.x, 50);
    assert_eq(log.last_ptr.y, 40);
    assert_eq(log.focus_calls, 1);
    assert_eq(log.last_focused, 1u);
    assert_eq(log.close_calls, 1);

    /* Server abruptly closes connection -> client detects EPIPE disconnect. */
    pthread_mutex_lock(&srv.mu);
    if (srv.client_fd >= 0) {
        close(srv.client_fd);
        srv.client_fd = -1;
    }
    pthread_mutex_unlock(&srv.mu);

    /* Wait for POLLIN/POLLHUP on client fd and dispatch. */
    struct pollfd cpfd = { .fd = wm_client_get_fd(client), .events = POLLIN };
    assert_true(poll(&cpfd, 1, 1000) > 0);
    errno = 0;
    assert_eq(wm_client_dispatch(client), -1);
    assert_eq(errno, EPIPE);
    assert_false(wm_client_is_connected(client));
    assert_eq(log.disconnect_calls, 1);

    wm_surface_destroy(surf);
    wm_disconnect(client);
    mock_server_stop(&srv);
}


/* ══ Section 3: wm_compositor ══ */
#include <test_framework.h>

#include <wm/wm.h>
#include <wm/wm_proto.h>
#include "wm_rect.h"
#include "wm_scene.h"
#include "wm_server.h"
#include "wm_wallpaper.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* ── 1. wm_rect Tests ─────────────────────────────────────────────────────── */

static int64_t rect_area(wm_irect_t r)
{
    if (!wm_irect_valid(r)) {
        return 0;
    }
    return (int64_t)r.w * (int64_t)r.h;
}

static void test_wm_rect_subtract_and_occlude(void)
{
    TEST_SUITE("wm_rect subtract, merge, and occlusion");

    /* Disjoint */
    wm_irect_t a = { 10, 10, 100, 80 };
    wm_irect_t b = { 200, 200, 50, 50 };
    wm_irect_t out[4];
    size_t n = wm_irect_subtract(a, b, out);
    assert_eq(n, 1u);
    assert_eq(rect_area(out[0]), rect_area(a));

    /* Fully covered */
    wm_irect_t cover = { 0, 0, 300, 300 };
    n = wm_irect_subtract(a, cover, out);
    assert_eq(n, 0u);

    /* 4-way split (hole in the middle) */
    wm_irect_t hole = { 30, 30, 40, 30 };
    n = wm_irect_subtract(a, hole, out);
    assert_eq(n, 4u);
    int64_t total_area = 0;
    for (size_t i = 0; i < n; ++i) {
        total_area += rect_area(out[i]);
        for (size_t j = i + 1; j < n; ++j) {
            wm_irect_t inter;
            assert_false(wm_irect_intersect(out[i], out[j], &inter));
        }
    }
    assert_eq(total_area, rect_area(a) - rect_area(hole));

    /* Multi-layer occlusion */
    wm_irect_t in_rects[1] = { { 0, 0, 200, 200 } };
    wm_irect_t occs[2] = { { 0, 0, 100, 200 }, { 100, 0, 100, 200 } };
    wm_irect_t vis[16];
    size_t vis_n = wm_occlude_rects(in_rects, 1, occs, 2, vis, 16);
    assert_eq(vis_n, 0u);

    /* Exceeding WM_OCCLUDE_WORK_MAX / output cap folds to bounding box */
    wm_irect_t many_in[2] = { { 0, 0, 400, 400 }, { 10, 10, 300, 300 } };
    wm_irect_t many_occ[70];
    for (int i = 0; i < 70; ++i) {
        many_occ[i] = (wm_irect_t){ i * 5 + 1, i * 5 + 1, 2, 2 };
    }
    wm_irect_t folded[8];
    vis_n = wm_occlude_rects(many_in, 2, many_occ, 70, folded, 4);
    assert_true(vis_n >= 1u && vis_n <= 4u);
}

/* ── 2. wm_scene Tests ────────────────────────────────────────────────────── */

typedef struct {
    int configure_calls;
    wm_evt_configure_t last_cfg;
    int key_calls;
    wm_evt_key_t last_key;
    int pointer_calls;
    wm_evt_pointer_t last_ptr;
    int focus_calls;
    wm_win_handle_t focus_wins[16];
    uint32_t focus_vals[16];
    int grab_calls;
    wm_evt_grab_state_t last_grab;
    int close_calls;
    wm_win_handle_t last_close_win;
} scene_rec_t;

static void rec_configure(void *ctx, const wm_window_t *win, const wm_evt_configure_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->configure_calls++;
    r->last_cfg = *evt;
}

static void rec_key(void *ctx, const wm_window_t *win, const wm_evt_key_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->key_calls++;
    r->last_key = *evt;
}

static void rec_pointer(void *ctx, const wm_window_t *win, const wm_evt_pointer_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->pointer_calls++;
    r->last_ptr = *evt;
}

static void rec_focus(void *ctx, const wm_window_t *win, const wm_evt_focus_t *evt)
{
    scene_rec_t *r = (scene_rec_t *)ctx;
    if (r->focus_calls < 16) {
        r->focus_wins[r->focus_calls] = win->handle;
        r->focus_vals[r->focus_calls] = evt->focused;
    }
    r->focus_calls++;
}

static void rec_grab(void *ctx, const wm_window_t *win, const wm_evt_grab_state_t *evt)
{
    (void)win;
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->grab_calls++;
    r->last_grab = *evt;
}

static void rec_close(void *ctx, const wm_window_t *win)
{
    scene_rec_t *r = (scene_rec_t *)ctx;
    r->close_calls++;
    r->last_close_win = win->handle;
}

static void test_wm_scene_layout_ssd_and_interactions(void)
{
    TEST_SUITE("wm_scene cascade, Z-order, SSD hit-test, move/close/resize");

    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
        .on_window_destroy = NULL,
    };

    wm_scene_t sc;
    wm_scene_init(&sc, 1024, 768, &ops, &rec);

    wm_window_t *w1 = wm_scene_create_window(&sc, 0, 1, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "Win1");
    wm_window_t *w2 = wm_scene_create_window(&sc, 1, 1, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "");
    assert_not_null(w1);
    assert_not_null(w2);
    assert_eq(w1->frame_x, 40);
    assert_eq(w1->frame_y, 40);
    assert_eq(w2->frame_x, 68);
    assert_eq(w2->frame_y, 64);

    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);
    assert_eq(sc.z_count, 2u);
    assert_eq(sc.z_order[1], w2->handle);
    assert_eq(sc.focused_win, w2->handle);

    /* Raise w1 to top */
    wm_scene_raise(&sc, w1->handle);
    assert_eq(sc.z_order[1], w1->handle);

    /* Hit test SSD zones on w1 */
    wm_win_handle_t hit_w = 0;
    wm_irect_t cr = wm_window_content_rect(w1);
    wm_irect_t tr = wm_window_titlebar_rect(w1);
    wm_irect_t cbr = wm_window_close_btn_rect(w1);
    wm_irect_t rgr = wm_window_resize_grip_rect(w1);

    assert_eq(wm_scene_hit_test(&sc, cr.x + 10, cr.y + 10, &hit_w), WM_HIT_CLIENT);
    assert_eq(hit_w, w1->handle);
    assert_eq(wm_scene_hit_test(&sc, tr.x + 10, tr.y + 10, &hit_w), WM_HIT_TITLEBAR);
    assert_eq(wm_scene_hit_test(&sc, cbr.x + 2, cbr.y + 2, &hit_w), WM_HIT_CLOSE_BTN);
    assert_eq(wm_scene_hit_test(&sc, rgr.x + rgr.w - 2, rgr.y + rgr.h - 2, &hit_w), WM_HIT_RESIZE_BR);
    assert_eq(wm_scene_hit_test(&sc, 5, 5, &hit_w), WM_HIT_NONE);

    /* Titlebar drag move + screen-edge clamping */
    int32_t orig_x = w1->frame_x;
    int32_t orig_y = w1->frame_y;
    wm_scene_handle_pointer(&sc, tr.x + 10, tr.y + 10, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, tr.x + 60, tr.y + 50, 1u, 0, 0);
    assert_eq(w1->frame_x, orig_x + 50);
    assert_eq(w1->frame_y, orig_y + 40);
    /* Clamp near bottom-right edge */
    wm_scene_handle_pointer(&sc, 2000, 2000, 1u, 0, 0);
    assert_true(w1->frame_x <= sc.screen_w - WM_TITLE_KEEP_VISIBLE);
    assert_true(w1->frame_y <= sc.screen_h - WM_SSD_TITLE_H);
    wm_scene_handle_pointer(&sc, 500, 500, 0, 1u, 0);

    /* Close button: press, move out, release -> NO close event */
    cbr = wm_window_close_btn_rect(w1);
    wm_scene_handle_pointer(&sc, cbr.x + 2, cbr.y + 2, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, 10, 10, 0, 1u, 0);
    assert_eq(rec.close_calls, 0);

    /* Close button: press & release inside -> emits WM_EVT_CLOSE */
    wm_scene_handle_pointer(&sc, cbr.x + 2, cbr.y + 2, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, cbr.x + 2, cbr.y + 2, 0, 1u, 0);
    assert_eq(rec.close_calls, 1);
    assert_eq(rec.last_close_win, w1->handle);

    /* Resize drag: emits CONFIGURE(RESIZING|ACTIVATED), keeps old content_w/h until commit */
    rgr = wm_window_resize_grip_rect(w1);
    int cfg_before = rec.configure_calls;
    wm_scene_handle_pointer(&sc, rgr.x + 4, rgr.y + 4, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, rgr.x + 44, rgr.y + 34, 1u, 0, 0);
    assert_true(rec.configure_calls > cfg_before);
    assert_true((rec.last_cfg.state_flags & WM_STATE_RESIZING) != 0);
    assert_eq(w1->content_w, 300u);
    assert_eq(w1->content_h, 200u);

    /* Release clears RESIZING */
    wm_scene_handle_pointer(&sc, rgr.x + 44, rgr.y + 34, 0, 1u, 0);
    assert_true((rec.last_cfg.state_flags & WM_STATE_RESIZING) == 0);

    /* Apply commit updates geometry atomically */
    wm_scene_apply_commit_size(&sc, w1->handle, 340, 230);
    assert_eq(w1->content_w, 340u);
    assert_eq(w1->content_h, 230u);
}

static void test_wm_scene_focus_pointer_and_grab(void)
{
    TEST_SUITE("wm_scene focus pairs, pointer routing, and grab lifecycle");

    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
        .on_window_destroy = NULL,
    };

    wm_scene_t sc;
    wm_scene_init(&sc, 1024, 768, &ops, &rec);

    wm_window_t *w1 = wm_scene_create_window(&sc, 0, 1, 200, 150, WM_SURFACE_FLAG_DECORATED, "A");
    wm_window_t *w2 = wm_scene_create_window(&sc, 1, 1, 200, 150, WM_SURFACE_FLAG_DECORATED, "B");
    wm_scene_mark_mapped(&sc, w1->handle);
    wm_scene_mark_mapped(&sc, w2->handle);

    /* Focus transition w2 -> w1 emits paired FOCUS(0) then FOCUS(1) */
    rec.focus_calls = 0;
    wm_scene_set_focus(&sc, w1->handle);
    assert_eq(rec.focus_calls, 2);
    assert_eq(rec.focus_wins[0], w2->handle);
    assert_eq(rec.focus_vals[0], 0u);
    assert_eq(rec.focus_wins[1], w1->handle);
    assert_eq(rec.focus_vals[1], 1u);

    /* Grab authorization: focused w1 succeeds, unfocused w2 denied with (0, 0) */
    assert_eq(wm_scene_request_grab(&sc, w2->handle, WM_GRAB_POINTER | WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(rec.last_grab.grab_mask, 0u);
    assert_eq(rec.last_grab.active, 0u);

    assert_eq(wm_scene_request_grab(&sc, w1->handle, WM_GRAB_POINTER | WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(rec.last_grab.grab_mask, (WM_GRAB_POINTER | WM_GRAB_KEYBOARD));
    assert_eq(rec.last_grab.active, 1u);

    /* Pointer routes to grabbed w1 even outside its rect */
    rec.pointer_calls = 0;
    wm_scene_handle_pointer(&sc, 900, 700, 0, 0, 1);
    assert_true(rec.pointer_calls >= 1);
    assert_eq(rec.last_ptr.kind, WM_POINTER_WHEEL);

    /* Ctrl+Alt+Esc safety escape releases all grabs */
    wm_scene_release_all_grabs(&sc);
    assert_eq(sc.pointer_grab_win, 0u);
    assert_eq(sc.keyboard_grab_win, 0u);
    assert_eq(rec.last_grab.active, 0u);
}

/* ── 3. wm_server AF_UNIX + SHM Integration Tests ─────────────────────────── */

typedef struct {
    wm_server_t *srv;
    volatile bool stop;
} srv_thread_t;

static void *srv_loop(void *arg)
{
    srv_thread_t *st = (srv_thread_t *)arg;
    while (!st->stop) {
        wm_server_accept_pending(st->srv);
        struct pollfd pfds[WM_MAX_CLIENTS + 1];
        int map[WM_MAX_CLIENTS + 1];
        nfds_t nfds = 0;
        pfds[nfds].fd = st->srv->listen_fd;
        pfds[nfds].events = POLLIN;
        map[nfds] = -1;
        nfds++;
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (!st->srv->clients[i].in_use) continue;
            pfds[nfds].fd = st->srv->clients[i].fd;
            pfds[nfds].events = POLLIN | (st->srv->clients[i].tx_len > 0 ? POLLOUT : 0);
            map[nfds] = (int)i;
            nfds++;
        }
        int r = poll(pfds, nfds, 10);
        if (r > 0) {
            if (pfds[0].revents & POLLIN) {
                wm_server_accept_pending(st->srv);
            }
            for (nfds_t k = 1; k < nfds; ++k) {
                int idx = map[k];
                if (idx < 0 || !st->srv->clients[idx].in_use) continue;
                if (pfds[k].revents & (POLLIN | POLLERR | POLLHUP)) {
                    wm_server_handle_client_read(st->srv, (uint32_t)idx);
                }
                if (st->srv->clients[idx].in_use && (pfds[k].revents & POLLOUT)) {
                    wm_server_flush_client(st->srv, (uint32_t)idx);
                }
            }
        }
        wm_server_drain_releases(st->srv);
        wm_server_flush_all(st->srv);
    }
    return NULL;
}

typedef struct {
    int configure_count;
    int focus_count;
    int close_count;
    int error_count;
} cli_rec_t;

static void cli_on_configure(wm_surface_t *s, const wm_evt_configure_t *ev, void *ud)
{
    cli_rec_t *r = (cli_rec_t *)ud;
    r->configure_count++;
    wm_surface_ack_configure(s, ev->serial);
}

static void cli_on_focus(wm_surface_t *s, const wm_evt_focus_t *ev, void *ud)
{
    (void)s; (void)ev;
    cli_rec_t *r = (cli_rec_t *)ud;
    r->focus_count++;
}

static void cli_on_close(wm_surface_t *s, void *ud)
{
    (void)s;
    cli_rec_t *r = (cli_rec_t *)ud;
    r->close_count++;
}

static void cli_on_error(wm_client_t *c, uint32_t obj, const wm_evt_error_t *ev, void *ud)
{
    (void)c; (void)obj; (void)ev;
    cli_rec_t *r = (cli_rec_t *)ud;
    r->error_count++;
}

static void test_wm_server_af_unix_and_shm(void)
{
    TEST_SUITE("wm_server AF_UNIX + SHM lifecycle, double-commit, occlusion, reclaim");

    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_wm_comp_%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t srv;
    wm_server_init(&srv, 1024, 768);
    assert_eq(wm_server_listen(&srv, sock_path), 0);

    srv_thread_t st = { .srv = &srv, .stop = false };
    pthread_t th;
    assert_eq(pthread_create(&th, NULL, srv_loop, &st), 0);

    cli_rec_t rec1;
    memset(&rec1, 0, sizeof(rec1));
    wm_callbacks_t cbs = {
        .on_configure = cli_on_configure,
        .on_focus = cli_on_focus,
        .on_close = cli_on_close,
        .on_error = cli_on_error,
    };

    wm_client_t *c1 = wm_connect(sock_path, &cbs, &rec1);
    assert_not_null(c1);
    wm_screen_info_t info;
    assert_eq(wm_client_get_screen_info(c1, &info), 0);
    assert_eq(info.width, 1024u);
    assert_eq(info.height, 768u);

    wm_surface_t *s1 = wm_surface_create(c1, 200, 150, WM_SURFACE_FLAG_DECORATED, "Client1");
    assert_not_null(s1);
    wm_client_roundtrip(c1, 200);

    /* Double-buffer commit + alternating release + same-tick double commit */
    wm_buffer_t b1, b2;
    assert_eq(wm_surface_acquire_buffer(s1, &b1), 0);
    b1.pixels[0] = 0x00112233u;
    assert_eq(wm_surface_commit(s1, &b1), 0); /* commit without explicit damage */
    wm_client_roundtrip(c1, 200);
    assert_true(rec1.focus_count >= 1);

    assert_eq(wm_surface_acquire_buffer(s1, &b2), 0);
    wm_rect_t dmg = { 0, 0, 50, 50 };
    assert_eq(wm_surface_damage(s1, &dmg, 1), 0);
    assert_eq(wm_surface_commit(s1, &b2), 0);
    wm_client_roundtrip(c1, 200);

    /* b1 must be released so we can acquire again */
    wm_buffer_t b3;
    assert_eq(wm_surface_acquire_buffer(s1, &b3), 0);
    assert_eq(wm_surface_commit(s1, &b3), 0);
    wm_client_roundtrip(c1, 200);

    /* Repeated uncommitted resize must not leak pending_slots */
    assert_eq(wm_surface_resize(s1, 240, 180), 0);
    assert_eq(wm_surface_resize(s1, 260, 190), 0);
    wm_client_roundtrip(c1, 200);

    /* Second client occluding s1; s1 still receives BUFFER_RELEASE */
    cli_rec_t rec2;
    memset(&rec2, 0, sizeof(rec2));
    wm_client_t *c2 = wm_connect(sock_path, &cbs, &rec2);
    assert_not_null(c2);
    wm_surface_t *s2 = wm_surface_create(c2, 600, 500, WM_SURFACE_FLAG_DECORATED, "Occluder");
    assert_not_null(s2);
    wm_buffer_t bc2;
    assert_eq(wm_surface_acquire_buffer(s2, &bc2), 0);
    assert_eq(wm_surface_commit(s2, &bc2), 0);
    wm_client_roundtrip(c2, 200);

    assert_eq(wm_server_mapped_window_count(&srv), 2u);

    /* Abrupt close on c2 reclaims its window atomically */
    int fd2 = wm_client_get_fd(c2);
    assert_true(fd2 >= 0);
    wm_disconnect(c2);
    for (int i = 0; i < 30; ++i) {
        if (wm_server_mapped_window_count(&srv) == 1u) {
            break;
        }
        usleep(10000);
    }
    assert_eq(wm_server_mapped_window_count(&srv), 1u);

    wm_surface_destroy(s1);
    wm_disconnect(c1);

    st.stop = true;
    pthread_join(th, NULL);
    wm_server_shutdown(&srv);
    unlink(sock_path);
}


static int send_raw_frame_opt_fd(int fd, uint16_t type, uint32_t obj_id,
                                 const void *payload, uint32_t len, int attach_fd)
{
    uint8_t buf[256];
    size_t out_len = 0;
    if (wm_proto_encode_frame(buf, sizeof(buf), type, obj_id, payload, len, &out_len) != 0)
        return -1;
    struct iovec iov = { .iov_base = buf, .iov_len = out_len };
    union {
        char buf[CMSG_SPACE(sizeof(int))];
        struct cmsghdr align;
    } cbuf;
    memset(&cbuf, 0, sizeof(cbuf));
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    if (attach_fd >= 0) {
        msg.msg_control = cbuf.buf;
        msg.msg_controllen = sizeof(cbuf.buf);
        struct cmsghdr *cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(cm), &attach_fd, sizeof(int));
    }
    ssize_t n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    return (n == (ssize_t)out_len) ? 0 : -1;
}

static void test_wm_server_shm_fd_security_and_caps(void)
{
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_wm_shmfd_%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t srv;
    wm_server_init(&srv, 800, 600);
    assert_eq(wm_server_listen(&srv, sock_path), 0);

    srv_thread_t st = { .srv = &srv, .stop = false };
    pthread_t th;
    assert_eq(pthread_create(&th, NULL, srv_loop, &st), 0);

    /* 1. Verify WM_CAP_SHM_FD is advertised in WELCOME */
    cli_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_callbacks_t cbs = { .on_error = cli_on_error };
    wm_client_t *c = wm_connect(sock_path, &cbs, &rec);
    assert_not_null(c);
    wm_screen_info_t info;
    assert_eq(wm_client_get_screen_info(c, &info), 0);
    assert_true((info.capabilities & WM_CAP_SHM_FD) != 0u);

    wm_surface_t *s = wm_surface_create(c, 64, 64, WM_SURFACE_FLAG_DECORATED, "Sec");
    assert_not_null(s);
    assert_eq(wm_client_roundtrip(c, 200), 0);
    assert_eq(rec.error_count, 0);

    /* 2. Unsealed memfd (missing F_SEAL_SHRINK) -> WM_ERR_SHM_FAILED */
    int unsealed = memfd_create("unsealed", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(unsealed >= 0);
    assert_eq(ftruncate(unsealed, 64 * 64 * 4), 0);
    wm_req_attach_shm_t req;
    memset(&req, 0, sizeof(req));
    req.buffer_id = 0;
    req.buffer_gen = 99;
    req.width = 64;
    req.height = 64;
    req.stride = 64 * 4;
    req.format = WM_FORMAT_XRGB8888;
    req.byte_size = 64 * 64 * 4;
    assert_eq(send_raw_frame_opt_fd(wm_client_get_fd(c), WM_REQ_ATTACH_SHM_FD,
                                    wm_surface_get_id(s), &req, sizeof(req), unsealed), 0);
    close(unsealed);
    assert_eq(wm_client_roundtrip(c, 200), 0);
    assert_true(rec.error_count >= 1);

    /* 3. ATTACH_SHM_FD without attached fd -> protocol error + drop */
    assert_eq(send_raw_frame_opt_fd(wm_client_get_fd(c), WM_REQ_ATTACH_SHM_FD,
                                    wm_surface_get_id(s), &req, sizeof(req), -1), 0);
    for (int i = 0; i < 30 && wm_server_client_count(&srv) > 0u; ++i) {
        usleep(10000);
    }
    assert_eq(wm_server_client_count(&srv), 0u);
    wm_surface_destroy(s);
    wm_disconnect(c);

    /* 4. Stray fd attached to WM_REQ_PING -> protocol error + drop */
    wm_client_t *c2 = wm_connect(sock_path, &cbs, &rec);
    assert_not_null(c2);
    int stray = memfd_create("stray", MFD_CLOEXEC);
    assert_true(stray >= 0);
    wm_req_ping_t ping = { .serial = 77, .reserved = 0 };
    assert_eq(send_raw_frame_opt_fd(wm_client_get_fd(c2), WM_REQ_PING, 0,
                                    &ping, sizeof(ping), stray), 0);
    close(stray);
    for (int i = 0; i < 30 && wm_server_client_count(&srv) > 0u; ++i) {
        usleep(10000);
    }
    assert_eq(wm_server_client_count(&srv), 0u);
    wm_disconnect(c2);

    st.stop = true;
    pthread_join(th, NULL);
    wm_server_shutdown(&srv);
    unlink(sock_path);
}

static void test_wm_scene_background_layer(void)
{
    wm_scene_t sc;
    wm_scene_init(&sc, 1440, 900, NULL, NULL);

    wm_window_t *norm = wm_scene_create_window(&sc, 0, 1, 400, 300,
                                               WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                               "Normal");
    assert_not_null(norm);
    wm_scene_mark_mapped(&sc, norm->handle);

    /* Background surface created AFTER a normal window must still sit at z_order[0]
     * at (0, 0) borderless, and must not steal focus or raise above norm. */
    wm_window_t *bg = wm_scene_create_window(&sc, 1, 1, 1440, 900,
                                             WM_SURFACE_FLAG_BACKGROUND,
                                             "Desktop");
    assert_not_null(bg);
    assert_eq(bg->frame_x, 0);
    assert_eq(bg->frame_y, 0);
    wm_irect_t fr = wm_window_frame_rect(bg);
    assert_eq(fr.x, 0);
    assert_eq(fr.y, 0);
    assert_eq(fr.w, 1440);
    assert_eq(fr.h, 900);
    wm_scene_mark_mapped(&sc, bg->handle);

    assert_eq(sc.z_count, 2u);
    assert_eq(sc.z_order[0], bg->handle);
    assert_eq(sc.z_order[1], norm->handle);
    assert_eq(sc.focused_win, norm->handle);

    /* Raising or clicking background keeps it below norm in Z-order. */
    wm_scene_raise(&sc, bg->handle);
    assert_eq(sc.z_order[0], bg->handle);
    assert_eq(sc.z_order[1], norm->handle);
    wm_scene_handle_pointer(&sc, 10, 10, 1u, 1u, 0);
    assert_eq(sc.focused_win, bg->handle);
    assert_eq(sc.z_order[0], bg->handle);
    assert_eq(sc.z_order[1], norm->handle);
}

static void test_wm_rect_finalize_disjoint(void)
{
    /* Diagonal drag: old_fr and new_fr overlap heavily -> coalesced into 1 union rect */
    wm_irect_t drag[8] = {
        {100, 100, 400, 300},
        {110, 108, 400, 300},
    };
    size_t n = 2;
    wm_rect_list_finalize_disjoint(drag, &n, 8);
    assert_eq(n, 1u);
    assert_eq(drag[0].x, 100);
    assert_eq(drag[0].y, 100);
    assert_eq(drag[0].w, 410);
    assert_eq(drag[0].h, 308);

    /* Cross-shaped overlap where union area > sum of areas -> split disjoint & Y-sorted */
    wm_irect_t cross[16] = {
        {100, 0, 20, 200},
        {0, 90, 220, 20},
    };
    n = 2;
    wm_rect_list_finalize_disjoint(cross, &n, 16);
    assert_true(n >= 3u);
    for (size_t i = 0; i < n; ++i) {
        if (i > 0u) {
            assert_true(cross[i - 1u].y < cross[i].y ||
                        (cross[i - 1u].y == cross[i].y && cross[i - 1u].x <= cross[i].x));
        }
        for (size_t j = i + 1u; j < n; ++j) {
            assert_false(wm_irect_intersect(cross[i], cross[j], NULL));
        }
    }
}


/* ── Wallpaper Decoder & Scaler Tests ─────────────────────────────────────── */

static void test_wm_wallpaper_decode_scale_and_errors(void)
{
    TEST_SUITE("wm_wallpaper JPEG/BMP/PPM decode, scaling, and error handling");

    /* 1. Mode parsing */
    wm_wallpaper_mode_t mode = WM_WALLPAPER_COVER;
    assert_eq(wm_wallpaper_parse_mode("cover", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_COVER);
    assert_eq(wm_wallpaper_parse_mode("contain", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_CONTAIN);
    assert_eq(wm_wallpaper_parse_mode("stretch", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_STRETCH);
    assert_eq(wm_wallpaper_parse_mode("center", &mode), 0);
    assert_eq(mode, WM_WALLPAPER_CENTER);
    assert_eq(wm_wallpaper_parse_mode("tile", &mode), -1);
    assert_eq(wm_wallpaper_parse_mode(NULL, &mode), -1);

    /* 2. Binary PPM (P6) with comment */
    static const uint8_t ppm_2x2[] = {
        'P','6','\n','#',' ','c','o','m','m','e','n','t','\n',
        '2',' ','2','\n','2','5','5','\n',
        0xFF, 0x00, 0x00,   0x00, 0xFF, 0x00,
        0x00, 0x00, 0xFF,   0x12, 0x34, 0x56,
    };
    uint32_t *pix = NULL;
    uint32_t w = 0, h = 0;
    assert_eq(wm_wallpaper_decode_mem(ppm_2x2, sizeof(ppm_2x2), &pix, &w, &h), 0);
    assert_eq(w, 2u);
    assert_eq(h, 2u);
    assert_eq(pix[0], 0x00FF0000u);
    assert_eq(pix[1], 0x0000FF00u);
    assert_eq(pix[2], 0x000000FFu);
    assert_eq(pix[3], 0x00123456u);
    free(pix);

    /* 3. Uncompressed 24-bit bottom-up BMP (2x2 with 2-byte row padding) */
    uint8_t bmp_2x2[54 + 16];
    memset(bmp_2x2, 0, sizeof(bmp_2x2));
    bmp_2x2[0] = 'B'; bmp_2x2[1] = 'M';
    bmp_2x2[10] = 54; /* pixel offset */
    bmp_2x2[14] = 40; /* BITMAPINFOHEADER */
    bmp_2x2[18] = 2;  /* width = 2 */
    bmp_2x2[22] = 2;  /* height = +2 (bottom-up) */
    bmp_2x2[26] = 1;  /* planes = 1 */
    bmp_2x2[28] = 24; /* bpp = 24 */
    /* Bottom row (y=1): BGR = (0x56, 0x34, 0x12), (0xAA, 0xBB, 0xCC) */
    bmp_2x2[54 + 0] = 0x56; bmp_2x2[54 + 1] = 0x34; bmp_2x2[54 + 2] = 0x12;
    bmp_2x2[54 + 3] = 0xAA; bmp_2x2[54 + 4] = 0xBB; bmp_2x2[54 + 5] = 0xCC;
    /* Top row (y=0): BGR = (0x00, 0x00, 0xFF), (0x00, 0xFF, 0x00) */
    bmp_2x2[54 + 8] = 0x00; bmp_2x2[54 + 9] = 0x00; bmp_2x2[54 + 10] = 0xFF;
    bmp_2x2[54 + 11] = 0x00; bmp_2x2[54 + 12] = 0xFF; bmp_2x2[54 + 13] = 0x00;

    pix = NULL; w = 0; h = 0;
    assert_eq(wm_wallpaper_decode_mem(bmp_2x2, sizeof(bmp_2x2), &pix, &w, &h), 0);
    assert_eq(w, 2u);
    assert_eq(h, 2u);
    assert_eq(pix[0], 0x00FF0000u);
    assert_eq(pix[1], 0x0000FF00u);
    assert_eq(pix[2], 0x00123456u);
    assert_eq(pix[3], 0x00CCBBAAu);
    free(pix);

    /* 4. Scaling modes (center & contain padding) */
    wm_wallpaper_t wp;
    wm_wallpaper_init(&wp);
    assert_eq(wm_wallpaper_load_mem(&wp, ppm_2x2, sizeof(ppm_2x2),
                                    8u, 4u, WM_WALLPAPER_CENTER, 0x001B2838u), 0);
    assert_eq(wp.width, 8u);
    assert_eq(wp.height, 4u);
    assert_eq(wp.pixels[0], 0x001B2838u);
    assert_eq(wp.pixels[1u * 8u + 3u], 0x00FF0000u);

    assert_eq(wm_wallpaper_load_mem(&wp, ppm_2x2, sizeof(ppm_2x2),
                                    8u, 4u, WM_WALLPAPER_CONTAIN, 0x001B2838u), 0);
    assert_eq(wp.pixels[0], 0x001B2838u); /* left letterbox bar */
    assert_eq(wp.pixels[7], 0x001B2838u); /* right letterbox bar */

    /* 5. Real rootfs default wallpaper JPEG decode + cover scaling */
#ifdef OS01_SOURCE_ROOT
    const char *default_jpg = OS01_SOURCE_ROOT "/assets/wallpapers/default.jpg";
    assert_eq(wm_wallpaper_load_file(&wp, default_jpg, 1024u, 768u,
                                     WM_WALLPAPER_COVER, 0x001B2838u), 0);
    assert_true(wp.pixels != NULL);
    assert_eq(wp.width, 1024u);
    assert_eq(wp.height, 768u);
    /* Verify non-uniform, rich RGB content (not blank or solid fallback) */
    uint32_t distinct = 0u;
    uint32_t prev = wp.pixels[0];
    for (uint32_t y = 0u; y < 768u; y += 32u) {
        for (uint32_t x = 0u; x < 1024u; x += 32u) {
            uint32_t c = wp.pixels[(size_t)y * 1024u + x];
            if (c != prev) {
                distinct++;
                prev = c;
            }
        }
    }
    assert_true(distinct > 100u);
#endif

    /* 6. Malformed / missing inputs leave existing wallpaper intact and fail cleanly */
    uint32_t *saved_ptr = wp.pixels;
    static const uint8_t bad_magic[] = { 0x00, 0x01, 0x02, 0x03, 0x04 };
    assert_eq(wm_wallpaper_load_mem(&wp, bad_magic, sizeof(bad_magic),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    assert_eq(wp.pixels, saved_ptr);
    static const uint8_t trunc_jpg[] = { 0xFF, 0xD8, 0xFF, 0xC0, 0x00, 0x02 };
    assert_eq(wm_wallpaper_load_mem(&wp, trunc_jpg, sizeof(trunc_jpg),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    /* Malformed DHT with 3 1-bit codes (Kraft overflow) must be rejected without OOB write */
    static const uint8_t bad_dht_jpg[] = {
        0xFF, 0xD8,
        0xFF, 0xC4, 0x00, 0x16, 0x00,
        3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x00, 0x01, 0x02,
        0xFF, 0xD9
    };
    assert_eq(wm_wallpaper_load_mem(&wp, bad_dht_jpg, sizeof(bad_dht_jpg),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    /* Duplicate component ID in SOF0 must be rejected */
    static const uint8_t dup_sof0_jpg[] = {
        0xFF, 0xD8,
        0xFF, 0xC0, 0x00, 0x11, 8, 0x00, 0x08, 0x00, 0x08, 3,
        1, 0x11, 0,
        1, 0x11, 0,
        3, 0x11, 0,
        0xFF, 0xD9
    };
    assert_eq(wm_wallpaper_load_mem(&wp, dup_sof0_jpg, sizeof(dup_sof0_jpg),
                                    64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    assert_eq(wm_wallpaper_load_file(&wp, "/nonexistent/wallpaper.jpg",
                                     64u, 64u, WM_WALLPAPER_COVER, 0u), -1);
    wm_wallpaper_free(&wp);
    assert_true(wp.pixels == NULL);
}
typedef struct {
    int data_calls;
    int changed_calls;
    int error_calls;
    uint32_t last_serial;
    uint32_t last_gen;
    uint32_t last_changed_gen;
    uint32_t last_changed_len;
    uint32_t last_err_code;
    char text[WM_CLIPBOARD_MAX_BYTES + 1];
    size_t text_len;
} clip_test_state_t;

static void clip_on_data(wm_client_t *c, const wm_evt_clipboard_data_t *ev,
                         const uint8_t *data, void *ud)
{
    (void)c;
    clip_test_state_t *st = (clip_test_state_t *)ud;
    st->data_calls++;
    st->last_serial = ev->serial;
    st->last_gen = ev->generation;
    st->text_len = ev->byte_len;
    if (ev->byte_len > 0u && data) {
        memcpy(st->text, data, ev->byte_len);
    }
    st->text[ev->byte_len] = '\0';
}

static void clip_on_changed(wm_client_t *c, const wm_evt_clipboard_changed_t *ev, void *ud)
{
    (void)c;
    clip_test_state_t *st = (clip_test_state_t *)ud;
    st->changed_calls++;
    st->last_changed_gen = ev->generation;
    st->last_changed_len = ev->byte_len;
}

static void clip_on_error(wm_client_t *c, uint32_t oid, const wm_evt_error_t *ev, void *ud)
{
    (void)c;
    (void)oid;
    clip_test_state_t *st = (clip_test_state_t *)ud;
    st->error_calls++;
    st->last_err_code = ev->code;
}

static void pump_server_clients(wm_server_t *srv, int rounds)
{
    for (int r = 0; r < rounds; ++r) {
        wm_server_accept_pending(srv);
        for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
            if (srv->clients[i].in_use) {
                wm_server_handle_client_read(srv, i);
                wm_server_flush_client(srv, i);
            }
        }
        usleep(2000);
    }
}

static void test_wm_server_clipboard_ipc(void)
{
    TEST_SUITE("wm_server_clipboard_ipc");
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test-wm-clip-%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_true(srv != NULL);
    wm_server_init(srv, 800, 600);
    assert_eq(wm_server_listen(srv, sock_path), 0);

    clip_test_state_t st_a, st_b;
    memset(&st_a, 0, sizeof(st_a));
    memset(&st_b, 0, sizeof(st_b));
    wm_callbacks_t cbs = {
        .on_error = clip_on_error,
        .on_clipboard_data = clip_on_data,
        .on_clipboard_changed = clip_on_changed,
    };

    /* Connect client A and B using non-blocking helper thread? No: wm_connect blocks in handshake,
     * so connect via raw AF_UNIX first to test capability gating, and pump server in a thread for libwm! */
    /* 1. Raw client without WM_CAP_CLIPBOARD must get WM_ERR_PROTOCOL on SET/GET. */
    int raw_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(raw_fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1u);
    assert_eq(connect(raw_fd, (struct sockaddr *)&addr, sizeof(addr)), 0);

    wm_req_hello_t hello_nocap = { .client_version = WM_PROTO_VERSION, .capabilities = 0u };
    uint8_t wbuf[256];
    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &hello_nocap, sizeof(hello_nocap), &wlen), 0);
    assert_eq(send(raw_fd, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);

    uint8_t rbuf[512];
    ssize_t rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    size_t rcons = 0u;
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_WELCOME);
    wm_evt_welcome_t wel;
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_CLIPBOARD) != 0u);

    /* Send GET without capability -> WM_ERR_PROTOCOL */
    wm_req_clipboard_get_t g0 = { .serial = 1u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_GET, 0u,
                                    &g0, sizeof(g0), &wlen), 0);
    assert_eq(send(raw_fd, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    rn = recv(raw_fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    wm_evt_error_t er;
    memcpy(&er, rpay, sizeof(er));
    assert_eq(er.code, WM_ERR_PROTOCOL);
    close(raw_fd);
    pump_server_clients(srv, 2);

    /* 2. Raw client WITH WM_CAP_CLIPBOARD: malformed SET (bad object_id, bad byte_len, reserved!=0) */
    int fd_a = socket(AF_UNIX, SOCK_STREAM, 0);
    int fd_b = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(fd_a >= 0 && fd_b >= 0);
    assert_eq(connect(fd_a, (struct sockaddr *)&addr, sizeof(addr)), 0);
    assert_eq(connect(fd_b, (struct sockaddr *)&addr, sizeof(addr)), 0);

    wm_req_hello_t hello_cap = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &hello_cap, sizeof(hello_cap), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    (void)recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    (void)recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);

    /* Invalid SET: object_id != 0 -> WM_ERR_PROTOCOL, clipboard stays empty */
    wm_req_clipboard_set_t bad_set = {
        .mime_type = WM_CLIP_MIME_TEXT_UTF8,
        .byte_len = 0u,
        .serial = 1u,
        .reserved = 0u,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_SET, 7u,
                                    &bad_set, sizeof(bad_set), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    memcpy(&er, rpay, sizeof(er));
    assert_eq(er.code, WM_ERR_PROTOCOL);
    assert_eq(srv->clipboard_gen, 0u);

    /* Valid SET from client A -> client B gets WM_EVT_CLIPBOARD_CHANGED */
    const char *sample = "int main(){return 0;}";
    uint32_t slen = (uint32_t)strlen(sample);
    uint8_t set_pay[sizeof(wm_req_clipboard_set_t) + 64];
    wm_req_clipboard_set_t good_set = {
        .mime_type = WM_CLIP_MIME_TEXT_UTF8,
        .byte_len = slen,
        .serial = 2u,
        .reserved = 0u,
    };
    memcpy(set_pay, &good_set, sizeof(good_set));
    memcpy(set_pay + sizeof(good_set), sample, slen);
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_SET, 0u,
                                    set_pay, (uint32_t)(sizeof(good_set) + slen), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    assert_eq(srv->clipboard_gen, 1u);
    assert_eq(srv->clipboard_len, slen);

    rn = recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_CLIPBOARD_CHANGED);
    wm_evt_clipboard_changed_t chg;
    memcpy(&chg, rpay, sizeof(chg));
    assert_eq(chg.generation, 1u);
    assert_eq(chg.byte_len, slen);

    /* Disconnect source client A -> clipboard persists; client B GETs exact text */
    close(fd_a);
    pump_server_clients(srv, 3);
    assert_eq(srv->clipboard_gen, 1u);

    wm_req_clipboard_get_t g1 = { .serial = 99u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CLIPBOARD_GET, 0u,
                                    &g1, sizeof(g1), &wlen), 0);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    rn = recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_CLIPBOARD_DATA);
    wm_evt_clipboard_data_t evd;
    memcpy(&evd, rpay, sizeof(evd));
    assert_eq(evd.serial, 99u);
    assert_eq(evd.generation, 1u);
    assert_eq(evd.byte_len, slen);
    assert_eq(memcmp(rpay + sizeof(evd), sample, slen), 0);

    close(fd_b);
    (void)cbs;
    (void)st_a;
    (void)st_b;
    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);
}

static void test_wm_layer_wire(void) {
    TEST_SUITE("wm_proto layer wire contract");
    assert_eq(WM_CAP_LAYERS, 16u);
    assert_eq(WM_REQ_CREATE_LAYER_SURFACE, 0x10u);
    assert_eq(WM_LAYER_BACKGROUND, 0u);
    assert_eq(WM_LAYER_NORMAL, 1u);
    assert_eq(WM_LAYER_TOP, 2u);
    assert_eq(WM_LAYER_OVERLAY, 3u);
    assert_eq(sizeof(wm_req_create_layer_surface_t), 88u);
    assert_eq(offsetof(wm_req_create_layer_surface_t, layer), 16u);
    assert_eq(offsetof(wm_req_create_layer_surface_t, exclusive_zone), 20u);
    assert_eq(offsetof(wm_req_create_layer_surface_t, title), 24u);

    wm_req_create_layer_surface_t req;
    memset(&req, 0, sizeof(req));
    req.surface_id = 7u;
    req.width = 800u;
    req.height = 32u;
    req.flags = 0u;
    req.layer = WM_LAYER_TOP;
    req.exclusive_zone = 32u;
    memcpy(req.title, "Bar", 4u);

    uint8_t wire[128];
    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame(wire, sizeof(wire),
                                    WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                    &req, sizeof(req), &wlen), 0);
    assert_eq(wlen, 104u);

    /* Header little-endian bytes: magic "01WM", version 1, type 0x0010, len 88, object_id 0 */
    const uint8_t expect_hdr[16] = {
        0x30, 0x31, 0x57, 0x4D,
        0x01, 0x00, 0x10, 0x00,
        0x58, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    assert_eq(memcmp(wire, expect_hdr, sizeof(expect_hdr)), 0);

    /* Payload little-endian bytes: id=7, w=800 (0x320), h=32 (0x20), flags=0, layer=2, zone=32, "Bar\0" */
    const uint8_t expect_fields[28] = {
        0x07, 0x00, 0x00, 0x00,
        0x20, 0x03, 0x00, 0x00,
        0x20, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00,
        0x20, 0x00, 0x00, 0x00,
        'B',  'a',  'r',  0x00,
    };
    assert_eq(memcmp(wire + 16, expect_fields, sizeof(expect_fields)), 0);

    wm_msg_hdr_t hdr;
    const uint8_t *payload = NULL;
    size_t consumed = 0u;
    for (size_t i = 0; i < wlen; i++) {
        assert_eq(wm_proto_try_decode_frame(wire, i, &hdr, &payload, &consumed), 0);
    }
    assert_eq(wm_proto_try_decode_frame(wire, wlen, &hdr, &payload, &consumed), 1);
    assert_eq(consumed, 104u);
    assert_eq(hdr.type, WM_REQ_CREATE_LAYER_SURFACE);
    assert_eq(hdr.object_id, 0u);
    assert_eq(hdr.length, 88u);
}

static void test_wm_layer_limits(void) {
    TEST_SUITE("wm_proto layer validation limits");
    wm_req_create_layer_surface_t bar;
    memset(&bar, 0, sizeof(bar));
    bar.surface_id = 7u;
    bar.width = 800u;
    bar.height = 32u;
    bar.flags = 0u;
    bar.layer = WM_LAYER_TOP;
    bar.exclusive_zone = 32u;
    memcpy(bar.title, "Bar", 4u);

    assert_eq(wm_proto_validate_layer(&bar, 800, 122), 0);
    assert_eq(wm_proto_validate_layer(&bar, 800, 121), -1);
    assert_eq(wm_proto_validate_layer(&bar, 800, 31), -1);
    bar.exclusive_zone = 0;
    assert_eq(wm_proto_validate_layer(&bar, 800, 32), 0);
    assert_eq(wm_proto_validate_layer(&bar, 800, 31), -1);
    bar.height = bar.exclusive_zone = 1;
    assert_eq(wm_proto_validate_layer(&bar, 800, 90), -1);
    assert_eq(wm_proto_validate_layer(&bar, 800, 91), 0);

    /* TOP with non-matching zone / UINT32_MAX / wrong width / flags */
    bar.height = 32u;
    bar.exclusive_zone = 16u;
    assert_eq(wm_proto_validate_layer(&bar, 800, 600), -1);
    bar.exclusive_zone = UINT32_MAX;
    assert_eq(wm_proto_validate_layer(&bar, 800, 600), -1);
    bar.exclusive_zone = 32u;
    bar.width = 799u;
    assert_eq(wm_proto_validate_layer(&bar, 800, 600), -1);
    bar.width = 800u;
    bar.flags = WM_SURFACE_FLAG_DECORATED;
    assert_eq(wm_proto_validate_layer(&bar, 800, 600), -1);

    /* 4096x4096 vs 4096x4097 NORMAL */
    wm_req_create_layer_surface_t norm;
    memset(&norm, 0, sizeof(norm));
    norm.surface_id = 1u;
    norm.width = 4096u;
    norm.height = 4096u;
    norm.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    norm.layer = WM_LAYER_NORMAL;
    norm.exclusive_zone = 0u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), 0);
    norm.height = 4097u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);

    /* Reject invalid ID, title, dims, flags, layer, zone */
    norm.height = 100u;
    norm.surface_id = 0u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.surface_id = 1u;
    memset(norm.title, 'A', WM_TITLE_MAX);
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    memset(norm.title, 0, WM_TITLE_MAX);
    norm.width = 0u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.width = 8193u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.width = 100u;
    norm.height = 0u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.height = 8193u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.height = 100u;
    norm.flags = 1u << 3;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.flags = WM_SURFACE_FLAG_BACKGROUND;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.flags = 0u;
    norm.exclusive_zone = 1u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.exclusive_zone = 0u;
    norm.layer = 4u;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);
    norm.layer = UINT32_MAX;
    assert_eq(wm_proto_validate_layer(&norm, 800, 600), -1);

    /* BACKGROUND and OVERLAY constraints */
    wm_req_create_layer_surface_t bg;
    memset(&bg, 0, sizeof(bg));
    bg.surface_id = 2u;
    bg.width = 800u;
    bg.height = 600u;
    bg.layer = WM_LAYER_BACKGROUND;
    assert_eq(wm_proto_validate_layer(&bg, 800, 600), 0);
    bg.width = 799u;
    assert_eq(wm_proto_validate_layer(&bg, 800, 600), -1);
    bg.width = 800u;
    bg.flags = WM_SURFACE_FLAG_BACKGROUND;
    assert_eq(wm_proto_validate_layer(&bg, 800, 600), -1);
    bg.flags = 0u;
    bg.exclusive_zone = 10u;
    assert_eq(wm_proto_validate_layer(&bg, 800, 600), -1);

    wm_req_create_layer_surface_t ov;
    memset(&ov, 0, sizeof(ov));
    ov.surface_id = 3u;
    ov.width = 120u;
    ov.height = 80u;
    ov.layer = WM_LAYER_OVERLAY;
    assert_eq(wm_proto_validate_layer(&ov, 800, 600), 0);
    ov.width = 801u;
    assert_eq(wm_proto_validate_layer(&ov, 800, 600), -1);
    ov.width = 120u;
    ov.exclusive_zone = 10u;
    assert_eq(wm_proto_validate_layer(&ov, 800, 600), -1);
    assert_eq(wm_proto_validate_layer(NULL, 800, 600), -1);
}

static void wm_test_v2_req_base(wm_req_create_layer_surface_v2_t *req,
                                uint32_t layer, uint32_t width, uint32_t height,
                                const char *title) {
    memset(req, 0, sizeof(*req));
    req->surface_id = 7u;
    req->width = width;
    req->height = height;
    req->layer = layer;
    memcpy(req->title, title, strlen(title) + 1u);
}

static void wm_test_v2_topbar(wm_req_create_layer_surface_v2_t *req) {
    wm_test_v2_req_base(req, WM_LAYER_TOP, 800u, 32u, "TopBar");
    req->exclusive_zone = 32u;
    req->anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    req->zone_edge = WM_LAYER_ANCHOR_TOP;
    req->keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
}

static void wm_test_v2_bottombar(wm_req_create_layer_surface_v2_t *req) {
    wm_test_v2_req_base(req, WM_LAYER_TOP, 800u, 96u, "TaskBar");
    req->exclusive_zone = 96u;
    req->anchor = WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    req->zone_edge = WM_LAYER_ANCHOR_BOTTOM;
    req->keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
}

static void wm_test_v2_content(wm_req_create_layer_surface_v2_t *req) {
    wm_test_v2_req_base(req, WM_LAYER_NORMAL, 800u, 472u, "Drawer");
    req->anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT |
                  WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT;
    req->margin_top = 32u;
    req->margin_bottom = 96u;
    req->keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
}

static void wm_test_v2_overlay(wm_req_create_layer_surface_v2_t *req) {
    wm_test_v2_req_base(req, WM_LAYER_OVERLAY, 120u, 80u, "Overlay");
    req->keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
}

static void wm_test_v2_background(wm_req_create_layer_surface_v2_t *req) {
    wm_test_v2_req_base(req, WM_LAYER_BACKGROUND, 800u, 600u, "Wallpaper");
    req->keyboard_interactivity = WM_KEYBOARD_NONE;
}

static void test_wm_layer_v2_wire(void) {
    TEST_SUITE("wm_proto layer v2 wire contract");
    assert_eq(WM_CAP_LAYER_V2, 1u << 5);
    assert_eq(WM_REQ_CREATE_LAYER_SURFACE_V2, 0x0011u);
    assert_eq(WM_MIN_WORK_AREA_W, 100u);
    assert_eq(WM_MIN_WORK_AREA_H, 90u);
    assert_eq(WM_LAYER_ANCHOR_TOP, 1u << 0);
    assert_eq(WM_LAYER_ANCHOR_LEFT, 1u << 1);
    assert_eq(WM_LAYER_ANCHOR_BOTTOM, 1u << 2);
    assert_eq(WM_LAYER_ANCHOR_RIGHT, 1u << 3);
    assert_eq(WM_LAYER_ANCHOR_MASK, 0xFu);
    assert_eq(WM_KEYBOARD_NONE, 0u);
    assert_eq(WM_KEYBOARD_ON_DEMAND, 1u);
    assert_eq(WM_KEYBOARD_EXCLUSIVE, 2u);

    assert_eq(sizeof(wm_req_create_layer_surface_v2_t), 116u);
    assert_eq(sizeof(wm_req_create_layer_surface_t), 88u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, surface_id), 0u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, anchor), 88u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, margin_top), 92u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, margin_left), 96u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, margin_bottom), 100u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, margin_right), 104u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, zone_edge), 108u);
    assert_eq(offsetof(wm_req_create_layer_surface_v2_t, keyboard_interactivity), 112u);

    wm_req_create_layer_surface_v2_t req;
    memset(&req, 0, sizeof(req));
    req.surface_id = 7u;
    req.width = 800u;
    req.height = 32u;
    req.flags = 0u;
    req.layer = WM_LAYER_TOP;
    req.exclusive_zone = 32u;
    memcpy(req.title, "TopBar", 7u);
    req.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    req.zone_edge = WM_LAYER_ANCHOR_TOP;
    req.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;

    uint8_t wire[160];
    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame(wire, sizeof(wire),
                                    WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                                    &req, sizeof(req), &wlen), 0);
    assert_eq(wlen, 132u);

    /* Header little-endian bytes: magic "01WM", version 1, type 0x0011, len 116, object_id 0 */
    const uint8_t expect_hdr[16] = {
        0x30, 0x31, 0x57, 0x4D,
        0x01, 0x00, 0x11, 0x00,
        0x74, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
    };
    assert_eq(memcmp(wire, expect_hdr, sizeof(expect_hdr)), 0);

    /* Old 88-byte prefix little-endian bytes: id=7, w=800, h=32, flags=0, layer=2, zone=32 */
    const uint8_t expect_fields[24] = {
        0x07, 0x00, 0x00, 0x00,
        0x20, 0x03, 0x00, 0x00,
        0x20, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00,
        0x20, 0x00, 0x00, 0x00,
    };
    assert_eq(memcmp(wire + 16, expect_fields, sizeof(expect_fields)), 0);
    assert_eq(memcmp(wire + 16 + 24, "TopBar\0", 7u), 0);

    /* Seven appended little-endian uint32 fields at payload offsets 88..115. */
    const uint8_t expect_tail[28] = {
        0x0B, 0x00, 0x00, 0x00, /* anchor = TOP|LEFT|RIGHT */
        0x00, 0x00, 0x00, 0x00, /* margin_top */
        0x00, 0x00, 0x00, 0x00, /* margin_left */
        0x00, 0x00, 0x00, 0x00, /* margin_bottom */
        0x00, 0x00, 0x00, 0x00, /* margin_right */
        0x01, 0x00, 0x00, 0x00, /* zone_edge = TOP */
        0x01, 0x00, 0x00, 0x00, /* keyboard_interactivity = ON_DEMAND */
    };
    assert_eq(memcmp(wire + 16 + 88, expect_tail, sizeof(expect_tail)), 0);

    wm_msg_hdr_t hdr;
    const uint8_t *payload = NULL;
    size_t consumed = 0u;
    for (size_t i = 0; i < wlen; i++) {
        assert_eq(wm_proto_try_decode_frame(wire, i, &hdr, &payload, &consumed), 0);
    }
    assert_eq(wm_proto_try_decode_frame(wire, wlen, &hdr, &payload, &consumed), 1);
    assert_eq(consumed, 132u);
    assert_eq(hdr.type, WM_REQ_CREATE_LAYER_SURFACE_V2);
    assert_eq(hdr.object_id, 0u);
    assert_eq(hdr.length, 116u);
    assert_not_null(payload);

    wm_req_create_layer_surface_v2_t decoded;
    memcpy(&decoded, payload, sizeof(decoded));
    assert_eq(decoded.surface_id, 7u);
    assert_eq(decoded.width, 800u);
    assert_eq(decoded.height, 32u);
    assert_eq(decoded.exclusive_zone, 32u);
    assert_eq(decoded.anchor, req.anchor);
    assert_eq(decoded.zone_edge, WM_LAYER_ANCHOR_TOP);
    assert_eq(decoded.keyboard_interactivity, WM_KEYBOARD_ON_DEMAND);
}

typedef struct wm_test_v2_case {
    const char *label;
    uint32_t layer;
    uint32_t width;
    uint32_t height;
    uint32_t exclusive_zone;
    uint32_t anchor;
    uint32_t margin_top;
    uint32_t margin_left;
    uint32_t margin_bottom;
    uint32_t margin_right;
    uint32_t zone_edge;
    uint32_t keyboard;
    uint32_t screen_w;
    uint32_t screen_h;
} wm_test_v2_case_t;

static void test_wm_layer_v2_validate(void) {
    TEST_SUITE("wm_proto layer v2 validation");
    static const wm_test_v2_case_t valid_cases[] = {
        {
            "topbar", WM_LAYER_TOP, 800u, 32u, 32u,
            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_TOP, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "bottombar", WM_LAYER_TOP, 800u, 96u, 96u,
            WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_BOTTOM, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "content NORMAL", WM_LAYER_NORMAL, 800u, 472u, 0u,
            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT |
                WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT,
            32u, 0u, 96u, 0u, 0u, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "centered OVERLAY", WM_LAYER_OVERLAY, 120u, 80u, 0u,
            0u, 0u, 0u, 0u, 0u, 0u, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "exclusive OVERLAY", WM_LAYER_OVERLAY, 120u, 80u, 0u,
            0u, 0u, 0u, 0u, 0u, 0u, WM_KEYBOARD_EXCLUSIVE, 800u, 600u,
        },
        {
            "BACKGROUND fullscreen", WM_LAYER_BACKGROUND, 800u, 600u, 0u,
            0u, 0u, 0u, 0u, 0u, 0u, WM_KEYBOARD_NONE, 800u, 600u,
        },
        {
            "left reservation", WM_LAYER_TOP, 64u, 300u, 64u,
            WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_LEFT, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "right reservation", WM_LAYER_TOP, 48u, 200u, 48u,
            WM_LAYER_ANCHOR_RIGHT | WM_LAYER_ANCHOR_BOTTOM,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_RIGHT, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "square corner TOP zone", WM_LAYER_TOP, 100u, 100u, 100u,
            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_TOP, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "square corner LEFT zone", WM_LAYER_TOP, 100u, 100u, 100u,
            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_LEFT, WM_KEYBOARD_ON_DEMAND, 800u, 600u,
        },
        {
            "square corner margins", WM_LAYER_NORMAL, 100u, 100u, 0u,
            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT,
            10u, 20u, 0u, 0u, 0u, WM_KEYBOARD_NONE, 800u, 600u,
        },
        {
            "top zone min work area edge", WM_LAYER_TOP, 800u, 32u, 32u,
            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_TOP, WM_KEYBOARD_ON_DEMAND, 800u, 122u,
        },
        {
            "bottom zone min work area edge", WM_LAYER_TOP, 800u, 96u, 96u,
            WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_BOTTOM, WM_KEYBOARD_ON_DEMAND, 800u, 186u,
        },
        {
            "left zone min work area edge", WM_LAYER_TOP, 64u, 300u, 64u,
            WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_LEFT, WM_KEYBOARD_ON_DEMAND, 164u, 600u,
        },
        {
            "right zone min work area edge", WM_LAYER_TOP, 48u, 200u, 48u,
            WM_LAYER_ANCHOR_RIGHT | WM_LAYER_ANCHOR_BOTTOM,
            0u, 0u, 0u, 0u, WM_LAYER_ANCHOR_RIGHT, WM_KEYBOARD_ON_DEMAND, 148u, 600u,
        },
    };

    for (size_t i = 0; i < sizeof(valid_cases) / sizeof(valid_cases[0]); i++) {
        const wm_test_v2_case_t *c = &valid_cases[i];
        wm_req_create_layer_surface_v2_t req;
        wm_test_v2_req_base(&req, c->layer, c->width, c->height, "Layer");
        req.exclusive_zone = c->exclusive_zone;
        req.anchor = c->anchor;
        req.margin_top = c->margin_top;
        req.margin_left = c->margin_left;
        req.margin_bottom = c->margin_bottom;
        req.margin_right = c->margin_right;
        req.zone_edge = c->zone_edge;
        req.keyboard_interactivity = c->keyboard;
        assert_eq_lbl(0, wm_proto_validate_layer_v2(&req, c->screen_w, c->screen_h),
                      c->label);
    }

    wm_req_create_layer_surface_v2_t r;

    /* v2 flags must be zero for every role (old NORMAL decoration no longer allowed). */
    wm_test_v2_topbar(&r);
    r.flags = WM_SURFACE_FLAG_DECORATED;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.flags = WM_SURFACE_FLAG_RESIZABLE;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.flags = WM_SURFACE_FLAG_BACKGROUND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.flags = WM_SURFACE_FLAG_BACKGROUND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Unknown anchor bits. */
    wm_test_v2_topbar(&r);
    r.anchor |= 1u << 4;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.anchor |= 1u << 31;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_overlay(&r);
    r.anchor = 1u << 4;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Margin on an unanchored edge must be zero. */
    wm_test_v2_topbar(&r);
    r.margin_bottom = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_bottombar(&r);
    r.margin_top = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_overlay(&r);
    r.margin_top = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_overlay(&r);
    r.margin_left = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.anchor &= ~WM_LAYER_ANCHOR_RIGHT;
    r.margin_right = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Double-edge anchored: size + both margins must equal the screen span. */
    wm_test_v2_content(&r);
    r.margin_top = 31u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.margin_bottom = 97u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.margin_left = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.width = 799u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.width = 801u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Single-edge anchored margins must still keep the surface on screen. */
    wm_test_v2_content(&r);
    r.anchor = WM_LAYER_ANCHOR_LEFT;
    r.margin_top = 0u;
    r.margin_bottom = 0u;
    r.margin_left = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.anchor = WM_LAYER_ANCHOR_RIGHT;
    r.margin_top = 0u;
    r.margin_bottom = 0u;
    r.margin_right = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.anchor = WM_LAYER_ANCHOR_TOP;
    r.margin_left = 0u;
    r.margin_right = 0u;
    r.margin_top = 129u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.anchor = WM_LAYER_ANCHOR_BOTTOM;
    r.margin_left = 0u;
    r.margin_right = 0u;
    r.margin_bottom = 129u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    /* Unanchored axis must fit the screen too. */
    wm_test_v2_content(&r);
    r.anchor = 0u;
    r.margin_top = 0u;
    r.margin_bottom = 0u;
    r.width = 801u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_overlay(&r);
    r.width = 801u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_overlay(&r);
    r.height = 601u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* 64-bit arithmetic: 32-bit sums would wrap to the screen size. */
    wm_test_v2_content(&r);
    r.margin_top = 0x80000000u;
    r.margin_bottom = 0x80000080u; /* 472 + 0x80000000 + 0x80000080 wraps to 600 */
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.margin_left = 0x80000000u;
    r.margin_right = 0x80000000u; /* 800 + 2^32 wraps to 800 */
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM;
    r.exclusive_zone = 0u;
    r.zone_edge = 0u;
    r.margin_top = UINT32_MAX;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.margin_left = UINT32_MAX;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.anchor = WM_LAYER_ANCHOR_TOP;
    r.margin_left = 0u;
    r.margin_right = 0u;
    r.margin_top = UINT32_MAX;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.exclusive_zone = UINT32_MAX;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Zero zone requires zone_edge=0; positive zone requires a single anchored edge. */
    wm_test_v2_topbar(&r);
    r.exclusive_zone = 0u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_bottombar(&r);
    r.exclusive_zone = 0u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.zone_edge = 0u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.zone_edge = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.zone_edge = WM_LAYER_ANCHOR_MASK;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.zone_edge = 1u << 4;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* zone_edge must be anchored on the zone edge, with the opposite edge unanchored. */
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 100u, 32u, "BadZone");
    r.exclusive_zone = 32u;
    r.anchor = WM_LAYER_ANCHOR_LEFT;
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 800u, 32u, "OppZone");
    r.exclusive_zone = 32u;
    r.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM |
               WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    r.margin_bottom = 568u;
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_bottombar(&r);
    r.anchor |= WM_LAYER_ANCHOR_TOP;
    r.margin_top = 504u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Zone edge margin must be zero. */
    wm_test_v2_topbar(&r);
    r.margin_top = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_bottombar(&r);
    r.margin_bottom = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 64u, 300u, "LeftZone");
    r.exclusive_zone = 64u;
    r.anchor = WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP;
    r.zone_edge = WM_LAYER_ANCHOR_LEFT;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), 0);
    r.margin_left = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 48u, 200u, "RightZone");
    r.exclusive_zone = 48u;
    r.anchor = WM_LAYER_ANCHOR_RIGHT | WM_LAYER_ANCHOR_BOTTOM;
    r.zone_edge = WM_LAYER_ANCHOR_RIGHT;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), 0);
    r.margin_right = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Zone size must equal height for top/bottom edges and width for left/right edges. */
    wm_test_v2_topbar(&r);
    r.exclusive_zone = 31u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.exclusive_zone = 33u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_bottombar(&r);
    r.exclusive_zone = 95u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_bottombar(&r);
    r.exclusive_zone = 97u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 64u, 300u, "LeftZone");
    r.exclusive_zone = 63u;
    r.anchor = WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP;
    r.zone_edge = WM_LAYER_ANCHOR_LEFT;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    r.exclusive_zone = 65u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 48u, 200u, "RightZone");
    r.exclusive_zone = 47u;
    r.anchor = WM_LAYER_ANCHOR_RIGHT | WM_LAYER_ANCHOR_BOTTOM;
    r.zone_edge = WM_LAYER_ANCHOR_RIGHT;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    r.exclusive_zone = 49u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Work-area minimums: height 90 and width 100. */
    wm_test_v2_topbar(&r);
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 121), -1);
    wm_test_v2_topbar(&r);
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 122), 0);
    wm_test_v2_bottombar(&r);
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 185), -1);
    wm_test_v2_bottombar(&r);
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 186), 0);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 64u, 300u, "LeftZone");
    r.exclusive_zone = 64u;
    r.anchor = WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP;
    r.zone_edge = WM_LAYER_ANCHOR_LEFT;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 163, 600), -1);
    assert_eq(wm_proto_validate_layer_v2(&r, 164, 600), 0);
    wm_test_v2_req_base(&r, WM_LAYER_TOP, 48u, 200u, "RightZone");
    r.exclusive_zone = 48u;
    r.anchor = WM_LAYER_ANCHOR_RIGHT | WM_LAYER_ANCHOR_BOTTOM;
    r.zone_edge = WM_LAYER_ANCHOR_RIGHT;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 147, 600), -1);
    assert_eq(wm_proto_validate_layer_v2(&r, 148, 600), 0);

    /* Only TOP may reserve a positive exclusive zone. */
    wm_test_v2_req_base(&r, WM_LAYER_NORMAL, 100u, 32u, "NormalZone");
    r.exclusive_zone = 32u;
    r.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_OVERLAY, 100u, 32u, "OverlayZone");
    r.exclusive_zone = 32u;
    r.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT;
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.exclusive_zone = 32u;
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* BACKGROUND must be explicitly fullscreen, unanchored, margin-free, keyboard-none. */
    wm_test_v2_background(&r);
    r.width = 799u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.height = 599u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.anchor = WM_LAYER_ANCHOR_TOP;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.anchor = WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.margin_top = 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_background(&r);
    r.keyboard_interactivity = WM_KEYBOARD_EXCLUSIVE;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Keyboard enum out of range and layer enum out of range. */
    wm_test_v2_topbar(&r);
    r.keyboard_interactivity = 3u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.keyboard_interactivity = 3u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_overlay(&r);
    r.keyboard_interactivity = 3u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.keyboard_interactivity = UINT32_MAX;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_content(&r);
    r.layer = 4u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.layer = UINT32_MAX;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);

    /* Common checks reused from v1: null/screen, id, title, dims, buffer budget. */
    assert_eq(wm_proto_validate_layer_v2(NULL, 800, 600), -1);
    wm_test_v2_topbar(&r);
    assert_eq(wm_proto_validate_layer_v2(&r, 0, 600), -1);
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 0), -1);
    r.surface_id = 0u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    memset(r.title, 'A', WM_TITLE_MAX);
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.width = 0u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.width = WM_MAX_SURFACE_DIM + 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.height = 0u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_topbar(&r);
    r.height = WM_MAX_SURFACE_DIM + 1u;
    assert_eq(wm_proto_validate_layer_v2(&r, 800, 600), -1);
    wm_test_v2_req_base(&r, WM_LAYER_NORMAL, 8192u, 8192u, "TooBig");
    r.keyboard_interactivity = WM_KEYBOARD_NONE;
    assert_eq(wm_proto_validate_layer_v2(&r, 8192, 8192), -1);

    /* Old wm_proto_validate_layer semantics remain unchanged. */
    wm_req_create_layer_surface_t old_top;
    memset(&old_top, 0, sizeof(old_top));
    old_top.surface_id = 7u;
    old_top.width = 800u;
    old_top.height = 32u;
    old_top.layer = WM_LAYER_TOP;
    old_top.exclusive_zone = 32u;
    memcpy(old_top.title, "Bar", 4u);
    assert_eq(wm_proto_validate_layer(&old_top, 800, 122), 0);
    assert_eq(wm_proto_validate_layer(&old_top, 800, 121), -1);
    old_top.width = 799u;
    assert_eq(wm_proto_validate_layer(&old_top, 800, 600), -1);
    old_top.width = 800u;
    old_top.flags = WM_SURFACE_FLAG_DECORATED;
    assert_eq(wm_proto_validate_layer(&old_top, 800, 600), -1);
    old_top.flags = 0u;

    wm_req_create_layer_surface_t old_normal;
    memset(&old_normal, 0, sizeof(old_normal));
    old_normal.surface_id = 1u;
    old_normal.width = 100u;
    old_normal.height = 100u;
    old_normal.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    old_normal.layer = WM_LAYER_NORMAL;
    memcpy(old_normal.title, "Norm", 5u);
    assert_eq(wm_proto_validate_layer(&old_normal, 800, 600), 0);

    wm_req_create_layer_surface_t old_bg;
    memset(&old_bg, 0, sizeof(old_bg));
    old_bg.surface_id = 2u;
    old_bg.width = 800u;
    old_bg.height = 600u;
    old_bg.layer = WM_LAYER_BACKGROUND;
    memcpy(old_bg.title, "Bg", 3u);
    assert_eq(wm_proto_validate_layer(&old_bg, 800, 600), 0);
    old_bg.width = 799u;
    assert_eq(wm_proto_validate_layer(&old_bg, 800, 600), -1);

    wm_req_create_layer_surface_t old_ov;
    memset(&old_ov, 0, sizeof(old_ov));
    old_ov.surface_id = 3u;
    old_ov.width = 120u;
    old_ov.height = 80u;
    old_ov.layer = WM_LAYER_OVERLAY;
    memcpy(old_ov.title, "Ov", 3u);
    assert_eq(wm_proto_validate_layer(&old_ov, 800, 600), 0);
    old_ov.width = 801u;
    assert_eq(wm_proto_validate_layer(&old_ov, 800, 600), -1);
}

static void test_wm_layer_order_and_focus(void)
{
    TEST_SUITE("wm_scene layer stacking, focus, grab, and hover");
    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
    };
    wm_scene_t sc;
    wm_scene_init(&sc, 800, 600, &ops, &rec);

    /* Create legacy desktop, NORMAL, TOP, OVERLAY, and finally passive wallpaper */
    wm_window_t *desktop = wm_scene_create_window(&sc, 0, 1, 800, 600,
                                                  WM_SURFACE_FLAG_BACKGROUND, "Desktop");
    wm_window_t *normal = wm_scene_create_window(&sc, 1, 1, 300, 200,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "Normal");
    wm_req_create_layer_surface_t top_req = {
        .surface_id = 1, .width = 800, .height = 32, .flags = 0,
        .layer = WM_LAYER_TOP, .exclusive_zone = 0, .title = "Bar",
    };
    wm_req_create_layer_surface_t ov_req = {
        .surface_id = 1, .width = 120, .height = 80, .flags = 0,
        .layer = WM_LAYER_OVERLAY, .exclusive_zone = 0, .title = "Popup",
    };
    wm_req_create_layer_surface_t wp_req = {
        .surface_id = 1, .width = 800, .height = 600, .flags = 0,
        .layer = WM_LAYER_BACKGROUND, .exclusive_zone = 0, .title = "WP",
    };
    wm_window_t *bar = wm_scene_create_layer_window(&sc, 2, &top_req);
    wm_window_t *popup = wm_scene_create_layer_window(&sc, 3, &ov_req);
    wm_window_t *wallpaper = wm_scene_create_layer_window(&sc, 4, &wp_req);
    assert_not_null(desktop);
    assert_not_null(normal);
    assert_not_null(bar);
    assert_not_null(popup);
    assert_not_null(wallpaper);

    /* Overlay is centered with floor division */
    assert_eq(popup->frame_x, (800 - 120) / 2);
    assert_eq(popup->frame_y, (600 - 80) / 2);

    /* Unmapped windows do not participate in hit test */
    wm_win_handle_t hit = 0;
    assert_eq(wm_scene_hit_test(&sc, 10, 10, &hit), WM_HIT_NONE);

    wm_scene_mark_mapped(&sc, desktop->handle);
    wm_scene_mark_mapped(&sc, normal->handle);
    wm_scene_mark_mapped(&sc, bar->handle);
    wm_scene_mark_mapped(&sc, popup->handle);
    wm_scene_mark_mapped(&sc, wallpaper->handle);

    assert_eq(sc.z_count, 5u);
    assert_eq(sc.z_order[0], wallpaper->handle);
    assert_eq(sc.z_order[1], desktop->handle);
    assert_eq(sc.z_order[2], normal->handle);
    assert_eq(sc.z_order[3], bar->handle);
    assert_eq(sc.z_order[4], popup->handle);

    /* Raising NORMAL cannot cross above TOP or OVERLAY */
    wm_scene_raise(&sc, normal->handle);
    assert_eq(sc.z_order[2], normal->handle);
    assert_eq(sc.z_order[3], bar->handle);
    assert_eq(sc.z_order[4], popup->handle);

    /* Passive wallpaper and TOP cannot grab */
    assert_eq(wm_scene_request_grab(&sc, wallpaper->handle, WM_GRAB_POINTER, 0), -1);
    assert_eq(wm_scene_request_grab(&sc, bar->handle, WM_GRAB_KEYBOARD, 0), -1);
    assert_eq(wm_scene_request_grab(&sc, bar->handle, WM_GRAB_POINTER, 0), -1);

    /* Clicking TOP sends pointer event but does NOT steal focus from OVERLAY */
    assert_eq(sc.focused_win, popup->handle);
    rec.pointer_calls = 0;
    wm_scene_handle_pointer(&sc, 100, 10, 1u, 1u, 0);
    assert_eq(sc.focused_win, popup->handle);
    assert_true(rec.pointer_calls > 0);
    wm_scene_handle_pointer(&sc, 100, 10, 0u, 1u, 0);

    /* Keyboard goes to OVERLAY; destroying OVERLAY falls back to NORMAL (not TOP) */
    wm_evt_key_t k = { .physical_key = 0x1E, .codepoint = 'a', .action = WM_KEY_DOWN };
    rec.key_calls = 0;
    wm_scene_handle_key(&sc, &k);
    assert_eq(rec.key_calls, 1);

    wm_scene_destroy_window(&sc, popup->handle);
    assert_eq(sc.focused_win, normal->handle);

    /* Clicking legacy desktop switches focus to desktop while keeping it below normal */
    wm_scene_handle_pointer(&sc, 10, 500, 1u, 1u, 0);
    assert_eq(sc.focused_win, desktop->handle);
    assert_eq(sc.z_order[0], wallpaper->handle);
    assert_eq(sc.z_order[1], desktop->handle);
    assert_eq(sc.z_order[2], normal->handle);
    wm_scene_handle_pointer(&sc, 10, 500, 0u, 1u, 0);

    /* Passive wallpaper alone: clicking empty space clears focus */
    wm_scene_destroy_window(&sc, bar->handle);
    wm_scene_destroy_window(&sc, normal->handle);
    wm_scene_destroy_window(&sc, desktop->handle);
    assert_eq(sc.focused_win, 0u);
    assert_eq(wm_scene_hit_test(&sc, 10, 10, &hit), WM_HIT_NONE);
}

static void test_wm_layer_work_area(void)
{
    TEST_SUITE("wm_scene work area reservation and interaction cancel");
    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_close = rec_close,
    };
    wm_scene_t sc;
    wm_scene_init(&sc, 800, 600, &ops, &rec);
    wm_scene_set_form_factor_override(&sc, true, WM_FORM_DESKTOP);

    wm_window_t *normal = wm_scene_create_window(&sc, 0, 1, 300, 200,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "Normal");
    wm_scene_mark_mapped(&sc, normal->handle);
    normal->frame_x = 40;
    normal->frame_y = 20;

    /* Start dragging NORMAL titlebar */
    wm_scene_handle_pointer(&sc, 60, 30, 1u, 1u, 0);
    assert_eq(sc.interact_mode, WM_INTERACT_MOVE);

    /* Creating positive-zone TOP does not change work_top until mapped */
    wm_req_create_layer_surface_t bar_req = {
        .surface_id = 1, .width = 800, .height = 64, .flags = 0,
        .layer = WM_LAYER_TOP, .exclusive_zone = 64, .title = "Bar",
    };
    wm_window_t *bar = wm_scene_create_layer_window(&sc, 1, &bar_req);
    assert_not_null(bar);
    assert_eq(sc.work_top, 0u);

    /* Duplicate positive-zone TOP must fail */
    wm_req_create_layer_surface_t bar2_req = bar_req;
    bar2_req.surface_id = 2;
    assert_null(wm_scene_create_layer_window(&sc, 2, &bar2_req));

    /* Mapping TOP updates work_top, clamps NORMAL, cancels drag, damages full screen */
    wm_scene_clear_damage(&sc);
    wm_scene_mark_mapped(&sc, bar->handle);
    assert_eq(sc.work_top, 64u);
    assert_eq(normal->frame_y, 64);
    assert_eq(sc.interact_mode, WM_INTERACT_NONE);
    assert_eq(wm_scene_visible_frame(&sc, normal).y, 64);
    assert_true(sc.damage_count > 0u);
    wm_win_handle_t hit = 0;
    assert_eq(wm_scene_hit_test(&sc, 50, 63, &hit), WM_HIT_CLIENT);
    assert_eq(hit, bar->handle);

    /* Zero-zone TOP is allowed alongside positive-zone TOP */
    wm_req_create_layer_surface_t zbar_req = {
        .surface_id = 3, .width = 800, .height = 24, .flags = 0,
        .layer = WM_LAYER_TOP, .exclusive_zone = 0, .title = "ZeroBar",
    };
    wm_window_t *zbar = wm_scene_create_layer_window(&sc, 3, &zbar_req);
    assert_not_null(zbar);
    wm_scene_mark_mapped(&sc, zbar->handle);
    wm_scene_destroy_window(&sc, zbar->handle);

    /* Removing positive-zone TOP restores work_top=0 but keeps NORMAL's frame_y */
    wm_scene_destroy_window(&sc, bar->handle);
    assert_eq(sc.work_top, 0u);
    assert_eq(normal->frame_y, 64);

    /* Releasing mouse after cancelled close-press / resize must not trigger old op */
    wm_irect_t cb = wm_window_close_btn_rect(normal);
    wm_scene_handle_pointer(&sc, cb.x + 2, cb.y + 2, 1u, 1u, 0);
    assert_eq(sc.interact_mode, WM_INTERACT_CLOSE_PRESS);
    wm_window_t *bar_c = wm_scene_create_layer_window(&sc, 1, &bar_req);
    assert_not_null(bar_c);
    wm_scene_mark_mapped(&sc, bar_c->handle);
    assert_eq(sc.interact_mode, WM_INTERACT_NONE);
    rec.close_calls = 0;
    wm_scene_handle_pointer(&sc, cb.x + 2, cb.y + 2, 0u, 1u, 0);
    assert_eq(rec.close_calls, 0);
    wm_scene_destroy_window(&sc, bar_c->handle);

    /* Reusing a destroyed handle does not inherit role */
    wm_window_t *fresh = wm_scene_create_window(&sc, 5, 1, 200, 120,
                                                WM_SURFACE_FLAG_DECORATED, "Fresh");
    assert_not_null(fresh);
    assert_eq(fresh->layer, WM_LAYER_NORMAL);
    assert_eq(fresh->exclusive_zone, 0u);
    assert_false(fresh->passive);
}

static wm_req_create_layer_surface_v2_t make_v2_layer_req(uint32_t id, uint32_t w,
                                                          uint32_t h, uint32_t layer,
                                                          uint32_t anchor,
                                                          const char *title)
{
    wm_req_create_layer_surface_v2_t r;
    memset(&r, 0, sizeof(r));
    r.surface_id = id;
    r.width = w;
    r.height = h;
    r.layer = layer;
    if (title) {
        snprintf(r.title, sizeof(r.title), "%s", title);
    }
    r.anchor = anchor;
    r.keyboard_interactivity = WM_KEYBOARD_NONE;
    return r;
}

static wm_req_create_layer_surface_v2_t make_topbar_v2(uint32_t id)
{
    wm_req_create_layer_surface_v2_t r = make_v2_layer_req(
        id, 800u, 32u, WM_LAYER_TOP,
        WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
        "TopBar");
    r.exclusive_zone = 32u;
    r.zone_edge = WM_LAYER_ANCHOR_TOP;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    return r;
}

static wm_req_create_layer_surface_v2_t make_taskbar_v2(uint32_t id)
{
    wm_req_create_layer_surface_v2_t r = make_v2_layer_req(
        id, 800u, 96u, WM_LAYER_TOP,
        WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
        "TaskBar");
    r.exclusive_zone = 96u;
    r.zone_edge = WM_LAYER_ANCHOR_BOTTOM;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    return r;
}

static wm_req_create_layer_surface_v2_t make_content_v2(uint32_t id)
{
    wm_req_create_layer_surface_v2_t r = make_v2_layer_req(
        id, 800u, 472u, WM_LAYER_NORMAL,
        WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT |
            WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT,
        "Content");
    r.margin_top = 32u;
    r.margin_bottom = 96u;
    r.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;
    return r;
}

static void test_wm_layer_v2_geometry(void)
{
    TEST_SUITE("wm_scene v2 anchor/margin geometry and fixed size");
    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
    };
    wm_scene_t sc;
    wm_scene_init(&sc, 800, 600, &ops, &rec);

    wm_req_create_layer_surface_v2_t top_req = make_topbar_v2(1u);
    wm_req_create_layer_surface_v2_t task_req = make_taskbar_v2(2u);
    wm_req_create_layer_surface_v2_t content_req = make_content_v2(3u);
    assert_eq(wm_scene_validate_layer_v2(&sc, &top_req), 0);
    assert_eq(wm_scene_validate_layer_v2(&sc, &task_req), 0);
    wm_window_t *top = wm_scene_create_layer_window_v2(&sc, 0u, &top_req);
    wm_window_t *task = wm_scene_create_layer_window_v2(&sc, 1u, &task_req);
    assert_not_null(top);
    assert_not_null(task);
    wm_scene_mark_mapped(&sc, top->handle);
    wm_scene_mark_mapped(&sc, task->handle);

    wm_window_t *content = wm_scene_create_layer_window_v2(&sc, 2u, &content_req);
    assert_not_null(content);
    wm_irect_t fr = wm_window_frame_rect(top);
    assert_eq(fr.x, 0); assert_eq(fr.y, 0);
    assert_eq(fr.w, 800); assert_eq(fr.h, 32);
    fr = wm_window_frame_rect(task);
    assert_eq(fr.x, 0); assert_eq(fr.y, 504);
    assert_eq(fr.w, 800); assert_eq(fr.h, 96);
    fr = wm_window_frame_rect(content);
    assert_eq(fr.x, 0); assert_eq(fr.y, 32);
    assert_eq(fr.w, 800); assert_eq(fr.h, 472);

    /* Unanchored OVERLAY is centered with floor division. */
    wm_req_create_layer_surface_v2_t ov_req =
        make_v2_layer_req(4u, 121u, 81u, WM_LAYER_OVERLAY, 0u, "Ov");
    assert_eq(wm_scene_validate_layer_v2(&sc, &ov_req), 0);
    wm_window_t *ov = wm_scene_create_layer_window_v2(&sc, 3u, &ov_req);
    assert_not_null(ov);
    assert_eq(ov->frame_x, (800 - 121) / 2);
    assert_eq(ov->frame_y, (600 - 81) / 2);

    /* Single-edge anchors offset from their edge by margin. */
    wm_req_create_layer_surface_v2_t ov2_req =
        make_v2_layer_req(5u, 100u, 50u, WM_LAYER_OVERLAY,
                          WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT, "Ov2");
    ov2_req.margin_top = 10u;
    ov2_req.margin_left = 20u;
    assert_eq(wm_scene_validate_layer_v2(&sc, &ov2_req), 0);
    wm_window_t *ov2 = wm_scene_create_layer_window_v2(&sc, 4u, &ov2_req);
    assert_not_null(ov2);
    assert_eq(ov2->frame_x, 20);
    assert_eq(ov2->frame_y, 10);

    wm_req_create_layer_surface_v2_t ov3_req =
        make_v2_layer_req(6u, 100u, 50u, WM_LAYER_OVERLAY,
                          WM_LAYER_ANCHOR_BOTTOM | WM_LAYER_ANCHOR_RIGHT, "Ov3");
    ov3_req.margin_bottom = 7u;
    ov3_req.margin_right = 9u;
    assert_eq(wm_scene_validate_layer_v2(&sc, &ov3_req), 0);
    wm_window_t *ov3 = wm_scene_create_layer_window_v2(&sc, 5u, &ov3_req);
    assert_not_null(ov3);
    assert_eq(ov3->frame_x, 800 - 100 - 9);
    assert_eq(ov3->frame_y, 600 - 50 - 7);

    /* Partially anchored NORMAL: anchored axis stays at the edge, the other
     * uses work-area cascade and is clamped inside the screen. */
    wm_req_create_layer_surface_v2_t part_req =
        make_v2_layer_req(7u, 200u, 100u, WM_LAYER_NORMAL, WM_LAYER_ANCHOR_LEFT, "Part");
    part_req.margin_left = 15u;
    assert_eq(wm_scene_validate_layer_v2(&sc, &part_req), 0);
    wm_window_t *part = wm_scene_create_layer_window_v2(&sc, 6u, &part_req);
    assert_not_null(part);
    assert_eq(part->frame_x, 15);
    assert_true(part->frame_y >= 32 && part->frame_y <= 600 - 96 - WM_SSD_TITLE_H);

    /* Invalid static requests (out of screen / double-anchor mismatch) are
     * rejected by scene validation without mutating the scene. */
    uint32_t before_damage = (uint32_t)sc.damage_count;
    uint32_t before_cascade = sc.cascade_idx;
    wm_win_handle_t before_focus = sc.focused_win;
    wm_win_handle_t before_hover = sc.hovered_win;
    wm_req_create_layer_surface_v2_t bad = content_req;
    bad.surface_id = 8u;
    bad.width = 801u;
    assert_eq(wm_scene_validate_layer_v2(&sc, &bad), -1);
    assert_null(wm_scene_create_layer_window_v2(&sc, 7u, &bad));
    bad = make_v2_layer_req(9u, 800u, 601u, WM_LAYER_TOP,
                            WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
                            "Bad");
    assert_eq(wm_scene_validate_layer_v2(&sc, &bad), -1);
    assert_eq((uint32_t)sc.damage_count, before_damage);
    assert_eq(sc.cascade_idx, before_cascade);
    assert_eq(sc.focused_win, before_focus);
    assert_eq(sc.hovered_win, before_hover);

    /* v2 surfaces are fixed-size: commit size changes are ignored. */
    wm_scene_apply_commit_size(&sc, content->handle, 900u, 500u);
    assert_eq(content->content_w, 800u);
    assert_eq(content->content_h, 472u);
    wm_scene_apply_commit_size(&sc, top->handle, 100u, 20u);
    assert_eq(top->content_w, 800u);
    assert_eq(top->content_h, 32u);
}

static void test_wm_layer_v2_work_area(void)
{
    TEST_SUITE("wm_scene v2 multi-edge work area and reservation precheck");
    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
    };
    wm_scene_t sc;
    wm_scene_init(&sc, 800, 600, &ops, &rec);
    wm_scene_set_form_factor_override(&sc, true, WM_FORM_DESKTOP);

    wm_req_create_layer_surface_v2_t top_req = make_topbar_v2(1u);
    wm_req_create_layer_surface_v2_t task_req = make_taskbar_v2(2u);
    wm_window_t *top = wm_scene_create_layer_window_v2(&sc, 0u, &top_req);
    wm_window_t *task = wm_scene_create_layer_window_v2(&sc, 1u, &task_req);
    assert_not_null(top);
    assert_not_null(task);
    wm_irect_t wa = wm_scene_work_area(&sc);
    assert_eq(wa.x, 0); assert_eq(wa.y, 0);
    assert_eq(wa.w, 800); assert_eq(wa.h, 600);
    assert_eq(sc.work_top, 0u);
    assert_eq(sc.work_bottom, 0u);

    /* Same-edge conflict is rejected and mutates nothing. */
    wm_req_create_layer_surface_v2_t dup = make_topbar_v2(3u);
    uint32_t before_damage = (uint32_t)sc.damage_count;
    uint32_t before_cascade = sc.cascade_idx;
    assert_eq(wm_scene_validate_layer_v2(&sc, &dup), -1);
    assert_null(wm_scene_create_layer_window_v2(&sc, 2u, &dup));
    assert_eq((uint32_t)sc.damage_count, before_damage);
    assert_eq(sc.cascade_idx, before_cascade);

    wm_window_t *normal = wm_scene_create_window(&sc, 3u, 1u, 300u, 200u,
                                                 WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                                 "Normal");
    assert_not_null(normal);
    normal->frame_x = 40;
    normal->frame_y = 10;
    wm_scene_mark_mapped(&sc, normal->handle);
    wm_scene_handle_pointer(&sc, 50, 20, 1u, 1u, 0);
    assert_eq(sc.interact_mode, WM_INTERACT_MOVE);

    wm_scene_clear_damage(&sc);
    wm_scene_mark_mapped(&sc, top->handle);
    assert_eq(sc.work_top, 32u);
    assert_eq(sc.work_bottom, 0u);
    wa = wm_scene_work_area(&sc);
    assert_eq(wa.x, 0); assert_eq(wa.y, 32);
    assert_eq(wa.w, 800); assert_eq(wa.h, 568);
    assert_eq(normal->frame_y, 32);
    assert_eq(sc.interact_mode, WM_INTERACT_NONE);
    assert_true(sc.damage_count > 0u);

    wm_scene_mark_mapped(&sc, task->handle);
    assert_eq(sc.work_bottom, 96u);
    wa = wm_scene_work_area(&sc);
    assert_eq(wa.x, 0); assert_eq(wa.y, 32);
    assert_eq(wa.w, 800); assert_eq(wa.h, 472);

    /* Visible frame and hit test clip NORMAL to the work area. */
    wm_req_create_layer_surface_v2_t content_req = make_content_v2(4u);
    wm_window_t *content = wm_scene_create_layer_window_v2(&sc, 4u, &content_req);
    assert_not_null(content);
    wm_scene_mark_mapped(&sc, content->handle);
    wm_irect_t vf = wm_scene_visible_frame(&sc, content);
    assert_eq(vf.x, 0); assert_eq(vf.y, 32);
    assert_eq(vf.w, 800); assert_eq(vf.h, 472);
    wm_win_handle_t hit = 0;
    assert_eq(wm_scene_hit_test(&sc, 10, 10, &hit), WM_HIT_CLIENT);
    assert_eq(hit, top->handle);
    assert_eq(wm_scene_hit_test(&sc, 10, 550, &hit), WM_HIT_CLIENT);
    assert_eq(hit, task->handle);
    assert_eq(wm_scene_hit_test(&sc, 10, 40, &hit), WM_HIT_CLIENT);
    assert_eq(hit, content->handle);

    /* Extra left/right reservation clips fixed content without moving it;
     * removing the reservation restores the visible range. */
    wm_req_create_layer_surface_v2_t left_req =
        make_v2_layer_req(5u, 120u, 600u, WM_LAYER_TOP,
                          WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM,
                          "LeftDock");
    left_req.exclusive_zone = 120u;
    left_req.zone_edge = WM_LAYER_ANCHOR_LEFT;
    assert_eq(wm_scene_validate_layer_v2(&sc, &left_req), 0);
    wm_window_t *left = wm_scene_create_layer_window_v2(&sc, 5u, &left_req);
    assert_not_null(left);
    wm_scene_mark_mapped(&sc, left->handle);
    assert_eq(sc.work_left, 120u);
    wa = wm_scene_work_area(&sc);
    assert_eq(wa.x, 120); assert_eq(wa.y, 32);
    assert_eq(wa.w, 680); assert_eq(wa.h, 472);
    assert_eq(content->frame_x, 0);
    vf = wm_scene_visible_frame(&sc, content);
    assert_eq(vf.x, 120); assert_eq(vf.y, 32);
    assert_eq(vf.w, 680); assert_eq(vf.h, 472);
    wm_scene_destroy_window(&sc, left->handle);
    assert_eq(sc.work_left, 0u);
    vf = wm_scene_visible_frame(&sc, content);
    assert_eq(vf.x, 0); assert_eq(vf.w, 800);
    wm_scene_destroy_window(&sc, content->handle);

    /* Drag/resize use the work-area bounds. */
    wm_scene_handle_pointer(&sc, normal->frame_x + 10, normal->frame_y + 10, 1u, 1u, 0);
    assert_eq(sc.interact_mode, WM_INTERACT_MOVE);
    wm_scene_handle_pointer(&sc, normal->frame_x + 10, 0, 1u, 0, 0);
    assert_true(normal->frame_y >= 32);
    wm_scene_handle_pointer(&sc, 0, 0, 0u, 1u, 0);
    wm_irect_t rgr = wm_window_resize_grip_rect(normal);
    wm_scene_handle_pointer(&sc, rgr.x + 4, rgr.y + 4, 1u, 1u, 0);
    wm_scene_handle_pointer(&sc, rgr.x + 2000, rgr.y + 2000, 1u, 0, 0);
    assert_true(rec.last_cfg.height <= 472u);
    wm_scene_handle_pointer(&sc, 0, 0, 0u, 1u, 0);

    /* Destroying mapped reservation restores the extended work area. */
    wm_scene_destroy_window(&sc, top->handle);
    assert_eq(sc.work_top, 0u);
    assert_eq(sc.work_bottom, 96u);
    wm_scene_destroy_window(&sc, task->handle);
    assert_eq(sc.work_bottom, 0u);
    wa = wm_scene_work_area(&sc);
    assert_eq(wa.y, 0); assert_eq(wa.h, 600);

    /* Combined height boundary: 32 + 96 = 128; H=217 -> 89 reject, H=218 -> 90 accept. */
    wm_scene_t sc_min;
    wm_scene_init(&sc_min, 800, 217, &ops, &rec);
    wm_req_create_layer_surface_v2_t min_top = make_topbar_v2(1u);
    wm_req_create_layer_surface_v2_t min_bot = make_taskbar_v2(2u);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_min, 0u, &min_top));
    assert_eq(wm_scene_validate_layer_v2(&sc_min, &min_bot), -1);
    assert_null(wm_scene_create_layer_window_v2(&sc_min, 1u, &min_bot));
    wm_scene_init(&sc_min, 800, 218, &ops, &rec);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_min, 0u, &min_top));
    assert_eq(wm_scene_validate_layer_v2(&sc_min, &min_bot), 0);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_min, 1u, &min_bot));

    /* Combined width boundary: left 32 + right 127 = 159; W=258 -> 99 reject, W=259 -> 100 accept. */
    wm_scene_t sc_w;
    wm_scene_init(&sc_w, 258, 600, &ops, &rec);
    wm_req_create_layer_surface_v2_t l_req =
        make_v2_layer_req(1u, 32u, 600u, WM_LAYER_TOP,
                          WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM,
                          "L");
    l_req.exclusive_zone = 32u;
    l_req.zone_edge = WM_LAYER_ANCHOR_LEFT;
    wm_req_create_layer_surface_v2_t r_req =
        make_v2_layer_req(2u, 127u, 600u, WM_LAYER_TOP,
                          WM_LAYER_ANCHOR_RIGHT | WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_BOTTOM,
                          "R");
    r_req.exclusive_zone = 127u;
    r_req.zone_edge = WM_LAYER_ANCHOR_RIGHT;
    assert_not_null(wm_scene_create_layer_window_v2(&sc_w, 0u, &l_req));
    assert_eq(wm_scene_validate_layer_v2(&sc_w, &r_req), -1);
    assert_null(wm_scene_create_layer_window_v2(&sc_w, 1u, &r_req));
    wm_scene_init(&sc_w, 259, 600, &ops, &rec);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_w, 0u, &l_req));
    assert_eq(wm_scene_validate_layer_v2(&sc_w, &r_req), 0);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_w, 1u, &r_req));

    /* Legacy positive TOP shares the top edge with v2 reservations. */
    wm_scene_t sc_legacy;
    wm_scene_init(&sc_legacy, 800, 600, &ops, &rec);
    wm_req_create_layer_surface_t v1_top = {
        .surface_id = 1u, .width = 800u, .height = 32u, .flags = 0u,
        .layer = WM_LAYER_TOP, .exclusive_zone = 32u, .title = "LegacyTop",
    };
    wm_window_t *lt = wm_scene_create_layer_window(&sc_legacy, 0u, &v1_top);
    assert_not_null(lt);
    assert_eq(wm_scene_validate_layer_v2(&sc_legacy, &task_req), 0);
    wm_window_t *vb = wm_scene_create_layer_window_v2(&sc_legacy, 1u, &task_req);
    assert_not_null(vb);
    assert_eq(wm_scene_validate_layer_v2(&sc_legacy, &top_req), -1);
    assert_null(wm_scene_create_layer_window_v2(&sc_legacy, 2u, &top_req));
    wm_scene_mark_mapped(&sc_legacy, lt->handle);
    wm_scene_mark_mapped(&sc_legacy, vb->handle);
    assert_eq(sc_legacy.work_top, 32u);
    assert_eq(sc_legacy.work_bottom, 96u);

    /* Unmapped reservation occupies the edge slot; destroy releases it. */
    v1_top.surface_id = 3u;
    wm_scene_t sc_unmapped;
    wm_scene_init(&sc_unmapped, 800, 600, &ops, &rec);
    wm_window_t *u1 = wm_scene_create_layer_window_v2(&sc_unmapped, 0u, &top_req);
    assert_not_null(u1);
    assert_eq(wm_scene_validate_layer_v2(&sc_unmapped, &dup), -1);
    assert_eq(sc_unmapped.work_top, 0u);
    wm_scene_destroy_window(&sc_unmapped, u1->handle);
    assert_eq(wm_scene_validate_layer_v2(&sc_unmapped, &dup), 0);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_unmapped, 1u, &dup));

    /* Reverse order: v2 bottom first then legacy top still succeeds. */
    wm_scene_t sc_rev;
    wm_scene_init(&sc_rev, 800, 600, &ops, &rec);
    assert_not_null(wm_scene_create_layer_window_v2(&sc_rev, 0u, &task_req));
    v1_top.exclusive_zone = 32u;
    v1_top.height = 32u;
    assert_not_null(wm_scene_create_layer_window(&sc_rev, 1u, &v1_top));
    v1_top.surface_id = 4u;
    assert_null(wm_scene_create_layer_window(&sc_rev, 2u, &v1_top));
}

static void test_wm_layer_v2_focus_keyboard(void)
{
    TEST_SUITE("wm_scene v2 keyboard interactivity and focus fallback");
    scene_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_scene_ops_t ops = {
        .emit_configure = rec_configure,
        .emit_key = rec_key,
        .emit_pointer = rec_pointer,
        .emit_focus = rec_focus,
        .emit_grab_state = rec_grab,
        .emit_close = rec_close,
    };
    wm_scene_t sc;
    wm_scene_init(&sc, 800, 600, &ops, &rec);

    /* keyboard=none TOP: pointer works, no focus, no grab. */
    wm_req_create_layer_surface_v2_t none_req =
        make_v2_layer_req(1u, 800u, 32u, WM_LAYER_TOP,
                          WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT,
                          "NoKb");
    assert_eq(wm_scene_validate_layer_v2(&sc, &none_req), 0);
    wm_window_t *none_bar = wm_scene_create_layer_window_v2(&sc, 0u, &none_req);
    assert_not_null(none_bar);
    wm_scene_mark_mapped(&sc, none_bar->handle);
    assert_eq(sc.focused_win, 0u);
    assert_eq(wm_scene_request_grab(&sc, none_bar->handle, WM_GRAB_KEYBOARD, 0), -1);
    rec.pointer_calls = 0;
    wm_scene_handle_pointer(&sc, 50, 10, 1u, 1u, 0);
    assert_true(rec.pointer_calls > 0);
    assert_eq(sc.focused_win, 0u);
    wm_scene_handle_pointer(&sc, 50, 10, 0u, 1u, 0);
    wm_scene_destroy_window(&sc, none_bar->handle);

    /* on_demand TOP: focuses when unfocused, does not steal NORMAL focus,
     * click focuses and allows grab. */
    wm_scene_t sc2;
    wm_scene_init(&sc2, 800, 600, &ops, &rec);
    wm_req_create_layer_surface_v2_t od1 = make_topbar_v2(1u);
    wm_window_t *bar1 = wm_scene_create_layer_window_v2(&sc2, 0u, &od1);
    assert_not_null(bar1);
    wm_scene_mark_mapped(&sc2, bar1->handle);
    assert_eq(sc2.focused_win, bar1->handle);

    wm_window_t *normal = wm_scene_create_window(&sc2, 1u, 1u, 200u, 150u,
                                                 WM_SURFACE_FLAG_DECORATED, "Norm");
    assert_not_null(normal);
    wm_scene_mark_mapped(&sc2, normal->handle);
    assert_eq(sc2.focused_win, normal->handle);

    wm_req_create_layer_surface_v2_t od2 = make_topbar_v2(2u);
    od2.exclusive_zone = 0u;
    od2.zone_edge = 0u;
    wm_window_t *bar2 = wm_scene_create_layer_window_v2(&sc2, 2u, &od2);
    assert_not_null(bar2);
    wm_scene_mark_mapped(&sc2, bar2->handle);
    assert_eq(sc2.focused_win, normal->handle);

    rec.pointer_calls = 0;
    wm_scene_handle_pointer(&sc2, 100, 10, 1u, 1u, 0);
    assert_eq(sc2.focused_win, bar2->handle);
    assert_true(rec.pointer_calls > 0);
    assert_eq(wm_scene_request_grab(&sc2, bar2->handle,
                                    WM_GRAB_POINTER | WM_GRAB_KEYBOARD, 0), 0);
    assert_eq(rec.last_grab.active, 1u);
    assert_eq(wm_scene_request_grab(&sc2, bar2->handle, 0u, 0), 0);
    wm_scene_handle_pointer(&sc2, 100, 10, 0u, 1u, 0);
    wm_scene_destroy_window(&sc2, bar1->handle);
    wm_scene_destroy_window(&sc2, bar2->handle);
    wm_scene_destroy_window(&sc2, normal->handle);

    /* exclusive TOP takes focus on first map, then can lose focus on click. */
    wm_scene_t sc3;
    wm_scene_init(&sc3, 800, 600, &ops, &rec);
    wm_window_t *norm3 = wm_scene_create_window(&sc3, 0u, 1u, 300u, 200u,
                                                WM_SURFACE_FLAG_DECORATED, "Norm3");
    assert_not_null(norm3);
    wm_scene_mark_mapped(&sc3, norm3->handle);
    assert_eq(sc3.focused_win, norm3->handle);
    wm_req_create_layer_surface_v2_t ex = make_topbar_v2(1u);
    ex.keyboard_interactivity = WM_KEYBOARD_EXCLUSIVE;
    wm_window_t *ex_bar = wm_scene_create_layer_window_v2(&sc3, 1u, &ex);
    assert_not_null(ex_bar);
    wm_scene_mark_mapped(&sc3, ex_bar->handle);
    assert_eq(sc3.focused_win, ex_bar->handle);
    wm_scene_handle_pointer(&sc3, 50, 100, 1u, 1u, 0);
    assert_eq(sc3.focused_win, norm3->handle);
    wm_scene_handle_pointer(&sc3, 50, 100, 0u, 1u, 0);

    /* Destroy focus fallback order: NORMAL/OVERLAY -> interactive TOP ->
     * legacy active BACKGROUND -> 0. Passive background is excluded. */
    wm_scene_t sc4;
    wm_scene_init(&sc4, 800, 600, &ops, &rec);
    wm_req_create_layer_surface_t wp_req = {
        .surface_id = 10u, .width = 800u, .height = 600u, .flags = 0u,
        .layer = WM_LAYER_BACKGROUND, .exclusive_zone = 0u, .title = "WP",
    };
    wm_window_t *wp = wm_scene_create_layer_window(&sc4, 0u, &wp_req);
    assert_not_null(wp);
    wm_scene_mark_mapped(&sc4, wp->handle);
    wm_window_t *desktop = wm_scene_create_window(&sc4, 1u, 1u, 800u, 600u,
                                                  WM_SURFACE_FLAG_BACKGROUND, "Desk");
    assert_not_null(desktop);
    wm_window_t *normal4 = wm_scene_create_window(&sc4, 2u, 1u, 200u, 150u,
                                                  WM_SURFACE_FLAG_DECORATED, "Norm4");
    assert_not_null(normal4);
    wm_req_create_layer_surface_v2_t od4 = make_topbar_v2(4u);
    wm_window_t *top4 = wm_scene_create_layer_window_v2(&sc4, 3u, &od4);
    assert_not_null(top4);
    wm_scene_mark_mapped(&sc4, desktop->handle);
    assert_eq(sc4.focused_win, desktop->handle);
    wm_scene_mark_mapped(&sc4, normal4->handle);
    assert_eq(sc4.focused_win, normal4->handle);
    wm_scene_mark_mapped(&sc4, top4->handle);
    assert_eq(sc4.focused_win, normal4->handle);

    wm_scene_destroy_window(&sc4, normal4->handle);
    assert_eq(sc4.focused_win, top4->handle);
    wm_scene_destroy_window(&sc4, top4->handle);
    assert_eq(sc4.focused_win, desktop->handle);
    wm_scene_destroy_window(&sc4, desktop->handle);
    assert_eq(sc4.focused_win, 0u);

    /* Clicking empty space selects topmost interactive TOP, else clears. */
    wm_scene_handle_pointer(&sc4, 400, 300, 1u, 1u, 0);
    assert_eq(sc4.focused_win, 0u);
    wm_req_create_layer_surface_v2_t od5 = make_topbar_v2(5u);
    wm_window_t *top5 = wm_scene_create_layer_window_v2(&sc4, 4u, &od5);
    assert_not_null(top5);
    wm_scene_mark_mapped(&sc4, top5->handle);
    wm_scene_set_focus(&sc4, 0);
    assert_eq(sc4.focused_win, 0u);
    wm_scene_handle_pointer(&sc4, 400, 300, 0u, 1u, 0);
    wm_scene_handle_pointer(&sc4, 400, 300, 1u, 1u, 0);
    assert_eq(sc4.focused_win, top5->handle);
    wm_scene_handle_pointer(&sc4, 400, 300, 0u, 1u, 0);
    wm_scene_destroy_window(&sc4, top5->handle);
    assert_eq(sc4.focused_win, 0u);
    wm_scene_handle_pointer(&sc4, 400, 300, 1u, 1u, 0);
    assert_eq(sc4.focused_win, 0u);
}

static int connect_raw_unix(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void test_wm_layer_server_unix(void)
{
    TEST_SUITE("wm_server unix layer negotiation, validation, attach, and cleanup");
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/os01_wm_layer_%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 800, 600);
    assert_eq(wm_server_listen(srv, sock_path), 0);

    int fd_a = connect_raw_unix(sock_path);
    int fd_b = connect_raw_unix(sock_path);
    int fd_no_cap = connect_raw_unix(sock_path);
    assert_true(fd_a >= 0 && fd_b >= 0 && fd_no_cap >= 0);
    wm_server_accept_pending(srv);

    uint8_t wbuf[256], rbuf[256];
    size_t wlen = 0, rcons = 0;
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    wm_evt_welcome_t wel;
    wm_evt_error_t err;

    /* 1. Client without WM_CAP_LAYERS does not receive it and gets PERMISSION */
    wm_req_hello_t h_nocap = { .client_version = WM_PROTO_VERSION, .capabilities = WM_CAP_SHM_FD };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &h_nocap, sizeof(h_nocap), &wlen), 0);
    assert_eq(send(fd_no_cap, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);
    ssize_t rn = recv(fd_no_cap, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_WELCOME);
    memcpy(&wel, rpay, sizeof(wel));
    assert_eq((wel.capabilities & WM_CAP_LAYERS), 0u);

    wm_req_create_layer_surface_t req;
    memset(&req, 0, sizeof(req));
    req.surface_id = 1u;
    req.width = 800u;
    req.height = 32u;
    req.layer = WM_LAYER_TOP;
    req.exclusive_zone = 32u;
    memcpy(req.title, "Bar", 4u);
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                    &req, sizeof(req), &wlen), 0);
    assert_eq(send(fd_no_cap, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);
    rn = recv(fd_no_cap, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_PROTOCOL);
    assert_eq(err.req_type, WM_REQ_CREATE_LAYER_SURFACE);

    /* 2. Negotiate WM_CAP_LAYERS for fd_a and fd_b */
    wm_req_hello_t h_cap = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD | WM_CAP_LAYERS,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &h_cap, sizeof(h_cap), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&wel, rpay, sizeof(wel));
    assert_eq((wel.capabilities & WM_CAP_LAYERS), WM_CAP_LAYERS);
    assert_true((wel.capabilities & WM_CAP_SHM_FD) != 0u);
    assert_true((wel.capabilities & WM_CAP_CLIPBOARD) != 0u);
    rn = recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);

    /* 3. Bad lengths (87/89 -> INVALID_ARG), non-zero header object_id (PROTOCOL), invalid field, legacy reserved!=0 */
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                    &req, 87u, &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_ARG);

    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                    &req, 89u, &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_ARG);

    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 99u,
                                    &req, sizeof(req), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_PROTOCOL);

    wm_req_create_surface_t legacy_bad;
    memset(&legacy_bad, 0, sizeof(legacy_bad));
    legacy_bad.surface_id = 50u;
    legacy_bad.width = 100u;
    legacy_bad.height = 100u;
    legacy_bad.reserved0 = 1u;
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_SURFACE, 0u,
                                    &legacy_bad, sizeof(legacy_bad), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_ARG);

    /* 4. Segmented write of valid TOP creates window only when complete, unmapped */
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                    &req, sizeof(req), &wlen), 0);
    assert_eq(send(fd_a, wbuf, 20u, 0), 20);
    pump_server_clients(srv, 2);
    assert_eq(srv->scene.z_count, 0u);
    assert_eq(send(fd_a, wbuf + 20u, wlen - 20u, 0), (ssize_t)(wlen - 20u));
    pump_server_clients(srv, 2);
    assert_eq(srv->scene.z_count, 1u);
    assert_eq(srv->scene.work_top, 0u);
    wm_window_t *bar = wm_scene_find_by_client_surface(&srv->scene, 0u, 1u);
    assert_not_null(bar);
    assert_false(bar->mapped);
    wm_win_handle_t bar_h = bar->handle;

    /* Duplicate surface_id on same client -> PROTOCOL */
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_PROTOCOL);

    /* Same surface_id=1 on fd_b works independently; cross-client destroy fails */
    wm_req_create_layer_surface_t b_norm = {
        .surface_id = 1u, .width = 100u, .height = 100u,
        .flags = WM_SURFACE_FLAG_DECORATED, .layer = WM_LAYER_NORMAL, .exclusive_zone = 0u,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_LAYER_SURFACE, 0u,
                                    &b_norm, sizeof(b_norm), &wlen), 0);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    assert_eq(srv->scene.z_count, 2u);

    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_DESTROY_SURFACE, 99u,
                                    NULL, 0u, &wlen), 0);
    assert_eq(send(fd_b, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_b, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_OBJECT);

    /* 5. Wrong-size ATTACH_SHM_FD (800x31 on 800x32 TOP) rejected, fd closed */
    uint32_t bad_bytes = 800u * 31u * 4u;
    int mfd_bad = memfd_create("bad_bar", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(mfd_bad >= 0);
    assert_eq(ftruncate(mfd_bad, bad_bytes), 0);
    assert_eq(fcntl(mfd_bad, F_ADD_SEALS, F_SEAL_SHRINK), 0);

    wm_req_attach_shm_t att_bad;
    memset(&att_bad, 0, sizeof(att_bad));
    att_bad.buffer_id = 0u;
    att_bad.buffer_gen = 1u;
    att_bad.width = 800u;
    att_bad.height = 31u;
    att_bad.stride = 800u * 4u;
    att_bad.format = WM_FORMAT_XRGB8888;
    att_bad.byte_size = bad_bytes;
    assert_eq(send_raw_frame_opt_fd(fd_a, WM_REQ_ATTACH_SHM_FD, 1u,
                                    &att_bad, sizeof(att_bad), mfd_bad), 0);
    close(mfd_bad);
    pump_server_clients(srv, 3);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(err.req_type, WM_REQ_ATTACH_SHM_FD);
    assert_eq(srv->clients[0].rx_fd_count, 0u);
    assert_null(wm_server_get_active_slot(srv, bar_h));

    /* Valid 800x32 attach + commit maps TOP and sets work_top=32 */
    uint32_t good_bytes = 800u * 32u * 4u;
    int mfd_ok = memfd_create("ok_bar", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(mfd_ok >= 0);
    assert_eq(ftruncate(mfd_ok, good_bytes), 0);
    assert_eq(fcntl(mfd_ok, F_ADD_SEALS, F_SEAL_SHRINK), 0);
    wm_req_attach_shm_t att_ok = att_bad;
    att_ok.height = 32u;
    att_ok.byte_size = good_bytes;
    assert_eq(send_raw_frame_opt_fd(fd_a, WM_REQ_ATTACH_SHM_FD, 1u,
                                    &att_ok, sizeof(att_ok), mfd_ok), 0);
    close(mfd_ok);
    wm_req_commit_t cmt = { .buffer_id = 0u, .buffer_gen = 1u, .flags = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_COMMIT, 1u,
                                    &cmt, sizeof(cmt), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);
    assert_eq(srv->scene.work_top, 32u);
    assert_not_null(wm_server_get_active_slot(srv, bar_h));
    uint32_t original_gen = wm_server_get_active_slot(srv, bar_h)->buffer_gen;

    /* Subsequent wrong-size ATTACH_SHM_FD leaves active slot and work_top intact */
    int mfd_bad2 = memfd_create("bad_bar2", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(mfd_bad2 >= 0);
    assert_eq(ftruncate(mfd_bad2, bad_bytes), 0);
    assert_eq(fcntl(mfd_bad2, F_ADD_SEALS, F_SEAL_SHRINK), 0);
    att_bad.buffer_gen = 2u;
    assert_eq(send_raw_frame_opt_fd(fd_a, WM_REQ_ATTACH_SHM_FD, 1u,
                                    &att_bad, sizeof(att_bad), mfd_bad2), 0);
    close(mfd_bad2);
    pump_server_clients(srv, 3);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(err.req_type, WM_REQ_ATTACH_SHM_FD);
    assert_eq(srv->scene.work_top, 32u);
    assert_eq(wm_server_get_active_slot(srv, bar_h)->buffer_gen, original_gen);

    /* Connection remains usable (PING/PONG) after error */
    wm_req_ping_t ping = { .serial = 77u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_PING, 0u,
                                    &ping, sizeof(ping), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 2);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_PONG);

    /* Disconnect fd_a clears work_top */
    close(fd_a);
    pump_server_clients(srv, 3);
    assert_eq(srv->scene.work_top, 0u);

    close(fd_b);
    close(fd_no_cap);
    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);
}


static void test_wm_idl_roundtrip_all(void) {
    TEST_SUITE("wm_proto IDL roundtrip all 28 messages");
    size_t meta_count = 0;
    const wm_proto_msg_meta_t *tbl = wm_proto_msg_meta_table(&meta_count);
    assert_not_null(tbl);
    assert_eq(meta_count, 44u);

    uint8_t buf[WM_V2_MAX_PAYLOAD_BYTES + 64u];
    size_t out_len = 0, consumed = 0;
    wm_msg_hdr_t hdr;
    const uint8_t *pay = NULL;

    /* 1. REQ_HELLO */
    {
        wm_req_hello_t in = { .client_version = 2u, .capabilities = WM_CAP_SHM_FD | WM_CAP_LAYERS, .reserved0 = 0, .reserved1 = 0 };
        wm_req_hello_t out;
        assert_eq(wm_proto_encode_req_hello(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(hdr.type, WM_REQ_HELLO);
        assert_eq(wm_proto_decode_req_hello(pay, hdr.length, &out), 0);
        assert_eq(out.client_version, 2u);
        assert_eq(out.capabilities, in.capabilities);
    }
    /* 2. REQ_CREATE_SURFACE */
    {
        wm_req_create_surface_t in;
        memset(&in, 0, sizeof(in));
        in.surface_id = 1u; in.width = 640u; in.height = 480u; in.flags = WM_SURFACE_FLAG_DECORATED;
        memcpy(in.title, "Win1", 5u);
        wm_req_create_surface_t out;
        assert_eq(wm_proto_encode_req_create_surface(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_create_surface(pay, hdr.length, &out), 0);
        assert_eq(out.surface_id, 1u);
        assert_eq(strcmp(out.title, "Win1"), 0);
    }
    /* 3. REQ_DESTROY_SURFACE (empty body) */
    {
        assert_eq(wm_proto_encode_req_destroy_surface(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(hdr.object_id, 7u);
        assert_eq(hdr.length, 0u);
        assert_eq(wm_proto_decode_req_destroy_surface(pay, hdr.length), 0);
    }
    /* 4. REQ_SET_TITLE */
    {
        wm_req_set_title_t in;
        memset(&in, 0, sizeof(in));
        memcpy(in.title, "Renamed", 8u);
        wm_req_set_title_t out;
        assert_eq(wm_proto_encode_req_set_title(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_set_title(pay, hdr.length, &out), 0);
        assert_eq(strcmp(out.title, "Renamed"), 0);
    }
    /* 5. REQ_ATTACH_SHM */
    {
        wm_req_attach_shm_t in;
        memset(&in, 0, sizeof(in));
        in.buffer_id = 0u; in.buffer_gen = 3u; in.width = 100u; in.height = 50u;
        in.stride = 400u; in.format = WM_FORMAT_XRGB8888; in.byte_size = 20000u;
        memcpy(in.shm_name, "/wm_test_1", 11u);
        wm_req_attach_shm_t out;
        assert_eq(wm_proto_encode_req_attach_shm(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_attach_shm(pay, hdr.length, &out), 0);
        assert_eq(out.buffer_gen, 3u);
        assert_eq(strcmp(out.shm_name, "/wm_test_1"), 0);
    }
    /* 6. REQ_DAMAGE (variable tail) */
    {
        wm_req_damage_t in = { .count = 2u, .reserved = 0u };
        wm_rect_t rects[2] = { { 1, 2, 3, 4 }, { 10, 20, 30, 40 } };
        wm_req_damage_view_t out;
        assert_eq(wm_proto_encode_req_damage(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, rects, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_damage(pay, hdr.length, &out), 0);
        assert_eq(out.hdr.count, 2u);
        assert_eq(out.rects[1].w, 30u);
    }
    /* 7. REQ_COMMIT */
    {
        wm_req_commit_t in = { .buffer_id = 1u, .buffer_gen = 5u, .flags = 0u };
        wm_req_commit_t out;
        assert_eq(wm_proto_encode_req_commit(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_commit(pay, hdr.length, &out), 0);
        assert_eq(out.buffer_gen, 5u);
    }
    /* 8. REQ_ACK_CONFIGURE */
    {
        wm_req_ack_configure_t in = { .serial = 42u, .reserved = 0u };
        wm_req_ack_configure_t out;
        assert_eq(wm_proto_encode_req_ack_configure(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_ack_configure(pay, hdr.length, &out), 0);
        assert_eq(out.serial, 42u);
    }
    /* 9. REQ_REQUEST_GRAB */
    {
        wm_req_grab_t in = { .grab_mask = WM_GRAB_POINTER, .flags = 0u };
        wm_req_grab_t out;
        assert_eq(wm_proto_encode_req_request_grab(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_request_grab(pay, hdr.length, &out), 0);
        assert_eq(out.grab_mask, WM_GRAB_POINTER);
    }
    /* 10. REQ_PING */
    {
        wm_req_ping_t in = { .serial = 99u, .reserved = 0u };
        wm_req_ping_t out;
        assert_eq(wm_proto_encode_req_ping(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_ping(pay, hdr.length, &out), 0);
        assert_eq(out.serial, 99u);
    }
    /* 11. REQ_ATTACH_SHM_FD (empty shm_name allowed) */
    {
        wm_req_attach_shm_t in;
        memset(&in, 0, sizeof(in));
        in.buffer_id = 0u; in.buffer_gen = 2u; in.width = 64u; in.height = 64u;
        in.stride = 256u; in.format = WM_FORMAT_XRGB8888; in.byte_size = 16384u;
        wm_req_attach_shm_t out;
        assert_eq(wm_proto_encode_req_attach_shm_fd(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_attach_shm_fd(pay, hdr.length, &out), 0);
        assert_eq(out.byte_size, 16384u);
    }
    /* 12. REQ_CLIPBOARD_SET */
    {
        const uint8_t txt[5] = { 'h', 'e', 'l', 'l', 'o' };
        wm_req_clipboard_set_t in = { .mime_type = WM_CLIP_MIME_TEXT_UTF8, .byte_len = 5u, .serial = 11u, .reserved = 0u };
        wm_req_clipboard_set_view_t out;
        assert_eq(wm_proto_encode_req_clipboard_set(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, txt, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_clipboard_set(pay, hdr.length, &out), 0);
        assert_eq(out.hdr.byte_len, 5u);
        assert_eq(memcmp(out.data, txt, 5u), 0);
    }
    /* 13. REQ_CLIPBOARD_GET */
    {
        wm_req_clipboard_get_t in = { .serial = 12u, .reserved = 0u };
        wm_req_clipboard_get_t out;
        assert_eq(wm_proto_encode_req_clipboard_get(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_clipboard_get(pay, hdr.length, &out), 0);
        assert_eq(out.serial, 12u);
    }
    /* 14. REQ_ATTACH_INLINE (v2) */
    {
        wm_req_attach_inline_t in = { .buffer_id = 0u, .buffer_gen = 1u, .width = 16u, .height = 16u, .stride = 64u, .format = WM_FORMAT_XRGB8888, .byte_size = 1024u };
        wm_req_attach_inline_t out;
        assert_eq(wm_proto_encode_req_attach_inline(buf, sizeof(buf), WM_PROTO_VERSION_V2, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame_ex(buf, out_len, WM_V2_MAX_PAYLOAD_BYTES, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_attach_inline(pay, hdr.length, &out), 0);
        assert_eq(out.byte_size, 1024u);
    }
    /* 15. REQ_PUT_PIXELS (v2 variable tail) */
    {
        const uint8_t px[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
        wm_req_put_pixels_t in = { .buffer_id = 0u, .buffer_gen = 1u, .x = 0u, .y = 0u, .w = 2u, .h = 2u, .encoding = WM_PIXEL_ENC_RAW, .raw_bytes = 16u, .payload_bytes = 16u };
        wm_req_put_pixels_view_t out;
        assert_eq(wm_proto_encode_req_put_pixels(buf, sizeof(buf), WM_PROTO_VERSION_V2, 7u, &in, px, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame_ex(buf, out_len, WM_V2_MAX_PAYLOAD_BYTES, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_put_pixels(pay, hdr.length, &out), 0);
        assert_eq(out.hdr.payload_bytes, 16u);
        assert_eq(memcmp(out.data, px, 16u), 0);
    }
    /* 16. REQ_CREATE_LAYER_SURFACE */
    {
        wm_req_create_layer_surface_t in;
        memset(&in, 0, sizeof(in));
        in.surface_id = 9u; in.width = 800u; in.height = 32u; in.layer = WM_LAYER_TOP; in.exclusive_zone = 32u;
        memcpy(in.title, "TopBar", 7u);
        wm_req_create_layer_surface_t out;
        assert_eq(wm_proto_encode_req_create_layer_surface(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_req_create_layer_surface(pay, hdr.length, &out), 0);
        assert_eq(out.layer, WM_LAYER_TOP);
        assert_eq(strcmp(out.title, "TopBar"), 0);
    }
    /* 17. EVT_WELCOME */
    {
        wm_evt_welcome_t in = { .server_version = 2u, .capabilities = WM_CAP_LAYERS, .screen_width = 1024u, .screen_height = 768u, .format = WM_FORMAT_XRGB8888, .scale_pct = 0u };
        wm_evt_welcome_t out;
        assert_eq(wm_proto_encode_evt_welcome(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_welcome(pay, hdr.length, &out), 0);
        assert_eq(out.screen_width, 1024u);
    }
    /* 18. EVT_ERROR */
    {
        wm_evt_error_t in = { .code = WM_ERR_PROTOCOL, .req_type = WM_REQ_PING, .detail = 7u, .reserved = 0u };
        wm_evt_error_t out;
        assert_eq(wm_proto_encode_evt_error(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_error(pay, hdr.length, &out), 0);
        assert_eq(out.code, WM_ERR_PROTOCOL);
    }
    /* 19. EVT_CONFIGURE */
    {
        wm_evt_configure_t in = { .serial = 3u, .width = 500u, .height = 400u, .state_flags = WM_STATE_ACTIVATED, .reserved0 = 0u, .reserved1 = 0u };
        wm_evt_configure_t out;
        assert_eq(wm_proto_encode_evt_configure(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_configure(pay, hdr.length, &out), 0);
        assert_eq(out.width, 500u);
    }
    /* 20. EVT_BUFFER_RELEASE */
    {
        wm_evt_buffer_release_t in = { .buffer_id = 1u, .buffer_gen = 9u };
        wm_evt_buffer_release_t out;
        assert_eq(wm_proto_encode_evt_buffer_release(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_buffer_release(pay, hdr.length, &out), 0);
        assert_eq(out.buffer_gen, 9u);
    }
    /* 21. EVT_KEY */
    {
        wm_evt_key_t in = { .physical_key = 30u, .modifiers = 1u, .codepoint = 'a', .action = WM_KEY_DOWN, .reserved = 0u };
        wm_evt_key_t out;
        assert_eq(wm_proto_encode_evt_key(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_key(pay, hdr.length, &out), 0);
        assert_eq(out.codepoint, (uint32_t)'a');
    }
    /* 22. EVT_POINTER */
    {
        wm_evt_pointer_t in = { .x = -12, .y = 34, .kind = WM_POINTER_WHEEL, .buttons = 1u, .changed_buttons = 0u, .wheel = -1, .reserved0 = 0u, .serial = 5u, .reserved1 = 0u };
        wm_evt_pointer_t out;
        assert_eq(wm_proto_encode_evt_pointer(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_pointer(pay, hdr.length, &out), 0);
        assert_eq(out.x, -12);
        assert_eq(out.wheel, -1);
    }
    /* 23. EVT_FOCUS */
    {
        wm_evt_focus_t in = { .focused = 1u, .reserved = 0u };
        wm_evt_focus_t out;
        assert_eq(wm_proto_encode_evt_focus(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_focus(pay, hdr.length, &out), 0);
        assert_eq(out.focused, 1u);
    }
    /* 24. EVT_GRAB_STATE */
    {
        wm_evt_grab_state_t in = { .grab_mask = WM_GRAB_KEYBOARD, .active = 1u };
        wm_evt_grab_state_t out;
        assert_eq(wm_proto_encode_evt_grab_state(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_grab_state(pay, hdr.length, &out), 0);
        assert_eq(out.active, 1u);
    }
    /* 25. EVT_CLOSE (empty body) */
    {
        assert_eq(wm_proto_encode_evt_close(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(hdr.length, 0u);
        assert_eq(wm_proto_decode_evt_close(pay, hdr.length), 0);
    }
    /* 26. EVT_PONG */
    {
        wm_evt_pong_t in = { .serial = 88u, .reserved = 0u };
        wm_evt_pong_t out;
        assert_eq(wm_proto_encode_evt_pong(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_pong(pay, hdr.length, &out), 0);
        assert_eq(out.serial, 88u);
    }
    /* 27. EVT_CLIPBOARD_DATA */
    {
        const uint8_t d[3] = { 'a', 'b', 'c' };
        wm_evt_clipboard_data_t in = { .serial = 2u, .mime_type = WM_CLIP_MIME_TEXT_UTF8, .byte_len = 3u, .generation = 4u };
        wm_evt_clipboard_data_view_t out;
        assert_eq(wm_proto_encode_evt_clipboard_data(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, d, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_clipboard_data(pay, hdr.length, &out), 0);
        assert_eq(out.hdr.generation, 4u);
        assert_eq(memcmp(out.data, d, 3u), 0);
    }
    /* 28. EVT_CLIPBOARD_CHANGED */
    {
        wm_evt_clipboard_changed_t in = { .generation = 5u, .mime_type = WM_CLIP_MIME_TEXT_UTF8, .byte_len = 10u, .reserved = 0u };
        wm_evt_clipboard_changed_t out;
        assert_eq(wm_proto_encode_evt_clipboard_changed(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &in, &out_len), 0);
        assert_eq(wm_proto_try_decode_frame(buf, out_len, &hdr, &pay, &consumed), 1);
        assert_eq(wm_proto_decode_evt_clipboard_changed(pay, hdr.length, &out), 0);
        assert_eq(out.generation, 5u);
    }
}

static void test_wm_idl_decode_bounds(void) {
    TEST_SUITE("wm_proto IDL decode boundary & constraint validation");

    /* Truncated fixed payload & extra bytes on empty payload */
    {
        wm_req_ping_t ping_in = { .serial = 1u, .reserved = 0u };
        wm_req_ping_t ping_out;
        assert_eq(wm_proto_decode_req_ping((const uint8_t *)&ping_in, sizeof(ping_in) - 1u, &ping_out), -1);
        assert_eq(wm_proto_decode_req_destroy_surface((const uint8_t *)&ping_in, 1u), -1);
        assert_eq(wm_proto_decode_evt_close((const uint8_t *)&ping_in, 1u), -1);
    }

    /* Non-zero reserved fields rejected */
    {
        wm_req_hello_t h = { .client_version = 1u, .capabilities = 0u, .reserved0 = 1u, .reserved1 = 0u };
        wm_req_hello_t hout;
        assert_eq(wm_proto_decode_req_hello((const uint8_t *)&h, sizeof(h), &hout), -1);

        wm_req_ping_t p = { .serial = 1u, .reserved = 7u };
        wm_req_ping_t pout;
        assert_eq(wm_proto_decode_req_ping((const uint8_t *)&p, sizeof(p), &pout), -1);

        wm_evt_pointer_t ptr;
        memset(&ptr, 0, sizeof(ptr));
        ptr.kind = WM_POINTER_MOTION;
        ptr.reserved0 = 1u;
        wm_evt_pointer_t ptrout;
        assert_eq(wm_proto_decode_evt_pointer((const uint8_t *)&ptr, sizeof(ptr), &ptrout), -1);
    }

    /* Unterminated cstr & nonempty cstr violations */
    {
        wm_req_set_title_t t;
        memset(t.title, 'A', sizeof(t.title));
        wm_req_set_title_t tout;
        assert_eq(wm_proto_decode_req_set_title((const uint8_t *)&t, sizeof(t), &tout), -1);

        wm_req_attach_shm_t shm;
        memset(&shm, 0, sizeof(shm));
        shm.buffer_id = 0u; shm.buffer_gen = 1u; shm.width = 64u; shm.height = 64u;
        shm.stride = 256u; shm.format = WM_FORMAT_XRGB8888; shm.byte_size = 16384u;
        wm_req_attach_shm_t shmout;
        /* Empty shm_name rejected for ATTACH_SHM, allowed for ATTACH_SHM_FD */
        assert_eq(wm_proto_decode_req_attach_shm((const uint8_t *)&shm, sizeof(shm), &shmout), -1);
        assert_eq(wm_proto_decode_req_attach_shm_fd((const uint8_t *)&shm, sizeof(shm), &shmout), 0);
        /* Unterminated shm_name rejected for both */
        memset(shm.shm_name, 'X', sizeof(shm.shm_name));
        assert_eq(wm_proto_decode_req_attach_shm((const uint8_t *)&shm, sizeof(shm), &shmout), -1);
        assert_eq(wm_proto_decode_req_attach_shm_fd((const uint8_t *)&shm, sizeof(shm), &shmout), -1);
    }

    /* DAMAGE count=0, count=65, mul overflow, and truncated tail */
    {
        uint8_t raw[sizeof(wm_req_damage_t) + sizeof(wm_rect_t)];
        memset(raw, 0, sizeof(raw));
        wm_req_damage_t hdr = { .count = 0u, .reserved = 0u };
        wm_req_damage_view_t out;
        memcpy(raw, &hdr, sizeof(hdr));
        assert_eq(wm_proto_decode_req_damage(raw, sizeof(hdr), &out), -1);

        hdr.count = 65u;
        memcpy(raw, &hdr, sizeof(hdr));
        assert_eq(wm_proto_decode_req_damage(raw, sizeof(hdr) + 65u * sizeof(wm_rect_t), &out), -1);

        hdr.count = 0x40000001u;
        memcpy(raw, &hdr, sizeof(hdr));
        assert_eq(wm_proto_decode_req_damage(raw, sizeof(hdr) + sizeof(wm_rect_t), &out), -1);

        hdr.count = 1u;
        memcpy(raw, &hdr, sizeof(hdr));
        assert_eq(wm_proto_decode_req_damage(raw, sizeof(hdr) + sizeof(wm_rect_t) - 1u, &out), -1);
    }

    /* Empty clipboard (byte_len=0) allowed; oversize (3841) rejected */
    {
        wm_req_clipboard_set_t cs = { .mime_type = WM_CLIP_MIME_TEXT_UTF8, .byte_len = 0u, .serial = 1u, .reserved = 0u };
        wm_req_clipboard_set_view_t cs_out;
        assert_eq(wm_proto_decode_req_clipboard_set((const uint8_t *)&cs, sizeof(cs), &cs_out), 0);
        assert_eq(cs_out.hdr.byte_len, 0u);

        cs.byte_len = WM_CLIPBOARD_MAX_BYTES + 1u;
        assert_eq(wm_proto_decode_req_clipboard_set((const uint8_t *)&cs, sizeof(cs) + cs.byte_len, &cs_out), -1);

        wm_evt_clipboard_data_t cd = { .serial = 1u, .mime_type = WM_CLIP_MIME_TEXT_UTF8, .byte_len = 0u, .generation = 1u };
        wm_evt_clipboard_data_view_t cd_out;
        assert_eq(wm_proto_decode_evt_clipboard_data((const uint8_t *)&cd, sizeof(cd), &cd_out), 0);
        assert_eq(cd_out.hdr.byte_len, 0u);
    }

    /* Out-of-range enums rejected */
    {
        wm_req_create_layer_surface_t ls;
        memset(&ls, 0, sizeof(ls));
        ls.layer = 4u;
        wm_req_create_layer_surface_t ls_out;
        assert_eq(wm_proto_decode_req_create_layer_surface((const uint8_t *)&ls, sizeof(ls), &ls_out), -1);

        wm_req_put_pixels_t pp;
        memset(&pp, 0, sizeof(pp));
        pp.encoding = 2u;
        wm_req_put_pixels_view_t pp_out;
        assert_eq(wm_proto_decode_req_put_pixels((const uint8_t *)&pp, sizeof(pp), &pp_out), -1);

        wm_evt_key_t k = { .physical_key = 1u, .modifiers = 0u, .codepoint = 0u, .action = 3u, .reserved = 0u };
        wm_evt_key_t k_out;
        assert_eq(wm_proto_decode_evt_key((const uint8_t *)&k, sizeof(k), &k_out), -1);

        wm_evt_pointer_t ptr;
        memset(&ptr, 0, sizeof(ptr));
        ptr.kind = 5u;
        wm_evt_pointer_t ptr_out;
        assert_eq(wm_proto_decode_evt_pointer((const uint8_t *)&ptr, sizeof(ptr), &ptr_out), -1);
    }
}

typedef struct idl_disp_rec {
    int ping_calls;
    uint32_t last_ping_serial;
    int shm_fd_calls;
    int last_fd;
    int welcome_calls;
    int error_calls;
    int clip_data_calls;
} idl_disp_rec_t;

static int idl_on_ping(void *ctx, const wm_msg_hdr_t *hdr, const wm_req_ping_t *req) {
    (void)hdr;
    idl_disp_rec_t *r = (idl_disp_rec_t *)ctx;
    r->ping_calls++;
    r->last_ping_serial = req->serial;
    return 0;
}

static int idl_on_attach_shm_fd(void *ctx, const wm_msg_hdr_t *hdr, const wm_req_attach_shm_t *req, int fd) {
    (void)hdr; (void)req;
    idl_disp_rec_t *r = (idl_disp_rec_t *)ctx;
    r->shm_fd_calls++;
    r->last_fd = fd;
    return 0;
}

static int idl_on_welcome(void *ctx, const wm_msg_hdr_t *hdr, const wm_evt_welcome_t *ev) {
    (void)hdr; (void)ev;
    ((idl_disp_rec_t *)ctx)->welcome_calls++;
    return 0;
}

static int idl_on_error(void *ctx, const wm_msg_hdr_t *hdr, const wm_evt_error_t *ev) {
    (void)hdr; (void)ev;
    ((idl_disp_rec_t *)ctx)->error_calls++;
    return 0;
}

static int idl_on_clip_data(void *ctx, const wm_msg_hdr_t *hdr, const wm_evt_clipboard_data_view_t *ev) {
    (void)hdr; (void)ev;
    ((idl_disp_rec_t *)ctx)->clip_data_calls++;
    return 0;
}

static void test_wm_idl_dispatch_gates(void) {
    TEST_SUITE("wm_proto IDL dispatcher gates (req & evt)");
    idl_disp_rec_t rec;
    memset(&rec, 0, sizeof(rec));
    wm_proto_req_ops_t req_ops;
    memset(&req_ops, 0, sizeof(req_ops));
    req_ops.on_ping = idl_on_ping;
    req_ops.on_attach_shm_fd = idl_on_attach_shm_fd;

    wm_proto_channel_ctx_t chan = {
        .transport = WM_PROTO_TRANSPORT_UNIX,
        .negotiated_version = WM_PROTO_VERSION,
        .negotiated_caps = 0u,
        .max_payload = WM_MAX_PAYLOAD_BYTES,
        .greeted = 0u,
    };
    wm_proto_dispatch_err_t derr;

    /* 1. PING before handshake -> WM_ERR_PROTOCOL */
    wm_req_ping_t ping = { .serial = 7u, .reserved = 0u };
    wm_msg_hdr_t hdr = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_REQ_PING, .length = sizeof(ping), .object_id = 0u };
    assert_eq(wm_proto_dispatch_req(&chan, &hdr, (const uint8_t *)&ping, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);
    assert_eq(rec.ping_calls, 0);

    /* Now mark greeted */
    chan.greeted = 1u;

    /* 2. Duplicate HELLO after greeted -> WM_ERR_PROTOCOL */
    wm_req_hello_t hello = { .client_version = 1u, .capabilities = 0u, .reserved0 = 0u, .reserved1 = 0u };
    wm_msg_hdr_t h_hello = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_REQ_HELLO, .length = sizeof(hello), .object_id = 0u };
    assert_eq(wm_proto_dispatch_req(&chan, &h_hello, (const uint8_t *)&hello, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);

    /* 3. Unknown opcode -> WM_ERR_PROTOCOL */
    wm_msg_hdr_t h_unk = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = 0x9999u, .length = 0u, .object_id = 0u };
    assert_eq(wm_proto_dispatch_req(&chan, &h_unk, NULL, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);

    /* 4. object_id scope gate: PING with object_id != 0 -> WM_ERR_PROTOCOL; COMMIT with object_id == 0 -> WM_ERR_PROTOCOL */
    hdr.object_id = 5u;
    assert_eq(wm_proto_dispatch_req(&chan, &hdr, (const uint8_t *)&ping, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);
    hdr.object_id = 0u;

    wm_req_commit_t cmt = { .buffer_id = 0u, .buffer_gen = 1u, .flags = 0u };
    wm_msg_hdr_t h_cmt = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_REQ_COMMIT, .length = sizeof(cmt), .object_id = 0u };
    assert_eq(wm_proto_dispatch_req(&chan, &h_cmt, (const uint8_t *)&cmt, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);

    /* 5. Stray FD on PING -> WM_ERR_PROTOCOL, callback not invoked */
    assert_eq(wm_proto_dispatch_req(&chan, &hdr, (const uint8_t *)&ping, 42, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);
    assert_eq(rec.ping_calls, 0);

    /* 6. Non-zero reserved on PING -> WM_ERR_INVALID_ARG */
    ping.reserved = 1u;
    assert_eq(wm_proto_dispatch_req(&chan, &hdr, (const uint8_t *)&ping, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_INVALID_ARG);
    ping.reserved = 0u;

    /* 7. Valid PING dispatches cleanly */
    assert_eq(wm_proto_dispatch_req(&chan, &hdr, (const uint8_t *)&ping, -1, &req_ops, &rec, &derr), 0);
    assert_eq(rec.ping_calls, 1);
    assert_eq(rec.last_ping_serial, 7u);

    /* 8. Capability & FD & Transport gates on ATTACH_SHM_FD */
    wm_req_attach_shm_t shm;
    memset(&shm, 0, sizeof(shm));
    shm.buffer_id = 0u; shm.buffer_gen = 1u; shm.width = 64u; shm.height = 64u;
    shm.stride = 256u; shm.format = WM_FORMAT_XRGB8888; shm.byte_size = 16384u;
    wm_msg_hdr_t h_shm_fd = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_REQ_ATTACH_SHM_FD, .length = sizeof(shm), .object_id = 1u };
    /* Missing WM_CAP_SHM_FD -> WM_ERR_PROTOCOL */
    assert_eq(wm_proto_dispatch_req(&chan, &h_shm_fd, (const uint8_t *)&shm, 9, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);
    /* With cap, missing fd -> WM_ERR_PROTOCOL */
    chan.negotiated_caps = WM_CAP_SHM_FD;
    assert_eq(wm_proto_dispatch_req(&chan, &h_shm_fd, (const uint8_t *)&shm, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);
    /* On TCP transport -> WM_ERR_PROTOCOL */
    chan.transport = WM_PROTO_TRANSPORT_TCP;
    assert_eq(wm_proto_dispatch_req(&chan, &h_shm_fd, (const uint8_t *)&shm, 9, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);
    /* On UNIX transport with cap and fd -> dispatches */
    chan.transport = WM_PROTO_TRANSPORT_UNIX;
    assert_eq(wm_proto_dispatch_req(&chan, &h_shm_fd, (const uint8_t *)&shm, 9, &req_ops, &rec, &derr), 0);
    assert_eq(rec.shm_fd_calls, 1);
    assert_eq(rec.last_fd, 9);

    /* 9. min_ver gate on ATTACH_INLINE (requires v2 + WM_CAP_INLINE_PIXELS) */
    wm_req_attach_inline_t inl;
    memset(&inl, 0, sizeof(inl));
    wm_msg_hdr_t h_inl = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION_V2, .type = WM_REQ_ATTACH_INLINE, .length = sizeof(inl), .object_id = 1u };
    chan.negotiated_caps = WM_CAP_INLINE_PIXELS;
    chan.negotiated_version = WM_PROTO_VERSION;
    assert_eq(wm_proto_dispatch_req(&chan, &h_inl, (const uint8_t *)&inl, -1, &req_ops, &rec, &derr), -1);
    assert_eq(derr.code, WM_ERR_PROTOCOL);

    /* 10. Event dispatcher gates */
    wm_proto_evt_ops_t evt_ops;
    memset(&evt_ops, 0, sizeof(evt_ops));
    evt_ops.on_welcome = idl_on_welcome;
    evt_ops.on_error = idl_on_error;
    evt_ops.on_clipboard_data = idl_on_clip_data;

    wm_proto_channel_ctx_t echan = {
        .transport = WM_PROTO_TRANSPORT_UNIX,
        .negotiated_version = WM_PROTO_VERSION,
        .negotiated_caps = WM_CAP_CLIPBOARD,
        .max_payload = WM_MAX_PAYLOAD_BYTES,
        .greeted = 0u,
    };

    /* Unknown event silently ignored -> returns 0 */
    wm_msg_hdr_t e_unk = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = 0x0199u, .length = 4u, .object_id = 0u };
    uint8_t dummy[4] = { 0 };
    assert_eq(wm_proto_dispatch_evt(&echan, &e_unk, dummy, &evt_ops, &rec), 0);

    /* EVT_ERROR allowed pre-handshake (phase=any) */
    wm_evt_error_t ev_err = { .code = WM_ERR_PROTOCOL, .req_type = WM_REQ_HELLO, .detail = 0u, .reserved = 0u };
    wm_msg_hdr_t e_err = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_EVT_ERROR, .length = sizeof(ev_err), .object_id = 0u };
    assert_eq(wm_proto_dispatch_evt(&echan, &e_err, (const uint8_t *)&ev_err, &evt_ops, &rec), 0);
    assert_eq(rec.error_calls, 1);

    /* EVT_WELCOME pre-handshake succeeds */
    wm_evt_welcome_t ev_w = { .server_version = 1u, .capabilities = 0u, .screen_width = 800u, .screen_height = 600u, .format = 0u, .scale_pct = 0u };
    wm_msg_hdr_t e_w = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_EVT_WELCOME, .length = sizeof(ev_w), .object_id = 0u };
    assert_eq(wm_proto_dispatch_evt(&echan, &e_w, (const uint8_t *)&ev_w, &evt_ops, &rec), 0);
    assert_eq(rec.welcome_calls, 1);

    /* EVT_KEY pre-handshake fails */
    wm_evt_key_t ev_k = { .physical_key = 1u, .modifiers = 0u, .codepoint = 'x', .action = WM_KEY_DOWN, .reserved = 0u };
    wm_msg_hdr_t e_k = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_EVT_KEY, .length = sizeof(ev_k), .object_id = 1u };
    assert_eq(wm_proto_dispatch_evt(&echan, &e_k, (const uint8_t *)&ev_k, &evt_ops, &rec), -1);

    /* EVT_CLIPBOARD_DATA post-handshake with byte_len=0 succeeds; bad object_id fails */
    echan.greeted = 1u;
    wm_evt_clipboard_data_t ev_cd = { .serial = 1u, .mime_type = WM_CLIP_MIME_TEXT_UTF8, .byte_len = 0u, .generation = 1u };
    wm_msg_hdr_t e_cd = { .magic = WM_PROTO_MAGIC, .version = WM_PROTO_VERSION, .type = WM_EVT_CLIPBOARD_DATA, .length = sizeof(ev_cd), .object_id = 0u };
    assert_eq(wm_proto_dispatch_evt(&echan, &e_cd, (const uint8_t *)&ev_cd, &evt_ops, &rec), 0);
    assert_eq(rec.clip_data_calls, 1);
    e_cd.object_id = 3u;
    assert_eq(wm_proto_dispatch_evt(&echan, &e_cd, (const uint8_t *)&ev_cd, &evt_ops, &rec), -1);
}


typedef struct cli_idl_srv_arg {
    int lfd;
    int mode; /* 0 = unknown evt + pong, 1 = dup welcome, 2 = bad key enum */
} cli_idl_srv_arg_t;

static void *cli_idl_mock_srv(void *arg) {
    cli_idl_srv_arg_t *a = (cli_idl_srv_arg_t *)arg;
    int cfd = accept(a->lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    uint8_t rbuf[512];
    ssize_t n = recv(cfd, rbuf, sizeof(rbuf), 0);
    if (n <= 0) { close(cfd); return NULL; }

    /* Send valid WELCOME */
    wm_evt_welcome_t wel = {
        .server_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD | WM_CAP_LAYERS,
        .screen_width = 800u,
        .screen_height = 600u,
        .format = WM_FORMAT_XRGB8888,
        .scale_pct = 0u,
    };
    uint8_t wbuf[256];
    size_t wlen = 0u;
    if (wm_proto_encode_evt_welcome(wbuf, sizeof(wbuf), WM_PROTO_VERSION, 0u, &wel, &wlen) == 0) {
        (void)send(cfd, wbuf, wlen, 0);
    }

    if (a->mode == 0) {
        /* Send unknown event 0x0199 */
        uint32_t dummy = 0x12345678u;
        if (wm_proto_encode_frame(wbuf, sizeof(wbuf), 0x0199u, 0u, &dummy, sizeof(dummy), &wlen) == 0) {
            (void)send(cfd, wbuf, wlen, 0);
        }
        /* Wait for PING and reply PONG */
        n = recv(cfd, rbuf, sizeof(rbuf), 0);
        if (n > 0) {
            wm_msg_hdr_t hdr;
            const uint8_t *pay = NULL;
            size_t cons = 0u;
            if (wm_proto_try_decode_frame(rbuf, (size_t)n, &hdr, &pay, &cons) == 1 &&
                hdr.type == WM_REQ_PING) {
                wm_req_ping_t ping;
                if (wm_proto_decode_req_ping(pay, hdr.length, &ping) == 0) {
                    wm_evt_pong_t pong = { .serial = ping.serial, .reserved = 0u };
                    if (wm_proto_encode_evt_pong(wbuf, sizeof(wbuf), WM_PROTO_VERSION, 0u, &pong, &wlen) == 0) {
                        (void)send(cfd, wbuf, wlen, 0);
                    }
                }
            }
        }
    } else if (a->mode == 1) {
        /* Send duplicate WELCOME post-handshake */
        if (wm_proto_encode_evt_welcome(wbuf, sizeof(wbuf), WM_PROTO_VERSION, 0u, &wel, &wlen) == 0) {
            (void)send(cfd, wbuf, wlen, 0);
        }
    } else if (a->mode == 2) {
        /* Send WM_EVT_KEY with out-of-range action=9 */
        wm_evt_key_t bad_key = {
            .physical_key = 30u, .modifiers = 0u, .codepoint = 'a', .action = 9u, .reserved = 0u
        };
        if (wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_EVT_KEY, 1u, &bad_key, sizeof(bad_key), &wlen) == 0) {
            (void)send(cfd, wbuf, wlen, 0);
        }
    }
    usleep(50000);
    close(cfd);
    return NULL;
}

typedef struct cli_idl_rec {
    int disconnected;
    int disconnect_err;
} cli_idl_rec_t;

static void cli_idl_on_disconnect(wm_client_t *c, int err, void *ud) {
    (void)c;
    cli_idl_rec_t *r = (cli_idl_rec_t *)ud;
    r->disconnected++;
    r->disconnect_err = err;
}

static void test_wm_client_idl_dispatch(void) {
    TEST_SUITE("wm_client IDL event dispatch (unknown ignored, dup welcome & bad enum disconnect)");
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_wm_cli_idl_%d.sock", (int)getpid());
    unlink(sock_path);

    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(lfd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1u);
    assert_eq(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)), 0);
    assert_eq(listen(lfd, 4), 0);

    /* Mode 0: unknown event ignored, roundtrip succeeds */
    {
        cli_idl_srv_arg_t sa = { .lfd = lfd, .mode = 0 };
        pthread_t th;
        assert_eq(pthread_create(&th, NULL, cli_idl_mock_srv, &sa), 0);
        cli_idl_rec_t rec = {0};
        wm_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.on_disconnect = cli_idl_on_disconnect;
        wm_client_t *c = wm_connect(sock_path, &cbs, &rec);
        assert_not_null(c);
        assert_eq(wm_client_roundtrip(c, 500), 0);
        assert_eq(rec.disconnected, 0);
        wm_disconnect(c);
        pthread_join(th, NULL);
    }

    /* Mode 1: duplicate WELCOME post-handshake disconnects with EPROTO */
    {
        cli_idl_srv_arg_t sa = { .lfd = lfd, .mode = 1 };
        pthread_t th;
        assert_eq(pthread_create(&th, NULL, cli_idl_mock_srv, &sa), 0);
        cli_idl_rec_t rec = {0};
        wm_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.on_disconnect = cli_idl_on_disconnect;
        wm_client_t *c = wm_connect(sock_path, &cbs, &rec);
        assert_not_null(c);
        usleep(20000);
        assert_eq(wm_client_dispatch(c), -1);
        assert_eq(rec.disconnected, 1);
        assert_eq(rec.disconnect_err, EPROTO);
        wm_disconnect(c);
        pthread_join(th, NULL);
    }

    /* Mode 2: malformed WM_EVT_KEY disconnects with EPROTO */
    {
        cli_idl_srv_arg_t sa = { .lfd = lfd, .mode = 2 };
        pthread_t th;
        assert_eq(pthread_create(&th, NULL, cli_idl_mock_srv, &sa), 0);
        cli_idl_rec_t rec = {0};
        wm_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.on_disconnect = cli_idl_on_disconnect;
        wm_client_t *c = wm_connect(sock_path, &cbs, &rec);
        assert_not_null(c);
        usleep(20000);
        assert_eq(wm_client_dispatch(c), -1);
        assert_eq(rec.disconnected, 1);
        assert_eq(rec.disconnect_err, EPROTO);
        wm_disconnect(c);
        pthread_join(th, NULL);
    }

    close(lfd);
    unlink(sock_path);
}

static void test_wm_server_stray_fd_and_unified_errors(void)
{
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/test_wm_strayfd_%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t *srv = (wm_server_t *)calloc(1u, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 800, 600);
    assert_eq(wm_server_listen(srv, sock_path), 0);

    /* 1. Coalesced [PING][ATTACH_SHM_FD + sealed memfd] in a single sendmsg */
    int fd_a = connect_raw_unix(sock_path);
    assert_true(fd_a >= 0);
    wm_server_accept_pending(srv);
    assert_eq(wm_server_client_count(srv), 1u);

    uint8_t wbuf[512];
    uint8_t rbuf[512];
    size_t wlen = 0, wlen2 = 0;

    wm_req_hello_t hello = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &hello, sizeof(hello), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);
    (void)recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);

    wm_req_create_surface_t cs;
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 1u;
    cs.width = 32u;
    cs.height = 32u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    memcpy(cs.title, "Coalesce", 9u);
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_SURFACE, 0u,
                                    &cs, sizeof(cs), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);

    int mfd = memfd_create("coal_shm", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(mfd >= 0);
    assert_eq(ftruncate(mfd, 32 * 32 * 4), 0);
    assert_eq(fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK), 0);

    wm_req_ping_t ping = { .serial = 0x42u, .reserved = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_PING, 0u,
                                    &ping, sizeof(ping), &wlen), 0);
    wm_req_attach_shm_t att;
    memset(&att, 0, sizeof(att));
    att.buffer_id = 0u;
    att.buffer_gen = 1u;
    att.width = 32u;
    att.height = 32u;
    att.stride = 32u * 4u;
    att.format = WM_FORMAT_XRGB8888;
    att.byte_size = 32u * 32u * 4u;
    assert_eq(wm_proto_encode_frame(wbuf + wlen, sizeof(wbuf) - wlen,
                                    WM_REQ_ATTACH_SHM_FD, 1u,
                                    &att, sizeof(att), &wlen2), 0);

    struct iovec iov = { .iov_base = wbuf, .iov_len = wlen + wlen2 };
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
    memcpy(CMSG_DATA(cm), &mfd, sizeof(int));
    assert_eq(sendmsg(fd_a, &msg, MSG_NOSIGNAL), (ssize_t)(wlen + wlen2));
    close(mfd);

    pump_server_clients(srv, 4);
    assert_eq(wm_server_client_count(srv), 1u);
    ssize_t rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    size_t rcons = 0;
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_PONG);

    /* Commit the attached buffer to verify ATTACH_SHM_FD succeeded */
    wm_req_commit_t cmreq = { .buffer_id = 0u, .buffer_gen = 1u, .flags = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_COMMIT, 1u,
                                    &cmreq, sizeof(cmreq), &wlen), 0);
    assert_eq(send(fd_a, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 3);
    assert_eq(wm_server_mapped_window_count(srv), 1u);
    /* Drain WM_EVT_FRAME_DONE / WM_EVT_BUFFER_RELEASE from the commit above */
    while (recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT) > 0) {}

    /* 2. Invalid ATTACH_SHM_FD (non-empty shm_name -> WM_ERR_INVALID_ARG) must close fd */
    int mfd2 = memfd_create("bad_shm_name", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    assert_true(mfd2 >= 0);
    assert_eq(ftruncate(mfd2, 32 * 32 * 4), 0);
    assert_eq(fcntl(mfd2, F_ADD_SEALS, F_SEAL_SHRINK), 0);
    snprintf(att.shm_name, sizeof(att.shm_name), "forbidden_name");
    assert_eq(send_raw_frame_opt_fd(fd_a, WM_REQ_ATTACH_SHM_FD, 1u,
                                    &att, sizeof(att), mfd2), 0);
    close(mfd2);
    pump_server_clients(srv, 3);
    assert_eq(wm_server_client_count(srv), 1u);
    rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    wm_evt_error_t err;
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(err.req_type, WM_REQ_ATTACH_SHM_FD);

    /* 3. Stray fd on PING -> WM_ERR_PROTOCOL + drop + rx_fd_count == 0 */
    int stray = memfd_create("stray_close", MFD_CLOEXEC);
    assert_true(stray >= 0);
    assert_eq(send_raw_frame_opt_fd(fd_a, WM_REQ_PING, 0u,
                                    &ping, sizeof(ping), stray), 0);
    close(stray);
    pump_server_clients(srv, 3);
    assert_eq(wm_server_client_count(srv), 0u);

    close(fd_a);
    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);
}

static int v2_raw_send(int fd, uint16_t type, uint32_t obj,
                       const void *payload, uint32_t len)
{
    uint8_t buf[256];
    size_t out = 0;
    if (wm_proto_encode_frame(buf, sizeof(buf), type, obj, payload, len, &out) != 0) {
        return -1;
    }
    return send(fd, buf, out, 0) == (ssize_t)out ? 0 : -1;
}

static int v2_raw_wait_pong(wm_server_t *srv, int fd, uint32_t serial,
                            wm_evt_error_t *out_err, bool *out_err_seen)
{
    if (out_err_seen) *out_err_seen = false;
    wm_req_ping_t ping = { .serial = serial, .reserved = 0u };
    if (v2_raw_send(fd, WM_REQ_PING, 0u, &ping, sizeof(ping)) != 0) {
        return -1;
    }
    uint8_t rbuf[2048];
    size_t rx_len = 0;
    for (int iter = 0; iter < 40; iter++) {
        pump_server_clients(srv, 2);
        ssize_t rn = recv(fd, rbuf + rx_len, sizeof(rbuf) - rx_len, MSG_DONTWAIT);
        if (rn > 0) {
            rx_len += (size_t)rn;
        } else if (rn < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            return -1;
        }
        size_t off = 0;
        while (off < rx_len) {
            wm_msg_hdr_t h;
            const uint8_t *p = NULL;
            size_t consumed = 0;
            int rc = wm_proto_try_decode_frame(rbuf + off, rx_len - off,
                                               &h, &p, &consumed);
            if (rc != 1) {
                break;
            }
            if (h.type == WM_EVT_ERROR && h.length == sizeof(wm_evt_error_t)) {
                if (out_err) memcpy(out_err, p, sizeof(*out_err));
                if (out_err_seen) *out_err_seen = true;
            } else if (h.type == WM_EVT_PONG && h.length == sizeof(wm_evt_pong_t)) {
                wm_evt_pong_t pg;
                memcpy(&pg, p, sizeof(pg));
                if (pg.serial == serial) {
                    return 0;
                }
            }
            off += consumed;
        }
        if (off > 0) {
            memmove(rbuf, rbuf + off, rx_len - off);
            rx_len -= off;
        }
        usleep(2000);
    }
    return -1;
}

static int v2_raw_recv_error(wm_server_t *srv, int fd, wm_evt_error_t *out_err)
{
    uint8_t rbuf[512];
    size_t rx_len = 0;
    for (int iter = 0; iter < 20; iter++) {
        pump_server_clients(srv, 2);
        ssize_t rn = recv(fd, rbuf + rx_len, sizeof(rbuf) - rx_len, MSG_DONTWAIT);
        if (rn > 0) {
            rx_len += (size_t)rn;
        }
        wm_msg_hdr_t h;
        const uint8_t *p = NULL;
        size_t consumed = 0;
        if (rx_len > 0 &&
            wm_proto_try_decode_frame(rbuf, rx_len, &h, &p, &consumed) == 1) {
            if (h.type == WM_EVT_ERROR && h.length == sizeof(*out_err)) {
                memcpy(out_err, p, sizeof(*out_err));
                return 0;
            }
            return -1;
        }
        usleep(2000);
    }
    return -1;
}

static int v2_raw_attach_shm_fd(int fd, uint32_t obj, uint32_t w, uint32_t h)
{
    uint32_t bytes = w * h * 4u;
    int mfd = memfd_create("v2_attach", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (mfd < 0) return -1;
    if (ftruncate(mfd, bytes) != 0 ||
        fcntl(mfd, F_ADD_SEALS, F_SEAL_SHRINK) != 0) {
        close(mfd);
        return -1;
    }
    wm_req_attach_shm_t req;
    memset(&req, 0, sizeof(req));
    req.buffer_id = 0u;
    req.buffer_gen = 1u;
    req.width = w;
    req.height = h;
    req.stride = w * 4u;
    req.format = WM_FORMAT_XRGB8888;
    req.byte_size = bytes;
    int rc = send_raw_frame_opt_fd(fd, WM_REQ_ATTACH_SHM_FD, obj,
                                   &req, sizeof(req), mfd);
    close(mfd);
    return rc;
}

static void test_wm_layer_v2_server_unix(void)
{
    TEST_SUITE("wm_server v2 negotiation, validation, fixed-size attach and zones");
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/os01_wm_v2_%d.sock", (int)getpid());
    unlink(sock_path);
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 800, 218);
    assert_eq(wm_server_listen(srv, sock_path), 0);

    int fd_a = connect_raw_unix(sock_path);
    int fd_b = connect_raw_unix(sock_path);
    int fd_no_v2 = connect_raw_unix(sock_path);
    assert_true(fd_a >= 0 && fd_b >= 0 && fd_no_v2 >= 0);
    wm_server_accept_pending(srv);
    uint32_t ci_a = 0u, ci_b = 1u;
    for (uint32_t i = 0; i < WM_MAX_CLIENTS; ++i) {
        if (srv->clients[i].in_use && srv->clients[i].fd == fd_a) ci_a = i;
        if (srv->clients[i].in_use && srv->clients[i].fd == fd_b) ci_b = i;
    }

    uint8_t rbuf[512];
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    size_t rcons = 0;
    wm_req_hello_t hello = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD | WM_CAP_LAYERS | WM_CAP_LAYER_V2,
    };
    assert_eq(v2_raw_send(fd_a, WM_REQ_HELLO, 0u, &hello, sizeof(hello)), 0);
    assert_eq(v2_raw_send(fd_b, WM_REQ_HELLO, 0u, &hello, sizeof(hello)), 0);
    wm_req_hello_t hello_nov2 = hello;
    hello_nov2.capabilities &= ~WM_CAP_LAYER_V2;
    assert_eq(v2_raw_send(fd_no_v2, WM_REQ_HELLO, 0u, &hello_nov2, sizeof(hello_nov2)), 0);
    pump_server_clients(srv, 4);
    ssize_t rn = recv(fd_a, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_WELCOME);
    wm_evt_welcome_t wel;
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_LAYERS) != 0u);
    assert_true((wel.capabilities & WM_CAP_LAYER_V2) != 0u);
    rn = recv(fd_no_v2, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_LAYER_V2) == 0u);

    wm_req_create_layer_surface_v2_t top_req = make_topbar_v2(1u);
    wm_req_create_layer_surface_v2_t task_req = make_taskbar_v2(2u);
    wm_req_create_layer_surface_v2_t content_req = make_content_v2(3u);
    content_req.height = 90u;

    /* No v2 capability -> PROTOCOL (generated IDL dispatcher cap gate) */
    assert_eq(v2_raw_send(fd_no_v2, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &top_req, sizeof(top_req)), 0);
    wm_evt_error_t err;
    assert_eq(v2_raw_recv_error(srv, fd_no_v2, &err), 0);
    assert_eq(err.code, WM_ERR_PROTOCOL);
    assert_eq(err.req_type, WM_REQ_CREATE_LAYER_SURFACE_V2);

    /* Frame length / object-id / field errors and no mutation on rejection. */
    uint32_t win_before = wm_server_mapped_window_count(srv);
    uint32_t cascade_before = srv->scene.cascade_idx;
    wm_win_handle_t focus_before = srv->scene.focused_win;
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &top_req, sizeof(top_req) - 1u), 0);
    assert_eq(v2_raw_recv_error(srv, fd_a, &err), 0);
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 5u,
                          &top_req, sizeof(top_req)), 0);
    assert_eq(v2_raw_recv_error(srv, fd_a, &err), 0);
    assert_eq(err.code, WM_ERR_PROTOCOL);
    wm_req_create_layer_surface_v2_t bad = top_req;
    bad.flags = 1u;
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &bad, sizeof(bad)), 0);
    assert_eq(v2_raw_recv_error(srv, fd_a, &err), 0);
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    bad = top_req;
    bad.keyboard_interactivity = 3u;
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &bad, sizeof(bad)), 0);
    assert_eq(v2_raw_recv_error(srv, fd_a, &err), 0);
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(wm_server_mapped_window_count(srv), win_before);
    assert_eq(srv->scene.cascade_idx, cascade_before);
    assert_eq(srv->scene.focused_win, focus_before);

    /* Valid topbar on fd_a, duplicate ID -> PROTOCOL. */
    bool got_err = false;
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &top_req, sizeof(top_req)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 1u, &err, &got_err), 0);
    assert_false(got_err);
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &top_req, sizeof(top_req)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 2u, &err, &got_err), 0);
    assert_true(got_err);
    assert_eq(err.code, WM_ERR_PROTOCOL);

    /* Same top edge conflicts across connections. */
    wm_req_create_layer_surface_v2_t bad_top = top_req;
    bad_top.surface_id = 2u;
    assert_eq(v2_raw_send(fd_b, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &bad_top, sizeof(bad_top)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 3u, &err, &got_err), 0);
    assert_true(got_err);
    assert_eq(err.code, WM_ERR_INVALID_ARG);

    /* Combined top+bottom under-minimum work area: 218-32-97 = 89 < 90. */
    wm_req_create_layer_surface_v2_t tall_bottom = task_req;
    tall_bottom.surface_id = 2u;
    tall_bottom.height = 97u;
    tall_bottom.exclusive_zone = 97u;
    assert_eq(v2_raw_send(fd_b, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &tall_bottom, sizeof(tall_bottom)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 4u, &err, &got_err), 0);
    assert_true(got_err);
    assert_eq(err.code, WM_ERR_INVALID_ARG);

    /* v2 bottom bar coexists with v2 top bar on another connection. */
    assert_eq(v2_raw_send(fd_b, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &task_req, sizeof(task_req)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 5u, &err, &got_err), 0);
    assert_false(got_err);

    /* Legacy positive TOP shares the top edge and is rejected there. */
    wm_req_create_layer_surface_t legacy_top = {
        .surface_id = 4u, .width = 800u, .height = 32u, .flags = 0u,
        .layer = WM_LAYER_TOP, .exclusive_zone = 32u, .title = "LegacyTop",
    };
    assert_eq(v2_raw_send(fd_b, WM_REQ_CREATE_LAYER_SURFACE, 0u,
                          &legacy_top, sizeof(legacy_top)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 6u, &err, &got_err), 0);
    assert_true(got_err);
    assert_eq(err.code, WM_ERR_INVALID_ARG);

    /* Fixed-size NORMAL rejects mismatched ATTACH and closes the fd. */
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &content_req, sizeof(content_req)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 7u, &err, &got_err), 0);
    assert_false(got_err);
    assert_eq(v2_raw_attach_shm_fd(fd_a, 3u, 800u, 89u), 0);
    assert_eq(v2_raw_recv_error(srv, fd_a, &err), 0);
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(err.req_type, WM_REQ_ATTACH_SHM_FD);
    assert_eq(srv->clients[ci_a].rx_fd_count, 0u);

    /* Attach and commit topbar + taskbar -> four-edge work area. */
    assert_eq(v2_raw_attach_shm_fd(fd_a, 1u, 800u, 32u), 0);
    assert_eq(v2_raw_attach_shm_fd(fd_b, 2u, 800u, 96u), 0);
    pump_server_clients(srv, 4);
    wm_req_commit_t cmt = { .buffer_id = 0u, .buffer_gen = 1u, .flags = 0u };
    assert_eq(v2_raw_send(fd_a, WM_REQ_COMMIT, 1u, &cmt, sizeof(cmt)), 0);
    assert_eq(v2_raw_send(fd_b, WM_REQ_COMMIT, 2u, &cmt, sizeof(cmt)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 8u, &err, &got_err), 0);
    assert_false(got_err);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 9u, &err, &got_err), 0);
    assert_false(got_err);
    assert_eq(srv->scene.work_top, 32u);
    assert_eq(srv->scene.work_bottom, 96u);
    wm_irect_t wa = wm_scene_work_area(&srv->scene);
    assert_eq(wa.x, 0); assert_eq(wa.y, 32);
    assert_eq(wa.w, 800); assert_eq(wa.h, 90);

    /* Destroy topbar frees top edge: legacy TOP can take it; v2 top then
     * conflicts until legacy is destroyed, after which v2 reuses it. */
    assert_eq(v2_raw_send(fd_a, WM_REQ_DESTROY_SURFACE, 1u, NULL, 0u), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 10u, &err, &got_err), 0);
    assert_false(got_err);
    assert_eq(srv->scene.work_top, 0u);
    assert_eq(v2_raw_send(fd_b, WM_REQ_CREATE_LAYER_SURFACE, 0u,
                          &legacy_top, sizeof(legacy_top)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 11u, &err, &got_err), 0);
    assert_false(got_err);
    wm_req_create_layer_surface_v2_t top2 = top_req;
    top2.surface_id = 5u;
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &top2, sizeof(top2)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 12u, &err, &got_err), 0);
    assert_true(got_err);
    assert_eq(err.code, WM_ERR_INVALID_ARG);
    assert_eq(v2_raw_send(fd_b, WM_REQ_DESTROY_SURFACE, 4u, NULL, 0u), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_b, 13u, &err, &got_err), 0);
    assert_false(got_err);
    assert_eq(v2_raw_send(fd_a, WM_REQ_CREATE_LAYER_SURFACE_V2, 0u,
                          &top2, sizeof(top2)), 0);
    assert_eq(v2_raw_wait_pong(srv, fd_a, 14u, &err, &got_err), 0);
    assert_false(got_err);

    /* Disconnect releases bottom reservation. */
    close(fd_b);
    pump_server_clients(srv, 3);
    assert_eq(srv->scene.work_bottom, 0u);

    close(fd_a);
    close(fd_no_v2);
    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);
    (void)ci_b;
}

static int v2_cli_error_calls = 0;
static uint32_t v2_cli_error_code = 0u;
static void v2_cli_on_error(wm_client_t *c, uint32_t obj,
                            const wm_evt_error_t *ev, void *ud)
{
    (void)c; (void)obj; (void)ud;
    v2_cli_error_calls++;
    v2_cli_error_code = ev->code;
}

static void test_wm_surface_create_layer_ex(void)
{
    TEST_SUITE("libwm v2 confirmed create/destroy and error mapping");

    /* Server without WM_CAP_LAYER_V2 -> local ENOTSUP, no frame sent. */
    mock_wm_server_t mock;
    assert_eq(mock_server_start(&mock), 0);
    wm_client_t *mc = wm_connect(mock.sock_path, NULL, NULL);
    assert_not_null(mc);
    wm_layer_params_t mp;
    memset(&mp, 0, sizeof(mp));
    mp.layer = WM_LAYER_TOP;
    errno = 0;
    assert_null(wm_surface_create_layer_ex(mc, 800u, 32u, &mp, "NoV2"));
    assert_eq(errno, ENOTSUP);
    wm_disconnect(mc);
    mock_server_stop(&mock);

    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/os01_wm_v2cli_%d.sock", (int)getpid());
    unlink(sock_path);
    wm_server_t srv;
    wm_server_init(&srv, 800, 600);
    assert_eq(wm_server_listen(&srv, sock_path), 0);
    srv_thread_t st = { .srv = &srv, .stop = false };
    pthread_t th;
    assert_eq(pthread_create(&th, NULL, srv_loop, &st), 0);

    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_error = v2_cli_on_error;
    v2_cli_error_calls = 0;
    v2_cli_error_code = 0u;
    wm_client_t *cli = wm_connect(sock_path, &cbs, NULL);
    assert_not_null(cli);
    assert_true(wm_client_has_capability(cli, WM_CAP_LAYERS));
    assert_true(wm_client_has_capability(cli, WM_CAP_LAYER_V2));

    wm_layer_params_t top;
    memset(&top, 0, sizeof(top));
    top.layer = WM_LAYER_TOP;
    top.exclusive_zone = 32u;
    top.anchor = WM_LAYER_ANCHOR_TOP | WM_LAYER_ANCHOR_LEFT | WM_LAYER_ANCHOR_RIGHT;
    top.zone_edge = WM_LAYER_ANCHOR_TOP;
    top.keyboard_interactivity = WM_KEYBOARD_ON_DEMAND;

    wm_layer_params_t bad = top;
    bad.flags = 1u;
    errno = 0;
    assert_null(wm_surface_create_layer_ex(cli, 800u, 32u, &bad, "Bad"));
    assert_eq(errno, EINVAL);
    assert_eq(v2_cli_error_calls, 0);

    wm_surface_t *top_surf = wm_surface_create_layer_ex(cli, 800u, 32u, &top, "TopBar");
    assert_not_null(top_surf);
    assert_eq(v2_cli_error_calls, 0);
    assert_eq(v2_cli_error_code, 0u);
    assert_eq(wm_surface_get_width(top_surf), 800u);
    assert_eq(wm_surface_get_height(top_surf), 32u);

    /* v2 surfaces reject resize locally. */
    errno = 0;
    assert_eq(wm_surface_resize(top_surf, 800u, 16u), -1);
    assert_eq(errno, EINVAL);

    /* Commit first frame to map and apply the reservation. */
    wm_buffer_t buf;
    assert_eq(wm_surface_acquire_buffer(top_surf, &buf), 0);
    wm_rect_t full = { 0u, 0u, 800u, 32u };
    assert_eq(wm_surface_damage(top_surf, &full, 1u), 0);
    assert_eq(wm_surface_commit(top_surf, &buf), 0);
    assert_eq(wm_client_roundtrip(cli, 1000), 0);
    for (int i = 0; i < 50 && srv.scene.work_top != 32u; ++i) {
        usleep(2000);
    }
    assert_eq(srv.scene.work_top, 32u);
    assert_eq(wm_scene_work_area(&srv.scene).h, 568);

    assert_eq(wm_surface_destroy_confirmed(top_surf, 1000), 0);
    for (int i = 0; i < 50 && srv.scene.work_top != 0u; ++i) {
        usleep(2000);
    }
    assert_eq(srv.scene.work_top, 0u);
    assert_true(wm_client_is_connected(cli));

    wm_disconnect(cli);
    st.stop = true;
    pthread_join(th, NULL);
    wm_server_shutdown(&srv);
    unlink(sock_path);
}

static void test_wm_probe_background_helper(void)
{
    TEST_SUITE("wm_server mapped passive background helper");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 800, 600);

    uint32_t pid = 123u;
    assert_false(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 0u);

    wm_req_create_layer_surface_t wp1 = {
        .surface_id = 1u, .width = 800u, .height = 600u, .flags = 0u,
        .layer = WM_LAYER_BACKGROUND, .exclusive_zone = 0u, .title = "WP1",
    };
    srv->clients[0].in_use = true;
    srv->clients[0].peer_pid = 111u;
    wm_window_t *w1 = wm_scene_create_layer_window(&srv->scene, 0u, &wp1);
    assert_not_null(w1);
    assert_false(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 0u);

    wm_scene_mark_mapped(&srv->scene, w1->handle);
    assert_true(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 111u);

    /* A legacy active desktop is above it in z-order but is not passive. */
    wm_window_t *desk = wm_scene_create_window(&srv->scene, 1u, 1u, 800u, 600u,
                                               WM_SURFACE_FLAG_BACKGROUND, "Desk");
    assert_not_null(desk);
    wm_scene_mark_mapped(&srv->scene, desk->handle);
    assert_true(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 111u);

    /* A later passive background client becomes the topmost one. */
    srv->clients[1].in_use = true;
    srv->clients[1].peer_pid = 222u;
    wm_req_create_layer_surface_t wp2 = wp1;
    wp2.surface_id = 2u;
    wp2.title[3] = '2';
    wm_window_t *w2 = wm_scene_create_layer_window(&srv->scene, 1u, &wp2);
    assert_not_null(w2);
    wm_scene_mark_mapped(&srv->scene, w2->handle);
    assert_true(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 222u);

    wm_scene_destroy_window(&srv->scene, w2->handle);
    assert_true(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 111u);

    wm_scene_destroy_window(&srv->scene, desk->handle);
    wm_scene_destroy_window(&srv->scene, w1->handle);
    assert_false(wm_server_mapped_passive_background(srv, &pid));
    assert_eq(pid, 0u);

    wm_server_shutdown(srv);
    free(srv);
}

extern void test_wm_layer_render(void);


static void test_scale_math_and_proto_v2_extensions(void) {
    assert_true(wm_scale_is_valid(100u));
    assert_true(wm_scale_is_valid(125u));
    assert_true(wm_scale_is_valid(150u));
    assert_true(wm_scale_is_valid(200u));
    assert_false(wm_scale_is_valid(0u));
    assert_false(wm_scale_is_valid(175u));

    assert_eq(wm_scale_index(100u), 0u);
    assert_eq(wm_scale_index(125u), 1u);
    assert_eq(wm_scale_index(150u), 2u);
    assert_eq(wm_scale_index(200u), 3u);

    assert_eq(wm_scale_step(100u, 1), 125u);
    assert_eq(wm_scale_step(125u, 1), 150u);
    assert_eq(wm_scale_step(150u, 1), 200u);
    assert_eq(wm_scale_step(200u, 1), 200u);
    assert_eq(wm_scale_step(100u, -1), 100u);
    assert_eq(wm_scale_step_n(100u, 2), 150u);
    assert_eq(wm_scale_step_n(200u, -3), 100u);

    uint32_t parsed = 0u;
    assert_true(wm_scale_parse("100", &parsed) && parsed == 100u);
    assert_true(wm_scale_parse("1.25", &parsed) && parsed == 125u);
    assert_true(wm_scale_parse("150%", &parsed) && parsed == 150u);
    assert_true(wm_scale_parse("2.0", &parsed) && parsed == 200u);
    assert_false(wm_scale_parse("175", &parsed));
    assert_false(wm_scale_parse("", &parsed));

    assert_eq(wm_scale_to_logical_floor_u32(1280u, 150u), 853u);
    assert_eq(wm_scale_to_logical_floor_u32(720u, 150u), 480u);
    assert_eq(wm_scale_to_logical_floor_u32(1280u, 200u), 640u);
    assert_eq(wm_scale_to_logical_floor_u32(720u, 200u), 360u);

    for (uint32_t lw = 100u; lw <= 1280u; lw += 37u) {
        assert_eq(wm_scale_to_logical_round_u32(wm_scale_to_phys_u32(lw, 125u), 125u), lw);
        assert_eq(wm_scale_to_logical_round_u32(wm_scale_to_phys_u32(lw, 150u), 150u), lw);
        assert_eq(wm_scale_to_logical_round_u32(wm_scale_to_phys_u32(lw, 200u), 200u), lw);
    }

    static const uint32_t k_scales[4] = {100u, 125u, 150u, 200u};
    for (size_t si = 0; si < 4; si++) {
        int32_t px1 = 0, py1 = 0, px2 = 0, py2 = 0;
        uint32_t pw1 = 0, ph1 = 0, pw2 = 0, ph2 = 0;
        wm_scale_rect_to_phys(13, 17, 101u, 55u, k_scales[si], &px1, &py1, &pw1, &ph1);
        wm_scale_rect_to_phys(114, 17, 73u, 55u, k_scales[si], &px2, &py2, &pw2, &ph2);
        assert_eq(px1 + (int32_t)pw1, px2);
        assert_eq(py1, py2);
        assert_eq(ph1, ph2);
    }

    assert_eq(wm_scale_to_phys_i32(-10, 150u), -15);
    assert_eq(wm_scale_to_logical_i32(-15, 150u), -10);

    assert_eq(sizeof(wm_req_set_scale_t), 8u);
    assert_eq(sizeof(wm_req_set_buffer_scale_t), 8u);
    assert_eq(sizeof(wm_evt_output_scale_t), 24u);
    assert_eq(sizeof(wm_evt_welcome_t), 24u);

    wm_evt_output_scale_t ev = {
        .scale_pct = 150u,
        .logical_width = 853u,
        .logical_height = 480u,
        .phys_width = 1280u,
        .phys_height = 720u,
        .reserved = 0u,
    };
    uint8_t wire[sizeof(wm_msg_hdr_t) + sizeof(ev)];
    size_t wlen = 0u;
    assert_eq(wm_proto_encode_frame(wire, sizeof(wire), WM_EVT_OUTPUT_SCALE, 0u,
                                    &ev, (uint32_t)sizeof(ev), &wlen), 0);
    wm_msg_hdr_t hdr;
    const uint8_t *out_p = NULL;
    size_t consumed = 0u;
    assert_eq(wm_proto_try_decode_frame(wire, wlen, &hdr, &out_p, &consumed), 1);
    assert_eq(hdr.type, WM_EVT_OUTPUT_SCALE);
    assert_eq(hdr.length, (uint32_t)sizeof(ev));
    wm_evt_output_scale_t dec;
    memcpy(&dec, out_p, sizeof(dec));
    assert_eq(dec.scale_pct, 150u);
    assert_eq(dec.logical_width, 853u);
    assert_eq(dec.phys_width, 1280u);
}


typedef struct scale_cb_state {
    uint32_t output_scale_calls;
    uint32_t last_scale_pct;
    uint32_t last_logical_w;
    uint32_t last_logical_h;
    uint32_t last_phys_w;
    uint32_t last_phys_h;
} scale_cb_state_t;

static void test_on_output_scale(wm_client_t *client,
                                 const wm_evt_output_scale_t *evt,
                                 void *user_data)
{
    (void)client;
    scale_cb_state_t *st = (scale_cb_state_t *)user_data;
    st->output_scale_calls++;
    st->last_scale_pct = evt->scale_pct;
    st->last_logical_w = evt->logical_width;
    st->last_logical_h = evt->logical_height;
    st->last_phys_w = evt->phys_width;
    st->last_phys_h = evt->phys_height;
}

static void test_wm_hidpi_scaling_and_runtime_switch(void)
{
    char sock_path[128];
    snprintf(sock_path, sizeof(sock_path), "/tmp/wm-scale-test-%d.sock", (int)getpid());
    unlink(sock_path);

    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_true(srv != NULL);
    wm_server_init_scaled(srv, 1280, 720, WM_SCALE_PCT_150);
    assert_eq(srv->scene.phys_w, 1280);
    assert_eq(srv->scene.phys_h, 720);
    assert_eq(srv->scene.scale_pct, WM_SCALE_PCT_150);
    assert_eq(srv->scene.screen_w, 1280);
    assert_eq(srv->scene.screen_h, 720);
    assert_eq((int)srv->scene.form_factor, (int)WM_FORM_COMPACT);

    wm_scene_handle_pointer_phys(&srv->scene, 300, 150, 0, 0, 0);
    assert_eq(srv->scene.phys_ptr_x, 300);
    assert_eq(srv->scene.phys_ptr_y, 150);
    assert_eq(srv->scene.ptr_x, 300);
    assert_eq(srv->scene.ptr_y, 150);

    assert_eq(wm_server_listen(srv, sock_path), 0);

    scale_cb_state_t st;
    memset(&st, 0, sizeof(st));
    wm_callbacks_t cbs;
    memset(&cbs, 0, sizeof(cbs));
    cbs.on_output_scale = test_on_output_scale;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1u);
    assert_eq(connect(fd, (struct sockaddr *)&addr, sizeof(addr)), 0);

    uint8_t wbuf[256];
    size_t wlen = 0;
    wm_req_hello_t hello = {
        .client_version = WM_PROTO_VERSION,
        .capabilities = WM_CAP_SHM_FD | WM_CAP_CLIPBOARD | WM_CAP_SCALE,
        .reserved0 = 0u,
        .reserved1 = 0u,
    };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_HELLO, 0u,
                                    &hello, sizeof(hello), &wlen), 0);
    assert_eq(send(fd, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 4);

    uint8_t rbuf[1024];
    ssize_t rn = recv(fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    wm_msg_hdr_t rhdr;
    const uint8_t *rpay = NULL;
    size_t rcons = 0;
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_WELCOME);
    wm_evt_welcome_t wel;
    memcpy(&wel, rpay, sizeof(wel));
    assert_true((wel.capabilities & WM_CAP_SCALE) != 0u);
    assert_eq(wel.scale_pct, WM_SCALE_PCT_150);
    assert_eq(wel.screen_width, 1280u);
    assert_eq(wel.screen_height, 720u);

    uint32_t phys_w = wm_scale_to_phys_u32(301u, WM_SCALE_PCT_150);
    uint32_t phys_h = wm_scale_to_phys_u32(201u, WM_SCALE_PCT_150);
    assert_eq(phys_w, 452u);
    assert_eq(phys_h, 302u);

    wm_req_create_surface_t cs;
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 1u;
    cs.width = phys_w;
    cs.height = phys_h;
    cs.flags = WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE;
    strncpy(cs.title, "HiDPI", sizeof(cs.title) - 1u);
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_CREATE_SURFACE, 0u,
                                    &cs, sizeof(cs), &wlen), 0);
    assert_eq(send(fd, wbuf, wlen, 0), (ssize_t)wlen);

    wm_req_set_buffer_scale_t sbs = { .scale_pct = WM_SCALE_PCT_150, .reserved = 0u };
    uint8_t sbf[sizeof(wm_msg_hdr_t) + sizeof(sbs)];
    size_t sblen = 0u;
    assert_eq(wm_proto_encode_req_set_buffer_scale(sbf, sizeof(sbf),
                                                   WM_PROTO_VERSION, 1u,
                                                   &sbs, &sblen), 0);
    assert_eq(send(fd, sbf, sblen, 0), (ssize_t)sblen);

    char shm_name[64];
    char shm_path[64];
    snprintf(shm_name, sizeof(shm_name), "wm_%u_1_0_1", (unsigned)getpid());
    snprintf(shm_path, sizeof(shm_path), "/%s", shm_name);
    shm_unlink(shm_path);
    int sfd = shm_open(shm_path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    assert_true(sfd >= 0);
    uint32_t stride = phys_w * 4u;
    uint32_t bsize = stride * phys_h;
    assert_eq(ftruncate(sfd, (off_t)bsize), 0);

    wm_req_attach_shm_t ash;
    memset(&ash, 0, sizeof(ash));
    ash.buffer_id = 0u;
    ash.buffer_gen = 1u;
    ash.width = phys_w;
    ash.height = phys_h;
    ash.stride = stride;
    ash.format = WM_FORMAT_XRGB8888;
    ash.byte_size = bsize;
    strncpy(ash.shm_name, shm_name, sizeof(ash.shm_name) - 1u);
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_ATTACH_SHM, 1u,
                                    &ash, sizeof(ash), &wlen), 0);
    assert_eq(send(fd, wbuf, wlen, 0), (ssize_t)wlen);
    close(sfd);

    wm_req_commit_t cmt = { .buffer_id = 0u, .buffer_gen = 1u, .flags = 0u };
    assert_eq(wm_proto_encode_frame(wbuf, sizeof(wbuf), WM_REQ_COMMIT, 1u,
                                    &cmt, sizeof(cmt), &wlen), 0);
    assert_eq(send(fd, wbuf, wlen, 0), (ssize_t)wlen);
    pump_server_clients(srv, 6);

    wm_window_t *win = wm_scene_find_by_client_surface(&srv->scene, 0u, 1u);
    assert_true(win != NULL && win->mapped);
    assert_eq(win->content_w, phys_w);
    assert_eq(win->content_h, phys_h);
    const wm_shm_slot_t *slot = wm_server_get_active_slot(srv, win->handle);
    assert_true(slot != NULL);
    assert_eq(slot->width, phys_w);
    assert_eq(slot->height, phys_h);
    assert_eq(slot->buffer_scale_pct, WM_SCALE_PCT_150);

    (void)recv(fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);

    wm_req_set_scale_t ss = { .scale_pct = WM_SCALE_PCT_200, .reserved = 0u };
    uint8_t ssf[sizeof(wm_msg_hdr_t) + sizeof(ss)];
    size_t sslen = 0u;
    assert_eq(wm_proto_encode_req_set_scale(ssf, sizeof(ssf), WM_PROTO_VERSION, 0u,
                                            &ss, &sslen), 0);
    assert_eq(send(fd, ssf, sslen, 0), (ssize_t)sslen);
    pump_server_clients(srv, 6);

    assert_eq(srv->scene.scale_pct, WM_SCALE_PCT_200);
    assert_eq(srv->scene.screen_w, 1280);
    assert_eq(srv->scene.screen_h, 720);

    rn = recv(fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    size_t off = 0;
    bool got_scale = false;
    while (off < (size_t)rn) {
        int rc = wm_proto_try_decode_frame(rbuf + off, (size_t)rn - off,
                                           &rhdr, &rpay, &rcons);
        assert_eq(rc, 1);
        if (rhdr.type == WM_EVT_OUTPUT_SCALE) {
            wm_evt_output_scale_t sev;
            memcpy(&sev, rpay, sizeof(sev));
            assert_eq(sev.scale_pct, WM_SCALE_PCT_200);
            assert_eq(sev.logical_width, 640u);
            assert_eq(sev.logical_height, 360u);
            assert_eq(sev.phys_width, 1280u);
            assert_eq(sev.phys_height, 720u);
            got_scale = true;
        }
        off += rcons;
    }
    assert_true(got_scale);

    assert_eq(wm_scene_request_grab(&srv->scene, win->handle, WM_GRAB_KEYBOARD, 0u), 0);
    assert_eq(srv->scene.keyboard_grab_win, win->handle);

    wm_evt_key_t kminus = {
        .physical_key = 0x0Cu,
        .modifiers = WM_MOD_LCTRL_BIT | WM_MOD_LALT_BIT,
        .codepoint = '-',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &kminus);
    assert_eq(srv->scene.scale_pct, WM_SCALE_PCT_150);

    wm_evt_key_t kplus = {
        .physical_key = 0x0Du,
        .modifiers = WM_MOD_LCTRL_BIT | WM_MOD_LALT_BIT,
        .codepoint = '=',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &kplus);
    assert_eq(srv->scene.scale_pct, WM_SCALE_PCT_200);

    wm_evt_key_t kzero = {
        .physical_key = 0x0Bu,
        .modifiers = WM_MOD_LCTRL_BIT | WM_MOD_LALT_BIT,
        .codepoint = '0',
        .action = WM_KEY_DOWN,
        .reserved = 0u,
    };
    wm_scene_handle_key(&srv->scene, &kzero);
    assert_eq(srv->scene.scale_pct, WM_SCALE_PCT_100);

    pump_server_clients(srv, 4);
    while (recv(fd, rbuf, sizeof(rbuf), MSG_DONTWAIT) > 0) {
    }
    srv->clients[0].is_tcp = true;
    srv->clients[0].v2_rx_buf = (uint8_t *)malloc(WM_CLIENT_V2_RX_CAP);
    srv->clients[0].v2_rx_cap = WM_CLIENT_V2_RX_CAP;
    wm_req_set_scale_t ss2 = { .scale_pct = WM_SCALE_PCT_150, .reserved = 0u };
    assert_eq(wm_proto_encode_req_set_scale(ssf, sizeof(ssf), WM_PROTO_VERSION, 0u,
                                            &ss2, &sslen), 0);
    assert_eq(send(fd, ssf, sslen, 0), (ssize_t)sslen);
    pump_server_clients(srv, 4);
    assert_eq(srv->scene.scale_pct, WM_SCALE_PCT_100);
    rn = recv(fd, rbuf, sizeof(rbuf), MSG_DONTWAIT);
    assert_true(rn > 0);
    assert_eq(wm_proto_try_decode_frame(rbuf, (size_t)rn, &rhdr, &rpay, &rcons), 1);
    assert_eq(rhdr.type, WM_EVT_ERROR);
    wm_evt_error_t err;
    memcpy(&err, rpay, sizeof(err));
    assert_eq(err.code, WM_ERR_PERMISSION);
    assert_eq(err.req_type, WM_REQ_SET_SCALE);

    close(fd);
    (void)cbs;
    (void)st;
    wm_server_shutdown(srv);
    free(srv);
    shm_unlink(shm_path);
    unlink(sock_path);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_abi_sizes, NULL, test_abi_sizes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_wire, NULL, test_wm_layer_wire, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_limits, NULL, test_wm_layer_limits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_v2_wire, NULL, test_wm_layer_v2_wire, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_v2_validate, NULL, test_wm_layer_v2_validate, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_order_and_focus, NULL, test_wm_layer_order_and_focus, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_work_area, NULL, test_wm_layer_work_area, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_v2_geometry, NULL, test_wm_layer_v2_geometry, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_v2_work_area, NULL, test_wm_layer_v2_work_area, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_v2_focus_keyboard, NULL, test_wm_layer_v2_focus_keyboard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_render, NULL, test_wm_layer_render, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_server_unix, NULL, test_wm_layer_server_unix, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_layer_v2_server_unix, NULL, test_wm_layer_v2_server_unix, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_surface_create_layer_ex, NULL, test_wm_surface_create_layer_ex, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_probe_background_helper, NULL, test_wm_probe_background_helper, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_encode_decode_roundtrip_and_splitting, NULL, test_encode_decode_roundtrip_and_splitting, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_malformed_frames, NULL, test_malformed_frames, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_v2_framing_and_lz4, NULL, test_v2_framing_and_lz4, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shm_name_validation, NULL, test_shm_name_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_surface_dims_validation, NULL, test_surface_dims_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_clipboard_abi_and_framing, NULL, test_clipboard_abi_and_framing, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_client_end_to_end, NULL, test_wm_client_end_to_end, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_rect_subtract_and_occlude, NULL, test_wm_rect_subtract_and_occlude, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_rect_finalize_disjoint, NULL, test_wm_rect_finalize_disjoint, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_scene_layout_ssd_and_interactions, NULL, test_wm_scene_layout_ssd_and_interactions, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_scene_focus_pointer_and_grab, NULL, test_wm_scene_focus_pointer_and_grab, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_server_af_unix_and_shm, NULL, test_wm_server_af_unix_and_shm, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_server_shm_fd_security_and_caps, NULL, test_wm_server_shm_fd_security_and_caps, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_scene_background_layer, NULL, test_wm_scene_background_layer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_wallpaper_decode_scale_and_errors, NULL, test_wm_wallpaper_decode_scale_and_errors, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_server_clipboard_ipc, NULL, test_wm_server_clipboard_ipc, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_scale_math_and_proto_v2_extensions, NULL, test_scale_math_and_proto_v2_extensions, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_hidpi_scaling_and_runtime_switch, NULL, test_wm_hidpi_scaling_and_runtime_switch, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_idl_roundtrip_all, NULL, test_wm_idl_roundtrip_all, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_idl_decode_bounds, NULL, test_wm_idl_decode_bounds, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_idl_dispatch_gates, NULL, test_wm_idl_dispatch_gates, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_client_idl_dispatch, NULL, test_wm_client_idl_dispatch, NULL);
#include "wm_control.h"

static void test_control_syntax(void)
{
    TEST_SUITE("wm_control resize syntax validation");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1024, 768);

    srv->clients[0].in_use = true;
    srv->clients[0].greeted = true;
    srv->clients[0].fd = 10;
    srv->clients[0].chan.negotiated_version = WM_PROTO_VERSION;

    wm_window_t *w = wm_scene_create_window(&srv->scene, 0, 1, 200, 150,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                            "norm");
    assert_not_null(w);
    wm_scene_mark_mapped(&srv->scene, w->handle);
    wm_scene_set_focus(&srv->scene, w->handle);

    const char *good[] = { "96 64", "640 400\n" };
    for (size_t i = 0; i < 2; i++) {
        wm_ctl_msg_t m;
        memset(&m, 0, sizeof(m));
        m.epoch = 1; m.id = i + 1; m.op = WM_CTL_SET_SIZE;
        m.len = (uint32_t)strlen(good[i]);
        memcpy(m.data, good[i], m.len);
        srv->clients[0].tx_len = 0;
        wm_control_dispatch(srv, &m);
        assert_eq(0, m.status);
        assert_eq(0u, m.len);
        assert_eq(1u, m.epoch);
        assert_eq(i + 1, m.id);
    }

    const char *bad_syntax[] = { "0 1", "+96 64", "096 64", "96  64", "96 64\n\n" };
    for (size_t i = 0; i < 5; i++) {
        wm_ctl_msg_t m;
        memset(&m, 0, sizeof(m));
        m.epoch = 2; m.id = 10 + i; m.op = WM_CTL_SET_SIZE;
        m.len = (uint32_t)strlen(bad_syntax[i]);
        memcpy(m.data, bad_syntax[i], m.len);
        wm_control_dispatch(srv, &m);
        assert_eq(-EINVAL, m.status);
    }

    const char *bad_range[] = { "95 64", "96 63", "4096 4097" };
    for (size_t i = 0; i < 3; i++) {
        wm_ctl_msg_t m;
        memset(&m, 0, sizeof(m));
        m.epoch = 2; m.id = 20 + i; m.op = WM_CTL_SET_SIZE;
        m.len = (uint32_t)strlen(bad_range[i]);
        memcpy(m.data, bad_range[i], m.len);
        wm_control_dispatch(srv, &m);
        assert_eq(-ERANGE, m.status);
    }

    free(srv);
}

static void test_control_resize(void)
{
    TEST_SUITE("wm_control resize dispatch & queue failure");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1024, 768);

    /* No focused window -> -ENOENT. */
    wm_ctl_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_GET_SIZE;
    wm_control_dispatch(srv, &m);
    assert_eq(-ENOENT, m.status);

    srv->clients[0].in_use = true;
    srv->clients[0].greeted = true;
    srv->clients[0].fd = 10;
    srv->clients[0].chan.negotiated_version = WM_PROTO_VERSION;
    srv->clients[1].in_use = true;
    srv->clients[1].greeted = true;
    srv->clients[1].fd = 11;
    srv->clients[1].chan.negotiated_version = WM_PROTO_VERSION;

    wm_window_t *w0 = wm_scene_create_window(&srv->scene, 0, 1, 200, 150,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "w0");
    wm_window_t *w1 = wm_scene_create_window(&srv->scene, 1, 2, 300, 200,
                                             WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                             "w1");
    wm_scene_mark_mapped(&srv->scene, w0->handle);
    wm_scene_mark_mapped(&srv->scene, w1->handle);
    wm_scene_set_focus(&srv->scene, w1->handle);

    /* GET_SIZE reads committed content dims. */
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_GET_SIZE;
    wm_control_dispatch(srv, &m);
    assert_eq(0, m.status);
    assert_true(m.len == 8 && memcmp(m.data, "300 200\n", 8) == 0);

    /* SET_SIZE enqueues CONFIGURE only to focused window (client 1). */
    srv->clients[0].tx_len = 0;
    srv->clients[1].tx_len = 0;
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_SET_SIZE;
    memcpy(m.data, "400 250", 7);
    m.len = 7;
    wm_control_dispatch(srv, &m);
    assert_eq(0, m.status);
    assert_eq(0u, srv->clients[0].tx_len);
    assert_true(srv->clients[1].tx_len > 0u);
    uint32_t saved_serial = w1->pending_cfg_serial;
    assert_true(saved_serial != 0u);

    /* Saturated queue -> -EAGAIN, pending_cfg_serial preserved. */
    srv->clients[1].tx_len = WM_CLIENT_TX_CAP;
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_SET_SIZE;
    memcpy(m.data, "410 260", 7);
    m.len = 7;
    wm_control_dispatch(srv, &m);
    assert_eq(-EAGAIN, m.status);
    assert_eq(saved_serial, w1->pending_cfg_serial);

    /* TCP client -> -EOPNOTSUPP. */
    srv->clients[1].is_tcp = true;
    srv->clients[1].tx_len = 0;
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_SET_SIZE;
    memcpy(m.data, "410 260", 7);
    m.len = 7;
    wm_control_dispatch(srv, &m);
    assert_eq(-EOPNOTSUPP, m.status);
    srv->clients[1].is_tcp = false;

    /* Grab held -> -EBUSY. */
    srv->scene.pointer_grab_win = w1->handle;
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_SET_SIZE;
    memcpy(m.data, "410 260", 7);
    m.len = 7;
    wm_control_dispatch(srv, &m);
    assert_eq(-EBUSY, m.status);
    srv->scene.pointer_grab_win = 0;

    free(srv);
}

static void test_control_clipboard(void)
{
    TEST_SUITE("wm_control clipboard dispatch & broadcast");
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 800, 600);

    srv->clients[0].in_use = true;
    srv->clients[0].greeted = true;
    srv->clients[0].chan.negotiated_version = WM_PROTO_VERSION;
    srv->clients[0].chan.negotiated_caps = WM_CAP_CLIPBOARD;
    srv->clients[1].in_use = true;
    srv->clients[1].greeted = true;
    srv->clients[1].chan.negotiated_version = WM_PROTO_VERSION;
    srv->clients[1].chan.negotiated_caps = 0u; /* not negotiated */

    srv->clipboard_gen = UINT32_MAX;
    wm_ctl_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_SET_CLIP;
    memcpy(m.data, "hello", 5);
    m.len = 5;
    wm_control_dispatch(srv, &m);
    assert_eq(0, m.status);
    assert_eq(1u, srv->clipboard_gen); /* wrapped skipping 0 */
    assert_eq(5u, srv->clipboard_len);
    assert_true(srv->clients[0].tx_len > 0u);
    assert_eq(0u, srv->clients[1].tx_len);

    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_GET_CLIP;
    wm_control_dispatch(srv, &m);
    assert_eq(0, m.status);
    assert_eq(5u, m.len);
    assert_true(memcmp(m.data, "hello", 5) == 0);

    memset(&m, 0, sizeof(m));
    m.op = WM_CTL_CLEAR_CLIP;
    wm_control_dispatch(srv, &m);
    assert_eq(0, m.status);
    assert_eq(0u, srv->clipboard_len);
    assert_eq(2u, srv->clipboard_gen);

    free(srv);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_control_syntax, NULL, test_control_syntax, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_control_resize, NULL, test_control_resize, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_control_clipboard, NULL, test_control_clipboard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_server_stray_fd_and_unified_errors, NULL, test_wm_server_stray_fd_and_unified_errors, NULL);


static void test_gui6c_proto_wire_roundtrip_and_bounds(void)
{
    TEST_SUITE("GUI-6C wire codecs, ABI sizes & tail struct validation");
    _Static_assert(sizeof(wm_shell_window_info_t) == 100u, "wm_shell_window_info ABI");
    _Static_assert(sizeof(wm_req_create_layer_surface_v2_t) == 116u, "layer_v2 ABI");
    _Static_assert(sizeof(wm_req_set_input_rect_t) == 24u, "set_input_rect ABI");
    _Static_assert(sizeof(wm_req_shell_list_windows_t) == 8u, "shell_list_windows ABI");
    _Static_assert(sizeof(wm_req_shell_window_action_t) == 16u, "shell_window_action ABI");
    _Static_assert(sizeof(wm_req_shell_set_config_t) == 24u, "shell_set_config ABI");
    _Static_assert(sizeof(wm_evt_shell_window_list_t) == 24u, "shell_window_list hdr ABI");
    _Static_assert(sizeof(wm_evt_shell_hotkey_t) == 8u, "shell_hotkey ABI");
    _Static_assert(sizeof(wm_evt_dismiss_t) == 8u, "dismiss ABI");

    uint8_t buf[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    size_t written = 0;

    /* 1. set_input_rect round-trip + non-zero reserved + truncated */
    wm_req_set_input_rect_t ir = {
        .flags = WM_INPUT_RECT_CUSTOM, .x = 10, .y = 20, .w = 100, .h = 40, .reserved = 0
    };
    assert_eq(0, wm_proto_encode_req_set_input_rect(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &ir, &written));
    assert_eq(sizeof(wm_msg_hdr_t) + 24u, written);
    wm_req_set_input_rect_t ir_out;
    assert_eq(0, wm_proto_decode_req_set_input_rect(buf + sizeof(wm_msg_hdr_t), 24u, &ir_out));
    assert_eq(100u, ir_out.w);
    assert_eq(-1, wm_proto_decode_req_set_input_rect(buf + sizeof(wm_msg_hdr_t), 20u, &ir_out));
    ir.reserved = 1u;
    assert_eq(-1, wm_proto_encode_req_set_input_rect(buf, sizeof(buf), WM_PROTO_VERSION, 7u, &ir, &written));

    /* 2. shell_list_windows / shell_window_action / shell_set_config */
    wm_req_shell_list_windows_t sl = { .serial = 42u, .reserved = 0u };
    assert_eq(0, wm_proto_encode_req_shell_list_windows(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &sl, &written));
    wm_req_shell_list_windows_t sl_out;
    assert_eq(0, wm_proto_decode_req_shell_list_windows(buf + sizeof(wm_msg_hdr_t), 8u, &sl_out));
    assert_eq(42u, sl_out.serial);

    wm_req_shell_window_action_t sa = {
        .target_handle = 3u, .action = WM_SHELL_ACT_CLOSE_ALL, .reserved0 = 0u, .reserved1 = 0u
    };
    assert_eq(0, wm_proto_encode_req_shell_window_action(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &sa, &written));
    wm_req_shell_window_action_t sa_out;
    assert_eq(0, wm_proto_decode_req_shell_window_action(buf + sizeof(wm_msg_hdr_t), 16u, &sa_out));
    assert_eq((uint32_t)WM_SHELL_ACT_CLOSE_ALL, sa_out.action);
    sa.action = 99u;
    assert_eq(-1, wm_proto_encode_req_shell_window_action(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &sa, &written));

    wm_req_shell_set_config_t sc = {
        .field_mask = WM_SHELL_CFG_SCALE | WM_SHELL_CFG_DARK_MODE,
        .scale_pct = 150u, .theme_seed = 0u, .dark_mode = 1u, .focus_ring_dp = 0u, .reserved = 0u
    };
    assert_eq(0, wm_proto_encode_req_shell_set_config(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &sc, &written));
    wm_req_shell_set_config_t sc_out;
    assert_eq(0, wm_proto_decode_req_shell_set_config(buf + sizeof(wm_msg_hdr_t), 24u, &sc_out));
    assert_eq(150u, sc_out.scale_pct);

    /* 3. shell_window_list tail struct validation (valid + bad layer/mode/flags/title + count>32) */
    wm_evt_shell_window_list_t wl = {
        .generation = 1u, .focused_handle = 5u, .form_factor = 1u,
        .scale_pct = 150u, .flags = WM_SHELL_STATE_DARK_MODE, .count = 1u
    };
    wm_shell_window_info_t info;
    memset(&info, 0, sizeof(info));
    info.handle = 5u;
    info.pid = 123u;
    info.layer = WM_LAYER_NORMAL;
    info.mode = WM_SHELL_MODE_MAXIMIZED;
    info.flags = WM_SHELL_WIN_FOCUSED | WM_SHELL_WIN_DECORATED;
    info.frame_w = 800u;
    info.frame_h = 600u;
    snprintf(info.title, sizeof(info.title), "Terminal");
    assert_eq(0, wm_proto_encode_evt_shell_window_list(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &wl, &info, &written));
    assert_eq(sizeof(wm_msg_hdr_t) + 24u + 100u, written);
    wm_evt_shell_window_list_view_t wl_view;
    assert_eq(0, wm_proto_decode_evt_shell_window_list(buf + sizeof(wm_msg_hdr_t), 124u, &wl_view));
    assert_eq(1u, wl_view.hdr.count);
    assert_eq(5u, wl_view.windows[0].handle);

    /* Bad tail layer */
    wm_shell_window_info_t bad = info;
    bad.layer = 99u;
    assert_eq(-1, wm_proto_encode_evt_shell_window_list(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &wl, &bad, &written));
    /* Bad tail mode */
    bad = info; bad.mode = 99u;
    assert_eq(-1, wm_proto_encode_evt_shell_window_list(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &wl, &bad, &written));
    /* Bad tail flags */
    bad = info; bad.flags = 1u << 30;
    assert_eq(-1, wm_proto_encode_evt_shell_window_list(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &wl, &bad, &written));
    /* Unterminated tail title */
    bad = info; memset(bad.title, 'A', sizeof(bad.title));
    assert_eq(-1, wm_proto_encode_evt_shell_window_list(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &wl, &bad, &written));
    /* Wire tamper on decode path */
    uint8_t tampered[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    memcpy(tampered, buf, written);
    memset(tampered + sizeof(wm_msg_hdr_t) + 24u + offsetof(wm_shell_window_info_t, title), 'X', WM_TITLE_MAX);
    assert_eq(-1, wm_proto_decode_evt_shell_window_list(tampered + sizeof(wm_msg_hdr_t), 124u, &wl_view));
    /* Count > 32 */
    wl.count = WM_SHELL_MAX_WINDOWS + 1u;
    assert_eq(-1, wm_proto_encode_evt_shell_window_list(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &wl, &info, &written));

    /* 4. shell_hotkey & dismiss */
    wm_evt_shell_hotkey_t hk = { .hotkey = WM_SHELL_HK_LAUNCHER, .reserved = 0u };
    assert_eq(0, wm_proto_encode_evt_shell_hotkey(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &hk, &written));
    wm_evt_shell_hotkey_t hk_out;
    assert_eq(0, wm_proto_decode_evt_shell_hotkey(buf + sizeof(wm_msg_hdr_t), 8u, &hk_out));
    assert_eq((uint32_t)WM_SHELL_HK_LAUNCHER, hk_out.hotkey);

    wm_evt_dismiss_t dm = { .reason = WM_DISMISS_OUTSIDE_CLICK, .reserved = 0u };
    assert_eq(0, wm_proto_encode_evt_dismiss(buf, sizeof(buf), WM_PROTO_VERSION, 9u, &dm, &written));
    wm_evt_dismiss_t dm_out;
    assert_eq(0, wm_proto_decode_evt_dismiss(buf + sizeof(wm_msg_hdr_t), 8u, &dm_out));
    assert_eq((uint32_t)WM_DISMISS_OUTSIDE_CLICK, dm_out.reason);

    /* 5. AUTO_DISMISS allowed only on Layer V2 OVERLAY; rejected on TOP/BACKGROUND & v1 create_surface/create_layer_surface */
    wm_req_create_layer_surface_v2_t lv2;
    memset(&lv2, 0, sizeof(lv2));
    lv2.surface_id = 1u; lv2.width = 200u; lv2.height = 100u;
    lv2.layer = WM_LAYER_OVERLAY;
    lv2.flags = WM_SURFACE_FLAG_AUTO_DISMISS;
    assert_eq(0, wm_proto_validate_layer_v2(&lv2, 1280u, 720u));
    lv2.layer = WM_LAYER_TOP;
    assert_eq(-1, wm_proto_validate_layer_v2(&lv2, 1280u, 720u));
    lv2.layer = WM_LAYER_BACKGROUND;
    assert_eq(-1, wm_proto_validate_layer_v2(&lv2, 1280u, 720u));

    wm_req_create_surface_t cs;
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 1u; cs.width = 100u; cs.height = 100u; cs.flags = WM_SURFACE_FLAG_AUTO_DISMISS;
    assert_eq(-1, wm_proto_encode_req_create_surface(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &cs, &written));
    wm_req_create_layer_surface_t lv1;
    memset(&lv1, 0, sizeof(lv1));
    lv1.surface_id = 1u; lv1.width = 100u; lv1.height = 100u; lv1.layer = WM_LAYER_OVERLAY;
    lv1.flags = WM_SURFACE_FLAG_AUTO_DISMISS;
    assert_eq(-1, wm_proto_encode_req_create_layer_surface(buf, sizeof(buf), WM_PROTO_VERSION, 0u, &lv1, &written));
}

HOST_CASE(HOSTTEST_SUITE_ID, test_gui6c_proto_wire_roundtrip_and_bounds, NULL, test_gui6c_proto_wire_roundtrip_and_bounds, NULL);
static void test_wm_cursor_proto_and_client(void)
{
    TEST_SUITE("libwm cursor protocol codec and client validation");

    assert_eq(WM_CAP_CURSOR, 1u << 9);
    _Static_assert(sizeof(wm_req_set_cursor_t) == 8u, "set_cursor ABI");

    uint8_t buf[sizeof(wm_msg_hdr_t) + 64u];
    size_t written = 0u;

    /* Valid round-trip for all 9 cursor shapes */
    for (uint32_t s = 0u; s <= (uint32_t)WM_CURSOR_NOT_ALLOWED; s++) {
        wm_req_set_cursor_t req = { .shape = s, .reserved = 0u };
        assert_eq(0, wm_proto_encode_req_set_cursor(buf, sizeof(buf), WM_PROTO_VERSION, 42u, &req, &written));
        assert_eq(sizeof(wm_msg_hdr_t) + sizeof(wm_req_set_cursor_t), written);
        wm_req_set_cursor_t out;
        assert_eq(0, wm_proto_decode_req_set_cursor(buf + sizeof(wm_msg_hdr_t), sizeof(wm_req_set_cursor_t), &out));
        assert_eq(s, out.shape);
        assert_eq(0u, out.reserved);
    }

    /* Out-of-range shape rejected on encode & decode */
    wm_req_set_cursor_t bad_shape = { .shape = 9u, .reserved = 0u };
    assert_eq(-1, wm_proto_encode_req_set_cursor(buf, sizeof(buf), WM_PROTO_VERSION, 42u, &bad_shape, &written));
    wm_req_set_cursor_t out_bad;
    assert_eq(-1, wm_proto_decode_req_set_cursor((const uint8_t *)&bad_shape, sizeof(bad_shape), &out_bad));

    /* Non-zero reserved rejected */
    wm_req_set_cursor_t bad_res = { .shape = WM_CURSOR_TEXT, .reserved = 1u };
    assert_eq(-1, wm_proto_encode_req_set_cursor(buf, sizeof(buf), WM_PROTO_VERSION, 42u, &bad_res, &written));
    assert_eq(-1, wm_proto_decode_req_set_cursor((const uint8_t *)&bad_res, sizeof(bad_res), &out_bad));

    /* Truncated payload rejected */
    wm_req_set_cursor_t ok = { .shape = WM_CURSOR_POINTER, .reserved = 0u };
    assert_eq(-1, wm_proto_decode_req_set_cursor((const uint8_t *)&ok, 4u, &out_bad));

    /* Client API validation: NULL surface, out-of-range shape, ENOTSUP when server lacks WM_CAP_CURSOR */
    errno = 0;
    assert_eq(-1, wm_surface_set_cursor(NULL, WM_CURSOR_TEXT));
    assert_eq(EINVAL, errno);

    mock_wm_server_t mock;
    assert_eq(mock_server_start(&mock), 0);
    wm_client_t *mc = wm_connect(mock.sock_path, NULL, NULL);
    assert_not_null(mc);
    wm_surface_t *ms = wm_surface_create(mc, 100u, 80u, 0u, "CurTest");
    assert_not_null(ms);

    errno = 0;
    assert_eq(-1, wm_surface_set_cursor(ms, (wm_cursor_shape_t)99u));
    assert_eq(EINVAL, errno);

    errno = 0;
    assert_eq(-1, wm_surface_set_cursor(ms, WM_CURSOR_TEXT));
    assert_eq(ENOTSUP, errno);

    wm_surface_destroy(ms);
    wm_disconnect(mc);
    mock_server_stop(&mock);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_wm_cursor_proto_and_client, NULL, test_wm_cursor_proto_and_client, NULL);
#include "wm_render.h"
#include "internal.h"

static void test_wm_cursor_arbitration_and_dirty(void)
{
    TEST_SUITE("wm compositor cursor arbitration, IPC sync, and hotspot dirty tracking");

    /* 1. Scene arbitration across SSD zones, client shape, grab, and active interactions */
    wm_scene_t scene;
    wm_scene_init(&scene, 1280, 720, NULL, NULL);

    wm_window_t *w = wm_scene_create_window(&scene, 1u, 1u, 300u, 200u,
                                            WM_SURFACE_FLAG_DECORATED | WM_SURFACE_FLAG_RESIZABLE,
                                            "CurWin");
    assert_not_null(w);
    wm_win_handle_t h = w->handle;
    assert_true(h != 0u);
    w->mapped = true;
    assert_eq(0, wm_scene_set_window_cursor(&scene, h, WM_CURSOR_TEXT));
    assert_eq(-1, wm_scene_set_window_cursor(&scene, h, (wm_cursor_shape_t)99u));

    /* Background -> ARROW */
    scene.ptr_x = 1;
    scene.ptr_y = 1;
    assert_eq((uint32_t)WM_CURSOR_ARROW, (uint32_t)wm_scene_effective_cursor(&scene));

    /* Client interior -> window's cursor_shape (TEXT) */
    wm_irect_t cr = wm_window_content_rect(w);
    scene.ptr_x = cr.x + cr.w / 2;
    scene.ptr_y = cr.y + cr.h / 2;
    assert_eq((uint32_t)WM_CURSOR_TEXT, (uint32_t)wm_scene_effective_cursor(&scene));

    /* SSD close/max/min buttons -> POINTER */
    wm_irect_t cb = wm_window_close_btn_rect(w);
    scene.ptr_x = cb.x + cb.w / 2;
    scene.ptr_y = cb.y + cb.h / 2;
    assert_eq((uint32_t)WM_CURSOR_POINTER, (uint32_t)wm_scene_effective_cursor(&scene));

    wm_irect_t mb = wm_window_max_btn_rect(w);
    scene.ptr_x = mb.x + mb.w / 2;
    scene.ptr_y = mb.y + mb.h / 2;
    assert_eq((uint32_t)WM_CURSOR_POINTER, (uint32_t)wm_scene_effective_cursor(&scene));

    wm_irect_t minb = wm_window_min_btn_rect(w);
    scene.ptr_x = minb.x + minb.w / 2;
    scene.ptr_y = minb.y + minb.h / 2;
    assert_eq((uint32_t)WM_CURSOR_POINTER, (uint32_t)wm_scene_effective_cursor(&scene));

    /* SSD bottom-right resize grip -> RESIZE_NWSE */
    wm_irect_t rg = wm_window_resize_grip_rect(w);
    scene.ptr_x = rg.x + rg.w - 2;
    scene.ptr_y = rg.y + rg.h - 2;
    assert_eq((uint32_t)WM_CURSOR_RESIZE_NWSE, (uint32_t)wm_scene_effective_cursor(&scene));

    /* Active interaction overrides hit-test */
    scene.ptr_x = 1;
    scene.ptr_y = 1;
    scene.interact_mode = WM_INTERACT_MOVE;
    assert_eq((uint32_t)WM_CURSOR_MOVE, (uint32_t)wm_scene_effective_cursor(&scene));
    scene.interact_mode = WM_INTERACT_RESIZE;
    assert_eq((uint32_t)WM_CURSOR_RESIZE_NWSE, (uint32_t)wm_scene_effective_cursor(&scene));
    scene.interact_mode = WM_INTERACT_CLOSE_PRESS;
    assert_eq((uint32_t)WM_CURSOR_POINTER, (uint32_t)wm_scene_effective_cursor(&scene));
    scene.interact_mode = WM_INTERACT_NONE;

    /* Pointer grab uses grabbing window's cursor even outside its bounds */
    scene.pointer_grab_win = h;
    assert_eq((uint32_t)WM_CURSOR_TEXT, (uint32_t)wm_scene_effective_cursor(&scene));
    scene.pointer_grab_win = 0u;

    /* 2. End-to-end server negotiation + wm_surface_set_cursor + hotspot dirty tracking */
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/os01_wm_cur_%d.sock", (int)getpid());
    unlink(sock_path);
    wm_server_t srv;
    wm_server_init(&srv, 320, 240);
    assert_eq(wm_server_listen(&srv, sock_path), 0);
    srv_thread_t st = { .srv = &srv, .stop = false };
    pthread_t th;
    assert_eq(pthread_create(&th, NULL, srv_loop, &st), 0);

    wm_client_t *cli = wm_connect(sock_path, NULL, NULL);
    assert_not_null(cli);
    assert_true(wm_client_has_capability(cli, WM_CAP_CURSOR));

    wm_surface_t *surf = wm_surface_create(cli, 120u, 80u, WM_SURFACE_FLAG_DECORATED, "E2ECur");
    assert_not_null(surf);
    assert_eq(0, wm_surface_set_cursor(surf, WM_CURSOR_TEXT));
    /* Deduplicated second call succeeds without error */
    assert_eq(0, wm_surface_set_cursor(surf, WM_CURSOR_TEXT));
    assert_eq(0, wm_client_roundtrip(cli, 2000));

    st.stop = true;
    pthread_join(th, NULL);

    /* Verify server updated window cursor_shape and hotspot-aware dirty settles */
    wm_window_t *sw = wm_scene_find_by_client_surface(&srv.scene, 0u, wm_surface_get_id(surf));
    assert_not_null(sw);
    assert_eq((uint32_t)WM_CURSOR_TEXT, (uint32_t)sw->cursor_shape);
    sw->mapped = true;

    wm_irect_t scr = wm_window_content_rect(sw);
    srv.scene.ptr_x = scr.x + scr.w / 2;
    srv.scene.ptr_y = scr.y + scr.h / 2;

    wm_render_state_t rs;
    wm_render_init(&rs);
    assert_true(wm_render_cursor_dirty(&srv, &rs));

    uint32_t fb[320 * 240];
    gfx_handle_t gfx;
    memset(&gfx, 0, sizeof(gfx));
    gfx.fd = -1;
    gfx.info.width = 320u;
    gfx.info.height = 240u;
    gfx.info.stride = 320u * 4u;
    gfx.pixels = fb;
    wm_render_frame(&gfx, &srv, &rs);

    /* With hot_x=2, hot_y=2 in fixture, prev_cursor_rect.x != ptr_x,
       yet wm_render_cursor_dirty MUST settle to false (no infinite repaint loop). */
    assert_true(rs.has_prev_cursor);
    assert_eq(srv.scene.ptr_x - 2, rs.prev_cursor_rect.x);
    assert_eq(srv.scene.ptr_y - 2, rs.prev_cursor_rect.y);
    assert_false(wm_render_cursor_dirty(&srv, &rs));

    /* Changing shape at the same pointer coordinate marks cursor dirty */
    sw->cursor_shape = WM_CURSOR_POINTER;
    assert_true(wm_render_cursor_dirty(&srv, &rs));

    wm_surface_destroy(surf);
    wm_disconnect(cli);
    wm_server_shutdown(&srv);
    unlink(sock_path);
}

/* ── GUI app catalog Task 1: WM_CAP_APP_ID wire layout, validation & API ── */

static int appid_recv_frame(int fd, wm_msg_hdr_t *out_hdr, uint8_t *payload, size_t cap)
{
    uint8_t *hp = (uint8_t *)out_hdr;
    size_t got = 0;
    while (got < sizeof(*out_hdr)) {
        ssize_t n = recv(fd, hp + got, sizeof(*out_hdr) - got, 0);
        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    if (out_hdr->length > cap) {
        return -1;
    }
    got = 0;
    while (got < out_hdr->length) {
        ssize_t n = recv(fd, payload + got, out_hdr->length - got, 0);
        if (n <= 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static int appid_send_all(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

typedef struct appid_bad_srv {
    int listen_fd;
    char sock_path[110];
    pthread_t thread;
} appid_bad_srv_t;

static void *appid_bad_srv_main(void *arg)
{
    appid_bad_srv_t *s = (appid_bad_srv_t *)arg;
    int cfd = accept(s->listen_fd, NULL, NULL);
    if (cfd < 0) {
        return NULL;
    }
    uint8_t rbuf[256];
    (void)recv(cfd, rbuf, sizeof(rbuf), 0);

    wm_evt_welcome_t wel;
    memset(&wel, 0, sizeof(wel));
    wel.server_version = WM_PROTO_VERSION;
    wel.capabilities = 0u; /* server did not negotiate WM_CAP_APP_ID */
    wel.screen_width = 800u;
    wel.screen_height = 600u;
    wel.format = WM_FORMAT_XRGB8888;
    uint8_t wbuf[512];
    size_t wlen = 0;
    if (wm_proto_encode_evt_welcome(wbuf, sizeof(wbuf), WM_PROTO_VERSION, 0u, &wel, &wlen) == 0) {
        (void)send(cfd, wbuf, wlen, 0);
    }

    wm_evt_shell_window_list_v2_t ev2;
    memset(&ev2, 0, sizeof(ev2));
    ev2.generation = 1u;
    ev2.count = 0u;
    if (wm_proto_encode_evt_shell_window_list_v2(wbuf, sizeof(wbuf), WM_PROTO_VERSION,
                                                 0u, &ev2, NULL, &wlen) == 0) {
        (void)send(cfd, wbuf, wlen, 0);
    }
    usleep(100000);
    close(cfd);
    return NULL;
}

static void test_app_id_wire(void)
{
    TEST_SUITE("WM_CAP_APP_ID wire layout, validation, surface API & server rejection");
    _Static_assert(sizeof(wm_shell_window_info_t) == 100u, "v1");
    _Static_assert(sizeof(wm_shell_window_info_v2_t) == 124u, "v2");
    _Static_assert(sizeof(wm_evt_shell_window_list_v2_t) + 32u * 124u == 3992u, "payload");
    _Static_assert(WM_APP_ID_MAX == 24, "app id max");
    _Static_assert(WM_CAP_APP_ID == (1u << 10), "app id capability bit");
    _Static_assert(sizeof(wm_req_set_app_id_t) == 24u, "set_app_id ABI");

    assert_true(wm_proto_valid_app_id("pulse"));
    assert_true(wm_proto_valid_app_id("terminal"));
    assert_true(wm_proto_valid_app_id("a"));
    assert_true(wm_proto_valid_app_id("0"));
    assert_true(wm_proto_valid_app_id("a_b-c9"));
    assert_true(wm_proto_valid_app_id("abcdefghijklmnopqrstuvw"));
    assert_false(wm_proto_valid_app_id(NULL));
    assert_false(wm_proto_valid_app_id(""));
    assert_false(wm_proto_valid_app_id("Pulse"));
    assert_false(wm_proto_valid_app_id("-pulse"));
    assert_false(wm_proto_valid_app_id("_pulse"));
    assert_false(wm_proto_valid_app_id("pulse.app"));
    assert_false(wm_proto_valid_app_id("pulse app"));
    assert_false(wm_proto_valid_app_id("caf\xc3\xa9"));
    assert_false(wm_proto_valid_app_id("abcdefghijklmnopqrstuvwx"));
    char nonul[WM_APP_ID_MAX];
    memset(nonul, 'a', sizeof(nonul));
    assert_false(wm_proto_valid_app_id(nonul));

    uint8_t buf[sizeof(wm_msg_hdr_t) + WM_MAX_PAYLOAD_BYTES];
    size_t written = 0;

    /* 23-char ID round-trip */
    wm_evt_shell_window_list_v2_t wl2;
    memset(&wl2, 0, sizeof(wl2));
    wl2.generation = 3u;
    wl2.focused_handle = 5u;
    wl2.form_factor = 0u;
    wl2.scale_pct = 100u;
    wl2.count = 1u;
    wm_shell_window_info_v2_t info2;
    memset(&info2, 0, sizeof(info2));
    info2.handle = 5u;
    info2.pid = 77u;
    info2.layer = WM_LAYER_NORMAL;
    info2.mode = WM_SHELL_MODE_FLOATING;
    info2.flags = WM_SHELL_WIN_FOCUSED;
    info2.frame_w = 640u;
    info2.frame_h = 480u;
    memcpy(info2.title, "Terminal", 9u);
    memcpy(info2.app_id, "abcdefghijklmnopqrstuvw", 24u);
    assert_eq(0, wm_proto_encode_evt_shell_window_list_v2(buf, sizeof(buf),
                                                          WM_PROTO_VERSION, 0u,
                                                          &wl2, &info2, &written));
    assert_eq(sizeof(wm_msg_hdr_t) + 24u + 124u, written);
    wm_evt_shell_window_list_v2_view_t view2;
    assert_eq(0, wm_proto_decode_evt_shell_window_list_v2(buf + sizeof(wm_msg_hdr_t),
                                                          24u + 124u, &view2));
    assert_eq(1u, view2.hdr.count);
    assert_eq(5u, view2.windows[0].handle);
    assert_eq(0, strcmp(view2.windows[0].app_id, "abcdefghijklmnopqrstuvw"));
    assert_eq(0, strcmp(view2.windows[0].title, "Terminal"));

    /* Empty app_id (undeclared window) round-trip */
    info2.app_id[0] = '\0';
    assert_eq(0, wm_proto_encode_evt_shell_window_list_v2(buf, sizeof(buf),
                                                          WM_PROTO_VERSION, 0u,
                                                          &wl2, &info2, &written));
    assert_eq(0, wm_proto_decode_evt_shell_window_list_v2(buf + sizeof(wm_msg_hdr_t),
                                                          24u + 124u, &view2));
    assert_eq(0u, view2.windows[0].app_id[0]);

    /* Empty snapshot round-trip */
    wm_evt_shell_window_list_v2_t empty2 = wl2;
    empty2.count = 0u;
    assert_eq(0, wm_proto_encode_evt_shell_window_list_v2(buf, sizeof(buf),
                                                          WM_PROTO_VERSION, 0u,
                                                          &empty2, NULL, &written));
    assert_eq(sizeof(wm_msg_hdr_t) + 24u, written);
    assert_eq(0, wm_proto_decode_evt_shell_window_list_v2(buf + sizeof(wm_msg_hdr_t),
                                                          24u, &view2));
    assert_eq(0u, view2.hdr.count);
    assert_true(view2.windows == NULL);

    /* Unterminated 24-byte app_id rejected by encoder and decoder */
    info2.app_id[0] = '\0';
    memcpy(info2.app_id, "pulse", 6u);
    assert_eq(0, wm_proto_encode_evt_shell_window_list_v2(buf, sizeof(buf),
                                                          WM_PROTO_VERSION, 0u,
                                                          &wl2, &info2, &written));
    wm_shell_window_info_v2_t bad2 = info2;
    memset(bad2.app_id, 'A', sizeof(bad2.app_id));
    assert_eq(-1, wm_proto_encode_evt_shell_window_list_v2(buf, sizeof(buf),
                                                           WM_PROTO_VERSION, 0u,
                                                           &wl2, &bad2, &written));
    uint8_t tampered[sizeof(wm_msg_hdr_t) + 24u + 124u];
    memcpy(tampered, buf, sizeof(tampered));
    memset(tampered + sizeof(wm_msg_hdr_t) + 24u +
               offsetof(wm_shell_window_info_v2_t, app_id), 'X', WM_APP_ID_MAX);
    assert_eq(-1, wm_proto_decode_evt_shell_window_list_v2(tampered + sizeof(wm_msg_hdr_t),
                                                           24u + 124u, &view2));

    /* Max snapshot: 32 windows * 124 + 24 = 3992 payload bytes */
    wm_shell_window_info_v2_t many[WM_SHELL_MAX_WINDOWS];
    memset(many, 0, sizeof(many));
    for (uint32_t i = 0; i < WM_SHELL_MAX_WINDOWS; ++i) {
        many[i].handle = i + 1u;
        many[i].layer = WM_LAYER_NORMAL;
        many[i].mode = WM_SHELL_MODE_FLOATING;
        snprintf(many[i].title, sizeof(many[i].title), "W%u", (unsigned)i);
        memcpy(many[i].app_id, "pulse", 6u);
    }
    wl2.count = WM_SHELL_MAX_WINDOWS;
    assert_eq(0, wm_proto_encode_evt_shell_window_list_v2(buf, sizeof(buf),
                                                          WM_PROTO_VERSION, 0u,
                                                          &wl2, many, &written));
    assert_eq(sizeof(wm_msg_hdr_t) + 3992u, written);

    /* set_app_id request codec */
    wm_req_set_app_id_t sreq;
    memset(&sreq, 0, sizeof(sreq));
    memcpy(sreq.app_id, "pulse", 6u);
    assert_eq(0, wm_proto_encode_req_set_app_id(buf, sizeof(buf), WM_PROTO_VERSION,
                                                9u, &sreq, &written));
    assert_eq(sizeof(wm_msg_hdr_t) + 24u, written);
    wm_req_set_app_id_t sout;
    assert_eq(0, wm_proto_decode_req_set_app_id(buf + sizeof(wm_msg_hdr_t), 24u, &sout));
    assert_eq(0, strcmp(sout.app_id, "pulse"));
    memset(sreq.app_id, 'A', sizeof(sreq.app_id));
    assert_eq(-1, wm_proto_encode_req_set_app_id(buf, sizeof(buf), WM_PROTO_VERSION,
                                                 9u, &sreq, &written));

    /* Surface API + server round-trip */
    char sock_path[96];
    snprintf(sock_path, sizeof(sock_path), "/tmp/os01_wm_appid_%d.sock", (int)getpid());
    unlink(sock_path);
    wm_server_t *srv = (wm_server_t *)calloc(1, sizeof(*srv));
    assert_not_null(srv);
    wm_server_init(srv, 1024, 720);
    assert_eq(0, wm_server_listen(srv, sock_path));
    srv_thread_t st = { .srv = srv, .stop = false };
    pthread_t th;
    assert_eq(0, pthread_create(&th, NULL, srv_loop, &st));

    wm_client_t *cli = wm_connect(sock_path, NULL, NULL);
    assert_not_null(cli);
    assert_true(wm_client_has_capability(cli, WM_CAP_APP_ID));
    wm_surface_t *surf = wm_surface_create(cli, 120u, 80u,
                                           WM_SURFACE_FLAG_DECORATED, "AppId");
    assert_not_null(surf);
    assert_eq(0, wm_client_roundtrip(cli, 2000));

    errno = 0;
    assert_eq(-1, wm_surface_set_app_id(NULL, "pulse"));
    assert_eq(EINVAL, errno);

    const char *bad_ids[] = {
        "", "abcdefghijklmnopqrstuvwx", "-bad", "Bad", "caf\xc3\xa9",
    };
    for (size_t i = 0; i < sizeof(bad_ids) / sizeof(bad_ids[0]); ++i) {
        errno = 0;
        assert_eq(-1, wm_surface_set_app_id(surf, bad_ids[i]));
        assert_eq(EINVAL, errno);
        assert_false(wm_client_has_pending_tx(cli));
    }
    errno = 0;
    assert_eq(-1, wm_surface_set_app_id(surf, NULL));
    assert_eq(EINVAL, errno);

    assert_eq(0, wm_surface_set_app_id(surf, "pulse"));
    assert_eq(0, wm_client_roundtrip(cli, 2000));

    st.stop = true;
    pthread_join(th, NULL);
    wm_window_t *sw = wm_scene_find_by_client_surface(&srv->scene, 0u,
                                                      wm_surface_get_id(surf));
    assert_not_null(sw);
    assert_eq(0, strcmp(sw->app_id, "pulse"));
    /* Title change preserves the declared app id */
    wm_scene_set_title(&srv->scene, sw->handle, "renamed");
    assert_eq(0, strcmp(sw->app_id, "pulse"));

    wm_surface_destroy(surf);
    wm_disconnect(cli);
    wm_server_shutdown(srv);
    free(srv);
    unlink(sock_path);

    /* Unnegotiated client (old WM) -> ENOTSUP and no packet emitted */
    mock_wm_server_t mock;
    assert_eq(mock_server_start(&mock), 0);
    wm_client_t *mc = wm_connect(mock.sock_path, NULL, NULL);
    assert_not_null(mc);
    assert_false(wm_client_has_capability(mc, WM_CAP_APP_ID));
    wm_surface_t *ms = wm_surface_create(mc, 100u, 80u, 0u, "OldWM");
    assert_not_null(ms);
    assert_eq(0, wm_client_flush(mc));
    errno = 0;
    assert_eq(-1, wm_surface_set_app_id(ms, "pulse"));
    assert_eq(ENOTSUP, errno);
    assert_false(wm_client_has_pending_tx(mc));
    wm_surface_destroy(ms);
    wm_disconnect(mc);
    mock_server_stop(&mock);

    /* Server rejects invalid declarations from a raw negotiated client */
    wm_server_t *srv2 = (wm_server_t *)calloc(1, sizeof(*srv2));
    assert_not_null(srv2);
    wm_server_init(srv2, 1024, 720);
    int sv[2];
    assert_eq(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert_eq(0, wm_server_attach_privileged_fd(srv2, sv[0]));
    wm_req_hello_t hreq;
    memset(&hreq, 0, sizeof(hreq));
    hreq.client_version = WM_PROTO_VERSION;
    hreq.capabilities = WM_CAP_SHM_FD | WM_CAP_APP_ID;
    assert_eq(0, wm_proto_encode_req_hello(buf, sizeof(buf), WM_PROTO_VERSION,
                                           0u, &hreq, &written));
    assert_eq(0, appid_send_all(sv[1], buf, written));
    wm_server_handle_client_read(srv2, 0u);
    wm_server_flush_all(srv2);
    wm_msg_hdr_t hdr;
    uint8_t pl[512];
    assert_eq(0, appid_recv_frame(sv[1], &hdr, pl, sizeof(pl)));
    assert_eq((uint16_t)WM_EVT_WELCOME, hdr.type);
    wm_evt_welcome_t wel;
    assert_eq(0, wm_proto_decode_evt_welcome(pl, hdr.length, &wel));
    assert_true((wel.capabilities & WM_CAP_APP_ID) != 0u);

    wm_req_create_surface_t cs;
    memset(&cs, 0, sizeof(cs));
    cs.surface_id = 7u;
    cs.width = 64u;
    cs.height = 64u;
    cs.flags = WM_SURFACE_FLAG_DECORATED;
    memcpy(cs.title, "RawWin", 7u);
    assert_eq(0, wm_proto_encode_req_create_surface(buf, sizeof(buf), WM_PROTO_VERSION,
                                                    0u, &cs, &written));
    assert_eq(0, appid_send_all(sv[1], buf, written));
    wm_server_handle_client_read(srv2, 0u);
    wm_server_flush_all(srv2);
    wm_window_t *raw_win = wm_scene_find_by_client_surface(&srv2->scene, 0u, 7u);
    assert_not_null(raw_win);

    const char *raw_bad[4] = { "", "-bad", "Bad", "\xc3\xa9" };
    for (size_t i = 0; i < 4u; ++i) {
        uint8_t payload[WM_APP_ID_MAX];
        memset(payload, 0, sizeof(payload));
        if (i == 3u) {
            memcpy(payload, raw_bad[i], 2u);
        } else {
            memcpy(payload, raw_bad[i], strlen(raw_bad[i]));
        }
        assert_eq(0, wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_SET_APP_ID, 7u,
                                           payload, sizeof(payload), &written));
        assert_eq(0, appid_send_all(sv[1], buf, written));
        wm_server_handle_client_read(srv2, 0u);
        wm_server_flush_all(srv2);
        assert_eq(0, appid_recv_frame(sv[1], &hdr, pl, sizeof(pl)));
        assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
        wm_evt_error_t eev;
        assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
        assert_eq((uint32_t)WM_ERR_INVALID_ARG, eev.code);
        assert_eq((uint32_t)WM_REQ_SET_APP_ID, eev.req_type);
        assert_eq(0u, raw_win->app_id[0]);
    }
    /* Unterminated 24-byte field rejected by the server decoder */
    {
        uint8_t payload[WM_APP_ID_MAX];
        memset(payload, 'a', sizeof(payload));
        assert_eq(0, wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_SET_APP_ID, 7u,
                                           payload, sizeof(payload), &written));
        assert_eq(0, appid_send_all(sv[1], buf, written));
        wm_server_handle_client_read(srv2, 0u);
        wm_server_flush_all(srv2);
        assert_eq(0, appid_recv_frame(sv[1], &hdr, pl, sizeof(pl)));
        assert_eq((uint16_t)WM_EVT_ERROR, hdr.type);
        wm_evt_error_t eev;
        assert_eq(0, wm_proto_decode_evt_error(pl, hdr.length, &eev));
        assert_eq((uint32_t)WM_ERR_INVALID_ARG, eev.code);
        assert_eq(0u, raw_win->app_id[0]);
    }
    /* Valid declaration succeeds; duplicate does not mark the list dirty */
    {
        uint8_t payload[WM_APP_ID_MAX];
        memset(payload, 0, sizeof(payload));
        memcpy(payload, "abcdefghijklmnopqrstuvw", 23u);
        assert_eq(0, wm_proto_encode_frame(buf, sizeof(buf), WM_REQ_SET_APP_ID, 7u,
                                           payload, sizeof(payload), &written));
        assert_eq(0, appid_send_all(sv[1], buf, written));
        wm_server_handle_client_read(srv2, 0u);
        wm_server_flush_all(srv2);
        assert_eq(0, strcmp(raw_win->app_id, "abcdefghijklmnopqrstuvw"));
        srv2->shell_list_dirty = false;
        assert_eq(0, appid_send_all(sv[1], buf, written));
        wm_server_handle_client_read(srv2, 0u);
        wm_server_flush_all(srv2);
        assert_false(srv2->shell_list_dirty);
    }
    close(sv[1]);
    wm_server_shutdown(srv2);
    free(srv2);

    /* Unnegotiated WM_EVT_SHELL_WINDOW_LIST_V2 is rejected by libwm */
    appid_bad_srv_t bads;
    memset(&bads, 0, sizeof(bads));
    snprintf(bads.sock_path, sizeof(bads.sock_path), "/tmp/os01_wm_badv2_%d.sock", (int)getpid());
    unlink(bads.sock_path);
    bads.listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert_true(bads.listen_fd >= 0);
    struct sockaddr_un baddr;
    memset(&baddr, 0, sizeof(baddr));
    baddr.sun_family = AF_UNIX;
    snprintf(baddr.sun_path, sizeof(baddr.sun_path), "%s", bads.sock_path);
    assert_eq(0, bind(bads.listen_fd, (struct sockaddr *)&baddr, sizeof(baddr)));
    assert_eq(0, listen(bads.listen_fd, 1));
    assert_eq(0, pthread_create(&bads.thread, NULL, appid_bad_srv_main, &bads));

    wm_client_t *badc = wm_connect(bads.sock_path, NULL, NULL);
    assert_not_null(badc);
    assert_false(wm_client_has_capability(badc, WM_CAP_APP_ID));
    int drc = 0;
    for (int i = 0; i < 50; ++i) {
        errno = 0;
        drc = wm_client_dispatch(badc);
        if (drc < 0) {
            break;
        }
        usleep(5000);
    }
    assert_true(drc < 0);
    assert_eq(EPROTO, errno);
    wm_disconnect(badc);
    pthread_join(bads.thread, NULL);
    close(bads.listen_fd);
    unlink(bads.sock_path);

    errno = 0;
    assert_eq(-1, wm_shell_set_window_list_v2_callback(NULL, NULL, NULL));
    assert_eq(EINVAL, errno);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_wm_cursor_arbitration_and_dirty, NULL, test_wm_cursor_arbitration_and_dirty, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_app_id_wire, NULL, test_app_id_wire, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
