#ifndef _TERMINAL_CORE_H
#define _TERMINAL_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// Terminal core — VT100 screen model + CSI parser, pure logic.
// No fb/OS/IO dependencies — host-testable (hosttests/cases/test_terminal_suite.c).
//
// terminal.elf drives: feed bytes → term_core_input() → render dirty cells
// via term_core_is_dirty()/term_core_clear_dirty() + term_core_screen().
//
// Screen buffers are allocated dynamically in term_core_init() to match the
// actual framebuffer size (rows × cols), so any resolution works — there is
// no hardcoded cell cap.  Buffers are laid out flat (row * cols + col).

#define TERM_ATTR_BOLD    0x01u
#define TERM_ATTR_REVERSE 0x02u

/* Maximum decoded OSC 52 clipboard payload bytes (matches WM_CLIPBOARD_MAX_BYTES). */
#define TERM_OSC52_MAX_DECODED 3840u
/* Lazy heap-allocated OSC 52 accumulator capacity (selector + ';' + Base64). */
#define TERM_OSC52_BUF_CAP     5400u

typedef void (*term_osc52_cb_t)(const uint8_t *data, size_t len, void *ctx);

typedef enum {
    TERM_SCALE_REQ_SET   = 0,
    TERM_SCALE_REQ_UP    = 1,
    TERM_SCALE_REQ_DOWN  = 2,
    TERM_SCALE_REQ_RESET = 3,
} term_scale_req_kind_t;

typedef void (*term_scale_cb_t)(term_scale_req_kind_t kind, uint32_t scale_pct, void *ctx);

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

    // OSC 52 accumulator (lazy heap-allocated on first "52;" sequence)
    char           *osc_buf;
    size_t          osc_len;
    size_t          osc_cap;
    bool            osc_overflow;
    bool            osc_is_dcs;
    uint8_t         osc_hdr[4];
    uint8_t         osc_hdr_len;
    uint8_t         osc_kind;      // 0=none, 1=OSC 52, 2=OSC 701
    char            osc701_buf[32];
    term_osc52_cb_t on_osc52;
    void           *osc_ctx;
    term_scale_cb_t on_scale;
    void           *scale_ctx;

    // Active SGR state
    uint32_t cur_fg;
    uint32_t cur_bg;
    uint8_t  cur_attrs;

    // Scrolling state
    int  scroll_lines_pending;          // lines scrolled since last render flush

    // Opt-in scrollback ring buffer (sb_cap == 0 disables allocation, preserving TUI footprint)
    term_cell_t *sb_buf;                // flat [sb_cap * sb_cols], NULL when disabled
    int          sb_cap;                // max history lines (0 = disabled)
    int          sb_cols;               // column width of each row in sb_buf
    int          sb_head;               // next write slot index in [0, sb_cap)
    int          sb_count;              // valid history lines in [0, sb_cap]
    int          view_offset;           // lines scrolled up from live bottom in [0, sb_count]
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

// Register an optional callback invoked on valid OSC 52 clipboard write sequences.
void term_core_set_osc52_cb(term_core_t *t, term_osc52_cb_t cb, void *ctx);

// Register an optional callback invoked on valid OSC 701 scale requests.
void term_core_set_scale_cb(term_core_t *t, term_scale_cb_t cb, void *ctx);

// Feed one output byte through the VT100 parser.  Returns true if any
// cell changed or the cursor moved (caller may want to flush).
bool term_core_input(term_core_t *t, uint8_t c);

// Pointer to the ACTIVE buffer (main or alt), flat [rows * cols].
term_cell_t *term_core_screen(term_core_t *t);

// Configure scrollback capacity in lines (0 disables and frees history buffer).
// Preserves the most recent min(sb_count, cap) lines on resize.
// Atomic on allocation failure: leaves prior state intact and returns -1.
int term_core_set_scrollback_cap(term_core_t *t, int cap);

// Pointer to the cells for viewport row vrow (0..rows-1), taking alt_active
// and view_offset into account. Returns NULL if out of range or uninitialized.
const term_cell_t *term_core_view_row(const term_core_t *t, int vrow);

// Adjust viewport offset by delta lines (delta > 0 scrolls up into older history,
// delta < 0 scrolls down toward live output). Returns true if view_offset changed.
bool term_core_scroll_view(term_core_t *t, int delta);

// Reset view_offset to 0 (live bottom). Returns true if view_offset was non-zero.
bool term_core_reset_view(term_core_t *t);

// Extract text from the active screen buffer between normalized endpoints
// (start_row, start_col) .. (end_row, end_col) inclusive. Blank glyphs become
// spaces, trailing spaces on each line are trimmed, lines are joined with '\n',
// and the result is bounded to max_bytes (returns byte count, NUL-terminates
// if out has room).
size_t term_core_extract_selection(const term_core_t *t,
                                   int start_row, int start_col,
                                   int end_row, int end_col,
                                   char *out, size_t max_bytes);

// Return the largest prefix length <= max_bytes of UTF-8 byte sequence s[0..len)
// that does not split a multi-byte UTF-8 codepoint.
size_t term_utf8_truncate_len(const char *s, size_t len, size_t max_bytes);

// Dirty-cell queries for the renderer.
bool term_core_is_dirty(term_core_t *t, int row, int col);
void term_core_clear_dirty(term_core_t *t, int row, int col);
void term_core_mark_all_dirty(term_core_t *t);

#endif
