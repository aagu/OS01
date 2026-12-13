#include <sched/task.h>
#include <memory/mm.h>
#include <arch/spinlock.h>
#include <kernel.h>

mm_t *task_mm_get_by_pid(int pid)
{
    mm_t *mm = NULL;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    task_t *t = task_find_by_pid_locked(pid);
    if (t && t->mm != NULL && t->mm != &init_mm) {
        mm = t->mm;
        mm_get(mm);
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return mm;
}
