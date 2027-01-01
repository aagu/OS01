#ifndef OS01_WM_H
#define OS01_WM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wm/wm_proto.h>
#include <wm/wm_scale.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct wm_client wm_client_t;
typedef struct wm_surface wm_surface_t;

typedef struct wm_screen_info {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t capabilities;
    uint32_t server_version;
    uint32_t scale_pct;
} wm_screen_info_t;

typedef struct wm_buffer {
    uint32_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t stride; /* bytes per row */
    uint32_t buffer_id;
    uint32_t buffer_gen;
} wm_buffer_t;

typedef struct wm_callbacks {
    void (*on_configure)(wm_surface_t *surface,
                         const wm_evt_configure_t *ev,
                         void *user_data);
    void (*on_key)(wm_surface_t *surface,
                   const wm_evt_key_t *ev,
                   void *user_data);
    void (*on_pointer)(wm_surface_t *surface,
                       const wm_evt_pointer_t *ev,
                       void *user_data);
    void (*on_focus)(wm_surface_t *surface,
                     const wm_evt_focus_t *ev,
                     void *user_data);
    void (*on_grab_state)(wm_surface_t *surface,
                          const wm_evt_grab_state_t *ev,
                          void *user_data);
    void (*on_close)(wm_surface_t *surface, void *user_data);
    void (*on_error)(wm_client_t *client,
                     uint32_t object_id,
                     const wm_evt_error_t *ev,
                     void *user_data);
    void (*on_disconnect)(wm_client_t *client, int err, void *user_data);
    void (*on_clipboard_data)(wm_client_t *client,
                              const wm_evt_clipboard_data_t *ev,
                              const uint8_t *data,
                              void *user_data);
    void (*on_clipboard_changed)(wm_client_t *client,
                                 const wm_evt_clipboard_changed_t *ev,
                                 void *user_data);
    void (*on_dismiss)(wm_surface_t *surface,
                       uint32_t reason,
                       void *user_data);
    void (*on_shell_window_list)(wm_client_t *client,
                                 const wm_evt_shell_window_list_t *ev,
                                 const wm_shell_window_info_t *windows,
                                 void *user_data);
    void (*on_shell_hotkey)(wm_client_t *client,
                            const wm_evt_shell_hotkey_t *ev,
                            void *user_data);
    void (*on_output_scale)(wm_client_t *client,
                            const wm_evt_output_scale_t *ev,
                            void *user_data);
    void (*on_theme_changed)(wm_client_t *client,
                             const wm_evt_theme_changed_t *ev,
                             void *user_data);
} wm_callbacks_t;

/*
 * Versioned shell window-list callback. Registered separately from
 * wm_callbacks_t to preserve its binary layout for existing clients. The
 * event and window data are only valid for the duration of the call.
 */
typedef void (*wm_shell_window_list_v2_fn)(wm_client_t *client,
    const wm_evt_shell_window_list_v2_t *ev,
    const wm_shell_window_info_v2_t *windows, void *user_data);
int wm_shell_set_window_list_v2_callback(wm_client_t *client,
    wm_shell_window_list_v2_fn callback, void *user_data);

/* Connection lifecycle and event loop integration */
wm_client_t *wm_connect(const char *socket_path,
                        const wm_callbacks_t *callbacks,
                        void *user_data);
/*
 * Attach to an already-connected AF_UNIX SOCK_STREAM fd (e.g. inherited
 * WM_SHELL_FD socketpair) and complete WM_REQ_HELLO requesting
 * WM_CAP_SHELL_MGMT in addition to standard UNIX capabilities.
 * Takes ownership of fd on success; caller retains fd on failure.
 */
wm_client_t *wm_connect_fd(int fd,
                           const wm_callbacks_t *callbacks,
                           void *user_data);
void wm_disconnect(wm_client_t *client);

int wm_client_get_fd(const wm_client_t *client);
bool wm_client_is_connected(const wm_client_t *client);
bool wm_client_has_pending_tx(const wm_client_t *client);
int wm_client_get_screen_info(const wm_client_t *client, wm_screen_info_t *out_info);
bool wm_client_has_capability(const wm_client_t *client, uint32_t cap);

/* Non-blocking TX flush and RX dispatch. Return 0 on success, -1 with errno on error. */
int wm_client_flush(wm_client_t *client);
int wm_client_dispatch(wm_client_t *client);
int wm_client_roundtrip(wm_client_t *client, int timeout_ms);
int wm_client_set_scale(wm_client_t *client, uint32_t scale_pct);

/* Surface lifecycle and double-buffered presentation */
wm_surface_t *wm_surface_create(wm_client_t *client,
                                uint32_t width,
                                uint32_t height,
                                uint32_t flags,
                                const char *title);
/*
 * Create a layered surface (requires negotiated WM_CAP_LAYERS).
 * Returns NULL with errno=ENOTSUP if the server did not negotiate WM_CAP_LAYERS,
 * EINVAL for invalid static constraints, or ENOMEM if TCP double-buffer bytes
 * exceed the 64 MiB per-connection inline limit.
 * Creation and initial buffer attachment are asynchronous: callers that need
 * confirmation before submitting frames should call wm_client_roundtrip() and
 * inspect on_error. Non-NORMAL roles are fixed-size (wm_surface_resize returns
 * EINVAL).
 */
typedef struct wm_layer_params {
    uint32_t layer;
    uint32_t exclusive_zone;
    uint32_t flags;
    uint32_t anchor;
    uint32_t margin_top;
    uint32_t margin_left;
    uint32_t margin_bottom;
    uint32_t margin_right;
    uint32_t zone_edge;
    uint32_t keyboard_interactivity;
} wm_layer_params_t;

wm_surface_t *wm_surface_create_layer(wm_client_t *client,
                                      uint32_t width,
                                      uint32_t height,
                                      uint32_t flags,
                                      uint32_t layer,
                                      uint32_t exclusive_zone,
                                      const char *title);
/*
 * Create a layered v2 surface with synchronous confirmation:
 * CREATE -> PING/PONG -> two ATTACH slots -> PING/PONG.
 * Requires WM_CAP_LAYERS and WM_CAP_LAYER_V2. Returns NULL on error with
 * errno mapped from WM_EVT_ERROR (PERMISSION->EACCES, INVALID_ARG->EINVAL,
 * NO_MEMORY->ENOMEM, PROTOCOL->EPROTO, timeout->ETIMEDOUT).
 */
wm_surface_t *wm_surface_create_layer_ex(wm_client_t *client, uint32_t width, uint32_t height,
                                         const wm_layer_params_t *params, const char *title);
wm_surface_t *wm_surface_create_scaled(wm_client_t *client,
                                       uint32_t logical_width,
                                       uint32_t logical_height,
                                       uint32_t scale_pct,
                                       uint32_t flags,
                                       const char *title);
void wm_surface_destroy(wm_surface_t *surface);
/* Send DESTROY, wait for PONG and check for the object's error; always consumes
 * the local surface. On failure returns -1 and invalidates the connection. */
int wm_surface_destroy_confirmed(wm_surface_t *surface, int timeout_ms);

uint32_t wm_surface_get_id(const wm_surface_t *surface);
uint32_t wm_surface_get_width(const wm_surface_t *surface);
uint32_t wm_surface_get_height(const wm_surface_t *surface);

int wm_surface_set_title(wm_surface_t *surface, const char *title);
/* Declare this surface's application ID (requires negotiated WM_CAP_APP_ID).
 * Returns -1 with errno=EINVAL for invalid IDs, ENOTSUP when the server did
 * not negotiate WM_CAP_APP_ID (no frame is emitted). */
int wm_surface_set_app_id(wm_surface_t *surface, const char *id);
int wm_surface_ack_configure(wm_surface_t *surface, uint32_t serial);
int wm_surface_resize(wm_surface_t *surface, uint32_t width, uint32_t height);
int wm_surface_set_buffer_scale(wm_surface_t *surface, uint32_t scale_pct);

/*
 * Acquire a free double-buffer slot for CPU rendering.
 * Returns 0 on success; returns -1 with errno=EAGAIN if both slots are busy.
 */
int wm_surface_acquire_buffer(wm_surface_t *surface, wm_buffer_t *out_buf);
int wm_surface_damage(wm_surface_t *surface, const wm_rect_t *rects, uint32_t count);
int wm_surface_commit(wm_surface_t *surface, const wm_buffer_t *buf);
int wm_surface_request_grab(wm_surface_t *surface, uint32_t grab_mask, uint32_t flags);
/* Update surface local hit-test rect (requires WM_CAP_LAYER_V2).
 * custom==false resets to full surface (x/y/w/h must be 0). */
int wm_surface_set_input_rect(wm_surface_t *surface,
                              bool custom,
                              uint32_t x, uint32_t y,
                              uint32_t w, uint32_t h);
/* Request a cursor shape for pointer hover over this surface (requires WM_CAP_CURSOR). */
int wm_surface_set_cursor(wm_surface_t *surface, wm_cursor_shape_t shape);

/* Cross-window UTF-8 text clipboard IPC (requires WM_CAP_CLIPBOARD) */
int wm_clipboard_set_text(wm_client_t *client, const char *utf8, size_t len);
int wm_clipboard_request(wm_client_t *client, uint32_t *out_serial);

/* Privileged shell management APIs (require WM_CAP_SHELL_MGMT; return -1/ENOTSUP otherwise). */
int wm_shell_list_windows(wm_client_t *client, uint32_t serial);
int wm_shell_window_action(wm_client_t *client,
                           uint32_t target_handle,
                           wm_shell_action_t action);
int wm_shell_set_config(wm_client_t *client,
                        const wm_req_shell_set_config_t *cfg);
int wm_shell_set_theme(wm_client_t *client,
                       const wm_req_shell_set_theme_t *req);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_H */
