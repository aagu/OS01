#ifndef KERNEL_ARCH_EXIT_H
#define KERNEL_ARCH_EXIT_H

#include <sched/task.h>
#include <stdint.h>

/* Detach tsk->mm under IRQ-off task_list_lock, switch away from tsk's
 * retired user address space / EL0 binding, return the detached mm owner
 * reference for lock-free release via mm_put(), and stash any arch-private
 * handoff handle in *arch_retired for arch_exit_finish(). */
mm_t *arch_exit_detach_mm(task_t *tsk, void **arch_retired);

/* Complete architecture-specific exit teardown outside locks with IRQs enabled
 * after files_unpin() and mm_put(). */
void arch_exit_finish(task_t *tsk, void *arch_retired, uint64_t status);

#endif /* KERNEL_ARCH_EXIT_H */
