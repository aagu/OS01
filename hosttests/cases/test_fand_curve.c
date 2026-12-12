/* @os01-test
 * id: test_fand_curve
 * layer: host
 * subsystem: user
 * timing: strict
 * tier: pr
 * link: fand-curve
 * scenarios: [user.fand.curve]
 */
#include "test_framework.h"
#include "fand_curve.h"
#include <string.h>

static void test_parse_thermal_ok_and_errors(void)
{
    const char *ok_snap =
        "Version:\t1\n"
        "State:\tok\n"
        "Reason:\tok\n"
        "Source:\tqcom-tsens0\n"
        "SampleNs:\t123456789000\n"
        "TempMilliC:\t54200\n"
        "CpuId:\t0\n";

    struct fand_thermal_sample s;
    assert_eq(0, fand_parse_thermal(ok_snap, &s));
    assert_true(s.ok);
    assert_eq(54200, s.temp_mc);
    assert_eq(123456789000LL, (long)s.sample_ns);

    /* State != ok rejected */
    const char *stale_snap =
        "Version:\t1\n"
        "State:\tstale\n"
        "SampleNs:\t123456789000\n";
    assert_eq(-1, fand_parse_thermal(stale_snap, &s));
    assert_false(s.ok);

    /* Unsupported version rejected */
    const char *bad_ver =
        "Version:\t2\n"
        "State:\tok\n"
        "SampleNs:\t1000\n"
        "TempMilliC:\t40000\n";
    assert_eq(-1, fand_parse_thermal(bad_ver, &s));
}

static void test_parse_config_custom_and_fallback(void)
{
    const char *custom =
        "# Custom Dragon Q8B curve\n"
        "poll_sec = 3\n"
        "hysteresis_c = 4\n"
        "watchdog_sec = 45\n"
        "invert = 0\n"
        "min_duty_pct = 20\n"
        "point 40 35\n"
        "point 60 75\n"
        "point 80 100\n";

    struct fand_config cfg;
    assert_eq(0, fand_parse_config(custom, &cfg));
    assert_eq(3U, cfg.poll_sec);
    assert_eq(4000, cfg.hysteresis_mc);
    assert_eq(45U, cfg.watchdog_sec);
    assert_true(cfg.has_watchdog);
    assert_true(cfg.has_invert);
    assert_false(cfg.invert);
    assert_eq(20U, cfg.min_duty_pct);
    assert_eq(3U, cfg.num_points);
    assert_eq(40000, cfg.points[0].temp_mc);
    assert_eq(35U,   cfg.points[0].duty_pct);
    assert_eq(80000, cfg.points[2].temp_mc);
    assert_eq(100U,  cfg.points[2].duty_pct);

    /* Non-monotonic curve falls back to defaults */
    const char *bad_curve =
        "point 60 50\n"
        "point 50 70\n";
    assert_eq(-1, fand_parse_config(bad_curve, &cfg));
    assert_eq(4U, cfg.num_points);
    assert_eq(25U, cfg.min_duty_pct);
    assert_eq(45000, cfg.points[0].temp_mc);
}

static void test_hysteresis_and_moving_average(void)
{
    struct fand_config cfg;
    struct fand_state st;
    fand_default_config(&cfg);
    fand_state_init(&st, &cfg);

    uint64_t t_ms = 1000ULL;
    uint64_t sns = 1000000000ULL;

    /* 3 samples at 40C -> below 45C -> 25% */
    for (int i = 0; i < 3; ++i) {
        struct fand_thermal_sample s = { true, 40000, sns += 1000000000ULL };
        assert_eq(25U, fand_step(&st, &cfg, &s, t_ms += 2000ULL));
    }

    /* Push 3 samples at 55C -> immediate step-up to 60% once avg >= 55C */
    struct fand_thermal_sample s1 = { true, 55000, sns += 1000000000ULL };
    struct fand_thermal_sample s2 = { true, 55000, sns += 1000000000ULL };
    struct fand_thermal_sample s3 = { true, 55000, sns += 1000000000ULL };
    (void)fand_step(&st, &cfg, &s1, t_ms += 2000ULL);
    (void)fand_step(&st, &cfg, &s2, t_ms += 2000ULL);
    assert_eq(60U, fand_step(&st, &cfg, &s3, t_ms += 2000ULL));

    /* Drop to 53C (within 3C hysteresis band of 55C): stays at 60% */
    for (int i = 0; i < 3; ++i) {
        struct fand_thermal_sample s = { true, 53000, sns += 1000000000ULL };
        assert_eq(60U, fand_step(&st, &cfg, &s, t_ms += 2000ULL));
    }

    /* Drop to 51C (<= 55C - 3C = 52C): steps down cleanly to 40% */
    uint32_t d = 0U;
    for (int i = 0; i < 3; ++i) {
        struct fand_thermal_sample s = { true, 51000, sns += 1000000000ULL };
        d = fand_step(&st, &cfg, &s, t_ms += 2000ULL);
    }
    assert_eq(40U, d);
}

static void test_failsafe_on_errors_and_stale_sample_ns(void)
{
    struct fand_config cfg;
    struct fand_state st;
    fand_default_config(&cfg);
    fand_state_init(&st, &cfg);

    /* Establish normal 40% state */
    struct fand_thermal_sample ok = { true, 48000, 5000000000ULL };
    assert_eq(40U, fand_step(&st, &cfg, &ok, 10000ULL));

    /* 2 consecutive errors keep previous 40%, 3rd trips 100% failsafe */
    struct fand_thermal_sample bad = { false, 0, 0 };
    assert_eq(40U, fand_step(&st, &cfg, &bad, 12000ULL));
    assert_eq(40U, fand_step(&st, &cfg, &bad, 14000ULL));
    assert_eq(100U, fand_step(&st, &cfg, &bad, 16000ULL));
    assert_true(st.failsafe);

    /* Recovery with fresh SampleNs restores normal curve */
    struct fand_thermal_sample fresh = { true, 48000, 9000000000ULL };
    assert_eq(40U, fand_step(&st, &cfg, &fresh, 18000ULL));
    assert_false(st.failsafe);

    /* Same SampleNs frozen > 15s (15000 ms) trips 100% failsafe */
    assert_eq(40U, fand_step(&st, &cfg, &fresh, 32000ULL));
    assert_eq(100U, fand_step(&st, &cfg, &fresh, 34000ULL));
    assert_true(st.failsafe);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_parse_thermal_ok_and_errors),
    TEST_ENTRY(test_parse_config_custom_and_fallback),
    TEST_ENTRY(test_hysteresis_and_moving_average),
    TEST_ENTRY(test_failsafe_on_errors_and_stale_sample_ns),
TEST_LIST_END

TEST_MAIN()
