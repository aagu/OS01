/* kernel/arch/aarch64/sched/thread.c — AArch64 user thread creation backend.
 *
 * Cross-core IPI remote mm/TLB quiesce (SGI 5) allows sibling threads to run
 * and load-balance across all ready AArch64 cores.
 */

#include <arch/process.h>
#include <arch/aarch64/mmu.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/aarch64/vmm_gate.h>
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
    (void)parent;
    if (!allowed_out)
        return -EINVAL;
    return aarch64_user_pick_cpu(allowed_out);
}

int arch_thread_prepare_child(task_t *tsk, task_t *parent, void *arch_frame,
                              const struct os01_thread_create_args *args)
{
    (void)arch_frame;
    if (!tsk || !parent || !args || !aarch64_user_task_is_user(parent))
        return -EINVAL;
    if (args->entry == 0)
        return -ENOSYS;

    struct aarch64_user_task *parent_owner = parent->thread->user_task;
    if (!parent_owner || !parent_owner->image)
        return -EINVAL;

    struct aarch64_user_task *child_owner = kmalloc(sizeof(*child_owner));
    if (!child_owner)
        return -ENOMEM;
    memset(child_owner, 0, sizeof(*child_owner));
    child_owner->image         = parent_owner->image;
    child_owner->catalog       = parent_owner->catalog;
    child_owner->catalog_count = parent_owner->catalog_count;
    child_owner->catalog_index = parent_owner->catalog_index;
    child_owner->tpidr_el0     = args->tls_base;
    child_owner->tpidrro_el0   = 0;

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
    if (tsk && tsk->thread && tsk->thread->user_task) {
        kfree(tsk->thread->user_task);
        tsk->thread->user_task = NULL;
    }
}
