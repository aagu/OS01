/* @os01-test
 * id: test_brk_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: nightly
 * link: brk-suite
 * mock: mm-brk
 * isolation: none
 * scenarios: [memory.brk.pages, memory.brk.dispatcher]
 */
/*
 * test_brk_suite.c — aggregated brk page-lifecycle and SYS_brk syscall
 * dispatcher host test suite (2 -> 1).
 */

#include "test_framework.h"
#include "brk_stubs.h"
#include <mock_core.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <sync/futex.h>
#include <memory/vma.h>
#include <arch/x86_64/vma.h>

#define HOSTTEST_SUITE_ID "hosttests"

/* ==================== BRK PAGES ==================== */

#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
/* Forward-declare mm_set_brk so the test builds RED before the
 * production declaration lands in kernel/include/memory/vma.h.
 * Once the production header gains the prototype, this forward
 * declaration is harmless (declarations match). */
int mm_set_brk(mm_t *mm, uint64_t requested, uint64_t *result);

/* ── Layout constants (mirror kernel/include/sched/task.h) ── */
#define USER_CODE_ADDR     0x400000UL
#define USER_ENVELOPE_SIZE 0x20000000UL
#define USER_PAGE_SIZE     USER_ENVELOPE_SIZE
#define USER_STACK_BASE    0x20400000UL
#define HEAP_LIMIT         (USER_CODE_ADDR + USER_ENVELOPE_SIZE - 0x1000UL)

#define PAGE_VALID_BIT  0x1UL
#define PAGE_WRITE_BIT  0x2UL
#define PAGE_USER_BIT   0x4UL
#define PAGE_COW_BIT    (1UL << 10)
#define PAGE_PROTNONE_BIT (1UL << 9)

/* ── Per-test fixture ─────────────────────────────────────── */

static mm_t fixture_mm;
static vma_t *heap_vma;

static void setup_mm(uint64_t elf_end)
{
    brk_stubs_reset();
    mock_reset_all();
    memset(&fixture_mm, 0, sizeof(fixture_mm));
    list_init(&fixture_mm.vma_list);
    /* Identity pgdir: any non-NULL pointer (the host walker uses
     * identity Phy_To_Virt). */
    fixture_mm.pgdir = (uint64_t *)0x100000ULL;
    fixture_mm.mmap_base = 0x40000000UL;
    /* Run the real heap initializer */
    int rc = mm_init_user_heap(&fixture_mm, elf_end);
    assert_eq(0, rc);

    /* Find the heap VMA.  vm_area_lookup won't match it (zero-length),
     * so we walk the list directly. */
    heap_vma = NULL;
    for (list_t *p = fixture_mm.vma_list.next;
         p != &fixture_mm.vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (v->vm_flags & VMA_HEAP) { heap_vma = v; break; }
    }
    assert_not_null(heap_vma);
}

/* ── Helpers ──────────────────────────────────────────────── */

static int vma_list_count(list_t *head) __attribute__((unused));
static int vma_list_count(list_t *head)
{
    int n = 0;
    for (list_t *p = head->next; p != head; p = p->next) n++;
    return n;
}

/* Count consecutive mapped pages starting at va, page-step. */
static int count_mapped_pages(uint64_t start_va, int max)
{
    int n = 0;
    for (uint64_t va = start_va; n < max; va += PAGE_4K_SIZE, n++) {
        if (!brk_find_mapping(va)) break;
    }
    return n;
}

/* ── Brief Step 1: mm_set_brk tests ──────────────────────── */

static void test_brk_query_returns_current(void)
{
    TEST_SUITE("mm_set_brk — query returns current end_brk");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t result = 0xDEADBEEF;
    int ret = mm_set_brk(&fixture_mm, 0, &result);
    assert_eq(0, ret);
    assert_eq(fixture_mm.start_brk, result);
    /* Query must NOT change end_brk, vm_end, or PTEs. */
    assert_eq(fixture_mm.start_brk, fixture_mm.end_brk);
    assert_eq(heap_vma->vm_end, fixture_mm.end_brk);
    assert_eq(0, brk_state.total_maps);
}

static void test_brk_query_with_null_result_pointer(void)
{
    TEST_SUITE("mm_set_brk — query accepts NULL result pointer");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Per the brief, requested == 0 returns 0 (success). The
     * kernel-side SYS_brk handler always passes a real &result,
     * but mm_set_brk itself must not panic on NULL result. */
    int ret = mm_set_brk(&fixture_mm, 0, NULL);
    assert_eq(0, ret);
}

static void test_brk_lower_bound_returns_einval(void)
{
    TEST_SUITE("mm_set_brk — requested < start_brk → -EINVAL");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t result = 0xDEADBEEF;
    uint64_t requested = fixture_mm.start_brk - 1;
    int ret = mm_set_brk(&fixture_mm, requested, &result);
    assert_eq(-EINVAL, ret);
    /* result must be unchanged on failure. */
    assert_eq((uint64_t)0xDEADBEEF, result);
    /* End break + VMA + PTEs unchanged. */
    assert_eq(fixture_mm.start_brk, fixture_mm.end_brk);
    assert_eq(heap_vma->vm_end, fixture_mm.end_brk);
    assert_eq(0, brk_state.total_maps);
}

static void test_brk_upper_bound_returns_enomem(void)
{
    TEST_SUITE("mm_set_brk — requested > heap_limit → -ENOMEM");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t result = 0xDEADBEEF;
    uint64_t requested = HEAP_LIMIT + 1;
    int ret = mm_set_brk(&fixture_mm, requested, &result);
    assert_eq(-ENOMEM, ret);
    assert_eq((uint64_t)0xDEADBEEF, result);
    assert_eq(fixture_mm.start_brk, fixture_mm.end_brk);
    assert_eq(0, brk_state.total_maps);
}

static void test_brk_same_page_growth_no_new_pte(void)
{
    TEST_SUITE("mm_set_brk — same-page growth (no new PTE)");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* First grow by 0x100 within the first page (one 4 KiB leaf
     * mapped, end_brk ends partway through that page).  Then
     * grow by another 0x100 within the SAME page — must NOT map
     * a new PTE (brief §5.2: "同页内增长无需新页"). */
    uint64_t partial = fixture_mm.start_brk + 0x100;
    uint64_t result;
    int ret = mm_set_brk(&fixture_mm, partial, &result);
    assert_eq(0, ret);
    assert_eq(1, brk_state.total_maps);    /* baseline (first page) */

    uint64_t new_brk = partial + 0x100;     /* still in the same page */
    int maps_before = brk_state.total_maps;
    int allocs_before = brk_state.total_allocs;
    ret = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, ret);
    assert_eq(new_brk, result);
    assert_eq(new_brk, fixture_mm.end_brk);
    assert_eq(new_brk, heap_vma->vm_end);
    assert_eq(maps_before,   brk_state.total_maps);
    assert_eq(allocs_before, brk_state.total_allocs);
}

static void test_brk_multipage_growth_each_page_zeroed(void)
{
    TEST_SUITE("mm_set_brk — multi-page growth (each page zeroed)");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Move break forward by 3 pages. */
    long ok0 = mock_calls("kmalloc"), fr0 = mock_calls("kfree");
    uint64_t new_brk = fixture_mm.start_brk + 3 * PAGE_4K_SIZE;
    uint64_t result;
    int ret = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, ret);
    assert_eq(new_brk, result);

    /* All 3 pages mapped, none COW. */
    assert_eq(3, count_mapped_pages(fixture_mm.start_brk, 4));
    assert_eq(3, brk_state.total_maps);
    assert_eq(3, brk_state.total_allocs);

    /* Each page must be zeroed: every backing buffer at those
     * phys addrs is all-zero. */
    for (int i = 0; i < 3; i++) {
        uint64_t va = fixture_mm.start_brk + i * PAGE_4K_SIZE;
        brk_pte_record_t *m = brk_find_mapping(va);
        assert_not_null(m);
        brk_page_record_t *rec = brk_find_page(m->phys);
        assert_not_null(rec);
        unsigned char *p = (unsigned char *)rec->backing;
        for (int j = 0; j < 64; j++) {   /* spot-check first 64 bytes */
            assert_eq(0, (int)p[j]);
        }
    }
    /* PTE flags: user R/W present, never executable
     * (PTE permissions plan: heap data pages are NX). */
    brk_pte_record_t *m = brk_find_mapping(fixture_mm.start_brk);
    assert_eq(PAGE_USER | PAGE_WRITE | PAGE_VALID | PAGE_NO_EXEC, m->flags);

    /* Temp-array balance: every kmalloc mm_set_brk made for this
     * growth (the success log) must have been returned by the time
     * the call ended — a successful grow may not leak its staging
     * bookkeeping.  Deltas only: the fixture's own heap VMA is
     * deliberately never freed, so cumulative counts never balance. */
    assert_eq(mock_calls("kmalloc") - ok0, mock_calls("kfree") - fr0);
}

/* ── PT_INTERP contract: heap growth must not swallow a foreign
 * leaf (the ELF loader may place an interpreter inside the heap
 * window).  Regression for the review round: grow used to SKIP an
 * occupied page and still commit the boundary, after which a later
 * shrink withdrew and freed the interpreter's page. */
static void test_brk_grow_rejects_foreign_page(void)
{
    TEST_SUITE("mm_set_brk — grow over a foreign leaf → -ENOMEM");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Commit two ordinary heap pages first. */
    uint64_t base = fixture_mm.start_brk;
    uint64_t two_pages = base + 2 * PAGE_4K_SIZE;
    uint64_t result = 0;
    assert_eq(0, mm_set_brk(&fixture_mm, two_pages, &result));
    assert_eq(two_pages, fixture_mm.end_brk);
    assert_eq(2, count_mapped_pages(base, 8));
    int maps_before = brk_state.total_maps;

    /* A foreign leaf three pages past the committed range — the
     * shape of an interpreter image inside the heap window.  Its
     * backing byte marks it so any withdraw/free would be visible. */
    uint64_t foreign_va = base + 5 * PAGE_4K_SIZE;
    uint64_t foreign_phys = alloc_4k_page();
    assert_true(foreign_phys != 0);
    memset((void *)(uintptr_t)foreign_phys, 0x5A, PAGE_4K_SIZE);
    assert_eq(0, x86_vmm_map_4k(fixture_mm.pgdir, foreign_phys, foreign_va,
                                PAGE_USER | PAGE_WRITE | PAGE_VALID |
                                PAGE_NO_EXEC));

    /* Growing the heap across the foreign leaf must fail before any
     * commit: boundary, VMA end, and the foreign leaf (identity and
     * content) keep their pre-call values. */
    result = 0xDEADBEEF;
    assert_eq(-ENOMEM,
              mm_set_brk(&fixture_mm, base + 8 * PAGE_4K_SIZE, &result));
    assert_eq((uint64_t)0xDEADBEEF, result);
    assert_eq(two_pages, fixture_mm.end_brk);
    assert_eq(heap_vma->vm_end, fixture_mm.end_brk);
    /* The staged leaves this call rolled back are unmapped again —
     * count_mapped_pages below proves the committed extent is still
     * exactly the two owned pages. */
    brk_pte_record_t *rec = brk_find_mapping(foreign_va);
    assert_not_null(rec);
    assert_eq(foreign_phys, rec->phys);
    assert_eq(0x5A, (int)((unsigned char *)(uintptr_t)foreign_phys)[0]);
    /* The owned heap pages survive the rejected grow. */
    assert_eq(2, count_mapped_pages(base, 8));

    /* A later shrink over the SAME range must stay consistent and
     * leave the foreign leaf intact. */
    assert_eq(0, mm_set_brk(&fixture_mm, base + PAGE_4K_SIZE, &result));
    assert_eq(base + PAGE_4K_SIZE, fixture_mm.end_brk);
    rec = brk_find_mapping(foreign_va);
    assert_not_null(rec);
    assert_eq(foreign_phys, rec->phys);
    assert_eq(0x5A, (int)((unsigned char *)(uintptr_t)foreign_phys)[0]);
}

static void test_grow_rejects_foreign_stash(void)
{
    TEST_SUITE("mm_set_brk — grow rejects foreign PROTNONE stash");

    setup_mm(USER_CODE_ADDR + 0x1000);
    uint64_t base = fixture_mm.start_brk;
    uint64_t foreign_va = base + 2 * PAGE_4K_SIZE;
    uint64_t foreign_phys = alloc_4k_page();
    assert_true(foreign_phys != 0);
    uint64_t stash_pte = foreign_phys | PAGE_USER_BIT | PAGE_PROTNONE_BIT;
    assert_eq(0, x86_vmm_map_4k(fixture_mm.pgdir, foreign_phys, foreign_va,
                                 PAGE_USER_BIT | PAGE_PROTNONE_BIT));

    int frees_before = brk_state.total_frees;
    int puts_before  = brk_state.total_cow_puts;
    uint64_t result  = 0xCAFEBABEUL;
    assert_eq(-ENOMEM, mm_set_brk(&fixture_mm, base + 4 * PAGE_4K_SIZE, &result));
    assert_eq((uint64_t)0xCAFEBABEUL, result);
    assert_eq(base, fixture_mm.end_brk);
    assert_eq(base, heap_vma->vm_end);
    /* Pages 0 and 1 were staged and rolled back; foreign stash at page 2 was never touched. */
    assert_eq(frees_before + 2, brk_state.total_frees);
    assert_eq(puts_before, brk_state.total_cow_puts);
    assert_eq(1, brk_find_page(foreign_phys)->in_use);
    uint64_t *pte = vmm_pt_walk(fixture_mm.pgdir, foreign_va, 0, 0);
    assert_not_null(pte);
    assert_eq(stash_pte, *pte);
}

static void test_brk_multipage_growth_flushes_tlb(void)
{
    TEST_SUITE("mm_set_brk — multi-page growth flushes TLB");

    setup_mm(USER_CODE_ADDR + 0x1000);

    int tlb_before = (int)brk_arch_flushes;
    uint64_t new_brk = fixture_mm.start_brk + 2 * PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);
    /* At least one TLB flush after multi-page growth. */
    assert_true(brk_arch_flushes > (unsigned long)tlb_before);
}

/* Unmap/TLB ownership plan Task 2: the shrink path withdraws the
 * released leaves, syncs the (active) root, and only then releases
 * the withdrawn descriptors — a release may never precede the
 * sync. */
static void test_brk_shrink_release_after_flush(void)
{
    TEST_SUITE("mm_set_brk — shrink: clear -> flush -> release order");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Commit two pages first. */
    uint64_t base = fixture_mm.start_brk;
    uint64_t result;
    assert_eq(0, mm_set_brk(&fixture_mm, base + 2 * PAGE_4K_SIZE, &result));

    /* Shrink back to one page: the leaf at base+0x1000 is released. */
    brk_events_reset();
    assert_eq(0, mm_set_brk(&fixture_mm, base + PAGE_4K_SIZE, &result));

    const char *ev = brk_event_log();
    int n = brk_event_count();
    assert_true(n >= 3);
    int first_c = -1, first_sync = -1, first_release = -1;
    for (int i = 0; i < n; i++) {
        if (ev[i] == 'c' && first_c < 0) first_c = i;
        if ((ev[i] == 'F' || ev[i] == 'S') && first_sync < 0)
            first_sync = i;
        if ((ev[i] == 'f' || ev[i] == 'P') && first_release < 0)
            first_release = i;
    }
    assert_true(first_c >= 0);
    assert_true(first_sync > first_c);
    assert_true(first_release > first_sync);
}

/* Review fix 2: the shrink retained-tail privatize must put the
 * COW ref only AFTER the TLB sync — at sync time the other owner's
 * reference must still be visible. */
static void test_brk_shrink_tail_ref_until_sync(void)
{
    TEST_SUITE("mm_set_brk — shrink tail: COW ref retained until sync");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t base = fixture_mm.start_brk;
    uint64_t result;
    assert_eq(0, mm_set_brk(&fixture_mm, base + 2 * PAGE_4K_SIZE, &result));

    /* Mark the retained-tail page (base+0x1000) as COW with two
     * owners, as fork would. */
    uint64_t tail_phys = 0;
    {
        brk_pte_record_t *rec = brk_find_mapping(base + PAGE_4K_SIZE);
        assert_not_null(rec);
        tail_phys = rec->phys;
        /* Two owners, as fork would set up (parent + child). */
        page_cow_get(tail_phys);
        page_cow_get(tail_phys);
        rec->pte |= PAGE_COW;
        rec->pte &= ~(uint64_t)PAGE_WRITE;
        rec->flags |= PAGE_COW;
    }
    brk_mark_sync_check(tail_phys);

    /* Shrink INTO the tail page: [base+0x1800, base+0x2000) is the
     * retained tail of page base+0x1000. */
    assert_eq(0, mm_set_brk(&fixture_mm, base + 0x1800, &result));

    /* At sync time BOTH references were still held. */
    assert_eq(2, brk_refs_at_sync);
    /* After the call one put dropped it to the other owner's ref;
     * the page is still alive. */
    brk_page_record_t *pg = brk_find_page(tail_phys);
    assert_not_null(pg);
    assert_eq(1, pg->cow_refs);
    assert_eq(1, pg->in_use);
}

static void test_brk_oom_on_second_page_rolls_back(void)
{
    TEST_SUITE("mm_set_brk — OOM on second new page → no commit");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Inject OOM at the second alloc_4k_page (we want the FIRST
     * page to be staged successfully and the second to fail —
     * this proves rollback frees the first page too). */
    brk_state.inject_alloc_fail_at = 2;

    int saved_maps = brk_state.total_maps;
    (void)saved_maps;
    int saved_allocs = brk_state.total_allocs;
    int saved_frees = brk_state.total_frees;

    uint64_t new_brk = fixture_mm.start_brk + 3 * PAGE_4K_SIZE;
    uint64_t result = 0xDEADBEEF;
    int rc = mm_set_brk(&fixture_mm, new_brk, &result);

    /* Must fail with -ENOMEM, result unchanged. */
    assert_eq(-ENOMEM, rc);
    assert_eq((uint64_t)0xDEADBEEF, result);

    /* End break / VMA end / start_brk all unchanged. */
    assert_eq(fixture_mm.start_brk, fixture_mm.end_brk);
    assert_eq(heap_vma->vm_end, fixture_mm.end_brk);

    /* PTE state: no new page was committed.  The first alloc
     * succeeded (counter advanced), then the second failed, and
     * the rollback path unmapped it.  Net allocs == 1, net frees
     * == 1 (the rolled-back first page). */
    assert_eq(saved_allocs + 1, brk_state.total_allocs);
    assert_eq(saved_frees  + 1, brk_state.total_frees);
    /* No PTE entries in the [start_brk, new_brk) range. */
    assert_eq(0, count_mapped_pages(fixture_mm.start_brk, 4));
}

/* Log-array allocation failure: mm_set_brk must return -ENOMEM with
 * break, heap VMA end, PTEs and *result untouched when its own
 * bookkeeping kmalloc fails (the log alloc precedes any leaf change). */
static void test_brk_log_alloc_fail_returns_enomem(void)
{
    TEST_SUITE("mm_set_brk — log-array alloc failure → -ENOMEM, no commit");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Fail the very next kmalloc (the grow log). */
    mock_fail_next("kmalloc", 1);

    uint64_t result = 0xDEADBEEF;
    uint64_t new_brk = fixture_mm.start_brk + 2 * PAGE_4K_SIZE;
    int rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(-ENOMEM, rc);
    assert_eq((uint64_t)0xDEADBEEF, result);
    assert_eq(fixture_mm.start_brk, fixture_mm.end_brk);
    assert_eq(heap_vma->vm_end, fixture_mm.end_brk);
    assert_eq(0, brk_state.total_maps);
    assert_eq(0, brk_state.total_allocs);
}

/* Partial grow failure with a pre-existing valid leaf: the second
 * grow call installs one new leaf (map #2), then its SECOND new-leaf
 * map attempt fails (map #3).  Only THIS call's installed leaf may be
 * withdrawn through the two-round rollback; the old leaf's PA, flags
 * and content must survive byte-for-byte. */
static void test_brk_partial_new_leaf_fail_preserves_old_leaf(void)
{
    TEST_SUITE("mm_set_brk — map fail after one new leaf: only this call's leaf withdrawn");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* First grow: one valid old leaf. */
    uint64_t result;
    assert_eq(0, mm_set_brk(&fixture_mm, fixture_mm.start_brk + PAGE_4K_SIZE,
                            &result));
    brk_pte_record_t *old_m = brk_find_mapping(fixture_mm.start_brk);
    assert_not_null(old_m);
    uint64_t old_phys = old_m->phys;
    uint64_t old_pte = old_m->pte;      /* full word: phys | flag bits */
    /* Dirty the old leaf so content can be checked after the rollback. */
    brk_page_record_t *old_rec = brk_find_page(old_phys);
    assert_not_null(old_rec);
    memset(old_rec->backing, 0x5A, 4096);

    /* Second grow of two pages: the first new map (#2) succeeds and
     * installs a leaf, the second new map (#3) fails — the two-round
     * rollback runs with a NON-empty log.  (Maps so far: 1 from the
     * first grow → inject at map #3.) */
    brk_state.inject_map_fail_at = 3;
    int allocs_before = brk_state.total_allocs;
    int frees_before  = brk_state.total_frees;
    int maps_before   = brk_state.total_maps;

    uint64_t new_brk = fixture_mm.start_brk + 3 * PAGE_4K_SIZE;
    result = 0xDEADBEEF;
    int rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(-ENOMEM, rc);
    assert_eq((uint64_t)0xDEADBEEF, result);
    assert_eq(fixture_mm.start_brk + PAGE_4K_SIZE, fixture_mm.end_brk);
    assert_eq(heap_vma->vm_end, fixture_mm.end_brk);

    /* Exactly one new leaf was installed and withdrawn: net maps +1,
     * net allocs +2 (leaf 1's PA, leaf 2's PA), net frees +2 (leaf 2's
     * un-installed PA returned on the map failure, leaf 1's withdrawn
     * PA released after the local sync).  These deltas are what make
     * the non-empty-log rollback observable — an empty-log path would
     * show +1/+1. */
    assert_eq(maps_before + 1,    brk_state.total_maps);
    assert_eq(allocs_before + 2,  brk_state.total_allocs);
    assert_eq(frees_before + 2,   brk_state.total_frees);

    /* The old leaf is still mapped, same PA, same flags. */
    brk_pte_record_t *old_after = brk_find_mapping(fixture_mm.start_brk);
    assert_not_null(old_after);
    assert_eq(old_phys, x86_pte_4k_pa(old_after->pte));
    assert_eq(old_pte, old_after->pte);

    /* THIS call's installed leaf was withdrawn; the next page of the
     * heap was NOT committed. */
    assert_null(brk_find_mapping(fixture_mm.start_brk + PAGE_4K_SIZE));

    /* Old leaf content unchanged. */
    brk_page_record_t *rec_after = brk_find_page(old_phys);
    assert_not_null(rec_after);
    unsigned char *p = (unsigned char *)rec_after->backing;
    for (int j = 0; j < 64; j++)
        assert_eq(0x5A, (int)p[j]);
}

static void test_brk_shrink_across_page_releases_leaves(void)
{
    TEST_SUITE("mm_set_brk — shrink across a page releases leaves + flushes TLB");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* First grow by 4 pages. */
    uint64_t old_brk = fixture_mm.start_brk + 4 * PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, old_brk, &result);
    assert_eq(0, rc);
    assert_eq(4, count_mapped_pages(fixture_mm.start_brk, 8));

    /* Now shrink by 2 pages (release the last 2 mapped leaves). */
    int tlb_before = (int)brk_arch_flushes;
    uint64_t new_brk = old_brk - 2 * PAGE_4K_SIZE;
    rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);
    assert_eq(new_brk, result);
    assert_eq(new_brk, fixture_mm.end_brk);
    assert_eq(new_brk, heap_vma->vm_end);

    /* 2 pages remain mapped; the last 2 are unmapped. */
    assert_eq(2, count_mapped_pages(fixture_mm.start_brk, 8));
    /* 2 unmaps + 2 frees happened. */
    assert_eq(2, brk_state.total_unmaps);
    assert_eq(2, brk_state.total_frees);
    /* TLB flushed at least once after the shrink. */
    assert_true(brk_arch_flushes > (unsigned long)tlb_before);
}

static void test_brk_shrink_partial_tail_zeros(void)
{
    TEST_SUITE("mm_set_brk — partial-tail shrink zeroes retained bytes");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Grow by 2 pages and write into the second page so we can
     * observe the partial-tail zeroing. */
    uint64_t old_brk = fixture_mm.start_brk + 2 * PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, old_brk, &result);
    assert_eq(0, rc);

    /* Fill the second page with a recognizable pattern. */
    brk_pte_record_t *m = brk_find_mapping(fixture_mm.start_brk + PAGE_4K_SIZE);
    assert_not_null(m);
    brk_page_record_t *rec = brk_find_page(m->phys);
    assert_not_null(rec);
    memset(rec->backing, 'X', 4096);

    /* Shrink by 0x100 bytes within the second page. */
    uint64_t new_brk = old_brk - 0x100;
    rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);
    assert_eq(new_brk, result);

    /* The retained page is still mapped (no shrink across pages). */
    brk_pte_record_t *m2 = brk_find_mapping(fixture_mm.start_brk + PAGE_4K_SIZE);
    assert_not_null(m2);

    /* Bytes [new_brk - start_brk, PAGE_4K_SIZE) within the page
     * must be zero. */
    size_t retain_off = (size_t)(new_brk - (fixture_mm.start_brk + PAGE_4K_SIZE));
    assert_eq(PAGE_4K_SIZE - 0x100, retain_off);
    unsigned char *p = (unsigned char *)rec->backing;
    for (size_t i = retain_off; i < 4096; i++) {
        assert_eq(0, (int)p[i]);
    }
    /* Bytes [0, retain_off) must still be 'X' (untouched). */
    for (size_t i = 0; i < retain_off; i++) {
        assert_eq('X', (int)p[i]);
    }
}

static void test_brk_shrink_partial_tail_privatizes_cow(void)
{
    TEST_SUITE("mm_set_brk — partial-tail shrink privatizes COW tail");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Grow by 1 page, then mark that page as COW with refs > 1
     * so the shrink's retained-tail privatization kicks in. */
    uint64_t old_brk = fixture_mm.start_brk + PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, old_brk, &result);
    assert_eq(0, rc);

    brk_pte_record_t *m = brk_find_mapping(fixture_mm.start_brk);
    assert_not_null(m);
    /* Set PAGE_COW in the PTE and bump the per-phys COW refs to 2. */
    m->pte = (m->pte & ~PAGE_WRITE) | PAGE_COW;
    m->flags = (m->flags & ~PAGE_WRITE) | PAGE_COW;
    brk_page_record_t *rec = brk_find_page(m->phys);
    assert_not_null(rec);
    rec->cow_refs = 2;     /* simulate a sharer */

    int allocs_before = brk_state.total_allocs;
    int frees_before  = brk_state.total_frees;
    int cow_puts_before = brk_state.total_cow_puts;

    /* Shrink by 0x100 — within the page.  Must privatize. */
    uint64_t new_brk = old_brk - 0x100;
    rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);

    /* The PTE now points to a NEW phys (privatization).  The PTE
     * holds the canonical phys (low bits masked off); the standalone
     * .phys field on the test record is not updated by mm_set_brk's
     * in-place PTE write (production doesn't know about it). */
    brk_pte_record_t *m2 = brk_find_mapping(fixture_mm.start_brk);
    assert_not_null(m2);
    uint64_t new_phys_from_pte = m2->pte & PAGE_4K_MASK;
    assert_true(new_phys_from_pte != m->phys);    /* phys changed */

    /* The OLD phys is still allocated — page_cow_put dropped
     * its cow_refs from 2 → 1 (still shared with a sibling
     * process), so free_4k_page was NOT called for the old
     * phys.  The brief path: privatize → alloc new → copy →
     * replace PTE → page_cow_put(old).  After put, refs=1, the
     * phys stays allocated (the last sharer will free it). */
    assert_eq(1, rec->in_use);   /* still allocated */
    assert_eq(1, rec->cow_refs); /* decremented to 1 */

    /* Exactly one new alloc (the private copy). */
    assert_eq(allocs_before + 1, brk_state.total_allocs);
    assert_eq(frees_before,      brk_state.total_frees);
    assert_eq(cow_puts_before,   brk_state.total_cow_puts);  /* put didn't reach 0 */

    /* The PTE no longer has PAGE_COW set (private leaf). */
    assert_eq(0, (int)(m2->pte & PAGE_COW_BIT));

    /* The OLD phys is still allocated (cow_refs=2 → 1, but still
     * shared with a sibling — never freed in this shrink). */
    assert_eq(1, rec->in_use);
    assert_eq(1, rec->cow_refs);
}

static void test_brk_shrink_shared_tail_oom_preserves_state(void)
{
    TEST_SUITE("mm_set_brk — shared tail OOM preserves state and subsequent page");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t base = fixture_mm.start_brk;
    uint64_t old_brk = base + 2 * PAGE_4K_SIZE;
    uint64_t result = 0;
    assert_eq(0, mm_set_brk(&fixture_mm, old_brk, &result));

    brk_pte_record_t *m0 = brk_find_mapping(base);
    brk_pte_record_t *m1 = brk_find_mapping(base + PAGE_4K_SIZE);
    assert_not_null(m0);
    assert_not_null(m1);

    uint64_t tail_phys = m0->phys;
    uint64_t page1_phys = m1->phys;
    uint64_t page1_pte = m1->pte;
    brk_page_record_t *rec0 = brk_find_page(tail_phys);
    brk_page_record_t *rec1 = brk_find_page(page1_phys);
    assert_not_null(rec0);
    assert_not_null(rec1);

    memset(rec0->backing, 0xA5, PAGE_4K_SIZE);
    memset(rec1->backing, 0x5A, PAGE_4K_SIZE);

    m0->pte = (m0->pte & ~PAGE_WRITE) | PAGE_COW;
    m0->flags = (m0->flags & ~PAGE_WRITE) | PAGE_COW;
    uint64_t tail_pte = m0->pte;
    rec0->cow_refs = 2;
    uint16_t page1_refs = rec1->cow_refs;

    int frees_before = brk_state.total_frees;
    brk_state.inject_alloc_fail_at = brk_state.total_allocs + 1;

    result = 0xDEADBEEFUL;
    assert_eq(-ENOMEM, mm_set_brk(&fixture_mm, base + 0x800, &result));
    assert_eq((uint64_t)0xDEADBEEFUL, result);
    assert_eq(old_brk, fixture_mm.end_brk);
    assert_eq(old_brk, heap_vma->vm_end);

    brk_pte_record_t *m0_after = brk_find_mapping(base);
    brk_pte_record_t *m1_after = brk_find_mapping(base + PAGE_4K_SIZE);
    assert_not_null(m0_after);
    assert_not_null(m1_after);
    assert_eq(tail_pte, m0_after->pte);
    assert_eq(tail_phys, x86_pte_4k_pa(m0_after->pte));
    assert_eq(2, (int)rec0->cow_refs);
    assert_eq(page1_pte, m1_after->pte);
    assert_eq(page1_phys, x86_pte_4k_pa(m1_after->pte));
    assert_eq((int)page1_refs, (int)rec1->cow_refs);
    assert_eq(frees_before, brk_state.total_frees);

    unsigned char *b0 = (unsigned char *)rec0->backing;
    unsigned char *b1 = (unsigned char *)rec1->backing;
    for (size_t i = 0; i < PAGE_4K_SIZE; i++) {
        if (b0[i] != 0xA5 || b1[i] != 0x5A) {
            assert_true(0);
            break;
        }
    }
}

static void test_brk_shrink_release_cow_last_ref_frees(void)
{
    TEST_SUITE("mm_set_brk — shrink releasing a COW leaf drops COW ref");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Grow by 2 pages; mark both as COW with refs=2. */
    uint64_t old_brk = fixture_mm.start_brk + 2 * PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, old_brk, &result);
    assert_eq(0, rc);

    brk_pte_record_t *m1 = brk_find_mapping(fixture_mm.start_brk);
    brk_pte_record_t *m2 = brk_find_mapping(fixture_mm.start_brk + PAGE_4K_SIZE);
    assert_not_null(m1);
    assert_not_null(m2);
    m1->pte = (m1->pte & ~PAGE_WRITE) | PAGE_COW;
    m1->flags = (m1->flags & ~PAGE_WRITE) | PAGE_COW;
    m2->pte = (m2->pte & ~PAGE_WRITE) | PAGE_COW;
    m2->flags = (m2->flags & ~PAGE_WRITE) | PAGE_COW;
    brk_page_record_t *r1 = brk_find_page(m1->phys);
    brk_page_record_t *r2 = brk_find_page(m2->phys);
    assert_not_null(r1);
    assert_not_null(r2);
    r1->cow_refs = 2;
    r2->cow_refs = 2;

    /* Shrink by 2 pages → both leaves unmapped.  vmm_unmap_4k_page
     * drops the COW ref to 1 each, so neither phys is freed yet
     * (still shared with a sibling). */
    uint64_t new_brk = fixture_mm.start_brk;
    rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);

    assert_eq(1, r1->cow_refs);
    assert_eq(1, r2->cow_refs);
    assert_eq(1, r1->in_use);
    assert_eq(1, r2->in_use);
    assert_eq(2, brk_state.total_unmaps);
    assert_eq(0, brk_state.total_frees);   /* neither freed (refs=1) */
}

static void test_brk_regrowth_returns_zeroed_pages(void)
{
    TEST_SUITE("mm_set_brk — regrowth after shrink returns zeroed pages");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Grow by 2 pages, dirty the second page, shrink by 2, then
     * regrow by 2 and verify the second page is zeroed (no leak
     * of stale data). */
    uint64_t grown = fixture_mm.start_brk + 2 * PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, grown, &result);
    assert_eq(0, rc);

    /* Fill the second page with non-zero data. */
    brk_pte_record_t *m = brk_find_mapping(fixture_mm.start_brk + PAGE_4K_SIZE);
    assert_not_null(m);
    brk_page_record_t *rec = brk_find_page(m->phys);
    memset(rec->backing, 'A', 4096);

    /* Shrink back to start_brk. */
    rc = mm_set_brk(&fixture_mm, fixture_mm.start_brk, &result);
    assert_eq(0, rc);
    assert_eq(0, count_mapped_pages(fixture_mm.start_brk, 4));

    /* Regrow by 2 pages. */
    rc = mm_set_brk(&fixture_mm, grown, &result);
    assert_eq(0, rc);
    assert_eq(2, count_mapped_pages(fixture_mm.start_brk, 4));

    /* Both pages are zeroed — no leak of 'A' across shrink/regrow. */
    brk_pte_record_t *m1 = brk_find_mapping(fixture_mm.start_brk);
    brk_pte_record_t *m2 = brk_find_mapping(fixture_mm.start_brk + PAGE_4K_SIZE);
    assert_not_null(m1);
    assert_not_null(m2);
    brk_page_record_t *rec1 = brk_find_page(m1->phys);
    brk_page_record_t *rec2 = brk_find_page(m2->phys);
    assert_not_null(rec1);
    assert_not_null(rec2);
    unsigned char *p1 = (unsigned char *)rec1->backing;
    unsigned char *p2 = (unsigned char *)rec2->backing;
    for (int j = 0; j < 64; j++) {
        assert_eq(0, (int)p1[j]);
        assert_eq(0, (int)p2[j]);
    }
}

static void test_brk_grow_then_shrink_preserves_cow_refs(void)
{
    TEST_SUITE("mm_set_brk — grow then shrink: COW refs on surviving leaves untouched");

    setup_mm(USER_CODE_ADDR + 0x1000);

    /* Grow by 2 pages; only mark the FIRST as COW. */
    uint64_t grown = fixture_mm.start_brk + 2 * PAGE_4K_SIZE;
    uint64_t result;
    int rc = mm_set_brk(&fixture_mm, grown, &result);
    assert_eq(0, rc);

    brk_pte_record_t *m1 = brk_find_mapping(fixture_mm.start_brk);
    m1->pte = (m1->pte & ~PAGE_WRITE) | PAGE_COW;
    m1->flags = (m1->flags & ~PAGE_WRITE) | PAGE_COW;
    brk_page_record_t *r1 = brk_find_page(m1->phys);
    r1->cow_refs = 2;

    /* Shrink by exactly 1 page — the second (non-COW) page is
     * unmapped.  The first (COW) leaf must be unchanged. */
    uint64_t new_brk = fixture_mm.start_brk + PAGE_4K_SIZE;
    rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);

    brk_pte_record_t *m1_after = brk_find_mapping(fixture_mm.start_brk);
    assert_not_null(m1_after);
    assert_eq(m1->phys, m1_after->phys);    /* unchanged phys */
    assert_eq(2, r1->cow_refs);             /* unchanged COW refs */
}

static void test_brk_result_set_on_success(void)
{
    TEST_SUITE("mm_set_brk — result reflects new end_brk on success");

    setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t new_brk = fixture_mm.start_brk + 0x500;  /* unaligned */
    uint64_t result = 0xDEADBEEF;
    int rc = mm_set_brk(&fixture_mm, new_brk, &result);
    assert_eq(0, rc);
    assert_eq(new_brk, result);
    assert_eq(new_brk, fixture_mm.end_brk);
    /* heap_vma->vm_end tracks end_brk per the brief. */
    assert_eq(new_brk, heap_vma->vm_end);
}

/* ── Test list ─────────────────────────────────────────────── */

/* ==================== SYS_BRK DISPATCH ==================== */

/* The production dispatcher under test (kernel/syscall/sys_mm.c). */
int64_t sys_mm_dispatch(syscall_ctx_t *ctx);

/* ── Sibling cases of the same dispatcher ────────────────────
 * Only the SYS_brk case is under test here: the VMA cases belong to the
 * x86 VMA owner (covered by the mmap/mprotect systest cases) and the
 * futex case belongs to the sync layer.  They are stubbed so that the
 * production dispatcher TU links. */
int64_t do_mmap(uint64_t addr, uint64_t length, uint64_t prot,
                uint64_t flags, uint64_t fd, uint64_t offset)
{
    (void)addr; (void)length; (void)prot; (void)flags; (void)fd;
    (void)offset;
    return -ENOSYS;
}

int64_t do_mprotect(uint64_t addr, uint64_t length, uint64_t prot)
{
    (void)addr; (void)length; (void)prot;
    return -ENOSYS;
}

int64_t do_munmap(uint64_t addr, uint64_t length)
{
    (void)addr; (void)length;
    return -ENOSYS;
}

int64_t do_msync(uint64_t addr, uint64_t length, uint64_t flags)
{
    (void)addr; (void)length; (void)flags;
    return -ENOSYS;
}

int do_futex_wait(int *uaddr, int val)
{
    (void)uaddr; (void)val;
    return -ENOSYS;
}

int do_futex_wait_timeout(int *uaddr, int val, uint64_t timeout_ns)
{
    (void)uaddr; (void)val; (void)timeout_ns;
    return -ENOSYS;
}

int do_futex_wake(int *uaddr, int val)
{
    (void)uaddr; (void)val;
    return -ENOSYS;
}

static void dispatch_setup_mm(uint64_t elf_end)
{
    brk_stubs_reset();
    mock_reset_all();
    memset(&fixture_mm, 0, sizeof(fixture_mm));
    list_init(&fixture_mm.vma_list);
    /* Identity pgdir: any non-NULL pointer (the host walker uses
     * identity Phy_To_Virt). */
    fixture_mm.pgdir = (uint64_t *)0x100000ULL;
    fixture_mm.mmap_base = 0x40000000UL;
    int rc = mm_init_user_heap(&fixture_mm, elf_end);
    assert_eq(0, rc);
    /* The production dispatcher reaches the current task through
     * brk_stub_current(); point it at this fixture. */
    brk_stub_set_mm(&fixture_mm);
}

static int64_t call_brk(uint64_t requested)
{
    syscall_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.nr = SYS_brk;
    ctx.args[0] = requested;
    return sys_mm_dispatch(&ctx);
}

static void test_sys_brk_query_publishes_current_break(void)
{
    TEST_SUITE("SYS_brk — query publishes mm_set_brk's result, not the request");

    dispatch_setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t brk_now = fixture_mm.end_brk;
    int64_t rc = call_brk(0);
    /* mm_set_brk() wrote the current break through *result and the
     * dispatcher must publish THAT value.  Echoing the request (0) would
     * turn the query into a no-op. */
    assert_true(brk_now != 0);
    assert_eq((int64_t)brk_now, rc);
}

static void test_sys_brk_grow_publishes_new_break(void)
{
    TEST_SUITE("SYS_brk — grow publishes the committed break");

    dispatch_setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t wanted = fixture_mm.end_brk + 0x500;
    int64_t rc = call_brk(wanted);
    /* mm_set_brk() returns 0 on success but writes the NEW break through
     * *result; the dispatcher publishes *result, so the syscall answers
     * with the new break (classic brk() semantics) rather than with
     * mm_set_brk()'s return code. */
    assert_eq((int64_t)wanted, rc);
    /* mm->end_brk is owned by mm_set_brk(); the dispatcher must reach it
     * through that call, so the break really moved. */
    assert_eq(wanted, fixture_mm.end_brk);
}

static void test_sys_brk_below_start_brk_is_rejected(void)
{
    TEST_SUITE("SYS_brk — request below start_brk is rejected, break untouched");

    dispatch_setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t before = fixture_mm.end_brk;
    int64_t rc = call_brk(fixture_mm.start_brk - 1);
    assert_eq((int64_t)-EINVAL, rc);
    assert_eq(before, fixture_mm.end_brk);
}

static void test_sys_brk_above_heap_limit_is_rejected(void)
{
    TEST_SUITE("SYS_brk — request above the heap limit is rejected, break untouched");

    dispatch_setup_mm(USER_CODE_ADDR + 0x1000);

    uint64_t before = fixture_mm.end_brk;
    int64_t rc = call_brk(HEAP_LIMIT + 1);
    assert_eq((int64_t)-ENOMEM, rc);
    assert_eq(before, fixture_mm.end_brk);
}

static void test_sys_brk_without_address_space_is_rejected(void)
{
    TEST_SUITE("SYS_brk — a task without an address space is rejected");

    dispatch_setup_mm(USER_CODE_ADDR + 0x1000);
    brk_stub_set_mm(NULL);

    int64_t rc = call_brk(0);
    assert_eq((int64_t)-ENOMEM, rc);
}

/* ── Test list ─────────────────────────────────────────────── */

HOST_CASE(HOSTTEST_SUITE_ID, test_brk_query_returns_current, mock_reset_all, test_brk_query_returns_current, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_query_with_null_result_pointer, mock_reset_all, test_brk_query_with_null_result_pointer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_lower_bound_returns_einval, mock_reset_all, test_brk_lower_bound_returns_einval, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_upper_bound_returns_enomem, mock_reset_all, test_brk_upper_bound_returns_enomem, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_same_page_growth_no_new_pte, mock_reset_all, test_brk_same_page_growth_no_new_pte, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_multipage_growth_each_page_zeroed, mock_reset_all, test_brk_multipage_growth_each_page_zeroed, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_grow_rejects_foreign_page, mock_reset_all, test_brk_grow_rejects_foreign_page, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_grow_rejects_foreign_stash, mock_reset_all, test_grow_rejects_foreign_stash, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_multipage_growth_flushes_tlb, mock_reset_all, test_brk_multipage_growth_flushes_tlb, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_release_after_flush, mock_reset_all, test_brk_shrink_release_after_flush, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_tail_ref_until_sync, mock_reset_all, test_brk_shrink_tail_ref_until_sync, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_oom_on_second_page_rolls_back, mock_reset_all, test_brk_oom_on_second_page_rolls_back, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_log_alloc_fail_returns_enomem, mock_reset_all, test_brk_log_alloc_fail_returns_enomem, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_partial_new_leaf_fail_preserves_old_leaf, mock_reset_all, test_brk_partial_new_leaf_fail_preserves_old_leaf, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_across_page_releases_leaves, mock_reset_all, test_brk_shrink_across_page_releases_leaves, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_partial_tail_zeros, mock_reset_all, test_brk_shrink_partial_tail_zeros, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_partial_tail_privatizes_cow, mock_reset_all, test_brk_shrink_partial_tail_privatizes_cow, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_shared_tail_oom_preserves_state, mock_reset_all, test_brk_shrink_shared_tail_oom_preserves_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_shrink_release_cow_last_ref_frees, mock_reset_all, test_brk_shrink_release_cow_last_ref_frees, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_regrowth_returns_zeroed_pages, mock_reset_all, test_brk_regrowth_returns_zeroed_pages, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_grow_then_shrink_preserves_cow_refs, mock_reset_all, test_brk_grow_then_shrink_preserves_cow_refs, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_brk_result_set_on_success, mock_reset_all, test_brk_result_set_on_success, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sys_brk_query_publishes_current_break, mock_reset_all, test_sys_brk_query_publishes_current_break, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sys_brk_grow_publishes_new_break, mock_reset_all, test_sys_brk_grow_publishes_new_break, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sys_brk_below_start_brk_is_rejected, mock_reset_all, test_sys_brk_below_start_brk_is_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sys_brk_above_heap_limit_is_rejected, mock_reset_all, test_sys_brk_above_heap_limit_is_rejected, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, test_sys_brk_without_address_space_is_rejected, mock_reset_all, test_sys_brk_without_address_space_is_rejected, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
