/*
 * libgfx/gfx_cjk_font.h — 500-Char CJK UI Font Subset API (GUI-6A)
 *
 * Pure C11 integer-only UTF-8 decoder, sorted binary search over 500 curated
 * Simplified Chinese UI glyphs (16x16 4-bit alpha, 67,000 bytes < 128 KiB),
 * pure-integer 100%/150%/200% scaling, and crisp Tofu fallback for unmapped CJK.
 */

#ifndef _LIBGFX_GFX_CJK_FONT_H
#define _LIBGFX_GFX_CJK_FONT_H

#include <stddef.h>
#include <stdint.h>

#include "gfx_m3.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Decode one UTF-8 codepoint from *p and advance *p.
 * Returns 0 on NUL terminator, or 0xFFFD on malformed byte sequences. */
uint32_t gfx_cjk_decode_utf8(const char **p);

/* Binary search for codepoint cp in the sorted 500-glyph table.
 * Returns index [0..499] if found, or -1 if absent. */
int32_t gfx_cjk_lookup(uint32_t cp);

/* Draw a single CJK glyph (or Tofu box if unmapped) at (x, y) scaled by
 * scale_pct (clamped to [100, 300]). Returns horizontal advance in pixels. */
int32_t gfx_cjk_draw_glyph(gfx_surface_t *s, uint32_t cp,
                           int32_t x, int32_t y, uint32_t scale_pct,
                           uint32_t argb);

/* Draw a mixed UTF-8 string (ASCII + CJK) at (x, y) scaled by scale_pct.
 * Returns total horizontal advance in pixels. */
int32_t gfx_cjk_draw_text(gfx_surface_t *s, const char *utf8,
                          int32_t x, int32_t y, uint32_t scale_pct,
                          uint32_t argb);

/* Measure horizontal width of a mixed UTF-8 string in pixels at scale_pct. */
int32_t gfx_cjk_measure_text(const char *utf8, uint32_t scale_pct);

/* Static CJK atlas byte footprint (67,000 bytes, < 128 KiB). */
size_t gfx_cjk_atlas_bytes(void);

/* Glyph count (500). */
uint32_t gfx_cjk_glyph_count(void);

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_CJK_FONT_H */
