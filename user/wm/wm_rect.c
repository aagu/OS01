#include "wm_rect.h"

static inline int64_t i64_min(int64_t a, int64_t b)
{
    return a < b ? a : b;
}

static inline int64_t i64_max(int64_t a, int64_t b)
{
    return a > b ? a : b;
}

bool wm_irect_intersect(wm_irect_t a, wm_irect_t b, wm_irect_t *out)
{
    if (!wm_irect_valid(a) || !wm_irect_valid(b)) {
        return false;
    }
    int64_t x1 = i64_max((int64_t)a.x, (int64_t)b.x);
    int64_t y1 = i64_max((int64_t)a.y, (int64_t)b.y);
    int64_t x2 = i64_min((int64_t)a.x + a.w, (int64_t)b.x + b.w);
    int64_t y2 = i64_min((int64_t)a.y + a.h, (int64_t)b.y + b.h);
    if (x2 <= x1 || y2 <= y1) {
        return false;
    }
    if (out) {
        out->x = (int32_t)x1;
        out->y = (int32_t)y1;
        out->w = (int32_t)(x2 - x1);
        out->h = (int32_t)(y2 - y1);
    }
    return true;
}

wm_irect_t wm_irect_union(wm_irect_t a, wm_irect_t b)
{
    if (!wm_irect_valid(a)) {
        return b;
    }
    if (!wm_irect_valid(b)) {
        return a;
    }
    int64_t x1 = i64_min((int64_t)a.x, (int64_t)b.x);
    int64_t y1 = i64_min((int64_t)a.y, (int64_t)b.y);
    int64_t x2 = i64_max((int64_t)a.x + a.w, (int64_t)b.x + b.w);
    int64_t y2 = i64_max((int64_t)a.y + a.h, (int64_t)b.y + b.h);
    wm_irect_t u = {
        .x = (int32_t)x1,
        .y = (int32_t)y1,
        .w = (int32_t)(x2 - x1),
        .h = (int32_t)(y2 - y1),
    };
    return u;
}

wm_irect_t wm_irect_clamp(wm_irect_t r, int32_t max_w, int32_t max_h)
{
    wm_irect_t empty = {0, 0, 0, 0};
    if (!wm_irect_valid(r) || max_w <= 0 || max_h <= 0) {
        return empty;
    }
    int64_t x1 = i64_max(0, (int64_t)r.x);
    int64_t y1 = i64_max(0, (int64_t)r.y);
    int64_t x2 = i64_min((int64_t)max_w, (int64_t)r.x + r.w);
    int64_t y2 = i64_min((int64_t)max_h, (int64_t)r.y + r.h);
    if (x2 <= x1 || y2 <= y1) {
        return empty;
    }
    wm_irect_t out = {
        .x = (int32_t)x1,
        .y = (int32_t)y1,
        .w = (int32_t)(x2 - x1),
        .h = (int32_t)(y2 - y1),
    };
    return out;
}

size_t wm_irect_subtract(wm_irect_t a, wm_irect_t b, wm_irect_t out[4])
{
    if (!wm_irect_valid(a)) {
        return 0;
    }
    wm_irect_t inter;
    if (!wm_irect_intersect(a, b, &inter)) {
        out[0] = a;
        return 1;
    }
    size_t n = 0;
    int64_t ax1 = a.x;
    int64_t ay1 = a.y;
    int64_t ax2 = (int64_t)a.x + a.w;
    int64_t ay2 = (int64_t)a.y + a.h;

    int64_t ix1 = inter.x;
    int64_t iy1 = inter.y;
    int64_t ix2 = (int64_t)inter.x + inter.w;
    int64_t iy2 = (int64_t)inter.y + inter.h;

    /* Top band */
    if (iy1 > ay1) {
        out[n++] = (wm_irect_t){
            .x = (int32_t)ax1,
            .y = (int32_t)ay1,
            .w = (int32_t)(ax2 - ax1),
            .h = (int32_t)(iy1 - ay1),
        };
    }
    /* Bottom band */
    if (iy2 < ay2) {
        out[n++] = (wm_irect_t){
            .x = (int32_t)ax1,
            .y = (int32_t)iy2,
            .w = (int32_t)(ax2 - ax1),
            .h = (int32_t)(ay2 - iy2),
        };
    }
    /* Left middle band */
    if (ix1 > ax1) {
        out[n++] = (wm_irect_t){
            .x = (int32_t)ax1,
            .y = (int32_t)iy1,
            .w = (int32_t)(ix1 - ax1),
            .h = (int32_t)(iy2 - iy1),
        };
    }
    /* Right middle band */
    if (ix2 < ax2) {
        out[n++] = (wm_irect_t){
            .x = (int32_t)ix2,
            .y = (int32_t)iy1,
            .w = (int32_t)(ax2 - ix2),
            .h = (int32_t)(iy2 - iy1),
        };
    }
    return n;
}

static bool rect_contains_rect(wm_irect_t outer, wm_irect_t inner)
{
    int64_t ox2 = (int64_t)outer.x + outer.w;
    int64_t oy2 = (int64_t)outer.y + outer.h;
    int64_t ix2 = (int64_t)inner.x + inner.w;
    int64_t iy2 = (int64_t)inner.y + inner.h;
    return (int64_t)inner.x >= (int64_t)outer.x && ix2 <= ox2 &&
           (int64_t)inner.y >= (int64_t)outer.y && iy2 <= oy2;
}

static bool rects_mergeable(wm_irect_t a, wm_irect_t b, wm_irect_t *merged)
{
    if (rect_contains_rect(a, b)) {
        *merged = a;
        return true;
    }
    if (rect_contains_rect(b, a)) {
        *merged = b;
        return true;
    }
    /* Horizontal adjacency/overlap with matching vertical span */
    if (a.y == b.y && a.h == b.h) {
        int64_t ax2 = (int64_t)a.x + a.w;
        int64_t bx2 = (int64_t)b.x + b.w;
        if ((int64_t)a.x <= bx2 && (int64_t)b.x <= ax2) {
            *merged = wm_irect_union(a, b);
            return true;
        }
    }
    /* Vertical adjacency/overlap with matching horizontal span */
    if (a.x == b.x && a.w == b.w) {
        int64_t ay2 = (int64_t)a.y + a.h;
        int64_t by2 = (int64_t)b.y + b.h;
        if ((int64_t)a.y <= by2 && (int64_t)b.y <= ay2) {
            *merged = wm_irect_union(a, b);
            return true;
        }
    }
    return false;
}

static wm_irect_t fold_bbox(const wm_irect_t *list, size_t count)
{
    wm_irect_t bbox = {0, 0, 0, 0};
    for (size_t i = 0; i < count; ++i) {
        bbox = wm_irect_union(bbox, list[i]);
    }
    return bbox;
}

void wm_rect_list_merge(wm_irect_t *list, size_t *count, size_t max_out)
{
    if (!list || !count || *count == 0) {
        return;
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 0; i < *count; ++i) {
            for (size_t j = i + 1; j < *count; ++j) {
                wm_irect_t merged;
                if (rects_mergeable(list[i], list[j], &merged)) {
                    list[i] = merged;
                    list[j] = list[*count - 1];
                    (*count)--;
                    changed = true;
                    break;
                }
            }
            if (changed) {
                break;
            }
        }
    }
    if (max_out > 0 && *count > max_out) {
        list[0] = fold_bbox(list, *count);
        *count = wm_irect_valid(list[0]) ? 1u : 0u;
    }
}

void wm_rect_list_push(wm_irect_t *list, size_t *count, size_t cap,
                       wm_irect_t r, int32_t max_w, int32_t max_h)
{
    if (!list || !count || cap == 0) {
        return;
    }
    wm_irect_t c = wm_irect_clamp(r, max_w, max_h);
    if (!wm_irect_valid(c)) {
        return;
    }
    for (size_t i = 0; i < *count; ++i) {
        wm_irect_t merged;
        if (rects_mergeable(list[i], c, &merged)) {
            list[i] = merged;
            wm_rect_list_merge(list, count, cap);
            return;
        }
    }
    if (*count < cap) {
        list[(*count)++] = c;
        return;
    }
    wm_irect_t bbox = fold_bbox(list, *count);
    list[0] = wm_irect_union(bbox, c);
    *count = 1u;
}

size_t wm_occlude_rects(const wm_irect_t *in_rects, size_t in_count,
                        const wm_irect_t *occluders, size_t occ_count,
                        wm_irect_t *out_rects, size_t out_cap)
{
    if (!in_rects || in_count == 0 || !out_rects || out_cap == 0) {
        return 0;
    }

    wm_irect_t work_a[WM_OCCLUDE_WORK_MAX];
    wm_irect_t work_b[WM_OCCLUDE_WORK_MAX];
    wm_irect_t *cur = work_a;
    wm_irect_t *nxt = work_b;
    size_t cur_n = 0;

    for (size_t i = 0; i < in_count; ++i) {
        if (!wm_irect_valid(in_rects[i])) {
            continue;
        }
        if (cur_n < WM_OCCLUDE_WORK_MAX) {
            cur[cur_n++] = in_rects[i];
        } else {
            cur[0] = wm_irect_union(fold_bbox(cur, cur_n), in_rects[i]);
            cur_n = 1;
        }
    }

    for (size_t oi = 0; oi < occ_count && cur_n > 0; ++oi) {
        wm_irect_t occ = occluders[oi];
        if (!wm_irect_valid(occ)) {
            continue;
        }
        size_t nxt_n = 0;
        for (size_t wi = 0; wi < cur_n; ++wi) {
            wm_irect_t pieces[4];
            size_t pn = wm_irect_subtract(cur[wi], occ, pieces);
            for (size_t pi = 0; pi < pn; ++pi) {
                if (nxt_n < WM_OCCLUDE_WORK_MAX) {
                    nxt[nxt_n++] = pieces[pi];
                } else {
                    nxt[0] = wm_irect_union(fold_bbox(nxt, nxt_n), pieces[pi]);
                    nxt_n = 1;
                }
            }
        }
        wm_irect_t *tmp = cur;
        cur = nxt;
        nxt = tmp;
        cur_n = nxt_n;
    }

    if (cur_n == 0) {
        return 0;
    }

    wm_rect_list_merge(cur, &cur_n, out_cap);
    for (size_t i = 0; i < cur_n; ++i) {
        out_rects[i] = cur[i];
    }
    return cur_n;
}

static int64_t rect_area(wm_irect_t r)
{
    if (!wm_irect_valid(r)) {
        return 0;
    }
    return (int64_t)r.w * (int64_t)r.h;
}

void wm_rect_list_finalize_disjoint(wm_irect_t *list, size_t *count, size_t cap)
{
    if (!list || !count || *count == 0u || cap == 0u) {
        return;
    }

    wm_rect_list_merge(list, count, cap);

    /* Phase 1: coalesce overlapping pairs when union saves or equals area. */
    bool merged_any = true;
    while (merged_any && *count > 1u) {
        merged_any = false;
        for (size_t i = 0; i < *count; ++i) {
            for (size_t j = i + 1u; j < *count; ++j) {
                if (!wm_irect_intersect(list[i], list[j], NULL)) {
                    continue;
                }
                wm_irect_t u = wm_irect_union(list[i], list[j]);
                if (rect_area(u) <= rect_area(list[i]) + rect_area(list[j])) {
                    list[i] = u;
                    list[j] = list[*count - 1u];
                    (*count)--;
                    merged_any = true;
                    break;
                }
            }
            if (merged_any) {
                break;
            }
        }
    }

    /* Phase 2: eliminate any remaining overlaps via subtraction so no pixel is
     * composited or uploaded to VRAM more than once per frame. */
    if (*count > 1u) {
        wm_irect_t disjoint[WM_OCCLUDE_WORK_MAX];
        size_t dis_n = 0;
        size_t limit = cap < WM_OCCLUDE_WORK_MAX ? cap : WM_OCCLUDE_WORK_MAX;
        bool overflow = false;

        for (size_t i = 0; i < *count; ++i) {
            if (!wm_irect_valid(list[i])) {
                continue;
            }
            if (dis_n == 0u) {
                disjoint[dis_n++] = list[i];
                continue;
            }
            wm_irect_t pieces[WM_OCCLUDE_WORK_MAX];
            size_t pn = wm_occlude_rects(&list[i], 1u, disjoint, dis_n,
                                         pieces, WM_OCCLUDE_WORK_MAX);
            if (dis_n + pn > limit) {
                overflow = true;
                break;
            }
            for (size_t k = 0; k < pn; ++k) {
                disjoint[dis_n++] = pieces[k];
            }
        }

        if (overflow) {
            list[0] = fold_bbox(list, *count);
            *count = wm_irect_valid(list[0]) ? 1u : 0u;
        } else {
            for (size_t i = 0; i < dis_n; ++i) {
                list[i] = disjoint[i];
            }
            *count = dis_n;
        }
    }

    /* Phase 3: sort top-to-bottom (y ascending, then x ascending) for monotonic
     * scanline presentation order. */
    for (size_t i = 1u; i < *count; ++i) {
        wm_irect_t key = list[i];
        size_t j = i;
        while (j > 0u && (list[j - 1u].y > key.y ||
                          (list[j - 1u].y == key.y && list[j - 1u].x > key.x))) {
            list[j] = list[j - 1u];
            j--;
        }
        list[j] = key;
    }
}
