#ifndef OS01_PACKAGES_RENDER_H
#define OS01_PACKAGES_RENDER_H

#include "pkg_layout.h"
#include "pkg_model.h"
#include <gui/gui_m3_widgets.h>

#ifdef __cplusplus
extern "C" {
#endif

void pkg_render_frame(gfx_surface_t *s, const gui_m3_theme_t *theme,
                      const pkg_model_t *m, const pkg_layout_t *l);

#ifdef __cplusplus
}
#endif

#endif
