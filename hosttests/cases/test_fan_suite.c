/* @os01-test
 * id: test_fan_suite
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: fan-suite
 * scenarios: [driver.thermal.fan_core, driver.aarch64.q8b_fan, user.fand.curve]
 */
/* ── Aggregated from test_fan_core.c ── */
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

/* ── Aggregated from test_q8b_fan.c ── */
#include <arch/aarch64/q8b_fan.h>
#include <arch/aarch64/q8b_spmi.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Log stubs for kernel driver production code under hosttest ──── */
/* g_log_level shared from test_fan_core section */

/* ── Fake SPMI PMIC Arbiter v5 register file ─────────────────────── */
struct fake_spmi {
    uint32_t version;
    uint32_t features;
    uint32_t apid_map[PMIC_ARB_MAX_APIDS_V5];
    uint32_t owner_tbl[PMIC_ARB_MAX_APIDS_V5];

    uint8_t  lpg_regs[0x60];
    uint8_t  gpio8_regs[0x60];

    uint16_t lpg_apid;
    uint16_t gpio8_apid;

    uint32_t next_status;
    bool     force_timeout;
    uint64_t now_ns;

    uint32_t last_wdata0;
    uint32_t last_wdata1;
    uint32_t last_cmd;
    int      write_count;
    uint8_t  write_offs[16];
    uint8_t  write_lens[16];
};

static uint64_t fake_now_ns(void *ctx)
{
    struct fake_spmi *s = (struct fake_spmi *)ctx;
    s->now_ns += 50000ULL; /* +50 us per poll */
    return s->now_ns;
}

static uint32_t fake_read32(void *ctx, uint64_t pa)
{
    struct fake_spmi *s = (struct fake_spmi *)ctx;

    if (pa == Q8B_SPMI_CORE_BASE + PMIC_ARB_VERSION_OFF)
        return s->version;
    if (pa == Q8B_SPMI_CORE_BASE + PMIC_ARB_FEATURES_OFF)
        return s->features;

    if (pa >= Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE &&
        pa < Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE + PMIC_ARB_MAX_APIDS_V5 * 4ULL) {
        uint32_t idx = (uint32_t)((pa - (Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE)) / 4ULL);
        return s->apid_map[idx];
    }

    if (pa >= Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE &&
        pa < Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE + PMIC_ARB_MAX_APIDS_V5 * 4ULL) {
        uint32_t idx = (uint32_t)((pa - (Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE)) / 4ULL);
        return s->owner_tbl[idx];
    }

    /* Observer channel read */
    if (pa >= Q8B_SPMI_OBSRVR_BASE && pa < Q8B_SPMI_OBSRVR_BASE + Q8B_SPMI_OBSRVR_SIZE) {
        uint64_t rel = pa - Q8B_SPMI_OBSRVR_BASE;
        uint16_t apid = (uint16_t)(rel / PMIC_ARB_OBSRVR_STRIDE_V5);
        uint32_t reg = (uint32_t)(rel % PMIC_ARB_OBSRVR_STRIDE_V5);
        if (reg == PMIC_ARB_CHNL_STATUS)
            return s->force_timeout ? 0U : s->next_status;

        const uint8_t *regs = NULL;
        if (apid == s->lpg_apid)
            regs = s->lpg_regs;
        else if (apid == s->gpio8_apid)
            regs = s->gpio8_regs;

        uint8_t off = (uint8_t)((s->last_cmd >> 4) & 0xFFU);
        uint8_t len = (uint8_t)((s->last_cmd & 0x7U) + 1U);
        if (reg == PMIC_ARB_CHNL_RDATA0 && regs) {
            uint32_t v = 0U;
            for (uint8_t i = 0U; i < len && i < 4U; ++i) {
                if ((uint32_t)off + i < 0x60U)
                    v |= ((uint32_t)regs[off + i]) << (i * 8U);
            }
            return v;
        }
        if (reg == PMIC_ARB_CHNL_RDATA1 && regs) {
            uint32_t v = 0U;
            for (uint8_t i = 4U; i < len; ++i) {
                if ((uint32_t)off + i < 0x60U)
                    v |= ((uint32_t)regs[off + i]) << ((i - 4U) * 8U);
            }
            return v;
        }
    }

    /* RW channel status read */
    uint64_t lpg_slot = q8b_spmi_chnl_pa(s->lpg_apid);
    if (pa == lpg_slot + PMIC_ARB_CHNL_STATUS)
        return s->force_timeout ? 0U : s->next_status;

    return 0U;
}

static void fake_write32(void *ctx, uint64_t pa, uint32_t val)
{
    struct fake_spmi *s = (struct fake_spmi *)ctx;

    /* Observer CMD */
    if (pa >= Q8B_SPMI_OBSRVR_BASE && pa < Q8B_SPMI_OBSRVR_BASE + Q8B_SPMI_OBSRVR_SIZE) {
        uint32_t reg = (uint32_t)((pa - Q8B_SPMI_OBSRVR_BASE) % PMIC_ARB_OBSRVR_STRIDE_V5);
        if (reg == PMIC_ARB_CHNL_CMD)
            s->last_cmd = val;
        return;
    }

    /* RW channel write */
    uint64_t lpg_slot = q8b_spmi_chnl_pa(s->lpg_apid);
    if (pa >= lpg_slot && pa < lpg_slot + Q8B_SPMI_CHNL_SLOT_SIZE) {
        uint32_t reg = (uint32_t)(pa - lpg_slot);
        if (reg == PMIC_ARB_CHNL_WDATA0) {
            s->last_wdata0 = val;
        } else if (reg == PMIC_ARB_CHNL_WDATA1) {
            s->last_wdata1 = val;
        } else if (reg == PMIC_ARB_CHNL_CMD) {
            s->last_cmd = val;
            uint8_t opc = (uint8_t)((val >> 27) & 0x1FU);
            uint8_t off = (uint8_t)((val >> 4) & 0xFFU);
            uint8_t len = (uint8_t)((val & 0x7U) + 1U);
            if (opc == PMIC_ARB_OP_EXT_WRITEL) {
                if (s->write_count < 16) {
                    s->write_offs[s->write_count] = off;
                    s->write_lens[s->write_count] = len;
                }
                s->write_count++;
                if (!s->force_timeout && (s->next_status & PMIC_ARB_STATUS_ERR_MASK) == 0U) {
                    for (uint8_t i = 0U; i < len; ++i) {
                        uint8_t b = (i < 4U)
                                        ? (uint8_t)((s->last_wdata0 >> (i * 8U)) & 0xFFU)
                                        : (uint8_t)((s->last_wdata1 >> ((i - 4U) * 8U)) & 0xFFU);
                        if ((uint32_t)off + i < 0x60U)
                            s->lpg_regs[off + i] = b;
                    }
                }
            }
        }
    }
}

static void init_q8b_snapshot(struct fake_spmi *s)
{
    memset(s, 0, sizeof(*s));
    /* Matches real Dragon Q8B Phase 0.5 serial log verbatim */
    s->version = 0x50020000U;
    s->features = 0x80050200U; /* apid_count = 512 */
    s->lpg_apid = 437U;
    s->gpio8_apid = 433U;
    s->next_status = PMIC_ARB_STATUS_DONE;

    /* Shared multi-EE entries from physical Dragon Q8B */
    s->apid_map[330] = 0x0002eb00U; /* ppid=0x2eb, owner=3 (modem/other) */
    s->owner_tbl[330] = 3U;

    s->apid_map[433] = 0x01028f00U; /* ppid=0x28f (GPIO_08), irq_owner=1, owner=0 */
    s->owner_tbl[433] = 0U;

    s->apid_map[437] = 0x0102eb00U; /* ppid=0x2eb (LPG ch3), irq_owner=1, owner=0 */
    s->owner_tbl[437] = 0U;

    /* LPG ch3 UEFI snapshot */
    s->lpg_regs[0x04] = 0x13U;
    s->lpg_regs[0x05] = 0x0BU;
    s->lpg_regs[0x40] = 0x00U;
    s->lpg_regs[0x41] = 0x03U;
    s->lpg_regs[0x42] = 0x22U;
    s->lpg_regs[0x43] = 0x00U;
    s->lpg_regs[0x44] = 0x06U;
    s->lpg_regs[0x45] = 0x00U;
    s->lpg_regs[0x46] = 0x80U;
    s->lpg_regs[0x47] = 0x00U;

    /* GPIO_08 UEFI snapshot */
    s->gpio8_regs[0x04] = 0x10U;
    s->gpio8_regs[0x05] = 0x11U;
    s->gpio8_regs[0x40] = 0x01U;
    s->gpio8_regs[0x44] = 0x02U;
    s->gpio8_regs[0x46] = 0x80U;
}

/* ── Test cases ──────────────────────────────────────────────────── */

static void test_spmi_find_owned_apid_multi_ee(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    uint16_t apid = 0U;
    assert_eq(0, q8b_spmi_find_owned_apid(&io, Q8B_PPID_LPG_CH3, PMIC_ARB_APPS_EE, &apid));
    assert_eq(437U, apid);

    assert_eq(0, q8b_spmi_find_owned_apid(&io, Q8B_PPID_GPIO_08, PMIC_ARB_APPS_EE, &apid));
    assert_eq(433U, apid);

    /* Non-existent PPID returns -ENODEV */
    assert_eq(-ENODEV, q8b_spmi_find_owned_apid(&io, 0x2FFU, PMIC_ARB_APPS_EE, &apid));

    /* Non-v5 arbiter returns -ENOTSUP */
    s.version = 0x70000000U;
    assert_eq(-ENOTSUP, q8b_spmi_find_owned_apid(&io, Q8B_PPID_LPG_CH3, PMIC_ARB_APPS_EE, &apid));
}

static void test_spmi_cmd_encoding_and_errors(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    /* Command word format check */
    assert_eq(0x08000441U, q8b_spmi_fmt_cmd_v2(PMIC_ARB_OP_EXT_READL, 0x44U, 2U));
    assert_eq(0x00000470U, q8b_spmi_fmt_cmd_v2(PMIC_ARB_OP_EXT_WRITEL, 0x47U, 1U));

    /* Read 2 bytes of PWM value */
    uint8_t buf[2] = {0, 0};
    assert_eq(0, q8b_spmi_ext_readl(&io, 437U, 0x44U, buf, 2U));
    assert_eq(0x06U, buf[0]);
    assert_eq(0x00U, buf[1]);

    /* STATUS.DENIED returns -EIO */
    s.next_status = PMIC_ARB_STATUS_DONE | PMIC_ARB_STATUS_DENIED;
    assert_eq(-EIO, q8b_spmi_ext_writel(&io, q8b_spmi_chnl_pa(437U), 0x47U, buf, 1U));

    /* Timeout returns -ETIMEDOUT */
    s.next_status = PMIC_ARB_STATUS_DONE;
    s.force_timeout = true;
    assert_eq(-ETIMEDOUT, q8b_spmi_ext_readl(&io, 437U, 0x44U, buf, 2U));
}

static void test_q8b_lpg3_verify_and_write_sequence(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    struct q8b_fan_hw_state hw = {
        .io = &io,
        .lpg_apid = 437U,
        .gpio8_apid = 433U,
        .has_gpio8 = true,
        .lpg_chnl_pa = q8b_spmi_chnl_pa(437U),
        .config_synced = false,
    };

    /* Verify succeeds with zero writes */
    assert_eq(0, q8b_fan_hw_verify(&hw));
    assert_eq(0, s.write_count);

    /* Initial raw read matches UEFI handoff (0x06) */
    uint32_t raw = 99U;
    assert_eq(0, q8b_fan_hw_get_raw(&hw, &raw));
    assert_eq(6U, raw);

    /* First write: syncs 0x40..0x43 (4 bytes), then 0x44..0x46 (3 bytes), then 0x47 (1 byte) */
    assert_eq(0, q8b_fan_hw_set_raw(&hw, 31U));
    assert_true(hw.config_synced);
    assert_eq(3, s.write_count);
    assert_eq(0x40U, s.write_offs[0]);
    assert_eq(4U,    s.write_lens[0]);
    assert_eq(0x44U, s.write_offs[1]);
    assert_eq(3U,    s.write_lens[1]);
    assert_eq(0x47U, s.write_offs[2]);
    assert_eq(1U,    s.write_lens[2]);
    assert_eq(31U,   s.lpg_regs[0x44]);
    assert_eq(0x80U, s.lpg_regs[0x46]);
    assert_eq(0x01U, s.lpg_regs[0x47]);

    /* Second write: skips 0x40..0x43, only writes 0x44..0x46 and latches 0x47 */
    s.write_count = 0;
    assert_eq(0, q8b_fan_hw_set_raw(&hw, 0U));
    assert_eq(2, s.write_count);
    assert_eq(0x44U, s.write_offs[0]);
    assert_eq(0x47U, s.write_offs[1]);
    assert_eq(0U,    s.lpg_regs[0x44]);
    assert_eq(0x01U, s.lpg_regs[0x47]);

    /* Out-of-range raw rejected with -EINVAL */
    assert_eq(-EINVAL, q8b_fan_hw_set_raw(&hw, 64U));
}

static void test_q8b_lpg3_rejects_bad_subtype(void)
{
    struct fake_spmi s;
    init_q8b_snapshot(&s);
    s.lpg_regs[0x05] = 0x02U; /* Wrong subtype */
    struct q8b_spmi_io io = { fake_read32, fake_write32, fake_now_ns, &s };

    struct q8b_fan_hw_state hw = {
        .io = &io,
        .lpg_apid = 437U,
        .gpio8_apid = 433U,
        .has_gpio8 = true,
        .lpg_chnl_pa = q8b_spmi_chnl_pa(437U),
        .config_synced = false,
    };

    assert_eq(-ENODEV, q8b_fan_hw_verify(&hw));
    assert_eq(0, s.write_count);
}

/* ── Aggregated from test_fand_curve.c ── */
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

HOST_CASE(fan_suite, test_duty_raw_conversion, NULL, test_duty_raw_conversion, NULL)
HOST_CASE(fan_suite, test_register_preserves_uefi_state_and_devfs_read, NULL, test_register_preserves_uefi_state_and_devfs_read, NULL)
HOST_CASE(fan_suite, test_write_protocol_and_validation, NULL, test_write_protocol_and_validation, NULL)
HOST_CASE(fan_suite, test_watchdog_lifecycle_and_shutdown, NULL, test_watchdog_lifecycle_and_shutdown, NULL)
HOST_CASE(fan_suite, test_spmi_find_owned_apid_multi_ee, NULL, test_spmi_find_owned_apid_multi_ee, NULL)
HOST_CASE(fan_suite, test_spmi_cmd_encoding_and_errors, NULL, test_spmi_cmd_encoding_and_errors, NULL)
HOST_CASE(fan_suite, test_q8b_lpg3_verify_and_write_sequence, NULL, test_q8b_lpg3_verify_and_write_sequence, NULL)
HOST_CASE(fan_suite, test_q8b_lpg3_rejects_bad_subtype, NULL, test_q8b_lpg3_rejects_bad_subtype, NULL)

HOST_CASE(fan_suite, test_parse_thermal_ok_and_errors, NULL, test_parse_thermal_ok_and_errors, NULL)
HOST_CASE(fan_suite, test_parse_config_custom_and_fallback, NULL, test_parse_config_custom_and_fallback, NULL)
HOST_CASE(fan_suite, test_hysteresis_and_moving_average, NULL, test_hysteresis_and_moving_average, NULL)
HOST_CASE(fan_suite, test_failsafe_on_errors_and_stale_sample_ns, NULL, test_failsafe_on_errors_and_stale_sample_ns, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
