#ifndef _GUI_RENDER_PRIVATE_H
#define _GUI_RENDER_PRIVATE_H

/*
 * gui_render_private.h — 原生软件光栅化与帧提交内部接口（GUI-4）
 *
 * 所有绘制均在 XRGB8888 像素缓冲上进行（纯整数算法，零浮点依赖）：
 *   - 屏幕模式：按 buffer_lines 分水平条带光栅化到 platform->draw_buf，
 *     经 gfx_sprite_blit 上传并递增 flush_count，随后累积脏矩形供
 *     gfx_present_rects() / gfx_present() 一次提交。
 *   - 离屏模式：直接光栅化到 platform->shadow_canvas，同样递增 flush_count。
 */

#include <stdbool.h>
#include <stdint.h>

#include <gui/gui_layout.h>
#include <gui/gui_platform.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int32_t x1; /* 包含 */
    int32_t y1; /* 包含 */
    int32_t x2; /* 不包含（半开区间） */
    int32_t y2; /* 不包含（半开区间） */
} gui_clip_t;

typedef struct {
    uint32_t *pixels;
    int32_t   width;
    int32_t   height;
    int32_t   stride_px; /* 每行 uint32_t 数 */
    int32_t   origin_x;  /* 缓冲左上角对应的屏幕 X 坐标 */
    int32_t   origin_y;  /* 缓冲左上角对应的屏幕 Y 坐标 */
    gui_clip_t clip;     /* 屏幕坐标系下的裁剪框 */
} gui_raster_target_t;

/* ── 裁剪辅助 ─────────────────────────────────────────────────────── */

static inline bool gui_clip_intersect(gui_clip_t a, gui_clip_t b, gui_clip_t *out)
{
    int32_t x1 = a.x1 > b.x1 ? a.x1 : b.x1;
    int32_t y1 = a.y1 > b.y1 ? a.y1 : b.y1;
    int32_t x2 = a.x2 < b.x2 ? a.x2 : b.x2;
    int32_t y2 = a.y2 < b.y2 ? a.y2 : b.y2;
    if (x1 >= x2 || y1 >= y2) {
        if (out) {
            out->x1 = out->y1 = out->x2 = out->y2 = 0;
        }
        return false;
    }
    if (out) {
        out->x1 = x1;
        out->y1 = y1;
        out->x2 = x2;
        out->y2 = y2;
    }
    return true;
}

/* ── 基础光栅图元（render_prim.c 实现） ───────────────────────────── */

uint32_t gui_color_blend_rgb(uint32_t dst_xrgb, uint32_t src_rgb, uint8_t alpha);

void gui_prim_fill_rect(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                        uint32_t rgb, uint8_t alpha);

void gui_prim_fill_rounded_rect(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                                int32_t radius, uint32_t rgb, uint8_t alpha);

void gui_prim_stroke_rounded_rect(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w,
                                  int32_t h, int32_t radius, int32_t border_w, uint32_t rgb,
                                  uint8_t alpha);

void gui_prim_draw_shadow(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                          int32_t radius, int32_t shadow_w, int32_t offset_y, uint32_t rgb,
                          uint8_t max_opa);

void gui_prim_blit_a8(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                      const uint8_t *alpha_map, int32_t map_stride, uint32_t rgb, uint8_t opa);

void gui_prim_blit_a8_scaled(const gui_raster_target_t *s, int32_t dst_x, int32_t dst_y,
                             int32_t dst_w, int32_t dst_h,
                             const uint8_t *alpha_map, int32_t src_w, int32_t src_h,
                             int32_t map_stride, uint32_t rgb, uint8_t opa);

void gui_prim_blit_argb8888(const gui_raster_target_t *s, int32_t x, int32_t y, int32_t w, int32_t h,
                            const uint32_t *src_argb, int32_t src_stride);

/* ── 帧渲染与脏区调度（render.c 实现） ───────────────────────────── */

void gui_platform_mark_dirty_rect(gui_platform_t *platform, int32_t x, int32_t y, int32_t w,
                                  int32_t h);
void gui_platform_mark_full_dirty(gui_platform_t *platform);
void gui_platform_mark_layout_dirty(gui_platform_t *platform);

void gui_render_frame(gui_platform_t *platform);

#ifdef __cplusplus
}
#endif

#endif /* _GUI_RENDER_PRIVATE_H */
