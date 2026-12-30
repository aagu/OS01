/* libui/src/ui_layout.c — Pure-integer 3-pass Flexbox layout engine & UTF-8/CJK text wrap.
 *
 * Zero floating-point arithmetic. All intermediate sums/products use int64_t
 * with saturation to [0, INT32_MAX]. Deterministic across x86_64 and aarch64.
 */
#include "ui_internal.h"

#include <gfx_font.h>
#include <string.h>

/* ── Text Measurement Helpers (O(1) per codepoint) ───────────────── */

static int32_t measure_codepoint_px(const ui_ctx_t *ctx,
                                    const ui_text_style_t *ts,
                                    int32_t size_px,
                                    uint32_t cp,
                                    gfx_font_face_t *primary,
                                    gfx_font_face_t *fallback)
{
    if (ctx->text_measure) {
        int32_t adv = ctx->text_measure(cp, size_px, ts->monospace, ctx->text_measure_user);
        return (adv > 0) ? adv : 0;
    }

    gfx_glyph_view_t glyph;
    if (primary && gfx_font_get_glyph(primary, (uint16_t)size_px, cp, &glyph)) {
        return ui_max_i32(0, glyph.advance);
    }
    if (fallback && fallback != primary &&
        gfx_font_get_glyph(fallback, (uint16_t)size_px, cp, &glyph)) {
        return ui_max_i32(0, glyph.advance);
    }

    /* Deterministic fallback when no font face is loaded */
    if (cp >= 0x2E80u) {
        return ui_max_i32(1, size_px);
    }
    return ui_max_i32(1, (size_px + 1) / 2);
}

static int32_t resolve_text_line_height(const ui_ctx_t *ctx,
                                        const ui_text_style_t *ts,
                                        int32_t size_px,
                                        gfx_font_face_t *primary)
{
    if (size_px < 1) size_px = 1;
    if (!ctx->text_measure && primary) {
        gfx_font_metrics_t m;
        if (gfx_font_get_metrics(primary, (uint16_t)size_px, &m) && m.line_height > 0) {
            return m.line_height;
        }
    }
    (void)ts;
    int32_t lh = (int32_t)(((int64_t)size_px * 12 + 5) / 10);
    return ui_max_i32(size_px, lh);
}

static void resolve_text_faces(const ui_ctx_t *ctx,
                               const ui_text_style_t *ts,
                               gfx_font_face_t **out_primary,
                               gfx_font_face_t **out_fallback)
{
    if (ctx->text_measure) {
        *out_primary = NULL;
        *out_fallback = NULL;
        return;
    }
    gfx_font_family_t fam = ts->monospace ? GFX_FONT_FAMILY_MONO : ts->family;
    *out_primary = gfx_font_default(fam);
    *out_fallback = (fam == GFX_FONT_FAMILY_CJK)
        ? gfx_font_default(GFX_FONT_FAMILY_SANS)
        : gfx_font_default(GFX_FONT_FAMILY_CJK);
}

static int32_t measure_text_single_line(const ui_ctx_t *ctx,
                                        const ui_text_style_t *ts,
                                        int32_t size_px,
                                        const char *utf8)
{
    if (!utf8 || utf8[0] == '\0') return 0;
    gfx_font_face_t *primary = NULL;
    gfx_font_face_t *fallback = NULL;
    resolve_text_faces(ctx, ts, &primary, &fallback);

    int64_t max_w = 0;
    int64_t cur_w = 0;
    const char *p = utf8;
    while (*p != '\0') {
        uint32_t cp = gfx_utf8_decode(&p);
        if (cp == '\n') {
            if (cur_w > max_w) max_w = cur_w;
            cur_w = 0;
            continue;
        }
        if (cp == '\r') continue;
        cur_w += (int64_t)measure_codepoint_px(ctx, ts, size_px, cp, primary, fallback);
    }
    if (cur_w > max_w) max_w = cur_w;
    return ui_sat_nonneg_i32(max_w);
}

/* ── Metric Conversion & Clamping ────────────────────────────────── */

static int32_t clamp_min_max(int32_t val, int32_t min_px, int32_t max_px)
{
    if (val < 0) val = 0;
    if (min_px > 0 && val < min_px) val = min_px;
    if (max_px > 0 && val > max_px) val = max_px;
    return val;
}

static int32_t resolve_percent_px(int32_t avail_px, int32_t bps)
{
    if (avail_px <= 0 || bps <= 0) return 0;
    if (bps > 10000) bps = 10000;
    int64_t v = ((int64_t)avail_px * (int64_t)bps + 5000) / 10000;
    return ui_sat_nonneg_i32(v);
}

static void prepare_node_metrics(const ui_ctx_t *ctx, ui_node_t *n)
{
    uint32_t s = ctx->scale_pct;
    n->pad_l = ui_max_i32(0, ui_dp_to_px(n->style.padding.left, s));
    n->pad_r = ui_max_i32(0, ui_dp_to_px(n->style.padding.right, s));
    n->pad_t = ui_max_i32(0, ui_dp_to_px(n->style.padding.top, s));
    n->pad_b = ui_max_i32(0, ui_dp_to_px(n->style.padding.bottom, s));
    n->gap_px = ui_max_i32(0, ui_dp_to_px(n->style.gap_dp, s));
    n->cross_gap_px = (n->style.cross_gap_dp > 0)
        ? ui_dp_to_px(n->style.cross_gap_dp, s)
        : n->gap_px;

    n->min_w_px = ui_max_i32(0, ui_dp_to_px(n->style.min_w_dp, s));
    n->max_w_px = ui_max_i32(0, ui_dp_to_px(n->style.max_w_dp, s));
    if (n->max_w_px > 0 && n->min_w_px > n->max_w_px) {
        n->max_w_px = n->min_w_px;
    }

    n->min_h_px = ui_max_i32(0, ui_dp_to_px(n->style.min_h_dp, s));
    n->max_h_px = ui_max_i32(0, ui_dp_to_px(n->style.max_h_dp, s));
    if (n->max_h_px > 0 && n->min_h_px > n->max_h_px) {
        n->max_h_px = n->min_h_px;
    }

    n->radius_px = ui_max_i32(0, ui_dp_to_px(n->style.radius_dp, s));
    n->border_w_px = (n->style.border_w_dp > 0)
        ? ui_max_i32(1, ui_dp_to_px(n->style.border_w_dp, s))
        : 0;

    if (n->kind == UI_NODE_TEXT) {
        int32_t dp = (n->text_style.size_dp > 0) ? n->text_style.size_dp : UI_TEXT_BODY;
        n->text_size_px = ui_max_i32(1, ui_dp_to_px(dp, s));
    }

    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        prepare_node_metrics(ctx, c);
    }
}

/* ── Pass 1: Bottom-up Intrinsic Width (measure_x) ───────────────── */

static void pass1_measure_x(const ui_ctx_t *ctx, ui_node_t *n)
{
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        pass1_measure_x(ctx, c);
    }

    int64_t pad_x = (int64_t)n->pad_l + (int64_t)n->pad_r;
    int64_t intrinsic_w = 0;

    switch (n->kind) {
    case UI_NODE_TEXT: {
        int32_t tw = measure_text_single_line(ctx, &n->text_style, n->text_size_px, n->text_utf8);
        intrinsic_w = (int64_t)tw + pad_x;
        break;
    }
    case UI_NODE_ICON: {
        int32_t sz = ui_max_i32(0, ui_dp_to_px(n->icon_size_dp, ctx->scale_pct));
        intrinsic_w = (int64_t)sz + pad_x;
        break;
    }
    case UI_NODE_RECT:
    case UI_NODE_CANVAS:
    case UI_NODE_SPACER:
        intrinsic_w = pad_x;
        break;
    case UI_NODE_BOX:
        if (n->child_count == 0u) {
            intrinsic_w = pad_x;
        } else if (n->style.dir == UI_DIR_ROW && !n->style.wrap) {
            int64_t sum = 0;
            uint32_t flow_cnt = 0u;
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                sum += (int64_t)c->fit_w;
                flow_cnt++;
            }
            if (flow_cnt > 1u) {
                sum += (int64_t)n->gap_px * (int64_t)(flow_cnt - 1u);
            }
            intrinsic_w = sum + pad_x;
        } else {
            int64_t mx = 0;
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                if ((int64_t)c->fit_w > mx) mx = (int64_t)c->fit_w;
            }
            intrinsic_w = mx + pad_x;
        }
        break;
    }

    int32_t w = 0;
    if (n->style.w.kind == UI_SIZE_KIND_FIXED) {
        w = ui_max_i32(0, ui_dp_to_px(n->style.w.value, ctx->scale_pct));
    } else if (n->style.w.kind == UI_SIZE_KIND_PERCENT) {
        /* Percent inside a Fit parent contributes min_w (0 if unconstrained) */
        w = n->min_w_px;
    } else {
        w = ui_sat_nonneg_i32(intrinsic_w);
    }

    n->fit_w = clamp_min_max(w, n->min_w_px, n->max_w_px);
}

/* ── Pure-Integer Grow Iterative Freeze & Deterministic Shrink ───── */

static void distribute_axis_flex(int32_t inner_avail,
                                 int32_t gap_px,
                                 bool allow_shrink,
                                 uint32_t count,
                                 int32_t *sizes,
                                 const int32_t *mins,
                                 const int32_t *maxs,
                                 const int32_t *grow_weights,
                                 uint8_t *frozen)
{
    if (count == 0u) return;

    int64_t total_gaps = (count > 1u) ? ((int64_t)gap_px * (int64_t)(count - 1u)) : 0;
    int64_t sum = 0;
    uint32_t grow_count = 0u;
    for (uint32_t i = 0; i < count; i++) {
        sum += (int64_t)sizes[i];
        if (grow_weights[i] > 0) {
            frozen[i] = 0u;
            grow_count++;
        } else {
            frozen[i] = 1u;
        }
    }

    int64_t rem = (int64_t)inner_avail - sum - total_gaps;

    /* Positive remainder: iterative freeze distribution among Grow items */
    if (rem > 0 && grow_count > 0u) {
        for (uint32_t iter = 0; iter < count && rem > 0; iter++) {
            int64_t total_w = 0;
            for (uint32_t i = 0; i < count; i++) {
                if (!frozen[i]) total_w += (int64_t)grow_weights[i];
            }
            if (total_w <= 0) break;

            bool any_frozen = false;
            for (uint32_t i = 0; i < count; i++) {
                if (frozen[i]) continue;
                int64_t share = (rem * (int64_t)grow_weights[i]) / total_w;
                int64_t cand = (int64_t)sizes[i] + share;
                if (maxs[i] > 0 && cand >= (int64_t)maxs[i]) {
                    int64_t used = (int64_t)maxs[i] - (int64_t)sizes[i];
                    if (used < 0) used = 0;
                    sizes[i] = maxs[i];
                    rem -= used;
                    frozen[i] = 1u;
                    any_frozen = true;
                }
            }

            if (!any_frozen) {
                int64_t distributed = 0;
                for (uint32_t i = 0; i < count; i++) {
                    if (frozen[i]) continue;
                    int64_t share = (rem * (int64_t)grow_weights[i]) / total_w;
                    sizes[i] = ui_sat_nonneg_i32((int64_t)sizes[i] + share);
                    distributed += share;
                }
                int64_t leftover = rem - distributed;
                for (uint32_t i = 0; i < count && leftover > 0; i++) {
                    if (frozen[i]) continue;
                    if (maxs[i] > 0 && sizes[i] >= maxs[i]) continue;
                    sizes[i] = ui_sat_add_i32(sizes[i], 1);
                    leftover--;
                }
                rem = 0;
                break;
            }
        }
        return;
    }

    /* Negative remainder: deterministic integer shrink respecting min bounds */
    if (rem < 0 && allow_shrink) {
        int64_t deficit = -rem;
        for (uint32_t i = 0; i < count; i++) {
            frozen[i] = (sizes[i] <= mins[i]) ? 1u : 0u;
        }
        for (uint32_t iter = 0; iter < count && deficit > 0; iter++) {
            int64_t total_shrink = 0;
            for (uint32_t i = 0; i < count; i++) {
                if (frozen[i]) continue;
                int64_t sh = (int64_t)sizes[i] - (int64_t)mins[i];
                if (sh > 0) total_shrink += sh;
                else frozen[i] = 1u;
            }
            if (total_shrink <= 0) break;

            if (deficit >= total_shrink) {
                for (uint32_t i = 0; i < count; i++) {
                    if (!frozen[i]) {
                        sizes[i] = mins[i];
                        frozen[i] = 1u;
                    }
                }
                break;
            }

            bool any_frozen = false;
            int64_t total_cut = 0;
            for (uint32_t i = 0; i < count; i++) {
                if (frozen[i]) continue;
                int64_t sh = (int64_t)sizes[i] - (int64_t)mins[i];
                int64_t cut = (deficit * sh) / total_shrink;
                if (cut >= sh) {
                    sizes[i] = mins[i];
                    total_cut += sh;
                    frozen[i] = 1u;
                    any_frozen = true;
                } else if (cut > 0) {
                    sizes[i] -= (int32_t)cut;
                    total_cut += cut;
                }
            }
            deficit -= total_cut;

            if (!any_frozen && deficit > 0) {
                for (uint32_t i = 0; i < count && deficit > 0; i++) {
                    if (frozen[i]) continue;
                    if (sizes[i] > mins[i]) {
                        sizes[i]--;
                        deficit--;
                    }
                }
                break;
            }
        }
    }
}

/* ── Pass 2: Top-down Width Resolution (resolve_x) ───────────────── */

static int32_t resolve_child_base_w(const ui_ctx_t *ctx,
                                    const ui_node_t *parent,
                                    const ui_node_t *c,
                                    int32_t inner_w)
{
    int32_t bw = 0;
    switch (c->style.w.kind) {
    case UI_SIZE_KIND_FIXED:
        bw = ui_max_i32(0, ui_dp_to_px(c->style.w.value, ctx->scale_pct));
        break;
    case UI_SIZE_KIND_PERCENT:
        bw = resolve_percent_px(inner_w, c->style.w.value);
        break;
    case UI_SIZE_KIND_GROW:
        bw = c->min_w_px;
        break;
    case UI_SIZE_KIND_FIT:
    default:
        bw = c->fit_w;
        /* Non-scrolling parent clamps Fit text to inner_w so Pass 3 can wrap it */
        if (c->kind == UI_NODE_TEXT && !parent->style.scroll_x && bw > inner_w) {
            bw = inner_w;
        }
        break;
    }
    return clamp_min_max(bw, c->min_w_px, c->max_w_px);
}

static void pass2_resolve_x(ui_ctx_t *ctx, ui_node_t *n)
{
    int32_t inner_w = ui_max_i32(0, n->rect.w - n->pad_l - n->pad_r);
    n->inner_w = inner_w;

    if (n->child_count == 0u) return;

    uint32_t cnt = 0u;
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        if (!c->is_overlay) cnt++;
    }
    ui_node_t **kids = NULL;
    if (cnt > 0u) {
        kids = (ui_node_t **)ui_arena_alloc(&ctx->arena, cnt * sizeof(ui_node_t *), 8u);
        if (!kids) return;
        uint32_t k = 0u;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (!c->is_overlay) kids[k++] = c;
        }
    }

    if (cnt == 0u) {
        /* Only overlay children present */
    } else if (n->style.dir == UI_DIR_ROW) {
        int32_t *sizes = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        int32_t *mins = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        int32_t *maxs = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        int32_t *weights = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        uint8_t *frozen = (uint8_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(uint8_t), 8u);
        if (!sizes || !mins || !maxs || !weights || !frozen) return;

        for (uint32_t i = 0; i < cnt; i++) {
            ui_node_t *c = kids[i];
            sizes[i] = resolve_child_base_w(ctx, n, c, inner_w);
            mins[i] = c->min_w_px;
            maxs[i] = c->max_w_px;
            weights[i] = (c->style.w.kind == UI_SIZE_KIND_GROW)
                ? ((c->style.w.value > 0) ? c->style.w.value : 1)
                : 0;
        }

        if (!n->style.wrap) {
            distribute_axis_flex(inner_w, n->gap_px, !n->style.scroll_x,
                                 cnt, sizes, mins, maxs, weights, frozen);
            for (uint32_t i = 0; i < cnt; i++) {
                kids[i]->rect.w = sizes[i];
            }
        } else {
            /* Wrap mode: partition children into lines stored in Arena */
            ui_wrap_line_t *lines = (ui_wrap_line_t *)ui_arena_alloc_zero(
                &ctx->arena, cnt * sizeof(ui_wrap_line_t), 8u);
            if (!lines) return;

            uint32_t line_cnt = 0u;
            uint32_t idx = 0u;
            while (idx < cnt) {
                uint32_t first = idx;
                int64_t line_w = (int64_t)sizes[idx];
                idx++;
                while (idx < cnt) {
                    int64_t next_w = line_w + (int64_t)n->gap_px + (int64_t)sizes[idx];
                    if (next_w > (int64_t)inner_w) break;
                    line_w = next_w;
                    idx++;
                }
                uint32_t lcount = idx - first;
                lines[line_cnt].first_idx = first;
                lines[line_cnt].count = lcount;
                lines[line_cnt].line_h = 0;
                line_cnt++;

                /* Distribute Grow/shrink independently per wrapped line */
                distribute_axis_flex(inner_w, n->gap_px, !n->style.scroll_x,
                                     lcount,
                                     sizes + first,
                                     mins + first,
                                     maxs + first,
                                     weights + first,
                                     frozen + first);
            }

            n->wrap_lines = lines;
            n->wrap_line_count = line_cnt;
            for (uint32_t i = 0; i < cnt; i++) {
                kids[i]->rect.w = sizes[i];
            }
        }
    } else {
        /* UI_DIR_COLUMN or UI_DIR_STACK */
        for (uint32_t i = 0; i < cnt; i++) {
            ui_node_t *c = kids[i];
            int32_t cw = 0;
            if (c->style.w.kind == UI_SIZE_KIND_GROW) {
                cw = inner_w;
            } else if (c->style.w.kind == UI_SIZE_KIND_FIXED) {
                cw = ui_max_i32(0, ui_dp_to_px(c->style.w.value, ctx->scale_pct));
            } else if (c->style.w.kind == UI_SIZE_KIND_PERCENT) {
                cw = resolve_percent_px(inner_w, c->style.w.value);
            } else {
                /* FIT */
                if (n->style.align == UI_ALIGN_STRETCH) {
                    cw = inner_w;
                } else {
                    cw = c->fit_w;
                    if (c->kind == UI_NODE_TEXT && !n->style.scroll_x && cw > inner_w) {
                        cw = inner_w;
                    }
                }
            }
            c->rect.w = clamp_min_max(cw, c->min_w_px, c->max_w_px);
        }
    }

    for (uint32_t i = 0; i < cnt; i++) {
        pass2_resolve_x(ctx, kids[i]);
    }
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        if (!c->is_overlay) continue;
        int32_t avail_w = ui_max_i32(0, ctx->viewport_w - c->overlay_x_px);
        int32_t cw = 0;
        if (c->style.w.kind == UI_SIZE_KIND_GROW) {
            cw = avail_w;
        } else if (c->style.w.kind == UI_SIZE_KIND_FIXED) {
            cw = ui_max_i32(0, ui_dp_to_px(c->style.w.value, ctx->scale_pct));
        } else if (c->style.w.kind == UI_SIZE_KIND_PERCENT) {
            cw = resolve_percent_px(ctx->viewport_w, c->style.w.value);
        } else {
            cw = ui_min_i32(c->fit_w, avail_w);
        }
        c->rect.w = clamp_min_max(cw, c->min_w_px, c->max_w_px);
        pass2_resolve_x(ctx, c);
    }
}

/* ── Pass 3a: O(N) UTF-8/CJK Text Wrapping into NUL-terminated Arena Lines ── */

static void emit_wrapped_line(ui_ctx_t *ctx,
                              ui_text_line_t **lines_ptr,
                              uint32_t *line_count,
                              uint32_t *line_cap,
                              const char *start,
                              size_t byte_len,
                              int32_t width_px)
{
    if (*line_count >= *line_cap) {
        uint32_t new_cap = (*line_cap == 0u) ? 8u : (*line_cap * 2u);
        ui_text_line_t *new_arr = (ui_text_line_t *)ui_arena_alloc(
            &ctx->arena, new_cap * sizeof(ui_text_line_t), 8u);
        if (!new_arr) return;
        if (*lines_ptr && *line_count > 0u) {
            memcpy(new_arr, *lines_ptr, (*line_count) * sizeof(ui_text_line_t));
        }
        *lines_ptr = new_arr;
        *line_cap = new_cap;
    }

    char *copy = ui_arena_strndup(&ctx->arena, start, byte_len);
    if (!copy) return;

    ui_text_line_t *slot = &(*lines_ptr)[*line_count];
    slot->text = copy;
    slot->len = (uint32_t)byte_len;
    slot->width_px = width_px;
    (*line_count)++;
}

static void apply_ellipsis_to_line(ui_ctx_t *ctx,
                                   const ui_text_style_t *ts,
                                   int32_t size_px,
                                   int32_t avail_w,
                                   gfx_font_face_t *primary,
                                   gfx_font_face_t *fallback,
                                   ui_text_line_t *line)
{
    if (!line || !line->text) return;
    int32_t dot_w = measure_codepoint_px(ctx, ts, size_px, '.', primary, fallback);
    int32_t ell_w = ui_sat_mul_i32(dot_w, 3);
    if (avail_w <= 0 || ell_w > avail_w) return;

    int32_t budget = avail_w - ell_w;
    int64_t acc = 0;
    const char *p = line->text;
    const char *keep_end = p;
    while (*p != '\0') {
        const char *cp_start = p;
        uint32_t cp = gfx_utf8_decode(&p);
        int32_t adv = measure_codepoint_px(ctx, ts, size_px, cp, primary, fallback);
        if (acc + (int64_t)adv > (int64_t)budget) {
            keep_end = cp_start;
            break;
        }
        acc += (int64_t)adv;
        keep_end = p;
    }

    size_t prefix_len = (size_t)(keep_end - line->text);
    char *buf = (char *)ui_arena_alloc(&ctx->arena, prefix_len + 4u, 1u);
    if (!buf) return;
    if (prefix_len > 0u) memcpy(buf, line->text, prefix_len);
    buf[prefix_len] = '.';
    buf[prefix_len + 1u] = '.';
    buf[prefix_len + 2u] = '.';
    buf[prefix_len + 3u] = '\0';

    line->text = buf;
    line->len = (uint32_t)(prefix_len + 3u);
    line->width_px = ui_sat_nonneg_i32(acc + (int64_t)ell_w);
}

static void wrap_text_node(ui_ctx_t *ctx, ui_node_t *n)
{
    gfx_font_face_t *primary = NULL;
    gfx_font_face_t *fallback = NULL;
    resolve_text_faces(ctx, &n->text_style, &primary, &fallback);

    n->text_line_h_px = resolve_text_line_height(ctx, &n->text_style, n->text_size_px, primary);
    int32_t avail_w = ui_max_i32(0, n->rect.w - n->pad_l - n->pad_r);

    ui_text_line_t *lines = NULL;
    uint32_t line_count = 0u;
    uint32_t line_cap = 0u;

    const char *s = n->text_utf8 ? n->text_utf8 : "";
    if (s[0] == '\0') {
        emit_wrapped_line(ctx, &lines, &line_count, &line_cap, "", 0u, 0);
        n->text_lines = lines;
        n->text_line_count = line_count;
        return;
    }

    bool do_wrap = n->text_style.wrap && avail_w > 0;
    bool truncated = false;
    uint32_t max_lines = n->text_style.max_lines;

    const char *p = s;
    const char *line_start = p;
    int64_t line_w = 0;

    const char *last_space_end = NULL;     /* byte after last breakable ASCII space */
    const char *last_space_before = NULL;  /* byte before last breakable ASCII space */
    int64_t     last_space_w = 0;          /* width up to last_space_before */

    while (*p != '\0') {
        const char *cp_start = p;
        uint32_t cp = gfx_utf8_decode(&p);
        const char *cp_end = p;

        if (cp == '\r') continue;

        if (cp == '\n') {
            emit_wrapped_line(ctx, &lines, &line_count, &line_cap,
                              line_start, (size_t)(cp_start - line_start),
                              ui_sat_nonneg_i32(line_w));
            if (max_lines > 0u && line_count >= max_lines && *p != '\0') {
                truncated = true;
                break;
            }
            line_start = cp_end;
            line_w = 0;
            last_space_end = NULL;
            last_space_before = NULL;
            last_space_w = 0;
            continue;
        }

        int32_t adv = measure_codepoint_px(ctx, &n->text_style, n->text_size_px,
                                           cp, primary, fallback);

        if (do_wrap && line_w > 0 && line_w + (int64_t)adv > (int64_t)avail_w) {
            if (last_space_before && last_space_before > line_start) {
                emit_wrapped_line(ctx, &lines, &line_count, &line_cap,
                                  line_start, (size_t)(last_space_before - line_start),
                                  ui_sat_nonneg_i32(last_space_w));
                if (max_lines > 0u && line_count >= max_lines) {
                    truncated = true;
                    break;
                }
                /* Restart scanning from after the space */
                p = last_space_end;
                line_start = p;
                line_w = 0;
                last_space_end = NULL;
                last_space_before = NULL;
                last_space_w = 0;
                continue;
            } else {
                /* Hard break before current codepoint (handles CJK & long words) */
                emit_wrapped_line(ctx, &lines, &line_count, &line_cap,
                                  line_start, (size_t)(cp_start - line_start),
                                  ui_sat_nonneg_i32(line_w));
                if (max_lines > 0u && line_count >= max_lines) {
                    truncated = true;
                    break;
                }
                line_start = cp_start;
                line_w = (int64_t)adv;
                last_space_end = NULL;
                last_space_before = NULL;
                last_space_w = 0;
                if (cp == ' ' || cp == '\t') {
                    /* Drop leading space on newly wrapped line */
                    line_start = cp_end;
                    line_w = 0;
                }
                continue;
            }
        }

        if (cp == ' ' || cp == '\t') {
            last_space_before = cp_start;
            last_space_end = cp_end;
            last_space_w = line_w;
        } else if (cp >= 0x2E80u) {
            /* CJK / full-width allows breaking right after this glyph if next overflows */
            last_space_before = NULL;
            last_space_end = NULL;
        }

        line_w += (int64_t)adv;
    }

    if (!truncated) {
        if (line_count == 0u || p > line_start) {
            if (max_lines == 0u || line_count < max_lines) {
                emit_wrapped_line(ctx, &lines, &line_count, &line_cap,
                                  line_start, (size_t)(p - line_start),
                                  ui_sat_nonneg_i32(line_w));
            } else {
                truncated = true;
            }
        }
    }

    if (truncated && line_count > 0u) {
        apply_ellipsis_to_line(ctx, &n->text_style, n->text_size_px, avail_w,
                               primary, fallback, &lines[line_count - 1u]);
    }

    n->text_lines = lines;
    n->text_line_count = line_count;
}

/* ── Pass 3b: Bottom-up Height Measurement (measure_y) ───────────── */

static void pass3_measure_y(ui_ctx_t *ctx, ui_node_t *n)
{
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        pass3_measure_y(ctx, c);
    }

    int64_t pad_y = (int64_t)n->pad_t + (int64_t)n->pad_b;
    int64_t intrinsic_h = 0;

    switch (n->kind) {
    case UI_NODE_TEXT: {
        wrap_text_node(ctx, n);
        uint32_t lc = (n->text_line_count > 0u) ? n->text_line_count : 1u;
        intrinsic_h = (int64_t)lc * (int64_t)n->text_line_h_px + pad_y;
        break;
    }
    case UI_NODE_ICON: {
        int32_t sz = ui_max_i32(0, ui_dp_to_px(n->icon_size_dp, ctx->scale_pct));
        intrinsic_h = (int64_t)sz + pad_y;
        break;
    }
    case UI_NODE_RECT:
    case UI_NODE_CANVAS:
    case UI_NODE_SPACER:
        intrinsic_h = pad_y;
        break;
    case UI_NODE_BOX:
        if (n->child_count == 0u) {
            intrinsic_h = pad_y;
        } else if (n->style.dir == UI_DIR_COLUMN) {
            int64_t sum = 0;
            uint32_t flow_cnt = 0u;
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                sum += (int64_t)c->fit_h;
                flow_cnt++;
            }
            if (flow_cnt > 1u) {
                sum += (int64_t)n->gap_px * (int64_t)(flow_cnt - 1u);
            }
            intrinsic_h = sum + pad_y;
        } else if (n->style.dir == UI_DIR_ROW && n->style.wrap && n->wrap_lines && n->wrap_line_count > 0u) {
            /* Reuse Pass 2 wrap lines directly so Pass 2 & Pass 3 never diverge */
            ui_node_t **kids = (ui_node_t **)ui_arena_alloc(
                &ctx->arena, n->child_count * sizeof(ui_node_t *), 8u);
            if (kids) {
                uint32_t k = 0u;
                for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                    if (!c->is_overlay) kids[k++] = c;
                }
                int64_t sum_h = 0;
                for (uint32_t li = 0; li < n->wrap_line_count; li++) {
                    ui_wrap_line_t *wl = &n->wrap_lines[li];
                    int32_t lh = 0;
                    for (uint32_t j = 0; j < wl->count; j++) {
                        ui_node_t *c = kids[wl->first_idx + j];
                        if (c->fit_h > lh) lh = c->fit_h;
                    }
                    wl->line_h = lh;
                    sum_h += (int64_t)lh;
                }
                if (n->wrap_line_count > 1u) {
                    sum_h += (int64_t)n->cross_gap_px * (int64_t)(n->wrap_line_count - 1u);
                }
                intrinsic_h = sum_h + pad_y;
            } else {
                intrinsic_h = pad_y;
            }
        } else {
            int64_t mx = 0;
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                if ((int64_t)c->fit_h > mx) mx = (int64_t)c->fit_h;
            }
            intrinsic_h = mx + pad_y;
        }
        break;
    }

    int32_t h = 0;
    if (n->style.h.kind == UI_SIZE_KIND_FIXED) {
        h = ui_max_i32(0, ui_dp_to_px(n->style.h.value, ctx->scale_pct));
    } else if (n->style.h.kind == UI_SIZE_KIND_PERCENT) {
        h = n->min_h_px;
    } else {
        h = ui_sat_nonneg_i32(intrinsic_h);
    }

    n->fit_h = clamp_min_max(h, n->min_h_px, n->max_h_px);
}

/* ── Pass 3c: Top-down Height Resolution (resolve_y) ─────────────── */

static int32_t resolve_child_base_h(const ui_ctx_t *ctx,
                                    const ui_node_t *c,
                                    int32_t inner_h)
{
    int32_t bh = 0;
    switch (c->style.h.kind) {
    case UI_SIZE_KIND_FIXED:
        bh = ui_max_i32(0, ui_dp_to_px(c->style.h.value, ctx->scale_pct));
        break;
    case UI_SIZE_KIND_PERCENT:
        bh = resolve_percent_px(inner_h, c->style.h.value);
        break;
    case UI_SIZE_KIND_GROW:
        bh = c->min_h_px;
        break;
    case UI_SIZE_KIND_FIT:
    default:
        bh = c->fit_h;
        break;
    }
    return clamp_min_max(bh, c->min_h_px, c->max_h_px);
}

static void pass3_resolve_y(ui_ctx_t *ctx, ui_node_t *n)
{
    int32_t inner_h = ui_max_i32(0, n->rect.h - n->pad_t - n->pad_b);
    n->inner_h = inner_h;

    if (n->child_count == 0u) return;

    uint32_t cnt = 0u;
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        if (!c->is_overlay) cnt++;
    }
    ui_node_t **kids = NULL;
    if (cnt > 0u) {
        kids = (ui_node_t **)ui_arena_alloc(&ctx->arena, cnt * sizeof(ui_node_t *), 8u);
        if (!kids) return;
        uint32_t k = 0u;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (!c->is_overlay) kids[k++] = c;
        }
    }

    if (cnt == 0u) {
        /* Only overlay children present */
    } else if (n->style.dir == UI_DIR_COLUMN) {
        int32_t *sizes = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        int32_t *mins = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        int32_t *maxs = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        int32_t *weights = (int32_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(int32_t), 8u);
        uint8_t *frozen = (uint8_t *)ui_arena_alloc(&ctx->arena, cnt * sizeof(uint8_t), 8u);
        if (!sizes || !mins || !maxs || !weights || !frozen) return;

        for (uint32_t i = 0; i < cnt; i++) {
            ui_node_t *c = kids[i];
            sizes[i] = resolve_child_base_h(ctx, c, inner_h);
            mins[i] = c->min_h_px;
            maxs[i] = c->max_h_px;
            weights[i] = (c->style.h.kind == UI_SIZE_KIND_GROW)
                ? ((c->style.h.value > 0) ? c->style.h.value : 1)
                : 0;
        }

        distribute_axis_flex(inner_h, n->gap_px, !n->style.scroll_y,
                             cnt, sizes, mins, maxs, weights, frozen);
        for (uint32_t i = 0; i < cnt; i++) {
            kids[i]->rect.h = sizes[i];
        }
    } else if (n->style.dir == UI_DIR_ROW && n->style.wrap && n->wrap_lines && n->wrap_line_count > 0u) {
        for (uint32_t li = 0; li < n->wrap_line_count; li++) {
            const ui_wrap_line_t *wl = &n->wrap_lines[li];
            for (uint32_t j = 0; j < wl->count; j++) {
                ui_node_t *c = kids[wl->first_idx + j];
                int32_t ch = 0;
                if (c->style.h.kind == UI_SIZE_KIND_GROW) {
                    ch = wl->line_h;
                } else if (c->style.h.kind == UI_SIZE_KIND_FIXED) {
                    ch = ui_max_i32(0, ui_dp_to_px(c->style.h.value, ctx->scale_pct));
                } else if (c->style.h.kind == UI_SIZE_KIND_PERCENT) {
                    ch = resolve_percent_px(inner_h, c->style.h.value);
                } else {
                    ch = (n->style.align == UI_ALIGN_STRETCH) ? wl->line_h : c->fit_h;
                }
                c->rect.h = clamp_min_max(ch, c->min_h_px, c->max_h_px);
            }
        }
    } else {
        /* UI_DIR_ROW (non-wrap) or UI_DIR_STACK */
        for (uint32_t i = 0; i < cnt; i++) {
            ui_node_t *c = kids[i];
            int32_t ch = 0;
            if (c->style.h.kind == UI_SIZE_KIND_GROW) {
                ch = inner_h;
            } else if (c->style.h.kind == UI_SIZE_KIND_FIXED) {
                ch = ui_max_i32(0, ui_dp_to_px(c->style.h.value, ctx->scale_pct));
            } else if (c->style.h.kind == UI_SIZE_KIND_PERCENT) {
                ch = resolve_percent_px(inner_h, c->style.h.value);
            } else {
                ch = (n->style.align == UI_ALIGN_STRETCH) ? inner_h : c->fit_h;
            }
            c->rect.h = clamp_min_max(ch, c->min_h_px, c->max_h_px);
        }
    }

    for (uint32_t i = 0; i < cnt; i++) {
        pass3_resolve_y(ctx, kids[i]);
    }
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        if (!c->is_overlay) continue;
        int32_t avail_h = ui_max_i32(0, ctx->viewport_h - c->overlay_y_px);
        int32_t ch = 0;
        if (c->style.h.kind == UI_SIZE_KIND_GROW) {
            ch = avail_h;
        } else if (c->style.h.kind == UI_SIZE_KIND_FIXED) {
            ch = ui_max_i32(0, ui_dp_to_px(c->style.h.value, ctx->scale_pct));
        } else if (c->style.h.kind == UI_SIZE_KIND_PERCENT) {
            ch = resolve_percent_px(ctx->viewport_h, c->style.h.value);
        } else {
            ch = ui_min_i32(c->fit_h, avail_h);
        }
        c->rect.h = clamp_min_max(ch, c->min_h_px, c->max_h_px);
        pass3_resolve_y(ctx, c);
    }
}

/* ── Pass 3d: Positioning, Justify/Align, Scroll Clamping & Clip ─── */

static void compute_justify_offsets(ui_justify_t justify,
                                    int32_t avail,
                                    int32_t total_children,
                                    int32_t base_gap,
                                    uint32_t count,
                                    int32_t *out_lead,
                                    int32_t *out_step_gap,
                                    int32_t *out_gap_rem)
{
    *out_lead = 0;
    *out_step_gap = base_gap;
    *out_gap_rem = 0;
    if (count == 0u) return;

    int64_t total_base_gaps = (count > 1u) ? ((int64_t)base_gap * (int64_t)(count - 1u)) : 0;
    int64_t free_space = (int64_t)avail - (int64_t)total_children - total_base_gaps;
    if (free_space < 0) free_space = 0;

    switch (justify) {
    case UI_JUSTIFY_START:
        break;
    case UI_JUSTIFY_CENTER:
        *out_lead = ui_sat_nonneg_i32(free_space / 2);
        break;
    case UI_JUSTIFY_END:
        *out_lead = ui_sat_nonneg_i32(free_space);
        break;
    case UI_JUSTIFY_SPACE_BETWEEN:
        if (count > 1u) {
            int64_t extra = (int64_t)avail - (int64_t)total_children;
            if (extra < total_base_gaps) extra = total_base_gaps;
            *out_step_gap = ui_sat_nonneg_i32(extra / (int64_t)(count - 1u));
            *out_gap_rem = (int32_t)(extra % (int64_t)(count - 1u));
        }
        break;
    case UI_JUSTIFY_SPACE_AROUND: {
        int64_t extra = (int64_t)avail - (int64_t)total_children;
        if (extra < 0) extra = 0;
        int64_t slot = extra / (int64_t)count;
        *out_lead = ui_sat_nonneg_i32(slot / 2);
        *out_step_gap = ui_sat_nonneg_i32(slot);
        *out_gap_rem = (int32_t)(extra % (int64_t)count);
        break;
    }
    case UI_JUSTIFY_SPACE_EVENLY: {
        int64_t extra = (int64_t)avail - (int64_t)total_children;
        if (extra < 0) extra = 0;
        int64_t slots = (int64_t)count + 1;
        *out_lead = ui_sat_nonneg_i32(extra / slots);
        *out_step_gap = ui_sat_nonneg_i32(extra / slots);
        *out_gap_rem = (int32_t)(extra % slots);
        break;
    }
    }
}

static int32_t align_cross_offset(ui_align_t align, int32_t avail, int32_t child_sz)
{
    int32_t free_sz = avail - child_sz;
    if (free_sz <= 0) return 0;
    switch (align) {
    case UI_ALIGN_CENTER: return free_sz / 2;
    case UI_ALIGN_END:    return free_sz;
    case UI_ALIGN_START:
    case UI_ALIGN_STRETCH:
    default:
        return 0;
    }
}

static void pass3_position(ui_ctx_t *ctx, ui_node_t *n, ui_rect_t parent_clip)
{
    if (n->style.clip) {
        n->clip_rect = ui_rect_intersect(parent_clip, n->rect);
    } else {
        n->clip_rect = parent_clip;
    }

    int32_t content_x0 = ui_sat_add_i32(n->rect.x, n->pad_l);
    int32_t content_y0 = ui_sat_add_i32(n->rect.y, n->pad_t);

    /* Compute real content dimensions for scroll clamping (excluding overlays) */
    uint32_t flow_cnt = 0u;
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        if (!c->is_overlay) flow_cnt++;
    }
    int64_t cw = 0;
    int64_t ch = 0;
    if (flow_cnt > 0u) {
        if (n->style.dir == UI_DIR_ROW && !n->style.wrap) {
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                cw += (int64_t)c->rect.w;
                if ((int64_t)c->rect.h > ch) ch = (int64_t)c->rect.h;
            }
            if (flow_cnt > 1u) {
                cw += (int64_t)n->gap_px * (int64_t)(flow_cnt - 1u);
            }
        } else if (n->style.dir == UI_DIR_ROW && n->style.wrap && n->wrap_lines && n->wrap_line_count > 0u) {
            ui_node_t **kids = (ui_node_t **)ui_arena_alloc(
                &ctx->arena, flow_cnt * sizeof(ui_node_t *), 8u);
            if (kids) {
                uint32_t k = 0u;
                for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                    if (!c->is_overlay) kids[k++] = c;
                }
                for (uint32_t li = 0; li < n->wrap_line_count; li++) {
                    const ui_wrap_line_t *wl = &n->wrap_lines[li];
                    int64_t lw = 0;
                    for (uint32_t j = 0; j < wl->count; j++) {
                        lw += (int64_t)kids[wl->first_idx + j]->rect.w;
                    }
                    if (wl->count > 1u) {
                        lw += (int64_t)n->gap_px * (int64_t)(wl->count - 1u);
                    }
                    if (lw > cw) cw = lw;
                    ch += (int64_t)wl->line_h;
                }
                if (n->wrap_line_count > 1u) {
                    ch += (int64_t)n->cross_gap_px * (int64_t)(n->wrap_line_count - 1u);
                }
            }
        } else if (n->style.dir == UI_DIR_COLUMN) {
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                if ((int64_t)c->rect.w > cw) cw = (int64_t)c->rect.w;
                ch += (int64_t)c->rect.h;
            }
            if (flow_cnt > 1u) {
                ch += (int64_t)n->gap_px * (int64_t)(flow_cnt - 1u);
            }
        } else {
            /* UI_DIR_STACK */
            for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
                if (c->is_overlay) continue;
                if ((int64_t)c->rect.w > cw) cw = (int64_t)c->rect.w;
                if ((int64_t)c->rect.h > ch) ch = (int64_t)c->rect.h;
            }
        }
    }
    n->content_w = ui_sat_nonneg_i32(cw);
    n->content_h = ui_sat_nonneg_i32(ch);

    /* Load and clamp persisted scroll offsets if scrollable */
    n->scroll_x = 0;
    n->scroll_y = 0;
    if ((n->style.flags & UI_FLAG_SCROLLABLE) != 0u && n->id != 0u) {
        ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, n->id);
        if (e) {
            int32_t max_sx = n->style.scroll_x ? ui_max_i32(0, n->content_w - n->inner_w) : 0;
            int32_t max_sy = n->style.scroll_y ? ui_max_i32(0, n->content_h - n->inner_h) : 0;
            n->scroll_x = ui_min_i32(ui_max_i32(0, e->scroll_x), max_sx);
            n->scroll_y = ui_min_i32(ui_max_i32(0, e->scroll_y), max_sy);
            e->scroll_x = n->scroll_x;
            e->scroll_y = n->scroll_y;
        }
    }

    if (n->child_count == 0u) return;

    int32_t ox = content_x0 - n->scroll_x;
    int32_t oy = content_y0 - n->scroll_y;

    if (flow_cnt == 0u) {
        /* Only overlay children present */
    } else if (n->style.dir == UI_DIR_ROW && !n->style.wrap) {
        int64_t total_w = 0;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (!c->is_overlay) total_w += (int64_t)c->rect.w;
        }
        int32_t lead = 0, step_gap = 0, gap_rem = 0;
        compute_justify_offsets(n->style.justify, n->inner_w, ui_sat_nonneg_i32(total_w),
                                n->gap_px, flow_cnt, &lead, &step_gap, &gap_rem);
        int32_t cursor_x = ui_sat_add_i32(ox, lead);
        uint32_t idx = 0u;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (c->is_overlay) continue;
            c->rect.x = cursor_x;
            c->rect.y = ui_sat_add_i32(oy, align_cross_offset(n->style.align, n->inner_h, c->rect.h));
            int32_t extra = ((int32_t)idx < gap_rem) ? 1 : 0;
            cursor_x = ui_sat_add_i32(cursor_x, ui_sat_add_i32(c->rect.w, step_gap + extra));
            idx++;
        }
    } else if (n->style.dir == UI_DIR_ROW && n->style.wrap && n->wrap_lines && n->wrap_line_count > 0u) {
        ui_node_t **kids = (ui_node_t **)ui_arena_alloc(
            &ctx->arena, flow_cnt * sizeof(ui_node_t *), 8u);
        if (!kids) return;
        uint32_t k = 0u;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (!c->is_overlay) kids[k++] = c;
        }

        int32_t cursor_y = oy;
        for (uint32_t li = 0; li < n->wrap_line_count; li++) {
            const ui_wrap_line_t *wl = &n->wrap_lines[li];
            int64_t line_w = 0;
            for (uint32_t j = 0; j < wl->count; j++) {
                line_w += (int64_t)kids[wl->first_idx + j]->rect.w;
            }
            int32_t lead = 0, step_gap = 0, gap_rem = 0;
            compute_justify_offsets(n->style.justify, n->inner_w, ui_sat_nonneg_i32(line_w),
                                    n->gap_px, wl->count, &lead, &step_gap, &gap_rem);
            int32_t cursor_x = ui_sat_add_i32(ox, lead);
            for (uint32_t j = 0; j < wl->count; j++) {
                ui_node_t *c = kids[wl->first_idx + j];
                c->rect.x = cursor_x;
                c->rect.y = ui_sat_add_i32(cursor_y,
                                           align_cross_offset(n->style.align, wl->line_h, c->rect.h));
                int32_t extra = ((int32_t)j < gap_rem) ? 1 : 0;
                cursor_x = ui_sat_add_i32(cursor_x, ui_sat_add_i32(c->rect.w, step_gap + extra));
            }
            cursor_y = ui_sat_add_i32(cursor_y, ui_sat_add_i32(wl->line_h, n->cross_gap_px));
        }
    } else if (n->style.dir == UI_DIR_COLUMN) {
        int64_t total_h = 0;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (!c->is_overlay) total_h += (int64_t)c->rect.h;
        }
        int32_t lead = 0, step_gap = 0, gap_rem = 0;
        compute_justify_offsets(n->style.justify, n->inner_h, ui_sat_nonneg_i32(total_h),
                                n->gap_px, flow_cnt, &lead, &step_gap, &gap_rem);
        int32_t cursor_y = ui_sat_add_i32(oy, lead);
        uint32_t idx = 0u;
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (c->is_overlay) continue;
            c->rect.x = ui_sat_add_i32(ox, align_cross_offset(n->style.align, n->inner_w, c->rect.w));
            c->rect.y = cursor_y;
            int32_t extra = ((int32_t)idx < gap_rem) ? 1 : 0;
            cursor_y = ui_sat_add_i32(cursor_y, ui_sat_add_i32(c->rect.h, step_gap + extra));
            idx++;
        }
    } else {
        /* UI_DIR_STACK: overlay children aligned within (inner_w, inner_h) */
        for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
            if (c->is_overlay) continue;
            c->rect.x = ui_sat_add_i32(ox, align_cross_offset(n->style.align, n->inner_w, c->rect.w));
            int32_t y_off = 0;
            if (n->style.justify == UI_JUSTIFY_CENTER) {
                y_off = ui_max_i32(0, (n->inner_h - c->rect.h) / 2);
            } else if (n->style.justify == UI_JUSTIFY_END) {
                y_off = ui_max_i32(0, n->inner_h - c->rect.h);
            }
            c->rect.y = ui_sat_add_i32(oy, y_off);
        }
    }

    ui_rect_t vp_clip = { 0, 0, ui_max_i32(0, ctx->viewport_w), ui_max_i32(0, ctx->viewport_h) };
    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        if (c->is_overlay) {
            c->rect.x = c->overlay_x_px;
            c->rect.y = c->overlay_y_px;
            pass3_position(ctx, c, vp_clip);
        } else {
            pass3_position(ctx, c, n->clip_rect);
        }
    }
}

void ui_layout_run(ui_ctx_t *ctx)
{
    if (!ctx || !ctx->root) return;
    prepare_node_metrics(ctx, ctx->root);
    pass1_measure_x(ctx, ctx->root);

    ctx->root->rect.x = 0;
    ctx->root->rect.y = 0;
    ctx->root->rect.w = ui_max_i32(0, ctx->viewport_w);
    ctx->root->rect.h = ui_max_i32(0, ctx->viewport_h);

    pass2_resolve_x(ctx, ctx->root);
    pass3_measure_y(ctx, ctx->root);
    pass3_resolve_y(ctx, ctx->root);

    ui_rect_t vp = { 0, 0, ui_max_i32(0, ctx->viewport_w), ui_max_i32(0, ctx->viewport_h) };
    pass3_position(ctx, ctx->root, vp);
}
