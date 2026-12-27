#ifndef KERNEL_SCHED_SIGNAL_H
#define KERNEL_SCHED_SIGNAL_H

#include <sched/task.h>
#include <stdbool.h>
#include <stdint.h>

#ifndef SA_NOCLDSTOP
#define SA_NOCLDSTOP 1
#endif

#define SIGNAL_STOP_MASK \
    ((1ULL << SIGSTOP) | (1ULL << SIGTSTP) | (1ULL << SIGTTIN) | (1ULL << SIGTTOU))

/* Signals whose SIG_DFL action stops the process (POSIX job control). */
static inline bool signal_is_stop_sig(int sig)
{
    return sig == SIGSTOP || sig == SIGTSTP ||
           sig == SIGTTIN || sig == SIGTTOU;
}

/* Signals whose SIG_DFL action is silently ignored. */
static inline bool signal_is_default_ignored(int sig)
{
    return sig == SIGCHLD || sig == SIGCONT ||
           sig == SIGURG  || sig == SIGWINCH;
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

/* ── Shared POSIX signal dequeue state machine ──────────────── */

enum signal_action_kind {
    SIGNAL_ACTION_NONE = 0,         /* no deliverable signal pending */
    SIGNAL_ACTION_TERMINATE,        /* SIG_DFL fatal signal (bit cleared) */
    SIGNAL_ACTION_NO_RESTORER,      /* handler lacks sa_restorer (bit cleared) */
    SIGNAL_ACTION_HANDLE,           /* user handler ready (bit kept until commit) */
    SIGNAL_ACTION_STOP,             /* SIG_DFL stop signal (bit cleared) */
};

struct signal_delivery_action {
    enum signal_action_kind kind;
    int sig;
    uint32_t cont_seq;              /* cont_seq sampled when SIGNAL_ACTION_STOP dequeued */
    void (*handler)(int);
    void (*restorer)(void);
    uint64_t sa_mask;
};

/* Clear pending unblocked signals that never interrupt or kill @task
 * (SIG_IGN, default-ignored SIG_DFL, and SIG_DFL on PID 1).  Fatal
 * signals and registered handlers stay pending for user-mode return. */
void signal_clear_ignored(struct task_struct *task);

/* Dequeue the next deliverable signal for @task.  SIGKILL has highest
 * priority, followed by the lowest-numbered unblocked signal (1..NSIG-1).
 * Silently consumes SIG_IGN, default-ignored SIG_DFL, and PID 1 SIG_DFL.
 * For SIGNAL_ACTION_HANDLE the pending bit remains set until the arch
 * delivery path writes the user sigframe and calls signal_commit_handler(). */
struct signal_delivery_action signal_dequeue_action(struct task_struct *task);

/* Commit delivery of a registered handler: add @sig and @sa_mask to
 * @task->blocked (never masking SIGKILL or SIGSTOP) and clear @sig from
 * @task->signal. */
void signal_commit_handler(struct task_struct *task, int sig, uint64_t sa_mask);

/* POSIX execve(2): reset caught signal handlers to SIG_DFL while preserving
 * SIG_IGN dispositions across exec; clear sa_flags/sa_mask/sa_restorer. */
static inline void signal_reset_exec(struct task_struct *task)
{
    if (!task)
        return;
    for (int sig = 1; sig < NSIG; sig++) {
        if (task->sighand[sig].sa_handler != SIG_IGN)
            task->sighand[sig].sa_handler = SIG_DFL;
        task->sighand[sig].sa_flags = 0;
        task->sighand[sig].sa_mask = 0;
        task->sighand[sig].sa_restorer = NULL;
    }
}

/* Unified signal posting helper (caller holds task_list_lock). */
void sched_signal_post_locked(struct task_struct *target, int sig);

/* Transition current task (or thread group) into TASK_STOPPED until
 * SIGCONT or SIGKILL wakes it.  Aborts immediately if cont_seq advanced
 * or SIGKILL arrived since signal_dequeue_action(). */
void sched_do_stop(int sig, uint32_t expected_cont_seq);

/* POSIX.1-2008 §2.2.2 orphaned process group check (caller holds task_list_lock). */
bool sched_pgrp_is_orphaned_locked(pid_t pgrp, pid_t session);

#endif /* KERNEL_SCHED_SIGNAL_H */
