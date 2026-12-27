#include "terminal_render.h"
#include "terminal_damage.h"
#include <string.h>

bool term_font_validate(const void *data, size_t size, const psf2_t **out_font)
{
    if (!data || size < sizeof(psf2_t)) return false;

    const psf2_t *hdr = (const psf2_t *)data;
    if (hdr->magic != PSF2_MAGIC) return false;
    if (hdr->headersize < sizeof(psf2_t) || hdr->headersize > size) return false;
    if (hdr->numglyph == 0u || hdr->bytesperglyph == 0u) return false;
    if (hdr->width == 0u || hdr->height == 0u) return false;

    // Check glyph capacity: bytesperglyph must hold at least ceil(width / 8) * height
    uint32_t row_bytes = hdr->width / 8u + ((hdr->width & 7u) != 0u);
    if (hdr->height > UINT32_MAX / row_bytes) return false;
    uint32_t min_bytes_per_glyph = row_bytes * hdr->height;
    if (hdr->bytesperglyph < min_bytes_per_glyph) return false;

    // Check total file size: headersize + numglyph * bytesperglyph <= size
    if (hdr->bytesperglyph > (SIZE_MAX - hdr->headersize) / hdr->numglyph) return false;
    size_t required_size = (size_t)hdr->headersize + (size_t)hdr->numglyph * (size_t)hdr->bytesperglyph;
    if (size < required_size) return false;

    if (out_font) *out_font = hdr;
    return true;
}

static uint32_t term_blend_a8_rgb(uint32_t bg, uint32_t fg, uint8_t a)
{
    if (a == 0u) return bg;
    if (a == 255u) return fg;
    uint32_t inv = 255u - (uint32_t)a;
    uint32_t r = (((fg >> 16) & 0xFFu) * a + ((bg >> 16) & 0xFFu) * inv + 127u) / 255u;
    uint32_t g = (((fg >> 8)  & 0xFFu) * a + ((bg >> 8)  & 0xFFu) * inv + 127u) / 255u;
    uint32_t b = ((fg & 0xFFu)         * a + (bg & 0xFFu)         * inv + 127u) / 255u;
    return (bg & 0xFF000000u) | (r << 16) | (g << 8) | b;
}

static void term_render_draw_ttf_cell(gfx_handle_t *gfx, const term_font_t *font,
                                      int32_t dst_x, int32_t dst_y,
                                      uint32_t cp, uint32_t fg, uint32_t bg)
{
    gfx_fill_rect(gfx, dst_x, dst_y, font->width, font->height, bg);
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

    int32_t gx = dst_x + (int32_t)gv.bearing_x;
    int32_t gy = dst_y + font->ascender - (int32_t)gv.bearing_y;
    int32_t cell_x1 = dst_x + (int32_t)font->width;
    int32_t cell_y1 = dst_y + (int32_t)font->height;

    for (uint32_t row = 0u; row < gv.height; ++row) {
        int32_t py = gy + (int32_t)row;
        if (py < dst_y || py >= cell_y1)
            continue;
        const uint8_t *arow = gv.bitmap + (size_t)row * (size_t)gv.width;
        for (uint32_t col = 0u; col < gv.width; ++col) {
            uint8_t a = arow[col];
            if (a == 0u)
                continue;
            int32_t px = gx + (int32_t)col;
            if (px < dst_x || px >= cell_x1)
                continue;
            gfx_pixel(gfx, px, py, term_blend_a8_rgb(bg, fg, a));
        }
    }
}

void term_render_init(term_render_t *r, gfx_handle_t *gfx, const term_font_t *font,
                      term_core_t *core, uint32_t fg, uint32_t bg)
{
    if (!r) return;
    r->gfx = gfx;
    r->font = font;
    r->core = core;
    r->fg = fg;
    r->bg = bg;
    r->last_cursor_col = -1;
    r->last_cursor_row = -1;
    r->last_cursor_visible = false;
    r->last_alt_active = false;
    /* Task 4: a freshly-bound renderer starts with full=true so a first
     * present presents the entire view. */
    memset(&r->pending_damage, 0, sizeof(r->pending_damage));
    term_damage_mark_full(&r->pending_damage);
}

bool term_render_cursor_update(term_render_t *r)
{
    if (!r) return false;
    return term_damage_mark_cursor_dirty(r->core,
                                         r->last_cursor_col,
                                         r->last_cursor_row,
                                         r->last_cursor_visible,
                                         false);
}

void term_render_flush(term_render_t *r)
{
    if (!r || !r->core || !r->gfx || !r->font) return;
    term_core_t *core = r->core;
    const term_font_t *font = r->font;

    // Detect alt-screen transition: clear full view to erase old screen pixels.
    if (core->alt_active != r->last_alt_active) {
        term_render_clear(r);   /* also sets pending_damage.full = true */
        r->last_alt_active = core->alt_active;
        core->scroll_lines_pending = 0;
    }

    term_cell_t *screen = term_core_screen(core);
    if (!screen) return;

    // Handle pending pixel scrolling.
    if (core->scroll_lines_pending > 0) {
        int k = core->scroll_lines_pending;
        core->scroll_lines_pending = 0;
        if (k >= core->rows) {
            term_render_clear(r);
            term_core_mark_all_dirty(core);
            r->last_cursor_row = -1;
            r->last_cursor_visible = false;
        } else {
            /* Pixel scroll moved every destination pixel — entire view
             * changed, so promote to full and discard the rect list.
             * Spec §6 / brief: 像素 scroll (including sub-screen) is
             * always full pending. */
            int32_t shift_px = -(int32_t)(k * (int)font->height);
            gfx_scroll(r->gfx, 0, shift_px, r->bg);
            term_damage_mark_full(&r->pending_damage);

            if (r->last_cursor_visible && r->last_cursor_row >= 0) {
                int shifted_cursor_row = r->last_cursor_row - k;
                if (shifted_cursor_row >= 0 && shifted_cursor_row < core->rows &&
                    r->last_cursor_col >= 0 && r->last_cursor_col < core->cols &&
                    core->dirty) {
                    core->dirty[shifted_cursor_row * core->cols + r->last_cursor_col] = true;
                }
                r->last_cursor_row = -1;
                r->last_cursor_visible = false;
            }
        }
    }

    uint32_t mask_stride = (font->width + 7u) / 8u;

    for (int row = 0; row < core->rows; row++) {
        /* Step 1: scan min/max dirty columns on this row and record the
         * pixel span in pending_damage BEFORE writing the first pixel.
         * Spec §6: damage must be recorded BEFORE pixels are written. */
        int min_col = -1, max_col = -1;
        for (int col = 0; col < core->cols; col++) {
            if (term_core_is_dirty(core, row, col)) {
                if (min_col < 0) min_col = col;
                max_col = col;
            }
        }
        if (min_col >= 0) {
            uint32_t x = (uint32_t)min_col * font->width;
            uint32_t y = (uint32_t)row * font->height;
            uint32_t w = (uint32_t)(max_col - min_col + 1) * font->width;
            uint32_t h = font->height;
            term_damage_add(&r->pending_damage, x, y, w, h);
        }

        /* Step 2: actually draw the dirty cells (TTF primary or PSF2 fallback). */
        for (int col = 0; col < core->cols; col++) {
            if (term_core_is_dirty(core, row, col)) {
                const term_cell_t *cell = &screen[row * core->cols + col];
                uint8_t g = cell->glyph;
                uint32_t cell_fg, cell_bg;
                term_cell_resolve_colors(cell, r->fg, r->bg, &cell_fg, &cell_bg);

                if (font->is_ttf) {
                    term_render_draw_ttf_cell(r->gfx, font,
                                              col * (int32_t)font->width,
                                              row * (int32_t)font->height,
                                              (g > 0u) ? (uint32_t)g : (uint32_t)' ',
                                              cell_fg, cell_bg);
                } else if (font->psf2) {
                    const psf2_t *psf = font->psf2;
                    uint32_t glyph_idx;
                    if (g > 0 && (uint32_t)g < psf->numglyph)
                        glyph_idx = (uint32_t)g;
                    else if (' ' < psf->numglyph)
                        glyph_idx = (uint32_t)' ';
                    else
                        glyph_idx = 0;

                    const uint8_t *mask = (const uint8_t *)psf + psf->headersize
                        + (size_t)glyph_idx * (size_t)psf->bytesperglyph;

                    gfx_draw_glyph(r->gfx,
                                   col * (int32_t)font->width,
                                   row * (int32_t)font->height,
                                   mask, mask_stride,
                                   font->width, font->height,
                                   cell_fg, cell_bg, true);
                }

                term_core_clear_dirty(core, row, col);
            }
        }
    }

    /* Render underline cursor if visible.  Spec §6: cursor drawing or
     * erase MUST be added to the damage set even when no cell is
     * dirty.  The underline row is the LAST pixel row of the cursor's
     * owning font cell, so it lives inside that cell's rect — when the
     * cell was dirty in this flush, the cursor's added span merges
     * into the cell rect (no-op).  When the cell is NOT dirty (e.g.
     * standalone visibility toggle), the cursor's 1-pixel-tall span
     * still gets recorded. */
    if (core->cursor_visible &&
        core->row >= 0 && core->row < core->rows &&
        core->col >= 0 && core->col < core->cols) {
        uint32_t uh = (font->height > 16u) ? 2u : 1u;
        uint32_t cx = (uint32_t)core->col * font->width;
        uint32_t cy = (uint32_t)(core->row + 1) * font->height - uh;
        term_damage_add(&r->pending_damage, cx, cy, font->width, uh);
        for (uint32_t u = 0u; u < uh; ++u) {
            gfx_hline(r->gfx, (int32_t)cx, (int32_t)(cy + u), font->width, r->fg);
        }
    }

    /* Final stable order before returning to display. */
    term_damage_sort(&r->pending_damage);

    r->last_cursor_col = core->col;
    r->last_cursor_row = core->row;
    r->last_cursor_visible = core->cursor_visible;
}

void term_render_clear(term_render_t *r)
{
    if (!r || !r->gfx) return;
    gfx_info_t info = gfx_get_info(r->gfx);
    if (info.width > 0 && info.height > 0) {
        gfx_fill_rect(r->gfx, 0, 0, info.width, info.height, r->bg);
    }
    /* Task 4: clear invalidates every previous rect — entire view is
     * dirty.  Set full=true and drop the list.  Subsequent add_damage_span
     * calls early-out because full is already set. */
    term_damage_mark_full(&r->pending_damage);
}

void term_render_get_damage(const term_render_t *r, term_damage_t *out)
{
    if (!r || !out) return;
    *out = r->pending_damage;
}

void term_render_ack_damage(term_render_t *r)
{
    if (!r) return;
    /* Spec §6: ack clears full+count without touching the handle's
     * pixels.  The renderer keeps its pixels as they are. */
    term_damage_ack(&r->pending_damage);
}
