#include "terminal_damage.h"

void term_damage_mark_full(term_damage_t *d)
{
    if (!d) return;
    d->full = true;
    d->count = 0u;
}

void term_damage_ack(term_damage_t *d)
{
    if (!d) return;
    d->full = false;
    d->count = 0u;
}

/* Attempt to merge (cur_x, cur_y, cur_w, cur_h) into *r2.
 * Returns true if merged (caller refreshes cur_* from *r2). */
static bool try_merge_into(term_damage_rect_t *r2,
                           uint32_t *cur_x, uint32_t *cur_y,
                           uint32_t *cur_w, uint32_t *cur_h)
{
    /* Horizontal: same y/h, x intervals overlap or touch. */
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
    /* Vertical: same x/w, y intervals overlap or touch. */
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

void term_damage_add(term_damage_t *d,
                     uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (!d || w == 0u || h == 0u) return;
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
                     * with r2 on subsequent fixed-point passes. */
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
        term_damage_mark_full(d);
        return;
    }
    term_damage_rect_t *dst = &d->rects[d->count++];
    dst->x = cur_x; dst->y = cur_y; dst->w = cur_w; dst->h = cur_h;
}

void term_damage_sort(term_damage_t *d)
{
    if (!d) return;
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

bool term_damage_mark_cursor_dirty(term_core_t *core,
                                   int last_col, int last_row,
                                   bool last_visible, bool extra_changed)
{
    if (!core || !core->main_buf || !core->dirty ||
        core->rows <= 0 || core->cols <= 0) {
        return false;
    }

    bool changed = (extra_changed ||
                    core->col != last_col ||
                    core->row != last_row ||
                    core->cursor_visible != last_visible);
    if (!changed) return false;

    if (last_row >= 0 && last_row < core->rows &&
        last_col >= 0 && last_col < core->cols) {
        core->dirty[last_row * core->cols + last_col] = true;
    }
    if (core->row >= 0 && core->row < core->rows &&
        core->col >= 0 && core->col < core->cols) {
        core->dirty[core->row * core->cols + core->col] = true;
    }
    return true;
}
