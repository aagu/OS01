/* kernel/arch/aarch64/driver/q8b_fan.c — Radxa Dragon Q8B SPMI v5 LPG ch3 fan driver
 *
 * Controls the onboard 5V PWM fan on Radxa Dragon Q8B (SC8280XP + PMC8280C):
 *   - M1 pre-mapping (aarch64_q8b_fan_prepare): maps SPMI core/cnfg/obsrvr,
 *     locates APPS-owned PPID 0x2EB (LPG ch3) and 0x28F (GPIO_08), and maps
 *     the single 2 MiB block containing the LPG ch3 RW channel slot.
 *   - UDM platform driver (SUBSYS_PHASE_STORAGE): verifies LPG ch3 identity
 *     and GPIO_08 routing read-only, then registers with driver/fan.c without
 *     disturbing the UEFI-inherited duty cycle.
 *   - First write syncs 6-bit / 25 kHz PWM configuration (0x40..0x43) once;
 *     every write updates 0x44..0x46 and latches via PWM_SYNC_REG (0x47=0x01).
 */
#include <arch/aarch64/q8b_fan.h>
#include <arch/aarch64/q8b_spmi.h>
#include <driver/fan.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/thermal_dtb.h>
#include <arch/clocksource.h>
#include <arch/mmu.h>
#include <bus/platform/platform.h>
#include <device/boot.h>
#include <device/device.h>
#include <device/devres.h>
#include <subsys/subsys.h>
#endif

/* ── Hardware-level LPG ch3 helpers (host-testable via q8b_spmi_io) ────── */

int q8b_fan_hw_verify(const struct q8b_fan_hw_state *hw)
{
    if (!hw || !hw->io)
        return -EINVAL;

    uint8_t id[2] = {0, 0};
    int rc = q8b_spmi_ext_readl(hw->io, hw->lpg_apid, Q8B_LPG_PERPH_TYPE_REG,
                                id, sizeof(id));
    if (rc != 0)
        return rc;

    if (id[0] != Q8B_LPG_TYPE_EXPECTED || id[1] != Q8B_LPG_SUBTYPE_PWM) {
        log_warn("[q8b-fan] unexpected LPG ch3 id type=0x%02x subtype=0x%02x (expect 0x13/0x0b)\n",
                 (unsigned)id[0], (unsigned)id[1]);
        return -ENODEV;
    }

    if (hw->has_gpio8) {
        uint8_t g[7];
        memset(g, 0, sizeof(g));
        int grc = q8b_spmi_ext_readl(hw->io, hw->gpio8_apid, Q8B_GPIO_MODE_CTL_REG,
                                     g, sizeof(g));
        if (grc != 0) {
            log_warn("[q8b-fan] GPIO_08 read-only check failed rc=%d (continuing)\n", grc);
        } else if (g[0] != 0x01U || g[4] != 0x02U || (g[6] & 0x80U) == 0U) {
            log_warn("[q8b-fan] GPIO_08 unexpected cfg mode=0x%02x src=0x%02x en=0x%02x\n",
                     (unsigned)g[0], (unsigned)g[4], (unsigned)g[6]);
        }
    }

    return 0;
}

int q8b_fan_hw_get_raw(void *priv, uint32_t *raw_out)
{
    struct q8b_fan_hw_state *hw = (struct q8b_fan_hw_state *)priv;
    if (!hw || !hw->io || !raw_out)
        return -EINVAL;

    uint8_t val[2] = {0, 0};
    int rc = q8b_spmi_ext_readl(hw->io, hw->lpg_apid, Q8B_LPG_PWM_VALUE_LSB_REG,
                                val, sizeof(val));
    if (rc != 0)
        return rc;

    uint32_t raw = ((uint32_t)val[0] | ((uint32_t)val[1] << 8)) & Q8B_LPG_PWM_MAX_RAW;
    *raw_out = raw;
    return 0;
}

int q8b_fan_hw_set_raw(void *priv, uint32_t raw)
{
    struct q8b_fan_hw_state *hw = (struct q8b_fan_hw_state *)priv;
    if (!hw || !hw->io || raw > Q8B_LPG_PWM_MAX_RAW)
        return -EINVAL;

    if (!hw->config_synced) {
        /* 0x40=0x00, 0x41=0x03 (19.2MHz/6-bit), 0x42=0x22 (25kHz), 0x43=0x00 */
        const uint8_t cfg[4] = { 0x00U, 0x03U, 0x22U, 0x00U };
        int rc = q8b_spmi_ext_writel(hw->io, hw->lpg_chnl_pa,
                                     Q8B_LPG_SLICE_SIZE_REG, cfg, sizeof(cfg));
        if (rc != 0)
            return rc;
        hw->config_synced = true;
    }

    /* Update value LSB/MSB (0x44..0x45), enable (0x46=0x80), and latch (0x47=0x01) */
    const uint8_t val_en[3] = { (uint8_t)(raw & 0x3FU), 0x00U, 0x80U };
    int rc = q8b_spmi_ext_writel(hw->io, hw->lpg_chnl_pa,
                                 Q8B_LPG_PWM_VALUE_LSB_REG, val_en, sizeof(val_en));
    if (rc != 0)
        return rc;

    const uint8_t sync = 0x01U;
    return q8b_spmi_ext_writel(hw->io, hw->lpg_chnl_pa,
                               Q8B_LPG_PWM_SYNC_REG, &sync, 1U);
}

#if defined(__aarch64__) && !defined(OS01_HOST_TEST)

/* ── Live AArch64 MMIO backend ─────────────────────────────────────────── */

static uint32_t q8b_mmio_read32(void *ctx, uint64_t pa)
{
    (void)ctx;
    volatile const uint32_t *reg =
        (volatile const uint32_t *)(uintptr_t)(ARCH_PAGE_OFFSET + pa);
    uint32_t v = *reg;
    __asm__ __volatile__("dsb ld" ::: "memory");
    return v;
}

static void q8b_mmio_write32(void *ctx, uint64_t pa, uint32_t val)
{
    (void)ctx;
    volatile uint32_t *reg =
        (volatile uint32_t *)(uintptr_t)(ARCH_PAGE_OFFSET + pa);
    __asm__ __volatile__("dsb st" ::: "memory");
    *reg = val;
    __asm__ __volatile__("dsb st" ::: "memory");
}

static uint64_t q8b_mmio_now_ns(void *ctx)
{
    (void)ctx;
    return arch_clocksource_read_ns();
}

static const struct q8b_spmi_io s_q8b_live_spmi_io = {
    .read32  = q8b_mmio_read32,
    .write32 = q8b_mmio_write32,
    .now_ns  = q8b_mmio_now_ns,
    .ctx     = NULL,
};

static bool s_q8b_fan_prepared;
static struct q8b_fan_hw_state s_q8b_fan_hw;
static struct fan_device *s_q8b_fan_dev;
static struct platform_device s_q8b_fan_pdev;

int aarch64_q8b_fan_prepare(const struct boot_context *ctx)
{
    s_q8b_fan_prepared = false;
    memset(&s_q8b_fan_hw, 0, sizeof(s_q8b_fan_hw));

    /* Only activate on Radxa Dragon Q8B (ACPI QCOM TSENS0 platform). */
    if (aarch64_qcom_tsens_desc_get() == NULL)
        return 0;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx);
    if (rc != 0) {
        log_warn("[q8b-fan] boot mmio ctx init failed rc=%d\n", rc);
        return 0;
    }

    rc = q8b_precheck_and_map_window(&mmio_ctx, Q8B_SPMI_CORE_BASE, Q8B_SPMI_CORE_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan] map spmi core pa=0x%lx failed rc=%d\n",
                 (unsigned long)Q8B_SPMI_CORE_BASE, rc);
        return 0;
    }

    rc = q8b_precheck_and_map_window(&mmio_ctx, Q8B_SPMI_CNFG_BASE, Q8B_SPMI_CNFG_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan] map spmi cnfg pa=0x%lx failed rc=%d\n",
                 (unsigned long)Q8B_SPMI_CNFG_BASE, rc);
        return 0;
    }

    rc = q8b_precheck_and_map_window(&mmio_ctx, Q8B_SPMI_OBSRVR_BASE, Q8B_SPMI_OBSRVR_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan] map spmi obsrvr pa=0x%lx failed rc=%d\n",
                 (unsigned long)Q8B_SPMI_OBSRVR_BASE, rc);
        return 0;
    }

    uint16_t lpg_apid = 0U;
    rc = q8b_spmi_find_owned_apid(&s_q8b_live_spmi_io, Q8B_PPID_LPG_CH3,
                                  PMIC_ARB_APPS_EE, &lpg_apid);
    if (rc != 0) {
        log_warn("[q8b-fan] APPS-owned LPG ch3 (ppid=0x%03x) not found rc=%d\n",
                 (unsigned)Q8B_PPID_LPG_CH3, rc);
        return 0;
    }

    uint64_t chnl_pa = q8b_spmi_chnl_pa(lpg_apid);
    rc = q8b_precheck_and_map_window(&mmio_ctx, chnl_pa, Q8B_SPMI_CHNL_SLOT_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan] map spmi chnl pa=0x%lx (apid=%u) failed rc=%d\n",
                 (unsigned long)chnl_pa, (unsigned)lpg_apid, rc);
        return 0;
    }

    uint16_t gpio8_apid = 0U;
    bool has_gpio8 = (q8b_spmi_find_owned_apid(&s_q8b_live_spmi_io, Q8B_PPID_GPIO_08,
                                               PMIC_ARB_APPS_EE, &gpio8_apid) == 0);

    s_q8b_fan_hw.io = &s_q8b_live_spmi_io;
    s_q8b_fan_hw.lpg_apid = lpg_apid;
    s_q8b_fan_hw.gpio8_apid = gpio8_apid;
    s_q8b_fan_hw.has_gpio8 = has_gpio8;
    s_q8b_fan_hw.lpg_chnl_pa = chnl_pa;
    s_q8b_fan_hw.config_synced = false;
    s_q8b_fan_prepared = true;

    log_info("[q8b-fan] prepared lpg_apid=%u chnl_pa=0x%lx gpio8_apid=%u(has=%u)\n",
             (unsigned)lpg_apid, (unsigned long)chnl_pa,
             (unsigned)gpio8_apid, (unsigned)has_gpio8);
    return 0;
}

static int q8b_fan_op_set_raw(struct fan_device *dev, uint32_t raw)
{
    return q8b_fan_hw_set_raw(fan_get_priv(dev), raw);
}

static int q8b_fan_op_get_raw(struct fan_device *dev, uint32_t *out_raw, bool *out_enabled)
{
    struct q8b_fan_hw_state *hw = (struct q8b_fan_hw_state *)fan_get_priv(dev);
    if (!hw || !hw->io)
        return -EINVAL;

    uint8_t regs[3] = {0, 0, 0};
    int rc = q8b_spmi_ext_readl(hw->io, hw->lpg_apid, Q8B_LPG_PWM_VALUE_LSB_REG,
                                regs, sizeof(regs));
    if (rc != 0)
        return rc;

    if (out_raw)
        *out_raw = ((uint32_t)regs[0] | ((uint32_t)regs[1] << 8)) & Q8B_LPG_PWM_MAX_RAW;
    if (out_enabled)
        *out_enabled = ((regs[2] & 0x80U) != 0U);
    return 0;
}

static const struct fan_ops s_q8b_fan_ops = {
    .set_raw = q8b_fan_op_set_raw,
    .get_raw = q8b_fan_op_get_raw,
};

static void q8b_fan_teardown(struct platform_device *pdev)
{
    if (s_q8b_fan_dev) {
        fan_shutdown(s_q8b_fan_dev);
        s_q8b_fan_dev = NULL;
    }
    if (pdev)
        pdev->dev.driver_data = NULL;
}

static void q8b_fan_devres_release(void *data)
{
    q8b_fan_teardown((struct platform_device *)data);
}

static int q8b_fan_platform_probe(struct platform_device *pdev)
{
    if (!pdev || !s_q8b_fan_prepared)
        return -ENODEV;

    int rc = q8b_fan_hw_verify(&s_q8b_fan_hw);
    if (rc != 0)
        return rc;

    struct fan_config cfg = {
        .driver_name = "q8b-lpg3",
        .pwm_max = Q8B_LPG_PWM_MAX_RAW,
        .freq_hz = Q8B_LPG_PWM_FREQ_HZ,
        .default_inverted = true,
        .default_watchdog_s = 30U,
        .failsafe_duty_pct = 100U,
        .ops = &s_q8b_fan_ops,
        .priv = &s_q8b_fan_hw,
    };

    rc = fan_register(&cfg, &s_q8b_fan_dev);
    if (rc != 0) {
        log_warn("[q8b-fan] fan_register failed rc=%d\n", rc);
        return rc;
    }

    pdev->dev.driver_data = s_q8b_fan_dev;
    rc = devm_add_action_or_reset(&pdev->dev, q8b_fan_devres_release, pdev);
    if (rc != 0)
        return rc;

    log_info("[q8b-fan] bound /dev/fan0 via SPMI v5 LPG ch3 (apid=%u, 25kHz, 6-bit, inverted=1)\n",
             (unsigned)s_q8b_fan_hw.lpg_apid);
    return 0;
}

static void q8b_fan_platform_shutdown(struct platform_device *pdev)
{
    q8b_fan_teardown(pdev);
}

static const char *const s_q8b_fan_compat[] = {
    "os01,q8b-fan",
    NULL,
};

static struct platform_driver s_q8b_fan_pdrv = {
    .driver = {
        .name = "q8b-fan",
    },
    .compat_table = s_q8b_fan_compat,
    .probe        = q8b_fan_platform_probe,
    .shutdown     = q8b_fan_platform_shutdown,
};

static int q8b_fan_init(void)
{
    if (!s_q8b_fan_prepared)
        return 0;

    int drv_rc = platform_driver_register(&s_q8b_fan_pdrv);
    if (drv_rc != 0 && drv_rc != -EEXIST)
        return drv_rc;

    memset(&s_q8b_fan_pdev, 0, sizeof(s_q8b_fan_pdev));
    device_init(&s_q8b_fan_pdev.dev, "q8b-fan-0", NULL);
    strncpy(s_q8b_fan_pdev.compatible, "os01,q8b-fan",
            sizeof(s_q8b_fan_pdev.compatible) - 1);

    int reg_rc = platform_device_register(&s_q8b_fan_pdev);
    if (reg_rc != 0) {
        log_warn("[q8b-fan] platform_device_register failed (%d)\n", reg_rc);
        return 0;
    }

    int bind_rc = bus_bind_device(&s_q8b_fan_pdev.dev);
    if (bind_rc == DEVICE_UNSAFE)
        return DEVICE_UNSAFE;
    if (bind_rc != 0)
        log_warn("[q8b-fan] device bind failed (%d), continuing boot\n", bind_rc);

    return 0;
}

static const char *const s_q8b_fan_requires[] = { "device-boot", "clocksource" };

static int q8b_fan_register(void)
{
    return register_subsys_deps("q8b-fan", q8b_fan_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                s_q8b_fan_requires, 2);
}

SUBSYS_INITCALL(q8b_fan_register);

#endif /* defined(__aarch64__) && !defined(OS01_HOST_TEST) */
