// user/terminal/terminal_core.c — VT100 screen model + CSI parser, pure logic.
//
// Extracted from user/terminal/terminal.c so the terminal state machine is
// host-testable.  Behaviour must match the original parser:
//   CSI A/B/C/D (cursor), K (clear line), J (clear screen), H (home),
//   ?25h/?25l (cursor visibility) + \n \r \b \t and printable glyphs.
// NEW: \e[?1049h / \e[?1049l alternate-screen protocol (dual buffer),
//      OSC 52 clipboard write (strict RFC 4648 Base64, query rejected).
//
// Screen buffers are dynamically allocated in term_core_init() to match the
// real framebuffer dimensions; all access is via flat index (row * cols + col).

#include "terminal_core.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

enum {
    CS_NORMAL    = 0,
    CS_ESC       = 1,
    CS_CSI       = 2,
    CS_ESC_SKIP1 = 3,
    CS_OSC       = 4,
    CS_OSC_ESC   = 5,
};

static uint8_t map_unicode_to_glyph(uint32_t cp)
{
    if (cp >= 0x20 && cp <= 0x7e)
        return (uint8_t)cp;
    switch (cp) {
    case 0x2500: case 0x2501: return '-'; /* ─ ━ */
    case 0x2502: case 0x2503: return '|'; /* │ ┃ */
    case 0x250c: case 0x2510: case 0x2514: case 0x2518:
    case 0x251c: case 0x2524: case 0x252c: case 0x2534:
    case 0x253c: return '+';
    case 0x2026: return '.'; /* … */
    case 0x2190: return '<'; /* ← */
    case 0x2192: return '>'; /* → */
    case 0x2191: return '^'; /* ↑ */
    case 0x2193: return 'v'; /* ↓ */
    default:     return '?';
    }
}

static uint32_t sgr_ansi_color(int idx, bool bright)
{
    static const uint32_t normal[8] = {
        0x000000u, 0xCD3131u, 0x0DBC79u, 0xE5E510u,
        0x2472C8u, 0xBC3FBCu, 0x11A8CDu, 0xE5E5E5u,
    };
    static const uint32_t hi[8] = {
        0x666666u, 0xF14C4Cu, 0x23D18Bu, 0xF5F543u,
        0x3B8EEAu, 0xD670D6u, 0x29B8DBu, 0xFFFFFFu,
    };
    if (idx < 0 || idx > 7) return 0xFF000000u;
    return 0xFF000000u | (bright ? hi[idx] : normal[idx]);
}

static uint32_t sgr_256_color(int n)
{
    if (n < 0) n = 0;
    if (n < 8)  return sgr_ansi_color(n, false);
    if (n < 16) return sgr_ansi_color(n - 8, true);
    if (n < 232) {
        int c = n - 16;
        int b = c % 6;
        int g = (c / 6) % 6;
        int r = c / 36;
        uint32_t rv = r ? (uint32_t)(55 + r * 40) : 0u;
        uint32_t gv = g ? (uint32_t)(55 + g * 40) : 0u;
        uint32_t bv = b ? (uint32_t)(55 + b * 40) : 0u;
        return 0xFF000000u | (rv << 16) | (gv << 8) | bv;
    }
    uint32_t gray = (uint32_t)(8 + (n - 232) * 10);
    if (gray > 255u) gray = 255u;
    return 0xFF000000u | (gray << 16) | (gray << 8) | gray;
}

static void apply_sgr(term_core_t *t)
{
    int count = t->csi_nparams;
    if (count == 0) {
        t->cur_fg = 0;
        t->cur_bg = 0;
        t->cur_attrs = 0;
        return;
    }
    for (int i = 0; i < count; i++) {
        int p = t->csi_params[i];
        if (p == 0) {
            t->cur_fg = 0;
            t->cur_bg = 0;
            t->cur_attrs = 0;
        } else if (p == 1) {
            t->cur_attrs |= TERM_ATTR_BOLD;
        } else if (p == 22) {
            t->cur_attrs &= (uint8_t)~TERM_ATTR_BOLD;
        } else if (p == 7) {
            t->cur_attrs |= TERM_ATTR_REVERSE;
        } else if (p == 27) {
            t->cur_attrs &= (uint8_t)~TERM_ATTR_REVERSE;
        } else if (p >= 30 && p <= 37) {
            t->cur_fg = sgr_ansi_color(p - 30, (t->cur_attrs & TERM_ATTR_BOLD) != 0);
        } else if (p == 39) {
            t->cur_fg = 0;
        } else if (p >= 40 && p <= 47) {
            t->cur_bg = sgr_ansi_color(p - 40, false);
        } else if (p == 49) {
            t->cur_bg = 0;
        } else if (p >= 90 && p <= 97) {
            t->cur_fg = sgr_ansi_color(p - 90, true);
        } else if (p >= 100 && p <= 107) {
            t->cur_bg = sgr_ansi_color(p - 100, true);
        } else if ((p == 38 || p == 48) && i + 1 < count) {
            int mode = t->csi_params[i + 1];
            uint32_t col = 0;
            bool ok = false;
            if (mode == 5 && i + 2 < count) {
                col = sgr_256_color(t->csi_params[i + 2]);
                ok = true;
                i += 2;
            } else if (mode == 2 && i + 4 < count) {
                uint32_t r = (uint32_t)(t->csi_params[i + 2] & 0xff);
                uint32_t g = (uint32_t)(t->csi_params[i + 3] & 0xff);
                uint32_t b = (uint32_t)(t->csi_params[i + 4] & 0xff);
                col = 0xFF000000u | (r << 16) | (g << 8) | b;
                ok = true;
                i += 4;
            }
            if (ok) {
                if (p == 38) t->cur_fg = col;
                else         t->cur_bg = col;
            }
        }
    }
}

/* ── Strict RFC 4648 Base64 decoder & OSC 52 dispatch ─────────────── */

static int b64_val(uint8_t c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool is_ascii_ws(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Decode RFC 4648 Base64 (ignoring ASCII whitespace).
 * Rejects any non-alphabet character, misplaced '=', non-multiple-of-4 length,
 * or decoded size exceeding max_out. */
static bool base64_decode_strict(const char *src, size_t src_len,
                                 uint8_t *out, size_t max_out, size_t *out_len)
{
    uint32_t quad[4];
    int qlen = 0;
    int pad_count = 0;
    bool finished = false;
    size_t written = 0u;

    for (size_t i = 0u; i < src_len; ++i) {
        uint8_t c = (uint8_t)src[i];
        if (is_ascii_ws(c)) continue;
        if (finished) return false;

        if (c == '=') {
            if (qlen < 2) return false;
            quad[qlen++] = 0u;
            pad_count++;
            if (qlen == 4) {
                finished = true;
            }
        } else {
            if (pad_count > 0) return false;
            int v = b64_val(c);
            if (v < 0) return false;
            quad[qlen++] = (uint32_t)v;
        }

        if (qlen == 4) {
            uint32_t v = (quad[0] << 18) | (quad[1] << 12) | (quad[2] << 6) | quad[3];
            size_t emit = (size_t)(3 - pad_count);
            if (written + emit > max_out) return false;
            out[written++] = (uint8_t)((v >> 16) & 0xFFu);
            if (emit >= 2u) out[written++] = (uint8_t)((v >> 8) & 0xFFu);
            if (emit >= 3u) out[written++] = (uint8_t)(v & 0xFFu);
            qlen = 0;
            pad_count = 0;
        }
    }

    if (qlen != 0) return false;
    *out_len = written;
    return true;
}

static void osc52_dispatch(term_core_t *t)
{
    if (!t || !t->on_osc52 || t->osc_is_dcs || t->osc_overflow) return;
    if (t->osc_hdr_len != 3u || memcmp(t->osc_hdr, "52;", 3u) != 0) return;
    if (!t->osc_buf) return;

    /* Format after "52;": <selector>;<payload> */
    const char *buf = t->osc_buf;
    size_t len = t->osc_len;
    size_t semi = 0u;
    bool found = false;
    for (size_t i = 0u; i < len; ++i) {
        if (buf[i] == ';') {
            semi = i;
            found = true;
            break;
        }
    }
    if (!found) return;

    /* Selector must be empty or consist solely of 'c', 'p', 's'. */
    for (size_t i = 0u; i < semi; ++i) {
        char sc = buf[i];
        if (sc != 'c' && sc != 'p' && sc != 's') return;
    }

    const char *pay = buf + semi + 1u;
    size_t pay_len = len - (semi + 1u);

    /* Trim leading/trailing ASCII whitespace to check for '?' or empty clear. */
    size_t start = 0u;
    while (start < pay_len && is_ascii_ws((uint8_t)pay[start])) start++;
    size_t end = pay_len;
    while (end > start && is_ascii_ws((uint8_t)pay[end - 1u])) end--;

    size_t trimmed_len = end - start;
    if (trimmed_len == 0u) {
        t->on_osc52((const uint8_t *)"", 0u, t->osc_ctx);
        return;
    }
    if (trimmed_len == 1u && pay[start] == '?') {
        /* Silently reject clipboard read queries (prevent exfiltration). */
        return;
    }

    uint8_t *decoded = (uint8_t *)malloc(TERM_OSC52_MAX_DECODED);
    if (!decoded) return;

    size_t out_len = 0u;
    if (base64_decode_strict(pay + start, trimmed_len, decoded,
                             TERM_OSC52_MAX_DECODED, &out_len)) {
        t->on_osc52(decoded, out_len, t->osc_ctx);
    }
    free(decoded);
}

static void clamp_cursor(term_core_t *t)
{
    if (t->row < 0) t->row = 0;
    if (t->rows > 0 && t->row >= t->rows) t->row = t->rows - 1;
    if (t->col < 0) t->col = 0;
    if (t->cols > 0 && t->col >= t->cols) t->col = t->cols - 1;
}

// Flat index into a [rows * cols] buffer.
static inline int cell_idx(const term_core_t *t, int r, int c)
{
    return r * t->cols + c;
}

// True if the core's buffers were allocated and are usable.
static inline bool has_buffers(const term_core_t *t)
{
    return t->main_buf && t->alt_buf && t->dirty;
}

static inline void mark_viewport_dirty(term_core_t *t, int row, int col)
{
    if (!has_buffers(t)) return;
    int vrow = (t->alt_active || t->view_offset <= 0) ? row : (row + t->view_offset);
    if (vrow >= 0 && vrow < t->rows && col >= 0 && col < t->cols) {
        t->dirty[cell_idx(t, vrow, col)] = true;
    }
}

static void blank_cell(term_core_t *t, term_cell_t *buf, int r, int c)
{
    if (r < 0 || r >= t->rows || c < 0 || c >= t->cols) return;
    if (!has_buffers(t)) return;
    int i = cell_idx(t, r, c);
    if (buf[i].glyph != 0 || buf[i].attrs != 0 ||
        buf[i].fg != 0 || buf[i].bg != t->cur_bg) {
        buf[i].glyph = 0;
        buf[i].attrs = 0;
        buf[i].fg = 0;
        buf[i].bg = t->cur_bg;
        mark_viewport_dirty(t, r, c);
    }
}

static void set_glyph(term_core_t *t, int col, int row, uint8_t g)
{
    if (col < 0 || col >= t->cols || row < 0 || row >= t->rows)
        return;
    if (!has_buffers(t)) return;
    term_cell_t *buf = t->alt_active ? t->alt_buf : t->main_buf;
    int i = cell_idx(t, row, col);
    if (buf[i].glyph != g || buf[i].attrs != t->cur_attrs ||
        buf[i].fg != t->cur_fg || buf[i].bg != t->cur_bg) {
        buf[i].glyph = g;
        buf[i].attrs = t->cur_attrs;
        buf[i].fg = t->cur_fg;
        buf[i].bg = t->cur_bg;
        mark_viewport_dirty(t, row, col);
    }
}

static void scroll_active(term_core_t *t)
{
    term_cell_t *buf = t->alt_active ? t->alt_buf : t->main_buf;
    if (has_buffers(t)) {
        size_t row_elems = (size_t)t->cols;
        bool pushed_sb = false;
        if (!t->alt_active && t->sb_buf && t->sb_cap > 0 && t->sb_cols == t->cols) {
            memcpy(t->sb_buf + (size_t)t->sb_head * row_elems,
                   buf,
                   row_elems * sizeof(term_cell_t));
            t->sb_head = (t->sb_head + 1) % t->sb_cap;
            if (t->sb_count < t->sb_cap) {
                t->sb_count++;
            }
            pushed_sb = true;
        }

        // Move rows 1..rows-1 up by one row, then clear the new bottom row.
        memmove(buf, buf + row_elems,
                (size_t)(t->rows - 1) * row_elems * sizeof(term_cell_t));
        for (int c = 0; c < t->cols; c++) {
            term_cell_t *cell = &buf[cell_idx(t, t->rows - 1, c)];
            cell->glyph = 0;
            cell->attrs = 0;
            cell->fg = 0;
            cell->bg = t->cur_bg;
        }

        if (!t->alt_active && t->view_offset > 0) {
            if (pushed_sb && t->view_offset < t->sb_count) {
                t->view_offset++;
            } else {
                term_core_mark_all_dirty(t);
            }
        } else {
            // Shift dirty flags up by one row as well
            memmove(t->dirty, t->dirty + row_elems,
                    (size_t)(t->rows - 1) * row_elems * sizeof(bool));
            // Newly exposed bottom row is blank and must be drawn
            for (int c = 0; c < t->cols; c++)
                t->dirty[cell_idx(t, t->rows - 1, c)] = true;

            t->scroll_lines_pending++;
        }
    }
    t->row = t->rows - 1;
}

void term_core_init(term_core_t *t, int rows, int cols)
{
    term_core_free(t);   // idempotent: release any buffers from a prior init
    memset(t, 0, sizeof(*t));
    t->rows = rows;
    t->cols = cols;
    t->cursor_visible = true;

    size_t n = (size_t)rows * (size_t)cols;
    t->main_buf = malloc(n * sizeof(term_cell_t));
    t->alt_buf  = malloc(n * sizeof(term_cell_t));
    t->dirty    = malloc(n * sizeof(bool));
    if (t->main_buf) memset(t->main_buf, 0, n * sizeof(term_cell_t));
    if (t->alt_buf)  memset(t->alt_buf,  0, n * sizeof(term_cell_t));
    if (t->dirty)    memset(t->dirty,    0, n * sizeof(bool));
}

static int clamp_i(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

int term_core_resize(term_core_t *t, int rows, int cols)
{
    if (!t || rows <= 0 || cols <= 0) return -1;
    if ((size_t)rows > SIZE_MAX / (size_t)cols ||
        (size_t)rows * (size_t)cols > SIZE_MAX / sizeof(term_cell_t)) {
        return -1;
    }
    size_t sb_elems = 0u;
    if (t->sb_cap > 0) {
        if ((size_t)t->sb_cap > SIZE_MAX / (size_t)cols ||
            (size_t)t->sb_cap * (size_t)cols > SIZE_MAX / sizeof(term_cell_t)) {
            return -1;
        }
        sb_elems = (size_t)t->sb_cap * (size_t)cols;
    }

    size_t n = (size_t)rows * (size_t)cols;
    term_cell_t *nm = malloc(n * sizeof(term_cell_t));
    term_cell_t *na = nm ? malloc(n * sizeof(term_cell_t)) : NULL;
    bool *nd = na ? malloc(n * sizeof(bool)) : NULL;
    term_cell_t *nsb = (nd && t->sb_cap > 0) ? malloc(sb_elems * sizeof(term_cell_t)) : NULL;
    if (!nm || !na || !nd || (t->sb_cap > 0 && !nsb)) {
        free(nm); free(na); free(nd); free(nsb);
        return -1;
    }
    memset(nm, 0, n * sizeof(term_cell_t));
    memset(na, 0, n * sizeof(term_cell_t));
    memset(nd, 1, n * sizeof(bool));   // every new cell needs a redraw
    if (nsb) memset(nsb, 0, sb_elems * sizeof(term_cell_t));

    int new_sb_count = 0;
    int new_sb_head = 0;
    int new_row = clamp_i(t->row, 0, rows - 1);

    if (nsb && t->sb_buf && t->sb_cap > 0 && t->sb_count > 0) {
        int sb_cc = t->sb_cols < cols ? t->sb_cols : cols;
        if (sb_cc > 0) {
            for (int i = 0; i < t->sb_count; ++i) {
                int dist = t->sb_count - i;
                int src_idx = (t->sb_head - dist + t->sb_cap) % t->sb_cap;
                memcpy(nsb + (size_t)i * (size_t)cols,
                       t->sb_buf + (size_t)src_idx * (size_t)t->sb_cols,
                       (size_t)sb_cc * sizeof(term_cell_t));
            }
        }
        new_sb_count = t->sb_count;
        new_sb_head = new_sb_count % t->sb_cap;
    }

    if (has_buffers(t)) {
        int cr = t->rows < rows ? t->rows : rows;
        int cc = t->cols < cols ? t->cols : cols;

        /* alt_buf always keeps top-left overlapping rectangle, never touches sb_buf. */
        for (int r = 0; r < cr; r++) {
            memcpy(na + (size_t)r * (size_t)cols,
                   t->alt_buf + (size_t)r * (size_t)t->cols,
                   (size_t)cc * sizeof(term_cell_t));
        }

        if (!t->alt_active && rows < t->rows && t->row >= rows) {
            int push = t->row - (rows - 1);
            if (nsb && t->sb_cap > 0) {
                for (int i = 0; i < push; ++i) {
                    term_cell_t *dst = nsb + (size_t)new_sb_head * (size_t)cols;
                    memset(dst, 0, (size_t)cols * sizeof(term_cell_t));
                    memcpy(dst,
                           t->main_buf + (size_t)i * (size_t)t->cols,
                           (size_t)cc * sizeof(term_cell_t));
                    new_sb_head = (new_sb_head + 1) % t->sb_cap;
                    if (new_sb_count < t->sb_cap) {
                        new_sb_count++;
                    }
                }
            }
            for (int r = 0; r < rows; ++r) {
                memcpy(nm + (size_t)r * (size_t)cols,
                       t->main_buf + (size_t)(push + r) * (size_t)t->cols,
                       (size_t)cc * sizeof(term_cell_t));
            }
            new_row = rows - 1;
        } else if (!t->alt_active && rows > t->rows && nsb && new_sb_count > 0) {
            int pull = rows - t->rows;
            if (pull > new_sb_count) pull = new_sb_count;
            for (int i = 0; i < pull; ++i) {
                int dist = pull - i;
                int src_idx = (new_sb_head - dist + t->sb_cap) % t->sb_cap;
                memcpy(nm + (size_t)i * (size_t)cols,
                       nsb + (size_t)src_idx * (size_t)cols,
                       (size_t)cols * sizeof(term_cell_t));
            }
            for (int r = 0; r < t->rows; ++r) {
                memcpy(nm + (size_t)(pull + r) * (size_t)cols,
                       t->main_buf + (size_t)r * (size_t)t->cols,
                       (size_t)cc * sizeof(term_cell_t));
            }
            new_sb_count -= pull;
            new_sb_head = (new_sb_head - pull + t->sb_cap) % t->sb_cap;
            new_row = clamp_i(t->row + pull, 0, rows - 1);
        } else {
            for (int r = 0; r < cr; r++) {
                memcpy(nm + (size_t)r * (size_t)cols,
                       t->main_buf + (size_t)r * (size_t)t->cols,
                       (size_t)cc * sizeof(term_cell_t));
            }
            new_row = clamp_i(t->row, 0, rows - 1);
        }
    }

    // Commit: nothing below can fail.
    free(t->main_buf); free(t->alt_buf); free(t->dirty); free(t->sb_buf);
    t->main_buf = nm; t->alt_buf = na; t->dirty = nd;
    t->sb_buf = nsb;
    if (t->sb_cap > 0) {
        t->sb_cols = cols;
        t->sb_count = new_sb_count;
        t->sb_head = new_sb_head;
    } else {
        t->sb_cols = 0;
        t->sb_count = 0;
        t->sb_head = 0;
    }
    t->rows = rows; t->cols = cols;
    t->row = new_row;
    t->col = clamp_i(t->col, 0, cols - 1);
    t->saved_row = clamp_i(t->saved_row, 0, rows - 1);
    t->saved_col = clamp_i(t->saved_col, 0, cols - 1);
    t->alt_saved_row = clamp_i(t->alt_saved_row, 0, rows - 1);
    t->alt_saved_col = clamp_i(t->alt_saved_col, 0, cols - 1);
    t->view_offset = clamp_i(t->view_offset, 0, t->sb_count);
    t->scroll_lines_pending = 0;
    return 0;
}

void term_core_free(term_core_t *t)
{
    free(t->main_buf); t->main_buf = NULL;
    free(t->alt_buf);  t->alt_buf  = NULL;
    free(t->dirty);    t->dirty    = NULL;
    free(t->sb_buf);   t->sb_buf   = NULL;
    t->sb_cap = 0;
    t->sb_cols = 0;
    t->sb_head = 0;
    t->sb_count = 0;
    t->view_offset = 0;
    free(t->osc_buf);  t->osc_buf  = NULL;
    t->osc_len = 0u;
    t->osc_cap = 0u;
}

int term_core_set_scrollback_cap(term_core_t *t, int cap)
{
    if (!t || cap < 0 || t->cols <= 0) return -1;
    if (cap == 0) {
        bool was_scrolled = (t->view_offset > 0);
        free(t->sb_buf);
        t->sb_buf = NULL;
        t->sb_cap = 0;
        t->sb_cols = 0;
        t->sb_head = 0;
        t->sb_count = 0;
        t->view_offset = 0;
        if (was_scrolled && !t->alt_active) {
            term_core_mark_all_dirty(t);
        }
        return 0;
    }

    if ((size_t)cap > SIZE_MAX / (size_t)t->cols ||
        (size_t)cap * (size_t)t->cols > SIZE_MAX / sizeof(term_cell_t)) {
        return -1;
    }

    size_t elems = (size_t)cap * (size_t)t->cols;
    term_cell_t *nsb = malloc(elems * sizeof(term_cell_t));
    if (!nsb) return -1;
    memset(nsb, 0, elems * sizeof(term_cell_t));

    int keep = 0;
    if (t->sb_buf && t->sb_cap > 0 && t->sb_count > 0) {
        keep = (t->sb_count < cap) ? t->sb_count : cap;
        int cc = (t->sb_cols < t->cols) ? t->sb_cols : t->cols;
        if (cc > 0) {
            for (int i = 0; i < keep; ++i) {
                int dist = keep - i;
                int src_idx = (t->sb_head - dist + t->sb_cap) % t->sb_cap;
                memcpy(nsb + (size_t)i * (size_t)t->cols,
                       t->sb_buf + (size_t)src_idx * (size_t)t->sb_cols,
                       (size_t)cc * sizeof(term_cell_t));
            }
        }
    }

    free(t->sb_buf);
    t->sb_buf = nsb;
    t->sb_cap = cap;
    t->sb_cols = t->cols;
    t->sb_count = keep;
    t->sb_head = keep % cap;
    if (t->view_offset > keep) {
        t->view_offset = keep;
        if (!t->alt_active) {
            term_core_mark_all_dirty(t);
        }
    }
    return 0;
}

const term_cell_t *term_core_view_row(const term_core_t *t, int vrow)
{
    if (!t || vrow < 0 || vrow >= t->rows || t->cols <= 0) return NULL;
    const term_cell_t *screen = t->alt_active ? t->alt_buf : t->main_buf;
    if (!screen) return NULL;

    if (t->alt_active || t->view_offset <= 0 || !t->sb_buf ||
        t->sb_cap <= 0 || t->sb_count <= 0 || t->sb_cols != t->cols) {
        return screen + (size_t)vrow * (size_t)t->cols;
    }

    int eff = (t->view_offset <= t->sb_count) ? t->view_offset : t->sb_count;
    if (vrow < eff) {
        int dist = eff - vrow;
        int idx = (t->sb_head - dist + t->sb_cap) % t->sb_cap;
        return t->sb_buf + (size_t)idx * (size_t)t->sb_cols;
    }
    int main_row = vrow - eff;
    return t->main_buf + (size_t)main_row * (size_t)t->cols;
}

bool term_core_scroll_view(term_core_t *t, int delta)
{
    if (!t || t->alt_active || t->sb_count <= 0 || delta == 0) return false;
    int next;
    if (delta > 0) {
        if (delta >= t->sb_count - t->view_offset) {
            next = t->sb_count;
        } else {
            next = t->view_offset + delta;
        }
    } else {
        if (delta <= -t->view_offset) {
            next = 0;
        } else {
            next = t->view_offset + delta;
        }
    }
    if (next == t->view_offset) return false;
    t->view_offset = next;
    term_core_mark_all_dirty(t);
    return true;
}

bool term_core_reset_view(term_core_t *t)
{
    if (!t || t->view_offset == 0) return false;
    t->view_offset = 0;
    if (!t->alt_active) {
        term_core_mark_all_dirty(t);
    }
    return true;
}

void term_core_set_osc52_cb(term_core_t *t, term_osc52_cb_t cb, void *ctx)
{
    if (!t) return;
    t->on_osc52 = cb;
    t->osc_ctx = ctx;
}

void term_core_set_scale_cb(term_core_t *t, term_scale_cb_t cb, void *ctx)
{
    if (!t) return;
    t->on_scale = cb;
    t->scale_ctx = ctx;
}

static void osc701_dispatch(term_core_t *t)
{
    if (!t || t->osc_overflow || !t->on_scale || t->osc_len == 0u) {
        return;
    }
    if (t->osc_len >= sizeof(t->osc701_buf)) {
        return;
    }
    t->osc701_buf[t->osc_len] = '\0';
    if (strncmp(t->osc701_buf, "scale=", 6u) != 0) {
        return;
    }
    const char *val = t->osc701_buf + 6u;
    if (strcmp(val, "100") == 0) {
        t->on_scale(TERM_SCALE_REQ_SET, 100u, t->scale_ctx);
    } else if (strcmp(val, "125") == 0) {
        t->on_scale(TERM_SCALE_REQ_SET, 125u, t->scale_ctx);
    } else if (strcmp(val, "150") == 0) {
        t->on_scale(TERM_SCALE_REQ_SET, 150u, t->scale_ctx);
    } else if (strcmp(val, "200") == 0) {
        t->on_scale(TERM_SCALE_REQ_SET, 200u, t->scale_ctx);
    } else if (strcmp(val, "up") == 0) {
        t->on_scale(TERM_SCALE_REQ_UP, 0u, t->scale_ctx);
    } else if (strcmp(val, "down") == 0) {
        t->on_scale(TERM_SCALE_REQ_DOWN, 0u, t->scale_ctx);
    } else if (strcmp(val, "reset") == 0) {
        t->on_scale(TERM_SCALE_REQ_RESET, 100u, t->scale_ctx);
    }
}

term_cell_t *term_core_screen(term_core_t *t)
{
    return t->alt_active ? t->alt_buf : t->main_buf;
}

size_t term_utf8_truncate_len(const char *s, size_t len, size_t max_bytes)
{
    if (!s || max_bytes == 0u) return 0u;
    if (len <= max_bytes) return len;
    size_t i = max_bytes;
    while (i > 0u && ((uint8_t)s[i] & 0xC0u) == 0x80u) {
        i--;
    }
    return i;
}

size_t term_core_extract_selection(const term_core_t *t,
                                   int start_row, int start_col,
                                   int end_row, int end_col,
                                   char *out, size_t max_bytes)
{
    if (!t || !out || max_bytes == 0u || t->rows <= 0 || t->cols <= 0) return 0u;
    if (!(t->alt_active ? t->alt_buf : t->main_buf)) return 0u;

    start_row = clamp_i(start_row, 0, t->rows - 1);
    end_row   = clamp_i(end_row,   0, t->rows - 1);
    start_col = clamp_i(start_col, 0, t->cols - 1);
    end_col   = clamp_i(end_col,   0, t->cols - 1);

    if (start_row > end_row || (start_row == end_row && start_col > end_col)) {
        int tr = start_row; start_row = end_row; end_row = tr;
        int tc = start_col; start_col = end_col; end_col = tc;
    }

    size_t pos = 0u;
    for (int r = start_row; r <= end_row && pos < max_bytes; ++r) {
        const term_cell_t *row_cells = term_core_view_row(t, r);
        if (!row_cells) break;
        int c0 = (r == start_row) ? start_col : 0;
        int c1 = (r == end_row)   ? end_col   : (t->cols - 1);

        int last_nonblank = c0 - 1;
        for (int c = c1; c >= c0; --c) {
            uint8_t g = row_cells[c].glyph;
            if (g != 0u && g != (uint8_t)' ') {
                last_nonblank = c;
                break;
            }
        }

        for (int c = c0; c <= last_nonblank && pos < max_bytes; ++c) {
            uint8_t g = row_cells[c].glyph;
            out[pos++] = (char)(g != 0u ? g : (uint8_t)' ');
        }

        if (r < end_row && pos < max_bytes) {
            out[pos++] = '\n';
        }
    }

    return pos;
}

bool term_core_is_dirty(term_core_t *t, int row, int col)
{
    if (!has_buffers(t)) return false;
    return t->dirty[cell_idx(t, row, col)];
}

void term_core_clear_dirty(term_core_t *t, int row, int col)
{
    if (!has_buffers(t)) return;
    t->dirty[cell_idx(t, row, col)] = false;
}

void term_core_mark_all_dirty(term_core_t *t)
{
    if (!has_buffers(t)) return;
    for (int i = 0; i < t->rows * t->cols; i++)
        t->dirty[i] = true;
    t->scroll_lines_pending = 0;
}

static void clear_line(term_core_t *t, int from, int to)
{
    for (int x = from; x < to; x++)
        blank_cell(t, term_core_screen(t), t->row, x);
}

static void clear_screen(term_core_t *t)
{
    term_cell_t *buf = term_core_screen(t);
    for (int r = 0; r < t->rows; r++)
        for (int c = 0; c < t->cols; c++)
            blank_cell(t, buf, r, c);
    t->scroll_lines_pending = 0;
}

static bool emit_glyph(term_core_t *t, uint8_t g)
{
    set_glyph(t, t->col, t->row, g);
    t->col++;
    if (t->col >= t->cols) { t->col = 0; t->row++; }
    if (t->row >= t->rows) scroll_active(t);
    return true;
}

bool term_core_input(term_core_t *t, uint8_t c)
{
    bool changed = false;

    if (t->csi_state == CS_NORMAL && c == 0x1b) {
        t->utf8_rem = 0;
        t->csi_state = CS_ESC;
        return false;
    }
    if (t->csi_state == CS_ESC_SKIP1) {
        t->csi_state = CS_NORMAL;
        return false;
    }
    if (t->csi_state == CS_OSC) {
        if (c == 0x07) {
            if (t->osc_kind == 1u) {
                osc52_dispatch(t);
            } else if (t->osc_kind == 2u) {
                osc701_dispatch(t);
            }
            t->csi_state = CS_NORMAL;
            return false;
        }
        if (c == 0x1b) {
            t->csi_state = CS_OSC_ESC;
            return false;
        }
        if (c < 0x20u && c != 0x09u && c != 0x0Au && c != 0x0Du) {
            /* Unexpected control byte: abort OSC immediately to avoid swallowing output. */
            t->osc_overflow = true;
            t->osc_len = 0u;
            t->csi_state = CS_NORMAL;
            return false;
        }
        if (!t->osc_is_dcs && !t->osc_overflow) {
            if (t->osc_kind == 0u) {
                if (t->osc_hdr_len < 4u) {
                    t->osc_hdr[t->osc_hdr_len++] = c;
                    if (t->osc_hdr_len == 3u) {
                        if (memcmp(t->osc_hdr, "52;", 3u) == 0) {
                            t->osc_kind = 1u;
                            if (!t->osc_buf) {
                                t->osc_buf = (char *)malloc(TERM_OSC52_BUF_CAP);
                                if (t->osc_buf) {
                                    t->osc_cap = TERM_OSC52_BUF_CAP;
                                } else {
                                    t->osc_overflow = true;
                                }
                            }
                        } else if (memcmp(t->osc_hdr, "701", 3u) != 0) {
                            t->osc_overflow = true;
                        }
                    } else if (t->osc_hdr_len == 4u) {
                        if (memcmp(t->osc_hdr, "701;", 4u) == 0) {
                            t->osc_kind = 2u;
                        } else {
                            t->osc_overflow = true;
                        }
                    }
                } else {
                    t->osc_overflow = true;
                }
            } else if (t->osc_kind == 1u) {
                if (t->osc_buf && t->osc_len < t->osc_cap) {
                    t->osc_buf[t->osc_len++] = (char)c;
                } else {
                    t->osc_overflow = true;
                }
            } else if (t->osc_kind == 2u) {
                if (t->osc_len + 1u < sizeof(t->osc701_buf)) {
                    t->osc701_buf[t->osc_len++] = (char)c;
                } else {
                    t->osc_overflow = true;
                }
            }
        }
        return false;
    }
    if (t->csi_state == CS_OSC_ESC) {
        if (c == '\\') {
            if (t->osc_kind == 1u) {
                osc52_dispatch(t);
            } else if (t->osc_kind == 2u) {
                osc701_dispatch(t);
            }
        }
        t->csi_state = CS_NORMAL;
        return false;
    }
    if (t->csi_state == CS_ESC) {
        if (c == '[') {
            t->csi_state = CS_CSI;
            t->csi_param = 0;
            t->csi_qmark = false;
            t->csi_nparams = 0;
            t->csi_has_digit = false;
            t->csi_prefix = 0;
            memset(t->csi_params, 0, sizeof(t->csi_params));
            return false;
        }
        if (c == ']' || c == 'P') {
            t->csi_state = CS_OSC;
            t->osc_len = 0u;
            t->osc_overflow = false;
            t->osc_hdr_len = 0u;
            t->osc_kind = 0u;
            t->osc_is_dcs = (c == 'P');
            return false;
        }
        if (c == '(' || c == ')' || c == '*' || c == '+') {
            t->csi_state = CS_ESC_SKIP1;
            return false;
        }
        if (c == '7') { // DECSC: Save Cursor
            t->saved_row = t->row;
            t->saved_col = t->col;
            t->csi_state = CS_NORMAL;
            return false;
        }
        if (c == '8') { // DECRC: Restore Cursor
            t->row = t->saved_row;
            t->col = t->saved_col;
            clamp_cursor(t);
            t->csi_state = CS_NORMAL;
            return true;
        }
        if (c == 'M') { // RI: Reverse Index
            if (t->row > 0) t->row--;
            t->csi_state = CS_NORMAL;
            return true;
        }
        t->csi_state = CS_NORMAL;
        return false;
    }
    if (t->csi_state == CS_CSI) {
        if (c == '?') { t->csi_qmark = true; return false; }
        if (c == '>' || c == '<' || c == '=') { t->csi_prefix = c; return false; }
        if (c >= '0' && c <= '9') {
            if (t->csi_param < 100000)
                t->csi_param = t->csi_param * 10 + (c - '0');
            t->csi_has_digit = true;
            return false;
        }
        if (c == ';' || c == ':') {
            if (t->csi_nparams < 16)
                t->csi_params[t->csi_nparams++] = t->csi_param;
            t->csi_param = 0;
            t->csi_has_digit = false;
            return false;
        }
        /* Intermediate bytes (0x20..0x2f, e.g. space in DECSCUSR "\e[2 q") */
        if (c >= 0x20 && c <= 0x2f) {
            return false;
        }
        /* Finalize parameter list */
        if ((t->csi_has_digit || t->csi_nparams > 0) && t->csi_nparams < 16) {
            t->csi_params[t->csi_nparams++] = t->csi_param;
        }
        int p0 = (t->csi_nparams >= 1 && t->csi_params[0] > 0) ? t->csi_params[0] : 1;
        int p1 = (t->csi_nparams >= 2 && t->csi_params[1] > 0) ? t->csi_params[1] : 1;
        int raw0 = (t->csi_nparams >= 1) ? t->csi_params[0] : t->csi_param;

        switch (c) {
        case 'A': t->row -= p0; clamp_cursor(t); changed = true; break;
        case 'B': t->row += p0; clamp_cursor(t); changed = true; break;
        case 'C': t->col += p0; clamp_cursor(t); changed = true; break;
        case 'D': t->col -= p0; clamp_cursor(t); changed = true; break;
        case 'E': t->row += p0; t->col = 0; clamp_cursor(t); changed = true; break;
        case 'F': t->row -= p0; t->col = 0; clamp_cursor(t); changed = true; break;
        case 'G':
        case '`': t->col = p0 - 1; clamp_cursor(t); changed = true; break;
        case 'd': t->row = p0 - 1; clamp_cursor(t); changed = true; break;
        case 'H':
        case 'f':
            t->row = p0 - 1;
            t->col = p1 - 1;
            clamp_cursor(t);
            changed = true;
            break;
        case 's': // ANSI.SYS: Save Cursor (only bare \e[s, not \e[?1036;1039s XTSAVE)
            if (!t->csi_qmark && t->csi_prefix == 0 && t->csi_nparams == 0) {
                t->saved_row = t->row;
                t->saved_col = t->col;
            }
            break;
        case 'u': // ANSI.SYS: Restore Cursor (only bare \e[u, not \e[<u kitty)
            if (!t->csi_qmark && t->csi_prefix == 0 && t->csi_nparams == 0) {
                t->row = t->saved_row;
                t->col = t->saved_col;
                clamp_cursor(t);
                changed = true;
            }
            break;
        case 'K':
            if (raw0 == 0)      clear_line(t, t->col, t->cols);
            else if (raw0 == 1) clear_line(t, 0, t->col + 1);
            else                clear_line(t, 0, t->cols);
            changed = true;
            break;
        case 'X': {
            int end = t->col + p0;
            if (end > t->cols) end = t->cols;
            clear_line(t, t->col, end);
            changed = true;
            break;
        }
        case 'J':
            if (raw0 == 0) {
                term_cell_t *buf = term_core_screen(t);
                clear_line(t, t->col, t->cols);
                for (int r = t->row + 1; r < t->rows; r++) {
                    for (int x = 0; x < t->cols; x++)
                        blank_cell(t, buf, r, x);
                }
                if (t->row == 0 && t->col == 0)
                    t->scroll_lines_pending = 0;
                changed = true;
            } else if (raw0 == 1) {
                term_cell_t *buf = term_core_screen(t);
                for (int r = 0; r < t->row; r++) {
                    for (int x = 0; x < t->cols; x++)
                        blank_cell(t, buf, r, x);
                }
                clear_line(t, 0, t->col + 1);
                changed = true;
            } else if (raw0 == 2 || raw0 == 3) {
                clear_screen(t);
                if (raw0 == 3 && !t->alt_active) {
                    t->sb_head = 0;
                    t->sb_count = 0;
                    t->view_offset = 0;
                    term_core_mark_all_dirty(t);
                }
                t->row = 0; t->col = 0;
                changed = true;
            }
            break;
        case 'h':
            if (t->csi_qmark && raw0 == 25) t->cursor_visible = true;
            if (t->csi_qmark && raw0 == 1049) {
                t->alt_saved_row = t->row;
                t->alt_saved_col = t->col;
                t->alt_active = true;
                clear_screen(t);            // alt starts blank
                term_core_mark_all_dirty(t); // full redraw of alt buffer
                t->row = 0; t->col = 0;
                changed = true;
            }
            break;
        case 'l':
            if (t->csi_qmark && raw0 == 25) t->cursor_visible = false;
            if (t->csi_qmark && raw0 == 1049) {
                t->alt_active = false;      // back to main buffer
                t->view_offset = 0;
                term_core_mark_all_dirty(t); // full redraw of main
                t->row = t->alt_saved_row;
                t->col = t->alt_saved_col;
                clamp_cursor(t);
                changed = true;
            }
            break;
        case 'm':
            if (t->csi_prefix == 0 && !t->csi_qmark)
                apply_sgr(t);
            break;
        default:
            /* Consume unsupported CSI sequences (r DECSTBM, etc.) */
            break;
        }
        t->csi_state = CS_NORMAL;
        return changed;
    }

    // UTF-8 multi-byte decoding
    if ((c & 0x80) != 0) {
        if (t->utf8_rem > 0) {
            if ((c & 0xc0) == 0x80) {
                t->utf8_cp = (t->utf8_cp << 6) | (c & 0x3f);
                t->utf8_rem--;
                if (t->utf8_rem > 0)
                    return false;
                return emit_glyph(t, map_unicode_to_glyph(t->utf8_cp));
            }
            /* Invalid continuation: emit a sanitized space for the abandoned
             * sequence, then process this byte as a fresh lead/invalid byte. */
            emit_glyph(t, ' ');
            t->utf8_rem = 0;
        }
        if ((c & 0xe0) == 0xc0) {
            t->utf8_cp = c & 0x1f;
            t->utf8_rem = 1;
            return false;
        }
        if ((c & 0xf0) == 0xe0) {
            t->utf8_cp = c & 0x0f;
            t->utf8_rem = 2;
            return false;
        }
        if ((c & 0xf8) == 0xf0) {
            t->utf8_cp = c & 0x07;
            t->utf8_rem = 3;
            return false;
        }
        /* Stray continuation or invalid lead byte: sanitize to space and
         * advance the cursor instead of swallowing the byte. */
        return emit_glyph(t, ' ');
    }
    t->utf8_rem = 0;


    // Normal character
    switch (c) {
    case '\n': t->col = 0; t->row++; changed = true; break;
    case '\r': t->col = 0; break;
    case '\b': case 0x7f: if (t->col > 0) t->col--; break;
    case '\t': t->col = (t->col + 8) & ~7; break;
    default:
        if ((unsigned char)c >= ' ') {
            return emit_glyph(t, c);
        }
        break;
    }

    if (t->col >= t->cols) { t->col = 0; t->row++; }
    if (t->row >= t->rows) scroll_active(t);
    return changed;
}
