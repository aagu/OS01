#include "shell_topbar.h"

#include "shell_widget.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#define SYSNAME_TEXT "OS01"
#define INDICATOR_TEXT "x86_64  lvgl"

static void on_exit_activate(const gui_event_t *event, void *userdata)
{
    (void)event;
    desktop_shell_request_quit((desktop_shell_t *)userdata);
}

static time_t topbar_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (time_t)ts.tv_sec;
    }
    return time(NULL);
}

bool shell_topbar_refresh(gui_platform_t *platform, gui_widget_t clock,
                          time_t now, bool clock_24h)
{
    if (!platform || clock.id == 0) {
        return false;
    }
    char buf[16];
    struct tm tm_buf;
    struct tm *tm = localtime_r(&now, &tm_buf);
    if (tm == NULL) {
        snprintf(buf, sizeof(buf), "--:--");
    } else {
        const char *fmt = clock_24h ? "%H:%M" : "%I:%M %p";
        if (strftime(buf, sizeof(buf), fmt, tm) == 0) {
            snprintf(buf, sizeof(buf), "--:--");
        }
    }
    return gui_widget_set_text(platform, clock, buf) == 0;
}

bool shell_topbar_build(gui_platform_t *platform, gui_input_t *input,
                        desktop_shell_t *shell, gui_widget_t *out_root,
                        gui_widget_t *out_clock, gui_widget_t *out_exit)
{
    if (!platform || !input || !shell || !out_root || !out_clock || !out_exit) {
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
        GUI_VARIANT_PLAIN, shell_widget_elevation_role(GUI_THEME_ELEVATION_1),
        GUI_COLOR_ON_SURFACE, GUI_THEME_FONT_BODY, GUI_THEME_RADIUS_MD,
        GUI_THEME_ELEVATION_0, true, false, false);
    if (!shell_widget_apply_appearance(platform, root, &ap) ||
        !shell_widget_set_layout_none(platform, root, 0, 0, 0, 0) ||
        !shell_widget_set_scroll_none(platform, root) ||
        !shell_widget_set_geometry(platform, root, 0, 0, w, h)) {
        return false;
    }

    gui_widget_t clock = shell_widget_make_label(platform, root, "--:--",
                                                 GUI_THEME_FONT_LABEL,
                                                 GUI_COLOR_ON_SURFACE);
    if (clock.id == 0 || !shell_widget_set_position(platform, clock, 12, 9)) {
        return false;
    }
    gui_widget_t sysname = shell_widget_make_label(platform, root, SYSNAME_TEXT,
                                                   GUI_THEME_FONT_BODY,
                                                   GUI_COLOR_ON_SURFACE);
    if (sysname.id == 0 ||
        !shell_widget_set_alignment(platform, sysname, GUI_ALIGN_TOP_MID, 0, 8)) {
        return false;
    }
    gui_widget_t ind = shell_widget_make_label(platform, root, INDICATOR_TEXT,
                                               GUI_THEME_FONT_LABEL,
                                               GUI_COLOR_ON_SURFACE_VARIANT);
    if (ind.id == 0 ||
        !shell_widget_set_alignment(platform, ind, GUI_ALIGN_TOP_RIGHT, -68, 9)) {
        return false;
    }

    gui_widget_t quit = shell_widget_make(platform, root, GUI_WIDGET_BUTTON);
    if (quit.id == 0) {
        return false;
    }
    ap = shell_widget_make_appearance(GUI_VARIANT_PLAIN,
                                      GUI_COLOR_SURFACE_CONTAINER_HIGHEST,
                                      GUI_COLOR_ON_SURFACE, GUI_THEME_FONT_LABEL,
                                      GUI_THEME_RADIUS_SM,
                                      GUI_THEME_ELEVATION_0,
                                      true, false, true);
    if (!shell_widget_apply_appearance(platform, quit, &ap) ||
        !shell_widget_set_layout_none(platform, quit, 0, 0, 0, 0) ||
        !shell_widget_set_scroll_none(platform, quit) ||
        !shell_widget_set_geometry(platform, quit, w - 56, 4, 48, 24)) {
        return false;
    }
    gui_widget_t qlbl = shell_widget_make_label(platform, quit, "Exit",
                                                GUI_THEME_FONT_LABEL,
                                                GUI_COLOR_ON_SURFACE);
    if (qlbl.id == 0 ||
        !shell_widget_set_alignment(platform, qlbl, GUI_ALIGN_MID, 0, 0) ||
        gui_widget_set_event_handler(platform, quit, on_exit_activate, shell) != 0) {
        return false;
    }
    bool clock_24h = true;
    desktop_shell_get_settings(shell, NULL, NULL, &clock_24h);
    if (!shell_topbar_refresh(platform, clock, topbar_now(), clock_24h)) {
        return false;
    }

    *out_root = root;
    *out_clock = clock;
    *out_exit = quit;
    return true;
}
