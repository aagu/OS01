#ifndef ARCH_AARCH64_Q8B_XHCI_H
#define ARCH_AARCH64_Q8B_XHCI_H

#include <arch/aarch64/q8b_usb_profile.h>
#include <arch/aarch64/xhci_dma.h>
#include <core/bootinfo.h>
#include <stdint.h>

/* Arm SMMUv2 (MMU-500) NS global & stream mapping registers */
#define Q8B_SMMU_SCR0           0x0000U
#define Q8B_SMMU_SCR0_CLIENTPD  (1U << 0)
#define Q8B_SMMU_SCR0_USFCFG    (1U << 10)
#define Q8B_SMMU_IDR0           0x0020U
#define Q8B_SMMU_IDR0_EXIDS     (1U << 8)
#define Q8B_SMMU_IDR1           0x0024U
#define Q8B_SMMU_IDR1_PAGESIZE  (1U << 31)
#define Q8B_SMMU_IDR1_NUMPAGENDXB_SHIFT 28U
#define Q8B_SMMU_IDR1_NUMCB_MASK 0xFFU
#define Q8B_SMMU_SMR_BASE       0x0800U
#define Q8B_SMMU_SMR_VALID      (1U << 31)
#define Q8B_SMMU_S2CR_BASE      0x0C00U
#define Q8B_SMMU_S2CR_TYPE_SHIFT 16U
#define Q8B_SMMU_S2CR_TYPE_TRANS  0U
#define Q8B_SMMU_S2CR_TYPE_BYPASS 1U
#define Q8B_SMMU_S2CR_TYPE_FAULT  2U
#define Q8B_SMMU_S2CR_CBNDX_MASK  0xFFU
#define Q8B_SMMU_CB_SCTLR_M       (1U << 0)

struct q8b_smmu_io {
    void *ctx;
    int (*read32)(void *ctx, uint32_t offset, uint32_t *out);
};

int aarch64_q8b_xhci_prepare(const struct boot_context *boot);
int q8b_xhci_prepare_profile(const struct boot_context *boot,
                             const struct q8b_usb_profile *profile);
int q8b_xhci_validate_dma(const struct q8b_usb_profile *profile,
                          const struct q8b_smmu_io *io,
                          struct aarch64_xhci_dma_window *out);

const struct q8b_usb_profile *aarch64_q8b_xhci_prepared_profile(void);
int q8b_xhci_attach(const struct q8b_usb_profile *profile);

#endif /* ARCH_AARCH64_Q8B_XHCI_H */
