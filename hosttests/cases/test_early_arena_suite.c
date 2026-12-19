/* @os01-test
 * id: test_early_arena_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: early-arena-suite
 * scenarios: [memory.arena.table_base_shift, memory.early.arena, memory.early.arena_exhaust]
 */
/*
 * test_early_arena_suite.c — aggregated AArch64 early_arena planning,
 * exhaustion failpoint, and table-base shift host test suite (3 -> 1).
 */

#include "test_framework.h"
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <memory/memory_map.h>
#include <memory/pmm.h>
#include <memory/pmm_boot.h>
#include <memory/slab.h>
#include <arch/aarch64/early_arena.h>
#include <memory/pmm_arch.h>
#include <arch/aarch64/runtime_tree.h>
#include <arch/aarch64/device_window.h>
#include <core/bootinfo.h>
#include <arch/mmu.h>
#include <sys/wait.h>

#define HOSTTEST_SUITE_ID "hosttests"

extern void aarch64_early_arena_reset_for_test(void);
extern struct Physical_Memory_Manager PMMngr;

/* ==================== EARLY ARENA ==================== */

/* Host libc timeout keeps malformed-diagnostic regression bounded. */
extern unsigned int alarm(unsigned int seconds);
extern int host_fork(void) __asm__("fork");
extern int host_waitpid(int pid, int *status, int options) __asm__("waitpid");
extern void host_exit(int status) __asm__("_exit");
#include <memory/pmm_arch.h>   /* pmm_arch_boot_reservations (Task 4) */
/* pmm.c external references — host stubs. Mirror what
 * test_page_table_reservation.c provides so the production pmm.o links. */
int g_log_level = 3;
static int g_exhaust_fault = 0;
int ktest_fault_active(const char *name) { return g_exhaust_fault && name && strcmp(name, "aarch64.m1.arena_exhaust") == 0; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
int color_printk(unsigned int FRcolor, unsigned int BKcolor,
                 const char *fmt, ...)
{
    (void)FRcolor; (void)BKcolor; (void)fmt;
    return 0;
}
size_t slab_init(void) { return 0; }

/* aarch64 M2 plan Task 3: early_arena.c now calls slab_layout_compute()
 * (single source of truth for slab_meta_bytes). It reads
 * kmalloc_cache_size[].size — provide a host stub with the same
 * production sizes so compute_arena_end's formula chain agrees with
 * production slab_init. The other fields stay zero. */
struct Slab_Cache kmalloc_cache_size[16] = {
    {32,      0, 0, NULL, NULL, NULL, NULL},
    {64,      0, 0, NULL, NULL, NULL, NULL},
    {128,     0, 0, NULL, NULL, NULL, NULL},
    {256,     0, 0, NULL, NULL, NULL, NULL},
    {512,     0, 0, NULL, NULL, NULL, NULL},
    {1024,    0, 0, NULL, NULL, NULL, NULL},
    {2048,    0, 0, NULL, NULL, NULL, NULL},
    {4096,    0, 0, NULL, NULL, NULL, NULL},
    {8192,    0, 0, NULL, NULL, NULL, NULL},
    {16384,   0, 0, NULL, NULL, NULL, NULL},
    {32768,   0, 0, NULL, NULL, NULL, NULL},
    {65536,   0, 0, NULL, NULL, NULL, NULL},
    {131072,  0, 0, NULL, NULL, NULL, NULL},
    {262144,  0, 0, NULL, NULL, NULL, NULL},
    {524288,  0, 0, NULL, NULL, NULL, NULL},
    {1048576, 0, 0, NULL, NULL, NULL, NULL},
};

/* ── Reference builders ──────────────────────────────────────
 * Hand-mirror the planner's expected output using the production
 * checked calculator. The test passes the candidate arena's
 * `base_pa + OFFSET` to pmm_layout_calculate and compares every
 * field byte-for-byte. The reference span_pages uses the full
 * arena span (L0/RAM/table-pool pages), matching the production
 * formula in pmm_init Step 3. */
static void reference_layout(uint64_t arena_base_pa, uint64_t arena_end_pa,
                             struct pmm_layout *ref)
{
    /* Production pmm.c aligns start_brk up to 4 KiB before passing
     * it in. The arena base is 2 MiB-aligned, so the 4 KiB align
     * is a no-op — but mirror production byte-for-byte. */
    uint64_t brk = (arena_base_pa + ARCH_PAGE_OFFSET + 0xFFFUL) & ~0xFFFUL;
    uint64_t span_pages = (arena_end_pa - arena_base_pa) >> 21;  /* 2 MiB granule */
    if (span_pages == 0) span_pages = 1;
    int rc = pmm_layout_calculate(brk, span_pages, ref);
    if (rc != 0) memset(ref, 0, sizeof(*ref));
}

#define LAYOUT_EQ(label, got, ref, field) do { \
    if ((got).field != (ref).field) { \
        printf("  [FAIL] %s: " #field " got=0x%llx expected=0x%llx\n", \
               label, (unsigned long long)(got).field, \
               (unsigned long long)(ref).field); \
        __test_stats.failed++; \
    } else { \
        __test_stats.passed++; \
    } \
    __test_stats.total++; \
} while (0)

static void assert_layout_eq(const char *label,
                             const struct aarch64_early_arena *got,
                             const struct pmm_layout *ref)
{
    LAYOUT_EQ(label, got->layout, *ref, bits_map_off);
    LAYOUT_EQ(label, got->layout, *ref, bits_length);
    LAYOUT_EQ(label, got->layout, *ref, pages_struct_off);
    LAYOUT_EQ(label, got->layout, *ref, pages_length);
    LAYOUT_EQ(label, got->layout, *ref, zones_struct_off);
    LAYOUT_EQ(label, got->layout, *ref, zones_length);
    LAYOUT_EQ(label, got->layout, *ref, end_of_struct_off);
    LAYOUT_EQ(label, got->layout, *ref, total_bytes);
}

static void build_single(uint64_t base, uint64_t end,
                         struct MEMORY_RANGE out[1])
{
    out[0].phys_start = base;
    out[0].phys_end   = end;
    out[0].type       = MEMORY_TYPE_RAM;
}

/* ── Suite entrypoint ────────────────────────────────────────
 * Some tests depend on the prepared-flag being clear at the start
 * of the run. RUN_ALL_TESTS walks __test[] in order, so the getter
 * "before-prepare" test MUST come first; later tests assume the
 * flag has been set. */

/* getter before any prepare: must return NULL. (First test in
    the suite — guards the rest.) */
TEST_FUNC(test_getter_returns_null_before_prepare)
{
    const struct aarch64_early_arena *a = aarch64_early_arena_get();
    assert_null((void *)a);
    /* mm-architecture-boundaries Task 4: before a successful prepare,
     * the ARM reservation hook must REFUSE (-EINVAL) instead of
     * falling back to another port's prefix reservation. */
    struct pmm_layout dummy;
    memset(&dummy, 0, sizeof(dummy));
    struct pmm_phys_range ranges[1];
    size_t count = 0;
    assert_eq(-EINVAL, pmm_arch_boot_reservations(&dummy, ranges, 1,
                                                  &count));
}

/* ── Happy paths ────────────────────────────────────────────── */

TEST_FUNC(test_happy_512_mib_low_window)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 512ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    /* arena is fully inside the input range */
    assert_true(got.base_pa >= 0x41000000ULL);
    assert_true(got.end_pa > got.base_pa);
    assert_true(got.end_pa <= 0x41000000ULL + 512ULL * 1024 * 1024);
    /* table_base_pa is at metadata_end_pa rounded up to 4 KiB */
    assert_true(got.table_base_pa >= got.base_pa);
    assert_true((got.table_base_pa & 0xFFFULL) == 0);
    assert_true(got.table_end_pa > got.table_base_pa);
    assert_true(got.table_end_pa <= got.end_pa);
    /* table_pages is the count of 4 KiB pages in the table pool */
    size_t pages = (got.table_end_pa - got.table_base_pa) / 0x1000ULL;
    assert_eq(pages, got.table_pages);
    /* layout(base = arena base + OFFSET) matches pure calculator */
    struct pmm_layout ref;
    reference_layout(ram[0].phys_start, ram[0].phys_end, &ref);
    assert_layout_eq("512 MiB / sram", &got, &ref);
}

TEST_FUNC(test_happy_4_gib_low_window)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 4ULL * 1024 * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    assert_true(got.base_pa == 0x41000000ULL);
    assert_true(got.end_pa >= got.base_pa);
    assert_true((got.base_pa & ((1ULL << 21) - 1)) == 0);
    assert_true((got.end_pa   & ((1ULL << 21) - 1)) == 0);
    struct pmm_layout ref;
    reference_layout(ram[0].phys_start, ram[0].phys_end, &ref);
    assert_layout_eq("4 GiB / sram", &got, &ref);
}

TEST_FUNC(test_first_range_too_small_second_works)
{
    /* Range 0 sits entirely below AARCH64_M1_ARENA_LOW — its
     * intersection with the arena window [LOW, HI) is empty
     * (effectively "too small" from the planner's vantage point,
     * since arena_bytes >= 2 MiB and intersections are
     * 2 MiB-aligned). Range 1 sits inside [LOW, HI) and is
     * sufficient. The planner iterates ranges in ascending PA
     * order and picks the first intersection large enough to
     * hold the arena. */
    struct MEMORY_RANGE ram[2] = {
        { .phys_start = 0x00000000ULL, .phys_end = 0x08000000ULL,  /* 128 MiB, below LOW */
          .type = MEMORY_TYPE_RAM },
        { .phys_start = 0x41000000ULL, .phys_end = 0x60000000ULL,  /* 480 MiB, inside [LOW, HI) */
          .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 2, &got);
    assert_eq(0, rc);
    /* The planner must have skipped range 0 (intersection = 0)
     * and picked range 1: [0x41000000, 0x60000000). */
    assert_true(got.base_pa >= 0x41000000ULL);
    assert_true(got.end_pa <= 0x60000000ULL);
    /* Range 0's end is 0x08000000 — below LOW, so the selected
     * base_pa must be at or above that boundary. */
    assert_true(got.base_pa >= 0x08000000ULL);
}

TEST_FUNC(test_holes_between_ranges)
{
    struct MEMORY_RANGE ram[2] = {
        { .phys_start = 0x41000000ULL, .phys_end = 0x41000000ULL + 256ULL * 1024 * 1024, .type = MEMORY_TYPE_RAM },
        /* Hole [0x80100000, 0xC0000000) */
        { .phys_start = 0xC0000000ULL, .phys_end = 0xC0000000ULL + 512ULL * 1024 * 1024, .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 2, &got);
    assert_eq(0, rc);
    assert_true(got.base_pa >= 0x41000000ULL);
    assert_true((got.base_pa & ((1ULL << 21) - 1)) == 0);
    /* arena must fit inside ONE range (never across the gap) */
    bool in_first = (got.base_pa >= 0x41000000ULL) &&
                  (got.end_pa <= 0x41000000ULL + 256ULL * 1024 * 1024);
    bool in_second = (got.base_pa >= 0xC0000000ULL) &&
                     (got.end_pa <= 0xC0000000ULL + 512ULL * 1024 * 1024);
    assert_true(in_first || in_second);
}

TEST_FUNC(test_kernel_handoff_exclusion)
{
    struct MEMORY_RANGE ram[1];
    /* Touches B from below — strictly illegal */
    build_single(0x40100000ULL, 0x40300000ULL, ram);
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_true(rc < 0);
}

TEST_FUNC(test_only_high_window_ram)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x80000000ULL, 0x80000000ULL + 512ULL * 1024 * 1024, ram);
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_eq(-ENOSPC, rc);
}

TEST_FUNC(test_zone_count_overflow)
{
    struct MEMORY_RANGE ram[11];
    /* 11 disjoint, aligned ranges, each 256 MiB — too many zones */
    for (int i = 0; i < 11; i++) {
        uint64_t base = 0x41000000ULL + (uint64_t)i * 0x20000000ULL;
        ram[i].phys_start = base;
        ram[i].phys_end   = base + 0x10000000ULL;  /* 256 MiB */
        ram[i].type       = MEMORY_TYPE_RAM;
    }
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 11, &out);
    assert_true(rc < 0);
}

/* ── Input validation failures ────────────────────────────── */

TEST_FUNC(test_unaligned_start)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = 0x41000123ULL;
    ram[0].phys_end   = 0x42000000ULL;
    ram[0].type       = MEMORY_TYPE_RAM;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_unaligned_end)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = 0x41000000ULL;
    ram[0].phys_end   = 0x42000000ULL + 0x800ULL;
    ram[0].type       = MEMORY_TYPE_RAM;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_unsorted)
{
    struct MEMORY_RANGE ram[2] = {
        { .phys_start = 0x50000000ULL, .phys_end = 0x60000000ULL, .type = MEMORY_TYPE_RAM },
        { .phys_start = 0x41000000ULL, .phys_end = 0x50000000ULL, .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 2, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_overlapping)
{
    struct MEMORY_RANGE ram[2] = {
        { .phys_start = 0x41000000ULL, .phys_end = 0x50000000ULL, .type = MEMORY_TYPE_RAM },
        { .phys_start = 0x4F000000ULL, .phys_end = 0x60000000ULL, .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 2, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_pa_at_pa_limit)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = AARCH64_M1_PA_LIMIT - 0x10000000ULL;
    ram[0].phys_end   = AARCH64_M1_PA_LIMIT + 0x10000000ULL;
    ram[0].type       = MEMORY_TYPE_RAM;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_true(rc < 0);
}

TEST_FUNC(test_ram_d_conflict)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = 0x08000000ULL;
    ram[0].phys_end   = 0x0a000000ULL + 0x10000000ULL;
    ram[0].type       = MEMORY_TYPE_RAM;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_true(rc < 0);
}

TEST_FUNC(test_non_ram_type)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = 0x41000000ULL;
    ram[0].phys_end   = 0x41200000ULL;
    ram[0].type       = MEMORY_TYPE_RESERVED;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_zero_count)
{
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(NULL, 0, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_count_over_cap)
{
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(NULL, MEMORY_RANGE_MAX + 1, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_null_ram)
{
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(NULL, 1, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_empty_range)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = 0x41000000ULL;
    ram[0].phys_end   = 0x41000000ULL;
    ram[0].type       = MEMORY_TYPE_RAM;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_eq(-EINVAL, rc);
}

TEST_FUNC(test_inverted_range)
{
    struct MEMORY_RANGE ram[1];
    ram[0].phys_start = 0x42000000ULL;
    ram[0].phys_end   = 0x41000000ULL;
    ram[0].type       = MEMORY_TYPE_RAM;
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_eq(-EINVAL, rc);
}

/* Runtime device window (boot handoff): the D-conflict check follows
 * the window installed from boot_context, not the compile-time
 * fallback (roadmap P2 hardcode item, D-side). */
TEST_FUNC(test_device_window_conflict_follows_runtime_window)
{
    struct boot_context ctx;
    memset(&ctx, 0, sizeof(ctx));
    boot_context_init(&ctx);
    ctx.early_mmio.device_base = 0x10000000ULL;
    ctx.early_mmio.device_blocks = 1;
    ctx.flags |= BOOT_CONTEXT_HAS_EARLY_MMIO;
    aarch64_device_window_init(&ctx);

    struct MEMORY_RANGE ram[1];
    build_single(0x10000000ULL, 0x10200000ULL, ram);  /* runtime D conflict */
    struct aarch64_early_arena out;
    assert_eq(-EINVAL, aarch64_early_arena_plan(ram, 1, &out));

    /* The compile-time fallback window no longer conflicts (the RAM
     * merely sits below the arena window → no candidate space). */
    build_single(0x08000000ULL, 0x0a000000ULL, ram);
    assert_eq(-ENOSPC, aarch64_early_arena_plan(ram, 1, &out));

    aarch64_device_window_init(NULL);   /* restore the fallback */
}

/* ── Failure leaves no side effects ────────────────────────── */
TEST_FUNC(test_failure_zeros_out)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x08000000ULL, 0x0a000000ULL, ram);  /* D conflict */
    struct aarch64_early_arena out;
    memset(&out, 0xCC, sizeof(out));
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    assert_true(rc < 0);
    assert_true(out.base_pa == 0);
    assert_true(out.end_pa == 0);
    assert_true(out.table_base_pa == 0);
    assert_true(out.table_end_pa == 0);
    assert_true(out.table_pages == 0);
    assert_true(out.layout.total_bytes == 0);
}

/* prepare() must NOT touch PMMngr.start_brk if planning fails. */
TEST_FUNC(test_prepare_rejects_invalid_inputs_without_diagnostic_walk)
{
    extern struct Physical_Memory_Manager PMMngr;
    int child = host_fork();
    assert_true(child >= 0);
    if (child < 0) return;
    if (!child) {
        alarm(2);
        const uint64_t sentinel = UINT64_C(0xdeadbeef);
        PMMngr.start_brk = sentinel;
        struct MEMORY_RANGE huge = { .phys_start = 0x41000000,
            .phys_end = UINT64_C(1) << 60, .type = MEMORY_TYPE_RAM };
        /* Planner rejects immediately; diagnostics must also terminate. */
        if (aarch64_early_arena_prepare(&huge, 1) != -ERANGE) host_exit(1);
        if (aarch64_early_arena_prepare(NULL, 1) != -EINVAL) host_exit(1);
        if (aarch64_early_arena_prepare(&huge, 0) != -EINVAL) host_exit(1);
        if (aarch64_early_arena_prepare(&huge, MEMORY_RANGE_MAX + 1) != -EINVAL) host_exit(1);
        host_exit(PMMngr.start_brk != sentinel || aarch64_early_arena_get() != NULL);
    }
    int status = 0;
    assert_eq(child, host_waitpid(child, &status, 0));
    assert_true(WIFEXITED(status));
    if (WIFEXITED(status)) assert_eq(0, WEXITSTATUS(status));
}

TEST_FUNC(test_prepare_failure_preserves_start_brk)
{
    extern struct Physical_Memory_Manager PMMngr;
    uint64_t canary = 0xDEADBEEFCAFEBABEULL;
    PMMngr.start_brk = canary;

    struct MEMORY_RANGE ram[1];
    build_single(0x08000000ULL, 0x0a000000ULL, ram);  /* D conflict */
    int rc = aarch64_early_arena_prepare(ram, 1);
    assert_true(rc < 0);
    assert_eq(canary, PMMngr.start_brk);
    PMMngr.start_brk = 0;
}

TEST_FUNC(test_prepare_success_sets_start_brk)
{
    extern struct Physical_Memory_Manager PMMngr;
    PMMngr.start_brk = 0;

    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 512ULL * 1024 * 1024, ram);
    int rc = aarch64_early_arena_prepare(ram, 1);
    assert_eq(0, rc);
    const struct aarch64_early_arena *a = aarch64_early_arena_get();
    assert_not_null((void *)a);
    if (a != NULL) {
        assert_eq((uint64_t)(ARCH_PAGE_OFFSET + a->base_pa),
                  PMMngr.start_brk);
    }
    /* mm-architecture-boundaries Task 4: after prepare succeeds, the
     * ARM reservation hook reports EXACTLY the published arena range
     * and nothing else. */
    if (a != NULL) {
        struct pmm_layout dummy;
        memset(&dummy, 0, sizeof(dummy));
        struct pmm_phys_range ranges[1];
        size_t count = 0;
        assert_eq(0, pmm_arch_boot_reservations(&dummy, ranges, 1,
                                                &count));
        assert_eq(1, (int)count);
        assert_eq(a->base_pa, ranges[0].start);
        assert_eq(a->end_pa, ranges[0].end);
    }
}

/* ── Layout structural invariants ──────────────────────────── */

TEST_FUNC(test_arena_table_pool_inside_arena)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 4ULL * 1024 * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    /* For a low-window-only map, table_pages >= 3 (1 L0 + 1 PUD[0]
        + at least 1 PMD). */
    assert_true(got.table_pages >= 3);
    assert_true(got.table_end_pa <= got.end_pa);
    /* Per spec §3.2 (Task 3): table_base_pa follows the slab segment,
     * NOT the metadata end. The chain is:
     *   base + end_of_struct_off + slab_meta_bytes
     *     → align_up_2M → +8*2MiB → table_base_pa. */
    uint64_t sl_meta = got.base_pa + got.layout.end_of_struct_off
                     + got.slab_meta_bytes;
    uint64_t want_slab_start = (sl_meta + 0x1FFFFFULL) & ~0x1FFFFFULL;
    uint64_t want_slab_end = want_slab_start + 8ULL * (1ULL << 21);
    assert_eq(want_slab_end, got.slab_page_end_pa);
    assert_eq(got.slab_page_end_pa, got.table_base_pa);
}

TEST_FUNC(test_arena_size_matches_full_formula_chain)
{
    /* Updated for Task 3: the arena total now includes the slab
     * segment (slab_meta_bytes + 8 * 2 MiB + alignment gap) between
     * the PMM metadata and the page-table pool. The end-to-end chain
     * is exercised end-to-end via compute_arena_end's single source
     * of truth — see test_arena_layout_chain.c for the per-step
     * invariants. */
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 4ULL * 1024 * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    /* Compute the chain end-to-end from base_pa: meta_end →
     * slab_meta_end → align_up_2M → slab_page_end → table_end →
     * align_up_2M = end_pa. */
    uint64_t meta_end = got.base_pa + got.layout.end_of_struct_off;
    uint64_t slab_meta_end = meta_end + got.slab_meta_bytes;
    uint64_t slab_page_start = (slab_meta_end + 0x1FFFFFULL) & ~0x1FFFFFULL;
    uint64_t slab_page_end = slab_page_start + 8ULL * (1ULL << 21);
    uint64_t table_end = slab_page_end + (uint64_t)got.table_pages * 0x1000ULL;
    uint64_t want_end = (table_end + 0x1FFFFFULL) & ~0x1FFFFFULL;
    assert_eq(want_end, got.end_pa);
}

/* ── Sizing consistency ────────────────────────────────────── */
TEST_FUNC(test_layout_sizing_consistency)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 4ULL * 1024 * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    uint64_t span_pages = (ram[0].phys_end - ram[0].phys_start) >> 21;
    if (span_pages == 0) span_pages = 1;
    uint64_t brk = (got.base_pa + ARCH_PAGE_OFFSET + 0xFFFULL) & ~0xFFFULL;
    struct pmm_layout pure;
    rc = pmm_layout_calculate(brk, span_pages, &pure);
    assert_eq(0, rc);
    /* Every layout field must match byte-for-byte. */
    assert_true(got.layout.bits_map_off      == pure.bits_map_off);
    assert_true(got.layout.bits_length       == pure.bits_length);
    assert_true(got.layout.pages_struct_off  == pure.pages_struct_off);
    assert_true(got.layout.pages_length      == pure.pages_length);
    assert_true(got.layout.zones_struct_off  == pure.zones_struct_off);
    assert_true(got.layout.zones_length      == pure.zones_length);
    assert_true(got.layout.end_of_struct_off == pure.end_of_struct_off);
    assert_true(got.layout.total_bytes       == pure.total_bytes);
}

/* ==================== EARLY ARENA EXHAUST ==================== */

TEST_FUNC(test_reduced_capacity_reaches_planner_no_space)
{
    const struct MEMORY_RANGE ram = {
        .phys_start = 0x41000000, .phys_end = 0x60000000, .type = MEMORY_TYPE_RAM};
    struct aarch64_early_arena out;
    assert_eq(-ENOSPC, aarch64_early_arena_plan(&ram, 1, &out));
    assert_eq(0, out.base_pa);
    PMMngr.start_brk = 0xdeadbeef;
    assert_eq(-ENOSPC, aarch64_early_arena_prepare(&ram, 1));
    assert_eq(0xdeadbeef, PMMngr.start_brk);
    assert_null(aarch64_early_arena_get());
}

/* ==================== ARENA TABLE BASE SHIFT ==================== */

#define T_PAGE_2M UINT64_C(0x200000)
#define T_PAGE_4K UINT64_C(0x1000)

#define T_ARENA_BASE UINT64_C(0x41000000)
#define T_ARENA_SPAN (32ULL * 1024ULL * 1024ULL)   /* R = 32 MiB window */

/* Largest table pool this fixture plans for: 32 MiB of R plus the
 * fixed B and D windows → well under AARCH64_M1_TABLE_PAGES_MAX. */
#define T_POOL_MAX 16u

static void shift_build_single(uint64_t base, uint64_t end,
                         struct MEMORY_RANGE out[1])
{
    out[0].phys_start = base;
    out[0].phys_end   = end;
    out[0].type       = MEMORY_TYPE_RAM;
}

static int plan_32m(struct aarch64_early_arena *out)
{
    struct MEMORY_RANGE ram[1];
    shift_build_single(T_ARENA_BASE, T_ARENA_BASE + T_ARENA_SPAN, ram);
    return aarch64_early_arena_plan(ram, 1, out);
}

/* ── Step 1: table_base_pa shifted past the slab pages ──────── */

TEST_FUNC(test_shift_table_base_equals_slab_page_end)
{
    struct aarch64_early_arena a;
    int rc = plan_32m(&a);
    assert_eq(0, rc);
    /* The pool starts where the 8 reserved 2 MiB slab pages end —
     * NOT at the PMM metadata end (pre-Task-3 layout). */
    assert_eq(a.slab_page_end_pa, a.table_base_pa);
    /* slab_page_end_pa is 2 MiB aligned, so the base is too. */
    assert_true((a.table_base_pa & (T_PAGE_2M - 1u)) == 0);
    /* And the base really is past the PMM metadata end. */
    assert_true(a.table_base_pa > a.base_pa + a.layout.end_of_struct_off);
}

TEST_FUNC(test_shift_table_end_inside_arena)
{
    struct aarch64_early_arena a;
    int rc = plan_32m(&a);
    assert_eq(0, rc);
    assert_true(a.table_end_pa > a.table_base_pa);
    assert_eq(a.table_base_pa + (uint64_t)a.table_pages * T_PAGE_4K,
              a.table_end_pa);
    assert_true(a.table_end_pa <= a.end_pa);
    assert_true(a.table_pages > 0u);
}

/* ── Fake pool ops: PA cursor starts at arena.table_base_pa ───
 *
 * Each issued PA gets one 4 KiB host buffer so the builder can zero
 * and write descriptors through the resolve()d VA — exactly the
 * contract the production pool (boot_direct_map.c) satisfies. */
typedef struct {
    uint64_t next_pa;
    uint64_t end_pa;                  /* pool ceiling */
    uint64_t first_pa;                /* first PA ever issued */
    int issued;
    uint64_t pages[T_POOL_MAX][T_PAGE_4K / sizeof(uint64_t)];
} shift_pool_t;

static int shift_alloc(void *ctx, uint64_t *pa, uint64_t **va)
{
    shift_pool_t *p = (shift_pool_t *)ctx;
    if (p->next_pa + T_PAGE_4K > p->end_pa) return -ENOMEM;
    if ((size_t)p->issued >= T_POOL_MAX) return -ENOMEM;
    *pa = p->next_pa;
    if (p->issued == 0) p->first_pa = *pa;
    *va = p->pages[p->issued];
    p->next_pa += T_PAGE_4K;
    ++p->issued;
    return 0;
}

static uint64_t *shift_resolve(void *ctx, uint64_t pa)
{
    shift_pool_t *p = (shift_pool_t *)ctx;
    int i;
    if (pa < p->first_pa || pa >= p->next_pa) return NULL;
    if ((pa & (T_PAGE_4K - 1u)) != 0u) return NULL;
    i = (int)((pa - p->first_pa) / T_PAGE_4K);
    if (i < 0 || i >= T_POOL_MAX) return NULL;
    return p->pages[i];
}

/* ── Step 2: builder consumes pages from the shifted window ─── */

TEST_FUNC(test_shift_builder_consumes_table_window)
{
    struct aarch64_early_arena a;
    struct MEMORY_RANGE ram[1];
    struct aarch64_runtime_tree tree;
    struct aarch64_tree_ops ops;
    shift_pool_t pool;
    int rc = plan_32m(&a);
    assert_eq(0, rc);

    /* The fake pool draws from the arena's table window only. */
    memset(&pool, 0, sizeof(pool));
    pool.next_pa = a.table_base_pa;
    pool.end_pa  = a.table_end_pa;

    memset(&ops, 0, sizeof(ops));
    ops.ctx = &pool;
    ops.alloc = shift_alloc;
    ops.resolve = shift_resolve;

    shift_build_single(T_ARENA_BASE, T_ARENA_BASE + T_ARENA_SPAN, ram);
    rc = aarch64_runtime_tree_build(ram, 1, &a, &ops, &tree);
    assert_eq(0, rc);

    /* Every issued PA lies inside [table_base_pa, table_end_pa). */
    assert_true(pool.first_pa >= a.table_base_pa);
    assert_true(pool.first_pa < a.table_end_pa);
    assert_true(pool.next_pa <= a.table_end_pa);

    /* The published tree metadata matches the consumed window. */
    assert_eq(pool.first_pa, tree.root_pa);
    assert_eq(pool.first_pa, tree.table_base_pa);
    assert_eq(pool.next_pa, tree.table_used_end_pa);
    assert_eq((size_t)(pool.next_pa - pool.first_pa) / 4096u,
              tree.page_count);
    assert_true(tree.page_count <= a.table_pages);
}

TEST_FUNC(test_shift_builder_exhausts_at_table_end)
{
    struct aarch64_early_arena a;
    struct MEMORY_RANGE ram[1];
    struct aarch64_runtime_tree tree;
    struct aarch64_tree_ops ops;
    shift_pool_t pool;
    int rc = plan_32m(&a);
    assert_eq(0, rc);

    /* Cap the pool one page short of what the tree needs: the builder
     * must report -ENOMEM instead of spilling past table_end_pa. */
    memset(&pool, 0, sizeof(pool));
    pool.next_pa = a.table_base_pa;
    pool.end_pa  = a.table_end_pa - T_PAGE_4K;

    memset(&ops, 0, sizeof(ops));
    ops.ctx = &pool;
    ops.alloc = shift_alloc;
    ops.resolve = shift_resolve;

    shift_build_single(T_ARENA_BASE, T_ARENA_BASE + T_ARENA_SPAN, ram);
    rc = aarch64_runtime_tree_build(ram, 1, &a, &ops, &tree);
    assert_eq(-ENOMEM, rc);
    /* No page was ever issued past the real pool ceiling. */
    assert_true(pool.next_pa <= a.table_end_pa);
}

static void setup_normal(void)
{
    g_exhaust_fault = 0;
    aarch64_early_arena_reset_for_test();
}

static void setup_exhaust(void)
{
    g_exhaust_fault = 1;
    aarch64_early_arena_reset_for_test();
}

HOST_CASE(HOSTTEST_SUITE_ID, test_getter_returns_null_before_prepare, setup_normal, test_getter_returns_null_before_prepare, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_happy_512_mib_low_window, setup_normal, test_happy_512_mib_low_window, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_happy_4_gib_low_window, setup_normal, test_happy_4_gib_low_window, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_first_range_too_small_second_works, setup_normal, test_first_range_too_small_second_works, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_holes_between_ranges, setup_normal, test_holes_between_ranges, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_kernel_handoff_exclusion, setup_normal, test_kernel_handoff_exclusion, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_only_high_window_ram, setup_normal, test_only_high_window_ram, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_zone_count_overflow, setup_normal, test_zone_count_overflow, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unaligned_start, setup_normal, test_unaligned_start, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unaligned_end, setup_normal, test_unaligned_end, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_unsorted, setup_normal, test_unsorted, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_overlapping, setup_normal, test_overlapping, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_pa_at_pa_limit, setup_normal, test_pa_at_pa_limit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_ram_d_conflict, setup_normal, test_ram_d_conflict, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_non_ram_type, setup_normal, test_non_ram_type, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_zero_count, setup_normal, test_zero_count, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_count_over_cap, setup_normal, test_count_over_cap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_null_ram, setup_normal, test_null_ram, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_empty_range, setup_normal, test_empty_range, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_inverted_range, setup_normal, test_inverted_range, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_device_window_conflict_follows_runtime_window, setup_normal, test_device_window_conflict_follows_runtime_window, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_failure_zeros_out, setup_normal, test_failure_zeros_out, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_prepare_rejects_invalid_inputs_without_diagnostic_walk, setup_normal, test_prepare_rejects_invalid_inputs_without_diagnostic_walk, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_prepare_failure_preserves_start_brk, setup_normal, test_prepare_failure_preserves_start_brk, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_prepare_success_sets_start_brk, setup_normal, test_prepare_success_sets_start_brk, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_arena_table_pool_inside_arena, setup_normal, test_arena_table_pool_inside_arena, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_arena_size_matches_full_formula_chain, setup_normal, test_arena_size_matches_full_formula_chain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_layout_sizing_consistency, setup_normal, test_layout_sizing_consistency, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_reduced_capacity_reaches_planner_no_space, setup_exhaust, test_reduced_capacity_reaches_planner_no_space, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shift_table_base_equals_slab_page_end, setup_normal, test_shift_table_base_equals_slab_page_end, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shift_table_end_inside_arena, setup_normal, test_shift_table_end_inside_arena, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shift_builder_consumes_table_window, setup_normal, test_shift_builder_consumes_table_window, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_shift_builder_exhausts_at_table_end, setup_normal, test_shift_builder_exhausts_at_table_end, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
