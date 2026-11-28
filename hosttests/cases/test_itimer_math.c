/* @os01-test
 * id: test_itimer_math
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-math
 */
#include "test_framework.h"
#include <stdint.h>
#include <time/itimer.h>

static void test_ns_to_ticks_ceil(void)
{
    assert_eq(0ULL, itimer_ns_to_ticks_ceil(0ULL));
    assert_eq(1ULL, itimer_ns_to_ticks_ceil(1ULL));
    assert_eq(1ULL, itimer_ns_to_ticks_ceil(9999999ULL));
    assert_eq(1ULL, itimer_ns_to_ticks_ceil(10000000ULL));
    assert_eq(2ULL, itimer_ns_to_ticks_ceil(10000001ULL));

    uint64_t half_max = UINT64_MAX / 2ULL;
    uint64_t expected = (half_max / ITIMER_TICK_PERIOD_NS) +
                        ((half_max % ITIMER_TICK_PERIOD_NS) ? 1ULL : 0ULL);
    assert_true(itimer_ns_to_ticks_ceil(half_max) == expected);
}

static void test_alarm_round_sec(void)
{
    assert_eq(0ULL, itimer_alarm_round_sec(0ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(999999999ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1000000000ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1400000000ULL));
    assert_eq(1ULL, itimer_alarm_round_sec(1499999999ULL));
    assert_eq(2ULL, itimer_alarm_round_sec(1500000000ULL));
    assert_eq(2ULL, itimer_alarm_round_sec(2000000000ULL));
}

static void test_timeval_valid_and_to_ns(void)
{
    struct timeval tv_zero = { 0, 0 };
    struct timeval tv_max_usec = { 0, 999999ULL };
    struct timeval tv_bad_usec = { 0, 1000000ULL };
    struct timeval tv_neg_usec = { 0, UINT64_MAX };
    struct timeval tv_neg_sec = { UINT64_MAX, 0 };
    struct timeval tv_over_int64 = { (uint64_t)INT64_MAX + 1ULL, 0 };

    assert_true(itimer_timeval_valid(&tv_zero));
    assert_true(itimer_timeval_valid(&tv_max_usec));
    assert_false(itimer_timeval_valid(&tv_bad_usec));
    assert_false(itimer_timeval_valid(&tv_neg_usec));
    assert_false(itimer_timeval_valid(&tv_neg_sec));
    assert_false(itimer_timeval_valid(&tv_over_int64));

    uint64_t out = 12345ULL;
    struct timeval tv_1us = { 0, 1 };
    assert_true(itimer_timeval_to_ns(&tv_1us, &out));
    assert_eq(1000ULL, out);

    struct timeval tv_1s = { 1, 0 };
    assert_true(itimer_timeval_to_ns(&tv_1s, &out));
    assert_eq(1000000000ULL, out);

    struct timeval tv_overflow = { UINT64_MAX / 1000000000ULL + 1ULL, 0 };
    assert_false(itimer_timeval_to_ns(&tv_overflow, &out));

    struct timeval tv_over_half = { (UINT64_MAX / 2ULL) / 1000000000ULL + 1ULL, 0 };
    assert_false(itimer_timeval_to_ns(&tv_over_half, &out));

    assert_false(itimer_timeval_to_ns(&tv_neg_usec, &out));
}

static void test_delay_representable(void)
{
    assert_true(itimer_delay_representable(100ULL, UINT64_MAX / 2ULL));
    assert_false(itimer_delay_representable(UINT64_MAX - 10ULL, 100ULL));
    assert_false(itimer_delay_representable(0ULL, UINT64_MAX / 2ULL + 1ULL));
}

static void test_next_anchor(void)
{
    const uint64_t ns = 1000000000ULL;
    assert_eq(1700000000ULL,
              itimer_next_anchor(1500000000ULL, 1500000000ULL, 200000000ULL));
    assert_eq(3300000000ULL,
              itimer_next_anchor(3100000000ULL, 1500000000ULL, 200000000ULL));
    assert_eq(1500000000ULL,
              itimer_next_anchor(1400000000ULL, 1500000000ULL, 200000000ULL));
    assert_eq(0ULL, itimer_next_anchor(1 * ns, 1 * ns, 0ULL));
    assert_eq(0ULL, itimer_next_anchor(UINT64_MAX - 5ULL, UINT64_MAX - 10ULL, 100ULL));
}

static void test_remaining(void)
{
    assert_eq(0ULL, itimer_remaining_ns(false, 1000ULL, 5000ULL));
    assert_eq(0ULL, itimer_remaining_us(false, 1000ULL, 5000ULL));

    assert_eq(1000ULL, itimer_remaining_ns(true, 5000ULL, 5000ULL));
    assert_eq(1ULL, itimer_remaining_us(true, 5000ULL, 5000ULL));
    assert_eq(1ULL, itimer_remaining_us(true, 6000ULL, 5000ULL));

    assert_eq(1500000ULL, itimer_remaining_us(true, 1000000000ULL, 2500000000ULL));
    assert_eq(1500001ULL, itimer_remaining_us(true, 1000000000ULL, 2500000001ULL));
}

int main(void)
{
    TEST_SUITE("itimer_math");
    test_ns_to_ticks_ceil();
    test_alarm_round_sec();
    test_timeval_valid_and_to_ns();
    test_delay_representable();
    test_next_anchor();
    test_remaining();
    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
