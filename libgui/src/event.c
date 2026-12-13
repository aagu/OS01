/*
 * event.c — 原生事件分发与回调绑定（GUI-4）
 *
 * BUTTON 投递 GUI_EVENT_ACTIVATE；SLIDER 与 TEXTINPUT 投递
 * GUI_EVENT_VALUE_CHANGED（且均允许通过 gui_widget_set_event_handler 注册）。
 */

#include <gui/gui_event.h>
#include <gui/gui_widget.h>
#include <gui_platform_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

static bool widget_supports_events(gui_widget_kind_t kind)
{
    return kind == GUI_WIDGET_BUTTON ||
           kind == GUI_WIDGET_SLIDER ||
           kind == GUI_WIDGET_TEXTINPUT;
}

void gui_widget_emit_event(gui_platform_t *platform, gui_widget_slot_t *slot,
                           gui_event_kind_t kind)
{
    if (!platform || !platform->registry || !slot) {
        return;
    }
    if (slot->state != GUI_WIDGET_SLOT_LIVE) {
        return;
    }
    if (!slot->handler) {
        return;
    }

    gui_event_t ev;
    ev.kind = kind;
    ev.target.id = slot->id;

    gui_event_handler_t fn = slot->handler;
    void *ud = slot->userdata;

    platform->registry->callback_depth++;
    fn(&ev, ud);
    platform->registry->callback_depth--;

    platform->stat_events_delivered++;
}

int gui_widget_set_event_handler(gui_platform_t *platform, gui_widget_t widget,
                                 gui_event_handler_t handler, void *userdata)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (!widget_supports_events(slot->kind)) {
        errno = EOPNOTSUPP;
        return -1;
    }

    slot->handler = handler;
    slot->userdata = handler ? userdata : NULL;
    return 0;
}
