/*
 * input_focus.c — 原生唯一焦点引擎（GUI-4）
 *
 * 彻底移除 LVGL group / observer / RAW_DIAGNOSTIC 逻辑，所有条目直接按
 * 原生控件身份（uint64_t widget_id）存储，状态变化同步写入槽的
 * GUI_WIDGET_STATE_FOCUSED 与 click_focusable 标志。
 */

#include <gui/gui_focus.h>
#include <gui/gui_input.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_render_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── 内部查找与可用性 ─────────────────────────────────────────────── */

static int focus_index_by_id(const gui_input_t *input, uint64_t widget_id)
{
    if (!input || widget_id == 0) {
        return -1;
    }
    for (unsigned i = 0; i < input->focus.count; i++) {
        if (input->focus.entries[i].widget_id == widget_id) {
            return (int)i;
        }
    }
    return -1;
}

static gui_widget_slot_t *focus_slot(gui_input_t *input, uint64_t widget_id)
{
    if (!input || !input->platform || widget_id == 0) {
        return NULL;
    }
    return gui_widget_slot_find(input->platform, widget_id);
}

static bool focus_entry_usable(gui_input_t *input, const gui_input_focus_entry_t *entry)
{
    if (!input || !entry || entry->widget_id == 0) {
        return false;
    }
    gui_widget_slot_t *slot = focus_slot(input, entry->widget_id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        return false;
    }
    return gui_widget_slot_usable(input->platform, slot);
}

static bool focus_entry_tab_ok(gui_input_t *input, const gui_input_focus_entry_t *entry)
{
    if (!focus_entry_usable(input, entry)) {
        return false;
    }
    if (entry->policy == (uint8_t)GUI_FOCUS_CLICK) {
        return false;
    }
    return true;
}

static void sync_click_focusable(gui_input_t *input, uint64_t widget_id, bool on)
{
    gui_widget_slot_t *slot = focus_slot(input, widget_id);
    if (slot) {
        slot->click_focusable = on;
    }
}

static void set_focus_visual(gui_input_t *input, uint64_t widget_id, bool on)
{
    gui_widget_slot_t *slot = focus_slot(input, widget_id);
    if (!slot) {
        return;
    }
    if (on) {
        slot->state_flags |= GUI_WIDGET_STATE_FOCUSED;
    } else {
        slot->state_flags &= ~GUI_WIDGET_STATE_FOCUSED;
    }
    if (input->platform) {
        gui_platform_mark_full_dirty(input->platform);
    }
}

/* ── 唯一选择提交路径 ─────────────────────────────────────────────── */

static void focus_commit(gui_input_t *input, uint64_t target_id)
{
    uint64_t old_id = input->focus.focus_id;
    if (old_id == target_id) {
        return;
    }

    if (old_id != 0) {
        set_focus_visual(input, old_id, false);
    }
    input->focus.focus_id = target_id;
    if (target_id != 0) {
        set_focus_visual(input, target_id, true);
        input->focus.ever_selected = true;
        input->focus.explicit_clear = false;
        input->focus.repair_pending = false;
    }

    /* 焦点变化（包括 → NONE）必须取消旧按键活动状态 */
    gui_input_dispatch_cancel_key(input);
}

/* 在 [start..count) 内找第一个满足 Tab 候选的条目；wrapped 为真时允许绕回 [0..start)。 */
static uint64_t focus_find_tab_from(gui_input_t *input, unsigned start, bool wrap)
{
    unsigned count = input->focus.count;
    if (count == 0) {
        return 0;
    }
    if (start > count) {
        start = count;
    }
    for (unsigned i = start; i < count; i++) {
        if (focus_entry_tab_ok(input, &input->focus.entries[i])) {
            return input->focus.entries[i].widget_id;
        }
    }
    if (wrap) {
        for (unsigned i = 0; i < start; i++) {
            if (focus_entry_tab_ok(input, &input->focus.entries[i])) {
                return input->focus.entries[i].widget_id;
            }
        }
    }
    return 0;
}

static void focus_repair_now(gui_input_t *input, unsigned start_idx, bool bounded)
{
    uint64_t next = focus_find_tab_from(input, start_idx, !bounded);
    if (next != 0) {
        focus_commit(input, next);
    } else {
        focus_commit(input, 0);
        input->focus.repair_pending = true;
        input->focus.repair_bounded = bounded;
        input->focus.repair_index = start_idx;
    }
}

/* ── 生命周期 ─────────────────────────────────────────────────────── */

int gui_input_focus_create(gui_input_t *input)
{
    if (!input) {
        errno = EINVAL;
        return -1;
    }
    memset(&input->focus, 0, sizeof(input->focus));
    input->focus.mode = (uint8_t)GUI_FOCUS_MODE_UNSET;
    input->focus.initial = (uint8_t)GUI_FOCUS_INITIAL_AUTO_FIRST;
    return 0;
}

void gui_input_focus_destroy(gui_input_t *input)
{
    if (!input) {
        return;
    }
    for (unsigned i = 0; i < input->focus.count; i++) {
        uint64_t wid = input->focus.entries[i].widget_id;
        sync_click_focusable(input, wid, false);
        set_focus_visual(input, wid, false);
    }
    memset(&input->focus, 0, sizeof(input->focus));
}

uint8_t gui_input_focus_mode(gui_input_t *input)
{
    if (!input) {
        return (uint8_t)GUI_FOCUS_MODE_UNSET;
    }
    return input->focus.mode;
}

/* ── 登记 / 注销 / 设置 ──────────────────────────────────────────── */

int gui_input_focus_register_native(gui_input_t *input, uint64_t native_id,
                                    gui_focus_policy_t policy)
{
    if (!input || native_id == 0) {
        errno = EINVAL;
        return -1;
    }

    bool click_ok = (policy == GUI_FOCUS_CLICK || policy == GUI_FOCUS_STRONG);
    int idx = focus_index_by_id(input, native_id);
    if (idx >= 0) {
        input->focus.entries[idx].policy = (uint8_t)policy;
        sync_click_focusable(input, native_id, click_ok);
        return 0;
    }

    if (input->focus.count >= GUI_INPUT_FOCUS_CAPACITY) {
        errno = ENOSPC;
        return -1;
    }

    unsigned pos = input->focus.count++;
    input->focus.entries[pos].widget_id = native_id;
    input->focus.entries[pos].policy = (uint8_t)policy;
    input->focus.mode = (uint8_t)GUI_FOCUS_MODE_NATIVE;
    sync_click_focusable(input, native_id, click_ok);

    /* 自动首次焦点建立（AUTO 且从未选过且未显式清空，仅 TAB/STRONG 候选） */
    if (!input->focus.ever_selected && !input->focus.explicit_clear &&
        input->focus.initial == (uint8_t)GUI_FOCUS_INITIAL_AUTO_FIRST &&
        input->focus.focus_id == 0 &&
        focus_entry_tab_ok(input, &input->focus.entries[pos])) {
        focus_commit(input, native_id);
    } else if (input->focus.repair_pending && input->focus.focus_id == 0 &&
               !input->focus.explicit_clear &&
               focus_entry_tab_ok(input, &input->focus.entries[pos])) {
        focus_commit(input, native_id);
    }

    return 0;
}

int gui_input_focus_unregister_native(gui_input_t *input, uint64_t native_id)
{
    if (!input || native_id == 0) {
        errno = EINVAL;
        return -1;
    }
    int idx = focus_index_by_id(input, native_id);
    if (idx < 0) {
        errno = EINVAL;
        return -1;
    }

    bool was_focused = (input->focus.focus_id == native_id);
    sync_click_focusable(input, native_id, false);
    if (was_focused) {
        set_focus_visual(input, native_id, false);
    }

    for (unsigned i = (unsigned)idx; i + 1 < input->focus.count; i++) {
        input->focus.entries[i] = input->focus.entries[i + 1];
    }
    input->focus.count--;

    if (was_focused) {
        input->focus.focus_id = 0;
        gui_input_dispatch_cancel_key(input);
        if (input->focus.delete_depth == 0) {
            focus_repair_now(input, (unsigned)idx, true);
        } else {
            input->focus.repair_pending = true;
            input->focus.repair_bounded = true;
            input->focus.repair_index = (unsigned)idx;
        }
    } else if (input->focus.repair_pending) {
        if ((unsigned)idx < input->focus.repair_index && input->focus.repair_index > 0) {
            input->focus.repair_index--;
        }
        input->focus.repair_bounded = true;
        if (input->focus.delete_depth == 0 && input->focus.focus_id == 0 &&
            !input->focus.explicit_clear) {
            focus_repair_now(input, input->focus.repair_index, true);
        }
    }
    return 0;
}

int gui_input_focus_set_native(gui_input_t *input, uint64_t native_id)
{
    if (!input) {
        errno = EINVAL;
        return -1;
    }
    if (native_id == 0) {
        focus_commit(input, 0);
        input->focus.explicit_clear = true;
        input->focus.repair_pending = false;
        return 0;
    }

    int idx = focus_index_by_id(input, native_id);
    if (idx < 0) {
        errno = EINVAL;
        return -1;
    }
    if (!focus_entry_usable(input, &input->focus.entries[idx])) {
        errno = EACCES;
        return -1;
    }

    focus_commit(input, native_id);
    return 0;
}

uint64_t gui_input_focus_current_native_id(gui_input_t *input)
{
    if (!input) {
        return 0;
    }
    return input->focus.focus_id;
}

void gui_input_focus_set_initial(gui_input_t *input, gui_focus_initial_t initial)
{
    if (!input) {
        return;
    }
    input->focus.initial = (uint8_t)initial;
}

/* ── 导航 / 刷新 / 点击 / 删除 ───────────────────────────────────── */

bool gui_input_focus_navigate(gui_input_t *input, bool forward)
{
    if (!input || input->focus.count == 0) {
        return false;
    }

    unsigned count = input->focus.count;
    int cur_idx = focus_index_by_id(input, input->focus.focus_id);

    if (cur_idx < 0) {
        /* 当前无焦点：正向从头找，反向从尾找 */
        if (forward) {
            for (unsigned i = 0; i < count; i++) {
                if (focus_entry_tab_ok(input, &input->focus.entries[i])) {
                    focus_commit(input, input->focus.entries[i].widget_id);
                    return true;
                }
            }
        } else {
            for (unsigned i = count; i > 0; i--) {
                if (focus_entry_tab_ok(input, &input->focus.entries[i - 1])) {
                    focus_commit(input, input->focus.entries[i - 1].widget_id);
                    return true;
                }
            }
        }
        return false;
    }

    for (unsigned step = 1; step <= count; step++) {
        unsigned idx = forward ? (((unsigned)cur_idx + step) % count)
                               : (((unsigned)cur_idx + count - step) % count);
        if (focus_entry_tab_ok(input, &input->focus.entries[idx])) {
            focus_commit(input, input->focus.entries[idx].widget_id);
            return true;
        }
    }
    return false;
}

bool gui_input_focus_is_text_input(gui_input_t *input)
{
    if (!input || input->focus.focus_id == 0) {
        return false;
    }
    gui_widget_slot_t *slot = focus_slot(input, input->focus.focus_id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        return false;
    }
    return slot->kind == GUI_WIDGET_TEXTINPUT;
}

bool gui_input_focus_refresh(gui_input_t *input)
{
    if (!input || input->focus.count == 0) {
        return false;
    }

    if (input->focus.focus_id != 0) {
        int idx = focus_index_by_id(input, input->focus.focus_id);
        if (idx >= 0 && focus_entry_usable(input, &input->focus.entries[idx])) {
            return true;
        }
        /* 当前焦点已隐藏或禁用：原地向后修复 */
        unsigned start = (idx >= 0) ? (unsigned)idx : 0u;
        focus_repair_now(input, start, false);
        return input->focus.focus_id != 0;
    }

    if (input->focus.explicit_clear) {
        return false;
    }

    if (input->focus.repair_pending) {
        uint64_t next = focus_find_tab_from(input, input->focus.repair_index,
                                            !input->focus.repair_bounded);
        if (next != 0) {
            focus_commit(input, next);
            return true;
        }
        return false;
    }

    if (!input->focus.ever_selected &&
        input->focus.initial == (uint8_t)GUI_FOCUS_INITIAL_AUTO_FIRST) {
        uint64_t first = focus_find_tab_from(input, 0, false);
        if (first != 0) {
            focus_commit(input, first);
            return true;
        }
    }

    return input->focus.focus_id != 0;
}

void gui_input_focus_on_click(gui_input_t *input, uint64_t widget_id)
{
    if (!input || widget_id == 0) {
        return;
    }
    int idx = focus_index_by_id(input, widget_id);
    if (idx < 0) {
        return;
    }
    gui_input_focus_entry_t *entry = &input->focus.entries[idx];
    if (entry->policy != (uint8_t)GUI_FOCUS_CLICK &&
        entry->policy != (uint8_t)GUI_FOCUS_STRONG) {
        return;
    }
    if (!focus_entry_usable(input, entry)) {
        return;
    }
    focus_commit(input, widget_id);
}

void gui_input_focus_on_widget_deleted(gui_input_t *input, uint64_t widget_id)
{
    if (!input || widget_id == 0) {
        return;
    }
    int idx = focus_index_by_id(input, widget_id);
    if (idx < 0) {
        return;
    }

    bool was_focused = (input->focus.focus_id == widget_id);
    for (unsigned i = (unsigned)idx; i + 1 < input->focus.count; i++) {
        input->focus.entries[i] = input->focus.entries[i + 1];
    }
    input->focus.count--;

    if (was_focused) {
        input->focus.focus_id = 0;
        gui_input_dispatch_cancel_key(input);
        if (input->focus.delete_depth == 0) {
            focus_repair_now(input, (unsigned)idx, false);
        } else {
            input->focus.repair_pending = true;
            input->focus.repair_bounded = true;
            input->focus.repair_index = (unsigned)idx;
        }
    } else if (input->focus.repair_pending && (unsigned)idx < input->focus.repair_index &&
               input->focus.repair_index > 0) {
        input->focus.repair_index--;
    }
}

void gui_input_focus_delete_batch_begin(gui_input_t *input)
{
    if (!input) {
        return;
    }
    input->focus.delete_depth++;
}

void gui_input_focus_delete_batch_end(gui_input_t *input)
{
    if (!input || input->focus.delete_depth == 0) {
        return;
    }
    input->focus.delete_depth--;
    if (input->focus.delete_depth == 0 && input->focus.repair_pending &&
        input->focus.focus_id == 0 && !input->focus.explicit_clear) {
        focus_repair_now(input, input->focus.repair_index, input->focus.repair_bounded);
    }
}
