#ifndef _TERMINAL_DAMAGE_H
#define _TERMINAL_DAMAGE_H

#include <stdbool.h>
#include <stdint.h>
#include "terminal_core.h"
#include "terminal_types.h"

/* Mark a damage set as full-frame and discard any accumulated rect list. */
void term_damage_mark_full(term_damage_t *d);

/* Clear pending damage (full=false, count=0). */
void term_damage_ack(term_damage_t *d);

/* Add one pixel span (x, y, w, h) to *d with fixed-point merging along
 * matching horizontal (y/h) and vertical (x/w) boundaries.  Collapses to
 * full=true when non-mergeable rects exceed TERM_DAMAGE_MAX_RECTS. */
void term_damage_add(term_damage_t *d,
                     uint32_t x, uint32_t y, uint32_t w, uint32_t h);

/* Sort d->rects[0..d->count-1] ascending by (y, x). */
void term_damage_sort(term_damage_t *d);

/* Mark old and new cursor cells dirty in core when cursor position,
 * visibility, or an extra caller-supplied state (e.g. focus) changed.
 * Returns true if any cursor state changed. */
bool term_damage_mark_cursor_dirty(term_core_t *core,
                                   int last_col, int last_row,
                                   bool last_visible, bool extra_changed);

#endif /* _TERMINAL_DAMAGE_H */
