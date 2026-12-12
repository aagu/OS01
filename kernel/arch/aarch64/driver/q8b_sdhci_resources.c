/* kernel/arch/aarch64/driver/q8b_sdhci_resources.c — Q8B SDCC2 MMIO pre-check & mapping */
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/q8b_sdhci.h>
#include <errno.h>
#include <log/log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static const struct q8b_sdhci_profile *s_prepared_profile = NULL;
static bool s_smmu_mapped = false;

const struct q8b_sdhci_profile *aarch64_q8b_sdhci_prepared_profile(void)
{
    return s_prepared_profile;
}

bool aarch64_q8b_sdhci_smmu_mapped(void)
{
    return s_smmu_mapped;
}

int q8b_sdhci_prepare_profile(const struct boot_context *boot,
                              const struct q8b_sdhci_profile *profile)
{
    s_prepared_profile = NULL;
    s_smmu_mapped = false;

    if (!boot || !profile || profile->profile_id == 0U)
        return -EINVAL;
    if (profile->mmio_size < 0x1000ULL)
        return -EINVAL;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(boot, &mmio_ctx);
    if (rc != 0)
        return rc;

    rc = q8b_precheck_and_map_window(&mmio_ctx,
                                     profile->mmio_base,
                                     profile->mmio_size);
    if (rc != 0)
        return rc;

    if (profile->dma_qualified && profile->smmu_size > 0ULL) {
        int smmu_rc = q8b_precheck_and_map_window(&mmio_ctx,
                                                  profile->smmu_base,
                                                  profile->smmu_size);
        if (smmu_rc == 0) {
            s_smmu_mapped = true;
        } else {
            log_warn("[q8b-sdhci] Apps SMMU map failed (rc=%d), staying in PIO\n",
                     smmu_rc);
            s_smmu_mapped = false;
        }
    }

    s_prepared_profile = profile;
    return 0;
}

int aarch64_q8b_sdhci_prepare(const struct boot_context *boot)
{
    s_prepared_profile = NULL;
    s_smmu_mapped = false;

    const struct boot_q8b_sdhci_info *q8b = NULL;
    if (!boot || !boot_context_valid(boot))
        return -EINVAL;
    if ((boot->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return 0;

    const void *ext_base = (const void *)(uintptr_t)boot->ext.phys;
    if (!boot_ext_validate_stream(ext_base, boot->ext.size)) {
        log_err("[q8b-sdhci] corrupt boot_ext stream\n");
        return -EINVAL;
    }

    uint32_t count = boot_ext_count(ext_base, boot->ext.size, BOOT_EXT_A64_Q8B_SDHCI);
    if (count == 0u)
        return 0;

    if (aarch64_q8b_sdhci_handoff_valid(boot, ext_base, &q8b) != BOOT_EXT_OK || !q8b) {
        log_err("[q8b-sdhci] invalid Q8B SDHCI boot_ext record\n");
        return -EINVAL;
    }

    const struct q8b_sdhci_profile *profile = q8b_sdhci_profile_lookup(q8b->profile_id);
    if (!profile) {
        log_warn("[q8b-sdhci] unknown profile_id=%u, skipping\n",
                 (unsigned)q8b->profile_id);
        return -ENODEV;
    }

    int rc = q8b_sdhci_prepare_profile(boot, profile);
    if (rc != 0) {
        log_warn("[q8b-sdhci] resource precheck/map failed (rc=%d)\n", rc);
    }
    return rc;
}
