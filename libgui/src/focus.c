/*
 * focus.c — 公共焦点 API（GUI-4 原生版）
 *
 * 登记与聚焦允许 BUTTON、SLIDER、TEXTINPUT；CONTAINER 与 LABEL 返回 EOPNOTSUPP。
 * 已移除已退役的 GUI_FOCUS_MODE_RAW_DIAGNOSTIC 分支与 LVGL 依赖。
 */

#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>

static bool focus_widget_kind_allowed(gui_widget_kind_t kind)
{
    return kind == GUI_WIDGET_BUTTON ||
           kind == GUI_WIDGET_SLIDER ||
           kind == GUI_WIDGET_TEXTINPUT;
}

static bool focus_in_callback(gui_input_t *input)
{
    if (!input || !input->platform || !input->platform->registry) {
        return false;
    }
    return input->platform->registry->callback_depth > 0u;
}

static int focus_resolve(gui_input_t *input, gui_widget_t widget, gui_widget_slot_t **out_slot)
{
    if (!input || !input->platform || !input->platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(input->platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (out_slot) {
        *out_slot = slot;
    }
    return 0;
}

static int focus_check_ownership(gui_input_t *input, gui_widget_slot_t *slot)
{
    (void)input;
    if (!slot || slot->foreign_display) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int gui_focus_register(gui_input_t *input, gui_widget_t widget, gui_focus_policy_t policy)
{
    gui_widget_slot_t *slot = NULL;

    if (!input) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)policy > (unsigned int)GUI_FOCUS_STRONG) {
        errno = EINVAL;
        return -1;
    }
    if (focus_in_callback(input)) {
        errno = EBUSY;
        return -1;
    }
    if (widget.id == 0) {
        errno = EINVAL;
        return -1;
    }
    if (focus_resolve(input, widget, &slot) != 0) {
        return -1;
    }
    if (!focus_widget_kind_allowed(slot->kind)) {
        errno = EOPNOTSUPP;
        return -1;
    }
    if (focus_check_ownership(input, slot) != 0) {
        return -1;
    }
#ifdef OS01_HOST_TEST
    {
        extern int g_gui_test_fail_focus_register_countdown;
        if (g_gui_test_fail_focus_register_countdown > 0) {
            g_gui_test_fail_focus_register_countdown--;
            if (g_gui_test_fail_focus_register_countdown == 0) {
                errno = ENOMEM;
                return -1;
            }
        }
    }
#endif
    return gui_input_focus_register_native(input, widget.id, policy);
}

int gui_focus_unregister(gui_input_t *input, gui_widget_t widget)
{
    if (!input) {
        errno = EINVAL;
        return -1;
    }
    if (focus_in_callback(input)) {
        errno = EBUSY;
        return -1;
    }
    if (gui_input_focus_mode(input) == (uint8_t)GUI_FOCUS_MODE_UNSET) {
        errno = EINVAL;
        return -1;
    }
    if (widget.id == 0) {
        errno = EINVAL;
        return -1;
    }
    return gui_input_focus_unregister_native(input, widget.id);
}

int gui_focus_set(gui_input_t *input, gui_widget_t widget)
{
    gui_widget_slot_t *slot = NULL;

    if (!input) {
        errno = EINVAL;
        return -1;
    }
    if (focus_in_callback(input)) {
        errno = EBUSY;
        return -1;
    }
    if (gui_input_focus_mode(input) == (uint8_t)GUI_FOCUS_MODE_UNSET) {
        if (widget.id != 0) {
            errno = EINVAL;
            return -1;
        }
        return 0;
    }

    if (widget.id != 0) {
        if (focus_resolve(input, widget, &slot) != 0) {
            return -1;
        }
        if (!focus_widget_kind_allowed(slot->kind)) {
            errno = EOPNOTSUPP;
            return -1;
        }
        if (focus_check_ownership(input, slot) != 0) {
            return -1;
        }
    }
    return gui_input_focus_set_native(input, widget.id);
}

int gui_focus_get(gui_input_t *input, gui_widget_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    out->id = 0;

    if (!input) {
        errno = EINVAL;
        return -1;
    }
    out->id = gui_input_focus_current_native_id(input);
    return 0;
}

int gui_focus_move(gui_input_t *input, gui_focus_direction_t direction)
{
    if (!input) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)direction > (unsigned int)GUI_FOCUS_BACKWARD) {
        errno = EINVAL;
        return -1;
    }
    if (focus_in_callback(input)) {
        errno = EBUSY;
        return -1;
    }
    if (gui_input_focus_mode(input) == (uint8_t)GUI_FOCUS_MODE_UNSET) {
        return 0;
    }
    (void)gui_input_focus_navigate(input, direction == GUI_FOCUS_FORWARD);
    return 0;
}

int gui_focus_set_initial_policy(gui_input_t *input, gui_focus_initial_t initial)
{
    if (!input) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)initial > (unsigned int)GUI_FOCUS_INITIAL_MANUAL) {
        errno = EINVAL;
        return -1;
    }
    if (focus_in_callback(input)) {
        errno = EBUSY;
        return -1;
    }
    gui_input_focus_set_initial(input, initial);
    return 0;
}
