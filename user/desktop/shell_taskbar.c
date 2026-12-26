#include "shell_taskbar.h"

#include "shell_widget.h"

#define TASKBAR_ICON 48
#define TASKBAR_PAD 12
#define TASKBAR_GAP 12
#define TASKBAR_CAPTION_OVERHANG 16

static bool taskbar_focus_register(gui_input_t *input, gui_widget_t widget)
{
    return widget.id != 0 &&
           gui_focus_register(input, widget, GUI_FOCUS_STRONG) == 0;
}

static bool add_taskbar_button(gui_platform_t *platform, gui_input_t *input,
                               gui_widget_t root, desktop_shell_t *shell,
                               int32_t x, const char *glyph, const char *caption,
                               gui_color_role_t accent, bool app_button,
                               desktop_app_id_t app_id)
{
    gui_widget_t icon = shell_widget_make(platform, root, GUI_WIDGET_BUTTON);
    if (icon.id == 0) {
        return false;
    }
    gui_appearance_t ap = shell_widget_make_appearance(
        GUI_VARIANT_PLAIN, accent, GUI_COLOR_ON_PRIMARY,
        GUI_THEME_FONT_TITLE, GUI_THEME_RADIUS_FULL,
        GUI_THEME_ELEVATION_0, true, true, false);
    if (!shell_widget_apply_appearance(platform, icon, &ap) ||
        !shell_widget_set_layout_none(platform, icon, 0, 0, 0, 0) ||
        !shell_widget_set_scroll_none(platform, icon) ||
        !shell_widget_set_geometry(platform, icon, x, TASKBAR_PAD,
                                   TASKBAR_ICON, TASKBAR_ICON)) {
        return false;
    }
    gui_widget_t glyph_lbl = shell_widget_make_label(platform, icon, glyph,
                                                     GUI_THEME_FONT_TITLE,
                                                     GUI_COLOR_ON_PRIMARY);
    if (glyph_lbl.id == 0 ||
        !shell_widget_set_alignment(platform, glyph_lbl, GUI_ALIGN_MID, 0, 0)) {
        return false;
    }
    gui_widget_t cap = shell_widget_make_label(platform, root, caption,
                                               GUI_THEME_FONT_LABEL,
                                               GUI_COLOR_ON_SURFACE_VARIANT);
    if (cap.id == 0 ||
        !shell_widget_set_label_scroll(platform, cap, GUI_TEXT_MODE_WRAP,
                                       GUI_TEXT_ALIGN_CENTER) ||
        !shell_widget_set_geometry_width(platform, cap,
                                         x - TASKBAR_CAPTION_OVERHANG,
                                         TASKBAR_PAD + TASKBAR_ICON + 4,
                                         TASKBAR_ICON + TASKBAR_CAPTION_OVERHANG * 2)) {
        return false;
    }
    if (app_button) {
        if (!desktop_shell_wire_app_button(shell, platform, icon, app_id)) {
            return false;
        }
    } else if (!desktop_shell_wire_drawer_button(shell, platform, icon)) {
        return false;
    }
    return taskbar_focus_register(input, icon);
}

bool shell_taskbar_build(gui_platform_t *platform, gui_input_t *input,
                         desktop_shell_t *shell, gui_widget_t *out_root)
{
    if (!platform || !input || !shell || !out_root) {
        return false;
    }
    desktop_shell_bind_window(shell, platform, input);
    int32_t w = (int32_t)gui_platform_get_width(platform);
    int32_t h = (int32_t)gui_platform_get_height(platform);

    gui_widget_t root = shell_widget_make(platform, GUI_WIDGET_NONE, GUI_WIDGET_CONTAINER);
    if (root.id == 0) {
        return false;
    }
    gui_appearance_t ap = shell_widget_make_appearance(
        GUI_VARIANT_PLAIN, shell_widget_elevation_role(GUI_THEME_ELEVATION_2),
        GUI_COLOR_ON_SURFACE, GUI_THEME_FONT_BODY, GUI_THEME_RADIUS_MD,
        GUI_THEME_ELEVATION_0, true, false, false);
    if (!shell_widget_apply_appearance(platform, root, &ap) ||
        !shell_widget_set_layout_none(platform, root, 0, 0, 0, 0) ||
        !shell_widget_set_scroll_none(platform, root) ||
        !shell_widget_set_geometry(platform, root, 0, 0, w, h)) {
        return false;
    }

    uint32_t launchers = desktop_app_launcher_count();
    uint32_t total = launchers + 1u;
    int32_t bar_w = (int32_t)((TASKBAR_PAD + TASKBAR_CAPTION_OVERHANG) * 2 +
                              total * TASKBAR_ICON +
                              (total > 0u ? (total - 1u) * TASKBAR_GAP : 0u));
    int32_t start_x = (w - bar_w) / 2;
    if (start_x < TASKBAR_PAD) {
        start_x = TASKBAR_PAD;
    }
    for (uint32_t i = 0; i < launchers; i++) {
        const desktop_app_info_t *info = desktop_app_launcher_entry(i);
        if (!info) {
            return false;
        }
        int32_t x = start_x + (int32_t)(TASKBAR_PAD + TASKBAR_CAPTION_OVERHANG +
                                        i * (TASKBAR_ICON + TASKBAR_GAP));
        if (!add_taskbar_button(platform, input, root, shell, x,
                                info->glyph, info->name,
                                desktop_app_accent_role(info->id), true,
                                info->id)) {
            return false;
        }
    }
    {
        int32_t x = start_x + (int32_t)(TASKBAR_PAD + TASKBAR_CAPTION_OVERHANG +
                                        launchers * (TASKBAR_ICON + TASKBAR_GAP));
        if (!add_taskbar_button(platform, input, root, shell, x,
                                "A", "Apps", GUI_COLOR_TERTIARY, false,
                                DESKTOP_APP_COUNT)) {
            return false;
        }
    }
    *out_root = root;
    return true;
}
