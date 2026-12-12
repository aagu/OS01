/* user/fand/fand_curve.c — Thermal curve, hysteresis, and /proc/thermal parser */
#include "fand_curve.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

void fand_default_config(struct fand_config *cfg)
{
    if (!cfg)
        return;

    memset(cfg, 0, sizeof(*cfg));
    cfg->poll_sec = FAND_DEFAULT_POLL_SEC;
    cfg->hysteresis_mc = FAND_DEFAULT_HYST_MC;
    cfg->watchdog_sec = FAND_DEFAULT_WATCHDOG_SEC;
    cfg->stale_ms = FAND_DEFAULT_STALE_MS;
    cfg->has_invert = false;
    cfg->invert = true;
    cfg->has_watchdog = false;
    cfg->min_duty_pct = 25U;

    /* Default 5-tier Dragon Q8B curve:
     * <45C: 25%, >=45C: 40%, >=55C: 60%, >=65C: 80%, >=75C: 100%
     */
    cfg->num_points = 4U;
    cfg->points[0].temp_mc = 45000; cfg->points[0].duty_pct = 40U;
    cfg->points[1].temp_mc = 55000; cfg->points[1].duty_pct = 60U;
    cfg->points[2].temp_mc = 65000; cfg->points[2].duty_pct = 80U;
    cfg->points[3].temp_mc = 75000; cfg->points[3].duty_pct = 100U;
}

void fand_state_init(struct fand_state *st, const struct fand_config *cfg)
{
    if (!st)
        return;

    memset(st, 0, sizeof(*st));
    st->active_tier = -1;
    st->current_duty_pct = cfg ? cfg->min_duty_pct : 25U;
}

static const char *skip_ws(const char *p)
{
    while (*p == ' ' || *p == '\t')
        ++p;
    return p;
}

static bool parse_i64_line(const char *s, int64_t *out)
{
    s = skip_ws(s);
    if (*s == '\0' || *s == '\n' || *s == '\r')
        return false;

    bool neg = false;
    if (*s == '-') {
        neg = true;
        ++s;
    } else if (*s == '+') {
        ++s;
    }

    if (*s < '0' || *s > '9')
        return false;

    uint64_t acc = 0ULL;
    while (*s >= '0' && *s <= '9') {
        if (acc > 900000000000000000ULL)
            return false;
        acc = acc * 10ULL + (uint64_t)(*s - '0');
        ++s;
    }
    s = skip_ws(s);
    if (*s != '\0' && *s != '\n' && *s != '\r')
        return false;

    *out = neg ? -(int64_t)acc : (int64_t)acc;
    return true;
}

static bool parse_u64_line(const char *s, uint64_t *out)
{
    s = skip_ws(s);
    if (*s < '0' || *s > '9')
        return false;

    uint64_t acc = 0ULL;
    while (*s >= '0' && *s <= '9') {
        if (acc > (UINT64_MAX - 9ULL) / 10ULL)
            return false;
        acc = acc * 10ULL + (uint64_t)(*s - '0');
        ++s;
    }
    s = skip_ws(s);
    if (*s != '\0' && *s != '\n' && *s != '\r')
        return false;

    *out = acc;
    return true;
}

int fand_parse_thermal(const char *text, struct fand_thermal_sample *out)
{
    if (!text || !out)
        return -1;

    memset(out, 0, sizeof(*out));
    bool got_version = false;
    bool got_state_ok = false;
    bool got_sample_ns = false;
    bool got_temp = false;

    const char *p = text;
    while (*p != '\0') {
        const char *eol = p;
        while (*eol != '\0' && *eol != '\n')
            ++eol;

        if (strncmp(p, "Version:", 8) == 0) {
            uint64_t v = 0ULL;
            if (parse_u64_line(p + 8, &v) && v == 1ULL)
                got_version = true;
        } else if (strncmp(p, "State:", 6) == 0) {
            const char *v = skip_ws(p + 6);
            if (strncmp(v, "ok", 2) == 0 &&
                (v[2] == '\0' || v[2] == '\n' || v[2] == '\r' || v[2] == ' ' || v[2] == '\t')) {
                got_state_ok = true;
            }
        } else if (strncmp(p, "SampleNs:", 9) == 0) {
            uint64_t ns = 0ULL;
            if (parse_u64_line(p + 9, &ns)) {
                out->sample_ns = ns;
                got_sample_ns = true;
            }
        } else if (strncmp(p, "TempMilliC:", 11) == 0) {
            int64_t mc = 0;
            if (parse_i64_line(p + 11, &mc) && mc >= -50000 && mc <= 200000) {
                out->temp_mc = (int32_t)mc;
                got_temp = true;
            }
        }

        p = (*eol == '\n') ? (eol + 1) : eol;
    }

    if (!got_version || !got_state_ok || !got_sample_ns || !got_temp)
        return -1;

    out->ok = true;
    return 0;
}

int fand_parse_config(const char *text, struct fand_config *cfg)
{
    if (!cfg)
        return -1;

    fand_default_config(cfg);
    if (!text)
        return 0;

    struct fand_config tmp = *cfg;
    bool saw_point = false;
    size_t custom_points = 0U;

    const char *p = text;
    while (*p != '\0') {
        const char *eol = p;
        while (*eol != '\0' && *eol != '\n')
            ++eol;

        size_t line_len = (size_t)(eol - p);
        char line[128];
        if (line_len >= sizeof(line))
            goto bad;
        memcpy(line, p, line_len);
        line[line_len] = '\0';

        /* Strip trailing \r and comments */
        char *hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        size_t n = strlen(line);
        while (n > 0U && (line[n - 1U] == '\r' || line[n - 1U] == ' ' || line[n - 1U] == '\t'))
            line[--n] = '\0';

        const char *s = skip_ws(line);
        if (*s == '\0') {
            p = (*eol == '\n') ? (eol + 1) : eol;
            continue;
        }

        if (strncmp(s, "point", 5) == 0 && (s[5] == ' ' || s[5] == '\t')) {
            if (!saw_point) {
                saw_point = true;
                custom_points = 0U;
            }
            if (custom_points >= FAND_MAX_POINTS)
                goto bad;

            char *end1 = NULL;
            long temp_c = strtol(s + 6, &end1, 10);
            if (!end1 || end1 == s + 6 || (*end1 != ' ' && *end1 != '\t'))
                goto bad;

            char *end2 = NULL;
            long duty = strtol(end1, &end2, 10);
            if (!end2 || end2 == end1 || *skip_ws(end2) != '\0')
                goto bad;

            if (temp_c < 0 || temp_c > 125 || duty < 0 || duty > 100)
                goto bad;

            int32_t temp_mc = (int32_t)(temp_c * 1000L);
            if (custom_points > 0U && temp_mc <= tmp.points[custom_points - 1U].temp_mc)
                goto bad;
            if (custom_points > 0U && (uint32_t)duty < tmp.points[custom_points - 1U].duty_pct)
                goto bad;

            tmp.points[custom_points].temp_mc = temp_mc;
            tmp.points[custom_points].duty_pct = (uint32_t)duty;
            custom_points++;
        } else {
            const char *eq = strchr(s, '=');
            if (!eq)
                goto bad;

            size_t klen = (size_t)(eq - s);
            while (klen > 0U && (s[klen - 1U] == ' ' || s[klen - 1U] == '\t'))
                --klen;
            const char *val = skip_ws(eq + 1);
            uint64_t uval = 0ULL;
            if (!parse_u64_line(val, &uval))
                goto bad;

            if (klen == 8U && strncmp(s, "poll_sec", 8) == 0) {
                if (uval < 1ULL || uval > 60ULL)
                    goto bad;
                tmp.poll_sec = (uint32_t)uval;
            } else if (klen == 12U && strncmp(s, "hysteresis_c", 12) == 0) {
                if (uval > 20ULL)
                    goto bad;
                tmp.hysteresis_mc = (int32_t)(uval * 1000ULL);
            } else if (klen == 12U && strncmp(s, "watchdog_sec", 12) == 0) {
                if (uval != 0ULL && (uval < 5ULL || uval > 300ULL))
                    goto bad;
                tmp.watchdog_sec = (uint32_t)uval;
                tmp.has_watchdog = true;
            } else if (klen == 8U && strncmp(s, "stale_ms", 8) == 0) {
                if (uval < 2000ULL || uval > 120000ULL)
                    goto bad;
                tmp.stale_ms = uval;
            } else if (klen == 6U && strncmp(s, "invert", 6) == 0) {
                if (uval > 1ULL)
                    goto bad;
                tmp.invert = (uval != 0ULL);
                tmp.has_invert = true;
            } else if (klen == 12U && strncmp(s, "min_duty_pct", 12) == 0) {
                if (uval > 100ULL)
                    goto bad;
                tmp.min_duty_pct = (uint32_t)uval;
            } else {
                goto bad;
            }
        }

        p = (*eol == '\n') ? (eol + 1) : eol;
    }

    if (saw_point) {
        if (custom_points == 0U)
            goto bad;
        tmp.num_points = custom_points;
    }

    *cfg = tmp;
    return 0;

bad:
    fand_default_config(cfg);
    return -1;
}

uint32_t fand_step(struct fand_state *st,
                   const struct fand_config *cfg,
                   const struct fand_thermal_sample *sample,
                   uint64_t now_ms)
{
    if (!st || !cfg)
        return FAND_FAILSAFE_DUTY_PCT;

    if (!sample || !sample->ok) {
        st->consec_errors++;
        if (st->consec_errors >= FAND_FAILSAFE_ERRORS) {
            st->failsafe = true;
            st->current_duty_pct = FAND_FAILSAFE_DUTY_PCT;
            return st->current_duty_pct;
        }
        return st->current_duty_pct;
    }

    st->consec_errors = 0U;

    /* Track SampleNs freshness */
    if (!st->has_last_sample_ns || sample->sample_ns != st->last_sample_ns) {
        st->has_last_sample_ns = true;
        st->last_sample_ns = sample->sample_ns;
        st->last_progress_ms = now_ms;
    } else if (now_ms >= st->last_progress_ms &&
               (now_ms - st->last_progress_ms) > cfg->stale_ms) {
        st->failsafe = true;
        st->current_duty_pct = FAND_FAILSAFE_DUTY_PCT;
        return st->current_duty_pct;
    }

    st->failsafe = false;

    /* 3-sample moving average */
    st->ring[st->ring_pos] = sample->temp_mc;
    st->ring_pos = (st->ring_pos + 1U) % FAND_AVG_WINDOW;
    if (st->ring_count < FAND_AVG_WINDOW)
        st->ring_count++;

    int64_t sum = 0;
    for (size_t i = 0U; i < st->ring_count; ++i)
        sum += st->ring[i];
    int32_t avg_mc = (int32_t)(sum / (int64_t)st->ring_count);

    /* Step-up is immediate; step-down requires temp <= threshold - hysteresis */
    int tier = st->active_tier;
    int max_tier = (int)cfg->num_points - 1;

    while (tier < max_tier && avg_mc >= cfg->points[tier + 1].temp_mc)
        tier++;

    while (tier >= 0 && avg_mc <= (cfg->points[tier].temp_mc - cfg->hysteresis_mc))
        tier--;

    st->active_tier = tier;
    st->current_duty_pct = (tier < 0) ? cfg->min_duty_pct : cfg->points[tier].duty_pct;
    return st->current_duty_pct;
}
