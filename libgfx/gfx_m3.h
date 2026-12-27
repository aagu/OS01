/*
 * libgfx/gfx_m3.h — GUI-6A Material 3 Software Rasterization Primitives
 *
 * Pure C11, integer-only, zero heap allocation, zero scratch buffer.
 * Operates on any caller-owned XRGB8888 / ARGB8888 pixel buffer via
 * gfx_surface_t, making it usable from libgui, user/wm, apps, and host tests.
 */

#ifndef _LIBGFX_GFX_M3_H
#define _LIBGFX_GFX_M3_H

#include <stddef.h>
#include <stdint.h>

#include "gfx_tokens.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct gfx_clip {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    int32_t radius_px; /* 0 = rectangular clip; > 0 = rounded-rect clip */
} gfx_clip_t;

typedef struct gfx_surface {
    uint32_t  *pixels;
    int32_t    width;
    int32_t    height;
    int32_t    stride_px;
    gfx_clip_t clip;
} gfx_surface_t;

typedef enum {
    GFX_ELEVATION_0 = 0,
    GFX_ELEVATION_1 = 1, /* Card / floating chip: small offset, subtle halo */
    GFX_ELEVATION_2 = 2, /* Dialog / Popover / Window: deeper offset & spread */
} gfx_elevation_t;

/* ── Surface & Clipping ─────────────────────────────────────────── */

void gfx_surface_init(gfx_surface_t *s, uint32_t *pixels,
                      int32_t width, int32_t height, int32_t stride_px);

void gfx_set_clip_rect(gfx_surface_t *s, int32_t x, int32_t y,
                       int32_t w, int32_t h);

void gfx_set_rounded_clip(gfx_surface_t *s, int32_t x, int32_t y,
                          int32_t w, int32_t h, int32_t radius_px);

void gfx_clear_clip(gfx_surface_t *s);

/* Returns 0..255 alpha coverage for pixel (px, py) against clip. */
uint8_t gfx_clip_alpha_at(const gfx_clip_t *clip, int32_t px, int32_t py);

/* ── AA Rounded Rect & Shape Primitives ─────────────────────────── */

void gfx_m3_fill_rect(gfx_surface_t *s, int32_t x, int32_t y,
                      int32_t w, int32_t h, uint32_t argb);

void gfx_m3_fill_rrect(gfx_surface_t *s, int32_t x, int32_t y,
                       int32_t w, int32_t h, int32_t radius_px, uint32_t argb);

void gfx_m3_stroke_rrect(gfx_surface_t *s, int32_t x, int32_t y,
                         int32_t w, int32_t h, int32_t radius_px,
                         int32_t stroke_px, uint32_t argb);

void gfx_m3_fill_circle(gfx_surface_t *s, int32_t cx, int32_t cy,
                        int32_t radius_px, uint32_t argb);

void gfx_m3_draw_state_layer(gfx_surface_t *s, int32_t x, int32_t y,
                             int32_t w, int32_t h, int32_t radius_px,
                             uint32_t content_rgb, uint8_t state_alpha);

/* ── Cached 9-Slice Shadows (Interior Skipped) ──────────────────── */

void gfx_m3_draw_shadow(gfx_surface_t *s, int32_t x, int32_t y,
                        int32_t w, int32_t h, int32_t radius_px,
                        gfx_elevation_t level, int dark_mode);

/* ── Controlled Bridge for Opaque gfx_handle_t & Rounded XRGB Blit ── */

struct gfx_handle;

typedef void (*gfx_m3_draw_cb_t)(gfx_surface_t *surface, void *ctx);

/* Borrows the private pixel buffer and clip rect of an opaque gfx_handle_t
 * on the stack to run an M3 drawing callback without leaking internal pointers. */
int gfx_handle_draw_m3(struct gfx_handle *h, gfx_m3_draw_cb_t cb, void *ctx);

/* Copies/blends an XRGB8888 source buffer into dst honoring dst->clip
 * (including anti-aliased rounded-corner clip when dst->clip.radius_px > 0). */
void gfx_m3_blit_xrgb(gfx_surface_t *dst, int32_t dx, int32_t dy,
                      const uint32_t *src, uint32_t src_stride_bytes,
                      uint32_t src_w, uint32_t src_h);

/* ── Introspection / Verification Helpers ───────────────────────── */

/* Pure-integer 4x4 subpixel corner coverage for radius r at corner offset
 * (dx, dy) in [0, r-1] where (0, 0) is the outer corner pixel. */
uint8_t gfx_m3_corner_alpha_fallback(int32_t r, int32_t dx, int32_t dy);

/* LUT-backed corner coverage (falls back for non-LUT radii). */
uint8_t gfx_m3_corner_alpha(int32_t r, int32_t dx, int32_t dy);

/* Total static LUT byte footprint (< 4096 bytes per GUI-6A spec). */
size_t gfx_m3_corner_lut_bytes(void);

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_M3_H */
