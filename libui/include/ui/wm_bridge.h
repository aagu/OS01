/* libui/include/ui/wm_bridge.h — Event-driven libwm bridge (poll + double-buffer dirty union).
 *
 * Enforces:
 *   - Event-driven poll() loop (zero 60fps busy-spin)
 *   - Auto-sync of WM_EVT_THEME_CHANGED & WM_EVT_OUTPUT_SCALE
 *   - Double-buffer dirty union (curr_dirty U prev_frame_dirty) preserving
 *     prev_frame_dirty across idle frames and resetting on resize
 *   - Hard 16 MiB double-buffer surface budget
 *   - Zero direct /dev/fb access
 */
#ifndef _LIBUI_UI_WM_BRIDGE_H
#define _LIBUI_UI_WM_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ui/theme.h>
#include <ui/ui.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_SURFACE_BUDGET_BYTES (16u * 1024u * 1024u)

typedef struct ui_wm_app ui_wm_app_t;

typedef void (*ui_build_fn)(ui_ctx_t *ctx, void *user_data);
typedef void (*ui_wm_extra_fd_fn)(ui_wm_app_t *app, int fd, short revents, void *user_data);
typedef bool (*ui_wm_close_fn)(ui_wm_app_t *app, void *user_data);

typedef struct ui_wm_app_config {
    const char        *title;
    uint32_t           width;
    uint32_t           height;
    uint32_t           surface_type;    /* 0 = normal top-level window */
    uint32_t           flags;           /* WM surface flags */
    size_t             arena_bytes;     /* 0 = default (256 KiB) */
    uint32_t           state_cap;       /* 0 = default (512) */
    const char        *socket_path;     /* NULL = default WM socket */
    int                extra_fd;        /* < 0 = unused */
    ui_wm_extra_fd_fn  extra_fd_cb;
    void              *extra_fd_user;
    ui_wm_close_fn     on_close_cb;     /* returns true to allow close, NULL = always quit */
    void              *on_close_user;
} ui_wm_app_config_t;

/* Pure-integer overflow-safe check: w > 0, h > 0, w * h * 4 * 2 <= 16 MiB */
bool ui_wm_app_surface_budget_ok(uint32_t width, uint32_t height);

ui_wm_app_t *ui_wm_app_create(const ui_wm_app_config_t *cfg);
void         ui_wm_app_destroy(ui_wm_app_t *app);

/* Blocking event-driven loop until quit or WM disconnect. Returns 0 on clean exit, -1 on error. */
int          ui_wm_app_run(ui_wm_app_t *app, ui_build_fn build_cb, void *user_data);

/* Single poll + dispatch + frame step. Returns 1 if running, 0 if quit, -1 on error. */
int          ui_wm_app_step_once(ui_wm_app_t *app,
                                 int timeout_ms,
                                 ui_build_fn build_cb,
                                 void *user_data);

/* Declare this window's stable application ID (requires WM_CAP_APP_ID).
 * Returns -1 with errno=EINVAL for invalid IDs or ENOTSUP when the WM did
 * not negotiate WM_CAP_APP_ID; callers may ignore ENOTSUP for legacy WMs. */
int          ui_wm_app_set_app_id(ui_wm_app_t *app, const char *id);

void         ui_wm_app_request_quit(ui_wm_app_t *app);
void         ui_wm_app_mark_dirty(ui_wm_app_t *app);
void         ui_wm_app_set_extra_fd(ui_wm_app_t *app,
                                    int fd,
                                    ui_wm_extra_fd_fn cb,
                                    void *user_data);
struct wm_client *ui_wm_app_wm_client(ui_wm_app_t *app);
ui_ctx_t    *ui_wm_app_ctx(ui_wm_app_t *app);
const ui_color_scheme_t *ui_wm_app_theme(const ui_wm_app_t *app);

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_WM_BRIDGE_H */
