#ifndef OS01_WM_VIEWER_CHROME_H
#define OS01_WM_VIEWER_CHROME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Client-side decoration geometry aligned with GUI-6B Material 3 + Fluent 8dp SSD. */
#define WM_VIEWER_CHROME_TITLE_H       42
#define WM_VIEWER_CHROME_BORDER        1
#define WM_VIEWER_CHROME_RADIUS        8
#define WM_VIEWER_CHROME_BTN_SIZE      28
#define WM_VIEWER_CHROME_BTN_GAP       6
#define WM_VIEWER_CHROME_BTN_PAD_R     10
#define WM_VIEWER_CHROME_CLOSE_W       WM_VIEWER_CHROME_BTN_SIZE
#define WM_VIEWER_CHROME_CLOSE_H       WM_VIEWER_CHROME_BTN_SIZE
#define WM_VIEWER_CHROME_RESIZE_GRIP   14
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
    uint32_t scale_pct;
    uint32_t outer_w;
    uint32_t outer_h;
    uint32_t content_w;
    uint32_t content_h;
    uint32_t title_h;
    uint32_t border;
    uint32_t radius;
    wm_viewer_chrome_rect_t titlebar;
    wm_viewer_chrome_rect_t min_btn;
    wm_viewer_chrome_rect_t max_btn;
    wm_viewer_chrome_rect_t close_btn;
    wm_viewer_chrome_rect_t resize_grip;
    wm_viewer_chrome_rect_t content;
} wm_viewer_chrome_layout_t;

typedef enum wm_viewer_chrome_hit {
    WM_VIEWER_CHROME_HIT_NONE = 0,
    WM_VIEWER_CHROME_HIT_CLIENT,
    WM_VIEWER_CHROME_HIT_TITLEBAR,
    WM_VIEWER_CHROME_HIT_MIN,
    WM_VIEWER_CHROME_HIT_MAX,
    WM_VIEWER_CHROME_HIT_CLOSE,
    WM_VIEWER_CHROME_HIT_RESIZE_BR,
    WM_VIEWER_CHROME_HIT_BORDER
} wm_viewer_chrome_hit_t;

void wm_viewer_chrome_layout_for_content(uint32_t content_w,
                                         uint32_t content_h,
                                         uint32_t flags,
                                         wm_viewer_chrome_layout_t *out);
void wm_viewer_chrome_layout_for_content_scaled(uint32_t content_w,
                                                uint32_t content_h,
                                                uint32_t flags,
                                                uint32_t scale_pct,
                                                wm_viewer_chrome_layout_t *out);
void wm_viewer_chrome_layout_for_outer(uint32_t outer_w,
                                       uint32_t outer_h,
                                       uint32_t flags,
                                       wm_viewer_chrome_layout_t *out);
void wm_viewer_chrome_layout_for_outer_scaled(uint32_t outer_w,
                                              uint32_t outer_h,
                                              uint32_t flags,
                                              uint32_t scale_pct,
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
