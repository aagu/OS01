#ifndef _TERMINAL_WM_RENDER_H
#define _TERMINAL_WM_RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wm/wm.h>
#include "terminal_core.h"
#include "terminal_types.h"
#include "terminal_wm_theme.h"
#include "terminal_fonts.h"

#define TERM_WM_SCROLLBAR_W          6u
#define TERM_WM_SCROLLBAR_MIN_THUMB  16u
#define TERM_WM_SB_TRACK             0x00181E26u
#define TERM_WM_SB_THUMB             0x004A5568u
#define TERM_WM_SB_THUMB_ACTIVE      0x006B7A90u

/* Windowed terminal CPU shadow renderer for libwm double-buffered SHM surfaces.
 * Pure CPU memory operations — zero <gfx.h> or OS syscall dependencies. */
typedef struct {
    const term_font_t *font;
    term_core_t  *core;
    uint32_t     *shadow; /* width * height XRGB8888 canonical pixel buffer */
    uint32_t      width;
    uint32_t      height;
    uint32_t      fg;
    uint32_t      bg;
    uint32_t      cursor_fg;
    uint32_t      cursor_unfocused_fg;
    uint32_t      selection_fg;
    uint32_t      selection_bg;
    uint32_t      sb_track;
    uint32_t      sb_thumb;
    uint32_t      sb_thumb_active;
    bool          use_explicit_selection;
    bool          focused;
    bool          last_focused;
    int           last_cursor_col;
    int           last_cursor_row;
    bool          last_cursor_visible;
    bool          last_alt_active;
    bool          sel_active;
    int           sel_start_row;
    int           sel_start_col;
    int           sel_end_row;
    int           sel_end_col;
    int           last_view_offset;
    int           last_sb_count;
    bool          sb_dragging;
    bool          last_sb_dragging;
    bool          last_sb_visible;
    term_damage_t slot_damage[2]; /* Independent damage queues per SHM buffer slot */
    uint32_t      slot_gen[2];    /* Last committed buffer_gen per slot */
} term_wm_render_t;

bool term_wm_render_init(term_wm_render_t *r, const term_font_t *font,
                         term_core_t *core, uint32_t width, uint32_t height,
                         uint32_t fg, uint32_t bg, uint32_t cursor_unfocused_fg);
void term_wm_render_free(term_wm_render_t *r);

/* Two-phase atomic resize helpers so caller can keep old shadow intact if
 * wm_surface_resize() or term_core_resize() fails. */
uint32_t *term_wm_render_alloc_shadow(uint32_t width, uint32_t height, uint32_t bg);
void term_wm_render_set_font(term_wm_render_t *r, const term_font_t *font);
void term_wm_render_commit_shadow(term_wm_render_t *r, uint32_t *new_shadow,
                                  uint32_t width, uint32_t height);

/* Convenience single-step resize (alloc + commit). */
bool term_wm_render_resize(term_wm_render_t *r, uint32_t width, uint32_t height);

/* Usable text width in pixels after reserving TERM_WM_SCROLLBAR_W when wide enough. */
uint32_t term_wm_render_text_width(uint32_t surface_w, uint32_t font_w);

void term_wm_render_set_theme(term_wm_render_t *r, const term_wm_theme_t *theme);
void term_wm_render_set_focused(term_wm_render_t *r, bool focused);
void term_wm_render_set_sb_dragging(term_wm_render_t *r, bool dragging);
int  term_wm_render_scrollbar_offset_for_y(const term_wm_render_t *r, int y);
void term_wm_render_set_selection(term_wm_render_t *r, bool active,
                                  int start_row, int start_col,
                                  int end_row, int end_col);
bool term_wm_render_cursor_update(term_wm_render_t *r);
void term_wm_render_flush(term_wm_render_t *r);

/* Returns true if either buffer slot has pending damage to present. */
bool term_wm_render_has_damage(const term_wm_render_t *r);

/* Copy pending damage for buf->buffer_id from shadow into buf->pixels and
 * populate out_rects[0..*out_count-1].  Handles buffer_gen mismatch by
 * promoting the slot to a full frame copy. */
bool term_wm_render_copy_to_buffer(term_wm_render_t *r,
                                   const wm_buffer_t *buf,
                                   wm_rect_t *out_rects,
                                   uint32_t max_rects,
                                   uint32_t *out_count);

/* Clear pending damage ONLY for the committed buffer slot (0 or 1). */
void term_wm_render_ack_slot(term_wm_render_t *r, uint32_t buffer_id);

#endif /* _TERMINAL_WM_RENDER_H */
