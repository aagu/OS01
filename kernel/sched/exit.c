#include <sched/task.h>
#include <sync/lockdep.h>
#include <sched/internal.h>
#include <sched/thread.h>
#include <arch/process.h>
#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <core/debug.h>
#include <core/panic.h>
#include <fs/file.h>
#include <memory/mm.h>
#include <selftest/exec.h>
#include <time/itimer.h>
#include <kernel.h>

_Noreturn void sched_process_exit_single(uint64_t status)
{
    task_t *self = current;
    task_t *init_task = __atomic_load_n(&user_init_task, __ATOMIC_ACQUIRE);

    if (init_task && self == init_task) {
        kpanic("init (pid=%ld) attempted to exit with status=%#lx",
               (long)self->pid, (unsigned long)status);
        for (;;)
            arch_cpu_halt();
    }

    debug_task("task %ld exiting with status=%#018lx\n",
               (long)self->pid, (unsigned long)status);

    void *arch_retired = NULL;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    mm_t *old_mm = arch_exit_detach_mm(self, &arch_retired);
    uintptr_t old_root = old_mm ? (uintptr_t)old_mm->pgdir : 0;
    files_t *fs = self->files;
    self->files = NULL;
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    arch_local_irq_enable();
    exec_retire_test_after_detach(self);
    if (fs)
        files_unpin(fs);
    if (old_mm) {
        mm_put(old_mm);
        exec_retire_test_record(self, OWNER_PUT, old_root, 0);
    }
    arch_exit_finish(self, arch_retired, status);
    itimer_task_exit(self);

    arch_local_irq_disable();
    list_t reap_head;
    list_init(&reap_head);
    task_publish_process_exit(self, status, &reap_head);

    while (!list_is_empty(&reap_head)) {
        list_t *node = reap_head.next;
        list_del(node);
        node->next = NULL;
        node->prev = NULL;
        task_t *orphan = container_of(node, task_t, list);
        sched_free_reaped_task(orphan);
    }

    debug_task("task %ld now ZOMBIE\n", (long)self->pid);
    lockdep_assert_no_locks(self, __FILE__, (uint32_t)__LINE__);
    schedule();
    for (;;)
        arch_cpu_halt();
}

_Noreturn void sched_process_exit(uint64_t status)
{
    task_t *self = current;
    if (self && self->tg) {
        sched_group_exit(status);
    }
    sched_process_exit_single(status);
}
