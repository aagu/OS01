/* libui/src/ui_state.c — Persistent ID-indexed interaction state pool & input dispatch.
 *
 * Fixed power-of-2 open addressing with strict i < cap probe bound, tombstone
 * reuse, zero-malloc in-place rehash when tombstones > cap/4, reverse
 * paint-order hit-test, pointer capture with focus-loss reset, Tab/Shift+Tab
 * focus ring (including focused_id == 0), inner_h wheel clamping, and 2-frame GC.
 */
#include "ui_internal.h"

#include <stdlib.h>
#include <string.h>

static uint32_t next_pow2_clamped(uint32_t v)
{
    if (v == 0u) return UI_DEFAULT_STATE_CAP;
    if (v > UI_MAX_STATE_CAP) return UI_MAX_STATE_CAP;
    uint32_t p = 16u;
    while (p < v && p < UI_MAX_STATE_CAP) {
        p <<= 1;
    }
    return p;
}

bool ui_state_pool_init(ui_state_pool_t *p, uint32_t requested_cap)
{
    if (!p) return false;
    memset(p, 0, sizeof(*p));
    uint32_t cap = next_pow2_clamped(requested_cap);
    ui_state_entry_t *entries = (ui_state_entry_t *)calloc(cap, sizeof(ui_state_entry_t));
    ui_state_entry_t *scratch = (ui_state_entry_t *)calloc(cap, sizeof(ui_state_entry_t));
    if (!entries || !scratch) {
        free(entries);
        free(scratch);
        return false;
    }
    p->entries = entries;
    p->scratch = scratch;
    p->cap = cap;
    p->mask = cap - 1u;
    return true;
}

void ui_state_pool_destroy(ui_state_pool_t *p)
{
    if (!p) return;
    free(p->entries);
    free(p->scratch);
    memset(p, 0, sizeof(*p));
}

ui_state_entry_t *ui_state_pool_find(const ui_state_pool_t *p, ui_id_t id)
{
    if (!p || !p->entries || id == 0u) return NULL;
    uint32_t idx = (uint32_t)id & p->mask;
    for (uint32_t i = 0; i < p->cap; i++) {
        ui_state_entry_t *e = &p->entries[(idx + i) & p->mask];
        if (e->slot_state == UI_SLOT_EMPTY) {
            return NULL;
        }
        if (e->slot_state == UI_SLOT_OCCUPIED && e->id == id) {
            return e;
        }
    }
    return NULL;
}

ui_state_entry_t *ui_state_pool_upsert(ui_state_pool_t *p, ui_id_t id)
{
    if (!p || !p->entries || id == 0u) return NULL;
    uint32_t idx = (uint32_t)id & p->mask;
    ui_state_entry_t *first_tomb = NULL;

    for (uint32_t i = 0; i < p->cap; i++) {
        ui_state_entry_t *e = &p->entries[(idx + i) & p->mask];
        if (e->slot_state == UI_SLOT_EMPTY) {
            ui_state_entry_t *dst = first_tomb ? first_tomb : e;
            if (dst->slot_state == UI_SLOT_TOMBSTONE && p->tombstones > 0u) {
                p->tombstones--;
            }
            memset(dst, 0, sizeof(*dst));
            dst->slot_state = UI_SLOT_OCCUPIED;
            dst->id = id;
            p->occupied++;
            return dst;
        }
        if (e->slot_state == UI_SLOT_OCCUPIED && e->id == id) {
            return e;
        }
        if (e->slot_state == UI_SLOT_TOMBSTONE && !first_tomb) {
            first_tomb = e;
        }
    }

    if (first_tomb) {
        if (p->tombstones > 0u) p->tombstones--;
        memset(first_tomb, 0, sizeof(*first_tomb));
        first_tomb->slot_state = UI_SLOT_OCCUPIED;
        first_tomb->id = id;
        p->occupied++;
        return first_tomb;
    }

    /* Table completely full of occupied entries */
    return NULL;
}

void ui_state_pool_rehash_inplace(ui_state_pool_t *p)
{
    if (!p || !p->entries || !p->scratch) return;
    memset(p->scratch, 0, (size_t)p->cap * sizeof(ui_state_entry_t));

    uint32_t new_occ = 0u;
    for (uint32_t i = 0; i < p->cap; i++) {
        const ui_state_entry_t *src = &p->entries[i];
        if (src->slot_state != UI_SLOT_OCCUPIED) continue;
        uint32_t idx = (uint32_t)src->id & p->mask;
        for (uint32_t probe = 0; probe < p->cap; probe++) {
            ui_state_entry_t *dst = &p->scratch[(idx + probe) & p->mask];
            if (dst->slot_state == UI_SLOT_EMPTY) {
                *dst = *src;
                new_occ++;
                break;
            }
        }
    }

    memcpy(p->entries, p->scratch, (size_t)p->cap * sizeof(ui_state_entry_t));
    p->occupied = new_occ;
    p->tombstones = 0u;
    p->rehash_count++;
}

void ui_state_pool_gc(ui_ctx_t *ctx)
{
    if (!ctx) return;
    ui_state_pool_t *p = &ctx->state_pool;
    if (!p->entries) return;

    for (uint32_t i = 0; i < p->cap; i++) {
        ui_state_entry_t *e = &p->entries[i];
        if (e->slot_state != UI_SLOT_OCCUPIED) continue;
        if (ctx->frame_index >= e->last_seen_frame + 2u) {
            ui_id_t dead_id = e->id;
            e->slot_state = UI_SLOT_TOMBSTONE;
            e->id = 0u;
            if (p->occupied > 0u) p->occupied--;
            p->tombstones++;
            if (ctx->hovered_id == dead_id) ctx->hovered_id = 0u;
            if (ctx->active_id == dead_id) ctx->active_id = 0u;
            if (ctx->focused_id == dead_id) ctx->focused_id = 0u;
            if (ctx->clicked_id == dead_id) ctx->clicked_id = 0u;
            if (ctx->pending_clicked_id == dead_id) ctx->pending_clicked_id = 0u;
        }
    }

    if (p->tombstones > p->cap / 4u) {
        ui_state_pool_rehash_inplace(p);
    }
}

/* ── ID Scope Resolution ─────────────────────────────────────────── */

ui_id_t ui_state_current_id(const ui_ctx_t *ctx, const char *id_str)
{
    if (!ctx || !id_str || id_str[0] == '\0') return 0u;
    uint64_t seed = (ctx->id_depth > 0u)
        ? ctx->id_stack[ctx->id_depth - 1u]
        : UI_ID_FNV_OFFSET;
    return ui_id_hash_str(seed, id_str);
}

/* ── Hit Testing & Focus Ring Helpers ────────────────────────────── */

static ui_id_t hit_test_flag(const ui_ctx_t *ctx, int32_t px, int32_t py, uint32_t req_flag)
{
    const ui_state_pool_t *p = &ctx->state_pool;
    ui_id_t best_id = 0u;
    uint32_t best_order = 0u;
    bool found = false;

    for (uint32_t i = 0; i < p->cap; i++) {
        const ui_state_entry_t *e = &p->entries[i];
        if (e->slot_state != UI_SLOT_OCCUPIED) continue;
        if (e->last_seen_frame != ctx->frame_index) continue;
        if ((e->flags & req_flag) == 0u) continue;
        if ((e->flags & UI_FLAG_DISABLED) != 0u) continue;
        if (ctx->modal_min_paint_order > 0u && e->paint_order < ctx->modal_min_paint_order) continue;
        if (!ui_rect_contains(e->last_hit_rect, px, py)) continue;
        if (!found || e->paint_order >= best_order) {
            best_order = e->paint_order;
            best_id = e->id;
            found = true;
        }
    }
    return best_id;
}

static void cycle_focus(ui_ctx_t *ctx, bool reverse)
{
    const ui_state_pool_t *p = &ctx->state_pool;
    ui_id_t first_id = 0u;
    uint32_t first_order = UINT32_MAX;
    ui_id_t last_id = 0u;
    uint32_t last_order = 0u;
    bool any = false;

    /* Locate current focus_order if focused_id is valid and focusable */
    bool has_curr = false;
    uint32_t curr_order = 0u;
    if (ctx->focused_id != 0u) {
        const ui_state_entry_t *cur = ui_state_pool_find(p, ctx->focused_id);
        if (cur && cur->last_seen_frame == ctx->frame_index &&
            (cur->flags & UI_FLAG_FOCUSABLE) != 0u &&
            (cur->flags & UI_FLAG_DISABLED) == 0u &&
            (ctx->modal_min_paint_order == 0u || cur->focus_order >= ctx->modal_min_focus_order)) {
            has_curr = true;
            curr_order = cur->focus_order;
        }
    }

    ui_id_t next_id = 0u;
    uint32_t next_order = UINT32_MAX;
    bool found_next = false;

    ui_id_t prev_id = 0u;
    uint32_t prev_order = 0u;
    bool found_prev = false;

    for (uint32_t i = 0; i < p->cap; i++) {
        const ui_state_entry_t *e = &p->entries[i];
        if (e->slot_state != UI_SLOT_OCCUPIED) continue;
        if (e->last_seen_frame != ctx->frame_index) continue;
        if ((e->flags & UI_FLAG_FOCUSABLE) == 0u) continue;
        if ((e->flags & UI_FLAG_DISABLED) != 0u) continue;
        if (ctx->modal_min_paint_order > 0u && e->focus_order < ctx->modal_min_focus_order) continue;

        if (!any || e->focus_order < first_order) {
            first_order = e->focus_order;
            first_id = e->id;
        }
        if (!any || e->focus_order > last_order) {
            last_order = e->focus_order;
            last_id = e->id;
        }
        any = true;

        if (has_curr) {
            if (e->focus_order > curr_order && (!found_next || e->focus_order < next_order)) {
                next_order = e->focus_order;
                next_id = e->id;
                found_next = true;
            }
            if (e->focus_order < curr_order && (!found_prev || e->focus_order > prev_order)) {
                prev_order = e->focus_order;
                prev_id = e->id;
                found_prev = true;
            }
        }
    }

    if (!any) {
        ctx->focused_id = 0u;
        return;
    }

    if (!has_curr) {
        /* Spec: focused_id == 0 -> Tab picks first, Shift+Tab picks last */
        ctx->focused_id = reverse ? last_id : first_id;
    } else if (!reverse) {
        ctx->focused_id = found_next ? next_id : first_id;
    } else {
        ctx->focused_id = found_prev ? prev_id : last_id;
    }
}

void ui_state_handle_input(ui_ctx_t *ctx, const ui_input_event_t *ev)
{
    if (!ctx || !ev) return;

    switch (ev->kind) {
    case UI_INPUT_POINTER_MOVE:
        ctx->pointer_x = ev->x;
        ctx->pointer_y = ev->y;
        ctx->has_pointer = (ev->x >= 0 && ev->y >= 0);
        ctx->hovered_id = hit_test_flag(ctx, ev->x, ev->y, UI_FLAG_INTERACTIVE);
        break;

    case UI_INPUT_POINTER_BUTTON: {
        ctx->pointer_x = ev->x;
        ctx->pointer_y = ev->y;
        ctx->has_pointer = (ev->x >= 0 && ev->y >= 0);
        ctx->pointer_buttons = ev->buttons;
        ctx->hovered_id = hit_test_flag(ctx, ev->x, ev->y, UI_FLAG_INTERACTIVE);

        if ((ev->changed_buttons & UI_MOUSE_LEFT) != 0u) {
            bool pressed = (ev->buttons & UI_MOUSE_LEFT) != 0u;
            if (pressed) {
                ctx->pending_pointer_pressed = true;
                if (ctx->hovered_id != 0u) {
                    ctx->active_id = ctx->hovered_id;
                    const ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, ctx->hovered_id);
                    if (e && (e->flags & UI_FLAG_FOCUSABLE) != 0u &&
                        (e->flags & UI_FLAG_DISABLED) == 0u) {
                        ctx->focused_id = ctx->hovered_id;
                    }
                }
            } else {
                if (ctx->active_id != 0u && ctx->active_id == ctx->hovered_id) {
                    ctx->pending_clicked_id = ctx->active_id;
                }
                ctx->active_id = 0u;
            }
        }
        break;
    }

    case UI_INPUT_POINTER_WHEEL: {
        ctx->pointer_x = ev->x;
        ctx->pointer_y = ev->y;
        ctx->has_pointer = (ev->x >= 0 && ev->y >= 0);
        ui_id_t scroll_id = hit_test_flag(ctx, ev->x, ev->y, UI_FLAG_SCROLLABLE);
        if (scroll_id != 0u) {
            ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, scroll_id);
            if (e) {
                int32_t step = ui_dp_to_px(40, ctx->scale_pct);
                int64_t next_y = (int64_t)e->scroll_y - (int64_t)ev->wheel * (int64_t)step;
                int32_t max_y = ui_max_i32(0, e->content_h - e->inner_h);
                if (next_y < 0) next_y = 0;
                if (next_y > max_y) next_y = max_y;
                e->scroll_y = (int32_t)next_y;
            }
        }
        break;
    }

    case UI_INPUT_KEY:
        if (ctx->pending_key_count < UI_MAX_FRAME_KEYS) {
            ui_key_event_t *ke = &ctx->pending_keys[ctx->pending_key_count++];
            ke->key = ev->key;
            ke->modifiers = ev->modifiers;
            ke->codepoint = ev->codepoint;
            ke->action = (uint8_t)ev->action;
            ke->consumed = false;
        }
        if (ev->action == UI_KEY_ACTION_DOWN || ev->action == UI_KEY_ACTION_REPEAT) {
            if (ev->key == UI_KEY_TAB) {
                bool reverse = (ev->modifiers & UI_MOD_SHIFT) != 0u;
                cycle_focus(ctx, reverse);
            } else if ((ev->key == UI_KEY_ENTER || ev->key == UI_KEY_SPACE) &&
                       ev->action == UI_KEY_ACTION_DOWN &&
                       ctx->focused_id != 0u) {
                const ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, ctx->focused_id);
                if (e && (e->flags & UI_FLAG_DISABLED) == 0u &&
                    (e->flags & UI_FLAG_TEXT_INPUT) == 0u) {
                    ctx->pending_clicked_id = ctx->focused_id;
                }
            }
        }
        break;

    case UI_INPUT_FOCUS:
        if (!ev->focused) {
            ctx->active_id = 0u;
            ctx->hovered_id = 0u;
            ctx->clicked_id = 0u;
            ctx->pending_clicked_id = 0u;
        }
        break;

    case UI_INPUT_RESIZE:
        ui_set_viewport(ctx, ev->width, ev->height);
        break;

    case UI_INPUT_SCALE:
        ui_set_scale_pct(ctx, ev->scale_pct);
        break;

    case UI_INPUT_THEME:
        ui_set_theme(ctx, ev->theme_seed, ev->theme_dark);
        break;

    case UI_INPUT_CLIPBOARD:
        if (ev->clip_utf8 && ev->clip_len > 0u) {
            size_t n = (ev->clip_len > UI_CLIPBOARD_MAX_BYTES)
                ? UI_CLIPBOARD_MAX_BYTES
                : ev->clip_len;
            memcpy(ctx->pending_clip_buf, ev->clip_utf8, n);
            ctx->pending_clip_buf[n] = '\0';
            ctx->pending_clip_len = n;
            ctx->pending_clip_ready = true;
        }
        break;
    }
}

/* ── Post-Layout Tree Sync into State Pool ───────────────────────── */

static void sync_node_recursive(ui_ctx_t *ctx, ui_node_t *n,
                                uint32_t *paint_seq, uint32_t *focus_seq)
{
    if (!n) return;
    n->paint_order = (*paint_seq)++;
    if ((n->style.flags & UI_FLAG_MODAL_SCOPE) != 0u) {
        ctx->modal_min_paint_order = n->paint_order;
        ctx->modal_min_focus_order = *focus_seq;
    }
    if ((n->style.flags & UI_FLAG_FOCUSABLE) != 0u &&
        (n->style.flags & UI_FLAG_DISABLED) == 0u) {
        n->focus_order = (*focus_seq)++;
    }

    if (n->id != 0u) {
        ui_state_entry_t *e = ui_state_pool_upsert(&ctx->state_pool, n->id);
        if (e) {
            e->last_seen_frame = ctx->frame_index;
            e->last_rect = n->rect;
            e->last_hit_rect = ui_rect_intersect(n->rect, n->clip_rect);
            e->inner_w = n->inner_w;
            e->inner_h = n->inner_h;
            e->content_w = n->content_w;
            e->content_h = n->content_h;
            e->scroll_x = n->scroll_x;
            e->scroll_y = n->scroll_y;
            e->flags = n->style.flags;
            e->paint_order = n->paint_order;
            e->focus_order = n->focus_order;
        }
    }

    for (ui_node_t *c = n->first_child; c; c = c->next_sibling) {
        sync_node_recursive(ctx, c, paint_seq, focus_seq);
    }
}

void ui_state_sync_tree(ui_ctx_t *ctx, ui_node_t *root)
{
    if (!ctx || !root) return;
    ctx->modal_min_paint_order = 0u;
    ctx->modal_min_focus_order = 0u;
    uint32_t paint_seq = 1u;
    uint32_t focus_seq = 1u;
    sync_node_recursive(ctx, root, &paint_seq, &focus_seq);
}

ui_interact_t ui_state_query_id(const ui_ctx_t *ctx, ui_id_t id)
{
    ui_interact_t out;
    memset(&out, 0, sizeof(out));
    if (!ctx || id == 0u) return out;
    out.id = id;
    const ui_state_entry_t *e = ui_state_pool_find(&ctx->state_pool, id);
    if (e) {
        out.rect = e->last_rect;
        out.scroll_x = e->scroll_x;
        out.scroll_y = e->scroll_y;
        out.content_w = e->content_w;
        out.content_h = e->content_h;
    }
    out.hovered = (ctx->hovered_id == id);
    out.active = (ctx->active_id == id);
    out.focused = (ctx->focused_id == id);
    out.clicked = (ctx->clicked_id == id);
    return out;
}

static ui_cursor_shape_t cursor_for_flags(uint32_t flags)
{
    if ((flags & UI_FLAG_DISABLED) != 0u) {
        return UI_CURSOR_NOT_ALLOWED;
    }
    if ((flags & UI_FLAG_TEXT_INPUT) != 0u) {
        return UI_CURSOR_TEXT;
    }
    return UI_CURSOR_POINTER;
}

ui_cursor_shape_t ui_state_compute_cursor(const ui_ctx_t *ctx)
{
    if (!ctx) {
        return UI_CURSOR_ARROW;
    }

    if (ctx->active_id != 0u) {
        const ui_state_entry_t *ae = ui_state_pool_find(
            (ui_state_pool_t *)&ctx->state_pool, ctx->active_id);
        if (ae && ae->last_seen_frame == ctx->frame_index) {
            return cursor_for_flags(ae->flags);
        }
    }

    if (!ctx->has_pointer || ctx->pointer_x < 0 || ctx->pointer_y < 0) {
        return UI_CURSOR_ARROW;
    }

    const ui_state_pool_t *p = &ctx->state_pool;
    const ui_state_entry_t *best = NULL;
    uint32_t best_order = 0u;

    for (uint32_t i = 0; i < p->cap; i++) {
        const ui_state_entry_t *e = &p->entries[i];
        if (e->slot_state != UI_SLOT_OCCUPIED) continue;
        if (e->last_seen_frame != ctx->frame_index) continue;
        if ((e->flags & (UI_FLAG_INTERACTIVE | UI_FLAG_DISABLED)) == 0u) continue;
        if (ctx->modal_min_paint_order > 0u &&
            e->paint_order < ctx->modal_min_paint_order) continue;
        if (!ui_rect_contains(e->last_hit_rect, ctx->pointer_x, ctx->pointer_y)) continue;
        if (!best || e->paint_order >= best_order) {
            best = e;
            best_order = e->paint_order;
        }
    }

    return best ? cursor_for_flags(best->flags) : UI_CURSOR_ARROW;
}
