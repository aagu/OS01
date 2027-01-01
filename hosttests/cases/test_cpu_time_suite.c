/* @os01-test
 * id: test_cpu_time_suite
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: cpu-time-suite
 * scenarios: [arch.cpu_features.unit, sched.timekeeping.wall_clock]
 */
/* ── Aggregated from test_cpu_features.c ── */
/* hosttests/cases/test_cpu_features.c — Unit tests for the unified
 * arch_cpu_features() facade and x86_64 / aarch64 register decoders.
 */

#include "test_framework.h"
#include <stdint.h>

#include <arch/cpu_features.h>
#include <arch/x86_64/cpu_features.h>
#include <arch/aarch64/cpu_features.h>
#include <arch/x86_64/regs.h>

#define A64_PFR0_EL2(v) (((uint64_t)(v) & 0xFULL) << 8)
#define A64_PFR0_FP(v)  (((uint64_t)(v) & 0xFULL) << 16)

TEST_FUNC(test_feature_bit_layout)
{
    uint64_t all = ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY;
    assert_true(ARCH_CPU_FEAT_FPU != 0ULL);
    assert_true(ARCH_CPU_FEAT_VIRT != 0ULL);
    assert_true(ARCH_CPU_FEAT_CACHE_COHERENCY != 0ULL);
    assert_eq(0ULL, ARCH_CPU_FEAT_FPU & ARCH_CPU_FEAT_VIRT);
    assert_eq(0ULL, ARCH_CPU_FEAT_FPU & ARCH_CPU_FEAT_CACHE_COHERENCY);
    assert_eq(0ULL, ARCH_CPU_FEAT_VIRT & ARCH_CPU_FEAT_CACHE_COHERENCY);
    assert_eq(0x7ULL, all);
}

TEST_FUNC(test_x86_cpuid_decode)
{
    uint64_t f;

    f = x86_cpu_features_from_cpuid(0U, 0U, 0U, 0U);
    assert_eq(ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    f = x86_cpu_features_from_cpuid(0U, CPUID_FEAT_EDX_FPU, 0U, 0U);
    assert_eq(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    /* Intel VMX */
    f = x86_cpu_features_from_cpuid(CPUID_FEAT_ECX_VMX, CPUID_FEAT_EDX_FPU, 0U, 0U);
    assert_eq(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    /* AMD SVM with valid extended leaf */
    f = x86_cpu_features_from_cpuid(0U, CPUID_FEAT_EDX_FPU,
                                    0x80000001U, CPUID_EXT_FEAT_ECX_SVM);
    assert_eq(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    /* AMD SVM bit ignored when ext_max_leaf < 0x80000001 */
    f = x86_cpu_features_from_cpuid(0U, CPUID_FEAT_EDX_FPU,
                                    0x80000000U, CPUID_EXT_FEAT_ECX_SVM);
    assert_eq(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_CACHE_COHERENCY, f);
}

TEST_FUNC(test_aarch64_id_reg_decode)
{
    uint64_t f;

    /* FP=0xF (none), EL2=0 (none) */
    f = aarch64_cpu_features_from_id_regs(A64_PFR0_FP(0xF) | A64_PFR0_EL2(0));
    assert_eq(ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    /* FP=0 (present), EL2=0 */
    f = aarch64_cpu_features_from_id_regs(A64_PFR0_FP(0) | A64_PFR0_EL2(0));
    assert_eq(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    /* FP=1 (FP16), EL2=1 (AArch64 EL2) */
    f = aarch64_cpu_features_from_id_regs(A64_PFR0_FP(1) | A64_PFR0_EL2(1));
    assert_eq(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY, f);

    /* FP=0xF (none), EL2=2 (AArch64+AArch32 EL2) */
    f = aarch64_cpu_features_from_id_regs(A64_PFR0_FP(0xF) | A64_PFR0_EL2(2));
    assert_eq(ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY, f);
}

TEST_FUNC(test_arch_cpu_features_live)
{
    uint64_t f1 = arch_cpu_features();
    uint64_t f2 = arch_cpu_features();

    assert_eq(f1, f2);
    assert_true(arch_cpu_has_fpu());
    assert_true(arch_cpu_has_cache_coherency());
    assert_eq(0ULL, f1 & ~(ARCH_CPU_FEAT_FPU | ARCH_CPU_FEAT_VIRT | ARCH_CPU_FEAT_CACHE_COHERENCY));
}

/* ── Aggregated from test_timekeeping.c ── */
/*
 * test_timekeeping.c — host unit tests for kernel/time/timekeeping.c.
 *
 * Verifies:
 *   1. timekeeping_datetime_to_epoch() against known UTC timestamps
 *      (epoch 0, leap years, century=0 19xx/20xx inference, invalid inputs).
 *   2. timekeeping_init() + timekeeping_real_ns() advancing with the
 *      monotonic clocksource when an RTC is present.
 *   3. Fallback to monotonic uptime when rtc_read_datetime() returns false.
 */
#include <test_framework.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <errno.h>
#include <time/timekeeping.h>
#include <subsys/subsys.h>
#include <sync/seqlock.h>

/* ── Host mocks for kernel/time/timekeeping.c dependencies ── */
static bool       mock_rtc_ok;
static datetime_t mock_rtc_dt;
static uint64_t   mock_mono_ns;
static bool       mock_rtc_write_ok = true;
static unsigned   mock_rtc_write_calls;
static datetime_t mock_rtc_written_dt;

void seqlock_init(seqlock_t *lock) { if (lock) lock->sequence = 0; }
uint64_t seqlock_read_begin(const seqlock_t *lock) { return lock ? lock->sequence : 0; }
int seqlock_read_retry(const seqlock_t *lock, uint64_t start) { return lock && lock->sequence != start; }
void seqlock_write_lock(seqlock_t *lock) { if (lock) lock->sequence++; }
void seqlock_write_unlock(seqlock_t *lock) { if (lock) lock->sequence++; }

bool rtc_write_datetime(const datetime_t *dt)
{
    mock_rtc_write_calls++;
    if (!dt || !mock_rtc_write_ok)
        return false;
    mock_rtc_written_dt = *dt;
    return true;
}

bool rtc_read_datetime(datetime_t *dt)
{
    if (!mock_rtc_ok || !dt)
        return false;
    *dt = mock_rtc_dt;
    return true;
}

uint64_t arch_clocksource_read_ns(void)
{
    return mock_mono_ns;
}

int register_subsys_deps(const char *name, int (*init)(void),
                         int phase, uint32_t flags,
                         const char *const *requires, unsigned require_count)
{
    (void)name; (void)init; (void)phase; (void)flags;
    (void)requires; (void)require_count;
    return 0;
}

int g_log_level = 0;

void _log_info_impl(const char *fmt, ...)
{
    (void)fmt;
}

/* ── Suites ── */
static void suite_datetime_to_epoch(void)
{
    TEST_SUITE("timekeeping_datetime_to_epoch");
    uint64_t sec = 0;

    /* 1970-01-01 00:00:00 -> 0 */
    datetime_t dt_epoch = { .century = 19, .year = 70, .month = 1, .day = 1,
                            .hour = 0, .minute = 0, .second = 0 };
    assert_true(timekeeping_datetime_to_epoch(&dt_epoch, &sec));
    assert_eq(0ULL, sec);

    /* 2023-11-14 22:13:20 -> 1700000000 */
    datetime_t dt_2023 = { .century = 20, .year = 23, .month = 11, .day = 14,
                           .hour = 22, .minute = 13, .second = 20 };
    assert_true(timekeeping_datetime_to_epoch(&dt_2023, &sec));
    assert_eq(1700000000ULL, sec);

    /* century=0 inference: year=26 -> 2026-11-24 14:45:58 -> 1795531558 */
    datetime_t dt_2026 = { .century = 0, .year = 26, .month = 11, .day = 24,
                           .hour = 14, .minute = 45, .second = 58 };
    assert_true(timekeeping_datetime_to_epoch(&dt_2026, &sec));
    assert_eq(1795531558ULL, sec);

    /* 2000-02-29 12:00:00 (leap year) -> 951825600 */
    datetime_t dt_leap = { .century = 20, .year = 0, .month = 2, .day = 29,
                           .hour = 12, .minute = 0, .second = 0 };
    assert_true(timekeeping_datetime_to_epoch(&dt_leap, &sec));
    assert_eq(951825600ULL, sec);

    /* 2100-02-29 (not a leap year) -> rejected */
    datetime_t dt_nonleap = { .century = 21, .year = 0, .month = 2, .day = 29,
                              .hour = 0, .minute = 0, .second = 0 };
    assert_true(!timekeeping_datetime_to_epoch(&dt_nonleap, &sec));

    /* Out-of-range fields -> rejected */
    datetime_t dt_bad_mon = { .century = 20, .year = 26, .month = 13, .day = 1 };
    assert_true(!timekeeping_datetime_to_epoch(&dt_bad_mon, &sec));

    datetime_t dt_bad_hr = { .century = 20, .year = 26, .month = 1, .day = 1,
                             .hour = 24 };
    assert_true(!timekeeping_datetime_to_epoch(&dt_bad_hr, &sec));

    datetime_t dt_pre_epoch = { .century = 19, .year = 69, .month = 12, .day = 31,
                                .hour = 23, .minute = 59, .second = 59 };
    assert_true(!timekeeping_datetime_to_epoch(&dt_pre_epoch, &sec));
}

static void suite_wall_clock_tracking(void)
{
    TEST_SUITE("timekeeping_init and timekeeping_real_ns");

    /* 1. No RTC -> falls back to monotonic clocksource */
    mock_rtc_ok = false;
    mock_mono_ns = 123456789ULL;
    timekeeping_init();
    assert_true(!timekeeping_has_rtc());
    assert_eq(123456789ULL, timekeeping_real_ns());

    /* 2. RTC present -> anchored at boot_mono_ns and advances with mono */
    mock_rtc_ok = true;
    mock_rtc_dt = (datetime_t){
        .century = 20, .year = 23, .month = 11, .day = 14,
        .hour = 22, .minute = 13, .second = 20
    };
    mock_mono_ns = 500000000ULL;
    timekeeping_init();
    assert_true(timekeeping_has_rtc());
    assert_eq(1700000000ULL * 1000000000ULL, timekeeping_real_ns());

    /* Advance monotonic clock by 2.5 seconds */
    mock_mono_ns = 3000000000ULL;
    assert_eq(1700000002ULL * 1000000000ULL + 500000000ULL,
              timekeeping_real_ns());
}


static void suite_epoch_to_datetime_roundtrip(void)
{
    TEST_SUITE("timekeeping_epoch_to_datetime round-trip");

    static const struct {
        uint64_t epoch;
        uint8_t  century, year, month, day, hour, minute, second;
    } cases[] = {
        { 0ULL,          19, 70,  1,  1,  0,  0,  0 }, /* Unix epoch */
        { 951825600ULL,  20,  0,  2, 29, 12,  0,  0 }, /* 2000-02-29 leap day */
        { 1700000000ULL, 20, 23, 11, 14, 22, 13, 20 }, /* 2023-11-14 */
        { 1795531558ULL, 20, 26, 11, 24, 14, 45, 58 }, /* 2026-11-24 */
        { 4107542399ULL, 21,  0,  2, 28, 23, 59, 59 }, /* 2100-02-28 23:59:59 */
        { 4107542400ULL, 21,  0,  3,  1,  0,  0,  0 }, /* 2100-03-01 (non-leap) */
        { 253402300799ULL, 99, 99, 12, 31, 23, 59, 59 }, /* 9999-12-31 23:59:59 */
    };

    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        datetime_t dt;
        uint64_t back = 0;
        assert_true(timekeeping_epoch_to_datetime(cases[i].epoch, &dt));
        assert_eq(cases[i].century, dt.century);
        assert_eq(cases[i].year,    dt.year);
        assert_eq(cases[i].month,   dt.month);
        assert_eq(cases[i].day,     dt.day);
        assert_eq(cases[i].hour,    dt.hour);
        assert_eq(cases[i].minute,  dt.minute);
        assert_eq(cases[i].second,  dt.second);
        assert_true(timekeeping_datetime_to_epoch(&dt, &back));
        assert_eq(cases[i].epoch, back);
    }

    /* Overflow past 9999-12-31 23:59:59 and NULL pointer rejected */
    datetime_t dt;
    assert_true(!timekeeping_epoch_to_datetime(253402300800ULL, &dt));
    assert_true(!timekeeping_epoch_to_datetime(0ULL, NULL));
}

HOST_CASE(cpu_time_suite, test_feature_bit_layout, NULL, test_feature_bit_layout, NULL)
HOST_CASE(cpu_time_suite, test_x86_cpuid_decode, NULL, test_x86_cpuid_decode, NULL)
HOST_CASE(cpu_time_suite, test_aarch64_id_reg_decode, NULL, test_aarch64_id_reg_decode, NULL)
HOST_CASE(cpu_time_suite, test_arch_cpu_features_live, NULL, test_arch_cpu_features_live, NULL)
HOST_CASE(cpu_time_suite, suite_datetime_to_epoch, NULL, suite_datetime_to_epoch, NULL)
HOST_CASE(cpu_time_suite, suite_epoch_to_datetime_roundtrip, NULL, suite_epoch_to_datetime_roundtrip, NULL)
static void suite_set_real_ns(void)
{
    TEST_SUITE("timekeeping_set_real_ns");

    /* Start with no RTC */
    mock_rtc_ok = false;
    mock_mono_ns = 1000000000ULL;
    timekeeping_init();
    assert_true(!timekeeping_has_rtc());

    /* Overflow rejected without modifying state */
    mock_rtc_write_calls = 0;
    assert_eq(-EINVAL, timekeeping_set_real_ns(TIMEKEEPING_MAX_WALL_NS + 1ULL));
    assert_true(!timekeeping_has_rtc());
    assert_eq(0U, mock_rtc_write_calls);

    /* Valid wall-clock update anchors wall time + triggers RTC writeback */
    mock_rtc_write_ok = true;
    uint64_t target_sec = 1798741800ULL; /* 2026-12-31 18:30:00 UTC */
    uint64_t target_ns = target_sec * 1000000000ULL + 123456789ULL;
    mock_mono_ns = 5000000000ULL;
    assert_eq(0, timekeeping_set_real_ns(target_ns));
    assert_true(timekeeping_has_rtc());
    assert_eq(target_ns, timekeeping_real_ns());
    assert_eq(1U, mock_rtc_write_calls);
    assert_eq(20U, mock_rtc_written_dt.century);
    assert_eq(26U, mock_rtc_written_dt.year);
    assert_eq(12U, mock_rtc_written_dt.month);
    assert_eq(31U, mock_rtc_written_dt.day);
    assert_eq(18U, mock_rtc_written_dt.hour);
    assert_eq(30U, mock_rtc_written_dt.minute);
    assert_eq(0U,  mock_rtc_written_dt.second);

    /* Subsequent monotonic advance adds cleanly to new wall anchor */
    mock_mono_ns = 7500000000ULL;
    assert_eq(target_ns + 2500000000ULL, timekeeping_real_ns());

    /* Best-effort RTC failure still succeeds in memory */
    mock_rtc_write_ok = false;
    assert_eq(0, timekeeping_set_real_ns(target_ns + 60000000000ULL));
    assert_eq(target_ns + 60000000000ULL, timekeeping_real_ns());
    mock_rtc_write_ok = true;
}

HOST_CASE(cpu_time_suite, suite_wall_clock_tracking, NULL, suite_wall_clock_tracking, NULL)
HOST_CASE(cpu_time_suite, suite_set_real_ns, NULL, suite_set_real_ns, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
