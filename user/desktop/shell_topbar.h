#ifndef OS01_SHELL_TOPBAR_H
#define OS01_SHELL_TOPBAR_H

#include <gui/gui_input.h>
#include <gui/gui_platform.h>
#include <gui/gui_widget.h>
#include <stdbool.h>
#include <time.h>

#include "desktop_shell.h"

#ifdef __cplusplus
extern "C" {
#endif

bool shell_topbar_build(gui_platform_t *platform, gui_input_t *input,
                        desktop_shell_t *shell, gui_widget_t *out_root,
                        gui_widget_t *out_clock, gui_widget_t *out_exit);
bool shell_topbar_refresh(gui_platform_t *platform, gui_widget_t clock,
                          time_t now, bool clock_24h);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SHELL_TOPBAR_H */
