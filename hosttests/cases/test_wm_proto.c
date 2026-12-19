/* @os01-test
 * id: test_wm_proto
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: wm-proto
 * framework: none
 * scenarios: [gui.wm.proto]
 */
#include <test_framework.h>
#include <wm/wm_proto.h>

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

int main(void) {
    printf("=== test_wm_proto ===\n");
    test_abi_sizes();
    test_encode_decode_roundtrip_and_splitting();
    test_malformed_frames();
    test_v2_framing_and_lz4();
    test_shm_name_validation();
    test_surface_dims_validation();
    test_clipboard_abi_and_framing();
    TEST_RESULTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
