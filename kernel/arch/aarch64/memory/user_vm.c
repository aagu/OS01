/* kernel/arch/aarch64/memory/user_vm.c
 *
 * AArch64 anonymous-VM transaction layer (M4 Task 3).
 *
 * Owns the syscall/fault/uaccess navigation and the root-edit state:
 * admission (native SVC + fault authorization), IRQ/TLS registration,
 * root detach on entry and reinstall on exit.  The three-state leaf
 * adapter lives in user_vm_leaf.c; the policy itself lives in
 * user_vm_policy.c.
 */

#include <arch/aarch64/page_table.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/sched.h>
#include <arch/aarch64/user_vm_policy.h>  /* policy entry points */
#include <arch/aarch64/vmm_gate.h>
#include <arch/cpu.h>
#include <arch/irq.h>
#include <config/limits.h>
#include <errno.h>
#include <intr/dispatch.h>
#include <kernel.h>
#include <memory/vma.h>
#include <memory/slab.h>          /* P3: aarch64_user_vm_percpu_init kzalloc */
#include <sched/preempt.h>
#include <sched/task.h>
#include <selftest/exec.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <string.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
#include <arch/mmu.h>
#include <arch/aarch64/vmm_backend.h>
#include <memory/memory.h>
static uint64_t user_vm_mig_query_pte(mm_t *mm, uint64_t va, bool *absent_out)
{
    uint64_t pa = 0;
    uint32_t vm_flags = 0;
    int qrc = (mm && mm->pgdir)
        ? arch_vmm_query_4k((uint64_t *)Phy_To_Virt((uint64_t)(uintptr_t)mm->pgdir),
                            va, &pa, &vm_flags)
        : -ENOENT;
    if (absent_out)
        *absent_out = (qrc != 0);
    return (qrc == 0) ? (pa | ((uint64_t)vm_flags & 0xfffULL) | 1ULL) : 0ULL;
}
#endif

/* ══════════════════════════════════════════════════════════════
 * Transaction layer (M4 Task 3, per-task & per-CPU state)
 * ══════════════════════════════════════════════════════════════ */

/* Per-CPU IRQ nesting depth.  A transaction requires depth zero.
 * P3 (remove-nr-cpus §3.3.1): allocated by
 * aarch64_user_vm_percpu_init(ncpus) for the approved CPU count before
 * APs start; until then (and for out-of-range IDs) the depth is
 * treated as zero, matching the pre-SMP single-CPU reality where no
 * IRQ path can be nested inside a transaction. */
#ifdef OS01_HOST_TEST
static unsigned *g_irq_depth;
#endif
static uint32_t g_irq_depth_capacity;

int aarch64_user_vm_percpu_init(uint32_t ncpus)
{
    if (ncpus == 0 || ncpus == UINT32_MAX)
        return -EINVAL;
    if (g_irq_depth_capacity != 0)
        return (g_irq_depth_capacity >= ncpus) ? 0 : -EINVAL;  /* one-shot */

#ifdef OS01_HOST_TEST
    unsigned *table = kzalloc((size_t)ncpus * sizeof(*table));
    if (!table)
        return -ENOMEM;
    g_irq_depth = table;
#endif
    g_irq_depth_capacity = ncpus;
    return 0;
}

void aarch64_vm_irq_enter(void)
{
#ifdef OS01_HOST_TEST
    uint32_t cpu = aarch64_user_vm_cpu_id();
    if (cpu < g_irq_depth_capacity)
        g_irq_depth[cpu]++;
#else
    irq_enter();
#endif
}

void aarch64_vm_irq_leave(void)
{
#ifdef OS01_HOST_TEST
    uint32_t cpu = aarch64_user_vm_cpu_id();
    if (cpu < g_irq_depth_capacity && g_irq_depth[cpu])
        g_irq_depth[cpu]--;
#else
    irq_exit();
#endif
}

bool aarch64_vm_task_editing(const struct task_struct *task)
{
    const struct aarch64_user_task *owner = aarch64_user_task_owner(task);
    return owner ? owner->vm.edit_active : false;
}

bool arch_task_migratable(const struct task_struct *task)
{
    return !aarch64_vm_task_editing(task);
}

void aarch64_vm_native_enter(pt_regs_t *regs, uint64_t nr)
{
    const struct task_struct *tsk = aarch64_user_current_task();
    struct aarch64_user_task *owner = aarch64_user_task_owner(tsk);
    if (!owner)
        return;

    owner->vm.native_auth = false;
    owner->vm.auth_task = NULL;
    owner->vm.auth_frame = NULL;
    owner->vm.auth_mm = NULL;

    /* SYS_exit never returns to EL0 and an unknown number has no
     * dispatch: neither may hold an edit authorization. */
    if (nr == SYS_exit || !syscall_has_handler(nr))
        return;
#ifndef OS01_HOST_TEST
    if (!aarch64_user_frame_is_valid_allow_detached(regs))
        return;
#else
    if (!aarch64_user_frame_is_valid(regs))
        return;
#endif

    mm_t *mm = aarch64_user_current_mm();
    if (!mm || !mm->pgdir)
        return;

    uint64_t root_pa = aarch64_user_vm_read_ttbr0();
#ifndef OS01_HOST_TEST
    bool root_ok = (root_pa == (uint64_t)(uintptr_t)mm->pgdir &&
                    aarch64_user_vm_root_published(root_pa)) ||
                   (root_pa == aarch64_user_kernel_root_pa());
    if (!root_pa || !root_ok)
        return;
#else
    if (!root_pa || root_pa != (uint64_t)(uintptr_t)mm->pgdir)
        return;
    if (!aarch64_user_vm_root_published(root_pa))
        return;
#endif

    owner->vm.native_auth = true;
    owner->vm.auth_task = tsk;
    owner->vm.auth_frame = regs;
    owner->vm.auth_mm = mm;
}

void aarch64_vm_native_leave(void)
{
    struct aarch64_user_task *owner =
        aarch64_user_task_owner(aarch64_user_current_task());
    if (!owner)
        return;

    owner->vm.native_auth = false;
    owner->vm.auth_task = NULL;
    owner->vm.auth_frame = NULL;
    owner->vm.auth_mm = NULL;
}

int aarch64_vm_edit_begin(mm_t *mm)
{
    const struct task_struct *tsk = aarch64_user_current_task();
    struct aarch64_user_task *owner = aarch64_user_task_owner(tsk);
    if (!owner)
        return -EPERM;

    if (!owner->vm.native_auth && !owner->vm.fault_auth)
        return -EPERM;
    if (owner->vm.edit_active)
        return -EBUSY;                    /* non-nestable */

    uint32_t cpu = aarch64_user_vm_cpu_id();
#ifdef OS01_HOST_TEST
    if (cpu >= g_irq_depth_capacity || g_irq_depth[cpu] != 0)
        return -EBUSY;                    /* never from an IRQ path */
#else
    if (cpu >= g_irq_depth_capacity || in_hardirq())
        return -EBUSY;                    /* never from an IRQ path */
#endif

    if (!tsk || owner->vm.auth_task != tsk)
        return -EPERM;
    if (!mm || mm != owner->vm.auth_mm || mm != aarch64_user_current_mm())
        return -EPERM;
    if (!owner->vm.auth_frame || !mm->pgdir)
        return -EPERM;

#ifndef OS01_HOST_TEST
    arch_irq_state_t entry_irq = arch_local_irq_save();
    for (;;) {
        uint64_t mlock_flags = spin_lock_irqsave(&mm->lock);
        if (!mm->maps_edit_active) {
            mm->maps_edit_active = true;
            spin_unlock_irqrestore(&mm->lock, mlock_flags);
            break;
        }
        spin_unlock_irqrestore(&mm->lock, mlock_flags);
        /* Detach local CPU and unmask IRQs so a sibling's SGI 5 / TLB IPI
         * can complete without deadlocking even when entered from EL0 sync. */
        aarch64_user_restore_kernel_root();
        arch_local_irq_enable();
        schedule();
        arch_cpu_pause();
        arch_local_irq_disable();
    }
    exec_retire_a64_on_vm_edit_active(mm);

    uint64_t target_pa = (uint64_t)(uintptr_t)mm->pgdir;
    uint64_t live = aarch64_user_vm_read_ttbr0();
    bool root_ok = (live == target_pa && aarch64_user_vm_root_published(live)) ||
                   (live == aarch64_user_kernel_root_pa());
    if (!aarch64_user_frame_is_valid_allow_detached(owner->vm.auth_frame) ||
        !root_ok) {
        uint64_t mlock_flags = spin_lock_irqsave(&mm->lock);
        mm->maps_edit_active = false;
        spin_unlock_irqrestore(&mm->lock, mlock_flags);
        exec_retire_a64_on_vm_edit_done(mm);
        arch_local_irq_restore(entry_irq);
        return -EPERM;
    }

    owner->vm.edit_root_pa = target_pa;
    owner->vm.edit_irq = (uint64_t)entry_irq;
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    aarch64_user_mig_note_vm_begin(aarch64_user_current_task());
#endif
    aarch64_user_vm_save_tls(&owner->vm.edit_tpidr_el0,
                             &owner->vm.edit_tpidrro_el0);
    aarch64_user_restore_kernel_root();
    aarch64_user_clear_tls();
    owner->vm.edit_active = true;         /* mark before IRQs on */
    arch_local_irq_enable();              /* IPI quiesce + policy run with IRQs */

    int rc = aarch64_user_mm_quiesce(mm);
    if (rc != 0) {
        arch_local_irq_disable();
        if (rc == -EBUSY || rc == -EINVAL) {
            /* Detached root is still busy or registration disappeared:
             * fail-stop with IRQs masked. */
            vmm_gate_violation("aarch64_vm_edit_begin: quiesce failed");
            for (;;)
                arch_cpu_halt();
        }
        owner->vm.edit_active = false;
        {
            uint64_t mlock_flags = spin_lock_irqsave(&mm->lock);
            mm->maps_edit_active = false;
            aarch64_user_install_mm(mm);
            spin_unlock_irqrestore(&mm->lock, mlock_flags);
        }
        aarch64_user_vm_restore_tls(owner->vm.edit_tpidr_el0,
                                    owner->vm.edit_tpidrro_el0);
        owner->vm.edit_irq = 0;
        owner->vm.edit_tpidr_el0 = 0;
        owner->vm.edit_tpidrro_el0 = 0;
        owner->vm.edit_root_pa = 0;
        arch_local_irq_restore(entry_irq);
        exec_retire_a64_on_vm_edit_done(mm);
        return rc;
    }

    return 0;
#else
    if (!aarch64_user_frame_is_valid(owner->vm.auth_frame))
        return -EPERM;

    /* The root that will be reinstalled must be the live, published
     * user root — not merely the mm field. */
    uint64_t live = aarch64_user_vm_read_ttbr0();
    if (!live || live != (uint64_t)(uintptr_t)mm->pgdir)
        return -EPERM;
    if (!aarch64_user_vm_root_published(live))
        return -EPERM;

    {
        uint64_t mlock_flags = spin_lock_irqsave(&mm->lock);
        mm->maps_edit_active = true;
        spin_unlock_irqrestore(&mm->lock, mlock_flags);
    }
    exec_retire_a64_on_vm_edit_active(mm);

    owner->vm.edit_root_pa = live;
    owner->vm.edit_irq = (uint64_t)arch_local_irq_save(); /* save + mask */
    aarch64_user_vm_save_tls(&owner->vm.edit_tpidr_el0,
                             &owner->vm.edit_tpidrro_el0);
    aarch64_user_restore_kernel_root();
    int rc = aarch64_user_mm_quiesce(mm);
    if (rc != 0) {
        if (rc == -EBUSY || rc == -EINVAL) {
            arch_local_irq_disable();
            vmm_gate_violation("aarch64_vm_edit_begin: quiesce failed");
            for (;;)
                arch_cpu_halt();
        }
        aarch64_user_install_mm(mm);
        aarch64_user_vm_restore_tls(owner->vm.edit_tpidr_el0,
                                    owner->vm.edit_tpidrro_el0);
        {
            uint64_t mlock_flags = spin_lock_irqsave(&mm->lock);
            mm->maps_edit_active = false;
            spin_unlock_irqrestore(&mm->lock, mlock_flags);
        }
        arch_irq_state_t entry_irq = (arch_irq_state_t)owner->vm.edit_irq;
        owner->vm.edit_active = false;
        owner->vm.edit_irq = 0;
        owner->vm.edit_tpidr_el0 = 0;
        owner->vm.edit_tpidrro_el0 = 0;
        owner->vm.edit_root_pa = 0;
        arch_local_irq_restore(entry_irq);
        return rc;
    }
    aarch64_user_clear_tls();
    owner->vm.edit_active = true;         /* mark before IRQs on */
    arch_local_irq_enable();              /* policy runs with IRQs */

    return 0;
#endif
}

void aarch64_vm_edit_end(void)
{
    struct aarch64_user_task *owner =
        aarch64_user_task_owner(aarch64_user_current_task());
    if (!owner || !owner->vm.edit_active)
        return;

    arch_local_irq_disable();
    mm_t *done_mm = owner->vm.auth_mm;
#ifndef OS01_HOST_TEST
    if (done_mm) {
        uint64_t mlock_flags = spin_lock_irqsave(&done_mm->lock);
        done_mm->maps_edit_active = false;
        aarch64_user_install_mm(done_mm); /* acquire + install atomically */
        spin_unlock_irqrestore(&done_mm->lock, mlock_flags);
    }
#else
    aarch64_user_install_mm(done_mm); /* publish + install */
    if (done_mm) {
        uint64_t mlock_flags = spin_lock_irqsave(&done_mm->lock);
        done_mm->maps_edit_active = false;
        spin_unlock_irqrestore(&done_mm->lock, mlock_flags);
    }
#endif
    aarch64_user_vm_restore_tls(owner->vm.edit_tpidr_el0,
                                owner->vm.edit_tpidrro_el0);
    owner->vm.edit_active = false;
    arch_local_irq_restore((arch_irq_state_t)owner->vm.edit_irq);
    exec_retire_a64_on_vm_edit_done(done_mm);
}

typedef struct {
    mm_t *mm;
    uint64_t hint;
    uint64_t alen;
    uint64_t vma_flags;
    uint64_t mapped_va;
} aarch64_dev_mmap_ctx_t;

static int aarch64_dev_mmap_commit_cb(void *raw_ctx, uint64_t phys_base,
                                      enum vm_device_cache cache)
{
    (void)cache;
    aarch64_dev_mmap_ctx_t *ctx = (aarch64_dev_mmap_ctx_t *)raw_ctx;
    if (!ctx || !ctx->mm)
        return -EINVAL;
    int rc = aarch64_vm_edit_begin(ctx->mm);
    if (rc != 0)
        return rc;
    rc = user_vm_dev_mmap_commit(ctx->mm, ctx->hint, ctx->alen,
                                 ctx->vma_flags, phys_base, &ctx->mapped_va);
    aarch64_vm_edit_end();
    return rc;
}

static bool aarch64_try_dev_mmap(mm_t *mm, const uint64_t args[6], int64_t *out_ret)
{
    uint64_t hint  = args[0];
    uint64_t len   = args[1];
    uint64_t prot  = args[2];
    uint64_t flags = args[3];
    uint64_t fd    = args[4];
    uint64_t off   = args[5];

    if ((flags & MAP_ANONYMOUS) != 0 || fd == UINT64_MAX || fd >= NOFILE)
        return false;

    extern files_t *user_vm_policy_files(void);
    file_t *f = files_get_file(user_vm_policy_files(), (int)fd);
    if (!f)
        return false;

    bool is_dev_ops = (f->type == FD_DEV && f->node &&
                       f->node->f_ops && f->node->f_ops->mmap &&
                       !(f->node->name && strcmp(f->node->name, "mem") == 0));
    if (!is_dev_ops) {
        files_put_file(f);
        return false;
    }

    if (len == 0 || (off & ((uint64_t)PAGE_4K_SIZE - 1)) != 0 ||
        (flags & MAP_SHARED) == 0 || (flags & MAP_PRIVATE) != 0 ||
        (prot & ~(uint64_t)(PROT_READ | PROT_WRITE | PROT_EXEC)) != 0) {
        files_put_file(f);
        *out_ret = -EINVAL;
        return true;
    }

    uint64_t alen = (len + (uint64_t)PAGE_4K_SIZE - 1) & ~((uint64_t)PAGE_4K_SIZE - 1);
    if (alen < len) {
        files_put_file(f);
        *out_ret = -EINVAL;
        return true;
    }

    uint64_t vma_flags = VMA_SHARED | VMA_IO;
    if (prot & PROT_READ)  vma_flags |= VMA_PROT_READ;
    if (prot & PROT_WRITE) vma_flags |= VMA_PROT_WRITE;
    if (prot & PROT_EXEC)  vma_flags |= VMA_PROT_EXEC;

    vma_t dv_req;
    memset(&dv_req, 0, sizeof(dv_req));
    dv_req.vm_start = 0;
    dv_req.vm_end   = alen;
    dv_req.vm_flags = vma_flags;
    dv_req.vm_pgoff = off >> PAGE_4K_SHIFT;

    aarch64_dev_mmap_ctx_t dctx = {
        .mm        = mm,
        .hint      = hint,
        .alen      = alen,
        .vma_flags = vma_flags,
        .mapped_va = 0,
    };

    int rc = f->node->f_ops->mmap(f->node, (struct vma *)&dv_req, aarch64_dev_mmap_commit_cb, &dctx);
    files_put_file(f);
    *out_ret = (rc == 0) ? (int64_t)dctx.mapped_va : (int64_t)rc;
    return true;
}

int64_t arch_syscall_user_vm(uint64_t nr, const uint64_t args[6])
{
    if (!args)
        return -EINVAL;

    struct aarch64_user_task *owner =
        aarch64_user_task_owner(aarch64_user_current_task());
    mm_t *mm = owner ? owner->vm.auth_mm : NULL;
    if (nr == SYS_mmap && mm) {
        int64_t dev_ret = 0;
        if (aarch64_try_dev_mmap(mm, args, &dev_ret))
            return dev_ret;
    }
    int rc = aarch64_vm_edit_begin(mm);
    if (rc)
        return rc;
#ifdef AARCH64_USER_RUNTIME_TEST
    aarch64_user_runtime_test_vm_edit_pause(mm);
#endif
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    bool old_absent = false;
    uint64_t old_pte = user_vm_mig_query_pte(mm, args[0], &old_absent);
#endif

    int64_t ret;
    switch (nr) {
    case SYS_brk:
        ret = user_vm_brk(mm, args[0]);
        break;
    case SYS_mmap:
        ret = user_vm_mmap(mm, args);
        break;
    case SYS_mprotect:
        ret = user_vm_mprotect(mm, args[0], args[1], args[2]);
        break;
    case SYS_munmap:
        ret = user_vm_munmap(mm, args[0], args[1]);
        break;
    case SYS_msync:
        ret = user_vm_msync(mm, args[0], args[1], args[2]);
        break;
    default:
        ret = -EINVAL;
        break;
    }

#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
    if (ret >= 0) {
        bool new_absent = false;
        uint64_t new_pte = user_vm_mig_query_pte(mm, args[0], &new_absent);
        aarch64_user_mig_note_vm_edit(aarch64_user_current_task(), nr, args[0],
                                      false, old_pte, new_pte, new_absent);
    }
#endif
    aarch64_vm_edit_end();
#ifdef AARCH64_USER_RUNTIME_TEST
    aarch64_user_runtime_test_vm_edit_after(mm);
#endif
    return ret;
}

#if !defined(OS01_HOST_TEST) || defined(OS01_BACKING_INVALIDATION_HOST_TEST)
bool arch_shared_backing_invalidate(struct shared_backing *backing,
                                    uint64_t first_dead_index)
{
    if (!backing)
        return true;

    struct aarch64_user_task *cur_owner =
        aarch64_user_task_owner(aarch64_user_current_task());
    mm_t *cur_mm = cur_owner ? cur_owner->vm.auth_mm : NULL;
    mm_t *edited_mm = NULL;
    if (cur_mm) {
        if (aarch64_vm_edit_begin(cur_mm) != 0)
            return false;
        user_vm_invalidate_backing(cur_mm, backing, first_dead_index);
        aarch64_vm_edit_end();
        edited_mm = cur_mm;
    }

    bool other_holders = false;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    list_t *head = &init_task_union.task.list;
    for (list_t *pos = task_list_next(head); pos && pos != head;
         pos = task_list_next(pos)) {
        task_t *t = container_of(pos, task_t, list);
        mm_t *m = t->mm;
        if (!m || m == &init_mm || m == edited_mm)
            continue;
        spin_lock(&m->lock);
        if (m->maps_edit_active) {
            other_holders = true;
        } else {
            for (list_t *vp = m->vma_list.next; vp != &m->vma_list; vp = vp->next) {
                vma_t *v = container_of(vp, vma_t, list);
                if (v->vm_shared_backing == backing) {
                    other_holders = true;
                    break;
                }
            }
        }
        spin_unlock(&m->lock);
        if (other_holders)
            break;
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    return !other_holders;
}
#endif

int aarch64_user_vm_prepare_copy(mm_t *mm, uint64_t addr, size_t len,
                                 bool write)
{
    int rc = aarch64_vm_edit_begin(mm);
    if (rc)
        return rc;

    int prc = user_vm_prepare_copy(mm, addr, len, write);
    aarch64_vm_edit_end();
    return prc;
}

int aarch64_user_vm_fault(pt_regs_t *regs, const struct intr_event *event)
{
    if (!regs || !event || event->origin != INTR_ORIGIN_USER)
        return -EFAULT;

    bool write = false;
    bool cow = false;
    bool exec = false;
    if (!aarch64_user_vm_fault_classify_ex(event->native_status,
                                           event->fault_addr_valid,
                                           &write, &cow, &exec))
        return -EFAULT;

    const struct task_struct *tsk = aarch64_user_current_task();
    struct aarch64_user_task *owner = aarch64_user_task_owner(tsk);
    mm_t *mm = aarch64_user_current_mm();
    if (!owner || !mm || !aarch64_user_frame_is_valid(regs))
        return -EFAULT;

    /* Save a native authorization that a retry will rebuild; a
     * lower-EL fault cannot occur inside the SVC dispatch, but the
     * state machine must stay correct if it ever does. */
    bool saved_native = owner->vm.native_auth;
    const struct task_struct *saved_task = owner->vm.auth_task;
    const pt_regs_t *saved_frame = owner->vm.auth_frame;
    mm_t *saved_mm = owner->vm.auth_mm;

    owner->vm.fault_auth = true;
    owner->vm.auth_task = tsk;
    owner->vm.auth_frame = regs;
    owner->vm.auth_mm = mm;

    int rc = aarch64_vm_edit_begin(mm);
    if (rc == 0) {
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        bool old_absent = false;
        uint64_t old_pte = user_vm_mig_query_pte(mm, event->fault_addr, &old_absent);
#endif
        rc = cow ? user_vm_cow_fault(mm, event->fault_addr)
                 : user_vm_fault_ex(mm, event->fault_addr, write, exec);
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
        bool new_absent = false;
        uint64_t new_pte = user_vm_mig_query_pte(mm, event->fault_addr, &new_absent);
        if (rc == 0) {
            aarch64_user_mig_note_vm_edit(tsk, 0, event->fault_addr, true,
                                          old_pte, new_pte, new_absent);
        }
#endif
        aarch64_vm_edit_end();
    }

    owner->vm.fault_auth = false;
    owner->vm.native_auth = saved_native;
    owner->vm.auth_task = saved_task;
    owner->vm.auth_frame = saved_frame;
    owner->vm.auth_mm = saved_mm;
    return rc;
}
