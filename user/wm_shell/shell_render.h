#ifndef OS01_WM_SHELL_RENDER_H
#define OS01_WM_SHELL_RENDER_H

#include "gfx_m3.h"
#include "shell_state.h"

/* Renders the requested shell surface slot onto caller-owned XRGB8888 gfx_surface_t.
 * Pure C11, zero floating-point, zero runtime blur. Rounded surfaces pre-fill their
 * outer backdrop with theme->scheme.surface to prevent black corners under opaque
 * XRGB8888 compositing in wm_render.c. */
void shell_render_surface(gfx_surface_t *dst, const shell_state_t *st,
                          shell_surface_slot_t slot);

#endif /* OS01_WM_SHELL_RENDER_H */
