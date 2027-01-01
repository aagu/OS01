/* @os01-test
 * id: test_ui_widgets
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * link: ui-core
 * framework: none
 * scenarios: [gui.gui7c.md3_widgets]
 */
#define HOSTTEST_SUITE_ID ui_widgets
#include "test_framework.h"

#include <gfx_m3.h>
#include <ui/ui.h>
#include <ui/widgets.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int32_t mock_text_measure(uint32_t cp, int32_t size_px, bool monospace, void *user)
{
    (void)user;
    if (size_px <= 0) size_px = 16;
    if (monospace) return (8 * size_px) / 16;
    int32_t base = (cp >= 0x1100u) ? 16 : 8;
    int32_t w = (base * size_px) / 16;
    return (w > 0) ? w : 1;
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

static void push_click(ui_ctx_t *ctx, int32_t x, int32_t y)
{
    ui_input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = UI_INPUT_POINTER_MOVE;
    ev.x = x;
    ev.y = y;
    ui_push_input(ctx, &ev);

    ev.kind = UI_INPUT_POINTER_BUTTON;
    ev.buttons = UI_MOUSE_LEFT;
    ev.changed_buttons = UI_MOUSE_LEFT;
    ui_push_input(ctx, &ev);

    ev.buttons = 0u;
    ev.changed_buttons = UI_MOUSE_LEFT;
    ui_push_input(ctx, &ev);
}

static void push_press(ui_ctx_t *ctx, int32_t x, int32_t y)
{
    ui_input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = UI_INPUT_POINTER_MOVE;
    ev.x = x;
    ev.y = y;
    ui_push_input(ctx, &ev);

    ev.kind = UI_INPUT_POINTER_BUTTON;
    ev.buttons = UI_MOUSE_LEFT;
    ev.changed_buttons = UI_MOUSE_LEFT;
    ui_push_input(ctx, &ev);
}

static void push_key(ui_ctx_t *ctx, uint32_t key, uint32_t mods, uint32_t cp)
{
    ui_input_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = UI_INPUT_KEY;
    ev.key = key;
    ev.modifiers = mods;
    ev.codepoint = cp;
    ev.action = UI_KEY_ACTION_DOWN;
    ui_push_input(ctx, &ev);
}

/* ── 1. Basic Interactive Controls ───────────────────────────────── */

static void test_basic_controls_and_slider(void)
{
    ui_ctx_t *ctx = make_ctx(800, 600, 100u);
    assert_true(ctx != NULL);

    bool sw = false;
    bool cb = false;
    int32_t rad = 0;
    int32_t slider = 20;
    bool chip_sel = false;
    int btn_clicks = 0;
    int disabled_clicks = 0;

    ui_style_t col;
    memset(&col, 0, sizeof(col));
    col.w = UI_SIZE_GROW(1);
    col.h = UI_SIZE_GROW(1);
    col.padding = UI_EDGES_ALL(16);
    col.gap_dp = 8;

    /* Frame 1: establish layout rects */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        if (ui_button(ctx, "btn_ok", "OK", GFX_ICON_APPS, UI_BTN_FILLED, true)) btn_clicks++;
        if (ui_button(ctx, "btn_dis", "No", GFX_ICON_COUNT, UI_BTN_OUTLINED, false)) disabled_clicks++;
        (void)ui_icon_button(ctx, "ib_1", GFX_ICON_SEARCH, UI_ICON_BTN_TONAL, false, true);
        (void)ui_switch(ctx, "sw_1", "Switch", &sw, true);
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);

    ui_rect_t r_btn = ui_query_interact(ctx, "btn_ok").rect;
    ui_rect_t r_dis = ui_query_interact(ctx, "btn_dis").rect;
    ui_rect_t r_sw  = ui_query_interact(ctx, "sw_1").rect;
    ui_rect_t r_cb  = ui_query_interact(ctx, "cb_1").rect;
    ui_rect_t r_rad = ui_query_interact(ctx, "rad_1").rect;
    ui_rect_t r_sl  = ui_query_interact(ctx, "sl_1").rect;
    ui_rect_t r_ch  = ui_query_interact(ctx, "ch_1").rect;
    assert_true(r_btn.w > 0 && r_sl.w > 100);

    /* Click enabled button */
    push_click(ctx, r_btn.x + 10, r_btn.y + 10);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        if (ui_button(ctx, "btn_ok", "OK", GFX_ICON_APPS, UI_BTN_FILLED, true)) btn_clicks++;
        if (ui_button(ctx, "btn_dis", "No", GFX_ICON_COUNT, UI_BTN_OUTLINED, false)) disabled_clicks++;
        (void)ui_switch(ctx, "sw_1", "Switch", &sw, true);
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(btn_clicks, 1);

    /* Click disabled button -> must not fire */
    push_click(ctx, r_dis.x + 10, r_dis.y + 10);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        if (ui_button(ctx, "btn_ok", "OK", GFX_ICON_APPS, UI_BTN_FILLED, true)) btn_clicks++;
        if (ui_button(ctx, "btn_dis", "No", GFX_ICON_COUNT, UI_BTN_OUTLINED, false)) disabled_clicks++;
        (void)ui_switch(ctx, "sw_1", "Switch", &sw, true);
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(disabled_clicks, 0);

    /* Toggle Switch, Checkbox, Radio, Chip via clicks */
    r_sw = ui_query_interact(ctx, "sw_1").rect;
    push_click(ctx, r_sw.x + 10, r_sw.y + 10);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) { (void)ui_switch(ctx, "sw_1", "Switch", &sw, true); }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(sw == true);

    /* Re-establish full tree, then toggle checkbox, radio, chip */
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    r_cb  = ui_query_interact(ctx, "cb_1").rect;
    r_rad = ui_query_interact(ctx, "rad_1").rect;
    r_sl  = ui_query_interact(ctx, "sl_1").rect;
    r_ch  = ui_query_interact(ctx, "ch_1").rect;

    push_click(ctx, r_cb.x + 10, r_cb.y + 10);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(cb == true);

    push_click(ctx, r_rad.x + 10, r_rad.y + 10);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(rad, 1);

    push_click(ctx, r_ch.x + 10, r_ch.y + 10);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_checkbox(ctx, "cb_1", "Check", &cb, true);
        (void)ui_radio(ctx, "rad_1", "Opt 1", &rad, 1, true);
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
        (void)ui_chip(ctx, "ch_1", "Filter", GFX_ICON_SETTINGS, UI_CHIP_FILTER, &chip_sel, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(chip_sel == true);

    /* Slider pointer drag to ~50% + keyboard stepping + End/Home */
    push_press(ctx, r_sl.x + r_sl.w / 2, r_sl.y + r_sl.h / 2);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(slider >= 45 && slider <= 55);

    int32_t before_key = slider;
    push_key(ctx, UI_KEY_RIGHT, 0u, 0u);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(slider, before_key + 5);

    push_key(ctx, UI_KEY_END, 0u, 0u);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(slider, 100);

    push_key(ctx, UI_KEY_HOME, 0u, 0u);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "root_col", col) {
        (void)ui_slider(ctx, "sl_1", &slider, 0, 100, 5, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(slider, 0);

    ui_ctx_destroy(ctx);
}

/* ── 2. NavigationRail, NavigationBar, Tabs Arrow Navigation ─────── */

static void test_navigation_arrow_keys(void)
{
    ui_ctx_t *ctx = make_ctx(1024, 600, 100u);
    assert_true(ctx != NULL);

    static const ui_nav_item_t items[3] = {
        { GFX_ICON_APPS, "One" },
        { GFX_ICON_FILES, "Two" },
        { GFX_ICON_SETTINGS, "Three" }
    };
    static const char *const tabs[3] = { "Alpha", "Beta", "Gamma" };
    int32_t rail_sel = 0;
    int32_t tab_sel = 0;

    ui_style_t row;
    memset(&row, 0, sizeof(row));
    row.w = UI_SIZE_GROW(1);
    row.h = UI_SIZE_GROW(1);

    ui_begin_frame(ctx);
    UI_ROW(ctx, "nav_root", row) {
        (void)ui_nav_rail(ctx, "rail", items, 3u, &rail_sel);
        (void)ui_tabs(ctx, "tabs", tabs, 3u, &tab_sel);
    }
    assert_true(ui_end_frame(ctx) == 0);

    /* Tab focuses first rail item, Down moves rail_sel 0 -> 1 */
    push_key(ctx, UI_KEY_TAB, 0u, 0u);
    ui_begin_frame(ctx);
    UI_ROW(ctx, "nav_root", row) {
        (void)ui_nav_rail(ctx, "rail", items, 3u, &rail_sel);
        (void)ui_tabs(ctx, "tabs", tabs, 3u, &tab_sel);
    }
    assert_true(ui_end_frame(ctx) == 0);

    push_key(ctx, UI_KEY_DOWN, 0u, 0u);
    ui_begin_frame(ctx);
    UI_ROW(ctx, "nav_root", row) {
        (void)ui_nav_rail(ctx, "rail", items, 3u, &rail_sel);
        (void)ui_tabs(ctx, "tabs", tabs, 3u, &tab_sel);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(rail_sel, 1);

    /* Tab twice from rail item 1 -> rail item 2 -> tabs tab 0; Right moves tabs 0 -> 1 */
    for (int t = 0; t < 2; t++) {
        push_key(ctx, UI_KEY_TAB, 0u, 0u);
        ui_begin_frame(ctx);
        UI_ROW(ctx, "nav_root", row) {
            (void)ui_nav_rail(ctx, "rail", items, 3u, &rail_sel);
            (void)ui_tabs(ctx, "tabs", tabs, 3u, &tab_sel);
        }
        assert_true(ui_end_frame(ctx) == 0);
    }
    push_key(ctx, UI_KEY_RIGHT, 0u, 0u);
    ui_begin_frame(ctx);
    UI_ROW(ctx, "nav_root", row) {
        (void)ui_nav_rail(ctx, "rail", items, 3u, &rail_sel);
        (void)ui_tabs(ctx, "tabs", tabs, 3u, &tab_sel);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(tab_sel, 1);

    ui_ctx_destroy(ctx);
}

/* ── 3. 10,000-Row UI_VIRTUAL_LIST O(visible) Arena & Wheel Scroll ─ */

static void test_virtual_list_10k_rows(void)
{
    ui_ctx_t *ctx = make_ctx(800, 480, 100u);
    assert_true(ctx != NULL);

    ui_style_t vl_st;
    memset(&vl_st, 0, sizeof(vl_st));
    vl_st.w = UI_SIZE_GROW(1);
    vl_st.h = UI_SIZE_GROW(1);

    uint32_t built_count = 0u;
    uint32_t min_idx = 100000u, max_idx = 0u;

    /* Frame 1 */
    ui_begin_frame(ctx);
    UI_VIRTUAL_LIST(ctx, "vlist_10k", 10000u, 48, vl_st, idx) {
        built_count++;
        if (idx < min_idx) min_idx = idx;
        if (idx > max_idx) max_idx = idx;
        char lbl[32];
        snprintf(lbl, sizeof(lbl), "Row %u", idx);
        (void)ui_list_item(ctx, "row", lbl, NULL, GFX_ICON_FILES, NULL, false, true);
    }
    assert_true(ui_end_frame(ctx) == 0);

    ui_stats_t st;
    ui_get_stats(ctx, &st);
    assert_true(built_count > 0u && built_count <= 20u);
    assert_true(st.arena_used < 64u * 1024u);

    ui_interact_t vl = ui_query_interact(ctx, "vlist_10k");
    assert_eq(vl.content_h, 480000);

    /* Frame 2 settles scrollbar overlay; Frame 3 identical idle -> 0 dirty rects */
    for (int f = 0; f < 2; f++) {
        ui_begin_frame(ctx);
        UI_VIRTUAL_LIST(ctx, "vlist_10k", 10000u, 48, vl_st, idx) {
            char lbl[32];
            snprintf(lbl, sizeof(lbl), "Row %u", idx);
            (void)ui_list_item(ctx, "row", lbl, NULL, GFX_ICON_FILES, NULL, false, true);
        }
        assert_true(ui_end_frame(ctx) == 0);
    }
    uint32_t dirty = 99u;
    (void)ui_dirty_rects(ctx, &dirty);
    assert_eq(dirty, 0u);

    /* Wheel scroll down 10 notches -> visible window shifts down */
    ui_input_event_t wev;
    memset(&wev, 0, sizeof(wev));
    wev.kind = UI_INPUT_POINTER_WHEEL;
    wev.x = 200;
    wev.y = 200;
    wev.wheel = -10; /* scroll down 400px */
    ui_push_input(ctx, &wev);

    min_idx = 100000u;
    max_idx = 0u;
    ui_begin_frame(ctx);
    UI_VIRTUAL_LIST(ctx, "vlist_10k", 10000u, 48, vl_st, idx) {
        if (idx < min_idx) min_idx = idx;
        if (idx > max_idx) max_idx = idx;
        char lbl[32];
        snprintf(lbl, sizeof(lbl), "Row %u", idx);
        (void)ui_list_item(ctx, "row", lbl, NULL, GFX_ICON_FILES, NULL, false, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(min_idx >= 5u);
    assert_true(max_idx > 12u);

    ui_ctx_destroy(ctx);
}

/* ── 4. UTF-8 TextField Editing, Selection, Clipboard & Caret ────── */

typedef struct mock_clip {
    char   buf[256];
    size_t len;
    int    paste_requests;
} mock_clip_t;

static void mock_clip_set(const char *utf8, size_t len, void *u)
{
    mock_clip_t *mc = (mock_clip_t *)u;
    if (len >= sizeof(mc->buf)) len = sizeof(mc->buf) - 1u;
    memcpy(mc->buf, utf8, len);
    mc->buf[len] = '\0';
    mc->len = len;
}

static void mock_clip_req(void *u)
{
    mock_clip_t *mc = (mock_clip_t *)u;
    mc->paste_requests++;
}

static void test_textfield_utf8_and_clipboard(void)
{
    ui_ctx_t *ctx = make_ctx(800, 400, 100u);
    assert_true(ctx != NULL);

    mock_clip_t mc;
    memset(&mc, 0, sizeof(mc));
    ui_clipboard_hooks_t hooks = { mock_clip_set, mock_clip_req, &mc };
    ui_set_clipboard_hooks(ctx, &hooks);

    char buf[64] = "";
    ui_textfield_state_t tf;
    memset(&tf, 0, sizeof(tf));
    tf.buf = buf;
    tf.cap = sizeof(buf);

    ui_textfield_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.label = "Name";
    opts.placeholder = "Type...";
    opts.variant = UI_TEXTFIELD_OUTLINED;
    opts.enabled = true;

    /* Frame 1: lay out and focus via click */
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    ui_rect_t r = ui_query_interact(ctx, "tf1").rect;
    assert_true(r.w > 100);

    push_click(ctx, r.x + 10, r.y + r.h / 2);
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(ui_query_interact(ctx, "tf1").focused);

    /* Type 'A', Space, CJK '中' (U+4E2D), '!' */
    push_key(ctx, 0x1Eu, 0u, 'A');
    push_key(ctx, UI_KEY_SPACE, 0u, ' ');
    push_key(ctx, 0u, 0u, 0x4E2Du);
    push_key(ctx, 0u, 0u, '!');
    ui_begin_frame(ctx);
    uint32_t res = ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true((res & UI_TEXTFIELD_CHANGED) != 0u);
    assert_true(strcmp(tf.buf, "A \xE4\xB8\xAD!") == 0);
    assert_eq(tf.len, 6u);
    assert_eq(tf.cursor, 6u);

    /* Left + Backspace deletes '中' (3 UTF-8 bytes) cleanly */
    push_key(ctx, UI_KEY_LEFT, 0u, 0u);
    push_key(ctx, UI_KEY_BACKSPACE, 0u, 0u);
    ui_begin_frame(ctx);
    res = ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(strcmp(tf.buf, "A !") == 0);

    /* Ctrl+A, Ctrl+C -> copies "A !" */
    push_key(ctx, UI_KEY_A, UI_MOD_LCTRL, 'a');
    push_key(ctx, UI_KEY_C, UI_MOD_LCTRL, 'c');
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(strcmp(mc.buf, "A !") == 0);

    /* Ctrl+X -> cuts selection */
    push_key(ctx, UI_KEY_X, UI_MOD_LCTRL, 'x');
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(tf.len, 0u);

    /* Ctrl+V -> requests paste, then UI_INPUT_CLIPBOARD strips \r\n */
    push_key(ctx, UI_KEY_V, UI_MOD_LCTRL, 'v');
    ui_input_event_t cev;
    memset(&cev, 0, sizeof(cev));
    cev.kind = UI_INPUT_CLIPBOARD;
    cev.clip_utf8 = "Hello\r\nOS01";
    cev.clip_len = strlen(cev.clip_utf8);
    ui_push_input(ctx, &cev);
    ui_begin_frame(ctx);
    res = ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(mc.paste_requests, 1);
    assert_true(strcmp(tf.buf, "Hello OS01") == 0);

    /* Enter submits */
    push_key(ctx, UI_KEY_ENTER, 0u, '\n');
    ui_begin_frame(ctx);
    res = ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true((res & UI_TEXTFIELD_SUBMITTED) != 0u);

    /* Click-to-caret at start (pad_x=12 -> rel_x < 0), Delete, End, Shift+Left, Backspace */
    push_click(ctx, r.x + 2, r.y + r.h / 2);
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(tf.cursor, 0u);
    assert_eq(tf.sel_anchor, 0u);

    push_key(ctx, UI_KEY_DELETE, 0u, 0u);
    ui_begin_frame(ctx);
    res = ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true((res & UI_TEXTFIELD_CHANGED) != 0u);
    assert_true(strcmp(tf.buf, "ello OS01") == 0);
    assert_eq(tf.len, 9u);

    push_key(ctx, UI_KEY_END, 0u, 0u);
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(tf.cursor, 9u);
    assert_eq(tf.sel_anchor, 9u);

    push_key(ctx, UI_KEY_LEFT, UI_MOD_LSHIFT, 0u);
    ui_begin_frame(ctx);
    (void)ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(tf.cursor, 8u);
    assert_eq(tf.sel_anchor, 9u);

    push_key(ctx, UI_KEY_BACKSPACE, 0u, 0u);
    ui_begin_frame(ctx);
    res = ui_textfield(ctx, "tf1", &tf, &opts);
    assert_true(ui_end_frame(ctx) == 0);
    assert_true((res & UI_TEXTFIELD_CHANGED) != 0u);
    assert_true(strcmp(tf.buf, "ello OS0") == 0);
    assert_eq(tf.len, 8u);
    assert_eq(tf.cursor, 8u);

    ui_ctx_destroy(ctx);
}

/* ── 5. Dialog Focus Trap & Popover Clamping/Dismissal ───────────── */

static void test_dialog_focus_trap_and_popover(void)
{
    ui_ctx_t *ctx = make_ctx(800, 600, 100u);
    assert_true(ctx != NULL);

    bool dlg_open = true;
    int bg_clicks = 0;
    int dlg_clicks = 0;

    /* Frame 1: background button + open dialog with 2 buttons */
    ui_begin_frame(ctx);
    if (ui_button(ctx, "bg_btn", "Background", GFX_ICON_COUNT, UI_BTN_FILLED, true)) bg_clicks++;
    UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
        if (ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true)) dlg_clicks++;
        if (ui_button(ctx, "dlg_b", "B", GFX_ICON_COUNT, UI_BTN_FILLED, true)) dlg_clicks++;
    }
    assert_true(ui_end_frame(ctx) == 0);

    ui_rect_t r_bg = ui_query_interact(ctx, "bg_btn").rect;
    ui_rect_t r_da = { 0, 0, 0, 0 };
    /* Frame 2: read settled rect of dlg_a inside dialog ID scope */
    ui_begin_frame(ctx);
    if (ui_button(ctx, "bg_btn", "Background", GFX_ICON_COUNT, UI_BTN_FILLED, true)) bg_clicks++;
    UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
        r_da = ui_query_interact(ctx, "dlg_a").rect;
        if (ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true)) dlg_clicks++;
        if (ui_button(ctx, "dlg_b", "B", GFX_ICON_COUNT, UI_BTN_FILLED, true)) dlg_clicks++;
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(r_bg.w > 0 && r_da.w > 0);

    /* Clicking inside the dialog card must reach the dialog button (not scrim) */
    push_click(ctx, r_da.x + 4, r_da.y + r_da.h / 2);
    ui_begin_frame(ctx);
    if (ui_button(ctx, "bg_btn", "Background", GFX_ICON_COUNT, UI_BTN_FILLED, true)) bg_clicks++;
    UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
        if (ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true)) dlg_clicks++;
        if (ui_button(ctx, "dlg_b", "B", GFX_ICON_COUNT, UI_BTN_FILLED, true)) dlg_clicks++;
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(dlg_clicks, 1);
    assert_eq(bg_clicks, 0);
    assert_true(dlg_open == true);

    /* Click on background button coordinates -> blocked by modal scrim! */
    push_click(ctx, r_bg.x + 10, r_bg.y + 10);
    ui_begin_frame(ctx);
    if (ui_button(ctx, "bg_btn", "Background", GFX_ICON_COUNT, UI_BTN_FILLED, true)) bg_clicks++;
    /* Note: clicking scrim dismisses dialog; verify bg_clicks stays 0 */
    UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
        if (ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true)) dlg_clicks++;
        if (ui_button(ctx, "dlg_b", "B", GFX_ICON_COUNT, UI_BTN_FILLED, true)) dlg_clicks++;
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_eq(bg_clicks, 0);
    assert_true(dlg_open == false);

    /* Re-open dialog and verify Tab cycles ONLY inside dialog (never bg_btn) */
    dlg_open = true;
    ui_begin_frame(ctx);
    (void)ui_button(ctx, "bg_btn", "Background", GFX_ICON_COUNT, UI_BTN_FILLED, true);
    UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
        (void)ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true);
        (void)ui_button(ctx, "dlg_b", "B", GFX_ICON_COUNT, UI_BTN_FILLED, true);
    }
    assert_true(ui_end_frame(ctx) == 0);

    ui_id_t bg_id = ui_query_interact(ctx, "bg_btn").id;
    for (int t = 0; t < 4; t++) {
        push_key(ctx, UI_KEY_TAB, 0u, 0u);
        ui_begin_frame(ctx);
        (void)ui_button(ctx, "bg_btn", "Background", GFX_ICON_COUNT, UI_BTN_FILLED, true);
        UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
            (void)ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true);
            (void)ui_button(ctx, "dlg_b", "B", GFX_ICON_COUNT, UI_BTN_FILLED, true);
        }
        assert_true(ui_end_frame(ctx) == 0);
        assert_true(ui_get_focus(ctx) != 0u);
        assert_true(ui_get_focus(ctx) != bg_id);
    }

    /* Escape dismisses dialog */
    push_key(ctx, UI_KEY_ESC, 0u, 0u);
    ui_begin_frame(ctx);
    UI_DIALOG(ctx, "dlg", "Confirm", &dlg_open) {
        (void)ui_button(ctx, "dlg_a", "A", GFX_ICON_COUNT, UI_BTN_TEXT, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(dlg_open == false);

    /* Popover clamping near bottom-right corner & outside-click dismissal */
    bool pop_open = true;
    ui_rect_t anchor = { 700, 540, 80, 40 };
    ui_begin_frame(ctx);
    UI_POPOVER(ctx, "pop", anchor, 220, &pop_open) {
        (void)ui_button(ctx, "pop_ok", "Item", GFX_ICON_COUNT, UI_BTN_TEXT, true);
    }
    assert_true(ui_end_frame(ctx) == 0);

    ui_rect_t pr = { 0, 0, 0, 0 };
    ui_begin_frame(ctx);
    UI_POPOVER(ctx, "pop", anchor, 220, &pop_open) {
        pr = ui_query_interact(ctx, "pop_ok").rect;
        (void)ui_button(ctx, "pop_ok", "Item", GFX_ICON_COUNT, UI_BTN_TEXT, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(pr.w > 0 && pr.h > 0);
    assert_true(pr.x >= 0 && pr.x + pr.w <= 800);
    assert_true(pr.y >= 0 && pr.y + pr.h <= 600);

    /* Click outside popover at (10, 10) -> closes popover */
    push_press(ctx, 10, 10);
    ui_begin_frame(ctx);
    UI_POPOVER(ctx, "pop", anchor, 220, &pop_open) {
        (void)ui_button(ctx, "pop_ok", "Item", GFX_ICON_COUNT, UI_BTN_TEXT, true);
    }
    assert_true(ui_end_frame(ctx) == 0);
    assert_true(pop_open == false);

    ui_ctx_destroy(ctx);
}

HOST_CASE(HOSTTEST_SUITE_ID, basic_controls_and_slider, NULL, test_basic_controls_and_slider, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, navigation_arrow_keys, NULL, test_navigation_arrow_keys, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, virtual_list_10k_rows, NULL, test_virtual_list_10k_rows, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, textfield_utf8_and_clipboard, NULL, test_textfield_utf8_and_clipboard, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, dialog_focus_trap_and_popover, NULL, test_dialog_focus_trap_and_popover, NULL);

static void test_widget_cursor_shapes(void)
{
    TEST_SUITE("libui widget automatic cursor shapes (textfield, button, disabled)");

    ui_ctx_t *ctx = make_ctx(600, 400, 100);
    assert_not_null(ctx);

    char tf_buf[64] = "hello";
    ui_textfield_state_t tf_st = {
        .buf = tf_buf, .cap = sizeof(tf_buf), .len = 5u,
        .cursor = 5u, .sel_anchor = 5u, .scroll_x_px = 0
    };
    ui_textfield_opts_t tf_en = { .label = "Type", .enabled = true };
    ui_textfield_opts_t tf_dis = { .label = "Locked", .enabled = false };

    ui_rect_t r_btn = {0, 0, 0, 0};
    ui_rect_t r_dis = {0, 0, 0, 0};
    ui_rect_t r_tf  = {0, 0, 0, 0};
    ui_rect_t r_tfd = {0, 0, 0, 0};

    for (int pass = 0; pass < 2; pass++) {
        ui_begin_frame(ctx);
        UI_COLUMN(ctx, "cur_col", ((ui_style_t){ .w = UI_SIZE_FIXED(300), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
            r_btn = ui_query_interact(ctx, "b_en").rect;
            (void)ui_button(ctx, "b_en", "Click", GFX_ICON_COUNT, UI_BTN_FILLED, true);
            r_dis = ui_query_interact(ctx, "b_dis").rect;
            (void)ui_button(ctx, "b_dis", "Off", GFX_ICON_COUNT, UI_BTN_FILLED, false);
            r_tf = ui_query_interact(ctx, "tf_en").rect;
            (void)ui_textfield(ctx, "tf_en", &tf_st, &tf_en);
            r_tfd = ui_query_interact(ctx, "tf_dis").rect;
            (void)ui_textfield(ctx, "tf_dis", &tf_st, &tf_dis);
        }
        assert_eq(ui_end_frame(ctx), 0);
    }

    assert_true(r_btn.w > 0 && r_dis.w > 0 && r_tf.w > 0 && r_tfd.w > 0);

    ui_input_event_t mv;
    memset(&mv, 0, sizeof(mv));
    mv.kind = UI_INPUT_POINTER_MOVE;

    /* Button -> POINTER */
    mv.x = r_btn.x + r_btn.w / 2; mv.y = r_btn.y + r_btn.h / 2;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "cur_col", ((ui_style_t){ .w = UI_SIZE_FIXED(300), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        (void)ui_button(ctx, "b_en", "Click", GFX_ICON_COUNT, UI_BTN_FILLED, true);
        (void)ui_button(ctx, "b_dis", "Off", GFX_ICON_COUNT, UI_BTN_FILLED, false);
        (void)ui_textfield(ctx, "tf_en", &tf_st, &tf_en);
        (void)ui_textfield(ctx, "tf_dis", &tf_st, &tf_dis);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_POINTER, (uint32_t)ui_get_cursor(ctx));

    /* Disabled button -> NOT_ALLOWED */
    mv.x = r_dis.x + r_dis.w / 2; mv.y = r_dis.y + r_dis.h / 2;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "cur_col", ((ui_style_t){ .w = UI_SIZE_FIXED(300), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        (void)ui_button(ctx, "b_en", "Click", GFX_ICON_COUNT, UI_BTN_FILLED, true);
        (void)ui_button(ctx, "b_dis", "Off", GFX_ICON_COUNT, UI_BTN_FILLED, false);
        (void)ui_textfield(ctx, "tf_en", &tf_st, &tf_en);
        (void)ui_textfield(ctx, "tf_dis", &tf_st, &tf_dis);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_NOT_ALLOWED, (uint32_t)ui_get_cursor(ctx));

    /* Enabled textfield -> TEXT */
    mv.x = r_tf.x + r_tf.w / 2; mv.y = r_tf.y + r_tf.h / 2;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "cur_col", ((ui_style_t){ .w = UI_SIZE_FIXED(300), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        (void)ui_button(ctx, "b_en", "Click", GFX_ICON_COUNT, UI_BTN_FILLED, true);
        (void)ui_button(ctx, "b_dis", "Off", GFX_ICON_COUNT, UI_BTN_FILLED, false);
        (void)ui_textfield(ctx, "tf_en", &tf_st, &tf_en);
        (void)ui_textfield(ctx, "tf_dis", &tf_st, &tf_dis);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_TEXT, (uint32_t)ui_get_cursor(ctx));

    /* Disabled textfield -> NOT_ALLOWED */
    mv.x = r_tfd.x + r_tfd.w / 2; mv.y = r_tfd.y + r_tfd.h / 2;
    ui_push_input(ctx, &mv);
    ui_begin_frame(ctx);
    UI_COLUMN(ctx, "cur_col", ((ui_style_t){ .w = UI_SIZE_FIXED(300), .h = UI_SIZE_GROW(1), .gap_dp = 8 })) {
        (void)ui_button(ctx, "b_en", "Click", GFX_ICON_COUNT, UI_BTN_FILLED, true);
        (void)ui_button(ctx, "b_dis", "Off", GFX_ICON_COUNT, UI_BTN_FILLED, false);
        (void)ui_textfield(ctx, "tf_en", &tf_st, &tf_en);
        (void)ui_textfield(ctx, "tf_dis", &tf_st, &tf_dis);
    }
    assert_eq(ui_end_frame(ctx), 0);
    assert_eq((uint32_t)UI_CURSOR_NOT_ALLOWED, (uint32_t)ui_get_cursor(ctx));

    ui_ctx_destroy(ctx);
}

HOST_CASE(HOSTTEST_SUITE_ID, widget_cursor_shapes, NULL, test_widget_cursor_shapes, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
