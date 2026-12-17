#ifndef _TERMINAL_CORE_H
#define _TERMINAL_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Terminal core — VT100 screen model + CSI parser, pure logic.
// No fb/OS/IO dependencies — host-testable (test/cases/test_terminal_core.c).
//
// terminal.elf drives: feed bytes → term_core_input() → render dirty cells
// via term_core_is_dirty()/term_core_clear_dirty() + term_core_screen().
//
// Screen buffers are allocated dynamically in term_core_init() to match the
// actual framebuffer size (rows × cols), so any resolution works — there is
// no hardcoded cell cap.  Buffers are laid out flat (row * cols + col).

#define TERM_ATTR_BOLD    0x01u
#define TERM_ATTR_REVERSE 0x02u

typedef struct {
    uint8_t  glyph;     // 0 = blank
    uint8_t  attrs;     // TERM_ATTR_*
    uint32_t fg;        // 0 = default fg, else 0xFF000000u | 0x00RRGGBB
    uint32_t bg;        // 0 = default bg, else 0xFF000000u | 0x00RRGGBB
} term_cell_t;

static inline void term_cell_resolve_colors(const term_cell_t *cell,
                                            uint32_t def_fg, uint32_t def_bg,
                                            uint32_t *out_fg, uint32_t *out_bg)
{
    uint32_t cfg = cell->fg ? (cell->fg & 0x00FFFFFFu) : def_fg;
    uint32_t cbg = cell->bg ? (cell->bg & 0x00FFFFFFu) : def_bg;
    if (cell->attrs & TERM_ATTR_REVERSE) {
        uint32_t tmp = cfg;
        cfg = cbg;
        cbg = tmp;
    }
    *out_fg = cfg;
    *out_bg = cbg;
}

typedef struct {
    term_cell_t *main_buf;   // [rows * cols]
    term_cell_t *alt_buf;    // [rows * cols]
    bool *dirty;             // [rows * cols] — needs redraw
    int  col, row;
    int  saved_col, saved_row;           // saved cursor position (\e7/\e8, \e[s/\e[u)
    int  alt_saved_col, alt_saved_row;   // saved main-screen cursor for \e[?1049h/l
    bool alt_active;                    // \e[?1049h/l
    bool cursor_visible;                // \e[?25h/l
    int  rows, cols;                    // usable dimensions

    // CSI / ESC / UTF-8 parser state
    int  csi_state;                     // 0=normal 1=esc 2=csi 3=esc_skip1 4=osc 5=osc_esc
    int  csi_param;
    bool csi_qmark;
    int  csi_params[16];
    int  csi_nparams;
    bool csi_has_digit;
    uint8_t csi_prefix;
    uint32_t utf8_cp;
    uint8_t  utf8_rem;

    // Active SGR state
    uint32_t cur_fg;
    uint32_t cur_bg;
    uint8_t  cur_attrs;

    // Scrolling state
    int  scroll_lines_pending;          // lines scrolled since last render flush
} term_core_t;

// Initialize the core for a rows × cols screen.  Allocates the internal
// buffers; on re-init of an already-initialized core it releases the prior
// buffers first (so it is idempotent).  Call term_core_free() to release.
void term_core_init(term_core_t *t, int rows, int cols);

// Resize a live core to rows × cols (both > 0).  All three new arrays are
// allocated first; on any failure nothing is modified and -1 is returned
// (ENOMEM for allocation failure / EINVAL for bad dimensions — errno is
// not touched here; callers treat -1 as ENOMEM).  On success both screens keep
// their top-left overlapping rectangle (no reflow), the cursor / saved cursor
// are clamped, every cell is marked dirty and scroll_lines_pending is 0.
// Parser state, alt_active and cursor_visible are preserved.
int term_core_resize(term_core_t *t, int rows, int cols);

// Release the buffers allocated by term_core_init().  Safe to call more than
// once, and on a zero-initialized (never-inited) core.
void term_core_free(term_core_t *t);

// Feed one output byte through the VT100 parser.  Returns true if any
// cell changed or the cursor moved (caller may want to flush).
bool term_core_input(term_core_t *t, uint8_t c);

// Pointer to the ACTIVE buffer (main or alt), flat [rows * cols].
term_cell_t *term_core_screen(term_core_t *t);

// Dirty-cell queries for the renderer.
bool term_core_is_dirty(term_core_t *t, int row, int col);
void term_core_clear_dirty(term_core_t *t, int row, int col);
void term_core_mark_all_dirty(term_core_t *t);

#endif
