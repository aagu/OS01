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
    bool       has_prev_cursor;
    wm_irect_t prev_cursor_rect;
} wm_render_state_t;

void wm_render_init(wm_render_state_t *rs);
void wm_render_destroy(wm_render_state_t *rs);

/*
 * Composite all dirty regions using opaque occlusion culling, draw SSD + client
 * shm buffers + cursor, and submit via a single gfx_present_rects() call.
 */
void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_RENDER_H */
