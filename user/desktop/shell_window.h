#ifndef OS01_SHELL_WINDOW_H
#define OS01_SHELL_WINDOW_H

#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct shell_window {
    gui_platform_t *platform;
    gui_input_t *input;
    gui_widget_t root;
    const char *title;
    bool live;
} shell_window_t;

bool shell_window_open(shell_window_t *w, const char *socket_path,
                       const char *title, uint32_t width, uint32_t height,
                       const gui_window_role_t *role,
                       const gui_screen_info_t *expected,
                       bool *out_remote_uncertain,
                       gui_key_handler_t key_handler, void *key_ud);
bool shell_window_confirm(shell_window_t *w, uint32_t timeout_ms);
int shell_window_close(shell_window_t *w, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SHELL_WINDOW_H */
