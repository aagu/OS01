/* @os01-test
 * id: test_gui_widgets_ext
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.widgets.slider_textinput_scroll]
 */
/*
 * test_gui_widgets_ext.c — GUI-4 扩展控件（SLIDER / TEXTINPUT）、get_text、滚动与图标测试
 */

#include "test_framework.h"

#include <gui/gui.h>
#include <gui/gui_event.h>
#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_layout.h>
#include <gui/gui_resource.h>
#include <gui/gui_widget.h>

#include "gui_input_private.h"
#include "gui_test_runtime.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    int value_changed_count;
    int clicked_count;
    gui_widget_t last_target;
} ext_event_log_t;

static void on_ext_event(const gui_event_t *ev, void *user)
{
    ext_event_log_t *log = (ext_event_log_t *)user;
    if (!log || !ev) return;
    log->last_target = ev->target;
    if (ev->kind == GUI_EVENT_VALUE_CHANGED) {
        log->value_changed_count++;
    } else if (ev->kind == GUI_EVENT_ACTIVATE) {
        log->clicked_count++;
    }
}

static void feed_ps2_make_break(gui_input_t *input, uint8_t make_code, bool extended)
{
    uint8_t seq[4];
    size_t n = 0;
    if (extended) seq[n++] = 0xE0u;
    seq[n++] = make_code;
    if (extended) seq[n++] = 0xE0u;
    seq[n++] = (uint8_t)(make_code | 0x80u);
    gui_input_test_feed_keybytes(input, seq, n);
}

static void test_slider_contract_and_keyboard(void)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 200, .buffer_lines = 32 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *input = gui_input_create(plat, &icfg);
    assert_true(input);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t slider = GUI_WIDGET_NONE;
    gui_widget_t child = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);

    /* Slider cannot be root */
    errno = 0;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_SLIDER, &slider), -1);
    assert_eq(errno, EINVAL);

    /* Create slider under root */
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_SLIDER, &slider), 0);
    gui_widget_kind_t kind = GUI_WIDGET_KIND_COUNT;
    assert_eq(gui_widget_get_kind(plat, slider, &kind), 0);
    assert_eq(kind, GUI_WIDGET_SLIDER);

    /* Slider is a leaf: cannot parent children */
    errno = 0;
    assert_eq(gui_widget_create(plat, slider, GUI_WIDGET_LABEL, &child), -1);
    assert_eq(errno, EINVAL);

    /* Invalid range (min >= max) rejected */
    errno = 0;
    assert_eq(gui_slider_set_range(plat, slider, 50, 50), -1);
    assert_eq(errno, EINVAL);
    errno = 0;
    assert_eq(gui_slider_set_range(plat, slider, 60, 10), -1);
    assert_eq(errno, EINVAL);

    /* Non-slider rejected with EOPNOTSUPP */
    errno = 0;
    assert_eq(gui_slider_set_range(plat, root, 0, 100), -1);
    assert_eq(errno, EOPNOTSUPP);

    /* Programmatic set_value clamps and does NOT fire VALUE_CHANGED */
    ext_event_log_t log = { 0 };
    assert_eq(gui_widget_set_event_handler(plat, slider, on_ext_event, &log), 0);
    assert_eq(gui_slider_set_range(plat, slider, 10, 50), 0);
    assert_eq(gui_slider_set_value(plat, slider, 999), 0);
    int32_t val = 0;
    assert_eq(gui_slider_get_value(plat, slider, &val), 0);
    assert_eq(val, 50);
    assert_eq(gui_slider_set_value(plat, slider, -5), 0);
    assert_eq(gui_slider_get_value(plat, slider, &val), 0);
    assert_eq(val, 10);
    assert_eq(log.value_changed_count, 0);

    /* Register focus and adjust slider via Right arrow (PS/2 E0 4D) */
    gui_geometry_t sg = { 20, 40, GUI_SIZE_PX(200), GUI_SIZE_PX(24) };
    assert_eq(gui_widget_set_geometry(plat, slider, &sg), 0);
    assert_eq(gui_focus_register(input, slider, GUI_FOCUS_TAB), 0);
    assert_eq(gui_focus_set(input, slider), 0);

    feed_ps2_make_break(input, 0x4Du, true); /* Right arrow */
    assert_eq(gui_input_dispatch(input, NULL, 0), 0);
    assert_eq(gui_platform_step(plat, NULL), GUI_STATUS_OK);
    assert_eq(gui_slider_get_value(plat, slider, &val), 0);
    assert_true(val > 10);
    assert_eq(log.value_changed_count, 1);
    assert_eq(log.last_target.id, slider.id);

    /* Render slider and verify pixels are drawn */
    gui_platform_step(plat, NULL);
    uint32_t bg = gui_platform_get_pixel(plat, 0, 0);
    int diff = 0;
    for (int y = 40; y < 64; y++) {
        for (int x = 20; x < 220; x++) {
            if (gui_platform_get_pixel(plat, (uint32_t)x, (uint32_t)y) != bg) diff++;
        }
    }
    assert_true(diff > 100);

    gui_input_destroy(input);
    gui_platform_destroy(plat);
}

static void test_textinput_editing_and_utf8_bounds(void)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 320, .height = 200, .buffer_lines = 32 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_SYNTHETIC;
    icfg.require_mouse = false;
    gui_input_t *input = gui_input_create(plat, &icfg);
    assert_true(input);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t ti = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_TEXTINPUT, &ti), 0);

    /* set_text strips \r and \n */
    assert_eq(gui_widget_set_text(plat, ti, "ab\r\ncd\n"), 0);
    char buf[32];
    size_t len = 99;
    assert_eq(gui_widget_get_text(plat, ti, NULL, 0, &len), 0);
    assert_eq(len, 4u);
    assert_eq(gui_widget_get_text(plat, ti, buf, sizeof(buf), &len), 0);
    assert_true(strcmp(buf, "abcd") == 0);
    assert_eq(len, 4u);

    /* Small buffer truncation preserves NUL termination */
    char small[3];
    assert_eq(gui_widget_get_text(plat, ti, small, sizeof(small), &len), 0);
    assert_true(strcmp(small, "ab") == 0);
    assert_eq(len, 4u);

    /* UTF-8 safe truncation when shrinking max_len */
    assert_eq(gui_widget_set_text(plat, ti, "A\xE4\xB8\xAD" "B"), 0); /* 1 + 3 + 1 = 5 bytes */
    assert_eq(gui_textinput_set_max_len(plat, ti, 3), 0); /* cannot split 3-byte 中 -> keeps "A" */
    assert_eq(gui_widget_get_text(plat, ti, buf, sizeof(buf), &len), 0);
    assert_true(strcmp(buf, "A") == 0);
    assert_eq(len, 1u);

    size_t cur = 99;
    assert_eq(gui_textinput_get_cursor(plat, ti, &cur), 0);
    assert_eq(cur, 1u);

    /* Invalid max_len rejected */
    errno = 0;
    assert_eq(gui_textinput_set_max_len(plat, ti, 0), -1);
    assert_eq(errno, EINVAL);
    errno = 0;
    assert_eq(gui_textinput_set_max_len(plat, ti, GUI_TEXTINPUT_MAX_LEN_LIMIT + 1u), -1);
    assert_eq(errno, EINVAL);

    /* Restore max_len and test live keyboard editing + events */
    assert_eq(gui_textinput_set_max_len(plat, ti, 64), 0);
    assert_eq(gui_widget_set_text(plat, ti, ""), 0);

    ext_event_log_t log = { 0 };
    assert_eq(gui_widget_set_event_handler(plat, ti, on_ext_event, &log), 0);
    assert_eq(gui_focus_register(input, ti, GUI_FOCUS_TAB), 0);
    assert_eq(gui_focus_set(input, ti), 0);

    /* Type 'a' (0x1E), 'b' (0x30), Backspace (0x0E), 'c' (0x2E), Enter (0x1C) */
    feed_ps2_make_break(input, 0x1Eu, false); /* a */
    feed_ps2_make_break(input, 0x30u, false); /* b */
    feed_ps2_make_break(input, 0x0Eu, false); /* Backspace */
    feed_ps2_make_break(input, 0x2Eu, false); /* c */
    feed_ps2_make_break(input, 0x1Cu, false); /* Enter */
    assert_eq(gui_input_dispatch(input, NULL, 0), 0);
    assert_eq(gui_platform_step(plat, NULL), GUI_STATUS_OK);

    assert_eq(gui_widget_get_text(plat, ti, buf, sizeof(buf), &len), 0);
    assert_true(strcmp(buf, "ac") == 0);
    assert_eq(log.value_changed_count, 4);
    assert_eq(log.clicked_count, 0); /* Enter is consumed without inserting newline */

    gui_input_destroy(input);
    gui_platform_destroy(plat);
}

static void test_scroll_and_icon_apis(void)
{
    gui_test_reset();
    gui_config_t cfg = { .mode = GUI_MODE_OFFSCREEN, .width = 240, .height = 160, .buffer_lines = 32 };
    gui_platform_t *plat = gui_platform_create(&cfg);
    assert_true(plat);

    gui_widget_t root = GUI_WIDGET_NONE;
    gui_widget_t box = GUI_WIDGET_NONE;
    gui_widget_t btn = GUI_WIDGET_NONE;
    gui_widget_t tall = GUI_WIDGET_NONE;
    assert_eq(gui_widget_create(plat, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER, &root), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_CONTAINER, &box), 0);
    assert_eq(gui_widget_create(plat, box, GUI_WIDGET_CONTAINER, &tall), 0);
    assert_eq(gui_widget_create(plat, root, GUI_WIDGET_BUTTON, &btn), 0);

    gui_geometry_t bg_rect = { 0, 0, GUI_SIZE_PX(100), GUI_SIZE_PX(80) };
    gui_geometry_t tall_rect = { 0, 0, GUI_SIZE_PX(100), GUI_SIZE_PX(300) };
    assert_eq(gui_widget_set_geometry(plat, box, &bg_rect), 0);
    assert_eq(gui_widget_set_geometry(plat, tall, &tall_rect), 0);

    gui_scroll_t sc = { false, true, 0, 0 };
    assert_eq(gui_widget_set_scroll(plat, box, &sc), 0);
    assert_eq(gui_widget_set_scroll_pos(plat, box, 50, 100), 0);

    int32_t sx = -1, sy = -1;
    assert_eq(gui_widget_get_scroll(plat, box, &sx, &sy), 0);
    assert_eq(sx, 0);    /* horizontal scroll disabled -> clamped to 0 */
    assert_eq(sy, 100);  /* vertical scroll enabled and within 300 - 80 = 220 */

    /* Negative scroll clamps to 0 */
    assert_eq(gui_widget_set_scroll_pos(plat, box, -10, -20), 0);
    assert_eq(gui_widget_get_scroll(plat, box, &sx, &sy), 0);
    assert_eq(sx, 0);
    assert_eq(sy, 0);

    /* Icon API: valid on BUTTON, invalid on CONTAINER, invalid enum rejected */
    assert_eq(gui_widget_set_icon(plat, btn, GUI_ICON_TERMINAL), 0);
    errno = 0;
    assert_eq(gui_widget_set_icon(plat, box, GUI_ICON_TERMINAL), -1);
    assert_eq(errno, EOPNOTSUPP);
    errno = 0;
    assert_eq(gui_widget_set_icon(plat, btn, GUI_ICON_COUNT), -1);
    assert_eq(errno, EINVAL);

    /* Render button with icon */
    gui_geometry_t btn_g = { 120, 20, GUI_SIZE_PX(48), GUI_SIZE_PX(32) };
    assert_eq(gui_widget_set_geometry(plat, btn, &btn_g), 0);
    gui_platform_step(plat, NULL);

    /* Clear icon */
    assert_eq(gui_widget_set_icon(plat, btn, GUI_ICON_NONE), 0);

    gui_platform_destroy(plat);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_slider_contract_and_keyboard),
    TEST_ENTRY(test_textinput_editing_and_utf8_bounds),
    TEST_ENTRY(test_scroll_and_icon_apis),
TEST_LIST_END

TEST_MAIN()
