#ifndef KERNEL_SCHED_SIGNAL_H
#define KERNEL_SCHED_SIGNAL_H

#include <sched/task.h>
#include <stdbool.h>
#include <stdint.h>

/* Signals whose SIG_DFL action does not terminate the process (shared
 * between arch delivery and wait-interruption classification). */
static inline bool signal_is_default_ignored(int sig)
{
    return sig == SIGCHLD || sig == SIGCONT || sig == SIGURG ||
           sig == SIGWINCH || sig == SIGTSTP || sig == SIGTTIN ||
           sig == SIGTTOU;
}

/* Compute the bitmask (indexed by 1ULL << sig) of signals that can
 * interrupt a wait owned by @owner under its current blocked mask and
 * sighand table.  Called by @owner. */
uint64_t signal_abort_mask(const struct task_struct *owner);

/* Return true if @owner currently has a pending signal that should abort
 * an interruptible wait.  Does not clear pending signal bits. */
bool signal_wait_should_abort(const struct task_struct *owner);

/* Return true if @owner currently has an unblocked pending fatal
 * (SIG_DFL, non-default-ignored) signal.  PID 1 is immune to SIG_DFL
 * fatal signals.  Does not clear pending signal bits. */
bool signal_pending_fatal_for(const struct task_struct *owner);

/* Return true if the current task has an unblocked pending fatal signal.
 * Used by blocking I/O loops to break out with -EINTR before returning
 * to userspace. */
bool signal_pending_fatal(void);

#endif /* KERNEL_SCHED_SIGNAL_H */
