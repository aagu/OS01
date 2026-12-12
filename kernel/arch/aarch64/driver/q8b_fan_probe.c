/* kernel/arch/aarch64/driver/q8b_fan_probe.c — Dragon Q8B Phase 0.5 read-only SPMI/LPG probe
 *
 * Read-only hardware forensics probe for Radxa Dragon Q8B (SC8280XP):
 *   1. Logs CurrentEL, SPMI PMIC Arbiter version & feature peripheral count.
 *   2. Scans v5 APID->PPID table (core + 0x900) and OWNERSHIP_TABLE (cnfg + 0x700)
 *      for PMC8280C (USID=0x2) LPG ch0..3 (PPID 0x2E8..0x2EB) and GPIO_08 (0x28F).
 *   3. Reads 0x00..0x5F of PPID 0x2EB (LPG ch3) and 0x28F (GPIO_08) via the
 *      read-only observer channel (obsrvr, EE=0). Never issues PMIC writes.
 */
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/q8b_fan_probe.h>
#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/thermal_dtb.h>
#include <arch/clocksource.h>
#include <arch/mmu.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <subsys/subsys.h>

/* SC8280XP SPMI PMIC Arbiter v5 MMIO windows (sc8280xp.dtsi: spmi@c440000) */
#define Q8B_SPMI_CORE_PA            UINT64_C(0x0c440000)
#define Q8B_SPMI_CORE_SIZE          UINT64_C(0x00001100)
#define Q8B_SPMI_CNFG_PA            UINT64_C(0x0c40a000)
#define Q8B_SPMI_CNFG_SIZE          UINT64_C(0x00026000)
#define Q8B_SPMI_OBSRVR_PA          UINT64_C(0x0e600000)
#define Q8B_SPMI_OBSRVR_SIZE        UINT64_C(0x00100000)

/* PMIC Arbiter v5 register offsets (Linux drivers/spmi/spmi-pmic-arb.c) */
#define Q8B_SPMI_VERSION_OFF        0x0000U
#define Q8B_SPMI_FEATURES_OFF       0x0004U
#define Q8B_SPMI_VERSION_V5_MIN     0x50000000U
#define Q8B_SPMI_VERSION_V7_MIN     0x70000000U
#define Q8B_SPMI_PERIPH_COUNT_MASK  0x07FFU
#define Q8B_SPMI_MAX_APIDS_V5       512U

#define Q8B_SPMI_APID_MAP_BASE_V5   0x0900U
#define Q8B_SPMI_OWNER_TABLE_BASE   0x0700U
#define Q8B_SPMI_PPID_MASK          0x0FFFU
#define Q8B_SPMI_OWNER_EE_MASK      0x0007U

/* Observer channel (v5, EE=0): obsrvr + 0x80 * apid */
#define Q8B_SPMI_OBSRVR_STRIDE_V5   0x0080U
#define Q8B_SPMI_CHNL_CMD           0x0000U
#define Q8B_SPMI_CHNL_STATUS        0x0008U
#define Q8B_SPMI_CHNL_RDATA0        0x0018U

#define Q8B_SPMI_OP_EXT_READL       1U
#define Q8B_SPMI_STATUS_DONE        (1U << 0)
#define Q8B_SPMI_STATUS_ERR_MASK    0x000EU

#define Q8B_SPMI_APPS_EE            0U
#define Q8B_SPMI_TIMEOUT_NS         UINT64_C(2000000) /* 2 ms */
#define Q8B_SPMI_MAX_POLL_ITERS     100000U

/* Target PMC8280C (SPMI USID=0x2) peripherals */
#define Q8B_PPID_LPG_CH0            0x2E8U
#define Q8B_PPID_LPG_CH3            0x2EBU
#define Q8B_PPID_GPIO_08            0x28FU

static bool s_probe_mapped;
static volatile uint8_t *s_core_va;
static volatile uint8_t *s_cnfg_va;
static volatile uint8_t *s_obsrvr_va;

static inline uint32_t spmi_read32(volatile uint8_t *base, uint32_t off)
{
    uint32_t v = *(volatile const uint32_t *)(base + off);
    __asm__ __volatile__("dsb ld" ::: "memory");
    return v;
}

static inline void spmi_write32(volatile uint8_t *base, uint32_t off, uint32_t v)
{
    __asm__ __volatile__("dsb st" ::: "memory");
    *(volatile uint32_t *)(base + off) = v;
    __asm__ __volatile__("dsb st" ::: "memory");
}

int aarch64_q8b_fan_probe_prepare(const struct boot_context *ctx)
{
    s_probe_mapped = false;
    s_core_va = NULL;
    s_cnfg_va = NULL;
    s_obsrvr_va = NULL;

    /* Only activate on Radxa Dragon Q8B (ACPI QCOM GENI / TSENS0 platform). */
    if (aarch64_qcom_tsens_desc_get() == NULL)
        return 0;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(ctx, &mmio_ctx);
    if (rc != 0) {
        log_warn("[q8b-fan-probe] boot mmio ctx init failed rc=%d\n", rc);
        return 0;
    }

    rc = q8b_precheck_and_map_window(&mmio_ctx, Q8B_SPMI_CORE_PA, Q8B_SPMI_CORE_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan-probe] map core pa=0x%lx failed rc=%d\n",
                 (unsigned long)Q8B_SPMI_CORE_PA, rc);
        return 0;
    }

    rc = q8b_precheck_and_map_window(&mmio_ctx, Q8B_SPMI_CNFG_PA, Q8B_SPMI_CNFG_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan-probe] map cnfg pa=0x%lx failed rc=%d\n",
                 (unsigned long)Q8B_SPMI_CNFG_PA, rc);
        return 0;
    }

    rc = q8b_precheck_and_map_window(&mmio_ctx, Q8B_SPMI_OBSRVR_PA, Q8B_SPMI_OBSRVR_SIZE);
    if (rc != 0) {
        log_warn("[q8b-fan-probe] map obsrvr pa=0x%lx failed rc=%d\n",
                 (unsigned long)Q8B_SPMI_OBSRVR_PA, rc);
        return 0;
    }

    s_core_va   = (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + Q8B_SPMI_CORE_PA);
    s_cnfg_va   = (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + Q8B_SPMI_CNFG_PA);
    s_obsrvr_va = (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + Q8B_SPMI_OBSRVR_PA);
    s_probe_mapped = true;
    return 0;
}

static bool q8b_ppid_of_interest(uint16_t ppid)
{
    return (ppid >= Q8B_PPID_LPG_CH0 && ppid <= Q8B_PPID_LPG_CH3) ||
           (ppid == Q8B_PPID_GPIO_08);
}

static int spmi_obsrvr_read4(uint16_t apid, uint8_t reg_off,
                             uint32_t *data_out, uint32_t *status_out)
{
    uint32_t ch_off = (uint32_t)apid * Q8B_SPMI_OBSRVR_STRIDE_V5;
    if (ch_off + Q8B_SPMI_CHNL_RDATA0 + 4U > (uint32_t)Q8B_SPMI_OBSRVR_SIZE)
        return -EINVAL;

    /* pmic_arb_fmt_cmd_v2(EXT_READL, sid, addr, bc=3 for 4 bytes) */
    uint32_t cmd = (Q8B_SPMI_OP_EXT_READL << 27) |
                   (((uint32_t)reg_off & 0xFFU) << 4) |
                   3U;
    spmi_write32(s_obsrvr_va, ch_off + Q8B_SPMI_CHNL_CMD, cmd);

    uint64_t deadline = arch_clocksource_read_ns() + Q8B_SPMI_TIMEOUT_NS;
    uint32_t st = 0U;
    for (uint32_t iter = 0U; iter < Q8B_SPMI_MAX_POLL_ITERS; ++iter) {
        st = spmi_read32(s_obsrvr_va, ch_off + Q8B_SPMI_CHNL_STATUS);
        if ((st & Q8B_SPMI_STATUS_DONE) != 0U)
            break;
        if (arch_clocksource_read_ns() >= deadline)
            break;
    }

    if (status_out)
        *status_out = st;
    if ((st & Q8B_SPMI_STATUS_DONE) == 0U)
        return -ETIMEDOUT;
    if ((st & Q8B_SPMI_STATUS_ERR_MASK) != 0U)
        return -EIO;

    *data_out = spmi_read32(s_obsrvr_va, ch_off + Q8B_SPMI_CHNL_RDATA0);
    return 0;
}

static void spmi_dump_periph(const char *label, uint16_t ppid, uint16_t apid)
{
    log_info("[q8b-fan-probe] dump %s ppid=0x%03x apid=%u (0x00..0x5f):\n",
             label, (unsigned)ppid, (unsigned)apid);

    for (uint32_t row_off = 0U; row_off < 0x60U; row_off += 16U) {
        uint32_t w[4] = {0U, 0U, 0U, 0U};
        uint32_t st = 0U;
        int err_rc = 0;
        uint32_t err_off = 0U;

        for (uint32_t i = 0U; i < 4U; ++i) {
            uint8_t off = (uint8_t)(row_off + i * 4U);
            int rc = spmi_obsrvr_read4(apid, off, &w[i], &st);
            if (rc != 0) {
                err_rc = rc;
                err_off = off;
                break;
            }
        }

        if (err_rc != 0) {
            log_warn("[q8b-fan-probe] %s off=0x%02x read failed rc=%d status=0x%08x\n",
                     label, (unsigned)err_off, err_rc, (unsigned)st);
            return;
        }

        log_info("[q8b-fan-probe] %s 0x%02x: %02x %02x %02x %02x  %02x %02x %02x %02x  "
                 "%02x %02x %02x %02x  %02x %02x %02x %02x\n",
                 label, (unsigned)row_off,
                 (unsigned)((w[0] >> 0) & 0xFFU),  (unsigned)((w[0] >> 8) & 0xFFU),
                 (unsigned)((w[0] >> 16) & 0xFFU), (unsigned)((w[0] >> 24) & 0xFFU),
                 (unsigned)((w[1] >> 0) & 0xFFU),  (unsigned)((w[1] >> 8) & 0xFFU),
                 (unsigned)((w[1] >> 16) & 0xFFU), (unsigned)((w[1] >> 24) & 0xFFU),
                 (unsigned)((w[2] >> 0) & 0xFFU),  (unsigned)((w[2] >> 8) & 0xFFU),
                 (unsigned)((w[2] >> 16) & 0xFFU), (unsigned)((w[2] >> 24) & 0xFFU),
                 (unsigned)((w[3] >> 0) & 0xFFU),  (unsigned)((w[3] >> 8) & 0xFFU),
                 (unsigned)((w[3] >> 16) & 0xFFU), (unsigned)((w[3] >> 24) & 0xFFU));
    }
}

static int q8b_fan_probe_init(void)
{
    if (!s_probe_mapped || !s_core_va || !s_cnfg_va || !s_obsrvr_va)
        return 0;

    uint64_t current_el = 0ULL;
    __asm__ __volatile__("mrs %0, CurrentEL" : "=r"(current_el));

    uint32_t hw_ver = spmi_read32(s_core_va, Q8B_SPMI_VERSION_OFF);
    uint32_t features = spmi_read32(s_core_va, Q8B_SPMI_FEATURES_OFF);
    uint32_t apid_count = features & Q8B_SPMI_PERIPH_COUNT_MASK;

    log_info("[q8b-fan-probe] CurrentEL=EL%u spmi_ver=0x%08x features=0x%08x apid_count=%u\n",
             (unsigned)((current_el >> 2) & 0x3ULL),
             (unsigned)hw_ver, (unsigned)features, (unsigned)apid_count);

    if (hw_ver < Q8B_SPMI_VERSION_V5_MIN || hw_ver >= Q8B_SPMI_VERSION_V7_MIN) {
        log_warn("[q8b-fan-probe] unexpected SPMI arbiter version 0x%08x (expected v5), stopping\n",
                 (unsigned)hw_ver);
        return 0;
    }

    uint32_t limit = apid_count;
    if (limit == 0U || limit > Q8B_SPMI_MAX_APIDS_V5)
        limit = Q8B_SPMI_MAX_APIDS_V5;

    bool found_lpg3 = false;
    uint16_t lpg3_apid = 0U;
    uint8_t lpg3_ee = 0xFFU;

    bool found_gpio8 = false;
    uint16_t gpio8_apid = 0U;
    uint8_t gpio8_ee = 0xFFU;

    for (uint32_t apid = 0U; apid < limit; ++apid) {
        uint32_t map_off = Q8B_SPMI_APID_MAP_BASE_V5 + apid * 4U;
        if (map_off + 4U > (uint32_t)Q8B_SPMI_CORE_SIZE)
            break;

        uint32_t map_val = spmi_read32(s_core_va, map_off);
        if (map_val == 0U)
            continue;

        uint16_t ppid = (uint16_t)((map_val >> 8) & Q8B_SPMI_PPID_MASK);
        if (!q8b_ppid_of_interest(ppid))
            continue;

        uint32_t owner_val = spmi_read32(s_cnfg_va, Q8B_SPMI_OWNER_TABLE_BASE + apid * 4U);
        uint8_t write_ee = (uint8_t)(owner_val & Q8B_SPMI_OWNER_EE_MASK);

        log_info("[q8b-fan-probe] match ppid=0x%03x apid=%u map=0x%08x owner_ee=%u owner_raw=0x%08x\n",
                 (unsigned)ppid, (unsigned)apid, (unsigned)map_val,
                 (unsigned)write_ee, (unsigned)owner_val);

        if (ppid == Q8B_PPID_LPG_CH3) {
            if (!found_lpg3 || write_ee == Q8B_SPMI_APPS_EE) {
                found_lpg3 = true;
                lpg3_apid = (uint16_t)apid;
                lpg3_ee = write_ee;
            }
        } else if (ppid == Q8B_PPID_GPIO_08) {
            if (!found_gpio8 || write_ee == Q8B_SPMI_APPS_EE) {
                found_gpio8 = true;
                gpio8_apid = (uint16_t)apid;
                gpio8_ee = write_ee;
            }
        }
    }

    if (found_lpg3) {
        log_info("[q8b-fan-probe] selected LPG_CH3 apid=%u owner_ee=%u\n",
                 (unsigned)lpg3_apid, (unsigned)lpg3_ee);
        spmi_dump_periph("lpg3", Q8B_PPID_LPG_CH3, lpg3_apid);
    } else {
        log_warn("[q8b-fan-probe] PPID 0x2eb (LPG ch3) not found in SPMI APID table\n");
    }

    if (found_gpio8) {
        log_info("[q8b-fan-probe] selected GPIO_08 apid=%u owner_ee=%u\n",
                 (unsigned)gpio8_apid, (unsigned)gpio8_ee);
        spmi_dump_periph("gpio8", Q8B_PPID_GPIO_08, gpio8_apid);
    } else {
        log_warn("[q8b-fan-probe] PPID 0x28f (GPIO_08) not found in SPMI APID table\n");
    }

    return 0;
}

#ifndef OS01_HOST_TEST
static const char *const s_q8b_fan_probe_deps[] = {"clocksource"};

static int q8b_fan_probe_register(void)
{
    return register_subsys_deps("q8b-fan-probe", q8b_fan_probe_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                s_q8b_fan_probe_deps, 1);
}
SUBSYS_INITCALL(q8b_fan_probe_register);
#endif /* OS01_HOST_TEST */
