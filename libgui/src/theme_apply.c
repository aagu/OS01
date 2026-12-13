/*
 * theme_apply.c — 原生 Material 3 主题样式解析器（GUI-4）
 *
 * 将 gui_theme.h 的只读令牌表与控件的外观描述、交互状态（normal / hovered /
 * pressed / focused / disabled）合成确定性的光栅化参数。
 */

#include <gui/gui_layout.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui_theme_private.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

uint32_t gui_theme_color_role_rgb(gui_color_role_t role)
{
    const gui_theme_colors_t *c = gui_theme_colors();

    switch (role) {
    case GUI_COLOR_PRIMARY:                   return c->primary;
    case GUI_COLOR_ON_PRIMARY:                return c->on_primary;
    case GUI_COLOR_PRIMARY_CONTAINER:         return c->primary_container;
    case GUI_COLOR_ON_PRIMARY_CONTAINER:      return c->on_primary_container;
    case GUI_COLOR_SECONDARY:                 return c->secondary;
    case GUI_COLOR_ON_SECONDARY:              return c->on_secondary;
    case GUI_COLOR_SECONDARY_CONTAINER:       return c->secondary_container;
    case GUI_COLOR_ON_SECONDARY_CONTAINER:    return c->on_secondary_container;
    case GUI_COLOR_TERTIARY:                  return c->tertiary;
    case GUI_COLOR_ON_TERTIARY:               return c->on_tertiary;
    case GUI_COLOR_TERTIARY_CONTAINER:        return c->tertiary_container;
    case GUI_COLOR_ON_TERTIARY_CONTAINER:     return c->on_tertiary_container;
    case GUI_COLOR_ERROR:                     return c->error;
    case GUI_COLOR_ON_ERROR:                  return c->on_error;
    case GUI_COLOR_ERROR_CONTAINER:           return c->error_container;
    case GUI_COLOR_ON_ERROR_CONTAINER:        return c->on_error_container;
    case GUI_COLOR_SUCCESS:                   return c->success;
    case GUI_COLOR_ON_SUCCESS:                return c->on_success;
    case GUI_COLOR_SUCCESS_CONTAINER:         return c->success_container;
    case GUI_COLOR_ON_SUCCESS_CONTAINER:      return c->on_success_container;
    case GUI_COLOR_SURFACE:                   return c->surface;
    case GUI_COLOR_SURFACE_DIM:               return c->surface_dim;
    case GUI_COLOR_ON_SURFACE:                return c->on_surface;
    case GUI_COLOR_SURFACE_VARIANT:           return c->surface_variant;
    case GUI_COLOR_ON_SURFACE_VARIANT:        return c->on_surface_variant;
    case GUI_COLOR_SURFACE_CONTAINER_LOW:     return c->surface_container_low;
    case GUI_COLOR_SURFACE_CONTAINER:         return c->surface_container;
    case GUI_COLOR_SURFACE_CONTAINER_HIGH:    return c->surface_container_high;
    case GUI_COLOR_SURFACE_CONTAINER_HIGHEST: return c->surface_container_highest;
    case GUI_COLOR_OUTLINE:                   return c->outline;
    case GUI_COLOR_OUTLINE_VARIANT:           return c->outline_variant;
    case GUI_COLOR_INVERSE_SURFACE:           return c->inverse_surface;
    case GUI_COLOR_INVERSE_ON_SURFACE:        return c->inverse_on_surface;
    case GUI_COLOR_SCRIM:                     return c->scrim;
    case GUI_COLOR_SHADOW:                    return c->shadow;
    case GUI_COLOR_COUNT:
    default:
        return c->surface;
    }
}

static uint32_t mix_rgb(uint32_t base, uint32_t overlay, uint8_t alpha)
{
    uint32_t inv = 255u - (uint32_t)alpha;
    uint32_t br = (base >> 16) & 0xFFu;
    uint32_t bg = (base >> 8) & 0xFFu;
    uint32_t bb = base & 0xFFu;
    uint32_t or_ = (overlay >> 16) & 0xFFu;
    uint32_t og = (overlay >> 8) & 0xFFu;
    uint32_t ob = overlay & 0xFFu;

    uint32_t r = (or_ * alpha + br * inv + 127u) / 255u;
    uint32_t g = (og * alpha + bg * inv + 127u) / 255u;
    uint32_t b = (ob * alpha + bb * inv + 127u) / 255u;
    return (r << 16) | (g << 8) | b;
}

void gui_theme_resolve_style(gui_widget_kind_t kind, const gui_appearance_t *ap,
                             bool enabled, bool focused, bool hovered, bool pressed,
                             gui_resolved_style_t *out)
{
    const gui_theme_colors_t *c = gui_theme_colors();
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!ap) {
        return;
    }

    out->bg_rgb = gui_theme_color_role_rgb(ap->bg_role);
    out->bg_opa = ap->filled ? 255u : 0u;

    out->text_rgb = gui_theme_color_role_rgb(ap->text_role);
    out->text_opa = 255u;

    out->border_rgb = gui_theme_color_role_rgb(ap->border_role);
    out->border_w = ap->bordered ? 1 : 0;
    out->border_opa = ap->bordered ? 255u : 0u;

    out->radius = ap->rounded ? gui_theme_radius(ap->radius) : 0;
    if (out->radius < 0) {
        out->radius = 0;
    }

    out->shadow_rgb = c->shadow;
    out->shadow_w = gui_theme_elevation_shadow_width(ap->elevation);
    out->shadow_offset_y = gui_theme_elevation_shadow_offset_y(ap->elevation);
    int opa = gui_theme_elevation_shadow_opa(ap->elevation);
    if (out->shadow_w < 0) out->shadow_w = 0;
    if (out->shadow_offset_y < 0) out->shadow_offset_y = 0;
    out->shadow_opa = (opa > 0 && opa <= 255) ? (uint8_t)opa : 0u;

    out->font = ap->font;

    /* 聚焦态：primary 底色改用 primary_container/on_primary_container，防止 2px primary
     * 焦点环与填充同色被吞没（保持 GUI-3 像素合同）。 */
    if (focused && enabled) {
        if (ap->filled && ap->bg_role == GUI_COLOR_PRIMARY) {
            out->bg_rgb = c->primary_container;
            out->text_rgb = c->on_primary_container;
        }
        out->focus_ring_rgb = c->primary;
        out->focus_ring_w = 2;
        out->focus_ring_opa = 255u;
    }

    /* 交互状态色（与 OS01 Material 主题契约一致）。 */
    if (enabled && kind == GUI_WIDGET_BUTTON && out->bg_opa > 0) {
        if (pressed) {
            out->bg_rgb = c->primary_container;
            out->text_rgb = c->on_primary_container;
        } else if (hovered) {
            out->bg_rgb = c->secondary;
            out->text_rgb = c->on_secondary;
        }
    } else if (enabled && (kind == GUI_WIDGET_SLIDER || kind == GUI_WIDGET_TEXTINPUT)) {
        if (pressed && out->bg_opa > 0) {
            out->bg_rgb = mix_rgb(out->bg_rgb, c->on_surface, 31u);
        } else if (hovered && out->bg_opa > 0) {
            out->bg_rgb = mix_rgb(out->bg_rgb, c->on_surface, 20u);
        }
    }

    /* 禁用态：表面退回 surface_variant，不显示焦点环。 */
    if (!enabled) {
        out->focus_ring_w = 0;
        out->focus_ring_opa = 0;
        out->text_opa = 97u;
        if (out->bg_opa > 0) {
            out->bg_rgb = c->surface_variant;
            out->bg_opa = 255u;
        }
        if (out->border_opa > 0) {
            out->border_opa = 97u;
        }
    }
}
