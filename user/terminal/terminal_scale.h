#ifndef OS01_TERMINAL_SCALE_H
#define OS01_TERMINAL_SCALE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure-integer HiDPI scale helpers for libterm/console without libwm dependency. */
#define TERM_SCALE_PCT_100 100u
#define TERM_SCALE_PCT_125 125u
#define TERM_SCALE_PCT_150 150u
#define TERM_SCALE_PCT_200 200u
#define TERM_SCALE_COUNT   4u

static inline bool term_scale_is_valid(uint32_t scale_pct)
{
    return scale_pct == TERM_SCALE_PCT_100 ||
           scale_pct == TERM_SCALE_PCT_125 ||
           scale_pct == TERM_SCALE_PCT_150 ||
           scale_pct == TERM_SCALE_PCT_200;
}

static inline uint32_t term_scale_normalize(uint32_t scale_pct)
{
    return term_scale_is_valid(scale_pct) ? scale_pct : TERM_SCALE_PCT_100;
}

static inline uint32_t term_scale_index(uint32_t scale_pct)
{
    if (scale_pct == TERM_SCALE_PCT_125) return 1u;
    if (scale_pct == TERM_SCALE_PCT_150) return 2u;
    if (scale_pct == TERM_SCALE_PCT_200) return 3u;
    return 0u;
}

static inline uint32_t term_scale_step(uint32_t cur_pct, int delta)
{
    static const uint32_t k_scales[TERM_SCALE_COUNT] = {
        TERM_SCALE_PCT_100,
        TERM_SCALE_PCT_125,
        TERM_SCALE_PCT_150,
        TERM_SCALE_PCT_200
    };
    int idx = (int)term_scale_index(cur_pct);
    if (delta > 0 && idx < (int)TERM_SCALE_COUNT - 1) idx++;
    else if (delta < 0 && idx > 0) idx--;
    return k_scales[idx];
}

static inline bool term_scale_parse(const char *s, uint32_t *out_pct)
{
    if (!s || !out_pct || s[0] == '\0') return false;
    if (strcmp(s, "100") == 0 || strcmp(s, "100%") == 0 ||
        strcmp(s, "1") == 0 || strcmp(s, "1.0") == 0 || strcmp(s, "1x") == 0) {
        *out_pct = TERM_SCALE_PCT_100;
        return true;
    }
    if (strcmp(s, "125") == 0 || strcmp(s, "125%") == 0 ||
        strcmp(s, "1.25") == 0 || strcmp(s, "1.25x") == 0) {
        *out_pct = TERM_SCALE_PCT_125;
        return true;
    }
    if (strcmp(s, "150") == 0 || strcmp(s, "150%") == 0 ||
        strcmp(s, "1.5") == 0 || strcmp(s, "1.50") == 0 || strcmp(s, "1.5x") == 0) {
        *out_pct = TERM_SCALE_PCT_150;
        return true;
    }
    if (strcmp(s, "200") == 0 || strcmp(s, "200%") == 0 ||
        strcmp(s, "2") == 0 || strcmp(s, "2.0") == 0 || strcmp(s, "2x") == 0) {
        *out_pct = TERM_SCALE_PCT_200;
        return true;
    }
    return false;
}

#ifdef __cplusplus
}
#endif

#endif /* OS01_TERMINAL_SCALE_H */
