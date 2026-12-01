#include <sched/task.h>
#include <sched/resource.h>
#include <sched/internal.h>
#include <percpu/percpu.h>
#include <arch/cpu.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <arch/segment.h>
#include <arch/mmu.h>
#include <core/debug.h>
#include <core/panic.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/vma.h>
#include <memory/vmm.h>
#include <arch/x86_64/pte.h>   // PAGE_* x86 hardware PTE bits (Task 14 split)
#include <memory/slab.h>
#include <fs/file.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <kernel.h>
#include <arch/x86_64/vmm.h>
#include <arch/x86_64/vma.h>
#include <arch/x86_64/user_layout.h>
#include <arch/fork.h>
#include <lib/cpumask.h>
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

// The pinned-kernel-service pre-publication channel moved to
// kernel_thread_on_cpu() in kernel/sched/kthread.c: the common
// kthread_alloc_and_publish() constructor takes the pin directly.

/* ── x86_64 arch_fork_* backend (3-step COW & safe rollback) ────────── */

#define X86_FORK_LOG_CAP 64

struct x86_fork_first_cow_entry {
    uint64_t va;
    uint64_t *parent_pte;
    uint64_t *child_pte;
    uint64_t orig_parent_pte;
    uint64_t pa;
    bool demoted;
};

struct x86_fork_first_cow_block {
    struct x86_fork_first_cow_block *next;
    size_t count;
    struct x86_fork_first_cow_entry entries[X86_FORK_LOG_CAP];
};

struct x86_fork_existing_cow_entry {
    uint64_t *child_pte;
    uint64_t pa;
};

struct x86_fork_existing_cow_block {
    struct x86_fork_existing_cow_block *next;
    size_t count;
    struct x86_fork_existing_cow_entry entries[X86_FORK_LOG_CAP];
};

struct x86_fork_shared_entry {
    uint64_t va;
    uint64_t *parent_pte;
    uint64_t *child_pte;
};

struct x86_fork_shared_block {
    struct x86_fork_shared_block *next;
    size_t count;
    struct x86_fork_shared_entry entries[X86_FORK_LOG_CAP];
};

struct arch_fork_child {
    mm_t *mm;
    uint64_t *pgd;
    pid_t parent_pid;
    struct x86_fork_first_cow_block *first_cow_head;
    struct x86_fork_first_cow_block *first_cow_tail;
    struct x86_fork_existing_cow_block *existing_cow_head;
    struct x86_fork_existing_cow_block *existing_cow_tail;
    struct x86_fork_shared_block *shared_head;
    struct x86_fork_shared_block *shared_tail;
};

#ifdef OS01_SELFTEST
static struct sched_fork_x86_shared_obs g_x86_shared_obs;

void sched_fork_test_x86_arm_shared_watch(pid_t parent_pid, uint64_t va0, uint64_t va1)
{
    __atomic_store_n(&g_x86_shared_obs.armed, false, __ATOMIC_RELEASE);
    g_x86_shared_obs.parent_pid = parent_pid;
    __atomic_store_n(&g_x86_shared_obs.paused, false, __ATOMIC_RELAXED);
    __atomic_store_n(&g_x86_shared_obs.released, false, __ATOMIC_RELAXED);
    __atomic_store_n(&g_x86_shared_obs.timed_out, false, __ATOMIC_RELAXED);
    for (int i = 0; i < 2; i++) {
        g_x86_shared_obs.slots[i].va = (i == 0) ? va0 : va1;
        g_x86_shared_obs.slots[i].pre_publish_present = false;
        g_x86_shared_obs.slots[i].pre_publish_pte = 0;
        g_x86_shared_obs.slots[i].commit_seen = false;
        g_x86_shared_obs.slots[i].commit_written = false;
        g_x86_shared_obs.slots[i].commit_pa = 0;
    }
    __atomic_store_n(&g_x86_shared_obs.armed, true, __ATOMIC_RELEASE);
}

bool sched_fork_test_x86_wait_paused(uint64_t timeout_iters)
{
    for (uint64_t i = 0; i < timeout_iters; i++) {
        if (__atomic_load_n(&g_x86_shared_obs.paused, __ATOMIC_ACQUIRE))
            return true;
        __asm__ __volatile__("pause" ::: "memory");
    }
    return false;
}

void sched_fork_test_x86_release_pause(void)
{
    __atomic_store_n(&g_x86_shared_obs.released, true, __ATOMIC_RELEASE);
}

void sched_fork_test_x86_disarm_shared(struct sched_fork_x86_shared_obs *out)
{
    __atomic_store_n(&g_x86_shared_obs.armed, false, __ATOMIC_RELEASE);
    if (out) {
        *out = g_x86_shared_obs;
        out->paused = __atomic_load_n(&g_x86_shared_obs.paused, __ATOMIC_RELAXED);
        out->released = __atomic_load_n(&g_x86_shared_obs.released, __ATOMIC_RELAXED);
        out->timed_out = __atomic_load_n(&g_x86_shared_obs.timed_out, __ATOMIC_RELAXED);
    }
    g_x86_shared_obs.parent_pid = 0;
}

static int x86_fork_test_pause_before_publish(pid_t parent_pid, uint64_t *child_pgd)
{
    if (__atomic_load_n(&g_x86_shared_obs.armed, __ATOMIC_ACQUIRE) &&
        g_x86_shared_obs.parent_pid == parent_pid) {
        for (int i = 0; i < 2; i++) {
            uint64_t va = g_x86_shared_obs.slots[i].va;
            uint64_t *pte = (va && child_pgd) ? vmm_pt_walk(child_pgd, va, 0, 0) : NULL;
            g_x86_shared_obs.slots[i].pre_publish_present = (pte != NULL);
            g_x86_shared_obs.slots[i].pre_publish_pte = pte ? *pte : 0;
        }
    }
    __atomic_store_n(&g_x86_shared_obs.paused, true, __ATOMIC_RELEASE);
    for (uint64_t iter = 0; iter < 50000000ULL; iter++) {
        if (__atomic_load_n(&g_x86_shared_obs.released, __ATOMIC_ACQUIRE))
            return 0;
        __asm__ __volatile__("pause" ::: "memory");
    }
    __atomic_store_n(&g_x86_shared_obs.timed_out, true, __ATOMIC_RELEASE);
    return -ETIMEDOUT;
}
#endif

static struct x86_fork_first_cow_entry *
x86_fork_alloc_first_cow(pid_t parent_pid, struct arch_fork_child *child)
{
    struct x86_fork_first_cow_block *blk = child->first_cow_tail;
    if (!blk || blk->count >= X86_FORK_LOG_CAP) {
        blk = (struct x86_fork_first_cow_block *)kmalloc(sizeof(*blk));
        if (!blk)
            return NULL;
        blk->next = NULL;
        blk->count = 0;
        if (child->first_cow_tail)
            child->first_cow_tail->next = blk;
        else
            child->first_cow_head = blk;
        child->first_cow_tail = blk;
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_ROLLBACK_BLOCK, 1);
#else
        (void)parent_pid;
#endif
    }
    return &blk->entries[blk->count++];
}

static struct x86_fork_existing_cow_entry *
x86_fork_reserve_existing_cow(pid_t parent_pid, struct arch_fork_child *child)
{
    struct x86_fork_existing_cow_block *blk = child->existing_cow_tail;
    if (!blk || blk->count >= X86_FORK_LOG_CAP) {
        blk = (struct x86_fork_existing_cow_block *)kmalloc(sizeof(*blk));
        if (!blk)
            return NULL;
        blk->next = NULL;
        blk->count = 0;
        if (child->existing_cow_tail)
            child->existing_cow_tail->next = blk;
        else
            child->existing_cow_head = blk;
        child->existing_cow_tail = blk;
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_ROLLBACK_BLOCK, 1);
#else
        (void)parent_pid;
#endif
    }
    return &blk->entries[blk->count];
}

static struct x86_fork_shared_entry *
x86_fork_alloc_shared_entry(pid_t parent_pid, struct arch_fork_child *child)
{
    struct x86_fork_shared_block *blk = child->shared_tail;
    if (!blk || blk->count >= X86_FORK_LOG_CAP) {
        blk = (struct x86_fork_shared_block *)kmalloc(sizeof(*blk));
        if (!blk)
            return NULL;
        blk->next = NULL;
        blk->count = 0;
        if (child->shared_tail)
            child->shared_tail->next = blk;
        else
            child->shared_head = blk;
        child->shared_tail = blk;
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_ROLLBACK_BLOCK, 1);
#else
        (void)parent_pid;
#endif
    }
    return &blk->entries[blk->count++];
}

static void x86_fork_free_logs(pid_t parent_pid, struct arch_fork_child *child)
{
    while (child->first_cow_head) {
        struct x86_fork_first_cow_block *next = child->first_cow_head->next;
        kfree(child->first_cow_head);
        child->first_cow_head = next;
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_ROLLBACK_BLOCK, -1);
#else
        (void)parent_pid;
#endif
    }
    child->first_cow_tail = NULL;

    while (child->existing_cow_head) {
        struct x86_fork_existing_cow_block *next = child->existing_cow_head->next;
        kfree(child->existing_cow_head);
        child->existing_cow_head = next;
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_ROLLBACK_BLOCK, -1);
#endif
    }
    child->existing_cow_tail = NULL;

    while (child->shared_head) {
        struct x86_fork_shared_block *next = child->shared_head->next;
        kfree(child->shared_head);
        child->shared_head = next;
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_ROLLBACK_BLOCK, -1);
#endif
    }
    child->shared_tail = NULL;
}

static void x86_fork_rollback_mm(mm_t *parent_mm, pid_t parent_pid,
                                 struct arch_fork_child *child, bool parent_locked)
{
    if (!parent_locked)
        spin_lock(&parent_mm->lock);

    bool any_demoted = false;
    for (struct x86_fork_first_cow_block *blk = child->first_cow_head;
         blk != NULL; blk = blk->next) {
        for (size_t i = 0; i < blk->count; i++) {
            struct x86_fork_first_cow_entry *e = &blk->entries[i];
            if (!e->demoted)
                continue;
            *e->parent_pte = e->orig_parent_pte;
            *e->child_pte = 0;
            bool last = false;
            pmm_cow_release(e->pa, &last);
            pmm_cow_release(e->pa, &last);
            any_demoted = true;
#ifdef OS01_SELFTEST
            sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_FIRST_COW, -1);
#endif
        }
    }
    if (any_demoted)
        flush_tlb();
    spin_unlock(&parent_mm->lock);

    for (struct x86_fork_existing_cow_block *blk = child->existing_cow_head;
         blk != NULL; blk = blk->next) {
        for (size_t i = 0; i < blk->count; i++) {
            struct x86_fork_existing_cow_entry *e = &blk->entries[i];
            *e->child_pte = 0;
            bool last = false;
            if (pmm_cow_release(e->pa, &last) == 0 && last)
                free_4k_page(e->pa);
#ifdef OS01_SELFTEST
            sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_EXISTING_COW, -1);
#endif
        }
    }

#ifdef OS01_SELFTEST
    x86_fork_test_watch_free_root(child->pgd, parent_pid);
#endif
    if (child->mm)
        vma_free_all(child->mm);
    if (child->pgd)
        vmm_free_user_map(child->pgd);
#ifdef OS01_SELFTEST
    x86_fork_test_watch_free_root(NULL, 0);
#endif
    if (child->mm) {
        kfree(child->mm);
        child->mm = NULL;
    }
    child->pgd = NULL;

    x86_fork_free_logs(parent_pid, child);
}

static int x86_fork_clone_mm(mm_t *parent_mm, pid_t parent_pid,
                             struct arch_fork_child *child)
{
    mm_t *child_mm = mm_alloc();
    uint64_t *child_pgd = (uint64_t *)vmm_alloc_map();
    if (!child_mm || !child_pgd) {
        if (child_mm)
            kfree(child_mm);
        if (child_pgd)
            kfree(child_pgd);
        return -ENOMEM;
    }
#ifdef OS01_SELFTEST
    sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_CHILD_PT, 1);
#endif

    child->mm = child_mm;
    child->pgd = child_pgd;
    child->parent_pid = parent_pid;

    spin_lock(&parent_mm->lock);

    memcpy(child_mm, parent_mm, sizeof(mm_t));
    list_init(&child_mm->vma_list);
    spin_init(&child_mm->lock);
    child_mm->pgdir = (uint64_t *)Virt_To_Phy((uint64_t)child_pgd);

    int rc = fork_vma_copy(child_mm, parent_mm);
    if (rc != 0)
        goto fail_locked;

    uint64_t *parent_pgd = (uint64_t *)Phy_To_Virt((uint64_t)parent_mm->pgdir);
    uint64_t *kernel_pgd = (uint64_t *)Phy_To_Virt((uint64_t)init_mm.pgdir);
    memcpy(&child_pgd[256], &kernel_pgd[256], 256 * sizeof(uint64_t));

    /* Pass 1: stage child page tables, private copies, borrowed leaves,
     * existing-COW refs, shared-backing reservations, and pending first-share slots. */
    for (int l4 = 0; l4 < 256; l4++) {
        uint64_t pgde = parent_pgd[l4];
        if (!(pgde & PAGE_VALID))
            continue;

        uint64_t *parent_pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));
        uint64_t *child_pud = (uint64_t *)calloc(1, PAGE_4K_SIZE);
        if (!child_pud) {
            rc = -ENOMEM;
            goto fail_locked;
        }
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_CHILD_PT, 1);
#endif
        child_pgd[l4] = Virt_To_Phy((uint64_t)child_pud) | PAGE_USER_PGD;

        for (int l3 = 0; l3 < 512; l3++) {
            uint64_t pude = parent_pud[l3];
            if (!(pude & PAGE_VALID))
                continue;

            uint64_t *parent_pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));
            uint64_t *child_pmd = (uint64_t *)calloc(1, PAGE_4K_SIZE);
            if (!child_pmd) {
                rc = -ENOMEM;
                goto fail_locked;
            }
#ifdef OS01_SELFTEST
            sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_CHILD_PT, 1);
#endif
            child_pud[l3] = Virt_To_Phy((uint64_t)child_pmd) | PAGE_USER_PUD;

            for (int l2 = 0; l2 < 512; l2++) {
                uint64_t pmde = parent_pmd[l2];
                if (!(pmde & PAGE_VALID))
                    continue;

                if (pmde & PAGE_HUGE) {
                    uint64_t vaddr_2m = ((uint64_t)l4 << 39)
                                       | ((uint64_t)l3 << 30)
                                       | ((uint64_t)l2 << 21);
                    vma_t *vm = vm_area_lookup(parent_mm, vaddr_2m);
                    if (vm && (vm->vm_flags & VMA_IO)) {
                        child_pmd[l2] = pmde;
                        continue;
                    }
                    struct Page *s = alloc_pages(ZONE_NORMAL, 1, 0);
                    if (!s) {
                        rc = -ENOMEM;
                        goto fail_locked;
                    }
#ifdef OS01_SELFTEST
                    sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_PRIVATE_2M, 1);
#endif
                    uint64_t dst = (uint64_t)Phy_To_Virt(s->phy_address);
                    uint64_t src = (uint64_t)Phy_To_Virt(x86_pte_2m_pa(pmde));
                    uint64_t sz = PAGE_2M_SIZE;
                    __asm__ __volatile__(
                        "cld\n\t"
                        "rep movsb\n\t"
                        : "+S"(src), "+D"(dst), "+c"(sz)
                        :
                        : "memory"
                    );
                    child_pmd[l2] = x86_pte_2m_make(s->phy_address,
                                                    x86_pte_2m_flags(pmde));
#ifdef OS01_SELFTEST
                    if (sched_fork_test_hit(parent_pid, SCHED_FORK_TEST_CLONE_A)) {
                        rc = -ENOMEM;
                        goto fail_locked;
                    }
#endif
                    continue;
                }

                uint64_t *parent_pte = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmde));
                uint64_t *child_pte = (uint64_t *)calloc(1, PAGE_4K_SIZE);
                if (!child_pte) {
                    rc = -ENOMEM;
                    goto fail_locked;
                }
#ifdef OS01_SELFTEST
                sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_CHILD_PT, 1);
#endif
                child_pmd[l2] = Virt_To_Phy((uint64_t)child_pte) | (pmde & 0xfff);
#ifdef OS01_SELFTEST
                if (sched_fork_test_hit(parent_pid, SCHED_FORK_TEST_CLONE_A)) {
                    rc = -ENOMEM;
                    goto fail_locked;
                }
#endif

                for (int l1 = 0; l1 < 512; l1++) {
                    uint64_t pte = parent_pte[l1];
                    if (!(pte & (PAGE_VALID | PAGE_PROTNONE)))
                        continue;

                    uint64_t vaddr = ((uint64_t)l4 << 39)
                                   | ((uint64_t)l3 << 30)
                                   | ((uint64_t)l2 << 21)
                                   | ((uint64_t)l1 << 12);
                    vma_t *vma = vm_area_lookup(parent_mm, vaddr);
                    if (vma && (vma->vm_flags & VMA_IO)) {
                        child_pte[l1] = pte;
                        continue;
                    }
                    if (vma && vma->vm_shared_backing != NULL) {
                        struct x86_fork_shared_entry *se =
                            x86_fork_alloc_shared_entry(parent_pid, child);
                        if (!se) {
                            rc = -ENOMEM;
                            goto fail_locked;
                        }
                        se->va = vaddr;
                        se->parent_pte = &parent_pte[l1];
                        se->child_pte = &child_pte[l1];
                        child_pte[l1] = 0;
                        continue;
                    }

                    if (vma && (pte & PAGE_COW)) {
                        struct x86_fork_existing_cow_entry *ec =
                            x86_fork_reserve_existing_cow(parent_pid, child);
                        if (!ec) {
                            rc = -ENOMEM;
                            goto fail_locked;
                        }
#ifdef OS01_SELFTEST
                        if (sched_fork_test_hit(parent_pid, SCHED_FORK_TEST_X86_EXISTING_COW)) {
                            rc = -EOVERFLOW;
                            goto fail_locked;
                        }
#endif
                        uint64_t pa = x86_pte_4k_pa(pte);
                        rc = pmm_cow_acquire(pa, false);
                        if (rc < 0)
                            goto fail_locked;
#ifdef OS01_SELFTEST
                        sched_fork_test_resource_delta(parent_pid,
                                                       SCHED_FORK_RES_X86_EXISTING_COW, 1);
#endif
                        ec->child_pte = &child_pte[l1];
                        ec->pa = pa;
                        child->existing_cow_tail->count++;
                        child_pte[l1] = pte;
                    } else if (vma && (vma->vm_flags & VMA_PROT_WRITE) &&
                               (pte & PAGE_WRITE)) {
                        struct x86_fork_first_cow_entry *fc =
                            x86_fork_alloc_first_cow(parent_pid, child);
                        if (!fc) {
                            rc = -ENOMEM;
                            goto fail_locked;
                        }
                        fc->va = vaddr;
                        fc->parent_pte = &parent_pte[l1];
                        fc->child_pte = &child_pte[l1];
                        fc->orig_parent_pte = pte;
                        fc->pa = x86_pte_4k_pa(pte);
                        fc->demoted = false;
                        child_pte[l1] = 0;
                    } else {
                        uint64_t new_phys = alloc_4k_page();
                        if (!new_phys) {
                            rc = -ENOMEM;
                            goto fail_locked;
                        }
#ifdef OS01_SELFTEST
                        sched_fork_test_resource_delta(parent_pid,
                                                       SCHED_FORK_RES_X86_PRIVATE_4K, 1);
#endif
                        memcpy((void *)Phy_To_Virt(new_phys),
                               (void *)Phy_To_Virt(x86_pte_4k_pa(pte)),
                               PAGE_4K_SIZE);
                        child_pte[l1] = x86_pte_4k_make(
                            new_phys, x86_pte_4k_flags(pte) & ~PAGE_COW);
                    }
                }
            }
        }
    }

    /* Pass 2: acquire first-share COW refs and demote parent PTEs. */
    bool any_demoted = false;
    for (struct x86_fork_first_cow_block *blk = child->first_cow_head;
         blk != NULL; blk = blk->next) {
        for (size_t i = 0; i < blk->count; i++) {
            struct x86_fork_first_cow_entry *fc = &blk->entries[i];
#ifdef OS01_SELFTEST
            if (sched_fork_test_hit(parent_pid, SCHED_FORK_TEST_X86_FIRST_COW)) {
                rc = -EINVAL;
                goto fail_locked;
            }
#endif
            rc = pmm_cow_acquire(fc->pa, true);
            if (rc < 0)
                goto fail_locked;
#ifdef OS01_SELFTEST
            sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_X86_FIRST_COW, 1);
#endif
            uint64_t new_pte = (fc->orig_parent_pte & ~PAGE_WRITE) | PAGE_COW;
            *fc->parent_pte = new_pte;
            *fc->child_pte = new_pte;
            fc->demoted = true;
            any_demoted = true;
        }
    }

    if (any_demoted)
        flush_tlb();
    spin_unlock(&parent_mm->lock);
    return 0;

fail_locked:
    x86_fork_rollback_mm(parent_mm, parent_pid, child, true);
    return rc;
}

int arch_fork_validate(task_t *parent, void *arch_frame)
{
    const pt_regs_t *regs = (const pt_regs_t *)arch_frame;
    if (!parent || !regs || (regs->cs & 3) != 3)
        return -EINVAL;
    if (!parent->mm || !parent->mm->pgdir)
        return -EINVAL;
    return 0;
}

int arch_fork_pick_cpu(cpumask_t *allowed_out)
{
    if (!allowed_out)
        return -EINVAL;
    if (cpumask_alloc(allowed_out) != 0)
        return -ENOMEM;
    cpumask_set_all(allowed_out);
    uint32_t target_cpu = sched_pick_cpu();
    if (target_cpu >= num_cpus) {
        cpumask_free(allowed_out);
        return -EINVAL;
    }
    return (int)target_cpu;
}

int arch_fork_clone(task_t *parent, void *arch_frame,
                    sched_fork_publish_fn publish, void *ctx)
{
    (void)arch_frame;
    if (!parent || !publish || !parent->mm || !parent->mm->pgdir)
        return -EINVAL;

    struct arch_fork_child child;
    memset(&child, 0, sizeof(child));

    int rc = x86_fork_clone_mm(parent->mm, parent->pid, &child);
    if (rc != 0)
        return rc;

#ifdef OS01_SELFTEST
    if (sched_fork_test_hit(parent->pid, SCHED_FORK_TEST_X86_BEFORE_PUBLISH)) {
        rc = x86_fork_test_pause_before_publish(parent->pid, child.pgd);
        if (rc != 0) {
            x86_fork_rollback_mm(parent->mm, parent->pid, &child, false);
            return rc;
        }
    }
#endif

    rc = publish(ctx, &child);
    if (rc != 0) {
        x86_fork_rollback_mm(parent->mm, parent->pid, &child, false);
        return rc;
    }

    x86_fork_free_logs(parent->pid, &child);
    return 0;
}

int arch_fork_prepare_child(task_t *tsk, task_t *parent,
                            void *arch_frame, struct arch_fork_child *child)
{
    if (!tsk || !parent || !arch_frame || !child || !child->mm)
        return -EINVAL;

    void *fpu = fpu_area_alloc();
    if (!fpu)
        return -ENOMEM;
#ifdef OS01_SELFTEST
    sched_fork_test_resource_delta(parent->pid, SCHED_FORK_RES_X86_FPU, 1);
#endif
    tsk->fpu_save = fpu;

    tsk->flags &= ~PF_KTHREAD;
    tsk->addr_limit = X86_USER_ADDR_LIMIT;
    tsk->mm = child->mm;
    tsk->thread->cr3 = (uint64_t)child->mm->pgdir;

    pt_regs_t *child_regs = (pt_regs_t *)((uint64_t)tsk + STACK_SIZE - sizeof(pt_regs_t));
    memcpy(child_regs, (const pt_regs_t *)arch_frame, sizeof(pt_regs_t));
    child_regs->rax = 0;

    tsk->thread->rsp0 = (uint64_t)tsk + STACK_SIZE;
    x86_snapshot_user_fs(tsk->thread);
    tsk->thread->gs = KERNEL_DS;
    arch_task_prepare_user_entry(tsk, child_regs);
    task_comm_inherit(tsk, parent);

    return 0;
}

void arch_fork_commit_child(task_t *tsk, struct arch_fork_child *child)
{
    (void)tsk;
    if (!child)
        return;

#ifdef OS01_SELFTEST
    bool watch = __atomic_load_n(&g_x86_shared_obs.armed, __ATOMIC_ACQUIRE) &&
                 child->parent_pid == g_x86_shared_obs.parent_pid;
#endif

    for (struct x86_fork_shared_block *blk = child->shared_head;
         blk != NULL; blk = blk->next) {
        for (size_t i = 0; i < blk->count; i++) {
            struct x86_fork_shared_entry *se = &blk->entries[i];
            uint64_t pte = __atomic_load_n(se->parent_pte, __ATOMIC_ACQUIRE);
            bool written = false;
            if (pte & (PAGE_VALID | PAGE_PROTNONE)) {
                *se->child_pte = pte;
                written = true;
            } else {
                *se->child_pte = 0;
            }
#ifdef OS01_SELFTEST
            if (watch) {
                for (int s = 0; s < 2; s++) {
                    if (g_x86_shared_obs.slots[s].va == se->va) {
                        g_x86_shared_obs.slots[s].commit_seen = true;
                        g_x86_shared_obs.slots[s].commit_written = written;
                        g_x86_shared_obs.slots[s].commit_pa =
                            written ? x86_pte_4k_pa(pte) : 0;
                    }
                }
            }
#else
            (void)written;
#endif
        }
    }
}

void arch_fork_discard_child(task_t *tsk, struct arch_fork_child *child)
{
    if (!tsk)
        return;
    if (tsk->fpu_save) {
#ifdef OS01_SELFTEST
        pid_t pid = child ? child->parent_pid : (tsk->parent ? tsk->parent->pid : 0);
        if (pid > 0)
            sched_fork_test_resource_delta(pid, SCHED_FORK_RES_X86_FPU, -1);
#else
        (void)child;
#endif
        kfree(tsk->fpu_save);
        tsk->fpu_save = NULL;
    }
    tsk->mm = NULL;
    if (tsk->thread)
        tsk->thread->cr3 = 0;
}
