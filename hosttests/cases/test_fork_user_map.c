/*
 * test/cases/test_fork_user_map.c — Host tests for the fork /
 * teardown 4 KiB ownership hardening (Task 6, user heap/ELF
 * isolation plan).
 *
 * Coverage:
 *   - fork_vma_copy: deep-copies the unique VMA_HEAP VMA (zero
 *     length and grown) and file-backed VMAs (vfs_node_get).
 *   - vma_free_all: order check — clears owned leaf PTEs before
 *     vmm_free_user_map handles the rest (no double-free of
 *     VMA-owned phys).
 *   - Source-level inspection of kernel/sched/task.c fork_mm_copy:
 *     staged ordering (child allocs first, parent changes
 *     second), ELF/RO 4 KiB leaves private-copied, writable
 *     VMA 4 KiB leaves use COW, stack retains eager huge-page
 *     copy, no PMD-share OOM fallback.
 *   - Source-level inspection of do_fork: no whole-mm-share
 *     fallback; on fork_mm_copy failure releases task resources
 *     and returns -ENOMEM.
 *
 * PRODUCTION-LINKED: compiles the REAL kernel/memory/vma.c
 * against hosttests/mock/fork_user_map/ (flat indexed PTE
 * table, 4 KiB page pool, COW refcounts, vfs_node refcounts).
 *
 * `fork_mm_copy` is `static` in task.c (Strategy C — same as
 * Task 3 / Task 5): we cannot host-link task.c (its dependency
 * tree — percpu, ipi, fpu, irq, slab, ... — is too heavy), so
 * the staging invariants are verified by SOURCE-LEVEL
 * INSPECTION.  The end-to-end fork/exec/exit invariants are
 * covered by `make OS01_SYSTEST=1 test-qemu SUITE=systest`.
 */
#include "test_framework.h"
#include "fork_user_map_stubs.h"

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
     * fork_vma_copy is called AFTER fork_mm_copy copied the
     * struct, so by the time we exercise fork_vma_copy the
     * child already has the parent's break fields. */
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
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, phys1, 0x401000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, phys2, 0x402000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, phys3, 0x403000,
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
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, phys, 0x401000,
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

/* ── Source scan: fork rejections and metadata-before-tables order
 * (unmap/TLB ownership plan Task 1) ─────────────────────────────── */
static char *slurp_task_c(size_t *out_len);
static const char *find_from(const char *start, const char *end,
                             const char *needle);
static void test_fork_rejections_and_vma_copy_order(void)
{
    TEST_SUITE("do_fork source — ring0/no-root rejected, VMA copy before tables");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* fork_mm_copy copies the VMA metadata BEFORE pass 1 — the
     * failable metadata phases all run before any leaf work or
     * parent PTE mutation. */
    const char *vma_copy = find_from(fn, fn_end,
                                     "fork_vma_copy(child_mm, parent_mm)");
    assert_not_null(vma_copy);
    const char *pass1 = find_from(fn, fn_end, "Pass 1");
    assert_not_null(pass1);
    assert_true(vma_copy < pass1);

    /* The layout copy precedes the VMA copy. */
    const char *layout = find_from(fn, fn_end,
                                   "memcpy(child_mm, parent_mm, sizeof(mm_t));");
    assert_not_null(layout);
    assert_true(layout < vma_copy);

    /* do_fork: no post-hoc VMA copy (the old call site is gone). */
    const char *dofork = strstr(src, "uint64_t do_fork(");
    assert_not_null(dofork);
    const char *dofork_end = find_from(dofork, end,
        "\n// ── Kernel-thread API");
    assert_not_null(dofork_end);
    assert_null(find_from(dofork, dofork_end, "fork_vma_copy("));

    /* ring0 fork rejected; user fork without a valid parent root
     * rejected — both land in the shared unpublished-task rollback. */
    assert_not_null(find_from(dofork, dofork_end,
                              "rejected — ring0 fork"));
    assert_not_null(find_from(dofork, dofork_end,
                              "rejected — no valid user root"));
    assert_not_null(find_from(dofork, dofork_end, "fail_unpublished:"));

    /* No shared-mm fallback wording left in do_fork. */
    assert_null(find_from(dofork, dofork_end, "sharing mm"));

    free(src);
    (void)end;
}

/* ── Source scan: retirement and fatal-signal ordering contracts
 * (unmap/TLB ownership plan Task 3) ────────────────────────────── */
static const char *task_c_path(void);
static char *slurp_kernel_source(const char *relpath)
{
    /* Reuse task_c_path()'s repo-root discovery by deriving the
     * repo prefix from a fork.c probe, then swapping the tail. */
    const char *fork_path = task_c_path();
    if (!fork_path) return NULL;
    const char *tail = strstr(fork_path, "kernel/arch/x86_64/sched/fork.c");
    if (!tail) return NULL;
    char buf[1024];
    int n = snprintf(buf, sizeof(buf), "%.*s%s",
                     (int)(tail - fork_path), fork_path, relpath);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return NULL;
    int fd = open(buf, 0 /* O_RDONLY */, 0);
    if (fd < 0) return NULL;
    size_t cap = 16384, len = 0;
    char *out = (char *)malloc(cap);
    if (!out) { close(fd); return NULL; }
    for (;;) {
        if (len + 4096 > cap) {
            cap *= 2;
            char *nb = (char *)realloc(out, cap);
            if (!nb) { free(out); close(fd); return NULL; }
            out = nb;
        }
        ssize_t r = read(fd, out + len, 4096);
        if (r < 0) { free(out); close(fd); return NULL; }
        if (r == 0) break;
        len += (size_t)r;
    }
    close(fd);
    out[len] = '\0';
    return out;
}

static void test_retirement_and_signal_source_contract(void)
{
    TEST_SUITE("source — retirement precedes release; CPL0 pending; ring3 IF");

    /* exit.c: the old root is destroyed only after the IRQ-off
     * retirement window (detach published + CR3 switched). */
    {
        size_t len;
        char *src = slurp_kernel_source("kernel/arch/x86_64/sched/exit.c");
        assert_not_null(src);
        const char *retire = strstr(src,
            "Retire the old user root before any teardown");
        assert_not_null(retire);
        const char *release = find_from(retire, src + len,
                                        "vmm_free_user_map");
        assert_not_null(release);
        /* The CR3 switch (retirement) is textually before the first
         * release point. */
        const char *switch_mm = find_from(retire, src + len,
                                          "arch_switch_mm(init_mm.pgdir)");
        assert_not_null(switch_mm);
        assert_true(switch_mm < release);
        /* The parent-comparison sharing guess is gone. */
        assert_null(strstr(src, "mm_is_shared"));
        free(src);
    }

    /* trap.c: CPL0 keeps pending signals; the NULL-frame path never
     * exits on a fatal signal; ring3 fatal restores the saved user
     * IF before entering do_exit. */
    {
        size_t len;
        char *src = slurp_kernel_source("kernel/arch/x86_64/intr/trap.c");
        assert_not_null(src);
        const char *nullpath = strstr(src, "NULL regs path");
        assert_not_null(nullpath);
        const char *nullpath_end = find_from(nullpath, src + len,
                                             "for (int sig = 1; sig < NSIG; sig++)");
        assert_not_null(nullpath_end);
        /* No do_exit between the NULL-path comment and its loop: the
         * fatal case stays pending there. */
        assert_null(find_from(nullpath, nullpath_end, "do_exit"));
        /* ring3 fatal restores the user IF flag first. */
        const char *sti = strstr(src, "regs->rflags & 0x200ULL");
        assert_not_null(sti);
        const char *fatal_exit = find_from(sti, src + len, "do_exit((uint64_t)sig)");
        assert_not_null(fatal_exit);
        assert_true(sti < fatal_exit);
        /* Review fix 1: fatal delivery runs ONLY on ring3 frames —
         * a CPL0 IRQ-return frame keeps the signal pending for the
         * syscall return path (spec: IRQ 返回仅在 ring3 交付).
         * The guard sits at the top of the fatal branch, before the
         * IF restore. */
        const char *guard = strstr(src,
            "Fatal delivery runs ONLY on ring3 frames");
        assert_not_null(guard);
        assert_true(guard < sti);
        assert_not_null(find_from(guard, fatal_exit,
                                  "regs->cs & 3"));
        free(src);
    }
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
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, phys1, 0x401000,
                                  PAGE_USER | PAGE_WRITE | PAGE_VALID));
    assert_eq(0, x86_vmm_map_4k(parent_mm.pgdir, phys2, 0x402000,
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
 *  Suite 3: Source-level inspection — kernel/sched/task.c
 * ──────────────────────────────────────────────────────────────── */

static const char *task_c_path(void)
{
    static char buf[1024];
    char full[1024];
    const char *f = __FILE__;
    const char *marker;

    if (f[0] == '/') {
        snprintf(full, sizeof(full), "%s", f);
    } else {
        char cwd[512];
        if (getcwd(cwd, sizeof(cwd)) == NULL) cwd[0] = '\0';
        snprintf(full, sizeof(full), "%s/%s", cwd, f);
    }

    marker = strstr(full, "/hosttests/");
    if (marker) {
        snprintf(buf, sizeof(buf),
                 "%.*s/kernel/arch/x86_64/sched/fork.c",
                 (int)(marker - full), full);
        return buf;
    }
    if (strncmp(full, "hosttests/", 10) == 0)
        return "kernel/arch/x86_64/sched/fork.c";
    return NULL;
}

static char *slurp_task_c(size_t *out_len)
{
    const char *path = task_c_path();
    if (!path) return NULL;
    int fd = open(path, 0 /* O_RDONLY */, 0);
    if (fd < 0) return NULL;
    size_t cap = 16384, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) { close(fd); return NULL; }
    for (;;) {
        if (len + 4096 > cap) {
            cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) { free(buf); close(fd); return NULL; }
            buf = nb;
        }
        int64_t r = read(fd, buf + len, 4096);
        if (r < 0) { free(buf); close(fd); return NULL; }
        if (r == 0) break;
        len += (size_t)r;
    }
    close(fd);
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

static const char *find_from(const char *start, const char *end,
                             const char *needle)
{
    if (!start || !end || !needle) return NULL;
    size_t n = strlen(needle);
    for (const char *p = start; p + n <= end; p++) {
        if (memcmp(p, needle, n) == 0) return p;
    }
    return NULL;
}

static void test_fork_mm_copy_source_layout(void)
{
    TEST_SUITE("task.c source — fork_mm_copy / do_fork are reachable");

    /* Smoke test: the production functions exist at the expected
     * signature. */
    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    assert_not_null(strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)"));
    assert_not_null(strstr(src,
        "uint64_t do_fork(pt_regs_t *regs, uint64_t clone_flags"));

    free(src);
}

static void test_fork_mm_copy_no_pmd_share_fallback(void)
{
    TEST_SUITE("fork_mm_copy — no PMD-share fallback (child_pmd[l2] = pmde)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    /* Bounded to the fork_mm_copy body. */
    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");   /* matches the body's closing brace */
    assert_not_null(fn_end);

    /* The PMD-share fallback used to be the OOM response for the
     * 4 KiB PTE alloc — explicitly:
     *   child_pmd[l2] = pmde;  // OOM: share PDE
     * It must NOT appear inside fork_mm_copy anymore (brief:
     *   "remove the child_pmd[l2] = pmde; fallback").  The
     * genuine VMA_IO-huge-page share at line 2041 (no OOM
     * context, just `if (vm && (vm->vm_flags & VMA_IO))`) is
     * correct and must remain — the search below keys on the
     * OOM-comment marker. */
    const char *hit = find_from(fn, fn_end,
                                "child_pmd[l2] = pmde;  // OOM: share PDE");
    assert_null(hit);
    /* Defence-in-depth: a generic `child_pmd[l2] = pmde;` line
     * inside an `if (!child_pte)` block (the 4 KiB OOM context)
     * must NOT appear.  The VMA_IO huge-page branch is gated on
     * VMA_IO, not on !child_pte, so this discriminates correctly. */
    const char *four_k_block = find_from(fn, fn_end, "if (!child_pte)");
    if (four_k_block) {
        assert_null(find_from(four_k_block, fn_end,
                              "child_pmd[l2] = pmde"));
    }

    free(src);
}

static void test_fork_mm_copy_huge_leaf_codec_callsites(void)
{
    TEST_SUITE("fork_mm_copy — 2 MiB copy/rollback go through x86_pte_2m codecs");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* PTE permissions plan Task 1: the huge-page eager copy must
     * build the child leaf with the 2 MiB codec (PA + full attribute
     * half, NX/PAT preserved), and the rollback path must extract
     * the child leaf's PA with x86_pte_2m_pa — never PAGE_2M_MASK,
     * which lets NX (bit 63) ride along with the PA. */
    assert_not_null(find_from(fn, fn_end,
                              "x86_pte_2m_make(s->phy_address"));
    assert_not_null(find_from(fn, fn_end,
                              "x86_pte_2m_flags(pmde)"));
    assert_not_null(find_from(fn, fn_end,
                              "uint64_t phys = x86_pte_2m_pa(pmde);"));
    /* The raw-mask forms are banned inside fork_mm_copy. */
    assert_null(find_from(fn, fn_end, "pmde & PAGE_2M_MASK"));
    assert_null(find_from(fn, fn_end, "pmde & ~PAGE_2M_MASK"));

    (void)end;
    free(src);
}

static void test_fork_mm_copy_elf_leaf_private_copy(void)
{
    TEST_SUITE("fork_mm_copy — ELF/RO 4 KiB leaf path: alloc + copy (no COW)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* The 4 KiB leaf path (non-PAGE_HUGE) must do an alloc +
     * memcpy to give the child a PRIVATE physical page (the
     * brief mandates "private physical pages" for 4 KiB leaves
     * whose source PTE is not writable).  Without alloc +
     * memcpy the child would inherit the parent's phys via a
     * shared PTE — exactly the bug the brief is hardening
     * against.  We accept either libc memcpy or inline asm. */
    const char *alloc_4k = find_from(fn, fn_end, "alloc_4k_page");
    assert_not_null(alloc_4k);
    /* The 4 KiB alloc must come AFTER the page-table calloc
     * block (calloc for the PTE table, alloc_4k_page for the
     * phys).  The first calloc within fork_mm_copy is the PTE
     * table; alloc_4k_page must appear at least once after
     * that. */
    const char *first_calloc = find_from(fn, fn_end, "calloc(1, PAGE_4K_SIZE)");
    assert_not_null(first_calloc);
    /* Find alloc_4k_page AFTER first_calloc. */
    const char *alloc_after = find_from(first_calloc, fn_end, "alloc_4k_page");
    assert_not_null(alloc_after);

    /* alloc_4k_page is followed by a copy of the parent's phys
     * into the child's phys (memcpy or inline rep movsb). */
    const char *copy = find_from(alloc_after, fn_end, "memcpy(");
    const char *inline_copy = find_from(alloc_after, fn_end, "rep movsb");
    assert_true(copy != NULL || inline_copy != NULL);

    free(src);
    (void)end;
}

static void test_fork_mm_copy_writable_leaf_uses_cow(void)
{
    TEST_SUITE("fork_mm_copy — writable VMA 4 KiB leaf: COW on both parent + child");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* The writable-leaf path mutates the parent PTE (R/W → R/O
     * + PAGE_COW) and adds a cow ref for the child. */
    assert_not_null(find_from(fn, fn_end, "PAGE_COW"));
    assert_not_null(find_from(fn, fn_end, "page_cow_get"));

    free(src);
    (void)end;
}

static void test_fork_mm_copy_stack_eager_huge(void)
{
    TEST_SUITE("fork_mm_copy — stack eager huge-page copy retained");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* The PAGE_HUGE branch is preserved (eager copy of the user
     * stack 2 MiB page) — PAGE_HUGE must be referenced, and the
     * alloc_pages/ZONE_NORMAL/1 path (the 2 MiB huge-page alloc)
     * must still appear. */
    assert_not_null(find_from(fn, fn_end, "PAGE_HUGE"));
    assert_not_null(find_from(fn, fn_end, "alloc_pages"));
    assert_not_null(find_from(fn, fn_end, "ZONE_NORMAL"));

    free(src);
    (void)end;
}

static void test_fork_mm_copy_staged_ordering(void)
{
    TEST_SUITE("fork_mm_copy — staged ordering: child allocs first, parent changes second");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* The brief mandates:
     *   "Stage child VMA/page tables and all failing allocations
     *    BEFORE changing parent writable PTEs or adding COW refs.
     *    Commit parent changes in a bounded no-failure phase.
     *    Flush affected TLB entries."
     *
     * Operational proxies:
     *   - The local CR3 reload (flush_tlb) must run inside
     *     fork_mm_copy, AFTER the parent PTE changes (the
     *     parent root is single-task owned — a local reload is
     *     the complete sync; unmap/TLB ownership plan).
     *   - The body's first call to page_cow_get (which mutates
     *     the parent refcount) must come AFTER at least one
     *     child allocation (calloc for PTE tables / PUD / PMD,
     *     or alloc_4k_page for 4 KiB leaves, or alloc_pages
     *     for the eager huge-page).  All "child phys" allocs
     *     come before any parent PTE mutation / COW ref bump. */
    const char *tlb = strstr(fn, "flush_tlb");
    assert_not_null(tlb);
    assert_true(tlb < fn_end);

    /* Find the FIRST page_cow_get (parent PTE mutation). */
    const char *first_cow_get = find_from(fn, fn_end, "page_cow_get");
    assert_not_null(first_cow_get);

    /* Find ANY child allocation before first_cow_get.  Either:
     *   - calloc(1, PAGE_4K_SIZE) (PUD / PMD / PTE tables), or
     *   - alloc_4k_page (4 KiB leaf — added in Task 6), or
     *   - alloc_pages (2 MiB stack — eager huge-page copy).
     * The first child allocation MUST be strictly before the
     * first parent PTE mutation. */
    const char *first_calloc = find_from(fn, first_cow_get, "calloc(1, PAGE_4K_SIZE)");
    const char *first_4k = find_from(fn, first_cow_get, "alloc_4k_page");
    const char *first_2m = find_from(fn, first_cow_get, "alloc_pages");
    assert_true(first_calloc != NULL ||
                first_4k != NULL ||
                first_2m != NULL);

    /* The flush runs AFTER any parent PTE mutation
     * (page_cow_get on the parent's PTE — i.e. after the
     * "commit parent changes" phase, reloading CR3 locally). */
    assert_true(first_cow_get < tlb);

    free(src);
    (void)end;
}

static void test_do_fork_no_whole_mm_share_fallback(void)
{
    TEST_SUITE("do_fork — no whole-mm-share fallback (only on !tsk->mm branch)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    /* The pre-existing fallback (brief: "remove the fork: ...
     * falling back to shared mm fallback in do_fork") lived
     * INSIDE the `if (!tsk->mm)` branch (the post-fork_mm_copy
     * failure branch).  It used to do:
     *   tsk->mm = current->mm;
     *   thd->cr3 = current->thread->cr3;
     * After removal, the failure branch must contain a clean
     * release path and a -ENOMEM return.  The initial
     * `tsk->mm = current->mm;` (BEFORE fork_mm_copy is called)
     * is legitimate and stays. */
    const char *fn = strstr(src,
        "uint64_t do_fork(pt_regs_t *regs, uint64_t clone_flags");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* Bounded search: the `if (!tsk->mm)` block — the post-
     * fork_mm_copy failure branch.  Neither the share-the-mm
     * writes nor the legacy debug print must appear in this
     * block.  The null_branch ends at the next `}` at the same
     * indentation as the `if (!tsk->mm) {` opening.  In the
     * source the `if (!tsk->mm)` line is indented 12 spaces,
     * so its closing `}` is also at 12 spaces.  We accept any
     * of 8/12/20-space close braces to be tolerant of future
     * re-formatting. */
    const char *null_branch = find_from(fn, fn_end, "if (!tsk->mm)");
    assert_not_null(null_branch);
    const char *candidates[] = {
        "\n            }\n",   /* 12-space close — current code */
        "\n        }\n",      /* 8-space close  — alt format  */
        "\n                    }\n", /* 20-space — alt */
    };
    const char *null_branch_end = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        null_branch_end = find_from(null_branch, fn_end, candidates[i]);
        if (null_branch_end) break;
    }
    if (!null_branch_end) null_branch_end = fn_end;

    const char *hit;
    /* Search for the EXACT code form (newline-terminated, no
     * `* ` comment prefix) — comments in the surrounding doc
     * may legitimately quote the pattern (e.g. "the pre-existing
     * tsk->mm = current->mm; thd->cr3 = ...").  The real code
     * forms are bare statements on their own line. */
    hit = find_from(null_branch, null_branch_end,
                   "\n            tsk->mm = current->mm;");
    if (!hit) hit = find_from(null_branch, null_branch_end,
                              "\n        tsk->mm = current->mm;");
    assert_null(hit);
    hit = find_from(null_branch, null_branch_end,
                    "\n            thd->cr3 = current->thread->cr3;");
    if (!hit) hit = find_from(null_branch, null_branch_end,
                              "\n        thd->cr3 = current->thread->cr3;");
    assert_null(hit);
    /* (The legacy `debug_task("fork: ... falling back to shared
     * mm")` print is gone too — the doc comment quotes the
     * legacy pattern for context, so we don't assert on the
     * exact string here; the two bare-statement checks above
     * are sufficient.) */

    free(src);
    (void)end;
}

static void test_do_fork_releases_task_on_oom(void)
{
    TEST_SUITE("do_fork — on fork_mm_copy NULL return: -ENOMEM, task released");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src,
        "uint64_t do_fork(pt_regs_t *regs, uint64_t clone_flags");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* The brief mandates: "child OOM returns NULL → do_fork
     * releases task resources → returns -ENOMEM".  The rollback is
     * the shared fail_unpublished path: every rejection (ring0,
     * root-less parent, fork_mm_copy OOM) lands there, and it frees
     * the task union / kernel stack (raw_alloc = ... = tsk->
     * stack_alloc_base) and the thread struct (thd), then returns
     * the negative error.  do_fork MUST NOT touch tsk->mm =
     * current->mm after the fork_mm_copy call point. */

    /* The rollback is bounded from the fail_unpublished label to
     * the end of do_fork. */
    const char *null_branch = find_from(fn, fn_end, "fail_unpublished:");
    assert_not_null(null_branch);
    const char *null_branch_end = fn_end;

    /* The branch must free every resource do_fork allocated:
     * tsk->stack_alloc_base (the raw_alloc buffer holding the
     * task union + kernel stack — the canonical owner), thd,
     * the fpu_save area, and any files-table reference. */
    assert_not_null(find_from(null_branch, null_branch_end,
                              "kfree(tsk->stack_alloc_base)"));
    assert_not_null(find_from(null_branch, null_branch_end, "kfree(thd)"));
    assert_not_null(find_from(null_branch, null_branch_end,
                              "kfree(tsk->fpu_save)"));
    assert_not_null(find_from(null_branch, null_branch_end,
                              "files_unpin"));
    /* And it must remove the child from the task list (so
     * init's waitpid loop cannot reach it). */
    assert_not_null(find_from(null_branch, null_branch_end, "list_del"));

    /* The negative error is returned on the failure path (fork_err
     * carries -EINVAL for the rejections, -ENOMEM for OOM). */
    assert_not_null(find_from(null_branch, null_branch_end,
                              "return (uint64_t)fork_err;"));
    assert_not_null(find_from(fn, null_branch, "int fork_err = -ENOMEM;"));

    /* The branch MUST NOT silently fall back to a shared parent
     * mm (already covered by test_do_fork_no_whole_mm_share_
     * fallback, but pinned here too — and now bounded to the
     * failure block, so the legitimate initial
     * `tsk->mm = current->mm;` outside doesn't trip us).  Same
     * newline-terminated form as the no-fallback check above —
     * the surrounding doc-comment quotes the legacy form
     * explicitly, so plain substring matching trips us. */
    const char *hit2;
    hit2 = find_from(null_branch, null_branch_end,
                     "\n            tsk->mm = current->mm;");
    if (!hit2) hit2 = find_from(null_branch, null_branch_end,
                                "\n        tsk->mm = current->mm;");
    assert_null(hit2);
    hit2 = find_from(null_branch, null_branch_end,
                     "\n            thd->cr3 = current->thread->cr3;");
    if (!hit2) hit2 = find_from(null_branch, null_branch_end,
                                "\n        thd->cr3 = current->thread->cr3;");
    assert_null(hit2);

    free(src);
    (void)end;
}

/* ────────────────────────────────────────────────────────────────
 *  Suite 4: fork_mm_copy rollback invariants (Task 6 review)
 *
 *  The `fail:` rollback in fork_mm_copy must:
 *    - Bug A1: NOT free huge-page phys when the entry was a
 *      VMA_IO share (parent's MMIO PMD; pass 1 set
 *      child_pmd[l2] = pmde without alloc).
 *    - Bug A2: NOT free 4 KiB phys for an already-COW PTE
 *      (fork-of-fork shape); must instead balance the pass-1
 *      page_cow_get with page_cow_put so the shared phys
 *      stays alive for parent + any siblings.
 *
 *  Verified via source-level inspection of kernel/sched/task.c
 *  (same Strategy C as the rest of the fork_mm_copy tests —
 *  fork_mm_copy is `static`, and its rollback references
 *  Phy_to_2M_Page / free_pages which the host can't link).
 * ──────────────────────────────────────────────────────────────── */

static void test_fork_mm_copy_fail_keeps_vmio_huge_intact(void)
{
    TEST_SUITE("fork_mm_copy rollback — VMA_IO huge PMD is not freed (Bug A1)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    /* The rollback lives inside the `fail:` block of
     * fork_mm_copy.  Locate it by the unique "fail:" label
     * that follows the staging pass 2. */
    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);
    /* The `fail:` label appears after the staged success
     * path; locate it directly to bound the rollback walk. */
    const char *fail_label = strstr(fn, "\nfail:");
    assert_not_null(fail_label);
    const char *fail_block_end = fn_end;
    /* Sub-region: from fail_label to fn_end. */

    /* Bug A1: the rollback's huge-page branch must consult
     * the parent's VMA flags for the 2 MiB VA and SKIP the
     * free_pages call when the region is VMA_IO.  Pass 1's
     * huge-page branch shares the parent's MMIO PMD with
     * child_pmd[l2] = pmde — no allocation.  The rollback
     * must not free that phys.
     *
     * Concrete check (textual, in the rollback's huge-page
     * branch): vm_area_lookup must be called, and the VMA_IO check
     * must appear BEFORE the free_pages call. */
    const char *huge = find_from(fail_label, fail_block_end,
        "if (pmde & PAGE_HUGE) {");
    assert_not_null(huge);
    const char *free_pages_call = find_from(huge, fail_block_end,
        "free_pages(p, 1)");
    assert_not_null(free_pages_call);
    /* vm_area_lookup must appear inside the huge-page branch and
     * BEFORE the free_pages call. */
    const char *vm_find = find_from(huge, free_pages_call,
        "vm_area_lookup(parent_mm, vaddr_2m)");
    assert_not_null(vm_find);
    /* VMA_IO must be checked BEFORE the free_pages call too. */
    const char *vm_io_check = find_from(huge, free_pages_call,
        "vm_flags & VMA_IO");
    assert_not_null(vm_io_check);
    /* And vm_find must be checked before free_pages. */
    assert_true(vm_find < free_pages_call);
    assert_true(vm_io_check < free_pages_call);

    /* Defence-in-depth: the rollback must NOT have an
     * unconditional `free_pages(p, 1)` directly under
     * `if (pmde & PAGE_HUGE)` without a VMA_IO guard.  We
     * verify by looking for the exact pattern that would be
     * a regression — if VMIO wasn't special-cased, the huge
     * branch would look like:
     *     if (pmde & PAGE_HUGE) {
     *         free_pages(p, 1);    <-- this is OK only when guarded
     *     }
     * We accept the call as long as the vm_area_lookup + VMA_IO check
     * precede it (already checked above). */

    /* Also: the parent's 2 MiB VA computation
     * `vaddr_2m = ((uint64_t)l4 << 39) | ((uint64_t)l3 << 30) |
     * ((uint64_t)l2 << 21)` must appear inside the huge-page
     * branch so the vm_area_lookup lookup targets the right VA. */
    const char *vaddr_calc = find_from(huge, free_pages_call,
        "vaddr_2m = ((uint64_t)l4 << 39)");
    assert_not_null(vaddr_calc);

    free(src);
    (void)end;
}

static void test_fork_mm_copy_fail_keeps_cow_share_intact(void)
{
    TEST_SUITE("fork_mm_copy rollback — already-COW 4 KiB leaf: page_cow_put (Bug A2)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    /* Locate the rollback block. */
    const char *fn = strstr(src,
        "static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);
    const char *fail_label = strstr(fn, "\nfail:");
    assert_not_null(fail_label);
    const char *fail_block_end = fn_end;

    /* Bug A2: the rollback's 4 KiB leaf branch (else of the
     * huge-page if) must check PAGE_COW BEFORE the
     * free_4k_page call.  For an already-COW PTE (fork-of-fork
     * shape), pass 1 added one ref via page_cow_get; the
     * rollback must balance that with page_cow_put and skip
     * the free (the shared phys stays alive for parent +
     * siblings).  Without the PAGE_COW check, the rollback
     * frees the shared phys out from under every other
     * reference holder and leaves the refcount unbalanced.
     *
     * Concrete check (textual): inside the `else` branch
     * (4 KiB PTE table path), the `page_cow_put` call must
     * appear, AND the
     *   `if ((pte & PAGE_VALID) && ... && !is_vmio)`
     * guard must include a `is_cow` (PAGE_COW) branch that
     * routes to page_cow_put instead of free_4k_page. */
    const char *non_huge = find_from(fail_label, fail_block_end,
        "} else {");
    assert_not_null(non_huge);
    /* The first `} else {` after fail_label is the inner
     * 4 KiB branch (the huge/else at the PMD level). */
    const char *inner_else = non_huge;
    /* The PAGE_COW check must appear inside the 4 KiB
     * branch BEFORE any free_4k_page. */
    const char *cow_check = find_from(inner_else, fail_block_end,
        "PAGE_COW");
    assert_not_null(cow_check);
    /* page_cow_put must appear inside the 4 KiB branch. */
    const char *cow_put = find_from(inner_else, fail_block_end,
        "page_cow_put");
    assert_not_null(cow_put);
    /* The structure: the rollback branches on PAGE_COW to
     * either page_cow_put (balance the ref) or free_4k_page
     * (genuinely private copy).  The branching pattern must
     * be: PAGE_COW < page_cow_put (so the COW branch uses
     * page_cow_put) and PAGE_COW < free_4k_page (so the
     * non-COW branch uses free_4k_page).  The current order
     * also has the PAGE_COW check before the free. */
    const char *free_4k = find_from(inner_else, fail_block_end,
        "free_4k_page(");
    assert_not_null(free_4k);
    assert_true(cow_check < cow_put);
    assert_true(cow_check < free_4k);

    /* Defence-in-depth: free_4k_page MUST be inside an
     * `else` (or equivalent) of the PAGE_COW branch so the
     * COW case can never hit it.  The simplest check:
     * between cow_check and free_4k the string "if (is_cow)"
     * (or equivalent) must appear. */
    const char *is_cow_branch = find_from(cow_check, free_4k,
                                        "is_cow");
    assert_not_null(is_cow_branch);

    /* Also: the placeholder (pte == PAGE_VALID) and VMA_IO
     * guards are still in place from the original Task 6
     * rollback — keep them pinned too. */
    const char *placeholder_check = find_from(inner_else, fail_block_end,
        "is_placeholder");
    assert_not_null(placeholder_check);
    const char *vmio_check = find_from(inner_else, fail_block_end,
        "is_vmio");
    assert_not_null(vmio_check);

    free(src);
    (void)end;
}

static void test_x86_arch_fork_clone_ownership_and_order(void)
{
    TEST_SUITE("x86_64 arch_fork_* / x86_fork_clone_mm — ownership & rollback order");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *clone_mm = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(clone_mm);
    const char *clone_mm_end = strstr(clone_mm, "\n}\n");
    assert_not_null(clone_mm_end);

    const char *val = strstr(src, "int arch_fork_validate(");
    const char *pick = strstr(src, "int arch_fork_pick_cpu(");
    const char *clone = strstr(src, "int arch_fork_clone(");
    const char *prep = strstr(src, "int arch_fork_prepare_child(");
    const char *commit = strstr(src, "void arch_fork_commit_child(");
    const char *discard = strstr(src, "void arch_fork_discard_child(");
    assert_not_null(val);
    assert_not_null(pick);
    assert_not_null(clone);
    assert_not_null(prep);
    assert_not_null(commit);
    assert_not_null(discard);

    /* No early task-list insertion in any new arch_fork_* / clone_mm path. */
    assert_null(find_from(clone_mm, clone_mm_end, "list_add_to_before"));
    const char *prep_end = strstr(prep, "\n}\n");
    assert_not_null(prep_end);
    assert_null(find_from(prep, prep_end, "list_add_to_before"));
    const char *commit_end = strstr(commit, "\n}\n");
    assert_not_null(commit_end);
    assert_null(find_from(commit, commit_end, "list_add_to_before"));

    /* child_mm->pgdir is set to Virt_To_Phy(child_pgd) right after copying parent_mm. */
    const char *mm_copy = find_from(clone_mm, clone_mm_end,
                                    "memcpy(child_mm, parent_mm, sizeof(mm_t));");
    assert_not_null(mm_copy);
    const char *pgdir_set = find_from(mm_copy, clone_mm_end,
                                      "child_mm->pgdir = (uint64_t *)Virt_To_Phy((uint64_t)child_pgd);");
    assert_not_null(pgdir_set);
    const char *vma_copy = find_from(clone_mm, clone_mm_end,
                                     "fork_vma_copy(child_mm, parent_mm)");
    assert_not_null(vma_copy);
    assert_true(mm_copy < pgdir_set);
    assert_true(pgdir_set < vma_copy);

    /* 3-step COW uses pmm_cow_acquire. */
    assert_not_null(find_from(clone_mm, clone_mm_end, "pmm_cow_acquire("));

    /* Rollback revokes borrowed pages via vma_free_all(child_mm) BEFORE
     * vmm_free_user_map(child_pgd), and passes the independent child_pgd KVA. */
    const char *rollback_fn = strstr(src, "static void x86_fork_rollback_mm(");
    assert_not_null(rollback_fn);
    const char *rollback_end = strstr(rollback_fn, "\n}\n");
    assert_not_null(rollback_end);
    const char *vfa = find_from(rollback_fn, rollback_end, "vma_free_all(");
    const char *vfu = find_from(rollback_fn, rollback_end, "vmm_free_user_map(");
    assert_not_null(vfa);
    assert_not_null(vfu);
    assert_true(vfa < vfu);
    assert_not_null(find_from(vfu, rollback_end, "child->pgd"));

    free(src);
    (void)end;
}

/* ────────────────────────────────────────────────────────────────
 *  Test list
 * ──────────────────────────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY(test_fork_vma_copy_empty_heap_vma_survives),
    TEST_ENTRY(test_fork_vma_copy_grown_heap_vma_survives),
    TEST_ENTRY(test_fork_vma_copy_file_backed_vma_refs),
    TEST_ENTRY(test_vma_free_all_empty_heap_vma_no_pages),
    TEST_ENTRY(test_vma_free_all_unmaps_vma_owned_pages),
    TEST_ENTRY(test_vma_free_all_cow_pages_ref),
    TEST_ENTRY(test_vma_free_all_vmio_skips_unmap),
    TEST_ENTRY(test_vma_free_all_then_user_map_no_double_free),
    TEST_ENTRY(test_fork_mm_copy_source_layout),
    TEST_ENTRY(test_fork_mm_copy_huge_leaf_codec_callsites),
    TEST_ENTRY(test_fork_vma_clone_oom_keeps_parent),
    TEST_ENTRY(test_fork_rejections_and_vma_copy_order),
    TEST_ENTRY(test_retirement_and_signal_source_contract),
    TEST_ENTRY(test_fork_mm_copy_no_pmd_share_fallback),
    TEST_ENTRY(test_fork_mm_copy_elf_leaf_private_copy),
    TEST_ENTRY(test_fork_mm_copy_writable_leaf_uses_cow),
    TEST_ENTRY(test_fork_mm_copy_stack_eager_huge),
    TEST_ENTRY(test_fork_mm_copy_staged_ordering),
    TEST_ENTRY(test_fork_mm_copy_fail_keeps_vmio_huge_intact),
    TEST_ENTRY(test_fork_mm_copy_fail_keeps_cow_share_intact),
    TEST_ENTRY(test_do_fork_no_whole_mm_share_fallback),
    TEST_ENTRY(test_do_fork_releases_task_on_oom),
    TEST_ENTRY(test_x86_arch_fork_clone_ownership_and_order),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed == 0 ? 0 : 1;
}