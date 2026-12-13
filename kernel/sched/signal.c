#include <sched/task.h>
#include <sched/signal.h>
#include <sched/internal.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <kernel.h>

uint64_t signal_abort_mask(const struct task_struct *owner)
{
    if (!owner)
        return 0;

    uint64_t mask = 0;
    for (int sig = 1; sig < NSIG; sig++) {
        if (sig != SIGKILL && sig != SIGSTOP &&
            (owner->blocked & (1ULL << (sig - 1)))) {
            continue;
        }

        void (*handler)(int) = owner->sighand[sig].sa_handler;
        if (handler == SIG_IGN)
            continue;

        if (handler == SIG_DFL) {
            if (signal_is_default_ignored(sig))
                continue;
            if (owner->pid == 1)
                continue;
        }

        mask |= (1ULL << sig);
    }
    return mask;
}

bool signal_wait_should_abort(const struct task_struct *owner)
{
    if (!owner)
        return false;

    uint64_t pending = (uint64_t)__atomic_load_n(&owner->signal,
                                                 __ATOMIC_ACQUIRE);
    return (pending & signal_abort_mask(owner)) != 0;
}

bool signal_pending_fatal_for(const struct task_struct *owner)
{
    if (!owner || owner->pid == 1)
        return false;

    uint64_t pending = (uint64_t)__atomic_load_n(&owner->signal,
                                                 __ATOMIC_ACQUIRE);
    if (!pending)
        return false;

    for (int sig = 1; sig < NSIG; sig++) {
        if (!(pending & (1ULL << sig)))
            continue;
        if (sig != SIGKILL && sig != SIGSTOP &&
            (owner->blocked & (1ULL << (sig - 1))))
            continue;
        if (owner->sighand[sig].sa_handler != SIG_DFL)
            continue;
        if (!signal_is_default_ignored(sig))
            return true;
    }
    return false;
}

bool signal_pending_fatal(void)
{
    return signal_pending_fatal_for(current);
}

// ── task_send_signal ────────────────────────────────────────
// SMP-safe signal delivery: find task by pid under
// task_list_lock, check PF_KTHREAD / init protection,
// set signal bit, wake if interruptible.
int task_send_signal(int pid, int sig)
{
    int ret = 0;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    list_t *pos = init_task_union.task.list.next;
    task_t *target = NULL;
    while (pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        pos = task_list_next(pos);
        if (t->pid == pid) {
            target = t;
            break;
        }
    }
    if (!target) {
        ret = -ESRCH;
    } else if (target->flags & PF_KTHREAD) {
        ret = -EPERM;
    } else if (sig != 0) {
        __atomic_fetch_or(&target->signal, (1ULL << sig), __ATOMIC_RELEASE);
        if (target->state == TASK_INTERRUPTIBLE)
            task_wake(target);
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return ret;
}

// ── signal_pgrp ───────────────────────────────────────────
// Sends sig to all tasks with pgrp==target, skipping PF_KTHREAD.
// Holds task_list_lock.  Returns 0 on match, -ESRCH if no match,
// 0 if target==0 (silent no-op).
int signal_pgrp(pid_t target, int sig)
{
    if (target == 0) return 0;  // silent no-op
    if (sig < 0 || sig >= NSIG) return -EINVAL;
    int matched = 0;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    list_t *pos = init_task_union.task.list.next;
    while (pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        pos = task_list_next(pos);
        if (t->pgrp == target && !(t->flags & PF_KTHREAD)) {
            if (sig != 0) {
                __atomic_fetch_or(&t->signal, (1ULL << sig), __ATOMIC_RELEASE);
                if (t->state == TASK_INTERRUPTIBLE)
                    task_wake(t);
            }
            matched++;
        }
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return matched > 0 ? 0 : -ESRCH;
}
