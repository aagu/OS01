#include <sched/task.h>
#include <sched/internal.h>
#include <arch/process.h>
#include <arch/mmu.h>
#include <arch/x86_64/mmu.h>
#include <memory/mm.h>
#include <selftest/exec.h>

mm_t *arch_exit_detach_mm(task_t *tsk, void **arch_retired)
{
    if (arch_retired)
        *arch_retired = NULL;
    if (!tsk || (tsk->flags & PF_KTHREAD))
        return NULL;

    mm_t *dead_mm = tsk->mm;
    if (dead_mm == &init_mm)
        dead_mm = NULL;
    uintptr_t dead_root = dead_mm ? (uintptr_t)dead_mm->pgdir : 0;
    tsk->mm = NULL;
    if (tsk->thread)
        tsk->thread->cr3 = (uint64_t)init_mm.pgdir;
    arch_switch_mm(init_mm.pgdir);
#ifdef OS01_SELFTEST
    {
        uint64_t hw_cr3 = 0;
        __asm__ __volatile__("mov %%cr3, %0" : "=r"(hw_cr3));
        exec_retire_test_record(tsk, EXIT_SWITCH, dead_root, (uintptr_t)hw_cr3);
    }
#else
    (void)dead_root;
#endif
    return dead_mm;
}

void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status)
{
    (void)tsk;
    (void)arch_retired;
    (void)status;
}

_Noreturn void do_exit(uint64_t status)
{
    if (current->flags & PF_KTHREAD)
        kthread_exit(status);
    sched_process_exit(status);
}
