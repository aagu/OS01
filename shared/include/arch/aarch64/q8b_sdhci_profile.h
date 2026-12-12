#ifndef ARCH_AARCH64_Q8B_SDHCI_PROFILE_H
#define ARCH_AARCH64_Q8B_SDHCI_PROFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <arch/aarch64/q8b_usb_profile.h>

#define Q8B_SDHCI_PROFILE_ID_DRAGON_Q8B   1u
#define Q8B_SDHCI_BOOT_SOURCE_BASE        0x100u
#define Q8B_SDHCI_BOOT_SOURCE_DRAGON_Q8B  (Q8B_SDHCI_BOOT_SOURCE_BASE + Q8B_SDHCI_PROFILE_ID_DRAGON_Q8B)

#define Q8B_SDHCI_PROFILE_FLAG_QUALIFIED           ((uint32_t)(1u << 0))
#define Q8B_SDHCI_PROFILE_FLAG_DMA_QUALIFIED       ((uint32_t)(1u << 1))
#define Q8B_SDHCI_PROFILE_FLAG_PREFIX_IS_DEVPATH   ((uint32_t)(1u << 2))

struct q8b_sdhci_profile {
    uint32_t profile_id;
    struct q8b_smbios_id smbios;

    /* Expected UEFI DevicePath controller prefix and MSG_SD_DP SlotNumber */
    const uint8_t *uefi_prefix;
    size_t uefi_prefix_len;
    uint8_t sd_slot;

    /* Verified SDCC2 MMIO & Apps SMMU resources */
    uint64_t mmio_base;
    uint64_t mmio_size;
    uint64_t smmu_base;
    uint64_t smmu_size;
    uint16_t smmu_sid;
    uint16_t smmu_sid_mask;
    uint16_t smmu_max_readable_smrg;

    /* Verified SC8280XP GCC_SDCC2 clock & RPMh/cmd-db power resources */
    uint64_t gcc_sdcc2_base;
    uint64_t gcc_sdcc2_size;
    uint64_t rpmh_rsc_base;
    uint64_t rpmh_rsc_size;
    uint32_t rpmh_tcs_offset;
    uint64_t cmd_db_base;
    uint64_t cmd_db_size;
    uint32_t vmmc_mv;
    uint32_t vqmmc_mv;

    /* Verified DMA aperture (Phase 2 ADMA2) */
    uint64_t dma_min_pa;
    uint64_t dma_limit_pa;

    /* Default SD operating frequency (Hz) and qualification flags */
    uint32_t default_clock_hz;
    uint32_t flags;
    bool qualified;
    bool dma_qualified;
};

/* Read-only qualification table lookup. Returns NULL for ID 0 or unknown ID. */
static inline const struct q8b_sdhci_profile *q8b_sdhci_profile_lookup(uint32_t profile_id)
{
    /* Phase 0 hardware capture on Dragon Q8B:
     * - UEFI DevicePath: VenHw(d1531d41-3f80-4091-8d0a-541f59236d66) (no MSG_SD_DP)
     * - SDCC2 MMIO: 0x08804000, cap0=0x3629c8b2, ver=0x7202, mci_ver=0x10000072
     * - GCC_SDCC2 MMIO: 0x00114000 (cbcr=0x4221, cmd=0x0, cfg=0x207 = GPLL9 202MHz)
     * - RPMh apps_rsc DRV2: 0x18220000 (tcs_offset=0xd00), cmd-db: 0x80860000 (128 KiB)
     * - PMIC PM8350C: vmmc=vreg_l9c (ldoc9, 2960mV), vqmmc=vreg_l6c (ldoc6, 2960mV)
     * - Apps SMMU: smrg=1 smr=0x800004a0 s2cr=0x00000001 cbsctlr=0x0a9f00e0 (SCTLR.M=0) */
    static const uint8_t k_q8b_sdcc2_venhw_prefix[20] = {
        0x01u, 0x04u, 0x14u, 0x00u,
        0x41u, 0x1du, 0x53u, 0xd1u, 0x80u, 0x3fu, 0x91u, 0x40u,
        0x8du, 0x0au, 0x54u, 0x1fu, 0x59u, 0x23u, 0x6du, 0x66u
    };
    static const struct q8b_sdhci_profile k_q8b_sdhci_v1_profile = {
        .profile_id = Q8B_SDHCI_PROFILE_ID_DRAGON_Q8B,
        .smbios = Q8B_DRAGON_SMBIOS_ID_INIT,
        .uefi_prefix = k_q8b_sdcc2_venhw_prefix,
        .uefi_prefix_len = sizeof(k_q8b_sdcc2_venhw_prefix),
        .sd_slot = 0u,
        .mmio_base = UINT64_C(0x08804000),
        .mmio_size = UINT64_C(0x1000),
        .smmu_base = UINT64_C(0x15000000),
        .smmu_size = UINT64_C(0x100000),
        .smmu_sid = 0x04a0u,
        .smmu_sid_mask = 0x0000u,
        .smmu_max_readable_smrg = 162u,
        .gcc_sdcc2_base = UINT64_C(0x00114000),
        .gcc_sdcc2_size = UINT64_C(0x1000),
        .rpmh_rsc_base = UINT64_C(0x18220000),
        .rpmh_rsc_size = UINT64_C(0x10000),
        .rpmh_tcs_offset = 0x0D00u,
        .cmd_db_base = UINT64_C(0x80860000),
        .cmd_db_size = UINT64_C(0x20000),
        .vmmc_mv = 2960u,
        .vqmmc_mv = 2960u,
        .dma_min_pa = UINT64_C(0x80000000),
        .dma_limit_pa = UINT64_C(0xc80000000),
        .default_clock_hz = 50000000u,
        .flags = Q8B_SDHCI_PROFILE_FLAG_QUALIFIED |
                 Q8B_SDHCI_PROFILE_FLAG_DMA_QUALIFIED |
                 Q8B_SDHCI_PROFILE_FLAG_PREFIX_IS_DEVPATH,
        .qualified = true,
        .dma_qualified = true,
    };

    if (profile_id == Q8B_SDHCI_PROFILE_ID_DRAGON_Q8B)
        return &k_q8b_sdhci_v1_profile;
    return (const struct q8b_sdhci_profile *)0;
}

/* Match a bounded single-instance UEFI DevicePath against a Q8B SDHCI profile's
 * controller prefix, MSG_SD_DP (Type 0x03, SubType 0x1A, Length 5, SlotNumber),
 * and valid GPT Hard Drive node.
 * Returns:
 *   0           : qualified match with valid GPT HD node written to *hd_out
 *  -19 (-ENODEV): unqualified profile, non-matching prefix/SD node, or malformed path
 *  -22 (-EINVAL): target SDHCI route matched, but GPT HD node missing/invalid (blocks EBS) */
int q8b_sdhci_match_devpath(const struct q8b_sdhci_profile *profile,
                            const struct uefi_boot_devpath_view *view,
                            struct boot_device_info *hd_out);

#endif /* ARCH_AARCH64_Q8B_SDHCI_PROFILE_H */
