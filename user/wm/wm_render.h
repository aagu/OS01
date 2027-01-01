#ifndef OS01_WM_RENDER_H
#define OS01_WM_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include <gfx.h>
#include "wm_scene.h"
#include "wm_server.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct wm_render_state {
    bool              has_prev_cursor;
    wm_irect_t        prev_cursor_rect;
    wm_cursor_shape_t prev_cursor_shape;
    uint32_t          prev_cursor_scale_pct;
    int32_t           prev_cursor_ptr_x;
    int32_t           prev_cursor_ptr_y;
    /* DISP-1A hardware cursor plane state (falls back to SW cursor if false) */
    bool              hw_cursor_active;
    uint32_t          hw_cursor_scale_pct;
    wm_cursor_shape_t hw_cursor_shape;
    uint32_t          hw_cursor_max_w;
    uint32_t          hw_cursor_max_h;
    int32_t           hw_cursor_x;
    int32_t           hw_cursor_y;
} wm_render_state_t;

void wm_render_init(wm_render_state_t *rs);
void wm_render_destroy(wm_render_state_t *rs);

/* Probe FB_CAP_HW_CURSOR and upload the initial cursor image if supported. */
bool wm_render_enable_hw_cursor(gfx_handle_t *gfx, wm_render_state_t *rs,
                                uint32_t scale_pct, int32_t ptr_x, int32_t ptr_y);

/* Sync pointer position / scale to the hardware cursor plane (zero damage). */
void wm_render_sync_hw_cursor(gfx_handle_t *gfx, wm_server_t *srv,
                              wm_render_state_t *rs);

/* Returns true when SW cursor needs repaint (position, shape, or scale changed). */
bool wm_render_cursor_dirty(const wm_server_t *srv, const wm_render_state_t *rs);

/*
 * Composite all dirty regions using opaque occlusion culling, draw SSD + client
 * shm buffers + cursor, and submit via a single gfx_present_rects() call.
 */
void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_RENDER_H */
