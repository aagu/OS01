#ifndef OS01_WM_PROTO_H
#define OS01_WM_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wm/wm_proto_wire_gen.h>
#include <wm/wm_proto_client_gen.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default named AF_UNIX socket path for the OS01 window manager. */
#define WM_DEFAULT_SOCKET_PATH "/tmp/wm.sock"

/*
 * Pure wire framing and validation helpers shared by libwm and server.
 */

/* Encode a v1 framed message into dst. Returns 0 on success, -1 on invalid args / buffer too small. */
int wm_proto_encode_frame(uint8_t *dst, size_t dst_cap,
                          uint16_t type, uint32_t object_id,
                          const void *payload, uint32_t payload_len,
                          size_t *out_len);

/* Encode a v1 or v2 framed message into dst. Returns 0 on success, -1 on invalid args / buffer too small. */
int wm_proto_encode_frame_ex(uint8_t *dst, size_t dst_cap,
                             uint16_t version, uint16_t type,
                             uint32_t object_id,
                             const void *payload, uint32_t payload_len,
                             size_t *out_len);

/*
 * Try to decode one v1 framed message from src[0..src_len).
 * Returns:
 *   1  if a full valid frame was decoded (*out_consumed set to total frame bytes)
 *   0  if more bytes are needed
 *  -1  if the frame header violates protocol invariants (bad magic/version/length)
 */
int wm_proto_try_decode_frame(const uint8_t *src, size_t src_len,
                              wm_msg_hdr_t *out_hdr,
                              const uint8_t **out_payload,
                              size_t *out_consumed);

/*
 * Try to decode one v1 or v2 framed message from src[0..src_len), enforcing
 * max_payload (clamped to WM_MAX_PAYLOAD_BYTES for v1, WM_V2_MAX_PAYLOAD_BYTES for v2).
 */
int wm_proto_try_decode_frame_ex(const uint8_t *src, size_t src_len,
                                 uint32_t max_payload,
                                 wm_msg_hdr_t *out_hdr,
                                 const uint8_t **out_payload,
                                 size_t *out_consumed);

/*
 * Compress/decompress pixel tile payloads using embedded LZ4.
 * Returns compressed/decompressed byte count (> 0) on success, -1 on error or overflow.
 */
int wm_proto_lz4_compress(const uint8_t *src, size_t src_len,
                          uint8_t *dst, size_t dst_cap);

int wm_proto_lz4_decompress(const uint8_t *src, size_t src_len,
                            uint8_t *dst, size_t dst_cap);

/*
 * Validate an application ID: [a-z0-9][a-z0-9_-]{0,22}, NUL-terminated within
 * WM_APP_ID_MAX bytes. Empty and NULL IDs are rejected.
 */
bool wm_proto_valid_app_id(const char *id);

/*
 * Validate an on-wire shm short name (no leading '/') against the peer's
 * trusted SO_PEERCRED PID. Returns 0 if valid, -1 otherwise.
 */
int wm_proto_validate_shm_name(const char *name, uint32_t peer_pid);

/*
 * Validate surface dimensions, stride, format, and shm byte_size against
 * protocol hard bounds and overflow checks. Returns 0 if valid, -1 otherwise.
 */
int wm_proto_validate_surface_dims(uint32_t width, uint32_t height,
                                   uint32_t stride, uint32_t format,
                                   uint32_t byte_size);

/*
 * Validate static constraints of a WM_REQ_CREATE_LAYER_SURFACE request against
 * screen dimensions. Returns 0 on success, -1 otherwise.
 */
int wm_proto_validate_layer(const wm_req_create_layer_surface_t *req,
                            uint32_t screen_w, uint32_t screen_h);

/*
 * Validate static constraints of a WM_REQ_CREATE_LAYER_SURFACE_V2 request
 * against screen dimensions. Returns 0 on success, -1 otherwise.
 */
int wm_proto_validate_layer_v2(const wm_req_create_layer_surface_v2_t *req,
                               uint32_t screen_w, uint32_t screen_h);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_PROTO_H */
