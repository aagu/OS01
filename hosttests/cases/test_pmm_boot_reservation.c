/* @os01-test
 * id: test_pmm_boot_reservation
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * binaries: []
 * scenarios: [memory.pmm.boot_reservation]
 */
/* Exercise real pmm_init + slab_init + alloc/free with a nonzero RAM base.
 * Only the firmware map and direct-map address translation are synthetic.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <memory/pmm.h>
#include <memory/memory.h>
#include <memory/slab.h>
#include "../include/test_framework.h"

uintptr_t test_direct_map_offset;
static uint64_t ram_base;
#define RAM_SIZE (64UL << 20)
int g_log_level = 3;
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
int color_printk(unsigned int fg, unsigned int bg, const char *fmt, ...)
{ (void)fg; (void)bg; (void)fmt; return 0; }
size_t pmm_arch_normalize(const struct boot_context *ctx, struct MEMORY_RANGE *out)
{
    (void)ctx;
    out[0] = (struct MEMORY_RANGE){ram_base, ram_base + RAM_SIZE, MEMORY_TYPE_RAM};
    return 1;
}
uint64_t pmm_arch_zone_split(void) { return UINT64_MAX; }
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

static int run_pmm_boot_case(uint64_t base, uint64_t image_offset, unsigned metadata_frames)
{
    ram_base = base;
    void *ram = aligned_alloc(PAGE_2M_SIZE, RAM_SIZE);
    CHECK(ram != NULL);
    memset(ram, 0, RAM_SIZE);
    test_direct_map_offset = (uintptr_t)ram - ram_base;
    PMMngr.start_brk = (uintptr_t)ram + image_offset;
    struct boot_context ctx = {
        .magic = BOOT_CONTEXT_MAGIC, .version = BOOT_CONTEXT_VERSION,
        .size = BOOT_CONTEXT_SIZE, .flags = BOOT_CONTEXT_HAS_MEMORY_MAP,
    };
    pmm_init(&ctx);
    /* Kernel image/metadata occupies the first RAM frame, including slot 0. */
    CHECK(PMMngr.bits_map[0] & 1);
    CHECK(PMMngr.pages_struct[0].reference_count == 1);
    CHECK(PMMngr.pages_struct[0].zone_struct->total_pages_link == metadata_frames + 8);
    if (metadata_frames == 2) CHECK(PMMngr.bits_map[0] & 2);
    for (size_t i = 0; i < 8; ++i) {
        struct Slab *slab = kmalloc_cache_size[i].cache_pool;
        uint64_t phys = Virt_To_Phy(slab->address);
        CHECK(slab->page->phy_address == phys);
        CHECK(Phy_to_2M_Page(phys) == slab->page);
        CHECK(Virt_To_2M_Page(slab->address) == slab->page);
        uint64_t index = (phys - ram_base) >> PAGE_2M_SHIFT;
        CHECK(PMMngr.bits_map[index >> 6] & (1UL << (index % 64)));
    }
    unsigned count = 0;
    struct Page *allocated[32];
    struct Page *page;
    while ((page = alloc_pages(ZONE_NORMAL, 1, 0))) {
        CHECK(count < 32);
        CHECK(page->phy_address >= ram_base + metadata_frames * PAGE_2M_SIZE);
        for (size_t i = 0; i < 8; ++i)
            CHECK(page->phy_address != Virt_To_Phy(kmalloc_cache_size[i].cache_pool->address));
        for (unsigned i = 0; i < count; ++i) CHECK(allocated[i] != page);
        allocated[count++] = page;
    }
    CHECK(count == 32 - metadata_frames - 8);
    for (unsigned i = 0; i < count; ++i) {
        /* ELF/VMM teardown uses the address-to-Page conversion before freeing. */
        CHECK(Phy_to_2M_Page(allocated[i]->phy_address) == allocated[i]);
        free_pages(Phy_to_2M_Page(allocated[i]->phy_address), 1);
    }
    CHECK(PMMngr.zones_struct[0].page_free_count == 32 - metadata_frames - 8);

    /* Range-bounded 2 MiB & 4 KiB allocations */
    uint64_t win_min = ram_base + (metadata_frames + 10) * PAGE_2M_SIZE;
    uint64_t win_lim = ram_base + (metadata_frames + 14) * PAGE_2M_SIZE;
    struct Page *rp1 = alloc_pages_in_range(ZONE_NORMAL, 2, 0, win_min, win_lim);
    CHECK(rp1 != NULL);
    CHECK(rp1->phy_address >= win_min);
    CHECK(rp1->phy_address + 2 * PAGE_2M_SIZE <= win_lim);
    struct Page *rp2 = alloc_pages_in_range(ZONE_NORMAL, 2, 0, win_min, win_lim);
    CHECK(rp2 != NULL);
    CHECK(rp2->phy_address >= win_min);
    CHECK(rp2->phy_address + 2 * PAGE_2M_SIZE <= win_lim);
    /* Window exhausted */
    CHECK(alloc_pages_in_range(ZONE_NORMAL, 1, 0, win_min, win_lim) == NULL);
    /* Empty window */
    CHECK(alloc_pages_in_range(ZONE_NORMAL, 1, 0, win_min, win_min) == NULL);
    CHECK(alloc_4k_page_in_range(win_min, win_min) == 0);
    /* Free one 2 MiB frame, keep rp1 retained, verify 4 KiB allocates inside [win_min, win_lim) */
    free_pages(rp2, 2);
    uint64_t p4k = alloc_4k_page_in_range(win_min, win_lim);
    CHECK(p4k >= win_min && p4k + PAGE_4K_SIZE <= win_lim);
    free_4k_page(p4k);

    free(ram);
    printf("PMM boot/slab reservation passed, RAM base=%#lx, metadata frames=%u\n", ram_base, metadata_frames);
    return 0;
}

static void case_base0_frames1(void) { assert_eq(0, run_pmm_boot_case(0UL, 0xcc000UL, 1)); }
static void case_base0_frames2(void) { assert_eq(0, run_pmm_boot_case(0UL, 0x1fc000UL, 2)); }
static void case_base2m_frames1(void) { assert_eq(0, run_pmm_boot_case(0x200000UL, 0xcc000UL, 1)); }
static void case_base2m_frames2(void) { assert_eq(0, run_pmm_boot_case(0x200000UL, 0x1fc000UL, 2)); }
static void case_base4g_frames1(void) { assert_eq(0, run_pmm_boot_case(0x100000000UL, 0xcc000UL, 1)); }
static void case_base4g_frames2(void) { assert_eq(0, run_pmm_boot_case(0x100000000UL, 0x1fc000UL, 2)); }

HOST_CASE(pmm_boot_reservation, base0_frames1, NULL, case_base0_frames1, NULL);
HOST_CASE(pmm_boot_reservation, base0_frames2, NULL, case_base0_frames2, NULL);
HOST_CASE(pmm_boot_reservation, base2m_frames1, NULL, case_base2m_frames1, NULL);
HOST_CASE(pmm_boot_reservation, base2m_frames2, NULL, case_base2m_frames2, NULL);
HOST_CASE(pmm_boot_reservation, base4g_frames1, NULL, case_base4g_frames1, NULL);
HOST_CASE(pmm_boot_reservation, base4g_frames2, NULL, case_base4g_frames2, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
