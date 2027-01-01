/* @os01-test
 * id: test_pmm_subpage_meta
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: pmm-subpage-meta
 * scenarios: [memory.pmm_subpage_meta.host]
 */
/* Unit tests for O(1) subpage_pool lookup via PG_SubpagePool and per-4K
 * page_meta[] metadata word in slot 0 of each 2 MiB subpage pool. */
#include "test_framework.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <memory/memory.h>
#include <memory/memory_map.h>
#include <memory/pmm.h>
#include <memory/pmm_arch.h>

extern struct Physical_Memory_Manager PMMngr;
extern uint32_t ZONE_DMA_INDEX;

/* Link stubs required by production pmm.c */
int g_log_level = 3;
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
int color_printk(unsigned int FRcolor, unsigned int BKcolor,
                 const char *fmt, ...)
{
    (void)FRcolor;
    (void)BKcolor;
    (void)fmt;
    return 0;
}
size_t slab_init(void) { return 0; }

/* 4-frame 2 MiB-aligned host backing fixture:
 *   frame 0: normal RAM (becomes subpage pool #1)
 *   frame 1: simulated RAM hole (zone_struct == NULL)
 *   frame 2: normal RAM (not a subpage pool)
 *   frame 3: simulated mismatched phy_address hole */
#define N_FIXTURE_FRAMES 4UL

static struct Page fixture_pages[N_FIXTURE_FRAMES];
static struct Zone fixture_zone;
static uint64_t    fixture_bits[1];
static void       *fixture_backing = NULL;
static uint64_t    fixture_base_pa = 0;

static void setup_fixture(void)
{
    if (!fixture_backing) {
        fixture_backing = malloc((N_FIXTURE_FRAMES + 1) * PAGE_2M_SIZE);
        assert_true(fixture_backing != NULL);
    }
    uintptr_t aligned = ((uintptr_t)fixture_backing + (PAGE_2M_SIZE - 1)) &
                        ~(uintptr_t)(PAGE_2M_SIZE - 1);
    memset((void *)aligned, 0, N_FIXTURE_FRAMES * PAGE_2M_SIZE);
    fixture_base_pa = (uint64_t)aligned;
    assert_eq(fixture_base_pa & (PAGE_2M_SIZE - 1), 0ULL);

    memset(fixture_pages, 0, sizeof(fixture_pages));
    memset(&fixture_zone, 0, sizeof(fixture_zone));
    memset(fixture_bits, 0, sizeof(fixture_bits));

    fixture_zone.zone_start_address = fixture_base_pa;
    fixture_zone.zone_end_address   = fixture_base_pa + N_FIXTURE_FRAMES * PAGE_2M_SIZE;
    fixture_zone.zone_length        = N_FIXTURE_FRAMES * PAGE_2M_SIZE;
    fixture_zone.page_using_count   = 0;
    fixture_zone.page_free_count    = 2; /* frames 0 and 2 are free RAM */
    fixture_zone.manager_struct     = &PMMngr;
    fixture_zone.pages_group        = fixture_pages;
    fixture_zone.pages_length       = N_FIXTURE_FRAMES;

    /* Frame 0: free normal RAM */
    fixture_pages[0].zone_struct = &fixture_zone;
    fixture_pages[0].phy_address = fixture_base_pa + 0 * PAGE_2M_SIZE;
    fixture_pages[0].attribute   = 0;

    /* Frame 1: RAM hole (zone_struct == NULL) */
    fixture_pages[1].zone_struct = NULL;
    fixture_pages[1].phy_address = fixture_base_pa + 1 * PAGE_2M_SIZE;
    fixture_pages[1].attribute   = PG_SubpagePool; /* stale flag must be rejected */
    fixture_bits[0] |= (1ULL << 1);

    /* Frame 2: free normal RAM (not a subpage pool yet) */
    fixture_pages[2].zone_struct = &fixture_zone;
    fixture_pages[2].phy_address = fixture_base_pa + 2 * PAGE_2M_SIZE;
    fixture_pages[2].attribute   = 0;

    /* Frame 3: mismatched phy_address */
    fixture_pages[3].zone_struct = &fixture_zone;
    fixture_pages[3].phy_address = fixture_base_pa + 99 * PAGE_2M_SIZE;
    fixture_pages[3].attribute   = PG_SubpagePool; /* mismatched PA must be rejected */
    fixture_bits[0] |= (1ULL << 3);

    PMMngr.pages_struct  = fixture_pages;
    PMMngr.pages_size    = N_FIXTURE_FRAMES;
    PMMngr.pages_length  = sizeof(fixture_pages);
    PMMngr.lowest_ram    = fixture_base_pa;
    PMMngr.bits_map      = fixture_bits;
    PMMngr.bits_size     = N_FIXTURE_FRAMES;
    PMMngr.bits_length   = sizeof(fixture_bits);
    PMMngr.zones_struct  = &fixture_zone;
    PMMngr.zones_size    = 1;
    PMMngr.zones_length  = sizeof(fixture_zone);
    ZONE_DMA_INDEX       = 0;
}

static void test_subpage_meta_o1_and_lifecycle(void)
{
    setup_fixture();

    /* 1. Allocate two 4 KiB pages from pool #1 (frame 0). */
    uint64_t p1 = alloc_4k_page();
    uint64_t p2 = alloc_4k_page();
    assert_eq(p1, fixture_base_pa + 1 * PAGE_4K_SIZE);
    assert_eq(p2, fixture_base_pa + 2 * PAGE_4K_SIZE);
    assert_true((fixture_pages[0].attribute & PG_SubpagePool) != 0);

    /* 2. O(1) meta lookup returns non-NULL zeroed words for allocated slots. */
    uint32_t *m1 = pmm_4k_meta_ptr(p1);
    uint32_t *m2 = pmm_4k_meta_ptr(p2);
    assert_true(m1 != NULL && m2 != NULL && m1 != m2);
    assert_eq(__atomic_load_n(m1, __ATOMIC_ACQUIRE), 0u);
    assert_eq(__atomic_load_n(m2, __ATOMIC_ACQUIRE), 0u);

    /* Mutating m1 persists and does not affect m2. */
    __atomic_store_n(m1, 0x80000005u, __ATOMIC_RELEASE);
    assert_eq(__atomic_load_n(pmm_4k_meta_ptr(p1), __ATOMIC_ACQUIRE), 0x80000005u);
    assert_eq(__atomic_load_n(pmm_4k_meta_ptr(p2), __ATOMIC_ACQUIRE), 0u);

    /* 3. Negative cases must all return NULL. */
    assert_true(pmm_4k_meta_ptr(0) == NULL);
    assert_true(pmm_4k_meta_ptr(p1 + 0x100) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa + 50 * PAGE_4K_SIZE) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa - PAGE_2M_SIZE) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa + N_FIXTURE_FRAMES * PAGE_2M_SIZE + PAGE_4K_SIZE) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa + 1 * PAGE_2M_SIZE + PAGE_4K_SIZE) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa + 2 * PAGE_2M_SIZE + PAGE_4K_SIZE) == NULL);
    assert_true(pmm_4k_meta_ptr(fixture_base_pa + 3 * PAGE_2M_SIZE + PAGE_4K_SIZE) == NULL);

    /* 4. Freeing p1 clears bitmap and zeroes page_meta; reallocating starts at 0. */
    free_4k_page(p1);
    assert_true(!pmm_4k_page_allocated(p1));
    assert_true(pmm_4k_meta_ptr(p1) == NULL);
    assert_eq(__atomic_load_n(m1, __ATOMIC_ACQUIRE), 0u);

    uint64_t p1_again = alloc_4k_page();
    assert_eq(p1_again, p1);
    uint32_t *m1_again = pmm_4k_meta_ptr(p1_again);
    assert_true(m1_again == m1);
    assert_eq(__atomic_load_n(m1_again, __ATOMIC_ACQUIRE), 0u);

    /* 5. pages_struct == NULL fallback: pmm_4k_meta_ptr returns NULL,
     *    while pmm_4k_page_allocated / free_4k_page still work via list scan. */
    PMMngr.pages_struct = NULL;
    assert_true(pmm_4k_meta_ptr(p1_again) == NULL);
    assert_true(pmm_4k_page_allocated(p1_again));
    assert_true(pmm_4k_page_allocated(p2));
    free_4k_page(p1_again);
    free_4k_page(p2);
    assert_true(!pmm_4k_page_allocated(p1_again));
    assert_true(!pmm_4k_page_allocated(p2));

    free(fixture_backing);
    fixture_backing = NULL;
}

HOST_CASE(pmm_subpage_meta, test_subpage_meta_o1_and_lifecycle, NULL, test_subpage_meta_o1_and_lifecycle, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
