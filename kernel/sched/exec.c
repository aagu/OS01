#include <sched/process.h>
#include <arch/process.h>
#include <sched/task.h>
#include <sched/thread.h>
#include <sched/signal.h>
#include <memory/mm.h>
#include <arch/spinlock.h>
#include <selftest/exec.h>
#include <errno.h>

void sched_exec_commit_prepared(task_t *tsk, void *arch_frame,
                                struct arch_exec_image *image,
                                const char *prepared_comm)
{
    uint64_t abi_flag = 0;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    mm_t *old_mm = arch_exec_commit(tsk, arch_frame, image, &abi_flag);
    uintptr_t old_root = old_mm ? (uintptr_t)old_mm->pgdir : 0;
    signal_reset_exec(tsk);
    tsk->wait_stop_pending = false;
    tsk->wait_cont_pending = false;
    tsk->flags = (tsk->flags & ~PF_LINUX_ABI) | abi_flag;
    if (prepared_comm)
        task_comm_set(tsk, prepared_comm);
    spin_unlock_irqrestore(&task_list_lock, flags);

    mm_put(old_mm);
    if (old_mm)
        exec_retire_test_record(tsk, OWNER_PUT, old_root, 0);
    arch_exec_finish(image);
}

int64_t sched_exec(void *arch_frame, const char *path,
                   const char *const *argv, const char *const *envp)
{
    task_t *tsk = current;
    if (tsk && (tsk->flags & PF_THREAD))
        return -EINVAL;
    int rc = arch_exec_validate(tsk, arch_frame, path);
    if (rc != 0)
        return rc;

    char comm_buf[TASK_COMM_LEN];
    const char *prepared_comm =
        task_comm_prepare_exec(path, comm_buf) ? comm_buf : NULL;

    struct arch_exec_image *image = NULL;
    rc = arch_exec_prepare(tsk, path, argv, envp, &image);
    if (rc != 0)
        return rc;

    if (tsk->tg)
        sched_exec_drain_siblings(tsk);
    sched_exec_commit_prepared(tsk, arch_frame, image, prepared_comm);
    return 0;
}
