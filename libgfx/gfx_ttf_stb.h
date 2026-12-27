/*
 * libgfx/gfx_ttf_stb.h — Private stb_truetype isolation wrapper (FONT-1)
 *
 * Keeps stb_truetype.h strictly isolated to a single translation unit
 * (libgfx/gfx_ttf_stb.c) with STBTT_STATIC so zero stbtt_* symbols are
 * exported from libgfx.so or libgfx.a.
 */

#ifndef _LIBGFX_GFX_TTF_STB_H
#define _LIBGFX_GFX_TTF_STB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define GFX_TTF_INTERNAL __attribute__((visibility("hidden")))
#else
#define GFX_TTF_INTERNAL
#endif

typedef struct gfx_ttf_backend gfx_ttf_backend_t;

GFX_TTF_INTERNAL gfx_ttf_backend_t *gfx_ttf_backend_create(const uint8_t *data,
                                                           size_t size,
                                                           uint32_t ttc_index);
GFX_TTF_INTERNAL void gfx_ttf_backend_destroy(gfx_ttf_backend_t *b);

GFX_TTF_INTERNAL uint32_t gfx_ttf_backend_num_glyphs(const gfx_ttf_backend_t *b);
GFX_TTF_INTERNAL int32_t  gfx_ttf_backend_find_glyph(const gfx_ttf_backend_t *b,
                                                     uint32_t codepoint);

GFX_TTF_INTERNAL void gfx_ttf_backend_vmetrics(const gfx_ttf_backend_t *b,
                                               uint16_t pixel_height,
                                               int16_t *out_ascender,
                                               int16_t *out_descender,
                                               int16_t *out_line_gap,
                                               uint16_t *out_line_height,
                                               uint16_t *out_advance_mono);

GFX_TTF_INTERNAL bool gfx_ttf_backend_rasterize(const gfx_ttf_backend_t *b,
                                                int32_t glyph_index,
                                                uint16_t pixel_height,
                                                uint8_t **out_bitmap,
                                                uint16_t *out_width,
                                                uint16_t *out_height,
                                                int16_t *out_bearing_x,
                                                int16_t *out_bearing_y,
                                                uint16_t *out_advance);

#endif /* _LIBGFX_GFX_TTF_STB_H */
