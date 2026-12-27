#include "wm_viewer_chrome.h"

#include <string.h>

#include <wm/wm_proto.h>

static uint32_t clamp_scale_pct(uint32_t scale_pct)
{
    if (scale_pct == 0u || scale_pct < 100u) return 100u;
    if (scale_pct > 250u) return 250u;
    return scale_pct;
}

static uint32_t dp_to_px_u32(uint32_t dp, uint32_t scale_pct)
{
    uint64_t num = (uint64_t)dp * (uint64_t)clamp_scale_pct(scale_pct);
    return (uint32_t)((num + 50u) / 100u);
}

static uint32_t hairline_px_u32(uint32_t scale_pct)
{
    return (clamp_scale_pct(scale_pct) >= 200u) ? 2u : 1u;
}

static void fill_layout(uint32_t outer_w, uint32_t outer_h,
                        uint32_t scale_pct,
                        const wm_viewer_chrome_layout_t *dims,
                        wm_viewer_chrome_layout_t *out)
{
    uint32_t scale = clamp_scale_pct(scale_pct);
    *out = *dims;
    out->scale_pct = scale;
    out->outer_w = outer_w;
    out->outer_h = outer_h;

    if (!out->decorated) {
        out->content_w = outer_w;
        out->content_h = outer_h;
        out->title_h = 0u;
        out->border = 0u;
        out->radius = 0u;
        out->titlebar = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->min_btn = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->max_btn = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->close_btn = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->resize_grip = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
        out->content = (wm_viewer_chrome_rect_t){
            0, 0, (int32_t)outer_w, (int32_t)outer_h
        };
        return;
    }

    uint32_t title_h = dp_to_px_u32(WM_VIEWER_CHROME_TITLE_H, scale);
    uint32_t border = hairline_px_u32(scale);
    uint32_t radius = dp_to_px_u32(WM_VIEWER_CHROME_RADIUS, scale);
    uint32_t btn = dp_to_px_u32(WM_VIEWER_CHROME_BTN_SIZE, scale);
    uint32_t gap = dp_to_px_u32(WM_VIEWER_CHROME_BTN_GAP, scale);
    uint32_t pad_r = dp_to_px_u32(WM_VIEWER_CHROME_BTN_PAD_R, scale);
    uint32_t grip = dp_to_px_u32(WM_VIEWER_CHROME_RESIZE_GRIP, scale);

    out->title_h = title_h;
    out->border = border;
    out->radius = radius;
    uint32_t min_w = 2u * border;
    uint32_t min_h = title_h + border;
    out->content_w = (outer_w > min_w) ? (outer_w - min_w) : 0u;
    out->content_h = (outer_h > min_h) ? (outer_h - min_h) : 0u;

    out->titlebar = (wm_viewer_chrome_rect_t){
        0, 0, (int32_t)outer_w, (int32_t)title_h
    };

    int32_t btn_y = ((int32_t)title_h - (int32_t)btn) / 2;
    int32_t close_x = (int32_t)outer_w - (int32_t)border - (int32_t)pad_r - (int32_t)btn;
    int32_t max_x = close_x - (int32_t)gap - (int32_t)btn;
    int32_t min_x = max_x - (int32_t)gap - (int32_t)btn;
    out->close_btn = (wm_viewer_chrome_rect_t){
        close_x, btn_y, (int32_t)btn, (int32_t)btn
    };
    out->max_btn = (wm_viewer_chrome_rect_t){
        max_x, btn_y, (int32_t)btn, (int32_t)btn
    };
    out->min_btn = (wm_viewer_chrome_rect_t){
        min_x, btn_y, (int32_t)btn, (int32_t)btn
    };

    if (out->resizable) {
        out->resize_grip = (wm_viewer_chrome_rect_t){
            (int32_t)outer_w - (int32_t)grip,
            (int32_t)outer_h - (int32_t)grip,
            (int32_t)grip,
            (int32_t)grip
        };
    } else {
        out->resize_grip = (wm_viewer_chrome_rect_t){0, 0, 0, 0};
    }
    out->content = (wm_viewer_chrome_rect_t){
        (int32_t)border,
        (int32_t)title_h,
        (int32_t)out->content_w,
        (int32_t)out->content_h
    };
}

void wm_viewer_chrome_layout_for_content_scaled(uint32_t content_w,
                                                uint32_t content_h,
                                                uint32_t flags,
                                                uint32_t scale_pct,
                                                wm_viewer_chrome_layout_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    uint32_t scale = clamp_scale_pct(scale_pct);
    out->decorated = (flags & WM_SURFACE_FLAG_DECORATED) != 0u;
    out->resizable = (flags & WM_SURFACE_FLAG_RESIZABLE) != 0u;
    uint32_t outer_w = content_w;
    uint32_t outer_h = content_h;
    if (out->decorated) {
        uint32_t border = hairline_px_u32(scale);
        uint32_t title_h = dp_to_px_u32(WM_VIEWER_CHROME_TITLE_H, scale);
        outer_w += 2u * border;
        outer_h += title_h + border;
    }
    wm_viewer_chrome_layout_for_outer_scaled(outer_w, outer_h, flags, scale, out);
}

void wm_viewer_chrome_layout_for_content(uint32_t content_w,
                                         uint32_t content_h,
                                         uint32_t flags,
                                         wm_viewer_chrome_layout_t *out)
{
    wm_viewer_chrome_layout_for_content_scaled(content_w, content_h, flags, 100u, out);
}

void wm_viewer_chrome_layout_for_outer_scaled(uint32_t outer_w,
                                              uint32_t outer_h,
                                              uint32_t flags,
                                              uint32_t scale_pct,
                                              wm_viewer_chrome_layout_t *out)
{
    if (!out) return;
    wm_viewer_chrome_layout_t dims;
    memset(&dims, 0, sizeof(dims));
    dims.decorated = (flags & WM_SURFACE_FLAG_DECORATED) != 0u;
    dims.resizable = (flags & WM_SURFACE_FLAG_RESIZABLE) != 0u;
    fill_layout(outer_w, outer_h, scale_pct, &dims, out);
}

void wm_viewer_chrome_layout_for_outer(uint32_t outer_w,
                                       uint32_t outer_h,
                                       uint32_t flags,
                                       wm_viewer_chrome_layout_t *out)
{
    wm_viewer_chrome_layout_for_outer_scaled(outer_w, outer_h, flags, 100u, out);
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
    if (wm_viewer_chrome_contains(&layout->max_btn, x, y)) {
        return WM_VIEWER_CHROME_HIT_MAX;
    }
    if (wm_viewer_chrome_contains(&layout->min_btn, x, y)) {
        return WM_VIEWER_CHROME_HIT_MIN;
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
