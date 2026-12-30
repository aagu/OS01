/* libui/src/ui_widgets_input.c — Single-line UTF-8 TextField widget.
 *
 * Outlined & Filled MD3 variants, UTF-8 codepoint cursor/selection,
 * Left/Right/Home/End (+ Shift), Backspace/Delete, Ctrl+A/C/X/V via
 * WM_CAP_CLIPBOARD hooks, click-to-caret, horizontal auto-scroll, and
 * deterministic content_version for 0-dirty idle frames.
 * Pure C11, zero floating-point, zero per-frame heap allocation.
 */
#include "ui_internal.h"
#include <ui/widgets.h>

#include <gfx_font.h>
#include <gfx_m3.h>
#include <string.h>

static uint64_t hash_mix(uint64_t h, uint64_t v)
{
    h ^= v;
    h *= UI_ID_FNV_PRIME;
    return h ? h : 1ULL;
}

/* ── UTF-8 Codepoint Boundary Helpers ────────────────────────────── */

static bool is_utf8_cont(uint8_t b)
{
    return (b & 0xC0u) == 0x80u;
}

static size_t utf8_prev(const char *buf, size_t pos)
{
    if (!buf || pos == 0u) return 0u;
    pos--;
    while (pos > 0u && is_utf8_cont((uint8_t)buf[pos])) {
        pos--;
    }
    return pos;
}

static size_t utf8_next(const char *buf, size_t len, size_t pos)
{
    if (!buf || pos >= len) return len;
    pos++;
    while (pos < len && is_utf8_cont((uint8_t)buf[pos])) {
        pos++;
    }
    return pos;
}

static size_t utf8_snap_boundary(const char *buf, size_t len, size_t pos)
{
    if (pos >= len) return len;
    while (pos > 0u && is_utf8_cont((uint8_t)buf[pos])) {
        pos--;
    }
    return pos;
}

static uint32_t utf8_decode_at(const char *buf, size_t len, size_t *io_pos)
{
    size_t p = *io_pos;
    if (p >= len) return 0u;
    uint8_t c0 = (uint8_t)buf[p];
    if (c0 < 0x80u) {
        *io_pos = p + 1u;
        return c0;
    }
    if ((c0 & 0xE0u) == 0xC0u && p + 1u < len) {
        uint8_t c1 = (uint8_t)buf[p + 1u];
        *io_pos = p + 2u;
        return ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(c1 & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u && p + 2u < len) {
        uint8_t c1 = (uint8_t)buf[p + 1u];
        uint8_t c2 = (uint8_t)buf[p + 2u];
        *io_pos = p + 3u;
        return ((uint32_t)(c0 & 0x0Fu) << 12) |
               ((uint32_t)(c1 & 0x3Fu) << 6) |
               (uint32_t)(c2 & 0x3Fu);
    }
    if ((c0 & 0xF8u) == 0xF0u && p + 3u < len) {
        uint8_t c1 = (uint8_t)buf[p + 1u];
        uint8_t c2 = (uint8_t)buf[p + 2u];
        uint8_t c3 = (uint8_t)buf[p + 3u];
        *io_pos = p + 4u;
        return ((uint32_t)(c0 & 0x07u) << 18) |
               ((uint32_t)(c1 & 0x3Fu) << 12) |
               ((uint32_t)(c2 & 0x3Fu) << 6) |
               (uint32_t)(c3 & 0x3Fu);
    }
    *io_pos = p + 1u;
    return 0xFFFDu;
}

static size_t utf8_encode_cp(uint32_t cp, char out[4])
{
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4u;
    }
    return 0u;
}

static int32_t measure_prefix_px(const ui_ctx_t *ctx, const char *buf,
                                 size_t prefix_len, int32_t font_px)
{
    if (!buf || prefix_len == 0u) return 0;
    if (ctx && ctx->text_measure) {
        int64_t total = 0;
        size_t pos = 0u;
        while (pos < prefix_len) {
            uint32_t cp = utf8_decode_at(buf, prefix_len, &pos);
            int32_t adv = ctx->text_measure(cp, font_px, false, ctx->text_measure_user);
            if (adv > 0) total += (int64_t)adv;
        }
        return ui_sat_nonneg_i32(total);
    }

    char stack_tmp[256];
    const char *s = NULL;
    char *heap_or_arena = NULL;
    if (prefix_len < sizeof(stack_tmp)) {
        memcpy(stack_tmp, buf, prefix_len);
        stack_tmp[prefix_len] = '\0';
        s = stack_tmp;
    } else if (ctx) {
        /* Safe non-mutating measurement via gfx_font_measure_text on chunked copy */
        int64_t total = 0;
        size_t off = 0u;
        while (off < prefix_len) {
            size_t chunk = prefix_len - off;
            if (chunk > sizeof(stack_tmp) - 1u) {
                chunk = sizeof(stack_tmp) - 1u;
                while (chunk > 1u && is_utf8_cont((uint8_t)buf[off + chunk])) {
                    chunk--;
                }
            }
            memcpy(stack_tmp, buf + off, chunk);
            stack_tmp[chunk] = '\0';
            gfx_font_face_t *pri = gfx_font_default(GFX_FONT_FAMILY_SANS);
            gfx_font_face_t *fb = gfx_font_default(GFX_FONT_FAMILY_CJK);
            total += (int64_t)gfx_font_measure_text(pri, fb, (uint16_t)font_px, stack_tmp);
            off += chunk;
        }
        return ui_sat_nonneg_i32(total);
    }
    (void)heap_or_arena;
    gfx_font_face_t *pri = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_font_face_t *fb = gfx_font_default(GFX_FONT_FAMILY_CJK);
    return gfx_font_measure_text(pri, fb, (uint16_t)font_px, s ? s : "");
}

static size_t hit_test_caret_pos(const ui_ctx_t *ctx, const char *buf, size_t len,
                                 int32_t target_x_px, int32_t font_px)
{
    if (!buf || len == 0u || target_x_px <= 0) return 0u;
    size_t pos = 0u;
    int32_t prev_w = 0;
    while (pos < len) {
        size_t next_pos = utf8_next(buf, len, pos);
        int32_t next_w = measure_prefix_px(ctx, buf, next_pos, font_px);
        int32_t mid = prev_w + (next_w - prev_w) / 2;
        if (target_x_px < mid) {
            return pos;
        }
        prev_w = next_w;
        pos = next_pos;
    }
    return len;
}

static void sanitize_state(ui_textfield_state_t *st)
{
    if (!st || !st->buf || st->cap == 0u) return;
    size_t max_len = st->cap - 1u;
    if (st->len > max_len) st->len = max_len;
    st->buf[st->len] = '\0';
    st->cursor = utf8_snap_boundary(st->buf, st->len, st->cursor);
    st->sel_anchor = utf8_snap_boundary(st->buf, st->len, st->sel_anchor);
    if (st->scroll_x_px < 0) st->scroll_x_px = 0;
}

static bool delete_selection(ui_textfield_state_t *st)
{
    if (st->cursor == st->sel_anchor) return false;
    size_t lo = (st->cursor < st->sel_anchor) ? st->cursor : st->sel_anchor;
    size_t hi = (st->cursor > st->sel_anchor) ? st->cursor : st->sel_anchor;
    memmove(st->buf + lo, st->buf + hi, st->len - hi + 1u);
    st->len -= (hi - lo);
    st->cursor = lo;
    st->sel_anchor = lo;
    return true;
}

static bool insert_bytes(ui_textfield_state_t *st, const char *src, size_t n)
{
    if (!src || n == 0u || st->cap == 0u) return false;
    bool changed = delete_selection(st);
    size_t avail = (st->cap - 1u) - st->len;
    if (n > avail) {
        n = avail;
        /* Avoid splitting a multi-byte UTF-8 sequence at buffer end */
        while (n > 0u && is_utf8_cont((uint8_t)src[n])) {
            n--;
        }
    }
    if (n == 0u) return changed;
    memmove(st->buf + st->cursor + n, st->buf + st->cursor, st->len - st->cursor + 1u);
    memcpy(st->buf + st->cursor, src, n);
    st->len += n;
    st->cursor += n;
    st->sel_anchor = st->cursor;
    st->buf[st->len] = '\0';
    return true;
}

/* ── Custom Canvas Draw Callback ─────────────────────────────────── */

typedef struct ui_tf_draw_data {
    const char *text;
    size_t      len;
    const char *placeholder;
    int32_t     font_px;
    int32_t     pad_x_px;
    int32_t     scroll_x_px;
    int32_t     caret_x_px;
    int32_t     sel_x0_px;
    int32_t     sel_x1_px;
    uint32_t    text_argb;
    uint32_t    placeholder_argb;
    uint32_t    caret_argb;
    uint32_t    sel_bg_argb;
    uint32_t    bottom_line_argb;
    int32_t     bottom_line_h_px;
    bool        focused;
    bool        has_sel;
} ui_tf_draw_data_t;

static void draw_textfield_cb(gfx_surface_t *s, ui_rect_t bounds,
                              const ui_interact_t *inter, void *user_data)
{
    (void)inter;
    const ui_tf_draw_data_t *d = (const ui_tf_draw_data_t *)user_data;
    if (!s || !d || bounds.w <= 0 || bounds.h <= 0) return;

    int32_t text_x0 = bounds.x + d->pad_x_px;
    int32_t text_y = bounds.y + (bounds.h - d->font_px) / 2;
    if (text_y < bounds.y + 2) text_y = bounds.y + 2;

    if (d->has_sel && d->sel_x1_px > d->sel_x0_px) {
        int32_t sx0 = text_x0 + d->sel_x0_px - d->scroll_x_px;
        int32_t sx1 = text_x0 + d->sel_x1_px - d->scroll_x_px;
        if (sx0 < bounds.x + 2) sx0 = bounds.x + 2;
        if (sx1 > bounds.x + bounds.w - 2) sx1 = bounds.x + bounds.w - 2;
        if (sx1 > sx0) {
            gfx_m3_fill_rect(s, sx0, text_y - 2, sx1 - sx0, d->font_px + 4, d->sel_bg_argb);
        }
    }

    gfx_font_face_t *pri = gfx_font_default(GFX_FONT_FAMILY_SANS);
    gfx_font_face_t *fb = gfx_font_default(GFX_FONT_FAMILY_CJK);

    if (d->text && d->len > 0u) {
        gfx_font_draw_text(s, pri, fb, (uint16_t)d->font_px,
                           d->text, text_x0 - d->scroll_x_px, text_y, d->text_argb);
    } else if (d->placeholder && d->placeholder[0] != '\0') {
        gfx_font_draw_text(s, pri, fb, (uint16_t)d->font_px,
                           d->placeholder, text_x0, text_y, d->placeholder_argb);
    }

    if (d->focused) {
        int32_t cx = text_x0 + d->caret_x_px - d->scroll_x_px;
        if (cx >= bounds.x + 2 && cx <= bounds.x + bounds.w - 3) {
            gfx_m3_fill_rect(s, cx, text_y - 2, 2, d->font_px + 4, d->caret_argb);
        }
    }

    if (d->bottom_line_h_px > 0 && d->bottom_line_argb != 0u) {
        gfx_m3_fill_rect(s, bounds.x, bounds.y + bounds.h - d->bottom_line_h_px,
                         bounds.w, d->bottom_line_h_px, d->bottom_line_argb);
    }
}

/* ── Public TextField Widget ─────────────────────────────────────── */

uint32_t ui_textfield(ui_ctx_t *ctx, const char *id,
                      ui_textfield_state_t *st, const ui_textfield_opts_t *opts)
{
    if (!ctx || !ctx->in_frame || !st || !st->buf || st->cap == 0u) {
        return UI_TEXTFIELD_NONE;
    }

    sanitize_state(st);
    const ui_color_scheme_t *sc = ui_get_theme(ctx);

    bool enabled = opts ? opts->enabled : true;
    bool error = opts ? opts->error : false;
    ui_textfield_variant_t variant = opts ? opts->variant : UI_TEXTFIELD_OUTLINED;
    const char *label = opts ? opts->label : NULL;
    const char *placeholder = opts ? opts->placeholder : NULL;

    ui_interact_t inter = ui_query_interact(ctx, id);
    uint32_t result = UI_TEXTFIELD_NONE;

    int32_t font_px = ui_max_i32(10, ui_dp_to_px(14, ctx->scale_pct));
    int32_t pad_x_px = ui_dp_to_px(12, ctx->scale_pct);

    /* Click-to-caret placement */
    if (enabled && ui_pointer_pressed(ctx)) {
        int32_t px = 0, py = 0;
        ui_pointer_pos(ctx, &px, &py);
        if (ui_rect_contains(inter.rect, px, py)) {
            int32_t rel_x = px - (inter.rect.x + pad_x_px) + st->scroll_x_px;
            st->cursor = hit_test_caret_pos(ctx, st->buf, st->len, rel_x, font_px);
            st->sel_anchor = st->cursor;
        }
    }

    /* Keyboard editing & clipboard when focused */
    if (enabled && inter.focused) {
        uint32_t kcnt = ui_frame_key_count(ctx);
        for (uint32_t i = 0; i < kcnt; i++) {
            const ui_key_event_t *ke = ui_frame_key_at(ctx, i);
            if (!ke || ke->consumed) continue;
            if (ke->action != UI_KEY_ACTION_DOWN && ke->action != UI_KEY_ACTION_REPEAT) continue;

            bool shift = (ke->modifiers & UI_MOD_SHIFT) != 0u;
            bool ctrl = (ke->modifiers & UI_MOD_CTRL) != 0u;
            bool consumed = true;

            if (ctrl && (ke->key == UI_KEY_A || ke->codepoint == 'a' || ke->codepoint == 'A')) {
                st->sel_anchor = 0u;
                st->cursor = st->len;
            } else if (ctrl && (ke->key == UI_KEY_C || ke->codepoint == 'c' || ke->codepoint == 'C')) {
                if (st->cursor != st->sel_anchor) {
                    size_t lo = (st->cursor < st->sel_anchor) ? st->cursor : st->sel_anchor;
                    size_t hi = (st->cursor > st->sel_anchor) ? st->cursor : st->sel_anchor;
                    ui_clipboard_copy(ctx, st->buf + lo, hi - lo);
                }
            } else if (ctrl && (ke->key == UI_KEY_X || ke->codepoint == 'x' || ke->codepoint == 'X')) {
                if (st->cursor != st->sel_anchor) {
                    size_t lo = (st->cursor < st->sel_anchor) ? st->cursor : st->sel_anchor;
                    size_t hi = (st->cursor > st->sel_anchor) ? st->cursor : st->sel_anchor;
                    ui_clipboard_copy(ctx, st->buf + lo, hi - lo);
                    if (delete_selection(st)) result |= UI_TEXTFIELD_CHANGED;
                }
            } else if (ctrl && (ke->key == UI_KEY_V || ke->codepoint == 'v' || ke->codepoint == 'V')) {
                ui_clipboard_request_paste(ctx);
            } else if (ke->key == UI_KEY_LEFT) {
                if (!shift && st->cursor != st->sel_anchor) {
                    st->cursor = (st->cursor < st->sel_anchor) ? st->cursor : st->sel_anchor;
                    st->sel_anchor = st->cursor;
                } else {
                    st->cursor = utf8_prev(st->buf, st->cursor);
                    if (!shift) st->sel_anchor = st->cursor;
                }
            } else if (ke->key == UI_KEY_RIGHT) {
                if (!shift && st->cursor != st->sel_anchor) {
                    st->cursor = (st->cursor > st->sel_anchor) ? st->cursor : st->sel_anchor;
                    st->sel_anchor = st->cursor;
                } else {
                    st->cursor = utf8_next(st->buf, st->len, st->cursor);
                    if (!shift) st->sel_anchor = st->cursor;
                }
            } else if (ke->key == UI_KEY_HOME) {
                st->cursor = 0u;
                if (!shift) st->sel_anchor = 0u;
            } else if (ke->key == UI_KEY_END) {
                st->cursor = st->len;
                if (!shift) st->sel_anchor = st->len;
            } else if (ke->key == UI_KEY_BACKSPACE) {
                if (delete_selection(st)) {
                    result |= UI_TEXTFIELD_CHANGED;
                } else if (st->cursor > 0u) {
                    size_t prev = utf8_prev(st->buf, st->cursor);
                    memmove(st->buf + prev, st->buf + st->cursor, st->len - st->cursor + 1u);
                    st->len -= (st->cursor - prev);
                    st->cursor = prev;
                    st->sel_anchor = prev;
                    result |= UI_TEXTFIELD_CHANGED;
                }
            } else if (ke->key == UI_KEY_DELETE) {
                if (delete_selection(st)) {
                    result |= UI_TEXTFIELD_CHANGED;
                } else if (st->cursor < st->len) {
                    size_t next = utf8_next(st->buf, st->len, st->cursor);
                    memmove(st->buf + st->cursor, st->buf + next, st->len - next + 1u);
                    st->len -= (next - st->cursor);
                    st->sel_anchor = st->cursor;
                    result |= UI_TEXTFIELD_CHANGED;
                }
            } else if (ke->key == UI_KEY_ENTER) {
                if (ke->action == UI_KEY_ACTION_DOWN) {
                    result |= UI_TEXTFIELD_SUBMITTED;
                }
            } else if (!ctrl && (ke->modifiers & UI_MOD_ALT) == 0u &&
                       ke->codepoint >= 0x20u && ke->codepoint != 0x7Fu &&
                       ke->codepoint <= 0x10FFFFu &&
                       !(ke->codepoint >= 0xD800u && ke->codepoint <= 0xDFFFu)) {
                char enc[4];
                size_t elen = utf8_encode_cp(ke->codepoint, enc);
                if (elen > 0u && insert_bytes(st, enc, elen)) {
                    result |= UI_TEXTFIELD_CHANGED;
                }
            } else {
                consumed = false;
            }

            if (consumed) {
                ui_consume_frame_key(ctx, i);
            }
        }

        /* Handle incoming clipboard paste payload (strip \r and \n for single-line) */
        size_t clip_len = 0u;
        const char *clip = ui_frame_clipboard_text(ctx, &clip_len);
        if (clip && clip_len > 0u) {
            char *norm = (char *)ui_arena_alloc(&ctx->arena, clip_len + 1u, 1u);
            if (norm) {
                size_t out_n = 0u;
                for (size_t k = 0; k < clip_len; k++) {
                    char ch = clip[k];
                    if (ch == '\r') continue;
                    norm[out_n++] = (ch == '\n') ? ' ' : ch;
                }
                norm[out_n] = '\0';
                if (out_n > 0u && insert_bytes(st, norm, out_n)) {
                    result |= UI_TEXTFIELD_CHANGED;
                }
            }
        }
    }

    int32_t caret_x_px = measure_prefix_px(ctx, st->buf, st->cursor, font_px);
    int32_t sel_x0_px = 0;
    int32_t sel_x1_px = 0;
    bool has_sel = (st->cursor != st->sel_anchor);
    if (has_sel) {
        size_t lo = (st->cursor < st->sel_anchor) ? st->cursor : st->sel_anchor;
        size_t hi = (st->cursor > st->sel_anchor) ? st->cursor : st->sel_anchor;
        sel_x0_px = measure_prefix_px(ctx, st->buf, lo, font_px);
        sel_x1_px = measure_prefix_px(ctx, st->buf, hi, font_px);
    }

    /* Horizontal auto-scroll keeping caret inside visible text width */
    int32_t vis_w = inter.rect.w - pad_x_px * 2;
    if (vis_w > 8) {
        if (caret_x_px - st->scroll_x_px > vis_w - 4) {
            st->scroll_x_px = caret_x_px - (vis_w - 4);
        } else if (caret_x_px < st->scroll_x_px) {
            st->scroll_x_px = caret_x_px;
        }
        if (st->scroll_x_px < 0) st->scroll_x_px = 0;
    }

    ui_tf_draw_data_t *dd = (ui_tf_draw_data_t *)ui_arena_alloc_zero(
        &ctx->arena, sizeof(ui_tf_draw_data_t), 8u);
    if (dd) {
        dd->text = ui_arena_strndup(&ctx->arena, st->buf, st->len);
        dd->len = st->len;
        dd->placeholder = placeholder ? ui_arena_strndup(&ctx->arena, placeholder, strlen(placeholder)) : NULL;
        dd->font_px = font_px;
        dd->pad_x_px = pad_x_px;
        dd->scroll_x_px = st->scroll_x_px;
        dd->caret_x_px = caret_x_px;
        dd->sel_x0_px = sel_x0_px;
        dd->sel_x1_px = sel_x1_px;
        dd->text_argb = enabled ? sc->on_surface : sc->on_surface_variant;
        dd->placeholder_argb = sc->on_surface_variant;
        dd->caret_argb = error ? sc->error : sc->primary;
        dd->sel_bg_argb = sc->primary_container;
        dd->focused = enabled && inter.focused;
        dd->has_sel = has_sel;
        if (variant == UI_TEXTFIELD_FILLED) {
            dd->bottom_line_argb = error ? sc->error : (inter.focused ? sc->primary : sc->outline);
            dd->bottom_line_h_px = ui_max_i32(1, ui_dp_to_px(inter.focused ? 2 : 1, ctx->scale_pct));
        }
    }

    uint64_t ver = ui_id_hash_bytes(UI_ID_FNV_OFFSET, st->buf, st->len);
    ver = hash_mix(ver, (uint64_t)st->cursor);
    ver = hash_mix(ver, (uint64_t)st->sel_anchor);
    ver = hash_mix(ver, (uint64_t)(uint32_t)st->scroll_x_px);
    ver = hash_mix(ver, (uint64_t)((enabled ? 1u : 0u) |
                                   (error ? 2u : 0u) |
                                   (inter.focused ? 4u : 0u) |
                                   (inter.hovered ? 8u : 0u) |
                                   ((uint32_t)variant << 4)));
    ver = hash_mix(ver, (uint64_t)sc->primary);
    ver = hash_mix(ver, (uint64_t)sc->on_surface);
    if (placeholder) ver = ui_id_hash_str(ver, placeholder);

    ui_style_t wrap_st;
    memset(&wrap_st, 0, sizeof(wrap_st));
    wrap_st.dir = UI_DIR_COLUMN;
    wrap_st.w = UI_SIZE_GROW(1);
    wrap_st.h = UI_SIZE_FIT();
    wrap_st.gap_dp = 4;

    ui_style_t field_st;
    memset(&field_st, 0, sizeof(field_st));
    field_st.w = UI_SIZE_GROW(1);
    field_st.h = UI_SIZE_FIXED(ui_form_factor(ctx) == UI_FORM_MOBILE ? 48 : 44);
    field_st.min_w_dp = 140;
    field_st.radius_dp = (variant == UI_TEXTFIELD_FILLED) ? 4 : 8;
    field_st.bg_argb = (variant == UI_TEXTFIELD_FILLED)
        ? sc->surface_container_highest
        : (enabled ? sc->surface : sc->surface_container_low);
    if (variant == UI_TEXTFIELD_OUTLINED) {
        field_st.border_argb = !enabled
            ? sc->outline_variant
            : (error ? sc->error : (inter.focused ? sc->primary : sc->outline));
        field_st.border_w_dp = (enabled && (inter.focused || error)) ? 2 : 1;
    }
    field_st.flags = enabled
        ? (UI_FLAG_INTERACTIVE | UI_FLAG_FOCUSABLE | UI_FLAG_TEXT_INPUT)
        : UI_FLAG_DISABLED;

    UI_BOX(ctx, NULL, wrap_st) {
        if (label && label[0] != '\0') {
            ui_text_style_t ls;
            memset(&ls, 0, sizeof(ls));
            ls.family = GFX_FONT_FAMILY_SANS;
            ls.size_dp = 12;
            ls.color_argb = error ? sc->error : (inter.focused ? sc->primary : sc->on_surface_variant);
            ui_text(ctx, NULL, label, ls);
        }
        ui_custom_canvas(ctx, id, field_st, draw_textfield_cb, dd, ver);
    }

    return result;
}
