/* kernel/arch/aarch64/driver/q8b_xhci_resources.c — Q8B xHCI MMIO pre-check & DMA validation */
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/q8b_xhci.h>
#include <errno.h>
#include <log/log.h>
#include <stddef.h>
#include <stdint.h>

static const struct q8b_usb_profile *s_prepared_profile = NULL;

const struct q8b_usb_profile *aarch64_q8b_xhci_prepared_profile(void)
{
    return s_prepared_profile;
}

int q8b_xhci_prepare_profile(const struct boot_context *boot,
                             const struct q8b_usb_profile *profile)
{
    s_prepared_profile = NULL;

    if (!boot || !profile || profile->profile_id == 0U)
        return -EINVAL;
    if (profile->xhci_mmio_size < 0x8000ULL || profile->dwc3_mmio_size == 0ULL)
        return -EINVAL;

    struct aarch64_boot_mmio_ctx mmio_ctx;
    int rc = aarch64_boot_mmio_ctx_init(boot, &mmio_ctx);
    if (rc != 0)
        return rc;

    rc = q8b_precheck_and_map_window(&mmio_ctx,
                                     profile->xhci_mmio_base,
                                     profile->xhci_mmio_size);
    if (rc != 0)
        return rc;

    rc = q8b_precheck_and_map_window(&mmio_ctx,
                                     profile->dwc3_mmio_base,
                                     profile->dwc3_mmio_size);
    if (rc != 0)
        return rc;

    if (profile->smmu_size > 0ULL) {
        rc = q8b_precheck_and_map_window(&mmio_ctx,
                                         profile->smmu_base,
                                         profile->smmu_size);
        if (rc != 0)
            return rc;
    }

    s_prepared_profile = profile;
    return 0;
}

int aarch64_q8b_xhci_prepare(const struct boot_context *boot)
{
    s_prepared_profile = NULL;
    const struct boot_q8b_usb_info *q8b = NULL;
    if (!boot || !boot_context_valid(boot))
        return -EINVAL;
    if ((boot->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return 0;
    const void *ext_base = (const void *)(uintptr_t)boot->ext.phys;
    if (!boot_ext_validate_stream(ext_base, boot->ext.size)) {
        log_err("[q8b-xhci] corrupt boot_ext stream\n");
        return -EINVAL;
    }
    uint32_t q8b_count = boot_ext_count(ext_base, boot->ext.size, BOOT_EXT_A64_Q8B_USB);
    if (q8b_count == 0u)
        return 0;
    if (aarch64_q8b_usb_handoff_valid(boot, ext_base, &q8b) != BOOT_EXT_OK || !q8b) {
        log_err("[q8b-xhci] invalid Q8B USB boot_ext record\n");
        return -EINVAL;
    }

    const struct q8b_usb_profile *profile = q8b_usb_profile_lookup(q8b->profile_id);
    if (!profile) {
        log_warn("[q8b-xhci] unknown profile_id=%u, skipping\n",
                 (unsigned)q8b->profile_id);
        return -ENODEV;
    }

    int rc = q8b_xhci_prepare_profile(boot, profile);
    if (rc != 0) {
        log_warn("[q8b-xhci] resource precheck/map failed (rc=%d)\n", rc);
    }
    return rc;
}

int q8b_xhci_validate_dma(const struct q8b_usb_profile *profile,
                          const struct q8b_smmu_io *io,
                          struct aarch64_xhci_dma_window *out)
{
    if (!profile || !io || !io->read32 || !out)
        return -EINVAL;
    *out = (struct aarch64_xhci_dma_window){0};

    if (profile->dma_min_pa >= profile->dma_limit_pa)
        return -EINVAL;

    int rc = q8b_smmu_validate_stream(io,
                                      profile->smmu_size,
                                      profile->smmu_max_readable_smrg,
                                      profile->smmu_sid,
                                      profile->smmu_sid_mask);
    if (rc != 0)
        return rc;

    uint64_t limit_pa = profile->dma_limit_pa;
    if (!profile->ac64_allowed && limit_pa > UINT64_C(0x100000000))
        limit_pa = UINT64_C(0x100000000);
    if (profile->dma_min_pa >= limit_pa)
        return -EINVAL;

    out->min_pa = profile->dma_min_pa;
    out->limit_pa = limit_pa;
    return 0;
}
