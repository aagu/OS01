/*
 * input_dispatch.c — 原生键盘/指针命中测试与分发层（GUI-4，取代 input_lvgl.c）
 *
 * 负责：
 *   1. 光标位置夹紧与可见性维护；
 *   2. 逆 Z 序裁剪命中测试（clickable 与 scrollable）；
 *   3. 指针悬停、点击、SLIDER 拖拽与垂直滚轮（带祖先余量传播）；
 *   4. 键盘导航（Tab/Shift+Tab）、BUTTON 激活（Enter/Space）、SLIDER 步进与
 *      TEXTINPUT 编辑及软件重复策略。
 */

#include <gui/gui_event.h>
#include <gui/gui_input.h>
#include <gui/gui_input_ps2.h>
#include <gfx_cursor_icon.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_render_private.h>
#include <gui_widget_private.h>


#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── 命中测试（逆 Z 序 + 裁剪） ──────────────────────────────────── */

static bool point_in_clip(int32_t x, int32_t y, gui_clip_t c)
{
    return x >= c.x1 && x < c.x2 && y >= c.y1 && y < c.y2;
}

static gui_widget_slot_t *hit_test_recursive(gui_platform_t *platform, int32_t idx,
                                             int32_t px, int32_t py, gui_clip_t parent_clip,
                                             bool require_clickable)
{
    if (idx < 0 || idx >= GUI_WIDGET_REGISTRY_CAPACITY) {
        return NULL;
    }
    gui_widget_registry_t *reg = platform->registry;
    gui_widget_slot_t *slot = &reg->slots[idx];
    if (slot->state != GUI_WIDGET_SLOT_LIVE) {
        return NULL;
    }
    if ((slot->flags & GUI_WIDGET_FLAG_VISIBLE) == 0u ||
        (slot->flags & GUI_WIDGET_FLAG_ENABLED) == 0u) {
        return NULL;
    }

    gui_clip_t self_box = {
        slot->geom_x,
        slot->geom_y,
        slot->geom_x + slot->geom_width,
        slot->geom_y + slot->geom_height
    };
    gui_clip_t vis;
    if (!gui_clip_intersect(parent_clip, self_box, &vis)) {
        return NULL;
    }
    if (!point_in_clip(px, py, vis)) {
        return NULL;
    }

    /* 先逆序查子控件（后创建者在上层） */
    int32_t cidx = slot->last_child_idx;
    while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
        gui_widget_slot_t *hit = hit_test_recursive(platform, cidx, px, py, vis, require_clickable);
        if (hit) {
            return hit;
        }
        cidx = reg->slots[cidx].prev_sibling_idx;
    }

    if (!require_clickable || (slot->flags & GUI_WIDGET_FLAG_CLICKABLE) != 0u) {
        return slot;
    }
    return NULL;
}

static gui_widget_slot_t *hit_test(gui_platform_t *platform, int32_t px, int32_t py,
                                   bool require_clickable)
{
    if (!platform || !platform->registry) {
        return NULL;
    }
    if (platform->needs_layout) {
        gui_layout_update(platform);
    }

    gui_clip_t viewport = { 0, 0, (int32_t)platform->width, (int32_t)platform->height };
    int32_t ridx = platform->registry->root_last_idx;
    while (ridx >= 0 && ridx < GUI_WIDGET_REGISTRY_CAPACITY) {
        gui_widget_slot_t *hit = hit_test_recursive(platform, ridx, px, py, viewport,
                                                    require_clickable);
        if (hit) {
            return hit;
        }
        ridx = platform->registry->slots[ridx].prev_sibling_idx;
    }
    return NULL;
}

static gui_widget_slot_t *find_vertical_scroller(gui_platform_t *platform, gui_widget_slot_t *start)
{
    gui_widget_registry_t *reg = platform->registry;
    gui_widget_slot_t *cur = start;
    unsigned depth = 0;

    while (cur && depth < GUI_WIDGET_REGISTRY_CAPACITY) {
        if (cur->state == GUI_WIDGET_SLOT_LIVE && cur->scroll_v &&
            gui_widget_slot_usable(platform, cur)) {
            return cur;
        }
        if (cur->parent_idx < 0) {
            break;
        }
        cur = &reg->slots[cur->parent_idx];
        depth++;
    }
    return NULL;
}

static void wheel_scroll(gui_input_t *input, int32_t detents)
{
    gui_platform_t *platform = input->platform;
    if (!platform || !platform->registry || detents == 0) {
        return;
    }
    gui_widget_slot_t *hit = hit_test(platform, input->dispatch.cursor_x,
                                      input->dispatch.cursor_y, false);
    if (!hit) {
        return;
    }

    /* mouse_event_t.wheel / wm_evt_pointer_t.wheel convention (uapi):
     * positive = wheel-up (away from the user), negative = wheel-down.
     * Widget scroll offsets grow downward, so a negative detent moves the
     * offset by +step and a positive detent moves it by -step. */
    int32_t remaining = -detents * GUI_INPUT_WHEEL_STEP_PX;
    gui_widget_slot_t *scroller = find_vertical_scroller(platform, hit);

    while (scroller && remaining != 0) {
        int32_t old_y = scroller->scroll_y;
        gui_widget_scroll_by(platform, scroller, 0, remaining);
        int32_t moved = scroller->scroll_y - old_y;
        remaining -= moved;
        if (scroller->parent_idx < 0) {
            break;
        }
        scroller = find_vertical_scroller(platform, &platform->registry->slots[scroller->parent_idx]);
    }
}

/* ── 生命周期 hook ────────────────────────────────────────────────── */

int gui_input_dispatch_create(gui_input_t *input)
{
    if (!input || !input->platform) {
        errno = EINVAL;
        return -1;
    }
    memset(&input->dispatch, 0, sizeof(input->dispatch));
    input->dispatch.width = gui_platform_get_width(input->platform);
    input->dispatch.height = gui_platform_get_height(input->platform);
    input->dispatch.cursor_x = (int32_t)(input->dispatch.width / 2u);
    input->dispatch.cursor_y = (int32_t)(input->dispatch.height / 2u);
    input->dispatch.cursor_shown = (input->mode != GUI_INPUT_WINDOWED) && gui_input_has_mouse(input);

    if (gui_input_focus_create(input) != 0) {
        errno = ENOMEM;
        return -1;
    }
    if (input->dispatch.cursor_shown) {
        gui_platform_mark_full_dirty(input->platform);
    }
    return 0;
}

void gui_input_dispatch_destroy(gui_input_t *input)
{
    if (!input) {
        return;
    }
    gui_input_dispatch_cancel(input);
    gui_input_focus_destroy(input);
    if (input->dispatch.cursor_shown && input->platform) {
        input->dispatch.cursor_shown = false;
        gui_platform_mark_full_dirty(input->platform);
    }
    memset(&input->dispatch, 0, sizeof(input->dispatch));
}

static void clear_pressed_state(gui_input_t *input)
{
    if (input->dispatch.pressed_widget_id != 0 && input->platform) {
        gui_widget_slot_t *slot = gui_widget_slot_find(input->platform,
                                                       input->dispatch.pressed_widget_id);
        if (slot && (slot->state_flags & GUI_WIDGET_STATE_PRESSED) != 0u) {
            slot->state_flags &= ~GUI_WIDGET_STATE_PRESSED;
            gui_platform_mark_full_dirty(input->platform);
        }
    }
    input->dispatch.pressed_widget_id = 0;
    input->dispatch.key_pressed = false;
    input->dispatch.slider_dragging = false;
}

void gui_input_dispatch_cancel(gui_input_t *input)
{
    if (!input) {
        return;
    }
    input->repeat_armed = false;
    input->dispatch.active_physical = 0;
    input->dispatch.pointer_pressed = false;
    clear_pressed_state(input);
}

bool gui_input_dispatch_cancel_key(gui_input_t *input)
{
    if (!input) {
        return true;
    }
    input->repeat_armed = false;
    input->dispatch.active_physical = 0;
    if (input->dispatch.key_pressed) {
        clear_pressed_state(input);
    }
    return true;
}

bool gui_input_dispatch_pump(gui_input_t *input)
{
    (void)input;
    return true;
}

void gui_input_dispatch_on_widget_deleted(gui_input_t *input, uint64_t widget_id)
{
    if (!input || widget_id == 0) {
        return;
    }
    if (input->dispatch.pressed_widget_id == widget_id) {
        input->dispatch.pressed_widget_id = 0;
        input->dispatch.key_pressed = false;
        input->dispatch.slider_dragging = false;
    }
    if (input->dispatch.hovered_widget_id == widget_id) {
        input->dispatch.hovered_widget_id = 0;
    }
}

/* ── 键盘分发与软件重复 ───────────────────────────────────────────── */

bool gui_input_dispatch_repeatable(gui_input_t *input, const gui_key_event_t *event)
{
    if (!input || !event) {
        return false;
    }
    if (event->codepoint >= 0x20u && event->codepoint != 0x7Fu) {
        return gui_input_focus_is_text_input(input);
    }
    switch (event->physical_key) {
    case GUI_PS2_KEY_BACKSPACE:
    case GUI_PS2_KEY_DELETE:
    case GUI_PS2_KEY_LEFT:
    case GUI_PS2_KEY_RIGHT:
    case GUI_PS2_KEY_UP:
    case GUI_PS2_KEY_DOWN:
    case GUI_PS2_KEY_HOME:
    case GUI_PS2_KEY_END:
        return true;
    default:
        return false;
    }
}

void gui_input_dispatch_key_down(gui_input_t *input, const gui_key_event_t *event)
{
    if (!input || !event) {
        return;
    }
    if (input->dispatch.active_physical != 0 &&
        input->dispatch.active_physical != event->physical_key) {
        gui_input_dispatch_cancel_key(input);
    }
}

void gui_input_dispatch_repeat_after_down(gui_input_t *input, const gui_key_event_t *event,
                                          bool reached_widget, uint64_t now_ms)
{
    if (!input || !event) {
        return;
    }
    if (!reached_widget || !gui_input_dispatch_repeatable(input, event)) {
        input->repeat_armed = false;
        return;
    }
    input->repeat_armed = true;
    input->repeat_physical = event->physical_key;
    input->repeat_char = event->codepoint;
    input->repeat_deadline_ms = now_ms + GUI_INPUT_REPEAT_FIRST_MS;
}

void gui_input_dispatch_force_release(gui_input_t *input, uint16_t physical_key)
{
    if (!input || physical_key == 0) {
        return;
    }
    if (input->repeat_armed && input->repeat_physical == physical_key) {
        input->repeat_armed = false;
    }
    if (input->dispatch.active_physical == physical_key) {
        gui_input_dispatch_cancel_key(input);
    }
}

static bool is_modifier_physical(uint16_t pk)
{
    return pk == 0x2Au || pk == 0x36u || pk == 0x1Du || pk == 0xE01Du ||
           pk == 0x38u || pk == 0xE038u || pk == 0x3Au;
}

int gui_input_dispatch_deliver(gui_input_t *input, const gui_key_event_t *event)
{
    if (!input || !input->platform || !event) {
        return 0;
    }

    /* Tab / Shift+Tab 焦点导航 */
    if (event->physical_key == GUI_PS2_KEY_TAB) {
        if (event->action == GUI_KEY_DOWN) {
            bool backward = (event->modifiers & GUI_MOD_SHIFT) != 0u;
            gui_input_focus_navigate(input, !backward);
            return 1;
        }
        return 0;
    }

    if (is_modifier_physical(event->physical_key)) {
        return 0;
    }

    if (event->action == GUI_KEY_DOWN) {
        input->dispatch.active_physical = event->physical_key;
    } else if (event->action == GUI_KEY_UP) {
        if (input->repeat_armed && input->repeat_physical == event->physical_key) {
            input->repeat_armed = false;
        }
        if (input->dispatch.active_physical != event->physical_key) {
            return 0;
        }
        input->dispatch.active_physical = 0;
    }

    gui_input_focus_refresh(input);
    uint64_t fid = gui_input_focus_current_native_id(input);
    if (fid == 0) {
        return 0;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(input->platform, fid);
    if (!slot || !gui_widget_slot_usable(input->platform, slot)) {
        return 0;
    }

    if (event->action == GUI_KEY_DOWN || event->action == GUI_KEY_REPEAT) {
        if (slot->kind == GUI_WIDGET_TEXTINPUT) {
            return gui_textinput_handle_key(input->platform, slot,
                                            event->physical_key, event->codepoint) ? 1 : 0;
        }
        if (slot->kind == GUI_WIDGET_SLIDER) {
            return gui_slider_handle_key(input->platform, slot, event->physical_key) ? 1 : 0;
        }
        if (slot->kind == GUI_WIDGET_BUTTON && event->action == GUI_KEY_DOWN) {
            if (event->physical_key == GUI_PS2_KEY_ENTER ||
                event->physical_key == GUI_PS2_KEY_SPACE) {
                input->dispatch.pressed_widget_id = slot->id;
                input->dispatch.key_pressed = true;
                slot->state_flags |= GUI_WIDGET_STATE_PRESSED;
                gui_platform_mark_full_dirty(input->platform);
                return 1;
            }
        }
        return 0;
    }

    if (event->action == GUI_KEY_UP) {
        if (slot->kind == GUI_WIDGET_BUTTON && input->dispatch.key_pressed &&
            input->dispatch.pressed_widget_id == slot->id &&
            (event->physical_key == GUI_PS2_KEY_ENTER ||
             event->physical_key == GUI_PS2_KEY_SPACE)) {
            slot->state_flags &= ~GUI_WIDGET_STATE_PRESSED;
            input->dispatch.pressed_widget_id = 0;
            input->dispatch.key_pressed = false;
            gui_platform_mark_full_dirty(input->platform);
            gui_widget_emit_event(input->platform, slot, GUI_EVENT_ACTIVATE);
            return 1;
        }
        return 0;
    }

    return 0;
}

/* ── 指针分发 ─────────────────────────────────────────────────────── */

void gui_input_on_resize(gui_input_t *input, uint32_t width, uint32_t height)
{
    if (!input) {
        return;
    }
    gui_input_dispatch_t *d = &input->dispatch;
    d->width = width;
    d->height = height;
    if (d->cursor_x < 0) d->cursor_x = 0;
    if (d->cursor_y < 0) d->cursor_y = 0;
    if (width > 0 && (uint32_t)d->cursor_x >= width) {
        d->cursor_x = (int32_t)width - 1;
    }
    if (height > 0 && (uint32_t)d->cursor_y >= height) {
        d->cursor_y = (int32_t)height - 1;
    }
}

static void dispatch_pointer_widgets(gui_input_t *input, int32_t x, int32_t y,
                                     uint8_t buttons, int8_t wheel)
{
    gui_platform_t *platform = input->platform;
    gui_input_dispatch_t *d = &input->dispatch;

    bool prev_left = d->pointer_pressed;
    bool now_left = (buttons & 0x01u) != 0u;
    d->pointer_pressed = now_left;

    /* 更新悬停态 */
    gui_widget_slot_t *hover = hit_test(platform, x, y, true);
    uint64_t new_hover_id = hover ? hover->id : 0;
    if (new_hover_id != d->hovered_widget_id) {
        if (d->hovered_widget_id != 0) {
            gui_widget_slot_t *old_h = gui_widget_slot_find(platform, d->hovered_widget_id);
            if (old_h) {
                old_h->state_flags &= ~GUI_WIDGET_STATE_HOVERED;
            }
        }
        d->hovered_widget_id = new_hover_id;
        if (hover) {
            hover->state_flags |= GUI_WIDGET_STATE_HOVERED;
        }
        gui_platform_mark_full_dirty(platform);
    }

    /* 滚轮（左键未按住时） */
    if (wheel != 0 && !now_left) {
        wheel_scroll(input, (int32_t)wheel);
    }

    /* 左键按下边沿 */
    if (!prev_left && now_left) {
        if (hover && gui_widget_slot_usable(platform, hover)) {
            gui_input_focus_on_click(input, hover->id);
            d->pressed_widget_id = hover->id;
            d->key_pressed = false;
            hover->state_flags |= GUI_WIDGET_STATE_PRESSED;
            gui_platform_mark_full_dirty(platform);

            if (hover->kind == GUI_WIDGET_SLIDER) {
                d->slider_dragging = true;
                gui_slider_set_from_pointer(platform, hover, x);
            }
        }
    } else if (prev_left && now_left) {
        /* 拖拽中 */
        if (d->slider_dragging && d->pressed_widget_id != 0) {
            gui_widget_slot_t *sl = gui_widget_slot_find(platform, d->pressed_widget_id);
            if (sl && gui_widget_slot_usable(platform, sl)) {
                gui_slider_set_from_pointer(platform, sl, x);
            }
        }
    } else if (prev_left && !now_left) {
        /* 左键释放边沿 */
        uint64_t pid = d->pressed_widget_id;
        bool was_drag = d->slider_dragging;
        clear_pressed_state(input);

        if (pid != 0 && !was_drag) {
            gui_widget_slot_t *pslot = gui_widget_slot_find(platform, pid);
            if (pslot && pslot->kind == GUI_WIDGET_BUTTON &&
                gui_widget_slot_usable(platform, pslot) &&
                hover && hover->id == pid) {
                gui_widget_emit_event(platform, pslot, GUI_EVENT_ACTIVATE);
            }
        }
    }
}

int gui_input_dispatch_pointer(gui_input_t *input, const mouse_event_t *event)
{
    if (!input || !input->platform || !event) {
        return 0;
    }
    gui_platform_t *platform = input->platform;
    gui_input_dispatch_t *d = &input->dispatch;

    int32_t old_x = d->cursor_x;
    int32_t old_y = d->cursor_y;
    bool was_shown = d->cursor_shown;

    if (!d->cursor_shown) {
        d->cursor_shown = true;
    }

    int32_t x = d->cursor_x + (int32_t)event->dx;
    int32_t y = d->cursor_y + (int32_t)event->dy;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (d->width > 0 && (uint32_t)x >= d->width) x = (int32_t)d->width - 1;
    if (d->height > 0 && (uint32_t)y >= d->height) y = (int32_t)d->height - 1;

    d->cursor_x = x;
    d->cursor_y = y;

    if (!was_shown || old_x != x || old_y != y) {
        const gfx_bitmap_argb8888_t *cur = gfx_cursor_icon_get();
        gui_platform_mark_dirty_rect(platform, old_x, old_y,
                                     (int32_t)cur->width,
                                     (int32_t)cur->height);
        gui_platform_mark_dirty_rect(platform, x, y,
                                     (int32_t)cur->width,
                                     (int32_t)cur->height);
    }

    dispatch_pointer_widgets(input, x, y, event->buttons, event->wheel);
    return 1;
}

int gui_input_dispatch_pointer_abs(gui_input_t *input, int32_t x, int32_t y,
                                   uint8_t buttons, int8_t wheel, uint8_t kind)
{
    if (!input || !input->platform) {
        return 0;
    }
    gui_platform_t *platform = input->platform;
    gui_input_dispatch_t *d = &input->dispatch;

    /* 窗口模式下光标由合成器绘制，绝不置位 cursor_shown */
    d->cursor_shown = false;

    if (kind == WM_POINTER_LEAVE) {
        if (d->hovered_widget_id != 0) {
            gui_widget_slot_t *old_h = gui_widget_slot_find(platform, d->hovered_widget_id);
            if (old_h) {
                old_h->state_flags &= ~GUI_WIDGET_STATE_HOVERED;
            }
            d->hovered_widget_id = 0;
            gui_platform_mark_full_dirty(platform);
        }
        return 1;
    }

    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (d->width > 0 && (uint32_t)x >= d->width) x = (int32_t)d->width - 1;
    if (d->height > 0 && (uint32_t)y >= d->height) y = (int32_t)d->height - 1;

    d->cursor_x = x;
    d->cursor_y = y;

    dispatch_pointer_widgets(input, x, y, buttons, wheel);
    return 1;
}
