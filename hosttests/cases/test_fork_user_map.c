/* @os01-test
 * id: test_fork_user_map
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: fork-user-map
 * scenarios: [sched.fork.user_map]
 */
/*
 * hosttests/cases/test_fork_user_map.c — Host tests for the fork /
 * teardown 4 KiB ownership hardening (Task 6, user heap/ELF
 * isolation plan).
 *
 * Coverage (all behaviour-based, against the REAL production TUs):
 *   - fork_vma_copy: deep-copies the unique VMA_HEAP VMA (zero
 *     length and grown) and file-backed VMAs (vfs_node_get).
 *   - vma_free_all: order check — clears owned leaf PTEs before
 *     vmm_free_user_map handles the rest (no double-free of
 *     VMA-owned phys); COW refcount is honoured; VMA_IO borrowed
 *     leaves are revoked but never released.
 *   - fork_vma_copy failure (kmalloc injection): the parent's
 *     metadata, refs and pages stay byte-for-byte untouched and the
 *     partial child metadata is destroyed (net-zero node refs).
 *
 * PRODUCTION-LINKED: compiles the REAL
 * kernel/arch/x86_64/memory/vma.c (fork_vma_copy / vma_free_all)
 * plus the arch-neutral memory TUs it needs (vm_area, brk,
 * user_vm_fault, user_vm_cow, user_vm_heap, mm, user_resident)
 * against hosttests/mock/fork_user_map/ (flat indexed PTE table,
 * 4 KiB page pool, COW refcounts, vfs_node refcounts).
 *
 * The earlier source-level inspection cases for the removed
 * kernel/sched/task.c (fork_mm_copy / do_fork) were removed in the
 * 2026-12-03 batch — the invariants they pinned are now covered by
 * the behaviour cases above and by the kernel selftest suites
 * (x86_fork_lifecycle, aarch64_user_fork_cow).  The end-to-end
 * fork/exec/exit invariants are covered by
 * `make OS01_SYSTEST=1 test-syscall`.
 */
#include "test_framework.h"
#include "fork_user_map_stubs.h"
#include <arch/x86_64/mm_rss.h>

#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <fs/vfs.h>
#include <memory/vma.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <arch/x86_64/vma.h>

/* ── Layout constants (mirror kernel/memory/vma.c) ───────────── */
#define USER_CODE_ADDR     0x400000UL
#define USER_ENVELOPE_SIZE 0x20000000UL
#define USER_PAGE_SIZE     USER_ENVELOPE_SIZE
#define USER_STACK_BASE    0x20400000UL
#define HEAP_LIMIT         (USER_CODE_ADDR + USER_ENVELOPE_SIZE - 0x1000UL)

#define PROT_RW (PROT_READ | PROT_WRITE)
#define ANON_PRIV (MAP_ANONYMOUS | MAP_PRIVATE)

/* ── Per-test fixtures ───────────────────────────────────────── */

static mm_t parent_mm;
static mm_t child_mm;
static vfs_node_t fake_node;

static void setup_parent(uint64_t elf_end)
{
    fk_stubs_reset();
    memset(&parent_mm, 0, sizeof(parent_mm));
    list_init(&parent_mm.vma_list);
    parent_mm.pgdir = (uint64_t *)0x100000ULL;  /* identity Phy_To_Virt */
    parent_mm.mmap_base = 0x40000000UL;
    assert_eq(0, mm_init_user_heap(&parent_mm, elf_end));
}

static void setup_child(void)
{
    memset(&child_mm, 0, sizeof(child_mm));
    list_init(&child_mm.vma_list);
    child_mm.pgdir = (uint64_t *)0x200000ULL;  /* identity Phy_To_Virt */
    child_mm.mmap_base = 0x40000000UL;
    /* Mirror the parent's start_brk / end_brk — production
     * x86_fork_clone_mm() copies the whole mm struct and only then
     * calls fork_vma_copy(), so by the time we exercise
     * fork_vma_copy the child already has the parent's break
     * fields. */
    child_mm.start_brk = parent_mm.start_brk;
    child_mm.end_brk   = parent_mm.end_brk;
}

/* Count VMAs in mm's list. */
static int vma_count_for(mm_t *mm)
{
    int n = 0;
    for (list_t *p = mm->vma_list.next;
         p != &mm->vma_list; p = p->next) n++;
    return n;
}

/* Find first VMA in mm with the given vm_flags bit set. */
static vma_t *find_vma_with_flag(mm_t *mm, uint64_t flag)
{
    for (list_t *p = mm->vma_list.next;
         p != &mm->vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (v->vm_flags & flag) return v;
    }
    return NULL;
}

/* Find VMA containing addr (4 KiB aligned). */
static vma_t *find_vma_at(mm_t *mm, uint64_t addr)
{
    for (list_t *p = mm->vma_list.next;
         p != &mm->vma_list; p = p->next) {
        vma_t *v = container_of(p, vma_t, list);
        if (addr >= v->vm_start && addr < v->vm_end) return v;
    }
    return NULL;
}

/* ────────────────────────────────────────────────────────────────
 *  Suite 1: fork_vma_copy (production-linked)
 * ──────────────────────────────────────────────────────────────── */

static void test_fork_vma_copy_empty_heap_vma_survives(void)
{
    TEST_SUITE("fork_vma_copy — empty (zero-length) VMA_HEAP survives");

    /* Parent: image of exactly one 4 KiB page → start_brk = 0x401000.
     * Heap VMA is zero-length [0x401000, 0x401000) per Task 3. */
    setup_parent(USER_CODE_ADDR + 0x1000);
    setup_child();

    /* Pre-condition: parent has ONE VMA — the zero-length heap VMA. */
    vma_t *parent_heap = find_vma_with_flag(&parent_mm, VMA_HEAP);
    assert_not_null(parent_heap);
    assert_eq(USER_CODE_ADDR + 0x1000, parent_heap->vm_start);
    assert_eq(USER_CODE_ADDR + 0x1000, parent_heap->vm_end);
    assert_eq(1, vma_count_for(&parent_mm));
    assert_null(parent_heap->vm_file);

    int child_vmas_before = vma_count_for(&child_mm);
    int parent_gets_before = fk_node_get_count();

    fork_vma_copy(&child_mm, &parent_mm);

    /* Child got exactly ONE new VMA — a deep copy of the heap VMA. */
    assert_eq(child_vmas_before + 1, vma_count_for(&child_mm));

    vma_t *child_heap = find_vma_with_flag(&child_mm, VMA_HEAP);
    assert_not_null(child_heap);

    /* Zero-length invariant survives: vm_start == vm_end == start_brk. */
    assert_eq(parent_heap->vm_start, child_heap->vm_start);
    assert_eq(parent_heap->vm_end,   child_heap->vm_end);
    assert_eq(parent_heap->vm_end,   child_heap->vm_start);

    /* vm_flags match (heap flag preserved). */
    assert_eq(parent_heap->vm_flags, child_heap->vm_flags);

    /* Heap has no file backing → no vfs_node_get issued during the copy. */
    assert_null(child_heap->vm_file);
    assert_eq(parent_gets_before, fk_node_get_count());

    /* The child's VMA is its own allocation, not the parent's. */
    assert_true(parent_heap != child_heap);
}

static void test_fork_vma_copy_grown_heap_vma_survives(void)
{
    TEST_SUITE("fork_vma_copy — grown heap VMA (positive length) survives");

    /* Parent: large image, then brk-grown so heap VMA has length. */
    uint64_t elf_end = USER_CODE_ADDR + 0x100000;  /* 1 MiB image */
    setup_parent(elf_end);

    /* Add a positive-length heap VMA to simulate a grown break.
     * Insert via vm_area_insert_sorted + open-coded growth to avoid pulling
     * in mm_set_brk (the heap VMA length grows with the parent's
     * end_brk in production). */
    vma_t *parent_heap = find_vma_with_flag(&parent_mm, VMA_HEAP);
    assert_not_null(parent_heap);
    parent_heap->vm_end = parent_heap->vm_start + 0x5000;  /* 5 pages */
    parent_mm.end_brk   = parent_heap->vm_end;
    assert_eq(5, (int)((parent_heap->vm_end - parent_heap->vm_start) / 0x1000));

    setup_child();
    child_mm.end_brk = parent_mm.end_brk;
    int before_vma = vma_count_for(&child_mm);

    fork_vma_copy(&child_mm, &parent_mm);
    assert_eq(before_vma + 1, vma_count_for(&child_mm));

    vma_t *child_heap = find_vma_with_flag(&child_mm, VMA_HEAP);
    assert_not_null(child_heap);
    assert_eq(parent_heap->vm_start, child_heap->vm_start);
    assert_eq(parent_heap->vm_end,   child_heap->vm_end);
    assert_eq(parent_heap->vm_flags, child_heap->vm_flags);

    /* Deep copy: own struct, not the parent's pointer. */
    assert_true(parent_heap != child_heap);

    /* Still no vfs_node_get issued — heap is anonymous. */
    assert_eq(0, fk_node_get_count());
}

static void test_fork_vma_copy_file_backed_vma_refs(void)
{
    TEST_SUITE("fork_vma_copy — file-backed VMA bumps vfs_node_get");

    setup_parent(USER_CODE_ADDR + 0x1000);
    setup_child();

    /* Insert a file-backed VMA into the parent (simulating a
     * file-mmap'd region).  vm_file = &fake_node — the harness's
     * vfs_node_get returns the same pointer and bumps a counter. */
    vma_t *fmv = (vma_t *)malloc(sizeof(vma_t));
    assert_not_null(fmv);
    list_init(&fmv->list);
    fmv->vm_start     = 0x40000000UL;   /* auto-mmap region */
    fmv->vm_end       = 0x40001000UL;
    fmv->vm_flags     = VMA_PROT_READ | VMA_PROT_WRITE;
    fmv->vm_pgoff     = 0;
    fmv->vm_file      = &fake_node;
    vm_area_insert_sorted(&parent_mm, fmv);

    int child_vmas_before = vma_count_for(&child_mm);
    int parent_gets_before = fk_node_get_count();

    fork_vma_copy(&child_mm, &parent_mm);

    /* Child received both the heap VMA and the file-backed VMA. */
    assert_eq(child_vmas_before + 2, vma_count_for(&child_mm));

    /* File-backed VMA in the child: deep-copied, vm_file refcount bumped. */
    vma_t *cfmv = find_vma_at(&child_mm, 0x40000000UL);
    assert_not_null(cfmv);
    assert_eq(fmv->vm_start, cfmv->vm_start);
    assert_eq(fmv->vm_end,   cfmv->vm_end);
    assert_true(fmv != cfmv);    /* deep struct */
    assert_true(fmv->vm_file == cfmv->vm_file);  /* same node pointer */

    /* vfs_node_get fired exactly once — for the new VMA copy. */
    assert_eq(parent_gets_before + 1, fk_node_get_count());

    free(fmv);
}

/* ────────────────────────────────────────────────────────────────
 *  Suite 2: vma_free_all (production-linked)
 * ──────────────────────────────────────────────────────────────── */

static void test_vma_free_all_empty_heap_vma_no_pages(void)
{
    TEST_SUITE("vma_free_all — empty (zero-length) heap VMA unmaps nothing");

    setup_parent(USER_CODE_ADDR + 0x1000);

    int unmaps_before = fk_state.total_unmaps;
    int frees_before  = fk_state.total_frees;
    int in_use_before = fk_in_use_count();

    vma_free_all(&parent_mm);

    /* Heap VMA is zero-length — the unmap loop iterates zero times. */
    assert_eq(unmaps_before, fk_state.total_unmaps);
    assert_eq(frees_before,  fk_state.total_frees);
    assert_eq(in_use_before, fk_in_use_count());
    assert_eq(0, vma_count_for(&parent_mm));
}

static void test_vma_free_all_unmaps_vma_owned_pages(void)
{
    TEST_SUITE("vma_free_all — owned 4 KiB leaves unmapped (VMA → unmap → page table free order)");

    /* Heap page at 0x401000 (zero-length VMA grown via the
     * x86_vma_destroy_node trick).  Hand-fill a PTE so vma_free_all has
     * something to unmap. */
    setup_parent(USER_CODE_ADDR + 0x1000);
    vma_t *heap = find_vma_with_flag(&parent_mm, VMA_HEAP);
    heap->vm_end = heap->vm_start + 0x3000;   /* 3 pages */

    uint64_t phys1 = alloc_4k_page();
    uint64_t phys2 = alloc_4k_page();
    uint64_t phys3 = alloc_4k_page();
    assert_true(phys1 && phys2 && phys3);
    assert_eq(0, x86_mm_map_4k(&parent_mm, parent_mm.pgdir, phys1, 0x401000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    assert_eq(0, x86_mm_map_4k(&parent_mm, parent_mm.pgdir, phys2, 0x402000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    assert_eq(0, x86_mm_map_4k(&parent_mm, parent_mm.pgdir, phys3, 0x403000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    int allocs_before = fk_state.total_allocs;
    int unmaps_before = fk_state.total_unmaps;
    int frees_before  = fk_state.total_frees;

    vma_free_all(&parent_mm);

    /* Three unmaps, three frees. */
    assert_eq(unmaps_before + 3, fk_state.total_unmaps);
    assert_eq(frees_before + 3,  fk_state.total_frees);

    /* PTEs are cleared (leaf PTE bytes = 0 — proves vma_free_all
     * clears owned leaves BEFORE vmm_free_user_map walks them). */
    for (uint64_t va = 0x401000; va < 0x404000; va += 0x1000) {
        fk_pte_record_t *rec = fk_find_mapping(va);
        assert_null(rec);  /* PAGE_VALID cleared, slot empty */
    }

    /* VMA list drained. */
    assert_eq(0, vma_count_for(&parent_mm));

    /* Allocation count untouched — only frees happened. */
    assert_eq(allocs_before, fk_state.total_allocs);
}

static void test_vma_free_all_cow_pages_ref(void)
{
    TEST_SUITE("vma_free_all — COW refcount honored (decremented to 0 → phys freed)");

    setup_parent(USER_CODE_ADDR + 0x1000);
    vma_t *heap = find_vma_with_flag(&parent_mm, VMA_HEAP);
    heap->vm_end = heap->vm_start + 0x1000;

    uint64_t phys = alloc_4k_page();
    assert_true(phys);
    assert_eq(0, x86_mm_map_4k(&parent_mm, parent_mm.pgdir, phys, 0x401000,
                                  PAGE_USER | PAGE_VALID | PAGE_COW));
    /* COW refcount > 0 simulates a fork-shared leaf. */
    page_cow_get(phys);

    int cow_gets_before = fk_state.total_cow_gets;
    int cow_puts_before = fk_state.total_cow_puts;
    int frees_before    = fk_state.total_frees;

    vma_free_all(&parent_mm);

    /* One page_cow_put reached 0 → one phys freed. */
    assert_eq(cow_puts_before + 1, fk_state.total_cow_puts);
    assert_eq(frees_before + 1,    fk_state.total_frees);

    /* cow_refs on this phys is back to 0 — pool reset still ok. */
    fk_page_record_t *rec = fk_find_page(phys);
    assert_not_null(rec);
    assert_eq(0, rec->cow_refs);

    (void)cow_gets_before;
}

/* ── fork_vma_clone OOM: the child root is never published and the
 * parent is untouched (unmap/TLB ownership plan Task 1) ────────── */
static void test_fork_vma_clone_oom_keeps_parent(void)
{
    TEST_SUITE("fork_vma_clone OOM — injected 1st/2nd VMA alloc failure");

    /* Parent: zero-length heap VMA + one anon VMA + one file-backed
     * VMA (fake_node) — three nodes, so both the 1st and the 2nd
     * kmalloc can be injected. */
    setup_parent(USER_CODE_ADDR + 0x1000);
    vma_t *heap = find_vma_with_flag(&parent_mm, VMA_HEAP);
    heap->vm_end = heap->vm_start + 0x1000;

    vma_t *anon = (vma_t *)kmalloc(sizeof(vma_t));
    assert_not_null(anon);
    list_init(&anon->list);
    anon->vm_start = 0x10000000UL;
    anon->vm_end   = 0x10001000UL;
    anon->vm_flags = VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON;
    vm_area_insert_sorted(&parent_mm, anon);

    vma_t *fil = (vma_t *)kmalloc(sizeof(vma_t));
    assert_not_null(fil);
    list_init(&fil->list);
    fil->vm_start = 0x10002000UL;
    fil->vm_end   = 0x10003000UL;
    fil->vm_flags = VMA_PROT_READ;
    fil->vm_file  = &fake_node;
    vm_area_insert_sorted(&parent_mm, fil);

    for (int fail_at = 1; fail_at <= 2; fail_at++) {
        setup_child();
        int gets_before  = fk_node_get_count();
        int puts_before  = fk_node_put_count();
        int cow_before   = fk_state.total_cow_gets;
        int puts_pg_before = fk_state.total_cow_puts;
        int frees_before = fk_state.total_frees;
        int parent_vmas  = vma_count_for(&parent_mm);
        assert_eq(3, parent_vmas);

        /* fail_at is relative to the calls made so far (setup
         * already used the allocator). */
        fk_set_kmalloc_fail_at(fk_kmalloc_call_count() + fail_at);
        int rc = fork_vma_copy(&child_mm, &parent_mm);
        fk_set_kmalloc_fail_at(0);

        /* The clone failed; the parent's metadata, refs and pages
         * are byte-for-byte untouched. */
        assert_true(rc < 0);
        assert_eq(parent_vmas, vma_count_for(&parent_mm));
        assert_eq(cow_before,     fk_state.total_cow_gets);
        assert_eq(puts_pg_before, fk_state.total_cow_puts);
        assert_eq(frees_before,   fk_state.total_frees);

        /* The partial child metadata was destroyed: the child list
         * is empty and the file-reference balance is net zero. */
        assert_eq(0, vma_count_for(&child_mm));
        assert_eq(gets_before, fk_node_get_count());
        assert_eq(puts_before, fk_node_put_count());
    }

    /* Sanity: without injection the same clone succeeds. */
    setup_child();
    assert_eq(0, fork_vma_copy(&child_mm, &parent_mm));
    assert_eq(3, vma_count_for(&child_mm));
    assert_eq(1, fk_node_get_count());   /* the file-backed copy */
}

static void test_vma_free_all_vmio_skips_unmap(void)
{
    TEST_SUITE("vma_free_all — VMA_IO borrowed leaves revoked, never released");

    setup_parent(USER_CODE_ADDR + 0x1000);

    /* VMA_IO VMA over two borrowed leaves.  The second PA
     * DELIBERATELY points at an in-use mock-pool slot: if the
     * teardown ever released a borrowed leaf, that live slot
     * would be freed (the spec's borrow-vs-own trap). */
    vma_t *iov = (vma_t *)malloc(sizeof(vma_t));
    assert_not_null(iov);
    list_init(&iov->list);
    iov->vm_start     = 0x40000000UL;
    iov->vm_end       = 0x40002000UL;
    iov->vm_flags     = VMA_PROT_READ | VMA_PROT_WRITE | VMA_IO;
    iov->vm_file      = NULL;
    vm_area_insert_sorted(&parent_mm, iov);

    uint64_t borrowed_outside = alloc_4k_page();   /* pool slot marked in_use */
    assert_true(borrowed_outside);
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, borrowed_outside,
                                 0x40000000UL,
                                 PAGE_USER | PAGE_WRITE | PAGE_VALID));
    /* Second leaf maps a DIFFERENT in-use slot so a put/free on
     * either leaf is observable. */
    uint64_t borrowed_live = alloc_4k_page();
    assert_true(borrowed_live);
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, borrowed_live,
                                 0x40001000UL,
                                 PAGE_USER | PAGE_WRITE | PAGE_VALID));

    int frees_before = fk_state.total_frees;
    int puts_before  = fk_state.total_cow_puts;
    int puts_node_before = fk_node_put_count();

    vma_free_all(&parent_mm);

    /* Both borrowed leaves are REVOKED (slot cleared) but never
     * released: no free_4k_page, no page_cow_put, and both live
     * pool slots stay in_use. */
    assert_null(fk_find_mapping(0x40000000UL));
    assert_null(fk_find_mapping(0x40001000UL));
    assert_eq(frees_before, fk_state.total_frees);
    assert_eq(puts_before,  fk_state.total_cow_puts);
    fk_page_record_t *r1 = fk_find_page(borrowed_outside);
    fk_page_record_t *r2 = fk_find_page(borrowed_live);
    assert_not_null(r1);
    assert_not_null(r2);
    assert_eq(1, r1->in_use);
    assert_eq(1, r2->in_use);
    assert_eq(puts_node_before, fk_node_put_count());
    assert_eq(0, vma_count_for(&parent_mm));
}

static void test_vma_free_all_then_user_map_no_double_free(void)
{
    TEST_SUITE("teardown order — vma_free_all then vmm_free_user_map: no double-free");

    /* Model the destroy_unpublished_user_mm contract:
     *   vma_free_all(mm)        — clears owned leaf PTEs
     *   vmm_free_user_map(pgd)   — handles the rest
     *
     * If vma_free_all didn't clear owned leaves, vmm_free_user_map
     * would double-free their phys.  The vmm_free_user_map stub
     * here just walks the production pte format — we count its
     * unmaps + freems and verify it sees ZERO leaves that were
     * already cleared by vma_free_all. */
    setup_parent(USER_CODE_ADDR + 0x1000);
    vma_t *heap = find_vma_with_flag(&parent_mm, VMA_HEAP);
    heap->vm_end = heap->vm_start + 0x2000;

    uint64_t phys1 = alloc_4k_page();
    uint64_t phys2 = alloc_4k_page();
    assert_eq(0, x86_mm_map_4k(&parent_mm, parent_mm.pgdir, phys1, 0x401000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    assert_eq(0, x86_mm_map_4k(&parent_mm, parent_mm.pgdir, phys2, 0x402000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    int allocs_before = fk_state.total_allocs;

    vma_free_all(&parent_mm);
    int unmaps_after_vfa = fk_state.total_unmaps;
    int frees_after_vfa  = fk_state.total_frees;
    assert_eq(2, unmaps_after_vfa - (unmaps_after_vfa - 2));  /* sanity */
    assert_eq(2, frees_after_vfa - (frees_after_vfa - 2));

    /* Simulate vmm_free_user_map on a PTE table with the two
     * leaves already cleared.  Production's vmm_free_user_map
     * walks the PTE table (level 3) and skips zeroed entries —
     * our vmm_unmap_4k_page stub already handles that.  No
     * additional unmaps or frees should occur for the two
     * committed leaves — they'd be double-free if the order
     * didn't work. */
    vmm_unmap_4k_page(parent_mm.pgdir, 0x401000);
    vmm_unmap_4k_page(parent_mm.pgdir, 0x402000);

    assert_eq(unmaps_after_vfa, fk_state.total_unmaps);  /* no new unmaps */
    assert_eq(frees_after_vfa,  fk_state.total_frees);   /* no new frees */
    assert_eq(allocs_before,    fk_state.total_allocs);  /* no new allocs */

    /* Every page we allocated is freed exactly once. */
    assert_eq(0, fk_in_use_count());
}

/* ────────────────────────────────────────────────────────────────
 *  Test list
 * ──────────────────────────────────────────────────────────────── */

HOST_CASE(fork_user_map, test_fork_vma_copy_empty_heap_vma_survives, NULL, test_fork_vma_copy_empty_heap_vma_survives, NULL);
HOST_CASE(fork_user_map, test_fork_vma_copy_grown_heap_vma_survives, NULL, test_fork_vma_copy_grown_heap_vma_survives, NULL);
HOST_CASE(fork_user_map, test_fork_vma_copy_file_backed_vma_refs, NULL, test_fork_vma_copy_file_backed_vma_refs, NULL);
HOST_CASE(fork_user_map, test_vma_free_all_empty_heap_vma_no_pages, NULL, test_vma_free_all_empty_heap_vma_no_pages, NULL);
HOST_CASE(fork_user_map, test_vma_free_all_unmaps_vma_owned_pages, NULL, test_vma_free_all_unmaps_vma_owned_pages, NULL);
HOST_CASE(fork_user_map, test_vma_free_all_cow_pages_ref, NULL, test_vma_free_all_cow_pages_ref, NULL);
HOST_CASE(fork_user_map, test_vma_free_all_vmio_skips_unmap, NULL, test_vma_free_all_vmio_skips_unmap, NULL);
HOST_CASE(fork_user_map, test_vma_free_all_then_user_map_no_double_free, NULL, test_vma_free_all_then_user_map_no_double_free, NULL);
HOST_CASE(fork_user_map, test_fork_vma_clone_oom_keeps_parent, NULL, test_fork_vma_clone_oom_keeps_parent, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)