/* @os01-test
 * id: test_terminal_core
 * layer: host
 * subsystem: terminal
 * timing: strict
 * tier: nightly
 * link: terminal-core
 * scenarios: []
 */
/*
 * test/cases/test_terminal_core.c — VT100 screen-model unit tests.
 *
 * Compiles the REAL user/terminal/terminal_core.c (pure logic).  Exercises:
 * glyph placement, cursor movement, clear ops, scrolling,
 * and the alt-screen (?1049h/?1049l) dual-buffer protocol.
 */
#include "test_framework.h"
#include <terminal_core.h>
#include <string.h>
#include <stdlib.h>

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

TEST_FUNC(test_init_blank) {
    reset();
    assert_eq(0, cell(core.main_buf, 0, 0)->glyph);
    assert_false(core.alt_active);
    assert_true(core.cursor_visible);
}

TEST_FUNC(test_write_glyph) {
    reset();
    term_core_input(&core, 'A');
    assert_eq('A', cell(core.main_buf, 0, 0)->glyph);
    assert_true(term_core_is_dirty(&core, 0, 0));
    assert_eq(1, core.col);          /* cursor advanced */
}

TEST_FUNC(test_newline_cursor) {
    reset();
    term_core_input(&core, 'a');
    term_core_input(&core, '\n');
    assert_eq(0, core.col);
    assert_eq(1, core.row);
    term_core_input(&core, 'b');
    assert_eq('b', cell(core.main_buf, 1, 0)->glyph);
}

TEST_FUNC(test_csi_cursor_move) {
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

TEST_FUNC(test_clear_line) {
    reset();
    term_core_input(&core, 'x'); term_core_input(&core, 'y');
    assert_eq('x', cell(core.main_buf, 0, 0)->glyph);
    /* \e[K clears from cursor to EOL (cursor at col 2) */
    term_core_input(&core, 0x1b); term_core_input(&core, '[');
    term_core_input(&core, 'K');
    assert_eq(0, cell(core.main_buf, 0, 2)->glyph);
    assert_eq('x', cell(core.main_buf, 0, 0)->glyph);  /* before cursor kept */
}

TEST_FUNC(test_clear_screen) {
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

TEST_FUNC(test_clear_display_from_cursor) {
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

TEST_FUNC(test_backspace_erase) {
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

TEST_FUNC(test_clear_display_to_cursor) {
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

TEST_FUNC(test_busybox_clear_command) {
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

TEST_FUNC(test_scroll) {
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

TEST_FUNC(test_alt_screen_protocol) {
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

TEST_FUNC(test_cursor_save_restore_dec) {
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

TEST_FUNC(test_large_resolution_no_clamp) {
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

TEST_FUNC(test_reinit_resizes) {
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
static int g_malloc_fail_nth = 0;   /* 1-based: fail the Nth malloc; 0 = off */
void *__real_malloc(size_t n);
void *__wrap_malloc(size_t n)
{
    if (g_malloc_fail_nth > 0 && --g_malloc_fail_nth == 0) return NULL;
    return __real_malloc(n);
}

TEST_FUNC(test_resize_shrink_keeps_overlap) {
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

TEST_FUNC(test_resize_shrink_keeps_M) {
    term_core_init(&core, 4, 6);
    core.main_buf[1 * 6 + 2].glyph = 'M';
    assert_eq(0, term_core_resize(&core, 2, 3));
    assert_eq('M', core.main_buf[1 * 3 + 2].glyph);
}

TEST_FUNC(test_resize_expand_blank_and_parser_state) {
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

TEST_FUNC(test_resize_enomem_each_array_unchanged) {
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

TEST_FUNC(test_resize_rejects_bad_dims) {
    term_core_init(&core, 3, 4);
    assert_eq(-1, term_core_resize(&core, 0, 4));
    assert_eq(-1, term_core_resize(&core, 3, -1));
    assert_eq(-1, term_core_resize(&core, 0x7fffffff, 0x7fffffff));
    assert_eq(3, core.rows);
}

static void feed_str(const char *s) {
    for (size_t i = 0; s[i]; i++)
        term_core_input(&core, (uint8_t)s[i]);
}

TEST_FUNC(test_tui_csi_params_sgr_osc_utf8) {
    term_core_init(&core, 24, 80);

    /* CSI row;col H (CUP) and SGR 38;5;231m + DECSCUSR \e[2 q + OSC + \e(B */
    feed_str("\x1b(B\x1b]0;dte\x07\x1b[2 q\x1b[38;5;231m\x1b[5;12HX");
    assert_eq(4, core.row);
    assert_eq(12, core.col);
    assert_eq('X', term_core_screen(&core)[4 * 80 + 11].glyph);

    /* CHA (\e[3G) and VPA (\e[10d) */
    feed_str("\x1b[10d\x1b[3GY");
    assert_eq(9, core.row);
    assert_eq(3, core.col);
    assert_eq('Y', term_core_screen(&core)[9 * 80 + 2].glyph);

    /* UTF-8 box-drawing '─' (E2 94 80) advances 1 column, not 3 */
    feed_str("\x1b[2;1H\xe2\x94\x80Z");
    assert_eq(1, core.row);
    assert_eq(2, core.col);
    assert_eq('-', term_core_screen(&core)[1 * 80 + 0].glyph);
    assert_eq('Z', term_core_screen(&core)[1 * 80 + 1].glyph);
}

TEST_FUNC(test_invalid_utf8_bytes_sanitized_to_space) {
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
    feed_str("\x1b[2;1H\xe2\xc3\xa9");
    assert_eq(1, core.row);
    assert_eq(2, core.col);
    assert_eq(' ', term_core_screen(&core)[1 * 80 + 0].glyph);
    assert_eq('?', term_core_screen(&core)[1 * 80 + 1].glyph);
}

TEST_FUNC(test_alt_screen_preserves_cursor_across_xtsave) {
    term_core_init(&core, 24, 80);
    feed_str("\x1b[7;15H");
    assert_eq(6, core.row);
    assert_eq(14, core.col);

    /* Enter alt screen, then emit XTSAVE \e[?1036;1039s + \e[s inside alt */
    feed_str("\x1b[?1049h\x1b[?1036;1039s\x1b[s");
    assert_true(core.alt_active);
    assert_eq(0, core.row);
    assert_eq(0, core.col);

    /* Exit alt screen: main-screen cursor must be restored to (6, 14) */
    feed_str("\x1b[?1049l");
    assert_false(core.alt_active);
    assert_eq(6, core.row);
    assert_eq(14, core.col);
}

TEST_FUNC(test_sgr_colors_and_attributes) {
    term_core_init(&core, 4, 16);

    /* Bold + red fg (31) + 256-color bg (48;5;236 = #303030) */
    feed_str("\x1b[1;31;48;5;236mA");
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
    feed_str("\x1b[7mB");
    term_cell_t *c1 = &term_core_screen(&core)[1];
    term_cell_resolve_colors(c1, 0x00FFFFFFu, 0x00000000u, &rfg, &rbg);
    assert_eq(0x00303030u, rfg);
    assert_eq(0x00F14C4Cu, rbg);

    /* Truecolor fg (38;2;10;20;30) and \e[K preserves current bg */
    feed_str("\x1b[27;38;2;10;20;30mC\x1b[K");
    term_cell_t *c2 = &term_core_screen(&core)[2];
    term_cell_t *c3 = &term_core_screen(&core)[3];
    assert_eq(0xFF0A141Eu, c2->fg);
    assert_eq(0, c3->glyph);
    assert_eq(0xFF303030u, c3->bg);

    /* Reset \e[0m restores defaults (written at col 3 where \e[K left cursor) */
    feed_str("\x1b[0mD");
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

TEST_FUNC(test_osc52_bel_st_empty_and_query_reject)
{
    reset();
    osc52_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    term_core_set_osc52_cb(&core, osc52_capture_cb, &cap);

    /* Valid BEL-terminated OSC 52 */
    feed_str("\x1b]52;c;SGVsbG8=\x07");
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
    feed_str("\x1b]52;;YQ==\x07");
    assert_eq(3, cap.calls);
    assert_eq(1u, cap.last_len);
    assert_eq('a', cap.last_data[0]);

    /* Empty payload clears clipboard (len == 0) */
    feed_str("\x1b]52;c;\x07");
    assert_eq(4, cap.calls);
    assert_eq(0u, cap.last_len);

    /* '?' query must be silently rejected (no callback) */
    feed_str("\x1b]52;c;?\x07");
    assert_eq(4, cap.calls);
}

TEST_FUNC(test_osc52_invalid_base64_and_ctrl_abort)
{
    reset();
    osc52_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    term_core_set_osc52_cb(&core, osc52_capture_cb, &cap);

    /* Invalid selector 'x' */
    feed_str("\x1b]52;x;SGVsbG8=\x07");
    assert_eq(0, cap.calls);

    /* Non-multiple-of-4 Base64 */
    feed_str("\x1b]52;c;SGVsb\x07");
    assert_eq(0, cap.calls);

    /* Invalid character '!' */
    feed_str("\x1b]52;c;SGVs!G8=\x07");
    assert_eq(0, cap.calls);

    /* Misplaced padding '=' */
    feed_str("\x1b]52;c;SGV=bG8=\x07");
    assert_eq(0, cap.calls);

    /* Unexpected control byte 0x03 aborts OSC immediately; subsequent 'Z' prints */
    feed_str("\x1b]52;c;SGVs\x03Z");
    assert_eq(0, cap.calls);
    assert_eq('Z', cell(core.main_buf, 0, 0)->glyph);
}

TEST_FUNC(test_selection_extract_and_utf8_truncate)
{
    reset();
    feed_str("hello   \nworld!  ");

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

TEST_LIST_BEGIN
    TEST_ENTRY(test_init_blank),
    TEST_ENTRY(test_write_glyph),
    TEST_ENTRY(test_newline_cursor),
    TEST_ENTRY(test_csi_cursor_move),
    TEST_ENTRY(test_clear_line),
    TEST_ENTRY(test_clear_screen),
    TEST_ENTRY(test_clear_display_from_cursor),
    TEST_ENTRY(test_backspace_erase),
    TEST_ENTRY(test_clear_display_to_cursor),
    TEST_ENTRY(test_busybox_clear_command),
    TEST_ENTRY(test_scroll),
    TEST_ENTRY(test_alt_screen_protocol),
    TEST_ENTRY(test_cursor_save_restore_dec),
    TEST_ENTRY(test_large_resolution_no_clamp),
    TEST_ENTRY(test_reinit_resizes),
    TEST_ENTRY(test_resize_shrink_keeps_overlap),
    TEST_ENTRY(test_resize_shrink_keeps_M),
    TEST_ENTRY(test_resize_expand_blank_and_parser_state),
    TEST_ENTRY(test_resize_enomem_each_array_unchanged),
    TEST_ENTRY(test_resize_rejects_bad_dims),
    TEST_ENTRY(test_tui_csi_params_sgr_osc_utf8),
    TEST_ENTRY(test_invalid_utf8_bytes_sanitized_to_space),
    TEST_ENTRY(test_alt_screen_preserves_cursor_across_xtsave),
    TEST_ENTRY(test_sgr_colors_and_attributes),
    TEST_ENTRY(test_osc52_bel_st_empty_and_query_reject),
    TEST_ENTRY(test_osc52_invalid_base64_and_ctrl_abort),
    TEST_ENTRY(test_selection_extract_and_utf8_truncate),
TEST_LIST_END

int main() {
    printf("=== Test Runner ===\n");
    int __table_size = sizeof(__test_table) / sizeof(__test_table[0]);
    for (int __i = 0; __i < __table_size; __i++) {
        printf("\n--- %s ---\n", __test_table[__i].name);
        __test_table[__i].fn();
    }
    int failed = __test_stats.failed;
    TEST_RESULTS();
    term_core_free(&core);
    return failed > 0 ? 1 : 0;
}
