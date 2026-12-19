/* @os01-test
 * id: test_page_table_a64_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: page-table-a64-suite
 * framework: none
 * scenarios: [memory.page.table_cleanup, memory.page.table_publish]
 */
/*
 * hosttests/cases/test_page_table_a64_suite.c — Aggregated AArch64 page table
 * smoke cleanup & root publish selftest suite.
 *
 * Aggregates:
 *   - test_page_table_cleanup.c (2 cases, 9 static asserts)
 *   - test_page_table_publish.c (1 case, 12 static asserts)
 */
#include <test_framework.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <arch/aarch64/early_arena.h>
#include <arch/aarch64/page_table_selftest.h>
#include <arch/aarch64/runtime_tree.h>
#include <memory/pmm.h>

#define HOSTTEST_SUITE_ID "hosttests"

/* ── Shared logging stubs ──────────────────────────────────────── */
int g_log_level = 3;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

/* ── Cleanup section mock state ────────────────────────────────── */
static uint64_t cleanup_tables[3][512] __attribute__((aligned(4096)));
static uint64_t cleanup_data[512] __attribute__((aligned(4096)));
static uint64_t cleanup_root[512], cleanup_freed[4];
static unsigned cleanup_nfree;
static bool cleanup_flushed;
static struct aarch64_early_arena cleanup_arena = {
    .base_pa = 0x41000000,
    .end_pa = 0x41200000,
};

const struct aarch64_early_arena *aarch64_early_arena_get(void)
{
    return &cleanup_arena;
}

bool pmm_4k_page_allocated(uint64_t pa)
{
    for (size_t i = 0; i < 3; i++)
        if (pa == (uintptr_t)cleanup_tables[i])
            return true;
    return pa == (uintptr_t)cleanup_data;
}

void aarch64_tlb_flush_all(void)
{
    assert_eq(0, cleanup_root[256]);
    cleanup_flushed = true;
}

void free_4k_page(uint64_t pa)
{
    assert_true(cleanup_flushed);
    for (size_t i = 0; i < cleanup_nfree; i++)
        assert_true(pa != cleanup_freed[i]);
    cleanup_freed[cleanup_nfree++] = pa;
}

static void setup_cleanup(void)
{
    memset(cleanup_root, 0, sizeof(cleanup_root));
    memset(cleanup_tables, 0, sizeof(cleanup_tables));
    memset(cleanup_freed, 0, sizeof(cleanup_freed));
    cleanup_nfree = 0;
    cleanup_flushed = false;
}

static void case_every_partial_depth_detaches_before_free(void)
{
    for (size_t depth = 0; depth <= 3; depth++) {
        memset(cleanup_root, 0, sizeof(cleanup_root));
        memset(cleanup_tables, 0, sizeof(cleanup_tables));
        cleanup_nfree = 0;
        cleanup_flushed = false;
        if (depth)
            cleanup_root[256] = (uintptr_t)cleanup_tables[0] | 3;
        for (size_t i = 1; i < depth; i++)
            cleanup_tables[i - 1][0] = (uintptr_t)cleanup_tables[i] | 3;
        assert_eq(0, aarch64_page_table_smoke_cleanup(cleanup_root, (uintptr_t)cleanup_data));
        assert_eq(depth + 1, cleanup_nfree);
        assert_eq(0, cleanup_root[256]);
    }
}

static void case_unknown_table_retains_all_resources(void)
{
    memset(cleanup_root, 0, sizeof(cleanup_root));
    cleanup_root[256] = 0x123003;
    cleanup_nfree = 0;
    cleanup_flushed = false;
    assert_eq(-EIO, aarch64_page_table_smoke_cleanup(cleanup_root, (uintptr_t)cleanup_data));
    assert_eq(0, cleanup_nfree);
    assert_false(cleanup_flushed);
}

HOST_CASE(HOSTTEST_SUITE_ID, every_partial_depth_detaches_before_free,
          setup_cleanup, case_every_partial_depth_detaches_before_free, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, unknown_table_retains_all_resources,
          setup_cleanup, case_unknown_table_retains_all_resources, NULL);

/* ── Publish section mock state ────────────────────────────────── */
struct Physical_Memory_Manager PMMngr;
static struct Zone publish_zone;
static struct Page publish_frame = {.phy_address = 0x80000000};
static uint64_t publish_root = 0x40210000, publish_pa, publish_expected;
static bool publish_claim_allowed = true;
static unsigned publish_releases;
static uint64_t publish_claim_start;
static struct aarch64_runtime_tree publish_tree = {
    .root_pa = 0x40210000,
    .table_base_pa = 0x40210000,
    .table_used_end_pa = 0x40216000,
};
static uint64_t publish_starts[8], publish_ends[8];
static unsigned publish_nr;
static bool publish_probe_mapped = false;

uint64_t aarch64_runtime_root_address(void) { return (uintptr_t)&publish_root; }
uint64_t aarch64_probe_pa_address(void) { return (uintptr_t)&publish_pa; }
uint64_t aarch64_probe_expected_address(void) { return (uintptr_t)&publish_expected; }
uint64_t aarch64_read_ttbr1(void) { return publish_root; }
const struct aarch64_runtime_tree *aarch64_runtime_tree_get(void) { return &publish_tree; }

struct Page *pmm_claim_free_frame(uint64_t start, uint64_t end, bool reverse)
{
    (void)end;
    (void)reverse;
    publish_claim_start = start;
    return publish_claim_allowed ? &publish_frame : NULL;
}

void free_pages(struct Page *p, int32_t n)
{
    (void)p;
    (void)n;
    publish_releases++;
}

static void publish_clean(uint64_t s, uint64_t e, uint64_t line)
{
    assert_true(line == 32 || line == 64 || line == 128);
    publish_starts[publish_nr] = s;
    publish_ends[publish_nr++] = e;
}

static void setup_publish(void)
{
    if (!publish_probe_mapped) {
        void *p = mmap((void *)0x80000000, 0x200000, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (p == MAP_FAILED)
            exit(2);
        publish_probe_mapped = true;
    }
    memset(&PMMngr, 0, sizeof(PMMngr));
    memset(&publish_zone, 0, sizeof(publish_zone));
    publish_root = 0x40210000;
    publish_pa = 0;
    publish_expected = 0;
    publish_claim_allowed = true;
    publish_releases = 0;
    publish_claim_start = 0;
    publish_nr = 0;
}

static void case_outside_preferred_no_fallback_and_timeout_retains(void)
{
    publish_zone.zone_end_address = 0xc0000000;
    PMMngr.zones_struct = &publish_zone;
    PMMngr.zones_size = 1;
    publish_claim_allowed = false;
    assert_eq(-ENOMEM, aarch64_page_table_probe_prepare());
    assert_eq(0x80000000, publish_claim_start);
    publish_claim_allowed = true;
    assert_eq(0, aarch64_page_table_probe_prepare());
    assert_eq(0, aarch64_page_table_ap_verify(1));
    aarch64_page_table_probe_finish(false);
    assert_eq(0, publish_releases);
    assert_eq(0, aarch64_page_table_ap_verify(2));
    for (uint64_t line = 32; line <= 128; line *= 2) {
        publish_nr = 0;
        aarch64_publish_cache_ranges(publish_clean, line);
        assert_eq(5, publish_nr);
        assert_eq(0x6000, publish_ends[0] - publish_starts[0]);
        assert_eq(4096, publish_ends[4] - publish_starts[4]);
    }
    aarch64_page_table_probe_finish(true);
    assert_eq(1, publish_releases);
    aarch64_page_table_probe_finish(true);
    assert_eq(1, publish_releases);
}

HOST_CASE(HOSTTEST_SUITE_ID, outside_preferred_no_fallback_and_timeout_retains,
          setup_publish, case_outside_preferred_no_fallback_and_timeout_retains, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
