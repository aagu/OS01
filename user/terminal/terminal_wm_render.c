#include "terminal_wm_render.h"
#include <stdlib.h>
#include <string.h>

static bool wm_font_header_ok(const psf2_t *font)
{
    if (!font) return false;
    if (font->magic != PSF2_MAGIC) return false;
    if (font->headersize < sizeof(psf2_t)) return false;
    if (font->numglyph == 0u || font->bytesperglyph == 0u) return false;
    if (font->width == 0u || font->height == 0u) return false;
    uint32_t row_bytes = (font->width + 7u) / 8u;
    if (font->height > UINT32_MAX / row_bytes) return false;
    if (font->bytesperglyph < row_bytes * font->height) return false;
    return true;
}

static void fill_u32(uint32_t *dst, size_t count, uint32_t value)
{
    for (size_t i = 0; i < count; ++i) {
        dst[i] = value;
    }
}

static void mark_slot_full(term_damage_t *d)
{
    d->full = true;
    d->count = 0u;
}

static void mark_both_slots_full(term_wm_render_t *r)
{
    mark_slot_full(&r->slot_damage[0]);
    mark_slot_full(&r->slot_damage[1]);
}

static bool try_merge_into(term_damage_rect_t *r2,
                           uint32_t *cur_x, uint32_t *cur_y,
                           uint32_t *cur_w, uint32_t *cur_h)
{
    if (r2->y == *cur_y && r2->h == *cur_h) {
        uint32_t r1l = r2->x,  r1r = r2->x + r2->w;
        uint32_t r2l = *cur_x, r2r = *cur_x + *cur_w;
        if (r1r >= r2l && r1l <= r2r) {
            uint32_t nl = (r1l < r2l) ? r1l : r2l;
            uint32_t nr = (r1r > r2r) ? r1r : r2r;
            r2->x = nl;
            r2->w = nr - nl;
            *cur_x = r2->x; *cur_y = r2->y;
            *cur_w = r2->w; *cur_h = r2->h;
            return true;
        }
    }
    if (r2->x == *cur_x && r2->w == *cur_w) {
        uint32_t r1t = r2->y,  r1b = r2->y + r2->h;
        uint32_t r2t = *cur_y, r2b = *cur_y + *cur_h;
        if (r1b >= r2t && r1t <= r2b) {
            uint32_t nt = (r1t < r2t) ? r1t : r2t;
            uint32_t nb = (r1b > r2b) ? r1b : r2b;
            r2->y = nt;
            r2->h = nb - nt;
            *cur_x = r2->x; *cur_y = r2->y;
            *cur_w = r2->w; *cur_h = r2->h;
            return true;
        }
    }
    return false;
}

static void add_damage_to_slot(term_damage_t *d,
                               uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (w == 0u || h == 0u) return;
    if (d->full) return;

    uint32_t cur_x = x, cur_y = y, cur_w = w, cur_h = h;
    uint32_t touched = UINT32_MAX;

    for (;;) {
        bool did = false;
        for (uint32_t i = 0; i < d->count; ++i) {
            if (i == touched) continue;
            term_damage_rect_t *r2 = &d->rects[i];
            if (try_merge_into(r2, &cur_x, &cur_y, &cur_w, &cur_h)) {
                if (touched != UINT32_MAX) {
                    /* Remove the previously-merged slot so it cannot ping-pong
                     * with r2 on the next iteration. */
                    d->rects[touched] = d->rects[--d->count];
                    if (i == d->count) {
                        i = touched;
                    }
                }
                touched = i;
                did = true;
                break;
            }
        }
        if (!did) break;
    }

    if (touched != UINT32_MAX) return;

    if (d->count >= TERM_DAMAGE_MAX_RECTS) {
        mark_slot_full(d);
        return;
    }
    term_damage_rect_t *dst = &d->rects[d->count++];
    dst->x = cur_x; dst->y = cur_y; dst->w = cur_w; dst->h = cur_h;
}

static void add_damage_both(term_wm_render_t *r,
                            uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (x >= r->width || y >= r->height || w == 0u || h == 0u) return;
    if (w > r->width - x)  w = r->width - x;
    if (h > r->height - y) h = r->height - y;
    if (w == 0u || h == 0u) return;
    add_damage_to_slot(&r->slot_damage[0], x, y, w, h);
    add_damage_to_slot(&r->slot_damage[1], x, y, w, h);
}

static void sort_slot_damage(term_damage_t *d)
{
    uint32_t n = d->count;
    if (n < 2u) return;
    for (uint32_t i = 1u; i < n; ++i) {
        term_damage_rect_t cur = d->rects[i];
        int32_t j = (int32_t)i;
        while (j > 0) {
            term_damage_rect_t *prev = &d->rects[j - 1];
            if (prev->y > cur.y || (prev->y == cur.y && prev->x > cur.x)) {
                d->rects[j] = *prev;
                --j;
            } else {
                break;
            }
        }
        d->rects[j] = cur;
    }
}

uint32_t *term_wm_render_alloc_shadow(uint32_t width, uint32_t height, uint32_t bg)
{
    if (width == 0u || height == 0u) return NULL;
    if ((size_t)width > SIZE_MAX / (size_t)height) return NULL;
    size_t pixels = (size_t)width * (size_t)height;
    if (pixels > SIZE_MAX / sizeof(uint32_t)) return NULL;

    uint32_t *buf = (uint32_t *)malloc(pixels * sizeof(uint32_t));
    if (!buf) return NULL;
    fill_u32(buf, pixels, bg);
    return buf;
}

void term_wm_render_commit_shadow(term_wm_render_t *r, uint32_t *new_shadow,
                                  uint32_t width, uint32_t height)
{
    if (!r || !new_shadow || width == 0u || height == 0u) return;
    free(r->shadow);
    r->shadow = new_shadow;
    r->width = width;
    r->height = height;
    r->last_cursor_col = -1;
    r->last_cursor_row = -1;
    r->last_cursor_visible = false;
    mark_both_slots_full(r);
}

bool term_wm_render_init(term_wm_render_t *r, const psf2_t *font,
                         term_core_t *core, uint32_t width, uint32_t height,
                         uint32_t fg, uint32_t bg, uint32_t cursor_unfocused_fg)
{
    if (!r || !core || !wm_font_header_ok(font)) return false;
    uint32_t *shadow = term_wm_render_alloc_shadow(width, height, bg);
    if (!shadow) return false;

    memset(r, 0, sizeof(*r));
    r->font = font;
    r->core = core;
    r->shadow = shadow;
    r->width = width;
    r->height = height;
    r->fg = fg;
    r->bg = bg;
    r->cursor_unfocused_fg = cursor_unfocused_fg;
    r->focused = true;
    r->last_focused = true;
    r->last_cursor_col = -1;
    r->last_cursor_row = -1;
    r->last_cursor_visible = false;
    r->last_alt_active = core->alt_active;
    mark_both_slots_full(r);
    return true;
}

void term_wm_render_free(term_wm_render_t *r)
{
    if (!r) return;
    free(r->shadow);
    r->shadow = NULL;
    r->width = 0u;
    r->height = 0u;
}

bool term_wm_render_resize(term_wm_render_t *r, uint32_t width, uint32_t height)
{
    if (!r) return false;
    uint32_t *next = term_wm_render_alloc_shadow(width, height, r->bg);
    if (!next) return false;
    term_wm_render_commit_shadow(r, next, width, height);
    return true;
}

void term_wm_render_set_focused(term_wm_render_t *r, bool focused)
{
    if (!r) return;
    r->focused = focused;
}

bool term_wm_render_cursor_update(term_wm_render_t *r)
{
    if (!r || !r->core) return false;
    term_core_t *core = r->core;
    if (!core->main_buf || !core->dirty || core->rows <= 0 || core->cols <= 0)
        return false;

    bool cursor_changed = (core->col != r->last_cursor_col ||
                           core->row != r->last_cursor_row ||
                           core->cursor_visible != r->last_cursor_visible ||
                           r->focused != r->last_focused);

    if (cursor_changed) {
        if (r->last_cursor_row >= 0 && r->last_cursor_row < core->rows &&
            r->last_cursor_col >= 0 && r->last_cursor_col < core->cols) {
            core->dirty[r->last_cursor_row * core->cols + r->last_cursor_col] = true;
        }
        if (core->row >= 0 && core->row < core->rows &&
            core->col >= 0 && core->col < core->cols) {
            core->dirty[core->row * core->cols + core->col] = true;
        }
        return true;
    }
    return false;
}

static void draw_glyph_shadow(term_wm_render_t *r, uint32_t dst_x, uint32_t dst_y,
                              const uint8_t *mask, uint32_t mask_stride)
{
    uint32_t fw = r->font->width;
    uint32_t fh = r->font->height;
    if (dst_x >= r->width || dst_y >= r->height) return;

    uint32_t draw_w = (fw <= r->width - dst_x)  ? fw : (r->width - dst_x);
    uint32_t draw_h = (fh <= r->height - dst_y) ? fh : (r->height - dst_y);

    for (uint32_t row = 0u; row < draw_h; ++row) {
        const uint8_t *mrow = mask + (size_t)row * (size_t)mask_stride;
        uint32_t *drow = r->shadow + (size_t)(dst_y + row) * (size_t)r->width + dst_x;
        for (uint32_t col = 0u; col < draw_w; ++col) {
            uint8_t bit = (uint8_t)(0x80u >> (col & 7u));
            drow[col] = (mrow[col >> 3] & bit) ? r->fg : r->bg;
        }
    }
}

void term_wm_render_flush(term_wm_render_t *r)
{
    if (!r || !r->core || !r->shadow || !r->font) return;
    term_core_t *core = r->core;
    const psf2_t *font = r->font;
    if (core->rows <= 0 || core->cols <= 0) return;

    (void)term_wm_render_cursor_update(r);

    /* Detect alt-screen transition: clear full shadow and repaint all cells. */
    if (core->alt_active != r->last_alt_active) {
        fill_u32(r->shadow, (size_t)r->width * (size_t)r->height, r->bg);
        mark_both_slots_full(r);
        term_core_mark_all_dirty(core);
        r->last_alt_active = core->alt_active;
        core->scroll_lines_pending = 0;
        r->last_cursor_row = -1;
        r->last_cursor_visible = false;
    }

    term_cell_t *screen = term_core_screen(core);
    if (!screen) return;

    /* Handle pending pixel scrolling in shadow buffer. */
    if (core->scroll_lines_pending > 0) {
        int k = core->scroll_lines_pending;
        core->scroll_lines_pending = 0;
        uint64_t shift_px64 = (uint64_t)(uint32_t)k * (uint64_t)font->height;
        if (k >= core->rows || shift_px64 >= (uint64_t)r->height) {
            fill_u32(r->shadow, (size_t)r->width * (size_t)r->height, r->bg);
            mark_both_slots_full(r);
            term_core_mark_all_dirty(core);
            r->last_cursor_row = -1;
            r->last_cursor_visible = false;
        } else {
            uint32_t shift_px = (uint32_t)shift_px64;
            uint32_t keep_rows = r->height - shift_px;
            memmove(r->shadow,
                    r->shadow + (size_t)shift_px * (size_t)r->width,
                    (size_t)keep_rows * (size_t)r->width * sizeof(uint32_t));
            fill_u32(r->shadow + (size_t)keep_rows * (size_t)r->width,
                     (size_t)shift_px * (size_t)r->width,
                     r->bg);
            mark_both_slots_full(r);

            if (r->last_cursor_visible && r->last_cursor_row >= 0) {
                int shifted_row = r->last_cursor_row - k;
                if (shifted_row >= 0 && shifted_row < core->rows &&
                    r->last_cursor_col >= 0 && r->last_cursor_col < core->cols &&
                    core->dirty) {
                    core->dirty[shifted_row * core->cols + r->last_cursor_col] = true;
                }
                r->last_cursor_row = -1;
                r->last_cursor_visible = false;
            }
        }
    }

    uint32_t mask_stride = (font->width + 7u) / 8u;

    for (int row = 0; row < core->rows; ++row) {
        uint32_t py = (uint32_t)row * font->height;
        int min_col = -1, max_col = -1;
        for (int col = 0; col < core->cols; ++col) {
            if (term_core_is_dirty(core, row, col)) {
                if (min_col < 0) min_col = col;
                max_col = col;
            }
        }
        if (min_col >= 0) {
            uint32_t px = (uint32_t)min_col * font->width;
            uint32_t pw = (uint32_t)(max_col - min_col + 1) * font->width;
            add_damage_both(r, px, py, pw, font->height);
        }

        for (int col = 0; col < core->cols; ++col) {
            if (term_core_is_dirty(core, row, col)) {
                uint8_t g = screen[row * core->cols + col].glyph;
                uint32_t glyph_idx;
                if (g > 0u && (uint32_t)g < font->numglyph)
                    glyph_idx = (uint32_t)g;
                else if (' ' < font->numglyph)
                    glyph_idx = (uint32_t)' ';
                else
                    glyph_idx = 0u;

                const uint8_t *mask = (const uint8_t *)font + font->headersize
                    + (size_t)glyph_idx * (size_t)font->bytesperglyph;

                draw_glyph_shadow(r, (uint32_t)col * font->width, py, mask, mask_stride);
                term_core_clear_dirty(core, row, col);
            }
        }
    }

    /* Render underline cursor if visible. */
    if (core->cursor_visible &&
        core->row >= 0 && core->row < core->rows &&
        core->col >= 0 && core->col < core->cols) {
        uint32_t cx = (uint32_t)core->col * font->width;
        uint32_t cy = (uint32_t)(core->row + 1) * font->height - 1u;
        if (cx < r->width && cy < r->height) {
            uint32_t cw = (font->width <= r->width - cx) ? font->width : (r->width - cx);
            uint32_t cur_color = r->focused ? r->fg : r->cursor_unfocused_fg;
            add_damage_both(r, cx, cy, cw, 1u);
            uint32_t *drow = r->shadow + (size_t)cy * (size_t)r->width + cx;
            for (uint32_t i = 0u; i < cw; ++i) {
                drow[i] = cur_color;
            }
        }
    }

    sort_slot_damage(&r->slot_damage[0]);
    sort_slot_damage(&r->slot_damage[1]);

    r->last_cursor_col = core->col;
    r->last_cursor_row = core->row;
    r->last_cursor_visible = core->cursor_visible;
    r->last_focused = r->focused;
}

bool term_wm_render_has_damage(const term_wm_render_t *r)
{
    if (!r) return false;
    return r->slot_damage[0].full || r->slot_damage[0].count > 0u ||
           r->slot_damage[1].full || r->slot_damage[1].count > 0u;
}

static void copy_rect_to_buf(const term_wm_render_t *r, const wm_buffer_t *buf,
                             uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (x >= r->width || y >= r->height || w == 0u || h == 0u) return;
    if (w > r->width - x)  w = r->width - x;
    if (h > r->height - y) h = r->height - y;

    uint8_t *dst_base = (uint8_t *)buf->pixels;
    size_t row_bytes = (size_t)w * sizeof(uint32_t);
    for (uint32_t row = 0u; row < h; ++row) {
        const uint32_t *src = r->shadow + (size_t)(y + row) * (size_t)r->width + x;
        uint32_t *dst = (uint32_t *)(dst_base + (size_t)(y + row) * (size_t)buf->stride) + x;
        memcpy(dst, src, row_bytes);
    }
}

bool term_wm_render_copy_to_buffer(term_wm_render_t *r,
                                   const wm_buffer_t *buf,
                                   wm_rect_t *out_rects,
                                   uint32_t max_rects,
                                   uint32_t *out_count)
{
    if (!r || !r->shadow || !buf || !buf->pixels || !out_count) return false;
    if (buf->buffer_id >= 2u) return false;
    if (buf->width != r->width || buf->height != r->height) return false;
    if (buf->stride < r->width * (uint32_t)sizeof(uint32_t)) return false;

    uint32_t slot = buf->buffer_id;
    term_damage_t *d = &r->slot_damage[slot];

    if (buf->buffer_gen != r->slot_gen[slot]) {
        mark_slot_full(d);
        r->slot_gen[slot] = buf->buffer_gen;
    }

    if (!d->full && d->count == 0u) {
        *out_count = 0u;
        return true;
    }

    if (d->full || !out_rects || max_rects == 0u || d->count > max_rects) {
        copy_rect_to_buf(r, buf, 0u, 0u, r->width, r->height);
        if (out_rects && max_rects >= 1u) {
            out_rects[0].x = 0;
            out_rects[0].y = 0;
            out_rects[0].w = r->width;
            out_rects[0].h = r->height;
            *out_count = 1u;
        } else {
            *out_count = 0u;
        }
        return true;
    }

    uint32_t emitted = 0u;
    for (uint32_t i = 0u; i < d->count; ++i) {
        uint32_t x = d->rects[i].x;
        uint32_t y = d->rects[i].y;
        uint32_t w = d->rects[i].w;
        uint32_t h = d->rects[i].h;
        if (x >= r->width || y >= r->height || w == 0u || h == 0u) continue;
        if (w > r->width - x)  w = r->width - x;
        if (h > r->height - y) h = r->height - y;
        if (w == 0u || h == 0u) continue;
        copy_rect_to_buf(r, buf, x, y, w, h);
        out_rects[emitted].x = (int32_t)x;
        out_rects[emitted].y = (int32_t)y;
        out_rects[emitted].w = w;
        out_rects[emitted].h = h;
        emitted++;
    }
    *out_count = emitted;
    return true;
}

void term_wm_render_ack_slot(term_wm_render_t *r, uint32_t buffer_id)
{
    if (!r || buffer_id >= 2u) return;
    r->slot_damage[buffer_id].full = false;
    r->slot_damage[buffer_id].count = 0u;
}
