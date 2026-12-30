/* kernel/arch/aarch64/driver/smmuv3_check.c — ARM SMMUv3 bypass & IRQ quiesce check
 *
 * Ensures that after UEFI ExitBootServices(), any ACPI IORT SMMUv3 instance
 * (e.g., Orange Pi 6 Plus / Sky1 PCIe SMMUv3 @ 0x0B010000 and MMHub SMMUv3
 * @ 0x0B1B0000) has:
 *   1. All SMMUv3 interrupts disabled (SMMU_IRQ_CTRL == 0) to prevent
 *      firmware-induced event queue interrupt storms;
 *   2. Translation & queues disabled (SMMU_CR0 & 0xF == 0);
 *   3. Global Bypass Attribute set to pass-through (SMMU_GBPA.ABORT == 0);
 *   4. Any latched GERROR bits acknowledged cleanly.
 */
#include <arch/aarch64/smmuv3_check.h>
#include <errno.h>
#include <log/log.h>
#include <stddef.h>
#include <string.h>

#ifndef OS01_HOST_TEST
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/identity.h>
#include <arch/io.h>
#include <arch/mmu.h>
#include <core/bootinfo.h>
#include <time/delay.h>
#endif

#define SMMUV3_ACK_TIMEOUT_US   10000U
#define SMMUV3_ACK_STEP_US      10U

static bool     s_smmuv3_bypass_ok = true;
static uint32_t s_smmuv3_checked_count = 0U;

static void smmu_delay(const struct smmuv3_mmio_ops *ops, uint32_t us)
{
    if (ops->udelay) {
        ops->udelay(ops->ctx, us);
    }
}

static int smmu_poll_eq(const struct smmuv3_mmio_ops *ops, uint32_t reg,
                        uint32_t mask, uint32_t expected)
{
    for (uint32_t waited = 0U; waited <= SMMUV3_ACK_TIMEOUT_US; waited += SMMUV3_ACK_STEP_US) {
        uint32_t val = ops->read32(ops->ctx, reg);
        if (val == 0xFFFFFFFFU) {
            return -EIO;
        }
        if ((val & mask) == expected) {
            return 0;
        }
        smmu_delay(ops, SMMUV3_ACK_STEP_US);
    }
    return -ETIMEDOUT;
}

int smmuv3_quiesce_and_verify(const struct smmuv3_mmio_ops *ops,
                              struct smmuv3_check_status *out)
{
    if (!ops || !ops->read32 || !ops->write32) {
        return -EINVAL;
    }

    struct smmuv3_check_status st;
    memset(&st, 0, sizeof(st));

    uint32_t cr0 = ops->read32(ops->ctx, SMMUV3_CR0);
    uint32_t gbpa = ops->read32(ops->ctx, SMMUV3_GBPA);
    uint32_t irq_ctrl = ops->read32(ops->ctx, SMMUV3_IRQ_CTRL);
    uint32_t gerr = ops->read32(ops->ctx, SMMUV3_GERROR);
    uint32_t gerrn = ops->read32(ops->ctx, SMMUV3_GERRORN);

    if (cr0 == 0xFFFFFFFFU && gbpa == 0xFFFFFFFFU && irq_ctrl == 0xFFFFFFFFU) {
        if (out) {
            *out = st;
        }
        return -EIO;
    }

    st.initial_cr0 = cr0;
    st.initial_gbpa = gbpa;
    st.initial_irq_ctrl = irq_ctrl;
    st.initial_gerror_active = gerr ^ gerrn;

    /* Step 1: Quiesce all SMMUv3 IRQs to eliminate any event/gerror storm. */
    if ((irq_ctrl & SMMUV3_IRQ_CTRL_ALL) != 0U) {
        ops->write32(ops->ctx, SMMUV3_IRQ_CTRL, irq_ctrl & ~SMMUV3_IRQ_CTRL_ALL);
        int rc = smmu_poll_eq(ops, SMMUV3_IRQ_CTRLACK, SMMUV3_IRQ_CTRL_ALL, 0U);
        if (rc != 0) {
            st.final_cr0 = ops->read32(ops->ctx, SMMUV3_CR0ACK);
            st.final_gbpa = ops->read32(ops->ctx, SMMUV3_GBPA);
            st.final_irq_ctrl = ops->read32(ops->ctx, SMMUV3_IRQ_CTRLACK);
            st.final_gerror_active = ops->read32(ops->ctx, SMMUV3_GERROR) ^
                                     ops->read32(ops->ctx, SMMUV3_GERRORN);
            if (out) {
                *out = st;
            }
            return rc;
        }
        st.quiesced_irqs = true;
    }

    /* Step 2: Ensure SMMUEN and all queues (CMDQ/EVTQ/PRIQ) are disabled. */
    if ((cr0 & SMMUV3_CR0_ACTIVE_MASK) != 0U) {
        ops->write32(ops->ctx, SMMUV3_CR0, cr0 & ~SMMUV3_CR0_ACTIVE_MASK);
        int rc = smmu_poll_eq(ops, SMMUV3_CR0ACK, SMMUV3_CR0_ACTIVE_MASK, 0U);
        if (rc != 0) {
            st.final_cr0 = ops->read32(ops->ctx, SMMUV3_CR0ACK);
            st.final_gbpa = ops->read32(ops->ctx, SMMUV3_GBPA);
            st.final_irq_ctrl = ops->read32(ops->ctx, SMMUV3_IRQ_CTRLACK);
            st.final_gerror_active = ops->read32(ops->ctx, SMMUV3_GERROR) ^
                                     ops->read32(ops->ctx, SMMUV3_GERRORN);
            if (out) {
                *out = st;
            }
            return rc;
        }
        st.disabled_smmu = true;
    }

    /* Step 3: Ensure GBPA.ABORT is cleared so disabled SMMU passes DMA through. */
    if ((gbpa & SMMUV3_GBPA_ABORT) != 0U) {
        uint32_t new_gbpa = (gbpa & ~SMMUV3_GBPA_ABORT) | SMMUV3_GBPA_UPDATE;
        ops->write32(ops->ctx, SMMUV3_GBPA, new_gbpa);
        int rc = smmu_poll_eq(ops, SMMUV3_GBPA, SMMUV3_GBPA_UPDATE, 0U);
        if (rc != 0) {
            st.final_cr0 = ops->read32(ops->ctx, SMMUV3_CR0ACK);
            st.final_gbpa = ops->read32(ops->ctx, SMMUV3_GBPA);
            st.final_irq_ctrl = ops->read32(ops->ctx, SMMUV3_IRQ_CTRLACK);
            st.final_gerror_active = ops->read32(ops->ctx, SMMUV3_GERROR) ^
                                     ops->read32(ops->ctx, SMMUV3_GERRORN);
            if (out) {
                *out = st;
            }
            return rc;
        }
        st.cleared_gbpa_abort = true;
    }

    /* Step 4: Acknowledge any latched GERROR bits so status is clean. */
    gerr = ops->read32(ops->ctx, SMMUV3_GERROR);
    gerrn = ops->read32(ops->ctx, SMMUV3_GERRORN);
    if ((gerr ^ gerrn) != 0U) {
        ops->write32(ops->ctx, SMMUV3_GERRORN, gerr);
    }

    st.final_cr0 = ops->read32(ops->ctx, SMMUV3_CR0ACK);
    st.final_gbpa = ops->read32(ops->ctx, SMMUV3_GBPA);
    st.final_irq_ctrl = ops->read32(ops->ctx, SMMUV3_IRQ_CTRLACK);
    st.final_gerror_active = ops->read32(ops->ctx, SMMUV3_GERROR) ^
                             ops->read32(ops->ctx, SMMUV3_GERRORN);

    st.bypass_ok = ((st.final_cr0 & SMMUV3_CR0_ACTIVE_MASK) == 0U) &&
                   ((st.final_gbpa & SMMUV3_GBPA_ABORT) == 0U) &&
                   ((st.final_irq_ctrl & SMMUV3_IRQ_CTRL_ALL) == 0U);

    if (out) {
        *out = st;
    }
    return st.bypass_ok ? 0 : -EIO;
}

bool aarch64_smmuv3_bypass_verified(void)
{
    return s_smmuv3_bypass_ok;
}

uint32_t aarch64_smmuv3_checked_count(void)
{
    return s_smmuv3_checked_count;
}

#ifndef OS01_HOST_TEST

static uint32_t smmu_hw_read32(void *ctx, uint32_t off)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
    return arch_readl(base + off);
}

static void smmu_hw_write32(void *ctx, uint32_t off, uint32_t val)
{
    volatile uint8_t *base = (volatile uint8_t *)ctx;
    arch_writel(base + off, val);
}

static void smmu_hw_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    udelay(us);
}

int aarch64_smmuv3_prepare(const struct boot_context *boot)
{
    s_smmuv3_bypass_ok = true;
    s_smmuv3_checked_count = 0U;

    uint32_t count = dtb_smmuv3_count();
    if (count == 0U) {
        return 0;
    }
    if (!boot || !boot_context_valid(boot)) {
        s_smmuv3_bypass_ok = false;
        return -EINVAL;
    }

    struct aarch64_boot_mmio_ctx mmio_ctx;
    if (aarch64_boot_mmio_ctx_init(boot, &mmio_ctx) != 0) {
        log_warn("[smmuv3] invalid UEFI memmap, skipping SMMUv3 bypass check\n");
        s_smmuv3_bypass_ok = false;
        return -EINVAL;
    }

    int first_err = 0;
    for (uint32_t i = 0U; i < count; i++) {
        uint64_t base = dtb_smmuv3_base(i);
        if (base == 0ULL) {
            continue;
        }
        int mrc = aarch64_boot_mmio_map(&mmio_ctx, base, SMMUV3_MMIO_SIZE);
        if (mrc != 0) {
            log_warn("[smmuv3] #%u @ %lx map failed (rc=%d)\n",
                     (unsigned int)i, (unsigned long)base, mrc);
            s_smmuv3_bypass_ok = false;
            if (first_err == 0) {
                first_err = mrc;
            }
            continue;
        }
        __asm__ __volatile__("dsb sy\n\tisb" ::: "memory");

        struct smmuv3_mmio_ops ops = {
            .ctx = (void *)(uintptr_t)(ARCH_PAGE_OFFSET + base),
            .read32 = smmu_hw_read32,
            .write32 = smmu_hw_write32,
            .udelay = smmu_hw_udelay,
        };
        struct smmuv3_check_status st;
        int rc = smmuv3_quiesce_and_verify(&ops, &st);
        s_smmuv3_checked_count++;
        if (rc == 0) {
            log_info("[smmuv3] #%u @ %lx bypass=ok cr0=%x->%x gbpa=%x->%x irq=%x->%x gerr=%x\n",
                     (unsigned int)i, (unsigned long)base,
                     st.initial_cr0, st.final_cr0,
                     st.initial_gbpa, st.final_gbpa,
                     st.initial_irq_ctrl, st.final_irq_ctrl,
                     st.initial_gerror_active);
        } else {
            log_warn("[smmuv3] #%u @ %lx bypass check FAILED (rc=%d cr0=%x gbpa=%x irq=%x)\n",
                     (unsigned int)i, (unsigned long)base, rc,
                     st.final_cr0, st.final_gbpa, st.final_irq_ctrl);
            s_smmuv3_bypass_ok = false;
            if (first_err == 0) {
                first_err = rc;
            }
        }
    }

    return first_err;
}

#else

int aarch64_smmuv3_prepare(const struct boot_context *boot)
{
    (void)boot;
    return 0;
}

#endif /* !OS01_HOST_TEST */
