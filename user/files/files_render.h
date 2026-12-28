/*
 * user/files/files_render.h — Material 3 zero-float renderer for /bin/files (GUI-6F)
 */
#ifndef OS01_FILES_RENDER_H
#define OS01_FILES_RENDER_H

#include "files_layout.h"
#include "files_model.h"
#include <gui/gui_m3_widgets.h>

#ifdef __cplusplus
extern "C" {
#endif

void files_render(gfx_surface_t *s, const gui_m3_theme_t *theme,
                  const files_model_t *m, const files_layout_t *lay);

#ifdef __cplusplus
}
#endif

#endif /* OS01_FILES_RENDER_H */
