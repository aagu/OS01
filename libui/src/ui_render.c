/* libui/src/ui_render.c — Command List generation, 64-bit hash Diff, and clipped rasterization.
 *
 * Enforces:
 *   - Pixel-denominated shadow bbox expansion (L1: 6/6/6/8 px, L2+: 14/14/14/20 px)
 *   - Per-command 64-bit FNV-1a content hash & minimal dirty-rect coalescing (<= 16)
 *   - 0 dirty rects on identical idle frames
 *   - CLIP_PUSH / CLIP_POP never culled during dirty-rect rendering
 *   - Rounded-clip corner-square safety check against dirty rects
 */
#include "ui_internal.h"

#include <gfx_font.h>
#include <gfx_icon.h>
#include <gfx_m3.h>
#include <string.h>

/* ── Command Hash Helpers ────────────────────────────────────────── */

static uint64_t hash_u32(uint64_t h, uint32_t v)
{
    for (int i = 0; i < 4; i++) {
        h ^= (v >> (i * 8)) & 0xFFu;
        h *= UI_ID_FNV_PRIME;
    }
    return h;
}

static uint64_t hash_u64(uint64_t h, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        h ^= (v >> (i * 8)) & 0xFFu;
        h *= UI_ID_FNV_PRIME;
    }
    return h;
}

static uint64_t hash_rect(uint64_t h, ui_rect_t r)
{
    h = hash_u32(h, (uint32_t)r.x);
    h = hash_u32(h, (uint32_t)r.y);
    h = hash_u32(h, (uint32_t)r.w);
    h = hash_u32(h, (uint32_t)r.h);
    return h;
}

static uint64_t compute_cmd_hash(const ui_cmd_t *c)
{
    uint64_t h = UI_ID_FNV_OFFSET;
    h = hash_u32(h, (uint32_t)c->kind);
    h = hash_rect(h, c->bounds);
    h = hash_rect(h, c->rect);
    h = hash_rect(h, c->clip_rect);
    h = hash_u32(h, (uint32_t)c->radius_px);
    h = hash_u32(h, c->color_argb);
    h = hash_u32(h, (uint32_t)c->border_w_px);
    h = hash_u32(h, (uint32_t)c->elevation);
    h = hash_u32(h, c->dark_shadow ? 1u : 0u);
    h = hash_u32(h, (uint32_t)c->state_alpha);

    if (c->kind == UI_CMD_TEXT) {
        h = hash_u32(h, (uint32_t)c->font_family);
        h = hash_u32(h, (uint32_t)c->font_size_px);
        if (c->text) {
            for (const unsigned char *p = (const unsigned char *)c->text; *p; p++) {
                h ^= (uint64_t)(*p);
                h *= UI_ID_FNV_PRIME;
            }
        }
    } else if (c->kind == UI_CMD_ICON) {
        h = hash_u32(h, (uint32_t)c->icon_id);
        h = hash_u32(h, (uint32_t)c->icon_size_px);
    } else if (c->kind == UI_CMD_CUSTOM_CANVAS) {
        h = hash_u64(h, c->canvas_version);
        h = hash_u64(h, c->interact.id);
        h = hash_u32(h, (c->interact.hovered ? 1u : 0u) |
                        (c->interact.active ? 2u : 0u) |
                        (c->interact.focused ? 4u : 0u) |
                        (c->interact.clicked ? 8u : 0u));
    }
    return h ? h : 1ULL;
}

/* ── Command Emission into Frame Arena ───────────────────────────── */

static ui_cmd_t *push_cmd(ui_ctx_t *ctx)
{
    if (ctx->cmd_count >= ctx->cmd_cap) {
        uint32_t new_cap = (ctx->cmd_cap == 0u) ? 64u : (ctx->cmd_cap * 2u);
        ui_cmd_t *new_arr = (ui_cmd_t *)ui_arena_alloc(
            &ctx->arena, (size_t)new_cap * sizeof(ui_cmd_t), 8u);
        if (!new_arr) return NULL;
        if (ctx->cmds && ctx->cmd_count > 0u) {
            memcpy(new_arr, ctx->cmds, (size_t)ctx->cmd_count * sizeof(ui_cmd_t));
        }
        ctx->cmds = new_arr;
        ctx->cmd_cap = new_cap;
    }
    ui_cmd_t *cmd = &ctx->cmds[ctx->cmd_count++];
    memset(cmd, 0, sizeof(*cmd));
    return cmd;
}

static ui_rect_t shadow_bounds_for_node(const ui_ctx_t *ctx, ui_rect_t r, uint8_t elev)
{
    int32_t spread = 0;
    int32_t bottom = 0;
    if (elev == 1u) {
        spread = ui_max_i32(6, ui_dp_to_px(6, ctx->scale_pct));
        bottom = ui_max_i32(8, ui_dp_to_px(8, ctx->scale_pct));
    } else {
        spread = ui_max_i32(14, ui_dp_to_px(14, ctx->scale_pct));
        bottom = ui_max_i32(20, ui_dp_to_px(20, ctx->scale_pct));
    }
    return (ui_rect_t){
        ui_clamp_i32_from_i64((int64_t)r.x - (int64_t)spread),
        ui_clamp_i32_from_i64((int64_t)r.y - (int64_t)spread),
        ui_sat_nonneg_i32((int64_t)r.w + (int64_t)spread * 2),
        ui_sat_nonneg_i32((int64_t)r.h + (int64_t)spread + (int64_t)bottom)
    };
}

static void emit_node_cmds(ui_ctx_t *ctx, const ui_node_t *n, ui_rect_t parent_clip)
{
    if (!n) return;

    /* Shadow is drawn BEFORE clipping to node rect so drop shadow is not self-clipped */
    if (n->style.elevation > 0u && !ui_rect_is_empty(n->rect)) {
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = UI_CMD_SHADOW;
            c->rect = n->rect;
            c->clip_rect = parent_clip;
            c->bounds = ui_rect_intersect(shadow_bounds_for_node(ctx, n->rect, n->style.elevation),
                                          parent_clip);
            c->radius_px = n->radius_px;
            c->elevation = (n->style.elevation >= 2u) ? 2u : 1u;
            c->dark_shadow = ctx->theme_dark;
            c->hash = compute_cmd_hash(c);
        }
    }

    bool pushed_clip = false;
    if (n->style.clip) {
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = UI_CMD_CLIP_PUSH;
            c->rect = n->rect;
            c->clip_rect = n->clip_rect;
            c->bounds = n->clip_rect;
            c->radius_px = n->radius_px;
            c->hash = compute_cmd_hash(c);
            pushed_clip = true;
        }
    }

    ui_rect_t active_clip = n->style.clip ? n->clip_rect : parent_clip;

    /* Background fill */
    if (n->style.bg_argb != 0u && !ui_rect_is_empty(n->rect)) {
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = (n->radius_px > 0) ? UI_CMD_FILL_RRECT : UI_CMD_FILL_RECT;
            c->rect = n->rect;
            c->clip_rect = active_clip;
            c->bounds = ui_rect_intersect(n->rect, active_clip);
            c->radius_px = n->radius_px;
            c->color_argb = n->style.bg_argb;
            c->hash = compute_cmd_hash(c);
        }
    }

    /* MD3 static state layer */
    if ((n->style.flags & UI_FLAG_STATE_LAYER) != 0u &&
        (n->style.flags & UI_FLAG_DISABLED) == 0u &&
        !ui_rect_is_empty(n->rect)) {
        uint8_t alpha = 0u;
        if (n->interact.active) {
            alpha = (uint8_t)UI_STATE_ALPHA_PRESSED;
        } else if (n->interact.focused) {
            alpha = (uint8_t)UI_STATE_ALPHA_FOCUS;
        } else if (n->interact.hovered) {
            alpha = (uint8_t)UI_STATE_ALPHA_HOVER;
        }
        if (alpha > 0u) {
            ui_cmd_t *c = push_cmd(ctx);
            if (c) {
                c->kind = UI_CMD_STATE_LAYER;
                c->rect = n->rect;
                c->clip_rect = active_clip;
                c->bounds = ui_rect_intersect(n->rect, active_clip);
                c->radius_px = n->radius_px;
                c->color_argb = n->style.state_layer_argb
                    ? n->style.state_layer_argb
                    : (ctx->theme ? ctx->theme->on_surface : 0xFFFFFFFFu);
                c->state_alpha = alpha;
                c->hash = compute_cmd_hash(c);
            }
        }
    }

    /* Border stroke */
    if (n->style.border_argb != 0u && n->border_w_px > 0 && !ui_rect_is_empty(n->rect)) {
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = UI_CMD_STROKE_RRECT;
            c->rect = n->rect;
            c->clip_rect = active_clip;
            c->bounds = ui_rect_intersect(n->rect, active_clip);
            c->radius_px = n->radius_px;
            c->color_argb = n->style.border_argb;
            c->border_w_px = n->border_w_px;
            c->hash = compute_cmd_hash(c);
        }
    }

    /* Leaf payloads */
    if (n->kind == UI_NODE_TEXT && n->text_lines && n->text_line_count > 0u) {
        int32_t avail_w = ui_max_i32(0, n->rect.w - n->pad_l - n->pad_r);
        int32_t base_x = ui_sat_add_i32(n->rect.x, n->pad_l);
        int32_t cur_y = ui_sat_add_i32(n->rect.y, n->pad_t);
        for (uint32_t i = 0; i < n->text_line_count; i++) {
            const ui_text_line_t *tl = &n->text_lines[i];
            if (tl->text && tl->len > 0u) {
                int32_t lx = base_x;
                if (n->text_style.text_align == UI_ALIGN_CENTER && avail_w > tl->width_px) {
                    lx = ui_sat_add_i32(base_x, (avail_w - tl->width_px) / 2);
                } else if (n->text_style.text_align == UI_ALIGN_END && avail_w > tl->width_px) {
                    lx = ui_sat_add_i32(base_x, avail_w - tl->width_px);
                }
                ui_rect_t lr = { lx, cur_y, ui_max_i32(1, tl->width_px), n->text_line_h_px };
                ui_cmd_t *c = push_cmd(ctx);
                if (c) {
                    c->kind = UI_CMD_TEXT;
                    c->rect = lr;
                    c->clip_rect = active_clip;
                    c->bounds = ui_rect_intersect(lr, active_clip);
                    c->color_argb = n->text_style.color_argb
                        ? n->text_style.color_argb
                        : (ctx->theme ? ctx->theme->on_surface : 0xFFFFFFFFu);
                    c->text = tl->text;
                    c->font_family = n->text_style.monospace
                        ? GFX_FONT_FAMILY_MONO
                        : n->text_style.family;
                    c->font_size_px = n->text_size_px;
                    c->hash = compute_cmd_hash(c);
                }
            }
            cur_y = ui_sat_add_i32(cur_y, n->text_line_h_px);
        }
    } else if (n->kind == UI_NODE_ICON && !ui_rect_is_empty(n->rect)) {
        int32_t sz = ui_max_i32(1, ui_dp_to_px(n->icon_size_dp, ctx->scale_pct));
        ui_rect_t ir = {
            ui_sat_add_i32(n->rect.x, n->pad_l),
            ui_sat_add_i32(n->rect.y, n->pad_t),
            sz,
            sz
        };
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = UI_CMD_ICON;
            c->rect = ir;
            c->clip_rect = active_clip;
            c->bounds = ui_rect_intersect(ir, active_clip);
            c->color_argb = n->icon_tint_argb
                ? n->icon_tint_argb
                : (ctx->theme ? ctx->theme->on_surface : 0xFFFFFFFFu);
            c->icon_id = n->icon_id;
            c->icon_size_px = sz;
            c->hash = compute_cmd_hash(c);
        }
    } else if (n->kind == UI_NODE_CANVAS && n->canvas_draw_cb && !ui_rect_is_empty(n->rect)) {
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = UI_CMD_CUSTOM_CANVAS;
            c->rect = n->rect;
            c->clip_rect = active_clip;
            c->bounds = ui_rect_intersect(n->rect, active_clip);
            c->canvas_draw_cb = n->canvas_draw_cb;
            c->canvas_user_data = n->canvas_user_data;
            c->canvas_version = n->canvas_version;
            c->interact = n->interact;
            c->interact.rect = n->rect;
            c->dynamic_dirty = (n->canvas_version == 0u);
            c->hash = compute_cmd_hash(c);
        }
    }

    for (ui_node_t *child = n->first_child; child; child = child->next_sibling) {
        emit_node_cmds(ctx, child, active_clip);
    }

    if (pushed_clip) {
        ui_cmd_t *c = push_cmd(ctx);
        if (c) {
            c->kind = UI_CMD_CLIP_POP;
            c->bounds = (ui_rect_t){ 0, 0, 0, 0 };
            c->hash = compute_cmd_hash(c);
        }
    }
}

/* ── Dirty-Rect Accumulator & Coalescing (<= 16) ─────────────────── */

static bool rects_touch_or_overlap(ui_rect_t a, ui_rect_t b)
{
    int64_t ax0 = (int64_t)a.x - 1;
    int64_t ay0 = (int64_t)a.y - 1;
    int64_t ax1 = (int64_t)a.x + (int64_t)a.w + 1;
    int64_t ay1 = (int64_t)a.y + (int64_t)a.h + 1;
    int64_t bx0 = (int64_t)b.x;
    int64_t by0 = (int64_t)b.y;
    int64_t bx1 = (int64_t)b.x + (int64_t)b.w;
    int64_t by1 = (int64_t)b.y + (int64_t)b.h;
    return !(ax1 <= bx0 || bx1 <= ax0 || ay1 <= by0 || by1 <= ay0);
}

static int64_t rect_area(ui_rect_t r)
{
    if (ui_rect_is_empty(r)) return 0;
    return (int64_t)r.w * (int64_t)r.h;
}

static void add_dirty_rect(ui_ctx_t *ctx, ui_rect_t r)
{
    ui_rect_t vp = { 0, 0, ui_max_i32(0, ctx->viewport_w), ui_max_i32(0, ctx->viewport_h) };
    r = ui_rect_intersect(r, vp);
    if (ui_rect_is_empty(r)) return;

    /* Merge iteratively with any overlapping or 1px-adjacent existing dirty rect */
    bool merged = true;
    while (merged) {
        merged = false;
        for (uint32_t i = 0; i < ctx->dirty_count; i++) {
            if (rects_touch_or_overlap(ctx->dirty_rects[i], r)) {
                r = ui_rect_union(ctx->dirty_rects[i], r);
                ctx->dirty_rects[i] = ctx->dirty_rects[ctx->dirty_count - 1u];
                ctx->dirty_count--;
                merged = true;
                break;
            }
        }
    }

    if (ctx->dirty_count < UI_MAX_DIRTY_RECTS) {
        ctx->dirty_rects[ctx->dirty_count++] = r;
        return;
    }

    /* Exceeds 16: include r temporarily in a 17-slot array and merge min-area-growth pair */
    ui_rect_t tmp[UI_MAX_DIRTY_RECTS + 1u];
    for (uint32_t i = 0; i < UI_MAX_DIRTY_RECTS; i++) tmp[i] = ctx->dirty_rects[i];
    tmp[UI_MAX_DIRTY_RECTS] = r;

    uint32_t best_a = 0u, best_b = 1u;
    int64_t best_delta = INT64_MAX;
    for (uint32_t i = 0; i <= UI_MAX_DIRTY_RECTS; i++) {
        for (uint32_t j = i + 1u; j <= UI_MAX_DIRTY_RECTS; j++) {
            ui_rect_t u = ui_rect_union(tmp[i], tmp[j]);
            int64_t delta = rect_area(u) - rect_area(tmp[i]) - rect_area(tmp[j]);
            if (delta < best_delta) {
                best_delta = delta;
                best_a = i;
                best_b = j;
            }
        }
    }

    tmp[best_a] = ui_rect_union(tmp[best_a], tmp[best_b]);
    tmp[best_b] = tmp[UI_MAX_DIRTY_RECTS];
    for (uint32_t i = 0; i < UI_MAX_DIRTY_RECTS; i++) ctx->dirty_rects[i] = tmp[i];
    ctx->dirty_count = UI_MAX_DIRTY_RECTS;
}

void ui_render_build_cmds_and_diff(ui_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->cmds = NULL;
    ctx->cmd_count = 0u;
    ctx->cmd_cap = 0u;
    ctx->dirty_count = 0u;

    ui_rect_t vp = { 0, 0, ui_max_i32(0, ctx->viewport_w), ui_max_i32(0, ctx->viewport_h) };
    if (ctx->root) {
        emit_node_cmds(ctx, ctx->root, vp);
    }

    bool full = ctx->force_full_repaint ||
                ctx->arena.oom ||
                (ctx->cmd_count > ctx->max_cmd_snaps) ||
                (!ctx->prev_snaps);

    if (full) {
        if (!ui_rect_is_empty(vp)) {
            ctx->dirty_rects[0] = vp;
            ctx->dirty_count = 1u;
        }
        ctx->force_full_repaint = false;
    } else {
        uint32_t n_max = (ctx->cmd_count > ctx->prev_snap_count)
            ? ctx->cmd_count
            : ctx->prev_snap_count;
        for (uint32_t i = 0; i < n_max; i++) {
            bool has_curr = (i < ctx->cmd_count);
            bool has_prev = (i < ctx->prev_snap_count);

            if (has_curr && has_prev) {
                const ui_cmd_t *cc = &ctx->cmds[i];
                const ui_cmd_snap_t *ps = &ctx->prev_snaps[i];
                if (!cc->dynamic_dirty &&
                    cc->hash == ps->hash &&
                    ui_rect_eq(cc->bounds, ps->bounds)) {
                    continue;
                }
                add_dirty_rect(ctx, ps->bounds);
                add_dirty_rect(ctx, cc->bounds);
            } else if (has_curr) {
                add_dirty_rect(ctx, ctx->cmds[i].bounds);
            } else if (has_prev) {
                add_dirty_rect(ctx, ctx->prev_snaps[i].bounds);
            }
        }
    }

    /* Update previous frame snapshots */
    if (ctx->prev_snaps) {
        if (ctx->cmd_count <= ctx->max_cmd_snaps) {
            for (uint32_t i = 0; i < ctx->cmd_count; i++) {
                ctx->prev_snaps[i].hash = ctx->cmds[i].hash;
                ctx->prev_snaps[i].bounds = ctx->cmds[i].bounds;
            }
            ctx->prev_snap_count = ctx->cmd_count;
        } else {
            ctx->prev_snap_count = 0u;
            ctx->force_full_repaint = true;
        }
    }
}

/* ── Clipped Rasterization & Rounded-Clip Corner Safety ──────────── */

typedef struct ui_clip_frame {
    ui_rect_t rect;
    int32_t   radius_px;
} ui_clip_frame_t;

static bool dirty_hits_rounded_corner(ui_rect_t dr, ui_rect_t clip, int32_t r)
{
    if (r <= 0 || ui_rect_is_empty(dr) || ui_rect_is_empty(clip)) return false;
    int32_t max_r = ui_min_i32(clip.w / 2, clip.h / 2);
    if (r > max_r) r = max_r;
    if (r <= 0) return false;

    ui_rect_t corners[4] = {
        { clip.x, clip.y, r, r },
        { clip.x + clip.w - r, clip.y, r, r },
        { clip.x, clip.y + clip.h - r, r, r },
        { clip.x + clip.w - r, clip.y + clip.h - r, r, r }
    };
    for (int i = 0; i < 4; i++) {
        if (!ui_rect_is_empty(ui_rect_intersect(dr, corners[i]))) {
            return true;
        }
    }
    return false;
}

static void execute_cmd(gfx_surface_t *surface,
                        const ui_cmd_t *c,
                        ui_rect_t dr,
                        const ui_clip_frame_t *active_clip)
{
    ui_rect_t eff_rect = ui_rect_intersect(dr, active_clip->rect);
    if (ui_rect_is_empty(eff_rect)) return;

    if (active_clip->radius_px > 0 &&
        dirty_hits_rounded_corner(dr, active_clip->rect, active_clip->radius_px)) {
        gfx_set_rounded_clip(surface,
                             active_clip->rect.x,
                             active_clip->rect.y,
                             active_clip->rect.w,
                             active_clip->rect.h,
                             active_clip->radius_px);
    } else {
        gfx_set_clip_rect(surface, eff_rect.x, eff_rect.y, eff_rect.w, eff_rect.h);
    }

    switch (c->kind) {
    case UI_CMD_SHADOW: {
        gfx_elevation_t elev = (c->elevation >= 2u) ? GFX_ELEVATION_2 : GFX_ELEVATION_1;
        gfx_m3_draw_shadow(surface, c->rect.x, c->rect.y, c->rect.w, c->rect.h,
                           c->radius_px, elev, c->dark_shadow);
        break;
    }
    case UI_CMD_FILL_RECT:
        gfx_m3_fill_rect(surface, c->rect.x, c->rect.y, c->rect.w, c->rect.h, c->color_argb);
        break;
    case UI_CMD_FILL_RRECT:
        gfx_m3_fill_rrect(surface, c->rect.x, c->rect.y, c->rect.w, c->rect.h,
                          c->radius_px, c->color_argb);
        break;
    case UI_CMD_STROKE_RRECT:
        gfx_m3_stroke_rrect(surface, c->rect.x, c->rect.y, c->rect.w, c->rect.h,
                            c->radius_px, c->border_w_px, c->color_argb);
        break;
    case UI_CMD_STATE_LAYER:
        gfx_m3_draw_state_layer(surface, c->rect.x, c->rect.y, c->rect.w, c->rect.h,
                                c->radius_px, c->color_argb, c->state_alpha);
        break;
    case UI_CMD_TEXT:
        if (c->text) {
            gfx_font_face_t *primary = gfx_font_default(c->font_family);
            gfx_font_face_t *fallback = (c->font_family == GFX_FONT_FAMILY_CJK)
                ? gfx_font_default(GFX_FONT_FAMILY_SANS)
                : gfx_font_default(GFX_FONT_FAMILY_CJK);
            if (primary || fallback) {
                gfx_font_draw_text(surface, primary ? primary : fallback, fallback,
                                   (uint16_t)c->font_size_px, c->text, c->rect.x, c->rect.y,
                                   c->color_argb);
            }
        }
        break;
    case UI_CMD_ICON:
        gfx_draw_icon(surface, c->icon_id, c->rect.x, c->rect.y,
                      c->icon_size_px, c->color_argb);
        break;
    case UI_CMD_CUSTOM_CANVAS:
        if (c->canvas_draw_cb) {
            c->canvas_draw_cb(surface, c->rect, &c->interact, c->canvas_user_data);
        }
        break;
    case UI_CMD_CLIP_PUSH:
    case UI_CMD_CLIP_POP:
        break;
    }

    gfx_clear_clip(surface);
}

void ui_render_rects(const ui_ctx_t *ctx,
                     gfx_surface_t *surface,
                     const ui_rect_t *rects,
                     uint32_t rect_count)
{
    if (!ctx || !surface || !surface->pixels || !rects || rect_count == 0u) return;
    if (!ctx->cmds || ctx->cmd_count == 0u) return;

    ui_rect_t surf_rect = { 0, 0, surface->width, surface->height };

    for (uint32_t ri = 0; ri < rect_count; ri++) {
        ui_rect_t dr = ui_rect_intersect(rects[ri], surf_rect);
        if (ui_rect_is_empty(dr)) continue;

        ui_clip_frame_t clip_stack[UI_MAX_CLIP_DEPTH];
        uint32_t clip_depth = 1u;
        clip_stack[0].rect = surf_rect;
        clip_stack[0].radius_px = 0;

        for (uint32_t ci = 0; ci < ctx->cmd_count; ci++) {
            const ui_cmd_t *c = &ctx->cmds[ci];

            /* Invariant: CLIP_PUSH / CLIP_POP are NEVER culled by dirty rect */
            if (c->kind == UI_CMD_CLIP_PUSH) {
                if (clip_depth < UI_MAX_CLIP_DEPTH) {
                    const ui_clip_frame_t *top = &clip_stack[clip_depth - 1u];
                    ui_clip_frame_t next;
                    next.rect = ui_rect_intersect(top->rect, c->rect);
                    /* Preserve rounded radius if this clip defines one, else inherit */
                    if (c->radius_px > 0) {
                        next.radius_px = c->radius_px;
                    } else if (ui_rect_eq(next.rect, top->rect)) {
                        next.radius_px = top->radius_px;
                    } else {
                        next.radius_px = 0;
                    }
                    clip_stack[clip_depth++] = next;
                }
                continue;
            }
            if (c->kind == UI_CMD_CLIP_POP) {
                if (clip_depth > 1u) clip_depth--;
                continue;
            }

            if (ui_rect_is_empty(ui_rect_intersect(c->bounds, dr))) {
                continue;
            }

            execute_cmd(surface, c, dr, &clip_stack[clip_depth - 1u]);
        }
    }
}

void ui_render(const ui_ctx_t *ctx, gfx_surface_t *surface)
{
    if (!ctx || !surface || ctx->dirty_count == 0u) return;
    ui_render_rects(ctx, surface, ctx->dirty_rects, ctx->dirty_count);
}
