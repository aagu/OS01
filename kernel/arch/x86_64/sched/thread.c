/* kernel/arch/x86_64/sched/thread.c — x86_64 user thread creation backend. */

#include <arch/process.h>
#include <arch/x86_64/segment.h>
#include <arch/x86_64/user_layout.h>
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
    if (cpumask_alloc(allowed_out) != 0)
        return -ENOMEM;
    cpumask_set_all(allowed_out);
    unsigned cpu = sched_pick_cpu_mask(allowed_out);
    if (cpu >= num_cpus)
        cpu = cpu_id();
    return (int)cpu;
}

int arch_thread_prepare_child(task_t *tsk, task_t *parent, void *arch_frame,
                              const struct os01_thread_create_args *args)
{
    (void)arch_frame;
    if (!tsk || !parent || !args || !parent->mm || parent->mm == &init_mm)
        return -EINVAL;

    if (args->entry == 0 || args->entry >= X86_USER_ADDR_LIMIT)
        return -EINVAL;
    if (args->stack_top == 0 || args->stack_top >= X86_USER_ADDR_LIMIT ||
        (args->stack_top & 0xfULL) != 0)
        return -EINVAL;
    if (args->tls_base >= X86_USER_ADDR_LIMIT)
        return -EINVAL;
    if (args->clear_child_tid >= X86_USER_ADDR_LIMIT)
        return -EINVAL;

    void *fpu = fpu_area_alloc();
    if (!fpu)
        return -ENOMEM;

    tsk->fpu_save = fpu;
    tsk->addr_limit = X86_USER_ADDR_LIMIT;

    mm_get(parent->mm);
    tsk->mm = parent->mm;
    tsk->thread->cr3 = (uint64_t)parent->mm->pgdir;

    pt_regs_t *child_regs =
        (pt_regs_t *)((uint64_t)tsk + STACK_SIZE - sizeof(pt_regs_t));
    memset(child_regs, 0, sizeof(*child_regs));
    child_regs->cs     = USER_CS;
    child_regs->ss     = USER_DS;
    child_regs->ds     = USER_DS;
    child_regs->es     = USER_DS;
    child_regs->rflags = (1ULL << 9); /* IF = 1 */
    child_regs->rip    = args->entry;
    child_regs->rsp    = args->stack_top;
    child_regs->rdi    = args->arg;

    tsk->thread->rsp0    = (uint64_t)tsk + STACK_SIZE;
    tsk->thread->fs_base = args->tls_base;
    tsk->thread->gs      = KERNEL_DS;
    arch_task_prepare_user_entry(tsk, child_regs);
    return 0;
}

void arch_thread_discard_child(task_t *tsk)
{
    if (!tsk)
        return;
    if (tsk->fpu_save) {
        kfree(tsk->fpu_save);
        tsk->fpu_save = NULL;
    }
    if (tsk->mm) {
        mm_t *m = tsk->mm;
        tsk->mm = NULL;
        mm_put(m);
    }
    if (tsk->thread)
        tsk->thread->cr3 = 0;
}
