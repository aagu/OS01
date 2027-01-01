/* libui/src/ui_core.c — Context lifecycle, declarative tree builders, and queries.
 *
 * Pure C11, zero floating-point, zero per-frame heap allocation.
 */
#include "ui_internal.h"

#include <stdlib.h>
#include <string.h>

/* ── Context Lifecycle ───────────────────────────────────────────── */

ui_ctx_t *ui_ctx_create(const ui_config_t *cfg)
{
    ui_ctx_t *ctx = (ui_ctx_t *)calloc(1, sizeof(ui_ctx_t));
    if (!ctx) return NULL;

    size_t arena_bytes = cfg ? cfg->arena_bytes : 0u;
    uint32_t state_cap = cfg ? cfg->state_cap : 0u;
    uint32_t max_snaps = (cfg && cfg->max_cmd_snaps > 0u)
        ? cfg->max_cmd_snaps
        : UI_DEFAULT_CMD_SNAPS;

    if (!ui_arena_init(&ctx->arena, arena_bytes)) {
        free(ctx);
        return NULL;
    }
    if (!ui_state_pool_init(&ctx->state_pool, state_cap)) {
        ui_arena_destroy(&ctx->arena);
        free(ctx);
        return NULL;
    }

    ctx->prev_snaps = (ui_cmd_snap_t *)calloc(max_snaps, sizeof(ui_cmd_snap_t));
    if (!ctx->prev_snaps) {
        ui_state_pool_destroy(&ctx->state_pool);
        ui_arena_destroy(&ctx->arena);
        free(ctx);
        return NULL;
    }
    ctx->max_cmd_snaps = max_snaps;

    ctx->viewport_w = (cfg && cfg->viewport_w > 0) ? cfg->viewport_w : 0;
    ctx->viewport_h = (cfg && cfg->viewport_h > 0) ? cfg->viewport_h : 0;
    ctx->scale_pct = ui_clamp_scale_pct(cfg ? cfg->scale_pct : 100u);
    ctx->theme_seed = cfg ? cfg->theme_seed : UI_SEED_SAGE;
    ctx->theme_dark = cfg ? cfg->theme_dark : false;
    ctx->theme = ui_theme_palette_get(ctx->theme_seed, ctx->theme_dark ? 1 : 0);

    if (cfg) {
        ctx->text_measure = cfg->text_measure;
        ctx->text_measure_user = cfg->text_measure_user;
    }

    ctx->force_full_repaint = true;
    return ctx;
}

void ui_ctx_destroy(ui_ctx_t *ctx)
{
    if (!ctx) return;
    free(ctx->prev_snaps);
    ui_state_pool_destroy(&ctx->state_pool);
    ui_arena_destroy(&ctx->arena);
    free(ctx);
}

/* ── Environment Mutators & Queries ──────────────────────────────── */

void ui_set_viewport(ui_ctx_t *ctx, int32_t width, int32_t height)
{
    if (!ctx) return;
    if (width < 0) width = 0;
    if (height < 0) height = 0;
    if (ctx->viewport_w != width || ctx->viewport_h != height) {
        ctx->viewport_w = width;
        ctx->viewport_h = height;
        ctx->force_full_repaint = true;
    }
}

void ui_get_viewport(const ui_ctx_t *ctx, int32_t *out_width, int32_t *out_height)
{
    if (out_width) *out_width = ctx ? ctx->viewport_w : 0;
    if (out_height) *out_height = ctx ? ctx->viewport_h : 0;
}

void ui_set_scale_pct(ui_ctx_t *ctx, uint32_t scale_pct)
{
    if (!ctx) return;
    uint32_t s = ui_clamp_scale_pct(scale_pct);
    if (ctx->scale_pct != s) {
        ctx->scale_pct = s;
        ctx->force_full_repaint = true;
    }
}

void ui_set_theme(ui_ctx_t *ctx, ui_seed_t seed, bool dark)
{
    if (!ctx) return;
    if (ctx->theme_seed != seed || ctx->theme_dark != dark) {
        ctx->theme_seed = seed;
        ctx->theme_dark = dark;
        ctx->theme = ui_theme_palette_get(seed, dark ? 1 : 0);
        ctx->force_full_repaint = true;
    }
}

const ui_color_scheme_t *ui_get_theme(const ui_ctx_t *ctx)
{
    if (!ctx || !ctx->theme) return ui_theme_palette_get(UI_SEED_SAGE, 0);
    return ctx->theme;
}

bool ui_is_dark_theme(const ui_ctx_t *ctx)
{
    return ctx ? ctx->theme_dark : false;
}

ui_seed_t ui_get_theme_seed(const ui_ctx_t *ctx)
{
    return ctx ? ctx->theme_seed : UI_SEED_SAGE;
}

uint32_t ui_get_scale_pct(const ui_ctx_t *ctx)
{
    return ctx ? ctx->scale_pct : 100u;
}

ui_form_factor_t ui_form_factor(const ui_ctx_t *ctx)
{
    if (!ctx) return UI_FORM_DESKTOP;
    return ui_compute_form_factor(ctx->viewport_w, ctx->scale_pct);
}

void ui_push_input(ui_ctx_t *ctx, const ui_input_event_t *ev)
{
    ui_state_handle_input(ctx, ev);
}

void ui_force_full_repaint(ui_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->force_full_repaint = true;
}

/* ── Node Allocation & Tree Attachment ───────────────────────────── */

static ui_node_t *alloc_and_attach_node(ui_ctx_t *ctx, ui_node_kind_t kind,
                                        const char *id_str, ui_style_t style)
{
    if (!ctx || !ctx->in_frame || ctx->arena.oom) return NULL;
    ui_node_t *n = (ui_node_t *)ui_arena_alloc_zero(&ctx->arena, sizeof(ui_node_t), 8u);
    if (!n) return NULL;

    n->kind = kind;
    n->id = ui_state_current_id(ctx, id_str);
    n->style = style;
    n->interact = ui_state_query_id(ctx, n->id);

    if (ctx->box_depth > 0u) {
        ui_node_t *parent = ctx->box_stack[ctx->box_depth - 1u];
        n->parent = parent;
        if (!parent->first_child) {
            parent->first_child = n;
            parent->last_child = n;
        } else {
            parent->last_child->next_sibling = n;
            parent->last_child = n;
        }
        parent->child_count++;
    } else if (!ctx->root) {
        ctx->root = n;
    }

    ctx->node_count++;
    return n;
}

/* ── Frame Lifecycle ─────────────────────────────────────────────── */

void ui_begin_frame(ui_ctx_t *ctx)
{
    if (!ctx) return;
    ui_arena_reset(&ctx->arena);
    ctx->frame_index++;
    ctx->in_frame = true;
    ctx->stack_unbalanced = false;
    ctx->root = NULL;
    ctx->box_depth = 0u;
    ctx->id_depth = 0u;
    ctx->node_count = 0u;
    ctx->cmds = NULL;
    ctx->cmd_count = 0u;
    ctx->cmd_cap = 0u;
    ctx->dirty_count = 0u;
    ctx->cursor_override_set = false;
    ctx->cursor_override = UI_CURSOR_ARROW;

    /* Promote pending edge-triggered events so they are visible for this frame only */
    ctx->clicked_id = ctx->pending_clicked_id;
    ctx->pending_clicked_id = 0u;
    ctx->frame_pointer_pressed = ctx->pending_pointer_pressed;
    ctx->pending_pointer_pressed = false;
    ctx->frame_key_count = ctx->pending_key_count;
    if (ctx->frame_key_count > 0u) {
        memcpy(ctx->frame_keys, ctx->pending_keys,
               ctx->frame_key_count * sizeof(ui_key_event_t));
    }
    ctx->pending_key_count = 0u;
    ctx->frame_clip_ready = ctx->pending_clip_ready;
    ctx->frame_clip_len = ctx->pending_clip_len;
    if (ctx->frame_clip_ready && ctx->frame_clip_len > 0u) {
        memcpy(ctx->frame_clip_buf, ctx->pending_clip_buf, ctx->frame_clip_len + 1u);
    } else {
        ctx->frame_clip_buf[0] = '\0';
    }
    ctx->pending_clip_ready = false;
    ctx->pending_clip_len = 0u;

    /* Create implicit viewport root box */
    ui_style_t root_style;
    memset(&root_style, 0, sizeof(root_style));
    root_style.dir = UI_DIR_COLUMN;
    root_style.w = UI_SIZE_GROW(1);
    root_style.h = UI_SIZE_GROW(1);
    root_style.clip = true;

    ui_node_t *root = alloc_and_attach_node(ctx, UI_NODE_BOX, NULL, root_style);
    if (root) {
        ctx->box_stack[0] = root;
        ctx->box_depth = 1u;
    }
}

int ui_end_frame(ui_ctx_t *ctx)
{
    if (!ctx) return -1;

    /* Unwind any unbalanced container or ID scopes caused by caller break/return */
    if (ctx->box_depth > 1u || ctx->id_depth > 0u) {
        ctx->stack_unbalanced = true;
        ctx->box_depth = (ctx->root != NULL) ? 1u : 0u;
        ctx->id_depth = 0u;
    }

    ctx->in_frame = false;

    if (ctx->root && !ctx->arena.oom) {
        ui_layout_run(ctx);
        ui_state_sync_tree(ctx, ctx->root);
    }

    ui_state_pool_gc(ctx);
    ctx->cursor_shape = ctx->cursor_override_set
                            ? ctx->cursor_override
                            : ui_state_compute_cursor(ctx);
    ui_render_build_cmds_and_diff(ctx);

    /* Clear single-frame edge-triggered events after the frame completes */
    ctx->clicked_id = 0u;
    ctx->frame_pointer_pressed = false;
    ctx->frame_key_count = 0u;
    ctx->frame_clip_ready = false;
    ctx->frame_clip_len = 0u;

    return ctx->arena.oom ? -1 : 0;
}

/* ── Container & ID Scope API ────────────────────────────────────── */

void ui_begin_box(ui_ctx_t *ctx, const char *id, ui_style_t style)
{
    if (!ctx || !ctx->in_frame) return;
    ui_node_t *n = alloc_and_attach_node(ctx, UI_NODE_BOX, id, style);
    if (n && ctx->box_depth < UI_MAX_BOX_DEPTH) {
        ctx->box_stack[ctx->box_depth++] = n;
    } else if (!n && ctx->box_depth < UI_MAX_BOX_DEPTH) {
        /* Keep depth balanced during OOM so ui_end_box matches */
        ctx->box_stack[ctx->box_depth++] = NULL;
    }
}

void ui_begin_overlay_box(ui_ctx_t *ctx, const char *id, ui_style_t style,
                          int32_t x_px, int32_t y_px)
{
    if (!ctx || !ctx->in_frame) return;
    ui_node_t *n = NULL;
    if (!ctx->arena.oom && ctx->root) {
        n = (ui_node_t *)ui_arena_alloc_zero(&ctx->arena, sizeof(ui_node_t), 8u);
        if (n) {
            n->kind = UI_NODE_BOX;
            n->id = ui_state_current_id(ctx, id);
            n->style = style;
            n->interact = ui_state_query_id(ctx, n->id);
            n->is_overlay = true;
            n->overlay_x_px = x_px;
            n->overlay_y_px = y_px;
            n->parent = ctx->root;
            if (!ctx->root->first_child) {
                ctx->root->first_child = n;
                ctx->root->last_child = n;
            } else {
                ctx->root->last_child->next_sibling = n;
                ctx->root->last_child = n;
            }
            ctx->root->child_count++;
            ctx->node_count++;
        }
    }
    if (ctx->box_depth < UI_MAX_BOX_DEPTH) {
        ctx->box_stack[ctx->box_depth++] = n;
    }
}

void ui_end_box(ui_ctx_t *ctx)
{
    if (!ctx || !ctx->in_frame) return;
    if (ctx->box_depth > 1u) {
        ctx->box_depth--;
    } else {
        ctx->stack_unbalanced = true;
    }
}

void ui_push_id_str(ui_ctx_t *ctx, const char *scope)
{
    if (!ctx || !ctx->in_frame) return;
    uint64_t seed = (ctx->id_depth > 0u)
        ? ctx->id_stack[ctx->id_depth - 1u]
        : UI_ID_FNV_OFFSET;
    uint64_t next = (scope && scope[0] != '\0') ? ui_id_hash_str(seed, scope) : seed;
    if (ctx->id_depth < UI_MAX_ID_DEPTH) {
        ctx->id_stack[ctx->id_depth++] = next;
    }
}

void ui_push_id_u64(ui_ctx_t *ctx, uint64_t index)
{
    if (!ctx || !ctx->in_frame) return;
    uint64_t seed = (ctx->id_depth > 0u)
        ? ctx->id_stack[ctx->id_depth - 1u]
        : UI_ID_FNV_OFFSET;
    uint64_t next = ui_id_hash_u64(seed, index);
    if (ctx->id_depth < UI_MAX_ID_DEPTH) {
        ctx->id_stack[ctx->id_depth++] = next;
    }
}

void ui_pop_id(ui_ctx_t *ctx)
{
    if (!ctx || !ctx->in_frame) return;
    if (ctx->id_depth > 0u) {
        ctx->id_depth--;
    } else {
        ctx->stack_unbalanced = true;
    }
}

/* ── Leaf Primitives ─────────────────────────────────────────────── */

void ui_spacer(ui_ctx_t *ctx, int32_t grow_weight)
{
    if (!ctx || !ctx->in_frame) return;
    ui_style_t s;
    memset(&s, 0, sizeof(s));
    int32_t w = (grow_weight > 0) ? grow_weight : 1;
    s.w = UI_SIZE_GROW(w);
    s.h = UI_SIZE_GROW(w);
    (void)alloc_and_attach_node(ctx, UI_NODE_SPACER, NULL, s);
}

ui_interact_t ui_rect(ui_ctx_t *ctx, const char *id, ui_style_t style)
{
    ui_interact_t empty;
    memset(&empty, 0, sizeof(empty));
    if (!ctx || !ctx->in_frame) return empty;
    ui_node_t *n = alloc_and_attach_node(ctx, UI_NODE_RECT, id, style);
    return n ? n->interact : empty;
}

ui_interact_t ui_text(ui_ctx_t *ctx, const char *id, const char *utf8, ui_text_style_t tstyle)
{
    ui_interact_t empty;
    memset(&empty, 0, sizeof(empty));
    if (!ctx || !ctx->in_frame) return empty;

    ui_style_t s;
    memset(&s, 0, sizeof(s));
    s.w = UI_SIZE_FIT();
    s.h = UI_SIZE_FIT();

    ui_node_t *n = alloc_and_attach_node(ctx, UI_NODE_TEXT, id, s);
    if (!n) return empty;
    n->text_style = tstyle;
    if (utf8) {
        size_t len = strlen(utf8);
        n->text_utf8 = ui_arena_strndup(&ctx->arena, utf8, len);
    } else {
        n->text_utf8 = "";
    }
    return n->interact;
}

ui_interact_t ui_icon(ui_ctx_t *ctx, const char *id, gfx_icon_id_t icon_id,
                      int32_t size_dp, uint32_t tint_argb)
{
    ui_interact_t empty;
    memset(&empty, 0, sizeof(empty));
    if (!ctx || !ctx->in_frame) return empty;

    ui_style_t s;
    memset(&s, 0, sizeof(s));
    s.w = UI_SIZE_FIXED(size_dp > 0 ? size_dp : 20);
    s.h = UI_SIZE_FIXED(size_dp > 0 ? size_dp : 20);

    ui_node_t *n = alloc_and_attach_node(ctx, UI_NODE_ICON, id, s);
    if (!n) return empty;
    n->icon_id = icon_id;
    n->icon_size_dp = (size_dp > 0) ? size_dp : 20;
    n->icon_tint_argb = tint_argb;
    return n->interact;
}

ui_interact_t ui_custom_canvas(ui_ctx_t *ctx,
                               const char *id,
                               ui_style_t style,
                               ui_canvas_draw_fn draw_cb,
                               void *user_data,
                               uint64_t content_version)
{
    ui_interact_t empty;
    memset(&empty, 0, sizeof(empty));
    if (!ctx || !ctx->in_frame) return empty;

    style.clip = true;
    ui_node_t *n = alloc_and_attach_node(ctx, UI_NODE_CANVAS, id, style);
    if (!n) return empty;
    n->canvas_draw_cb = draw_cb;
    n->canvas_user_data = user_data;
    n->canvas_version = content_version;
    return n->interact;
}

/* ── Queries & Diagnostics ───────────────────────────────────────── */

ui_interact_t ui_query_interact(const ui_ctx_t *ctx, const char *id)
{
    ui_id_t hashed = ui_state_current_id(ctx, id);
    return ui_state_query_id(ctx, hashed);
}

void ui_set_focus(ui_ctx_t *ctx, ui_id_t id)
{
    if (!ctx) return;
    ctx->focused_id = id;
}

ui_id_t ui_get_focus(const ui_ctx_t *ctx)
{
    return ctx ? ctx->focused_id : 0u;
}

void ui_clear_focus(ui_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->focused_id = 0u;
}

void ui_set_cursor(ui_ctx_t *ctx, ui_cursor_shape_t shape)
{
    if (!ctx || !ctx->in_frame || (uint32_t)shape > (uint32_t)UI_CURSOR_NOT_ALLOWED) {
        return;
    }
    ctx->cursor_override = shape;
    ctx->cursor_override_set = true;
}

ui_cursor_shape_t ui_get_cursor(const ui_ctx_t *ctx)
{
    return ctx ? ctx->cursor_shape : UI_CURSOR_ARROW;
}

void ui_pointer_pos(const ui_ctx_t *ctx, int32_t *out_x, int32_t *out_y)
{
    if (out_x) *out_x = ctx ? ctx->pointer_x : 0;
    if (out_y) *out_y = ctx ? ctx->pointer_y : 0;
}

bool ui_pointer_pressed(const ui_ctx_t *ctx)
{
    return ctx ? ctx->frame_pointer_pressed : false;
}

uint32_t ui_frame_key_count(const ui_ctx_t *ctx)
{
    return ctx ? ctx->frame_key_count : 0u;
}

const ui_key_event_t *ui_frame_key_at(const ui_ctx_t *ctx, uint32_t idx)
{
    if (!ctx || idx >= ctx->frame_key_count) return NULL;
    return &ctx->frame_keys[idx];
}

void ui_consume_frame_key(ui_ctx_t *ctx, uint32_t idx)
{
    if (!ctx || idx >= ctx->frame_key_count) return;
    ctx->frame_keys[idx].consumed = true;
}

void ui_set_clipboard_hooks(ui_ctx_t *ctx, const ui_clipboard_hooks_t *hooks)
{
    if (!ctx) return;
    if (hooks) {
        ctx->clip_hooks = *hooks;
    } else {
        memset(&ctx->clip_hooks, 0, sizeof(ctx->clip_hooks));
    }
}

const char *ui_frame_clipboard_text(const ui_ctx_t *ctx, size_t *out_len)
{
    if (!ctx || !ctx->frame_clip_ready) {
        if (out_len) *out_len = 0u;
        return NULL;
    }
    if (out_len) *out_len = ctx->frame_clip_len;
    return ctx->frame_clip_buf;
}

void ui_clipboard_copy(ui_ctx_t *ctx, const char *utf8, size_t len)
{
    if (!ctx || !utf8 || len == 0u) return;
    if (ctx->clip_hooks.set_text) {
        ctx->clip_hooks.set_text(utf8, len, ctx->clip_hooks.user_data);
    }
}

void ui_clipboard_request_paste(ui_ctx_t *ctx)
{
    if (!ctx) return;
    if (ctx->clip_hooks.request_paste) {
        ctx->clip_hooks.request_paste(ctx->clip_hooks.user_data);
    }
}

uint64_t ui_state_get_custom(const ui_ctx_t *ctx, ui_id_t id)
{
    if (!ctx || id == 0u) return 0u;
    const ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, id);
    return e ? e->custom_u64 : 0u;
}

void ui_state_set_custom(ui_ctx_t *ctx, ui_id_t id, uint64_t value)
{
    if (!ctx || id == 0u) return;
    ui_state_entry_t *e = ui_state_pool_upsert(&ctx->state_pool, id);
    if (e) {
        e->custom_u64 = value;
        e->last_seen_frame = ctx->frame_index;
    }
}

const ui_rect_t *ui_dirty_rects(const ui_ctx_t *ctx, uint32_t *out_count)
{
    if (!ctx) {
        if (out_count) *out_count = 0u;
        return NULL;
    }
    if (out_count) *out_count = ctx->dirty_count;
    return ctx->dirty_rects;
}

void ui_get_stats(const ui_ctx_t *ctx, ui_stats_t *out_stats)
{
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!ctx) return;
    out_stats->frame_index = ctx->frame_index;
    out_stats->arena_used = ctx->arena.used;
    out_stats->arena_cap = ctx->arena.cap;
    out_stats->arena_peak = ctx->arena.peak;
    out_stats->arena_oom = ctx->arena.oom;
    out_stats->stack_unbalanced = ctx->stack_unbalanced;
    out_stats->node_count = ctx->node_count;
    out_stats->cmd_count = ctx->cmd_count;
    out_stats->dirty_count = ctx->dirty_count;
    out_stats->state_occupied = ctx->state_pool.occupied;
    out_stats->state_tombstones = ctx->state_pool.tombstones;
    out_stats->state_rehash_count = ctx->state_pool.rehash_count;
}
