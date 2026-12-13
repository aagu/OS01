/*
 * widget.c — 原生控件树、注册表与 SLIDER / TEXTINPUT 公共 API（GUI-4）
 *
 * 控件状态与拓扑全部驻留在平台注册表（1024 槽）中，文本缓冲从平台 1 MiB
 * 原生内存池分配，彻底移除 LVGL 对象依赖。
 */

#include <gui/gui_event.h>
#include <gui/gui_input_ps2.h>
#include <gui/gui_resource.h>
#include <gui/gui_widget.h>
#include <gui_font_private.h>
#include <gui_input_private.h>
#include <gui_platform_private.h>
#include <gui_render_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_widget_last_id = 0;
#ifdef OS01_HOST_TEST
static gui_widget_test_delete_cb_t g_widget_test_delete_cb = NULL;
#endif

/* ── 内部辅助 ─────────────────────────────────────────────────────── */

static void widget_destroy_subtree(gui_platform_t *platform, gui_widget_slot_t *root_slot);

static gui_widget_slot_t *registry_find(gui_widget_registry_t *reg, uint64_t id)
{
    if (!reg || id == 0) {
        return NULL;
    }
    for (uint32_t i = 0; i < GUI_WIDGET_REGISTRY_CAPACITY; i++) {
        gui_widget_slot_t *slot = &reg->slots[i];
        if (slot->state != GUI_WIDGET_SLOT_FREE && slot->id == id) {
            return slot;
        }
    }
    return NULL;
}

static void slot_reset(gui_widget_slot_t *slot)
{
    slot->state = GUI_WIDGET_SLOT_FREE;
    slot->id = 0;
    slot->parent_id = 0;
    slot->kind = GUI_WIDGET_CONTAINER;
    slot->parent_idx = -1;
    slot->first_child_idx = -1;
    slot->last_child_idx = -1;
    slot->prev_sibling_idx = -1;
    slot->next_sibling_idx = -1;
    slot->handler = NULL;
    slot->userdata = NULL;
    slot->text = NULL;
    slot->text_len = 0;
    slot->icon = GUI_ICON_NONE;
    slot->geom_x = 0;
    slot->geom_y = 0;
    slot->geom_width = 0;
    slot->geom_height = 0;
    slot->pos_x = 0;
    slot->pos_y = 0;
    slot->size_mode_w = GUI_SIZE_MODE_CONTENT;
    slot->size_mode_h = GUI_SIZE_MODE_CONTENT;
    slot->size_value_w = 0;
    slot->size_value_h = 0;
    slot->anchor = GUI_ALIGN_TOP_LEFT;
    slot->align_x = 0;
    slot->align_y = 0;
    slot->absolute_pos = false;
    slot->flow = GUI_FLOW_NONE;
    slot->main_align = GUI_FLOW_ALIGN_START;
    slot->cross_align = GUI_FLOW_ALIGN_START;
    slot->grow = 0;
    slot->gap = 0;
    slot->pad_top = 0;
    slot->pad_bottom = 0;
    slot->pad_left = 0;
    slot->pad_right = 0;
    slot->scroll_h = false;
    slot->scroll_v = false;
    slot->scroll_x = 0;
    slot->scroll_y = 0;
    slot->content_w = 0;
    slot->content_h = 0;
    slot->text_mode = GUI_TEXT_MODE_WRAP;
    slot->text_align = GUI_TEXT_ALIGN_LEFT;
    memset(&slot->appearance, 0, sizeof(slot->appearance));
    slot->slider_min = 0;
    slot->slider_max = 100;
    slot->slider_value = 0;
    slot->textinput_max_len = GUI_TEXTINPUT_DEFAULT_MAX_LEN;
    slot->textinput_cursor = 0;
    slot->textinput_scroll_x = 0;
    slot->flags = 0;
    slot->state_flags = 0;
    slot->click_focusable = false;
    slot->pending_free = false;
    slot->foreign_display = false;
}

static void tree_link_child(gui_widget_registry_t *reg, int32_t parent_idx, int32_t child_idx)
{
    gui_widget_slot_t *child = &reg->slots[child_idx];
    child->parent_idx = parent_idx;
    child->next_sibling_idx = -1;

    if (parent_idx < 0) {
        child->prev_sibling_idx = reg->root_last_idx;
        if (reg->root_last_idx >= 0) {
            reg->slots[reg->root_last_idx].next_sibling_idx = child_idx;
        } else {
            reg->root_first_idx = child_idx;
        }
        reg->root_last_idx = child_idx;
    } else {
        gui_widget_slot_t *parent = &reg->slots[parent_idx];
        child->prev_sibling_idx = parent->last_child_idx;
        if (parent->last_child_idx >= 0) {
            reg->slots[parent->last_child_idx].next_sibling_idx = child_idx;
        } else {
            parent->first_child_idx = child_idx;
        }
        parent->last_child_idx = child_idx;
    }
}

static void tree_unlink_child(gui_widget_registry_t *reg, int32_t child_idx)
{
    gui_widget_slot_t *child = &reg->slots[child_idx];
    int32_t p = child->parent_idx;
    int32_t prev = child->prev_sibling_idx;
    int32_t next = child->next_sibling_idx;

    if (prev >= 0) {
        reg->slots[prev].next_sibling_idx = next;
    } else if (p < 0) {
        if (reg->root_first_idx == child_idx) reg->root_first_idx = next;
    } else {
        if (reg->slots[p].first_child_idx == child_idx) reg->slots[p].first_child_idx = next;
    }

    if (next >= 0) {
        reg->slots[next].prev_sibling_idx = prev;
    } else if (p < 0) {
        if (reg->root_last_idx == child_idx) reg->root_last_idx = prev;
    } else {
        if (reg->slots[p].last_child_idx == child_idx) reg->slots[p].last_child_idx = prev;
    }

    child->parent_idx = -1;
    child->prev_sibling_idx = -1;
    child->next_sibling_idx = -1;
}

static void slot_release(gui_platform_t *platform, gui_widget_registry_t *reg,
                         gui_widget_slot_t *slot)
{
    if (slot->state == GUI_WIDGET_SLOT_FREE) {
        return;
    }
    if (slot->text) {
        gui_platform_pool_free(platform, slot->text);
        slot->text = NULL;
    }
    slot_reset(slot);
    reg->cursor = (uint32_t)(slot - reg->slots);
    if (reg->count > 0) {
        reg->count--;
    }
}

static void registry_reap(gui_platform_t *platform, gui_widget_registry_t *reg)
{
    if (reg->delete_depth > 0) {
        return;
    }
    for (uint32_t i = 0; i < GUI_WIDGET_REGISTRY_CAPACITY; i++) {
        gui_widget_slot_t *slot = &reg->slots[i];
        if (slot->state == GUI_WIDGET_SLOT_DESTROYING && slot->pending_free) {
            slot_release(platform, reg, slot);
        }
    }
}

static int registry_reserve(gui_widget_registry_t *reg)
{
    for (uint32_t i = 0; i < GUI_WIDGET_REGISTRY_CAPACITY; i++) {
        uint32_t index = (reg->cursor + i) % GUI_WIDGET_REGISTRY_CAPACITY;
        gui_widget_slot_t *slot = &reg->slots[index];
        if (slot->state == GUI_WIDGET_SLOT_FREE) {
            slot_reset(slot);
            slot->state = GUI_WIDGET_SLOT_RESERVED;
            reg->cursor = (index + 1) % GUI_WIDGET_REGISTRY_CAPACITY;
            reg->count++;
            if (reg->count > reg->peak) {
                reg->peak = reg->count;
            }
            return (int)index;
        }
    }
    errno = ENOSPC;
    return -1;
}

/* ── 注册表生命周期 ───────────────────────────────────────────────── */

int gui_widget_registry_init(gui_platform_t *platform)
{
    if (!platform) {
        errno = EINVAL;
        return -1;
    }
    if (platform->registry) {
        return 0;
    }

#ifdef OS01_HOST_TEST
    extern bool g_gui_test_fail_widget_registry;
    if (g_gui_test_fail_widget_registry) {
        errno = ENOMEM;
        return -1;
    }
#endif

    gui_widget_registry_t *reg = (gui_widget_registry_t *)calloc(1, sizeof(gui_widget_registry_t));
    if (!reg) {
        errno = ENOMEM;
        return -1;
    }
    reg->root_first_idx = -1;
    reg->root_last_idx = -1;
    for (uint32_t i = 0; i < GUI_WIDGET_REGISTRY_CAPACITY; i++) {
        slot_reset(&reg->slots[i]);
        reg->slots[i].index = i;
    }
    platform->registry = reg;
    return 0;
}

void gui_widget_registry_fini(gui_platform_t *platform)
{
    if (!platform || !platform->registry) {
        return;
    }
    free(platform->registry);
    platform->registry = NULL;
}

void gui_widget_registry_destroy_tree(gui_platform_t *platform)
{
    if (!platform || !platform->registry) {
        return;
    }
    gui_widget_registry_t *reg = platform->registry;

    if (platform->input) {
        gui_input_focus_delete_batch_begin(platform->input);
    }

    while (reg->root_first_idx >= 0) {
        gui_widget_slot_t *slot = &reg->slots[reg->root_first_idx];
        widget_destroy_subtree(platform, slot);
    }
    for (uint32_t i = 0; i < GUI_WIDGET_REGISTRY_CAPACITY; i++) {
        gui_widget_slot_t *slot = &reg->slots[i];
        if (slot->state == GUI_WIDGET_SLOT_LIVE) {
            widget_destroy_subtree(platform, slot);
        }
    }

    if (platform->input) {
        gui_input_focus_delete_batch_end(platform->input);
    }
}

/* ── 公共查询 ─────────────────────────────────────────────────────── */

gui_widget_slot_t *gui_widget_slot_find(gui_platform_t *platform, uint64_t id)
{
    if (!platform || !platform->registry) {
        return NULL;
    }
    return registry_find(platform->registry, id);
}

bool gui_widget_slot_usable(gui_platform_t *platform, const gui_widget_slot_t *slot)
{
    if (!platform || !platform->registry || !slot) {
        return false;
    }
    gui_widget_registry_t *reg = platform->registry;
    const gui_widget_slot_t *cur = slot;
    unsigned depth = 0;

    while (cur && depth < GUI_WIDGET_REGISTRY_CAPACITY) {
        if (cur->state != GUI_WIDGET_SLOT_LIVE) {
            return false;
        }
        if ((cur->flags & GUI_WIDGET_FLAG_VISIBLE) == 0u ||
            (cur->flags & GUI_WIDGET_FLAG_ENABLED) == 0u) {
            return false;
        }
        if (cur->parent_idx < 0) {
            break;
        }
        cur = &reg->slots[cur->parent_idx];
        depth++;
    }
    return true;
}

bool gui_widget_is_valid(gui_platform_t *platform, gui_widget_t widget)
{
    if (!platform || !platform->registry) {
        return false;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    return slot != NULL && slot->state == GUI_WIDGET_SLOT_LIVE;
}

int gui_widget_get_kind(gui_platform_t *platform, gui_widget_t widget, gui_widget_kind_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    *out = GUI_WIDGET_KIND_COUNT;

    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    *out = slot->kind;
    return 0;
}

/* ── 子树销毁 ─────────────────────────────────────────────────────── */

static void widget_mark_subtree(gui_widget_registry_t *reg, int32_t idx)
{
    if (idx < 0 || idx >= GUI_WIDGET_REGISTRY_CAPACITY) {
        return;
    }
    gui_widget_slot_t *slot = &reg->slots[idx];
    if (slot->state != GUI_WIDGET_SLOT_LIVE) {
        return;
    }
    slot->state = GUI_WIDGET_SLOT_DESTROYING;

    int32_t cidx = slot->first_child_idx;
    while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
        int32_t next = reg->slots[cidx].next_sibling_idx;
        widget_mark_subtree(reg, cidx);
        cidx = next;
    }
}

static void widget_finalize_subtree(gui_platform_t *platform, int32_t idx)
{
    gui_widget_registry_t *reg = platform->registry;
    if (idx < 0 || idx >= GUI_WIDGET_REGISTRY_CAPACITY) {
        return;
    }
    gui_widget_slot_t *slot = &reg->slots[idx];

    /* 先递归处理所有子节点 */
    while (slot->first_child_idx >= 0) {
        int32_t cidx = slot->first_child_idx;
        tree_unlink_child(reg, cidx);
        widget_finalize_subtree(platform, cidx);
    }

    uint64_t wid = slot->id;
#ifdef OS01_HOST_TEST
    if (g_widget_test_delete_cb && wid != 0) {
        g_widget_test_delete_cb(platform, wid);
    }
#endif
    if (platform->input && wid != 0) {
        gui_input_focus_on_widget_deleted(platform->input, wid);
        gui_input_dispatch_on_widget_deleted(platform->input, wid);
    }

    if (!slot->pending_free) {
        slot->pending_free = true;
        if (wid != 0) {
            platform->stat_widgets_destroyed++;
            if (platform->stat_widgets_live > 0) {
                platform->stat_widgets_live--;
            }
        }
    }
    slot->state = GUI_WIDGET_SLOT_DESTROYING;
}

static void widget_destroy_subtree(gui_platform_t *platform, gui_widget_slot_t *root_slot)
{
    gui_widget_registry_t *reg = platform->registry;
    gui_input_t *input = platform->input;
    int32_t root_idx = (int32_t)(root_slot - reg->slots);

    widget_mark_subtree(reg, root_idx);
    tree_unlink_child(reg, root_idx);

    reg->delete_depth++;
    if (input) {
        gui_input_focus_delete_batch_begin(input);
    }
    widget_finalize_subtree(platform, root_idx);
    if (input) {
        gui_input_focus_delete_batch_end(input);
    }
    reg->delete_depth--;

    registry_reap(platform, reg);
    gui_platform_mark_layout_dirty(platform);
}

/* ── 控件创建 / 销毁 / 清空 ──────────────────────────────────────── */

int gui_widget_create(gui_platform_t *platform, gui_widget_t parent, gui_widget_kind_t kind,
                      gui_widget_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    out->id = 0;

    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)kind >= (unsigned int)GUI_WIDGET_KIND_COUNT) {
        errno = EINVAL;
        return -1;
    }

    gui_widget_registry_t *reg = platform->registry;

#ifdef OS01_HOST_TEST
    extern int g_gui_test_fail_widget_create_countdown;
    if (g_gui_test_fail_widget_create_countdown > 0) {
        g_gui_test_fail_widget_create_countdown--;
        if (g_gui_test_fail_widget_create_countdown == 0) {
            errno = ENOMEM;
            return -1;
        }
    }
#endif

    if (reg->callback_depth > 0) {
        errno = EBUSY;
        return -1;
    }

    registry_reap(platform, reg);

    gui_widget_slot_t *parent_slot = NULL;
    if (parent.id != 0) {
        parent_slot = registry_find(reg, parent.id);
        if (!parent_slot || parent_slot->state != GUI_WIDGET_SLOT_LIVE) {
            errno = EINVAL;
            return -1;
        }
        if (parent_slot->kind != GUI_WIDGET_CONTAINER &&
            parent_slot->kind != GUI_WIDGET_BUTTON) {
            errno = EINVAL;
            return -1;
        }
    } else if (kind != GUI_WIDGET_CONTAINER) {
        errno = EINVAL;
        return -1;
    }

    int index = registry_reserve(reg);
    if (index < 0) {
        return -1;
    }
    gui_widget_slot_t *slot = &reg->slots[index];

    if (g_widget_last_id == UINT64_MAX) {
        slot_release(platform, reg, slot);
        errno = EOVERFLOW;
        return -1;
    }
    uint64_t id = g_widget_last_id + 1;
    g_widget_last_id = id;

#ifdef OS01_HOST_TEST
    extern bool g_gui_test_fail_widget_observer;
    if (g_gui_test_fail_widget_observer) {
        slot_release(platform, reg, slot);
        errno = ENOMEM;
        return -1;
    }
#endif

    slot->id = id;
    slot->parent_id = parent_slot ? parent_slot->id : 0;
    slot->kind = kind;
    slot->flags = GUI_WIDGET_FLAG_VISIBLE | GUI_WIDGET_FLAG_ENABLED;
    if (kind == GUI_WIDGET_BUTTON || kind == GUI_WIDGET_SLIDER || kind == GUI_WIDGET_TEXTINPUT) {
        slot->flags |= GUI_WIDGET_FLAG_CLICKABLE;
    }
    slot->state = GUI_WIDGET_SLOT_LIVE;

    tree_link_child(reg, parent_slot ? (int32_t)parent_slot->index : -1, index);

    platform->stat_widgets_created++;
    platform->stat_widgets_live++;

    if (!parent_slot) {
        slot->size_mode_w = GUI_SIZE_MODE_PX;
        slot->size_mode_h = GUI_SIZE_MODE_PX;
        slot->size_value_w = (int32_t)platform->width;
        slot->size_value_h = (int32_t)platform->height;
        slot->geom_width = (int32_t)platform->width;
        slot->geom_height = (int32_t)platform->height;
    } else {
        slot->size_mode_w = GUI_SIZE_MODE_CONTENT;
        slot->size_mode_h = GUI_SIZE_MODE_CONTENT;
    }

    gui_widget_appearance_init(kind, parent_slot == NULL, &slot->appearance);
    gui_platform_mark_layout_dirty(platform);

    out->id = id;
    return 0;
}

int gui_widget_destroy(gui_platform_t *platform, gui_widget_t widget)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_registry_t *reg = platform->registry;

    if (reg->callback_depth > 0) {
        errno = EBUSY;
        return -1;
    }

    gui_widget_slot_t *slot = registry_find(reg, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    widget_destroy_subtree(platform, slot);
    return 0;
}

int gui_widget_clear(gui_platform_t *platform, gui_widget_t container)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_registry_t *reg = platform->registry;

    if (reg->callback_depth > 0) {
        errno = EBUSY;
        return -1;
    }

    gui_widget_slot_t *slot = registry_find(reg, container.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_CONTAINER) {
        errno = EOPNOTSUPP;
        return -1;
    }

    if (platform->input) {
        gui_input_focus_delete_batch_begin(platform->input);
    }
    while (slot->first_child_idx >= 0) {
        gui_widget_slot_t *child = &reg->slots[slot->first_child_idx];
        widget_destroy_subtree(platform, child);
    }
    if (platform->input) {
        gui_input_focus_delete_batch_end(platform->input);
    }
    return 0;
}

/* ── UTF-8 光标边界辅助 ───────────────────────────────────────────── */

static bool is_utf8_cont(uint8_t b)
{
    return (b & 0xC0u) == 0x80u;
}

static size_t utf8_clamp_boundary(const char *s, size_t len, size_t pos)
{
    if (pos >= len) {
        return len;
    }
    while (pos > 0 && is_utf8_cont((uint8_t)s[pos])) {
        pos--;
    }
    return pos;
}

static size_t utf8_prev_boundary(const char *s, size_t pos)
{
    if (pos == 0) return 0;
    pos--;
    while (pos > 0 && is_utf8_cont((uint8_t)s[pos])) {
        pos--;
    }
    return pos;
}

static size_t utf8_next_boundary(const char *s, size_t len, size_t pos)
{
    if (pos >= len) return len;
    pos++;
    while (pos < len && is_utf8_cont((uint8_t)s[pos])) {
        pos++;
    }
    return pos;
}

static size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp <= 0x7Fu) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FFu) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4;
    }
    return 0;
}

/* ── 文本 / 图标 / 可见 / 使能 / 边界 ────────────────────────────── */

int gui_widget_set_text(gui_platform_t *platform, gui_widget_t widget, const char *text)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_LABEL && slot->kind != GUI_WIDGET_TEXTINPUT) {
        errno = EOPNOTSUPP;
        return -1;
    }

    char *copy = NULL;
    size_t len = 0;

    if (text && text[0] != '\0') {
        size_t raw_len = strlen(text);
        if (slot->kind == GUI_WIDGET_TEXTINPUT) {
            /* 单行 TEXTINPUT：去除 \r / \n 并按 UTF-8 字符边界截断到 textinput_max_len */
            size_t cap = raw_len < slot->textinput_max_len ? raw_len : slot->textinput_max_len;
            copy = (char *)gui_platform_pool_alloc(platform, cap + 1u);
            if (!copy) {
                errno = ENOMEM;
                return -1;
            }
            size_t out_pos = 0;
            size_t i = 0;
            while (i < raw_len) {
                uint8_t b = (uint8_t)text[i];
                if (b == '\r' || b == '\n') {
                    i++;
                    continue;
                }
                size_t next = utf8_next_boundary(text, raw_len, i);
                size_t clen = next - i;
                if (out_pos + clen > cap) {
                    break;
                }
                memcpy(copy + out_pos, text + i, clen);
                out_pos += clen;
                i = next;
            }
            copy[out_pos] = '\0';
            len = out_pos;
        } else {
            copy = (char *)gui_platform_pool_alloc(platform, raw_len + 1u);
            if (!copy) {
                errno = ENOMEM;
                return -1;
            }
            memcpy(copy, text, raw_len + 1u);
            len = raw_len;
        }
    }

    if (slot->text) {
        gui_platform_pool_free(platform, slot->text);
    }
    slot->text = copy;
    slot->text_len = len;
    if (slot->kind == GUI_WIDGET_TEXTINPUT) {
        slot->textinput_cursor = len;
        slot->textinput_scroll_x = 0;
    }

    gui_platform_mark_layout_dirty(platform);
    return 0;
}

int gui_widget_get_text(gui_platform_t *platform, gui_widget_t widget,
                        char *buf, size_t buf_size, size_t *out_len)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    if (buf_size > 0 && !buf) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_LABEL && slot->kind != GUI_WIDGET_TEXTINPUT) {
        errno = EOPNOTSUPP;
        return -1;
    }

    const char *src = slot->text ? slot->text : "";
    size_t len = slot->text_len;
    if (out_len) {
        *out_len = len;
    }
    if (buf && buf_size > 0) {
        size_t copy_n = len < (buf_size - 1u) ? len : (buf_size - 1u);
        if (copy_n > 0) {
            memcpy(buf, src, copy_n);
        }
        buf[copy_n] = '\0';
    }
    return 0;
}

int gui_widget_set_icon(gui_platform_t *platform, gui_widget_t widget, gui_icon_id_t icon)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)icon >= (unsigned int)GUI_ICON_COUNT) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_BUTTON) {
        errno = EOPNOTSUPP;
        return -1;
    }

    slot->icon = icon;
    gui_platform_mark_full_dirty(platform);
    return 0;
}

int gui_widget_set_visible(gui_platform_t *platform, gui_widget_t widget, bool visible)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    if (visible) {
        slot->flags |= GUI_WIDGET_FLAG_VISIBLE;
    } else {
        slot->flags &= ~GUI_WIDGET_FLAG_VISIBLE;
    }
    gui_platform_mark_layout_dirty(platform);
    return 0;
}

int gui_widget_set_enabled(gui_platform_t *platform, gui_widget_t widget, bool enabled)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    if (enabled) {
        slot->flags |= GUI_WIDGET_FLAG_ENABLED;
    } else {
        slot->flags &= ~GUI_WIDGET_FLAG_ENABLED;
        slot->state_flags &= ~(GUI_WIDGET_STATE_PRESSED | GUI_WIDGET_STATE_HOVERED);
    }
    gui_platform_mark_full_dirty(platform);
    return 0;
}

int gui_widget_get_bounds(gui_platform_t *platform, gui_widget_t widget, gui_rect_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));

    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    if (platform->needs_layout) {
        gui_layout_update(platform);
    }

    out->x = slot->geom_x;
    out->y = slot->geom_y;
    out->width = slot->geom_width;
    out->height = slot->geom_height;
    return 0;
}

/* ── SLIDER 公共 API ─────────────────────────────────────────────── */

int gui_slider_set_range(gui_platform_t *platform, gui_widget_t slider,
                         int32_t min_value, int32_t max_value)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    if (min_value >= max_value) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, slider.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_SLIDER) {
        errno = EOPNOTSUPP;
        return -1;
    }

    slot->slider_min = min_value;
    slot->slider_max = max_value;
    if (slot->slider_value < min_value) slot->slider_value = min_value;
    if (slot->slider_value > max_value) slot->slider_value = max_value;
    gui_platform_mark_full_dirty(platform);
    return 0;
}

int gui_slider_set_value(gui_platform_t *platform, gui_widget_t slider, int32_t value)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, slider.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_SLIDER) {
        errno = EOPNOTSUPP;
        return -1;
    }

    if (value < slot->slider_min) value = slot->slider_min;
    if (value > slot->slider_max) value = slot->slider_max;
    slot->slider_value = value;
    gui_platform_mark_full_dirty(platform);
    return 0;
}

int gui_slider_get_value(gui_platform_t *platform, gui_widget_t slider, int32_t *out_value)
{
    if (!out_value) {
        errno = EINVAL;
        return -1;
    }
    *out_value = 0;

    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, slider.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_SLIDER) {
        errno = EOPNOTSUPP;
        return -1;
    }

    *out_value = slot->slider_value;
    return 0;
}

/* ── TEXTINPUT 公共 API ──────────────────────────────────────────── */

int gui_textinput_set_max_len(gui_platform_t *platform, gui_widget_t input, size_t max_len)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    if (max_len == 0 || max_len > GUI_TEXTINPUT_MAX_LEN_LIMIT) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, input.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_TEXTINPUT) {
        errno = EOPNOTSUPP;
        return -1;
    }

    slot->textinput_max_len = max_len;
    if (slot->text && slot->text_len > max_len) {
        size_t cut = utf8_clamp_boundary(slot->text, slot->text_len, max_len);
        slot->text[cut] = '\0';
        slot->text_len = cut;
        if (slot->textinput_cursor > cut) {
            slot->textinput_cursor = cut;
        }
        gui_platform_mark_full_dirty(platform);
    }
    return 0;
}

int gui_textinput_set_cursor(gui_platform_t *platform, gui_widget_t input, size_t byte_pos)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, input.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_TEXTINPUT) {
        errno = EOPNOTSUPP;
        return -1;
    }

    const char *s = slot->text ? slot->text : "";
    slot->textinput_cursor = utf8_clamp_boundary(s, slot->text_len, byte_pos);
    gui_platform_mark_full_dirty(platform);
    return 0;
}

int gui_textinput_get_cursor(gui_platform_t *platform, gui_widget_t input, size_t *out_pos)
{
    if (!out_pos) {
        errno = EINVAL;
        return -1;
    }
    *out_pos = 0;

    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, input.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_TEXTINPUT) {
        errno = EOPNOTSUPP;
        return -1;
    }

    *out_pos = slot->textinput_cursor;
    return 0;
}

/* ── 滚动查询与设置 ───────────────────────────────────────────────── */

int gui_widget_get_scroll(gui_platform_t *platform, gui_widget_t widget,
                          int32_t *out_x, int32_t *out_y)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (platform->needs_layout) {
        gui_layout_update(platform);
    }
    if (out_x) *out_x = slot->scroll_x;
    if (out_y) *out_y = slot->scroll_y;
    return 0;
}

int gui_widget_set_scroll_pos(gui_platform_t *platform, gui_widget_t widget, int32_t x, int32_t y)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (slot->kind != GUI_WIDGET_CONTAINER && slot->kind != GUI_WIDGET_BUTTON) {
        errno = EOPNOTSUPP;
        return -1;
    }

    if (platform->needs_layout) {
        gui_layout_update(platform);
    }

    if (slot->scroll_h) {
        int32_t max_sx = slot->content_w > slot->geom_width
                             ? (slot->content_w - slot->geom_width)
                             : 0;
        if (x < 0) x = 0;
        if (x > max_sx) x = max_sx;
        slot->scroll_x = x;
    } else {
        slot->scroll_x = 0;
    }

    if (slot->scroll_v) {
        int32_t max_sy = slot->content_h > slot->geom_height
                             ? (slot->content_h - slot->geom_height)
                             : 0;
        if (y < 0) y = 0;
        if (y > max_sy) y = max_sy;
        slot->scroll_y = y;
    } else {
        slot->scroll_y = 0;
    }

    gui_platform_mark_layout_dirty(platform);
    return 0;
}

/* ── 内部交互编辑辅助（input_dispatch.c 调用） ────────────────────── */

bool gui_widget_scroll_by(gui_platform_t *platform, gui_widget_slot_t *slot,
                          int32_t dx, int32_t dy)
{
    if (!platform || !slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        return false;
    }
    if (platform->needs_layout) {
        gui_layout_update(platform);
    }

    int32_t old_x = slot->scroll_x;
    int32_t old_y = slot->scroll_y;

    if (slot->scroll_h && dx != 0) {
        int32_t max_sx = slot->content_w > slot->geom_width
                             ? (slot->content_w - slot->geom_width)
                             : 0;
        int32_t nx = slot->scroll_x + dx;
        if (nx < 0) nx = 0;
        if (nx > max_sx) nx = max_sx;
        slot->scroll_x = nx;
    }
    if (slot->scroll_v && dy != 0) {
        int32_t max_sy = slot->content_h > slot->geom_height
                             ? (slot->content_h - slot->geom_height)
                             : 0;
        int32_t ny = slot->scroll_y + dy;
        if (ny < 0) ny = 0;
        if (ny > max_sy) ny = max_sy;
        slot->scroll_y = ny;
    }

    if (slot->scroll_x != old_x || slot->scroll_y != old_y) {
        gui_platform_mark_layout_dirty(platform);
        return true;
    }
    return false;
}

bool gui_slider_handle_key(gui_platform_t *platform, gui_widget_slot_t *slot,
                           uint16_t physical_key)
{
    if (!platform || !slot || slot->kind != GUI_WIDGET_SLIDER) {
        return false;
    }
    int32_t delta = 0;
    if (physical_key == GUI_PS2_KEY_RIGHT || physical_key == GUI_PS2_KEY_UP) {
        delta = 1;
    } else if (physical_key == GUI_PS2_KEY_LEFT || physical_key == GUI_PS2_KEY_DOWN) {
        delta = -1;
    } else if (physical_key == GUI_PS2_KEY_HOME) {
        delta = slot->slider_min - slot->slider_value;
    } else if (physical_key == GUI_PS2_KEY_END) {
        delta = slot->slider_max - slot->slider_value;
    } else {
        return false;
    }

    int32_t nv = slot->slider_value + delta;
    if (nv < slot->slider_min) nv = slot->slider_min;
    if (nv > slot->slider_max) nv = slot->slider_max;
    if (nv != slot->slider_value) {
        slot->slider_value = nv;
        gui_platform_mark_full_dirty(platform);
        gui_widget_emit_event(platform, slot, GUI_EVENT_VALUE_CHANGED);
    }
    return true;
}

bool gui_slider_set_from_pointer(gui_platform_t *platform, gui_widget_slot_t *slot,
                                 int32_t pointer_x)
{
    if (!platform || !slot || slot->kind != GUI_WIDGET_SLIDER) {
        return false;
    }
    int32_t knob_r = 8;
    int32_t track_x = slot->geom_x + knob_r;
    int32_t track_w = slot->geom_width - 2 * knob_r;
    if (track_w <= 0) {
        track_x = slot->geom_x;
        track_w = slot->geom_width > 0 ? slot->geom_width : 1;
    }

    int32_t rel = pointer_x - track_x;
    if (rel < 0) rel = 0;
    if (rel > track_w) rel = track_w;

    int32_t range = slot->slider_max - slot->slider_min;
    int32_t nv = slot->slider_min + (int32_t)(((int64_t)rel * (int64_t)range + track_w / 2)
                                              / (int64_t)track_w);
    if (nv < slot->slider_min) nv = slot->slider_min;
    if (nv > slot->slider_max) nv = slot->slider_max;

    if (nv != slot->slider_value) {
        slot->slider_value = nv;
        gui_platform_mark_full_dirty(platform);
        gui_widget_emit_event(platform, slot, GUI_EVENT_VALUE_CHANGED);
        return true;
    }
    return false;
}

bool gui_textinput_handle_key(gui_platform_t *platform, gui_widget_slot_t *slot,
                              uint16_t physical_key, uint32_t codepoint)
{
    if (!platform || !slot || slot->kind != GUI_WIDGET_TEXTINPUT) {
        return false;
    }
    const char *cur_txt = slot->text ? slot->text : "";

    /* 方向键与 Home/End 移动光标 */
    if (physical_key == GUI_PS2_KEY_LEFT) {
        slot->textinput_cursor = utf8_prev_boundary(cur_txt, slot->textinput_cursor);
        gui_platform_mark_full_dirty(platform);
        return true;
    }
    if (physical_key == GUI_PS2_KEY_RIGHT) {
        slot->textinput_cursor = utf8_next_boundary(cur_txt, slot->text_len, slot->textinput_cursor);
        gui_platform_mark_full_dirty(platform);
        return true;
    }
    if (physical_key == GUI_PS2_KEY_HOME) {
        slot->textinput_cursor = 0;
        gui_platform_mark_full_dirty(platform);
        return true;
    }
    if (physical_key == GUI_PS2_KEY_END) {
        slot->textinput_cursor = slot->text_len;
        gui_platform_mark_full_dirty(platform);
        return true;
    }

    /* Enter：单行输入框拒绝插入换行，直接忽略（保持 text 不含 \n） */
    if (physical_key == GUI_PS2_KEY_ENTER) {
        return true;
    }

    /* Backspace：删除光标前一个 UTF-8 字符 */
    if (physical_key == GUI_PS2_KEY_BACKSPACE) {
        if (slot->textinput_cursor == 0 || !slot->text) {
            return true;
        }
        size_t prev = utf8_prev_boundary(slot->text, slot->textinput_cursor);
        size_t del = slot->textinput_cursor - prev;
        memmove(slot->text + prev, slot->text + slot->textinput_cursor,
                slot->text_len - slot->textinput_cursor + 1u);
        slot->text_len -= del;
        slot->textinput_cursor = prev;
        gui_platform_mark_full_dirty(platform);
        gui_widget_emit_event(platform, slot, GUI_EVENT_VALUE_CHANGED);
        return true;
    }

    /* Delete：删除光标后一个 UTF-8 字符 */
    if (physical_key == GUI_PS2_KEY_DELETE) {
        if (slot->textinput_cursor >= slot->text_len || !slot->text) {
            return true;
        }
        size_t next = utf8_next_boundary(slot->text, slot->text_len, slot->textinput_cursor);
        size_t del = next - slot->textinput_cursor;
        memmove(slot->text + slot->textinput_cursor, slot->text + next,
                slot->text_len - next + 1u);
        slot->text_len -= del;
        gui_platform_mark_full_dirty(platform);
        gui_widget_emit_event(platform, slot, GUI_EVENT_VALUE_CHANGED);
        return true;
    }

    /* 可打印字符（单行拒绝 \r / \n 与控制字符） */
    if (codepoint >= 0x20u && codepoint != 0x7Fu) {
        char enc[4];
        size_t clen = utf8_encode(codepoint, enc);
        if (clen == 0 || slot->text_len + clen > slot->textinput_max_len) {
            return true;
        }
        size_t new_len = slot->text_len + clen;
        char *nbuf = (char *)gui_platform_pool_alloc(platform, new_len + 1u);
        if (!nbuf) {
            return true;
        }
        if (slot->textinput_cursor > 0 && slot->text) {
            memcpy(nbuf, slot->text, slot->textinput_cursor);
        }
        memcpy(nbuf + slot->textinput_cursor, enc, clen);
        if (slot->text && slot->text_len > slot->textinput_cursor) {
            memcpy(nbuf + slot->textinput_cursor + clen,
                   slot->text + slot->textinput_cursor,
                   slot->text_len - slot->textinput_cursor);
        }
        nbuf[new_len] = '\0';
        if (slot->text) {
            gui_platform_pool_free(platform, slot->text);
        }
        slot->text = nbuf;
        slot->text_len = new_len;
        slot->textinput_cursor += clen;
        gui_platform_mark_full_dirty(platform);
        gui_widget_emit_event(platform, slot, GUI_EVENT_VALUE_CHANGED);
        return true;
    }

    return false;
}

/* ── 宿主测试私有接口 ─────────────────────────────────────────────── */

#ifdef OS01_HOST_TEST

void gui_widget_test_set_last_id(uint64_t last_id)
{
    g_widget_last_id = last_id;
}

uint64_t gui_widget_test_get_last_id(void)
{
    return g_widget_last_id;
}

int gui_widget_test_query_slot(gui_platform_t *platform, gui_widget_t widget, gui_widget_slot_t *out)
{
    if (!out) {
        errno = EINVAL;
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot) {
        return 0;
    }
    *out = *slot;
    return 0;
}

static void gui_widget_test_stale_handler(const gui_event_t *event, void *userdata)
{
    (void)event;
    (void)userdata;
}

int gui_widget_test_plant_slot(gui_platform_t *platform, gui_widget_t widget, uint32_t stale_flags,
                               const char *stale_text)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    if (slot->text) {
        gui_platform_pool_free(platform, slot->text);
        slot->text = NULL;
        slot->text_len = 0;
    }
    if (stale_text) {
        size_t len = strlen(stale_text);
        slot->text = (char *)gui_platform_pool_alloc(platform, len + 1u);
        if (!slot->text) {
            errno = ENOMEM;
            return -1;
        }
        memcpy(slot->text, stale_text, len + 1u);
        slot->text_len = len;
    }
    slot->handler = gui_widget_test_stale_handler;
    slot->userdata = (void *)&slot->handler;
    slot->flags = stale_flags;
    slot->geom_x = 11;
    slot->geom_y = 22;
    slot->geom_width = 33;
    slot->geom_height = 44;
    return 0;
}

int gui_widget_test_get_counters(gui_platform_t *platform, uint32_t *out_count, uint32_t *out_peak)
{
    if (!out_count || !out_peak) {
        errno = EINVAL;
        return -1;
    }
    *out_count = 0;
    *out_peak = 0;
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    *out_count = platform->registry->count;
    *out_peak = platform->registry->peak;
    return 0;
}

int gui_widget_test_backend_delete(gui_platform_t *platform, gui_widget_t widget)
{
    if (!platform || !platform->registry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = registry_find(platform->registry, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_registry_t *reg = platform->registry;
    int32_t idx = (int32_t)(slot - reg->slots);
    widget_mark_subtree(reg, idx);
    tree_unlink_child(reg, idx);
    reg->delete_depth++;
    widget_finalize_subtree(platform, idx);
    reg->delete_depth--;
    gui_platform_mark_layout_dirty(platform);
    return 0;
}

static gui_widget_registry_t *g_foreign_registry = NULL;
static gui_widget_slot_t *g_foreign_own_slot = NULL;

static void foreign_release(void)
{
    if (g_foreign_own_slot) {
        g_foreign_own_slot->state = GUI_WIDGET_SLOT_FREE;
        g_foreign_own_slot->id = 0;
        g_foreign_own_slot->foreign_display = false;
        g_foreign_own_slot = NULL;
    }
    if (g_foreign_registry) {
        free(g_foreign_registry);
        g_foreign_registry = NULL;
    }
}

int gui_widget_test_create_foreign(gui_platform_t *platform, int mode, gui_widget_t *out)
{
    if (!platform || !platform->registry || !out) {
        errno = EINVAL;
        return -1;
    }
    out->id = 0;
    foreign_release();

    if (g_widget_last_id == UINT64_MAX) {
        errno = EOVERFLOW;
        return -1;
    }
    uint64_t id = ++g_widget_last_id;

    if (mode == 0) {
        g_foreign_registry = (gui_widget_registry_t *)calloc(1, sizeof(gui_widget_registry_t));
        if (!g_foreign_registry) {
            errno = ENOMEM;
            return -1;
        }
        g_foreign_registry->slots[0].state = GUI_WIDGET_SLOT_LIVE;
        g_foreign_registry->slots[0].id = id;
        g_foreign_registry->slots[0].kind = GUI_WIDGET_BUTTON;
        out->id = id;
        return 0;
    }

    if (mode == 1) {
        int idx = registry_reserve(platform->registry);
        if (idx < 0) {
            return -1;
        }
        gui_widget_slot_t *slot = &platform->registry->slots[idx];
        slot->state = GUI_WIDGET_SLOT_LIVE;
        slot->id = id;
        slot->kind = GUI_WIDGET_BUTTON;
        slot->flags = GUI_WIDGET_FLAG_VISIBLE | GUI_WIDGET_FLAG_ENABLED;
        slot->foreign_display = true;
        g_foreign_own_slot = slot;
        out->id = id;
        return 0;
    }

    errno = EINVAL;
    return -1;
}

void gui_widget_test_free_foreign(gui_platform_t *platform)
{
    (void)platform;
    foreign_release();
}

void gui_widget_test_set_delete_cb(gui_widget_test_delete_cb_t cb)
{
    g_widget_test_delete_cb = cb;
}

#endif /* OS01_HOST_TEST */
