/* @os01-test
 * id: test_boot_uefi_aarch64_suite
 * layer: host
 * subsystem: boot
 * timing: strict
 * tier: pr
 * link: aarch64-uefi-boot-memory
 * scenarios: [boot.uefi.aarch64_handoff_cache, boot.uefi.aarch64_memory]
 */
#include "test_framework.h"

/* ── Aggregated from test_aarch64_handoff_cache.c ── */
/*
 * Host unit test for boot/uefi/arch/aarch64/cache_handoff.h
 * (flush_handoff_caches() path in boot/uefi/arch/aarch64/boot.c).
 * Verifies CTR_EL0.DminLine decoding, unaligned range rounding, full
 * coverage of all handoff regions, skipping of absent optional regions,
 * and exact post-clean barrier ordering (dsb sy -> ic iallu -> dsb sy -> isb).
 */


#include "../../boot/uefi/arch/aarch64/cache_handoff.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum cache_op_kind {
    OP_DC_CIVAC = 1,
    OP_DSB_SY   = 2,
    OP_IC_IALLU = 3,
    OP_ISB      = 4,
};

#define MAX_RECORDED_OPS 2048

struct cache_trace {
    uint64_t ctr_val;
    uint32_t dc_count;
    uint32_t total_ops;
    uint64_t dc_addrs[MAX_RECORDED_OPS];
    enum cache_op_kind seq[MAX_RECORDED_OPS];
    bool overflow;
};

static uint64_t mock_read_ctr(void *ctx)
{
    struct cache_trace *t = (struct cache_trace *)ctx;
    return t->ctr_val;
}

static void record_op(struct cache_trace *t, enum cache_op_kind k)
{
    if (t->total_ops < MAX_RECORDED_OPS)
        t->seq[t->total_ops++] = k;
    else
        t->overflow = true;
}

static void mock_dc_civac(void *ctx, uint64_t addr)
{
    struct cache_trace *t = (struct cache_trace *)ctx;
    if (t->dc_count < MAX_RECORDED_OPS)
        t->dc_addrs[t->dc_count++] = addr;
    else
        t->overflow = true;
    record_op(t, OP_DC_CIVAC);
}

static void mock_dsb_sy(void *ctx)
{
    record_op((struct cache_trace *)ctx, OP_DSB_SY);
}

static void mock_ic_iallu(void *ctx)
{
    record_op((struct cache_trace *)ctx, OP_IC_IALLU);
}

static void mock_isb(void *ctx)
{
    record_op((struct cache_trace *)ctx, OP_ISB);
}

static const struct aarch64_cache_ops g_mock_ops = {
    .read_ctr = mock_read_ctr,
    .dc_civac = mock_dc_civac,
    .dsb_sy   = mock_dsb_sy,
    .ic_iallu = mock_ic_iallu,
    .isb      = mock_isb,
};

static bool range_covered(const struct cache_trace *t, uint64_t base,
                          uint64_t size, uint32_t line)
{
    uint64_t start = base & ~(uint64_t)(line - 1u);
    uint64_t end = (base + size + line - 1u) & ~(uint64_t)(line - 1u);
    for (uint64_t a = start; a < end; a += line) {
        bool found = false;
        for (uint32_t i = 0; i < t->dc_count; i++) {
            if (t->dc_addrs[i] == a) {
                found = true;
                break;
            }
        }
        if (!found)
            return false;
    }
    return true;
}

static void test_ctr_dminline_decode(void)
{
    assert_eq(4u,   aarch64_ctr_dminline_bytes(UINT64_C(0) << 16));
    assert_eq(32u,  aarch64_ctr_dminline_bytes(UINT64_C(3) << 16));
    assert_eq(64u,  aarch64_ctr_dminline_bytes(UINT64_C(4) << 16));
    assert_eq(128u, aarch64_ctr_dminline_bytes(UINT64_C(5) << 16));
}

static void test_unaligned_range_rounding(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    /* [0x1003, 0x1083) with 64-byte line must clean 0x1000, 0x1040, 0x1080. */
    aarch64_clean_invalidate_dcache_range(0x1003ULL, 128ULL, 64u, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(3u, t.dc_count);
    assert_eq(0x1000ULL, t.dc_addrs[0]);
    assert_eq(0x1040ULL, t.dc_addrs[1]);
    assert_eq(0x1080ULL, t.dc_addrs[2]);
}

static void test_flush_all_handoff_regions_and_barriers(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64-byte line (RPi5 Cortex-A76) */

    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = UINT64_C(0x40080000),
        .boot_block_size = UINT64_C(0x4000),     /* 16 KiB */
        .trampoline_base = UINT64_C(0x37f40000),
        .page_size       = UINT64_C(0x1000),
        .ctx_phys        = UINT64_C(0x37f43000),
        .fdt_phys        = UINT64_C(0x37f50000),
        .fdt_pages       = 2u,
        .mmap_phys       = UINT64_C(0x37f60000),
        .mmap_pages      = 1u,
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);

    /* Expected total lines: (16K + 4K + 4K + 8K + 4K) / 64 = 36K / 64 = 576 */
    assert_eq(576u, t.dc_count);
    assert_true(range_covered(&t, regions.boot_block_base, regions.boot_block_size, 64u));
    assert_true(range_covered(&t, regions.trampoline_base, regions.page_size, 64u));
    assert_true(range_covered(&t, regions.ctx_phys, regions.page_size, 64u));
    assert_true(range_covered(&t, regions.fdt_phys, regions.fdt_pages * regions.page_size, 64u));
    assert_true(range_covered(&t, regions.mmap_phys, regions.mmap_pages * regions.page_size, 64u));

    /* All dc_civac ops must precede the 4-op barrier sequence:
     * dsb sy -> ic iallu -> dsb sy -> isb */
    assert_eq(t.dc_count + 4u, t.total_ops);
    for (uint32_t i = 0; i < t.dc_count; i++)
        assert_eq(OP_DC_CIVAC, t.seq[i]);
    assert_eq(OP_DSB_SY,   t.seq[t.dc_count + 0u]);
    assert_eq(OP_IC_IALLU, t.seq[t.dc_count + 1u]);
    assert_eq(OP_DSB_SY,   t.seq[t.dc_count + 2u]);
    assert_eq(OP_ISB,      t.seq[t.dc_count + 3u]);
}

static void test_skip_absent_optional_regions(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64-byte line */

    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = UINT64_C(0x40080000),
        .boot_block_size = UINT64_C(0x1000),
        .trampoline_base = UINT64_C(0x37f40000),
        .page_size       = UINT64_C(0x1000),
        .ctx_phys        = 0u,
        .fdt_phys        = UINT64_C(0x37f50000),
        .fdt_pages       = 0u,
        .mmap_phys       = 0u,
        .mmap_pages      = 3u,
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    /* Only boot_block (4K) + trampoline (4K) = 8K / 64 = 128 lines */
    assert_eq(128u, t.dc_count);
    assert_eq(132u, t.total_ops);
}


static void test_flush_external_ext_pages_and_bounds(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64B line */

    /* External 2-page ext region must be cleaned before dsb sy */
    struct aarch64_handoff_cache_regions regions = {
        .boot_block_base = UINT64_C(0x40000000),
        .boot_block_size = UINT64_C(0x1000),
        .trampoline_base = UINT64_C(0x401ff000),
        .page_size       = UINT64_C(0x1000),
        .ctx_phys        = UINT64_C(0x41000000),
        .ext_phys        = UINT64_C(0x40300000),
        .ext_pages       = 2u,
    };
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_true(range_covered(&t, UINT64_C(0x40300000), UINT64_C(0x2000), 64u));
    /* 1 + 1 + 1 + 2 = 5 pages -> 5 * 64 = 320 dc lines + 4 barriers */
    assert_eq(320u, t.dc_count);
    assert_eq(324u, t.total_ops);
    assert_eq(OP_DSB_SY,   t.seq[t.total_ops - 4u]);
    assert_eq(OP_IC_IALLU, t.seq[t.total_ops - 3u]);
    assert_eq(OP_DSB_SY,   t.seq[t.total_ops - 2u]);
    assert_eq(OP_ISB,      t.seq[t.total_ops - 1u]);

    /* Inline mode (ext_phys == 0, ext_pages == 0): only ctx_phys flushed once */
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;
    regions.ext_phys = 0u;
    regions.ext_pages = 0u;
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(192u, t.dc_count); /* 3 pages * 64 lines */

    /* Over-limit ext_pages (17 > 64KiB/4KiB = 16) and huge value skipped safely */
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;
    regions.ext_phys = UINT64_C(0x40300000);
    regions.ext_pages = 17u;
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(192u, t.dc_count);

    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;
    regions.ext_pages = UINT64_C(1) << 56;
    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    assert_eq(192u, t.dc_count);
}

static void test_flush_exact_kernel_spans_skips_holes(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16; /* 64-byte line */

    const struct aarch64_cache_span spans[2] = {
        { .base = UINT64_C(0x40080000), .size = UINT64_C(0x2000) },
        { .base = UINT64_C(0x40120000), .size = UINT64_C(0x1000) },
    };
    const struct aarch64_handoff_cache_regions regions = {
        .boot_block_base   = UINT64_C(0x40000000),
        .boot_block_size   = UINT64_C(0x200000), /* ignored when kernel_span_count > 0 */
        .kernel_spans      = spans,
        .kernel_span_count = 2u,
        .trampoline_base   = UINT64_C(0x37f40000),
        .page_size         = UINT64_C(0x1000),
        .ctx_phys          = UINT64_C(0x37f43000),
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    /* (8K + 4K + 4K + 4K) / 64 = 20K / 64 = 320 lines */
    assert_eq(320u, t.dc_count);
    assert_true(range_covered(&t, spans[0].base, spans[0].size, 64u));
    assert_true(range_covered(&t, spans[1].base, spans[1].size, 64u));
    assert_true(range_covered(&t, regions.trampoline_base, regions.page_size, 64u));
    assert_true(range_covered(&t, regions.ctx_phys, regions.page_size, 64u));
    /* Hole between spans [0x40082000, 0x40120000) must not be touched. */
    for (uint32_t i = 0; i < t.dc_count; i++) {
        assert_false(t.dc_addrs[i] >= UINT64_C(0x40082000) &&
                     t.dc_addrs[i] < UINT64_C(0x40120000));
    }
}

static void test_null_kernel_spans_and_zero_trampoline_safe(void)
{
    struct cache_trace t;
    memset(&t, 0, sizeof(t));
    t.ctr_val = UINT64_C(4) << 16;

    const struct aarch64_handoff_cache_regions regions = {
        .kernel_spans      = NULL,
        .kernel_span_count = 3u,
        .trampoline_base   = 0u,
        .page_size         = UINT64_C(0x1000),
        .ctx_phys          = UINT64_C(0x37f43000),
    };

    aarch64_flush_handoff_caches(&regions, &g_mock_ops, &t);
    assert_false(t.overflow);
    /* Only ctx_phys (4K / 64 = 64 lines) cleaned; PA 0 never touched. */
    assert_eq(64u, t.dc_count);
    for (uint32_t i = 0; i < t.dc_count; i++)
        assert_true(t.dc_addrs[i] >= UINT64_C(0x37f43000));
    assert_eq(68u, t.total_ops);
}


/* ── Aggregated from test_aarch64_uefi_boot_memory.c ── */

#include <core/bootinfo.h>
#include <arch/aarch64/uefi_memory_map.h>
#include "../../boot/uefi/arch/aarch64/loader.h"
#include <string.h>

struct test_efi_desc {
    uint32_t type;
    uint32_t pad;
    uint64_t phys_start;
    uint64_t virt_start;
    uint64_t num_pages;
    uint64_t attribute;
    uint64_t extra;
};

static void test_fw_dtb_readable_rules(void)
{
    struct test_efi_desc single = {
        .type = AARCH64_UEFI_MEM_RESERVED,
        .phys_start = UINT64_C(0x1f0000),
        .num_pages = 32u,
        .attribute = AARCH64_UEFI_ATTR_WB,
    };
    struct test_efi_desc split[2] = {
        {
            .type = AARCH64_UEFI_MEM_RESERVED,
            .phys_start = UINT64_C(0x1f0000),
            .num_pages = 16u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
        {
            .type = AARCH64_UEFI_MEM_CONVENTIONAL,
            .phys_start = UINT64_C(0x200000),
            .num_pages = 16u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
    };
    struct test_efi_desc hole[2] = {
        {
            .type = AARCH64_UEFI_MEM_RESERVED,
            .phys_start = UINT64_C(0x1f0000),
            .num_pages = 15u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
        {
            .type = AARCH64_UEFI_MEM_RESERVED,
            .phys_start = UINT64_C(0x200000),
            .num_pages = 16u,
            .attribute = AARCH64_UEFI_ATTR_WB,
        },
    };
    struct test_efi_desc mmio = single;
    struct test_efi_desc rp = single;

    mmio.type = AARCH64_UEFI_MEM_MMIO;
    rp.attribute = AARCH64_UEFI_ATTR_WB | AARCH64_UEFI_ATTR_RP;

    assert_true(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                        UINT64_C(0x1f0000), 40u));
    assert_true(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                        UINT64_C(0x1f0000), 0x20000u));
    assert_true(aarch64_fw_dtb_readable(split, sizeof(split[0]), 2u,
                                        UINT64_C(0x1f0000), 0x20000u));

    assert_false(aarch64_fw_dtb_readable(&mmio, sizeof(mmio), 1u,
                                         UINT64_C(0x1f0000), 40u));
    assert_false(aarch64_fw_dtb_readable(&rp, sizeof(rp), 1u,
                                         UINT64_C(0x1f0000), 40u));
    assert_false(aarch64_fw_dtb_readable(hole, sizeof(hole[0]), 2u,
                                         UINT64_C(0x1f0000), 0x20000u));
    assert_false(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                         UINT64_C(0x1f0000), 0x20001u));
    assert_false(aarch64_fw_dtb_readable(&single, sizeof(single), 1u,
                                         UINT64_C(0x1f0000), UINT64_MAX));
}

static void test_early_mmio_map_safe_and_overlap_rules(void)
{
    struct test_efi_desc map[2];
    struct boot_context ctx;

    memset(map, 0, sizeof(map));
    map[0].type = AARCH64_UEFI_MEM_CONVENTIONAL;
    map[0].phys_start = UINT64_C(0x40000000);
    map[0].num_pages = 0x1000u; /* [0x40000000, 0x41000000) */
    map[0].attribute = AARCH64_UEFI_ATTR_WB;

    map[1].type = AARCH64_UEFI_MEM_MMIO;
    map[1].phys_start = UINT64_C(0x08000000);
    map[1].num_pages = 0x1200u; /* [0x08000000, 0x09200000) */

    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_MEMORY_MAP | BOOT_CONTEXT_HAS_EARLY_MMIO;
    ctx.memory.entries = (uint64_t)(uintptr_t)map;
    ctx.memory.entry_size = sizeof(map[0]);
    ctx.memory.entry_count = 2u;
    ctx.memory.format = BOOT_MEMORY_FORMAT_UEFI_RAW;
    ctx.early_mmio.console_base = UINT64_C(0x09000000);
    ctx.early_mmio.device_base = UINT64_C(0x08000000);
    ctx.early_mmio.device_blocks = 9u;

    assert_true(aarch64_early_mmio_map_safe(&ctx));

    /* Adjacent RAM boundary: [0x3fe00000, 0x40000000) does not overlap [0x40000000, ...) */
    assert_eq(0, aarch64_uefi_range_overlaps_ram(map, sizeof(map[0]), 2u,
                                                 UINT64_C(0x3fe00000),
                                                 UINT64_C(0x40000000)));
    assert_eq(1, aarch64_uefi_range_overlaps_ram(map, sizeof(map[0]), 2u,
                                                 UINT64_C(0x3fe00000),
                                                 UINT64_C(0x40001000)));

    /* Window covering conventional RAM -> rejected */
    ctx.early_mmio.device_base = UINT64_C(0x40000000);
    ctx.early_mmio.device_blocks = 1u;
    ctx.early_mmio.console_base = UINT64_C(0x40000000);
    assert_false(aarch64_early_mmio_map_safe(&ctx));

    /* Re-evaluation under second map key where RAM classification changes */
    ctx.early_mmio.device_base = UINT64_C(0x08000000);
    ctx.early_mmio.device_blocks = 9u;
    ctx.early_mmio.console_base = UINT64_C(0x09000000);
    assert_true(aarch64_early_mmio_map_safe(&ctx));

    map[1].type = AARCH64_UEFI_MEM_CONVENTIONAL;
    assert_false(aarch64_early_mmio_map_safe(&ctx));

    /* Off-window firmware console whose +0x48 crosses end of its 2 MiB block */
    map[1].type = AARCH64_UEFI_MEM_MMIO;
    ctx.flags |= BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED;
    ctx.early_mmio.console_base = UINT64_C(0x1f001fffc0);
    assert_false(aarch64_early_mmio_map_safe(&ctx));
}


HOST_CASE(boot_uefi_a64, test_ctr_dminline_decode, NULL, test_ctr_dminline_decode, NULL)
HOST_CASE(boot_uefi_a64, test_unaligned_range_rounding, NULL, test_unaligned_range_rounding, NULL)
HOST_CASE(boot_uefi_a64, test_flush_all_handoff_regions_and_barriers, NULL, test_flush_all_handoff_regions_and_barriers, NULL)
HOST_CASE(boot_uefi_a64, test_skip_absent_optional_regions, NULL, test_skip_absent_optional_regions, NULL)
HOST_CASE(boot_uefi_a64, test_flush_external_ext_pages_and_bounds, NULL, test_flush_external_ext_pages_and_bounds, NULL)
HOST_CASE(boot_uefi_a64, test_flush_exact_kernel_spans_skips_holes, NULL, test_flush_exact_kernel_spans_skips_holes, NULL)
HOST_CASE(boot_uefi_a64, test_null_kernel_spans_and_zero_trampoline_safe, NULL, test_null_kernel_spans_and_zero_trampoline_safe, NULL)
HOST_CASE(boot_uefi_a64, test_fw_dtb_readable_rules, NULL, test_fw_dtb_readable_rules, NULL)
HOST_CASE(boot_uefi_a64, test_early_mmio_map_safe_and_overlap_rules, NULL, test_early_mmio_map_safe_and_overlap_rules, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
