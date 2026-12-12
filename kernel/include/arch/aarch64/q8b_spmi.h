/* kernel/include/arch/aarch64/q8b_spmi.h — SC8280XP SPMI PMIC Arbiter v5 transport */
#ifndef OS01_ARCH_AARCH64_Q8B_SPMI_H
#define OS01_ARCH_AARCH64_Q8B_SPMI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* SC8280XP SPMI PMIC Arbiter v5 MMIO physical windows */
#define Q8B_SPMI_CORE_BASE          UINT64_C(0x0c440000)
#define Q8B_SPMI_CORE_SIZE          UINT64_C(0x00002000)
#define Q8B_SPMI_CNFG_BASE          UINT64_C(0x0c40a000)
#define Q8B_SPMI_CNFG_SIZE          UINT64_C(0x00001000)
#define Q8B_SPMI_OBSRVR_BASE        UINT64_C(0x0e600000)
#define Q8B_SPMI_OBSRVR_SIZE        UINT64_C(0x00010000)
#define Q8B_SPMI_CHNLS_BASE         UINT64_C(0x0c600000)
#define Q8B_SPMI_CHNLS_STRIDE       UINT64_C(0x00010000)
#define Q8B_SPMI_CHNL_SLOT_SIZE     UINT64_C(0x00001000)

/* PMIC Arbiter v5 core / cnfg register offsets */
#define PMIC_ARB_VERSION_OFF        0x0000U
#define PMIC_ARB_FEATURES_OFF       0x0004U
#define PMIC_ARB_APID_MAP_BASE      0x0900U
#define PMIC_ARB_OWNER_TABLE_BASE   0x0700U

#define PMIC_ARB_VERSION_V5_MIN     0x50000000U
#define PMIC_ARB_VERSION_V7_MIN     0x70000000U
#define PMIC_ARB_PERIPH_COUNT_MASK  0x07FFU
#define PMIC_ARB_MAX_APIDS_V5       512U
#define PMIC_ARB_PPID_MASK          0x0FFFU
#define PMIC_ARB_OWNER_EE_MASK      0x0007U
#define PMIC_ARB_APPS_EE            0U

/* Per-channel register offsets (both obsrvr EE=0 and chnls RW slot) */
#define PMIC_ARB_OBSRVR_STRIDE_V5   UINT64_C(0x0080)
#define PMIC_ARB_CHNL_CMD           0x0000U
#define PMIC_ARB_CHNL_STATUS        0x0008U
#define PMIC_ARB_CHNL_WDATA0        0x0010U
#define PMIC_ARB_CHNL_WDATA1        0x0014U
#define PMIC_ARB_CHNL_RDATA0        0x0018U
#define PMIC_ARB_CHNL_RDATA1        0x001CU

/* PMIC Arbiter v2/v5 command opcodes */
#define PMIC_ARB_OP_EXT_WRITEL      0U
#define PMIC_ARB_OP_EXT_READL       1U

/* PMIC Arbiter channel STATUS bits */
#define PMIC_ARB_STATUS_DONE        (1U << 0)
#define PMIC_ARB_STATUS_FAILURE     (1U << 1)
#define PMIC_ARB_STATUS_DENIED      (1U << 2)
#define PMIC_ARB_STATUS_DROPPED     (1U << 3)
#define PMIC_ARB_STATUS_ERR_MASK    \
    (PMIC_ARB_STATUS_FAILURE | PMIC_ARB_STATUS_DENIED | PMIC_ARB_STATUS_DROPPED)

/* Dual-bounded polling limits */
#define Q8B_SPMI_TIMEOUT_NS         UINT64_C(1000000) /* 1 ms */
#define Q8B_SPMI_MAX_POLL_ITERS     100000U

/*
 * Injectable MMIO + clock I/O hooks so the SPMI v5 transport can be
 * exhaustively unit-tested on the host with fake register windows.
 */
struct q8b_spmi_io {
    uint32_t (*read32)(void *ctx, uint64_t pa);
    void     (*write32)(void *ctx, uint64_t pa, uint32_t val);
    uint64_t (*now_ns)(void *ctx);
    void     *ctx;
};

static inline uint32_t q8b_spmi_fmt_cmd_v2(uint8_t opc, uint8_t reg_off, uint8_t len)
{
    return (((uint32_t)opc & 0x1FU) << 27) |
           (((uint32_t)reg_off & 0xFFU) << 4) |
           (((uint32_t)(len - 1U)) & 0x07U);
}

static inline uint64_t q8b_spmi_chnl_pa(uint16_t apid)
{
    return Q8B_SPMI_CHNLS_BASE + (uint64_t)apid * Q8B_SPMI_CHNLS_STRIDE;
}

/*
 * Scan PMIC Arbiter v5 APID_MAP and OWNERSHIP_TABLE for target_ppid owned by
 * owner_ee. Among multiple matches (shared peripherals across EEs), selects
 * the entry with irq_owner == 1 and highest APID.
 *
 * Returns 0 and writes *apid_out on match, -ENODEV if not found,
 * -ENOTSUP if PMIC Arbiter version is not v5, or -EINVAL on bad arguments.
 */
int q8b_spmi_find_owned_apid(const struct q8b_spmi_io *io,
                             uint16_t target_ppid,
                             uint8_t owner_ee,
                             uint16_t *apid_out);

/*
 * Read 1..8 bytes starting at reg_off from an SPMI peripheral via the
 * read-only observer channel (EE=0).
 */
int q8b_spmi_ext_readl(const struct q8b_spmi_io *io,
                       uint16_t apid,
                       uint8_t reg_off,
                       uint8_t *buf,
                       size_t len);

/*
 * Write 1..8 bytes starting at reg_off to an SPMI peripheral via its
 * pre-mapped RW channel slot physical address (q8b_spmi_chnl_pa(apid)).
 */
int q8b_spmi_ext_writel(const struct q8b_spmi_io *io,
                        uint64_t chnl_slot_pa,
                        uint8_t reg_off,
                        const uint8_t *buf,
                        size_t len);

#endif /* OS01_ARCH_AARCH64_Q8B_SPMI_H */
