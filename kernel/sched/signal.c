#include <sched/task.h>
#include <sched/thread.h>
#include <sched/signal.h>
#include <sched/internal.h>
#include <uapi/syscall.h>
#include <uapi/futex.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <kernel.h>

static void signal_drain_and_clear_mask(struct task_struct *task, uint64_t mask)
{
    uint64_t flags = spin_lock_irqsave(&task->sigq_lock);
    for (int i = 0; i < OS01_SIGQUEUE_MAX; i++) {
        if (task->sigq[i].used &&
            task->sigq[i].sig >= 1 && task->sigq[i].sig < NSIG &&
            (SIG_BIT(task->sigq[i].sig) & mask)) {
            task->sigq[i].used = 0;
        }
    }
    __atomic_fetch_and(&task->signal, ~(int64_t)mask, __ATOMIC_ACQ_REL);
    spin_unlock_irqrestore(&task->sigq_lock, flags);
}

static void signal_store_coalesced_locked(struct task_struct *target, int sig,
                                          const signal_info_t *info)
{
    if (!info)
        return;
    int free_slot = -1;
    for (int i = 0; i < OS01_SIGQUEUE_MAX; i++) {
        if (target->sigq[i].used) {
            if (target->sigq[i].sig == (uint8_t)sig)
                return; /* standard signal coalescing: keep first queued info */
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        sigqueue_entry_t *e = &target->sigq[free_slot];
        e->used = 1;
        e->sig = (uint8_t)sig;
        e->si_code = info->si_code;
        e->sender_pid = info->sender_pid;
        e->sender_uid = info->sender_uid;
        e->seq = ++target->sigq_seq;
        e->sigval_raw = info->sigval_raw;
    }
}

uint64_t signal_abort_mask(const struct task_struct *owner)
{
    if (!owner)
        return 0;

    uint64_t mask = 0;
    for (int sig = 1; sig < NSIG; sig++) {
        uint64_t bit = SIG_BIT(sig);
        if (sig != SIGKILL && sig != SIGSTOP &&
            ((uint64_t)owner->blocked & bit)) {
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

        mask |= bit;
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
        uint64_t bit = SIG_BIT(sig);
        if (!(pending & bit))
            continue;
        if (sig != SIGKILL && sig != SIGSTOP &&
            ((uint64_t)owner->blocked & bit))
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
    uint64_t unblocked = ~((uint64_t)task->blocked) |
                         SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP);
    return pending & unblocked;
}

void signal_clear_ignored(struct task_struct *task)
{
    if (!task)
        return;

    uint64_t deliverable = signal_deliverable_bits(task);
    if (!deliverable)
        return;

    uint64_t clear_mask = 0;
    for (int sig = 1; sig < NSIG; sig++) {
        uint64_t bit = SIG_BIT(sig);
        if (!(deliverable & bit))
            continue;
        void (*handler)(int) = task->sighand[sig].sa_handler;
        if (handler == SIG_IGN && sig != SIGKILL && sig != SIGSTOP) {
            clear_mask |= bit;
        } else if (handler == SIG_DFL &&
                   (signal_is_default_ignored(sig) || task->pid == 1)) {
            clear_mask |= bit;
        }
    }
    if (clear_mask)
        signal_drain_and_clear_mask(task, clear_mask);
}

struct signal_delivery_action signal_dequeue_action(struct task_struct *task)
{
    struct signal_delivery_action act = {
        .kind = SIGNAL_ACTION_NONE,
        .sigq_slot = -1,
    };
    if (!task)
        return act;

    for (;;) {
        uint64_t deliverable = signal_deliverable_bits(task);

        /* Priority 1: SIGKILL always wins, even during group stop. */
        if (deliverable & SIG_BIT(SIGKILL)) {
            signal_drain_and_clear_mask(task, SIG_BIT(SIGKILL));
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

        int sig = __builtin_ctzll(deliverable) + 1;
        uint32_t cont_seq = task->tg
            ? __atomic_load_n(&task->tg->cont_seq, __ATOMIC_ACQUIRE)
            : __atomic_load_n(&task->cont_seq, __ATOMIC_ACQUIRE);

        if (sig == SIGSTOP) {
            signal_drain_and_clear_mask(task, SIG_BIT(SIGSTOP));
            if (task->pid == 1)
                continue;
            act.kind = SIGNAL_ACTION_STOP;
            act.sig = SIGSTOP;
            act.cont_seq = cont_seq;
            return act;
        }

        void (*handler)(int) = task->sighand[sig].sa_handler;
        if (handler == SIG_IGN) {
            signal_drain_and_clear_mask(task, SIG_BIT(sig));
            continue;
        }

        if (handler == SIG_DFL) {
            signal_drain_and_clear_mask(task, SIG_BIT(sig));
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
            signal_drain_and_clear_mask(task, SIG_BIT(sig));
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
        act.sa_flags = (uint64_t)task->sighand[sig].sa_flags;
        act.si_code = SI_USER;
        act.sender_pid = 0;
        act.sender_uid = 0;
        act.sigval_raw = 0;
        act.sigq_slot = -1;
        act.sigq_seq = 0;

        /* Select oldest FIFO entry for @sig (if any) under sigq_lock. */
        uint64_t qf = spin_lock_irqsave(&task->sigq_lock);
        int best_slot = -1;
        uint32_t best_seq = 0;
        for (int i = 0; i < OS01_SIGQUEUE_MAX; i++) {
            if (!task->sigq[i].used || task->sigq[i].sig != (uint8_t)sig)
                continue;
            if (best_slot < 0 ||
                (int32_t)(task->sigq[i].seq - best_seq) < 0) {
                best_slot = i;
                best_seq = task->sigq[i].seq;
            }
        }
        if (best_slot >= 0) {
            const sigqueue_entry_t *e = &task->sigq[best_slot];
            act.si_code = e->si_code;
            act.sender_pid = e->sender_pid;
            act.sender_uid = e->sender_uid;
            act.sigval_raw = e->sigval_raw;
            act.sigq_slot = (int8_t)best_slot;
            act.sigq_seq = e->seq;
        }
        spin_unlock_irqrestore(&task->sigq_lock, qf);

        return act;
    }
}

void signal_commit_handler(struct task_struct *task,
                           const struct signal_delivery_action *act)
{
    if (!task || !act || act->sig <= 0 || act->sig >= NSIG)
        return;

    int sig = act->sig;

    uint64_t qf = spin_lock_irqsave(&task->sigq_lock);
    if (act->sigq_slot >= 0 && act->sigq_slot < OS01_SIGQUEUE_MAX) {
        sigqueue_entry_t *e = &task->sigq[act->sigq_slot];
        if (e->used && e->sig == (uint8_t)sig && e->seq == act->sigq_seq)
            e->used = 0;
    }
    bool more_pending = false;
    for (int i = 0; i < OS01_SIGQUEUE_MAX; i++) {
        if (task->sigq[i].used && task->sigq[i].sig == (uint8_t)sig) {
            more_pending = true;
            break;
        }
    }
    if (!more_pending)
        __atomic_fetch_and(&task->signal, ~(int64_t)SIG_BIT(sig), __ATOMIC_ACQ_REL);
    spin_unlock_irqrestore(&task->sigq_lock, qf);

    uint64_t add_mask = act->sa_mask;
    if (!(act->sa_flags & SA_NODEFER))
        add_mask |= SIG_BIT(sig);
    add_mask &= ~(SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP));
    task->blocked |= (int64_t)add_mask;

    if (act->sa_flags & SA_RESETHAND) {
        task->sighand[sig].sa_handler = SIG_DFL;
        task->sighand[sig].sa_flags = 0;
        task->sighand[sig].sa_mask = 0;
        task->sighand[sig].sa_restorer = NULL;
    }
}

/* Unified signal posting helper.  Caller MUST hold task_list_lock.
 * Lock order: task_list_lock -> tg->lock -> sigq_lock (leaf) / rq->rq_lock (via task_wake). */
int sched_signal_post_info_locked(task_t *target, int sig,
                                  const signal_info_t *info)
{
    if (!target || sig <= 0 || sig >= NSIG)
        return -EINVAL;
    if (target->flags & PF_KTHREAD)
        return -EPERM;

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
                signal_drain_and_clear_mask(m, SIGNAL_STOP_MASK);
                if (__atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == TASK_STOPPED) {
                    was_stopped = true;
                    task_wake(m);
                }
            }
            spin_unlock_irqrestore(&tg->lock, tgf);
        } else {
            __atomic_fetch_add(&target->cont_seq, 1, __ATOMIC_ACQ_REL);
            signal_drain_and_clear_mask(target, SIGNAL_STOP_MASK);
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
            uint64_t qf = spin_lock_irqsave(&target->sigq_lock);
            signal_store_coalesced_locked(target, SIGCONT, info);
            __atomic_fetch_or(&target->signal, (int64_t)SIG_BIT(SIGCONT), __ATOMIC_RELEASE);
            spin_unlock_irqrestore(&target->sigq_lock, qf);
            if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE &&
                !((uint64_t)target->blocked & SIG_BIT(SIGCONT))) {
                task_wake(target);
            }
        }
        return 0;
    }

    if (signal_is_stop_sig(sig)) {
        if (tg) {
            uint64_t tgf = spin_lock_irqsave(&tg->lock);
            list_t *pos = tg->members.next;
            while (pos != &tg->members) {
                task_t *m = container_of(pos, task_t, tg_node);
                pos = pos->next;
                if (m->state != TASK_ZOMBIE)
                    signal_drain_and_clear_mask(m, SIG_BIT(SIGCONT));
            }
            spin_unlock_irqrestore(&tg->lock, tgf);
        } else {
            signal_drain_and_clear_mask(target, SIG_BIT(SIGCONT));
        }

        uint64_t qf = spin_lock_irqsave(&target->sigq_lock);
        signal_store_coalesced_locked(target, sig, info);
        __atomic_fetch_or(&target->signal, (int64_t)SIG_BIT(sig), __ATOMIC_RELEASE);
        spin_unlock_irqrestore(&target->sigq_lock, qf);

        if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE &&
            target->pid != 1) {
            bool wake = (sig == SIGSTOP);
            if (!wake) {
                bool blocked = ((uint64_t)target->blocked & SIG_BIT(sig)) != 0;
                void (*handler)(int) = target->sighand[sig].sa_handler;
                if (!blocked && handler != SIG_IGN)
                    wake = true;
            }
            if (wake)
                task_wake(target);
        }
        return 0;
    }

    if (sig == SIGKILL) {
        uint64_t qf = spin_lock_irqsave(&target->sigq_lock);
        __atomic_fetch_or(&target->signal, (int64_t)SIG_BIT(SIGKILL), __ATOMIC_RELEASE);
        spin_unlock_irqrestore(&target->sigq_lock, qf);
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
        return 0;
    }

    /* Real-time signals (32..64): FIFO per-instance enqueue up to OS01_SIGQUEUE_MAX. */
    if (sig >= SIGRTMIN_KERNEL && sig <= SIGRTMAX_KERNEL) {
        uint64_t qf = spin_lock_irqsave(&target->sigq_lock);
        int free_slot = -1;
        for (int i = 0; i < OS01_SIGQUEUE_MAX; i++) {
            if (!target->sigq[i].used) {
                free_slot = i;
                break;
            }
        }
        if (free_slot < 0) {
            if (info && info->si_code == SI_QUEUE) {
                spin_unlock_irqrestore(&target->sigq_lock, qf);
                return -EAGAIN;
            }
            /* Non-queued kill() fallback: keep pending bit set so signal isn't lost. */
            __atomic_fetch_or(&target->signal, (int64_t)SIG_BIT(sig), __ATOMIC_RELEASE);
            spin_unlock_irqrestore(&target->sigq_lock, qf);
            if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE)
                task_wake(target);
            return 0;
        }
        sigqueue_entry_t *e = &target->sigq[free_slot];
        e->used = 1;
        e->sig = (uint8_t)sig;
        e->si_code = info ? info->si_code : SI_USER;
        e->sender_pid = info ? info->sender_pid : 0;
        e->sender_uid = info ? info->sender_uid : 0;
        e->seq = ++target->sigq_seq;
        e->sigval_raw = info ? info->sigval_raw : 0;
        __atomic_fetch_or(&target->signal, (int64_t)SIG_BIT(sig), __ATOMIC_RELEASE);
        spin_unlock_irqrestore(&target->sigq_lock, qf);
        if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE)
            task_wake(target);
        return 0;
    }

    /* Other standard signals (1..31): coalesce info, set pending bit, wake TASK_INTERRUPTIBLE. */
    uint64_t qf = spin_lock_irqsave(&target->sigq_lock);
    signal_store_coalesced_locked(target, sig, info);
    __atomic_fetch_or(&target->signal, (int64_t)SIG_BIT(sig), __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&target->sigq_lock, qf);
    if (__atomic_load_n(&target->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE)
        task_wake(target);
    return 0;
}

void sched_signal_post_locked(task_t *target, int sig)
{
    (void)sched_signal_post_info_locked(target, sig, NULL);
}

int64_t task_send_signal_info(int64_t pid, int sig, const signal_info_t *info)
{
    if (sig < 0 || sig >= NSIG)
        return -EINVAL;
    int64_t ret = 0;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *target = task_find_by_pid_locked((int)pid);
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
        ret = sched_signal_post_info_locked(target, sig, info);
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return ret;
}

// ── task_send_signal ────────────────────────────────────────
// SMP-safe signal delivery: find task by pid under
// task_list_lock, check PF_KTHREAD / init protection,
// set signal bit, wake if interruptible.
int task_send_signal(int pid, int sig)
{
    return (int)task_send_signal_info(pid, sig, NULL);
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

bool syscall_is_restartable(uint64_t nr, uint64_t arg1, uint64_t arg3)
{
    switch (nr) {
    case SYS_read:
    case SYS_write:
    case SYS_readv:
    case SYS_writev:
    case SYS_waitpid:
    case SYS_wait4:
    case SYS_accept:
    case SYS_recvfrom:
    case SYS_sendto:
    case SYS_recvmsg:
    case SYS_sendmsg:
    case SYS_fcntl:
    case SYS_ioctl:
        return true;
    case SYS_futex:
        return (arg1 == FUTEX_WAIT && arg3 == 0);
    default:
        return false;
    }
}

