/*
 * desktop_state.c — 桌面外壳的界面状态机（GUI-3）
 *
 * 纯 C 实现：不包含 LVGL 头，不调用 libc，只有纯粹的迁移规则。
 * 规则真源是设计规范 docs/superpowers/specs/
 * 2026-10-24-gui-3-material-desktop-design.md §5.1。
 */

#include "desktop_state.h"

#include "desktop_registry.h"

#include <stddef.h>

desktop_state_t desktop_state_next_windowed(desktop_state_t cur,
                                            desktop_intent_t intent,
                                            const char *app_id)
{
    if (!desktop_state_is_valid(cur)) {
        return DESKTOP_STATE_INVALID;
    }
    switch (intent) {
    case DESKTOP_INTENT_OPEN_APP: {
        desktop_app_id_t id;
        if (!desktop_app_id_from_name(app_id, &id)) {
            return DESKTOP_STATE_INVALID;
        }
        return DESKTOP_STATE_APP;
    }
    case DESKTOP_INTENT_OPEN_DRAWER:
        if (cur == DESKTOP_STATE_DRAWER) {
            return DESKTOP_STATE_HOME;
        }
        return DESKTOP_STATE_DRAWER;
    case DESKTOP_INTENT_BACK:
    case DESKTOP_INTENT_ESC:
        return DESKTOP_STATE_HOME;
    case DESKTOP_INTENT_NONE:
        return cur;
    default:
        return DESKTOP_STATE_INVALID;
    }
}

bool desktop_state_is_valid(desktop_state_t st)
{
    switch (st) {
    case DESKTOP_STATE_HOME:
    case DESKTOP_STATE_DRAWER:
    case DESKTOP_STATE_APP:
        return true;
    default:
        return false;
    }
}

const char *desktop_state_name(desktop_state_t st)
{
    switch (st) {
    case DESKTOP_STATE_HOME:   return "HOME";
    case DESKTOP_STATE_DRAWER: return "DRAWER";
    case DESKTOP_STATE_APP:    return "APP";
    default:                   return "INVALID";
    }
}
