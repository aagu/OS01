/* @os01-test
 * id: test_terminal_wm
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * link: terminal-wm
 * scenarios: [gui.terminal.windowed]
 */
#include "test_framework.h"
#include "terminal_core.h"
#include "terminal_key.h"
#include "terminal_wm_render.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── malloc OOM injection wrapper ─────────────────────────────────── */
extern void *__real_malloc(size_t size);
static int g_fail_malloc_countdown = 0;

void *__wrap_malloc(size_t size)
{
    if (g_fail_malloc_countdown > 0) {
        g_fail_malloc_countdown--;
        if (g_fail_malloc_countdown == 0) {
            return NULL;
        }
    }
    return __real_malloc(size);
}

/* ── Minimal in-memory 8x16 PSF2 test font ────────────────────────── */
#define TEST_FONT_W 8u
#define TEST_FONT_H 16u
#define TEST_FONT_GLYPHS 128u

typedef struct {
    psf2_t  hdr;
    uint8_t glyphs[TEST_FONT_GLYPHS][TEST_FONT_H];
} test_psf2_t;

static test_psf2_t g_font;

static void init_test_font(void)
{
    memset(&g_font, 0, sizeof(g_font));
    g_font.hdr.magic         = PSF2_MAGIC;
    g_font.hdr.version       = 0u;
    g_font.hdr.headersize    = sizeof(psf2_t);
    g_font.hdr.flags         = 0u;
    g_font.hdr.numglyph      = TEST_FONT_GLYPHS;
    g_font.hdr.bytesperglyph = TEST_FONT_H;
    g_font.hdr.height        = TEST_FONT_H;
    g_font.hdr.width         = TEST_FONT_W;

    /* Populate distinct bitmaps for printable ASCII ('!'..'~'). */
    for (uint32_t c = 0x21u; c <= 0x7Eu; ++c) {
        /* Top row holds the ASCII code as a bit pattern so every glyph is unique. */
        g_font.glyphs[c][0] = (uint8_t)(c | 0x80u);
        g_font.glyphs[c][1] = 0xFFu;
        g_font.glyphs[c][2] = (uint8_t)c;
    }
    /* Space (' ') stays all zeros. */
}

static void feed_str(term_core_t *core, const char *s)
{
    while (*s) {
        term_core_input(core, (uint8_t)*s++);
    }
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

TEST_FUNC(test_key_printable_and_focus_guard)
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

TEST_FUNC(test_key_special_and_vt100_nav)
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

TEST_FUNC(test_key_ctrl_combinations_and_sigint)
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

TEST_FUNC(test_key_alt_and_keypad_and_ignore_up_mods)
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

TEST_FUNC(test_wm_render_double_buffer_sync_no_stale_slot)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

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

TEST_FUNC(test_wm_render_partial_damage_and_backpressure_retry)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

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

TEST_FUNC(test_wm_render_cursor_move_visibility_and_focus_color)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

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

TEST_FUNC(test_wm_render_alt_screen_clear_and_restore)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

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

TEST_FUNC(test_wm_render_scroll_and_bounds_clipping)
{
    init_test_font();
    /* Deliberately use non-multiple pixel dimensions (width=68, height=54 -> 8 cols x 3 rows, 4px+6px padding). */
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 3, 8);
    const uint32_t W = 68u;
    const uint32_t H = 54u;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));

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

TEST_FUNC(test_wm_render_two_phase_resize_padding_and_oom)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    const uint32_t W1 = 64u, H1 = 64u;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W1, H1, FG_COLOR, BG_COLOR, UNFOCUSED_CURSOR));
    feed_str(&core, "KEEP");
    term_wm_render_flush(&r);

    uint32_t *orig_shadow = r.shadow;

    /* Inject OOM on next malloc: alloc_shadow must return NULL and r must stay untouched. */
    g_fail_malloc_countdown = 1;
    uint32_t *oom_shadow = term_wm_render_alloc_shadow(120u, 85u, BG_COLOR);
    assert_true(oom_shadow == NULL);
    assert_eq(r.shadow, orig_shadow);
    assert_eq(r.width, W1);
    assert_eq(r.height, H1);

    /* Two-phase resize where term_core_resize fails (OOM on its 2nd alloc): roll back shadow. */
    uint32_t *staged = term_wm_render_alloc_shadow(120u, 85u, BG_COLOR);
    assert_true(staged != NULL);
    g_fail_malloc_countdown = 2;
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

TEST_FUNC(test_wm_render_damage_bridge_merge_terminates)
{
    init_test_font();
    term_core_t core; memset(&core, 0, sizeof(core));
    term_core_init(&core, 4, 8);
    core.cursor_visible = false;
    const uint32_t W = 8u * TEST_FONT_W;
    const uint32_t H = 4u * TEST_FONT_H;

    term_wm_render_t r;
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H,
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
    assert_true(term_wm_render_init(&r, &g_font.hdr, &core, W, H,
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

TEST_LIST_BEGIN
    TEST_ENTRY(test_key_printable_and_focus_guard),
    TEST_ENTRY(test_key_special_and_vt100_nav),
    TEST_ENTRY(test_key_ctrl_combinations_and_sigint),
    TEST_ENTRY(test_key_alt_and_keypad_and_ignore_up_mods),
    TEST_ENTRY(test_wm_render_double_buffer_sync_no_stale_slot),
    TEST_ENTRY(test_wm_render_partial_damage_and_backpressure_retry),
    TEST_ENTRY(test_wm_render_cursor_move_visibility_and_focus_color),
    TEST_ENTRY(test_wm_render_alt_screen_clear_and_restore),
    TEST_ENTRY(test_wm_render_scroll_and_bounds_clipping),
    TEST_ENTRY(test_wm_render_two_phase_resize_padding_and_oom),
    TEST_ENTRY(test_wm_render_damage_bridge_merge_terminates),
    TEST_ENTRY(test_key_clipboard_shortcuts_and_ctrl_c_negative),
    TEST_ENTRY(test_wm_render_selection_reverse_video),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
}
