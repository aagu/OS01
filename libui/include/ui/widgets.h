/* libui/include/ui/widgets.h — MD3 Golden Widget Set for OS01 declarative UI.
 *
 * Pure C11, zero floating-point, zero libgui/libinput dependency.
 * All tokens sourced from <ui/theme.h>; responsive touch targets follow
 * ui_form_factor(ctx) (Desktop >= 1024dp, Compact [600,1024)dp, Mobile < 600dp).
 */
#ifndef _LIBUI_UI_WIDGETS_H
#define _LIBUI_UI_WIDGETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <gfx_icon.h>
#include <ui/ui.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ── Basic Interactive Controls ──────────────────────────────────── */

typedef enum ui_btn_variant {
    UI_BTN_FILLED   = 0,
    UI_BTN_TONAL    = 1,
    UI_BTN_OUTLINED = 2,
    UI_BTN_TEXT     = 3
} ui_btn_variant_t;

bool ui_button(ui_ctx_t *ctx, const char *id, const char *label,
               gfx_icon_id_t icon, ui_btn_variant_t variant, bool enabled);

typedef enum ui_icon_btn_variant {
    UI_ICON_BTN_STANDARD = 0,
    UI_ICON_BTN_FILLED   = 1,
    UI_ICON_BTN_TONAL    = 2,
    UI_ICON_BTN_OUTLINED = 3
} ui_icon_btn_variant_t;

bool ui_icon_button(ui_ctx_t *ctx, const char *id, gfx_icon_id_t icon,
                    ui_icon_btn_variant_t variant, bool selected, bool enabled);

bool ui_switch(ui_ctx_t *ctx, const char *id, const char *label,
               bool *checked, bool enabled);

bool ui_checkbox(ui_ctx_t *ctx, const char *id, const char *label,
                 bool *checked, bool enabled);

bool ui_radio(ui_ctx_t *ctx, const char *id, const char *label,
              int32_t *group_value, int32_t option_value, bool enabled);

bool ui_slider(ui_ctx_t *ctx, const char *id, int32_t *value,
               int32_t min_val, int32_t max_val, int32_t step, bool enabled);

typedef enum ui_chip_variant {
    UI_CHIP_ASSIST = 0,
    UI_CHIP_FILTER = 1,
    UI_CHIP_INPUT  = 2
} ui_chip_variant_t;

bool ui_chip(ui_ctx_t *ctx, const char *id, const char *label,
             gfx_icon_id_t icon, ui_chip_variant_t variant,
             bool *selected, bool enabled);

/* ── Containers, Navigation & Virtual List ───────────────────────── */

typedef enum ui_card_variant {
    UI_CARD_ELEVATED = 0,
    UI_CARD_FILLED   = 1,
    UI_CARD_OUTLINED = 2
} ui_card_variant_t;

ui_style_t ui_card_style(const ui_ctx_t *ctx, ui_card_variant_t variant, ui_style_t base);

#define UI_CARD(ctx, id, variant, style) \
    UI_COLUMN((ctx), (id), ui_card_style((ctx), (variant), (style)))

bool ui_list_item(ui_ctx_t *ctx, const char *id,
                  const char *headline, const char *supporting,
                  gfx_icon_id_t leading_icon, const char *trailing_text,
                  bool selected, bool enabled);

void ui_begin_top_app_bar(ui_ctx_t *ctx, const char *id, const char *title,
                          gfx_icon_id_t nav_icon, bool *out_nav_clicked);
void ui_end_top_app_bar(ui_ctx_t *ctx);

#define UI__TOPBAR_IMPL(var, ctx, id, title, nav_icon, out_nav_clicked) \
    for (int var = (ui_begin_top_app_bar((ctx), (id), (title), (nav_icon), (out_nav_clicked)), 1); \
         var; \
         ui_end_top_app_bar((ctx)), var = 0)
#define UI_TOP_APP_BAR(ctx, id, title, nav_icon, out_nav_clicked) \
    UI__TOPBAR_IMPL(UI__UNIQ(_ui_tb_), (ctx), (id), (title), (nav_icon), (out_nav_clicked))

typedef struct ui_nav_item {
    gfx_icon_id_t icon;
    const char   *label;
} ui_nav_item_t;

bool ui_nav_rail(ui_ctx_t *ctx, const char *id,
                 const ui_nav_item_t *items, uint32_t count, int32_t *selected);

bool ui_nav_bar(ui_ctx_t *ctx, const char *id,
                const ui_nav_item_t *items, uint32_t count, int32_t *selected);

bool ui_tabs(ui_ctx_t *ctx, const char *id,
             const char *const *labels, uint32_t count, int32_t *selected);

void ui_scroll_view_begin(ui_ctx_t *ctx, const char *id, ui_style_t style);
void ui_scroll_view_end(ui_ctx_t *ctx, const char *id);

#define UI__SCROLLVIEW_IMPL(var, ctx, id, style) \
    for (int var = (ui_scroll_view_begin((ctx), (id), (style)), 1); \
         var; \
         ui_scroll_view_end((ctx), (id)), var = 0)
#define UI_SCROLL_VIEW(ctx, id, style) \
    UI__SCROLLVIEW_IMPL(UI__UNIQ(_ui_sv_), (ctx), (id), (style))

typedef struct ui_vlist_range {
    uint32_t first;
    uint32_t end;        /* exclusive */
    int32_t  top_pad_dp;
    int32_t  bot_pad_dp;
} ui_vlist_range_t;

ui_vlist_range_t ui_vlist_begin(ui_ctx_t *ctx, const char *id,
                                uint32_t total_count, int32_t item_h_dp,
                                ui_style_t style);
void ui_vlist_end(ui_ctx_t *ctx, const char *id, int32_t bot_pad_dp);

#define UI__VLIST_IMPL(rvar, ivar, ctx, id, total_cnt, item_h, style, idx_var) \
    for (ui_vlist_range_t rvar = ui_vlist_begin((ctx), (id), (total_cnt), (item_h), (style)); \
         rvar.first <= rvar.end; \
         ui_vlist_end((ctx), (id), rvar.bot_pad_dp), rvar.first = rvar.end + 1u) \
        for (uint32_t idx_var = rvar.first; idx_var < rvar.end; idx_var++) \
            for (int ivar = (ui_push_id_u64((ctx), (uint64_t)idx_var), 1); \
                 ivar; \
                 ui_pop_id((ctx)), ivar = 0)

#define UI_VIRTUAL_LIST(ctx, id, total_cnt, item_h_dp, style, idx_var) \
    UI__VLIST_IMPL(UI__UNIQ(_ui_vlr_), UI__UNIQ(_ui_vli_), (ctx), (id), \
                   (total_cnt), (item_h_dp), (style), idx_var)

/* ── Single-Line UTF-8 TextField ─────────────────────────────────── */

typedef enum ui_textfield_variant {
    UI_TEXTFIELD_OUTLINED = 0,
    UI_TEXTFIELD_FILLED   = 1
} ui_textfield_variant_t;

#define UI_TEXTFIELD_NONE      0u
#define UI_TEXTFIELD_CHANGED   (1u << 0)
#define UI_TEXTFIELD_SUBMITTED (1u << 1)

typedef struct ui_textfield_state {
    char   *buf;
    size_t  cap;        /* buffer capacity including NUL terminator */
    size_t  len;        /* current byte length (< cap) */
    size_t  cursor;     /* byte offset on UTF-8 boundary (0..len) */
    size_t  sel_anchor; /* byte offset; == cursor when no selection */
    int32_t scroll_x_px;/* horizontal pixel scroll offset */
} ui_textfield_state_t;

typedef struct ui_textfield_opts {
    const char            *label;
    const char            *placeholder;
    ui_textfield_variant_t variant;
    bool                   enabled;
    bool                   error;
} ui_textfield_opts_t;

uint32_t ui_textfield(ui_ctx_t *ctx, const char *id,
                      ui_textfield_state_t *st, const ui_textfield_opts_t *opts);

/* ── Overlays: Dialog & Popover ──────────────────────────────────── */

bool ui_dialog_begin(ui_ctx_t *ctx, const char *id, const char *title, bool *open);
void ui_dialog_end(ui_ctx_t *ctx);

#define UI__DIALOG_IMPL(var, ctx, id, title, open_ptr) \
    for (int var = ui_dialog_begin((ctx), (id), (title), (open_ptr)) ? 1 : 0; \
         var; \
         ui_dialog_end((ctx)), var = 0)
#define UI_DIALOG(ctx, id, title, open_ptr) \
    UI__DIALOG_IMPL(UI__UNIQ(_ui_dlg_), (ctx), (id), (title), (open_ptr))

bool ui_popover_begin(ui_ctx_t *ctx, const char *id, ui_rect_t anchor_rect,
                      int32_t width_dp, bool *open);
void ui_popover_end(ui_ctx_t *ctx);

#define UI__POPOVER_IMPL(var, ctx, id, anchor, w_dp, open_ptr) \
    for (int var = ui_popover_begin((ctx), (id), (anchor), (w_dp), (open_ptr)) ? 1 : 0; \
         var; \
         ui_popover_end((ctx)), var = 0)
#define UI_POPOVER(ctx, id, anchor_rect, width_dp, open_ptr) \
    UI__POPOVER_IMPL(UI__UNIQ(_ui_pop_), (ctx), (id), (anchor_rect), (width_dp), (open_ptr))

#ifdef __cplusplus
}
#endif

#endif /* _LIBUI_UI_WIDGETS_H */
