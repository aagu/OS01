/* kernel/arch/aarch64/driver/q8b_platform_res.c — shared Q8B MMIO & SMMUv2 helpers */
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/mmu.h>
#include <memory/pmm.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static bool q8b_uefi_type_allowed_for_mmio(uint32_t type)
{
    return type == AARCH64_UEFI_MEM_MMIO ||
           type == AARCH64_UEFI_MEM_MMIO_PORT_SPACE;
}

int q8b_precheck_and_map_window(const struct aarch64_boot_mmio_ctx *mmio_ctx,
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

int q8b_smmu_validate_stream(const struct q8b_smmu_io *io,
                             uint64_t smmu_size,
                             uint16_t max_readable_smrg,
                             uint16_t sid,
                             uint16_t sid_mask)
{
    if (!io || !io->read32)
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
    if (num_smrg == 0U || num_smrg > max_readable_smrg)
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
        uint16_t eff_mask = (uint16_t)(mask | sid_mask);
        if ((sid & ~eff_mask) == (id & ~eff_mask)) {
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
        if (cb_off + 4ULL > smmu_size)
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

    return 0;
}
