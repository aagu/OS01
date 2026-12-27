/*
 * layout.c — 原生布局引擎与几何/滚动设置器（GUI-4）
 *
 * 实现与 GUI-2b/GUI-3 一致的严格参数校验（无部分修改、CONTENT+FILL 尺寸循环
 * 拒绝）以及两遍式原生布局计算（自底向上测量 + 自顶向下排布）。
 */

#include <gui/gui_layout.h>
#include <gui/gui_widget.h>
#include <gui_font_private.h>
#include <gui_platform_private.h>
#include <gui_render_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#define GUI_SIZE_VALUE_MAX 0x1FFFFFFFu

static bool px_value_expressible(int32_t value)
{
    return value >= 0 && (uint32_t)value <= GUI_SIZE_VALUE_MAX;
}

static bool parent_is_content(gui_platform_t *platform, const gui_widget_slot_t *slot,
                              bool width_axis)
{
    if (!slot->parent_id) {
        return false;
    }
    gui_widget_slot_t *parent = gui_widget_slot_find(platform, slot->parent_id);
    if (!parent) {
        return false;
    }
    return width_axis ? (parent->size_mode_w == GUI_SIZE_MODE_CONTENT)
                      : (parent->size_mode_h == GUI_SIZE_MODE_CONTENT);
}

static bool has_filling_child(gui_platform_t *platform, const gui_widget_slot_t *slot,
                              bool width_axis)
{
    gui_widget_registry_t *reg = platform->registry;
    int32_t cidx = slot->first_child_idx;
    while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
        gui_widget_slot_t *child = &reg->slots[cidx];
        if (child->state == GUI_WIDGET_SLOT_LIVE) {
            if (width_axis ? (child->size_mode_w == GUI_SIZE_MODE_FILL)
                           : (child->size_mode_h == GUI_SIZE_MODE_FILL)) {
                return true;
            }
        }
        cidx = child->next_sibling_idx;
    }
    return false;
}

static bool would_create_size_cycle(gui_platform_t *platform, const gui_widget_slot_t *slot,
                                    gui_size_mode_t mode_w, gui_size_mode_t mode_h)
{
    if (mode_w == GUI_SIZE_MODE_FILL && parent_is_content(platform, slot, true)) {
        return true;
    }
    if (mode_h == GUI_SIZE_MODE_FILL && parent_is_content(platform, slot, false)) {
        return true;
    }
    if (mode_w == GUI_SIZE_MODE_CONTENT && has_filling_child(platform, slot, true)) {
        return true;
    }
    if (mode_h == GUI_SIZE_MODE_CONTENT && has_filling_child(platform, slot, false)) {
        return true;
    }
    return false;
}

/* ── 公共设置器 ───────────────────────────────────────────────────── */

int gui_widget_set_geometry(gui_platform_t *platform, gui_widget_t widget,
                            const gui_geometry_t *geometry)
{
    if (!platform || !platform->registry || !geometry) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)geometry->width.mode >= (unsigned int)GUI_SIZE_MODE_COUNT ||
        (unsigned int)geometry->height.mode >= (unsigned int)GUI_SIZE_MODE_COUNT) {
        errno = EINVAL;
        return -1;
    }
    if (geometry->width.mode == GUI_SIZE_MODE_PX &&
        !px_value_expressible(geometry->width.value)) {
        errno = EINVAL;
        return -1;
    }
    if (geometry->height.mode == GUI_SIZE_MODE_PX &&
        !px_value_expressible(geometry->height.value)) {
        errno = EINVAL;
        return -1;
    }
    if (would_create_size_cycle(platform, slot, geometry->width.mode, geometry->height.mode)) {
        errno = EINVAL;
        return -1;
    }

    slot->absolute_pos = true;
    slot->pos_x = geometry->x;
    slot->pos_y = geometry->y;
    slot->size_mode_w = geometry->width.mode;
    slot->size_mode_h = geometry->height.mode;
    slot->size_value_w = geometry->width.value;
    slot->size_value_h = geometry->height.value;

    gui_platform_mark_layout_dirty(platform);
    return 0;
}

int gui_widget_set_alignment(gui_platform_t *platform, gui_widget_t widget,
                             const gui_alignment_t *alignment)
{
    if (!platform || !platform->registry || !alignment) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)alignment->anchor >= (unsigned int)GUI_ALIGN_COUNT) {
        errno = EINVAL;
        return -1;
    }

    slot->absolute_pos = false;
    slot->anchor = alignment->anchor;
    slot->align_x = alignment->x_offset;
    slot->align_y = alignment->y_offset;

    gui_platform_mark_layout_dirty(platform);
    return 0;
}

int gui_widget_set_layout(gui_platform_t *platform, gui_widget_t widget, const gui_layout_t *layout)
{
    if (!platform || !platform->registry || !layout) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if (platform->registry->callback_depth > 0) {
        errno = EBUSY;
        return -1;
    }
    if ((unsigned int)layout->flow >= (unsigned int)GUI_FLOW_COUNT ||
        (unsigned int)layout->main_align >= (unsigned int)GUI_FLOW_ALIGN_COUNT ||
        (unsigned int)layout->cross_align >= (unsigned int)GUI_FLOW_ALIGN_COUNT) {
        errno = EINVAL;
        return -1;
    }
    if (layout->grow > 255u) {
        errno = EINVAL;
        return -1;
    }

    if (slot->kind == GUI_WIDGET_LABEL || slot->kind == GUI_WIDGET_SLIDER ||
        slot->kind == GUI_WIDGET_TEXTINPUT) {
        if (layout->flow != GUI_FLOW_NONE || layout->gap != 0 ||
            layout->pad_top != 0 || layout->pad_bottom != 0 ||
            layout->pad_left != 0 || layout->pad_right != 0) {
            errno = EOPNOTSUPP;
            return -1;
        }
        slot->grow = layout->grow;
        gui_platform_mark_layout_dirty(platform);
        return 0;
    }

    slot->flow = layout->flow;
    slot->main_align = layout->main_align;
    slot->cross_align = layout->cross_align;
    slot->grow = layout->grow;
    slot->gap = layout->gap;
    slot->pad_top = layout->pad_top;
    slot->pad_bottom = layout->pad_bottom;
    slot->pad_left = layout->pad_left;
    slot->pad_right = layout->pad_right;

    gui_platform_mark_layout_dirty(platform);
    return 0;
}

int gui_widget_set_scroll(gui_platform_t *platform, gui_widget_t widget, const gui_scroll_t *scroll)
{
    if (!platform || !platform->registry || !scroll) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)scroll->text_mode >= (unsigned int)GUI_TEXT_MODE_COUNT ||
        (unsigned int)scroll->text_align >= (unsigned int)GUI_TEXT_ALIGN_COUNT) {
        errno = EINVAL;
        return -1;
    }

    if (slot->kind == GUI_WIDGET_LABEL) {
        if (scroll->horizontal || scroll->vertical) {
            errno = EOPNOTSUPP;
            return -1;
        }
    } else if (slot->kind == GUI_WIDGET_SLIDER || slot->kind == GUI_WIDGET_TEXTINPUT) {
        if (scroll->horizontal || scroll->vertical ||
            scroll->text_mode != GUI_TEXT_MODE_WRAP ||
            scroll->text_align != GUI_TEXT_ALIGN_LEFT) {
            errno = EOPNOTSUPP;
            return -1;
        }
    } else {
        if (scroll->text_mode != GUI_TEXT_MODE_WRAP ||
            scroll->text_align != GUI_TEXT_ALIGN_LEFT) {
            errno = EOPNOTSUPP;
            return -1;
        }
    }

    slot->scroll_h = scroll->horizontal;
    slot->scroll_v = scroll->vertical;
    if (!slot->scroll_h) slot->scroll_x = 0;
    if (!slot->scroll_v) slot->scroll_y = 0;
    slot->text_mode = scroll->text_mode;
    slot->text_align = scroll->text_align;

    gui_platform_mark_layout_dirty(platform);
    return 0;
}

/* ── 两遍式原生布局引擎 ───────────────────────────────────────────── */

static void measure_slot(gui_platform_t *platform, int32_t idx, int32_t avail_w,
                         int32_t *out_w, int32_t *out_h)
{
    gui_widget_registry_t *reg = platform->registry;
    const gui_widget_slot_t *slot = &reg->slots[idx];

    if (slot->size_mode_w == GUI_SIZE_MODE_PX && slot->size_mode_h == GUI_SIZE_MODE_PX) {
        *out_w = slot->size_value_w;
        *out_h = slot->size_value_h;
        return;
    }

    int32_t cw = 0;
    int32_t ch = 0;

    if (slot->kind == GUI_WIDGET_LABEL) {
        int32_t max_w = 0;
        bool wrap = (slot->text_mode == GUI_TEXT_MODE_WRAP);
        if (slot->size_mode_w == GUI_SIZE_MODE_PX) {
            max_w = slot->size_value_w - slot->pad_left - slot->pad_right;
            if (max_w < 1) max_w = 1;
        } else if (slot->size_mode_w == GUI_SIZE_MODE_FILL && avail_w > 0) {
            max_w = avail_w - slot->pad_left - slot->pad_right;
            if (max_w < 1) max_w = 1;
        } else {
            wrap = false;
        }
        int32_t tw = 0, th = 0;
        gui_font_measure_text_scaled(slot->appearance.font, platform->scale_pct, platform->fallback_fonts[slot->appearance.font], slot->text ? slot->text : "",
                              max_w, wrap, &tw, &th);
        cw = tw + slot->pad_left + slot->pad_right;
        ch = th + slot->pad_top + slot->pad_bottom;
    } else if (slot->kind == GUI_WIDGET_SLIDER) {
        cw = 160;
        ch = 24;
    } else if (slot->kind == GUI_WIDGET_TEXTINPUT) {
        gui_font_metrics_t fm;
        gui_font_get_metrics(slot->appearance.font, &fm);
        int32_t lh = fm.line_height > 0 ? (int32_t)fm.line_height : 16;
        cw = 200;
        ch = lh + 12;
        if (ch < 32) ch = 32;
    } else if (slot->first_child_idx < 0) {
        if (slot->kind == GUI_WIDGET_BUTTON) {
            cw = (slot->icon != GUI_ICON_NONE) ? 36 : 80;
            ch = 36;
        } else {
            cw = slot->pad_left + slot->pad_right;
            ch = slot->pad_top + slot->pad_bottom;
        }
    } else {
        int32_t inner_avail_w = 0;
        if (slot->size_mode_w == GUI_SIZE_MODE_PX) {
            inner_avail_w = slot->size_value_w - slot->pad_left - slot->pad_right;
        } else if (slot->size_mode_w == GUI_SIZE_MODE_FILL && avail_w > 0) {
            inner_avail_w = avail_w - slot->pad_left - slot->pad_right;
        }
        if (inner_avail_w < 0) inner_avail_w = 0;

        int32_t sum_w = 0, sum_h = 0, max_w = 0, max_h = 0;
        int32_t vis_count = 0;
        int32_t cidx = slot->first_child_idx;
        while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
            const gui_widget_slot_t *child = &reg->slots[cidx];
            if (child->state == GUI_WIDGET_SLOT_LIVE &&
                (child->flags & GUI_WIDGET_FLAG_VISIBLE) != 0u) {
                int32_t mw = 0, mh = 0;
                measure_slot(platform, cidx, inner_avail_w, &mw, &mh);
                if (slot->flow == GUI_FLOW_ROW) {
                    sum_w += mw;
                    if (vis_count > 0) sum_w += slot->gap;
                    if (mh > max_h) max_h = mh;
                } else if (slot->flow == GUI_FLOW_COLUMN) {
                    if (mw > max_w) max_w = mw;
                    sum_h += mh;
                    if (vis_count > 0) sum_h += slot->gap;
                } else {
                    int32_t rx = (child->absolute_pos ? child->pos_x : 0) + mw;
                    int32_t ry = (child->absolute_pos ? child->pos_y : 0) + mh;
                    if (rx > max_w) max_w = rx;
                    if (ry > max_h) max_h = ry;
                }
                vis_count++;
            }
            cidx = child->next_sibling_idx;
        }
        if (slot->flow == GUI_FLOW_ROW) {
            cw = sum_w + slot->pad_left + slot->pad_right;
            ch = max_h + slot->pad_top + slot->pad_bottom;
        } else if (slot->flow == GUI_FLOW_COLUMN) {
            cw = max_w + slot->pad_left + slot->pad_right;
            ch = sum_h + slot->pad_top + slot->pad_bottom;
        } else {
            cw = max_w + slot->pad_left + slot->pad_right;
            ch = max_h + slot->pad_top + slot->pad_bottom;
        }
    }

    *out_w = (slot->size_mode_w == GUI_SIZE_MODE_PX) ? slot->size_value_w : cw;
    *out_h = (slot->size_mode_h == GUI_SIZE_MODE_PX) ? slot->size_value_h : ch;
}

static void place_by_anchor(gui_align_t anchor, int32_t cx, int32_t cy, int32_t cw, int32_t ch,
                            int32_t w, int32_t h, int32_t ox, int32_t oy,
                            int32_t *out_x, int32_t *out_y)
{
    int32_t x = cx;
    int32_t y = cy;

    switch (anchor) {
    case GUI_ALIGN_TOP_LEFT:
    case GUI_ALIGN_MID_LEFT:
    case GUI_ALIGN_BOTTOM_LEFT:
        x = cx;
        break;
    case GUI_ALIGN_TOP_MID:
    case GUI_ALIGN_MID:
    case GUI_ALIGN_BOTTOM_MID:
        x = cx + (cw - w) / 2;
        break;
    case GUI_ALIGN_TOP_RIGHT:
    case GUI_ALIGN_MID_RIGHT:
    case GUI_ALIGN_BOTTOM_RIGHT:
        x = cx + cw - w;
        break;
    default:
        break;
    }

    switch (anchor) {
    case GUI_ALIGN_TOP_LEFT:
    case GUI_ALIGN_TOP_MID:
    case GUI_ALIGN_TOP_RIGHT:
        y = cy;
        break;
    case GUI_ALIGN_MID_LEFT:
    case GUI_ALIGN_MID:
    case GUI_ALIGN_MID_RIGHT:
        y = cy + (ch - h) / 2;
        break;
    case GUI_ALIGN_BOTTOM_LEFT:
    case GUI_ALIGN_BOTTOM_MID:
    case GUI_ALIGN_BOTTOM_RIGHT:
        y = cy + ch - h;
        break;
    default:
        break;
    }

    *out_x = x + ox;
    *out_y = y + oy;
}

static void arrange_children(gui_platform_t *platform, int32_t parent_idx);

static void layout_subtree(gui_platform_t *platform, int32_t idx,
                           int32_t x, int32_t y, int32_t w, int32_t h)
{
    gui_widget_slot_t *slot = &platform->registry->slots[idx];
    slot->geom_x = x;
    slot->geom_y = y;
    slot->geom_width = w < 0 ? 0 : w;
    slot->geom_height = h < 0 ? 0 : h;
    arrange_children(platform, idx);
}

static void arrange_children(gui_platform_t *platform, int32_t parent_idx)
{
    gui_widget_registry_t *reg = platform->registry;
    gui_widget_slot_t *parent = &reg->slots[parent_idx];

    int32_t pad_l = parent->pad_left;
    int32_t pad_r = parent->pad_right;
    int32_t pad_t = parent->pad_top;
    int32_t pad_b = parent->pad_bottom;

    int32_t cw = parent->geom_width - pad_l - pad_r;
    int32_t ch = parent->geom_height - pad_t - pad_b;
    if (cw < 0) cw = 0;
    if (ch < 0) ch = 0;

    int32_t origin_x = parent->geom_x + pad_l;
    int32_t origin_y = parent->geom_y + pad_t;

    if (parent->first_child_idx < 0) {
        parent->content_w = parent->geom_width;
        parent->content_h = parent->geom_height;
        parent->scroll_x = 0;
        parent->scroll_y = 0;
        return;
    }

    if (parent->flow == GUI_FLOW_ROW || parent->flow == GUI_FLOW_COLUMN) {
        bool is_row = (parent->flow == GUI_FLOW_ROW);
        int32_t main_avail = is_row ? cw : ch;
        int32_t cross_avail = is_row ? ch : cw;

        /* 收集可见子项的测量尺寸与 grow 权重 */
        int32_t vis_count = 0;
        int32_t fixed_main = 0;
        uint32_t total_grow = 0;

        int32_t cidx = parent->first_child_idx;
        while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
            gui_widget_slot_t *child = &reg->slots[cidx];
            if (child->state == GUI_WIDGET_SLOT_LIVE &&
                (child->flags & GUI_WIDGET_FLAG_VISIBLE) != 0u) {
                vis_count++;
                if (child->grow > 0u) {
                    total_grow += child->grow;
                } else {
                    int32_t mw = 0, mh = 0;
                    measure_slot(platform, cidx, cw, &mw, &mh);
                    if (is_row) {
                        int32_t w = (child->size_mode_w == GUI_SIZE_MODE_FILL) ? cw : mw;
                        fixed_main += w;
                    } else {
                        int32_t h = (child->size_mode_h == GUI_SIZE_MODE_FILL) ? ch : mh;
                        fixed_main += h;
                    }
                }
            }
            cidx = child->next_sibling_idx;
        }

        int32_t total_gap = (vis_count > 1) ? parent->gap * (vis_count - 1) : 0;
        int32_t remain_main = main_avail - fixed_main - total_gap;
        if (remain_main < 0) remain_main = 0;

        /* 先计算总主轴跨度以支持 CENTER / END 对齐 */
        int32_t total_main_used = fixed_main + total_gap + (total_grow > 0u ? remain_main : 0);
        int32_t start_main = 0;
        if (total_main_used < main_avail) {
            if (parent->main_align == GUI_FLOW_ALIGN_CENTER) {
                start_main = (main_avail - total_main_used) / 2;
            } else if (parent->main_align == GUI_FLOW_ALIGN_END) {
                start_main = main_avail - total_main_used;
            }
        }

        int32_t cur_main = start_main;
        int32_t grow_used = 0;
        uint32_t grow_seen = 0;
        int32_t max_cross_used = 0;

        /* 先计算内容总尺寸并夹紧 scroll_x / scroll_y */
        int32_t content_main = total_main_used + (is_row ? (pad_l + pad_r) : (pad_t + pad_b));
        if (is_row) {
            parent->content_w = content_main > parent->geom_width ? content_main : parent->geom_width;
        } else {
            parent->content_h = content_main > parent->geom_height ? content_main : parent->geom_height;
        }

        /* 夹紧滚动偏移 */
        int32_t max_sx = parent->scroll_h && parent->content_w > parent->geom_width
                             ? (parent->content_w - parent->geom_width)
                             : 0;
        int32_t max_sy = parent->scroll_v && parent->content_h > parent->geom_height
                             ? (parent->content_h - parent->geom_height)
                             : 0;
        if (parent->scroll_x < 0) parent->scroll_x = 0;
        if (parent->scroll_x > max_sx) parent->scroll_x = max_sx;
        if (parent->scroll_y < 0) parent->scroll_y = 0;
        if (parent->scroll_y > max_sy) parent->scroll_y = max_sy;

        cidx = parent->first_child_idx;
        while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
            gui_widget_slot_t *child = &reg->slots[cidx];
            if (child->state == GUI_WIDGET_SLOT_LIVE &&
                (child->flags & GUI_WIDGET_FLAG_VISIBLE) != 0u) {
                int32_t mw = 0, mh = 0;
                measure_slot(platform, cidx, cw, &mw, &mh);

                int32_t w = 0, h = 0;
                if (is_row) {
                    if (child->grow > 0u && total_grow > 0u) {
                        grow_seen += child->grow;
                        int32_t next_used = (int32_t)(((int64_t)remain_main * (int64_t)grow_seen)
                                                      / (int64_t)total_grow);
                        w = next_used - grow_used;
                        grow_used = next_used;
                    } else if (child->size_mode_w == GUI_SIZE_MODE_FILL) {
                        w = cw;
                    } else {
                        w = mw;
                    }
                    if (child->size_mode_h == GUI_SIZE_MODE_FILL) {
                        h = ch;
                    } else if (child->size_mode_h == GUI_SIZE_MODE_PX) {
                        h = child->size_value_h;
                    } else if (child->kind == GUI_WIDGET_LABEL &&
                               child->text_mode == GUI_TEXT_MODE_WRAP) {
                        int32_t tw = 0, th = 0;
                        gui_font_measure_text_scaled(child->appearance.font, platform->scale_pct, platform->fallback_fonts[child->appearance.font],
                                              child->text ? child->text : "", w, true, &tw, &th);
                        h = th + child->pad_top + child->pad_bottom;
                    } else {
                        h = mh;
                    }

                    int32_t cy = 0;
                    if (parent->cross_align == GUI_FLOW_ALIGN_CENTER) {
                        cy = (cross_avail - h) / 2;
                    } else if (parent->cross_align == GUI_FLOW_ALIGN_END) {
                        cy = cross_avail - h;
                    }
                    layout_subtree(platform, cidx,
                                   origin_x + cur_main - parent->scroll_x,
                                   origin_y + cy - parent->scroll_y, w, h);
                    cur_main += w + parent->gap;
                    if (h > max_cross_used) max_cross_used = h;
                } else {
                    if (child->size_mode_w == GUI_SIZE_MODE_FILL) {
                        w = cw;
                    } else if (child->size_mode_w == GUI_SIZE_MODE_PX) {
                        w = child->size_value_w;
                    } else {
                        w = mw;
                    }
                    if (child->grow > 0u && total_grow > 0u) {
                        grow_seen += child->grow;
                        int32_t next_used = (int32_t)(((int64_t)remain_main * (int64_t)grow_seen)
                                                      / (int64_t)total_grow);
                        h = next_used - grow_used;
                        grow_used = next_used;
                    } else if (child->size_mode_h == GUI_SIZE_MODE_FILL) {
                        h = ch;
                    } else if (child->size_mode_h == GUI_SIZE_MODE_PX) {
                        h = child->size_value_h;
                    } else if (child->kind == GUI_WIDGET_LABEL &&
                               child->text_mode == GUI_TEXT_MODE_WRAP) {
                        int32_t tw = 0, th = 0;
                        gui_font_measure_text_scaled(child->appearance.font, platform->scale_pct, platform->fallback_fonts[child->appearance.font],
                                              child->text ? child->text : "", w, true, &tw, &th);
                        h = th + child->pad_top + child->pad_bottom;
                    } else {
                        h = mh;
                    }

                    int32_t cx = 0;
                    if (parent->cross_align == GUI_FLOW_ALIGN_CENTER) {
                        cx = (cross_avail - w) / 2;
                    } else if (parent->cross_align == GUI_FLOW_ALIGN_END) {
                        cx = cross_avail - w;
                    }
                    layout_subtree(platform, cidx,
                                   origin_x + cx - parent->scroll_x,
                                   origin_y + cur_main - parent->scroll_y, w, h);
                    cur_main += h + parent->gap;
                    if (w > max_cross_used) max_cross_used = w;
                }
            }
            cidx = child->next_sibling_idx;
        }

        if (is_row) {
            int32_t ch_tot = max_cross_used + pad_t + pad_b;
            parent->content_h = ch_tot > parent->geom_height ? ch_tot : parent->geom_height;
        } else {
            int32_t cw_tot = max_cross_used + pad_l + pad_r;
            parent->content_w = cw_tot > parent->geom_width ? cw_tot : parent->geom_width;
        }
        return;
    }

    /* GUI_FLOW_NONE：子项按绝对坐标或锚点自由定位 */
    int32_t max_right = 0;
    int32_t max_bottom = 0;

    /* 第一遍统计内容边界以支持滚动条夹紧 */
    int32_t cidx = parent->first_child_idx;
    while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
        gui_widget_slot_t *child = &reg->slots[cidx];
        if (child->state == GUI_WIDGET_SLOT_LIVE &&
            (child->flags & GUI_WIDGET_FLAG_VISIBLE) != 0u) {
            int32_t mw = 0, mh = 0;
            measure_slot(platform, cidx, cw, &mw, &mh);
            int32_t w = (child->size_mode_w == GUI_SIZE_MODE_FILL) ? cw : mw;
            int32_t h = (child->size_mode_h == GUI_SIZE_MODE_FILL) ? ch : mh;
            int32_t lx = 0, ly = 0;
            if (child->absolute_pos) {
                lx = child->pos_x;
                ly = child->pos_y;
            } else {
                place_by_anchor(child->anchor, 0, 0, cw, ch, w, h,
                                child->align_x, child->align_y, &lx, &ly);
            }
            if (lx + w > max_right) max_right = lx + w;
            if (ly + h > max_bottom) max_bottom = ly + h;
        }
        cidx = child->next_sibling_idx;
    }

    parent->content_w = (max_right + pad_l + pad_r > parent->geom_width)
                            ? (max_right + pad_l + pad_r)
                            : parent->geom_width;
    parent->content_h = (max_bottom + pad_t + pad_b > parent->geom_height)
                            ? (max_bottom + pad_t + pad_b)
                            : parent->geom_height;

    int32_t max_sx = parent->scroll_h && parent->content_w > parent->geom_width
                         ? (parent->content_w - parent->geom_width)
                         : 0;
    int32_t max_sy = parent->scroll_v && parent->content_h > parent->geom_height
                         ? (parent->content_h - parent->geom_height)
                         : 0;
    if (parent->scroll_x < 0) parent->scroll_x = 0;
    if (parent->scroll_x > max_sx) parent->scroll_x = max_sx;
    if (parent->scroll_y < 0) parent->scroll_y = 0;
    if (parent->scroll_y > max_sy) parent->scroll_y = max_sy;

    cidx = parent->first_child_idx;
    while (cidx >= 0 && cidx < GUI_WIDGET_REGISTRY_CAPACITY) {
        gui_widget_slot_t *child = &reg->slots[cidx];
        if (child->state == GUI_WIDGET_SLOT_LIVE &&
            (child->flags & GUI_WIDGET_FLAG_VISIBLE) != 0u) {
            int32_t mw = 0, mh = 0;
            measure_slot(platform, cidx, cw, &mw, &mh);
            int32_t w = (child->size_mode_w == GUI_SIZE_MODE_FILL) ? cw : mw;
            int32_t h = (child->size_mode_h == GUI_SIZE_MODE_FILL) ? ch : mh;
            int32_t sx = 0, sy = 0;
            if (child->absolute_pos) {
                sx = origin_x + child->pos_x - parent->scroll_x;
                sy = origin_y + child->pos_y - parent->scroll_y;
            } else {
                place_by_anchor(child->anchor, origin_x - parent->scroll_x,
                                origin_y - parent->scroll_y, cw, ch, w, h,
                                child->align_x, child->align_y, &sx, &sy);
            }
            layout_subtree(platform, cidx, sx, sy, w, h);
        }
        cidx = child->next_sibling_idx;
    }
}

void gui_layout_update(gui_platform_t *platform)
{
    if (!platform || !platform->registry) {
        return;
    }
    gui_widget_registry_t *reg = platform->registry;
    int32_t vw = (int32_t)platform->width;
    int32_t vh = (int32_t)platform->height;

    int32_t ridx = reg->root_first_idx;
    while (ridx >= 0 && ridx < GUI_WIDGET_REGISTRY_CAPACITY) {
        gui_widget_slot_t *root = &reg->slots[ridx];
        if (root->state == GUI_WIDGET_SLOT_LIVE &&
            (root->flags & GUI_WIDGET_FLAG_VISIBLE) != 0u) {
            int32_t mw = 0, mh = 0;
            measure_slot(platform, ridx, vw, &mw, &mh);
            int32_t w = (root->size_mode_w == GUI_SIZE_MODE_FILL) ? vw : mw;
            int32_t h = (root->size_mode_h == GUI_SIZE_MODE_FILL) ? vh : mh;
            int32_t rx = 0, ry = 0;
            if (root->absolute_pos) {
                rx = root->pos_x;
                ry = root->pos_y;
            } else {
                place_by_anchor(root->anchor, 0, 0, vw, vh, w, h,
                                root->align_x, root->align_y, &rx, &ry);
            }
            layout_subtree(platform, ridx, rx, ry, w, h);
        }
        ridx = root->next_sibling_idx;
    }

    platform->needs_layout = false;
}
