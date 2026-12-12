/* kernel/arch/aarch64/driver/q8b_spmi.c — SC8280XP SPMI PMIC Arbiter v5 transport */
#include <arch/aarch64/q8b_spmi.h>
#include <errno.h>

static int q8b_spmi_poll_done(const struct q8b_spmi_io *io, uint64_t slot_pa)
{
    uint64_t deadline = io->now_ns ? (io->now_ns(io->ctx) + Q8B_SPMI_TIMEOUT_NS) : 0ULL;
    uint32_t st = 0U;

    for (uint32_t iter = 0U; iter < Q8B_SPMI_MAX_POLL_ITERS; ++iter) {
        st = io->read32(io->ctx, slot_pa + PMIC_ARB_CHNL_STATUS);
        if ((st & PMIC_ARB_STATUS_DONE) != 0U)
            break;
        if (io->now_ns && io->now_ns(io->ctx) >= deadline)
            break;
    }

    if ((st & PMIC_ARB_STATUS_DONE) == 0U)
        return -ETIMEDOUT;
    if ((st & PMIC_ARB_STATUS_ERR_MASK) != 0U)
        return -EIO;
    return 0;
}

int q8b_spmi_find_owned_apid(const struct q8b_spmi_io *io,
                             uint16_t target_ppid,
                             uint8_t owner_ee,
                             uint16_t *apid_out)
{
    if (!io || !io->read32 || !apid_out)
        return -EINVAL;

    uint32_t ver = io->read32(io->ctx, Q8B_SPMI_CORE_BASE + PMIC_ARB_VERSION_OFF);
    if (ver < PMIC_ARB_VERSION_V5_MIN || ver >= PMIC_ARB_VERSION_V7_MIN)
        return -ENOTSUP;

    uint32_t feat = io->read32(io->ctx, Q8B_SPMI_CORE_BASE + PMIC_ARB_FEATURES_OFF);
    uint32_t count = feat & PMIC_ARB_PERIPH_COUNT_MASK;
    if (count == 0U || count > PMIC_ARB_MAX_APIDS_V5)
        count = PMIC_ARB_MAX_APIDS_V5;

    bool found = false;
    uint16_t best_apid = 0U;
    uint32_t best_irq_owner = 0U;

    for (uint32_t apid = 0U; apid < count; ++apid) {
        uint32_t map = io->read32(io->ctx,
                                  Q8B_SPMI_CORE_BASE + PMIC_ARB_APID_MAP_BASE + apid * 4U);
        uint16_t ppid = (uint16_t)((map >> 8) & PMIC_ARB_PPID_MASK);
        if (ppid != target_ppid)
            continue;

        uint32_t owner_raw = io->read32(io->ctx,
                                        Q8B_SPMI_CNFG_BASE + PMIC_ARB_OWNER_TABLE_BASE + apid * 4U);
        uint8_t ee = (uint8_t)(owner_raw & PMIC_ARB_OWNER_EE_MASK);
        if (ee != owner_ee)
            continue;

        uint32_t irq_owner = (map >> 24) & 1U;
        if (!found || irq_owner > best_irq_owner ||
            (irq_owner == best_irq_owner && apid >= best_apid)) {
            found = true;
            best_apid = (uint16_t)apid;
            best_irq_owner = irq_owner;
        }
    }

    if (!found)
        return -ENODEV;

    *apid_out = best_apid;
    return 0;
}

int q8b_spmi_ext_readl(const struct q8b_spmi_io *io,
                       uint16_t apid,
                       uint8_t reg_off,
                       uint8_t *buf,
                       size_t len)
{
    if (!io || !io->read32 || !io->write32 || !buf || len == 0U || len > 8U)
        return -EINVAL;
    if (apid >= PMIC_ARB_MAX_APIDS_V5)
        return -EINVAL;

    uint64_t slot_pa = Q8B_SPMI_OBSRVR_BASE + (uint64_t)apid * PMIC_ARB_OBSRVR_STRIDE_V5;
    uint32_t cmd = q8b_spmi_fmt_cmd_v2(PMIC_ARB_OP_EXT_READL, reg_off, (uint8_t)len);
    io->write32(io->ctx, slot_pa + PMIC_ARB_CHNL_CMD, cmd);

    int rc = q8b_spmi_poll_done(io, slot_pa);
    if (rc != 0)
        return rc;

    uint32_t r0 = io->read32(io->ctx, slot_pa + PMIC_ARB_CHNL_RDATA0);
    for (size_t i = 0; i < len && i < 4U; ++i)
        buf[i] = (uint8_t)((r0 >> (i * 8U)) & 0xFFU);

    if (len > 4U) {
        uint32_t r1 = io->read32(io->ctx, slot_pa + PMIC_ARB_CHNL_RDATA1);
        for (size_t i = 4U; i < len; ++i)
            buf[i] = (uint8_t)((r1 >> ((i - 4U) * 8U)) & 0xFFU);
    }

    return 0;
}

int q8b_spmi_ext_writel(const struct q8b_spmi_io *io,
                        uint64_t chnl_slot_pa,
                        uint8_t reg_off,
                        const uint8_t *buf,
                        size_t len)
{
    if (!io || !io->read32 || !io->write32 || !buf || len == 0U || len > 8U)
        return -EINVAL;
    if (chnl_slot_pa == 0ULL)
        return -EINVAL;

    uint32_t w0 = 0U;
    for (size_t i = 0; i < len && i < 4U; ++i)
        w0 |= ((uint32_t)buf[i]) << (i * 8U);
    io->write32(io->ctx, chnl_slot_pa + PMIC_ARB_CHNL_WDATA0, w0);

    if (len > 4U) {
        uint32_t w1 = 0U;
        for (size_t i = 4U; i < len; ++i)
            w1 |= ((uint32_t)buf[i]) << ((i - 4U) * 8U);
        io->write32(io->ctx, chnl_slot_pa + PMIC_ARB_CHNL_WDATA1, w1);
    }

    uint32_t cmd = q8b_spmi_fmt_cmd_v2(PMIC_ARB_OP_EXT_WRITEL, reg_off, (uint8_t)len);
    io->write32(io->ctx, chnl_slot_pa + PMIC_ARB_CHNL_CMD, cmd);

    return q8b_spmi_poll_done(io, chnl_slot_pa);
}
