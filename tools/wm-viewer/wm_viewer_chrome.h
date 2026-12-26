#ifndef OS01_WM_VIEWER_CHROME_H
#define OS01_WM_VIEWER_CHROME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Client-side decoration geometry mirrored from user/wm/wm_scene.c SSD. */
#define WM_VIEWER_CHROME_TITLE_H       24
#define WM_VIEWER_CHROME_BORDER        2
#define WM_VIEWER_CHROME_CLOSE_W       20
#define WM_VIEWER_CHROME_CLOSE_H       18
#define WM_VIEWER_CHROME_RESIZE_GRIP   12
#define WM_VIEWER_CHROME_MIN_CONTENT_W 96
#define WM_VIEWER_CHROME_MIN_CONTENT_H 64

typedef struct wm_viewer_chrome_rect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} wm_viewer_chrome_rect_t;

typedef struct wm_viewer_chrome_layout {
    bool decorated;
    bool resizable;
    uint32_t outer_w;
    uint32_t outer_h;
    uint32_t content_w;
    uint32_t content_h;
    uint32_t title_h;
    uint32_t border;
    wm_viewer_chrome_rect_t titlebar;
    wm_viewer_chrome_rect_t close_btn;
    wm_viewer_chrome_rect_t resize_grip;
    wm_viewer_chrome_rect_t content;
} wm_viewer_chrome_layout_t;

typedef enum wm_viewer_chrome_hit {
    WM_VIEWER_CHROME_HIT_NONE = 0,
    WM_VIEWER_CHROME_HIT_CLIENT,
    WM_VIEWER_CHROME_HIT_TITLEBAR,
    WM_VIEWER_CHROME_HIT_CLOSE,
    WM_VIEWER_CHROME_HIT_RESIZE_BR,
    WM_VIEWER_CHROME_HIT_BORDER
} wm_viewer_chrome_hit_t;

void wm_viewer_chrome_layout_for_content(uint32_t content_w,
                                         uint32_t content_h,
                                         uint32_t flags,
                                         wm_viewer_chrome_layout_t *out);
void wm_viewer_chrome_layout_for_outer(uint32_t outer_w,
                                       uint32_t outer_h,
                                       uint32_t flags,
                                       wm_viewer_chrome_layout_t *out);
bool wm_viewer_chrome_content_from_outer(uint32_t outer_w,
                                         uint32_t outer_h,
                                         uint32_t flags,
                                         uint32_t *out_w,
                                         uint32_t *out_h);
wm_viewer_chrome_hit_t wm_viewer_chrome_hit_test(
    const wm_viewer_chrome_layout_t *layout, int32_t x, int32_t y);
bool wm_viewer_chrome_contains(const wm_viewer_chrome_rect_t *rect,
                               int32_t x, int32_t y);
void wm_viewer_chrome_to_content(const wm_viewer_chrome_layout_t *layout,
                                 int32_t x, int32_t y,
                                 int32_t *out_x, int32_t *out_y);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_VIEWER_CHROME_H */
