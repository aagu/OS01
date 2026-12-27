#ifndef _TERMINAL_WM_THEME_H
#define _TERMINAL_WM_THEME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <gfx_tokens.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure C11, zero-float Material Design 3 color mapping for windowed Terminal.
 * Colors are 0x00RRGGBB (matching term_wm_render_t shadow XRGB8888 pixels). */
typedef struct {
    gfx_seed_t seed;
    int        dark;
    uint32_t   fg;
    uint32_t   bg;
    uint32_t   cursor_fg;
    uint32_t   cursor_unfocused_fg;
    uint32_t   selection_fg;
    uint32_t   selection_bg;
    uint32_t   sb_track;
    uint32_t   sb_thumb;
    uint32_t   sb_thumb_active;
} term_wm_theme_t;

bool        term_wm_theme_parse_seed(const char *name, gfx_seed_t *out);
const char *term_wm_theme_seed_name(gfx_seed_t seed);
void        term_wm_theme_resolve(gfx_seed_t seed, int dark, term_wm_theme_t *out);

/* Resolve window title for single- or multi-instance Terminal launches.
 * - If explicit_title is non-empty, copies it verbatim.
 * - Otherwise formats "Terminal #<instance>" when instance > 0, or "Terminal". */
void term_wm_format_title(const char *explicit_title, uint32_t instance,
                          char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* _TERMINAL_WM_THEME_H */
