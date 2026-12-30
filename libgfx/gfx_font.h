/*
 * libgfx/gfx_font.h — Unified TrueType/OpenType Vector Font Engine (FONT-1)
 *
 * Loads disk .ttf/.otf/.ttc fonts via read-only mmap (with read() fallback),
 * caches A8 rasterized glyphs in a bounded LRU cache, and renders mixed
 * UTF-8 text with primary + fallback faces and Tofu fallback.
 */

#ifndef _LIBGFX_GFX_FONT_H
#define _LIBGFX_GFX_FONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx_m3.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GFX_FONT_MAX_FILE_BYTES      (32u * 1024u * 1024u)
#define GFX_FONT_DEFAULT_CACHE_BYTES (256u * 1024u)
#define GFX_FONT_MIN_CACHE_BYTES     (4u * 1024u)
#define GFX_FONT_MAX_PIXEL_HEIGHT    256u
#define GFX_FONT_MAX_GLYPH_DIM       256u

typedef struct gfx_font_face gfx_font_face_t;

typedef struct {
    int16_t  ascender;      /* px above baseline (positive) */
    int16_t  descender;     /* px below baseline (negative or 0) */
    int16_t  line_gap;      /* px */
    uint16_t line_height;   /* px, guaranteed >= 1 */
    uint16_t advance_mono;  /* monospace reference advance ('M'/'0'), 0 if proportional */
} gfx_font_metrics_t;

typedef struct {
    const uint8_t *bitmap;  /* A8 row-major coverage; NULL for whitespace or tofu.
                             * Lifetime contract: valid only until the next
                             * gfx_font_get_glyph() call on the same face may
                             * evict LRU entries; consume immediately. */
    uint16_t       width;
    uint16_t       height;
    int16_t        bearing_x;
    int16_t        bearing_y; /* positive upward from baseline */
    uint16_t       advance;
    bool           is_tofu;
} gfx_glyph_view_t;

/* Process-level search directory override (pass NULL or "" to clear). */
int gfx_font_set_search_dir(const char *dir);

/* Resolve a font filename or path using the OS01 search order. */
bool gfx_font_resolve_path(const char *rel_name, char *out_buf, size_t out_sz);

/* Load a .ttf / .otf / .ttc font face (ttc_index defaults to 0). */
gfx_font_face_t *gfx_font_face_open(const char *path_or_name,
                                    uint32_t ttc_index,
                                    size_t cache_bytes);
void             gfx_font_face_ref(gfx_font_face_t *face);
int              gfx_font_face_unref(gfx_font_face_t *face);
uint32_t         gfx_font_face_refcount(const gfx_font_face_t *face);
uint32_t         gfx_font_face_glyph_count(const gfx_font_face_t *face);

/* Metrics, codepoint lookup, and LRU-cached A8 glyph rasterization. */
bool gfx_font_get_metrics(gfx_font_face_t *face, uint16_t pixel_height,
                          gfx_font_metrics_t *out);
bool gfx_font_has_codepoint(const gfx_font_face_t *face, uint32_t codepoint);
int32_t gfx_font_find_glyph_index(const gfx_font_face_t *face, uint32_t codepoint);
bool gfx_font_get_glyph(gfx_font_face_t *face, uint16_t pixel_height,
                        uint32_t codepoint, gfx_glyph_view_t *out);

/* Lazy process-wide default font families (sans / cjk / mono / icons). */
typedef enum {
    GFX_FONT_FAMILY_SANS  = 0,
    GFX_FONT_FAMILY_CJK   = 1,
    GFX_FONT_FAMILY_MONO  = 2,
    GFX_FONT_FAMILY_ICONS = 3,
    GFX_FONT_FAMILY_COUNT
} gfx_font_family_t;

gfx_font_face_t *gfx_font_default(gfx_font_family_t family);
void             gfx_font_default_reset_for_test(void);

/* Unified UTF-8 decoding and mixed primary+fallback text rendering/measurement. */
uint32_t gfx_utf8_decode(const char **cursor);
int32_t  gfx_font_draw_text(gfx_surface_t *s,
                            gfx_font_face_t *primary,
                            gfx_font_face_t *fallback,
                            uint16_t pixel_height,
                            const char *utf8,
                            int32_t x, int32_t y,
                            uint32_t argb);
int32_t  gfx_font_measure_text(gfx_font_face_t *primary,
                               gfx_font_face_t *fallback,
                               uint16_t pixel_height,
                               const char *utf8);

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_FONT_H */
