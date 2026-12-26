#include "wm_viewer_chrome.h"

#include <string.h>

#include <wm/wm_proto.h>

static void fill_layout(uint32_t outer_w, uint32_t outer_h,
                        const wm_viewer_chrome_layout_t *dims,
                        wm_viewer_chrome_layout_t *out)
{
    *out = *dims;
    out->outer_w = outer_w;
    out->outer_h = outer_h;

    if (!out->decorated) {
        out->content_w = outer_w;
        out->content_h = outer_h;
        out->title_h = 0u;
        out->border = 0u;
        out->titlebar = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->close_btn = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->resize_grip = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->content = (wm_viewer_chrome_rect_t){
            0, 0, (int32_t)outer_w, (int32_t)outer_h
        };
        return;
    }

    out->title_h = WM_VIEWER_CHROME_TITLE_H;
    out->border = WM_VIEWER_CHROME_BORDER;
    uint32_t min_w = 2u * WM_VIEWER_CHROME_BORDER;
    uint32_t min_h = WM_VIEWER_CHROME_TITLE_H + WM_VIEWER_CHROME_BORDER;
    out->content_w = (outer_w > min_w) ? (outer_w - min_w) : 0u;
    out->content_h = (outer_h > min_h) ? (outer_h - min_h) : 0u;

    out->titlebar = (wm_viewer_chrome_rect_t){
        0, 0, (int32_t)outer_w, (int32_t)WM_VIEWER_CHROME_TITLE_H
    };
    out->close_btn = (wm_viewer_chrome_rect_t){
        (int32_t)outer_w - (int32_t)WM_VIEWER_CHROME_BORDER - 3 -
            (int32_t)WM_VIEWER_CHROME_CLOSE_W,
        3,
        (int32_t)WM_VIEWER_CHROME_CLOSE_W,
        (int32_t)WM_VIEWER_CHROME_CLOSE_H
    };
    if (out->resizable) {
        out->resize_grip = (wm_viewer_chrome_rect_t){
            (int32_t)outer_w - (int32_t)WM_VIEWER_CHROME_RESIZE_GRIP,
            (int32_t)outer_h - (int32_t)WM_VIEWER_CHROME_RESIZE_GRIP,
            (int32_t)WM_VIEWER_CHROME_RESIZE_GRIP,
            (int32_t)WM_VIEWER_CHROME_RESIZE_GRIP
        };
    } else {
        out->resize_grip = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
    }
    out->content = (wm_viewer_chrome_rect_t){
        (int32_t)WM_VIEWER_CHROME_BORDER,
        (int32_t)WM_VIEWER_CHROME_TITLE_H,
        (int32_t)out->content_w,
        (int32_t)out->content_h
    };
}

void wm_viewer_chrome_layout_for_content(uint32_t content_w,
                                         uint32_t content_h,
                                         uint32_t flags,
                                         wm_viewer_chrome_layout_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->decorated = (flags & WM_SURFACE_FLAG_DECORATED) != 0u;
    out->resizable = (flags & WM_SURFACE_FLAG_RESIZABLE) != 0u;
    uint32_t outer_w = content_w;
    uint32_t outer_h = content_h;
    if (out->decorated) {
        outer_w += 2u * WM_VIEWER_CHROME_BORDER;
        outer_h += WM_VIEWER_CHROME_TITLE_H + WM_VIEWER_CHROME_BORDER;
    }
    wm_viewer_chrome_layout_for_outer(outer_w, outer_h, flags, out);
}

void wm_viewer_chrome_layout_for_outer(uint32_t outer_w,
                                       uint32_t outer_h,
                                       uint32_t flags,
                                       wm_viewer_chrome_layout_t *out)
{
    if (!out) return;
    wm_viewer_chrome_layout_t dims;
    memset(&dims, 0, sizeof(dims));
    dims.decorated = (flags & WM_SURFACE_FLAG_DECORATED) != 0u;
    dims.resizable = (flags & WM_SURFACE_FLAG_RESIZABLE) != 0u;
    fill_layout(outer_w, outer_h, &dims, out);
}

bool wm_viewer_chrome_content_from_outer(uint32_t outer_w,
                                         uint32_t outer_h,
                                         uint32_t flags,
                                         uint32_t *out_w,
                                         uint32_t *out_h)
{
    if (!out_w || !out_h) return false;
    wm_viewer_chrome_layout_t layout;
    wm_viewer_chrome_layout_for_outer(outer_w, outer_h, flags, &layout);
    *out_w = layout.content_w;
    *out_h = layout.content_h;
    return layout.content_w > 0u && layout.content_h > 0u;
}

bool wm_viewer_chrome_contains(const wm_viewer_chrome_rect_t *rect,
                               int32_t x, int32_t y)
{
    if (!rect || rect->w <= 0 || rect->h <= 0) return false;
    return x >= rect->x && y >= rect->y &&
           x < rect->x + rect->w && y < rect->y + rect->h;
}

wm_viewer_chrome_hit_t wm_viewer_chrome_hit_test(
    const wm_viewer_chrome_layout_t *layout, int32_t x, int32_t y)
{
    if (!layout) return WM_VIEWER_CHROME_HIT_NONE;
    if (!layout->decorated) {
        return wm_viewer_chrome_contains(&layout->content, x, y)
                   ? WM_VIEWER_CHROME_HIT_CLIENT
                   : WM_VIEWER_CHROME_HIT_NONE;
    }
    if (layout->resizable &&
        wm_viewer_chrome_contains(&layout->resize_grip, x, y)) {
        return WM_VIEWER_CHROME_HIT_RESIZE_BR;
    }
    if (wm_viewer_chrome_contains(&layout->close_btn, x, y)) {
        return WM_VIEWER_CHROME_HIT_CLOSE;
    }
    if (wm_viewer_chrome_contains(&layout->titlebar, x, y)) {
        return WM_VIEWER_CHROME_HIT_TITLEBAR;
    }
    if (wm_viewer_chrome_contains(&layout->content, x, y)) {
        return WM_VIEWER_CHROME_HIT_CLIENT;
    }
    if (x >= 0 && y >= 0 &&
        (uint32_t)x < layout->outer_w && (uint32_t)y < layout->outer_h) {
        return WM_VIEWER_CHROME_HIT_BORDER;
    }
    return WM_VIEWER_CHROME_HIT_NONE;
}

void wm_viewer_chrome_to_content(const wm_viewer_chrome_layout_t *layout,
                                 int32_t x, int32_t y,
                                 int32_t *out_x, int32_t *out_y)
{
    if (!layout) {
        if (out_x) *out_x = x;
        if (out_y) *out_y = y;
        return;
    }
    if (out_x) *out_x = x - layout->content.x;
    if (out_y) *out_y = y - layout->content.y;
}
