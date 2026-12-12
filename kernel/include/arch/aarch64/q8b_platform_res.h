#ifndef ARCH_AARCH64_Q8B_PLATFORM_RES_H
#define ARCH_AARCH64_Q8B_PLATFORM_RES_H

#include <arch/aarch64/boot_mmio.h>
#include <stdint.h>

/* Arm SMMUv2 (MMU-500) NS global & stream mapping registers */
#define Q8B_SMMU_SCR0                    0x0000U
#define Q8B_SMMU_SCR0_CLIENTPD           (1U << 0)
#define Q8B_SMMU_SCR0_USFCFG             (1U << 10)
#define Q8B_SMMU_IDR0                    0x0020U
#define Q8B_SMMU_IDR0_EXIDS              (1U << 8)
#define Q8B_SMMU_IDR1                    0x0024U
#define Q8B_SMMU_IDR1_PAGESIZE           (1U << 31)
#define Q8B_SMMU_IDR1_NUMPAGENDXB_SHIFT  28U
#define Q8B_SMMU_IDR1_NUMCB_MASK         0xFFU
#define Q8B_SMMU_SMR_BASE                0x0800U
#define Q8B_SMMU_SMR_VALID               (1U << 31)
#define Q8B_SMMU_S2CR_BASE               0x0C00U
#define Q8B_SMMU_S2CR_TYPE_SHIFT         16U
#define Q8B_SMMU_S2CR_TYPE_TRANS         0U
#define Q8B_SMMU_S2CR_TYPE_BYPASS        1U
#define Q8B_SMMU_S2CR_TYPE_FAULT         2U
#define Q8B_SMMU_S2CR_CBNDX_MASK         0xFFU
#define Q8B_SMMU_CB_SCTLR_M              (1U << 0)

struct q8b_smmu_io {
    void *ctx;
    int (*read32)(void *ctx, uint32_t offset, uint32_t *out);
};

/*
 * Verify that the 2 MiB-aligned MMIO envelope [base, base + size) does not
 * overlap the kernel boot block or any non-MMIO UEFI memory map descriptor,
 * then map it via aarch64_boot_mmio_map().
 */
int q8b_precheck_and_map_window(const struct aarch64_boot_mmio_ctx *mmio_ctx,
                                uint64_t base, uint64_t size);

/*
 * Validate that an Arm SMMUv2 stream ID (sid / sid_mask) is either bypassed
 * (S2CR.TYPE == BYPASS) or mapped to a translation context bank with stage-1
 * disabled (S2CR.TYPE == TRANS && CB_SCTLR.M == 0).
 */
int q8b_smmu_validate_stream(const struct q8b_smmu_io *io,
                             uint64_t smmu_size,
                             uint16_t max_readable_smrg,
                             uint16_t sid,
                             uint16_t sid_mask);

#endif /* ARCH_AARCH64_Q8B_PLATFORM_RES_H */
