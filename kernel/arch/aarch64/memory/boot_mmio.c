/* kernel/arch/aarch64/memory/boot_mmio.c — M0 UEFI RAM/BootBlock validation & 2 MiB Device mapping */
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/boot_direct_map.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/handoff_layout.h>
#include <arch/aarch64/page_table.h>
#include <arch/aarch64/uefi_memory_map.h>
#include <arch/mmu.h>
#include <kasan/kasan.h>
#include <memory/pmm.h>
#include <errno.h>
#include <log/log.h>
#include <stddef.h>

int aarch64_boot_mmio_ctx_init(const struct boot_context *boot,
                               struct aarch64_boot_mmio_ctx *out)
{
    if (!out)
        return -EINVAL;
    *out = (struct aarch64_boot_mmio_ctx){0};

    if (!boot_context_valid(boot) ||
        (boot->flags & BOOT_CONTEXT_HAS_MEMORY_MAP) == 0U ||
        boot->memory.format != BOOT_MEMORY_FORMAT_UEFI_RAW ||
        boot->memory.entries == 0U ||
        boot->memory.entry_size < AARCH64_UEFI_MEM_DESC_MIN_SIZE ||
        boot->memory.entry_count == 0U) {
        return -EINVAL;
    }

    uint32_t stride = boot->memory.entry_size;
    uint32_t desc_count = boot->memory.entry_count;
    if ((uint64_t)desc_count > UINT64_MAX / stride)
        return -EINVAL;
    uint64_t map_bytes = (uint64_t)desc_count * stride;
    if (boot->memory.entries > UINT64_MAX - map_bytes)
        return -EINVAL;
    uint64_t uefi_map_end = boot->memory.entries + map_bytes;
    if (uefi_map_end > (uint64_t)AARCH64_BOOT_MAP_END ||
        (boot->memory.entries < (uint64_t)AARCH64_BOOT_BLOCK_END &&
         uefi_map_end > (uint64_t)AARCH64_BOOT_BLOCK_BASE)) {
        return -EINVAL;
    }

    uint64_t ttbr_raw = aarch64_read_ttbr1();
    uint64_t root_pa = ttbr_raw & AARCH64_TTBR_BASE_MASK;
    uint64_t *ttbr1_root = (uint64_t *)(uintptr_t)(ARCH_PAGE_OFFSET + root_pa);
    if (!ttbr1_root)
        return -EIO;

    uint64_t mmap_va = boot->memory.entries;
#ifndef OS01_HOST_TEST
    if (mmap_va < (uint64_t)ARCH_PAGE_OFFSET)
        mmap_va += (uint64_t)ARCH_PAGE_OFFSET;
#endif
    out->mmap_ptr = (const void *)(uintptr_t)mmap_va;
    out->stride = stride;
    out->desc_count = desc_count;
    out->ttbr1_root = ttbr1_root;
    return 0;
}

/* Undo the blocks a failed pre-map call installed: only slots whose
 * current descriptor is exactly the (pa, perm) pair this call writes
 * are unmapped, so a pre-existing identical mapping from a prior
 * attempt is removed too (it carries no PCI-side record and would
 * otherwise block the Device window split), while any other content is
 * left untouched. */
static void boot_mmio_rollback_created(const struct aarch64_boot_mmio_ctx *ctx,
                                       uint64_t map_start, uint64_t blocks_done,
                                       bool normal_nc)
{
    const uint32_t perm = normal_nc
                              ? (AARCH64_PT_KERNEL_RW | AARCH64_PT_NORMAL_NC)
                              : (AARCH64_PT_KERNEL_RW | AARCH64_PT_DEVICE);
    for (uint64_t j = 0; j < blocks_done; j++) {
        uint64_t blk_pa = map_start + j * (uint64_t)PAGE_2M_SIZE;
        uint64_t va = ARCH_PAGE_OFFSET + blk_pa;
        uint64_t pa = 0;
        uint32_t p = 0;
        if (aarch64_pt_query_2m_block(ctx->ttbr1_root, va, &pa, &p) == AARCH64_PT_OK &&
            pa == blk_pa && p == perm) {
            (void)aarch64_pt_unmap_2m_block(ctx->ttbr1_root, va, NULL);
        }
    }
}

/* Shared per-2 MiB-block body for the Device and Normal-NC pre-map
 * entry points.  Every block is validated against the UEFI RAM map
 * (MMIO must not shadow RAM) and ensured idempotently at the direct-map
 * VA (ARCH_PAGE_OFFSET + pa).
 *
 * Rollback is Normal-NC only: the NC record drives the MMIO32 window
 * split, so record-less leftovers would block later Device mappings of
 * the same window.  The Device path keeps its established
 * partial-keep semantics (pinned by case_ram_pa_limit_and_partial_
 * conflict: blocks validated before the failing one stay mapped). */
static int boot_mmio_map_blocks(const struct aarch64_boot_mmio_ctx *ctx,
                                uint64_t base, uint64_t size, bool normal_nc)
{
    if (!ctx || !ctx->mmap_ptr || !ctx->ttbr1_root || size == 0ULL)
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

    uint64_t done = 0;
    for (uint64_t blk_pa = map_start; blk_pa < map_end; blk_pa += blk_sz) {
        int ov = aarch64_uefi_range_overlaps_ram(
            ctx->mmap_ptr, ctx->stride, ctx->desc_count, blk_pa, blk_pa + blk_sz);
        if (ov != 0) {
            if (normal_nc)
                boot_mmio_rollback_created(ctx, map_start, done, normal_nc);
            return -EFAULT;
        }
        if (kasan_shadow_prepare((uintptr_t)ARCH_PAGE_OFFSET + blk_pa,
                                 PAGE_2M_SIZE) != 0) {
            if (normal_nc)
                boot_mmio_rollback_created(ctx, map_start, done, normal_nc);
            return -ENOMEM;
        }
        int mrc = normal_nc
                      ? aarch64_pt_ensure_normal_nc_2m(ctx->ttbr1_root,
                                                       ARCH_PAGE_OFFSET + blk_pa, blk_pa)
                      : aarch64_pt_ensure_device_2m(ctx->ttbr1_root,
                                                    ARCH_PAGE_OFFSET + blk_pa, blk_pa);
        if (mrc != AARCH64_PT_OK) {
            if (normal_nc)
                boot_mmio_rollback_created(ctx, map_start, done, normal_nc);
            return -ENOMEM;
        }
        done++;
    }
    return 0;
}

int aarch64_boot_mmio_map(const struct aarch64_boot_mmio_ctx *ctx,
                          uint64_t base, uint64_t size)
{
    return boot_mmio_map_blocks(ctx, base, size, false);
}

/* Normal-NC variant for framebuffer VRAM pre-mapping (write-combining):
 * identical validation and block granularity, only the MAIR attribute
 * index differs.  Callers must carve the range out of any overlapping
 * Device window (see the PCIe MMIO32 pre-map split) so one PA never has
 * two live mappings. */
int aarch64_boot_mmio_map_nc(const struct aarch64_boot_mmio_ctx *ctx,
                             uint64_t base, uint64_t size)
{
    return boot_mmio_map_blocks(ctx, base, size, true);
}
