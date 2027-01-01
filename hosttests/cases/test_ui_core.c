/* @os01-test
 * id: test_ui_core
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: ui-core
 * framework: none
 * scenarios: [gui.gui7b.declarative_core]
 */
#define HOSTTEST_SUITE_ID ui_core
#include "test_framework.h"

#include <gfx_m3.h>
#include <ui/ui.h>
#include <ui/wm_bridge.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Deterministic fontless text width callback:
 * ASCII = 8px, CJK/wide (>= 0x1100) = 16px, scaled linearly by size_px/16. */
static int32_t mock_text_measure(uint32_t cp, int32_t size_px, bool monospace, void *user)
{
    (void)user;
    if (size_px <= 0) size_px = 16;
    if (monospace) {
        return (8 * size_px) / 16;
    }
    if (cp >= 0x1100u) {
        return (16 * size_px) / 16;
    }
    return (8 * size_px) / 16;
}

static ui_ctx_t *make_ctx(int32_t w, int32_t h, uint32_t scale_pct)
{
    ui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.viewport_w = w;
    cfg.viewport_h = h;
    cfg.scale_pct = scale_pct;
    cfg.theme_seed = UI_SEED_SAGE;
    cfg.theme_dark = false;
    cfg.text_measure = mock_text_measure;
    return ui_ctx_create(&cfg);
}

static ui_style_t box_fixed(int32_t w, int32_t h, uint32_t bg)
{
    ui_style_t s;
    memset(&s, 0, sizeof(s));
    s.w = UI_SIZE_FIXED(w);
    s.h = UI_SIZE_FIXED(h);
    s.bg_argb = bg;
    return s;
}

/* ── 1. Arena Allocator, O(1) Reset & OOM Graceful Degradation ────── */
static void test_arena_reset_and_oom(void)
{
    ui_ctx_t *ctx = make_ctx(800, 600, 100);
    assert_true(ctx != NULL);

    size_t first_used = 0;
    for (int f = 0; f < 100; f++) {
        ui_begin_frame(ctx);
        UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_FIXED(800), .h = UI_SIZE_FIXED(600) })) {
            for (int i = 0; i < 10; i++) {
                UI_ID_INDEX(ctx, (uint64_t)i) {
                    ui_rect(ctx, "item", box_fixed(40, 20, 0xFF336699u));
                }
            }
        }
        assert_eq(ui_end_frame(ctx), 0);
        ui_stats_t st;
        ui_get_stats(ctx, &st);
        assert_true(!st.arena_oom);
        assert_true(!st.stack_unbalanced);
        if (f == 0) {
            first_used = st.arena_used;
            assert_true(first_used > 0);
        } else {
            /* Zero per-frame growth: identical frame uses identical arena bytes */
            assert_eq(st.arena_used, first_used);
            assert_eq(st.arena_peak, first_used);
        }
    }
    ui_ctx_destroy(ctx);

    /* OOM graceful degradation with minimum arena (16 KiB) */
    ui_config_t oom_cfg;
    memset(&oom_cfg, 0, sizeof(oom_cfg));
    oom_cfg.viewport_w = 400;
    oom_cfg.viewport_h = 300;
    oom_cfg.scale_pct = 100;
    oom_cfg.arena_bytes = UI_MIN_ARENA_BYTES;
    oom_cfg.text_measure = mock_text_measure;
    ui_ctx_t *small = ui_ctx_create(&oom_cfg);
    assert_true(small != NULL);

    ui_begin_frame(small);
    UI_COLUMN(small, "root", ((ui_style_t){ .w = UI_SIZE_FIXED(400), .h = UI_SIZE_FIXED(300) })) {
        for (int i = 0; i < 500; i++) {
            UI_ID_INDEX(small, (uint64_t)i) {
                ui_rect(small, "r", box_fixed(10, 10, 0xFF112233u));
            }
        }
    }
    assert_eq(ui_end_frame(small), -1);
    ui_stats_t oom_st;
    ui_get_stats(small, &oom_st);
    assert_true(oom_st.arena_oom);

    /* Next frame with normal tree recovers cleanly */
    ui_begin_frame(small);
    UI_COLUMN(small, "root", ((ui_style_t){ .w = UI_SIZE_FIXED(400), .h = UI_SIZE_FIXED(300) })) {
        ui_rect(small, "ok", box_fixed(50, 50, 0xFF44AA44u));
    }
    assert_eq(ui_end_frame(small), 0);
    ui_get_stats(small, &oom_st);
    assert_true(!oom_st.arena_oom);

    ui_ctx_destroy(small);
}

/* ── 2. C11 Scoped Macros & Unbalanced Stack Recovery ───────────── */
static void test_macros_and_unbalanced_stack(void)
{
    ui_ctx_t *ctx = make_ctx(600, 400, 100);
    assert_true(ctx != NULL);

    ui_begin_frame(ctx);
    ui_id_t id0 = 0, id1 = 0, id_scoped = 0;
    /* Same-line / nested macro expansion + UI_ID_SCOPE + UI_ID_INDEX */
    UI_ROW(ctx, "top", ((ui_style_t){ .w = UI_SIZE_FIXED(600), .h = UI_SIZE_FIXED(400) })) {
        UI_ID_INDEX(ctx, 0) { id0 = ui_rect(ctx, "btn", box_fixed(40, 20, 0xFF111111u)).id; }
        UI_ID_INDEX(ctx, 1) { id1 = ui_rect(ctx, "btn", box_fixed(40, 20, 0xFF222222u)).id; }
        UI_ID_SCOPE(ctx, "panel") {
            UI_ID_INDEX(ctx, 0) { id_scoped = ui_rect(ctx, "btn", box_fixed(40, 20, 0xFF333333u)).id; }
        }
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_true(id0 != 0 && id1 != 0 && id_scoped != 0);
    assert_true(id0 != id1);
    assert_true(id0 != id_scoped);
    assert_true(id1 != id_scoped);

    /* Unbalanced stack (missing ui_end_box) must be detected and cleaned up */
    ui_begin_frame(ctx);
    ui_begin_box(ctx, "unclosed", box_fixed(100, 100, 0xFF000000u));
    ui_rect(ctx, "child", box_fixed(20, 20, 0xFFFFFFFFu));
    /* Intentionally omit ui_end_box */
    assert_eq(ui_end_frame(ctx), 0);
    ui_stats_t st;
    ui_get_stats(ctx, &st);
    assert_true(st.stack_unbalanced);

    /* Next balanced frame clears stack_unbalanced */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "ok", box_fixed(100, 100, 0xFF000000u)) {
        ui_rect(ctx, "child", box_fixed(20, 20, 0xFFFFFFFFu));
    }
    assert_eq(ui_end_frame(ctx), 0);
    ui_get_stats(ctx, &st);
    assert_true(!st.stack_unbalanced);

    ui_ctx_destroy(ctx);
}

/* ── 3. Pure-Integer Flexbox (Grow, Remainder, Freeze, Shrink, Percent, Justify, Align, Wrap) */
static void test_flexbox_grow_freeze_and_shrink(void)
{
    ui_ctx_t *ctx = make_ctx(300, 200, 100);
    assert_true(ctx != NULL);

    /* 3a. 100px split among 3 equal Grow(1) children -> 34, 33, 33 */
    ui_begin_frame(ctx);
    UI_ROW(ctx, "r1", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(40) })) {
        ui_rect(ctx, "g0", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF111111u }));
        ui_rect(ctx, "g1", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF222222u }));
        ui_rect(ctx, "g2", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF333333u }));
    }
    assert_eq(ui_end_frame(ctx), 0);

    /* Query rectangles on next frame (1-frame layout readback) */
    ui_interact_t g0 = ui_query_interact(ctx, "g0");
    ui_interact_t g1 = ui_query_interact(ctx, "g1");
    ui_interact_t g2 = ui_query_interact(ctx, "g2");
    assert_eq(g0.rect.w, 34);
    assert_eq(g1.rect.w, 33);
    assert_eq(g2.rect.w, 33);
    assert_eq(g0.rect.x, 0);
    assert_eq(g1.rect.x, 34);
    assert_eq(g2.rect.x, 67);

    /* 3b. Iterative freeze: 100px split 1:1 where first has max_w_dp=30 -> 30, 70 */
    ui_begin_frame(ctx);
    UI_ROW(ctx, "r2", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(40) })) {
        ui_rect(ctx, "f0", ((ui_style_t){ .w = UI_SIZE_GROW(1), .max_w_dp = 30, .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF111111u }));
        ui_rect(ctx, "f1", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF222222u }));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq(ui_query_interact(ctx, "f0").rect.w, 30);
    assert_eq(ui_query_interact(ctx, "f1").rect.w, 70);

    /* 3c. Negative-remainder shrink: 100px row with two 80px Fixed children -> shrunk to 50, 50 */
    ui_begin_frame(ctx);
    UI_ROW(ctx, "r3", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(40) })) {
        ui_rect(ctx, "s0", box_fixed(80, 20, 0xFF111111u));
        ui_rect(ctx, "s1", box_fixed(80, 20, 0xFF222222u));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq(ui_query_interact(ctx, "s0").rect.w, 50);
    assert_eq(ui_query_interact(ctx, "s1").rect.w, 50);

    /* 3d. Percent inside Fixed (50% of 200 = 100) and inside Fit parent (degrades cleanly) */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "pct_root", ((ui_style_t){ .w = UI_SIZE_FIXED(200), .h = UI_SIZE_FIXED(200) })) {
        ui_rect(ctx, "half", ((ui_style_t){ .w = UI_SIZE_PERCENT(50), .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF111111u }));
        UI_ROW(ctx, "fit_parent", ((ui_style_t){ .w = UI_SIZE_FIT(), .h = UI_SIZE_FIT() })) {
            ui_rect(ctx, "pct_in_fit", ((ui_style_t){ .w = UI_SIZE_PERCENT(50), .min_w_dp = 40, .h = UI_SIZE_FIXED(20), .bg_argb = 0xFF222222u }));
        }
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq(ui_query_interact(ctx, "half").rect.w, 100);
    assert_eq(ui_query_interact(ctx, "pct_in_fit").rect.w, 40);

    ui_ctx_destroy(ctx);
}

static void test_flexbox_justify_align_wrap_and_stack(void)
{
    ui_ctx_t *ctx = make_ctx(300, 300, 100);
    assert_true(ctx != NULL);

    /* Test all 6 justify modes on 100px row with two 20px children (free=60) */
    const ui_justify_t modes[6] = {
        UI_JUSTIFY_START, UI_JUSTIFY_CENTER, UI_JUSTIFY_END,
        UI_JUSTIFY_SPACE_BETWEEN, UI_JUSTIFY_SPACE_AROUND, UI_JUSTIFY_SPACE_EVENLY
    };
    const int32_t exp_x0[6] = { 0, 30, 60,  0, 15, 20 };
    const int32_t exp_x1[6] = { 20, 50, 80, 80, 65, 60 };

    for (int m = 0; m < 6; m++) {
        ui_begin_frame(ctx);
        UI_ROW(ctx, "jr", ((ui_style_t){
            .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(40), .justify = modes[m]
        })) {
            ui_rect(ctx, "a", box_fixed(20, 10, 0xFF111111u));
            ui_rect(ctx, "b", box_fixed(20, 10, 0xFF222222u));
        }
        assert_eq(ui_end_frame(ctx), 0);
        assert_eq(ui_query_interact(ctx, "a").rect.x, exp_x0[m]);
        assert_eq(ui_query_interact(ctx, "b").rect.x, exp_x1[m]);
    }

    /* Test all 4 align modes on 100x60 row with 20x20 child */
    const ui_align_t aligns[4] = {
        UI_ALIGN_START, UI_ALIGN_CENTER, UI_ALIGN_END, UI_ALIGN_STRETCH
    };
    const int32_t exp_y[4] = { 0, 20, 40, 0 };
    const int32_t exp_h[4] = { 20, 20, 20, 60 };

    for (int a = 0; a < 4; a++) {
        ui_begin_frame(ctx);
        UI_ROW(ctx, "ar", ((ui_style_t){
            .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(60), .align = aligns[a]
        })) {
            ui_style_t cs = box_fixed(20, 20, 0xFF111111u);
            if (aligns[a] == UI_ALIGN_STRETCH) {
                cs.h = UI_SIZE_FIT(); /* stretch applies when cross size is not fixed, or stretches */
            }
            ui_rect(ctx, "c", cs);
        }
        assert_eq(ui_end_frame(ctx), 0);
        ui_interact_t ci = ui_query_interact(ctx, "c");
        assert_eq(ci.rect.y, exp_y[a]);
        assert_eq(ci.rect.h, exp_h[a]);
    }

    /* Multi-line wrap: 100px row with three 45px children, gap=10, cross_gap=8 */
    /* Line 1: w0(0..45) + gap(10) + w1(55..100) = 100; Line 2: w2(0..45, y=20+8=28) */
    ui_begin_frame(ctx);
    UI_ROW(ctx, "wr", ((ui_style_t){
        .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIT(),
        .wrap = true, .gap_dp = 10, .cross_gap_dp = 8
    })) {
        ui_rect(ctx, "w0", box_fixed(45, 20, 0xFF111111u));
        ui_rect(ctx, "w1", box_fixed(45, 20, 0xFF222222u));
        ui_rect(ctx, "w2", box_fixed(45, 20, 0xFF333333u));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq(ui_query_interact(ctx, "w0").rect.x, 0);
    assert_eq(ui_query_interact(ctx, "w0").rect.y, 0);
    assert_eq(ui_query_interact(ctx, "w1").rect.x, 55);
    assert_eq(ui_query_interact(ctx, "w1").rect.y, 0);
    assert_eq(ui_query_interact(ctx, "w2").rect.x, 0);
    assert_eq(ui_query_interact(ctx, "w2").rect.y, 28);

    /* UI_STACK overlaps children at the same origin */
    ui_begin_frame(ctx);
    UI_STACK(ctx, "st", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(100), .padding = UI_EDGES_ALL(10) })) {
        ui_rect(ctx, "back", box_fixed(80, 80, 0xFF111111u));
        ui_rect(ctx, "front", box_fixed(40, 40, 0xFF222222u));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq(ui_query_interact(ctx, "back").rect.x, 10);
    assert_eq(ui_query_interact(ctx, "back").rect.y, 10);
    assert_eq(ui_query_interact(ctx, "front").rect.x, 10);
    assert_eq(ui_query_interact(ctx, "front").rect.y, 10);

    ui_ctx_destroy(ctx);
}

/* ── 4. UTF-8 & CJK Text Wrapping + max_lines ───────────────────── */
static void test_utf8_cjk_text_wrapping(void)
{
    ui_ctx_t *ctx = make_ctx(200, 300, 100);
    assert_true(ctx != NULL);

    /* 6 CJK chars * 16px = 96px. Inside 64px column, wraps to 2 lines (4 + 2). */
    const char *cjk = "\xE4\xB8\xAD\xE6\x96\x87\xE6\xB5\x8B\xE8\xAF\x95\xE6\x8D\xA2\xE8\xA1\x8C"; /* 中文测试换行 */
    ui_text_style_t ts1;
    memset(&ts1, 0, sizeof(ts1));
    ts1.size_dp = 16;
    ts1.color_argb = 0xFF000000u;
    ts1.wrap = true;
    ts1.max_lines = 0;

    ui_text_style_t ts_clamped = ts1;
    ts_clamped.max_lines = 1;

    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "col", ((ui_style_t){ .w = UI_SIZE_FIXED(64), .h = UI_SIZE_FIXED(200) })) {
        ui_text(ctx, "t_wrap", cjk, ts1);
        ui_text(ctx, "t_clamp", cjk, ts_clamped);
    }
    assert_eq(ui_end_frame(ctx), 0);

    ui_interact_t r_wrap = ui_query_interact(ctx, "t_wrap");
    ui_interact_t r_clamp = ui_query_interact(ctx, "t_clamp");
    /* 2 lines must be strictly taller than 1 clamped line */
    assert_true(r_wrap.rect.h > r_clamp.rect.h);
    assert_true(r_clamp.rect.h >= 16);
    assert_true(r_wrap.rect.w <= 64);

    ui_ctx_destroy(ctx);
}

/* ── 5. Three-Form-Factor Responsive Breakpoints ────────────────── */
static void test_form_factor_breakpoints(void)
{
    assert_eq(ui_compute_form_factor(1280, 100), UI_FORM_DESKTOP);
    assert_eq(ui_compute_form_factor(1280, 150), UI_FORM_COMPACT); /* 853 dp */
    assert_eq(ui_compute_form_factor(390, 100), UI_FORM_MOBILE);
    assert_eq(ui_compute_form_factor(1024, 100), UI_FORM_DESKTOP);
    assert_eq(ui_compute_form_factor(1023, 100), UI_FORM_COMPACT);
    assert_eq(ui_compute_form_factor(600, 100), UI_FORM_COMPACT);
    assert_eq(ui_compute_form_factor(599, 100), UI_FORM_MOBILE);

    ui_ctx_t *ctx = make_ctx(1280, 720, 100);
    assert_eq(ui_form_factor(ctx), UI_FORM_DESKTOP);
    int32_t vw = 0, vh = 0;
    ui_get_viewport(ctx, &vw, &vh);
    assert_eq(vw, 1280);
    assert_eq(vh, 720);
    ui_set_scale_pct(ctx, 150);
    assert_eq(ui_form_factor(ctx), UI_FORM_COMPACT);
    ui_set_viewport(ctx, 390, 844);
    ui_get_viewport(ctx, &vw, &vh);
    assert_eq(vw, 390);
    assert_eq(vh, 844);
    ui_set_scale_pct(ctx, 100);
    assert_eq(ui_form_factor(ctx), UI_FORM_MOBILE);
    ui_get_viewport(NULL, &vw, &vh);
    assert_eq(vw, 0);
    assert_eq(vh, 0);
    ui_ctx_destroy(ctx);
}

/* ── 6. State Pool: Hit-Test, Clip Masking, Capture, Focus, Scroll, GC, Rehash */
static void test_state_hit_capture_focus_scroll_and_rehash(void)
{
    ui_ctx_t *ctx = make_ctx(400, 300, 100);
    assert_true(ctx != NULL);

    /* 6a. Reverse paint-order hit-test in UI_STACK + clip masking */
    for (int f = 0; f < 2; f++) {
        if (f == 1) {
            ui_input_event_t mv;
            memset(&mv, 0, sizeof(mv));
            mv.kind = UI_INPUT_POINTER_MOVE;
            mv.x = 20;
            mv.y = 20;
            ui_push_input(ctx, &mv);
        }
        ui_begin_frame(ctx);
        UI_STACK(ctx, "stk", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(100) })) {
            ui_style_t s = box_fixed(80, 80, 0xFF111111u);
            s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
            ui_rect(ctx, "bottom", s);
            ui_rect(ctx, "top", s);
        }
        assert_eq(ui_end_frame(ctx), 0);
    }
    assert_true(ui_query_interact(ctx, "top").hovered);
    assert_true(!ui_query_interact(ctx, "bottom").hovered);

    /* 6b. Pointer capture: press inside -> release inside -> single-frame clicked */
    ui_input_event_t dn;
    memset(&dn, 0, sizeof(dn));
    dn.kind = UI_INPUT_POINTER_BUTTON;
    dn.x = 20; dn.y = 20;
    dn.buttons = UI_MOUSE_LEFT;
    dn.changed_buttons = UI_MOUSE_LEFT;
    ui_push_input(ctx, &dn);

    ui_begin_frame(ctx);
    UI_STACK(ctx, "stk", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(100) })) {
        ui_style_t s = box_fixed(80, 80, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
        ui_rect(ctx, "bottom", s);
        ui_rect(ctx, "top", s);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_true(ui_query_interact(ctx, "top").active);
    assert_true(!ui_query_interact(ctx, "top").clicked);

    ui_input_event_t up = dn;
    up.buttons = 0;
    ui_push_input(ctx, &up);

    ui_interact_t top_up = {0};
    ui_begin_frame(ctx);
    UI_STACK(ctx, "stk", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(100) })) {
        ui_style_t s = box_fixed(80, 80, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
        ui_rect(ctx, "bottom", s);
        top_up = ui_rect(ctx, "top", s);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_true(top_up.clicked);
    assert_true(!top_up.active);
    assert_true(!ui_query_interact(ctx, "top").clicked);

    /* Next idle frame: clicked resets to false */
    ui_begin_frame(ctx);
    UI_STACK(ctx, "stk", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(100) })) {
        ui_style_t s = box_fixed(80, 80, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
        ui_rect(ctx, "bottom", s);
        ui_rect(ctx, "top", s);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_true(!ui_query_interact(ctx, "top").clicked);

    /* 6c. Window focus loss resets active_id */
    ui_push_input(ctx, &dn);
    ui_input_event_t blur;
    memset(&blur, 0, sizeof(blur));
    blur.kind = UI_INPUT_FOCUS;
    blur.focused = false;
    ui_push_input(ctx, &blur);
    ui_begin_frame(ctx);
    UI_STACK(ctx, "stk", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(100) })) {
        ui_style_t s = box_fixed(80, 80, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
        ui_rect(ctx, "bottom", s);
        ui_rect(ctx, "top", s);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_true(!ui_query_interact(ctx, "top").active);

    /* 6d. Clip masking: child at (50, 0) inside 40px-wide clipped parent must NOT be hit at x=55 */
    ui_begin_frame(ctx);
    UI_ROW(ctx, "clip_box", ((ui_style_t){ .w = UI_SIZE_FIXED(40), .h = UI_SIZE_FIXED(40), .clip = true })) {
        ui_style_t s = box_fixed(30, 30, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE;
        ui_rect(ctx, "vis", s);
        ui_rect(ctx, "clipped_out", s);
    }
    assert_eq(ui_end_frame(ctx), 0);

    ui_input_event_t mv_out;
    memset(&mv_out, 0, sizeof(mv_out));
    mv_out.kind = UI_INPUT_POINTER_MOVE;
    mv_out.x = 50; mv_out.y = 10;
    ui_push_input(ctx, &mv_out);
    ui_begin_frame(ctx);
    UI_ROW(ctx, "clip_box", ((ui_style_t){ .w = UI_SIZE_FIXED(40), .h = UI_SIZE_FIXED(40), .clip = true })) {
        ui_style_t s = box_fixed(30, 30, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE;
        ui_rect(ctx, "vis", s);
        ui_rect(ctx, "clipped_out", s);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_true(!ui_query_interact(ctx, "clipped_out").hovered);

    /* 6e. Tab / Shift+Tab focus ring + Enter activate */
    ui_ctx_t *kctx = make_ctx(300, 200, 100);
    for (int f = 0; f < 4; f++) {
        if (f == 1) {
            ui_input_event_t tab;
            memset(&tab, 0, sizeof(tab));
            tab.kind = UI_INPUT_KEY;
            tab.key = UI_KEY_TAB;
            tab.action = UI_KEY_ACTION_DOWN;
            ui_push_input(kctx, &tab);
        } else if (f == 2) {
            ui_input_event_t tab;
            memset(&tab, 0, sizeof(tab));
            tab.kind = UI_INPUT_KEY;
            tab.key = UI_KEY_TAB;
            tab.action = UI_KEY_ACTION_DOWN;
            ui_push_input(kctx, &tab);
        } else if (f == 3) {
            ui_input_event_t ent;
            memset(&ent, 0, sizeof(ent));
            ent.kind = UI_INPUT_KEY;
            ent.key = UI_KEY_ENTER;
            ent.action = UI_KEY_ACTION_DOWN;
            ui_push_input(kctx, &ent);
        }
        ui_interact_t k1_in = {0};
        ui_begin_frame(kctx);
        UI_ROW(kctx, "kr", ((ui_style_t){ .w = UI_SIZE_FIXED(200), .h = UI_SIZE_FIXED(40) })) {
            ui_style_t s = box_fixed(50, 30, 0xFF111111u);
            s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
            ui_rect(kctx, "k0", s);
            k1_in = ui_rect(kctx, "k1", s);
        }
        assert_eq(ui_end_frame(kctx), 0);
        if (f == 1) assert_true(ui_query_interact(kctx, "k0").focused);
        if (f == 2) assert_true(ui_query_interact(kctx, "k1").focused);
        if (f == 3) assert_true(k1_in.clicked);
    }
    /* Shift+Tab goes back to k0 */
    ui_input_event_t stab;
    memset(&stab, 0, sizeof(stab));
    stab.kind = UI_INPUT_KEY;
    stab.key = UI_KEY_TAB;
    stab.modifiers = UI_MOD_LSHIFT;
    stab.action = UI_KEY_ACTION_DOWN;
    ui_push_input(kctx, &stab);
    ui_begin_frame(kctx);
    UI_ROW(kctx, "kr", ((ui_style_t){ .w = UI_SIZE_FIXED(200), .h = UI_SIZE_FIXED(40) })) {
        ui_style_t s = box_fixed(50, 30, 0xFF111111u);
        s.flags = UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE;
        ui_rect(kctx, "k0", s);
        ui_rect(kctx, "k1", s);
    }
    assert_eq(ui_end_frame(kctx), 0);
    assert_true(ui_query_interact(kctx, "k0").focused);
    ui_ctx_destroy(kctx);

    /* 6f. Wheel scroll + inner_h clamping */
    ui_begin_frame(ctx);
    UI_SCROLL(ctx, "sc", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(50), .padding = UI_EDGES_ALL(5) })) {
        ui_rect(ctx, "tall", box_fixed(80, 120, 0xFF111111u));
    }
    assert_eq(ui_end_frame(ctx), 0);

    ui_input_event_t wh;
    memset(&wh, 0, sizeof(wh));
    wh.kind = UI_INPUT_POINTER_WHEEL;
    wh.x = 20; wh.y = 20;
    wh.wheel = -10; /* scroll down strongly -> clamp to 120 - (50 - 10) = 80 */
    ui_push_input(ctx, &wh);
    ui_begin_frame(ctx);
    UI_SCROLL(ctx, "sc", ((ui_style_t){ .w = UI_SIZE_FIXED(100), .h = UI_SIZE_FIXED(50), .padding = UI_EDGES_ALL(5) })) {
        ui_rect(ctx, "tall", box_fixed(80, 120, 0xFF111111u));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq(ui_query_interact(ctx, "sc").scroll_y, 80);

    /* 6g. 2-frame GC & Tombstone Compaction (in-place zero-malloc rehash) */
    ui_config_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.viewport_w = 200;
    scfg.viewport_h = 200;
    scfg.scale_pct = 100;
    scfg.state_cap = 32; /* rehash threshold: tombstones > 32 / 4 = 8 */
    scfg.text_measure = mock_text_measure;
    ui_ctx_t *rctx = ui_ctx_create(&scfg);
    assert_true(rctx != NULL);

    ui_begin_frame(rctx);
    UI_COLUMN(rctx, "root", box_fixed(200, 200, 0)) {
        for (int i = 0; i < 12; i++) {
            UI_ID_INDEX(rctx, (uint64_t)i) {
                ui_rect(rctx, "ephemeral", box_fixed(10, 10, 0xFF111111u));
            }
        }
    }
    assert_eq(ui_end_frame(rctx), 0);

    /* Run 3 frames without those 12 IDs to trigger 2-frame GC + compaction */
    for (int f = 0; f < 3; f++) {
        ui_begin_frame(rctx);
        UI_COLUMN(rctx, "root", box_fixed(200, 200, 0)) {
            ui_rect(rctx, "keeper", box_fixed(10, 10, 0xFF222222u));
        }
        assert_eq(ui_end_frame(rctx), 0);
    }
    ui_stats_t rst;
    ui_get_stats(rctx, &rst);
    assert_true(rst.state_rehash_count >= 1u);
    assert_eq(rst.state_tombstones, 0u);

    /* Custom state persists across frames */
    ui_id_t kid = ui_query_interact(rctx, "keeper").id;
    ui_state_set_custom(rctx, kid, 0xCAFEBABE12345678ULL);
    assert_eq(ui_state_get_custom(rctx, kid), 0xCAFEBABE12345678ULL);

    ui_ctx_destroy(rctx);
    ui_ctx_destroy(ctx);
}

/* ── 7. Command List Diff, Shadows, Custom Canvas & Surface Budget */
static int g_canvas_draw_calls = 0;
static ui_rect_t g_canvas_last_bounds;

static void test_canvas_cb(gfx_surface_t *s, ui_rect_t bounds,
                           const ui_interact_t *interact, void *user)
{
    (void)interact;
    (void)user;
    g_canvas_draw_calls++;
    g_canvas_last_bounds = bounds;
    if (s && s->pixels) {
        gfx_m3_fill_rrect(s, bounds.x, bounds.y, bounds.w, bounds.h, 0, 0xFF00AAFFu);
    }
}

static void test_diff_shadows_canvas_and_budget(void)
{
    ui_ctx_t *ctx = make_ctx(400, 300, 100);
    assert_true(ctx != NULL);

    /* Frame 1: full viewport dirty */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", box_fixed(400, 300, 0xFFFFFFFFu)) {
        ui_style_t card = box_fixed(100, 60, 0xFFEEEEEEu);
        card.elevation = 0;
        ui_rect(ctx, "card", card);
        UI_CUSTOM_CANVAS(ctx, "cv", box_fixed(80, 40, 0), test_canvas_cb, NULL, 1u);
    }
    assert_eq(ui_end_frame(ctx), 0);
    uint32_t dcnt = 0;
    const ui_rect_t *dr = ui_dirty_rects(ctx, &dcnt);
    assert_eq(dcnt, 1u);
    assert_eq(dr[0].x, 0);
    assert_eq(dr[0].y, 0);
    assert_eq(dr[0].w, 400);
    assert_eq(dr[0].h, 300);

    /* Frame 2: identical idle frame -> 0 dirty rects (static canvas skipped!) */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", box_fixed(400, 300, 0xFFFFFFFFu)) {
        ui_style_t card = box_fixed(100, 60, 0xFFEEEEEEu);
        card.elevation = 0;
        ui_rect(ctx, "card", card);
        UI_CUSTOM_CANVAS(ctx, "cv", box_fixed(80, 40, 0), test_canvas_cb, NULL, 1u);
    }
    assert_eq(ui_end_frame(ctx), 0);
    dr = ui_dirty_rects(ctx, &dcnt);
    assert_eq(dcnt, 0u);

    /* Frame 3: enable L2 elevation on card -> dirty rect includes L2 shadow expansion (bottom +20px) */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", box_fixed(400, 300, 0xFFFFFFFFu)) {
        ui_style_t card = box_fixed(100, 60, 0xFFDDDDDDu);
        card.elevation = 2;
        ui_rect(ctx, "card", card);
        UI_CUSTOM_CANVAS(ctx, "cv", box_fixed(80, 40, 0), test_canvas_cb, NULL, 1u);
    }
    assert_eq(ui_end_frame(ctx), 0);
    dr = ui_dirty_rects(ctx, &dcnt);
    assert_true(dcnt >= 1u);
    /* Card is at (0,0,100,60) with L2 shadow (14/14/14/20) -> clipped to viewport: (0,0,114,80) */
    bool found_shadow_dirty = false;
    for (uint32_t i = 0; i < dcnt; i++) {
        if (dr[i].w >= 114 && dr[i].h >= 80 && dr[i].w < 400) {
            found_shadow_dirty = true;
        }
    }
    assert_true(found_shadow_dirty);

    /* Frame 4: bump canvas content_version -> dirty rect around canvas; render invokes callback */
    uint32_t *fb = (uint32_t *)calloc(400u * 300u, sizeof(uint32_t));
    assert_true(fb != NULL);
    gfx_surface_t surf;
    gfx_surface_init(&surf, fb, 400, 300, 400);

    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", box_fixed(400, 300, 0xFFFFFFFFu)) {
        ui_style_t card = box_fixed(100, 60, 0xFFDDDDDDu);
        card.elevation = 2;
        ui_rect(ctx, "card", card);
        UI_CUSTOM_CANVAS(ctx, "cv", box_fixed(80, 40, 0), test_canvas_cb, NULL, 2u);
    }
    assert_eq(ui_end_frame(ctx), 0);
    dr = ui_dirty_rects(ctx, &dcnt);
    assert_true(dcnt >= 1u);
    g_canvas_draw_calls = 0;
    ui_render_rects(ctx, &surf, dr, dcnt);
    assert_eq(g_canvas_draw_calls, 1);
    assert_eq(g_canvas_last_bounds.w, 80);
    assert_eq(g_canvas_last_bounds.h, 40);
    assert_eq(fb[60 * 400 + 10], 0xFF00AAFFu);
    free(fb);

    /* Frame 5 & 6: >16 dirty rects coalesce to <= UI_MAX_DIRTY_RECTS (16) */
    for (int f = 0; f < 2; f++) {
        uint32_t col = (f == 0) ? 0xFF111111u : 0xFF222222u;
        ui_begin_frame(ctx);
        UI_ROW(ctx, "many", ((ui_style_t){ .w = UI_SIZE_FIXED(400), .h = UI_SIZE_FIXED(300), .wrap = true, .gap_dp = 2, .cross_gap_dp = 2 })) {
            for (int i = 0; i < 30; i++) {
                UI_ID_INDEX(ctx, (uint64_t)i) {
                    ui_rect(ctx, "cell", box_fixed(12, 12, col));
                }
            }
        }
        assert_eq(ui_end_frame(ctx), 0);
    }
    dr = ui_dirty_rects(ctx, &dcnt);
    assert_true(dcnt > 0u && dcnt <= UI_MAX_DIRTY_RECTS);

    /* 16 MiB double-buffer surface budget boundary checks */
    assert_true(ui_wm_app_surface_budget_ok(1280, 720));
    assert_true(ui_wm_app_surface_budget_ok(2048, 1024));  /* exact 16 MiB */
    assert_true(!ui_wm_app_surface_budget_ok(2048, 1025)); /* 16 MiB + 16 KiB */
    assert_true(ui_wm_app_surface_budget_ok(1920, 1080));  /* 16,588,800 <= 16 MiB */
    assert_true(!ui_wm_app_surface_budget_ok(1920, 1200)); /* 18,432,000 > 16 MiB */
    assert_true(!ui_wm_app_surface_budget_ok(0, 720));
    assert_true(!ui_wm_app_surface_budget_ok(0xFFFFFFFFu, 0xFFFFFFFFu));

    ui_ctx_destroy(ctx);
}

HOST_CASE(HOSTTEST_SUITE_ID, arena_reset_and_oom, NULL, test_arena_reset_and_oom, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, macros_and_unbalanced_stack, NULL, test_macros_and_unbalanced_stack, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, flexbox_grow_freeze_and_shrink, NULL, test_flexbox_grow_freeze_and_shrink, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, flexbox_justify_align_wrap_and_stack, NULL, test_flexbox_justify_align_wrap_and_stack, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, utf8_cjk_text_wrapping, NULL, test_utf8_cjk_text_wrapping, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, form_factor_breakpoints, NULL, test_form_factor_breakpoints, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, state_hit_capture_focus_scroll_and_rehash, NULL, test_state_hit_capture_focus_scroll_and_rehash, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, diff_shadows_canvas_and_budget, NULL, test_diff_shadows_canvas_and_budget, NULL);

static void test_cursor_resolution_and_override(void)
{
    TEST_SUITE("libui centralized cursor resolution and per-frame override");

    ui_ctx_t *ctx = make_ctx(400, 300, 100);
    assert_not_null(ctx);

    /* Build a column with: interactive box, text_input box, disabled box */
    for (int pass = 0; pass < 2; pass++) {
        ui_begin_frame(ctx);
        UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
            ui_style_t s_btn = { .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE };
            ui_style_t s_txt = { .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_TEXT_INPUT };
            ui_style_t s_dis = { .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED };
            ui_rect(ctx, "btn", s_btn);
            ui_rect(ctx, "txt", s_txt);
            ui_rect(ctx, "dis", s_dis);
        }
        assert_eq(ui_end_frame(ctx), 0);
    }

    /* Before any pointer event -> ARROW */
    assert_eq((uint32_t)UI_CURSOR_ARROW, (uint32_t)ui_get_cursor(ctx));

    ui_input_event_t mv;
    memset(&mv, 0, sizeof(mv));
    mv.kind = UI_INPUT_POINTER_MOVE;

    /* Hover interactive box (y=10) -> POINTER */
    mv.x = 20; mv.y = 10;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        ui_rect(ctx, "btn", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE }));
        ui_rect(ctx, "txt", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_TEXT_INPUT }));
        ui_rect(ctx, "dis", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED }));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_POINTER, (uint32_t)ui_get_cursor(ctx));

    /* Hover text input box (y=58) -> TEXT */
    mv.x = 20; mv.y = 58;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        ui_rect(ctx, "btn", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE }));
        ui_rect(ctx, "txt", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_TEXT_INPUT }));
        ui_rect(ctx, "dis", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED }));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_TEXT, (uint32_t)ui_get_cursor(ctx));

    /* Hover disabled box (y=106) -> NOT_ALLOWED */
    mv.x = 20; mv.y = 106;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        ui_rect(ctx, "btn", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE }));
        ui_rect(ctx, "txt", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_TEXT_INPUT }));
        ui_rect(ctx, "dis", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED }));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_NOT_ALLOWED, (uint32_t)ui_get_cursor(ctx));

    /* Per-frame ui_set_cursor override wins, then resets next frame */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        ui_rect(ctx, "btn", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE }));
        ui_rect(ctx, "txt", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_TEXT_INPUT }));
        ui_rect(ctx, "dis", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED }));
    }
    ui_set_cursor(ctx, UI_CURSOR_RESIZE_EW);
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_RESIZE_EW, (uint32_t)ui_get_cursor(ctx));

    /* Pointer leave (-1, -1) resets to ARROW */
    mv.x = -1; mv.y = -1;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root", ((ui_style_t){ .w = UI_SIZE_GROW(1), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        ui_rect(ctx, "btn", ((ui_style_t){ .w = UI_SIZE_FIXED(120), .h = UI_SIZE_FIXED(40), .flags = UI_FLAG_INTERACTIVE }));
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_ARROW, (uint32_t)ui_get_cursor(ctx));

    ui_ctx_destroy(ctx);
}

HOST_CASE(HOSTTEST_SUITE_ID, cursor_resolution_and_override, NULL, test_cursor_resolution_and_override, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
