/* @os01-test
 * id: test_arch_fork_validate
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: arch-fork-validate
 * framework: none
 * isolation: none
 * scenarios: [sched.fork.arch_validate]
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
#include <arch/process.h>
#include <arch/x86_64/regs.h>
#include <arch/x86_64/pte.h>
#include <arch/x86_64/vma.h>
#include <memory/vma.h>
#include <memory/vm_area.h>
#include <memory/pmm.h>
#include <memory/user_resident.h>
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

/* The VA of the product-stack 4 KiB leaf added to the fork fixture. */
#define AFV_STACK4K_VA 0x200000ULL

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
    uint64_t *pt_stack; /* covers VA [0x200000, 0x400000) -> pmd0[1] */
    void *ro_page;
    void *rw_page;
    void *cow_page;
    void *stack_2m;
    void *stack_4k; /* one product-stack leaf: eager 4 KiB RW/NX */
    vma_t vma_ro;
    vma_t vma_rw;
    vma_t vma_cow;
    vma_t vma_stack;
    vma_t vma_stack4k;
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
    f->pt_stack   = (uint64_t *)alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0);
    f->ro_page    = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0x5A);
    f->rw_page    = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0x3C);
    f->cow_page   = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0x7E);
    f->stack_2m   = alloc_aligned_buf(PAGE_2M_SIZE, PAGE_2M_SIZE, 0xA5);
    f->stack_4k   = alloc_aligned_buf(PAGE_4K_SIZE, PAGE_4K_SIZE, 0xC3);

    init_mm.pgdir = f->kernel_pgd;
    g_mm.pgdir = f->parent_pgd;

    f->parent_pgd[0] = (uint64_t)(uintptr_t)f->pud0 | PAGE_USER_PGD;
    f->pud0[0]       = (uint64_t)(uintptr_t)f->pmd0 | PAGE_USER_PUD;

    /* pmd0[1] -> 4K table covering VA 0x200000..0x3fffff.  Its first
     * slot holds ONE product-stack leaf: the migrated x86_64 stack is
     * 512 eager 4 KiB RW/NX leaves, never a 2 MiB PMD leaf.  It sits at
     * a LOWER l2 index than pt_4k so the fork passes stage and demote
     * it before every other writable leaf. */
    f->pmd0[1] = (uint64_t)(uintptr_t)f->pt_stack | PAGE_USER_PUD;
    f->pt_stack[0] = x86_pte_4k_make((uint64_t)(uintptr_t)f->stack_4k,
                                     PAGE_VALID | PAGE_USER | PAGE_WRITE |
                                     PAGE_NO_EXEC);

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
    add_vma(&g_mm, &f->vma_stack4k, AFV_STACK4K_VA, AFV_STACK4K_VA + PAGE_4K_SIZE,
            VMA_STACK | VMA_ANON | VMA_PROT_READ | VMA_PROT_WRITE);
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

/* ── Product-stack 4 KiB leaf: COW share, rollback, last reference ── */

static void afv_child_stack_tables(uint64_t *child_pgd, uint64_t **pmd_out,
                                   uint64_t **pt_stack_out)
{
    uint64_t *cpud = (uint64_t *)(uintptr_t)x86_pte_4k_pa(child_pgd[0]);
    uint64_t *cpmd = (uint64_t *)(uintptr_t)x86_pte_4k_pa(cpud[0]);
    *pmd_out = cpmd;
    *pt_stack_out = (uint64_t *)(uintptr_t)x86_pte_4k_pa(cpmd[1]);
}

static void test_stack_4k_leaf_shares_then_second_fork_adds_one(void)
{
    TEST_SUITE("arch_fork_clone — VMA_STACK 4K leaf: 0 → 2 shared, second fork adds one");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    uint64_t stack_pa = (uint64_t)(uintptr_t)f.stack_4k;
    uint64_t orig_pte = f.pt_stack[0];
    assert_eq(stack_pa, x86_pte_4k_pa(orig_pte));
    assert_true((orig_pte & PAGE_WRITE) != 0);
    assert_eq(0ULL, orig_pte & PAGE_COW);
    assert_eq(0ULL, f.pmd0[1] & PAGE_HUGE);
    /* 父原独占：还没有任何 COW 引用。 */
    assert_eq(0, afv_cow_refs(stack_pa));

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
    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq(0, rc);
    assert_eq(1, cap.calls);
    assert_eq(0, cap.prepare_rc);
    assert_true(cap.child_pgd != NULL);
    if (!cap.child_pgd || !cap.child_mm) {
        free(tsk_buf);
        return;
    }

    uint64_t *cpmd = NULL;
    uint64_t *cpt_stack = NULL;
    afv_child_stack_tables(cap.child_pgd, &cpmd, &cpt_stack);
    if (!cpmd || !cpt_stack) {
        free(tsk_buf);
        return;
    }

    /* PMD 非大页：产品栈是 4 KiB 驻留叶。 */
    assert_eq(0ULL, cpmd[1] & PAGE_HUGE);
    /* 父子映射同一 PA，双方都是 COW 只读。 */
    assert_eq(stack_pa, x86_pte_4k_pa(f.pt_stack[0]));
    assert_eq(stack_pa, x86_pte_4k_pa(cpt_stack[0]));
    assert_eq(f.pt_stack[0], cpt_stack[0]);
    assert_true((f.pt_stack[0] & PAGE_COW) != 0);
    assert_eq(0ULL, f.pt_stack[0] & PAGE_WRITE);
    assert_true(f.pt_stack[0] != orig_pte);
    /* 父原独占 0 → 2 共享。 */
    assert_eq(2, afv_cow_refs(stack_pa));

    /* 同 VA 的子 VMA 仍是显式栈节点。 */
    vma_t *cv = vm_area_lookup(cap.child_mm, AFV_STACK4K_VA);
    assert_not_null(cv);
    if (cv) {
        assert_true((cv->vm_flags & VMA_STACK) != 0);
        assert_true((cv->vm_flags & VMA_PROT_WRITE) != 0);
    }

    /* 第二次 fork：既有 COW 只加一份引用，父 PTE 不再变化。 */
    uint64_t demoted_pte = f.pt_stack[0];
    struct afv_publish_capture cap2 = {
        .calls = 0,
        .return_rc = 0,
        .prepare_tsk = child_tsk,
        .prepare_rc = -1,
    };
    rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap2);
    assert_eq(0, rc);
    assert_eq(1, cap2.calls);
    assert_true(cap2.child_pgd != NULL);
    if (!cap2.child_pgd) {
        free(tsk_buf);
        return;
    }
    uint64_t *cpmd2 = NULL;
    uint64_t *cpt_stack2 = NULL;
    afv_child_stack_tables(cap2.child_pgd, &cpmd2, &cpt_stack2);
    if (!cpmd2 || !cpt_stack2) {
        free(tsk_buf);
        return;
    }
    assert_eq(0ULL, cpmd2[1] & PAGE_HUGE);
    assert_eq(demoted_pte, f.pt_stack[0]);
    assert_eq(stack_pa, x86_pte_4k_pa(cpt_stack2[0]));
    assert_eq(f.pt_stack[0], cpt_stack2[0]);
    assert_eq(3, afv_cow_refs(stack_pa));

    free(tsk_buf);
}

static void test_stack_4k_cow_acquire_failure_restores_parent(void)
{
    TEST_SUITE("arch_fork_clone — child COW acquire failure restores the stack leaf");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    uint64_t stack_pa = (uint64_t)(uintptr_t)f.stack_4k;
    uint64_t orig_pte = f.pt_stack[0];
    memset(f.stack_4k, 0xC3, PAGE_4K_SIZE);

    /* Acquire #1 is the pre-existing COW leaf, #2 is the stack leaf (it
     * demotes), #3 is the RW leaf — fail #3 so the rollback has to undo
     * a demotion that already happened. */
    g_afv.fail_cow_acquire = 3;

    struct afv_publish_capture cap = { .calls = 0, .return_rc = 0 };
    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq((int)-ENOMEM, rc);
    assert_eq(0, cap.calls);
    /* 恰好三次 acquire 尝试，且栈页那一次成功了：它确实先被降权，
     * 回滚必须把它恢复回来（否则本用例就是空过）。 */
    assert_eq(3, g_afv.cow_acquire_calls);
    assert_eq(1, afv_cow_acquires(stack_pa));

    /* 父的原 PTE / PA / ref / 数据全部恢复。 */
    assert_eq(orig_pte, f.pt_stack[0]);
    assert_eq(stack_pa, x86_pte_4k_pa(f.pt_stack[0]));
    assert_true((f.pt_stack[0] & PAGE_WRITE) != 0);
    assert_eq(0ULL, f.pt_stack[0] & PAGE_COW);
    assert_eq(0, afv_cow_refs(stack_pa));
    assert_eq(0xC3, ((uint8_t *)f.stack_4k)[0]);
    assert_eq(0xC3, ((uint8_t *)f.stack_4k)[PAGE_4K_SIZE - 1]);
    /* 无 child 资源残留：栈 PA 从未被释放，子根先于子元数据回收。 */
    assert_eq(0, g_afv.free_4k_calls);
    assert_true(g_afv.vma_free_all_seq > 0);
    assert_true(g_afv.vma_free_all_seq < g_afv.vmm_free_user_map_seq);
}

static void test_stack_4k_publish_failure_restores_parent(void)
{
    TEST_SUITE("arch_fork_clone — publish failure after demotion restores the stack leaf");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    uint64_t stack_pa = (uint64_t)(uintptr_t)f.stack_4k;
    uint64_t orig_pte = f.pt_stack[0];
    memset(f.stack_4k, 0xC3, PAGE_4K_SIZE);

    struct afv_publish_capture cap = { .calls = 0, .return_rc = -EAGAIN };
    int rc = arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap);
    assert_eq((int)-EAGAIN, rc);
    assert_eq(1, cap.calls);

    assert_eq(orig_pte, f.pt_stack[0]);
    assert_eq(stack_pa, x86_pte_4k_pa(f.pt_stack[0]));
    assert_true((f.pt_stack[0] & PAGE_WRITE) != 0);
    assert_eq(0ULL, f.pt_stack[0] & PAGE_COW);
    assert_eq(0, afv_cow_refs(stack_pa));
    assert_eq(0xC3, ((uint8_t *)f.stack_4k)[0]);
    assert_eq(0xC3, ((uint8_t *)f.stack_4k)[PAGE_4K_SIZE - 1]);
    assert_eq(0, g_afv.free_4k_calls);
    assert_true(g_afv.vma_free_all_seq > 0);
    assert_true(g_afv.vma_free_all_seq < g_afv.vmm_free_user_map_seq);
}

static void test_stack_page_released_only_on_last_reference(void)
{
    TEST_SUITE("fork remaining holder — a shared stack PA is freed only by the last reference");
    struct afv_pt_fixture f;
    setup_pt_fixture(&f);

    uint64_t stack_pa = (uint64_t)(uintptr_t)f.stack_4k;
    memset(f.stack_4k, 0xC3, PAGE_4K_SIZE);

    struct afv_publish_capture cap = { .calls = 0, .return_rc = 0 };
    assert_eq(0, arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap));
    struct afv_publish_capture cap2 = { .calls = 0, .return_rc = 0 };
    assert_eq(0, arch_fork_clone(&g_parent, &g_regs, capture_publish, &cap2));
    assert_eq(3, afv_cow_refs(stack_pa));

    int frees_before = g_afv.free_4k_calls;
    for (int holders = 3; holders >= 1; holders--) {
        struct user_resident_leaf leaf = {
            .va = AFV_STACK4K_VA,
            .pa = stack_pa,
            .span = USER_RESIDENT_SPAN_4K,
            .state = USER_RESIDENT_PRESENT,
            .owner = USER_RESIDENT_COW,
        };
        assert_eq(0, user_resident_release(&leaf, NULL));
        assert_eq(holders - 1, afv_cow_refs(stack_pa));
        if (holders > 1) {
            /* 仍有持有者：单份引用归还，PA 与内容都不变。 */
            assert_eq(frees_before, g_afv.free_4k_calls);
            assert_eq(0xC3, ((uint8_t *)f.stack_4k)[0]);
            assert_eq(0xC3, ((uint8_t *)f.stack_4k)[PAGE_4K_SIZE - 1]);
        }
    }
    /* 只有末引用才真正释放 PA。 */
    assert_eq(frees_before + 1, g_afv.free_4k_calls);
}

/* ── Test list ─────────────────────────────────────────────── */

HOST_CASE(arch_fork_validate, test_ring3_caller_with_address_space_is_accepted, reset_fixture, test_ring3_caller_with_address_space_is_accepted, NULL);
HOST_CASE(arch_fork_validate, test_ring0_caller_is_rejected, reset_fixture, test_ring0_caller_is_rejected, NULL);
HOST_CASE(arch_fork_validate, test_caller_without_address_space_is_rejected, reset_fixture, test_caller_without_address_space_is_rejected, NULL);
HOST_CASE(arch_fork_validate, test_caller_without_page_table_is_rejected, reset_fixture, test_caller_without_page_table_is_rejected, NULL);
HOST_CASE(arch_fork_validate, test_null_parent_is_rejected, reset_fixture, test_null_parent_is_rejected, NULL);
HOST_CASE(arch_fork_validate, test_null_frame_is_rejected, reset_fixture, test_null_frame_is_rejected, NULL);
HOST_CASE(arch_fork_validate, test_arch_fork_clone_success_leaf_policies, reset_fixture, test_arch_fork_clone_success_leaf_policies, NULL);
HOST_CASE(arch_fork_validate, test_arch_fork_clone_vma_oom_before_table_work, reset_fixture, test_arch_fork_clone_vma_oom_before_table_work, NULL);
HOST_CASE(arch_fork_validate, test_arch_fork_clone_2m_oom_no_fallback, reset_fixture, test_arch_fork_clone_2m_oom_no_fallback, NULL);
HOST_CASE(arch_fork_validate, test_arch_fork_clone_publish_fail_restores_parent_and_cow, reset_fixture, test_arch_fork_clone_publish_fail_restores_parent_and_cow, NULL);
HOST_CASE(arch_fork_validate, test_stack_4k_leaf_shares_then_second_fork_adds_one, reset_fixture, test_stack_4k_leaf_shares_then_second_fork_adds_one, NULL);
HOST_CASE(arch_fork_validate, test_stack_4k_cow_acquire_failure_restores_parent, reset_fixture, test_stack_4k_cow_acquire_failure_restores_parent, NULL);
HOST_CASE(arch_fork_validate, test_stack_4k_publish_failure_restores_parent, reset_fixture, test_stack_4k_publish_failure_restores_parent, NULL);
HOST_CASE(arch_fork_validate, test_stack_page_released_only_on_last_reference, reset_fixture, test_stack_page_released_only_on_last_reference, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
