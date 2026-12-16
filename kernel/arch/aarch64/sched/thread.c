/* kernel/arch/aarch64/sched/thread.c — AArch64 user thread creation backend.
 *
 * v1 strategy: pin all threads of a multi-threaded process to the creator's
 * current CPU so aarch64_user_mm_quiesce() never observes a sibling running
 * with the same TTBR0_EL1 on another core. Cross-core IPI quiesce is tracked
 * as a follow-up in docs/roadmap.md.
 */

#include <arch/process.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/spinlock.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <memory/mm.h>
#include <memory/slab.h>
#include <percpu/percpu.h>
#include <lib/cpumask.h>
#include <uapi/thread.h>
#include <errno.h>
#include <string.h>

int arch_thread_pick_cpu(task_t *parent, cpumask_t *allowed_out)
{
    if (!parent || !allowed_out)
        return -EINVAL;
    if (cpumask_alloc(allowed_out) != 0)
        return -ENOMEM;

    /* Pin both parent (currently running on this CPU) and child to this CPU. */
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    unsigned cpu = cpu_id();
    percpu_t *rq = &percpu_data[cpu];
    uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
    cpumask_zero(&parent->allowed_cpus);
    cpumask_set(cpu, &parent->allowed_cpus);
    spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    cpumask_zero(allowed_out);
    cpumask_set(cpu, allowed_out);
    return (int)cpu;
}

int arch_thread_prepare_child(task_t *tsk, task_t *parent, void *arch_frame,
                              const struct os01_thread_create_args *args)
{
    (void)arch_frame;
    if (!tsk || !parent || !args || !aarch64_user_task_is_user(parent))
        return -EINVAL;

    struct aarch64_user_task *parent_owner = parent->thread->user_task;
    if (!parent_owner || !parent_owner->image || !parent->mm || parent->mm == &init_mm)
        return -EINVAL;

    if (args->entry == 0 || args->entry >= AARCH64_USER_LIMIT)
        return -EINVAL;
    if (args->stack_top == 0 || args->stack_top >= AARCH64_USER_LIMIT ||
        (args->stack_top & 0xfULL) != 0)
        return -EINVAL;
    if (args->tls_base >= AARCH64_USER_LIMIT)
        return -EINVAL;
    if (args->clear_child_tid >= AARCH64_USER_LIMIT)
        return -EINVAL;

    void *fpu = fpu_area_alloc();
    if (!fpu)
        return -ENOMEM;

    struct aarch64_user_task *child_owner = kmalloc(sizeof(*child_owner));
    if (!child_owner) {
        kfree(fpu);
        return -ENOMEM;
    }
    memset(child_owner, 0, sizeof(*child_owner));
    child_owner->image         = parent_owner->image;
    child_owner->catalog       = parent_owner->catalog;
    child_owner->catalog_count = parent_owner->catalog_count;
    child_owner->catalog_index = parent_owner->catalog_index;
    child_owner->tpidr_el0     = args->tls_base;
    child_owner->tpidrro_el0   = 0;

    mm_get(parent->mm);
    tsk->mm         = parent->mm;
    tsk->addr_limit = AARCH64_USER_LIMIT;
    tsk->fpu_save   = fpu;

    uintptr_t base = (uintptr_t)tsk;
    uintptr_t top  = base + STACK_SIZE;
    uintptr_t low  = (base + sizeof(*tsk) + 256 + 15) & ~(uintptr_t)15;

    thread_t *ctx_thread = tsk->thread;
    ctx_thread->stack_base  = base;
    ctx_thread->stack_top   = top;
    ctx_thread->usable_low  = low;
    ctx_thread->sched_flags = 0;
    ctx_thread->x19         = 0;
    ctx_thread->x20         = 0;
    ctx_thread->x21         = (uint64_t)(uintptr_t)ctx_thread;

    pt_regs_t *frame = (pt_regs_t *)(top - PT_REGS_SIZE);
    memset(frame, 0, sizeof(*frame));
    frame->elr_el1  = args->entry;
    frame->sp_el0   = args->stack_top;
    frame->spsr_el1 = AARCH64_USER_TASK_PSTATE;
    frame->x0       = args->arg;

    arch_task_prepare_user_entry(tsk, frame);
    ctx_thread->user_task = child_owner;
    return 0;
}

void arch_thread_discard_child(task_t *tsk)
{
    if (!tsk)
        return;
    if (tsk->thread && tsk->thread->user_task) {
        kfree(tsk->thread->user_task);
        tsk->thread->user_task = NULL;
    }
    if (tsk->fpu_save) {
        kfree(tsk->fpu_save);
        tsk->fpu_save = NULL;
    }
    if (tsk->mm) {
        mm_t *m = tsk->mm;
        tsk->mm = NULL;
        mm_put(m);
    }
}
