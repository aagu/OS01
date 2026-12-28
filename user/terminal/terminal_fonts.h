#ifndef OS01_TERMINAL_FONTS_H
#define OS01_TERMINAL_FONTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <gfx_font.h>
#include "terminal_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Unified terminal font descriptor (FONT-1).
 *
 * Primary path: TrueType monospace vector font (mono.ttf + optional cjk.ttf)
 * rasterized on demand via libgfx/gfx_font at any HiDPI scale or zoom step.
 * Emergency fallback path: embedded 8x16 PSF2 (2 KiB, gated by
 * CONFIG_TERM_EMBED_FALLBACK) or synthetic PSF2 for host unit tests.
 */
typedef struct {
    uint32_t         width;        /* Cell advance width in px */
    uint32_t         height;       /* Cell line height in px */
    int32_t          ascender;     /* Baseline offset from cell top in px */
    int32_t          x_origin;     /* Horizontal draw origin inside cell (0 for PSF2) */
    uint16_t         pixel_height; /* TTF rasterization pixel height (0 for PSF2) */
    bool             is_ttf;
    gfx_font_face_t *mono;         /* Primary monospace TTF face (owned by gfx_font_default) */
    gfx_font_face_t *cjk;          /* Optional CJK fallback TTF face */
    const psf2_t    *psf2;         /* Embedded or synthetic PSF2 fallback */
} term_font_t;

/* Validate a raw PSF2 buffer and return its header pointer. */
bool term_font_validate(const void *data, size_t size, const psf2_t **out_font);

/* Wrap a validated PSF2 header into a term_font_t descriptor. */
bool term_font_from_psf2(const psf2_t *psf, term_font_t *out);

/* Return true if f has non-zero cell metrics and a valid backing face/PSF2. */
bool term_font_is_valid(const term_font_t *f);

/*
 * Return the active terminal font for the requested scale percentage
 * (100 -> 16px, 125 -> 20px, 150 -> 24px, 200 -> 32px).
 * Prefers /usr/share/fonts/mono.ttf via libgfx/gfx_font; falls back to the
 * 2 KiB embedded 8x16 PSF2 when CONFIG_TERM_EMBED_FALLBACK=1 and disk fonts
 * are unavailable.
 */
const term_font_t *term_font_for_scale(uint32_t scale_pct);

/* Reset cached scale slots (for host tests). */
void term_font_reset_cache_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* OS01_TERMINAL_FONTS_H */
