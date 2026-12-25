/* kernel/arch/x86_64/sched/thread.c — x86_64 user thread creation backend. */

#include <arch/process.h>
#include <arch/x86_64/segment.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <percpu/percpu.h>
#include <lib/cpumask.h>
#include <uapi/thread.h>
#include <errno.h>
#include <string.h>

int arch_thread_pick_cpu(task_t *parent, cpumask_t *allowed_out)
{
    (void)parent;
    int cpu = arch_fork_pick_cpu(allowed_out);
    if (cpu == -EAGAIN && allowed_out) {
        if (cpumask_alloc(allowed_out) != 0)
            return -ENOMEM;
        cpumask_set_all(allowed_out);
        cpu = (int)cpu_id();
    }
    return cpu;
}

int arch_thread_prepare_child(task_t *tsk, task_t *parent, void *arch_frame,
                              const struct os01_thread_create_args *args)
{
    (void)arch_frame;
    if (!tsk || !parent || !args || !parent->mm)
        return -EINVAL;

    tsk->thread->cr3 = (uint64_t)parent->mm->pgdir;

    pt_regs_t *child_regs =
        (pt_regs_t *)((uint64_t)tsk + STACK_SIZE - sizeof(pt_regs_t));
    if (args->entry == 0) {
        if (!arch_frame)
            return -EINVAL;
        memcpy(child_regs, arch_frame, sizeof(*child_regs));
        child_regs->rsp = args->stack_top;
        child_regs->rax = 0;
    } else {
        memset(child_regs, 0, sizeof(*child_regs));
        child_regs->cs     = USER_CS;
        child_regs->ss     = USER_DS;
        child_regs->ds     = USER_DS;
        child_regs->es     = USER_DS;
        child_regs->rflags = (1ULL << 9); /* IF = 1 */
        child_regs->rip    = args->entry;
        child_regs->rsp    = args->stack_top;
        child_regs->rdi    = args->arg;
    }

    tsk->thread->rsp0    = (uint64_t)tsk + STACK_SIZE;
    tsk->thread->fs_base = (args->entry == 0 && !(args->flags & 1ULL))
                         ? parent->thread->fs_base
                         : args->tls_base;
    tsk->thread->gs      = KERNEL_DS;
    arch_task_prepare_user_entry(tsk, child_regs);
    return 0;
}

void arch_thread_discard_child(task_t *tsk)
{
    if (tsk && tsk->thread)
        tsk->thread->cr3 = 0;
}
