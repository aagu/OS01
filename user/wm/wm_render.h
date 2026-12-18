#ifndef OS01_WM_RENDER_H
#define OS01_WM_RENDER_H

#include <stdbool.h>
#include <stdint.h>

#include <gfx.h>
#include "wm_scene.h"
#include "wm_server.h"
#include "wm_wallpaper.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct wm_render_state {
    bool           has_prev_cursor;
    wm_irect_t     prev_cursor_rect;
    wm_wallpaper_t wallpaper;
} wm_render_state_t;

void wm_render_init(wm_render_state_t *rs);
void wm_render_destroy(wm_render_state_t *rs);

/*
 * Load a wallpaper image file and fit/scale it for (screen_w x screen_h).
 * Returns 0 on success, -1 on failure (keeping fallback solid color).
 */
int wm_render_load_wallpaper(wm_render_state_t *rs,
                             const char *path,
                             wm_wallpaper_mode_t mode,
                             uint32_t screen_w,
                             uint32_t screen_h);

/*
 * Composite all dirty regions using opaque occlusion culling, draw SSD + client
 * shm buffers + cursor, and submit via a single gfx_present_rects() call.
 */
void wm_render_frame(gfx_handle_t *gfx, wm_server_t *srv, wm_render_state_t *rs);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_RENDER_H */
