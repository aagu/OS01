#include <sched/task.h>
#include <sched/thread.h>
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
        if (handler == SIG_IGN && sig != SIGKILL && sig != SIGSTOP)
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
        if (signal_is_stop_sig(sig))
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

static uint64_t signal_deliverable_bits(const struct task_struct *task)
{
    uint64_t pending = (uint64_t)__atomic_load_n(&task->signal,
                                                 __ATOMIC_ACQUIRE);
    uint64_t unblocked = ~(((uint64_t)task->blocked) << 1) |
                         (1ULL << SIGKILL) | (1ULL << SIGSTOP);
    return pending & unblocked & ((1ULL << NSIG) - 2ULL);
}

void signal_clear_ignored(struct task_struct *task)
{
    if (!task)
        return;

    uint64_t deliverable = signal_deliverable_bits(task);
    if (!deliverable)
        return;

    for (int sig = 1; sig < NSIG; sig++) {
        if (!(deliverable & (1ULL << sig)))
            continue;
        void (*handler)(int) = task->sighand[sig].sa_handler;
        if (handler == SIG_IGN && sig != SIGKILL && sig != SIGSTOP) {
            __atomic_fetch_and(&task->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL);
        } else if (handler == SIG_DFL &&
                   (signal_is_default_ignored(sig) || task->pid == 1)) {
            __atomic_fetch_and(&task->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL);
        }
    }
}

struct signal_delivery_action signal_dequeue_action(struct task_struct *task)
{
    struct signal_delivery_action act = { .kind = SIGNAL_ACTION_NONE };
    if (!task)
        return act;

    for (;;) {
        uint64_t deliverable = signal_deliverable_bits(task);

        /* Priority 1: SIGKILL always wins, even during group stop. */
        if (deliverable & (1ULL << SIGKILL)) {
            __atomic_fetch_and(&task->signal, ~(1ULL << SIGKILL), __ATOMIC_ACQ_REL);
            if (task->pid == 1)
                continue;
            act.kind = SIGNAL_ACTION_TERMINATE;
            act.sig = SIGKILL;
            return act;
        }

        /* Priority 2: Thread-group cooperative stop. */
        if (task->tg &&
            __atomic_load_n(&task->tg->group_stop_active, __ATOMIC_ACQUIRE) &&
            !task->tg->exiting && !task->tg->execing &&
            task->pid != 1) {
            act.kind = SIGNAL_ACTION_STOP;
            act.sig = task->tg->group_stop_sig;
            act.cont_seq = __atomic_load_n(&task->tg->cont_seq, __ATOMIC_ACQUIRE);
            return act;
        }

        if (!deliverable)
            return act;

        int sig = __builtin_ctzll(deliverable);
        uint32_t cont_seq = task->tg
            ? __atomic_load_n(&task->tg->cont_seq, __ATOMIC_ACQUIRE)
            : __atomic_load_n(&task->cont_seq, __ATOMIC_ACQUIRE);

        if (sig == SIGSTOP) {
            __atomic_fetch_and(&task->signal, ~(1ULL << SIGSTOP), __ATOMIC_ACQ_REL);
            if (task->pid == 1)
                continue;
            act.kind = SIGNAL_ACTION_STOP;
            act.sig = SIGSTOP;
            act.cont_seq = cont_seq;
            return act;
        }

        void (*handler)(int) = task->sighand[sig].sa_handler;
        if (handler == SIG_IGN) {
            __atomic_fetch_and(&task->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL);
            continue;
        }

        if (handler == SIG_DFL) {
            __atomic_fetch_and(&task->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL);
            if (signal_is_default_ignored(sig) || task->pid == 1)
                continue;
            if (signal_is_stop_sig(sig)) {
                act.kind = SIGNAL_ACTION_STOP;
                act.sig = sig;
                act.cont_seq = cont_seq;
                return act;
            }
            act.kind = SIGNAL_ACTION_TERMINATE;
            act.sig = sig;
            return act;
        }

        void (*restorer)(void) = task->sighand[sig].sa_restorer;
        if (!restorer) {
            __atomic_fetch_and(&task->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL);
            if (task->pid == 1)
                continue;
            act.kind = SIGNAL_ACTION_NO_RESTORER;
            act.sig = sig;
            return act;
        }

        act.kind = SIGNAL_ACTION_HANDLE;
        act.sig = sig;
        act.handler = handler;
        act.restorer = restorer;
        act.sa_mask = (uint64_t)task->sighand[sig].sa_mask;
        return act;
    }
}

void signal_commit_handler(struct task_struct *task, int sig, uint64_t sa_mask)
{
    if (!task || sig <= 0 || sig >= NSIG)
        return;

    uint64_t add_mask = (1ULL << (sig - 1)) | sa_mask;
    add_mask &= ~((1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)));
    task->blocked |= (int64_t)add_mask;
    __atomic_fetch_and(&task->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL);
}

/* Unified signal posting helper.  Caller MUST hold task_list_lock.
 * Lock order: task_list_lock -> tg->lock -> rq->rq_lock (via task_wake). */
void sched_signal_post_locked(task_t *target, int sig)
{
    if (!target || sig <= 0 || sig >= NSIG)
        return;
    if (target->flags & PF_KTHREAD)
        return;

    thread_group_t *tg = target->tg;

    if (sig == SIGCONT) {
        bool was_stopped = false;
        task_t *leader = task_group_leader(target);

        if (tg) {
            uint64_t tgf = spin_lock_irqsave(&tg->lock);
            __atomic_fetch_add(&tg->cont_seq, 1, __ATOMIC_ACQ_REL);
            if (tg->group_stop_active) {
                was_stopped = true;
                tg->group_stop_active = false;
                tg->stopped_threads = 0;
            }
            list_t *pos = tg->members.next;
            while (pos != &tg->members) {
                task_t *m = container_of(pos, task_t, tg_node);
                pos = pos->next;
                if (m->state == TASK_ZOMBIE)
                    continue;
                __atomic_fetch_and(&m->signal, ~SIGNAL_STOP_MASK, __ATOMIC_ACQ_REL);
                if (__atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == TASK_STOPPED) {
                    was_stopped = true;
                    task_wake(m);
                }
            }
            spin_unlock_irqrestore(&tg->lock, tgf);
        } else {
            __atomic_fetch_add(&target->cont_seq, 1, __ATOMIC_ACQ_REL);
            __atomic_fetch_and(&target->signal, ~SIGNAL_STOP_MASK, __ATOMIC_ACQ_REL);
            if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_STOPPED) {
                was_stopped = true;
                task_wake(target);
            }
        }

        if (was_stopped && leader && leader->state != TASK_ZOMBIE) {
            leader->wait_cont_pending = true;
            leader->wait_stop_pending = false;
            sched_notify_stop_parent_locked(leader->parent);
        }

        void (*handler)(int) = target->sighand[SIGCONT].sa_handler;
        if (handler != SIG_DFL && handler != SIG_IGN) {
            __atomic_fetch_or(&target->signal, (1ULL << SIGCONT), __ATOMIC_RELEASE);
            if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE &&
                !(target->blocked & (1ULL << (SIGCONT - 1)))) {
                task_wake(target);
            }
        }
        return;
    }

    if (signal_is_stop_sig(sig)) {
        if (tg) {
            uint64_t tgf = spin_lock_irqsave(&tg->lock);
            list_t *pos = tg->members.next;
            while (pos != &tg->members) {
                task_t *m = container_of(pos, task_t, tg_node);
                pos = pos->next;
                if (m->state != TASK_ZOMBIE)
                    __atomic_fetch_and(&m->signal, ~(1ULL << SIGCONT), __ATOMIC_ACQ_REL);
            }
            spin_unlock_irqrestore(&tg->lock, tgf);
        } else {
            __atomic_fetch_and(&target->signal, ~(1ULL << SIGCONT), __ATOMIC_ACQ_REL);
        }

        __atomic_fetch_or(&target->signal, (1ULL << sig), __ATOMIC_RELEASE);

        if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE &&
            target->pid != 1) {
            bool wake = (sig == SIGSTOP);
            if (!wake) {
                bool blocked = (target->blocked & (1ULL << (sig - 1))) != 0;
                void (*handler)(int) = target->sighand[sig].sa_handler;
                if (!blocked && handler != SIG_IGN)
                    wake = true;
            }
            if (wake)
                task_wake(target);
        }
        return;
    }

    if (sig == SIGKILL) {
        __atomic_fetch_or(&target->signal, (1ULL << SIGKILL), __ATOMIC_RELEASE);
        if (tg) {
            uint64_t tgf = spin_lock_irqsave(&tg->lock);
            tg->group_stop_active = false;
            tg->stopped_threads = 0;
            list_t *pos = tg->members.next;
            while (pos != &tg->members) {
                task_t *m = container_of(pos, task_t, tg_node);
                pos = pos->next;
                if (m->state == TASK_ZOMBIE)
                    continue;
                int64_t st = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
                if (st == TASK_STOPPED || (m == target && st == TASK_INTERRUPTIBLE))
                    task_wake(m);
            }
            spin_unlock_irqrestore(&tg->lock, tgf);
        } else {
            int64_t st = __atomic_load_n(&target->state, __ATOMIC_ACQUIRE);
            if (st == TASK_INTERRUPTIBLE || st == TASK_STOPPED)
                task_wake(target);
        }
        return;
    }

    /* Other signals: set pending bit; wake TASK_INTERRUPTIBLE only (never TASK_STOPPED). */
    __atomic_fetch_or(&target->signal, (1ULL << sig), __ATOMIC_RELEASE);
    if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE)
        task_wake(target);
}

// ── task_send_signal ────────────────────────────────────────
// SMP-safe signal delivery: find task by pid under
// task_list_lock, check PF_KTHREAD / init protection,
// set signal bit, wake if interruptible.
int task_send_signal(int pid, int sig)
{
    int ret = 0;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *target = task_find_by_pid_locked(pid);
    if (!target) {
        ret = -ESRCH;
    } else if (target->flags & PF_KTHREAD) {
        ret = -EPERM;
    } else if (sig != 0) {
        if (target->state == TASK_ZOMBIE && target->tg) {
            thread_group_t *tg = target->tg;
            uint64_t tgf = spin_lock_irqsave(&tg->lock);
            list_t *pos = tg->members.next;
            while (pos != &tg->members) {
                task_t *m = container_of(pos, task_t, tg_node);
                pos = pos->next;
                if (m->state != TASK_ZOMBIE) {
                    target = m;
                    break;
                }
            }
            spin_unlock_irqrestore(&tg->lock, tgf);
        }
        sched_signal_post_locked(target, sig);
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return ret;
}

// ── signal_pgrp ───────────────────────────────────────────
// Sends sig to all processes with pgrp==target, skipping PF_KTHREAD.
// Deduplicates multi-threaded processes so each process receives sig once.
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
        if (t->pgrp != target || (t->flags & PF_KTHREAD))
            continue;
        /* For multi-threaded processes, deliver once via the leader (or the
         * first live worker if the leader has already turned ZOMBIE). */
        if (t->flags & PF_THREAD) {
            task_t *leader = task_group_leader(t);
            if (leader && leader != t && leader->state != TASK_ZOMBIE)
                continue;
            /* If leader is ZOMBIE, pick the first live member in tg->members. */
            if (t->tg) {
                bool is_first_live = false;
                uint64_t tgf = spin_lock_irqsave(&t->tg->lock);
                list_t *mp = t->tg->members.next;
                while (mp != &t->tg->members) {
                    task_t *m = container_of(mp, task_t, tg_node);
                    mp = mp->next;
                    if (m->state != TASK_ZOMBIE) {
                        is_first_live = (m == t);
                        break;
                    }
                }
                spin_unlock_irqrestore(&t->tg->lock, tgf);
                if (!is_first_live)
                    continue;
            }
        } else if (t->state == TASK_ZOMBIE) {
            if (t->tg && __atomic_load_n(&t->tg->live_threads, __ATOMIC_ACQUIRE) > 0)
                continue;
        }
        if (sig != 0)
            sched_signal_post_locked(t, sig);
        matched++;
    }
    spin_unlock_irqrestore(&task_list_lock, flags);
    return matched > 0 ? 0 : -ESRCH;
}
