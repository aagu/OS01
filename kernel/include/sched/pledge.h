#ifndef KERNEL_SCHED_PLEDGE_H
#define KERNEL_SCHED_PLEDGE_H

#include <stdbool.h>
#include <stdint.h>

struct task_struct;

/* Read the effective monotonic deny mask for a task (or its thread group). */
uint64_t task_pledge_get_deny_mask(const struct task_struct *tsk);

/* Copy the parent's effective deny mask onto a newly created child task. */
void task_pledge_inherit(struct task_struct *child, const struct task_struct *parent);

/* Monotonically narrow a task's (or its thread group's) allowed capabilities. */
int task_pledge_narrow(struct task_struct *tsk, uint64_t allow_mask, uint64_t flags);

/* Pure predicate: does deny_mask permit syscall number nr? */
bool syscall_pledge_mask_allows(uint64_t deny_mask, uint64_t nr);

/* Check whether the current task is permitted to invoke syscall nr. */
bool syscall_pledge_allowed(uint64_t nr);

#endif /* KERNEL_SCHED_PLEDGE_H */
