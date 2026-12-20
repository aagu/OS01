/* @os01-test
 * id: test_pmm_reservation_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: pmm-reservation-suite
 * scenarios: [monitor.monitor.pmm]
 */
/* Aggregated PMM RAM-relative index & page table reservation host suite. */
#include "page_table_test_runner.h"

#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#include <memory/memory_map.h>
#include <memory/pmm.h>
#include <memory/pmm_arch.h>
#include <memory/memory.h>
#include <core/bootinfo.h>
#include "../mock/pmm_include/arch/spinlock.h"

extern struct Physical_Memory_Manager PMMngr;
extern uint32_t ZONE_DMA_INDEX;

/* ── link stubs for externs pmm.o references ──────────────
 * The production pmm.c calls g_log_level / _log_err_impl / color_printk /
 * slab_init / pmm_arch_normalize / pmm_arch_zone_split / pmm_layout_calculate.
 * We provide host-side no-ops for the first four; pmm_arch_normalize +
 * zone_split are satisfied by pmm_arch_default.o (linked via Makefile);
 * pmm_layout_calculate is satisfied by pmm_boot_production.o. */
int g_log_level = 3;   /* LOG_ERR */
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
int color_printk(unsigned int FRcolor, unsigned int BKcolor,
                 const char *fmt, ...)
{
    (void)FRcolor; (void)BKcolor; (void)fmt;
    return 0;
}
size_t slab_init(void) { return 0; }

/* ── Fixture ────────────────────────────────────────────────
 * 3 zones * 128 frames = 384 frames total. Each frame is 2 MiB. The
 * 2-MiB-aligned regions are placed at BASE, BASE+ZONE_SPAN+HOLE_SPAN,
 * BASE+2*(ZONE_SPAN+HOLE_SPAN). Holes between zones leave NULL zone_struct
 * rows in pages_struct. The RAM-relative index of the first frame is 0. */
#define N_FRAMES_PER_ZONE 128UL
#define ZONE_SPAN         (N_FRAMES_PER_ZONE * PAGE_2M_SIZE)  /* 256 MiB */
#define HOLE_SPAN         ZONE_SPAN
#define N_ZONES           3UL
#define N_TOTAL_FRAMES    (N_ZONES * N_FRAMES_PER_ZONE)        /* 384 */
#define BITS_LENGTH       (((N_TOTAL_FRAMES + 63UL) & ~63UL) / 8UL)
#define BITS_WORDS        (BITS_LENGTH / sizeof(uint64_t))

static struct Page   fixture_pages[N_TOTAL_FRAMES];
static struct Zone   fixture_zones[N_ZONES];
static uint64_t      fixture_bits[BITS_WORDS];
static uint64_t      fixture_lowest_pa;   /* = pages_struct[0].phy_address */

/* Reset PMMngr + fixture to a sparse 3-zone layout at base_pa. */
static void setup_sparse(uint64_t base_pa)
{
    fixture_lowest_pa = base_pa;
    memset(fixture_pages, 0, sizeof(fixture_pages));
    memset(fixture_zones, 0, sizeof(fixture_zones));
    memset(fixture_bits,  0, sizeof(fixture_bits));

    for (size_t zi = 0; zi < N_ZONES; zi++) {
        uint64_t zone_start = base_pa + zi * (ZONE_SPAN + HOLE_SPAN);
        uint64_t zone_end   = zone_start + ZONE_SPAN;
        struct Zone *z = &fixture_zones[zi];
        z->zone_start_address = zone_start;
        z->zone_end_address   = zone_end;
        z->zone_length        = ZONE_SPAN;
        z->page_using_count   = 0;
        z->page_free_count    = N_FRAMES_PER_ZONE;
        z->total_pages_link   = 0;
        z->attribute          = 0;
        z->manager_struct     = &PMMngr;
        z->pages_group        = &fixture_pages[zi * N_FRAMES_PER_ZONE];
        z->pages_length       = N_FRAMES_PER_ZONE;
        for (size_t j = 0; j < N_FRAMES_PER_ZONE; j++) {
            struct Page *p = &fixture_pages[zi * N_FRAMES_PER_ZONE + j];
            p->zone_struct     = z;
            p->phy_address     = zone_start + j * PAGE_2M_SIZE;
            p->attribute       = 0;
            p->reference_count = 0;
            p->age             = 0;
            /* mark free (bit cleared) — production pmm_init Step 4 XORs
             * the bit to flip a fully-set 0xff buffer; our test starts
             * with a zero buffer so clearing the bit means free. */
            uint64_t rel_idx = (uint64_t)(p - fixture_pages);
            fixture_bits[rel_idx >> 6] &= ~(1UL << (rel_idx % 64));
        }
    }

    /* Holes: leave the corresponding pages_struct slots zone_struct=NULL
     * and the bit cleared. pages_struct is densely packed (RAM-relative
     * indices 0..N_TOTAL_FRAMES-1), so the holes between zones must NOT
     * be represented in pages_struct — i.e. pages_struct[ZONE_END_i..HOLE_END_i)
     * is NOT allocated. Our fixture therefore omits those indices entirely;
     * pages_struct has only N_TOTAL_FRAMES entries (one per represented
     * frame, packed in RAM-relative order). This mirrors pmm_init Step 4
     * which only assigns pages_struct slots to represented RAM. */
    PMMngr.pages_struct  = fixture_pages;
    PMMngr.pages_size    = N_TOTAL_FRAMES;
    PMMngr.pages_length  = N_TOTAL_FRAMES * sizeof(struct Page);
    PMMngr.bits_map      = fixture_bits;
    PMMngr.bits_size     = N_TOTAL_FRAMES;
    PMMngr.bits_length   = BITS_LENGTH;
    PMMngr.zones_struct  = fixture_zones;
    PMMngr.zones_size    = N_ZONES;
    PMMngr.zones_length  = N_ZONES * sizeof(struct Zone);
    PMMngr.start_brk     = 0;
    PMMngr.end_of_struct = 0;
    ZONE_DMA_INDEX       = 0;
}

/* Convenience: how many RAM-relative page indices fall in [pa_lo, pa_hi). */
static size_t count_reserved(uint64_t pa_lo, uint64_t pa_hi)
{
    size_t n = 0;
    for (size_t i = 0; i < N_TOTAL_FRAMES; i++) {
        uint64_t pa = fixture_pages[i].phy_address;
        if (pa >= pa_lo && pa < pa_hi &&
            (fixture_bits[i >> 6] & (1UL << (i % 64)))) n++;
    }
    return n;
}

/* ── pmm_reserve_boot_ranges: sparse zones ─────────────────
 * Reserve the first 64 frames of zone 0 + the first 64 frames of zone 2.
 * Holes (no entries in pages_struct) must NOT flip any bits. Zone 1's
 * frames stay free. */
static void test_reserve_sparse_zones(void)
{
    setup_sparse(0);
    uint64_t z0_start = fixture_lowest_pa;
    uint64_t z0_end   = z0_start + 64 * PAGE_2M_SIZE;
    uint64_t z2_start = fixture_lowest_pa + 2 * (ZONE_SPAN + HOLE_SPAN);
    uint64_t z2_end   = z2_start + 64 * PAGE_2M_SIZE;
    struct pmm_phys_range ranges[2] = {
        { .start = z0_start, .end = z0_end },
        { .start = z2_start, .end = z2_end },
    };

    int rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 2);
    assert_eq(0, rc);
    assert_eq((size_t)64, count_reserved(z0_start, z0_end));
    assert_eq((size_t)64, count_reserved(z2_start, z2_end));
    /* Zone 1 untouched. */
    uint64_t z1_start = fixture_lowest_pa + (ZONE_SPAN + HOLE_SPAN);
    uint64_t z1_end   = z1_start + ZONE_SPAN;
    assert_eq((size_t)0, count_reserved(z1_start, z1_end));
}

/* ── pmm_reserve_boot_ranges: non-zero lowest PA ────────── */
static void test_reserve_nonzero_base(void)
{
    const uint64_t base = 0x40000000ULL;   /* 1 GiB */
    setup_sparse(base);
    uint64_t z0_start = base;
    uint64_t z0_end   = z0_start + 32 * PAGE_2M_SIZE;
    struct pmm_phys_range ranges[1] = { { .start = z0_start, .end = z0_end } };

    int rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 1);
    assert_eq(0, rc);
    /* Bit indices are RAM-relative: the first 32 bits in the bitmap
     * (i.e. the low half of word 0) must be set. */
    assert_eq((uint64_t)((1UL << 32) - 1UL), fixture_bits[0]);
    assert_eq((size_t)32, count_reserved(z0_start, z0_end));
    /* Pages struct phy_address remains absolute (RAM base + rel * 2M). */
    assert_true(fixture_pages[0].phy_address == base);
    assert_true(fixture_pages[31].phy_address == base + 31 * PAGE_2M_SIZE);
}

/* ── pmm_reserve_boot_ranges: arena in second zone ──────── */
static void test_reserve_arena_in_second_zone(void)
{
    setup_sparse(0);
    uint64_t z1_start = fixture_lowest_pa + (ZONE_SPAN + HOLE_SPAN);
    /* Arena lives somewhere in the middle of zone 1, with a 2-frame
     * alignment on either side left free. */
    uint64_t arena_lo = z1_start + 32 * PAGE_2M_SIZE;
    uint64_t arena_hi = arena_lo  + 4 * PAGE_2M_SIZE;
    struct pmm_phys_range ranges[1] = { { .start = arena_lo, .end = arena_hi } };

    int rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 1);
    assert_eq(0, rc);
    assert_eq((size_t)4, count_reserved(arena_lo, arena_hi));
    /* Frames before and after the arena remain free. */
    assert_eq((size_t)0, count_reserved(z1_start, arena_lo));
    assert_eq((size_t)0, count_reserved(arena_hi, z1_start + ZONE_SPAN));
}

/* ── pmm_reserve_boot_ranges: adjacent frames ─────────────
 * Reserve the trailing 16 frames of zone 0 AND the leading 16 frames of
 * zone 2 as two adjacent ranges. The bitmap must reflect the boundary
 * without bleed (zone 1 untouched, hole untouched). */
static void test_reserve_adjacent_frames(void)
{
    setup_sparse(0);
    uint64_t z0_lo = fixture_lowest_pa + (ZONE_SPAN - 16 * PAGE_2M_SIZE);
    uint64_t z0_hi = fixture_lowest_pa + ZONE_SPAN;
    uint64_t z2_lo = fixture_lowest_pa + 2 * (ZONE_SPAN + HOLE_SPAN);
    uint64_t z2_hi = z2_lo + 16 * PAGE_2M_SIZE;
    struct pmm_phys_range ranges[2] = {
        { .start = z0_lo, .end = z0_hi },
        { .start = z2_lo, .end = z2_hi },
    };
    int rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 2);
    assert_eq(0, rc);
    assert_eq((size_t)16, count_reserved(z0_lo, z0_hi));
    assert_eq((size_t)16, count_reserved(z2_lo, z2_hi));
    /* The trailing 16 frames of zone 0 are at indices [112,128) in
     * pages_struct; verify the corresponding bits in the bitmap. */
    uint64_t word = fixture_bits[112 >> 6];
    uint64_t mask = ((1UL << 16) - 1UL) << (112 % 64);
    assert_eq(mask, word);
    /* Zone 2's leading 16 frames are at indices [256,272). */
    word = fixture_bits[256 >> 6];
    mask = ((1UL << 16) - 1UL) << (256 % 64);
    assert_eq(mask, word);
}

/* ── pmm_reserve_boot_ranges: double reservation is idempotent ── */
static void test_reserve_idempotent(void)
{
    setup_sparse(0);
    uint64_t z0_lo = fixture_lowest_pa;
    uint64_t z0_hi = z0_lo + 8 * PAGE_2M_SIZE;
    struct pmm_phys_range ranges[1] = { { .start = z0_lo, .end = z0_hi } };

    int rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 1);
    assert_eq(0, rc);
    /* Capture state after first call. */
    uint64_t bits_after_first[BITS_WORDS];
    memcpy(bits_after_first, fixture_bits, sizeof(fixture_bits));
    size_t using0_first = fixture_zones[0].page_using_count;
    size_t free0_first  = fixture_zones[0].page_free_count;
    size_t link0_first  = fixture_zones[0].total_pages_link;

    /* Second call: must not change anything. */
    rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 1);
    assert_eq(0, rc);
    assert_eq(0, memcmp(bits_after_first, fixture_bits, sizeof(fixture_bits)));
    assert_eq(using0_first, fixture_zones[0].page_using_count);
    assert_eq(free0_first,  fixture_zones[0].page_free_count);
    assert_eq(link0_first,  fixture_zones[0].total_pages_link);
}

/* ── pmm_reserve_boot_ranges: overlapping ranges ──────────
 * Two ranges overlap by 4 frames. The overlap region must be reserved
 * exactly once; total counters across the union match the union size. */
static void test_reserve_overlapping_ranges(void)
{
    setup_sparse(0);
    uint64_t r1_lo = fixture_lowest_pa;
    uint64_t r1_hi = r1_lo + 32 * PAGE_2M_SIZE;
    uint64_t r2_lo = r1_lo + 28 * PAGE_2M_SIZE;     /* overlap = 4 frames */
    uint64_t r2_hi = r1_lo + 64 * PAGE_2M_SIZE;
    struct pmm_phys_range r1 = { .start = r1_lo, .end = r1_hi };
    struct pmm_phys_range r2 = { .start = r2_lo, .end = r2_hi };

    int rc = pmm_reserve_boot_ranges(&PMMngr, r1.start ? &r1 : &r1, 1);
    assert_eq(0, rc);
    rc = pmm_reserve_boot_ranges(&PMMngr, &r2, 1);
    assert_eq(0, rc);
    /* Union spans [r1_lo, r2_hi) = 64 frames. */
    assert_eq((size_t)64, count_reserved(r1_lo, r2_hi));
    assert_eq((uint64_t)64, fixture_zones[0].page_using_count);
    assert_eq((uint64_t)(N_FRAMES_PER_ZONE - 64), fixture_zones[0].page_free_count);
}

/* ── pmm_reserve_boot_ranges: invalid inputs ────────────── */
static void test_reserve_invalid_inputs(void)
{
    setup_sparse(0);
    /* count > 0 with NULL ranges */
    struct pmm_phys_range dummy = { .start = 0, .end = PAGE_2M_SIZE };
    assert_eq(-EINVAL, pmm_reserve_boot_ranges(&PMMngr, NULL, 1));
    /* NULL pm */
    assert_eq(-EINVAL, pmm_reserve_boot_ranges(NULL, &dummy, 1));
    /* start > end */
    struct pmm_phys_range bad = { .start = PAGE_2M_SIZE, .end = 0 };
    assert_eq(-EINVAL, pmm_reserve_boot_ranges(&PMMngr, &bad, 1));
    /* start == end (zero-length) */
    struct pmm_phys_range zero = { .start = 0, .end = 0 };
    assert_eq(-EINVAL, pmm_reserve_boot_ranges(&PMMngr, &zero, 1));
    /* unaligned start */
    struct pmm_phys_range unaligned = { .start = 1, .end = PAGE_2M_SIZE };
    assert_eq(-EINVAL, pmm_reserve_boot_ranges(&PMMngr, &unaligned, 1));
    /* unaligned end */
    struct pmm_phys_range unaligned_end = {
        .start = 0, .end = PAGE_2M_SIZE + 1
    };
    assert_eq(-EINVAL, pmm_reserve_boot_ranges(&PMMngr, &unaligned_end, 1));
    /* count == 0 is a valid no-op */
    assert_eq(0, pmm_reserve_boot_ranges(&PMMngr, NULL, 0));
    /* nothing got reserved by any of the failed calls */
    assert_eq((size_t)0, count_reserved(0, UINT64_MAX));
}

/* ── pmm_reserve_boot_ranges: bitmap/counter/attribute assertions ──
 * Verify the production helpers actually mark pages with the right
 * attribute, the right flags, the right counter delta. */
static void test_reserve_sets_attributes_and_counters(void)
{
    setup_sparse(0);
    uint64_t lo = fixture_lowest_pa + 10 * PAGE_2M_SIZE;
    uint64_t hi = lo + 6 * PAGE_2M_SIZE;
    struct pmm_phys_range ranges[1] = { { .start = lo, .end = hi } };

    int rc = pmm_reserve_boot_ranges(&PMMngr, ranges, 1);
    assert_eq(0, rc);
    for (size_t i = 0; i < N_TOTAL_FRAMES; i++) {
        struct Page *p = &fixture_pages[i];
        bool in_range = (p->phy_address >= lo && p->phy_address < hi);
        if (in_range) {
            /* Reserved: bit set, attribute carries PTable_Mapped +
             * Kernel_Init + Kernel, refcount > 0 (page_init bumped it). */
            uint64_t word = fixture_bits[i >> 6];
            assert_true(word & (1UL << (i % 64)));
            assert_true(p->attribute & PG_PTable_Mapped);
            assert_true(p->attribute & PG_Kernel_Init);
            assert_true(p->attribute & PG_Kernel);
            assert_true(p->reference_count >= 1);
        } else {
            assert_eq(0, fixture_bits[i >> 6] & (1UL << (i % 64)));
        }
    }
    assert_eq((uint64_t)6, fixture_zones[0].page_using_count);
    assert_eq((uint64_t)(N_FRAMES_PER_ZONE - 6), fixture_zones[0].page_free_count);
}

/* ── pmm_claim_free_frame: lowest free frame ────────────── */
static void test_claim_lowest_free_frame(void)
{
    setup_sparse(0);
    /* Reserve the first 4 frames so claim picks index 4. */
    uint64_t lo = fixture_lowest_pa;
    uint64_t hi = lo + 4 * PAGE_2M_SIZE;
    struct pmm_phys_range r[1] = { { .start = lo, .end = hi } };
    pmm_reserve_boot_ranges(&PMMngr, r, 1);

    struct Page *p = pmm_claim_free_frame(fixture_lowest_pa,
                                         fixture_lowest_pa + 64 * PAGE_2M_SIZE,
                                         /*from_end=*/false);
    assert_not_null(p);
    /* Lowest free frame in zone 0 is at index 4 (phy_address = base + 4*2M). */
    assert_eq(fixture_lowest_pa + 4 * PAGE_2M_SIZE, p->phy_address);
    assert_eq(4, p - fixture_pages);  /* relative index = 4 within zone 0 */
    assert_true(p->attribute & PG_PTable_Mapped);
    assert_true(p->zone_struct == &fixture_zones[0]);
    /* Bit set, counters updated. */
    uint64_t rel_idx = (uint64_t)(p - fixture_pages);
    assert_true(fixture_bits[rel_idx >> 6] & (1UL << (rel_idx % 64)));
}

/* ── pmm_claim_free_frame: highest free frame ───────────── */
static void test_claim_highest_free_frame(void)
{
    setup_sparse(0);
    /* Reserve all but the last 2 frames of zone 0. */
    uint64_t lo = fixture_lowest_pa;
    uint64_t hi = lo + (N_FRAMES_PER_ZONE - 2) * PAGE_2M_SIZE;
    struct pmm_phys_range r[1] = { { .start = lo, .end = hi } };
    pmm_reserve_boot_ranges(&PMMngr, r, 1);

    struct Page *p = pmm_claim_free_frame(fixture_lowest_pa,
                                         fixture_lowest_pa + ZONE_SPAN,
                                         /*from_end=*/true);
    assert_not_null(p);
    /* Highest free frame in zone 0 is at index N_FRAMES_PER_ZONE - 1
     * (frames [0, N_FRAMES_PER_ZONE - 2) are reserved). */
    assert_eq(fixture_lowest_pa + (N_FRAMES_PER_ZONE - 1) * PAGE_2M_SIZE,
              p->phy_address);
}

/* ── pmm_claim_free_frame: arena in zone 1 ──────────────── */
static void test_claim_arena_in_second_zone(void)
{
    setup_sparse(0);
    /* Request a single frame inside zone 1 — must skip zone 0 and the
     * hole (pages_struct carries no entries for holes, so the scan
     * naturally skips them) and return the lowest free zone-1 frame. */
    uint64_t z1_lo = fixture_lowest_pa + (ZONE_SPAN + HOLE_SPAN);
    uint64_t z1_hi = z1_lo + ZONE_SPAN;
    struct Page *p = pmm_claim_free_frame(z1_lo, z1_hi, /*from_end=*/false);
    assert_not_null(p);
    assert_true(p->phy_address == z1_lo);
    assert_true(p->zone_struct == &fixture_zones[1]);
}

/* ── pmm_claim_free_frame: empty / occupied ranges ─────── */
static void test_claim_empty_or_occupied_returns_null(void)
{
    setup_sparse(0);
    /* Empty range (end <= start). */
    assert_null(pmm_claim_free_frame(0, 0, false));
    assert_null(pmm_claim_free_frame(PAGE_2M_SIZE, 0, false));
    /* Occupied range: reserve everything in zone 0, then ask for it. */
    struct pmm_phys_range r[1] = {
        { .start = fixture_lowest_pa, .end = fixture_lowest_pa + ZONE_SPAN }
    };
    pmm_reserve_boot_ranges(&PMMngr, r, 1);
    assert_null(pmm_claim_free_frame(fixture_lowest_pa,
                                     fixture_lowest_pa + ZONE_SPAN, false));
    /* Range entirely inside a hole (between zone 0 and zone 1) — no
     * represented RAM, no free frames, must return NULL. */
    uint64_t hole_lo = fixture_lowest_pa + ZONE_SPAN;
    uint64_t hole_hi = hole_lo + HOLE_SPAN;
    assert_null(pmm_claim_free_frame(hole_lo, hole_hi, false));
}

/* ── pmm_claim_free_frame: never claims a hole ──────────── */
static void test_claim_skips_hole(void)
{
    setup_sparse(0);
    /* Range starts in zone 0, extends through the hole into zone 1.
     * Claim must return a zone-0 frame (zone 1 is hole-free in the
     * pages_struct index space; we want to prove the scan doesn't
     * confuse hole PAs with frames). */
    uint64_t lo = fixture_lowest_pa;
    uint64_t hi = fixture_lowest_pa + ZONE_SPAN + HOLE_SPAN;   /* covers hole */
    struct Page *p = pmm_claim_free_frame(lo, hi, false);
    assert_not_null(p);
    assert_true(p->phy_address == fixture_lowest_pa);
    assert_true(p->zone_struct == &fixture_zones[0]);
}

/* ── pmm_claim_free_frame: bitmap + counter update under lock ─
 * After claim returns, the corresponding bit is set and counters
 * move. Verifies the function is atomic w.r.t. the bitmap.
 * (Renamed from test_claim_atomic_bitmap_update per review M2 —
 * "atomic" is misleading because the host shadow spinlock is a
 * no-op; this test really exercises the bitmap + counter side
 * effects of a single successful claim.) */
static void test_claim_updates_bitmap_and_counters(void)
{
    setup_sparse(0);
    struct Page *p = pmm_claim_free_frame(fixture_lowest_pa,
                                         fixture_lowest_pa + ZONE_SPAN,
                                         /*from_end=*/false);
    assert_not_null(p);
    size_t idx = (size_t)(p - fixture_pages);
    assert_true(fixture_bits[idx >> 6] & (1UL << (idx % 64)));
    assert_eq((uint64_t)1, p->zone_struct->page_using_count);
    assert_eq((uint64_t)(N_FRAMES_PER_ZONE - 1),
              p->zone_struct->page_free_count);
}

/* ── pmm_claim_free_frame: invalid range returns NULL ───── */
static void test_claim_invalid_range(void)
{
    setup_sparse(0);
    /* end == start (zero length) */
    assert_null(pmm_claim_free_frame(PAGE_2M_SIZE, PAGE_2M_SIZE, false));
    /* end < start */
    assert_null(pmm_claim_free_frame(PAGE_2M_SIZE, 0, false));
    /* PA entirely above highest represented RAM — no frames exist there */
    uint64_t above = fixture_lowest_pa + 3 * (ZONE_SPAN + HOLE_SPAN);
    assert_null(pmm_claim_free_frame(above, above + PAGE_2M_SIZE, false));
}

/* ── pmm_claim_free_frame: nonzero base ─────────────────── */
static void test_claim_nonzero_base(void)
{
    const uint64_t base = 0x100000000ULL;   /* 4 GiB */
    setup_sparse(base);
    struct Page *p = pmm_claim_free_frame(base, base + ZONE_SPAN, false);
    assert_not_null(p);
    assert_eq(base, p->phy_address);
    assert_eq(0, p - fixture_pages);
    /* Relative index 0 → bit 0 set in word 0. */
    assert_true(fixture_bits[0] & 1UL);
}


HOST_CASE(pmm_reservation_suite, test_reserve_sparse_zones, NULL, test_reserve_sparse_zones, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_nonzero_base, NULL, test_reserve_nonzero_base, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_arena_in_second_zone, NULL, test_reserve_arena_in_second_zone, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_adjacent_frames, NULL, test_reserve_adjacent_frames, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_idempotent, NULL, test_reserve_idempotent, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_overlapping_ranges, NULL, test_reserve_overlapping_ranges, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_invalid_inputs, NULL, test_reserve_invalid_inputs, NULL);
HOST_CASE(pmm_reservation_suite, test_reserve_sets_attributes_and_counters, NULL, test_reserve_sets_attributes_and_counters, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_lowest_free_frame, NULL, test_claim_lowest_free_frame, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_highest_free_frame, NULL, test_claim_highest_free_frame, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_arena_in_second_zone, NULL, test_claim_arena_in_second_zone, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_empty_or_occupied_returns_null, NULL, test_claim_empty_or_occupied_returns_null, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_skips_hole, NULL, test_claim_skips_hole, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_updates_bitmap_and_counters, NULL, test_claim_updates_bitmap_and_counters, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_invalid_range, NULL, test_claim_invalid_range, NULL);
HOST_CASE(pmm_reservation_suite, test_claim_nonzero_base, NULL, test_claim_nonzero_base, NULL);

/* ── pmm_ram_rel_index cases ── */
#define N_PAGES 64
static uint64_t   bits_map[16];
static struct Page pages[N_PAGES];
static struct Zone  zone;

static void setup(void)
{
    memset(bits_map, 0, sizeof(bits_map));
    memset(pages,   0, sizeof(pages));
    memset(&zone,   0, sizeof(zone));

    /* Nonzero RAM base: DRAM window [0x40000000, 0x40000000 + 128 MiB). */
    const uint64_t base = 0x40000000ULL;
    for (int i = 0; i < N_PAGES; i++) {
        pages[i].zone_struct     = &zone;
        pages[i].phy_address     = base + (uint64_t)i * PAGE_2M_SIZE;
        pages[i].attribute       = 0;
        pages[i].reference_count = 0;
    }
    zone.pages_group         = pages;
    zone.pages_length        = N_PAGES;
    zone.zone_start_address  = base;
    zone.zone_end_address    = base + N_PAGES * PAGE_2M_SIZE;
    zone.page_using_count    = 0;
    zone.page_free_count     = N_PAGES;
    zone.manager_struct      = &PMMngr;

    PMMngr.bits_map      = bits_map;
    PMMngr.pages_struct  = pages;
    PMMngr.zones_struct  = &zone;
    PMMngr.zones_size    = 1;
    ZONE_DMA_INDEX       = 0;
}

static int bits_map_is_zero_except(uint64_t mask_word0)
{
    if (bits_map[0] != mask_word0) return 0;
    for (size_t i = 1; i < sizeof(bits_map) / sizeof(bits_map[0]); i++)
        if (bits_map[i] != 0) return 0;
    return 1;
}

static void test_alloc_flips_ram_relative_bit(void)
{
    setup();
    struct Page *p = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(p);
    /* First free page is pages_struct[0] (relative index 0), and the
     * allocator must flip bits_map bit 0 — not the absolute-index
     * bit for PA 0x40000000 (word 8, bit 0). */
    assert_true(p == &pages[0]);
    assert_true(bits_map_is_zero_except(1UL));
}

static void test_alloc_two_pages_sets_two_bits(void)
{
    setup();
    struct Page *p1 = alloc_pages(ZONE_DMA, 1, 0);
    struct Page *p2 = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(p1);
    assert_not_null(p2);
    assert_true(p1 == &pages[0]);
    assert_true(p2 == &pages[1]);
    assert_true(bits_map_is_zero_except(3UL));
    assert_eq(zone.page_using_count, 2UL);
    assert_eq(zone.page_free_count, (uint64_t)(N_PAGES - 2));
}

static void test_free_clears_ram_relative_bit(void)
{
    setup();
    struct Page *p = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(p);
    assert_true(bits_map_is_zero_except(1UL));

    free_pages(p, 1);
    /* The freed page must clear relative bit 0, leaving the map
     * entirely free again. */
    assert_true(bits_map_is_zero_except(0UL));
    assert_eq(zone.page_using_count, 0UL);
    assert_eq(zone.page_free_count, (uint64_t)N_PAGES);
}

static void test_alloc_after_free_reuses_page(void)
{
    setup();
    struct Page *p = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(p);
    free_pages(p, 1);
    /* With the bit correctly cleared, the same page must come back. */
    struct Page *q = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(q);
    assert_true(q == p);
    assert_true(bits_map_is_zero_except(1UL));
}
HOST_CASE(pmm_reservation_suite, test_alloc_flips_ram_relative_bit, NULL, test_alloc_flips_ram_relative_bit, NULL);
HOST_CASE(pmm_reservation_suite, test_alloc_two_pages_sets_two_bits, NULL, test_alloc_two_pages_sets_two_bits, NULL);
HOST_CASE(pmm_reservation_suite, test_free_clears_ram_relative_bit, NULL, test_free_clears_ram_relative_bit, NULL);
HOST_CASE(pmm_reservation_suite, test_alloc_after_free_reuses_page, NULL, test_alloc_after_free_reuses_page, NULL);


/* =========================================================================
 * Folded from test_monitor_pmm.c: locked PMM usage snapshot (pmm_get_stats)
 * ========================================================================= */
extern uint32_t ZONE_NORMAL_INDEX;

/* Optional shadow-lock observers. Armed only around calls under test;
 * the ordinary allocator establishes which lock protects PMM zones. */
static int observe_locks;
static int inject_zone_transition;
static spinlock_T *allocator_lock;
static unsigned lock_acquires, lock_releases, lock_depth, lock_errors;
static struct Zone snapshot_zones[2];

void pmm_test_spinlock_acquire(spinlock_T *lock)
{
    if (!observe_locks)
        return;
    if (!allocator_lock)
        allocator_lock = lock;
    if (lock != allocator_lock || lock_depth != 0)
        lock_errors++;
    lock_acquires++;
    lock_depth++;
    if (inject_zone_transition) {
        /* A writer completed just before the snapshot acquired the lock. */
        PMMngr.zones_size = 2;
        snapshot_zones[0].page_using_count = 1;
        snapshot_zones[0].page_free_count = 2;
    }
}

void pmm_test_spinlock_release(spinlock_T *lock)
{
    if (!observe_locks)
        return;
    if (lock != allocator_lock || lock_depth != 1)
        lock_errors++;
    lock_releases++;
    if (lock_depth)
        lock_depth--;
    if (inject_zone_transition) {
        /* Another writer becomes visible immediately after unlock. */
        PMMngr.zones_size = 1;
        snapshot_zones[0].page_using_count = 0;
        snapshot_zones[0].page_free_count = 3;
    }
}


/* ── strong overrides of pmm_arch.c's weak dispatchers ────
 * The fixture runs the REAL pmm_init exactly once so the static
 * subpage_pools list head gets initialized (alloc_4k_page walks it
 * unconditionally; an uninitialized head would be NULL and fault).
 * The overrides hand pmm_init one 8-page RAM range and request zero
 * boot reservations, so pmm_init finishes with a clean, fully-free
 * mon_zone.  The per-test fixtures then re-shape PMMngr on top. */
static struct MEMORY_RANGE fixture_range;

size_t pmm_arch_normalize(const struct boot_context *ctx,
                          struct MEMORY_RANGE *out)
{
    (void)ctx;
    out[0] = fixture_range;
    return 1;
}

static bool g_mon_pmm_init_mode;
extern int __real_pmm_arch_boot_reservations(const struct pmm_layout *layout,
                                             struct pmm_phys_range *out,
                                             size_t capacity, size_t *count);
int __wrap_pmm_arch_boot_reservations(const struct pmm_layout *layout,
                                      struct pmm_phys_range *out,
                                      size_t capacity, size_t *count)
{
    if (g_mon_pmm_init_mode) {
        (void)layout; (void)out; (void)capacity;
        *count = 0;   /* reserve nothing — fixture stays fully free */
        return 0;
    }
    return __real_pmm_arch_boot_reservations(layout, out, capacity, count);
}

/* Backing store for pmm_init's mon_bits_map/pages_struct/zones_struct.
 * Abandoned once the per-test fixture re-shapes PMMngr, but must hold
 * the whole calculated layout while pmm_init runs. */
static uint64_t init_metadata_pool[128 * 1024];

static void setup_once(void)
{
    static int done;
    if (done)
        return;
    done = 1;

    fixture_range.phys_start = 0x40000000ULL;
    fixture_range.phys_end   = 0x40000000ULL + 8 * PAGE_2M_SIZE;
    fixture_range.type       = MEMORY_TYPE_RAM;

    struct boot_context ctx;
    boot_context_init(&ctx);
    ctx.flags |= BOOT_CONTEXT_HAS_MEMORY_MAP;

    PMMngr.start_brk = (uint64_t)init_metadata_pool;
    g_mon_pmm_init_mode = true;
    pmm_init(&ctx);
    g_mon_pmm_init_mode = false;
}

#define ONE_PAGE   ((uint64_t)PAGE_2M_SIZE)
#define FIX_PAGES  3

static uint64_t   mon_bits_map[16];
static struct Page mon_pages[FIX_PAGES];
static struct Zone mon_zone;

/* Backing store for the subpage-pool metadata alloc_4k_page builds
 * inside the "2MB pool page" (sizeof(struct subpage_pool) ≈ 1.1KB;
 * 8KB is comfortably above it and stays out of the asserted math). */
/* 4 KiB-aligned: the pool's base phys is derived from this buffer, and
 * the COW contract rejects misaligned physical addresses, so the fake
 * slots must be genuinely page-aligned like production allocations. */
static uint64_t pool_backing[1024] __attribute__((aligned(PAGE_4K_SIZE)));

/* Reset the hand-built PMMngr to one mon_zone of `n` entirely free mon_pages
 * (T = n × 2MB, U = 0, F = n × 2MB). */
static void setup_zone(uint64_t n)
{
    /* pmm_init must have run once first: it initializes the static
     * subpage_pools list head that alloc_4k_page walks. */
    setup_once();

    memset(mon_bits_map, 0, sizeof(mon_bits_map));
    memset(mon_pages,   0, sizeof(mon_pages));
    memset(&mon_zone,   0, sizeof(mon_zone));

    for (uint64_t i = 0; i < n; i++) {
        mon_pages[i].zone_struct     = &mon_zone;
        mon_pages[i].phy_address     = 0x40000000ULL + i * PAGE_2M_SIZE;
        mon_pages[i].attribute       = 0;
        mon_pages[i].reference_count = 0;
    }
    mon_zone.pages_group         = mon_pages;
    mon_zone.pages_length        = n;
    mon_zone.zone_start_address  = 0x40000000ULL;
    mon_zone.zone_end_address    = 0x40000000ULL + n * PAGE_2M_SIZE;
    mon_zone.page_using_count    = 0;
    mon_zone.page_free_count     = n;
    mon_zone.manager_struct      = &PMMngr;

    PMMngr.bits_map      = mon_bits_map;
    PMMngr.pages_struct  = mon_pages;
    PMMngr.zones_struct  = &mon_zone;
    PMMngr.zones_size    = 1;
    ZONE_DMA_INDEX       = 0;
    ZONE_NORMAL_INDEX    = 0;
}

/* ── Tests ──────────────────────────────────────────── */

/* Spec §4.1 fixture: 3 mon_pages managed, 1 in use → T=6291456,
 * U=2097152, F=4194304.  The page in use is taken through the REAL
 * alloc_pages path, so the counters the snapshot sums are the ones
 * the allocator itself maintains. */
TEST_FUNC(three_pages_one_in_use_snapshot)
{
    setup_zone(FIX_PAGES);
    struct Page *p = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(p);
    assert_eq((uint64_t)1, mon_zone.page_using_count);
    assert_eq((uint64_t)2, mon_zone.page_free_count);

    struct pmm_stats stats;
    pmm_get_stats(&stats);
    assert_eq((uint64_t)6291456, stats.managed_bytes);
    assert_eq((uint64_t)2097152, stats.reserved_bytes);
    assert_eq((uint64_t)4194304, stats.free_bytes);
}

/* Whole-page alloc/free: T == U + F holds across the cycle and both
 * counters return to their starting values.  A repeated read must
 * not mutate anything (pure copy out of the lock). */
TEST_FUNC(page_alloc_free_keeps_identity)
{
    setup_zone(FIX_PAGES);

    struct pmm_stats base;
    pmm_get_stats(&base);
    assert_eq((uint64_t)6291456, base.managed_bytes);
    assert_eq((uint64_t)6291456, base.free_bytes);
    assert_eq(base.managed_bytes, base.reserved_bytes + base.free_bytes);

    struct Page *a = alloc_pages(ZONE_DMA, 1, 0);
    struct Page *b = alloc_pages(ZONE_DMA, 1, 0);
    assert_not_null(a);
    assert_not_null(b);

    struct pmm_stats used;
    pmm_get_stats(&used);
    assert_eq((uint64_t)6291456, used.managed_bytes);
    assert_eq((uint64_t)4194304, used.reserved_bytes);
    assert_eq((uint64_t)2097152, used.free_bytes);
    assert_eq(used.managed_bytes, used.reserved_bytes + used.free_bytes);

    free_pages(a, 1);
    free_pages(b, 1);

    struct pmm_stats back;
    pmm_get_stats(&back);
    assert_eq((uint64_t)6291456, back.managed_bytes);
    assert_eq((uint64_t)0,       back.reserved_bytes);
    assert_eq((uint64_t)6291456, back.free_bytes);
    assert_eq(back.managed_bytes, back.reserved_bytes + back.free_bytes);

    /* Read is non-mutating: identical snapshot afterwards. */
    struct pmm_stats again;
    pmm_get_stats(&again);
    assert_eq(back.managed_bytes,  again.managed_bytes);
    assert_eq(back.reserved_bytes, again.reserved_bytes);
    assert_eq(back.free_bytes,     again.free_bytes);
}

/* Spec §4.2: a 2MB pool page is already counted in U when the pool
 * is created; in-pool 4KB alloc/free does NOT change U — the pool is
 * not returned to the PMM while slot 0 (metadata) is still held. */
TEST_FUNC(pool_4k_alloc_free_does_not_lower_U)
{
    setup_zone(2);   /* page 0 will become the pool page */

    /* Park the pool metadata backing at the Phy_To_Virt image of the
     * phys address recorded in mon_pages[0], so alloc_4k_page's new-pool
     * path writes into real host memory. */
    mon_pages[0].phy_address =
        (uint64_t)pool_backing - (uint64_t)ARCH_PAGE_OFFSET;

    struct pmm_stats before;
    pmm_get_stats(&before);

    uint64_t slot1 = alloc_4k_page();
    assert_true(slot1 != 0);

    /* New pool: the whole 2MB page moved into U (slot 0 metadata +
     * slot 1 handed out), F dropped by one page. */
    struct pmm_stats pooled;
    pmm_get_stats(&pooled);
    assert_eq(before.managed_bytes,  pooled.managed_bytes);
    assert_eq(before.reserved_bytes + ONE_PAGE, pooled.reserved_bytes);
    assert_eq(before.free_bytes    - ONE_PAGE, pooled.free_bytes);
    assert_eq(pooled.managed_bytes, pooled.reserved_bytes + pooled.free_bytes);

    /* Second 4KB slot from the SAME pool: no new 2MB page, U/F unchanged. */
    uint64_t slot2 = alloc_4k_page();
    assert_true(slot2 != 0 && slot2 != slot1);
    struct pmm_stats second;
    pmm_get_stats(&second);
    assert_eq(pooled.reserved_bytes, second.reserved_bytes);
    assert_eq(pooled.free_bytes,     second.free_bytes);

    /* ── M4 COW reference contract on the same real pool ──────────
     * slot1/slot2 are allocated, so the checked acquire/release path
     * must accept them and the metadata slot 0 plus the untouched
     * slot 3 must not.  mon_pages[0].phy_address is this fixture pool's
     * base phys, so slot0/slot3 are fixed. */
    uint64_t base = mon_pages[0].phy_address;

    /* Invalid addresses: zero, misaligned, out of every pool. */
    assert_eq(-EINVAL, pmm_cow_acquire(0, true));
    assert_eq(-EINVAL, pmm_cow_acquire(slot1 + 1, true));
    assert_eq(-EINVAL, pmm_cow_acquire(0x1000ULL, true));
    /* Metadata slot 0 and an unallocated slot are not COW-capable. */
    assert_eq(-EINVAL, pmm_cow_acquire(base, true));
    assert_eq(-EINVAL, pmm_cow_acquire(base + 3 * PAGE_4K_SIZE, true));

    /* A private page starts at zero: releasing it is a zero-count
     * error, and "already shared" cannot be acquired as a first share. */
    assert_eq((uint16_t)0, page_cow_refs(slot1));
    assert_eq(-EINVAL, pmm_cow_release(slot1, NULL));
    assert_eq(-EINVAL, pmm_cow_acquire(slot1, false));

    /* 0 → 2 → 3 → 2 → 1 → 0.  first_share establishes both sides. */
    bool last = true;
    assert_eq(0, pmm_cow_acquire(slot1, true));
    assert_eq((uint16_t)2, page_cow_refs(slot1));
    assert_eq(-EINVAL, pmm_cow_acquire(slot1, true));   /* mode mismatch */
    assert_eq(0, pmm_cow_acquire(slot1, false));
    assert_eq((uint16_t)3, page_cow_refs(slot1));
    assert_eq(0, pmm_cow_release(slot1, &last));
    assert_eq((uint16_t)2, page_cow_refs(slot1));
    assert_false(last);
    assert_eq(0, pmm_cow_release(slot1, &last));
    assert_eq((uint16_t)1, page_cow_refs(slot1));
    assert_false(last);
    assert_eq(0, pmm_cow_release(slot1, &last));
    assert_eq((uint16_t)0, page_cow_refs(slot1));
    assert_true(last);

    /* Overflow is -EOVERFLOW and leaves the count untouched.  Both
     * loops are bounded so a broken acquire cannot spin the suite. */
    assert_eq(0, pmm_cow_acquire(slot2, true));
    assert_eq((uint16_t)2, page_cow_refs(slot2));
    for (uint32_t i = 2; i < UINT16_MAX; i++)
        assert_eq(0, pmm_cow_acquire(slot2, false));
    assert_eq((uint16_t)UINT16_MAX, page_cow_refs(slot2));
    assert_eq(-EOVERFLOW, pmm_cow_acquire(slot2, false));
    assert_eq((uint16_t)UINT16_MAX, page_cow_refs(slot2));
    for (uint32_t i = UINT16_MAX; i > 0; i--)
        assert_eq(0, pmm_cow_release(slot2, &last));
    assert_true(last);
    assert_eq((uint16_t)0, page_cow_refs(slot2));

    /* In-pool frees: U must NOT come back down (spec §4.2 — the pool
     * is not returned to the PMM; a dropping MemUsed here would not
     * prove a leak either way). */
    free_4k_page(slot1);
    struct pmm_stats after_one;
    pmm_get_stats(&after_one);
    assert_eq(second.reserved_bytes, after_one.reserved_bytes);
    assert_eq(second.free_bytes,     after_one.free_bytes);

    free_4k_page(slot2);
    /* A released slot is no longer a valid COW target. */
    assert_eq(-EINVAL, pmm_cow_acquire(slot1, true));
    assert_eq(-EINVAL, pmm_cow_release(slot1, NULL));
    struct pmm_stats after_all;
    pmm_get_stats(&after_all);
    assert_eq(pooled.reserved_bytes, after_all.reserved_bytes);
    assert_eq(pooled.free_bytes,     after_all.free_bytes);
    assert_eq(after_all.managed_bytes,
              after_all.reserved_bytes + after_all.free_bytes);
}

/* T=0 backend (no zones at all): all-zero stats.  Unavailability is
 * the caller's judgement (spec §4.1 "T=0 为 unavailable") — the
 * snapshot itself must report zeros, not garbage or -1.  A NULL out
 * pointer must be tolerated, not dereferenced. */
TEST_FUNC(zero_backend_reports_zero_stats)
{
    setup_zone(FIX_PAGES);
    PMMngr.zones_size = 0;

    struct pmm_stats stats = { 0xdead, 0xdead, 0xdead };
    pmm_get_stats(&stats);
    assert_eq((uint64_t)0, stats.managed_bytes);
    assert_eq((uint64_t)0, stats.reserved_bytes);
    assert_eq((uint64_t)0, stats.free_bytes);

    pmm_get_stats(NULL);   /* must not fault */
}

/* Σzone: two zones with different counters sum into one snapshot. */
TEST_FUNC(multi_zone_sums_all_zones)
{
    static struct Zone zones[2];
    static struct Page pages1[3];
    static struct Page pages2[2];

    setup_zone(FIX_PAGES);
    /* Re-shape into two zones sharing pages_struct/mon_bits_map. */
    memset(pages1, 0, sizeof(pages1));
    memset(pages2, 0, sizeof(pages2));
    memset(zones,  0, sizeof(zones));

    for (int i = 0; i < 3; i++) {
        pages1[i].zone_struct = &zones[0];
        pages1[i].phy_address = 0x40000000ULL + (uint64_t)i * PAGE_2M_SIZE;
    }
    for (int i = 0; i < 2; i++) {
        pages2[i].zone_struct = &zones[1];
        pages2[i].phy_address = 0x40600000ULL + (uint64_t)i * PAGE_2M_SIZE;
    }
    zones[0].pages_group      = pages1;
    zones[0].pages_length     = 3;
    zones[0].page_using_count = 1;
    zones[0].page_free_count  = 2;
    zones[1].pages_group      = pages2;
    zones[1].pages_length     = 2;
    zones[1].page_using_count = 2;
    zones[1].page_free_count  = 0;

    PMMngr.pages_struct = pages1;
    PMMngr.zones_struct = zones;
    PMMngr.zones_size   = 2;

    struct pmm_stats stats;
    pmm_get_stats(&stats);
    assert_eq((uint64_t)5 * ONE_PAGE, stats.managed_bytes);
    assert_eq((uint64_t)3 * ONE_PAGE, stats.reserved_bytes);
    assert_eq((uint64_t)2 * ONE_PAGE, stats.free_bytes);
    assert_eq(stats.managed_bytes, stats.reserved_bytes + stats.free_bytes);
}

/* Distinct states before acquisition, while held, and after release
 * make missing, late, or early locking observable in the actual result. */
TEST_FUNC(snapshot_sums_all_zones_inside_allocator_lock)
{
    setup_zone(FIX_PAGES);
    allocator_lock = NULL;
    lock_acquires = lock_releases = lock_depth = lock_errors = 0;
    observe_locks = 1;
    struct Page *allocated = alloc_pages(ZONE_DMA, 1, 0);
    observe_locks = 0;
    assert_not_null(allocated);
    assert_not_null(allocator_lock);
    assert_eq(1, lock_acquires);
    assert_eq(1, lock_releases);
    assert_eq(0, lock_depth);
    assert_eq(0, lock_errors);

    snapshot_zones[0] = mon_zone;  /* pre-lock state: T=3, U=1, F=2 mon_pages */
    memset(&snapshot_zones[1], 0, sizeof(snapshot_zones[1]));
    snapshot_zones[1].pages_length = 2;
    snapshot_zones[1].page_using_count = 2;
    PMMngr.zones_struct = snapshot_zones;
    PMMngr.zones_size = 1;
    lock_acquires = lock_releases = lock_depth = lock_errors = 0;
    inject_zone_transition = observe_locks = 1;
    struct pmm_stats stats;
    pmm_get_stats(&stats);
    observe_locks = inject_zone_transition = 0;

    /* Only the locked state has two zones: T=5, U=3, F=2 mon_pages. */
    assert_eq((uint64_t)10485760, stats.managed_bytes);
    assert_eq((uint64_t)6291456, stats.reserved_bytes);
    assert_eq((uint64_t)4194304, stats.free_bytes);
    assert_eq(1, lock_acquires);
    assert_eq(1, lock_releases);
    assert_eq(0, lock_depth);
    assert_eq(0, lock_errors);
    assert_eq((uint64_t)1, PMMngr.zones_size);
    assert_eq((uint64_t)0, snapshot_zones[0].page_using_count);

    /* A NULL output must return before entering the lock at all. */
    lock_acquires = lock_releases = 0;
    observe_locks = 1;
    pmm_get_stats(NULL);
    observe_locks = 0;
    assert_eq(0, lock_acquires);
    assert_eq(0, lock_releases);
}


HOST_CASE(pmm_reservation_suite, three_pages_one_in_use_snapshot, NULL, three_pages_one_in_use_snapshot, NULL);
HOST_CASE(pmm_reservation_suite, page_alloc_free_keeps_identity, NULL, page_alloc_free_keeps_identity, NULL);
HOST_CASE(pmm_reservation_suite, pool_4k_alloc_free_does_not_lower_U, NULL, pool_4k_alloc_free_does_not_lower_U, NULL);
HOST_CASE(pmm_reservation_suite, zero_backend_reports_zero_stats, NULL, zero_backend_reports_zero_stats, NULL);
HOST_CASE(pmm_reservation_suite, multi_zone_sums_all_zones, NULL, multi_zone_sums_all_zones, NULL);
HOST_CASE(pmm_reservation_suite, snapshot_sums_all_zones_inside_allocator_lock, NULL, snapshot_sums_all_zones_inside_allocator_lock, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
