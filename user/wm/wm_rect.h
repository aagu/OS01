#ifndef OS01_WM_RECT_H
#define OS01_WM_RECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WM_OCCLUDE_WORK_MAX 128u

typedef struct wm_irect {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} wm_irect_t;

static inline bool wm_irect_valid(wm_irect_t r)
{
    return r.w > 0 && r.h > 0;
}

static inline bool wm_irect_contains(wm_irect_t r, int32_t px, int32_t py)
{
    if (!wm_irect_valid(r)) {
        return false;
    }
    int64_t x2 = (int64_t)r.x + (int64_t)r.w;
    int64_t y2 = (int64_t)r.y + (int64_t)r.h;
    return (int64_t)px >= (int64_t)r.x && (int64_t)px < x2 &&
           (int64_t)py >= (int64_t)r.y && (int64_t)py < y2;
}

bool wm_irect_intersect(wm_irect_t a, wm_irect_t b, wm_irect_t *out);
wm_irect_t wm_irect_union(wm_irect_t a, wm_irect_t b);
wm_irect_t wm_irect_clamp(wm_irect_t r, int32_t max_w, int32_t max_h);

/*
 * Subtract b from a into up to 4 non-overlapping rectangles.
 * Returns number of output rectangles [0..4].
 */
size_t wm_irect_subtract(wm_irect_t a, wm_irect_t b, wm_irect_t out[4]);

/*
 * Push rect into list[0..cap), clamping to [0, max_w) x [0, max_h) and merging
 * overlapping/adjacent rects where possible. If capacity is reached, folds into
 * a bounding box so the list never drops dirty pixels.
 */
void wm_rect_list_push(wm_irect_t *list, size_t *count, size_t cap,
                       wm_irect_t r, int32_t max_w, int32_t max_h);

/* Compact overlapping or edge-adjacent same-span rectangles in-place. */
void wm_rect_list_merge(wm_irect_t *list, size_t *count, size_t max_out);

/*
 * Coalesce overlapping rectangles whose union area does not exceed the sum of
 * their areas (e.g. diagonal window drag old_fr + new_fr), split any remaining
 * overlaps into pairwise-disjoint rectangles, and sort top-to-bottom (y, x).
 */
void wm_rect_list_finalize_disjoint(wm_irect_t *list, size_t *count, size_t cap);

/*
 * Subtract all occluders[0..occ_count) from in_rects[0..in_count), writing
 * visible sub-rectangles into out_rects[0..out_cap).
 * Uses bounded static work array (WM_OCCLUDE_WORK_MAX); folds to bbox if exceeded.
 */
size_t wm_occlude_rects(const wm_irect_t *in_rects, size_t in_count,
                        const wm_irect_t *occluders, size_t occ_count,
                        wm_irect_t *out_rects, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_RECT_H */
