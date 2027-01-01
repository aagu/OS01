#ifndef OS01_WM_VIEWER_CORE_H
#define OS01_WM_VIEWER_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wm/wm_proto.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WM_VIEWER_MAX_CLIENTS          16u
#define WM_VIEWER_MAX_SURFACES         64u
#define WM_VIEWER_INLINE_BUDGET_BYTES  WM_MAX_SHM_BYTES

typedef struct wm_viewer_core wm_viewer_core_t;

typedef struct wm_viewer_callbacks {
    void (*on_surface_created)(wm_viewer_core_t *core,
                               uint32_t viewer_win_id,
                               uint32_t width,
                               uint32_t height,
                               uint32_t flags,
                               const char *title,
                               void *user_data);
    void (*on_surface_destroyed)(wm_viewer_core_t *core,
                                 uint32_t viewer_win_id,
                                 void *user_data);
    void (*on_surface_title)(wm_viewer_core_t *core,
                             uint32_t viewer_win_id,
                             const char *title,
                             void *user_data);
    void (*on_surface_commit)(wm_viewer_core_t *core,
                              uint32_t viewer_win_id,
                              const uint32_t *pixels,
                              uint32_t width,
                              uint32_t height,
                              uint32_t stride,
                              const wm_rect_t *damage,
                              uint32_t damage_count,
                              void *user_data);
    void (*on_clipboard_set)(wm_viewer_core_t *core,
                             const char *utf8,
                             size_t len,
                             void *user_data);
    void (*on_surface_cursor)(wm_viewer_core_t *core,
                              uint32_t viewer_win_id,
                              wm_cursor_shape_t shape,
                              void *user_data);
} wm_viewer_callbacks_t;

wm_viewer_core_t *wm_viewer_core_create(uint32_t screen_w,
                                        uint32_t screen_h,
                                        const wm_viewer_callbacks_t *callbacks,
                                        void *user_data);
void wm_viewer_core_destroy(wm_viewer_core_t *core);

/* Bind and listen on TCP bind_ip:port (port == 0 selects an ephemeral port). */
int wm_viewer_core_listen_tcp(wm_viewer_core_t *core,
                              const char *bind_ip,
                              uint16_t port);
uint16_t wm_viewer_core_get_port(const wm_viewer_core_t *core);
int wm_viewer_core_get_listen_fd(const wm_viewer_core_t *core);

/* Run one poll() iteration (accept, read/dispatch, flush TX). Returns >=0 or -1 on fatal error. */
int wm_viewer_core_poll_once(wm_viewer_core_t *core, int timeout_ms);

/* Host -> OS01 client events */
int wm_viewer_send_key(wm_viewer_core_t *core,
                       uint32_t viewer_win_id,
                       const wm_evt_key_t *ev);
int wm_viewer_send_pointer(wm_viewer_core_t *core,
                           uint32_t viewer_win_id,
                           const wm_evt_pointer_t *ev);
int wm_viewer_send_configure(wm_viewer_core_t *core,
                             uint32_t viewer_win_id,
                             uint32_t width,
                             uint32_t height,
                             uint32_t state_flags,
                             uint32_t *out_serial);
int wm_viewer_send_focus(wm_viewer_core_t *core,
                         uint32_t viewer_win_id,
                         bool focused);
int wm_viewer_send_close(wm_viewer_core_t *core,
                         uint32_t viewer_win_id);

/* Clipboard synchronization (host <-> OS01 clients) */
int wm_viewer_set_clipboard(wm_viewer_core_t *core,
                            const char *utf8,
                            size_t len);
int wm_viewer_get_clipboard(const wm_viewer_core_t *core,
                            char *out_buf,
                            size_t cap,
                            size_t *out_len);

/* State inspection & headless PPM helper */
uint32_t wm_viewer_core_client_count(const wm_viewer_core_t *core);
uint32_t wm_viewer_core_surface_count(const wm_viewer_core_t *core);
uint64_t wm_viewer_core_total_inline_bytes(const wm_viewer_core_t *core);
const uint32_t *wm_viewer_core_get_surface_pixels(const wm_viewer_core_t *core,
                                                  uint32_t viewer_win_id,
                                                  uint32_t *out_w,
                                                  uint32_t *out_h,
                                                  uint32_t *out_stride);
int wm_viewer_write_ppm(const char *path,
                        const uint32_t *pixels,
                        uint32_t width,
                        uint32_t height,
                        uint32_t stride);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_VIEWER_CORE_H */
