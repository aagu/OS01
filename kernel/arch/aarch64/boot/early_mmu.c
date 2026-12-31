#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/device_window.h>
#include <arch/aarch64/early_mmu.h>
#include <arch/aarch64/vmm_backend.h>
#ifndef OS01_HOST_TEST
#include <arch/aarch64/boot_percpu.h>
#endif

__attribute__((section(".boot.text.early_mmu")))
bool aarch64_boot_handoff_span_valid(uint64_t pa, uint32_t wire_size)
{
    uint64_t end;

    if (pa < (uint64_t)AARCH64_L2_BLOCK_SIZE || (pa & UINT64_C(7)) != 0u || wire_size == 0u)
        return false;
    if ((uint64_t)wire_size > (uint64_t)AARCH64_BOOT_MAP_END ||
        pa > (uint64_t)AARCH64_BOOT_MAP_END - (uint64_t)wire_size)
        return false;
    end = pa + (uint64_t)wire_size;
    if (pa < (uint64_t)AARCH64_BOOT_BLOCK_END &&
        end > (uint64_t)AARCH64_BOOT_BLOCK_BASE)
        return false;
    return true;
}

static inline __attribute__((always_inline)) bool aarch64_boot_ranges_overlap(
    uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end)
{
    return a_start < b_end && a_end > b_start;
}

static inline __attribute__((always_inline)) bool aarch64_boot_validate_handoff_impl(
    uint64_t ctx_pa, const struct boot_context *ctx,
    const void *ext_base, bool use_ext_pa)
{
    uint32_t ver;
    uint32_t sz;

    /* 1. Validate 200B v3 prefix span before dereferencing header fields. */
    if (!ctx || !aarch64_boot_handoff_span_valid(ctx_pa, BOOT_CONTEXT_V3_SIZE))
        return false;

    /* 2. Inspect only magic/version/size (offsets 0..11) before full span check. */
    if (ctx->magic != BOOT_CONTEXT_MAGIC)
        return false;
    ver = ctx->version;
    sz = ctx->size;
    if (!((ver == BOOT_CONTEXT_VERSION_V3 && sz == BOOT_CONTEXT_V3_SIZE) ||
          (ver == BOOT_CONTEXT_VERSION && sz == BOOT_CONTEXT_SIZE)))
        return false;

    /* 3. Validate complete core header span BEFORE reading offset 200..215. */
    if (!aarch64_boot_handoff_span_valid(ctx_pa, sz))
        return false;
    if (!boot_context_valid(ctx))
        return false;
    if (!aarch64_early_mmio_valid(ctx))
        return false;

    /* 4. Validate TLV extension region span, disjointness, MMIO avoidance, and stream. */
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) != 0u) {
        uint64_t ext_pa = ctx->ext.phys;
        uint32_t ext_sz = ctx->ext.size;
        uint64_t ctx_end = ctx_pa + (uint64_t)sz;
        uint64_t ext_end;
        const void *stream_ptr;

        if (!aarch64_boot_handoff_span_valid(ext_pa, ext_sz))
            return false;
        ext_end = ext_pa + (uint64_t)ext_sz;

        /* General interval disjointness (covers same-page and cross-page overlap). */
        if (aarch64_boot_ranges_overlap(ext_pa, ext_end, ctx_pa, ctx_end))
            return false;

        /* Must not overlap early MMIO device window or firmware console 2 MiB block. */
        if ((ctx->flags & BOOT_CONTEXT_HAS_EARLY_MMIO) != 0u) {
            uint64_t dev_base = ctx->early_mmio.device_base;
            uint64_t dev_end = dev_base + ((uint64_t)ctx->early_mmio.device_blocks << 21);
            if (aarch64_boot_ranges_overlap(ext_pa, ext_end, dev_base, dev_end))
                return false;
            if ((ctx->flags & BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED) != 0u &&
                ctx->early_mmio.console_base != 0u) {
                uint64_t cbase = ctx->early_mmio.console_base & ~UINT64_C(0x1fffff);
                uint64_t cend = cbase + UINT64_C(0x200000);
                if (aarch64_boot_ranges_overlap(ext_pa, ext_end, cbase, cend))
                    return false;
            }
        }

        stream_ptr = use_ext_pa ? (const void *)(uintptr_t)ext_pa : ext_base;
        if (!boot_ext_validate_stream(stream_ptr, ext_sz))
            return false;
    }

    return true;
}

__attribute__((section(".boot.text.early_mmu")))
bool aarch64_boot_validate_handoff_at(uint64_t ctx_pa,
                                      const struct boot_context *ctx,
                                      const void *ext_base)
{
    return aarch64_boot_validate_handoff_impl(ctx_pa, ctx, ext_base, false);
}

__attribute__((section(".boot.text.early_mmu")))
bool aarch64_boot_validate_handoff(const struct boot_context *ctx)
{
    return aarch64_boot_validate_handoff_impl((uint64_t)(uintptr_t)ctx,
                                              ctx, (const void *)0, true);
}

#define BOOT_INNER_SHAREABLE (UINT64_C(3) << 8)

#define BOOT_NORMAL_NX_BLOCK (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_AF | \
                              AARCH64_PT_DESC_UXN | AARCH64_PT_DESC_PXN | \
                              AARCH64_PT_ATTR_NORMAL | BOOT_INNER_SHAREABLE)
#define BOOT_NORMAL_X_BLOCK  (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_AF | \
                              AARCH64_PT_DESC_UXN | \
                              AARCH64_PT_ATTR_NORMAL | BOOT_INNER_SHAREABLE)

static __attribute__((section(".boot.text.early_mmu")))
void aarch64_boot_map_normal_blocks(uint64_t tables[AARCH64_BOOT_PT_COUNT][512],
                                    uint64_t start, uint64_t len,
                                    uint64_t boot_base,
                                    uint64_t device_base, uint64_t device_end)
{
    const uint64_t block = (uint64_t)AARCH64_L2_BLOCK_SIZE;
    const uint64_t low_end = (uint64_t)AARCH64_BOOT_MAP_END;
    const uint64_t boot_end = boot_base + (uint64_t)AARCH64_BOOT_BLOCK_SIZE;

    if (len == 0u || start > UINT64_MAX - len)
        return;
    uint64_t end_raw = start + len;
    if (end_raw > UINT64_MAX - (block - 1u))
        return;
    uint64_t cur = start & ~(block - 1u);
    uint64_t end = (end_raw + (block - 1u)) & ~(block - 1u);
    if (cur < block)
        cur = block;
    if (end > low_end)
        end = low_end;

    for (uint64_t pa = cur; pa < end; pa += block) {
        if (pa >= device_base && pa < device_end)
            continue;
        if (pa >= boot_base && pa < boot_end)
            continue;
        uint64_t *pmd = tables[2 + (unsigned)(pa >> 30)];
        uint64_t slot = (pa >> 21) & 511u;
        if ((pmd[slot] & AARCH64_PT_DESC_VALID) != 0u)
            continue;
        pmd[slot] = pa | BOOT_NORMAL_NX_BLOCK;
    }
}

__attribute__((section(".boot.text.early_mmu")))
void aarch64_build_boot_page_tables(uint64_t tables[AARCH64_BOOT_PT_COUNT][512], uint64_t boot_base,
                                    uint64_t device_base, uint64_t device_end,
                                    const struct boot_context *ctx_pa)
{
    const uint64_t table_flags = AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE;
    const uint64_t block = (uint64_t)AARCH64_L2_BLOCK_SIZE;
    const uint64_t low_end = (uint64_t)AARCH64_BOOT_MAP_END;
    const uint64_t boot_end = boot_base + (uint64_t)AARCH64_BOOT_BLOCK_SIZE;

    tables[0][0] = (uintptr_t)tables[1] | table_flags;
    for (unsigned l1 = 0; l1 < AARCH64_BOOT_MAP_L2_COUNT; ++l1)
        tables[1][l1] = (uintptr_t)tables[2 + l1] | table_flags;

    /* LMAP-M4 M0 stage-1 whitelist: leave every L2 slot invalid by default so
     * speculative reads can never touch unmapped holes, Secure ROM, or unknown
     * MMIO regions (e.g. Sky1 0x00000000..0x824FFFFF). */
    for (unsigned table = 2; table < 2 + AARCH64_BOOT_MAP_L2_COUNT; ++table) {
        for (unsigned slot = 0; slot < 512; ++slot)
            tables[table][slot] = 0;
    }

    /* 1. Executable kernel boot block B (excluding PA [0, 2 MiB)). */
    for (uint64_t pa = boot_base; pa < boot_end && pa < low_end; pa += block) {
        if (pa < block)
            continue;
        tables[2 + (unsigned)(pa >> 30)][(pa >> 21) & 511u] = pa | BOOT_NORMAL_X_BLOCK;
    }

    /* 2. Early Device window D (Device-nGnRnE, PXN|UXN). */
    for (uint64_t pa = device_base; pa < device_end && pa < low_end; pa += block) {
        if (pa < block)
            continue;
        tables[2 + (unsigned)(pa >> 30)][(pa >> 21) & 511u] =
            pa | (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_AF |
                  AARCH64_PT_DESC_UXN | AARCH64_PT_DESC_PXN |
                  AARCH64_PT_ATTR_DEVICE);
    }

    /* 3. Handoff Normal-memory blocks needed before M1 (boot_context,
     *    boot_ext TLV stream, and UEFI memory map array). */
    if (ctx_pa != (const struct boot_context *)0) {
        uint64_t ctx_addr = (uint64_t)(uintptr_t)ctx_pa;
        uint32_t ctx_sz = ctx_pa->size ? ctx_pa->size : BOOT_CONTEXT_SIZE;
        aarch64_boot_map_normal_blocks(tables, ctx_addr, (uint64_t)ctx_sz,
                                       boot_base, device_base, device_end);
        if ((ctx_pa->flags & BOOT_CONTEXT_HAS_EXT) != 0u &&
            ctx_pa->ext.phys != 0u && ctx_pa->ext.size != 0u) {
            aarch64_boot_map_normal_blocks(tables, ctx_pa->ext.phys,
                                           (uint64_t)ctx_pa->ext.size,
                                           boot_base, device_base, device_end);
        }
        if ((ctx_pa->flags & BOOT_CONTEXT_HAS_MEMORY_MAP) != 0u &&
            ctx_pa->memory.entries != 0u &&
            ctx_pa->memory.entry_count != 0u &&
            ctx_pa->memory.entry_size != 0u &&
            (uint64_t)ctx_pa->memory.entry_count <= UINT64_MAX / ctx_pa->memory.entry_size) {
            uint64_t map_bytes = (uint64_t)ctx_pa->memory.entry_count *
                                 (uint64_t)ctx_pa->memory.entry_size;
            aarch64_boot_map_normal_blocks(tables, ctx_pa->memory.entries, map_bytes,
                                           boot_base, device_base, device_end);
        }
    }

    /* Invariant: PA [0, 2 MiB) is ALWAYS unmapped in M0. */
    tables[2][0] = 0;
}

void aarch64_early_mmu_map_arena_into(uint64_t tables[AARCH64_BOOT_PT_COUNT][512],
                                      uint64_t base_pa, uint64_t end_pa)
{
    const uint64_t block = (uint64_t)AARCH64_L2_BLOCK_SIZE;
    const uint64_t low_end = (uint64_t)AARCH64_BOOT_MAP_END;

    if (end_pa <= base_pa)
        return;
    uint64_t cur = base_pa & ~(block - 1u);
    uint64_t end = (end_pa + (block - 1u)) & ~(block - 1u);
    if (cur < block)
        cur = block;
    if (end > low_end)
        end = low_end;

    for (uint64_t pa = cur; pa < end; pa += block) {
        uint64_t *pmd = tables[2 + (unsigned)(pa >> 30)];
        uint64_t slot = (pa >> 21) & 511u;
        if ((pmd[slot] & AARCH64_PT_DESC_VALID) != 0u)
            continue;
        pmd[slot] = pa | BOOT_NORMAL_NX_BLOCK;
    }
    tables[2][0] = 0;
}

#ifndef OS01_HOST_TEST
void aarch64_early_mmu_map_arena(uint64_t base_pa, uint64_t end_pa)
{
    uint64_t tables_va = aarch64_boot_page_tables_addr();
    if (tables_va < UINT64_C(0xffff000000000000))
        tables_va += UINT64_C(0xffff000000000000);
    uint64_t (*tables)[512] = (uint64_t (*)[512])(uintptr_t)tables_va;
    aarch64_early_mmu_map_arena_into(tables, base_pa, end_pa);
    __asm__ volatile("dsb ishst\n\t"
                     "tlbi vmalle1is\n\t"
                     "dsb ish\n\t"
                     "isb" ::: "memory");
}
#endif

/* Device blocks are never executable and never shareable: the same
 * descriptor the builder above emits inside the low window. */
#define BOOT_DEVICE_BLOCK (AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_AF | \
                           AARCH64_PT_DESC_UXN | AARCH64_PT_DESC_PXN | \
                           AARCH64_PT_ATTR_DEVICE)
/* Table descriptors carry the next level's address in bits [47:12]. */
#define BOOT_TABLE_PA_MASK UINT64_C(0x0000ffffffff000)

__attribute__((section(".boot.text.early_mmu")))
void aarch64_build_boot_window(uint64_t tables[AARCH64_BOOT_PT_COUNT][512], unsigned table,
                               uint64_t base, uint64_t end)
{
    const uint64_t table_flags = AARCH64_PT_DESC_VALID | AARCH64_PT_DESC_TABLE;
    const uint64_t low_end = (uint64_t)AARCH64_BOOT_MAP_END;
    const uint64_t block = (uint64_t)AARCH64_L2_BLOCK_SIZE;

    if (base < low_end) {
        /* Inside the identity map: the builder left these blocks Normal. */
        uint64_t *pmd = tables[2 + (unsigned)(base >> 30)];
        for (uint64_t pa = base; pa < end; pa += block)
            pmd[(pa >> 21) & 511] = pa | BOOT_DEVICE_BLOCK;
        return;
    }
    {
        /* One L1 slot (1 GiB) per window; a slot may already carry the
         * other window's table, which is then extended in place. */
        uint64_t *pmd;
        uint64_t desc = tables[1][base >> 30];
        if (desc & AARCH64_PT_DESC_VALID) {
            pmd = (uint64_t *)(uintptr_t)(desc & BOOT_TABLE_PA_MASK);
        } else {
            pmd = tables[table];
            tables[1][base >> 30] = (uintptr_t)pmd | table_flags;
        }
        for (unsigned i = 0; i < 512; ++i) {
            uint64_t pa = (base & ~(uint64_t)0x3fffffff) + ((uint64_t)i << 21);
            if (pa >= base && pa < end)
                pmd[i] = pa | BOOT_DEVICE_BLOCK;
        }
    }
}
