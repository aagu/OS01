/* kernel/arch/aarch64/sched/exit.c — AArch64 process exit teardown. */

#include <arch/process.h>
#include <arch/syscall.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <memory/mm.h>
#include <memory/slab.h>
#include <sched/internal.h>
#include <sched/task.h>
#include <selftest/exec.h>
#include <string.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif

/* ── Terminate the running task ───────────────────────────────── */

mm_t *arch_exit_detach_mm(task_t *tsk, void **arch_retired)
{
    if (arch_retired)
        *arch_retired = NULL;
    if (!tsk)
        return NULL;

    struct aarch64_user_task *owner =
        tsk->thread ? tsk->thread->user_task : NULL;

    /* Switch back to the kernel root and detach both mm and owner under
     * task_list_lock with IRQs masked: any concurrent task_mm_get_by_pid
     * reader either pinned old_mm before this window or sees NULL after. */
    aarch64_user_restore_kernel_root();
    mm_t *old_mm = tsk->mm;
    if (old_mm == &init_mm)
        old_mm = NULL;
    uintptr_t old_root = old_mm ? (uintptr_t)old_mm->pgdir : 0;
    tsk->mm = NULL;
#ifdef OS01_SELFTEST
    exec_retire_test_record(tsk, EXIT_SWITCH, old_root,
                            (uintptr_t)aarch64_user_vm_read_ttbr0());
#else
    (void)old_root;
#endif
    if (owner) {
        memset(&owner->vm, 0, sizeof(owner->vm));
        owner->tpidr_el0 = 0;
        owner->tpidrro_el0 = 0;
        owner->image = NULL;
        tsk->thread->user_task = NULL;
    }
    aarch64_user_clear_tls();
    if (arch_retired)
        *arch_retired = owner;
    return old_mm;
}

void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status)
{
    struct aarch64_user_task *owner = (struct aarch64_user_task *)arch_retired;
    if (owner)
        kfree(owner);

#if AARCH64_EL0_TEST
    if (tsk)
        aarch64_user_task_test_note_exit((int)tsk->pid, status);
#else
    (void)tsk;
    (void)status;
#endif
}

__attribute__((noreturn))
void aarch64_user_task_exit(uint64_t status)
{
    exec_retire_a64_on_exit_lock(arch_current_task());
    sched_process_exit(status);
}


__attribute__((noreturn))
void arch_syscall_exit(uint64_t status)
{
#ifdef AARCH64_USER_RUNTIME_TEST
    aarch64_user_runtime_test_before_exit(arch_current_task());
#endif
    aarch64_user_task_exit(status);
}
