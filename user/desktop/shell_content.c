#include "shell_content.h"

#include "shell_widget.h"

#include <stdio.h>
#include <string.h>

static bool content_focus_register(gui_input_t *input, gui_widget_t widget)
{
    return widget.id != 0 &&
           gui_focus_register(input, widget, GUI_FOCUS_STRONG) == 0;
}

static bool build_root(gui_platform_t *platform, gui_widget_t *out_root)
{
    int32_t w = (int32_t)gui_platform_get_width(platform);
    int32_t h = (int32_t)gui_platform_get_height(platform);
    gui_widget_t root = shell_widget_make(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER);
    if (root.id == 0) {
        return false;
    }
    gui_appearance_t ap = shell_widget_make_appearance(
        GUI_VARIANT_PLAIN, GUI_COLOR_SURFACE, GUI_COLOR_ON_SURFACE,
        GUI_THEME_FONT_BODY, GUI_THEME_RADIUS_MD, GUI_THEME_ELEVATION_0,
        true, false, false);
    if (!shell_widget_apply_appearance(platform, root, &ap) ||
        !shell_widget_set_layout_none(platform, root, 0, 0, 0, 0) ||
        !shell_widget_set_scroll_none(platform, root) ||
        !shell_widget_set_geometry(platform, root, 0, 0, w, h)) {
        return false;
    }
    *out_root = root;
    return true;
}

static bool build_drawer_content(gui_platform_t *platform, gui_input_t *input,
                                 desktop_shell_t *shell, gui_widget_t root)
{
    int32_t w = (int32_t)gui_platform_get_width(platform);
    int32_t h = (int32_t)gui_platform_get_height(platform);
    char buf[32];

    gui_widget_t title = shell_widget_make_label(platform, root, "Apps",
                                                 GUI_THEME_FONT_HEADLINE,
                                                 GUI_COLOR_ON_SURFACE);
    if (title.id == 0 || !shell_widget_set_position(platform, title, 16, 12)) {
        return false;
    }
    gui_widget_t count = shell_widget_make_label(platform, root, "",
                                                 GUI_THEME_FONT_LABEL,
                                                 GUI_COLOR_ON_SURFACE_VARIANT);
    if (count.id == 0) {
        return false;
    }
    snprintf(buf, sizeof(buf), "%u apps", desktop_app_count());
    if (gui_widget_set_text(platform, count, buf) != 0 ||
        !shell_widget_set_alignment(platform, count, GUI_ALIGN_TOP_RIGHT, -16, 16)) {
        return false;
    }

    gui_widget_t panel = shell_widget_make(platform, root, GUI_WIDGET_CONTAINER);
    if (panel.id == 0) {
        return false;
    }
    gui_appearance_t ap = shell_widget_card_appearance(GUI_THEME_ELEVATION_3,
                                                       GUI_COLOR_SURFACE_CONTAINER_HIGH);
    if (!shell_widget_apply_appearance(platform, panel, &ap) ||
        !shell_widget_set_layout_none(platform, panel,
                                      (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                      (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                      (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                      (int32_t)gui_theme_space(GUI_THEME_SPACE_MD)) ||
        !shell_widget_set_scroll_none(platform, panel) ||
        !shell_widget_set_geometry(platform, panel, 16, 48, w - 32, h - 64)) {
        return false;
    }

    gui_widget_t list = shell_widget_make(platform, panel, GUI_WIDGET_CONTAINER);
    if (list.id == 0) {
        return false;
    }
    ap = shell_widget_make_appearance(GUI_VARIANT_PLAIN, GUI_COLOR_SURFACE,
                                      GUI_COLOR_ON_SURFACE, GUI_THEME_FONT_BODY,
                                      GUI_THEME_RADIUS_MD, GUI_THEME_ELEVATION_0,
                                      false, false, false);
    if (!shell_widget_apply_appearance(platform, list, &ap) ||
        !shell_widget_set_layout_column(platform, list,
                                        (int32_t)gui_theme_space(GUI_THEME_SPACE_SM),
                                        0, 0, 0, 0) ||
        !shell_widget_set_scroll_both(platform, list) ||
        !shell_widget_set_geometry(platform, list, 0, 0,
                                   w - 32 - 2 * (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                   h - 64 - 2 * (int32_t)gui_theme_space(GUI_THEME_SPACE_MD))) {
        return false;
    }

    for (uint32_t i = 0; i < desktop_app_count(); i++) {
        desktop_app_id_t id = (desktop_app_id_t)i;
        const desktop_app_info_t *info = desktop_app_info(id);
        if (!info) {
            return false;
        }
        gui_widget_t row = shell_widget_make(platform, list, GUI_WIDGET_BUTTON);
        if (row.id == 0) {
            return false;
        }
        ap = shell_widget_card_appearance(GUI_THEME_ELEVATION_1,
                                          GUI_COLOR_SURFACE_CONTAINER_LOW);
        if (!shell_widget_apply_appearance(platform, row, &ap) ||
            !shell_widget_set_layout_none(platform, row,
                                          (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                          (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                          (int32_t)gui_theme_space(GUI_THEME_SPACE_MD),
                                          (int32_t)gui_theme_space(GUI_THEME_SPACE_MD)) ||
            !shell_widget_set_scroll_none(platform, row) ||
            !shell_widget_set_geometry(platform, row, 0, 0, w - 32, 64)) {
            return false;
        }
        gui_widget_t icon = shell_widget_make(platform, row, GUI_WIDGET_CONTAINER);
        if (icon.id == 0) {
            return false;
        }
        ap = shell_widget_make_appearance(GUI_VARIANT_PLAIN,
                                          desktop_app_accent_role(id),
                                          GUI_COLOR_ON_PRIMARY, GUI_THEME_FONT_TITLE,
                                          GUI_THEME_RADIUS_FULL,
                                          GUI_THEME_ELEVATION_0,
                                          true, true, false);
        if (!shell_widget_apply_appearance(platform, icon, &ap) ||
            !shell_widget_set_layout_none(platform, icon, 0, 0, 0, 0) ||
            !shell_widget_set_scroll_none(platform, icon) ||
            !shell_widget_set_geometry(platform, icon, 12, 12, 40, 40)) {
            return false;
        }
        gui_widget_t glyph = shell_widget_make_label(platform, icon, info->glyph,
                                                     GUI_THEME_FONT_TITLE,
                                                     GUI_COLOR_ON_PRIMARY);
        if (glyph.id == 0 ||
            !shell_widget_set_alignment(platform, glyph, GUI_ALIGN_MID, 0, 0)) {
            return false;
        }
        gui_widget_t name = shell_widget_make_label(platform, row, info->name,
                                                    GUI_THEME_FONT_TITLE,
                                                    GUI_COLOR_ON_SURFACE);
        if (name.id == 0 || !shell_widget_set_position(platform, name, 64, 10)) {
            return false;
        }
        gui_widget_t desc = shell_widget_make_label(platform, row, info->desc,
                                                    GUI_THEME_FONT_BODY,
                                                    GUI_COLOR_ON_SURFACE_VARIANT);
        if (desc.id == 0 || !shell_widget_set_position(platform, desc, 64, 34)) {
            return false;
        }
        if (!desktop_shell_wire_app_button(shell, platform, row, id) ||
            !content_focus_register(input, row)) {
            return false;
        }
    }
    gui_widget_t hint = shell_widget_make_label(platform, root, "ESC returns home",
                                                GUI_THEME_FONT_LABEL,
                                                GUI_COLOR_ON_SURFACE_VARIANT);
    if (hint.id == 0 ||
        !shell_widget_set_alignment(platform, hint, GUI_ALIGN_BOTTOM_LEFT, 16, -12)) {
        return false;
    }
    return true;
}

bool shell_content_build(gui_platform_t *platform, gui_input_t *input,
                         desktop_shell_t *shell, gui_widget_t *out_root)
{
    if (!platform || !input || !shell || !out_root) {
        return false;
    }
    desktop_shell_bind_window(shell, platform, input);
    gui_widget_t root = GUI_WIDGET_NONE;
    if (!build_root(platform, &root)) {
        return false;
    }
    switch (desktop_shell_state(shell)) {
    case DESKTOP_STATE_DRAWER:
        if (!build_drawer_content(platform, input, shell, root)) {
            return false;
        }
        break;
    case DESKTOP_STATE_APP: {
        desktop_app_id_t id = desktop_shell_current_app_id(shell);
        if (id == DESKTOP_APP_COUNT) {
            return false;
        }
        if (desktop_app_build(platform, id, shell, root).id == 0) {
            return false;
        }
        break;
    }
    case DESKTOP_STATE_SETTINGS:
        if (desktop_shell_build_settings_body(shell, root).id == 0) {
            return false;
        }
        break;
    default:
        return false;
    }
    *out_root = root;
    return true;
}
