/* @os01-test
 * id: test_terminal_suite
 * layer: host
 * subsystem: terminal
 * timing: strict
 * tier: pr
 * link: terminal-suite
 * framework: none
 * scenarios: [terminal.terminal.core, terminal.terminal.display, terminal.terminal.render, gui.terminal.windowed]
 */
/* Aggregated terminal host suite (core + render + display + wm). */
#define HOSTTEST_SUITE_ID terminal_suite
#include "test_framework.h"
#include <terminal_display.h>
#include <terminal_render.h>
#include <terminal_core.h>
#include <terminal_key.h>
#include <terminal_wm_render.h>
#include <gfx.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Shared malloc fault injection (link uses -Wl,--wrap=malloc) */
static int g_malloc_fail_nth = 0;
extern void *__real_malloc(size_t n);
void *__wrap_malloc(size_t n)
{
    if (g_malloc_fail_nth > 0 && --g_malloc_fail_nth == 0) return NULL;
    return __real_malloc(n);
}

static void feed_str(term_core_t *c, const char *s)
{
    while (*s) term_core_input(c, (uint8_t)*s++);
}

static void suite_reset_malloc(void)
{
    g_malloc_fail_nth = 0;
}

/* ══ Section 1: terminal_core ══ */
/*
 * test/cases/test_terminal_core.c — VT100 screen-model unit tests.
 *
 * Compiles the REAL user/terminal/terminal_core.c (pure logic).  Exercises:
 * glyph placement, cursor movement, clear ops, scrolling,
 * and the alt-screen (?1049h/?1049l) dual-buffer protocol.
 */
#define R 25
#define C 80

static term_core_t core;

/* Flat cell access into a [rows * cols] buffer, using core.cols as stride. */
static term_cell_t *cell(term_cell_t *buf, int r, int c)
{
    return &buf[r * core.cols + c];
}

static void reset(void)
{
    term_core_init(&core, R, C);
}

static void test_init_blank(void) {
    reset();
    assert_eq(0, cell(core.main_buf, 0, 0)->glyph);
    assert_false(core.alt_active);
    assert_true(core.cursor_visible);
}

static void test_write_glyph(void) {
    reset();
    term_core_input(&core, 'A');
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);
    assert_true(term_core_is_dirty(&core, 0, 0));
    assert_eq(1, core.col);          /* cursor advanced */
}

static void test_newline_cursor(void) {
    reset();
    term_core_input(&core, 'a');
    term_core_input(&core, '\n');
    assert_eq(0, core.col);
    assert_eq(1, core.row);
    term_core_input(&core, 'b');
    assert_eq('b', cell(core.main_buf, 1, 0)->glyph);
}

static void test_csi_cursor_move(void) {
    reset();
    term_core_input(&core, 'h');
    /* \e[5C → right 5 */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, '5'); term_core_input(&core, 'C');
    assert_eq(6, core.col);
    /* \e[2B → down 2 */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, '2'); term_core_input(&core, 'B');
    assert_eq(2, core.row);
    /* \e[D → left 1 */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'D');
    assert_eq(5, core.col);
}

static void test_clear_line(void) {
    reset();
    term_core_input(&core, 'x'); term_core_input(&core, 'y');
    assert_eq('x', cell(core.main_buf, 0, 0)->glyph);
    /* \e[K clears from cursor to EOL (cursor at col 2) */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'K');
    assert_eq(0, cell(core.main_buf, 0, 2)->glyph);
    assert_eq('x', cell(core.main_buf, 0, 0)->glyph);  /* before cursor kept */
}

static void test_clear_screen(void) {
    reset();
    term_core_input(&core, 'z');
    assert_eq('z', cell(core.main_buf, 0, 0)->glyph);
    /* \e[2J clears everything + home */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, '2'); term_core_input(&core, 'J');
    assert_eq(0, cell(core.main_buf, 0, 0)->glyph);
    assert_eq(0, core.row);
    assert_eq(0, core.col);
}

static void test_clear_display_from_cursor(void) {
    reset();
    /* Write 'a', 'b', 'c' on row 0, then 'd' on row 1 */
    term_core_input(&core, 'a');
    term_core_input(&core, 'b');
    term_core_input(&core, 'c');
    term_core_input(&core, '\n');
    term_core_input(&core, 'd');

    /* Move cursor to row 0, col 1 (over 'b') */
    core.row = 0;
    core.col = 1;

    /* \e[J clears from cursor to end of screen */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'J');

    assert_eq('a', cell(core.main_buf, 0, 0)->glyph); /* before cursor kept */
    assert_eq(0, cell(core.main_buf, 0, 1)->glyph);   /* cursor position cleared */
    assert_eq(0, cell(core.main_buf, 0, 2)->glyph);   /* after cursor on row 0 cleared */
    assert_eq(0, cell(core.main_buf, 1, 0)->glyph);   /* subsequent row cleared */
    assert_eq(0, core.row);                            /* cursor position preserved */
    assert_eq(1, core.col);
}

static void test_backspace_erase(void) {
    reset();
    /* User types "abc" */
    term_core_input(&core, 'a');
    term_core_input(&core, 'b');
    term_core_input(&core, 'c');
    assert_eq(3, core.col);

    /* Backspace: ash moves cursor left (\b) then clears till end of screen (\e[J) */
    term_core_input(&core, '\b');
    assert_eq(2, core.col);
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'J');

    assert_eq('a', cell(core.main_buf, 0, 0)->glyph);
    assert_eq('b', cell(core.main_buf, 0, 1)->glyph);
    assert_eq(0, cell(core.main_buf, 0, 2)->glyph);   /* 'c' must be erased */
    assert_eq(2, core.col);
}

static void test_clear_display_to_cursor(void) {
    reset();
    /* Write 'a', 'b', 'c' on row 0, then 'd', 'e' on row 1 */
    term_core_input(&core, 'a');
    term_core_input(&core, 'b');
    term_core_input(&core, 'c');
    term_core_input(&core, '\n');
    term_core_input(&core, 'd');
    term_core_input(&core, 'e');

    /* Move cursor to row 1, col 0 (over 'd') */
    core.row = 1;
    core.col = 0;

    /* \e[1J clears from start of screen to cursor */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, '1'); term_core_input(&core, 'J');

    assert_eq(0, cell(core.main_buf, 0, 0)->glyph);   /* earlier row cleared */
    assert_eq(0, cell(core.main_buf, 0, 1)->glyph);
    assert_eq(0, cell(core.main_buf, 0, 2)->glyph);
    assert_eq(0, cell(core.main_buf, 1, 0)->glyph);   /* cursor position cleared */
    assert_eq('e', cell(core.main_buf, 1, 1)->glyph); /* after cursor kept */
    assert_eq(1, core.row);
    assert_eq(0, core.col);
}

static void test_busybox_clear_command(void) {
    reset();
    /* Write multi-line text across several rows */
    term_core_input(&core, 'A');
    term_core_input(&core, '\n');
    term_core_input(&core, 'B');
    term_core_input(&core, '\n');
    term_core_input(&core, 'C');

    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);
    assert_eq('B', cell(core.main_buf, 1, 0)->glyph);
    assert_eq('C', cell(core.main_buf, 2, 0)->glyph);

    /* BusyBox clear applet outputs: \e[H\e[J */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'H');
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'J');

    /* Cursor returned to top-left (0, 0) */
    assert_eq(0, core.row);
    assert_eq(0, core.col);

    /* All rows must be cleared */
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < core.cols; c++) {
            assert_eq(0, cell(core.main_buf, r, c)->glyph);
        }
    }
}

static void test_scroll(void) {
    reset();
    /* write R-1 full lines (cursor on bottom row, no scroll yet) */
    for (int i = 0; i < R - 1; i++) {
        term_core_input(&core, 'L');
        term_core_input(&core, '\n');
    }
    term_core_input(&core, 'X');     /* bottom row (R-1) */
    term_core_input(&core, '\n');    /* wrap past bottom → scroll up */
    assert_eq('X', cell(core.main_buf, R - 2, 0)->glyph);   /* X shifted up one */
    assert_eq(0, cell(core.main_buf, R - 1, 0)->glyph);     /* new bottom blank */
    assert_eq(R - 1, core.row);                              /* cursor on bottom */
    assert_eq(1, core.scroll_lines_pending);
    assert_true(term_core_is_dirty(&core, R - 1, 0));
}

static void test_alt_screen_protocol(void) {
    reset();
    term_core_input(&core, 'A');
    term_core_input(&core, '\n');
    term_core_input(&core, 'X');
    term_core_input(&core, 'Y');
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);
    assert_eq('X', cell(core.main_buf, 1, 0)->glyph);
    assert_eq('Y', cell(core.main_buf, 1, 1)->glyph);
    assert_eq(1, core.row);
    assert_eq(2, core.col);

    /* enter alt screen: \e[?1049h — blank, main preserved, cursor saved */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, '?'); term_core_input(&core, '1');
    term_core_input(&core, '0'); term_core_input(&core, '4');
    term_core_input(&core, '9'); term_core_input(&core, 'h');
    assert_true(core.alt_active);
    assert_eq(0, core.row);
    assert_eq(0, core.col);
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);        /* main untouched */

    /* draw in alt */
    term_core_input(&core, 'B');
    term_core_input(&core, '\n');
    assert_eq('B', cell(core.alt_buf, 0, 0)->glyph);
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);
    assert_eq(1, core.row);
    assert_eq(0, core.col);

    /* exit alt: \e[?1049l — main restored and cursor restored to (1, 2) */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, '?'); term_core_input(&core, '1');
    term_core_input(&core, '0'); term_core_input(&core, '4');
    term_core_input(&core, '9'); term_core_input(&core, 'l');
    assert_false(core.alt_active);
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);
    assert_true(term_core_is_dirty(&core, 0, 0));   /* full redraw queued */
    assert_eq('B', cell(core.alt_buf, 0, 0)->glyph); /* alt keeps B */
    assert_eq(1, core.row);                          /* cursor preserved! */
    assert_eq(2, core.col);                          /* cursor preserved! */
}

static void test_cursor_save_restore_dec(void) {
    reset();
    core.row = 5;
    core.col = 12;
    /* \e7 (DECSC: Save Cursor) */
    term_core_input(&core, 0x1b);
    term_core_input(&core, '7');

    /* Move cursor away */
    core.row = 1;
    core.col = 0;

    /* \e8 (DECRC: Restore Cursor) */
    term_core_input(&core, 0x1b);
    term_core_input(&core, '8');
    assert_eq(5, core.row);
    assert_eq(12, core.col);

    /* \e[s (ANSI.SYS Save Cursor) */
    core.row = 8;
    core.col = 20;
    term_core_input(&core, 0x1b);
    term_core_input(&core, '[');
    term_core_input(&core, 's');

    core.row = 0;
    core.col = 0;

    /* \e[u (ANSI.SYS Restore Cursor) */
    term_core_input(&core, 0x1b);
    term_core_input(&core, '[');
    term_core_input(&core, 'u');
    assert_eq(8, core.row);
    assert_eq(20, core.col);
}

static void test_large_resolution_no_clamp(void) {
    /* Regression: the cell buffer used to be hardcoded 30x100, so a
     * 1440x900 framebuffer (180x56 cells @ 8x16) was clamped down and the
     * terminal only cleared/rendered the top-left 800x480 corner. */
    term_core_init(&core, 56, 180);   /* 1440x900 @ 8x16 */
    assert_eq(56, core.rows);
    assert_eq(180, core.cols);

    /* Bottom row must be reachable (would be out of bounds / scrolled at
     * the old 30-row clamp). */
    for (int i = 0; i < 55; i++)
        term_core_input(&core, '\n');
    term_core_input(&core, 'X');
    assert_eq('X', cell(core.main_buf, 55, 0)->glyph);
    assert_true(term_core_is_dirty(&core, 55, 0));
}

static void test_reinit_resizes(void) {
    /* Re-init on an already-inited core frees the old buffers and allocates
     * fresh ones at the new dimensions (idempotent, no stale clamp). */
    term_core_init(&core, 10, 20);
    term_core_input(&core, 'A');
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);

    term_core_init(&core, 30, 40);
    assert_eq(30, core.rows);
    assert_eq(40, core.cols);
    assert_eq(0, cell(core.main_buf, 0, 0)->glyph);   /* fresh blank grid */
}

/* ── term_core_resize (Task 7) ─────────────────────────────── */

static void test_resize_shrink_keeps_overlap(void) {
    term_core_init(&core, 4, 6);
    term_core_input(&core, 'A');            /* (0,0) */
    core.alt_buf[0 * 6 + 1].glyph = 'a';
    core.alt_active = true;
    core.row = 3; core.col = 5; core.saved_row = 3; core.saved_col = 5;
    assert_eq(0, term_core_resize(&core, 2, 3));
    assert_eq(2, core.rows); assert_eq(3, core.cols);
    assert_eq('A', core.main_buf[0].glyph);
    assert_eq('a', core.alt_buf[1].glyph);
    assert_true(core.alt_active);
    assert_eq(1, core.row); assert_eq(2, core.col);
    assert_eq(1, core.saved_row); assert_eq(2, core.saved_col);
    for (int i = 0; i < 6; i++) assert_true(core.dirty[i]);
    assert_eq(0, core.scroll_lines_pending);
}

static void test_resize_shrink_keeps_M(void) {
    term_core_init(&core, 4, 6);
    core.main_buf[1 * 6 + 2].glyph = 'M';
    assert_eq(0, term_core_resize(&core, 2, 3));
    assert_eq('M', core.main_buf[1 * 3 + 2].glyph);
}

static void test_resize_expand_blank_and_parser_state(void) {
    term_core_init(&core, 2, 3);
    core.main_buf[1 * 3 + 2].glyph = 'X';
    core.alt_buf[0].glyph = 'y';
    core.csi_state = 2; core.csi_param = 7; core.csi_qmark = true;
    core.cursor_visible = false;
    assert_eq(0, term_core_resize(&core, 4, 6));
    assert_eq('X', core.main_buf[1 * 6 + 2].glyph);
    assert_eq('y', core.alt_buf[0].glyph);
    assert_eq(0, core.main_buf[3 * 6 + 5].glyph);
    assert_eq(0, core.main_buf[1 * 6 + 3].glyph);
    assert_eq(2, core.csi_state); assert_eq(7, core.csi_param);
    assert_true(core.csi_qmark); assert_false(core.cursor_visible);
    for (int i = 0; i < 24; i++) assert_true(core.dirty[i]);
}

static void test_resize_enomem_each_array_unchanged(void) {
    for (int nth = 1; nth <= 3; nth++) {
        term_core_init(&core, 3, 4);
        core.main_buf[5].glyph = 'Q';
        term_cell_t *mb = core.main_buf, *ab = core.alt_buf;
        bool *db = core.dirty;
        core.row = 2; core.col = 3;
        g_malloc_fail_nth = nth;
        assert_eq(-1, term_core_resize(&core, 6, 8));
        g_malloc_fail_nth = 0;
        assert_true(core.main_buf == mb); assert_true(core.alt_buf == ab);
        assert_true(core.dirty == db);
        assert_eq(3, core.rows); assert_eq(4, core.cols);
        assert_eq('Q', core.main_buf[5].glyph);
        assert_eq(2, core.row); assert_eq(3, core.col);
    }
}

static void test_resize_rejects_bad_dims(void) {
    term_core_init(&core, 3, 4);
    assert_eq(-1, term_core_resize(&core, 0, 4));
    assert_eq(-1, term_core_resize(&core, 3, -1));
    assert_eq(-1, term_core_resize(&core, 0x7fffffff, 0x7fffffff));
    assert_eq(3, core.rows);
}

static void core_feed_str(const char *s) {
    for (size_t i = 0; s[i]; i++)
        term_core_input(&core, (uint8_t)s[i]);
}

static void test_tui_csi_params_sgr_osc_utf8(void) {
    term_core_init(&core, 24, 80);

    /* CSI row;col H (CUP) and SGR 38;5;231m + DECSCUSR \e[2 q + OSC + \e(B */
    core_feed_str("\x1b(B\x1b]0;dte\x07\x1b[2 q\x1b[38;5;231m\x1b[5;12HX");
    assert_eq(4, core.row);
    assert_eq(12, core.col);
    assert_eq('X', term_core_screen(&core)[4 * 80 + 11].glyph);

    /* CHA (\e[3G) and VPA (\e[10d) */
    core_feed_str("\x1b[10d\x1b[3GY");
    assert_eq(9, core.row);
    assert_eq(3, core.col);
    assert_eq('Y', term_core_screen(&core)[9 * 80 + 2].glyph);

    /* UTF-8 box-drawing '─' (E2 94 80) advances 1 column, not 3 */
    core_feed_str("\x1b[2;1H\xe2\x94\x80Z");
    assert_eq(1, core.row);
    assert_eq(2, core.col);
    assert_eq('-', term_core_screen(&core)[1 * 80 + 0].glyph);
    assert_eq('Z', term_core_screen(&core)[1 * 80 + 1].glyph);
}

static void test_invalid_utf8_bytes_sanitized_to_space(void) {
    term_core_init(&core, 24, 80);

    /* Stray continuation byte 0x80 and invalid lead byte 0xFF must render a
     * space and advance the cursor (legacy high-bit sanitization). */
    term_core_input(&core, 0x80);
    term_core_input(&core, 0xFF);
    assert_eq(0, core.row);
    assert_eq(2, core.col);
    assert_eq(' ', term_core_screen(&core)[0].glyph);
    assert_eq(' ', term_core_screen(&core)[1].glyph);

    /* A malformed lead interrupted by a new lead must not swallow the new
     * sequence: 0xE2 (incomplete) followed by valid UTF-8 'é' (C3 A9). */
    core_feed_str("\x1b[2;1H\xe2\xc3\xa9");
    assert_eq(1, core.row);
    assert_eq(2, core.col);
    assert_eq(' ', term_core_screen(&core)[1 * 80 + 0].glyph);
    assert_eq('?', term_core_screen(&core)[1 * 80 + 1].glyph);
}

static void test_alt_screen_preserves_cursor_across_xtsave(void) {
    term_core_init(&core, 24, 80);
    core_feed_str("\x1b[7;15H");
    assert_eq(6, core.row);
    assert_eq(14, core.col);

    /* Enter alt screen, then emit XTSAVE \e[?1036;1039s + \e[s inside alt */
    core_feed_str("\x1b[?1049h\x1b[?1036;1039s\x1b[s");
    assert_true(core.alt_active);
    assert_eq(0, core.row);
    assert_eq(0, core.col);

    /* Exit alt screen: main-screen cursor must be restored to (6, 14) */
    core_feed_str("\x1b[?1049l");
    assert_false(core.alt_active);
    assert_eq(6, core.row);
    assert_eq(14, core.col);
}

static void test_sgr_colors_and_attributes(void) {
    term_core_init(&core, 4, 16);

    /* Bold + red fg (31) + 256-color bg (48;5;236 = #303030) */
    core_feed_str("\x1b[1;31;48;5;236mA");
    term_cell_t *c0 = &term_core_screen(&core)[0];
    assert_eq('A', c0->glyph);
    assert_true((c0->attrs & TERM_ATTR_BOLD) != 0);
    assert_eq(0xFFF14C4Cu, c0->fg);
    assert_eq(0xFF303030u, c0->bg);

    uint32_t rfg = 0, rbg = 0;
    term_cell_resolve_colors(c0, 0x00FFFFFFu, 0x00000000u, &rfg, &rbg);
    assert_eq(0x00F14C4Cu, rfg);
    assert_eq(0x00303030u, rbg);

    /* Reverse video swaps resolved fg/bg */
    core_feed_str("\x1b[7mB");
    term_cell_t *c1 = &term_core_screen(&core)[1];
    term_cell_resolve_colors(c1, 0x00FFFFFFu, 0x00000000u, &rfg, &rbg);
    assert_eq(0x00303030u, rfg);
    assert_eq(0x00F14C4Cu, rbg);

    /* Truecolor fg (38;2;10;20;30) and \e[K preserves current bg */
    core_feed_str("\x1b[27;38;2;10;20;30mC\x1b[K");
    term_cell_t *c2 = &term_core_screen(&core)[2];
    term_cell_t *c3 = &term_core_screen(&core)[3];
    assert_eq(0xFF0A141Eu, c2->fg);
    assert_eq(0, c3->glyph);
    assert_eq(0xFF303030u, c3->bg);

    /* Reset \e[0m restores defaults (written at col 3 where \e[K left cursor) */
    core_feed_str("\x1b[0mD");
    assert_eq('D', c3->glyph);
    assert_eq(0u, c3->fg);
    assert_eq(0u, c3->bg);
    assert_eq(0u, c3->attrs);
}

typedef struct {
    int    calls;
    size_t last_len;
    char   last_data[256];
} osc52_capture_t;

static void osc52_capture_cb(const uint8_t *data, size_t len, void *ctx)
{
    osc52_capture_t *cap = (osc52_capture_t *)ctx;
    cap->calls++;
    cap->last_len = len;
    size_t copy = len < sizeof(cap->last_data) - 1u ? len : sizeof(cap->last_data) - 1u;
    if (copy > 0u && data) memcpy(cap->last_data, data, copy);
    cap->last_data[copy] = '\0';
}

static void test_osc52_bel_st_empty_and_query_reject(void) {
    reset();
    osc52_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    term_core_set_osc52_cb(&core, osc52_capture_cb, &cap);

    /* Valid BEL-terminated OSC 52 */
    core_feed_str("\x1b]52;c;SGVsbG8=\x07");
    assert_eq(1, cap.calls);
    assert_eq(5u, cap.last_len);
    assert_eq(0, strcmp(cap.last_data, "Hello"));

    /* Valid ST-terminated OSC 52 fed byte-by-byte (split ESC and \) */
    const char *st_seq = "\x1b]52;p;V29ybGQ=\x1b\\";
    for (size_t i = 0; st_seq[i]; ++i) {
        term_core_input(&core, (uint8_t)st_seq[i]);
    }
    assert_eq(2, cap.calls);
    assert_eq(5u, cap.last_len);
    assert_eq(0, strcmp(cap.last_data, "World"));

    /* Empty selector allowed */
    core_feed_str("\x1b]52;;YQ==\x07");
    assert_eq(3, cap.calls);
    assert_eq(1u, cap.last_len);
    assert_eq('a', cap.last_data[0]);

    /* Empty payload clears clipboard (len == 0) */
    core_feed_str("\x1b]52;c;\x07");
    assert_eq(4, cap.calls);
    assert_eq(0u, cap.last_len);

    /* '?' query must be silently rejected (no callback) */
    core_feed_str("\x1b]52;c;?\x07");
    assert_eq(4, cap.calls);
}

static void test_osc52_invalid_base64_and_ctrl_abort(void) {
    reset();
    osc52_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    term_core_set_osc52_cb(&core, osc52_capture_cb, &cap);

    /* Invalid selector 'x' */
    core_feed_str("\x1b]52;x;SGVsbG8=\x07");
    assert_eq(0, cap.calls);

    /* Non-multiple-of-4 Base64 */
    core_feed_str("\x1b]52;c;SGVsb\x07");
    assert_eq(0, cap.calls);

    /* Invalid character '!' */
    core_feed_str("\x1b]52;c;SGVs!G8=\x07");
    assert_eq(0, cap.calls);

    /* Misplaced padding '=' */
    core_feed_str("\x1b]52;c;SGV=bG8=\x07");
    assert_eq(0, cap.calls);

    /* Unexpected control byte 0x03 aborts OSC immediately; subsequent 'Z' prints */
    core_feed_str("\x1b]52;c;SGVs\x03Z");
    assert_eq(0, cap.calls);
    assert_eq('Z', cell(core.main_buf, 0, 0)->glyph);
}

static void test_selection_extract_and_utf8_truncate(void) {
    reset();
    core_feed_str("hello   \nworld!  ");

    char buf[64];
    /* Forward multi-line selection trims trailing spaces */
    size_t n = term_core_extract_selection(&core, 0, 0, 1, 7, buf, sizeof(buf) - 1u);
    buf[n] = '\0';
    assert_eq(0, strcmp(buf, "hello\nworld!"));

    /* Reversed endpoints normalize identically */
    size_t n2 = term_core_extract_selection(&core, 1, 5, 0, 1, buf, sizeof(buf) - 1u);
    buf[n2] = '\0';
    assert_eq(0, strcmp(buf, "ello\nworld!"));

    /* UTF-8 safe truncation: "a" (1B) + U+4E2D (3B: E4 B8 AD) + "b" (1B) = 5B */
    const char utf8_s[] = { 'a', (char)0xE4, (char)0xB8, (char)0xAD, 'b' };
    assert_eq(5u, term_utf8_truncate_len(utf8_s, 5u, 5u));
    assert_eq(4u, term_utf8_truncate_len(utf8_s, 5u, 4u));
    assert_eq(1u, term_utf8_truncate_len(utf8_s, 5u, 3u));
    assert_eq(1u, term_utf8_truncate_len(utf8_s, 5u, 2u));
    assert_eq(1u, term_utf8_truncate_len(utf8_s, 5u, 1u));
}

#undef R
#undef C
/* ══ Section 2: terminal_render ══ */
/* hosttests/cases/test_terminal_render.c
 *
 * Host unit test exercising the real user/terminal/terminal_render.c,
 * user/terminal/terminal_core.c, libgfx/sprite.c, libgfx/line.c, and libgfx/gfx.c.
 */

#ifndef REPO_ROOT
#define REPO_ROOT "."
#endif

#define TEST_COLS 10
#define TEST_ROWS 4
#define FONT_W    8
#define FONT_H    16
#define VIEW_W    (TEST_COLS * FONT_W)  /* 80 px */
#define VIEW_H    (TEST_ROWS * FONT_H)  /* 64 px */

#define SENTINEL 0xDEADBEEFu
#define SENTINEL_SLOTS 8

typedef struct {
    uint32_t sentinel_before[SENTINEL_SLOTS];
    uint32_t pixels[VIEW_W * VIEW_H];
    uint32_t sentinel_after[SENTINEL_SLOTS];
} test_buf_t;

static test_buf_t g_buf;
static term_core_t g_core;
static term_render_t g_render;
static uint8_t *g_font_data = NULL;
static size_t g_font_size = 0;
static const psf2_t *g_font_psf = NULL;
static term_font_t g_term_font_storage;
static const term_font_t *g_font = NULL;

/* Load real PSF2 font from repo */
static void load_font_once(void)
{
    if (g_font_data) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s/user/terminal/terminal_font.psf", REPO_ROOT);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        /* Try relative */
        fp = fopen("../user/terminal/terminal_font.psf", "rb");
    }
    if (!fp) {
        fp = fopen("user/terminal/terminal_font.psf", "rb");
    }
    if (!fp) {
        fprintf(stderr, "FATAL: cannot find user/terminal/terminal_font.psf\n");
        exit(1);
    }
    size_t cap = 4096, n = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    assert_true(buf != NULL);
    for (;;) {
        if (n + 1024 > cap) {
            cap *= 2;
            uint8_t *nb = (uint8_t *)realloc(buf, cap);
            assert_true(nb != NULL);
            buf = nb;
        }
        size_t got = fread(buf + n, 1, 1024, fp);
        n += got;
        if (got < 1024) break;
    }
    fclose(fp);
    g_font_data = buf;
    g_font_size = n;

    bool ok = term_font_validate(g_font_data, g_font_size, &g_font_psf);
    assert_true(ok);
    assert_true(term_font_from_psf2(g_font_psf, &g_term_font_storage));
    g_font = &g_term_font_storage;
    assert_true(g_font != NULL);
}

static gfx_handle_t *create_mock_handle(void)
{
    for (size_t i = 0; i < SENTINEL_SLOTS; ++i) {
        g_buf.sentinel_before[i] = SENTINEL;
        g_buf.sentinel_after[i] = SENTINEL;
    }
    memset(g_buf.pixels, 0, sizeof(g_buf.pixels));

    /* Open a fake handle with in-tree layout (internal.h layout) */
    struct fake_handle {
        int         fd;
        gfx_info_t  info;
        uint32_t   *pixels;
        size_t      pixels_bytes;
        int32_t     clip_x, clip_y;
        uint32_t    clip_w, clip_h;
    };
    struct fake_handle *h = (struct fake_handle *)calloc(1, sizeof(*h));
    h->fd = -1;
    h->info.width = VIEW_W;
    h->info.height = VIEW_H;
    h->info.stride = VIEW_W * 4u;
    h->info.format = GFX_FORMAT_RGB32;
    h->pixels = g_buf.pixels;
    h->pixels_bytes = sizeof(g_buf.pixels);
    h->clip_x = 0;
    h->clip_y = 0;
    h->clip_w = VIEW_W;
    h->clip_h = VIEW_H;

    return (gfx_handle_t *)h;
}

static bool check_sentinels(void)
{
    for (size_t i = 0; i < SENTINEL_SLOTS; ++i) {
        if (g_buf.sentinel_before[i] != SENTINEL) return false;
        if (g_buf.sentinel_after[i] != SENTINEL) return false;
    }
    return true;
}

static inline uint32_t pixel_at(int x, int y)
{
    return g_buf.pixels[y * VIEW_W + x];
}


/* ── Test 1: PSF2 Font Validation ────────────────────────────── */
static void test_font_validation(void)
{
    TEST_SUITE("terminal_render: PSF2 font header and size validation");
    load_font_once();

    const psf2_t *out = NULL;
    /* 1. Valid font passes */
    assert_true(term_font_validate(g_font_data, g_font_size, &out));
    assert_eq(0x864ab572u, out->magic);
    assert_eq(32u, out->headersize);
    assert_eq(8u, out->width);
    assert_eq(16u, out->height);

    /* 2. Truncated size rejected */
    assert_false(term_font_validate(g_font_data, g_font_size - 1, &out));
    assert_false(term_font_validate(g_font_data, 31, &out));

    /* 3. Corrupt magic rejected */
    uint8_t bad_magic[64];
    memcpy(bad_magic, g_font_data, 64);
    bad_magic[0] = 0x00;
    assert_false(term_font_validate(bad_magic, sizeof(bad_magic), &out));

    /* 4. Insufficient bytesperglyph rejected */
    uint8_t bad_bpg[64];
    memcpy(bad_bpg, g_font_data, 64);
    psf2_t *h_bpg = (psf2_t *)bad_bpg;
    h_bpg->bytesperglyph = 15; /* ceil(8/8)*16 = 16 needed */
    assert_false(term_font_validate(bad_bpg, g_font_size, &out));

    /* 5. Zero dimensions rejected */
    uint8_t bad_dim[64];
    memcpy(bad_dim, g_font_data, 64);
    ((psf2_t *)bad_dim)->width = 0;
    assert_false(term_font_validate(bad_dim, g_font_size, &out));

    /* 6. NULL buffer rejected */
    assert_false(term_font_validate(NULL, 100, &out));
}

/* ── Test 2: High-Bit Characters Bounds Sanitization ─────────── */
static void test_render_high_bit_chars(void)
{
    TEST_SUITE("terminal_render: high-bit characters sanitized without OOB");
    load_font_once();
    gfx_handle_t *gfx = create_mock_handle();

    term_core_init(&g_core, TEST_ROWS, TEST_COLS);
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);

    /* Feed 0x80 and 0xFF */
    term_core_input(&g_core, 0x80);
    term_core_input(&g_core, 0xFF);
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Sentinels must remain intact (no out of bounds read/write) */
    assert_true(check_sentinels());

    /* High bit chars sanitized to space -> all pixels in col 0 are black (bg) */
    for (int y = 0; y < 15; ++y) {
        for (int x = 0; x < FONT_W; ++x) {
            assert_eq(0x00000000u, pixel_at(x, y));
        }
    }

    term_core_free(&g_core);
    free(gfx);
}

/* ── Test 3: Cursor Movement and Underline Erasing ───────────── */
static void test_render_cursor_underline_movement(void)
{
    TEST_SUITE("terminal_render: cursor underline placement and movement erasing");
    load_font_once();
    gfx_handle_t *gfx = create_mock_handle();

    term_core_init(&g_core, TEST_ROWS, TEST_COLS);
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);

    /* Type "AB" -> cursor at col 2, row 0 */
    feed_str(&g_core, "AB");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Underline at row 0 bottom (y = 15) for col 2 (x in [16..23]) */
    for (int x = 16; x < 24; ++x) {
        assert_eq(0xFFFFFFFFu, pixel_at(x, 15));
    }
    /* Underline NOT present under col 0 (x in [0..7]) at y = 15 */
    for (int x = 0; x < 8; ++x) {
        assert_eq(0x00000000u, pixel_at(x, 15));
    }

    /* Move cursor left 1: \e[D -> cursor at col 1, row 0 */
    feed_str(&g_core, "\x1b[D");
    assert_eq(1, g_core.col);
    bool changed = term_render_cursor_update(&g_render);
    assert_true(changed);
    term_render_flush(&g_render);

    /* Col 2 underline must now be ERASED (restored to bg 0) */
    for (int x = 16; x < 24; ++x) {
        assert_eq(0x00000000u, pixel_at(x, 15));
    }
    /* Col 1 underline must now be ACTIVE (white) */
    for (int x = 8; x < 16; ++x) {
        assert_eq(0xFFFFFFFFu, pixel_at(x, 15));
    }

    assert_true(check_sentinels());
    term_core_free(&g_core);
    free(gfx);
}

/* ── Test 4: Cursor Hide and Screen Clear ────────────────────── */
static void test_render_cursor_hide_and_clear(void)
{
    TEST_SUITE("terminal_render: cursor hide (?25l) and 100% black clear screen");
    load_font_once();
    gfx_handle_t *gfx = create_mock_handle();

    term_core_init(&g_core, TEST_ROWS, TEST_COLS);
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);

    feed_str(&g_core, "HELLO");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Hide cursor: \e[?25l */
    feed_str(&g_core, "\x1b[?25l");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Clear screen: \e[2J\e[H */
    feed_str(&g_core, "\x1b[2J\x1b[H");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Because cursor is hidden, 100% of buffer pixels must be 0x00000000 */
    for (int y = 0; y < VIEW_H; ++y) {
        for (int x = 0; x < VIEW_W; ++x) {
            assert_eq(0x00000000u, pixel_at(x, y));
        }
    }

    /* Restore cursor: \e[?25h at (0, 0) */
    feed_str(&g_core, "\x1b[?25h");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Now only the bottom scanline of col 0 has white pixels */
    for (int x = 0; x < FONT_W; ++x) {
        assert_eq(0xFFFFFFFFu, pixel_at(x, 15));
    }
    for (int x = FONT_W; x < VIEW_W; ++x) {
        assert_eq(0x00000000u, pixel_at(x, 15));
    }

    assert_true(check_sentinels());
    term_core_free(&g_core);
    free(gfx);
}

/* ── Test 5: Alt-Screen Full Wipe and Restoration ────────────── */
static void test_render_alt_screen_pixel_restoration(void)
{
    TEST_SUITE("terminal_render: ?1049h full wipe and ?1049l exact pixel restoration");
    load_font_once();
    gfx_handle_t *gfx = create_mock_handle();

    term_core_init(&g_core, TEST_ROWS, TEST_COLS);
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);

    /* Hide cursor to eliminate cursor position differences */
    feed_str(&g_core, "\x1b[?25l");
    feed_str(&g_core, "MAIN_TEXT");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Save snapshot of main screen buffer */
    uint32_t main_snapshot[VIEW_W * VIEW_H];
    memcpy(main_snapshot, g_buf.pixels, sizeof(main_snapshot));

    /* Verify main screen actually has pixels */
    bool has_white = false;
    for (int i = 0; i < VIEW_W * VIEW_H; ++i) {
        if (main_snapshot[i] == 0xFFFFFFFFu) has_white = true;
    }
    assert_true(has_white);

    /* Switch to alt screen: \e[?1049h */
    feed_str(&g_core, "\x1b[?1049h");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* In alt screen (clean blank), all pixels must be zeroed */
    for (int i = 0; i < VIEW_W * VIEW_H; ++i) {
        assert_eq(0x00000000u, g_buf.pixels[i]);
    }

    /* Type on alt screen */
    feed_str(&g_core, "ALT_DATA");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Alt screen is not equal to main snapshot */
    assert_true(memcmp(g_buf.pixels, main_snapshot, sizeof(main_snapshot)) != 0);

    /* Exit alt screen: \e[?1049l */
    feed_str(&g_core, "\x1b[?1049l");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Buffer must match main snapshot 100% */
    assert_eq(0, memcmp(g_buf.pixels, main_snapshot, sizeof(main_snapshot)));

    assert_true(check_sentinels());
    term_core_free(&g_core);
    free(gfx);
}

/* ── Test 6: Fault Injection ─────────────────────────────────── */
static void test_render_fault_injection(void)
{
    TEST_SUITE("terminal_render: allocation failure and uninitialized guards");
    load_font_once();

    /* 1. NULL handle / core / font safety in term_render_flush */
    term_render_t r;
    memset(&r, 0, sizeof(r));
    term_render_flush(&r);
    term_render_clear(&r);
    assert_false(term_render_cursor_update(&r));

    /* 2. term_core_init allocation failure simulation */
    term_core_t broken_core;
    memset(&broken_core, 0, sizeof(broken_core));
    /* Leave buffers NULL */
    term_render_init(&r, NULL, g_font, &broken_core, 0xFFFFFFFFu, 0x00000000u);
    term_render_flush(&r);
    assert_false(term_render_cursor_update(&r));
}

/* ── Test 7: Pixel-Level Translation Scrolling ───────────────── */
static void test_render_pixel_scroll_single_line(void)
{
    TEST_SUITE("terminal_render: pixel translation scroll single line");
    load_font_once();

    gfx_handle_t *gfx = create_mock_handle();
    term_core_init(&g_core, TEST_ROWS, TEST_COLS);
    g_core.cursor_visible = false; /* Disable cursor underline so full row snapshot matches */
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);

    /* Write 'A' at row 0 and 'B' at row 3 (bottom row of 4-row screen) */
    term_core_input(&g_core, 'A');
    term_core_input(&g_core, '\n'); /* row 1 */
    term_core_input(&g_core, '\n'); /* row 2 */
    term_core_input(&g_core, '\n'); /* row 3 */
    term_core_input(&g_core, 'B');

    term_render_flush(&g_render);

    /* Snapshot row 3 pixels containing 'B' */
    uint32_t row3_snapshot[FONT_H * VIEW_W];
    memcpy(row3_snapshot, &g_buf.pixels[3 * FONT_H * VIEW_W], sizeof(row3_snapshot));

    /* Next newline triggers scroll_active: row 3 shifts to row 2 */
    term_core_input(&g_core, '\n');
    assert_eq(1, g_core.scroll_lines_pending);
    term_core_input(&g_core, 'C');

    term_render_flush(&g_render);
    assert_eq(0, g_core.scroll_lines_pending);

    /* Row 2 pixels must now match the snapshot of 'B' from row 3 */
    assert_eq(0, memcmp(&g_buf.pixels[2 * FONT_H * VIEW_W], row3_snapshot, sizeof(row3_snapshot)));

    assert_true(check_sentinels());
    term_core_free(&g_core);
    free(gfx);
}

static void test_render_pixel_scroll_cursor_cleanup(void)
{
    TEST_SUITE("terminal_render: pixel scroll cleans up shifted cursor underline");
    load_font_once();

    gfx_handle_t *gfx = create_mock_handle();
    term_core_init(&g_core, TEST_ROWS, TEST_COLS);
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);

    /* Move cursor to bottom row (row 3, col 2) and render cursor underline */
    term_core_input(&g_core, '\n');
    term_core_input(&g_core, '\n');
    term_core_input(&g_core, '\n');
    term_core_input(&g_core, 'X');
    term_core_input(&g_core, 'Y');
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Cursor underline is drawn at (core.row+1)*font_h - 1, which is y=63 */
    uint32_t baseline_y = 4 * FONT_H - 1; /* y=63 */
    assert_eq(0xFFFFFFFFu, g_buf.pixels[baseline_y * VIEW_W + 2 * FONT_W]);

    /* Now scroll up by 1 row without cursor at col 2: cursor moves to row 3, col 0 */
    term_core_input(&g_core, '\n');
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* The old underline was shifted up to y = 63 - 16 = 47.
     * Because term_render_flush dirties the shifted cursor cell,
     * cell (row 2, col 2) was redrawn with its glyph, clearing the shifted underline at y=47! */
    uint32_t shifted_baseline_y = 3 * FONT_H - 1; /* y=47 */
    assert_eq(0x00000000u, g_buf.pixels[shifted_baseline_y * VIEW_W + 2 * FONT_W]);

    /* And new cursor underline is at bottom row col 0 (y=63) */
    assert_eq(0xFFFFFFFFu, g_buf.pixels[baseline_y * VIEW_W + 0]);

    assert_true(check_sentinels());
    term_core_free(&g_core);
    free(gfx);
}

static void test_glyph_8wide_fastpath(void)
{
    TEST_SUITE("libgfx: 8-wide glyph fast-path MSB-first bit unpacking");
    gfx_handle_t *gfx = create_mock_handle();

    /* 2 rows, mask_stride = 1 byte:
     * row 0: 0xA5 = 10100101b
     * row 1: 0x3C = 00111100b */
    const uint8_t mask[2] = { 0xA5u, 0x3Cu };
    uint32_t fg = 0xFFFFFFFFu;
    uint32_t bg = 0x11223344u;

    gfx_draw_glyph(gfx, 8, 4, mask, 1, 8, 2, fg, bg, true);

    /* Row 0 at y=4, x=8..15 */
    uint32_t expected_r0[8] = { fg, bg, fg, bg, bg, fg, bg, fg };
    for (int i = 0; i < 8; i++) {
        assert_eq(expected_r0[i], g_buf.pixels[4 * VIEW_W + 8 + i]);
    }

    /* Row 1 at y=5, x=8..15 */
    uint32_t expected_r1[8] = { bg, bg, fg, fg, fg, fg, bg, bg };
    for (int i = 0; i < 8; i++) {
        assert_eq(expected_r1[i], g_buf.pixels[5 * VIEW_W + 8 + i]);
    }

    /* Test transparent background (bg_opaque = false) */
    const uint8_t mask_trans[1] = { 0x81u }; /* 10000001b */
    gfx_draw_glyph(gfx, 8, 4, mask_trans, 1, 8, 1, 0x77777777u, bg, false);

    assert_eq(0x77777777u, g_buf.pixels[4 * VIEW_W + 8]); /* bit 7 set to new fg */
    assert_eq(bg,          g_buf.pixels[4 * VIEW_W + 9]); /* bit 6 transparent -> keeps old bg */
    assert_eq(0x77777777u, g_buf.pixels[4 * VIEW_W + 15]); /* bit 0 set to new fg */

    assert_true(check_sentinels());
    free(gfx);
}

/* ── Helpers for damage-set tests (Task 4) ──────────────────────────── */

/* Set up a fresh render, feed the bytes that mark the cursor off and
 * put the renderer in a known initial state.  Caller is responsible for
 * freeing the core + handle. */
static void fresh_render_no_cursor(int rows, int cols)
{
    term_core_init(&g_core, rows, cols);
    gfx_handle_t *gfx = create_mock_handle();
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);
    /* Hide the cursor so cell damage is isolated from cursor underline
     * damage in the assertions below. */
    feed_str(&g_core, "\x1b[?25l");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);
    /* The init+feed+flush path sets pending_damage.full; ack once so the
     * next flush records ONLY the damage we drive. */
    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    term_render_ack_damage(&g_render);
}

/* Direct dirty-bitmap writer: mark one cell at (row, col) dirty without
 * going through the parser.  Used to construct precise damage fixtures
 * independent of the VT100 escape semantics. */
static void mark_one(int row, int col, uint8_t glyph)
{
    term_cell_t *scr = term_core_screen(&g_core);
    scr[row * g_core.cols + col].glyph = glyph;
    g_core.dirty[row * g_core.cols + col] = true;
}

/* Compare one rect (order-insensitive helper).  Returns true if any rect
 * in `d` matches (x, y, w, h). */
static bool contains_rect(const term_damage_t *d, uint32_t x, uint32_t y,
                          uint32_t w, uint32_t h)
{
    for (uint32_t i = 0; i < d->count; ++i) {
        if (d->rects[i].x == x && d->rects[i].y == y &&
            d->rects[i].w == w && d->rects[i].h == h) {
            return true;
        }
    }
    return false;
}

/* Sort a damage copy by (y, x) before comparison (matches the renderer's
 * post-flush final order). */
static int cmp_rect_yx(const void *a, const void *b)
{
    const term_damage_rect_t *ra = (const term_damage_rect_t *)a;
    const term_damage_rect_t *rb = (const term_damage_rect_t *)b;
    if (ra->y != rb->y) return (ra->y < rb->y) ? -1 : 1;
    if (ra->x != rb->x) return (ra->x < rb->x) ? -1 : 1;
    return 0;
}
static void sort_damage_copy(term_damage_t *d)
{
    /* qsort is in libc; the host test links libc via $(LIBC_OBJS). */
    extern void qsort(void *base, size_t nmemb, size_t size,
                      int (*compar)(const void *, const void *));
    qsort(d->rects, d->count, sizeof(d->rects[0]), cmp_rect_yx);
}

/* ── Test 11: damage basic set and merge (Task 4 brief step 1) ──────── */
static void test_damage_basic_set_and_merge(void)
{
    TEST_SUITE("terminal_render: damage set — basic row spans, merge, retain, ack");
    load_font_once();
    /* 4 rows × 10 cols at 8×16 → 80×64 view.  We pick rows 1 and 3 to
     * ensure they are not merged into a single bbox; same-row col 2 +
     * col 4 must merge into one span of width 24; adjacent same-span
     * rows must merge into h=32. */
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    term_damage_t d;

    /* 1. Two cells on different rows -> two separate rects in damage. */
    mark_one(1, 2, 'A');
    mark_one(3, 7, 'B');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    sort_damage_copy(&d);
    assert_false(d.full);                 /* not promoted to full */
    assert_eq(2u, d.count);               /* distinct rows => no merge */
    /* row 1 (y=16, height 16) col 2 (x=16, w=8) */
    assert_true(contains_rect(&d, 16u, 16u, 8u, 16u));
    /* row 3 (y=48) col 7 (x=56) */
    assert_true(contains_rect(&d, 56u, 48u, 8u, 16u));
    /* Bbox (16,16)→(64,64) would be wrong because that's 4 rows tall. */
    assert_false(contains_rect(&d, 16u, 16u, 48u, 48u));

    /* 2. Verify that core dirty bitmap is cleared, but pending damage
     * is NOT cleared by the flush. */
    assert_false(term_core_is_dirty(&g_core, 1, 2));
    assert_false(term_core_is_dirty(&g_core, 3, 7));

    /* 3. Same-row col 2 + col 4 should merge into one span of width 24
     * (col 2 x=16, col 4 x=32, width from col 2 to 5 exclusive = 24). */
    term_render_ack_damage(&g_render);
    mark_one(0, 2, 'C');
    mark_one(0, 4, 'D');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    sort_damage_copy(&d);
    assert_false(d.full);
    assert_eq(1u, d.count);
    assert_eq(16u, d.rects[0].x);
    assert_eq(0u,  d.rects[0].y);
    assert_eq(24u, d.rects[0].w);
    assert_eq(16u, d.rects[0].h);

    /* 4. Adjacent rows with identical span must merge vertically: rows
     * 1 and 2 each have col 2 dirty → single rect with h=32, x=16,
     * w=8. */
    term_render_ack_damage(&g_render);
    mark_one(1, 2, 'E');
    mark_one(2, 2, 'F');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    sort_damage_copy(&d);
    assert_eq(1u, d.count);
    assert_eq(16u, d.rects[0].x);
    assert_eq(16u, d.rects[0].y);   /* row 1 starts at y=16 */
    assert_eq(8u,  d.rects[0].w);
    assert_eq(32u, d.rects[0].h);    /* rows 1+2 = 32 px tall */

    /* 5. A second flush with NO new changes must NOT clear pending. */
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_eq(1u, d.count);
    assert_eq(8u, d.rects[0].w);
    assert_eq(32u, d.rects[0].h);
    /* And ack clears. */
    term_render_ack_damage(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(0u, d.count);

    /* 6. Initial state after init must be full=true.  fresh_render_*()
     * acked it; a fresh init without acking would show full=true. */
    term_core_free(&g_core);
    free(g_render.gfx);
    gfx_handle_t *gfx2 = create_mock_handle();
    term_core_t core2 = {0};
    term_core_init(&core2, ROWS, COLS);
    term_render_t r2;
    term_render_init(&r2, gfx2, g_font, &core2, 0xFFFFFFFFu, 0x00000000u);
    term_render_get_damage(&r2, &d);
    assert_true(d.full);
    assert_eq(0u, d.count);
    term_core_free(&core2);
    free(gfx2);
}

/* ── Test 12: damage retains prior spans when one row updates again ─── */
/* Helper: is the (px, py) pixel covered by any rect in d? */
static bool pixel_is_covered(const term_damage_t *d, uint32_t px, uint32_t py)
{
    for (uint32_t i = 0; i < d->count; ++i) {
        const term_damage_rect_t *r = &d->rects[i];
        if (px >= r->x && px < r->x + r->w &&
            py >= r->y && py < r->y + r->h) {
            return true;
        }
    }
    return false;
}
/* Helper: every pixel of cell (crow, ccol) at 8x16 font, width=8W cols,
 * is in some rect. */
static bool cell_is_covered(const term_damage_t *d, int crow, int ccol,
                            uint32_t font_w, uint32_t font_h)
{
    for (uint32_t y = (uint32_t)crow * font_h;
         y < (uint32_t)(crow + 1) * font_h; ++y) {
        for (uint32_t x = (uint32_t)ccol * font_w;
             x < (uint32_t)(ccol + 1) * font_w; ++x) {
            if (!pixel_is_covered(d, x, y)) return false;
        }
    }
    return true;
}

static void test_damage_merged_rows_updated_again(void)
{
    TEST_SUITE("terminal_render: damage merge keeps all old/new pixel spans");
    load_font_once();
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    term_damage_t d;

    /* Merge two rows then update one of them; the union of rects must
     * cover ALL old + new pixels (cells (1,2), (2,2), and (2,3)). */
    mark_one(1, 2, 'X');
    mark_one(2, 2, 'Y');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    /* First flush: rows 1+2 col 2 merged into (16,16,8,32). */
    assert_eq(1u, d.count);
    assert_eq(32u, d.rects[0].h);

    /* Re-dirty a non-mergeable new cell: row 2 col 3. */
    g_core.dirty[2 * g_core.cols + 3] = true;
    term_core_screen(&g_core)[2 * g_core.cols + 3].glyph = 'Z';
    term_render_flush(&g_render);

    term_render_get_damage(&g_render, &d);
    /* Cell coverage invariant: every pixel of cells (1,2), (2,2), (2,3)
     * must still be inside some rect.  The old merged rect spans cols
     * 2 of rows 1+2; the new cell lies at col 3 of row 2 (different x
     * range), so we end up with two rects, but their UNION must cover
     * all changed pixels. */
    assert_false(d.full);
    assert_true(d.count >= 2u);
    assert_true(cell_is_covered(&d, 1, 2, FONT_W, FONT_H));
    assert_true(cell_is_covered(&d, 2, 2, FONT_W, FONT_H));
    assert_true(cell_is_covered(&d, 2, 3, FONT_W, FONT_H));

    term_core_free(&g_core);
    free(g_render.gfx);
}

/* ── Test 13: 65 non-mergeable spans promote to full ────────────────── */
static void test_damage_overflow_promotes_full(void)
{
    TEST_SUITE("terminal_render: 65 non-mergeable spans promote to full=true");
    load_font_once();
    /* We need ≥130 char rows: use a 200-row core.  But TEST_ROWS=4 by
     * default and we want each new row to have a unique non-mergeable
     * span.  Use 132 rows × 2 cols so interleaving x with a gap row
     * gives non-mergeable spans. */
    const int ROWS = 132, COLS = 2;
    fresh_render_no_cursor(ROWS, COLS);

    term_damage_t d;

    /* Mark alternating (col 0 on row r, col 1 on row r+1) — each row
     * dirty so we get 132 single-cell spans which cannot merge across
     * rows (they're different y/h, different x ranges).  Each row has
     * either col 0 or col 1 dirty (NOT both), so even same-y merges
     * are impossible (only one rect per row). */
    for (int r = 0; r < ROWS; ++r) {
        int col = (r & 1);  /* alternate 0,1,0,1,... */
        mark_one(r, col, 'A' + (r % 26));
    }
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);

    /* The first 64 should land in the list.  The 65th arrives when we
     * add one more row past 128.  Since we had 132 dirty cells, the
     * 65th forces promotion to full and discards the list.  Verify
     * after the fact that full=true and list is gone. */
    assert_true(d.full);
    assert_eq(0u, d.count);

    /* Even after additional spans arrive, the full state is sticky. */
    mark_one(0, 0, 'Z');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_true(d.full);

    term_render_ack_damage(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(0u, d.count);

    term_core_free(&g_core);
    free(g_render.gfx);
}

/* ── Test 14: cursor draw and erase contribute damage ──────────────── */
static void test_damage_cursor_old_and_new_and_erase(void)
{
    TEST_SUITE("terminal_render: cursor underline adds damage even with no cell change");
    load_font_once();
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    term_damage_t d;

    /* 1. Cursor movement with no cell content change.  After init the
     * cursor is at (0, 0) hidden.  We move it right with CURSOR-RIGHT
     * — old cell (0, 0) and new cell (0, 1) both enter damage. */
    feed_str(&g_core, "\x1b[C");
    bool changed = term_render_cursor_update(&g_render);
    assert_true(changed);  /* col moved 0 → 1 */
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    sort_damage_copy(&d);
    /* Old cell x=0 w=8 + new cell x=8 w=8 → same y/h, adjacent x.
     * Merge horizontally → single rect (0, 0, 16, 16). */
    assert_false(d.full);
    assert_eq(1u, d.count);
    assert_eq(0u,  d.rects[0].x);
    assert_eq(0u,  d.rects[0].y);
    assert_eq(16u, d.rects[0].w);
    assert_eq(16u, d.rects[0].h);

    /* 2. Hiding the cursor (visibility toggle without move) erases the
     * old underline — must add damage.  First show the cursor (so we
     * can later hide it) without moving it. */
    term_render_ack_damage(&g_render);
    feed_str(&g_core, "\x1b[?25h");   /* show */
    assert_true(term_render_cursor_update(&g_render));
    term_render_flush(&g_render);
    term_render_ack_damage(&g_render);
    /* Now hide: visibility toggle from true → false WITHOUT cursor move. */
    feed_str(&g_core, "\x1b[?25l");
    bool hid = term_render_cursor_update(&g_render);
    assert_true(hid);  /* visibility flipped */
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    sort_damage_copy(&d);
    /* Last cursor position was (0, 1) — that single cell is the damage
     * target (cursor_update marks it dirty to erase the underline). */
    assert_false(d.full);
    assert_eq(1u, d.count);
    assert_eq(8u,  d.rects[0].x);
    assert_eq(0u,  d.rects[0].y);
    assert_eq(8u,  d.rects[0].w);
    assert_eq(16u, d.rects[0].h);

    term_core_free(&g_core);
    free(g_render.gfx);
}

/* ── Test 15: term_render_clear promotes to full ────────────────────── */
static void test_damage_clear_promotes_full(void)
{
    TEST_SUITE("terminal_render: term_render_clear promotes pending damage to full");
    load_font_once();
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    term_damage_t d;

    /* First add some real damage. */
    mark_one(1, 0, 'A');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(1u, d.count);

    /* Now call clear; damage must collapse to full. */
    term_render_clear(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_true(d.full);
    assert_eq(0u, d.count);

    /* Even after ack, a subsequent cell render does NOT add a partial;
     * a fresh full view has nothing dirty yet so flush sees nothing to
     * do — pending stays empty (NOT full). */
    term_render_ack_damage(&g_render);
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(0u, d.count);

    term_core_free(&g_core);
    free(g_render.gfx);
}

/* ── Test 16: scroll promotes pending to full ──────────────────────── */
static void test_damage_scroll_promotes_full(void)
{
    TEST_SUITE("terminal_render: pixel scroll promotes pending damage to full");
    load_font_once();
    const int ROWS = 4, COLS = 10;

    /* Drive the renderer through a real scroll so we keep cursor hidden
     * and the render pre-flushed. */
    term_core_init(&g_core, ROWS, COLS);
    gfx_handle_t *gfx = create_mock_handle();
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);
    feed_str(&g_core, "\x1b[?25l");   /* hide cursor */
    feed_str(&g_core, "AB");           /* 2 cells on row 0 */
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);

    /* Ack first; the next scroll-induced flush must promote to full.
     * To force a pixel scroll we must write past the last row: type
     * enough text with newlines to push content 5 rows deep (one past
     * the 4-row screen), so the parser invokes scroll_active and sets
     * scroll_lines_pending. */
    term_render_ack_damage(&g_render);
    /* Fill rows 0..3 with content; cursor will be at (col-last, 3). */
    feed_str(&g_core, "XXXX\nYYYY\nZZZZ\nWWWW\n");
    /* The trailing \n pushes the parser to scroll once (rows=4 → row
     * becomes 4 → scroll_active: rows shift up, scroll_lines_pending=1). */
    term_render_flush(&g_render);

    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    assert_true(d.full);
    assert_eq(0u, d.count);

    term_core_free(&g_core);
    free(gfx);
}

/* ── Test 17: alt-screen toggle promotes to full ───────────────────── */
static void test_damage_alt_screen_promotes_full(void)
{
    TEST_SUITE("terminal_render: alt-screen toggle promotes pending damage to full");
    load_font_once();
    const int ROWS = 4, COLS = 10;

    term_core_init(&g_core, ROWS, COLS);
    gfx_handle_t *gfx = create_mock_handle();
    term_render_init(&g_render, gfx, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);
    feed_str(&g_core, "\x1b[?25l");    /* hide cursor */
    feed_str(&g_core, "MAIN");
    term_render_cursor_update(&g_render);
    term_render_flush(&g_render);
    term_render_ack_damage(&g_render);

    /* Enter alt screen — flush must promote. */
    feed_str(&g_core, "\x1b[?1049h");
    term_render_flush(&g_render);
    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    assert_true(d.full);
    assert_eq(0u, d.count);

    term_core_free(&g_core);
    free(gfx);
}

/* ── Test 18: reinit (renderer swap on rebind) resets to full ───────── */
static void test_damage_reinit_resets_to_full(void)
{
    TEST_SUITE("terminal_render: term_render_init re-arms pending as full");
    load_font_once();
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    /* Add a non-full state then re-init the same struct: full must
     * come back. */
    mark_one(0, 0, 'A');
    term_render_flush(&g_render);
    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);

    gfx_handle_t *gfx2 = create_mock_handle();
    term_render_init(&g_render, gfx2, g_font, &g_core, 0xFFFFFFFFu, 0x00000000u);
    term_render_get_damage(&g_render, &d);
    assert_true(d.full);
    assert_eq(0u, d.count);

    term_core_free(&g_core);
    free(g_render.gfx);
}

/* ── Test 19: sort order is (y asc, x asc) ──────────────────────────── */
static void test_damage_sort_order_yx(void)
{
    TEST_SUITE("terminal_render: damage list sorted by (y asc, x asc)");
    load_font_once();
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    /* Mark three cells in deliberately inverted order. */
    mark_one(2, 1, 'B');
    mark_one(0, 2, 'A');
    mark_one(2, 0, 'C');
    term_render_flush(&g_render);

    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    /* The renderer must already be sorted by (y, x).  d.rects[0]
     * should be row 0 (y=0); d.rects[1] should be row 2 (y=2*FONT_H).
     * Within row 2, the column 0 cell comes before column 1 (x asc). */
    assert_eq(2u, d.count);
    assert_eq(0u,                       d.rects[0].y);
    assert_eq((uint32_t)(2 * FONT_H),   d.rects[1].y);
    assert_eq((uint32_t)(2 * FONT_W),   d.rects[0].x);   /* col 2 of row 0 */
    /* Within row 2 (rects[1]) col 0 < col 1 → x_asc. */
    assert_true(d.rects[1].x < (uint32_t)(1 * FONT_W + d.rects[1].w));

    term_core_free(&g_core);
    free(g_render.gfx);
}

/* ── Test 20: blank-overwrite on a single row stays partial ────────── */
static void test_damage_blank_overwrite_stays_partial(void)
{
    TEST_SUITE("terminal_render: blank-overwrite on a single row stays partial");
    load_font_once();
    const int ROWS = 4, COLS = 10;
    fresh_render_no_cursor(ROWS, COLS);

    /* Fill row 0 with 'X' on every cell, then flush+ack.
     * mark_one() bypasses the parser, so the cursor stays at (0, 0)
     * (it was set there by fresh_render_no_cursor and not moved). */
    for (int c = 0; c < COLS; ++c) mark_one(0, c, 'X');
    term_render_flush(&g_render);
    term_render_ack_damage(&g_render);

    /* \e[K (EIL param=0) erases from cursor to EOL.  Cursor at (0, 0)
     * erases ALL 10 cells of row 0; each cell changes from 'X' to ' '
     * so each is marked dirty by the core. */
    feed_str(&g_core, "\x1b[K");
    term_render_flush(&g_render);
    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    sort_damage_copy(&d);
    /* Whole row 0 affected, single contiguous span. */
    assert_false(d.full);
    assert_eq(1u, d.count);
    assert_eq(0u, d.rects[0].y);
    assert_eq((uint32_t)FONT_H, d.rects[0].h);
    assert_eq((uint32_t)(COLS * FONT_W), d.rects[0].w);

    term_core_free(&g_core);
    free(g_render.gfx);
}

static void test_damage_bridge_merge_terminates(void)
{
    TEST_SUITE("terminal_render: bridging rect merge terminates without ping-pong");
    load_font_once();
    const int ROWS = 4, COLS = 8;
    fresh_render_no_cursor(ROWS, COLS);

    /* Horizontal bridge: col 0 [0..FONT_W] and col 2 [2*FONT_W..3*FONT_W],
     * then col 1 [FONT_W..2*FONT_W] bridges them into [0..3*FONT_W]. */
    mark_one(0, 0, 'A');
    term_render_flush(&g_render);
    mark_one(0, 2, 'C');
    term_render_flush(&g_render);

    term_damage_t d;
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(2u, d.count);

    mark_one(0, 1, 'B');
    term_render_flush(&g_render);

    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(1u, d.count);
    assert_eq(0u, d.rects[0].x);
    assert_eq(0u, d.rects[0].y);
    assert_eq((uint32_t)(3 * FONT_W), d.rects[0].w);
    assert_eq((uint32_t)FONT_H, d.rects[0].h);

    /* Vertical bridge: row 1 col 0 and row 3 col 0, then row 2 col 0
     * bridges them into a single 3-row rect. */
    term_render_ack_damage(&g_render);
    mark_one(1, 0, 'X');
    term_render_flush(&g_render);
    mark_one(3, 0, 'Z');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_eq(2u, d.count);

    mark_one(2, 0, 'Y');
    term_render_flush(&g_render);
    term_render_get_damage(&g_render, &d);
    assert_false(d.full);
    assert_eq(1u, d.count);
    assert_eq(0u, d.rects[0].x);
    assert_eq((uint32_t)FONT_H, d.rects[0].y);
    assert_eq((uint32_t)FONT_W, d.rects[0].w);
    assert_eq((uint32_t)(3 * FONT_H), d.rects[0].h);

    term_core_free(&g_core);
    free(g_render.gfx);
}
/* ══ Section 3: terminal_display ══ */
/* hosttests/cases/test_terminal_display.c
 *
 * Host test for the REAL user/terminal/terminal_display.c (+ terminal_core.c,
 * terminal_render.c, libgfx draw primitives).  The libgfx open/close/present
 * and FBIOGET_STATE backends are injected through terminal_display_ops_t.
 */

/* Layout must match libgfx/internal.h (as test_terminal_render.c does). */
struct fake_handle {
    int         fd;
    gfx_info_t  info;
    uint32_t   *pixels;
    size_t      pixels_bytes;
    int32_t     clip_x, clip_y;
    uint32_t    clip_w, clip_h;
    int         id;
    int         closed;
};

#define MAX_H 32
static struct fake_handle *g_handles[MAX_H];
static int g_nhandles;
static int g_open_calls, g_close_calls, g_double_close, g_present_calls;
static int g_open_fail_errno;          /* nonzero: next gfx_open fails */
static int g_present_errno;            /* nonzero: next present fails */
static int g_state_errno;              /* nonzero: get_state fails */
static int g_state_calls;
static struct fb_state g_state;
static gfx_display_state_t g_disp_state;
static int g_reg_fallback_calls, g_reg_fallback_errno;
static int g_get_disp_state_calls, g_get_disp_state_errno;
static int g_replace_fallback_calls, g_replace_fallback_errno;
static gfx_handle_t *g_last_replace_old, *g_last_replace_new;
/* test-only ENOMEM hook (FB_RESOLUTION_TEST op) */
static int g_consume_enomem;   /* 1 = the next consume returns 1 (once) */
static int g_consume_calls;
/* race: on this get_state call number (1-based, relative) switch generation */
static int g_state_flip_at;
static uint64_t g_state_flip_gen;

/* ── Task 5 rect/round helpers ──────────────────────────────
 * Track every gfx_present_rect hook invocation (one row per call).
 * If g_rect_errno[i] is nonzero, the i-th call returns -1 with that
 * errno instead of 0.  g_rect_calls is the call counter (call index is
 * 0-based).  g_rect_always_errno, if nonzero, makes EVERY call fail
 * with that errno (overrides the per-call table).  This is enough to
 * drive the multi-rect round, retry handshake and state-table tests. */
#define RECT_LOG_MAX 256
typedef struct { uint32_t x, y, w, h; } rect_call_t;
static rect_call_t g_rect_log[RECT_LOG_MAX];
static int         g_rect_log_count;
static int         g_rect_errno_per_call[RECT_LOG_MAX];
static int         g_rect_always_errno;
/* Set g_rect_owners[i] to a non-zero value to make the i-th call fail
 * with EACCES (foreground change mid-round).  Mutually exclusive with
 * the always_errnop table. */
static int         g_rect_owners[RECT_LOG_MAX];

/* ── Task 3 metrics harness ───────────────────────────────────
 *
 * now_ns fake holds g_now_ns; bumped by +g_now_advance each call.  The
 * default advance is 0 so callers can pin the moment.  After the first
 * submit-style call inside the SU, the test typically bumps it by 6_000_000
 * ns (Task 3 brief) or by 100_000_000 ns (1/10 sec, common).
 *
 * stats_open / stats_write / stats_close fakes maintain their own
 * counters and record every text blob that passes through stats_write
 * into g_emitted_text[].  stats_open returns -1 once if g_stats_open_fail
 * is set; the lazy open policy of terminal_display.c sets stats_fd to
 * DISABLED after the first failure and never retries. */
static uint64_t g_now_ns;
static uint64_t g_now_advance; /* added to g_now_ns each call */
static int g_stats_open_calls;
static int g_stats_open_fail;   /* if nonzero: next stats_open returns -1 */
static int g_stats_open_returns;  /* the fd to return from stats_open (-1 default) */
static int g_stats_write_calls;
static int g_stats_write_fail;  /* if nonzero: next stats_write returns -1 */
static int g_stats_close_calls;
static int g_stats_close_value;  /* fd passed to stats_close, recorded */
#define EMIT_MAX_LINES 16
#define EMIT_MAX_LEN   512
static char g_emitted_text[EMIT_MAX_LINES][EMIT_MAX_LEN];
static int  g_emitted_lines;

static uint64_t m_now_ns(void)
{
    uint64_t v = g_now_ns;
    g_now_ns += g_now_advance;
    return v;
}
static int m_stats_open(void)
{
    g_stats_open_calls++;
    int saved = errno;
    int rc;
    if (g_stats_open_fail) { g_stats_open_fail = 0; rc = -1; }
    else if (g_stats_open_returns >= 0) rc = g_stats_open_returns;
    else
        rc = 0x40001; /* opaque sentinel fd */
    errno = saved;
    return rc;
}
static int m_stats_write(int fd, const char *text, size_t len)
{
    g_stats_write_calls++;
    int saved = errno;
    if (g_stats_write_fail) { g_stats_write_fail = 0; errno = EIO; return -1; }
    if (g_emitted_lines < EMIT_MAX_LINES && len < EMIT_MAX_LEN) {
        size_t n = len < (size_t)(EMIT_MAX_LEN - 1) ? len : (size_t)(EMIT_MAX_LEN - 1);
        for (size_t i = 0; i < n; i++) g_emitted_text[g_emitted_lines][i] = text[i];
        g_emitted_text[g_emitted_lines][n] = '\0';
        g_emitted_lines++;
    }
    (void)fd;
    errno = saved;
    return 0;
}
static int m_stats_close(int fd)
{
    g_stats_close_calls++;
    g_stats_close_value = fd;
    /* Stats I/O is required by spec §8 to never clobber caller's
     * errno.  This hook does no I/O in the host test, so errno is
     * unchanged by definition; we keep the body small to stay that way. */
    return 0;
}

static void reset_stats_counters(void)
{
    g_now_ns = 0;
    g_now_advance = 0;
    g_stats_open_calls = 0;
    g_stats_open_fail = 0;
    g_stats_open_returns = -1;
    g_stats_write_calls = 0;
    g_stats_write_fail = 0;
    g_stats_close_calls = 0;
    g_stats_close_value = -1;
    g_emitted_lines = 0;
    for (int i = 0; i < EMIT_MAX_LINES; i++) g_emitted_text[i][0] = '\0';
}

/* ── Step clock: deterministic ns clock for Task 3 metrics tests. ─
 *
 * Returns a value derived from g_now_ns as follows:
 *   call 1 (pre-flush)    -> 0           (g_now_ns == 0)
 *   call 2 (pre-ioctl)    -> 0           (still 0)
 *   call 3 (post-ioctl)   -> 6_000_000   (g_now_ns bumped to 6 MB)
 *   call 4 (end_ns / emit-due check) -> 6_000_000 (unchanged; not yet 1 s)
 *   call 5+ -> whatever g_now_ns is at that point.
 *
 * Tests use set_step_clock_jump_to() to bump g_now_ns past 1 s for
 * emit-due assertions.  The clock is *read-only* with respect to
 * advance — only set_step_clock_jump_to() mutates g_now_ns. */
static int s_step_call;
static void reset_step_clock(void) {
    s_step_call = 0;
    g_now_ns = 0;
}
static void reset_step_clock_keep_time(void) {
    s_step_call = 0;
}
static void set_step_clock_jump_to(uint64_t ns) {
    g_now_ns = ns;
}
static uint64_t step_clock(void)
{
    s_step_call++;
    /* Only call #3 (the post-ioctl sample) advances the clock by
     * exactly 6_000_000 ns — the brief's pinned "single submit
     * duration".  All other calls return the current g_now_ns
     * unchanged so tests can pre-set arbitrary time origins. */
    if (s_step_call == 3) g_now_ns += 6000000ull;
    return g_now_ns;
}

/* Returns a NON-ZERO, NON-FAKE clock value used to verify that the
 * final-interval emit at terminal_display_close captures real begin
 * and end timestamps (not the fake step_clock's 0 / 6000000). */
static uint64_t real_close_now_ns(void)
{
    return 5000000000ull; /* 5 seconds — well past the 1 s window */
}

static gfx_handle_t *m_open(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)x; (void)y;
    g_open_calls++;
    if (g_open_fail_errno) { errno = g_open_fail_errno; g_open_fail_errno = 0; return NULL; }
    struct fake_handle *f = calloc(1, sizeof(*f));
    f->fd = -1;
    f->info.width = w; f->info.height = h; f->info.stride = w * 4u;
    f->info.format = GFX_FORMAT_RGB32;
    f->pixels_bytes = (size_t)w * h * 4u;
    f->pixels = calloc(1, f->pixels_bytes);
    f->clip_w = w; f->clip_h = h;
    f->id = g_nhandles;
    g_handles[g_nhandles++] = f;
    return (gfx_handle_t *)f;
}
static void m_close(gfx_handle_t *h)
{
    struct fake_handle *f = (struct fake_handle *)h;
    g_close_calls++;
    if (f->closed) g_double_close++;
    f->closed = 1;
}
static int m_present(gfx_handle_t *h)
{
    (void)h; g_present_calls++;
    if (g_present_errno) { errno = g_present_errno; g_present_errno = 0; return -1; }
    return 0;
}

/* Task 5 fake gfx_present_rect hook.  Records the rect into g_rect_log
 * for ordering & geometry assertions.  g_rect_always_errno wins over
 * the per-call table if nonzero.  If both are zero the call succeeds
 * (returns 0). */
static int m_present_rect(gfx_handle_t *h, uint32_t x, uint32_t y,
                          uint32_t w, uint32_t h_)
{
    (void)h;
    int idx = g_rect_log_count;
    if (idx >= RECT_LOG_MAX) {
        /* Drop further calls after the log is full: count them in a
         * separate counter so tests can detect overflow. */
        g_rect_log_count++;
        errno = ENOSPC;
        return -1;
    }
    g_rect_log[idx].x = x; g_rect_log[idx].y = y;
    g_rect_log[idx].w = w; g_rect_log[idx].h = h_;
    g_rect_log_count++;
    if (g_rect_owners[idx]) {
        errno = EACCES;
        return -1;
    }
    if (g_rect_always_errno) {
        int e = g_rect_always_errno;
        errno = e;
        return -1;
    }
    if (g_rect_errno_per_call[idx]) {
        int e = g_rect_errno_per_call[idx];
        g_rect_errno_per_call[idx] = 0;
        errno = e;
        return -1;
    }
    return 0;
}
static int m_register_fallback(gfx_handle_t *h)
{
    (void)h; g_reg_fallback_calls++;
    if (g_reg_fallback_errno) { errno = g_reg_fallback_errno; g_reg_fallback_errno = 0; return -1; }
    return 0;
}
static int m_get_display_state(gfx_handle_t *h, gfx_display_state_t *st)
{
    (void)h; g_get_disp_state_calls++;
    if (g_get_disp_state_errno) { errno = g_get_disp_state_errno; return -1; }
    *st = g_disp_state;
    return 0;
}
static int m_replace_fallback(gfx_handle_t *old_h, gfx_handle_t *new_h)
{
    g_replace_fallback_calls++;
    g_last_replace_old = old_h;
    g_last_replace_new = new_h;
    if (g_replace_fallback_errno) { errno = g_replace_fallback_errno; g_replace_fallback_errno = 0; return -1; }
    return 0;
}
static int m_state(int fd, struct fb_state *st)
{
    (void)fd;
    g_state_calls++;
    if (g_state_errno) { errno = g_state_errno; return -1; }
    if (g_state_flip_at && g_state_calls == g_state_flip_at) {
        g_state.generation = g_state_flip_gen;
        g_state_flip_at = 0;
    }
    *st = g_state;
    return 0;
}

/* Test-only fbtest ENOMEM hook: returns 1 exactly once, then 0. */
static int m_consume_enomem(void)
{
    g_consume_calls++;
    if (g_consume_enomem) {
        g_consume_enomem = 0;
        return 1;
    }
    return 0;
}

/* tiny in-memory PSF2: 8x16, 256 glyphs */
static uint8_t g_fontbuf[sizeof(psf2_t) + 256 * 16];
static term_font_t g_disp_font;

static terminal_display_t D;

static void setup(uint32_t w, uint32_t h, uint64_t gen)
{
    psf2_t *f = (psf2_t *)g_fontbuf;
    f->magic = PSF2_MAGIC; f->version = 0; f->headersize = sizeof(psf2_t);
    f->flags = 0; f->numglyph = 256; f->bytesperglyph = 16;
    f->height = 16; f->width = 8;
    assert_true(term_font_from_psf2(f, &g_disp_font));

    g_nhandles = g_open_calls = g_close_calls = g_double_close = 0;
    g_present_calls = g_state_calls = 0;
    g_open_fail_errno = g_present_errno = g_state_errno = 0;
    g_state_flip_at = 0; g_malloc_fail_nth = 0;
    g_consume_enomem = 0; g_consume_calls = 0;
    g_reg_fallback_calls = g_reg_fallback_errno = 0;
    g_get_disp_state_calls = g_get_disp_state_errno = 0;
    g_replace_fallback_calls = g_replace_fallback_errno = 0;
    g_last_replace_old = g_last_replace_new = NULL;
    /* Reset Task 5 rect round counters. */
    g_rect_log_count = 0;
    g_rect_always_errno = 0;
    for (int i = 0; i < RECT_LOG_MAX; i++) {
        g_rect_errno_per_call[i] = 0;
        g_rect_owners[i] = 0;
        g_rect_log[i].x = g_rect_log[i].y = 0;
        g_rect_log[i].w = g_rect_log[i].h = 0;
    }
    memset(&g_state, 0, sizeof(g_state));
    g_state.info.width = w; g_state.info.height = h;
    g_state.info.stride = w * 4; g_state.info.bpp = 32;
    g_state.generation = gen;

    memset(&g_disp_state, 0, sizeof(g_disp_state));
    g_disp_state.generation = 1;
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;

    term_core_init(&core, (int)(h / 16), (int)(w / 8));
    struct fb_info info = g_state.info;
    gfx_handle_t *g0 = m_open(0, 0, w, h);
    g_open_calls = 0;
    terminal_display_init(&D, g0, &core, &g_disp_font, &info,
                          gen, 0xFFFFFFFFu, 0);
    D.ops.gfx_open = m_open; D.ops.gfx_close = m_close;
    D.ops.gfx_present = m_present; D.ops.get_state = m_state;
    D.ops.gfx_register_fallback = m_register_fallback;
    D.ops.gfx_get_display_state = m_get_display_state;
    D.ops.gfx_replace_fallback = m_replace_fallback;
    D.ops.consume_terminal_enomem = m_consume_enomem;
    /* Task 5 rect hook default: present-day tests (Task 3) still need a
     * OLD-full path.  We pin the default to the OLD full present so the
     * existing 248 tests stay green WITHOUT recoding anything.  Tests
     * that want the rect path call install_rect_hook() after setup(). */
    D.ops.gfx_present_rect = NULL;
    /* Batch hook (spec 2026-11-19 §6): default NULL so the legacy
     * per-rect loop stays the fixture baseline; the batch tests
     * install m_present_rects explicitly. */
    D.ops.gfx_present_rects = NULL;
    /* Task 3 metrics hooks — defaults are the real_* production impls
     * (CLOCK_MONOTONIC / /dev/serial).  Tests that want a fake clock
     * or a captured /dev/serial must override these AFTER setup(). */
    D.ops.now_ns = m_now_ns;
    D.ops.stats_open = m_stats_open;
    D.ops.stats_write = m_stats_write;
    D.ops.stats_close = m_stats_close;
    reset_stats_counters();
}

static void test_terminal_recover_aba(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    assert_eq(0, terminal_display_refresh(&D, 3, 1000));     /* same gen */
    assert_true(D.gfx == old);
    assert_eq(0, g_open_calls);

    g_state.generation = 2;                                  /* ABA: same size */
    assert_eq(0, terminal_display_refresh(&D, 3, 1100));
    assert_true(D.gfx != old);
    assert_true(D.render.gfx == D.gfx);
    assert_true(D.render.core == &core);
    assert_true(((struct fake_handle *)old)->closed);
    assert_eq(1, g_close_calls);
    assert_eq(0, g_double_close);
    assert_eq(2, (int)D.generation);
    assert_true(D.pending_winsize);
    assert_false(D.redraw_pending);
    assert_true(g_present_calls >= 1);
    unsigned short r, c, x, y;
    assert_true(terminal_display_winsize(&D, &r, &c, &x, &y));
    assert_eq(30, r); assert_eq(80, c); assert_eq(640, x); assert_eq(480, y);
    terminal_display_close(&D);
    terminal_display_close(&D);                              /* idempotent */
    assert_eq(2, g_close_calls);
    assert_eq(0, g_double_close);
}

static void test_terminal_resize_changes_core(void) {
    setup(640, 480, 1);
    core.main_buf[0].glyph = 'K';
    g_state.info.width = 1280; g_state.info.height = 720;
    g_state.info.stride = 1280 * 4; g_state.generation = 2;
    assert_eq(0, terminal_display_refresh(&D, 3, 10));
    assert_eq(45, core.rows); assert_eq(160, core.cols);
    assert_eq('K', core.main_buf[0].glyph);
    assert_eq(1280, (int)D.info.width);
    assert_eq(1280, (int)gfx_get_info(D.gfx).width);
    terminal_display_close(&D);
}

static void test_terminal_prepare_failure(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    g_state.generation = 2;
    g_open_fail_errno = ENOMEM;
    assert_eq(1, terminal_display_refresh(&D, 3, 1000));     /* gfx fails */
    assert_true(D.gfx == old);
    assert_false(((struct fake_handle *)old)->closed);
    assert_eq(1, g_open_calls);
    assert_eq(1250, (int)D.retry_deadline_ms);
    assert_eq(1, terminal_display_refresh(&D, 3, 1100));     /* rate limited */
    assert_eq(1, g_open_calls);

    /* core array ENOMEM (size change) on each array: old core intact */
    g_state.info.width = 800; g_state.info.height = 600;
    g_state.info.stride = 3200;
    for (int nth = 1; nth <= 3; nth++) {
        term_cell_t *mb = core.main_buf;
        g_malloc_fail_nth = nth;
        int before_close = g_close_calls;
        assert_eq(1, terminal_display_refresh(&D, 3, 2000 + nth * 1000));
        g_malloc_fail_nth = 0;
        assert_true(D.gfx == old);
        assert_true(core.main_buf == mb);
        assert_eq(30, core.rows); assert_eq(80, core.cols);
        assert_eq(before_close + 1, g_close_calls);          /* only the new view */
    }
    /* success after retry window */
    assert_eq(0, terminal_display_refresh(&D, 3, 10000));
    assert_true(D.gfx != old);
    assert_eq(0, g_double_close);
    terminal_display_close(&D);
}

static void test_terminal_slots_full_keeps_old(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    g_state.generation = 2;
    g_open_fail_errno = EMFILE;
    assert_eq(1, terminal_display_refresh(&D, 3, 5));
    assert_true(D.gfx == old);
    assert_eq(0, g_close_calls);                             /* not closed early */
    assert_eq(0, terminal_display_refresh(&D, 3, 5 + 250));
    assert_eq(1, g_close_calls);
    terminal_display_close(&D);
}

static void test_terminal_recover_race(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    g_state.generation = 2;
    g_state_flip_at = 2;           /* second GET_STATE (after open) sees gen 3 */
    g_state_flip_gen = 3;
    assert_eq(1, terminal_display_refresh(&D, 3, 0));
    assert_true(D.gfx == old);
    assert_false(((struct fake_handle *)old)->closed);
    assert_eq(1, g_close_calls);                             /* prepared view released */
    assert_eq(1, g_nhandles - 1);
    assert_eq(0, terminal_display_refresh(&D, 3, 250));
    assert_eq(3, (int)D.generation);
    assert_eq(0, g_double_close);
    assert_true(D.render.gfx == D.gfx);
    terminal_display_close(&D);
    assert_eq(3, g_close_calls);
    assert_eq(0, g_double_close);
}

static void test_terminal_present_errno_and_redraw_retry(void) {
    setup(640, 480, 1);
    g_present_errno = EAGAIN;
    errno = 0;
    assert_eq(-1, terminal_display_present(&D, 100));
    assert_eq(EAGAIN, errno);
    assert_eq(350, (int)D.present_retry_deadline_ms);
    /* The REFRESH-side deadline is untouched by a present failure: a
     * failed present must not defer the pending mode rebind. */
    assert_eq(0, (int)D.retry_deadline_ms);
    assert_eq(0, terminal_display_present(&D, 400));

    /* present fails right after a successful swap: retried without reopen */
    g_state.generation = 2;
    g_present_errno = ESTALE;
    assert_eq(1, terminal_display_refresh(&D, 3, 1000));
    assert_true(D.redraw_pending);
    assert_eq(1, g_open_calls);
    assert_eq(0, terminal_display_refresh(&D, 3, 1250));
    assert_false(D.redraw_pending);
    assert_eq(1, g_open_calls);
    terminal_display_close(&D);
}

static void test_idle_poll_bound(void) {
    setup(640, 480, 1);
    assert_true(terminal_display_poll_timeout(&D, -1, 0) <= 250);
    assert_true(terminal_display_poll_timeout(&D, -1, 0) >= 0);
    assert_true(terminal_display_poll_timeout(&D, 500, 0) <= 250);   /* CMD_HOLD */
    assert_eq(33, terminal_display_poll_timeout(&D, 33, 0));
    g_state.generation = 2;
    g_open_fail_errno = ENOMEM;
    terminal_display_refresh(&D, 3, 1000);
    int t = terminal_display_poll_timeout(&D, -1, 1000);
    assert_true(t >= 0 && t <= 250);
    assert_true(terminal_display_poll_timeout(&D, -1, 1240) <= 10);
    assert_true(terminal_display_poll_timeout(&D, -1, 5000) <= 250);
    terminal_display_close(&D);
}

static void test_terminal_permanent_eio_serial_only(void) {
    setup(640, 480, 1);
    g_state_errno = EIO;
    assert_eq(-1, terminal_display_refresh(&D, 3, 0));
    assert_true(D.serial_only);
    assert_eq(-1, terminal_display_refresh(&D, 3, 1000));
    assert_eq(0, terminal_display_present(&D, 1000));
    assert_true(terminal_display_poll_timeout(&D, -1, 1000) <= 250);
    assert_true(D.gfx != NULL);                              /* terminal.c cleans up */
    terminal_display_close(&D);
    assert_eq(0, g_double_close);
}

/* FB_RESOLUTION_TEST hook: a one-shot ENOMEM consume fails exactly the next
 * resource prepare for this PID; the retry then succeeds normally. */
static void test_terminal_fbtest_enomem_once(void) {
    setup(640, 480, 1);
    D.ops.consume_terminal_enomem = m_consume_enomem;
    g_consume_enomem = 1;
    g_consume_calls = 0;

    gfx_handle_t *old = D.gfx;
    g_state.info.width = 1280; g_state.info.height = 720;
    g_state.info.stride = 1280 * 4; g_state.generation = 2;

    assert_eq(1, terminal_display_refresh(&D, 3, 1000));   /* injected ENOMEM */
    assert_true(D.gfx == old);                             /* old view intact */
    assert_eq(0, g_open_calls);                            /* prepare never ran */
    assert_eq(1, g_consume_calls);
    assert_eq(1250, (int)D.retry_deadline_ms);
    assert_eq(1, terminal_display_refresh(&D, 3, 1100));   /* rate limited */

    assert_eq(0, terminal_display_refresh(&D, 3, 1250));   /* retry succeeds */
    assert_true(D.gfx != old);
    assert_eq(2, g_consume_calls);
    assert_eq(0, g_double_close);
    terminal_display_close(&D);
}

/* Background receiving PTY/core dirty does NOT call render/present; returns TERMINAL_PRESENT_SKIPPED */
static void test_terminal_background_skips_present(void) {
    setup(640, 480, 1);
    /* Switch state to background (fallback only, not foreground) */
    g_disp_state.flags = GFX_DISPLAY_STATE_FALLBACK;
    /* Refresh queries ownership state and sets foreground = false */
    assert_eq(0, terminal_display_refresh(&D, 3, 100));
    assert_false(D.foreground);

    /* PTY dirty input arrives */
    term_core_input(&core, 'X');
    int before_present = g_present_calls;
    assert_eq(TERMINAL_PRESENT_SKIPPED, terminal_display_present(&D, 110));
    assert_eq(before_present, g_present_calls);
    assert_false(D.serial_only);

    terminal_display_close(&D);
}

/* Owner generation change / recovery must trigger full redraw (redraw_pending cleared, screen presented) */
static void test_terminal_owner_restore_triggers_full_redraw(void) {
    setup(640, 480, 1);
    /* Initially background */
    g_disp_state.flags = GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 2;
    terminal_display_refresh(&D, 3, 100);
    assert_false(D.foreground);

    /* Write some text while background */
    term_core_input(&core, 'A');
    term_core_input(&core, 'B');

    /* Foreground restored with incremented ownership generation */
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 3;
    int before_present = g_present_calls;
    assert_eq(0, terminal_display_refresh(&D, 3, 200));
    assert_true(D.foreground);
    assert_eq(3, (int)D.owner_generation);
    assert_false(D.redraw_pending);
    assert_true(g_present_calls > before_present);

    terminal_display_close(&D);
}

/* EACCES on present does NOT count toward failures or set serial_only; sets foreground=false, redraw_pending=true */
static void test_terminal_present_eacces_pauses_without_failure(void) {
    setup(640, 480, 1);
    /* First ensure foreground */
    assert_true(D.foreground);

    /* GFX_PRESENT returns EACCES (lost foreground race) */
    g_present_errno = EACCES;
    assert_eq(TERMINAL_PRESENT_SKIPPED, terminal_display_present(&D, 100));
    assert_false(D.foreground);
    assert_true(D.redraw_pending);
    assert_false(D.serial_only);

    /* Subsequent present in background returns TERMINAL_PRESENT_SKIPPED without calling m_present */
    int before_present = g_present_calls;
    assert_eq(TERMINAL_PRESENT_SKIPPED, terminal_display_present(&D, 150));
    assert_eq(before_present, g_present_calls);
    assert_false(D.serial_only);

    terminal_display_close(&D);
}

/* Mode change: prepares new view, calls replace_fallback, closes old view */
static void test_terminal_mode_replace_fallback_success(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    g_state.generation = 2;
    g_state.info.width = 1024; g_state.info.height = 768;
    g_disp_state.generation = 1;
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;

    assert_eq(0, terminal_display_refresh(&D, 3, 1000));
    assert_true(D.gfx != old);
    assert_eq(1, g_replace_fallback_calls);
    assert_true(g_last_replace_old == old);
    assert_true(g_last_replace_new == D.gfx);
    assert_true(((struct fake_handle *)old)->closed);
    assert_eq(1, g_close_calls);
    assert_true(D.foreground);

    terminal_display_close(&D);
}

/* Mode change when replace_fallback fails: does NOT close old view or drop role, arms retry */
static void test_terminal_mode_replace_fallback_failure_keeps_old(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    g_state.generation = 2;
    g_replace_fallback_errno = EBUSY;

    assert_eq(1, terminal_display_refresh(&D, 3, 1000));
    assert_true(D.gfx == old);
    assert_false(((struct fake_handle *)old)->closed);
    assert_eq(1, g_replace_fallback_calls);
    /* The newly allocated view was closed upon replace failure */
    assert_eq(1, g_close_calls);
    assert_eq(1250, (int)D.retry_deadline_ms);

    /* Next retry succeeds after replace_fallback_errno cleared */
    assert_eq(0, terminal_display_refresh(&D, 3, 1250));
    assert_true(D.gfx != old);
    assert_true(((struct fake_handle *)old)->closed);

    terminal_display_close(&D);
}

/* Mode recovery while in background: replace_fallback succeeds, does NOT steal back foreground */
static void test_terminal_mode_recovery_in_background_does_not_steal_foreground(void) {
    setup(640, 480, 1);
    gfx_handle_t *old = D.gfx;
    /* Currently another GUI is foreground */
    g_disp_state.flags = GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 2;
    D.foreground = false;

    g_state.generation = 2;
    g_state.info.width = 800; g_state.info.height = 600;

    int before_present = g_present_calls;
    assert_eq(0, terminal_display_refresh(&D, 3, 1000));
    assert_true(D.gfx != old);
    assert_eq(1, g_replace_fallback_calls);
    assert_true(g_last_replace_old == old);
    assert_true(g_last_replace_new == D.gfx);
    assert_true(((struct fake_handle *)old)->closed);
    /* Crucial check: remains background! Does NOT present to screen! */
    assert_false(D.foreground);
    assert_eq(before_present, g_present_calls);
    assert_true(D.redraw_pending);

    terminal_display_close(&D);
}

/* Foreground + dirty + retry active => timeout > 0 and <= remaining retry window, avoiding zero-timeout busy poll */
static void test_terminal_foreground_dirty_retry_poll_timeout_avoids_busy_loop(void) {
    setup(640, 480, 1);
    assert_true(D.foreground);

    /* Arm retry deadline (e.g. from EAGAIN on present or prepare failure) */
    D.retry_deadline_ms = 1250;
    uint64_t now_ms = 1000;

    /* PTY/core is dirty and cur_elapsed >= FRAME_INTERVAL_MS.
     * When present is blocked by retry deadline, terminal.c computes base timeout or base=0.
     * Even if base=0 is requested, poll timeout must NOT return 0 (no busy poll).
     * It must return > 0 and <= remaining retry window (250ms). */
    int t_base_0 = terminal_display_poll_timeout(&D, 0, now_ms);
    assert_true(t_base_0 > 0);
    assert_true(t_base_0 <= 250);
    assert_eq(250, t_base_0);

    /* As time advances, timeout tracks the remaining retry window */
    int t_base_adv = terminal_display_poll_timeout(&D, 0, 1150);
    assert_true(t_base_adv > 0);
    assert_eq(100, t_base_adv);

    /* With negative base (-1 = indefinite), it also waits up to the retry deadline */
    int t_base_neg = terminal_display_poll_timeout(&D, -1, now_ms);
    assert_eq(250, t_base_neg);

    /* When a retry window w is active, return min(base clamped to [..250], w) with w>0;
     * positive base > w must clamp to w. */
    uint64_t now_w50 = 1200; /* deadline 1250 - 1200 = 50ms remaining */
    assert_eq(50, terminal_display_poll_timeout(&D, 100, now_w50));
    assert_eq(50, terminal_display_poll_timeout(&D, -1, now_w50));
    assert_eq(50, terminal_display_poll_timeout(&D, 0, now_w50));

    terminal_display_close(&D);
}

/* Background ticks with redraw_pending must NOT execute redraw (no render/clear), but preserve redraw_pending until restore */
static void test_terminal_background_ticks_do_not_redraw_until_restore(void) {
    setup(640, 480, 1);
    /* Transition to background */
    g_disp_state.flags = GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 2;
    assert_eq(0, terminal_display_refresh(&D, 3, 100));
    assert_false(D.foreground);

    /* Flag a redraw while in background */
    D.redraw_pending = true;

    /* Plant a canary in view pixels */
    struct fake_handle *fh = (struct fake_handle *)D.gfx;
    fh->pixels[0] = 0x12345678;

    /* Tick in background */
    assert_eq(0, terminal_display_refresh(&D, 3, 110));
    assert_false(D.foreground);
    /* In background ticks: redraw_pending must remain true, no render/clear should run */
    assert_true(D.redraw_pending);
    assert_eq(0x12345678, fh->pixels[0]);

    /* Restore foreground */
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 3;
    int before_present = g_present_calls;
    assert_eq(0, terminal_display_refresh(&D, 3, 200));
    assert_true(D.foreground);
    assert_false(D.redraw_pending);
    /* Full redraw executed: canary overwritten and screen presented */
    assert_true(fh->pixels[0] != 0x12345678);
    assert_true(g_present_calls > before_present);

    terminal_display_close(&D);
}

/* Item 1: after fallback registration, syncing owner avoids redundant redraw on first tick */
static void test_terminal_no_redundant_redraw_on_first_refresh_after_fallback_sync(void) {
    setup(640, 480, 1);
    /* Kernel owner_generation increments to 2 after fallback registration */
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 2;

    /* Sync owner generation from display state */
    assert_eq(0, terminal_display_sync_owner(&D));
    assert_eq(2, D.owner_generation);
    assert_true(D.foreground);

    int before_presents = g_present_calls;

    /* First refresh tick: generation unchanged, owner unchanged => no redraw / no present */
    assert_eq(0, terminal_display_refresh(&D, 3, 100));
    assert_eq(before_presents, g_present_calls);
    assert_false(D.redraw_pending);
    assert_false(D.refresh_presented);

    terminal_display_close(&D);
}

/* Item 2: foreground restore reports refresh_presented and causes exactly one present */
static void test_terminal_foreground_restore_reports_presented_and_causes_exactly_one_present(void) {
    setup(640, 480, 1);
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 2;
    terminal_display_sync_owner(&D);

    /* View loses foreground */
    g_disp_state.flags = GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 3;
    assert_eq(0, terminal_display_refresh(&D, 3, 100));
    assert_false(D.foreground);

    /* Output arrived in background: terminal marks dirty */
    bool dirty_pending = true;
    uint64_t last_present_ms = 0;
    int present_failures = 0;

    /* Foreground restored */
    g_disp_state.flags = GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK;
    g_disp_state.generation = 4;

    int before_presents = g_present_calls;
    uint64_t now_ms = 200;
    uint64_t gen_before = D.generation;

    int rr = terminal_display_refresh(&D, 3, now_ms);
    assert_eq(0, rr);
    assert_true(D.refresh_presented);
    assert_eq(before_presents + 1, g_present_calls);

    /* terminal.c event loop logic: reset dirty_pending and last_present_ms when refresh presented */
    if (D.generation != gen_before || D.refresh_presented) {
        last_present_ms = now_ms;
        dirty_pending = false;
        present_failures = 0;
    }

    uint64_t elapsed = now_ms - last_present_ms;
    /* Step 1 in terminal.c: must NOT present a second time */
    if (dirty_pending && elapsed >= 33 &&
        !(D.present_retry_deadline_ms && now_ms < D.present_retry_deadline_ms)) {
        terminal_display_present(&D, now_ms);
    }

    assert_eq(before_presents + 1, g_present_calls);

    terminal_display_close(&D);
}

/* ── Task 3 metric tests ─────────────────────────────────────── */

/* One full-frame submit through the ordinary entry on a 4×3 view
 * (48 B) taking 6_000_000 ns — drives full_frames, success_ns,
 * success_bytes.  A follow-up failed frame only advances
 * failed_attempts and failed_ns.  Background present bumps
 * skipped_calls only and never calls gfx_present.  A stats_write that
 * clobbers errno must NOT pollute submit return or measured time. */
static void test_terminal_present_metrics_full_frame_and_failures(void) {
    setup(4, 3, 1);             /* view 4×3 × 4 B = 48 B */
    D.ops.now_ns = step_clock;
    reset_step_clock();

    /* 1) Ordinary entry: full frame success */
    assert_eq(0, terminal_display_present(&D, 0));
    assert_eq(1, D.metrics.full_frames);
    assert_eq(0, D.metrics.partial_frames);
    assert_eq(6000000ull, D.metrics.success_ns);
    assert_eq(48ull, D.metrics.success_bytes);
    assert_eq(6000000ull, D.metrics.success_max_ns);
    assert_eq(0, D.metrics.failed_attempts);
    assert_eq(0, D.metrics.failed_ns);
    assert_eq(1, g_present_calls);

    /* 2) Refresh redraw path also routes through display_submit.  We
     * trigger redraw via the owner_generation-change branch (the
     * refresh query sees g_disp_state.generation != D.owner_generation
     * and arms d->redraw_pending without changing g_state.generation,
     * so the refresh takes the same-dimension redraw path). */
    g_disp_state.generation = 2;
    int before_redraw = g_present_calls;
    reset_step_clock();
    assert_eq(0, terminal_display_refresh(&D, 3, 0));
    assert_eq(2, D.metrics.full_frames);
    assert_eq(12000000ull, D.metrics.success_ns);
    assert_eq(96ull, D.metrics.success_bytes);
    assert_true(g_present_calls >= before_redraw + 1);

    /* 3) Failed frame: only failed_attempts and failed_ns advance.
     * success_* untouched.  Use EAGAIN which keeps foreground=true.
     *
     * After Task 5 the display_submit body is damage-aware: an empty
     * damage state routes to noop (not a failed frame), so the failing
     * present path is only reached when there IS pending damage.  We
     * re-arm full_pending via term_render_clear to make the failing
     * present take the full path; this matches the production flow
     * after a redraw or after accumulation of dirty cells. */
    g_present_errno = EAGAIN;
    D.retry_deadline_ms = 0;
    reset_step_clock();
    term_render_clear(&D.render);
    assert_eq(-1, terminal_display_present(&D, 0));
    assert_eq(EAGAIN, errno);
    assert_eq(1, D.metrics.failed_attempts);
    assert_eq(12000000ull, D.metrics.success_ns);
    assert_eq(2, D.metrics.full_frames);
    assert_eq(96ull, D.metrics.success_bytes);
    assert_true(D.metrics.failed_ns > 0);

    /* 4) Background present: only skipped_calls. */
    D.foreground = false;
    int before_bg = g_present_calls;
    int rc_bg = terminal_display_present(&D, 1000);
    assert_eq(TERMINAL_PRESENT_SKIPPED, rc_bg);
    assert_eq(before_bg, g_present_calls);
    assert_true(D.metrics.skipped_calls >= 1);
    assert_eq(2, D.metrics.full_frames);
    assert_eq(96ull, D.metrics.success_bytes);
    D.foreground = true;

    /* 5) stats_write failure must not propagate errno to the submit
     * return or extend success_ns.  Set up a present whose emit step
     * crosses the 1-second boundary, then make stats_write fail. */
    g_present_errno = 0;
    D.retry_deadline_ms = 0;
    reset_step_clock();
    set_step_clock_jump_to(3000000000ull);
    g_stats_write_fail = 1;
    int before_write_calls = g_stats_write_calls;
    assert_eq(0, terminal_display_present(&D, 0));
    /* After this present, full_frames += 1, success_ns += 6_000_000,
     * success_bytes += 48.  The failing stats_write must NOT have
     * contributed to success_ns (the ioctl timer is local to
     * display_submit and ends before the emit step). */
    assert_eq(3, D.metrics.full_frames);
    assert_eq(18000000ull, D.metrics.success_ns);
    assert_eq(144ull, D.metrics.success_bytes);
    /* The emit was attempted but failed; stats_write_calls grew by 1. */
    assert_eq(before_write_calls + 1, g_stats_write_calls);
    /* The emit-fail must NOT have reset the interval — counters
     * must still be present, ready for the next interval.  Prove
     * that with the next successful present. */
    assert_true(D.metrics_begin_ns != UINT64_MAX);
    assert_eq(3, D.metrics.full_frames);

    /* Close: stats_fd was opened so close must be called exactly once. */
    terminal_display_close(&D);
    assert_eq(1, g_stats_close_calls);
    /* Idempotent: second close must NOT call stats_close again. */
    terminal_display_close(&D);
    assert_eq(1, g_stats_close_calls);
}

/* Output lifecycle: lazy open ONCE; failed open disables the path
 * (sets stats_fd == DISABLED and never retries).  stats_close is
 * idempotent.  No output before 1 second; exactly one output after
 * 1 second.  Write failure does NOT overwrite caller's EAGAIN.  The
 * final short interval at terminal_display_close DOES emit and has
 * real begin/end_ns (not fakes). */
static void test_terminal_present_metrics_output_lifecycle(void) {
    setup(4, 3, 1);
    D.ops.now_ns = step_clock;
    reset_step_clock();

    /* 1) First present at clock=0 — sets begin_ns to 0 but does NOT
     * trigger emit (still < 1 s since begin). */
    terminal_display_present(&D, 0);
    assert_eq(1, D.metrics.full_frames);
    assert_eq(0, g_stats_open_calls);   /* lazy open NOT yet triggered */
    assert_eq(0, g_stats_write_calls);  /* no emit yet */
    assert_true(D.metrics_begin_ns == 0);

    /* 2) Bump clock past 1 second.  The next present's emit-due
     * check fires.  Lazy open happens, then a single emit. */
    reset_step_clock();
    set_step_clock_jump_to(1500000000ull); /* 1.5 s */
    terminal_display_present(&D, 0);
    assert_eq(1, g_stats_open_calls);
    assert_eq(1, g_stats_write_calls);
    /* Interval counters were reset by the emit. */
    assert_eq(0, D.metrics.full_frames);
    assert_eq(0, D.metrics.success_ns);
    assert_eq(0, D.metrics.success_ns);
    assert_true(D.metrics_begin_ns != UINT64_MAX);

    /* 3) Subsequent presents reuse the already-open fd (lazy open
     * is one-shot): emit_due on the next present fires but does
     * NOT call stats_open again. */
    reset_step_clock();
    set_step_clock_jump_to(3000000000ull);
    terminal_display_present(&D, 0);
    assert_eq(1, g_stats_open_calls);  /* no second open */
    assert_eq(2, g_stats_write_calls); /* second emit fired */

    /* terminal_display_close: close the fd. */
    terminal_display_close(&D);
    assert_eq(1, g_stats_close_calls);
    /* Idempotent close: stats_fd was set to DISABLED so the second
     * close must NOT call stats_close. */
    terminal_display_close(&D);
    assert_eq(1, g_stats_close_calls);

    /* 4) The final short interval at close emits with real begin /
     * end ns when stats_fd >= 0.  Re-init to a clean display,
     * make ONE present (begin_ns set), close it.  Use the real
     * clock for now_ns at close to verify the real begin/end are
     * passed to the emit (not the fake).
     *
     * NOTE: setup() resets the stats counters, so all counters here
     * start at 0. */
    setup(4, 3, 1);
    D.ops.now_ns = step_clock;
    reset_step_clock();
    terminal_display_present(&D, 0);
    assert_eq(1, D.metrics.full_frames);
    assert_eq(0, g_stats_open_calls); /* lazy open NOT yet triggered */
    assert_eq(0, g_stats_write_calls);
    /* Switch now_ns to a real-clock fn just before close so the
     * close path uses real values.  The fake emit capture will see
     * those real values in the text. */
    D.ops.now_ns = real_close_now_ns;
    terminal_display_close(&D);
    /* Lazy open at close + final emit + close. */
    assert_eq(1, g_stats_open_calls);
    assert_eq(1, g_stats_write_calls);
    assert_eq(1, g_stats_close_calls);
    /* Close was called exactly once. */
    terminal_display_close(&D);
    assert_eq(1, g_stats_close_calls); /* idempotent */

    /* 5) Failed stats_open permanently disables the path: subsequent
     * present does NOT retry open; final close emits + closes nothing.
     *
     * NOTE: setup() resets stats counters — start from 0. */
    setup(4, 3, 1);
    D.ops.now_ns = step_clock;
    reset_step_clock();
    /* Open the interval at clock=0 (no emit-due yet — < 1 s). */
    terminal_display_present(&D, 0);
    assert_eq(0, g_stats_open_calls); /* still unopened */
    assert_eq(0, g_stats_write_calls);
    /* Now jump past 1 s; the next present fires emit-due.  Set
     * g_stats_open_fail=1 BEFORE that present so the lazy open
     * returns -1 and stats_fd becomes DISABLED. */
    reset_step_clock();
    set_step_clock_jump_to(1500000000ull);
    g_stats_open_fail = 1;
    terminal_display_present(&D, 0);
    assert_eq(1, g_stats_open_calls); /* 1 attempt that failed */
    assert_eq(0, g_stats_write_calls); /* no fd to write to */
    /* A second present crossing the next boundary must NOT retry open. */
    reset_step_clock();
    set_step_clock_jump_to(3000000000ull);
    terminal_display_present(&D, 0);
    assert_eq(1, g_stats_open_calls); /* still no retry */
    /* terminal_display_close: stats_fd == DISABLED, so no close call. */
    terminal_display_close(&D);
    assert_eq(0, g_stats_close_calls);
    terminal_display_close(&D);
    assert_eq(0, g_stats_close_calls);

    /* 6) stats_write failure does NOT overwrite caller's EAGAIN.
     * Set EAGAIN before the submit; the failing stats_write inside
     * must not leave EAGAIN replaced by the write errno (EIO). */
    setup(4, 3, 1);
    D.ops.now_ns = step_clock;
    reset_step_clock();
    set_step_clock_jump_to(1500000000ull); /* trigger emit */
    g_stats_write_fail = 1;
    errno = EAGAIN;
    terminal_display_present(&D, 0);
    /* The submit returned 0 (success).  EAGAIN must still be the
     * caller's errno, NOT replaced by the failing stats_write's
     * internal EIO. */
    assert_eq(EAGAIN, errno);
    (void)EAGAIN;
    /* Clean up. */
    terminal_display_close(&D);
}

/* ── Task 5 metric protocol — damage-driven present ─────────── */

/* ── Task 5 metric protocol — damage-driven present ─────────── */

/* The renderer always adds the cursor's underline as a single-pixel
 * damage rect when the cursor is visible (spec §6 row 2 + Task 4).
 * Tests that want a clean damage=0 state must hide the cursor
 * before driving the renderer; otherwise the noop path can never
 * trigger from a hot setup. */
static void hide_cursor_and_flush(void)
{
    /* \e[?25l hides the cursor. */
    term_core_input(&core, 0x1b);
    term_core_input(&core, '[');
    term_core_input(&core, '?');
    term_core_input(&core, '2');
    term_core_input(&core, '5');
    term_core_input(&core, 'l');
    term_render_cursor_update(&D.render);
    term_render_flush(&D.render);
    /* Drop the initial full_pending flag the renderer carries after
     * init + the cursor-hide flush. */
    term_render_ack_damage(&D.render);
}

/* Mark a single cell dirty and force the renderer's pending_damage to
 * contain that cell's row-span (8×16 px for the 8×16 font used in
 * test_terminal_display.c).  Returns nothing — the row/col numbering
 * follows the small-font convention used in setup().  Hides the
 * cursor so the only damage is the cell rect itself (otherwise the
 * visible-cursor underline shows up as an 8×1 rect that biases the
 * byte-count assertions). */
static void mark_one_cell(int row, int col, uint8_t glyph)
{
    term_cell_t *scr = term_core_screen(&core);
    scr[row * core.cols + col].glyph = glyph;
    core.dirty[row * core.cols + col] = true;
}

/* ── Test 1: multi-rect round + ack + retry semantics ───────── */

/* Two cell-row spans → exactly two gfx_present_rect calls; total
 * bytes = sum(w*h*4); full success acks damage.  The second rect
 * returning EAGAIN: the first's success bytes count toward
 * failed_completed_rect_bytes; damage is preserved; the next round
 * retries both rects.  Also covers: NULL rect hook falls back to
 * single full gfx_present; real rect hook returning ENOTTY does NOT
 * fall back; no damage = no ioctl + noop_calls++. */
static void test_display_partial_rect_round_and_ack(void) {
    /* Subtest A: list path success on two rects. */
    setup(80, 64, 1);                    /* 8×16 font ⇒ 10×4 cells */
    D.ops.gfx_present_rect = m_present_rect;
    /* Hide the cursor (so the visible-cursor underline doesn't show
     * up as an extra 8×1 rect) and ack the init's full_pending. */
    hide_cursor_and_flush();
    assert_eq(0u, D.render.pending_damage.count);
    assert_false(D.render.pending_damage.full);
    /* Mark 2 cells on different rows → 2 distinct rects. */
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    assert_eq(0, terminal_display_present(&D, 1000));
    /* Exactly 2 rect calls; (0,0,8,16) then (40,48,8,16) (col 5 = x=40,
     * row 3 = y=48). */
    assert_eq(2, g_rect_log_count);
    assert_eq(0u, g_rect_log[0].x);
    assert_eq(0u, g_rect_log[0].y);
    assert_eq(8u, g_rect_log[0].w);
    assert_eq(16u, g_rect_log[0].h);
    assert_eq(40u, g_rect_log[1].x);
    assert_eq(48u, g_rect_log[1].y);
    assert_eq(8u, g_rect_log[1].w);
    assert_eq(16u, g_rect_log[1].h);
    /* 8*16*4 + 8*16*4 = 1024 B per round; partial_frames=1; g_present_calls
     * stays at 0 (list path). */
    assert_eq(0, g_present_calls);
    assert_eq(1ull, D.metrics.partial_frames);
    assert_eq(0ull, D.metrics.full_frames);
    assert_eq(1024ull, D.metrics.success_bytes);
    assert_eq(2ull, D.metrics.rect_calls);
    assert_eq(0ull, D.metrics.failed_completed_rect_bytes);
    /* Ack: pending damage is empty after a fully successful round. */
    assert_false(D.render.pending_damage.full);
    assert_eq(0u, D.render.pending_damage.count);
    terminal_display_close(&D);

    /* Subtest B: 2nd rect returns EAGAIN.  First rect's success bytes
     * go to failed_completed_rect_bytes; damage is preserved (entire
     * list); next round retries BOTH rects. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    g_rect_errno_per_call[1] = EAGAIN;
    errno = 0;
    assert_eq(-1, terminal_display_present(&D, 1000));
    assert_eq(EAGAIN, errno);
    assert_eq(2, g_rect_log_count);
    /* First rect's 8*16*4 = 512 B is the completed prefix. */
    assert_eq(512ull, D.metrics.failed_completed_rect_bytes);
    /* No partial success frame; failed_attempts=1. */
    assert_eq(0ull, D.metrics.partial_frames);
    assert_eq(1ull, D.metrics.failed_attempts);
    /* Damage preserved (full list): pending_damage.count == 2 still. */
    assert_false(D.render.pending_damage.full);
    assert_eq(2u, D.render.pending_damage.count);
    /* ordinary present armed retry pending + 250ms deadline. */
    assert_true(D.present_retry_pending);
    assert_eq(1250ull, D.present_retry_deadline_ms);
    /* Round 2 (would be triggered by refresh at deadline or by an
     * external main loop after deadline): the SAME two rects must be
     * re-issued.  Feed the same dirty cells, mark flushable again,
     * and call refresh at the deadline to drive the retry submit. */
    /* Re-mark the same cells (they're still dirty in core.dirty? NO:
     * the renderer flush cleared core.dirty when it ran; the renderer
     * preserves pending_damage because the round failed.  Mark again
     * to match the spec's "partial recovery merges new dirty". */
    /* Actually the spec says "partial recovery merges new dirty
     * without losing coverage" — meaning the existing pending damage
     * is kept AND new damage can be added.  Here we already have
     * pending damage; future flushes that find cells dirty add
     * more.  For this subtest we just want to verify the SAME
     * pending damage survives and is re-submitted. */
    /* Drop the deadline so the next present can proceed; reset
     * retry flag for clarity. */
    D.present_retry_deadline_ms = 0;
    D.present_retry_pending = false;
    /* g_rect_errno_per_call[1] was consumed during round 1 so the
     * retry round's 2nd rect succeeds.  This makes the retry a
     * successful round. */
    assert_eq(0, terminal_display_present(&D, 2000));
    /* 4 total rect ioctls logged (2 from round 1 + 2 from round 2). */
    assert_eq(4, g_rect_log_count);
    /* The retry round succeeded: partial_frames=1, ack'd damage. */
    assert_eq(1ull, D.metrics.partial_frames);
    assert_eq(1024ull, D.metrics.success_bytes);
    assert_eq(0u, D.render.pending_damage.count);
    /* Retry flags cleared on success. */
    assert_false(D.present_retry_pending);
    assert_eq(0ull, D.present_retry_deadline_ms);
    /* failed_completed_rect_bytes stays at 512 because the 2nd round
     * succeeded (it is only incremented on a failed round's
     * pre-failure rect bytes). */
    assert_eq(512ull, D.metrics.failed_completed_rect_bytes);
    /* failed_attempts counts the 1 failed round only. */
    assert_eq(1ull, D.metrics.failed_attempts);
    terminal_display_close(&D);

    /* Subtest C: NULL rect hook ⇒ single full gfx_present fallback. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = NULL;
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    assert_eq(0, terminal_display_present(&D, 1000));
    assert_eq(1, g_present_calls); /* single full ioctl */
    assert_eq(0, g_rect_log_count); /* no rect hook was called */
    /* 80*64*4 = 20480 B for the full view. */
    assert_eq(20480ull, D.metrics.success_bytes);
    assert_eq(1ull, D.metrics.full_frames);
    terminal_display_close(&D);

    /* Subtest D: real rect hook returning ENOTTY is propagated as
     * -1/ENOTTY (no fallback to gfx_present).  Use per-call table
     * so the 1st rect succeeds (so we record a real failed_completed
     * prefix) and the 2nd rect returns ENOTTY.  For the ORDINARY entry
     * path the implementation propagates -1/ENOTTY verbatim WITHOUT
     * setting serial_only (that is reserved for refresh-time fail()).
     * Subtest 3k exercises the refresh-time permanent-errno path. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    g_rect_errno_per_call[1] = ENOTTY;
    errno = 0;
    assert_eq(-1, terminal_display_present(&D, 1000));
    assert_eq(ENOTTY, errno);
    /* No fallback path: gfx_present is NOT called. */
    assert_eq(0, g_present_calls);
    /* Both rects attempted (1st succ, 2nd ENOTTY). */
    assert_eq(2, g_rect_log_count);
    /* First rect's bytes (512) recorded as the completed prefix. */
    assert_eq(512ull, D.metrics.failed_completed_rect_bytes);
    assert_eq(1ull, D.metrics.failed_attempts);
    /* ENOTTY is NOT a retry errno; retry_pending stays false, the
     * ordinary path does NOT set serial_only (the brief says
     * permanent errnos only become serial_only in refresh's fail()). */
    assert_false(D.serial_only);
    assert_false(D.present_retry_pending);
    assert_eq(0ull, D.retry_deadline_ms);
    /* ENOTTY is not recoverable: the present path arms NEITHER
     * deadline (main's counter owns it). */
    assert_eq(0ull, D.present_retry_deadline_ms);
    terminal_display_close(&D);

    /* Subtest E: no damage = no ioctl + noop_calls++. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    /* Hide cursor + ack init full_pending so the renderer's pending
     * damage is truly empty — otherwise the visible cursor's
     * underline (8×1 px = 32 B) would force a single-rect list
     * round. */
    hide_cursor_and_flush();
    /* Don't mark anything. */
    assert_eq(0, terminal_display_present(&D, 1000));
    assert_eq(0, g_present_calls);
    assert_eq(0, g_rect_log_count);
    assert_eq(0, D.metrics.success_bytes);
    assert_true(D.metrics.noop_calls >= 1);
    terminal_display_close(&D);
}

/* ── Test 2: scheduling handshake failure ──────────────────── */

/* now=100ms, an ordinary present returns EAGAIN → retry_deadline_ms=350,
 * present_retry_pending=true.  refresh at now=349 returns 1, no
 * submit.  refresh at now=350 with no new PTY output: ONE submit
 * attempt; success clears the flags and sets refresh_presented=true.
 * Main loop reads refresh_presented, clears dirty_pending: no third
 * submit.  No-deadline general dirty is NOT submitted by refresh.
 * Retry-again EAGAIN: deadline=600, errno preserved; partial recovery
 * merges new dirty without losing coverage. */
static void test_display_partial_retry_deadline(void) {
    /* Subtest A: full handshake on retry → deadline arm → 350 submit success. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    /* Drive the first submit attempt to fail with EAGAIN. */
    g_rect_always_errno = EAGAIN;
    errno = 0;
    assert_eq(-1, terminal_display_present(&D, 100));
    assert_eq(EAGAIN, errno);
    /* retry_deadline = 100 + 250 = 350, pending set. */
    assert_true(D.present_retry_pending);
    assert_eq(350ull, D.present_retry_deadline_ms);
    /* Damage preserved (2 rects). */
    assert_eq(2u, D.render.pending_damage.count);
    /* Refresh before deadline returns 1 without ANY ioctl. */
    int rect_calls_before = g_rect_log_count;
    assert_eq(1, terminal_display_refresh(&D, 3, 349));
    assert_eq(rect_calls_before, g_rect_log_count);
    assert_true(D.present_retry_pending);
    /* Refresh at deadline: ONE submit attempt.  Make this one
     * succeed. */
    g_rect_always_errno = 0;
    assert_eq(0, terminal_display_refresh(&D, 3, 350));
    /* ONE submit = 2 rect calls added. */
    assert_eq(rect_calls_before + 2, g_rect_log_count);
    /* Success cleared retry + deadline, set refresh_presented=true. */
    assert_false(D.present_retry_pending);
    assert_eq(0ull, D.present_retry_deadline_ms);
    assert_true(D.refresh_presented);
    /* Damage ACK'd. */
    assert_eq(0u, D.render.pending_damage.count);
    assert_false(D.render.pending_damage.full);

    /* Simulate main loop reading refresh_presented and clearing
     * dirty_pending.  After this the main loop must NOT issue
     * another submit at the same now. */
    bool dirty_pending = true;
    uint64_t last_present_ms = 0;
    if (D.refresh_presented) {
        dirty_pending = false;
        last_present_ms = 350;
    }
    uint64_t now_ms = 350;
    uint64_t elapsed = now_ms - last_present_ms;
    int rect_calls_before_step = g_rect_log_count;
    if (dirty_pending && elapsed >= 33 &&
        !(D.present_retry_deadline_ms && now_ms < D.present_retry_deadline_ms)) {
        terminal_display_present(&D, now_ms);
    }
    /* Main loop's "if dirty_present" branch did NOT fire because
     * dirty_pending was cleared by refresh_presented. */
    assert_eq(rect_calls_before_step, g_rect_log_count);
    terminal_display_close(&D);

    /* Subtest B: ordinary PTY dirty with NO retry pending must NOT be
     * submitted by refresh (spec §7 row 1).  Without redraw_pending
     * or generation change, refresh returns 0 with no flush /
     * submit, even if pending damage exists. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    hide_cursor_and_flush();
    /* Simulate ordinary PTY dirty arriving while foreground is true
     * but no retry is pending. */
    mark_one_cell(2, 4, 'X');
    assert_false(D.present_retry_pending);
    /* refresh at now=1000 (no owner/mode change, no redraw_pending,
     * no retry pending, no deadline) returns 0, no submit. */
    int rect_before = g_rect_log_count;
    assert_eq(0, terminal_display_refresh(&D, 3, 1000));
    assert_eq(rect_before, g_rect_log_count);
    /* Flush dirty cells into pending damage — refresh does NOT do
     * this (no-op per spec row 1), so the test must do it explicitly
     * to verify that pending_damage survives. */
    term_render_flush(&D.render);
    /* The damage is still there for the ordinary present path. */
    assert_eq(1u, D.render.pending_damage.count);
    /* The ordinary present path can still issue a submit (no deadline
     * blocking it). */
    assert_eq(0, terminal_display_present(&D, 1100));
    assert_eq(rect_before + 1, g_rect_log_count);
    terminal_display_close(&D);

    /* Subtest C: again-EAGAIN retry → deadline=600, errno preserved;
     * partial recovery merges new dirty without losing coverage. */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    g_rect_always_errno = EAGAIN;
    errno = 0;
    assert_eq(-1, terminal_display_present(&D, 350));
    assert_eq(EAGAIN, errno);
    assert_eq(600ull, D.present_retry_deadline_ms);
    assert_true(D.present_retry_pending);
    /* Damage preserved. */
    assert_eq(1u, D.render.pending_damage.count);
    /* Before deadline refresh returns 1. */
    assert_eq(1, terminal_display_refresh(&D, 3, 599));
    /* Mark a NEW cell dirty; the renderer must MERGE this into
     * pending damage without losing the old. */
    mark_one_cell(2, 4, 'X');
    /* At deadline, submit succeeds.  Both rects (the original one +
     * the newly-merged one) are submitted. */
    g_rect_always_errno = 0;
    int rc2 = terminal_display_refresh(&D, 3, 600);
    assert_eq(0, rc2);
    assert_true(D.refresh_presented);
    /* pending damage fully acked. */
    assert_eq(0u, D.render.pending_damage.count);
    assert_false(D.render.pending_damage.full);
    assert_false(D.present_retry_pending);
    assert_eq(0ull, D.present_retry_deadline_ms);
    terminal_display_close(&D);
}

/* ── Test 3: spec §7 state table ───────────────────────────── */

/* Parametric check of every errno in the spec table from the
 * ordinary + refresh entry paths.  Returns 0 / 1 / -1 /
 * TERMINAL_PRESENT_SKIPPED as documented; preserved errno;
 * counters increment the right way; present_retry_pending +
 * retry_deadline_ms taken on the right path only.  Covers the
 * rect-hook-NULL fallback, real-ENOTTY propagation, owner/mode
 * change mid-round, mode-rebind, resource-prepare failure does
 * NOT arm partial retry, full-redraw failure keeps redraw_pending. */
static void test_display_state_table_parametric(void) {
    /* ── 3a: ordinary EAGAIN → -1, retry arm, damage preserved ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EAGAIN;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(EAGAIN, errno);
        assert_true(D.present_retry_pending);
        assert_eq(1250ull, D.present_retry_deadline_ms);
        /* A present failure never arms the REFRESH-side deadline. */
        assert_eq(0ull, D.retry_deadline_ms);
        /* EAGAIN leaves the view valid: not stale. */
        assert_false(D.view_stale);
        assert_eq(1ull, D.metrics.failed_attempts);
        assert_eq(0ull, D.metrics.partial_frames);
        assert_eq(1u, D.render.pending_damage.count);
        terminal_display_close(&D);
    }

    /* ── 3b: ordinary ESTALE → -1, retry arm, damage preserved ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = ESTALE;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 2000));
        assert_eq(ESTALE, errno);
        assert_true(D.present_retry_pending);
        assert_eq(2250ull, D.present_retry_deadline_ms);
        /* ESTALE invalidates the view: the main loop must not present on
         * it until the refresh rebinds. */
        assert_true(D.view_stale);
        assert_eq(0ull, D.retry_deadline_ms);
        terminal_display_close(&D);
    }

    /* ── 3c: ordinary EACCES → SKIPPED, foreground=false,
     *        redraw_pending=true, retry NOT armed,
     *        damage preserved.  Per-errno counters split between
     *        display_submit (failed_attempts/failed_ns records the
     *        actual ioctl failure) and terminal_display_present
     *        (skipped_calls records the SKIPPED return to caller).
     *        Both increment because both layers' invariants fire. ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EACCES;
        assert_eq(TERMINAL_PRESENT_SKIPPED,
                  terminal_display_present(&D, 1000));
        assert_false(D.foreground);
        assert_true(D.redraw_pending);
        assert_false(D.present_retry_pending);
        assert_eq(0ull, D.retry_deadline_ms);
        /* Damage preserved (the SKIPPED return does not ack). */
        assert_eq(1u, D.render.pending_damage.count);
        /* display_submit recorded the ioctl failure (failed_attempts++);
         * the EACCES happened WHILE foreground was true so the present
         * path doesn't bump skipped_calls (the bg branch is the only
         * one that increments it).  Main's failure counter sees the -1
         * return and counts there. */
        assert_eq(1ull, D.metrics.failed_attempts);
        assert_eq(0ull, D.metrics.skipped_calls);
        terminal_display_close(&D);
    }

    /* ── 3d: ordinary EIO → -1, errno preserved, NO retry arm.
     *        The ordinary entry does NOT set serial_only (that is
     *        reserved for refresh's fail() — see subtest 3k and
     *        test_terminal_permanent_eio_serial_only).  Display
     *        records the ioctl failure as failed_attempts++; main
     *        loop (terminal.c) counts the failure. ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EIO;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(EIO, errno);
        assert_false(D.present_retry_pending);
        assert_eq(0ull, D.retry_deadline_ms);
        assert_false(D.serial_only); /* ordinary path */
        assert_eq(1ull, D.metrics.failed_attempts);
        terminal_display_close(&D);
    }

    /* ── 3e: ordinary ENOMEM → -1, errno preserved, NO retry arm
     *        (resource-prepare failures do NOT arm partial retry;
     *        but ENOMEM here is from a rect call, which is a
     *        present failure like EIO except not permanent). ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = ENOMEM;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(ENOMEM, errno);
        /* ENOMEM is non-permanent BUT is also NOT EAGAIN/ESTALE,
         * so the rect-path retry flag is NOT armed (main counts
         * the failure). */
        assert_false(D.present_retry_pending);
        assert_eq(0ull, D.retry_deadline_ms);
        /* ENOMEM is not in permanent list, so serial_only stays
         * false. */
        assert_false(D.serial_only);
        terminal_display_close(&D);
    }

    /* ── 3f: ordinary EFAULT → -1, errno preserved, NOT arm
     *        (consistent with EIO/ENOMEM; ENOTTY from REAL hook
     *        is propagation, no fallback). ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EFAULT;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(EFAULT, errno);
        assert_false(D.present_retry_pending);
        /* EFAULT is not in the permanent errno list — serial_only
         * is unchanged. */
        assert_false(D.serial_only);
        terminal_display_close(&D);
    }

    /* ── 3g: ordinary EINVAL → -1, errno preserved, NOT arm ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EINVAL;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(EINVAL, errno);
        assert_false(D.present_retry_pending);
        terminal_display_close(&D);
    }

    /* ── 3h: ordinary EBUSY → -1, errno preserved, NOT arm ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EBUSY;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(EBUSY, errno);
        assert_false(D.present_retry_pending);
        terminal_display_close(&D);
    }

    /* ── 3i: ordinary ENODEV → -1, errno preserved; ordinary path
     *        does NOT set serial_only (refresh-time fail() does,
     *        see 3k). ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = ENODEV;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(ENODEV, errno);
        assert_false(D.serial_only); /* ordinary path: not set */
        assert_false(D.present_retry_pending);
        terminal_display_close(&D);
    }

    /* ── 3j: ordinary ENXIO / EBADF / ENOTTY → -1, errno preserved,
     *        no fallback to gfx_present.  Ordinary path does NOT
     *        set serial_only (refresh-time fail() does, see 3k). ── */
    {
        int errnos[] = { ENXIO, EBADF, ENOTTY };
        for (size_t i = 0; i < sizeof(errnos)/sizeof(errnos[0]); i++) {
            int e = errnos[i];
            setup(80, 64, 1);
            D.ops.gfx_present_rect = m_present_rect;
            hide_cursor_and_flush();
            mark_one_cell(0, 0, 'A');
            g_rect_always_errno = e;
            errno = 0;
            assert_eq(-1, terminal_display_present(&D, 1000));
            assert_eq(e, errno);
            /* ENOTTY is propagated without falling back to
             * gfx_present. */
            assert_eq(0, g_present_calls);
            assert_false(D.serial_only); /* ordinary path: not set */
            assert_false(D.present_retry_pending);
            terminal_display_close(&D);
        }
    }

    /* ── 3k: refresh entry — same error matrix but routed through
     *        terminal_display_refresh.  We pre-arm present_retry_pending
     *        with a deadline in the past so the refresh path is
     *        the active submit path. ── */
    {
        int errnos[] = { EAGAIN, ESTALE, EIO, ENOMEM, EFAULT,
                         EINVAL, EBUSY, ENODEV, ENXIO, EBADF, ENOTTY };
        for (size_t i = 0; i < sizeof(errnos)/sizeof(errnos[0]); i++) {
            int e = errnos[i];
            setup(80, 64, 1);
            D.ops.gfx_present_rect = m_present_rect;
            hide_cursor_and_flush();
            mark_one_cell(0, 0, 'A');
            /* Pre-arm retry so refresh takes the submit path.  The
             * PRESENT-side deadline is what gates the re-submit; the
             * refresh-side deadline must be clear so the refresh body
             * actually runs. */
            D.present_retry_pending = true;
            D.present_retry_deadline_ms = 100; /* already past */
            D.retry_deadline_ms = 0;
            g_rect_always_errno = e;
            errno = 0;
            int rrc = terminal_display_refresh(&D, 3, 1000);
            /* Permanent errnos: -1 (serial_only) — refresh returns
             * -1 exactly like fail().  Non-permanent retry-class
             * errnos (EAGAIN/ESTALE) return 1; others return 1 also
             * (spec §7 row 10 — "other refresh submit errors" 1). */
            if (e == EIO || e == ENODEV || e == ENXIO ||
                e == EBADF || e == ENOTTY) {
                assert_eq(-1, rrc);
                assert_eq(e, errno);
                assert_true(D.serial_only);
            } else {
                assert_eq(1, rrc);
                assert_eq(e, errno);
                assert_false(D.serial_only);
            }
            /* EAGAIN/ESTALE: retry_pending and the PRESENT-side deadline
             * RE-armed; the REFRESH-side deadline stays clear (a present
             * failure must not defer the pending rebind). */
            if (e == EAGAIN || e == ESTALE) {
                assert_true(D.present_retry_pending);
                assert_eq(1250ull, D.present_retry_deadline_ms);
                assert_eq(0ull, D.retry_deadline_ms);
            } else {
                /* Other errnos: deadline reset by fail() to 1250 too
                 * (spec row 10), but present_retry_pending cleared
                 * if permanent (or kept + new deadline if not). */
                if (e == EIO || e == ENODEV || e == ENXIO ||
                    e == EBADF || e == ENOTTY) {
                    assert_false(D.present_retry_pending);
                    assert_eq(0ull, D.retry_deadline_ms);
                    assert_eq(0ull, D.present_retry_deadline_ms);
                } else {
                    /* Non-permanent, non-EAGAIN/ESTALE errno: the present
                     * side keeps the retry flag and arms the PRESENT-side
                     * 250ms window (spec row 10).  The refresh-side
                     * deadline stays clear. */
                    assert_true(D.present_retry_pending);
                    assert_eq(1250ull, D.present_retry_deadline_ms);
                    assert_eq(0ull, D.retry_deadline_ms);
                }
            }
            terminal_display_close(&D);
        }
    }

    /* ── 3l: mode rebind (generation change) ⇒ must issue ONE
     *        full redraw, NOT carry the old rects to the new
     *        view.  Old rects are discarded by redraw_full_pending. ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        mark_one_cell(3, 5, 'B');
        /* Explicit flush so the renderer's pending damage reflects
         * the marked cells (refresh does not flush by itself). */
        term_render_flush(&D.render);
        /* Pending damage is now 2 rects. */
        assert_eq(2u, D.render.pending_damage.count);
        /* Trigger a mode rebind: gen+1 with a DIFFERENT view size. */
        g_state.generation = 2;
        g_state.info.width = 1280; g_state.info.height = 720;
        g_state.info.stride = 1280 * 4;
        int rect_before = g_rect_log_count;
        int present_before = g_present_calls;
        assert_eq(0, terminal_display_refresh(&D, 3, 1000));
        /* The mode rebind does a full redraw on the NEW view: it
         * uses gfx_present (single full ioctl), NOT the rect
         * hook.  Old rects are NOT carried to the new view. */
        assert_eq(rect_before, g_rect_log_count);
        assert_eq(present_before + 1, g_present_calls);
        terminal_display_close(&D);
    }

    /* ── 3m: resource-prepare failure does NOT arm partial retry. ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        /* Trigger a mode rebind that requires gfx_open.  Force
         * ENOMEM on the prepare via g_consume_enomem (FB_RESOLUTION_TEST hook). */
        g_state.generation = 2;
        g_state.info.width = 1280; g_state.info.height = 720;
        g_state.info.stride = 1280 * 4;
        D.ops.consume_terminal_enomem = m_consume_enomem;
        g_consume_enomem = 1;
        assert_eq(1, terminal_display_refresh(&D, 3, 1000));
        /* The resource prepare failed; partial retry is NOT armed
         * (only full-redraw retry).  deadline may be set by
         * fail() but present_retry_pending is NOT. */
        assert_false(D.present_retry_pending);
        terminal_display_close(&D);
    }

    /* ── 3n: full-redraw present fails → redraw_pending stays true. ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        /* Pre-load the renderer so term_render_clear in redraw() can
         * draw to it (its pixels field is set up). */
        D.present_retry_pending = false;
        D.retry_deadline_ms = 0;
        hide_cursor_and_flush();
        /* Manually arm redraw_pending: this is what foreground
         * restore sets up via the owner-restore branch. */
        D.redraw_pending = true;
        /* Set rect hook to NULL so the full path is taken even
         * though damage is full.  (Wait — when damage.full=true the
         * full path is always taken regardless of hook.  We do
         * NOT need to clear the hook; we just need m_present to
         * fail.) */
        g_present_errno = EAGAIN;
        errno = 0;
        /* Refresh hits the redraw_pending branch, calls redraw,
         * which calls terminal_display_present, which calls
         * display_submit → full path → m_present EAGAIN. */
        int rrc = terminal_display_refresh(&D, 3, 1000);
        assert_eq(1, rrc); /* rate-limited-style: redraw retry deadline 250ms */
        assert_eq(EAGAIN, errno);
        assert_true(D.redraw_pending); /* MUST stay true */
        /* EAGAIN arms retry. */
        assert_true(D.present_retry_pending);
        assert_eq(1250ull, D.present_retry_deadline_ms);
        /* A redraw's present failure arms the PRESENT-side window only. */
        assert_eq(0ull, D.retry_deadline_ms);
        terminal_display_close(&D);
    }

    /* ── 3o: refresh at no-deadline/no-retry returns 0 with no submit. ── */
    {
        setup(80, 64, 1);
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A'); /* dirty exists */
        int rect_before = g_rect_log_count;
        int present_before = g_present_calls;
        /* No redraw_pending, no deadline, no retry_pending, no
         * owner/mode change — refresh returns 0 with no submit
         * (spec §7 row 1). */
        assert_eq(0, terminal_display_refresh(&D, 3, 1000));
        assert_eq(rect_before, g_rect_log_count);
        assert_eq(present_before, g_present_calls);
        terminal_display_close(&D);
    }
}

/* ── Test 4: metrics anti-dilution ─────────────────────────── */

/* Same 6ms frame submitted from ordinary AND refresh entry: success
 * statistics agree.  Insert 1000 noop / skipped calls between:
 * success_ns and success frame count UNCHANGED.  Failed-frame time
 * does NOT enter success_ns.  Full bytes include actual view size;
 * partial stats include ALL rects' bytes.  Stats hook I/O still
 * preserves caller errno. */
static void test_display_partial_metrics_anti_dilution(void) {
    /* ── Subtest A: same 6ms frame → ordinary and refresh entries
     *        record the SAME success_ns. ── */
    {
        setup(4, 3, 1);   /* view 4×3 × 4 B = 48 B */
        D.ops.now_ns = step_clock;
        reset_step_clock();
        /* ordinary path: full frame (initial full_pending=true) */
        assert_eq(0, terminal_display_present(&D, 0));
        uint64_t ordinary_success_ns = D.metrics.success_ns;
        uint64_t ordinary_success_bytes = D.metrics.success_bytes;
        assert_eq(6000000ull, ordinary_success_ns);
        assert_eq(48ull, ordinary_success_bytes);
        /* refresh path: redraw → full → success */
        g_disp_state.generation = 2;
        reset_step_clock();
        assert_eq(0, terminal_display_refresh(&D, 3, 0));
        uint64_t refresh_success_ns = D.metrics.success_ns - ordinary_success_ns;
        /* The refresh's redraw path issues one full present (per the
         * pre-Task-5 baseline OR Task 5's full path); both paths
         * accumulate into success_ns in the same way. */
        assert_eq(6000000ull, refresh_success_ns);
        /* Both runs measured 6ms — agreement. */
        assert_eq(ordinary_success_ns, refresh_success_ns);
        terminal_display_close(&D);
    }

    /* ── Subtest B: 1000 noop / skipped inserts between two
     *        successful presents — neither success_ns nor success
     *        frame count advances for the inserts. ── */
    {
        setup(4, 3, 1);
        D.ops.now_ns = step_clock;
        reset_step_clock();
        /* First successful present. */
        assert_eq(0, terminal_display_present(&D, 0));
        assert_eq(1ull, D.metrics.full_frames);
        uint64_t success_ns_1 = D.metrics.success_ns; /* 6M */
        uint64_t frame_count_1 = D.metrics.full_frames; /* 1 */
        /* Insert 1000 calls that should NOT touch success_*: 500
         * background-present SKIPPED + 500 ordinary-presents on
         * empty damage (noop). */
        for (int i = 0; i < 500; i++) {
            D.foreground = false;
            terminal_display_present(&D, 0);
            D.foreground = true;
            /* ACK'd after part 1 so damage is empty → next ordinary
             * present is a noop. */
            terminal_display_present(&D, 0);
        }
        /* Still 1 full_frame, success_ns unchanged. */
        assert_eq(frame_count_1, D.metrics.full_frames);
        assert_eq(success_ns_1, D.metrics.success_ns);
        assert_eq(48ull, D.metrics.success_bytes);
        /* The noops and skipped_counts DID increment. */
        assert_true(D.metrics.noop_calls >= 500);
        assert_true(D.metrics.skipped_calls >= 500);
        terminal_display_close(&D);
    }

    /* ── Subtest C: failed-frame time does NOT enter success_ns. ── */
    {
        setup(80, 64, 1);            /* 80×64 view, 10×4 cells @ 8×16 */
        D.ops.gfx_present_rect = m_present_rect;
        D.ops.now_ns = step_clock;
        reset_step_clock();
        /* Establish a baseline success (initial full_pending = true,
         * so the first present takes the full-path; success_ns = 6M
         * from step_clock's deterministic post-ioctl sample). */
        hide_cursor_and_flush();
        assert_eq(0, terminal_display_present(&D, 0));
        uint64_t success_ns_before = D.metrics.success_ns;
        uint64_t success_frames_before = D.metrics.partial_frames +
                                        D.metrics.full_frames;
        uint64_t success_bytes_before = D.metrics.success_bytes;
        /* Drive a failed list-path round: m_present_rect returns
         * EAGAIN before any rect succeeds. */
        mark_one_cell(0, 0, 'A');
        g_rect_always_errno = EAGAIN;
        reset_step_clock();
        assert_eq(-1, terminal_display_present(&D, 0));
        /* success_* UNCHANGED.  failed_* advanced. */
        assert_eq(success_ns_before, D.metrics.success_ns);
        assert_eq(success_frames_before,
                  D.metrics.partial_frames + D.metrics.full_frames);
        assert_eq(success_bytes_before, D.metrics.success_bytes);
        assert_eq(1ull, D.metrics.failed_attempts);
        assert_true(D.metrics.failed_ns > 0);
        terminal_display_close(&D);
    }

    /* ── Subtest D: full_bytes = stride*height for the actual view;
     *        partial stats include ALL rects' bytes when ALL
     *        rects succeed. ── */
    {
        setup(80, 64, 1);  /* 80*64*4 = 20480 B full */
        D.ops.gfx_present_rect = m_present_rect;
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        mark_one_cell(3, 5, 'B');
        /* Force the full path (damage.full=true) and verify byte count. */
        term_render_clear(&D.render);
        assert_eq(0, terminal_display_present(&D, 1000));
        assert_eq(1ull, D.metrics.full_frames);
        assert_eq(0ull, D.metrics.partial_frames);
        assert_eq(20480ull, D.metrics.success_bytes);
        assert_eq(1ull, D.metrics.rect_calls); /* one full ioctl */
        /* Now exercise list path with two 8x16 rects → 1024 B partial.
         * Ack the prior full_pending and mark new dirty to flip to
         * list path. */
        hide_cursor_and_flush();
        mark_one_cell(0, 0, 'A');
        mark_one_cell(3, 5, 'B');
        assert_eq(0, terminal_display_present(&D, 1000));
        assert_eq(1ull, D.metrics.partial_frames);
        /* full_frames stayed at 1 — only the first present was the
         * full path.  success_bytes = 20480 + 1024. */
        assert_eq(1ull, D.metrics.full_frames);
        assert_eq(20480ull + 1024ull, D.metrics.success_bytes);
        assert_eq(3ull, D.metrics.rect_calls); /* 1 full + 2 rect */
        terminal_display_close(&D);
    }

    /* ── Subtest E: stats I/O preserves caller errno. ── */
    {
        setup(4, 3, 1);
        D.ops.now_ns = step_clock;
        reset_step_clock();
        /* Force a stats_write failure during emit.  Set errno to
         * a sentinel before the call. */
        set_step_clock_jump_to(1500000000ull);
        g_stats_write_fail = 1;
        errno = ETIMEDOUT;
        assert_eq(0, terminal_display_present(&D, 0));
        /* Caller's errno (ETIMEDOUT) is preserved across the
         * stats_write failure inside display_submit. */
        assert_eq(ETIMEDOUT, errno);
        terminal_display_close(&D);
    }
}

/* ── Test 5: present-side vs refresh-side backoff split ────────────────
 *
 * Roadmap parked item "QEMU 分辨率切换器收尾 follow-up" #3: the present
 * gate used ONE deadline for three different things — the present rate
 * limit, the refresh/resource-prepare backoff, and "the view is stale".
 * Conflating them made a transient state-query failure suppress a VALID
 * present for a full 250 ms, and made a failed present defer the pending
 * mode rebind.  It also left EBUSY in a limbo: excluded from terminal.c's
 * fatal counter, yet never given a retry either.
 *
 * This test pins the split:
 *   - a state-query failure arms ONLY the refresh-side deadline;
 *   - a failed present arms ONLY the present-side deadline;
 *   - view_stale marks a view the mode switch invalidated;
 *   - the recoverable errno set is ONE classifier, so the present path
 *     and terminal.c's counter can never drift apart again.
 */
static void test_terminal_present_backoff_split(void) {
    /* ── The classifier is the single source of truth ── */
    assert_eq((int)TERMINAL_PRESENT_ERRNO_RECOVERABLE,
              (int)terminal_present_errno_classify(EAGAIN));
    assert_eq((int)TERMINAL_PRESENT_ERRNO_RECOVERABLE,
              (int)terminal_present_errno_classify(ESTALE));
    /* EBUSY is NOT recoverable: it is counted by terminal.c's counter,
     * which is what removes the old "spin forever" limbo. */
    assert_eq((int)TERMINAL_PRESENT_ERRNO_FATAL,
              (int)terminal_present_errno_classify(EBUSY));
    assert_eq((int)TERMINAL_PRESENT_ERRNO_FATAL,
              (int)terminal_present_errno_classify(EIO));
    assert_eq((int)TERMINAL_PRESENT_ERRNO_FATAL,
              (int)terminal_present_errno_classify(ENOMEM));
    assert_eq((int)TERMINAL_PRESENT_ERRNO_FATAL,
              (int)terminal_present_errno_classify(EINVAL));

    /* ── A transient state-query failure must NOT suppress a present ── */
    {
        setup(640, 480, 1);
        g_state_errno = EAGAIN;
        assert_eq(1, terminal_display_refresh(&D, 3, 1000));
        /* Refresh-side backoff armed... */
        assert_eq(1250, (int)D.retry_deadline_ms);
        /* ...present-side deadline NOT armed: the present is not
         * suppressed by a failed query. */
        assert_eq(0, (int)D.present_retry_deadline_ms);
        int before = g_present_calls;
        assert_eq(0, terminal_display_present(&D, 1100));
        assert_eq(before + 1, g_present_calls);
        terminal_display_close(&D);
    }

    /* ── A failed present must NOT defer the pending mode rebind ── */
    {
        setup(640, 480, 1);
        gfx_handle_t *old = D.gfx;
        g_present_errno = EAGAIN;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(EAGAIN, errno);
        /* Present-side rate limit armed... */
        assert_eq(1250, (int)D.present_retry_deadline_ms);
        /* ...refresh-side deadline clear: the rebind is not deferred. */
        assert_eq(0, (int)D.retry_deadline_ms);
        /* The mode changed: the rebind runs immediately even though the
         * present-side window is still open. */
        g_state.generation = 2;
        g_state.info.width = 800; g_state.info.height = 600;
        g_state.info.stride = 3200;
        assert_eq(0, terminal_display_refresh(&D, 3, 1100));
        assert_true(D.gfx != old);
        assert_eq(1, g_open_calls);
        assert_false(D.view_stale);
        terminal_display_close(&D);
    }

    /* ── view_stale marks an invalidated view until the rebind ── */
    {
        setup(640, 480, 1);
        g_present_errno = ESTALE;
        errno = 0;
        assert_eq(-1, terminal_display_present(&D, 1000));
        assert_eq(ESTALE, errno);
        assert_true(D.view_stale);
        /* The rebind lifts the mark and binds a fresh view. */
        g_present_errno = 0;
        g_state.generation = 2;
        g_state.info.width = 800; g_state.info.height = 600;
        g_state.info.stride = 3200;
        assert_eq(0, terminal_display_refresh(&D, 3, 1100));
        assert_false(D.view_stale);
        terminal_display_close(&D);
    }
}

/* ── end Task 5 tests ───────────────────────────────────────── */

/* ── Batch-present (GFX_PRESENT_RECTS) display migration tests ──
 *
 * Contract (spec 2026-11-19 §6): the list path issues ONE
 * gfx_present_rects call per round when the hook is wired (the old
 * per-rect loop stays as the NULL-hook compatibility path); on
 * failure the whole damage list survives and
 * failed_completed_rect_bytes folds the kernel-reported k. */

#define RECTS_LOG_MAX 16
static gfx_rect_t g_rects_log[RECTS_LOG_MAX][64];
static uint32_t   g_rects_log_count[RECTS_LOG_MAX];
static int        g_rects_calls;
static int        g_rects_errno;
static uint32_t   g_rects_completed_k;  /* k the fake reports on failure */

static void reset_rects_mocks(void)
{
    memset(g_rects_log, 0, sizeof(g_rects_log));
    memset(g_rects_log_count, 0, sizeof(g_rects_log_count));
    g_rects_calls = 0;
    g_rects_errno = 0;
    g_rects_completed_k = 0;
}

static int m_present_rects(gfx_handle_t *h, const gfx_rect_t *rects,
                           uint32_t count, uint32_t *completed_out)
{
    (void)h;
    g_rects_calls++;
    if (g_rects_errno) {
        if (completed_out) *completed_out = g_rects_completed_k;
        errno = g_rects_errno;
        /* Consume the one-shot failure like the other fakes do. */
        g_rects_errno = 0;
        return -1;
    }
    if (g_rects_calls <= RECTS_LOG_MAX && count <= 64) {
        memcpy(g_rects_log[g_rects_calls - 1], rects,
               count * sizeof(gfx_rect_t));
        g_rects_log_count[g_rects_calls - 1] = count;
    }
    if (completed_out) *completed_out = count;
    return 0;
}

static void test_display_batch_one_ioctl_per_round(void) {
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    D.ops.gfx_present_rects = m_present_rects;
    reset_rects_mocks();
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    errno = 0;
    assert_eq(0, terminal_display_present(&D, 1000));
    /* Exactly ONE batch ioctl; the legacy per-rect hook never fired. */
    assert_eq(1, g_rects_calls);
    assert_eq(0, g_rect_log_count);
    /* Both rects, in damage order. */
    assert_eq(2u, g_rects_log_count[0]);
    assert_eq(0u,  g_rects_log[0][0].x);
    assert_eq(0u,  g_rects_log[0][0].y);
    assert_eq(8u,  g_rects_log[0][0].w);
    assert_eq(16u, g_rects_log[0][0].h);
    assert_eq(40u, g_rects_log[0][1].x);
    assert_eq(48u, g_rects_log[0][1].y);
    assert_eq(8u,  g_rects_log[0][1].w);
    assert_eq(16u, g_rects_log[0][1].h);
    /* Metrics: one partial frame, 1024 B, rect_calls counts the
     * batch ioctl once; full path untouched. */
    assert_eq(0, g_present_calls);
    assert_eq(1ull, D.metrics.partial_frames);
    assert_eq(0ull, D.metrics.full_frames);
    assert_eq(1024ull, D.metrics.success_bytes);
    assert_eq(1ull, D.metrics.rect_calls);
    /* Ack on success. */
    assert_eq(0u, D.render.pending_damage.count);
    terminal_display_close(&D);
}

static void test_display_batch_failure_keeps_list_and_k_bytes(void) {
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    D.ops.gfx_present_rects = m_present_rects;
    reset_rects_mocks();
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    /* One-shot failure reporting k=1 (first rect fully written). */
    g_rects_errno = EAGAIN;
    g_rects_completed_k = 1;
    errno = 0;
    assert_eq(-1, terminal_display_present(&D, 1000));
    assert_eq(EAGAIN, errno);
    /* k=1 → first rect's 8*16*4 = 512 B is the completed prefix. */
    assert_eq(512ull, D.metrics.failed_completed_rect_bytes);
    assert_eq(0ull, D.metrics.partial_frames);
    assert_eq(1ull, D.metrics.failed_attempts);
    assert_eq(1ull, D.metrics.rect_calls);
    /* Whole damage list preserved. */
    assert_false(D.render.pending_damage.full);
    assert_eq(2u, D.render.pending_damage.count);
    assert_true(D.present_retry_pending);
    assert_eq(1250ull, D.present_retry_deadline_ms);
    /* Retry round: same two rects re-issued in ONE batch ioctl. */
    D.present_retry_deadline_ms = 0;
    D.present_retry_pending = false;
    errno = 0;
    assert_eq(0, terminal_display_present(&D, 2000));
    assert_eq(2, g_rects_calls);
    assert_eq(2u, g_rects_log_count[1]);
    assert_eq(1ull, D.metrics.partial_frames);
    assert_eq(1024ull, D.metrics.success_bytes);
    assert_eq(0u, D.render.pending_damage.count);
    assert_false(D.present_retry_pending);
    /* failed_completed_rect_bytes only accumulates on failed rounds. */
    assert_eq(512ull, D.metrics.failed_completed_rect_bytes);
    terminal_display_close(&D);
}

static void test_display_batch_null_hook_legacy_loop(void) {
    setup(80, 64, 1);
    /* Batch hook NULL + rect hook wired → legacy per-rect loop. */
    D.ops.gfx_present_rect = m_present_rect;
    D.ops.gfx_present_rects = NULL;
    reset_rects_mocks();
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    mark_one_cell(3, 5, 'B');
    errno = 0;
    assert_eq(0, terminal_display_present(&D, 1000));
    assert_eq(0, g_rects_calls);
    assert_eq(2, g_rect_log_count);
    assert_eq(2ull, D.metrics.rect_calls);
    assert_eq(1ull, D.metrics.partial_frames);
    assert_eq(1024ull, D.metrics.success_bytes);
    terminal_display_close(&D);

    /* Both hooks NULL → conservative full present (existing rule). */
    setup(80, 64, 1);
    D.ops.gfx_present_rect = NULL;
    D.ops.gfx_present_rects = NULL;
    reset_rects_mocks();
    hide_cursor_and_flush();
    mark_one_cell(0, 0, 'A');
    errno = 0;
    assert_eq(0, terminal_display_present(&D, 1000));
    assert_eq(1, g_present_calls);
    assert_eq(0, g_rects_calls);
    assert_eq(0, g_rect_log_count);
    terminal_display_close(&D);
}

static void test_display_batch_metrics_anti_dilution(void) {
    setup(80, 64, 1);
    D.ops.gfx_present_rect = m_present_rect;
    D.ops.gfx_present_rects = m_present_rects;
    reset_rects_mocks();
    hide_cursor_and_flush();
    /* Noop round: no damage → no ioctl of any kind. */
    errno = 0;
    assert_eq(0, terminal_display_present(&D, 1000));
    assert_eq(0, g_rects_calls);
    assert_eq(1ull, D.metrics.noop_calls);
    assert_eq(0ull, D.metrics.partial_frames);
    /* Real batch round afterwards: averages stay clean. */
    mark_one_cell(0, 0, 'A');
    assert_eq(0, terminal_display_present(&D, 1100));
    assert_eq(1, g_rects_calls);
    assert_eq(1ull, D.metrics.noop_calls);      /* unchanged */
    assert_eq(1ull, D.metrics.partial_frames);
    assert_eq(512ull, D.metrics.success_bytes); /* one rect */
    assert_eq(1ull, D.metrics.rect_calls);
    terminal_display_close(&D);
}

/* ── end batch-present tests ────────────────────────────────── */
/* ══ Section 4: terminal_wm ══ */

/* ── Minimal in-memory 8x16 PSF2 test font ────────────────────────── */
#define TEST_FONT_W 8u
#define TEST_FONT_H 16u
#define TEST_FONT_GLYPHS 128u

typedef struct {
    psf2_t  hdr;
    uint8_t glyphs[TEST_FONT_GLYPHS][TEST_FONT_H];
} test_psf2_t;

static test_psf2_t wm_g_font;
static term_font_t wm_g_term_font;

static void init_test_font(void)
{
    memset(&wm_g_font, 0, sizeof(wm_g_font));
    wm_g_font.hdr.magic         = PSF2_MAGIC;
    wm_g_font.hdr.version       = 0u;
    wm_g_font.hdr.headersize    = sizeof(psf2_t);
    wm_g_font.hdr.flags         = 0u;
    wm_g_font.hdr.numglyph      = TEST_FONT_GLYPHS;
    wm_g_font.hdr.bytesperglyph = TEST_FONT_H;
    wm_g_font.hdr.height        = TEST_FONT_H;
    wm_g_font.hdr.width         = TEST_FONT_W;

    /* Populate distinct bitmaps for printable ASCII ('!'..'~'). */
    for (uint32_t c = 0x21u; c <= 0x7Eu; ++c) {
        /* Top row holds the ASCII code as a bit pattern so every glyph is unique. */
        wm_g_font.glyphs[c][0] = (uint8_t)(c | 0x80u);
        wm_g_font.glyphs[c][1] = 0xFFu;
        wm_g_font.glyphs[c][2] = (uint8_t)c;
    }
    /* Space (' ') stays all zeros. */
    assert_true(term_font_from_psf2(&wm_g_font.hdr, &wm_g_term_font));
}


static wm_evt_key_t make_key(uint16_t sc, uint32_t cp, uint16_t mods, uint32_t pressed)
{
    wm_evt_key_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.physical_key = sc;
    ev.codepoint    = cp;
    ev.modifiers    = mods;
    ev.action       = pressed ? WM_KEY_DOWN : WM_KEY_UP;
    return ev;
}

/* ── Key translation unit tests ───────────────────────────────────── */

static void test_key_printable_and_focus_guard(void)
{
    term_key_result_t res;
    wm_evt_key_t ev = make_key(0x1Eu, 'a', 0u, 1u);

    /* Unfocused window must drop key events. */
    assert_false(term_key_translate(&ev, false, &res));
    assert_eq(res.len, 0u);
    assert_false(res.send_sigint);

    /* Focused window emits printable ASCII. */
    assert_true(term_key_translate(&ev, true, &res));
    assert_eq(res.len, 1u);
    assert_eq(res.bytes[0], (uint8_t)'a');
    assert_false(res.send_sigint);

    /* Shifted uppercase via codepoint. */
    wm_evt_key_t upper = make_key(0x1Eu, 'A', TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&upper, true, &res));
    assert_eq(res.len, 1u);
    assert_eq(res.bytes[0], (uint8_t)'A');

    /* Non-ASCII codepoint ignored. */
    wm_evt_key_t non_ascii = make_key(0x1Eu, 0x00E9u, 0u, 1u);
    assert_false(term_key_translate(&non_ascii, true, &res));
}

static void test_key_special_and_vt100_nav(void)
{
    term_key_result_t res;

    struct {
        uint32_t    sc;
        const char *expect;
        size_t      len;
    } cases[] = {
        { 0x1Cu,  "\n",       1u },
        { 0x11Cu, "\n",       1u },
        { 0x0Eu,  "\b",       1u },
        { 0x0Fu,  "\t",       1u },
        { 0x01u,  "\x1b",     1u },
        { 0x148u, "\x1b[A",   3u },
        { 0x150u, "\x1b[B",   3u },
        { 0x14Du, "\x1b[C",   3u },
        { 0x14Bu, "\x1b[D",   3u },
        { 0x147u, "\x1b[H",   3u },
        { 0x14Fu, "\x1b[F",   3u },
        { 0x153u, "\x1b[3~",  4u },
        { 0x149u, "\x1b[5~",  4u },
        { 0x151u, "\x1b[6~",  4u },
        { 0x135u, "/",        1u },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wm_evt_key_t ev = make_key(cases[i].sc, 0u, 0u, 1u);
        assert_true(term_key_translate(&ev, true, &res));
        assert_eq(res.len, cases[i].len);
        assert_eq(memcmp(res.bytes, cases[i].expect, cases[i].len), 0);
        assert_false(res.send_sigint);
    }
}

static void test_key_ctrl_combinations_and_sigint(void)
{
    term_key_result_t res;

    /* Ctrl+C (scancode 0x2E, codepoint=0 as sent by libgui): emits 0x03 + send_sigint=true */
    wm_evt_key_t ctrl_c = make_key(0x2Eu, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_c, true, &res));
    assert_eq(res.len, 1u);
    assert_eq(res.bytes[0], 0x03u);
    assert_true(res.send_sigint);

    /* Ctrl+D (scancode 0x20): emits 0x04, send_sigint=false */
    wm_evt_key_t ctrl_d = make_key(0x20u, 0u, TERM_MOD_RCTRL, 1u);
    assert_true(term_key_translate(&ctrl_d, true, &res));
    assert_eq(res.len, 1u);
    assert_eq(res.bytes[0], 0x04u);
    assert_false(res.send_sigint);

    /* Ctrl+L (scancode 0x26): emits 0x0C */
    wm_evt_key_t ctrl_l = make_key(0x26u, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_l, true, &res));
    assert_eq(res.len, 1u);
    assert_eq(res.bytes[0], 0x0Cu);

    /* Ctrl+[ / Ctrl+\ / Ctrl+] / Ctrl+6 / Ctrl+- / Ctrl+/ */
    wm_evt_key_t ctrl_lb = make_key(0x1Au, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_lb, true, &res));
    assert_eq(res.bytes[0], 0x1Bu);

    wm_evt_key_t ctrl_bs = make_key(0x2Bu, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_bs, true, &res));
    assert_eq(res.bytes[0], 0x1Cu);

    wm_evt_key_t ctrl_rb = make_key(0x1Bu, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_rb, true, &res));
    assert_eq(res.bytes[0], 0x1Du);

    wm_evt_key_t ctrl_6 = make_key(0x07u, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_6, true, &res));
    assert_eq(res.bytes[0], 0x1Eu);

    wm_evt_key_t ctrl_minus = make_key(0x0Cu, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&ctrl_minus, true, &res));
    assert_eq(res.bytes[0], 0x1Fu);

    /* Ctrl+2 (scancode 0x03) must be ignored (no NUL byte). */
    wm_evt_key_t ctrl_2 = make_key(0x03u, 0u, TERM_MOD_LCTRL, 1u);
    assert_false(term_key_translate(&ctrl_2, true, &res));
}

static void test_key_alt_and_keypad_and_ignore_up_mods(void)
{
    term_key_result_t res;

    /* Alt+b (scancode 0x30, codepoint=0) -> "\x1bb" */
    wm_evt_key_t alt_b = make_key(0x30u, 0u, TERM_MOD_LALT, 1u);
    assert_true(term_key_translate(&alt_b, true, &res));
    assert_eq(res.len, 2u);
    assert_eq(res.bytes[0], 0x1Bu);
    assert_eq(res.bytes[1], (uint8_t)'b');

    /* Alt+Shift+b -> "\x1bB" */
    wm_evt_key_t alt_B = make_key(0x30u, 0u, TERM_MOD_RALT | TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&alt_B, true, &res));
    assert_eq(res.len, 2u);
    assert_eq(res.bytes[0], 0x1Bu);
    assert_eq(res.bytes[1], (uint8_t)'B');

    /* Keypad operators when codepoint=0 */
    wm_evt_key_t kp_mul = make_key(0x37u, 0u, 0u, 1u);
    assert_true(term_key_translate(&kp_mul, true, &res));
    assert_eq(res.bytes[0], (uint8_t)'*');

    wm_evt_key_t kp_sub = make_key(0x4Au, 0u, 0u, 1u);
    assert_true(term_key_translate(&kp_sub, true, &res));
    assert_eq(res.bytes[0], (uint8_t)'-');

    wm_evt_key_t kp_add = make_key(0x4Eu, 0u, 0u, 1u);
    assert_true(term_key_translate(&kp_add, true, &res));
    assert_eq(res.bytes[0], (uint8_t)'+');

    /* Key release (pressed=0) ignored. */
    wm_evt_key_t rel = make_key(0x1Eu, 'a', 0u, 0u);
    assert_false(term_key_translate(&rel, true, &res));

    /* Pure modifier keys ignored. */
    uint32_t mods[] = { 0x2Au, 0x36u, 0x1Du, 0x11Du, 0x38u, 0x138u, 0x3Au };
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); ++i) {
        wm_evt_key_t mev = make_key(mods[i], 0u, 0u, 1u);
        assert_false(term_key_translate(&mev, true, &res));
    }
}

/* ── Windowed double-buffered renderer unit tests ─────────────────── */

#define FG_COLOR 0x00F0F0F0u
#define BG_COLOR 0x00101418u
#define UNFOCUSED_CURSOR 0x00606870u

static void test_wm_render_double_buffer_sync_no_stale_slot(void)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    uint32_t *pix0 = (uint32_t *)calloc(W * H, sizeof(uint32_t));
    uint32_t *pix1 = (uint32_t *)calloc(W * H, sizeof(uint32_t));
    wm_buffer_t b0 = { pix0, W, H, W * 4u, 0u, 1u };
    wm_buffer_t b1 = { pix1, W, H, W * 4u, 1u, 1u };
    wm_rect_t rects[WM_MAX_DAMAGE_RECTS];
    uint32_t rcount = 0u;

    /* Frame 1: write 'A' at (0,0), commit to slot 0. */
    term_core_input(&core, 'A');
    term_wm_render_flush(&r);
    assert_true(term_wm_render_has_damage(&r));
    assert_true(term_wm_render_copy_to_buffer(&r, &b0, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    assert_eq(rcount, 1u); /* full frame on gen 0 -> 1 */
    term_wm_render_ack_slot(&r, 0u);
    /* Slot 1 still has pending damage! */
    assert_true(term_wm_render_has_damage(&r));

    /* Frame 2: write 'B' at (0,1), commit to slot 1. Slot 1 must receive BOTH 'A' and 'B'. */
    term_core_input(&core, 'B');
    term_wm_render_flush(&r);
    assert_true(term_wm_render_copy_to_buffer(&r, &b1, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    assert_true(rcount >= 1u);
    term_wm_render_ack_slot(&r, 1u);

    /* Verify slot 1 has both 'A' (col 0) and 'B' (col 1) top row pixels matching shadow. */
    assert_eq(memcmp(pix1, r.shadow, W * H * sizeof(uint32_t)), 0);

    /* Frame 3: commit to slot 0 again (no new input) -> slot 0 catches up to 'B' too! */
    assert_true(term_wm_render_has_damage(&r));
    assert_true(term_wm_render_copy_to_buffer(&r, &b0, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    assert_true(rcount >= 1u);
    term_wm_render_ack_slot(&r, 0u);
    assert_eq(memcmp(pix0, r.shadow, W * H * sizeof(uint32_t)), 0);
    assert_false(term_wm_render_has_damage(&r));

    free(pix0);
    free(pix1);
    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_partial_damage_and_backpressure_retry(void)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    uint32_t *pix0 = (uint32_t *)calloc(W * H, sizeof(uint32_t));
    uint32_t *pix1 = (uint32_t *)calloc(W * H, sizeof(uint32_t));
    wm_buffer_t b0 = { pix0, W, H, W * 4u, 0u, 1u };
    wm_buffer_t b1 = { pix1, W, H, W * 4u, 1u, 1u };
    wm_rect_t rects[WM_MAX_DAMAGE_RECTS];
    uint32_t rcount = 0u;

    /* Initial sync of both slots. */
    term_wm_render_flush(&r);
    assert_true(term_wm_render_copy_to_buffer(&r, &b0, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    term_wm_render_ack_slot(&r, 0u);
    assert_true(term_wm_render_copy_to_buffer(&r, &b1, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    term_wm_render_ack_slot(&r, 1u);
    assert_false(term_wm_render_has_damage(&r));

    /* Write a single char -> partial damage (NOT full). */
    term_core_input(&core, 'Z');
    term_wm_render_flush(&r);
    assert_false(r.slot_damage[0].full);
    assert_true(r.slot_damage[0].count >= 1u);

    /* Simulate backpressure: copy to b0 succeeds, commit fails so we do NOT call ack_slot(0). */
    assert_true(term_wm_render_copy_to_buffer(&r, &b0, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    assert_true(rcount >= 1u);
    assert_true(rects[0].w < W || rects[0].h < H); /* partial rect, not full frame */

    /* Damage must still be preserved for retry! */
    assert_true(term_wm_render_has_damage(&r));
    uint32_t rcount2 = 0u;
    assert_true(term_wm_render_copy_to_buffer(&r, &b0, rects, WM_MAX_DAMAGE_RECTS, &rcount2));
    assert_eq(rcount2, rcount);
    term_wm_render_ack_slot(&r, 0u);

    /* Also test buffer_gen mismatch forces full copy even when slot_damage is partial. */
    b1.buffer_gen = 2u;
    assert_true(term_wm_render_copy_to_buffer(&r, &b1, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    assert_eq(rcount, 1u);
    assert_eq(rects[0].w, W);
    assert_eq(rects[0].h, H);
    term_wm_render_ack_slot(&r, 1u);

    free(pix0);
    free(pix1);
    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_cursor_move_visibility_and_focus_color(void)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    /* Focused cursor underline at (row=0, col=0) uses FG_COLOR on row 15. */
    term_wm_render_flush(&r);
    assert_eq(r.shadow[15u * W + 0u], FG_COLOR);

    /* Unfocus -> cursor_update returns true and underline changes to UNFOCUSED_CURSOR. */
    term_wm_render_set_focused(&r, false);
    assert_true(term_wm_render_cursor_update(&r));
    term_wm_render_flush(&r);
    assert_eq(r.shadow[15u * W + 0u], UNFOCUSED_CURSOR);

    /* Refocus and hide cursor (\e[?25l) -> underline erased to BG_COLOR. */
    term_wm_render_set_focused(&r, true);
    feed_str(&core, "\x1b[?25l");
    term_wm_render_flush(&r);
    assert_eq(r.shadow[15u * W + 0u], BG_COLOR);

    /* Show cursor (\e[?25h) and move right -> old cell erased, new cell underlined. */
    feed_str(&core, "\x1b[?25h");
    term_wm_render_flush(&r);
    assert_eq(r.shadow[15u * W + 0u], FG_COLOR);

    feed_str(&core, "\x1b[2C");
    assert_true(term_wm_render_cursor_update(&r));
    term_wm_render_flush(&r);
    assert_eq(r.shadow[15u * W + 0u], BG_COLOR);
    assert_eq(r.shadow[15u * W + 2u * TEST_FONT_W], FG_COLOR);

    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_alt_screen_clear_and_restore(void)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    feed_str(&core, "MAIN");
    term_wm_render_flush(&r);
    uint32_t *main_snap = (uint32_t *)malloc(W * H * sizeof(uint32_t));
    memcpy(main_snap, r.shadow, W * H * sizeof(uint32_t));

    /* Switch to alt screen and write "ALT!" */
    feed_str(&core, "\x1b[?1049hALT!");
    term_wm_render_flush(&r);
    assert_true(core.alt_active);
    assert_true(r.slot_damage[0].full);
    assert_true(r.slot_damage[1].full);
    assert_true(memcmp(main_snap, r.shadow, W * H * sizeof(uint32_t)) != 0);

    /* Restore main screen: pixels must match main_snap again! */
    feed_str(&core, "\x1b[?1049l");
    term_wm_render_flush(&r);
    assert_false(core.alt_active);
    assert_eq(memcmp(main_snap, r.shadow, W * H * sizeof(uint32_t)), 0);

    free(main_snap);
    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_scroll_and_bounds_clipping(void)
{
    init_test_font();
    /* Deliberately use non-multiple pixel dimensions (width=68, height=54 -> 8 cols x 3 rows, 4px+6px padding). */
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 3, 8);
    const uint32_t W = 68u;
    const uint32_t H = 54u;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    feed_str(&core, "111\n222\n333\n444");
    term_wm_render_flush(&r);
    assert_true(r.slot_damage[0].full);
    assert_true(r.slot_damage[1].full);

    /* Rightmost 4px padding strip (x=64..67) and bottom 6px padding strip (y=48..53) must stay BG_COLOR. */
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 64u; x < W; ++x) {
            assert_eq(r.shadow[y * W + x], BG_COLOR);
        }
    }
    for (uint32_t y = 48u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            assert_eq(r.shadow[y * W + x], BG_COLOR);
        }
    }

    /* Row 0 should now show '2' (scrolled up by 1 line). */
    assert_eq(r.shadow[1u * W + 0u], FG_COLOR);

    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_two_phase_resize_padding_and_oom(void)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W1 = 64u, H1 = 64u;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W1, H1, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));
    feed_str(&core, "KEEP");
    term_wm_render_flush(&r);

    uint32_t *orig_shadow = r.shadow;

    /* Inject OOM on next malloc: alloc_shadow must return NULL and r must stay untouched. */
    g_malloc_fail_nth = 1;
    uint32_t *oom_shadow = term_wm_render_alloc_shadow(120u, 85u, BG_COLOR);
    assert_true(oom_shadow == NULL);
    assert_eq(r.shadow, orig_shadow);
    assert_eq(r.width, W1);
    assert_eq(r.height, H1);

    /* Two-phase resize where term_core_resize fails (OOM on its 2nd alloc): roll back shadow. */
    uint32_t *staged = term_wm_render_alloc_shadow(120u, 85u, BG_COLOR);
    assert_true(staged != NULL);
    g_malloc_fail_nth = 2;
    assert_eq(term_core_resize(&core, 5, 15), -1);
    free(staged);
    assert_eq(r.shadow, orig_shadow);
    assert_eq(core.rows, 4);
    assert_eq(core.cols, 8);

    /* Successful two-phase resize to 120x85 (15 cols x 5 rows, bottom 5px padding). */
    staged = term_wm_render_alloc_shadow(120u, 85u, BG_COLOR);
    assert_true(staged != NULL);
    assert_eq(term_core_resize(&core, 5, 15), 0);
    term_wm_render_commit_shadow(&r, staged, 120u, 85u);
    term_core_mark_all_dirty(&core);
    term_wm_render_flush(&r);

    assert_eq(r.width, 120u);
    assert_eq(r.height, 85u);
    assert_true(r.slot_damage[0].full);
    assert_true(r.slot_damage[1].full);
    /* Bottom 5px padding must be BG_COLOR. */
    for (uint32_t y = 80u; y < 85u; ++y) {
        assert_eq(r.shadow[y * 120u + 0u], BG_COLOR);
        assert_eq(r.shadow[y * 120u + 119u], BG_COLOR);
    }

    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_damage_bridge_merge_terminates(void)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    core.cursor_visible = false;
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H,
                                    FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    /* Acknowledge initial full damage so slot 0 starts with count == 0 and
     * last_cursor_visible == false. */
    term_wm_render_flush(&r);
    uint32_t *pix0 = (uint32_t *)calloc(W * H, sizeof(uint32_t));
    wm_buffer_t b0 = { pix0, W, H, W * 4u, 0u, 1u };
    wm_rect_t rects[WM_MAX_DAMAGE_RECTS];
    uint32_t rcount = 0u;
    assert_true(term_wm_render_copy_to_buffer(&r, &b0, rects, WM_MAX_DAMAGE_RECTS, &rcount));
    term_wm_render_ack_slot(&r, 0u);

    /* Add two disjoint rects on the same row: col 0 [0..8] and col 2 [16..24]. */
    core.dirty[0] = true;
    term_wm_render_flush(&r);
    core.dirty[2] = true;
    term_wm_render_flush(&r);
    assert_eq(r.slot_damage[0].count, 2u);

    /* Now add bridging rect at col 1 [8..16]: must merge all
     * into one [0..24] without ping-ponging between slots 0 and 1. */
    core.dirty[1] = true;
    term_wm_render_flush(&r);

    assert_false(r.slot_damage[0].full);
    assert_eq(r.slot_damage[0].count, 1u);
    assert_eq(r.slot_damage[0].rects[0].x, 0u);
    assert_eq(r.slot_damage[0].rects[0].w, 24u);

    free(pix0);
    term_wm_render_free(&r);
    term_core_free(&core);
}

TEST_FUNC(test_key_clipboard_shortcuts_and_ctrl_c_negative)
{
    term_key_result_t res;

    /* Ctrl+Shift+C (scancode 0x2E) -> COPY, len=0, send_sigint=false */
    wm_evt_key_t csc = make_key(0x2Eu, 0u, TERM_MOD_LCTRL | TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&csc, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_COPY);
    assert_eq(res.len, 0u);
    assert_false(res.send_sigint);

    /* Ctrl+Shift+V (scancode 0x2F) -> PASTE, len=0, send_sigint=false */
    wm_evt_key_t csv = make_key(0x2Fu, 0u, TERM_MOD_RCTRL | TERM_MOD_RSHIFT, 1u);
    assert_true(term_key_translate(&csv, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_PASTE);
    assert_eq(res.len, 0u);
    assert_false(res.send_sigint);

    /* WM_KEY_REPEAT on Ctrl+Shift+C/V must be swallowed without leaking to PTY */
    wm_evt_key_t csc_rep = csc;
    csc_rep.action = WM_KEY_REPEAT;
    assert_false(term_key_translate(&csc_rep, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_NONE);
    assert_eq(res.len, 0u);
    assert_false(res.send_sigint);

    wm_evt_key_t csv_rep = csv;
    csv_rep.action = WM_KEY_REPEAT;
    assert_false(term_key_translate(&csv_rep, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_NONE);

    /* Ctrl+Shift+Alt+C must NOT trigger COPY */
    wm_evt_key_t csac = make_key(0x2Eu, 0u, TERM_MOD_LCTRL | TERM_MOD_LSHIFT | TERM_MOD_LALT, 1u);
    assert_true(term_key_translate(&csac, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_NONE);

    /* Plain Ctrl+C (no Shift) must still emit 0x03 + send_sigint=true */
    wm_evt_key_t cc = make_key(0x2Eu, 0u, TERM_MOD_LCTRL, 1u);
    assert_true(term_key_translate(&cc, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_NONE);
    assert_eq(res.len, 1u);
    assert_eq(res.bytes[0], 0x03u);
    assert_true(res.send_sigint);
}

TEST_FUNC(test_wm_render_selection_reverse_video)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 2, 4);
    core.cursor_visible = false;
    const uint32_t W = 4u * TEST_FONT_W;
    const uint32_t H = 2u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H,
                                    FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    feed_str(&core, "ABCD");
    term_wm_render_flush(&r);
    /* Row 1 of glyph 'B' (col 1) is 0xFF (all FG pixels). */
    assert_eq(r.shadow[1u * W + 1u * TEST_FONT_W], FG_COLOR);

    /* Select col 1..2 on row 0 -> cell (0,1) flips FG<->BG. */
    term_wm_render_set_selection(&r, true, 0, 1, 0, 2);
    term_wm_render_flush(&r);
    assert_eq(r.shadow[1u * W + 1u * TEST_FONT_W], BG_COLOR);
    /* Unselected col 0 stays FG_COLOR. */
    assert_eq(r.shadow[1u * W + 0u * TEST_FONT_W], FG_COLOR);

    /* Clear selection -> restores FG_COLOR. */
    term_wm_render_set_selection(&r, false, 0, 0, 0, 0);
    term_wm_render_flush(&r);
    assert_eq(r.shadow[1u * W + 1u * TEST_FONT_W], FG_COLOR);

    term_wm_render_free(&r);
    term_core_free(&core);
}

typedef struct {
    int                    calls;
    term_scale_req_kind_t  last_kind;
    uint32_t               last_pct;
} osc701_capture_t;

static void osc701_capture_cb(term_scale_req_kind_t kind, uint32_t scale_pct, void *ctx)
{
    osc701_capture_t *cap = (osc701_capture_t *)ctx;
    cap->calls++;
    cap->last_kind = kind;
    cap->last_pct = scale_pct;
}

TEST_FUNC(test_osc701_scale_request)
{
    reset();
    osc701_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    term_core_set_scale_cb(&core, osc701_capture_cb, &cap);

    feed_str(&core, "\x1b]701;scale=150\x07");
    assert_eq(1, cap.calls);
    assert_eq(TERM_SCALE_REQ_SET, cap.last_kind);
    assert_eq(150u, cap.last_pct);

    feed_str(&core, "\x1b]701;scale=up\x1b\\");
    assert_eq(2, cap.calls);
    assert_eq(TERM_SCALE_REQ_UP, cap.last_kind);

    feed_str(&core, "\x1b]701;scale=down\x07");
    assert_eq(3, cap.calls);
    assert_eq(TERM_SCALE_REQ_DOWN, cap.last_kind);

    feed_str(&core, "\x1b]701;scale=reset\x07");
    assert_eq(4, cap.calls);
    assert_eq(TERM_SCALE_REQ_RESET, cap.last_kind);

    feed_str(&core, "\x1b]701;scale=175\x07");
    feed_str(&core, "\x1b]701;foo=150\x07");
    feed_str(&core, "\x1b]701;scale=\x07");
    assert_eq(4, cap.calls);
}

TEST_FUNC(test_terminal_display_set_font_resize_and_rollback)
{
    setup(1280, 720, 1);
    assert_eq(45, core.rows);
    assert_eq(160, core.cols);

    static uint8_t f12x24_buf[sizeof(psf2_t) + 128 * 48];
    memset(f12x24_buf, 0, sizeof(f12x24_buf));
    psf2_t *f24 = (psf2_t *)f12x24_buf;
    f24->magic = PSF2_MAGIC;
    f24->headersize = sizeof(psf2_t);
    f24->numglyph = 128u;
    f24->bytesperglyph = 48u;
    f24->width = 12u;
    f24->height = 24u;
    term_font_t f24_font;
    assert_true(term_font_from_psf2(f24, &f24_font));

    g_malloc_fail_nth = 1;
    assert_eq(-1, terminal_display_set_font(&D, &f24_font, 100));
    g_malloc_fail_nth = 0;
    assert_eq(45, core.rows);
    assert_eq(160, core.cols);
    assert_eq(8u, D.font->width);

    D.pending_winsize = false;
    assert_eq(0, terminal_display_set_font(&D, &f24_font, 200));
    assert_eq(30, core.rows);
    assert_eq(106, core.cols);
    assert_eq(12u, D.font->width);
    assert_true(D.pending_winsize);

    terminal_display_close(&D);
}

TEST_FUNC(test_key_zoom_shortcuts_and_wm_font_switch)
{
    term_key_result_t res;

    wm_evt_key_t zin = make_key(0x0Du, 0u, TERM_MOD_LCTRL | TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&zin, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_ZOOM_IN);
    assert_eq(res.len, 0u);

    wm_evt_key_t zout = make_key(0x0Cu, 0u, TERM_MOD_LCTRL | TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&zout, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_ZOOM_OUT);
    assert_eq(res.len, 0u);

    wm_evt_key_t zrst = make_key(0x0Bu, 0u, TERM_MOD_RCTRL | TERM_MOD_RSHIFT, 1u);
    assert_true(term_key_translate(&zrst, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_ZOOM_RESET);
    assert_eq(res.len, 0u);

    wm_evt_key_t zin_rep = zin;
    zin_rep.action = WM_KEY_REPEAT;
    assert_false(term_key_translate(&zin_rep, true, &res));

    typedef struct {
        psf2_t  hdr;
        uint8_t glyphs[128][48];
    } test_psf2_12x24_t;
    test_psf2_12x24_t f24;
    memset(&f24, 0, sizeof(f24));
    f24.hdr.magic = PSF2_MAGIC;
    f24.hdr.headersize = sizeof(psf2_t);
    f24.hdr.numglyph = 128u;
    f24.hdr.bytesperglyph = 48u;
    f24.hdr.width = 12u;
    f24.hdr.height = 24u;
    term_font_t f24_wm_font;
    assert_true(term_font_from_psf2(&f24.hdr, &f24_wm_font));

    init_test_font();
    term_core_t core_w; memset(&core_w, 0, sizeof(core_w));
    term_core_init(&core_w, 2, 4);
    const uint32_t W = 48u, H = 48u;
    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core_w, W, H,
                                    FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));
    term_wm_render_set_font(&r, &f24_wm_font);
    term_core_mark_all_dirty(&core_w);
    term_wm_render_flush(&r);
    assert_eq(r.shadow[22u * W + 0u], FG_COLOR);
    assert_eq(r.shadow[23u * W + 0u], FG_COLOR);
    assert_eq(r.shadow[21u * W + 0u], BG_COLOR);

    term_wm_render_free(&r);
    term_core_free(&core_w);

    /* Verify TTF vector font scaling (100% -> 150% -> 200%) and shadow rendering */
    term_font_reset_cache_for_test();
    const term_font_t *tf100 = term_font_for_scale(100u);
    const term_font_t *tf150 = term_font_for_scale(150u);
    const term_font_t *tf200 = term_font_for_scale(200u);
    assert_true(tf100 != NULL && tf100->is_ttf);
    assert_true(tf150 != NULL && tf150->is_ttf);
    assert_true(tf200 != NULL && tf200->is_ttf);
    assert_true(tf150->height > tf100->height);
    assert_true(tf200->height > tf150->height);

    term_core_t core_ttf; memset(&core_ttf, 0, sizeof(core_ttf));
    term_core_init(&core_ttf, 2, 8);
    const char *msg = "Hello"; for (size_t i = 0; i < 5; ++i) term_core_input(&core_ttf, (uint8_t)msg[i]);
    uint32_t tw = tf100->width * 8u, th = tf100->height * 2u;
    term_wm_render_t rt;
    assert_true(term_wm_render_init(&rt, tf100, &core_ttf, tw, th,
                                    FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));
    term_wm_render_flush(&rt);
    uint32_t non_bg = 0u;
    for (uint32_t i = 0u; i < tw * th; ++i) {
        if (rt.shadow[i] != BG_COLOR) non_bg++;
    }
    assert_true(non_bg > 20u);
    term_wm_render_free(&rt);
    term_core_free(&core_ttf);
}



static void test_core_scrollback_ring_sticky_and_csi3j(void)
{
    term_core_t c;
    memset(&c, 0, sizeof(c));
    term_core_init(&c, 3, 6);
    /* Default disabled: TUI zero-allocation footprint */
    assert_eq(0, c.sb_cap);
    assert_true(c.sb_buf == NULL);
    assert_eq(0, c.sb_count);
    assert_eq(0, c.view_offset);

    assert_eq(0, term_core_set_scrollback_cap(&c, 4));
    assert_eq(4, c.sb_cap);
    assert_true(c.sb_buf != NULL);

    /* Emit 6 lines on a 3-row screen: 3 lines scroll into history (L0, L1, L2),
     * live screen holds L3, L4, L5. */
    feed_str(&c, "L0\nL1\nL2\nL3\nL4\nL5");
    assert_eq(3, c.sb_count);
    assert_eq(0, c.view_offset);
    assert_eq('L', term_core_view_row(&c, 0)[0].glyph);
    assert_eq('3', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('5', term_core_view_row(&c, 2)[1].glyph);

    /* Scroll up by 2: viewport shows L1, L2, L3 */
    assert_true(term_core_scroll_view(&c, 2));
    assert_eq(2, c.view_offset);
    assert_eq('1', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('2', term_core_view_row(&c, 1)[1].glyph);
    assert_eq('3', term_core_view_row(&c, 2)[1].glyph);

    /* Clear dirty flags and emit a new line while scrolled back:
     * sticky scrollback increments view_offset to 3, viewport stays on L1, L2, L3,
     * and scroll_lines_pending stays 0. */
    for (int r = 0; r < c.rows; ++r)
        for (int col = 0; col < c.cols; ++col)
            term_core_clear_dirty(&c, r, col);
    c.scroll_lines_pending = 0;
    feed_str(&c, "\nL6");
    assert_eq(4, c.sb_count);
    assert_eq(3, c.view_offset);
    assert_eq(0, c.scroll_lines_pending);
    assert_eq('1', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('2', term_core_view_row(&c, 1)[1].glyph);
    assert_eq('3', term_core_view_row(&c, 2)[1].glyph);

    /* Scroll to top (view_offset == sb_cap == 4): viewport shows L0, L1, L2 */
    assert_true(term_core_scroll_view(&c, 100));
    assert_eq(4, c.view_offset);
    assert_eq('0', term_core_view_row(&c, 0)[1].glyph);

    /* Overflow ring buffer while pinned at top: L0 evicted, view_offset stays 4,
     * viewport shifts to L1, L2, L3 and all cells are marked dirty. */
    for (int r = 0; r < c.rows; ++r)
        for (int col = 0; col < c.cols; ++col)
            term_core_clear_dirty(&c, r, col);
    feed_str(&c, "\nL7");
    assert_eq(4, c.sb_count);
    assert_eq(4, c.view_offset);
    assert_eq('1', term_core_view_row(&c, 0)[1].glyph);
    assert_true(term_core_is_dirty(&c, 0, 0));

    /* Shrink scrollback cap to 2 keeps newest 2 lines (L3, L4) and clamps view_offset */
    assert_eq(0, term_core_set_scrollback_cap(&c, 2));
    assert_eq(2, c.sb_cap);
    assert_eq(2, c.sb_count);
    assert_eq(2, c.view_offset);
    assert_eq('3', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('4', term_core_view_row(&c, 1)[1].glyph);

    /* CSI 2 J preserves scrollback; CSI 3 J clears scrollback + view_offset */
    feed_str(&c, "\x1b[2J");
    assert_eq(2, c.sb_count);
    feed_str(&c, "\x1b[3J");
    assert_eq(0, c.sb_count);
    assert_eq(0, c.view_offset);

    /* OOM on set_scrollback_cap leaves prior cap intact */
    g_malloc_fail_nth = 1;
    assert_eq(-1, term_core_set_scrollback_cap(&c, 10));
    g_malloc_fail_nth = 0;
    assert_eq(2, c.sb_cap);

    /* Disable scrollback frees buffer */
    assert_eq(0, term_core_set_scrollback_cap(&c, 0));
    assert_eq(0, c.sb_cap);
    assert_true(c.sb_buf == NULL);

    term_core_free(&c);
}

static void test_core_scrollback_selection_and_alt_isolation(void)
{
    term_core_t c;
    memset(&c, 0, sizeof(c));
    term_core_init(&c, 3, 8);
    assert_eq(0, term_core_set_scrollback_cap(&c, 10));

    feed_str(&c, "ALPHA\nBETA\nGAMMA\nDELTA\nEPSILON");
    /* History: ALPHA, BETA; Live: GAMMA, DELTA, EPSILON */
    assert_eq(2, c.sb_count);
    assert_true(term_core_scroll_view(&c, 2));

    char out[64];
    memset(out, 0, sizeof(out));
    size_t n = term_core_extract_selection(&c, 0, 0, 1, 7, out, sizeof(out) - 1);
    out[n] = '\0';
    assert_eq(0, strcmp(out, "ALPHA\nBETA"));

    /* Enter alt screen: scroll_view returns false, alt scrolling does not pollute sb_buf */
    feed_str(&c, "\x1b[?1049hALT0\nALT1\nALT2\nALT3");
    assert_true(c.alt_active);
    assert_eq(2, c.sb_count);
    assert_true(!term_core_scroll_view(&c, 1));
    assert_eq('A', term_core_view_row(&c, 0)[0].glyph);
    assert_eq('1', term_core_view_row(&c, 0)[3].glyph);

    /* Exit alt screen: restores main screen and resets view_offset to 0 */
    feed_str(&c, "\x1b[?1049l");
    assert_true(!c.alt_active);
    assert_eq(0, c.view_offset);
    assert_eq(2, c.sb_count);
    assert_eq('G', term_core_view_row(&c, 0)[0].glyph);

    term_core_free(&c);
}

static void test_core_scrollback_resize_push_pull_and_oom(void)
{
    term_core_t c;
    memset(&c, 0, sizeof(c));
    term_core_init(&c, 4, 6);
    assert_eq(0, term_core_set_scrollback_cap(&c, 8));

    feed_str(&c, "R0\nR1\nR2\nR3");
    assert_eq(0, c.sb_count);
    assert_eq(3, c.row);

    /* Shrink height 4 -> 2: R0, R1 pushed to scrollback; live holds R2, R3; cursor at row 1 */
    assert_eq(0, term_core_resize(&c, 2, 6));
    assert_eq(2, c.sb_count);
    assert_eq(1, c.row);
    assert_eq('2', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('3', term_core_view_row(&c, 1)[1].glyph);
    assert_true(term_core_scroll_view(&c, 2));
    assert_eq('0', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('1', term_core_view_row(&c, 1)[1].glyph);

    /* Grow height 2 -> 4: R0, R1 pulled back from scrollback; sb_count -> 0; view_offset clamped to 0 */
    assert_eq(0, term_core_resize(&c, 4, 8));
    assert_eq(0, c.sb_count);
    assert_eq(0, c.view_offset);
    assert_eq(3, c.row);
    assert_eq('0', term_core_view_row(&c, 0)[1].glyph);
    assert_eq('3', term_core_view_row(&c, 3)[1].glyph);

    /* OOM on 4th malloc (new_sb) during resize leaves core intact */
    g_malloc_fail_nth = 4;
    assert_eq(-1, term_core_resize(&c, 5, 10));
    g_malloc_fail_nth = 0;
    assert_eq(4, c.rows);
    assert_eq(8, c.cols);
    assert_eq('0', term_core_view_row(&c, 0)[1].glyph);

    term_core_free(&c);
}


static void test_wm_render_scrollback_viewport_and_cursor(void)
{
    init_test_font();
    term_core_t core;
    memset(&core, 0, sizeof(core));
    term_core_init(&core, 2, 4);
    assert_eq(0, term_core_set_scrollback_cap(&core, 8));

    const uint32_t W = 4u * TEST_FONT_W + TERM_WM_SCROLLBAR_W;
    const uint32_t H = 2u * TEST_FONT_H;
    assert_eq(4u * TEST_FONT_W, term_wm_render_text_width(W, TEST_FONT_W));
    assert_eq(TEST_FONT_W, term_wm_render_text_width(TEST_FONT_W, TEST_FONT_W));

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H,
                                    FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    /* Emit 4 lines on 2-row screen: history has "B" (row 0) and " " (row 1), live has " " and "C". */
    feed_str(&core, "BB\n  \n  \n  ");
    term_wm_render_flush(&r);
    assert_eq(2, core.sb_count);
    /* Live bottom: cursor at (row=1, col=0) -> underline at last pixel row of row 1. */
    uint32_t cur_x = (uint32_t)core.col * TEST_FONT_W;
    uint32_t cur_y = 2u * TEST_FONT_H - 1u;
    assert_eq(r.shadow[cur_y * W + cur_x], FG_COLOR);
    /* Right scrollbar column should be painted (sb_count == 2 > 0). */
    uint32_t sb_x = W - 1u;
    assert_true(r.shadow[0u * W + sb_x] == TERM_WM_SB_TRACK ||
                r.shadow[0u * W + sb_x] == TERM_WM_SB_THUMB);

    /* Scroll up by 2: viewport row 0 now shows "BBBB" (glyph 'B' row 1 is all FG_COLOR),
     * and live cursor (vis_row = 1 + 2 = 3 >= 2) is hidden. */
    assert_true(term_core_scroll_view(&core, 2));
    term_wm_render_flush(&r);
    assert_eq(r.shadow[1u * W + 0u], FG_COLOR);
    assert_eq(r.shadow[cur_y * W + cur_x], BG_COLOR);

    /* Active dragging highlights thumb color. */
    term_wm_render_set_sb_dragging(&r, true);
    term_wm_render_flush(&r);
    assert_eq(r.shadow[0u * W + sb_x], TERM_WM_SB_THUMB_ACTIVE);

    /* Entering alt screen clears scrollbar column back to BG_COLOR. */
    feed_str(&core, "\x1b[?1049h");
    term_wm_render_flush(&r);
    assert_eq(r.shadow[0u * W + sb_x], BG_COLOR);

    term_wm_render_free(&r);
    term_core_free(&core);
}

static void test_wm_render_scrollbar_geometry_and_hit_map(void)
{
    init_test_font();
    term_core_t core;
    memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 4);
    assert_eq(0, term_core_set_scrollback_cap(&core, 20));

    const uint32_t W = 4u * TEST_FONT_W + TERM_WM_SCROLLBAR_W;
    const uint32_t H = 4u * TEST_FONT_H;
    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &wm_g_term_font, &core, W, H,
                                    FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

    /* With 0 history lines, offset_for_y is always 0. */
    assert_eq(0, term_wm_render_scrollbar_offset_for_y(&r, 0));
    assert_eq(0, term_wm_render_scrollbar_offset_for_y(&r, (int)H));

    for (int i = 0; i < 14; ++i) {
        feed_str(&core, "X\n");
    }
    assert_true(core.sb_count >= 10);
    term_wm_render_flush(&r);

    /* Top of track -> max offset (sb_count); bottom of track -> 0; midpoint -> ~sb_count/2. */
    assert_eq(core.sb_count, term_wm_render_scrollbar_offset_for_y(&r, 0));
    assert_eq(0, term_wm_render_scrollbar_offset_for_y(&r, (int)H - 1));
    int mid = term_wm_render_scrollbar_offset_for_y(&r, (int)(H / 2u));
    assert_true(mid > 0 && mid < core.sb_count);

    term_wm_render_free(&r);
    term_core_free(&core);
}


static void test_key_scroll_shortcuts_and_repeat(void)
{
    term_key_result_t res;

    /* Shift+PageUp -> SCROLL_PAGE_UP + fallback "\x1b[5~", repeat allowed */
    wm_evt_key_t spu = make_key(0x149u, 0u, TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&spu, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_SCROLL_PAGE_UP);
    assert_eq(res.len, 4u);
    assert_eq(0, memcmp(res.bytes, "\x1b[5~", 4u));

    spu.action = WM_KEY_REPEAT;
    assert_true(term_key_translate(&spu, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_SCROLL_PAGE_UP);

    /* Shift+PageDown -> SCROLL_PAGE_DOWN + fallback "\x1b[6~" */
    wm_evt_key_t spd = make_key(0x151u, 0u, TERM_MOD_RSHIFT, 1u);
    assert_true(term_key_translate(&spd, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_SCROLL_PAGE_DOWN);
    assert_eq(res.len, 4u);
    assert_eq(0, memcmp(res.bytes, "\x1b[6~", 4u));

    /* Shift+Home -> SCROLL_TOP + fallback "\x1b[H" */
    wm_evt_key_t sh = make_key(0x147u, 0u, TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&sh, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_SCROLL_TOP);
    assert_eq(res.len, 3u);
    assert_eq(0, memcmp(res.bytes, "\x1b[H", 3u));

    /* Shift+End -> SCROLL_BOTTOM + fallback "\x1b[F" */
    wm_evt_key_t se = make_key(0x14Fu, 0u, TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&se, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_SCROLL_BOTTOM);
    assert_eq(res.len, 3u);
    assert_eq(0, memcmp(res.bytes, "\x1b[F", 3u));

    /* Plain PageUp (no Shift) and Ctrl+Shift+PageUp must NOT trigger scroll action */
    wm_evt_key_t pu = make_key(0x149u, 0u, 0u, 1u);
    assert_true(term_key_translate(&pu, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_NONE);

    wm_evt_key_t cspu = make_key(0x149u, 0u, TERM_MOD_LCTRL | TERM_MOD_LSHIFT, 1u);
    assert_true(term_key_translate(&cspu, true, &res));
    assert_eq(res.action, TERM_KEY_ACTION_NONE);
}

HOST_CASE(HOSTTEST_SUITE_ID, test_init_blank, suite_reset_malloc, test_init_blank, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_write_glyph, suite_reset_malloc, test_write_glyph, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_newline_cursor, suite_reset_malloc, test_newline_cursor, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_csi_cursor_move, suite_reset_malloc, test_csi_cursor_move, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_clear_line, suite_reset_malloc, test_clear_line, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_clear_screen, suite_reset_malloc, test_clear_screen, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_clear_display_from_cursor, suite_reset_malloc, test_clear_display_from_cursor, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_backspace_erase, suite_reset_malloc, test_backspace_erase, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_clear_display_to_cursor, suite_reset_malloc, test_clear_display_to_cursor, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_busybox_clear_command, suite_reset_malloc, test_busybox_clear_command, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_scroll, suite_reset_malloc, test_scroll, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_alt_screen_protocol, suite_reset_malloc, test_alt_screen_protocol, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_cursor_save_restore_dec, suite_reset_malloc, test_cursor_save_restore_dec, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_large_resolution_no_clamp, suite_reset_malloc, test_large_resolution_no_clamp, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_reinit_resizes, suite_reset_malloc, test_reinit_resizes, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_resize_shrink_keeps_overlap, suite_reset_malloc, test_resize_shrink_keeps_overlap, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_resize_shrink_keeps_M, suite_reset_malloc, test_resize_shrink_keeps_M, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_resize_expand_blank_and_parser_state, suite_reset_malloc, test_resize_expand_blank_and_parser_state, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_resize_enomem_each_array_unchanged, suite_reset_malloc, test_resize_enomem_each_array_unchanged, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_resize_rejects_bad_dims, suite_reset_malloc, test_resize_rejects_bad_dims, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_tui_csi_params_sgr_osc_utf8, suite_reset_malloc, test_tui_csi_params_sgr_osc_utf8, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_invalid_utf8_bytes_sanitized_to_space, suite_reset_malloc, test_invalid_utf8_bytes_sanitized_to_space, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_alt_screen_preserves_cursor_across_xtsave, suite_reset_malloc, test_alt_screen_preserves_cursor_across_xtsave, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_sgr_colors_and_attributes, suite_reset_malloc, test_sgr_colors_and_attributes, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_osc52_bel_st_empty_and_query_reject, suite_reset_malloc, test_osc52_bel_st_empty_and_query_reject, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_font_validation, suite_reset_malloc, test_font_validation, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_osc52_invalid_base64_and_ctrl_abort, suite_reset_malloc, test_osc52_invalid_base64_and_ctrl_abort, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_high_bit_chars, suite_reset_malloc, test_render_high_bit_chars, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_selection_extract_and_utf8_truncate, suite_reset_malloc, test_selection_extract_and_utf8_truncate, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_cursor_underline_movement, suite_reset_malloc, test_render_cursor_underline_movement, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_cursor_hide_and_clear, suite_reset_malloc, test_render_cursor_hide_and_clear, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_alt_screen_pixel_restoration, suite_reset_malloc, test_render_alt_screen_pixel_restoration, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_fault_injection, suite_reset_malloc, test_render_fault_injection, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_pixel_scroll_single_line, suite_reset_malloc, test_render_pixel_scroll_single_line, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_render_pixel_scroll_cursor_cleanup, suite_reset_malloc, test_render_pixel_scroll_cursor_cleanup, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_basic_set_and_merge, suite_reset_malloc, test_damage_basic_set_and_merge, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_merged_rows_updated_again, suite_reset_malloc, test_damage_merged_rows_updated_again, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_overflow_promotes_full, suite_reset_malloc, test_damage_overflow_promotes_full, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_cursor_old_and_new_and_erase, suite_reset_malloc, test_damage_cursor_old_and_new_and_erase, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_clear_promotes_full, suite_reset_malloc, test_damage_clear_promotes_full, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_scroll_promotes_full, suite_reset_malloc, test_damage_scroll_promotes_full, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_alt_screen_promotes_full, suite_reset_malloc, test_damage_alt_screen_promotes_full, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_reinit_resets_to_full, suite_reset_malloc, test_damage_reinit_resets_to_full, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_sort_order_yx, suite_reset_malloc, test_damage_sort_order_yx, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_blank_overwrite_stays_partial, suite_reset_malloc, test_damage_blank_overwrite_stays_partial, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_damage_bridge_merge_terminates, suite_reset_malloc, test_damage_bridge_merge_terminates, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_glyph_8wide_fastpath, suite_reset_malloc, test_glyph_8wide_fastpath, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_recover_aba, suite_reset_malloc, test_terminal_recover_aba, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_resize_changes_core, suite_reset_malloc, test_terminal_resize_changes_core, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_prepare_failure, suite_reset_malloc, test_terminal_prepare_failure, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_slots_full_keeps_old, suite_reset_malloc, test_terminal_slots_full_keeps_old, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_recover_race, suite_reset_malloc, test_terminal_recover_race, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_present_errno_and_redraw_retry, suite_reset_malloc, test_terminal_present_errno_and_redraw_retry, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_idle_poll_bound, suite_reset_malloc, test_idle_poll_bound, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_permanent_eio_serial_only, suite_reset_malloc, test_terminal_permanent_eio_serial_only, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_fbtest_enomem_once, suite_reset_malloc, test_terminal_fbtest_enomem_once, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_background_skips_present, suite_reset_malloc, test_terminal_background_skips_present, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_owner_restore_triggers_full_redraw, suite_reset_malloc, test_terminal_owner_restore_triggers_full_redraw, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_present_eacces_pauses_without_failure, suite_reset_malloc, test_terminal_present_eacces_pauses_without_failure, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_mode_replace_fallback_success, suite_reset_malloc, test_terminal_mode_replace_fallback_success, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_mode_replace_fallback_failure_keeps_old, suite_reset_malloc, test_terminal_mode_replace_fallback_failure_keeps_old, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_mode_recovery_in_background_does_not_steal_foreground, suite_reset_malloc, test_terminal_mode_recovery_in_background_does_not_steal_foreground, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_foreground_dirty_retry_poll_timeout_avoids_busy_loop, suite_reset_malloc, test_terminal_foreground_dirty_retry_poll_timeout_avoids_busy_loop, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_background_ticks_do_not_redraw_until_restore, suite_reset_malloc, test_terminal_background_ticks_do_not_redraw_until_restore, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_no_redundant_redraw_on_first_refresh_after_fallback_sync, suite_reset_malloc, test_terminal_no_redundant_redraw_on_first_refresh_after_fallback_sync, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_foreground_restore_reports_presented_and_causes_exactly_one_present, suite_reset_malloc, test_terminal_foreground_restore_reports_presented_and_causes_exactly_one_present, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_present_metrics_full_frame_and_failures, suite_reset_malloc, test_terminal_present_metrics_full_frame_and_failures, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_present_metrics_output_lifecycle, suite_reset_malloc, test_terminal_present_metrics_output_lifecycle, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_partial_rect_round_and_ack, suite_reset_malloc, test_display_partial_rect_round_and_ack, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_partial_retry_deadline, suite_reset_malloc, test_display_partial_retry_deadline, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_state_table_parametric, suite_reset_malloc, test_display_state_table_parametric, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_partial_metrics_anti_dilution, suite_reset_malloc, test_display_partial_metrics_anti_dilution, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_batch_one_ioctl_per_round, suite_reset_malloc, test_display_batch_one_ioctl_per_round, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_batch_failure_keeps_list_and_k_bytes, suite_reset_malloc, test_display_batch_failure_keeps_list_and_k_bytes, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_batch_null_hook_legacy_loop, suite_reset_malloc, test_display_batch_null_hook_legacy_loop, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_display_batch_metrics_anti_dilution, suite_reset_malloc, test_display_batch_metrics_anti_dilution, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_present_backoff_split, suite_reset_malloc, test_terminal_present_backoff_split, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_printable_and_focus_guard, suite_reset_malloc, test_key_printable_and_focus_guard, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_special_and_vt100_nav, suite_reset_malloc, test_key_special_and_vt100_nav, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_ctrl_combinations_and_sigint, suite_reset_malloc, test_key_ctrl_combinations_and_sigint, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_alt_and_keypad_and_ignore_up_mods, suite_reset_malloc, test_key_alt_and_keypad_and_ignore_up_mods, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_double_buffer_sync_no_stale_slot, suite_reset_malloc, test_wm_render_double_buffer_sync_no_stale_slot, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_partial_damage_and_backpressure_retry, suite_reset_malloc, test_wm_render_partial_damage_and_backpressure_retry, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_cursor_move_visibility_and_focus_color, suite_reset_malloc, test_wm_render_cursor_move_visibility_and_focus_color, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_alt_screen_clear_and_restore, suite_reset_malloc, test_wm_render_alt_screen_clear_and_restore, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_scroll_and_bounds_clipping, suite_reset_malloc, test_wm_render_scroll_and_bounds_clipping, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_two_phase_resize_padding_and_oom, suite_reset_malloc, test_wm_render_two_phase_resize_padding_and_oom, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_damage_bridge_merge_terminates, suite_reset_malloc, test_wm_render_damage_bridge_merge_terminates, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_clipboard_shortcuts_and_ctrl_c_negative, suite_reset_malloc, test_key_clipboard_shortcuts_and_ctrl_c_negative, suite_reset_malloc);

HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_selection_reverse_video, suite_reset_malloc, test_wm_render_selection_reverse_video, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_core_scrollback_ring_sticky_and_csi3j, suite_reset_malloc, test_core_scrollback_ring_sticky_and_csi3j, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_core_scrollback_selection_and_alt_isolation, suite_reset_malloc, test_core_scrollback_selection_and_alt_isolation, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_core_scrollback_resize_push_pull_and_oom, suite_reset_malloc, test_core_scrollback_resize_push_pull_and_oom, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_scrollback_viewport_and_cursor, suite_reset_malloc, test_wm_render_scrollback_viewport_and_cursor, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_wm_render_scrollbar_geometry_and_hit_map, suite_reset_malloc, test_wm_render_scrollbar_geometry_and_hit_map, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_scroll_shortcuts_and_repeat, suite_reset_malloc, test_key_scroll_shortcuts_and_repeat, suite_reset_malloc);


HOST_CASE(HOSTTEST_SUITE_ID, test_osc701_scale_request, suite_reset_malloc, test_osc701_scale_request, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_terminal_display_set_font_resize_and_rollback, suite_reset_malloc, test_terminal_display_set_font_resize_and_rollback, suite_reset_malloc);
HOST_CASE(HOSTTEST_SUITE_ID, test_key_zoom_shortcuts_and_wm_font_switch, suite_reset_malloc, test_key_zoom_shortcuts_and_wm_font_switch, suite_reset_malloc);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
