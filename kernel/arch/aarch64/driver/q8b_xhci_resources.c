/* kernel/arch/aarch64/driver/q8b_xhci_resources.c — Q8B MMIO pre-check & SMMU bypass validation */
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/q8b_xhci.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/mmu.h>
#include <memory/pmm.h>
#include <errno.h>
#include <log/log.h>
#include <stddef.h>
#include <stdint.h>

static const struct q8b_usb_profile *s_prepared_profile = NULL;

const struct q8b_usb_profile *aarch64_q8b_xhci_prepared_profile(void)
{
    return s_prepared_profile;
}

static bool q8b_uefi_type_allowed_for_mmio(uint32_t type)
{
    return type == AARCH64_UEFI_MEM_MMIO ||
           type == AARCH64_UEFI_MEM_MMIO_PORT_SPACE;
}

static int q8b_precheck_and_map_window(const struct aarch64_boot_mmio_ctx *mmio_ctx,
                                       uint64_t base, uint64_t size)
{
    if (!mmio_ctx || !mmio_ctx->mmap_ptr || !mmio_ctx->ttbr1_root || size == 0ULL)
        return -EINVAL;
    if (base > UINT64_MAX - size)
        return -EINVAL;

    const uint64_t blk_sz = (uint64_t)PAGE_2M_SIZE;
    const uint64_t blk_mask = (uint64_t)PAGE_2M_MASK;
    uint64_t map_start = base & blk_mask;
    uint64_t last_blk = (base + size - 1ULL) & blk_mask;
    if (last_blk > UINT64_MAX - blk_sz)
        return -EINVAL;
    uint64_t map_end = last_blk + blk_sz;
    if (map_start >= map_end || map_end > AARCH64_PT_PA_LIMIT)
        return -EINVAL;

    if (map_start < (uint64_t)AARCH64_BOOT_BLOCK_END &&
        map_end > (uint64_t)AARCH64_BOOT_BLOCK_BASE) {
        return -EFAULT;
    }

    for (uint32_t i = 0U; i < mmio_ctx->desc_count; i++) {
        struct aarch64_uefi_mem_desc desc;
        uint64_t desc_end = 0ULL;
        if (!aarch64_uefi_decode_desc(mmio_ctx->mmap_ptr, mmio_ctx->stride, i,
                                      &desc, &desc_end)) {
            return -EINVAL;
        }
        if (desc.num_pages == 0ULL)
            continue;
        if (desc.phys_start < map_end && desc_end > map_start) {
            if (!q8b_uefi_type_allowed_for_mmio(desc.type))
                return -EFAULT;
        }
    }

    return aarch64_boot_mmio_map(mmio_ctx, base, size);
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

    uint32_t scr0 = 0U;
    int rc = io->read32(io->ctx, Q8B_SMMU_SCR0, &scr0);
    if (rc != 0)
        return rc;
    if ((scr0 & Q8B_SMMU_SCR0_CLIENTPD) != 0U ||
        (scr0 & Q8B_SMMU_SCR0_USFCFG) == 0U) {
        return -EACCES;
    }

    uint32_t idr0 = 0U;
    rc = io->read32(io->ctx, Q8B_SMMU_IDR0, &idr0);
    if (rc != 0)
        return rc;
    if ((idr0 & Q8B_SMMU_IDR0_EXIDS) != 0U)
        return -ENOTSUP;

    uint32_t num_smrg = idr0 & 0xFFU;
    if (num_smrg == 0U || num_smrg > profile->smmu_max_readable_smrg)
        return -EACCES;

    uint32_t match_count = 0U;
    uint32_t match_idx = 0U;
    for (uint32_t g = 0U; g < num_smrg; g++) {
        uint32_t smr = 0U;
        rc = io->read32(io->ctx, Q8B_SMMU_SMR_BASE + g * 4U, &smr);
        if (rc != 0)
            return rc;
        if ((smr & Q8B_SMMU_SMR_VALID) == 0U)
            continue;

        uint16_t id = (uint16_t)(smr & 0x7FFFU);
        uint16_t mask = (uint16_t)((smr >> 16) & 0x7FFFU);
        uint16_t eff_mask = (uint16_t)(mask | profile->smmu_sid_mask);
        if ((profile->smmu_sid & ~eff_mask) == (id & ~eff_mask)) {
            match_count++;
            match_idx = g;
            if (match_count > 1U)
                return -EINVAL;
        }
    }

    if (match_count != 1U)
        return -ENODEV;

    uint32_t s2cr = 0U;
    rc = io->read32(io->ctx, Q8B_SMMU_S2CR_BASE + match_idx * 4U, &s2cr);
    if (rc != 0)
        return rc;
    uint32_t s2cr_type = (s2cr >> Q8B_SMMU_S2CR_TYPE_SHIFT) & 0x3U;
    if (s2cr_type == Q8B_SMMU_S2CR_TYPE_TRANS) {
        uint32_t idr1 = 0U;
        rc = io->read32(io->ctx, Q8B_SMMU_IDR1, &idr1);
        if (rc != 0)
            return rc;
        uint32_t pagesize = (idr1 & Q8B_SMMU_IDR1_PAGESIZE) ? 0x10000U : 0x1000U;
        uint32_t np_shift = ((idr1 >> Q8B_SMMU_IDR1_NUMPAGENDXB_SHIFT) & 0x7U) + 1U;
        uint32_t num_cb = idr1 & Q8B_SMMU_IDR1_NUMCB_MASK;
        uint32_t cbndx = s2cr & Q8B_SMMU_S2CR_CBNDX_MASK;
        if (cbndx >= num_cb)
            return -EACCES;
        uint64_t cb_off = ((uint64_t)1U << np_shift) * pagesize + (uint64_t)cbndx * pagesize;
        if (cb_off + 4ULL > profile->smmu_size)
            return -EACCES;
        uint32_t cb_sctlr = 0U;
        rc = io->read32(io->ctx, (uint32_t)cb_off, &cb_sctlr);
        if (rc != 0)
            return rc;
        if ((cb_sctlr & Q8B_SMMU_CB_SCTLR_M) != 0U)
            return -EACCES;
    } else if (s2cr_type != Q8B_SMMU_S2CR_TYPE_BYPASS) {
        return -EACCES;
    }

    uint64_t limit_pa = profile->dma_limit_pa;
    if (!profile->ac64_allowed && limit_pa > UINT64_C(0x100000000))
        limit_pa = UINT64_C(0x100000000);
    if (profile->dma_min_pa >= limit_pa)
        return -EINVAL;

    out->min_pa = profile->dma_min_pa;
    out->limit_pa = limit_pa;
    return 0;
}
