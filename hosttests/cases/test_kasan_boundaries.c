/* @os01-test
 * id: test_kasan_boundaries
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: kasan-boundaries
 * scenarios: [memory.kasan.shadow_mapping_lifetime]
 */
/*
 * Host unit test for KASan runtime shadow prepare/release and pre-publish
 * x86_64 VMM mapping error propagation (Task 3).
 *
 * Links the REAL kernel/arch/x86_64/memory/kasan_shadow.c and
 * kernel/arch/x86_64/memory/vmm.c compiled with -DOS01_KASAN=1.
 */
#include "test_framework.h"

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <kasan/kasan.h>
#include <arch/kasan.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/pte.h>
#include <memory/pmm.h>
#include <memory/vmm.h>

/* ── Host harness stubs & allocation fault injection ─────── */
extern int posix_memalign(void **memptr, size_t alignment, size_t size);

static int g_calloc_calls = 0;
static int g_calloc_fail_at = 0;
static int g_alloc_pages_calls = 0;
static int g_alloc_pages_fail_at = 0;
static int g_tlb_shootdown_calls = 0;
static int g_panic_calls = 0;

uint32_t num_cpus = 2;

void *__wrap_calloc(size_t n, size_t size)
{
    (void)n;
    g_calloc_calls++;
    if (g_calloc_fail_at > 0 && g_calloc_calls == g_calloc_fail_at)
        return NULL;
    size_t bytes = n * size;
    if (bytes < 4096)
        bytes = 4096;
    void *p = NULL;
    if (posix_memalign(&p, 4096, bytes) != 0 || !p)
        return NULL;
    memset(p, 0, bytes);
    return p;
}

struct Page *alloc_pages(int32_t zone_select, uint64_t number, uint64_t page_flags)
{
    (void)zone_select;
    (void)number;
    (void)page_flags;
    g_alloc_pages_calls++;
    if (g_alloc_pages_fail_at > 0 && g_alloc_pages_calls == g_alloc_pages_fail_at)
        return NULL;
    void *frame = NULL;
    if (posix_memalign(&frame, PAGE_2M_SIZE, PAGE_2M_SIZE) != 0 || !frame)
        return NULL;
    memset(frame, 0, PAGE_2M_SIZE);
    struct Page *pg = (struct Page *)malloc(sizeof(struct Page));
    if (!pg)
        return NULL;
    memset(pg, 0, sizeof(*pg));
    pg->phy_address = (uint64_t)(uintptr_t)frame;
    return pg;
}

static int g_panic_exit_77 = 0;

extern int host_fork_for_test(void);
extern void host_exit_for_test(int code);

void tlb_shootdown(void) { g_tlb_shootdown_calls++; }
void kpanic(const char *fmt, ...)
{
    (void)fmt;
    g_panic_calls++;
    if (g_panic_exit_77)
        host_exit_for_test(77);
}
int _log_write(int level, const char *fmt, ...) { (void)level; (void)fmt; return 0; }
int arch_boot_direct_map_ranges(const struct MEMORY_RANGE **out, size_t *count)
{
    (void)out; (void)count;
    return -ENOSYS;
}

/* Satisfy vmm.c references not exercised by map_2m / map_4k */
void free_4k_page(uint64_t pa) { (void)pa; }
void free_pages(struct Page *page, int32_t number) { (void)page; (void)number; }
void page_cow_get(uint64_t pa) { (void)pa; }
bool page_cow_put(uint64_t pa) { (void)pa; return false; }
int page_cow_ref_count(uint64_t pa) { (void)pa; return 0; }
uint64_t alloc_4k_page(void) { return 0; }
void x86_mm_rss_sub(struct vm_area_struct *vma, uint64_t pages) { (void)vma; (void)pages; }
void early_serial_write(const char *s, size_t n) { (void)s; (void)n; }

/* Test helper: install a clean kernel_map with installed shadow PUDs */
static uint64_t *g_test_pgd = NULL;
static uint64_t *g_shadow_pud = NULL;
static uint64_t *g_fb_pud = NULL;

/* Expose kasan_shadow_installed test hook or install via bootctx */
static void setup_installed_shadow(void)
{
    static int initialized = 0;
    if (!initialized) {
        g_test_pgd = (uint64_t *)__wrap_calloc(1, PAGE_4K_SIZE);
        g_shadow_pud = (uint64_t *)__wrap_calloc(1, PAGE_4K_SIZE);
        g_fb_pud = (uint64_t *)__wrap_calloc(1, PAGE_4K_SIZE);
        assert(g_test_pgd != NULL);
        assert(g_shadow_pud != NULL);
        assert(g_fb_pud != NULL);
        kernel_map = g_test_pgd;
        kernel_map[KASAN_SHADOW_PML4_INDEX] =
            ((uint64_t)(uintptr_t)g_shadow_pud) | PAGE_KERNEL_PGD;
        kernel_map[KASAN_FB_PML4_INDEX] =
            ((uint64_t)(uintptr_t)g_fb_pud) | PAGE_KERNEL_PGD;
        kasan_shadow_mark_installed_for_test();
        initialized = 1;
    }
    /* Clear shadow PUD entries between sub-scenarios */
    memset(g_shadow_pud, 0, PAGE_4K_SIZE);
    memset(g_fb_pud, 0, PAGE_4K_SIZE);
    g_calloc_calls = 0;
    g_calloc_fail_at = 0;
    g_alloc_pages_calls = 0;
    g_alloc_pages_fail_at = 0;
    g_tlb_shootdown_calls = 0;
    g_panic_calls = 0;
}

static uint8_t *lookup_shadow_ptr(uintptr_t va)
{
    uint64_t shadow_va = (va >> 3) + KASAN_SHADOW_OFFSET;
    size_t slot = (size_t)((shadow_va >> 39) & 511);
    if (!(kernel_map[slot] & PAGE_VALID))
        return NULL;
    uint64_t *pud = (uint64_t *)(uintptr_t)x86_pte_4k_pa(kernel_map[slot]);
    size_t pud_idx = (size_t)((shadow_va >> 30) & 511);
    if (!(pud[pud_idx] & PAGE_VALID))
        return NULL;
    uint64_t *pd = (uint64_t *)(uintptr_t)x86_pte_4k_pa(pud[pud_idx]);
    size_t pmd_idx = (size_t)((shadow_va >> 21) & 511);
    if (!(pd[pmd_idx] & PAGE_VALID))
        return NULL;
    uint8_t *frame = (uint8_t *)(uintptr_t)x86_pte_2m_pa(pd[pmd_idx]);
    return frame + (shadow_va & (PAGE_2M_SIZE - 1));
}

static void test_invalid_ranges(void)
{
    setup_installed_shadow();

    /* Zero size or overflow -> -EINVAL */
    assert(kasan_shadow_prepare(KASAN_KERNEL_VA_BASE, 0) == -EINVAL);
    assert(kasan_shadow_prepare(UINTPTR_MAX - 0x100, 0x200) == -EINVAL);

    /* Unsupported kernel window (outside slot 48 / 49) -> -EINVAL */
    uintptr_t bad_kva = KASAN_KERNEL_VA_BASE + (2ULL << 42);
    assert(kasan_shadow_prepare(bad_kva, PAGE_4K_SIZE) == -EINVAL);
    assert(x86_vmm_try_map_2m(kernel_map, 0x200000ULL, bad_kva,
                              PAGE_KERNEL_PMD) == -EINVAL);
    assert(x86_vmm_map_4k(kernel_map, 0x200000ULL, bad_kva,
                          PAGE_KERNEL_PTE) == -EINVAL);

    /* User VA -> 0 (no shadow required) */
    assert(kasan_shadow_prepare(0x400000ULL, PAGE_4K_SIZE) == 0);
    /* Crossing user/kernel boundary -> -EINVAL */
    assert(kasan_shadow_prepare(KASAN_KERNEL_VA_BASE - PAGE_4K_SIZE,
                                2 * PAGE_4K_SIZE) == -EINVAL);
}

static void test_mapping_lifetime_for_size(uintptr_t va, unsigned long size)
{
    setup_installed_shadow();

    /* Pre-populate target page table chain so *entry is directly observable */
    uint64_t *target_pud = (uint64_t *)__wrap_calloc(1, PAGE_4K_SIZE);
    uint64_t *target_pmd = (uint64_t *)__wrap_calloc(1, PAGE_4K_SIZE);
    uint64_t *target_pt  = (uint64_t *)__wrap_calloc(1, PAGE_4K_SIZE);
    size_t l0 = (size_t)((va >> PAGE_PGD_SHIFT) & 511);
    size_t l1 = (size_t)((va >> PAGE_1G_SHIFT) & 511);
    size_t l2 = (size_t)((va >> PAGE_2M_SHIFT) & 511);
    size_t l3 = (size_t)((va >> 12) & 511);
    kernel_map[l0] = ((uint64_t)(uintptr_t)target_pud) | PAGE_KERNEL_PGD;
    target_pud[l1] = ((uint64_t)(uintptr_t)target_pmd) | PAGE_KERNEL_PUD;
    uint64_t *entry = NULL;
    if (size == PAGE_2M_SIZE) {
        entry = &target_pmd[l2];
    } else {
        target_pmd[l2] = ((uint64_t)(uintptr_t)target_pt) | PAGE_KERNEL_PUD;
        entry = &target_pt[l3];
    }

    /* 1. Fresh unmapped slot: OOM on shadow PD calloc -> not published */
    *entry = 0;
    g_calloc_calls = 0;
    g_calloc_fail_at = 1;
    int rc = (size == PAGE_2M_SIZE)
        ? x86_vmm_try_map_2m(kernel_map, 0x400000ULL, va, PAGE_KERNEL_PMD)
        : x86_vmm_map_4k(kernel_map, 0x400000ULL, va, PAGE_KERNEL_PTE);
    assert(rc == -ENOMEM);
    assert(*entry == 0ULL);
    g_calloc_fail_at = 0;

    /* 2. Overwrite existing slot: OOM on alloc_pages -> old_entry preserved */
    uint64_t old_entry = (size == PAGE_2M_SIZE)
        ? x86_pte_2m_make(0x200000ULL, PAGE_KERNEL_PMD)
        : x86_pte_4k_make(0x200000ULL, PAGE_KERNEL_PTE);
    *entry = old_entry;
    g_alloc_pages_calls = 0;
    g_alloc_pages_fail_at = 1;
    rc = (size == PAGE_2M_SIZE)
        ? x86_vmm_try_map_2m(kernel_map, 0x600000ULL, va, PAGE_KERNEL_PMD)
        : x86_vmm_map_4k(kernel_map, 0x600000ULL, va, PAGE_KERNEL_PTE);
    assert(rc == -ENOMEM);
    assert(*entry == old_entry);
    g_alloc_pages_fail_at = 0;

    /* 3. Retry succeeds, TLB shootdown fired, leaf published */
    g_tlb_shootdown_calls = 0;
    rc = (size == PAGE_2M_SIZE)
        ? x86_vmm_try_map_2m(kernel_map, 0x600000ULL, va, PAGE_KERNEL_PMD)
        : x86_vmm_map_4k(kernel_map, 0x600000ULL, va, PAGE_KERNEL_PTE);
    assert(rc == 0);
    assert(g_tlb_shootdown_calls >= 1);
    assert(*entry != old_entry);

    /* 4. Permission change on same page preserves existing 0xfc poison */
    uint8_t *shadow = lookup_shadow_ptr(va);
    assert(shadow != NULL);
    memset(shadow, 0xfc, (size / 8) + 64);
    rc = (size == PAGE_2M_SIZE)
        ? x86_vmm_try_map_2m(kernel_map, 0x600000ULL, va, PAGE_KERNEL_PMD_NOCACHE)
        : x86_vmm_map_4k(kernel_map, 0x600000ULL, va, PAGE_KERNEL_PTE);
    assert(rc == 0);
    assert(shadow[0] == 0xfc);

    /* 5. Release clears ONLY [0, size/8) and leaves neighbor [size/8] intact */
    kasan_shadow_release(va, size);
    assert(shadow[0] == 0);
    assert(shadow[(size / 8) - 1] == 0);
    assert(shadow[size / 8] == 0xfc);
}

static void test_aliases_independent(void)
{
    setup_installed_shadow();
    uintptr_t va1 = KASAN_KERNEL_VA_BASE + 0x1000000ULL;
    uintptr_t va2 = KASAN_KERNEL_VA_BASE + 0x2000000ULL;
    assert(kasan_shadow_prepare(va1, PAGE_4K_SIZE) == 0);
    assert(kasan_shadow_prepare(va2, PAGE_4K_SIZE) == 0);

    uint8_t *s1 = lookup_shadow_ptr(va1);
    uint8_t *s2 = lookup_shadow_ptr(va2);
    assert(s1 != NULL && s2 != NULL && s1 != s2);
    s1[0] = 0xfc;
    s2[0] = 0xfa;
    kasan_shadow_release(va1, PAGE_4K_SIZE);
    assert(s1[0] == 0);
    assert(s2[0] == 0xfa);
}

static void test_mapping_lifetime_4k(void)
{
    test_mapping_lifetime_for_size(KASAN_KERNEL_VA_BASE + 0x400000ULL, 4096);
}

static void test_mapping_lifetime_2m(void)
{
    test_mapping_lifetime_for_size(KASAN_KERNEL_VA_BASE + 0x800000ULL, 2097152);
}

static void test_alloca_poison_and_unpoison(void)
{
    void *shadow_win = mmap((void *)(uintptr_t)KASAN_SHADOW_BASE, PAGE_2M_SIZE,
                            PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                            -1, 0);
    assert(shadow_win != MAP_FAILED);

    extern void __asan_alloca_poison(unsigned long addr, unsigned long size);
    extern void __asan_allocas_unpoison(unsigned long top, unsigned long bottom);

    const unsigned long lens[3] = { 1, 8, 9 };
    const unsigned char tails[3] = { 1, 0, 1 };
    uintptr_t base = KASAN_KERNEL_VA_BASE + 0x10000ULL;
    uint8_t *sh = (uint8_t *)shadow_win + (0x10000ULL >> 3);

    for (size_t i = 0; i < 3; i++) {
        memset(shadow_win, 0, PAGE_2M_SIZE);
        __asan_alloca_poison(base, lens[i]);
        /* 32B left redzone -> 4 shadow bytes of 0xca */
        for (int k = -4; k < 0; k++)
            assert(sh[k] == KASAN_SHADOW_ALLOCA_LEFT);
        /* Partial tail granule: 1, 0, 1 */
        size_t tail_idx = (lens[i] - 1) >> 3;
        assert(sh[tail_idx] == tails[i]);
        /* Right redzone starts right after rounded-up end: 0xcb */
        size_t right_idx = ((lens[i] + 7) >> 3);
        assert(sh[right_idx] == KASAN_SHADOW_ALLOCA_RIGHT);

        __asan_allocas_unpoison(base - 32, base + 64);
        for (int k = -4; k < 8; k++)
            assert(sh[k] == 0);
    }

    munmap(shadow_win, PAGE_2M_SIZE);
}

struct host_kasan_global {
    uintptr_t beg;
    uintptr_t size;
    uintptr_t size_with_redzone;
    uintptr_t name;
    uintptr_t module_name;
    uintptr_t has_dynamic_init;
    uintptr_t location;
    uintptr_t odr_indicator;
};

extern void __asan_register_globals(void *table, unsigned long count);

static void run_panic_77_case(void (*fn)(void))
{
    int pid = host_fork_for_test();
    assert(pid >= 0);
    if (pid == 0) {
        g_panic_exit_77 = 1;
        fn();
        host_exit_for_test(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 77);
}

static uintptr_t g_bad_base;
static void bad_count_overflow(void)
{
    struct host_kasan_global tbl = { .beg = g_bad_base, .size = 9, .size_with_redzone = 32 };
    __asan_register_globals(&tbl, (~0UL / sizeof(tbl)) + 1UL);
}
static void bad_misaligned_tbl(void)
{
    __asan_register_globals((void *)(g_bad_base + 1), 1);
}
static void bad_truncated_tbl(void)
{
    struct host_kasan_global tbl = { .beg = g_bad_base, .size = 9, .size_with_redzone = 32 };
    kasan_globals_set_image_bounds_for_test((uintptr_t)&tbl, (uintptr_t)&tbl + 32);
    __asan_register_globals(&tbl, 1);
}
static void bad_unmapped_shadow(void)
{
    struct host_kasan_global tbl = { .beg = g_bad_base, .size = 9, .size_with_redzone = 32 };
    kasan_globals_set_image_bounds_for_test(g_bad_base, g_bad_base + 0x10000);
    __asan_register_globals(&tbl, 1);
}

static void test_globals_registration(void)
{
    setup_installed_shadow();
    uintptr_t base = KASAN_KERNEL_VA_BASE + 0x10000ULL;
    assert(kasan_shadow_prepare(base, PAGE_2M_SIZE) == 0);
    uint8_t *sh = lookup_shadow_ptr(base);
    assert(sh != NULL);

    void *shadow_win = mmap((void *)(uintptr_t)KASAN_SHADOW_BASE, PAGE_2M_SIZE,
                            PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                            -1, 0);
    assert(shadow_win != MAP_FAILED);
    uint8_t *sh_win = (uint8_t *)shadow_win + (0x10000ULL >> 3);

    struct host_kasan_global g9 = {
        .beg = base,
        .size = 9,
        .size_with_redzone = 32,
    };
    uintptr_t tbl_lo = (uintptr_t)&g9 < base ? (uintptr_t)&g9 : base;
    uintptr_t tbl_hi = ((uintptr_t)(&g9 + 1) > base + 64) ? (uintptr_t)(&g9 + 1) : (base + 64);
    kasan_globals_set_image_bounds_for_test(tbl_lo, tbl_hi);

    __asan_register_globals(&g9, 1);
    assert(sh_win[0] == 0x00);
    assert(sh_win[1] == 0x01);
    assert(sh_win[2] == KASAN_SHADOW_GLOBAL_RIGHT);
    assert(sh_win[3] == KASAN_SHADOW_GLOBAL_RIGHT);

    /* Idempotent re-registration preserves [0, 1, 0xf9, 0xf9] */
    __asan_register_globals(&g9, 1);
    assert(sh_win[0] == 0x00 && sh_win[1] == 0x01 && sh_win[2] == KASAN_SHADOW_GLOBAL_RIGHT);

    /* Malformed tables panic (exit 77 in child) without touching shadow */
    memset(shadow_win, 0xAA, PAGE_2M_SIZE);
    g_bad_base = base;
    run_panic_77_case(bad_count_overflow);
    run_panic_77_case(bad_misaligned_tbl);
    run_panic_77_case(bad_truncated_tbl);
    /* Clear shadow PUD so bad_unmapped_shadow sees unmapped shadow */
    memset(g_shadow_pud, 0, PAGE_4K_SIZE);
    run_panic_77_case(bad_unmapped_shadow);
    assert(sh_win[0] == 0xAA);

    munmap(shadow_win, PAGE_2M_SIZE);
}

static void test_no_panics_seen(void)
{
    assert(g_panic_calls == 0);
}

HOST_CASE(kasan_boundaries, test_invalid_ranges, NULL, test_invalid_ranges, NULL);
HOST_CASE(kasan_boundaries, test_mapping_lifetime_4k, NULL, test_mapping_lifetime_4k, NULL);
HOST_CASE(kasan_boundaries, test_mapping_lifetime_2m, NULL, test_mapping_lifetime_2m, NULL);
HOST_CASE(kasan_boundaries, test_aliases_independent, NULL, test_aliases_independent, NULL);
HOST_CASE(kasan_boundaries, test_alloca_poison_and_unpoison, NULL, test_alloca_poison_and_unpoison, NULL);
HOST_CASE(kasan_boundaries, test_globals_registration, NULL, test_globals_registration, NULL);
HOST_CASE(kasan_boundaries, test_no_panics_seen, NULL, test_no_panics_seen, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
