#include <sched/task.h>
#include <memory/mm.h>
#include <arch/spinlock.h>
#include <kernel.h>

mm_t *task_mm_get_by_pid(int pid)
{
    mm_t *mm = NULL;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    list_t *pos = init_task_union.task.list.next;
    while (pos && pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        pos = pos->next;
        if (t->pid == pid) {
            if (t->mm != NULL && t->mm != &init_mm) {
                mm = t->mm;
                mm_get(mm);
            }
            break;
        }
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return mm;
}
