/* @os01-test
 * id: test_x86_user_stack
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: x86-user-stack
 * scenarios: [memory.user_stack.x86_install]
 */
/*
 * x86_64 user stack from resident 4 KiB pages (User VM 3 Task 2).
 *
 * The link group carries the REAL mapper (arch/x86_64/memory/vmm.c),
 * the REAL VMA list (kernel/memory/vm_area.c), the REAL installer and
 * writer (arch/x86_64/memory/user_stack.c) and the REAL shared writer
 * (kernel/memory/user_stack.c), with ARCH_PAGE_OFFSET=0 so a fixture
 * "physical" address is the host address of a page image.
 *
 * The PMM double hands out page images in a scrambled order, so two
 * consecutive stack pages are never physically adjacent.
 */
#include <test_framework.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/vma.h>
#include <memory/vm_area.h>
#include <memory/user_resident.h>
#include <memory/user_stack.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/user_stack.h>

#define PAGE_BYTES   4096u
#define POOL_PAGES   1200
#define POOL_STRIDE  397   /* coprime with POOL_PAGES */
#define STACK_PAGES  512u
#define POISON       0xA5u
#define TABLE_CAP    64
#define KMALLOC_CAP  16

/* ── Mock PMM: scrambled 4 KiB subpages ─────────────────────── */
static uint8_t *g_pool[POOL_PAGES];
static bool     g_pool_used[POOL_PAGES];
static int      g_pool_cursor;

static int      g_alloc_calls;
static int      g_alloc_fail_at;    /* 1-based; 0 = never */
static int      g_free_calls;
static int      g_double_frees;
static uint64_t g_last_free_pa;

static int      g_table_allocs;
static int      g_table_frees;
static int      g_table_fail_at;    /* 1-based; 0 = never */
static int      g_table_failures;   /* injected OOMs: no table handed out */
static void    *g_tables[TABLE_CAP];
static int      g_table_n;

static int      g_kmalloc_calls;
static int      g_kmalloc_fail_at;  /* 1-based; 0 = never */
static int      g_kfree_calls;
static void    *g_live_kmalloc[KMALLOC_CAP];
static int      g_live_kmalloc_n;

static int      g_free_2m_calls;
static int      g_sync_calls;

static struct Page g_mock_pages[8];
struct Physical_Memory_Manager PMMngr = { .pages_struct = g_mock_pages };

uint32_t num_cpus = 1;
void tlb_shootdown(void) {}

uint64_t page_clean(struct Page *page) { (void)page; return 0; }

void free_pages(struct Page *page, int32_t number)
{
    (void)page;
    (void)number;
    g_free_2m_calls++;
}

int pmm_cow_release(uint64_t phys, bool *last)
{
    (void)phys;
    if (last)
        *last = false;
    return 0;
}

void x86_vmm_local_sync(void) { g_sync_calls++; }

static int pool_slot_of(uint64_t pa)
{
    for (int i = 0; i < POOL_PAGES; i++)
        if ((uint64_t)(uintptr_t)g_pool[i] == pa)
            return i;
    return -1;
}

static int pool_used_count(void)
{
    int n = 0;
    for (int i = 0; i < POOL_PAGES; i++)
        if (g_pool_used[i])
            n++;
    return n;
}

uint64_t alloc_4k_page(void)
{
    g_alloc_calls++;
    if (g_alloc_fail_at > 0 && g_alloc_calls == g_alloc_fail_at)
        return 0;
    for (int i = 0; i < POOL_PAGES; i++) {
        int slot = (g_pool_cursor + i * POOL_STRIDE) % POOL_PAGES;
        if (!g_pool_used[slot]) {
            g_pool_used[slot] = true;
            g_pool_cursor = slot + 1;
            return (uint64_t)(uintptr_t)g_pool[slot];
        }
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    g_free_calls++;
    g_last_free_pa = phys;
    int slot = pool_slot_of(phys);
    if (slot < 0 || !g_pool_used[slot]) {
        g_double_frees++;
        return;
    }
    g_pool_used[slot] = false;
}

/* ── Table allocation (--wrap=calloc) ───────────────────────── */
extern int posix_memalign(void **memptr, size_t alignment, size_t size);

void *__wrap_calloc(size_t n, size_t size)
{
    (void)n;
    (void)size;
    g_table_allocs++;
    if (g_table_fail_at > 0 && g_table_allocs == g_table_fail_at) {
        g_table_failures++;   /* counted as an attempt, never handed out */
        return NULL;
    }
    void *p = NULL;
    if (posix_memalign(&p, PAGE_BYTES, PAGE_BYTES) != 0 || !p)
        return NULL;
    memset(p, 0, PAGE_BYTES);
    if (g_table_n < TABLE_CAP)
        g_tables[g_table_n++] = p;
    return p;
}

void *kmalloc(size_t size)
{
    g_kmalloc_calls++;
    if (g_kmalloc_fail_at > 0 && g_kmalloc_calls == g_kmalloc_fail_at)
        return NULL;
    void *p = malloc(size);
    if (p && g_live_kmalloc_n < KMALLOC_CAP)
        g_live_kmalloc[g_live_kmalloc_n++] = p;
    return p;
}

size_t kfree(void *p)
{
    g_kfree_calls++;
    if (!p)
        return 0;
    for (int i = 0; i < g_table_n; i++) {
        if (g_tables[i] == p) {
            g_tables[i] = NULL;
            g_table_frees++;
            free(p);
            return 1;
        }
    }
    for (int i = 0; i < g_live_kmalloc_n; i++) {
        if (g_live_kmalloc[i] == p) {
            g_live_kmalloc[i] = g_live_kmalloc[--g_live_kmalloc_n];
            free(p);
            return 1;
        }
    }
    g_double_frees++;
    free(p);
    return 0;
}

/* ── mm / root fixture ──────────────────────────────────────── */
static mm_t     g_mm;
static uint64_t *g_root;
static uint64_t g_base;

static void fixture_reset(uint64_t stack_base)
{
    g_alloc_calls = 0;
    g_alloc_fail_at = 0;
    g_free_calls = 0;
    g_double_frees = 0;
    g_last_free_pa = 0;
    g_table_allocs = 0;
    g_table_frees = 0;
    g_table_fail_at = 0;
    g_table_failures = 0;
    g_table_n = 0;
    memset(g_tables, 0, sizeof(g_tables));
    g_kmalloc_calls = 0;
    g_kmalloc_fail_at = 0;
    g_kfree_calls = 0;
    g_live_kmalloc_n = 0;
    memset(g_live_kmalloc, 0, sizeof(g_live_kmalloc));
    g_free_2m_calls = 0;
    g_sync_calls = 0;
    g_pool_cursor = 0;
    for (int i = 0; i < POOL_PAGES; i++) {
        g_pool_used[i] = false;
        memset(g_pool[i], POISON, PAGE_BYTES);
    }

    memset(&g_mm, 0, sizeof(g_mm));
    list_init(&g_mm.vma_list);
    spin_init(&g_mm.lock);
    g_mm.start_stack = stack_base;
    g_base = stack_base;
    g_root = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
    assert_not_null(g_root);
    g_mm.pgdir = (uint64_t *)Virt_To_Phy((uint64_t)g_root);
}

/* Outer cleanup: the root destructor releases every remaining leaf and
 * every intermediate table; VMA nodes are freed by the fixture. */
static void fixture_teardown(void)
{
    if (g_root) {
        vmm_free_user_map(g_root);
        g_root = NULL;
    }
    while (g_mm.vma_list.next != &g_mm.vma_list) {
        vma_t *v = container_of(g_mm.vma_list.next, vma_t, list);
        vm_area_unlink(v);
        kfree(v);
    }
    list_init(&g_mm.vma_list);
}

/* Every table the fixture actually handed out is released exactly once.
 * An injected OOM never produces a table, so it is not part of the
 * balance; the pointer sweep proves nothing was left live. */
static void assert_tables_released(void)
{
    assert_eq(g_table_allocs - g_table_failures, g_table_frees);
    for (int i = 0; i < g_table_n; i++)
        assert_true(g_tables[i] == NULL);
}

static uint8_t *page_bytes(uint64_t va)
{
    uint64_t pa = 0;
    if (x86_vmm_query_4k_page(g_root, va, &pa, NULL) != 0)
        return NULL;
    return (uint8_t *)Phy_To_Virt(pa);
}

static int count_stack_vmas(void)
{
    int n = 0;
    for (list_t *p = g_mm.vma_list.next; p != &g_mm.vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (v->vm_flags & VMA_STACK)
            n++;
    }
    return n;
}

static int count_leaves_in_stack(void)
{
    int n = 0;
    for (uint64_t i = 0; i < STACK_PAGES; i++) {
        uint64_t word = 0;
        if (x86_vmm_user_stack_slot(g_root, g_base + i * PAGE_BYTES, &word) == 0 &&
            word != 0)
            n++;
    }
    return n;
}

/* ── 1. Happy path: 512 resident leaves, one stack VMA ──────── */
TEST_FUNC(test_install_commits_full_resident_stack)
{
    fixture_reset(0x20400000ULL);

    assert_eq(0, x86_user_stack_install(&g_mm));

    /* One data page per stack page, nothing released. */
    assert_eq((int)STACK_PAGES, g_alloc_calls);
    assert_eq(0, g_free_calls);
    assert_eq(0, g_double_frees);

    uint64_t prev_pa = 0;
    int non_adjacent = 0;
    for (uint64_t i = 0; i < STACK_PAGES; i++) {
        uint64_t va = g_base + i * PAGE_BYTES;
        uint64_t pa = 0, flags = 0;
        assert_eq(0, x86_vmm_query_4k_page(g_root, va, &pa, &flags));
        assert_true(pa != 0);
        assert_eq(0ULL, pa & (PAGE_BYTES - 1));
        assert_true((flags & PAGE_VALID) != 0);
        assert_true((flags & PAGE_USER) != 0);
        assert_true((flags & PAGE_WRITE) != 0);
        assert_true((flags & PAGE_NO_EXEC) != 0);
        assert_true((flags & PAGE_COW) == 0);
        assert_true((flags & PAGE_PROTNONE) == 0);
        assert_true((flags & PAGE_HUGE) == 0);
        if (i > 0 && pa != prev_pa + PAGE_BYTES)
            non_adjacent++;
        prev_pa = pa;

        /* Every page was zero-filled by the installer. */
        const uint8_t *bytes = (const uint8_t *)Phy_To_Virt(pa);
        int nonzero = 0;
        for (uint32_t b = 0; b < PAGE_BYTES; b++)
            if (bytes[b] != 0)
                nonzero++;
        assert_eq(0, nonzero);
    }
    /* The pool is scrambled: consecutive leaves are not adjacent. */
    assert_true(non_adjacent > 0);

    /* The guard page directly below the stack stays unmapped. */
    uint64_t guard_word = 0xFFFF;
    assert_eq(0, x86_vmm_user_stack_slot(g_root, g_base - PAGE_BYTES, &guard_word));
    assert_eq(0ULL, guard_word);
    assert_eq(-ENOENT, x86_vmm_query_4k_page(g_root, g_base - PAGE_BYTES, NULL, NULL));

    /* Exactly one VMA, and it is the private anonymous RW/NX stack. */
    assert_eq(1, count_stack_vmas());
    vma_t *vma = vm_area_lookup(&g_mm, g_base);
    assert_not_null(vma);
    assert_eq(g_base, vma->vm_start);
    assert_eq(g_base + USER_PRODUCT_STACK_BYTES, vma->vm_end);
    assert_eq((uint64_t)(VMA_STACK | VMA_ANON | VMA_PROT_READ | VMA_PROT_WRITE),
              vma->vm_flags);
    assert_eq(0ULL, vma->vm_pgoff);
    assert_null(vma->vm_file);
    assert_null(vma->vm_shared_backing);

    fixture_teardown();
    assert_eq(0, g_double_frees);
    assert_eq(0, pool_used_count());
    assert_tables_released();
}

/* ── 2. Conflicts: no allocation, no rewrite ────────────────── */
static void expect_conflict(int expected_rc)
{
    assert_eq(expected_rc, x86_user_stack_install(&g_mm));
    assert_eq(0, g_alloc_calls);
    assert_eq(0, g_free_calls);
    assert_eq(0, count_stack_vmas());
}

TEST_FUNC(test_install_rejects_conflicts_untouched)
{
    /* guard page already mapped */
    fixture_reset(0x20400000ULL);
    uint64_t guard_pa = alloc_4k_page();
    g_alloc_calls = 0;
    assert_eq(0, x86_vmm_map_4k(g_root, guard_pa, g_base - PAGE_BYTES,
                                PAGE_USER_PTE | PAGE_NO_EXEC));
    uint64_t guard_before = 0;
    assert_eq(0, x86_vmm_user_stack_slot(g_root, g_base - PAGE_BYTES, &guard_before));
    expect_conflict(-EEXIST);
    uint64_t guard_after = 0;
    assert_eq(0, x86_vmm_user_stack_slot(g_root, g_base - PAGE_BYTES, &guard_after));
    assert_eq(guard_before, guard_after);
    assert_eq(0, count_leaves_in_stack());
    fixture_teardown();

    /* a later stack page already holds a stash (PROTNONE, no PRESENT) */
    fixture_reset(0x20400000ULL);
    uint64_t stash_va = g_base + 257 * PAGE_BYTES;
    uint64_t stash_pa = alloc_4k_page();
    g_alloc_calls = 0;
    assert_eq(0, x86_vmm_map_4k(g_root, stash_pa, stash_va,
                                PAGE_USER | PAGE_WRITE | PAGE_PROTNONE));
    uint64_t stash_before = 0;
    assert_eq(0, x86_vmm_user_stack_slot(g_root, stash_va, &stash_before));
    expect_conflict(-EEXIST);
    uint64_t stash_after = 0;
    assert_eq(0, x86_vmm_user_stack_slot(g_root, stash_va, &stash_after));
    assert_eq(stash_before, stash_after);
    fixture_teardown();

    /* a legal 2 MiB leaf already covers the range */
    fixture_reset(0x20400000ULL);
    size_t l0 = (size_t)(g_base >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t l1 = (size_t)(g_base >> PAGE_1G_SHIFT) & 0x1ff;
    size_t l2 = (size_t)(g_base >> PAGE_2M_SHIFT) & 0x1ff;
    uint64_t *pud = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
    uint64_t *pmd = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
    g_root[l0] = (uint64_t)(uintptr_t)pud | PAGE_USER_PGD;
    pud[l1] = (uint64_t)(uintptr_t)pmd | PAGE_USER_PUD;
    pmd[l2] = x86_pte_2m_make(0x800000ULL, PAGE_USER_PMD | PAGE_NO_EXEC);
    uint64_t pmd_before = pmd[l2];
    expect_conflict(-EEXIST);
    assert_eq(pmd_before, pmd[l2]);
    /* the walker reports the covering leaf as a conflict too */
    uint64_t word = 0;
    assert_eq(-EEXIST, x86_vmm_user_stack_slot(g_root, g_base, &word));
    fixture_teardown();

    /* a legal 1 GiB leaf already covers the range */
    fixture_reset(0x20400000ULL);
    pud = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
    g_root[l0] = (uint64_t)(uintptr_t)pud | PAGE_USER_PGD;
    pud[l1] = 0x40000000ULL | PAGE_HUGE | PAGE_USER | PAGE_WRITE |
              PAGE_VALID | PAGE_NO_EXEC;
    uint64_t pud_before = pud[l1];
    expect_conflict(-EEXIST);
    assert_eq(pud_before, pud[l1]);
    assert_eq(-EEXIST, x86_vmm_user_stack_slot(g_root, g_base, &word));
    /* Production never creates a 1 GiB leaf, so the root destructor
     * cannot walk one: restore the descriptor before destroying. */
    pud[l1] = 0;
    fixture_teardown();

    /* an existing VMA already intersects [guard, top) */
    fixture_reset(0x20400000ULL);
    vma_t *other = (vma_t *)kmalloc(sizeof(vma_t));
    assert_not_null(other);
    memset(other, 0, sizeof(*other));
    other->vm_start = g_base + 0x100000ULL;
    other->vm_end = g_base + 0x101000ULL;
    other->vm_flags = VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON;
    list_init(&other->list);
    assert_eq(0, vm_area_insert_sorted(&g_mm, other));
    g_kmalloc_calls = 0;
    expect_conflict(-EEXIST);
    fixture_teardown();
}

/* ── 3. Broken ancestors: helper-only, descriptors restored ── */
TEST_FUNC(test_slot_walker_rejects_broken_ancestors)
{
    struct {
        const char *what;
        int         level;    /* 0 = PGD, 1 = PUD, 2 = PMD */
        uint64_t    word;
        int         expect;
    } cases[] = {
        { "PGD reserved huge form",   0, PAGE_VALID | PAGE_USER | PAGE_WRITE | PAGE_HUGE, -EINVAL },
        { "PGD without USER",         0, PAGE_VALID | PAGE_WRITE,                        -EINVAL },
        { "PGD without WRITE",        0, PAGE_VALID | PAGE_USER,                         -EINVAL },
        { "PUD huge but not present", 1, PAGE_HUGE | PAGE_USER | PAGE_WRITE,             -EINVAL },
        { "PUD stash marker",         1, PAGE_VALID | PAGE_USER | PAGE_WRITE | PAGE_PROTNONE, -EINVAL },
        { "PUD without USER",         1, PAGE_VALID | PAGE_WRITE,                        -EINVAL },
        { "PMD huge but not present", 2, PAGE_HUGE | PAGE_USER | PAGE_WRITE,             -EINVAL },
        { "PMD unaligned table PA",   2, PAGE_VALID | PAGE_USER | PAGE_WRITE | 0x123ULL,  -EINVAL },
        { "PMD null table PA",        2, PAGE_VALID | PAGE_USER | PAGE_WRITE,            -EINVAL },
        { "PMD without WRITE",        2, PAGE_VALID | PAGE_USER,                         -EINVAL },
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        fixture_reset(0x20400000ULL);
        size_t l0 = (size_t)(g_base >> PAGE_PGD_SHIFT) & 0x1ff;
        size_t l1 = (size_t)(g_base >> PAGE_1G_SHIFT) & 0x1ff;
        size_t l2 = (size_t)(g_base >> PAGE_2M_SHIFT) & 0x1ff;

        uint64_t *pud = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
        uint64_t *pmd = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
        uint64_t *pt  = (uint64_t *)__wrap_calloc(1, PAGE_BYTES);
        assert_true(pud && pmd && pt);

        uint64_t *slot = NULL;
        uint64_t saved_pgd = 0, saved_pud = 0, saved_pmd = 0;
        switch (cases[i].level) {
        case 0:
            g_root[l0] = cases[i].word;
            saved_pgd = g_root[l0];
            slot = &g_root[l0];
            break;
        case 1:
            g_root[l0] = (uint64_t)(uintptr_t)pud | PAGE_USER_PGD;
            pud[l1] = cases[i].word;
            saved_pud = pud[l1];
            slot = &pud[l1];
            break;
        default:
            g_root[l0] = (uint64_t)(uintptr_t)pud | PAGE_USER_PGD;
            pud[l1] = (uint64_t)(uintptr_t)pmd | PAGE_USER_PUD;
            pmd[l2] = cases[i].word;
            saved_pmd = pmd[l2];
            slot = &pmd[l2];
            break;
        }

        uint64_t word = 0xDEAD;
        assert_eq(cases[i].expect,
                  x86_vmm_user_stack_slot(g_root, g_base, &word));
        /* nothing was allocated and the descriptor is untouched */
        assert_eq(0, g_alloc_calls);
        assert_eq(0, g_free_calls);
        assert_eq(cases[i].word, *slot);

        /* restore the chain so the root destructor can walk it */
        g_root[l0] = (uint64_t)(uintptr_t)pud | PAGE_USER_PGD;
        pud[l1] = (uint64_t)(uintptr_t)pmd | PAGE_USER_PUD;
        pmd[l2] = (uint64_t)(uintptr_t)pt | PAGE_USER_PUD;
        (void)saved_pgd; (void)saved_pud; (void)saved_pmd;
        fixture_teardown();
    }

    /* Out-of-envelope requests. */
    fixture_reset(0x20400000ULL);
    uint64_t word = 0;
    assert_eq(-EINVAL, x86_vmm_user_stack_slot(g_root, g_base + 1, &word));
    assert_eq(-EINVAL, x86_vmm_user_stack_slot(g_root, 0x800000000000ULL, &word));
    assert_eq(-EINVAL, x86_vmm_user_stack_slot(NULL, g_base, &word));
    fixture_teardown();
}

/* ── 4. Failure injection: each page returned exactly once ─── */
static void expect_install_failure(int expected_prefix, int expected_uninstalled)
{
    assert_eq(-ENOMEM, x86_user_stack_install(&g_mm));
    assert_eq(0, count_stack_vmas());
    assert_eq(0, count_leaves_in_stack());
    assert_eq(0, g_double_frees);
    /* installed prefix + the page that never reached the table */
    assert_eq(expected_prefix + expected_uninstalled, g_free_calls);
    /* every page this call took is back in the pool */
    assert_eq(0, pool_used_count());
    assert_eq(0, g_live_kmalloc_n);
}

TEST_FUNC(test_install_failure_returns_each_page_once)
{
    /* VMA node allocation fails before any data page. */
    fixture_reset(0x20400000ULL);
    g_kmalloc_fail_at = 1;
    assert_eq(-ENOMEM, x86_user_stack_install(&g_mm));
    assert_eq(0, g_alloc_calls);
    assert_eq(0, g_free_calls);
    assert_eq(0, count_stack_vmas());
    assert_eq(0, count_leaves_in_stack());
    assert_eq(0, g_live_kmalloc_n);
    fixture_teardown();
    assert_tables_released();

    /* Data page 1 / 257 / 512 fail to allocate.  The failing call is
     * counted, so alloc_calls == the injected index. */
    const int data_fail[] = { 1, 257, 512 };
    for (size_t i = 0; i < sizeof(data_fail) / sizeof(data_fail[0]); i++) {
        fixture_reset(0x20400000ULL);
        g_alloc_fail_at = data_fail[i];
        expect_install_failure(data_fail[i] - 1, 0);
        assert_eq(data_fail[i], g_alloc_calls);
        fixture_teardown();
        assert_tables_released();
        assert_eq(0, pool_used_count());
    }

    /* Intermediate-table OOM at each level.  The base is placed so the
     * 2 MiB range spans two PMD slots.  Table call 1 is the fixture
     * root, so the installer allocates PUD (2), PMD (3), PT#1 (4) for
     * the first page and PT#2 (5) when the second PMD slot starts. */
    const int table_fail[] = { 2, 3, 4, 5 };
    const int prefix[]     = { 0, 0, 0, 1 };
    for (size_t i = 0; i < sizeof(table_fail) / sizeof(table_fail[0]); i++) {
        fixture_reset(0x205FF000ULL);
        g_table_fail_at = table_fail[i];
        expect_install_failure(prefix[i], 1);
        assert_eq(prefix[i] + 1, g_alloc_calls);
        fixture_teardown();
        assert_tables_released();
        assert_eq(0, pool_used_count());
    }
}

/* ── 5. Writer: scattered pages + leaf validation ───────────── */
static void fill_all_pages(uint8_t value)
{
    for (uint64_t i = 0; i < STACK_PAGES; i++) {
        uint8_t *bytes = page_bytes(g_base + i * PAGE_BYTES);
        assert_not_null(bytes);
        memset(bytes, value, PAGE_BYTES);
    }
}

/* Counts bytes equal to value across every page that still has a
 * leaf; a deliberately withdrawn leaf contributes nothing. */
static int count_bytes(uint8_t value)
{
    int n = 0;
    for (uint64_t i = 0; i < STACK_PAGES; i++) {
        const uint8_t *bytes = page_bytes(g_base + i * PAGE_BYTES);
        if (!bytes)
            continue;
        for (uint32_t b = 0; b < PAGE_BYTES; b++)
            if (bytes[b] == value)
                n++;
    }
    return n;
}

TEST_FUNC(test_writer_writes_scattered_pages_and_validates_leaves)
{
    fixture_reset(0x20400000ULL);
    assert_eq(0, x86_user_stack_install(&g_mm));
    fill_all_pages(POISON);

    uint8_t src[17];
    for (unsigned i = 0; i < sizeof(src); i++)
        src[i] = (uint8_t)(0x10u + i);

    /* Crosses into the second page: each page gets its own bytes. */
    assert_eq(0, x86_user_stack_write(&g_mm, g_base + 4091, src, sizeof(src)));
    uint8_t *first = page_bytes(g_base);
    uint8_t *second = page_bytes(g_base + PAGE_BYTES);
    assert_mem_eq(src, first + 4091, 5);
    assert_mem_eq(src + 5, second, 12);
    /* Only the 17 written bytes left the poison pattern. */
    assert_eq((int)(STACK_PAGES * PAGE_BYTES) - 17, count_bytes(POISON));

    /* Out-of-range writes are refused without touching a page. */
    int poison_before = count_bytes(POISON);
    assert_eq(-EFAULT, x86_user_stack_write(&g_mm, g_base - 1, src, 4));
    assert_eq(-EFAULT, x86_user_stack_write(&g_mm,
                                            g_base + USER_PRODUCT_STACK_BYTES - 1,
                                            src, 2));
    assert_eq(poison_before, count_bytes(POISON));

    /* Zero-length writes never consult a leaf. */
    assert_eq(0, x86_user_stack_write(&g_mm,
                                      g_base + USER_PRODUCT_STACK_BYTES, src, 0));
    assert_eq(poison_before, count_bytes(POISON));

    /* A VA outside the stack VMA is refused. */
    vma_t *other = (vma_t *)kmalloc(sizeof(vma_t));
    assert_not_null(other);
    memset(other, 0, sizeof(*other));
    other->vm_start = g_base + 0x400000ULL;
    other->vm_end = g_base + 0x401000ULL;
    other->vm_flags = VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON;
    list_init(&other->list);
    assert_eq(0, vm_area_insert_sorted(&g_mm, other));
    assert_eq(-EFAULT, x86_user_stack_write(&g_mm, g_base + 0x400000ULL, src, 4));

    /* Leaf-level refusals: the writer never writes a page it cannot
     * prove is an exclusive user RW/NX stack leaf. */
    struct {
        uint64_t word;
        int      expect;
    } bad[] = {
        { 0ULL,                                                     -EFAULT }, /* absent */
        { PAGE_VALID | PAGE_USER | PAGE_WRITE,                      -EFAULT }, /* executable */
        { PAGE_VALID | PAGE_USER | PAGE_WRITE | PAGE_NO_EXEC | PAGE_COW, -EFAULT }, /* COW */
        { PAGE_VALID | PAGE_WRITE | PAGE_NO_EXEC,                   -EFAULT }, /* supervisor */
        { PAGE_VALID | PAGE_USER | PAGE_NO_EXEC,                    -EFAULT }, /* read-only */
        { PAGE_USER | PAGE_WRITE | PAGE_NO_EXEC | PAGE_PROTNONE,    -EFAULT }, /* stash */
    };

    uint64_t target = g_base + 3 * PAGE_BYTES;
    uint64_t *pte = vmm_pt_walk(g_root, target, 0, 0);
    assert_not_null(pte);
    uint64_t good = *pte;

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        *pte = bad[i].word;
        poison_before = count_bytes(POISON);
        assert_eq(bad[i].expect,
                  x86_user_stack_write(&g_mm, target, src, sizeof(src)));
        assert_eq(poison_before, count_bytes(POISON));
    }

    /* A 2 MiB leaf covering the page is refused as well. */
    *pte = good;
    size_t l0 = (size_t)(g_base >> PAGE_PGD_SHIFT) & 0x1ff;
    size_t l1 = (size_t)(g_base >> PAGE_1G_SHIFT) & 0x1ff;
    size_t l2 = (size_t)(g_base >> PAGE_2M_SHIFT) & 0x1ff;
    uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(g_root[l0]));
    uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pud[l1]));
    uint64_t saved_pmd = pmd[l2];
    pmd[l2] = x86_pte_2m_make(0x800000ULL, PAGE_USER_PMD | PAGE_NO_EXEC);
    assert_eq(-EFAULT, x86_user_stack_write(&g_mm, target, src, sizeof(src)));
    pmd[l2] = saved_pmd;

    /* With the good leaf restored the write works again. */
    assert_eq(0, x86_user_stack_write(&g_mm, target, src, sizeof(src)));

    fixture_teardown();
    assert_eq(0, g_double_frees);
    assert_eq(0, pool_used_count());
}

HOST_CASE(x86_user_stack, test_install_commits_full_resident_stack, NULL, test_install_commits_full_resident_stack, NULL);
HOST_CASE(x86_user_stack, test_install_rejects_conflicts_untouched, NULL, test_install_rejects_conflicts_untouched, NULL);
HOST_CASE(x86_user_stack, test_slot_walker_rejects_broken_ancestors, NULL, test_slot_walker_rejects_broken_ancestors, NULL);
HOST_CASE(x86_user_stack, test_install_failure_returns_each_page_once, NULL, test_install_failure_returns_each_page_once, NULL);
HOST_CASE(x86_user_stack, test_writer_writes_scattered_pages_and_validates_leaves, NULL, test_writer_writes_scattered_pages_and_validates_leaves, NULL);

__attribute__((constructor))
static void x86_user_stack_host_init(void)
{
    for (int i = 0; i < POOL_PAGES; i++) {
        void *p = NULL;
        if (posix_memalign(&p, PAGE_BYTES, PAGE_BYTES) != 0 || !p) {
            printf("  [FAIL] pool allocation %d\n", i);
            abort();
        }
        g_pool[i] = (uint8_t *)p;
    }
}

__attribute__((destructor))
static void x86_user_stack_host_fini(void)
{
    for (int i = 0; i < POOL_PAGES; i++)
        free(g_pool[i]);
}

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
