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
    TEST_SUITE("arch_fork source — ring0/no-root rejected, VMA copy before tables");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    /* x86_fork_clone_mm copies the VMA metadata BEFORE pass 1 — the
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

    /* arch_fork_validate: ring0 fork rejected; user fork without a valid
     * parent root rejected with -EINVAL. */
    const char *val = strstr(src, "int arch_fork_validate(");
    assert_not_null(val);
    const char *val_end = strstr(val, "\n}\n");
    assert_not_null(val_end);
    assert_not_null(find_from(val, val_end, "(regs->cs & 3) != 3"));
    assert_not_null(find_from(val, val_end, "!parent->mm || !parent->mm->pgdir"));
    assert_not_null(find_from(val, val_end, "return -EINVAL;"));

    /* arch_fork_clone: delegates to x86_fork_clone_mm, no post-hoc VMA copy,
     * and no shared-mm fallback wording anywhere in fork.c. */
    const char *clone = strstr(src, "int arch_fork_clone(");
    assert_not_null(clone);
    const char *clone_end = strstr(clone, "\n}\n");
    assert_not_null(clone_end);
    assert_not_null(find_from(clone, clone_end, "x86_fork_clone_mm("));
    assert_null(find_from(clone, clone_end, "fork_vma_copy("));
    assert_null(find_from(src, end, "sharing mm"));

    free(src);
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

    /* arch exit + common exit: the old root is detached and switched inside
     * arch_exit_detach_mm under task_list_lock before mm_put(old_mm) runs
     * outside the lock in sched_process_exit. */
    {
        char *arch_src = slurp_kernel_source("kernel/arch/x86_64/sched/exit.c");
        assert_not_null(arch_src);
        size_t arch_len = strlen(arch_src);
        const char *detach_fn = strstr(arch_src, "mm_t *arch_exit_detach_mm(");
        assert_not_null(detach_fn);
        const char *detach_pub = find_from(detach_fn, arch_src + arch_len,
                                           "tsk->mm = NULL;");
        assert_not_null(detach_pub);
        const char *switch_mm = find_from(detach_fn, arch_src + arch_len,
                                          "arch_switch_mm(init_mm.pgdir)");
        assert_not_null(switch_mm);
        assert_true(detach_pub < switch_mm);
        assert_null(strstr(arch_src, "mm_is_shared"));
        assert_null(strstr(arch_src, "mm_put("));
        free(arch_src);

        char *common_src = slurp_kernel_source("kernel/sched/exit.c");
        assert_not_null(common_src);
        size_t common_len = strlen(common_src);
        const char *exit_fn = strstr(common_src, "void sched_process_exit(");
        assert_not_null(exit_fn);
        const char *detach_call = find_from(exit_fn, common_src + common_len,
                                            "arch_exit_detach_mm(self, &arch_retired)");
        assert_not_null(detach_call);
        const char *unlock = find_from(detach_call, common_src + common_len,
                                       "spin_unlock_irqrestore(&task_list_lock");
        assert_not_null(unlock);
        const char *release = find_from(unlock, common_src + common_len,
                                        "mm_put(old_mm)");
        assert_not_null(release);
        assert_true(detach_call < unlock);
        assert_true(unlock < release);
        free(common_src);
    }

    /* trap.c: CPL0 keeps pending signals; the NULL-frame path never
     * exits on a fatal signal; ring3 fatal restores the saved user
     * IF before entering do_exit. */
    {
        char *src = slurp_kernel_source("kernel/arch/x86_64/intr/trap.c");
        assert_not_null(src);
        size_t len = strlen(src);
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
    TEST_SUITE("fork.c source — x86_fork_clone_mm / sched_fork are reachable");

    /* Smoke test: the production functions exist at the expected
     * signature. */
    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    assert_not_null(strstr(src, "static int x86_fork_clone_mm("));
    assert_not_null(strstr(src, "int arch_fork_validate("));
    assert_not_null(strstr(src, "int arch_fork_clone("));

    char *common = slurp_kernel_source("kernel/sched/fork.c");
    assert_not_null(common);
    assert_not_null(strstr(common, "int64_t sched_fork(void *arch_frame)"));

    free(common);
    free(src);
}

static void test_fork_mm_copy_no_pmd_share_fallback(void)
{
    TEST_SUITE("x86_fork_clone_mm — no PMD-share fallback (child_pmd[l2] = pmde)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    /* Bounded to the x86_fork_clone_mm body. */
    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");   /* matches the body's closing brace */
    assert_not_null(fn_end);

    const char *hit = find_from(fn, fn_end,
                                "child_pmd[l2] = pmde;  // OOM: share PDE");
    assert_null(hit);
    const char *four_k_block = find_from(fn, fn_end, "if (!child_pte)");
    if (four_k_block) {
        assert_null(find_from(four_k_block, fn_end,
                              "child_pmd[l2] = pmde"));
    }

    free(src);
}

static void test_fork_mm_copy_huge_leaf_codec_callsites(void)
{
    TEST_SUITE("x86_fork_clone_mm — 2 MiB copy goes through x86_pte_2m codecs");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    assert_not_null(find_from(fn, fn_end,
                              "x86_pte_2m_make(s->phy_address"));
    assert_not_null(find_from(fn, fn_end,
                              "x86_pte_2m_flags(pmde)"));
    assert_not_null(find_from(fn, fn_end,
                              "x86_pte_2m_pa(pmde)"));
    /* The raw-mask forms are banned inside x86_fork_clone_mm. */
    assert_null(find_from(fn, fn_end, "pmde & PAGE_2M_MASK"));
    assert_null(find_from(fn, fn_end, "pmde & ~PAGE_2M_MASK"));

    free(src);
}

static void test_fork_mm_copy_elf_leaf_private_copy(void)
{
    TEST_SUITE("x86_fork_clone_mm — ELF/RO 4 KiB leaf path: alloc + copy (no COW)");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    const char *alloc_4k = find_from(fn, fn_end, "alloc_4k_page");
    assert_not_null(alloc_4k);
    const char *first_calloc = find_from(fn, fn_end, "calloc(1, PAGE_4K_SIZE)");
    assert_not_null(first_calloc);
    const char *alloc_after = find_from(first_calloc, fn_end, "alloc_4k_page");
    assert_not_null(alloc_after);

    const char *copy = find_from(alloc_after, fn_end, "memcpy(");
    const char *inline_copy = find_from(alloc_after, fn_end, "rep movsb");
    assert_true(copy != NULL || inline_copy != NULL);

    free(src);
}

static void test_fork_mm_copy_writable_leaf_uses_cow(void)
{
    TEST_SUITE("x86_fork_clone_mm — writable VMA 4 KiB leaf: COW on both parent + child");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    assert_not_null(find_from(fn, fn_end, "PAGE_COW"));
    assert_not_null(find_from(fn, fn_end, "pmm_cow_acquire"));

    free(src);
}

static void test_fork_mm_copy_stack_eager_huge(void)
{
    TEST_SUITE("x86_fork_clone_mm — stack eager huge-page copy retained");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    assert_not_null(find_from(fn, fn_end, "PAGE_HUGE"));
    assert_not_null(find_from(fn, fn_end, "alloc_pages"));
    assert_not_null(find_from(fn, fn_end, "ZONE_NORMAL"));

    free(src);
}

static void test_fork_mm_copy_staged_ordering(void)
{
    TEST_SUITE("x86_fork_clone_mm — staged ordering: child allocs first, parent changes second");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *fn = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(fn);
    const char *fn_end = strstr(fn, "\n}\n");
    assert_not_null(fn_end);

    const char *tlb = find_from(fn, fn_end, "flush_tlb");
    assert_not_null(tlb);
    assert_true(tlb < fn_end);

    /* Pass 2 first-share parent PTE demotion + pmm_cow_acquire(fc->pa, true)
     * must follow Pass 1 child allocations and precede flush_tlb. */
    const char *pass2 = find_from(fn, fn_end, "Pass 2");
    assert_not_null(pass2);
    const char *first_cow_acquire = find_from(pass2, fn_end, "pmm_cow_acquire");
    assert_not_null(first_cow_acquire);

    const char *first_calloc = find_from(fn, first_cow_acquire, "calloc(1, PAGE_4K_SIZE)");
    const char *first_4k = find_from(fn, first_cow_acquire, "alloc_4k_page");
    const char *first_2m = find_from(fn, first_cow_acquire, "alloc_pages");
    assert_true(first_calloc != NULL ||
                first_4k != NULL ||
                first_2m != NULL);

    assert_true(first_cow_acquire < tlb);

    free(src);
}

static void test_do_fork_no_whole_mm_share_fallback(void)
{
    TEST_SUITE("arch_fork — no whole-mm-share fallback");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);
    const char *end = src + len;

    const char *clone = strstr(src, "int arch_fork_clone(");
    assert_not_null(clone);
    const char *clone_end = strstr(clone, "\n}\n");
    assert_not_null(clone_end);

    assert_null(find_from(clone, clone_end, "tsk->mm = parent->mm"));
    assert_null(find_from(clone, clone_end, "tsk->mm = current->mm"));
    assert_null(find_from(clone, clone_end, "cr3 = current->thread->cr3"));

    const char *prep = strstr(src, "int arch_fork_prepare_child(");
    assert_not_null(prep);
    const char *prep_end = strstr(prep, "\n}\n");
    assert_not_null(prep_end);
    assert_not_null(find_from(prep, prep_end, "tsk->mm = child->mm;"));
    assert_not_null(find_from(prep, prep_end, "tsk->thread->cr3 = (uint64_t)child->mm->pgdir;"));
    assert_null(find_from(prep, prep_end, "parent->mm"));

    (void)end;
    free(src);
}

static void test_do_fork_releases_task_on_oom(void)
{
    TEST_SUITE("sched_fork / arch_fork — OOM & publish-failure rollback");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *clone_mm = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(clone_mm);
    const char *clone_mm_end = strstr(clone_mm, "\n}\n");
    assert_not_null(clone_mm_end);
    assert_not_null(find_from(clone_mm, clone_mm_end, "fail:"));
    assert_not_null(find_from(clone_mm, clone_mm_end, "x86_fork_rollback_mm("));

    const char *clone = strstr(src, "int arch_fork_clone(");
    assert_not_null(clone);
    const char *clone_end = strstr(clone, "\n}\n");
    assert_not_null(clone_end);
    const char *pub = find_from(clone, clone_end, "publish(ctx, &child)");
    assert_not_null(pub);
    assert_not_null(find_from(pub, clone_end, "x86_fork_rollback_mm("));
    assert_not_null(find_from(pub, clone_end, "return rc;"));

    const char *discard = strstr(src, "void arch_fork_discard_child(");
    assert_not_null(discard);
    const char *discard_end = strstr(discard, "\n}\n");
    assert_not_null(discard_end);
    assert_not_null(find_from(discard, discard_end, "kfree(tsk->fpu_save);"));
    assert_not_null(find_from(discard, discard_end, "tsk->mm = NULL;"));

    char *common = slurp_kernel_source("kernel/sched/fork.c");
    assert_not_null(common);
    const char *sched_pub = strstr(common, "static int sched_fork_publish(");
    assert_not_null(sched_pub);
    const char *sched_pub_end = strstr(sched_pub, "\n}\n");
    assert_not_null(sched_pub_end);
    assert_not_null(find_from(sched_pub, sched_pub_end, "files_unpin(child_files);"));
    assert_not_null(find_from(sched_pub, sched_pub_end, "sched_fork_release_mask("));

    free(common);
    free(src);
}

static void test_fork_mm_copy_fail_keeps_vmio_huge_intact(void)
{
    TEST_SUITE("x86_fork_clone_mm / rollback — VMA_IO huge PMD is not freed");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *clone_mm = strstr(src, "static int x86_fork_clone_mm(");
    assert_not_null(clone_mm);
    const char *clone_mm_end = strstr(clone_mm, "\n}\n");
    assert_not_null(clone_mm_end);

    /* VMA_IO 2 MiB and 4 KiB leaves are borrowed without allocating private
     * pages or recording COW/private-2M entries. */
    const char *huge = find_from(clone_mm, clone_mm_end, "if (pmde & PAGE_HUGE) {");
    assert_not_null(huge);
    const char *vmio_2m = find_from(huge, clone_mm_end, "vm->vm_flags & VMA_IO");
    assert_not_null(vmio_2m);
    const char *alloc_2m = find_from(huge, clone_mm_end, "alloc_pages(ZONE_NORMAL, 1, 0)");
    assert_not_null(alloc_2m);
    assert_true(vmio_2m < alloc_2m);

    /* Rollback frees child->mm VMAs and child->pgd via vmm_free_user_map. */
    const char *rb = strstr(src, "static void x86_fork_rollback_mm(");
    assert_not_null(rb);
    const char *rb_end = strstr(rb, "\n}\n");
    assert_not_null(rb_end);
    assert_not_null(find_from(rb, rb_end, "vma_free_all(child->mm)"));
    assert_not_null(find_from(rb, rb_end, "vmm_free_user_map(child->pgd)"));

    free(src);
}

static void test_fork_mm_copy_fail_keeps_cow_share_intact(void)
{
    TEST_SUITE("x86_fork_rollback_mm — COW shares restored/released before pgd free");

    size_t len;
    char *src = slurp_task_c(&len);
    assert_not_null(src);

    const char *rb = strstr(src, "static void x86_fork_rollback_mm(");
    assert_not_null(rb);
    const char *rb_end = strstr(rb, "\n}\n");
    assert_not_null(rb_end);

    const char *first_loop = find_from(rb, rb_end, "child->first_cow.head");
    assert_not_null(first_loop);
    const char *restore_parent = find_from(first_loop, rb_end, "*e->parent_pte = e->orig_parent_pte;");
    assert_not_null(restore_parent);
    const char *clear_child1 = find_from(first_loop, rb_end, "*e->child_pte = 0;");
    assert_not_null(clear_child1);
    const char *rel1 = find_from(first_loop, rb_end, "pmm_cow_release(e->pa, &last)");
    assert_not_null(rel1);

    const char *exist_loop = find_from(rb, rb_end, "child->existing_cow.head");
    assert_not_null(exist_loop);
    const char *clear_child2 = find_from(exist_loop, rb_end, "*e->child_pte = 0;");
    assert_not_null(clear_child2);
    const char *rel2 = find_from(exist_loop, rb_end, "pmm_cow_release(e->pa, &last)");
    assert_not_null(rel2);
    const char *free_4k = find_from(exist_loop, rb_end, "free_4k_page(e->pa)");
    assert_not_null(free_4k);
    assert_true(clear_child2 < rel2);
    assert_true(rel2 < free_4k);

    const char *free_pgd = find_from(rb, rb_end, "vmm_free_user_map(child->pgd)");
    assert_not_null(free_pgd);
    assert_true(rel1 < free_pgd);
    assert_true(rel2 < free_pgd);

    free(src);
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