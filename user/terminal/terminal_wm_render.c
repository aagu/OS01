#include "terminal_wm_render.h"
#include "terminal_damage.h"
#include <stdlib.h>
#include <string.h>

static bool wm_font_header_ok(const term_font_t *font)
{
    return term_font_is_valid(font);
}

static uint32_t wm_blend_a8_rgb(uint32_t bg, uint32_t fg, uint8_t a)
{
    if (a == 0u) return bg;
    if (a == 255u) return fg;
    uint32_t inv = 255u - (uint32_t)a;
    uint32_t r = (((fg >> 16) & 0xFFu) * a + ((bg >> 16) & 0xFFu) * inv + 127u) / 255u;
    uint32_t g = (((fg >> 8)  & 0xFFu) * a + ((bg >> 8)  & 0xFFu) * inv + 127u) / 255u;
    uint32_t b = ((fg & 0xFFu)         * a + (bg & 0xFFu)         * inv + 127u) / 255u;
    return (bg & 0xFF000000u) | (r << 16) | (g << 8) | b;
}

static void fill_u32(uint32_t *dst, size_t count, uint32_t value)
{
    for (size_t i = 0; i < count; ++i) {
        dst[i] = value;
    }
}

static void mark_both_slots_full(term_wm_render_t *r)
{
    term_damage_mark_full(&r->slot_damage[0]);
    term_damage_mark_full(&r->slot_damage[1]);
}

static void add_damage_both(term_wm_render_t *r,
                            uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (x >= r->width || y >= r->height || w == 0u || h == 0u) return;
    if (w > r->width - x)  w = r->width - x;
    if (h > r->height - y) h = r->height - y;
    if (w == 0u || h == 0u) return;
    term_damage_add(&r->slot_damage[0], x, y, w, h);
    term_damage_add(&r->slot_damage[1], x, y, w, h);
}

static bool cell_in_selection(const term_wm_render_t *r, int row, int col)
{
    if (!r || !r->sel_active) return false;
    if (row < r->sel_start_row || row > r->sel_end_row) return false;
    if (row == r->sel_start_row && row == r->sel_end_row) {
        return col >= r->sel_start_col && col <= r->sel_end_col;
    }
    if (row == r->sel_start_row) return col >= r->sel_start_col;
    if (row == r->sel_end_row)   return col <= r->sel_end_col;
    return true;
}

static void mark_selection_dirty(term_wm_render_t *r, int r0, int r1)
{
    if (!r || !r->core || !r->core->dirty) return;
    if (r0 < 0) r0 = 0;
    if (r1 >= r->core->rows) r1 = r->core->rows - 1;
    for (int row = r0; row <= r1; ++row) {
        for (int col = 0; col < r->core->cols; ++col) {
            r->core->dirty[row * r->core->cols + col] = true;
        }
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

void term_wm_render_set_font(term_wm_render_t *r, const term_font_t *font)
{
    if (!r || !font) return;
    r->font = font;
    r->last_cursor_col = -1;
    r->last_cursor_row = -1;
    r->last_cursor_visible = false;
    if (r->shadow && r->width > 0u && r->height > 0u) {
        fill_u32(r->shadow, (size_t)r->width * (size_t)r->height, r->bg);
    }
    mark_both_slots_full(r);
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
    r->sel_active = false;
    r->sb_dragging = false;
    r->last_sb_dragging = false;
    r->last_sb_visible = false;
    r->last_view_offset = r->core ? r->core->view_offset : 0;
    r->last_sb_count = -1;
    mark_both_slots_full(r);
}

bool term_wm_render_init(term_wm_render_t *r, const term_font_t *font,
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
    r->cursor_fg = fg;
    r->cursor_unfocused_fg = cursor_unfocused_fg;
    r->selection_fg = bg;
    r->selection_bg = fg;
    r->sb_track = TERM_WM_SB_TRACK;
    r->sb_thumb = TERM_WM_SB_THUMB;
    r->sb_thumb_active = TERM_WM_SB_THUMB_ACTIVE;
    r->use_explicit_selection = false;
    r->focused = true;
    r->last_focused = true;
    r->last_cursor_col = -1;
    r->last_cursor_row = -1;
    r->last_cursor_visible = false;
    r->last_alt_active = core->alt_active;
    r->last_view_offset = core->view_offset;
    r->last_sb_count = -1;
    r->sb_dragging = false;
    r->last_sb_dragging = false;
    r->last_sb_visible = false;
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

uint32_t term_wm_render_text_width(uint32_t surface_w, uint32_t font_w)
{
    if (font_w > 0u && surface_w > font_w + TERM_WM_SCROLLBAR_W) {
        return surface_w - TERM_WM_SCROLLBAR_W;
    }
    return surface_w;
}

void term_wm_render_set_theme(term_wm_render_t *r, const term_wm_theme_t *theme)
{
    if (!r || !theme) return;
    r->fg = theme->fg;
    r->bg = theme->bg;
    r->cursor_fg = theme->cursor_fg;
    r->cursor_unfocused_fg = theme->cursor_unfocused_fg;
    r->selection_fg = theme->selection_fg;
    r->selection_bg = theme->selection_bg;
    r->sb_track = theme->sb_track;
    r->sb_thumb = theme->sb_thumb;
    r->sb_thumb_active = theme->sb_thumb_active;
    r->use_explicit_selection = true;
    r->last_cursor_col = -1;
    r->last_cursor_row = -1;
    r->last_cursor_visible = false;
    r->last_sb_visible = false;
    if (r->shadow && r->width > 0u && r->height > 0u) {
        fill_u32(r->shadow, (size_t)r->width * (size_t)r->height, r->bg);
    }
    if (r->core) {
        term_core_mark_all_dirty(r->core);
    }
    mark_both_slots_full(r);
}

void term_wm_render_set_focused(term_wm_render_t *r, bool focused)
{
    if (!r) return;
    r->focused = focused;
}

void term_wm_render_set_sb_dragging(term_wm_render_t *r, bool dragging)
{
    if (!r) return;
    r->sb_dragging = dragging;
}

static void compute_scrollbar_thumb(const term_wm_render_t *r,
                                    uint32_t *out_y, uint32_t *out_h)
{
    uint32_t h = r->height;
    const term_core_t *core = r->core;
    uint64_t total = (uint64_t)(uint32_t)core->rows + (uint64_t)(uint32_t)core->sb_count;
    uint32_t thumb_h = (total > 0u)
        ? (uint32_t)(((uint64_t)h * (uint64_t)(uint32_t)core->rows) / total)
        : h;
    if (thumb_h < TERM_WM_SCROLLBAR_MIN_THUMB) thumb_h = TERM_WM_SCROLLBAR_MIN_THUMB;
    if (thumb_h > h) thumb_h = h;
    uint32_t track_span = h - thumb_h;
    uint32_t off = (core->view_offset > 0) ? (uint32_t)core->view_offset : 0u;
    if (off > (uint32_t)core->sb_count) off = (uint32_t)core->sb_count;
    uint32_t thumb_y = (track_span > 0u && core->sb_count > 0)
        ? (uint32_t)(((uint64_t)track_span * (uint64_t)((uint32_t)core->sb_count - off)) /
                     (uint64_t)(uint32_t)core->sb_count)
        : 0u;
    *out_y = thumb_y;
    *out_h = thumb_h;
}

int term_wm_render_scrollbar_offset_for_y(const term_wm_render_t *r, int y)
{
    if (!r || !r->core || r->core->alt_active || r->core->sb_count <= 0 || r->height == 0u) {
        return 0;
    }
    uint32_t thumb_y = 0u, thumb_h = 0u;
    compute_scrollbar_thumb(r, &thumb_y, &thumb_h);
    (void)thumb_y;
    uint32_t track_span = r->height - thumb_h;
    if (track_span == 0u) return 0;

    int64_t centered = (int64_t)y - (int64_t)(thumb_h / 2u);
    if (centered <= 0) return r->core->sb_count;
    if ((uint64_t)centered >= (uint64_t)track_span) return 0;

    uint64_t num = ((uint64_t)track_span - (uint64_t)centered) *
                   (uint64_t)(uint32_t)r->core->sb_count +
                   (uint64_t)(track_span / 2u);
    int off = (int)(num / (uint64_t)track_span);
    if (off < 0) off = 0;
    if (off > r->core->sb_count) off = r->core->sb_count;
    return off;
}

void term_wm_render_set_selection(term_wm_render_t *r, bool active,
                                  int start_row, int start_col,
                                  int end_row, int end_col)
{
    if (!r) return;
    if (active && (start_row > end_row || (start_row == end_row && start_col > end_col))) {
        int tr = start_row; start_row = end_row; end_row = tr;
        int tc = start_col; start_col = end_col; end_col = tc;
    }

    if (r->sel_active == active &&
        (!active || (r->sel_start_row == start_row &&
                     r->sel_start_col == start_col &&
                     r->sel_end_row == end_row &&
                     r->sel_end_col == end_col))) {
        return;
    }

    if (r->sel_active) {
        mark_selection_dirty(r, r->sel_start_row, r->sel_end_row);
    }

    r->sel_active = active;
    r->sel_start_row = start_row;
    r->sel_start_col = start_col;
    r->sel_end_row = end_row;
    r->sel_end_col = end_col;

    if (r->sel_active) {
        mark_selection_dirty(r, r->sel_start_row, r->sel_end_row);
    }
}

static void visual_cursor_pos(const term_core_t *core, int *out_row, bool *out_vis)
{
    int vis_row = core->alt_active ? core->row : (core->row + core->view_offset);
    bool vis = core->cursor_visible &&
               vis_row >= 0 && vis_row < core->rows &&
               core->col >= 0 && core->col < core->cols;
    *out_row = vis_row;
    *out_vis = vis;
}

bool term_wm_render_cursor_update(term_wm_render_t *r)
{
    if (!r || !r->core || !r->core->main_buf || !r->core->dirty ||
        r->core->rows <= 0 || r->core->cols <= 0) {
        return false;
    }
    term_core_t *core = r->core;
    int vis_row = 0;
    bool vis_visible = false;
    visual_cursor_pos(core, &vis_row, &vis_visible);

    bool changed = (r->focused != r->last_focused ||
                    core->col != r->last_cursor_col ||
                    vis_row != r->last_cursor_row ||
                    vis_visible != r->last_cursor_visible);
    if (!changed) return false;

    if (r->last_cursor_visible &&
        r->last_cursor_row >= 0 && r->last_cursor_row < core->rows &&
        r->last_cursor_col >= 0 && r->last_cursor_col < core->cols) {
        core->dirty[r->last_cursor_row * core->cols + r->last_cursor_col] = true;
    }
    if (vis_visible) {
        core->dirty[vis_row * core->cols + core->col] = true;
    }
    return true;
}

static void draw_glyph_shadow(term_wm_render_t *r, uint32_t dst_x, uint32_t dst_y,
                              const uint8_t *mask, uint32_t mask_stride,
                              uint32_t fg, uint32_t bg)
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
            drow[col] = (mrow[col >> 3] & bit) ? fg : bg;
        }
    }
}

static void draw_ttf_glyph_shadow(term_wm_render_t *r, uint32_t dst_x, uint32_t dst_y,
                                  uint32_t cp, uint32_t fg, uint32_t bg)
{
    const term_font_t *font = r->font;
    uint32_t fw = font->width;
    uint32_t fh = font->height;
    if (dst_x >= r->width || dst_y >= r->height) return;

    uint32_t draw_w = (fw <= r->width - dst_x)  ? fw : (r->width - dst_x);
    uint32_t draw_h = (fh <= r->height - dst_y) ? fh : (r->height - dst_y);

    for (uint32_t row = 0u; row < draw_h; ++row) {
        fill_u32(r->shadow + (size_t)(dst_y + row) * (size_t)r->width + dst_x, draw_w, bg);
    }

    if (cp <= 0x20u)
        return;

    gfx_font_face_t *face = font->mono;
    if (font->cjk && (!face || !gfx_font_has_codepoint(face, cp)) &&
        gfx_font_has_codepoint(font->cjk, cp)) {
        face = font->cjk;
    }
    gfx_glyph_view_t gv;
    if (!face || !gfx_font_get_glyph(face, font->pixel_height, cp, &gv) ||
        !gv.bitmap || gv.width == 0u || gv.height == 0u) {
        return;
    }

    int32_t gx = (int32_t)dst_x + (int32_t)gv.bearing_x;
    int32_t gy = (int32_t)dst_y + font->ascender - (int32_t)gv.bearing_y;
    int32_t clip_x0 = (int32_t)dst_x;
    int32_t clip_y0 = (int32_t)dst_y;
    int32_t clip_x1 = (int32_t)(dst_x + draw_w);
    int32_t clip_y1 = (int32_t)(dst_y + draw_h);

    for (uint32_t row = 0u; row < gv.height; ++row) {
        int32_t py = gy + (int32_t)row;
        if (py < clip_y0 || py >= clip_y1)
            continue;
        const uint8_t *arow = gv.bitmap + (size_t)row * (size_t)gv.width;
        uint32_t *drow = r->shadow + (size_t)py * (size_t)r->width;
        for (uint32_t col = 0u; col < gv.width; ++col) {
            uint8_t a = arow[col];
            if (a == 0u)
                continue;
            int32_t px = gx + (int32_t)col;
            if (px < clip_x0 || px >= clip_x1)
                continue;
            drow[px] = wm_blend_a8_rgb(bg, fg, a);
        }
    }
}

void term_wm_render_flush(term_wm_render_t *r)
{
    if (!r || !r->core || !r->shadow || !r->font) return;
    term_core_t *core = r->core;
    const term_font_t *font = r->font;
    if (core->rows <= 0 || core->cols <= 0) return;

    (void)term_wm_render_cursor_update(r);

    uint32_t text_w = term_wm_render_text_width(r->width, font->width);

    /* Detect alt-screen transition: clear full shadow and repaint all cells. */
    if (core->alt_active != r->last_alt_active) {
        fill_u32(r->shadow, (size_t)r->width * (size_t)r->height, r->bg);
        mark_both_slots_full(r);
        term_core_mark_all_dirty(core);
        r->last_alt_active = core->alt_active;
        r->last_view_offset = core->view_offset;
        r->sel_active = false;
        r->sb_dragging = false;
        core->scroll_lines_pending = 0;
        r->last_cursor_row = -1;
        r->last_cursor_visible = false;
    }

    /* Detect scrollback viewport offset change: suppress pixel scroll and repaint full viewport. */
    if (!core->alt_active && core->view_offset != r->last_view_offset) {
        core->scroll_lines_pending = 0;
        term_core_mark_all_dirty(core);
        mark_both_slots_full(r);
        r->last_cursor_row = -1;
        r->last_cursor_visible = false;
    }

    if (!term_core_screen(core)) return;

    /* Handle pending pixel scrolling in shadow buffer (live bottom or alt-screen only). */
    if (core->scroll_lines_pending > 0) {
        int k = core->scroll_lines_pending;
        core->scroll_lines_pending = 0;
        if (!core->alt_active && (core->view_offset != 0 || r->last_view_offset != 0)) {
            term_core_mark_all_dirty(core);
            mark_both_slots_full(r);
            r->last_cursor_row = -1;
            r->last_cursor_visible = false;
        } else {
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
                if (text_w < r->width) {
                    /* Preserve right-hand scrollbar column by shifting only [0, text_w). */
                    for (uint32_t y = 0u; y < keep_rows; ++y) {
                        memmove(r->shadow + (size_t)y * (size_t)r->width,
                                r->shadow + (size_t)(y + shift_px) * (size_t)r->width,
                                (size_t)text_w * sizeof(uint32_t));
                    }
                    for (uint32_t y = keep_rows; y < r->height; ++y) {
                        fill_u32(r->shadow + (size_t)y * (size_t)r->width, text_w, r->bg);
                    }
                } else {
                    memmove(r->shadow,
                            r->shadow + (size_t)shift_px * (size_t)r->width,
                            (size_t)keep_rows * (size_t)r->width * sizeof(uint32_t));
                    fill_u32(r->shadow + (size_t)keep_rows * (size_t)r->width,
                             (size_t)shift_px * (size_t)r->width,
                             r->bg);
                }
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
    }

    uint32_t mask_stride = (font->width + 7u) / 8u;

    for (int row = 0; row < core->rows; ++row) {
        const term_cell_t *vrow = term_core_view_row(core, row);
        if (!vrow) continue;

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
                const term_cell_t *cell = &vrow[col];
                uint8_t g = cell->glyph;
                uint32_t cell_fg, cell_bg;
                term_cell_resolve_colors(cell, r->fg, r->bg, &cell_fg, &cell_bg);
                if (cell_in_selection(r, row, col)) {
                    if (r->use_explicit_selection) {
                        cell_fg = r->selection_fg;
                        cell_bg = r->selection_bg;
                    } else {
                        uint32_t tmp = cell_fg;
                        cell_fg = cell_bg;
                        cell_bg = tmp;
                    }
                }
                if (font->is_ttf) {
                    draw_ttf_glyph_shadow(r, (uint32_t)col * font->width, py,
                                          (g > 0u) ? (uint32_t)g : (uint32_t)' ',
                                          cell_fg, cell_bg);
                } else if (font->psf2) {
                    const psf2_t *psf = font->psf2;
                    uint32_t glyph_idx;
                    if (g > 0u && (uint32_t)g < psf->numglyph)
                        glyph_idx = (uint32_t)g;
                    else if (' ' < psf->numglyph)
                        glyph_idx = (uint32_t)' ';
                    else
                        glyph_idx = 0u;

                    const uint8_t *mask = (const uint8_t *)psf + psf->headersize
                        + (size_t)glyph_idx * (size_t)psf->bytesperglyph;

                    draw_glyph_shadow(r, (uint32_t)col * font->width, py, mask, mask_stride,
                                      cell_fg, cell_bg);
                }
                term_core_clear_dirty(core, row, col);
            }
        }
    }

    /* Render underline cursor at visual row if visible within viewport. */
    int vis_row = 0;
    bool vis_visible = false;
    visual_cursor_pos(core, &vis_row, &vis_visible);
    if (vis_visible) {
        uint32_t uh = (font->height > 16u) ? 2u : 1u;
        uint32_t cx = (uint32_t)core->col * font->width;
        uint32_t cy = (uint32_t)(vis_row + 1) * font->height - uh;
        if (cx < r->width && cy < r->height) {
            uint32_t cw = (font->width <= r->width - cx) ? font->width : (r->width - cx);
            uint32_t ch = (uh <= r->height - cy) ? uh : (r->height - cy);
            uint32_t cur_color = r->focused ? r->cursor_fg : r->cursor_unfocused_fg;
            add_damage_both(r, cx, cy, cw, ch);
            for (uint32_t u = 0u; u < ch; ++u) {
                uint32_t *drow = r->shadow + (size_t)(cy + u) * (size_t)r->width + cx;
                for (uint32_t i = 0u; i < cw; ++i) {
                    drow[i] = cur_color;
                }
            }
        }
    }

    /* Render or clear 6px right-hand scrollbar when reserved strip exists. */
    bool sb_visible = (!core->alt_active && core->sb_count > 0 && text_w < r->width);
    bool sb_dirty = (sb_visible != r->last_sb_visible) ||
                    (sb_visible && (core->view_offset != r->last_view_offset ||
                                    core->sb_count != r->last_sb_count ||
                                    r->sb_dragging != r->last_sb_dragging)) ||
                    (sb_visible && (r->slot_damage[0].full || r->slot_damage[1].full));
    if (sb_dirty && text_w < r->width) {
        uint32_t sb_w = r->width - text_w;
        if (sb_visible) {
            uint32_t thumb_y = 0u, thumb_h = 0u;
            compute_scrollbar_thumb(r, &thumb_y, &thumb_h);
            uint32_t thumb_col = r->sb_dragging ? r->sb_thumb_active : r->sb_thumb;
            for (uint32_t y = 0u; y < r->height; ++y) {
                uint32_t color = (y >= thumb_y && y < thumb_y + thumb_h)
                    ? thumb_col : r->sb_track;
                fill_u32(r->shadow + (size_t)y * (size_t)r->width + text_w, sb_w, color);
            }
        } else {
            for (uint32_t y = 0u; y < r->height; ++y) {
                fill_u32(r->shadow + (size_t)y * (size_t)r->width + text_w, sb_w, r->bg);
            }
        }
        add_damage_both(r, text_w, 0u, sb_w, r->height);
    }

    term_damage_sort(&r->slot_damage[0]);
    term_damage_sort(&r->slot_damage[1]);

    r->last_cursor_col = core->col;
    r->last_cursor_row = vis_row;
    r->last_cursor_visible = vis_visible;
    r->last_focused = r->focused;
    r->last_view_offset = core->view_offset;
    r->last_sb_count = core->sb_count;
    r->last_sb_dragging = r->sb_dragging;
    r->last_sb_visible = sb_visible;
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
        term_damage_mark_full(d);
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
    term_damage_ack(&r->slot_damage[buffer_id]);
}
