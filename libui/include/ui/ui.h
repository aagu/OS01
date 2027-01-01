/* libui/include/ui/ui.h — Top-level declarative UI core API & C11 scoped-macro DSL.
 *
 * Pure C11, zero floating-point, frame-scoped Arena allocator, 3-pass Flexbox
 * layout, persistent ID state pool, and minimal dirty-rect command diffing.
 */
#ifndef _LIBUI_UI_H
#define _LIBUI_UI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gfx_icon.h>
#include <gfx_m3.h>
#include <ui/canvas.h>
#include <ui/layout.h>
#include <ui/state.h>
#include <ui/theme.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Constants & Defaults ────────────────────────────────────────── */

#define UI_DEFAULT_ARENA_BYTES (256u * 1024u)
#define UI_MIN_ARENA_BYTES     (16u * 1024u)
#define UI_MAX_ARENA_BYTES     (4u * 1024u * 1024u)
#define UI_DEFAULT_STATE_CAP   512u
#define UI_MAX_STATE_CAP       8192u
#define UI_DEFAULT_CMD_SNAPS   2048u
#define UI_MAX_DIRTY_RECTS     16u

/* ── Optional Codepoint Width Callback (for fontless host tests) ─── */

typedef int32_t (*ui_text_measure_fn)(uint32_t codepoint,
                                      int32_t size_px,
                                      bool monospace,
                                      void *user_data);

/* ── Context Configuration & Diagnostics ─────────────────────────── */

typedef struct ui_config {
    int32_t             viewport_w;
    int32_t             viewport_h;
    uint32_t            scale_pct;       /* 0 -> 100 */
    size_t              arena_bytes;     /* 0 -> UI_DEFAULT_ARENA_BYTES */
    uint32_t            state_cap;       /* 0 -> UI_DEFAULT_STATE_CAP */
    uint32_t            max_cmd_snaps;   /* 0 -> UI_DEFAULT_CMD_SNAPS */
    ui_seed_t           theme_seed;
    bool                theme_dark;
    ui_text_measure_fn  text_measure;    /* NULL -> libgfx gfx_font default */
    void               *text_measure_user;
} ui_config_t;

typedef struct ui_stats {
    uint64_t frame_index;
    size_t   arena_used;
    size_t   arena_cap;
    size_t   arena_peak;
    bool     arena_oom;
    bool     stack_unbalanced;
    uint32_t node_count;
    uint32_t cmd_count;
    uint32_t dirty_count;
    uint32_t state_occupied;
    uint32_t state_tombstones;
    uint32_t state_rehash_count;
} ui_stats_t;

/* ── Context Lifecycle & Environment ─────────────────────────────── */

ui_ctx_t *ui_ctx_create(const ui_config_t *cfg);
void      ui_ctx_destroy(ui_ctx_t *ctx);

void      ui_set_viewport(ui_ctx_t *ctx, int32_t width, int32_t height);
void      ui_get_viewport(const ui_ctx_t *ctx, int32_t *out_width, int32_t *out_height);
void      ui_set_scale_pct(ui_ctx_t *ctx, uint32_t scale_pct);
void      ui_set_theme(ui_ctx_t *ctx, ui_seed_t seed, bool dark);
const ui_color_scheme_t *ui_get_theme(const ui_ctx_t *ctx);
bool      ui_is_dark_theme(const ui_ctx_t *ctx);
ui_seed_t ui_get_theme_seed(const ui_ctx_t *ctx);
uint32_t  ui_get_scale_pct(const ui_ctx_t *ctx);
ui_form_factor_t ui_form_factor(const ui_ctx_t *ctx);

/* ── Input & Frame Lifecycle ─────────────────────────────────────── */

void      ui_push_input(ui_ctx_t *ctx, const ui_input_event_t *ev);
void      ui_begin_frame(ui_ctx_t *ctx);
/* Returns 0 on success, -1 if arena_oom occurred during the frame. */
int       ui_end_frame(ui_ctx_t *ctx);

/* ── Container & ID Scope Primitives ─────────────────────────────── */

void      ui_begin_box(ui_ctx_t *ctx, const char *id, ui_style_t style);
void      ui_begin_overlay_box(ui_ctx_t *ctx, const char *id, ui_style_t style, int32_t x_px, int32_t y_px);
void      ui_end_box(ui_ctx_t *ctx);
void      ui_push_id_str(ui_ctx_t *ctx, const char *scope);
void      ui_push_id_u64(ui_ctx_t *ctx, uint64_t index);
void      ui_pop_id(ui_ctx_t *ctx);

/* ── C11 Scoped-Macro Declarative DSL ────────────────────────────── */
/* WARNING: Do NOT use `break` or `return` inside UI_BOX/UI_ROW/UI_COLUMN/
 * UI_STACK/UI_SCROLL/UI_ID_SCOPE/UI_ID_INDEX blocks — `break` bypasses
 * ui_end_box()/ui_pop_id(). Use `continue` to exit the block cleanly. */

#define UI__CAT2(a, b) a##b
#define UI__CAT(a, b)  UI__CAT2(a, b)
#ifdef __COUNTER__
#define UI__UNIQ(prefix) UI__CAT(prefix, __COUNTER__)
#else
#define UI__UNIQ(prefix) UI__CAT(prefix, __LINE__)
#endif

#define UI__BOX_IMPL(var, ctx, id_str, style_val) \
    for (int var = (ui_begin_box((ctx), (id_str), (style_val)), 1); \
         var; \
         ui_end_box((ctx)), var = 0)

#define UI_BOX(ctx, id_str, style_val)    UI__BOX_IMPL(UI__UNIQ(_ui_b_), (ctx), (id_str), (style_val))
#define UI_ROW(ctx, id_str, style_val)    UI_BOX((ctx), (id_str), ui_style_with_dir((style_val), UI_DIR_ROW))
#define UI_COLUMN(ctx, id_str, style_val) UI_BOX((ctx), (id_str), ui_style_with_dir((style_val), UI_DIR_COLUMN))
#define UI_STACK(ctx, id_str, style_val)  UI_BOX((ctx), (id_str), ui_style_with_dir((style_val), UI_DIR_STACK))
#define UI_SCROLL(ctx, id_str, style_val) UI_BOX((ctx), (id_str), ui_style_as_scroll((style_val)))

#define UI__SCOPE_IMPL(var, ctx, scope_str) \
    for (int var = (ui_push_id_str((ctx), (scope_str)), 1); \
         var; \
         ui_pop_id((ctx)), var = 0)
#define UI_ID_SCOPE(ctx, scope_str) UI__SCOPE_IMPL(UI__UNIQ(_ui_s_), (ctx), (scope_str))

#define UI__INDEX_IMPL(var, ctx, idx_u64) \
    for (int var = (ui_push_id_u64((ctx), (uint64_t)(idx_u64)), 1); \
         var; \
         ui_pop_id((ctx)), var = 0)
#define UI_ID_INDEX(ctx, idx_u64) UI__INDEX_IMPL(UI__UNIQ(_ui_i_), (ctx), (idx_u64))

/* ── Leaf Primitives ─────────────────────────────────────────────── */

void          ui_spacer(ui_ctx_t *ctx, int32_t grow_weight);
ui_interact_t ui_rect(ui_ctx_t *ctx, const char *id, ui_style_t style);
ui_interact_t ui_text(ui_ctx_t *ctx, const char *id, const char *utf8, ui_text_style_t tstyle);
ui_interact_t ui_icon(ui_ctx_t *ctx, const char *id, gfx_icon_id_t icon_id,
                      int32_t size_dp, uint32_t tint_argb);

/* ── State Query & Rendering ─────────────────────────────────────── */

ui_interact_t    ui_query_interact(const ui_ctx_t *ctx, const char *id);
void             ui_set_focus(ui_ctx_t *ctx, ui_id_t id);
ui_id_t          ui_get_focus(const ui_ctx_t *ctx);
void             ui_clear_focus(ui_ctx_t *ctx);
typedef enum ui_cursor_shape {
    UI_CURSOR_ARROW       = 0,
    UI_CURSOR_TEXT        = 1,
    UI_CURSOR_POINTER     = 2,
    UI_CURSOR_RESIZE_NWSE = 3,
    UI_CURSOR_RESIZE_NESW = 4,
    UI_CURSOR_RESIZE_EW   = 5,
    UI_CURSOR_RESIZE_NS   = 6,
    UI_CURSOR_MOVE        = 7,
    UI_CURSOR_NOT_ALLOWED = 8
} ui_cursor_shape_t;

void             ui_set_cursor(ui_ctx_t *ctx, ui_cursor_shape_t shape);
ui_cursor_shape_t ui_get_cursor(const ui_ctx_t *ctx);

void             ui_pointer_pos(const ui_ctx_t *ctx, int32_t *out_x, int32_t *out_y);
bool             ui_pointer_pressed(const ui_ctx_t *ctx);
uint32_t         ui_frame_key_count(const ui_ctx_t *ctx);
const ui_key_event_t *ui_frame_key_at(const ui_ctx_t *ctx, uint32_t idx);
void             ui_consume_frame_key(ui_ctx_t *ctx, uint32_t idx);
void             ui_set_clipboard_hooks(ui_ctx_t *ctx, const ui_clipboard_hooks_t *hooks);
const char      *ui_frame_clipboard_text(const ui_ctx_t *ctx, size_t *out_len);
void             ui_clipboard_copy(ui_ctx_t *ctx, const char *utf8, size_t len);
void             ui_clipboard_request_paste(ui_ctx_t *ctx);
uint64_t         ui_state_get_custom(const ui_ctx_t *ctx, ui_id_t id);
void             ui_state_set_custom(ui_ctx_t *ctx, ui_id_t id, uint64_t value);

const ui_rect_t *ui_dirty_rects(const ui_ctx_t *ctx, uint32_t *out_count);
void             ui_force_full_repaint(ui_ctx_t *ctx);

void             ui_render(const ui_ctx_t *ctx, gfx_surface_t *surface);
void             ui_render_rects(const ui_ctx_t *ctx,
                                 gfx_surface_t *surface,
                                 const ui_rect_t *rects,
                                 uint32_t rect_count);

void             ui_get_stats(const ui_ctx_t *ctx, ui_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_H */
