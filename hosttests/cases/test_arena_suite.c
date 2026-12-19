/* @os01-test
 * id: test_arena_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: arena-suite
 * scenarios: []
 */
/* Aggregated early_arena host suite (12 cases: layout_chain + 2gib_boundary + candidate_slab_bytes). */
#include "page_table_test_runner.h"
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <arch/aarch64/early_arena.h>
#include <arch/mmu.h>
#include <memory/memory_map.h>
#include <memory/pmm.h>
#include <memory/pmm_boot.h>
#include <memory/slab.h>

int g_log_level = 3;
int ktest_fault_active(const char *name) { (void)name; return 0; }
static char g_log_capture[8192];
static size_t g_log_capture_len = 0;
extern int vsnprintf(char *buf, unsigned long size, const char *fmt, va_list args);
void _log_err_impl(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_log_capture_len < sizeof(g_log_capture)) {
        g_log_capture_len += (size_t)vsnprintf(
            g_log_capture + g_log_capture_len,
            sizeof(g_log_capture) - g_log_capture_len, fmt, ap);
    }
    va_end(ap);
}
static void log_capture_reset(void) { g_log_capture_len = 0; g_log_capture[0] = '\0'; }
static int log_capture_contains(const char *needle)
{
    size_t n = 0;
    while (needle[n] != '\0') ++n;
    if (g_log_capture_len < n) return 0;
    for (size_t i = 0u; i + n <= g_log_capture_len; ++i) {
        size_t j;
        for (j = 0u; j < n; ++j)
            if (g_log_capture[i + j] != needle[j]) break;
        if (j == n) return 1;
    }
    return 0;
}
int color_printk(unsigned int FRcolor, unsigned int BKcolor,
                 const char *fmt, ...)
{
    (void)FRcolor; (void)BKcolor; (void)fmt;
    return 0;
}
size_t slab_init(void) { return 0; }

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

/* ── layout_chain cases ── */
static void build_single(uint64_t base, uint64_t end,
                         struct MEMORY_RANGE out[1])
{
    out[0].phys_start = base;
    out[0].phys_end   = end;
    out[0].type       = MEMORY_TYPE_RAM;
}

/* Spec §3.2: pmm metadata end = base + end_of_struct_off (NOT total_bytes,
 * which adds a 4 KiB slack). */
static uint64_t meta_end_pa(uint64_t base_pa, const struct pmm_layout *l)
{
    return base_pa + l->end_of_struct_off;
}

/* Spec §3.2: arena_end chain via checked overflow at every step. */
static uint64_t expected_arena_end(uint64_t base_pa,
                                   const struct pmm_layout *l,
                                   size_t table_pages)
{
    uint64_t sl_meta = meta_end_pa(base_pa, l) + slab_layout_compute().meta_bytes;
    uint64_t slab_start = (sl_meta + PAGE_2M_SIZE - 1u) & ~(PAGE_2M_SIZE - 1u);
    uint64_t slab_end   = slab_start + 8ULL * PAGE_2M_SIZE;
    uint64_t table_end  = slab_end + (uint64_t)table_pages * 0x1000ULL;
    return (table_end + PAGE_2M_SIZE - 1u) & ~(PAGE_2M_SIZE - 1u);
}

/* ── Chain invariants on the happy 64 MiB low-window path ── */

static void test_layout_chain_slab_meta_bytes(void)
{
    /* 64 MiB low window: enough for metadata + slab_meta + 8 * 2 MiB
     * + a small table pool. */
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 64ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    /* slab_meta_bytes == slab_layout_compute().meta_bytes (single source of truth). */
    struct slab_layout sl = slab_layout_compute();
    assert_eq(sl.meta_bytes, got.slab_meta_bytes);
    assert_eq(sl.reserved_2m_pages, 8ULL);
}

static void test_layout_chain_slab_page_start_end(void)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 64ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    uint64_t sl_meta = meta_end_pa(got.base_pa, &got.layout)
                     + got.slab_meta_bytes;
    uint64_t want_slab_start =
        (sl_meta + PAGE_2M_SIZE - 1u) & ~(PAGE_2M_SIZE - 1u);
    assert_eq(want_slab_start, got.slab_page_start_pa);
    /* Must already be 2 MiB aligned. */
    assert_true((got.slab_page_start_pa & (PAGE_2M_SIZE - 1u)) == 0);
    uint64_t want_slab_end = got.slab_page_start_pa + 8ULL * PAGE_2M_SIZE;
    assert_eq(want_slab_end, got.slab_page_end_pa);
}

static void test_layout_chain_table_base_after_slab_end(void)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 64ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    /* table_base_pa MUST equal slab_page_end_pa (already 2M aligned,
     * so no extra padding needed between slab pages and table pool). */
    assert_eq(got.slab_page_end_pa, got.table_base_pa);
    /* table_base_pa is 2 MiB aligned (slab_end is 2 MiB aligned). */
    assert_true((got.table_base_pa & (PAGE_2M_SIZE - 1u)) == 0);
}

static void test_layout_chain_arena_end_aligns_2m(void)
{
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 64ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    /* table_end_pa = table_base_pa + table_pages * 4 KiB. */
    uint64_t want_table_end = got.table_base_pa
                            + (uint64_t)got.table_pages * 0x1000ULL;
    assert_eq(want_table_end, got.table_end_pa);
    /* end_pa = align_up_2M(table_end_pa). */
    uint64_t want_end = (want_table_end + PAGE_2M_SIZE - 1u)
                      & ~(PAGE_2M_SIZE - 1u);
    assert_eq(want_end, got.end_pa);
    /* end_pa must be 2 MiB aligned. */
    assert_true((got.end_pa & (PAGE_2M_SIZE - 1u)) == 0);
}

static void test_layout_chain_full_formula_match(void)
{
    /* Cross-check the full chain against the expected-calculator
     * helper. End-to-end contract: every field matches the spec
     * formula. */
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 64ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    uint64_t want_end = expected_arena_end(got.base_pa, &got.layout,
                                           got.table_pages);
    assert_eq(want_end, got.end_pa);
}

static void test_layout_chain_arena_inside_input_range(void)
{
    /* Sanity: arena must be fully inside the input range. */
    struct MEMORY_RANGE ram[1];
    build_single(0x41000000ULL, 0x41000000ULL + 64ULL * 1024 * 1024, ram);
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    assert_true(got.base_pa >= ram[0].phys_start);
    assert_true(got.end_pa <= ram[0].phys_end);
}


HOST_CASE(arena_suite, layout_chain_slab_meta_bytes, NULL, test_layout_chain_slab_meta_bytes, NULL);
HOST_CASE(arena_suite, layout_chain_slab_page_start_end, NULL, test_layout_chain_slab_page_start_end, NULL);
HOST_CASE(arena_suite, layout_chain_table_base_after_slab_end, NULL, test_layout_chain_table_base_after_slab_end, NULL);
HOST_CASE(arena_suite, layout_chain_arena_end_aligns_2m, NULL, test_layout_chain_arena_end_aligns_2m, NULL);
HOST_CASE(arena_suite, layout_chain_full_formula_match, NULL, test_layout_chain_full_formula_match, NULL);
HOST_CASE(arena_suite, layout_chain_arena_inside_input_range, NULL, test_layout_chain_arena_inside_input_range, NULL);

/* ── 2gib_boundary cases ── */
/* ── The 2 GiB preflight guard ──────────────────────────────── */

static void test_slab_page_end_past_2gib_fails(void)
{
    /* The HIGH-only range injection forces the candidate base close
     * to 2 GiB so the candidate scan can't find any range that fits
     * the formula chain AND keeps slab_page_end under HI. The range
     * [0x7F000000, 0x80200000) is the minimal case: intersection
     * [0x7F000000, 0x80000000) = 16 MiB which is smaller than the
     * formula chain's arena_bytes_est (~20 MiB including slab_meta
     * + 8 * 2 MiB + alignment), so the candidate scan rejects it.
     * The diagnostic path inside log_failure_diagnostic flags this
     * as the "FATAL: arena exceeds 2 GiB" failure mode. */
    struct MEMORY_RANGE ram[1] = {
        { .phys_start = 0x7F000000ULL, .phys_end = 0x80200000ULL,
          .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena out;
    int rc = aarch64_early_arena_plan(ram, 1, &out);
    /* The planner must refuse — the candidate scan can't find any
     * range whose intersection holds the full arena chain. */
    assert_true(rc < 0);
    /* On failure, *out is zeroed per the planner contract. */
    assert_eq(0, out.base_pa);
    assert_eq(0, out.end_pa);
}

static void test_prepare_at_2gib_keeps_start_brk_canary(void)
{
    /* Same injection via prepare() so we exercise the diagnostic
     * path. The diagnostic prints "FATAL: arena exceeds 2 GiB" (mock
     * _log_err_impl just drops it). The canary invariant must hold:
     * PMMngr.start_brk is untouched on failure. */
    extern struct Physical_Memory_Manager PMMngr;
    const uint64_t canary = UINT64_C(0xfeedf00ddeadbeef);
    PMMngr.start_brk = canary;
    log_capture_reset();
    struct MEMORY_RANGE ram[1] = {
        { .phys_start = 0x7F000000ULL, .phys_end = 0x80200000ULL,
          .type = MEMORY_TYPE_RAM },
    };
    int rc = aarch64_early_arena_prepare(ram, 1);
    assert_true(rc < 0);
    /* The mandated diagnostic text must be present even though the
     * refusal happens in the candidate scan (need ~20 MiB << window). */
    assert_true(log_capture_contains("FATAL: arena exceeds 2 GiB"));
    /* The canary survives a refused prepare. */
    assert_eq(canary, PMMngr.start_brk);
    /* The arena was never published (getter returns NULL). */
    assert_null((void *)aarch64_early_arena_get());
}

static void test_arena_just_under_2gib_succeeds(void)
{
    /* Negative control: a candidate whose slab_page_end stays under
     * 2 GiB MUST still succeed. Place the candidate at 0x41000000
     * with a wide input — slab_page_end stays well under 2 GiB. */
    struct MEMORY_RANGE ram[1] = {
        { .phys_start = 0x41000000ULL, .phys_end = 0x7C000000ULL,
          .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 1, &got);
    assert_eq(0, rc);
    assert_true(got.slab_page_end_pa <= 0x80000000ULL);
    assert_true(got.end_pa <= 0x80000000ULL);
}


HOST_CASE(arena_suite, slab_page_end_past_2gib_fails, NULL, test_slab_page_end_past_2gib_fails, NULL);
HOST_CASE(arena_suite, prepare_at_2gib_keeps_start_brk_canary, NULL, test_prepare_at_2gib_keeps_start_brk_canary, NULL);
HOST_CASE(arena_suite, arena_just_under_2gib_succeeds, NULL, test_arena_just_under_2gib_succeeds, NULL);

/* ── candidate_slab_bytes cases ── */
/* ── Candidate filter must include slab segment bytes ───────── */

static void test_candidate_scan_includes_slab_bytes(void)
{
    /* Two ranges, both 2 MiB-aligned. Range 0 is intentionally too
     * small for the full arena; range 1 is more than sufficient. */
    struct MEMORY_RANGE ram[2] = {
        { .phys_start = 0x41000000ULL, .phys_end = 0x41200000ULL,
          .type = MEMORY_TYPE_RAM },
        { .phys_start = 0x50000000ULL, .phys_end = 0x60000000ULL,
          .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 2, &got);
    assert_eq(0, rc);
    /* The candidate MUST be inside range 1, not range 0. */
    assert_true(got.base_pa >= 0x50000000ULL);
    assert_true(got.end_pa   <= 0x60000000ULL);
    /* And specifically NOT inside range 0. */
    assert_true(got.end_pa > 0x41200000ULL || got.base_pa >= 0x50000000ULL);
}

static void test_first_range_2mib_rejected(void)
{
    /* Negative control: a single 2 MiB range in the LOW window is
     * rejected by the candidate filter (slab segment alone needs
     * 16 MiB before table pages). The failure leaves PMMngr.start_brk
     * untouched via prepare(). */
    extern struct Physical_Memory_Manager PMMngr;
    const uint64_t canary = UINT64_C(0xcafebabecafebabe);
    PMMngr.start_brk = canary;
    struct MEMORY_RANGE ram[1] = {
        { .phys_start = 0x41000000ULL, .phys_end = 0x41200000ULL,
          .type = MEMORY_TYPE_RAM },
    };
    int rc = aarch64_early_arena_prepare(ram, 1);
    assert_true(rc < 0);
    assert_eq(canary, PMMngr.start_brk);
}

static void test_candidate_with_full_room_succeeds(void)
{
    /* Sanity check: when the first range IS large enough, the planner
     * picks it (not a later range). This guards against a
     * regression where the new candidate filter accidentally rejects
     * the first legal candidate. */
    struct MEMORY_RANGE ram[2] = {
        { .phys_start = 0x41000000ULL, .phys_end = 0x60000000ULL,
          .type = MEMORY_TYPE_RAM },
        { .phys_start = 0x70000000ULL, .phys_end = 0x80000000ULL,
          .type = MEMORY_TYPE_RAM },
    };
    struct aarch64_early_arena got;
    int rc = aarch64_early_arena_plan(ram, 2, &got);
    assert_eq(0, rc);
    assert_true(got.base_pa >= 0x41000000ULL);
    assert_true(got.end_pa   <= 0x60000000ULL);
}


HOST_CASE(arena_suite, candidate_scan_includes_slab_bytes, NULL, test_candidate_scan_includes_slab_bytes, NULL);
HOST_CASE(arena_suite, first_range_2mib_rejected, NULL, test_first_range_2mib_rejected, NULL);
HOST_CASE(arena_suite, candidate_with_full_room_succeeds, NULL, test_candidate_with_full_room_succeeds, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
