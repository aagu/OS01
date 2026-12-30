/* libui/include/ui/canvas.h — UI_CUSTOM_CANVAS escape hatch contract.
 *
 * Allows callers (e.g. charts, waveforms, terminal cells, image viewers) to
 * render directly onto a libgfx surface inside a clipped Flexbox layout slot
 * while participating in dirty-rect diffing via content_version.
 */
#ifndef _LIBUI_UI_CANVAS_H
#define _LIBUI_UI_CANVAS_H

#include <stdint.h>

#include <gfx_m3.h>
#include <ui/layout.h>
#include <ui/state.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_ctx ui_ctx_t;

typedef void (*ui_canvas_draw_fn)(gfx_surface_t *surface,
                                  ui_rect_t bounds,
                                  const ui_interact_t *interact,
                                  void *user_data);

/* Emit a custom canvas leaf node participating in Flexbox layout & diff.
 *   content_version == 0 : treated as dynamic (always marked dirty every frame).
 *   content_version != 0 : hashed with bounds & interact; static canvases skip
 *                          redundant repaints on idle frames.
 */
ui_interact_t ui_custom_canvas(ui_ctx_t *ctx,
                               const char *id,
                               ui_style_t style,
                               ui_canvas_draw_fn draw_cb,
                               void *user_data,
                               uint64_t content_version);

#define UI_CUSTOM_CANVAS(ctx, id, style, draw_cb, user_data, version) \
    ui_custom_canvas((ctx), (id), (style), (draw_cb), (user_data), (version))

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_CANVAS_H */
