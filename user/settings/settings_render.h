/*
 * user/settings/settings_render.h — Material Design 3 zero-float renderer for /bin/settings (GUI-6G)
 */
#ifndef OS01_SETTINGS_RENDER_H
#define OS01_SETTINGS_RENDER_H

#include "gfx_m3.h"
#include "settings_layout.h"
#include "settings_model.h"

#ifdef __cplusplus
extern "C" {
#endif

void settings_render_frame(gfx_surface_t *surf,
                           const settings_model_t *m,
                           const settings_layout_t *lay);

#ifdef __cplusplus
}
#endif

#endif /* OS01_SETTINGS_RENDER_H */
