#include <time/timekeeping.h>
#include <arch/clocksource.h>
#include <arch/irq.h>
#include <driver/rtc.h>
#include <errno.h>
#include <log/log.h>
#include <subsys/subsys.h>
#include <sync/seqlock.h>

static seqlock_t wall_seqlock;
static bool      wall_ready;
static uint64_t  boot_wall_ns;
static uint64_t  boot_mono_ns;

static bool is_leap_year(uint32_t year)
{
    return (year % 4u == 0u && year % 100u != 0u) || (year % 400u == 0u);
}

static uint8_t days_in_month(uint32_t year, uint8_t month)
{
    static const uint8_t days[12] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    if (month == 2u && is_leap_year(year))
        return 29u;
    return days[month - 1u];
}

static uint32_t resolve_full_year(const datetime_t *dt)
{
    if (dt->century != 0u)
        return (uint32_t)dt->century * 100u + (uint32_t)dt->year;
    return (dt->year >= 70u) ? (1900u + (uint32_t)dt->year)
                             : (2000u + (uint32_t)dt->year);
}

bool timekeeping_datetime_to_epoch(const datetime_t *dt, uint64_t *epoch_sec_out)
{
    if (!dt || !epoch_sec_out)
        return false;

    uint32_t full_year = resolve_full_year(dt);
    if (full_year < 1970u)
        return false;
    if (dt->month < 1u || dt->month > 12u)
        return false;
    if (dt->day < 1u || dt->day > days_in_month(full_year, dt->month))
        return false;
    if (dt->hour > 23u || dt->minute > 59u || dt->second > 59u)
        return false;

    /* Howard Hinnant's civil-to-days algorithm (days since 1970-01-01). */
    int64_t y = (int64_t)full_year;
    int64_t m = (int64_t)dt->month;
    int64_t d = (int64_t)dt->day;
    y -= (m <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    if (days < 0)
        return false;

    *epoch_sec_out = (uint64_t)days * 86400ULL
                   + (uint64_t)dt->hour * 3600ULL
                   + (uint64_t)dt->minute * 60ULL
                   + (uint64_t)dt->second;
    return true;
}

bool timekeeping_epoch_to_datetime(uint64_t epoch_sec, datetime_t *out)
{
    if (!out)
        return false;

    uint64_t days_u = epoch_sec / 86400ULL;
    uint64_t rem = epoch_sec % 86400ULL;

    /* Guard against overflow beyond year 9999 (days ~ 2,932,896). */
    if (days_u > 2932896ULL)
        return false;

    int64_t z = (int64_t)days_u + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);                  /* [0, 146096] */
    uint64_t yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
    uint64_t mp = (5ULL * doy + 2ULL) / 153ULL;                   /* [0, 11] */
    uint64_t d = doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL;        /* [1, 31] */
    uint64_t m = mp + (mp < 10ULL ? 3ULL : (uint64_t)-9);         /* [1, 12] */
    y += (m <= 2ULL) ? 1 : 0;

    if (y < 1970 || y > 9999)
        return false;

    out->century = (uint8_t)((uint64_t)y / 100ULL);
    out->year    = (uint8_t)((uint64_t)y % 100ULL);
    out->month   = (uint8_t)m;
    out->day     = (uint8_t)d;
    out->hour    = (uint8_t)(rem / 3600ULL);
    out->minute  = (uint8_t)((rem % 3600ULL) / 60ULL);
    out->second  = (uint8_t)(rem % 60ULL);
    return true;
}

void timekeeping_init(void)
{
    seqlock_init(&wall_seqlock);

    datetime_t dt;
    uint64_t epoch_sec = 0;

    if (!rtc_read_datetime(&dt) || !timekeeping_datetime_to_epoch(&dt, &epoch_sec)) {
        arch_irq_state_t flags = arch_local_irq_save();
        seqlock_write_lock(&wall_seqlock);
        wall_ready = false;
        seqlock_write_unlock(&wall_seqlock);
        arch_local_irq_restore(flags);
        return;
    }

    arch_irq_state_t flags = arch_local_irq_save();
    seqlock_write_lock(&wall_seqlock);
    boot_mono_ns = arch_clocksource_read_ns();
    boot_wall_ns = epoch_sec * 1000000000ULL;
    wall_ready = true;
    seqlock_write_unlock(&wall_seqlock);
    arch_local_irq_restore(flags);

    uint32_t full_year = resolve_full_year(&dt);
    log_info("[time] RTC wall clock: %04u-%02u-%02u %02u:%02u:%02u UTC\n",
             full_year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
}

int timekeeping_set_real_ns(uint64_t wall_ns)
{
    if (wall_ns > TIMEKEEPING_MAX_WALL_NS)
        return -EINVAL;

    arch_irq_state_t flags = arch_local_irq_save();
    seqlock_write_lock(&wall_seqlock);
    boot_mono_ns = arch_clocksource_read_ns();
    boot_wall_ns = wall_ns;
    wall_ready = true;
    seqlock_write_unlock(&wall_seqlock);
    arch_local_irq_restore(flags);

    datetime_t dt;
    if (timekeeping_epoch_to_datetime(wall_ns / 1000000000ULL, &dt)) {
        if (!rtc_write_datetime(&dt)) {
            log_info("[time] wall clock updated in memory (RTC writeback unavailable)\n");
        }
    }
    return 0;
}

uint64_t timekeeping_real_ns(void)
{
    uint64_t mono = arch_clocksource_read_ns();
    bool ready;
    uint64_t w_ns, m_ns;
    uint64_t seq;
    do {
        seq = seqlock_read_begin(&wall_seqlock);
        ready = wall_ready;
        w_ns = boot_wall_ns;
        m_ns = boot_mono_ns;
    } while (seqlock_read_retry(&wall_seqlock, seq));

    if (!ready)
        return mono;

    uint64_t delta = (mono >= m_ns) ? (mono - m_ns) : 0ULL;
    return w_ns + delta;
}

bool timekeeping_has_rtc(void)
{
    bool ready;
    uint64_t seq;
    do {
        seq = seqlock_read_begin(&wall_seqlock);
        ready = wall_ready;
    } while (seqlock_read_retry(&wall_seqlock, seq));
    return ready;
}

static int _timekeeping_init_wrapper(void)
{
    timekeeping_init();
    return 0;
}

static int _timekeeping_register(void)
{
    static const char *const deps[] = { "clocksource" };
    return register_subsys_deps("timekeeping", _timekeeping_init_wrapper,
                                SUBSYS_PHASE_4, 0, deps, 1);
}
SUBSYS_INITCALL(_timekeeping_register);
