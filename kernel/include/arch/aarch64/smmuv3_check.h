/* kernel/include/arch/aarch64/smmuv3_check.h — ARM SMMUv3 bypass & IRQ quiesce check */
#ifndef OS01_AARCH64_SMMUV3_CHECK_H
#define OS01_AARCH64_SMMUV3_CHECK_H

#include <stdbool.h>
#include <stdint.h>

struct boot_context;

/* ARM SMMUv3 architectural register offsets (ARM IHI 0070) */
#define SMMUV3_IDR0             0x0000U
#define SMMUV3_IDR1             0x0004U
#define SMMUV3_CR0              0x0020U
#define SMMUV3_CR0ACK           0x0024U
#define SMMUV3_GBPA             0x0044U
#define SMMUV3_IRQ_CTRL         0x0050U
#define SMMUV3_IRQ_CTRLACK      0x0054U
#define SMMUV3_GERROR           0x0060U
#define SMMUV3_GERRORN          0x0064U
#define SMMUV3_STRTAB_BASE_CFG  0x0088U

/* SMMU_CR0 / SMMU_CR0ACK bits */
#define SMMUV3_CR0_SMMUEN       (1U << 0)
#define SMMUV3_CR0_PRIQEN       (1U << 1)
#define SMMUV3_CR0_EVTQEN       (1U << 2)
#define SMMUV3_CR0_CMDQEN       (1U << 3)
#define SMMUV3_CR0_ACTIVE_MASK  (SMMUV3_CR0_SMMUEN | SMMUV3_CR0_PRIQEN | \
                                 SMMUV3_CR0_EVTQEN | SMMUV3_CR0_CMDQEN)

/* SMMU_GBPA bits */
#define SMMUV3_GBPA_ABORT       (1U << 20)
#define SMMUV3_GBPA_UPDATE      (1U << 31)

/* SMMU_IRQ_CTRL / SMMU_IRQ_CTRLACK bits */
#define SMMUV3_IRQ_CTRL_GERROR  (1U << 0)
#define SMMUV3_IRQ_CTRL_PRI     (1U << 1)
#define SMMUV3_IRQ_CTRL_EVTQ    (1U << 2)
#define SMMUV3_IRQ_CTRL_ALL     (SMMUV3_IRQ_CTRL_GERROR | SMMUV3_IRQ_CTRL_PRI | \
                                 SMMUV3_IRQ_CTRL_EVTQ)

#define SMMUV3_MMIO_SIZE        UINT64_C(0x10000)

struct smmuv3_mmio_ops {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint32_t offset);
    void (*write32)(void *ctx, uint32_t offset, uint32_t value);
    void (*udelay)(void *ctx, uint32_t us);
};

struct smmuv3_check_status {
    uint32_t initial_cr0;
    uint32_t final_cr0;
    uint32_t initial_gbpa;
    uint32_t final_gbpa;
    uint32_t initial_irq_ctrl;
    uint32_t final_irq_ctrl;
    uint32_t initial_gerror_active;
    uint32_t final_gerror_active;
    bool     quiesced_irqs;
    bool     disabled_smmu;
    bool     cleared_gbpa_abort;
    bool     bypass_ok;
};

/* Inspect and enforce SMMUv3 bypass + zero IRQ storm on a single instance.
 * Returns 0 if the SMMU is confirmed in bypass mode with IRQs disabled,
 * -EINVAL on bad arguments, -EIO on dead MMIO (0xFFFFFFFF), or -ETIMEDOUT
 * if hardware fails to acknowledge CR0/IRQ_CTRL/GBPA updates. */
int smmuv3_quiesce_and_verify(const struct smmuv3_mmio_ops *ops,
                              struct smmuv3_check_status *out);

/* Stage-3 boot hook: map and verify/quiesce every ACPI IORT SMMUv3 node. */
int aarch64_smmuv3_prepare(const struct boot_context *boot);

/* Returns true if all discovered SMMUv3 instances passed bypass verification
 * (or if the platform has no SMMUv3 nodes). */
bool aarch64_smmuv3_bypass_verified(void);

/* Number of SMMUv3 instances inspected during boot. */
uint32_t aarch64_smmuv3_checked_count(void);

#endif /* OS01_AARCH64_SMMUV3_CHECK_H */
