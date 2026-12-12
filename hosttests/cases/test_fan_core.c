/* @os01-test
 * id: test_fan_core
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: fan-core
 * scenarios: [driver.thermal.fan_core]
 */
#include "test_framework.h"
#include <driver/fan.h>
#include <errno.h>
#include <fs/devfs.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time/clockevent.h>
#include <time/timer.h>

/* ── Host test stubs for clocksource, timer, devfs, log ────────── */
uint64_t volatile jiffies = 1000;
static uint64_t s_now_ns = 10000000000ULL;
static int s_rearm_calls = 0;
static int s_add_timer_calls = 0;
static int s_del_timer_calls = 0;
static int s_devfs_reg_calls = 0;
static const char *s_devfs_reg_name = NULL;
static void *s_devfs_reg_priv = NULL;

uint64_t arch_clocksource_read_ns(void)
{
    return s_now_ns;
}

void init_timer(struct timer *timer, void (*func)(void *data), void *data,
                uint64_t expire_jiffies)
{
    memset(timer, 0, sizeof(*timer));
    timer->func = func;
    timer->data = data;
    timer->expire_jiffies = expire_jiffies;
}

void add_timer(struct timer *timer)
{
    timer->active = 1;
    s_add_timer_calls++;
}

void timer_rearm_if_idle(timer_t *timer, uint64_t delay_ticks)
{
    timer->expire_jiffies = jiffies + delay_ticks;
    timer->active = 1;
    s_rearm_calls++;
}

void del_timer(struct timer *timer)
{
    timer->active = 0;
    s_del_timer_calls++;
}

int devfs_register_chrdev(const char *name, void *private_data,
                          const struct devfs_ops *ops)
{
    (void)ops;
    s_devfs_reg_calls++;
    s_devfs_reg_name = name;
    s_devfs_reg_priv = private_data;
    return 0;
}

void *devfs_get_private(struct vfs_node *node)
{
    (void)node;
    return s_devfs_reg_priv;
}

int g_log_level = 6;
void _log_write(int level, const char *fmt, ...)
{
    (void)level;
    (void)fmt;
}

void _log_warn_impl(const char *fmt, ...)
{
    (void)fmt;
}

void _log_info_impl(const char *fmt, ...)
{
    (void)fmt;
}

/* ── Fake hardware backend ─────────────────────────────────────── */
struct fake_fan_hw {
    uint32_t raw;
    bool enabled;
    int set_calls;
    int fail_next_set;
};

static int fake_set_raw(struct fan_device *dev, uint32_t raw)
{
    struct fake_fan_hw *hw = (struct fake_fan_hw *)fan_get_priv(dev);
    hw->set_calls++;
    if (hw->fail_next_set) {
        hw->fail_next_set = 0;
        return -EIO;
    }
    hw->raw = raw;
    hw->enabled = true;
    return 0;
}

static int fake_get_raw(struct fan_device *dev, uint32_t *out_raw, bool *out_enabled)
{
    struct fake_fan_hw *hw = (struct fake_fan_hw *)fan_get_priv(dev);
    *out_raw = hw->raw;
    *out_enabled = hw->enabled;
    return 0;
}

static const struct fan_ops s_fake_ops = {
    .set_raw = fake_set_raw,
    .get_raw = fake_get_raw,
};

static void reset_env(struct fake_fan_hw *hw)
{
    fan_test_reset();
    memset(hw, 0, sizeof(*hw));
    hw->raw = 6; /* Match Q8B UEFI initial raw value */
    hw->enabled = true;
    jiffies = 1000;
    s_now_ns = 10000000000ULL;
    s_rearm_calls = 0;
    s_add_timer_calls = 0;
    s_del_timer_calls = 0;
    s_devfs_reg_calls = 0;
    s_devfs_reg_name = NULL;
    s_devfs_reg_priv = NULL;
}

static struct fan_device *register_default_fan(struct fake_fan_hw *hw)
{
    struct fan_config cfg = {
        .driver_name = "q8b-lpg3",
        .pwm_max = 63,
        .freq_hz = 25000,
        .default_inverted = true,
        .default_watchdog_s = 30,
        .failsafe_duty_pct = 100,
        .ops = &s_fake_ops,
        .priv = hw,
    };
    struct fan_device *dev = NULL;
    assert_eq(fan_register(&cfg, &dev), 0);
    assert_not_null(dev);
    return dev;
}

/* ── Test cases ────────────────────────────────────────────────── */
static void test_duty_raw_conversion(void)
{
    /* Inverted (Q8B Q20): 100% -> raw 0, 0% -> raw 63 */
    assert_eq(fan_duty_to_raw(100, 63, true), 0u);
    assert_eq(fan_duty_to_raw(0, 63, true), 63u);
    assert_eq(fan_duty_to_raw(50, 63, true), 31u);
    assert_eq(fan_raw_to_duty(0, 63, true), 100u);
    assert_eq(fan_raw_to_duty(63, 63, true), 0u);
    assert_eq(fan_raw_to_duty(6, 63, true), 90u);

    /* Non-inverted: 100% -> raw 63, 0% -> raw 0 */
    assert_eq(fan_duty_to_raw(100, 63, false), 63u);
    assert_eq(fan_duty_to_raw(0, 63, false), 0u);
    assert_eq(fan_raw_to_duty(63, 63, false), 100u);
    assert_eq(fan_raw_to_duty(0, 63, false), 0u);
}

static void test_register_preserves_uefi_state_and_devfs_read(void)
{
    struct fake_fan_hw hw;
    reset_env(&hw);

    /* Empty registry publish is a safe no-op */
    fan_devfs_register_all();
    assert_eq(s_devfs_reg_calls, 0);

    struct fan_device *dev = register_default_fan(&hw);
    assert_eq(hw.set_calls, 0); /* No hardware write on takeover */
    assert_eq(hw.raw, 6u);

    fan_devfs_register_all();
    assert_eq(s_devfs_reg_calls, 1);
    assert_str_eq(s_devfs_reg_name, "fan0");
    assert_eq(s_devfs_reg_priv, dev);

    char buf[256];
    memset(buf, 0, sizeof(buf));
    int n = fan_test_devfs_read(dev, 0, sizeof(buf) - 1, buf);
    assert_true(n > 0);
    assert_not_null(strstr(buf, "Version:\t1\n"));
    assert_not_null(strstr(buf, "Driver:\tq8b-lpg3\n"));
    assert_not_null(strstr(buf, "DutyPct:\t90\n"));
    assert_not_null(strstr(buf, "PwmRaw:\t6\n"));
    assert_not_null(strstr(buf, "Inverted:\t1\n"));
    assert_not_null(strstr(buf, "FreqHz:\t25000\n"));
    assert_not_null(strstr(buf, "WatchdogSec:\t30\n"));
    assert_not_null(strstr(buf, "WatchdogTripped:\t0\n"));

    /* Offset sliced read */
    char slice[16];
    memset(slice, 0, sizeof(slice));
    int sn = fan_test_devfs_read(dev, 11, 6, slice);
    assert_eq(sn, 6);
    assert_eq(memcmp(slice, buf + 11, 6), 0);
    assert_eq(fan_test_devfs_read(dev, (uint64_t)n, 16, slice), 0);
}

static void test_write_protocol_and_validation(void)
{
    struct fake_fan_hw hw;
    reset_env(&hw);
    struct fan_device *dev = register_default_fan(&hw);

    /* Shorthand duty write */
    assert_eq(fan_test_devfs_write(dev, "50\n", 3), 3);
    assert_eq(hw.raw, 31u);
    assert_eq(s_rearm_calls, 1); /* Armed on first feed */

    /* Explicit duty write */
    assert_eq(fan_test_devfs_write(dev, "duty 100\n", 9), 9);
    assert_eq(hw.raw, 0u);

    /* Invert toggle recomputes raw for current 100% duty */
    assert_eq(fan_test_devfs_write(dev, "invert 0\n", 9), 9);
    assert_eq(hw.raw, 63u);

    /* Raw direct write */
    assert_eq(fan_test_devfs_write(dev, "raw 0\n", 6), 6);
    assert_eq(hw.raw, 0u);

    /* Invalid inputs */
    assert_eq(fan_test_devfs_write(dev, "duty 101\n", 9), -EINVAL);
    assert_eq(fan_test_devfs_write(dev, "raw 64\n", 7), -EINVAL);
    assert_eq(fan_test_devfs_write(dev, "invert 2\n", 9), -EINVAL);
    assert_eq(fan_test_devfs_write(dev, "watchdog 3\n", 11), -EINVAL);
    assert_eq(fan_test_devfs_write(dev, "watchdog 301\n", 13), -EINVAL);
    assert_eq(fan_test_devfs_write(dev, "bogus 1\n", 8), -EINVAL);
    assert_eq(fan_test_devfs_write(dev, "", 0), -EINVAL);

    char too_long[70];
    memset(too_long, '5', sizeof(too_long));
    assert_eq(fan_test_devfs_write(dev, too_long, sizeof(too_long)), -EINVAL);

    /* Hardware write failure propagates errno without corrupting state */
    hw.fail_next_set = 1;
    assert_eq(fan_test_devfs_write(dev, "duty 80\n", 8), -EIO);
}

static void test_watchdog_lifecycle_and_shutdown(void)
{
    struct fake_fan_hw hw;
    reset_env(&hw);
    struct fan_device *dev = register_default_fan(&hw);

    /* Before first feed, watchdog callback does nothing and does not rearm */
    s_now_ns += 60000000000ULL;
    fan_test_run_watchdog(dev);
    assert_eq(hw.set_calls, 0);
    assert_eq(s_add_timer_calls, 0);

    /* First duty write arms watchdog */
    assert_eq(fan_test_devfs_write(dev, "duty 40\n", 8), 8);
    assert_eq(hw.raw, fan_duty_to_raw(40, 63, true));
    assert_eq(s_rearm_calls, 1);

    /* Within 30s timeout: re-arms via add_timer(), does not trip */
    s_now_ns += 29000000000ULL;
    fan_test_run_watchdog(dev);
    assert_eq(s_add_timer_calls, 1);
    assert_eq(hw.raw, fan_duty_to_raw(40, 63, true));

    /* Past 30s timeout: trips to 100% failsafe (raw 0 inverted) */
    s_now_ns += 2000000000ULL;
    fan_test_run_watchdog(dev);
    assert_eq(hw.raw, 0u);
    assert_eq(s_add_timer_calls, 2);

    char buf[256];
    memset(buf, 0, sizeof(buf));
    assert_true(fan_test_devfs_read(dev, 0, sizeof(buf) - 1, buf) > 0);
    assert_not_null(strstr(buf, "WatchdogTripped:\t1\n"));
    assert_not_null(strstr(buf, "DutyPct:\t100\n"));

    /* New duty write clears tripped flag */
    assert_eq(fan_test_devfs_write(dev, "duty 50\n", 8), 8);
    memset(buf, 0, sizeof(buf));
    assert_true(fan_test_devfs_read(dev, 0, sizeof(buf) - 1, buf) > 0);
    assert_not_null(strstr(buf, "WatchdogTripped:\t0\n"));

    /* Shutdown sets failsafe 100%, retires device, deletes timer */
    fan_shutdown(dev);
    assert_eq(hw.raw, 0u);
    assert_eq(s_del_timer_calls, 1);
    assert_eq(fan_test_devfs_write(dev, "duty 25\n", 8), -ENODEV);

    /* Concurrent/late watchdog callback after shutdown does not write or rearm */
    int prev_sets = hw.set_calls;
    int prev_adds = s_add_timer_calls;
    s_now_ns += 60000000000ULL;
    fan_test_run_watchdog(dev);
    assert_eq(hw.set_calls, prev_sets);
    assert_eq(s_add_timer_calls, prev_adds);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_duty_raw_conversion),
    TEST_ENTRY(test_register_preserves_uefi_state_and_devfs_read),
    TEST_ENTRY(test_write_protocol_and_validation),
    TEST_ENTRY(test_watchdog_lifecycle_and_shutdown),
TEST_LIST_END

TEST_MAIN()
