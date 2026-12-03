/* @os01-test
 * id: test_arch_fork_validate
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * isolation: none
 * scenarios: []
 */
/*
 * test/cases/test_arch_fork_validate.c — the arch fork validation gate.
 *
 * Replaces the source-text pins that used to grep
 * kernel/arch/x86_64/sched/fork.c for the "regs->cs & 3" ring check and
 * the "parent->mm->pgdir" address-space check.  The PRODUCTION
 * translation unit is linked into this binary (arch_fork_production.o),
 * so the contract is observed by RUNNING arch_fork_validate():
 *
 *   - a NULL parent or a NULL frame is rejected with -EINVAL;
 *   - a ring0 caller (cs & 3 != 3) is rejected with -EINVAL;
 *   - a task without an address space (mm == NULL) is rejected;
 *   - an address space without a page table (mm->pgdir == NULL) is
 *     rejected;
 *   - a ring3 caller with a real address space is ACCEPTED — the
 *     positive control that proves the checks above are not vacuously
 *     true.
 */
#include "test_framework.h"
#include "../mock/arch_fork_validate/arch_fork_validate_mock.h"

#include <sched/task.h>
#include <sched/internal.h>
#include <arch/fork.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vma.h>
#include <memory/vma.h>
#include <memory/pmm.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The production entry points under test
 * (kernel/arch/x86_64/sched/fork.c). */
int arch_fork_validate(task_t *parent, void *arch_frame);
int arch_fork_clone(task_t *parent, void *arch_frame,
                    sched_fork_publish_fn publish, void *ctx);
int arch_fork_prepare_child(task_t *tsk, task_t *parent,
                            void *arch_frame, struct arch_fork_child *child);

/* A ring3 code selector: RPL 3 with the kernel code segment. */
#define CS_RING3 0x23ULL
/* A ring0 code selector: RPL 0 with the kernel code segment. */
#define CS_RING0 0x08ULL

static task_t g_parent;
static mm_t g_mm;
static pt_regs_t g_regs;

static void reset_fixture(void)
{
    afv_mock_reset();
    memset(&g_parent, 0, sizeof(g_parent));
    memset(&g_mm, 0, sizeof(g_mm));
    memset(&g_regs, 0, sizeof(g_regs));
    list_init(&g_mm.vma_list);
    list_init(&g_mm.resident_list);
    spin_init(&g_mm.lock);
    g_parent.pid = 42;
    g_parent.mm = &g_mm;
    g_mm.pgdir = (uint64_t *)0x1000;
    g_regs.cs = CS_RING3;
    g_regs.rax = 99;
}

static void test_ring3_caller_with_address_space_is_accepted(void)
{
    TEST_SUITE("arch_fork_validate — a ring3 caller with an address space is accepted");
    reset_fixture();
    assert_eq(0, arch_fork_validate(&g_parent, &g_regs));
}

static void test_ring0_caller_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a ring0 caller is rejected");
    reset_fixture();
    g_regs.cs = CS_RING0;
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, &g_regs));
}

static void test_caller_without_address_space_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a caller without an address space is rejected");
    reset_fixture();
    g_parent.mm = NULL;
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, &g_regs));
}

static void test_caller_without_page_table_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — an address space without a page table is rejected");
    reset_fixture();
    g_mm.pgdir = NULL;
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, &g_regs));
}

static void test_null_parent_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a NULL parent is rejected");
    reset_fixture();
    assert_eq((int)-EINVAL, arch_fork_validate(NULL, &g_regs));
}

static void test_null_frame_is_rejected(void)
{
    TEST_SUITE("arch_fork_validate — a NULL frame is rejected");
    reset_fixture();
    assert_eq((int)-EINVAL, arch_fork_validate(&g_parent, NULL));
}

/* ── Page-table fixture for arch_fork_clone behavioral tests ── */

struct afv_pt_fixture {
    uint64_t *kernel_pgd;
    uint64_t *parent_pgd;
    uint64_t *pud0;
    uint64_t *pmd0;
    uint64_t *pt_4k; /* covers VA [0x400000, 0x600000) -> pmd0[2] */
    void *ro_page;
    void *rw_page;
    void *cow_page;
    void *stack_2m;
    vma_t vma_ro;
    vma_t vma_rw;
    vma_t vma_cow;
    vma_t vma_stack;
    vma_t vma_io;
};

static void *alloc_aligned_buf(size_t align, size_t sz, int fill)
{
    void *p = aligned_alloc(align, sz);
    if (p)
        memset(p, fill, sz);
    return p;
}

static void add_vma(mm_t *mm, vma_t *v, uint64_t start, uint64_t end, uint64_t flags)
{
    memset(v, 0, sizeof(*v));
    list_init(&v->list);
    v->vm_start = start;
    v->vm_end = end;
    v->vm_flags = flags;
    list_add_to_before(&mm->vma_list, &v->list);
}

static void setup_pt_fixture(struct afv_pt_fixture *f)
{
    memset(f, 0, sizeof(*f));
    f->kernel_pgd = (uint64_t *)alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0);
    f->parent_pgd = (uint64_t *)alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0);
    f->pud0       = (uint64_t *)alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0);
    f->pmd0       = (uint64_t *)alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0);
    f->pt_4k      = (uint64_t *)alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0);
    f->ro_page    = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0x5A);
    f->rw_page    = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0x3C);
    f->cow_page   = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0x7E);
    f->stack_2m   = alloc_aligned_buf(PAGE_2M_SIZE, PAGE_2M_SIZE, 0xA5);

    init_mm.pgdir = f->kernel_pgd;
    g_mm.pgdir = f->parent_pgd;

    f->parent_pgd[0] = (uint64_t)(uintptr_t)f->pud0 | PAGE_USER_PGD;
    f->pud0[0]       = (uint64_t)(uintptr_t)f->pmd0 | PAGE_USER_PUD;

    /* pmd0[2] -> 4K table covering VA 0x400000..0x5fffff */
    f->pmd0[2] = (uint64_t)(uintptr_t)f->pt_4k | PAGE_USER_PUD;
    f->pt_4k[0] = x86_pte_4k_make((uint64_t)(uintptr_t)f->ro_page,
                                  PAGE_VALID | PAGE_USER);
    f->pt_4k[1] = x86_pte_4k_make((uint64_t)(uintptr_t)f->rw_page,
                                  PAGE_VALID | PAGE_USER | PAGE_WRITE);
    f->pt_4k[2] = x86_pte_4k_make((uint64_t)(uintptr_t)f->cow_page,
                                  PAGE_VALID | PAGE_USER | PAGE_COW);
    afv_cow_seed((uint64_t)(uintptr_t)f->cow_page, 2);

    /* pmd0[3] -> 2M stack huge leaf at VA 0x600000 */
    f->pmd0[3] = x86_pte_2m_make((uint64_t)(uintptr_t)f->stack_2m,
                                 PAGE_VALID | PAGE_HUGE | PAGE_USER | PAGE_WRITE);
    /* pmd0[4] -> 2M VMA_IO huge leaf at VA 0x800000 (PA 0x90000000) */
    f->pmd0[4] = x86_pte_2m_make(0x90000000ULL,
                                 PAGE_VALID | PAGE_HUGE | PAGE_USER | PAGE_WRITE);

    add_vma(&g_mm, &f->vma_ro,    0x400000ULL, 0x401000ULL, VMA_PROT_READ);
    add_vma(&g_mm, &f->vma_rw,    0x401000ULL, 0x402000ULL, VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON);
    add_vma(&g_mm, &f->vma_cow,   0x402000ULL, 0x403000ULL, VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON);
    add_vma(&g_mm, &f->vma_stack, 0x600000ULL, 0x800000ULL, VMA_PROT_READ | VMA_PROT_WRITE | VMA_ANON);
    add_vma(&g_mm, &f->vma_io,    0x800000ULL, 0xA00000ULL, VMA_PROT_READ | VMA_PROT_WRITE | VMA_IO);
}

struct afv_publish_capture {
    int calls;
    int return_rc;
    task_t *prepare_tsk;
    int prepare_rc;
    mm_t *child_mm;
    uint64_t *child_pgd;
};

static int capture_publish(void *ctx, struct arch_fork_child *child)
{
    struct afv_publish_capture *cap = (struct afv_publish_capture *)ctx;
    cap->calls++;
    if (cap->prepare_tsk) {
        cap->prepare_rc = arch_fork_prepare_child(cap->prepare_tsk, &g_parent,
                                                  &g_regs, child);
        cap->child_mm = cap->prepare_tsk->mm;
        cap->child_pgd = cap->child_mm ? cap->child_mm->pgdir : NULL;
    }
    return cap->return_rc;
}

static void test_arch_fork_clone_success_leaf_policies(void)
{
    TEST_SUITE("arch_fork_clone — private 2M/RO copies, COW shares, VMA_IO borrow, prepare_child");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    void *tsk_buf = calloc(1, STACK_SIZE);
    task_t *child_tsk = (task_t *)tsk_buf;
    thread_t child_thd;
    memset(&child_thd, 0, sizeof(child_thd));
    child_tsk->thread = &child_thd;

    struct afv_publish_capture cap = {
        .calls = 0,
        .return_rc = 0,
        .prepare_tsk = child_tsk,
        .prepare_rc = -1,
    };
    uint64_t orig_rw_pte = f.pt_4k[1];
    uint64_t orig_io_pmd = f.pmd0[4];

    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq(0, rc);
    assert_eq(1, cap.calls);
    assert_eq(0, cap.prepare_rc);
    assert_true(cap.child_mm != NULL && cap.child_mm != &g_mm);
    assert_true(cap.child_pgd != NULL && cap.child_pgd != g_mm.pgdir);
    assert_eq((uint64_t)cap.child_mm->pgdir, child_thd.cr3);
    pt_regs_t *cregs = (pt_regs_t *)((uint64_t)child_tsk + STACK_SIZE - sizeof(pt_regs_t));
    assert_eq(0ULL, cregs->rax);

    uint64_t *cpud = (uint64_t *)(uintptr_t)x86_pte_4k_pa(cap.child_pgd[0]);
    uint64_t *cpmd = (uint64_t *)(uintptr_t)x86_pte_4k_pa(cpud[0]);
    uint64_t *cpt  = (uint64_t *)(uintptr_t)x86_pte_4k_pa(cpmd[2]);

    /* 1. RO/ELF 4K leaf: private copy, no COW. */
    uint64_t cro_pa = x86_pte_4k_pa(cpt[0]);
    assert_true(cro_pa != (uint64_t)(uintptr_t)f.ro_page);
    assert_eq(0ULL, cpt[0] & PAGE_COW);
    assert_eq(0x5A, ((uint8_t *)(uintptr_t)cro_pa)[0]);

    /* 2. Writable 4K leaf: demoted to COW on both parent and child. */
    uint64_t rw_pa = (uint64_t)(uintptr_t)f.rw_page;
    assert_eq(rw_pa, x86_pte_4k_pa(f.pt_4k[1]));
    assert_eq(rw_pa, x86_pte_4k_pa(cpt[1]));
    assert_true((f.pt_4k[1] & PAGE_COW) != 0);
    assert_eq(0ULL, f.pt_4k[1] & PAGE_WRITE);
    assert_eq(f.pt_4k[1], cpt[1]);
    assert_true(f.pt_4k[1] != orig_rw_pte);
    assert_eq(2, afv_cow_refs(rw_pa));

    /* 3. Existing COW 4K leaf: shared COW ref incremented. */
    uint64_t cow_pa = (uint64_t)(uintptr_t)f.cow_page;
    assert_eq(cow_pa, x86_pte_4k_pa(cpt[2]));
    assert_true((cpt[2] & PAGE_COW) != 0);
    assert_eq(3, afv_cow_refs(cow_pa));

    /* 4. Stack 2M huge leaf: private 2M copy (not alias). */
    assert_true((cpmd[3] & PAGE_HUGE) != 0);
    uint64_t c2m_pa = x86_pte_2m_pa(cpmd[3]);
    assert_true(c2m_pa != (uint64_t)(uintptr_t)f.stack_2m);
    assert_eq(0xA5, ((uint8_t *)(uintptr_t)c2m_pa)[0]);
    assert_eq(0xA5, ((uint8_t *)(uintptr_t)c2m_pa)[PAGE_2M_SIZE - 1]);
    assert_eq(1, g_afv.alloc_2m_calls);

    /* 5. VMA_IO 2M huge leaf: borrowed without alloc. */
    assert_eq(orig_io_pmd, cpmd[4]);

    free(tsk_buf);
}

static void test_arch_fork_clone_vma_oom_before_table_work(void)
{
    TEST_SUITE("arch_fork_clone — VMA copy OOM aborts before page/COW work");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    g_afv.fail_fork_vma_copy = 1;
    struct afv_publish_capture cap = { .calls = 0, .return_rc = 0 };
    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq((int)-ENOMEM, rc);
    assert_eq(0, cap.calls);
    assert_eq(0, g_afv.alloc_4k_calls);
    assert_eq(0, g_afv.alloc_2m_calls);
    assert_eq(0, g_afv.cow_acquire_calls);
    assert_true(g_afv.vma_free_all_seq > 0);
    assert_true(g_afv.vma_free_all_seq < g_afv.vmm_free_user_map_seq);
}

static void test_arch_fork_clone_2m_oom_no_fallback(void)
{
    TEST_SUITE("arch_fork_clone — 2M OOM rolls back with no PMD/mm share fallback");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    g_afv.fail_alloc_2m = 1;
    struct afv_publish_capture cap = { .calls = 0, .return_rc = 0 };
    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq((int)-ENOMEM, rc);
    assert_eq(0, cap.calls);
    /* Existing COW ref acquired in Pass 1 for pt_4k[2] must be released on rollback. */
    assert_eq(2, afv_cow_refs((uint64_t)(uintptr_t)f.cow_page));
    assert_true(g_afv.vma_free_all_seq < g_afv.vmm_free_user_map_seq);
}

static void test_arch_fork_clone_publish_fail_restores_parent_and_cow(void)
{
    TEST_SUITE("arch_fork_clone — publish failure restores parent PTE & COW refs");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    uint64_t orig_rw_pte = f.pt_4k[1];
    struct afv_publish_capture cap = { .calls = 0, .return_rc = -EAGAIN };
    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq((int)-EAGAIN, rc);
    assert_eq(1, cap.calls);

    /* Parent writable PTE restored; existing COW refcount preserved at 2. */
    assert_eq(orig_rw_pte, f.pt_4k[1]);
    assert_eq(2, afv_cow_refs((uint64_t)(uintptr_t)f.cow_page));
    assert_true(g_afv.vma_free_all_seq < g_afv.vmm_free_user_map_seq);

    /* First-COW injection before demotion also preserves parent PTE and COW refs. */
    reset_fixture();
    setup_pt_fixture(&f);
    orig_rw_pte = f.pt_4k[1];
    g_afv.fail_test_point = SCHED_FORK_TEST_X86_FIRST_COW;
    cap.calls = 0;
    cap.return_rc = 0;
    rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq((int)-EINVAL, rc);
    assert_eq(0, cap.calls);
    assert_eq(orig_rw_pte, f.pt_4k[1]);
    assert_eq(2, afv_cow_refs((uint64_t)(uintptr_t)f.cow_page));
}

/* ── Test list ─────────────────────────────────────────────── */

TEST_LIST_BEGIN
    TEST_ENTRY_EX(test_ring3_caller_with_address_space_is_accepted, reset_fixture, NULL),
    TEST_ENTRY_EX(test_ring0_caller_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_caller_without_address_space_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_caller_without_page_table_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_parent_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_null_frame_is_rejected, reset_fixture, NULL),
    TEST_ENTRY_EX(test_arch_fork_clone_success_leaf_policies, reset_fixture, NULL),
    TEST_ENTRY_EX(test_arch_fork_clone_vma_oom_before_table_work, reset_fixture, NULL),
    TEST_ENTRY_EX(test_arch_fork_clone_2m_oom_no_fallback, reset_fixture, NULL),
    TEST_ENTRY_EX(test_arch_fork_clone_publish_fail_restores_parent_and_cow, reset_fixture, NULL),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed == 0 ? 0 : 1;
}
