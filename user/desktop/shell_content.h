#ifndef OS01_SHELL_CONTENT_H
#define OS01_SHELL_CONTENT_H

#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <stdbool.h>

#include "desktop_shell.h"

#ifdef __cplusplus
extern "C" {
#endif

bool shell_content_build(gui_platform_t *platform, gui_input_t *input,
                         desktop_shell_t *shell, gui_widget_t *out_root);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SHELL_CONTENT_H */
