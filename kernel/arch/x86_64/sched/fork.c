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

// The pinned-kernel-service pre-publication channel moved to
// kernel_thread_on_cpu() in kernel/sched/kthread.c: the common
// kthread_alloc_and_publish() constructor takes the pin directly.

// ── fork_mm_copy — create private address space for fork child ─
// Builds a new PGD with private copies of all user pages.
//
// Task 6 contract (docs/.../2026-10-01-user-heap-elf-isolation-
// design.md §6):
//   - Child 4 KiB ELF leaves and read-only non-VMA_IO leaves
//     receive PRIVATE physical pages (alloc + memcpy).
//   - Writable VMA leaves use COW (parent PTE → R/O+COW; both
//     parent and child hold a ref on the shared phys).
//   - The stack (USER_STACK_BASE 2 MiB huge page) retains its
//     eager huge-page copy.
//   - All child page-table and leaf-phys allocations are STAGED
//     BEFORE any parent PTE mutation.  Parent mutations happen
//     in a bounded no-failure phase (pass 2).  If staging
//     fails, roll back and return NULL — do NOT mutate parent.
//   - On success, tlb_shootdown() flushes affected TLBs.
//
// The placeholder convention is used to mark writable leaves
// pending pass-2 mutation: child_pte = PAGE_VALID (= 1) means
// "writable leaf, mutating parent + adding COW refs in pass 2".
// A real RO leaf has phys bits set; a VMA_IO shared leaf has the
// parent's full PTE (with the MMIO phys); a fork-of-fork COW
// leaf has the parent's full PTE.  Only the placeholder is
// == PAGE_VALID, so pass 2 walks the child pgd, finds these
// placeholders, and mutates the corresponding parent PTE +
// bumps the COW refcount.
static mm_t *fork_mm_copy(mm_t *parent_mm, uint64_t *cr3_out)
{
    mm_t *child_mm = mm_alloc();
    uint64_t *child_pgd = (uint64_t *)vmm_alloc_map();
    if (!child_mm || !child_pgd) {
        if (child_mm) kfree(child_mm);
        if (child_pgd) kfree(child_pgd);
        if (cr3_out) *cr3_out = 0;
        return NULL;
    }

    /* Unmap/TLB ownership plan Task 1: every failable metadata phase
     * runs BEFORE any leaf work or parent PTE mutation.  Explicit
     * layout-field copy first, then the full VMA metadata copy — a
     * failure here leaves the child root unpublished and the caller
     * only sees NULL.  Copying the VMAs first also guarantees the
     * child's device (VMA_IO) leaves always have VMA metadata by
     * the time the child root is published. */
    memcpy(child_mm, parent_mm, sizeof(mm_t));
    list_init(&child_mm->vma_list);
    spin_init(&child_mm->lock);
    if (fork_vma_copy(child_mm, parent_mm) != 0) {
        kfree(child_mm);
        kfree(child_pgd);
        if (cr3_out) *cr3_out = 0;
        return NULL;
    }

    uint64_t *parent_pgd = (uint64_t *)Phy_To_Virt((uint64_t)parent_mm->pgdir);
    uint64_t *kernel_pgd = (uint64_t *)Phy_To_Virt((uint64_t)init_mm.pgdir);

    memcpy(&child_pgd[256], &kernel_pgd[256], 256 * sizeof(uint64_t));

    /* ── Pass 1 (fail-able): stage child page tables, leaf phys
     * for RO leaves, and huge copies.  No parent PTE mutation. */
    for (int l4 = 0; l4 < 256; l4++) {
        uint64_t pgde = parent_pgd[l4];
        if (!(pgde & PAGE_VALID)) continue;

        uint64_t *parent_pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));
        uint64_t *child_pud  = (uint64_t *)calloc(1, PAGE_4K_SIZE);
        if (!child_pud) goto fail;
        child_pgd[l4] = Virt_To_Phy((uint64_t)child_pud) | PAGE_USER_PGD;

        for (int l3 = 0; l3 < 512; l3++) {
            uint64_t pude = parent_pud[l3];
            if (!(pude & PAGE_VALID)) continue;

            uint64_t *parent_pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));
            uint64_t *child_pmd  = (uint64_t *)calloc(1, PAGE_4K_SIZE);
            if (!child_pmd) goto fail;
            child_pud[l3] = Virt_To_Phy((uint64_t)child_pmd) | PAGE_USER_PUD;

            for (int l2 = 0; l2 < 512; l2++) {
                uint64_t pmde = parent_pmd[l2];
                if (!(pmde & PAGE_VALID)) continue;

                if (pmde & PAGE_HUGE) {
                    /* Huge page: eager 2 MiB copy.  Inline asm is
                     * used instead of memcpy because the kernel's
                     * libk memcpy has a bug with 2MB copies
                     * (CR2=0x8).  VMA_IO huge pages are shared
                     * directly (no copy). */
                    uint64_t vaddr_2m = ((uint64_t)l4 << 39)
                                       | ((uint64_t)l3 << 30)
                                       | ((uint64_t)l2 << 21);
                    vma_t *vm = vm_area_lookup(parent_mm, vaddr_2m);
                    if (vm && (vm->vm_flags & VMA_IO)) {
                        child_pmd[l2] = pmde;
                        continue;
                    }
                    struct Page *s = alloc_pages(ZONE_NORMAL, 1, 0);
                    if (!s) goto fail;
                    uint64_t dst = (uint64_t)Phy_To_Virt(s->phy_address);
                    /* x86_pte_2m_pa extracts the PA at 2 MiB granularity,
                     * so NX (bit 63) never reaches Phy_To_Virt. */
                    uint64_t src = (uint64_t)Phy_To_Virt(
                        x86_pte_2m_pa(pmde));
                    uint64_t sz  = PAGE_2M_SIZE;
                    __asm__ __volatile__(
                        "cld\n\t"
                        "rep movsb\n\t"
                        : "+S"(src), "+D"(dst), "+c"(sz)
                        :
                        : "memory"
                    );
                    child_pmd[l2] = x86_pte_2m_make(s->phy_address,
                                                    x86_pte_2m_flags(pmde));
                    continue;
                }

                /* 4 KiB PTE table path. */
                uint64_t *parent_pte =
                    (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmde));
                uint64_t *child_pte =
                    (uint64_t *)calloc(1, PAGE_4K_SIZE);
                if (!child_pte) goto fail;
                child_pmd[l2] = Virt_To_Phy((uint64_t)child_pte)
                               | (pmde & 0xfff);

                for (int l1 = 0; l1 < 512; l1++) {
                    uint64_t pte = parent_pte[l1];
                    if (!(pte & (PAGE_VALID | PAGE_PROTNONE)))
                        continue;

                    uint64_t vaddr = ((uint64_t)l4 << 39)
                                   | ((uint64_t)l3 << 30)
                                   | ((uint64_t)l2 << 21)
                                   | ((uint64_t)l1 << 12);
                    vma_t *vma = vm_area_lookup(parent_mm, vaddr);
                    if (vma && ((vma->vm_flags & VMA_IO) ||
                                vma->vm_shared_backing != NULL)) {
                        /* MMIO / inode MAP_SHARED: share parent's phys
                         * directly (no COW, no copy).  Pass 2 must not
                         * touch this leaf. */
                        child_pte[l1] = pte;
                        continue;
                    }

                    /* Check PAGE_COW before PAGE_WRITE — a COW
                     * page has R/W=0 and must not be misclassified
                     * as plain read-only. */
                    if (vma && (pte & PAGE_COW)) {
                        /* Already COW-shared (fork-of-fork):
                         * add a ref for the child, share the PTE. */
                        page_cow_get(x86_pte_4k_pa(pte));
                        child_pte[l1] = pte;
                    } else if (vma && (vma->vm_flags & VMA_PROT_WRITE) &&
                               (pte & PAGE_WRITE)) {
                        /* Writable VMA: stage COW; commit in pass 2.
                         * The placeholder (PAGE_VALID only) is
                         * unique to writable leaves awaiting
                         * pass-2 mutation — pass 2 finds it and
                         * bumps the parent's refcount. */
                        child_pte[l1] = PAGE_VALID;
                    } else {
                        /* All non-VMA ELF leaves, plus read-only /
                         * PROT_NONE VMA leaves:
                         * alloc a fresh 4 KiB leaf and copy the
                         * parent's contents.  No COW ref — the
                         * child owns its phys outright. */
                        uint64_t new_phys = alloc_4k_page();
                        if (!new_phys) goto fail;
                        memcpy((void *)Phy_To_Virt(new_phys),
                               (void *)Phy_To_Virt(x86_pte_4k_pa(pte)),
                               PAGE_4K_SIZE);
                        /* Preserve flags (NX included) except PAGE_COW
                         * (the new phys has no COW reference). */
                        child_pte[l1] = x86_pte_4k_make(
                            new_phys, x86_pte_4k_flags(pte) & ~PAGE_COW);
                    }
                }
            }
        }
    }

    /* ── Pass 2 (no-fail): commit parent PTE changes for
     * writable leaves.  Bounded: no allocation, no copy. */
    for (int l4 = 0; l4 < 256; l4++) {
        uint64_t cpgde = child_pgd[l4];
        if (!(cpgde & PAGE_VALID)) continue;
        uint64_t *child_pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(cpgde));
        uint64_t *parent_pud =
            (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(parent_pgd[l4]));

        for (int l3 = 0; l3 < 512; l3++) {
            uint64_t cpude = child_pud[l3];
            if (!(cpude & PAGE_VALID)) continue;
            uint64_t *child_pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(cpude));
            uint64_t *parent_pmd =
                (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(parent_pud[l3]));

            for (int l2 = 0; l2 < 512; l2++) {
                uint64_t cpmde = child_pmd[l2];
                if (!(cpmde & PAGE_VALID)) continue;
                if (cpmde & PAGE_HUGE) continue;

                uint64_t *child_pte =
                    (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(cpmde));
                uint64_t *parent_pte =
                    (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(parent_pmd[l2]));

                for (int l1 = 0; l1 < 512; l1++) {
                    /* Placeholder = PAGE_VALID only.  Any other
                     * PTE (real RO/COW/VMIO fork-of-fork) is
                     * already settled by pass 1. */
                    if (child_pte[l1] != PAGE_VALID) continue;
                    uint64_t ppte = parent_pte[l1];
                    uint64_t paddr = x86_pte_4k_pa(ppte);
                    /* Bump refcount twice: parent keeps one ref
                     * (its PTE still owns the phys) and child
                     * gets one ref (its PTE will own it too). */
                    page_cow_get(paddr);
                    page_cow_get(paddr);
                    ppte &= ~PAGE_WRITE;
                    ppte |= PAGE_COW;
                    parent_pte[l1] = ppte;
                    child_pte[l1] = ppte;
                }
            }
        }
    }

    /* Layout fields and VMA metadata were copied (and the VMA list
     * built) at the top, before any leaf work.  Only the root
     * pointer is published here. */
    child_mm->pgdir = (uint64_t *)Virt_To_Phy((uint64_t)child_pgd);
    *cr3_out = (uint64_t)child_mm->pgdir;

    /* Local CR3 reload: the parent's in-memory PTEs were modified
     * (R/W → R/O+COW) and the parent root is single-task owned —
     * it is active on THIS CPU only, so a local reload is the
     * complete sync (unmap/TLB ownership plan; no IPI wait). */
    flush_tlb();

    return child_mm;

fail:
    /* Roll back.  Walk the partial child pgd and free every
     * allocation we made in pass 1:
     *   - 4 KiB child PTE tables (calloc'd)  → kfree
     *   - 4 KiB child leaves (alloc_4k_page'd) → free_4k_page
     *   - 2 MiB child huge copies (alloc_pages'd) → free_pages
     * Skip VMA_IO shared leaves (parent's MMIO phys — not ours).
     * Skip placeholders (PAGE_VALID only — no phys).  No parent
     * PTE was mutated, so nothing to undo there. */
    if (child_pgd) {
        for (int l4 = 0; l4 < 256; l4++) {
            uint64_t pgde = child_pgd[l4];
            if (!(pgde & PAGE_VALID)) continue;
            uint64_t *pud = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pgde));
            for (int l3 = 0; l3 < 512; l3++) {
                uint64_t pude = pud[l3];
                if (!(pude & PAGE_VALID)) continue;
                uint64_t *pmd = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pude));
                for (int l2 = 0; l2 < 512; l2++) {
                    uint64_t pmde = pmd[l2];
                    if (!(pmde & PAGE_VALID)) continue;
                    if (pmde & PAGE_HUGE) {
                        /* Bug A1 fix: the huge-page branch may
                         * share the parent's MMIO PMD for VMA_IO
                         * VAs (pass 1, task.c ~ line 2041) — in
                         * that case child_pmd[l2] == parent's PMD
                         * and the phys is the parent's MMIO phys,
                         * never ours to free.  Check the parent's
                         * 2 MiB VA against vm_area_lookup (same lookup
                         * pattern pass 1 uses) and skip the
                         * free_pages for VMA_IO. */
                        uint64_t vaddr_2m = ((uint64_t)l4 << 39)
                                           | ((uint64_t)l3 << 30)
                                           | ((uint64_t)l2 << 21);
                        vma_t *vm = vm_area_lookup(parent_mm, vaddr_2m);
                        if (vm && (vm->vm_flags & VMA_IO)) {
                            /* Shared MMIO PMD — not ours. */
                        } else {
                            uint64_t phys = x86_pte_2m_pa(pmde);
                            struct Page *p = Phy_to_2M_Page(phys);
                            free_pages(p, 1);
                        }
                    } else {
                        uint64_t *pt = (uint64_t *)Phy_To_Virt(x86_pte_4k_pa(pmde));
                        for (int l1 = 0; l1 < 512; l1++) {
                            uint64_t pte = pt[l1];
                            uint64_t vaddr = ((uint64_t)l4 << 39)
                                           | ((uint64_t)l3 << 30)
                                           | ((uint64_t)l2 << 21)
                                           | ((uint64_t)l1 << 12);
                            vma_t *vma = vm_area_lookup(parent_mm, vaddr);
                            int is_vmio = (vma &&
                                           (vma->vm_flags & VMA_IO));
                            int is_placeholder = (pte == PAGE_VALID);
                            int is_cow = !!(pte & PAGE_COW);
                            /* Free / put only what we touched in
                             * pass 1:
                             *   - RO leaves (privet): free_4k_page
                             *     a fresh 4 KiB phys we allocated.
                             *   - VMIO shared: skip — parent's
                             *     MMIO phys, never ours.
                             *   - Placeholder: skip — pass 2 has
                             *     not run, no phys to free.
                             *   - Bug A2 fix: COW (fork-of-fork
                             *     already-shared) — pass 1 did
                             *     page_cow_get to add a child
                             *     ref; balance it with page_cow_put.
                             *     The shared phys stays alive for
                             *     parent + any other siblings. */
                            if ((pte & (PAGE_VALID | PAGE_PROTNONE)) &&
                                x86_pte_4k_pa(pte) &&
                                !is_placeholder &&
                                !is_vmio) {
                                if (is_cow) {
                                    page_cow_put(x86_pte_4k_pa(pte));
                                } else {
                                    free_4k_page(x86_pte_4k_pa(pte));
                                }
                            }
                        }
                        kfree(pt);
                    }
                }
                kfree(pmd);
            }
            kfree(pud);
        }
        kfree(child_pgd);
    }
    if (child_mm) {
        /* Leaf rollback above handled the page tables; the child's
         * VMA metadata is destroyed separately: unlink, drop the
         * copied file references, free the nodes. */
        while (child_mm->vma_list.next != &child_mm->vma_list) {
            vma_t *v = container_of(child_mm->vma_list.next, vma_t, list);
            x86_vma_destroy_node(v);
        }
        kfree(child_mm);
    }
    if (cr3_out)  *cr3_out = 0;
    return NULL;
}

// ── do_fork ──────────────────────────────────────────────
uint64_t do_fork(pt_regs_t *regs, uint64_t clone_flags __attribute__((unused)),
                 uint64_t stack_start __attribute__((unused)),
                 uint64_t stack_size __attribute__((unused)))
{
    void *raw_alloc = malloc(sizeof(union task_union) + STACK_SIZE);
    task_t *tsk = (task_t *)(((uint64_t)raw_alloc + STACK_SIZE - 1) & ~(STACK_SIZE - 1));
    thread_t *thd = (thread_t *)malloc(sizeof(thread_t));

    if (!raw_alloc || !thd) {
        if (raw_alloc) kfree(raw_alloc);
        if (thd) kfree(thd);
        return -ENOMEM;
    }

    memset(tsk, 0, sizeof(task_t));
    memset(thd, 0, sizeof(thread_t));

    // Monitor plan Task 2/4 (spec §2.1/§5.1): a child never inherits the
    // parent's real runtime.  task_identity_init also assigns the child's
    // own birth_id + start_ns BEFORE publication and zeroes runtime_ticks
    // explicitly, so any future switch to a struct-copy fork path cannot
    // silently reintroduce inheritance.  comm is copied from the parent
    // under task_list_lock, together with the list insert below.
    task_identity_init(tsk, NULL);
    itimer_task_init(tsk);

    // ── Selective field initialization (NOT *tsk = *current) ──
    // The shallow struct copy was the root cause of the CR2=0x8
    // page fault: it copied stale list nodes (wait_list, io_wait_node),
    // the parent's stack_alloc_base, and the parent's thread pointer
    // — all of which must belong to the CHILD, not the parent.
    tsk->stack_alloc_base = raw_alloc;
    task_nofile_inherit(tsk, current);

    // Inherit from parent (safe value-copy fields, not pointers)
    tsk->flags       = current->flags;
    tsk->addr_limit  = current->addr_limit;

    // EEVDF: fair starting vruntime — pick target CPU first, then use its min_vruntime
    uint32_t target_cpu = sched_pick_cpu();
    {
        uint64_t fair_start = percpu_data[target_cpu].min_vruntime;
        tsk->vruntime = current->vruntime < fair_start ? current->vruntime : fair_start;
    }

    // Thermal plan Task 2: allowed_cpus precedes cpu publication.  The
    // default mask covers every currently-online CPU (online +
    // scheduler_ok) expanded to num_cpus so a freshly-spawned task can
    // be picked up by a later AP that joined after the spawn.  Idle
    // tasks seed only their own bit in their per-CPU init path; this is
    // the spawn path.  (The pinned-kernel-service channel moved to
    // kernel_thread_on_cpu() in kernel/sched/kthread.c — the common
    // kthread_alloc_and_publish() constructor takes the pin directly.)
    {
        if (cpumask_alloc(&tsk->allowed_cpus) != 0) {
            if (tsk->files) { files_unpin(tsk->files); tsk->files = NULL; }
            kfree(thd);
            kfree(raw_alloc);
            return -ENOMEM;
        }
        cpumask_set_all(&tsk->allowed_cpus);
        tsk->cpu = target_cpu;
    }

    // Inherit signal handlers (shallow copy of sighand array — values, not pointers)
    for (int sig = 0; sig < NSIG; sig++)
        tsk->sighand[sig] = current->sighand[sig];

    // ── Fresh fields (must NOT inherit from parent) ────────
    tsk->signal      = 0;   // child must not inherit parent's pending signals
    tsk->blocked     = current->blocked;  // do_fork inherits parent's blocked mask
    tsk->state       = TASK_UNINTERRUPTIBLE;
    tsk->priority    = 3;
    /* cpu + allowed_cpus are set in the mask block above; do NOT
     * re-overwrite them here. */
    tsk->pid         = alloc_pid();
    tsk->thread      = thd;
    tsk->parent      = current;
    tsk->exit_code   = 0;

    // Inherit controlling terminal from parent
    tsk->ctty_type = current->ctty_type;
    tsk->ctty      = current->ctty;

    // v2: inherit parent's pgrp/session (not pgrp leader: trap.c SYS_fork case
    // is just a thin wrapper around do_fork(); the real child struct is built here)
    tsk->pgrp = current->pgrp;
    tsk->session = current->session;

    list_init(&tsk->list);
    list_init(&tsk->wait_list);
    list_init(&tsk->io_wait_node);
    {
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        // Monitor plan Task 4 (spec §5.1): fork copies the parent's comm
        // under task_list_lock — the same lock the procfs status snapshot
        // copy uses, so a reader never sees a half-written comm.
        task_comm_inherit(tsk, current);
        list_add_to_before(&init_task_union.task.list, &tsk->list);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
    }

    // Blocker starts clean — child inherits no blocker state
    tsk->blocker.type = BLOCKER_NONE;
    tsk->blocker.check = NULL;
    tsk->blocker.signal_can_wake = false;
    memset(&tsk->blocker_data, 0, sizeof(tsk->blocker_data));

    // FPU: child gets a fresh FPU save area.  The parent's FPU
    // registers are in hardware (not in the fpu_save buffer), so
    // copying the area would give stale data.  A fresh area is
    // correct for the common case (child execs immediately).
    tsk->fpu_save = fpu_area_alloc();

    // Inherit address space (shared initially, replaced for user tasks)
    tsk->mm = current->mm;
    int fork_err = -ENOMEM;   /* failure code for fail_unpublished */

    // ── Inherit fd table (deep copy — refcount++) ──────────
    if (current->files)
        tsk->files = files_dup(current->files);

    thd->cr3 = current->thread->cr3;

    if ((regs->cs & 3) != 3) {
        /* Unmap/TLB ownership plan Task 1: ring0 fork is rejected —
         * kernel threads are built by kthread constructors, never by
         * fork.  The unpublished-task rollback below releases the
         * task-list link and every resource allocated so far. */
        debug_task("fork: pid=%d rejected — ring0 fork\n",
                   (int)current->pid);
        fork_err = -EINVAL;
        goto fail_unpublished;
    }

    if ((regs->cs & 3) == 3) {
        tsk->flags &= ~PF_KTHREAD;
        tsk->addr_limit = X86_USER_ADDR_LIMIT;
        if (!current->mm || !current->mm->pgdir) {
            /* A user fork requires a valid, exclusive parent root —
             * there is no shared-mm fallback anymore. */
            debug_task("fork: pid=%d rejected — no valid user root\n",
                       (int)current->pid);
            fork_err = -EINVAL;
            goto fail_unpublished;
        }
        /* fork_mm_copy's own fail path destroys the partial child
         * leaf tree and the copied VMA metadata; a NULL return means
         * the child root was never published.  The shared
         * fail_unpublished rollback below releases the task
         * resources. */
        tsk->mm = fork_mm_copy(current->mm, &thd->cr3);
        if (!tsk->mm) {
            debug_task("fork: pid=%d fork_mm_copy OOM, releasing task\n",
                       (int)current->pid);
            goto fail_unpublished;
        }
    }

    pt_regs_t *child_regs = (pt_regs_t *)((uint64_t)tsk + STACK_SIZE - sizeof(pt_regs_t));
    memcpy(child_regs, regs, sizeof(pt_regs_t));

    // Child process sees fork() return 0
    child_regs->rax = 0;

    thd->rsp0 = (uint64_t)tsk + STACK_SIZE;
    /* Inherit the caller's live FS selector and base (including a
     * manual arch_prctl value) before the child is enqueued.  The
     * helper saves/restores IRQ state itself and reads both halves in
     * one local execution context. */
    x86_snapshot_user_fs(thd);
    thd->gs   = KERNEL_DS;

    if (!(tsk->flags & PF_KTHREAD)) {
        arch_task_prepare_user_entry(tsk, child_regs);
    } else {
        thd->rsp = (uint64_t)child_regs;
        thd->rip = regs->rip;
    }
    // Parent: do NOT change regs->rip — returns via error_code → RESTORE_ALL

    tsk->state = TASK_RUNNING;
    {
        uint64_t flags = spin_lock_irqsave(&percpu_data[tsk->cpu].rq_lock);
        enqueue_task(tsk, &percpu_data[tsk->cpu]);
        spin_unlock_irqrestore(&percpu_data[tsk->cpu].rq_lock, flags);
    }
    sched_notify_remote(tsk);
    return tsk->pid;   // parent sees child PID

fail_unpublished:
    /* The child was never made runnable: remove its task-list link
     * so init's waitpid loop cannot reach it, then release every
     * resource do_fork allocated (files, FPU area, thread struct,
     * kernel stack / task union).  If a child mm was built, its
     * leaf rollback and VMA-metadata destroy already ran inside
     * fork_mm_copy. */
    {
        uint64_t tl_flags2 = spin_lock_irqsave(&task_list_lock);
        list_del(&tsk->list);
        spin_unlock_irqrestore(&task_list_lock, tl_flags2);
    }
    if (tsk->files) {
        files_unpin(tsk->files);
        tsk->files = NULL;
    }
    if (tsk->fpu_save) {
        kfree(tsk->fpu_save);
        tsk->fpu_save = NULL;
    }
    kfree(thd);
    kfree(tsk->stack_alloc_base);
    return (uint64_t)fork_err;
}

// ── Kernel-thread API ───────────────────────────────────────
// kernel_thread / kernel_thread_on_cpu / create_kthread moved to
// kernel/sched/kthread.c (aarch64 EL1 scheduler plan Phase 2, Task 1):
// they now route through the arch-neutral kthread_alloc_and_publish()
// constructor instead of building an x86 pt_regs frame here.  do_fork()
// below this point serves ONLY the user-process fork path.

// ── task_send_signal ────────────────────────────────────────
// SMP-safe signal delivery: find task by pid under
// task_list_lock, check PF_KTHREAD / init protection,
// set signal bit, wake if interruptible.
