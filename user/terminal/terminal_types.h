#ifndef _TERMINAL_TYPES_H
#define _TERMINAL_TYPES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define PSF2_MAGIC 0x864ab572u

/* PSF2 header: strictly 8 uint32 fields = 32 bytes */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t headersize;
    uint32_t flags;
    uint32_t numglyph;
    uint32_t bytesperglyph;
    uint32_t height;
    uint32_t width;
} __attribute__((packed)) psf2_t;

_Static_assert(sizeof(psf2_t) == 32, "psf2_t header must be exactly 32 bytes");

/* Internal pending-damage set shared by fullscreen and windowed renderers.
 * Constant cap = 64 rects.  When a non-mergeable 65th span arrives the set
 * collapses to full=true and the rect list is discarded. */
#define TERM_DAMAGE_MAX_RECTS 64u

typedef struct {
    uint32_t x;
    uint32_t y;
    uint32_t w;
    uint32_t h;
} term_damage_rect_t;

typedef struct {
    bool full;
    uint32_t count;
    term_damage_rect_t rects[TERM_DAMAGE_MAX_RECTS];
} term_damage_t;

#endif /* _TERMINAL_TYPES_H */
