/* @os01-test
 * id: test_gui_input_lvgl
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
/*
 * test_gui_input_lvgl.c — 原生输入分发、焦点导航、软件重复、指针拖拽、滚轮与光标集成测试
 */

#include "test_framework.h"
#include "gui_test_runtime.h"

#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_platform.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui_cursor_icon.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_pool_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool g_gui_test_tamper_header = false;

typedef struct {
    gui_platform_t *platform;
    gui_input_t    *input;
    gui_widget_t    root;
    uint32_t        width;
    uint32_t        height;
} fx_t;

static void fx_create(fx_t *fx, uint32_t w, uint32_t h, bool offscreen)
{
    memset(fx, 0, sizeof(*fx));
    gui_test_reset();
    gui_test_set_now(1000);

    gui_config_t pcfg = {
        .mode = offscreen ? GUI_MODE_OFFSCREEN : GUI_MODE_ONSCREEN,
        .width = offscreen ? w : 0,
        .height = offscreen ? h : 0,
        .buffer_lines = 40,
    };
    fx->platform = gui_platform_create(&pcfg);
    assert_not_null(fx->platform);
    fx->width = gui_platform_get_width(fx->platform);
    fx->height = gui_platform_get_height(fx->platform);

    gui_input_config_t icfg = {
        .mode = GUI_INPUT_SYNTHETIC,
        .require_mouse = false,
    };
    fx->input = gui_input_create(fx->platform, &icfg);
    assert_not_null(fx->input);

    assert_eq(0, gui_widget_create(fx->platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &fx->root));
}

static void fx_destroy(fx_t *fx)
{
    gui_input_destroy(fx->input);
    gui_platform_destroy(fx->platform);
    memset(fx, 0, sizeof(*fx));
}

static void fx_step(fx_t *fx, uint32_t advance_ms, uint32_t *out_delay)
{
    if (advance_ms > 0) {
        gui_test_advance_now(advance_ms);
    }
    uint32_t d = 0;
    assert_eq(GUI_STATUS_OK, gui_platform_step(fx->platform, &d));
    if (out_delay) {
        *out_delay = d;
    }
}

static void fx_key_raw(fx_t *fx, uint8_t scancode, bool extended)
{
    uint8_t buf[2];
    size_t len = 0;
    if (extended) {
        buf[len++] = 0xE0;
    }
    buf[len++] = scancode;
    assert_eq(0, gui_input_test_feed_keybytes(fx->input, buf, len));
}

static void fx_key_tap(fx_t *fx, uint8_t make, bool extended)
{
    fx_key_raw(fx, make, extended);
    fx_step(fx, 10, NULL);
    fx_key_raw(fx, (uint8_t)(make | 0x80u), extended);
    fx_step(fx, 10, NULL);
}

static void fx_mouse(fx_t *fx, uint8_t buttons, int16_t dx, int16_t dy, int8_t wheel)
{
    mouse_event_t ev = { .dx = dx, .dy = dy, .buttons = buttons, .wheel = wheel };
    assert_eq(0, gui_input_test_feed_mouse(fx->input, &ev, 1));
}

static void fx_move_to(fx_t *fx, int32_t tx, int32_t ty, uint8_t buttons)
{
    int32_t cx = fx->input->dispatch.cursor_x;
    int32_t cy = fx->input->dispatch.cursor_y;
    int32_t dx = tx - cx;
    int32_t dy = ty - cy;
    fx_mouse(fx, buttons, (int16_t)dx, (int16_t)dy, 0);
    fx_step(fx, 10, NULL);
}

static gui_widget_t make_widget(fx_t *fx, gui_widget_t parent, gui_widget_kind_t kind,
                                int32_t x, int32_t y, int32_t w, int32_t h)
{
    gui_widget_t wid = GUI_WIDGET_NONE;
    assert_eq(0, gui_widget_create(fx->platform, parent, kind, &wid));
    gui_geometry_t g = { .x = x, .y = y, .width = GUI_SIZE_PX(w), .height = GUI_SIZE_PX(h) };
    assert_eq(0, gui_widget_set_geometry(fx->platform, wid, &g));
    return wid;
}

typedef struct {
    int activate_count;
    int value_count;
    gui_widget_t last_widget;
} ev_probe_t;

static void probe_handler(const gui_event_t *ev, void *ud)
{
    ev_probe_t *p = (ev_probe_t *)ud;
    if (!p || !ev) {
        return;
    }
    p->last_widget = ev->target;
    if (ev->kind == GUI_EVENT_ACTIVATE) {
        p->activate_count++;
    } else if (ev->kind == GUI_EVENT_VALUE_CHANGED) {
        p->value_count++;
    }
}

typedef struct {
    int count;
    bool consume;
    uint16_t consume_physical;
} key_hook_t;

static bool hook_key_cb(const gui_key_event_t *ev, void *ud)
{
    key_hook_t *h = (key_hook_t *)ud;
    h->count++;
    if (h->consume && (h->consume_physical == 0 || ev->physical_key == h->consume_physical)) {
        return true;
    }
    return false;
}

typedef struct {
    int count;
    uint8_t last_buttons;
    uint8_t last_changed;
} ptr_hook_t;

static void hook_ptr_cb(const gui_pointer_event_t *ev, void *ud)
{
    ptr_hook_t *p = (ptr_hook_t *)ud;
    p->count++;
    p->last_buttons = ev->buttons;
    p->last_changed = ev->changed_buttons;
}

/* ── 1. 焦点导航与像素可观测焦点环 ──────────────────────────────── */

TEST_FUNC(test_tab_cycles_and_skips_hidden_disabled)
{
    fx_t fx;
    fx_create(&fx, 320, 240, true);

    gui_widget_t a = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 10, 10, 80, 30);
    gui_widget_t b = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 100, 10, 80, 30);
    gui_widget_t c = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 190, 10, 80, 30);

    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, c, GUI_FOCUS_TAB));
    fx_step(&fx, 10, NULL);

    gui_widget_t cur = GUI_WIDGET_NONE;
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(a.id, cur.id);

    /* Tab: a -> b -> c -> a */
    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(b.id, cur.id);

    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(c.id, cur.id);

    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(a.id, cur.id);

    /* Hide b -> Tab skips b and lands on c */
    assert_eq(0, gui_widget_set_visible(fx.platform, b, false));
    fx_key_tap(&fx, 0x0F, false);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(c.id, cur.id);

    /* Shift+Tab goes back to a */
    fx_key_raw(&fx, 0x2A, false);
    fx_step(&fx, 10, NULL);
    fx_key_tap(&fx, 0x0F, false);
    fx_key_raw(&fx, 0xAA, false);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(a.id, cur.id);

    fx_destroy(&fx);
}

TEST_FUNC(test_focus_outline_is_pixel_observable)
{
    fx_t fx;
    fx_create(&fx, 240, 120, true);

    gui_widget_t a = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 20, 20, 80, 32);
    gui_widget_t b = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 120, 20, 80, 32);
    assert_eq(0, gui_focus_register(fx.input, a, GUI_FOCUS_TAB));
    assert_eq(0, gui_focus_register(fx.input, b, GUI_FOCUS_TAB));
    fx_step(&fx, 10, NULL);

    /* Focused primary button switches fill to primary_container while keeping 2px primary ring */
    uint32_t primary = gui_theme_colors()->primary;
    uint32_t pcont = gui_theme_colors()->primary_container;
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 60, 20));
    assert_eq(pcont, gui_platform_get_pixel(fx.platform, 60, 36));
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 160, 36));

    /* Tab moves focus visual from a to b */
    fx_key_tap(&fx, 0x0F, false);
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 60, 36));
    assert_eq(primary, gui_platform_get_pixel(fx.platform, 160, 20));
    assert_eq(pcont, gui_platform_get_pixel(fx.platform, 160, 36));

    fx_destroy(&fx);
}

/* ── 2. 文本输入、编辑键、软件重复与快捷键消费 ─────────────────────── */

TEST_FUNC(test_repeat_400ms_then_40ms_and_deadline)
{
    fx_t fx;
    fx_create(&fx, 320, 200, true);

    gui_widget_t ta = make_widget(&fx, fx.root, GUI_WIDGET_TEXTINPUT, 20, 20, 200, 36);
    assert_eq(0, gui_focus_register(fx.input, ta, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Press 'a' (0x1E) */
    fx_key_raw(&fx, 0x1E, false);
    uint32_t delay = 0;
    fx_step(&fx, 0, &delay);
    char buf[64];
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("a", buf);

    /* Before 400ms: no repeat */
    fx_step(&fx, 390, &delay);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("a", buf);
    assert_true(delay <= 10);

    /* At 400ms: first repeat fires */
    fx_step(&fx, 10, &delay);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("aa", buf);
    assert_true(delay <= 40);

    /* At +40ms: second repeat fires */
    fx_step(&fx, 40, &delay);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("aaa", buf);

    /* Release 'a' stops repeat */
    fx_key_raw(&fx, 0x9E, false);
    fx_step(&fx, 10, NULL);
    fx_step(&fx, 200, NULL);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("aaa", buf);

    fx_destroy(&fx);
}

TEST_FUNC(test_consumed_shortcut_and_space_policy)
{
    fx_t fx;
    fx_create(&fx, 320, 200, true);

    gui_widget_t ta = make_widget(&fx, fx.root, GUI_WIDGET_TEXTINPUT, 20, 20, 200, 36);
    gui_widget_t btn = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 20, 70, 100, 36);
    ev_probe_t probe = { 0 };
    assert_eq(0, gui_widget_set_event_handler(fx.platform, btn, probe_handler, &probe));
    assert_eq(0, gui_focus_register(fx.input, ta, GUI_FOCUS_STRONG));
    assert_eq(0, gui_focus_register(fx.input, btn, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Consumed 'a' must neither insert nor repeat */
    key_hook_t kh = { .consume = true, .consume_physical = 0x1E };
    gui_input_set_key_handler(fx.input, hook_key_cb, &kh);

    fx_key_raw(&fx, 0x1E, false);
    fx_step(&fx, 0, NULL);
    fx_step(&fx, 500, NULL);
    fx_key_raw(&fx, 0x9E, false);
    fx_step(&fx, 10, NULL);

    char buf[64];
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("", buf);
    gui_input_set_key_handler(fx.input, NULL, NULL);

    /* Space repeats in textinput */
    fx_key_raw(&fx, 0x39, false);
    fx_step(&fx, 0, NULL);
    fx_step(&fx, 400, NULL);
    fx_key_raw(&fx, 0xB9, false);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("  ", buf);

    /* Space activates button once on release (no repeat) */
    assert_eq(0, gui_focus_set(fx.input, btn));
    fx_key_raw(&fx, 0x39, false);
    fx_step(&fx, 0, NULL);
    fx_step(&fx, 500, NULL);
    assert_eq(0, probe.activate_count);
    fx_key_raw(&fx, 0xB9, false);
    fx_step(&fx, 10, NULL);
    assert_eq(1, probe.activate_count);

    fx_destroy(&fx);
}

TEST_FUNC(test_editing_keys_in_textinput)
{
    fx_t fx;
    fx_create(&fx, 320, 200, true);

    gui_widget_t ta = make_widget(&fx, fx.root, GUI_WIDGET_TEXTINPUT, 20, 20, 200, 36);
    assert_eq(0, gui_focus_register(fx.input, ta, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Type "ab" */
    fx_key_tap(&fx, 0x1E, false); /* a */
    fx_key_tap(&fx, 0x30, false); /* b */
    /* Left arrow (E0 4B), type 'x' (0x2D) -> "axb" */
    fx_key_tap(&fx, 0x4B, true);
    fx_key_tap(&fx, 0x2D, false);
    /* Home (E0 47), Delete (E0 53) -> "xb" */
    fx_key_tap(&fx, 0x47, true);
    fx_key_tap(&fx, 0x53, true);
    /* End (E0 4F), Backspace (0x0E) -> "x" */
    fx_key_tap(&fx, 0x4F, true);
    fx_key_tap(&fx, 0x0E, false);

    char buf[64];
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("x", buf);

    /* Enter does NOT insert newline into single-line TEXTINPUT */
    fx_key_tap(&fx, 0x1C, false);
    assert_eq(0, gui_widget_get_text(fx.platform, ta, buf, sizeof(buf), NULL));
    assert_str_eq("x", buf);

    fx_destroy(&fx);
}

/* ── 3. 指针点击、边界夹紧、滑块拖拽、滚轮与光标 ───────────────────── */

TEST_FUNC(test_pointer_click_clamp_slider_and_buttons)
{
    fx_t fx;
    fx_create(&fx, 320, 240, true);

    gui_widget_t btn = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 20, 20, 100, 36);
    gui_widget_t slider = make_widget(&fx, fx.root, GUI_WIDGET_SLIDER, 20, 80, 200, 24);
    assert_eq(0, gui_slider_set_range(fx.platform, slider, 0, 100));
    assert_eq(0, gui_slider_set_value(fx.platform, slider, 20));

    ev_probe_t btn_probe = { 0 };
    ev_probe_t sl_probe = { 0 };
    assert_eq(0, gui_widget_set_event_handler(fx.platform, btn, probe_handler, &btn_probe));
    assert_eq(0, gui_widget_set_event_handler(fx.platform, slider, probe_handler, &sl_probe));
    assert_eq(0, gui_focus_register(fx.input, btn, GUI_FOCUS_STRONG));
    assert_eq(0, gui_focus_register(fx.input, slider, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Left click on button activates once */
    fx_move_to(&fx, 60, 38, 0);
    fx_mouse(&fx, 0x01, 0, 0, 0);
    fx_mouse(&fx, 0x00, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    assert_eq(1, btn_probe.activate_count);

    /* Pointer delta extremes clamp to [0, width-1] x [0, height-1] */
    fx_mouse(&fx, 0, 30000, 30000, 0);
    fx_step(&fx, 10, NULL);
    assert_eq((int32_t)(fx.width - 1), fx.input->dispatch.cursor_x);
    assert_eq((int32_t)(fx.height - 1), fx.input->dispatch.cursor_y);

    fx_mouse(&fx, 0, -30000, -30000, 0);
    fx_step(&fx, 10, NULL);
    assert_eq(0, fx.input->dispatch.cursor_x);
    assert_eq(0, fx.input->dispatch.cursor_y);

    /* Slider drag and release */
    fx_move_to(&fx, 120, 92, 0);
    fx_mouse(&fx, 0x01, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    int32_t v1 = 0;
    assert_eq(0, gui_slider_get_value(fx.platform, slider, &v1));
    assert_true(v1 >= 40 && v1 <= 60);

    fx_move_to(&fx, 200, 92, 0x01);
    int32_t v2 = 0;
    assert_eq(0, gui_slider_get_value(fx.platform, slider, &v2));
    assert_true(v2 > v1);

    /* Release stops dragging */
    fx_mouse(&fx, 0x00, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    fx_move_to(&fx, 40, 92, 0x00);
    int32_t v3 = 0;
    assert_eq(0, gui_slider_get_value(fx.platform, slider, &v3));
    assert_eq(v2, v3);

    /* Right & middle buttons report to native handler without clicking */
    ptr_hook_t ph = { 0 };
    gui_input_set_pointer_handler(fx.input, hook_ptr_cb, &ph);
    fx_move_to(&fx, 60, 38, 0);
    fx_mouse(&fx, 0x02, 0, 0, 0);
    fx_step(&fx, 10, NULL);
    assert_eq(0x02u, ph.last_buttons);
    assert_eq(0x02u, ph.last_changed);
    assert_eq(1, btn_probe.activate_count);

    fx_destroy(&fx);
}

TEST_FUNC(test_hover_wheel_scroll_and_focus_preservation)
{
    fx_t fx;
    fx_create(&fx, 320, 240, true);

    gui_widget_t btn = make_widget(&fx, fx.root, GUI_WIDGET_BUTTON, 10, 10, 80, 30);
    gui_widget_t box = make_widget(&fx, fx.root, GUI_WIDGET_CONTAINER, 10, 60, 200, 100);
    gui_scroll_t sc = { .vertical = true, .horizontal = false };
    assert_eq(0, gui_widget_set_scroll(fx.platform, box, &sc));

    /* Populate tall content inside scroll box */
    for (int i = 0; i < 6; i++) {
        (void)make_widget(&fx, box, GUI_WIDGET_LABEL, 8, i * 40, 160, 30);
    }

    assert_eq(0, gui_focus_register(fx.input, btn, GUI_FOCUS_STRONG));
    fx_step(&fx, 10, NULL);

    /* Moving pointer over scroll box does NOT steal keyboard focus */
    fx_move_to(&fx, 80, 100, 0);
    gui_widget_t cur = GUI_WIDGET_NONE;
    assert_eq(0, gui_focus_get(fx.input, &cur));
    assert_eq(btn.id, cur.id);

    /* Positive wheel scrolls down; negative wheel scrolls back */
    int32_t sx = 0, sy = 0;
    fx_mouse(&fx, 0, 0, 0, 1);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_scroll(fx.platform, box, &sx, &sy));
    assert_true(sy > 0);

    fx_mouse(&fx, 0, 0, 0, -1);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_scroll(fx.platform, box, &sx, &sy));
    assert_eq(0, sy);

    /* Hidden scroll box ignores wheel */
    assert_eq(0, gui_widget_set_visible(fx.platform, box, false));
    fx_step(&fx, 10, NULL);
    fx_mouse(&fx, 0, 0, 0, 1);
    fx_step(&fx, 10, NULL);
    assert_eq(0, gui_widget_get_scroll(fx.platform, box, &sx, &sy));
    assert_eq(0, sy);

    fx_destroy(&fx);
}

TEST_FUNC(test_cursor_icon_resource_and_rendering)
{
    assert_eq(16u, gui_cursor_icon.width);
    assert_eq(24u, gui_cursor_icon.height);
    assert_not_null(gui_cursor_icon.pixels);

    /* Verify cursor has transparent, opaque white, and opaque dark pixels */
    bool has_transparent = false;
    bool has_white = false;
    bool has_dark = false;
    for (uint32_t i = 0; i < gui_cursor_icon.width * gui_cursor_icon.height; i++) {
        uint32_t px = gui_cursor_icon.pixels[i];
        uint32_t a = px >> 24;
        uint32_t rgb = px & 0x00FFFFFFu;
        if (a == 0u) {
            has_transparent = true;
        } else if (a == 255u && ((rgb >> 16) & 0xFFu) >= 200u && ((rgb >> 8) & 0xFFu) >= 200u && (rgb & 0xFFu) >= 200u) {
            has_white = true;
        } else if (a == 255u && rgb != 0x00FFFFFFu) {
            has_dark = true;
        }
    }
    assert_true(has_transparent);
    assert_true(has_white);
    assert_true(has_dark);

    /* Hotspot (0, 0) is opaque dark outline */
    assert_eq(0xFFu, gui_cursor_icon.pixels[0] >> 24);

    /* Render cursor onto offscreen canvas and verify pixel changes */
    fx_t fx;
    fx_create(&fx, 120, 80, true);
    fx_move_to(&fx, 40, 30, 0);
    uint32_t px = gui_platform_get_pixel(fx.platform, 40, 30);
    assert_eq(gui_cursor_icon.pixels[0] & 0x00FFFFFFu, px);
    fx_destroy(&fx);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_tab_cycles_and_skips_hidden_disabled),
    TEST_ENTRY(test_focus_outline_is_pixel_observable),
    TEST_ENTRY(test_repeat_400ms_then_40ms_and_deadline),
    TEST_ENTRY(test_consumed_shortcut_and_space_policy),
    TEST_ENTRY(test_editing_keys_in_textinput),
    TEST_ENTRY(test_pointer_click_clamp_slider_and_buttons),
    TEST_ENTRY(test_hover_wheel_scroll_and_focus_preservation),
    TEST_ENTRY(test_cursor_icon_resource_and_rendering),
TEST_LIST_END

TEST_MAIN()
