/* user/fand/fand_curve.h — Thermal curve, hysteresis, and /proc/thermal parser */
#ifndef OS01_USER_FAND_CURVE_H
#define OS01_USER_FAND_CURVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FAND_MAX_POINTS             8U
#define FAND_AVG_WINDOW             3U
#define FAND_DEFAULT_POLL_SEC       2U
#define FAND_DEFAULT_HYST_MC        3000
#define FAND_DEFAULT_WATCHDOG_SEC   30U
#define FAND_DEFAULT_STALE_MS       15000ULL
#define FAND_FAILSAFE_ERRORS        3U
#define FAND_FAILSAFE_DUTY_PCT      100U

struct fand_point {
    int32_t  temp_mc;   /* Threshold in milli-Celsius */
    uint32_t duty_pct;  /* Target duty [0, 100] */
};

struct fand_config {
    uint32_t poll_sec;
    int32_t  hysteresis_mc;
    uint32_t watchdog_sec;
    uint64_t stale_ms;
    bool     has_invert;
    bool     invert;
    bool     has_watchdog;
    uint32_t min_duty_pct; /* Duty when temp < points[0].temp_mc */
    size_t   num_points;
    struct fand_point points[FAND_MAX_POINTS];
};

struct fand_thermal_sample {
    bool     ok;
    int32_t  temp_mc;
    uint64_t sample_ns;
};

struct fand_state {
    int32_t  ring[FAND_AVG_WINDOW];
    size_t   ring_count;
    size_t   ring_pos;

    int      active_tier; /* -1 = below points[0], 0..num_points-1 = tier index */
    uint32_t current_duty_pct;

    uint32_t consec_errors;
    bool     has_last_sample_ns;
    uint64_t last_sample_ns;
    uint64_t last_progress_ms;
    bool     failsafe;
};

void fand_default_config(struct fand_config *cfg);
void fand_state_init(struct fand_state *st, const struct fand_config *cfg);

/*
 * Parse /proc/thermal snapshot text.
 * Returns 0 on valid Version: 1 + State: ok + SampleNs + TempMilliC,
 * or -1 if malformed, unsupported, or State != ok.
 */
int fand_parse_thermal(const char *text, struct fand_thermal_sample *out);

/*
 * Parse /etc/fand.conf text into cfg (starting from defaults).
 * Returns 0 if valid; on invalid curve/bounds resets cfg to defaults and returns -1.
 */
int fand_parse_config(const char *text, struct fand_config *cfg);

/*
 * Advance control loop by one tick at monotonic time now_ms.
 * Returns target duty percentage [0, 100].
 */
uint32_t fand_step(struct fand_state *st,
                   const struct fand_config *cfg,
                   const struct fand_thermal_sample *sample,
                   uint64_t now_ms);

#endif /* OS01_USER_FAND_CURVE_H */
