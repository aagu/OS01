#ifndef OS01_WM_SCALE_H
#define OS01_WM_SCALE_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Supported discrete HiDPI scale percentages (pure integer, zero float). */
#define WM_SCALE_PCT_100 100u
#define WM_SCALE_PCT_125 125u
#define WM_SCALE_PCT_150 150u
#define WM_SCALE_PCT_200 200u
#define WM_SCALE_COUNT   4u

static inline bool wm_scale_is_valid(uint32_t scale_pct) {
    return scale_pct == WM_SCALE_PCT_100 ||
           scale_pct == WM_SCALE_PCT_125 ||
           scale_pct == WM_SCALE_PCT_150 ||
           scale_pct == WM_SCALE_PCT_200;
}

static inline uint32_t wm_scale_normalize(uint32_t scale_pct) {
    return wm_scale_is_valid(scale_pct) ? scale_pct : WM_SCALE_PCT_100;
}

static inline uint32_t wm_scale_index(uint32_t scale_pct) {
    switch (scale_pct) {
    case WM_SCALE_PCT_125: return 1u;
    case WM_SCALE_PCT_150: return 2u;
    case WM_SCALE_PCT_200: return 3u;
    case WM_SCALE_PCT_100:
    default:               return 0u;
    }
}

static inline uint32_t wm_scale_from_index(uint32_t idx) {
    static const uint32_t k_scales[WM_SCALE_COUNT] = {
        WM_SCALE_PCT_100,
        WM_SCALE_PCT_125,
        WM_SCALE_PCT_150,
        WM_SCALE_PCT_200
    };
    if (idx >= WM_SCALE_COUNT) {
        return WM_SCALE_PCT_200;
    }
    return k_scales[idx];
}

static inline uint32_t wm_scale_step_n(uint32_t cur_pct, int steps) {
    int idx = (int)wm_scale_index(cur_pct) + steps;
    if (idx < 0) {
        idx = 0;
    } else if (idx >= (int)WM_SCALE_COUNT) {
        idx = (int)WM_SCALE_COUNT - 1;
    }
    return wm_scale_from_index((uint32_t)idx);
}

static inline uint32_t wm_scale_step(uint32_t cur_pct, int delta) {
    if (delta > 0) {
        return wm_scale_step_n(cur_pct, 1);
    }
    if (delta < 0) {
        return wm_scale_step_n(cur_pct, -1);
    }
    return wm_scale_normalize(cur_pct);
}

static inline bool wm_scale_parse(const char *s, uint32_t *out_pct) {
    if (!s || !out_pct || s[0] == '\0') {
        return false;
    }
    if (strcmp(s, "100") == 0 || strcmp(s, "100%") == 0 ||
        strcmp(s, "1") == 0 || strcmp(s, "1.0") == 0 || strcmp(s, "1x") == 0) {
        *out_pct = WM_SCALE_PCT_100;
        return true;
    }
    if (strcmp(s, "125") == 0 || strcmp(s, "125%") == 0 ||
        strcmp(s, "1.25") == 0 || strcmp(s, "1.25x") == 0) {
        *out_pct = WM_SCALE_PCT_125;
        return true;
    }
    if (strcmp(s, "150") == 0 || strcmp(s, "150%") == 0 ||
        strcmp(s, "1.5") == 0 || strcmp(s, "1.50") == 0 || strcmp(s, "1.5x") == 0) {
        *out_pct = WM_SCALE_PCT_150;
        return true;
    }
    if (strcmp(s, "200") == 0 || strcmp(s, "200%") == 0 ||
        strcmp(s, "2") == 0 || strcmp(s, "2.0") == 0 || strcmp(s, "2x") == 0) {
        *out_pct = WM_SCALE_PCT_200;
        return true;
    }
    return false;
}

static inline int64_t wm_scale__i64_to_phys(int64_t logical, uint32_t scale_pct) {
    uint32_t sp = wm_scale_normalize(scale_pct);
    if (logical >= 0) {
        return (logical * (int64_t)sp + 50) / 100;
    }
    return -(((-logical) * (int64_t)sp + 50) / 100);
}

static inline uint32_t wm_scale_to_phys_u32(uint32_t logical, uint32_t scale_pct) {
    uint32_t sp = wm_scale_normalize(scale_pct);
    uint64_t v = ((uint64_t)logical * (uint64_t)sp + 50u) / 100u;
    if (v > (uint64_t)UINT32_MAX) {
        return UINT32_MAX;
    }
    return (uint32_t)v;
}

static inline int32_t wm_scale_to_phys_i32(int32_t logical, uint32_t scale_pct) {
    int64_t v = wm_scale__i64_to_phys((int64_t)logical, scale_pct);
    if (v > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (v < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)v;
}

static inline uint32_t wm_scale_to_logical_floor_u32(uint32_t phys, uint32_t scale_pct) {
    uint32_t sp = wm_scale_normalize(scale_pct);
    return (uint32_t)(((uint64_t)phys * 100u) / (uint64_t)sp);
}

static inline uint32_t wm_scale_to_logical_round_u32(uint32_t phys, uint32_t scale_pct) {
    uint32_t sp = wm_scale_normalize(scale_pct);
    return (uint32_t)(((uint64_t)phys * 100u + (uint64_t)(sp / 2u)) / (uint64_t)sp);
}

static inline int32_t wm_scale_to_logical_i32(int32_t phys, uint32_t scale_pct) {
    uint32_t sp = wm_scale_normalize(scale_pct);
    int64_t p = (int64_t)phys;
    int64_t v;
    if (p >= 0) {
        v = (p * 100) / (int64_t)sp;
    } else {
        /* Floor division toward -infinity */
        v = -(((-p) * 100 + (int64_t)sp - 1) / (int64_t)sp);
    }
    if (v > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (v < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)v;
}

/*
 * Edge-based logical -> physical rectangle conversion.
 * Adjacent logical rects [lx, lx+lw) and [lx+lw, lx+lw+lw2) map to
 * adjacent physical rects with zero 1px cracks or overlaps.
 */
static inline void wm_scale_rect_to_phys(int32_t lx, int32_t ly,
                                         uint32_t lw, uint32_t lh,
                                         uint32_t scale_pct,
                                         int32_t *px, int32_t *py,
                                         uint32_t *pw, uint32_t *ph) {
    int64_t x0 = wm_scale__i64_to_phys((int64_t)lx, scale_pct);
    int64_t y0 = wm_scale__i64_to_phys((int64_t)ly, scale_pct);
    int64_t x1 = wm_scale__i64_to_phys((int64_t)lx + (int64_t)lw, scale_pct);
    int64_t y1 = wm_scale__i64_to_phys((int64_t)ly + (int64_t)lh, scale_pct);
    int64_t w = (x1 > x0) ? (x1 - x0) : 0;
    int64_t h = (y1 > y0) ? (y1 - y0) : 0;
    if (x0 > (int64_t)INT32_MAX) x0 = (int64_t)INT32_MAX;
    if (x0 < (int64_t)INT32_MIN) x0 = (int64_t)INT32_MIN;
    if (y0 > (int64_t)INT32_MAX) y0 = (int64_t)INT32_MAX;
    if (y0 < (int64_t)INT32_MIN) y0 = (int64_t)INT32_MIN;
    if (w > (int64_t)UINT32_MAX) w = (int64_t)UINT32_MAX;
    if (h > (int64_t)UINT32_MAX) h = (int64_t)UINT32_MAX;
    if (px) *px = (int32_t)x0;
    if (py) *py = (int32_t)y0;
    if (pw) *pw = (uint32_t)w;
    if (ph) *ph = (uint32_t)h;
}

/*
 * Continuous [100, 300] scale clamping and dp-to-px helpers (pure integer).
 * Unlike wm_scale_normalize() which snaps to the discrete output-scale set
 * {100, 125, 150, 200}, these helpers accept any percentage in [100, 300]
 * matching legacy gui_clamp_scale_pct / gui_dp_to_px / gui_hairline_px.
 */
static inline uint32_t wm_scale_clamp_pct(uint32_t scale_pct) {
    if (scale_pct < 100u) {
        return 100u;
    }
    if (scale_pct > 300u) {
        return 300u;
    }
    return scale_pct;
}

static inline int32_t wm_scale_dp_to_px(int32_t dp, uint32_t scale_pct) {
    int64_t sp = (int64_t)wm_scale_clamp_pct(scale_pct);
    int64_t v;
    if (dp >= 0) {
        v = ((int64_t)dp * sp + 50) / 100;
    } else {
        v = -(((-(int64_t)dp) * sp + 50) / 100);
    }
    if (v > (int64_t)INT32_MAX) {
        return INT32_MAX;
    }
    if (v < (int64_t)INT32_MIN) {
        return INT32_MIN;
    }
    return (int32_t)v;
}

static inline int32_t wm_scale_hairline_px(uint32_t scale_pct) {
    return (wm_scale_clamp_pct(scale_pct) >= 200u) ? 2 : 1;
}

#ifdef __cplusplus
}
#endif

#endif /* OS01_WM_SCALE_H */
