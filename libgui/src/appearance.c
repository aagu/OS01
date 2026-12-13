/*
 * appearance.c — 原生外观设置与默认值（GUI-4）
 *
 * 保持与 GUI-2b/GUI-3 一致的严格校验（无部分修改）与 Material 3 令牌约束，
 * 并正式支持 GUI_WIDGET_SLIDER 与 GUI_WIDGET_TEXTINPUT。
 */

#include <gui/gui_layout.h>
#include <gui/gui_theme.h>
#include <gui/gui_widget.h>
#include <gui_platform_private.h>
#include <gui_render_private.h>
#include <gui_widget_private.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

static bool variant_allowed(gui_widget_kind_t kind, gui_variant_t variant, bool is_root)
{
    switch (kind) {
    case GUI_WIDGET_LABEL:
        return variant == GUI_VARIANT_PLAIN;
    case GUI_WIDGET_CONTAINER:
        if (variant == GUI_VARIANT_ROOT) {
            return is_root;
        }
        return variant == GUI_VARIANT_PANEL || variant == GUI_VARIANT_CARD ||
               variant == GUI_VARIANT_PLAIN;
    case GUI_WIDGET_BUTTON:
        return variant == GUI_VARIANT_ACTION || variant == GUI_VARIANT_CARD ||
               variant == GUI_VARIANT_PLAIN;
    case GUI_WIDGET_SLIDER:
        return variant == GUI_VARIANT_ACTION || variant == GUI_VARIANT_PLAIN;
    case GUI_WIDGET_TEXTINPUT:
        return variant == GUI_VARIANT_PANEL || variant == GUI_VARIANT_PLAIN;
    default:
        return false;
    }
}

int gui_widget_set_appearance(gui_platform_t *platform, gui_widget_t widget,
                              const gui_appearance_t *appearance)
{
    if (!platform || !platform->registry || !appearance) {
        errno = EINVAL;
        return -1;
    }
    gui_widget_slot_t *slot = gui_widget_slot_find(platform, widget.id);
    if (!slot || slot->state != GUI_WIDGET_SLOT_LIVE) {
        errno = EINVAL;
        return -1;
    }

    if ((unsigned int)appearance->bg_role >= (unsigned int)GUI_COLOR_COUNT ||
        (unsigned int)appearance->text_role >= (unsigned int)GUI_COLOR_COUNT ||
        (unsigned int)appearance->border_role >= (unsigned int)GUI_COLOR_COUNT) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned int)appearance->variant >= (unsigned int)GUI_VARIANT_COUNT) {
        errno = EINVAL;
        return -1;
    }
    if (gui_theme_font_size(appearance->font) < 0 ||
        gui_theme_radius(appearance->radius) < 0 ||
        gui_theme_elevation_shadow_width(appearance->elevation) < 0) {
        errno = EINVAL;
        return -1;
    }

    bool is_root = (slot->parent_id == 0);
    if (!variant_allowed(slot->kind, appearance->variant, is_root)) {
        errno = EINVAL;
        return -1;
    }

    if (appearance->variant == GUI_VARIANT_ROOT) {
        if (appearance->filled || appearance->bordered || appearance->rounded ||
            appearance->elevation != GUI_THEME_ELEVATION_0) {
            errno = EINVAL;
            return -1;
        }
    }

    bool font_changed = (slot->appearance.font != appearance->font);
    slot->appearance = *appearance;
    if (appearance->variant == GUI_VARIANT_ROOT) {
        slot->pad_top = 0;
        slot->pad_bottom = 0;
        slot->pad_left = 0;
        slot->pad_right = 0;
    }

    if (font_changed) {
        gui_platform_mark_layout_dirty(platform);
    } else {
        gui_platform_mark_full_dirty(platform);
    }
    return 0;
}

void gui_widget_appearance_init(gui_widget_kind_t kind, bool is_root, gui_appearance_t *out)
{
    if (!out) {
        return;
    }

    *out = (gui_appearance_t)GUI_APPEARANCE_DEFAULT;

    switch (kind) {
    case GUI_WIDGET_LABEL:
        out->variant = GUI_VARIANT_PLAIN;
        out->filled = false;
        break;
    case GUI_WIDGET_BUTTON:
        out->variant = GUI_VARIANT_ACTION;
        out->bg_role = GUI_COLOR_PRIMARY;
        out->text_role = GUI_COLOR_ON_PRIMARY;
        out->border_role = GUI_COLOR_OUTLINE;
        out->font = GUI_THEME_FONT_TITLE;
        out->radius = GUI_THEME_RADIUS_MD;
        out->elevation = GUI_THEME_ELEVATION_0;
        out->filled = true;
        out->rounded = true;
        out->bordered = false;
        break;
    case GUI_WIDGET_SLIDER:
        out->variant = GUI_VARIANT_ACTION;
        out->bg_role = GUI_COLOR_PRIMARY;
        out->text_role = GUI_COLOR_ON_SURFACE;
        out->border_role = GUI_COLOR_OUTLINE;
        out->font = GUI_THEME_FONT_BODY;
        out->radius = GUI_THEME_RADIUS_SM;
        out->elevation = GUI_THEME_ELEVATION_0;
        out->filled = true;
        out->rounded = true;
        out->bordered = false;
        break;
    case GUI_WIDGET_TEXTINPUT:
        out->variant = GUI_VARIANT_PANEL;
        out->bg_role = GUI_COLOR_SURFACE;
        out->text_role = GUI_COLOR_ON_SURFACE;
        out->border_role = GUI_COLOR_OUTLINE;
        out->font = GUI_THEME_FONT_BODY;
        out->radius = GUI_THEME_RADIUS_SM;
        out->elevation = GUI_THEME_ELEVATION_0;
        out->filled = true;
        out->rounded = true;
        out->bordered = true;
        break;
    case GUI_WIDGET_CONTAINER:
    default:
        if (is_root) {
            out->variant = GUI_VARIANT_ROOT;
            out->filled = false;
            out->rounded = false;
            out->bordered = false;
            out->elevation = GUI_THEME_ELEVATION_0;
        }
        break;
    }
}
