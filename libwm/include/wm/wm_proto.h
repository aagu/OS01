#ifndef OS01_WM_PROTO_H
#define OS01_WM_PROTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default named AF_UNIX socket path for the OS01 window manager. */
#define WM_DEFAULT_SOCKET_PATH "/tmp/wm.sock"

/* Wire framing constants (native little-endian: x86_64 and aarch64). */
#define WM_PROTO_MAGIC          0x4D573130u /* "01WM" little-endian */
#define WM_PROTO_VERSION        1u
#define WM_PROTO_VERSION_V2     2u
#define WM_MAX_PAYLOAD_BYTES    4096u
#define WM_V2_MAX_PAYLOAD_BYTES 65536u
#define WM_PIXEL_TILE_MAX_RAW   61440u
#define WM_MAX_DAMAGE_RECTS     64u
#define WM_TITLE_MAX            64u
#define WM_SHM_NAME_MAX         64u
#define WM_MAX_SURFACE_DIM      8192u
#define WM_MAX_SHM_BYTES        (64u * 1024u * 1024u)
/* Minimum remaining screen height when a TOP surface reserves an exclusive zone
 * (matches WM_MIN_CONTENT_H + WM_SSD_TITLE_H + WM_SSD_BORDER in wm_scene.h). */
#define WM_MIN_WORK_AREA_H      90u

/* Pixel formats */
#define WM_FORMAT_XRGB8888   0u

/* Configure window state flags */
#define WM_STATE_ACTIVATED   (1u << 0)
#define WM_STATE_RESIZING    (1u << 1)
#define WM_STATE_MAXIMIZED   (1u << 2)

/* Surface creation flags */
#define WM_SURFACE_FLAG_RESIZABLE  (1u << 0)
#define WM_SURFACE_FLAG_DECORATED  (1u << 1)
#define WM_SURFACE_FLAG_BACKGROUND (1u << 2)

/* Capability bitmask (HELLO / WELCOME) */
#define WM_CAP_SHM_FD        (1u << 0)
#define WM_CAP_CLIPBOARD     (1u << 1)
#define WM_CAP_INLINE_PIXELS (1u << 2)
#define WM_CAP_LZ4_PIXELS    (1u << 3)
#define WM_CAP_LAYERS        (1u << 4)

/* Surface layers (WM_REQ_CREATE_LAYER_SURFACE) */
typedef enum wm_layer {
    WM_LAYER_BACKGROUND = 0u,
    WM_LAYER_NORMAL     = 1u,
    WM_LAYER_TOP        = 2u,
    WM_LAYER_OVERLAY    = 3u
} wm_layer_t;

/* Clipboard limits and MIME types */
#define WM_CLIPBOARD_MAX_BYTES 3840u
#define WM_CLIP_MIME_TEXT_UTF8 0u

/* Input grab bitmask */
#define WM_GRAB_POINTER      (1u << 0)
#define WM_GRAB_KEYBOARD     (1u << 1)

/* Wire message types */
typedef enum wm_msg_type {
    /* Client -> Server requests (0x0001..0x00FF) */
    WM_REQ_HELLO           = 0x0001u,
    WM_REQ_CREATE_SURFACE  = 0x0002u,
    WM_REQ_DESTROY_SURFACE = 0x0003u,
    WM_REQ_SET_TITLE       = 0x0004u,
    WM_REQ_ATTACH_SHM      = 0x0005u,
    WM_REQ_DAMAGE          = 0x0006u,
    WM_REQ_COMMIT          = 0x0007u,
    WM_REQ_ACK_CONFIGURE   = 0x0008u,
    WM_REQ_REQUEST_GRAB    = 0x0009u,
    WM_REQ_PING            = 0x000Au,
    WM_REQ_ATTACH_SHM_FD   = 0x000Bu,
    WM_REQ_CLIPBOARD_SET   = 0x000Cu,
    WM_REQ_CLIPBOARD_GET   = 0x000Du,
    WM_REQ_ATTACH_INLINE   = 0x000Eu,
    WM_REQ_PUT_PIXELS      = 0x000Fu,
    WM_REQ_CREATE_LAYER_SURFACE = 0x0010u,

    /* Server -> Client events (0x0100..0x01FF) */
    WM_EVT_WELCOME         = 0x0100u,
    WM_EVT_ERROR           = 0x0101u,
    WM_EVT_CONFIGURE       = 0x0102u,
    WM_EVT_BUFFER_RELEASE  = 0x0103u,
    WM_EVT_KEY             = 0x0104u,
    WM_EVT_POINTER         = 0x0105u,
    WM_EVT_FOCUS           = 0x0106u,
    WM_EVT_GRAB_STATE      = 0x0107u,
    WM_EVT_CLOSE             = 0x0108u,
    WM_EVT_PONG              = 0x0109u,
    WM_EVT_CLIPBOARD_DATA    = 0x010Au,
    WM_EVT_CLIPBOARD_CHANGED = 0x010Bu
} wm_msg_type_t;

typedef enum wm_pixel_encoding {
    WM_PIXEL_ENC_RAW = 0u,
    WM_PIXEL_ENC_LZ4 = 1u
} wm_pixel_encoding_t;

typedef enum wm_pointer_kind {
    WM_POINTER_ENTER  = 0u,
    WM_POINTER_LEAVE  = 1u,
    WM_POINTER_MOTION = 2u,
    WM_POINTER_BUTTON = 3u,
    WM_POINTER_WHEEL  = 4u
} wm_pointer_kind_t;

typedef enum wm_key_action {
    WM_KEY_DOWN   = 0u,
    WM_KEY_UP     = 1u,
    WM_KEY_REPEAT = 2u
} wm_key_action_t;

typedef enum wm_err {
    WM_ERR_OK             = 0u,
    WM_ERR_PROTOCOL       = 1u,
    WM_ERR_INVALID_OBJECT = 2u,
    WM_ERR_INVALID_ARG    = 3u,
    WM_ERR_SHM_FAILED     = 4u,
    WM_ERR_NO_MEMORY      = 5u,
    WM_ERR_PERMISSION     = 6u
} wm_err_t;

typedef struct wm_msg_hdr {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t length;
    uint32_t object_id;
} wm_msg_hdr_t;

typedef struct wm_rect {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} wm_rect_t;

typedef struct wm_req_hello {
    uint32_t client_version;
    uint32_t capabilities;
    uint32_t reserved0;
    uint32_t reserved1;
} wm_req_hello_t;

typedef struct wm_evt_welcome {
    uint32_t server_version;
    uint32_t capabilities;
    uint32_t screen_width;
    uint32_t screen_height;
    uint32_t format;
    uint32_t reserved;
} wm_evt_welcome_t;

typedef struct wm_evt_error {
    uint32_t code;
    uint32_t req_type;
    uint32_t detail;
    uint32_t reserved;
} wm_evt_error_t;

typedef struct wm_req_create_surface {
    uint32_t surface_id;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    uint32_t reserved0;
    uint32_t reserved1;
    char title[WM_TITLE_MAX];
} wm_req_create_surface_t;

typedef struct wm_req_create_layer_surface {
    uint32_t surface_id;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    uint32_t layer;
    uint32_t exclusive_zone;
    char title[WM_TITLE_MAX];
} wm_req_create_layer_surface_t;

typedef struct wm_req_set_title {
    char title[WM_TITLE_MAX];
} wm_req_set_title_t;

typedef struct wm_req_attach_shm {
    uint32_t buffer_id;
    uint32_t buffer_gen;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint32_t byte_size;
    uint32_t reserved;
    char shm_name[WM_SHM_NAME_MAX];
} wm_req_attach_shm_t;

typedef struct wm_req_attach_inline {
    uint32_t buffer_id;
    uint32_t buffer_gen;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint32_t byte_size;
} wm_req_attach_inline_t;

typedef struct wm_req_put_pixels {
    uint32_t buffer_id;
    uint32_t buffer_gen;
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
    uint32_t encoding;
    uint32_t raw_bytes;
    uint32_t payload_bytes;
    /* Followed immediately by payload_bytes bytes on the wire. */
} wm_req_put_pixels_t;

typedef struct wm_req_damage {
    uint32_t count;
    uint32_t reserved;
    /* Followed immediately by count * wm_rect_t on the wire. */
} wm_req_damage_t;

typedef struct wm_req_commit {
    uint32_t buffer_id;
    uint32_t buffer_gen;
    uint32_t flags;
} wm_req_commit_t;

typedef struct wm_req_ack_configure {
    uint32_t serial;
    uint32_t reserved;
} wm_req_ack_configure_t;

typedef struct wm_req_grab {
    uint32_t grab_mask;
    uint32_t flags;
} wm_req_grab_t;

typedef struct wm_req_ping {
    uint32_t serial;
    uint32_t reserved;
} wm_req_ping_t;

typedef struct wm_evt_configure {
    uint32_t serial;
    uint32_t width;
    uint32_t height;
    uint32_t state_flags;
    uint32_t reserved0;
    uint32_t reserved1;
} wm_evt_configure_t;

typedef struct wm_evt_buffer_release {
    uint32_t buffer_id;
    uint32_t buffer_gen;
} wm_evt_buffer_release_t;

typedef struct wm_evt_key {
    uint16_t physical_key;
    uint16_t modifiers;
    uint32_t codepoint;
    uint32_t action;
    uint32_t reserved;
} wm_evt_key_t;

typedef struct wm_evt_pointer {
    int32_t x;
    int32_t y;
    uint32_t kind;
    uint8_t buttons;
    uint8_t changed_buttons;
    int8_t wheel;
    uint8_t reserved0;
    uint32_t serial;
    uint32_t reserved1;
} wm_evt_pointer_t;

typedef struct wm_evt_focus {
    uint32_t focused;
    uint32_t reserved;
} wm_evt_focus_t;

typedef struct wm_evt_grab_state {
    uint32_t grab_mask;
    uint32_t active;
} wm_evt_grab_state_t;

typedef struct wm_evt_pong {
    uint32_t serial;
    uint32_t reserved;
} wm_evt_pong_t;

typedef struct wm_req_clipboard_set {
    uint32_t mime_type;
    uint32_t byte_len;
    uint32_t serial;
    uint32_t reserved;
    /* Followed immediately by byte_len bytes on the wire. */
} wm_req_clipboard_set_t;

typedef struct wm_req_clipboard_get {
    uint32_t serial;
    uint32_t reserved;
} wm_req_clipboard_get_t;

typedef struct wm_evt_clipboard_data {
    uint32_t serial;
    uint32_t mime_type;
    uint32_t byte_len;
    uint32_t generation;
    /* Followed immediately by byte_len bytes on the wire. */
} wm_evt_clipboard_data_t;

typedef struct wm_evt_clipboard_changed {
    uint32_t generation;
    uint32_t mime_type;
    uint32_t byte_len;
    uint32_t reserved;
} wm_evt_clipboard_changed_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(wm_msg_hdr_t) == 16, "wm_msg_hdr_t ABI");
_Static_assert(sizeof(wm_rect_t) == 16, "wm_rect_t ABI");
_Static_assert(sizeof(wm_req_hello_t) == 16, "wm_req_hello_t ABI");
_Static_assert(sizeof(wm_evt_welcome_t) == 24, "wm_evt_welcome_t ABI");
_Static_assert(sizeof(wm_evt_error_t) == 16, "wm_evt_error_t ABI");
_Static_assert(sizeof(wm_req_create_surface_t) == 88, "wm_req_create_surface_t ABI");
_Static_assert(sizeof(wm_req_create_layer_surface_t) == 88, "wm_req_create_layer_surface_t ABI");
_Static_assert(offsetof(wm_req_create_layer_surface_t, layer) == 16, "wm_req_create_layer_surface_t.layer ABI");
_Static_assert(offsetof(wm_req_create_layer_surface_t, exclusive_zone) == 20, "wm_req_create_layer_surface_t.exclusive_zone ABI");
_Static_assert(offsetof(wm_req_create_layer_surface_t, title) == 24, "wm_req_create_layer_surface_t.title ABI");
_Static_assert(sizeof(wm_req_set_title_t) == 64, "wm_req_set_title_t ABI");
_Static_assert(sizeof(wm_req_attach_shm_t) == 96, "wm_req_attach_shm_t ABI");
_Static_assert(sizeof(wm_req_attach_inline_t) == 28, "wm_req_attach_inline_t ABI");
_Static_assert(sizeof(wm_req_put_pixels_t) == 36, "wm_req_put_pixels_t ABI");
_Static_assert(sizeof(wm_req_damage_t) == 8, "wm_req_damage_t ABI");
_Static_assert(sizeof(wm_req_commit_t) == 12, "wm_req_commit_t ABI");
_Static_assert(sizeof(wm_req_ack_configure_t) == 8, "wm_req_ack_configure_t ABI");
_Static_assert(sizeof(wm_req_grab_t) == 8, "wm_req_grab_t ABI");
_Static_assert(sizeof(wm_req_ping_t) == 8, "wm_req_ping_t ABI");
_Static_assert(sizeof(wm_evt_configure_t) == 24, "wm_evt_configure_t ABI");
_Static_assert(sizeof(wm_evt_buffer_release_t) == 8, "wm_evt_buffer_release_t ABI");
_Static_assert(sizeof(wm_evt_key_t) == 16, "wm_evt_key_t ABI");
_Static_assert(sizeof(wm_evt_pointer_t) == 24, "wm_evt_pointer_t ABI");
_Static_assert(sizeof(wm_evt_focus_t) == 8, "wm_evt_focus_t ABI");
_Static_assert(sizeof(wm_evt_grab_state_t) == 8, "wm_evt_grab_state_t ABI");
_Static_assert(sizeof(wm_evt_pong_t) == 8, "wm_evt_pong_t ABI");
_Static_assert(sizeof(wm_req_clipboard_set_t) == 16, "wm_req_clipboard_set_t ABI");
_Static_assert(sizeof(wm_req_clipboard_get_t) == 8, "wm_req_clipboard_get_t ABI");
_Static_assert(sizeof(wm_evt_clipboard_data_t) == 16, "wm_evt_clipboard_data_t ABI");
_Static_assert(sizeof(wm_evt_clipboard_changed_t) == 16, "wm_evt_clipboard_changed_t ABI");
_Static_assert(sizeof(wm_req_clipboard_set_t) + WM_CLIPBOARD_MAX_BYTES <= WM_MAX_PAYLOAD_BYTES,
               "clipboard SET payload fits within WM_MAX_PAYLOAD_BYTES");
_Static_assert(sizeof(wm_evt_clipboard_data_t) + WM_CLIPBOARD_MAX_BYTES <= WM_MAX_PAYLOAD_BYTES,
               "clipboard DATA payload fits within WM_MAX_PAYLOAD_BYTES");
_Static_assert(sizeof(wm_req_put_pixels_t) + WM_PIXEL_TILE_MAX_RAW <= WM_V2_MAX_PAYLOAD_BYTES,
               "pixel tile raw payload fits within WM_V2_MAX_PAYLOAD_BYTES");
#endif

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

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_PROTO_H */
