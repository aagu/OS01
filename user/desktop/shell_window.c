#include "shell_window.h"

#include <gui/gui_focus.h>

#include <errno.h>
#include <string.h>

bool shell_window_open(shell_window_t *w, const char *socket_path,
                       const char *title, uint32_t width, uint32_t height,
                       const gui_window_role_t *role,
                       const gui_screen_info_t *expected,
                       bool *out_remote_uncertain,
                       gui_key_handler_t key_handler, void *key_ud)
{
    if (!w || !socket_path || !title) {
        errno = EINVAL;
        return false;
    }
    memset(w, 0, sizeof(*w));
    w->title = title;
    w->root = GUI_WIDGET_NONE;

    gui_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = GUI_MODE_WINDOWED;
    cfg.width = width;
    cfg.height = height;
    cfg.window_title = title;
    cfg.wm_socket_path = socket_path;
    cfg.window_flags = 0u;

    w->platform = gui_platform_create_windowed(&cfg, role, expected,
                                               out_remote_uncertain);
    if (!w->platform) {
        return false;
    }
    gui_input_config_t icfg;
    memset(&icfg, 0, sizeof(icfg));
    icfg.mode = GUI_INPUT_WINDOWED;
    icfg.require_mouse = true;
    w->input = gui_input_create(w->platform, &icfg);
    if (!w->input) {
        int saved = errno;
        (void)gui_platform_destroy_confirmed(w->platform, 1000u);
        w->platform = NULL;
        errno = saved;
        return false;
    }
    (void)gui_focus_set_initial_policy(w->input, GUI_FOCUS_INITIAL_MANUAL);
    if (key_handler) {
        gui_input_set_key_handler(w->input, key_handler, key_ud);
    }
    w->live = true;
    return true;
}

bool shell_window_confirm(shell_window_t *w, uint32_t timeout_ms)
{
    if (!w || !w->platform || !w->live) {
        return false;
    }
    return gui_platform_confirm_first_frame(w->platform, timeout_ms) == 0;
}

int shell_window_close(shell_window_t *w, uint32_t timeout_ms)
{
    if (!w || !w->platform) {
        return 0;
    }
    int rc = gui_platform_destroy_confirmed(w->platform, timeout_ms);
    w->platform = NULL;
    w->input = NULL;
    w->live = false;
    return rc;
}
