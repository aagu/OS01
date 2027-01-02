#ifndef KERNEL_SCHED_SIGNAL_H
#define KERNEL_SCHED_SIGNAL_H

#include <sched/task.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#ifndef SA_NOCLDSTOP
#define SA_NOCLDSTOP 1
#endif

/* Unified 0-indexed signal bitmask: bit (sig - 1) represents signal sig (1..64). */
#define SIG_BIT(sig) (1ULL << ((unsigned)((sig) - 1)))

#define SIGNAL_STOP_MASK \
    (SIG_BIT(SIGSTOP) | SIG_BIT(SIGTSTP) | SIG_BIT(SIGTTIN) | SIG_BIT(SIGTTOU))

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

/* Kernel-side payload passed to sched_signal_post_info_locked() / task_send_signal_info(). */
typedef struct signal_info {
    int16_t  si_code;
    int32_t  sender_pid;
    uint32_t sender_uid;
    uint64_t sigval_raw;
} signal_info_t;

/* Compute the bitmask (0-indexed: SIG_BIT(sig)) of signals that can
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
    uint64_t sa_flags;
    int16_t  si_code;
    int32_t  sender_pid;
    uint32_t sender_uid;
    uint64_t sigval_raw;
    int8_t   sigq_slot;             /* >= 0 if backed by task->sigq[slot], -1 otherwise */
    uint32_t sigq_seq;              /* sequence stamp of sigq_slot */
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

/* Commit delivery of a registered handler: release consumed sigq slot,
 * clear SIG_BIT(act->sig) if no queued entries remain for that signal,
 * update task->blocked (respecting SA_NODEFER and never masking SIGKILL/SIGSTOP),
 * and reset handler to SIG_DFL if SA_RESETHAND is set. */
void signal_commit_handler(struct task_struct *task,
                           const struct signal_delivery_action *act);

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
    task->syscall_restart_pending = false;
}

/* Unified signal posting helper (caller holds task_list_lock).
 * Returns 0 on success or -EAGAIN when an RT sigqueue() overflows sigq[]. */
int sched_signal_post_info_locked(struct task_struct *target, int sig,
                                  const signal_info_t *info);

/* Legacy wrapper posting a signal without explicit siginfo_t payload. */
void sched_signal_post_locked(struct task_struct *target, int sig);

/* Send signal with optional siginfo_t payload to a single process by pid.
 * Returns 0 on success, -EINVAL / -ESRCH / -EPERM / -EAGAIN on error. */
int64_t task_send_signal_info(int64_t pid, int sig, const signal_info_t *info);

/* Classify whether native syscall @nr (with args[1] and args[3] for futex)
 * is eligible for SA_RESTART automatic restart on -EINTR. */
bool syscall_is_restartable(uint64_t nr, uint64_t arg1, uint64_t arg3);

/* Transition current task (or thread group) into TASK_STOPPED until
 * SIGCONT or SIGKILL wakes it.  Aborts immediately if cont_seq advanced
 * or SIGKILL arrived since signal_dequeue_action(). */
void sched_do_stop(int sig, uint32_t expected_cont_seq);

/* POSIX.1-2008 §2.2.2 orphaned process group check (caller holds task_list_lock). */
bool sched_pgrp_is_orphaned_locked(pid_t pgrp, pid_t session);

#endif /* KERNEL_SCHED_SIGNAL_H */
