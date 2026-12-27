#include <sched/task.h>
#include <sched/preempt.h>
#include <sync/lockdep.h>
#include <sched/thread.h>
#include <sched/signal.h>
#include <sched/internal.h>
#include <sched/diag.h>
#include <sched/boot.h>
#include <arch/sched.h>
#include <percpu/percpu.h>
#include <kernel.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <arch/cpu.h>
#include <core/debug.h>
#include <core/panic.h>
#include <log/log.h>
#include <memory/slab.h>
#include <string.h>
#include <errno.h>
#include <core/assert.h>
#include <arch/features.h>
#include <selftest/sched_selftest_hooks.h>
#include <trace/event.h>

// ── Preemption flag ──────────────────────────────────────
// Now per-CPU (percpu_t.need_resched, offset 8 from GS base).
// Set by timer IRQ on every tick, cleared by schedule() after
// a context switch.  entry.S reads it via %gs:8.

// .lock = { .lock = 1L }: mm_t.lock is a spinlock_T whose own field is
// `lock`.  1 = unlocked; leaving it 0 would deadlock the first task that
// takes it (INIT_TASK points .mm at this struct).
mm_t init_mm = {
#ifndef OS01_HOST_TEST
    .vma_list = { .prev = &init_mm.vma_list, .next = &init_mm.vma_list },
#endif
    .lock = { .lock = 1L },
};

union task_union init_task_union __attribute__((__section__(".data.init_task"))) = {INIT_TASK(init_task_union.task)};


// init_thread (the idle task's saved context) is architecture-shaped:
// its definition lives in each architecture's task_arch.c (x86:
// kernel/arch/x86_64/cpu/task_arch.c; aarch64: Phase 3), so a common TU
// never names rsp/rip/fs/cr3.  The x86 system startup that used to live
// in task_init() below moved to kernel/arch/x86_64/cpu/sched_boot.c;
// the common idle publication / scheduler start it calls live in
// kernel/sched/boot.c.

// ── Global task list lock (SMP) ──────────────────────────
// Protects all traversals and modifications to
// init_task_union.task.list.  schedule() paths use
// spin_trylock_irqsave — if the lock is contended they
// skip one cycle (no deadlock possible).
spinlock_T task_list_lock = { .lock = 1L };

// ── Safe task-list iteration ─────────────────────────────
// Writers hold task_list_lock (see task_list_add() called from
// smp_boot_aps, do_fork, spawn_user_task), so concurrent readers
// in schedule() see consistent pointers.  The NULL guard below
// survives any remaining edge cases (e.g. memory corruption).
list_t *task_list_next(list_t *pos)
{
    list_t *next = pos->next;
    if ((uintptr_t)next < 0x1000) {
        log_err("[sched] list corruption at %p (next=%p) — breaking\n",
                (void *)pos, (void *)next);
        return NULL;
    }
    return next;
}

// ── Thread-safe task-list insertion ─────────────────────
// Called from smp_boot_aps() to add AP idle tasks while
// already-booted APs may be scanning the list in schedule().
void task_list_add(task_t *tsk)
{
    list_init(&tsk->list);
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    list_add_to_before(&init_task_union.task.list, &tsk->list);
    spin_unlock_irqrestore(&task_list_lock, flags);
}

__attribute__((noreturn)) static void idle_task_resume(void);
static int64_t blocker_state_snapshot(task_t *task);
void sched_notify_wait_parent_locked(task_t *parent);

/* Called on the incoming stack, after the architecture has stopped using
 * prev. A wake between schedule's dequeue and this point observes on_cpu
 * and leaves enqueueing to us. Use task_list_lock -> rq_lock when prev is
 * a zombie so orphan reparenting and self-reap responsibility are decided
 * atomically before on_cpu clears. No access to prev is allowed after
 * release: a waiter may immediately reap a zombie once on_cpu becomes zero. */
bool task_finish_switch(task_t *prev)
{
    /* prev is VALID until on_cpu clears below; everything the notify
     * needs is captured while the locks are held, and after the
     * unlock ONLY captured values are used — a waiter may reclaim a
     * zombie prev the instant on_cpu drops. */
    /* prev is still valid here: on_cpu has not been cleared. */
    sched_hook_before_finish_switch(prev);
    bool is_zombie = (__atomic_load_n(&prev->state, __ATOMIC_ACQUIRE) == TASK_ZOMBIE);
    uint64_t tl_flags = 0;
    if (is_zombie)
        tl_flags = spin_lock_irqsave(&task_list_lock);

    percpu_t *rq = &percpu_data[__atomic_load_n(&prev->cpu,
                                                __ATOMIC_ACQUIRE)];
    unsigned notify_target = rq->cpu_id;
    bool reenqueued = false;
    uint64_t flags = spin_lock_irqsave(&rq->rq_lock);
    bool self_reap = (prev->flags & PF_SELF_REAP) != 0;
    bool suppress_parent_wake = prev->tg &&
        __atomic_load_n(&prev->tg->live_threads, __ATOMIC_ACQUIRE) > 0;
    task_t *wake_parent = (prev->state == TASK_ZOMBIE && !self_reap && !suppress_parent_wake)
        ? prev->parent : NULL;

    if (prev->state == TASK_RUNNING && !prev->on_rq && prev != rq->idle) {
        enqueue_task(prev, rq);
        __atomic_store_n(&rq->need_resched, 1, __ATOMIC_RELEASE);
        reenqueued = true;
        sched_hook_finish_enqueued(prev);
    }
    __atomic_store_n(&prev->on_cpu, 0, __ATOMIC_RELEASE);
    if (!self_reap)
        sched_hook_note_mig_tail(prev);
    spin_unlock_irqrestore(&rq->rq_lock, flags);

    if (is_zombie) {
        /* Wake waiting user parent after prev->on_cpu == 0 (reapable),
         * while task_list_lock still protects wake_parent from reap. */
        if (wake_parent)
            sched_notify_wait_parent_locked(wake_parent);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
    }

    /* P2 wake producer: the wake-during-switch re-enqueue is a wake —
     * notify the (possibly remote) target through the same delivery
     * path as every other producer. */
    if (reenqueued && (int)notify_target != (int)cpu_id())
        sched_notify_remote_cpu(notify_target);

    return self_reap;
}

/* ── task_wake: mark RUNNING + enqueue (exported) ─── */
void task_wake(task_t *t)
{
    /*
     * Never enqueue the idle task — it is always RUNNING on its
     * CPU and must never appear on a runqueue.
     */
    if (t == percpu_data[__atomic_load_n(&t->cpu, __ATOMIC_ACQUIRE)].idle)
        return;

retry:
    ;
    /*
     * Read t->cpu locklessly (acquire, paired with the rq_lock-
     * protected release stores) — sched_balance may change it
     * concurrently.  We re-check both t->cpu and t->on_rq under the
     * acquired rq_lock to close the race window.
     */
    percpu_t *rq = &percpu_data[__atomic_load_n(&t->cpu, __ATOMIC_ACQUIRE)];
    uint64_t flags = spin_lock_irqsave(&rq->rq_lock);

    /* Serialize the state transition with the final switch-out check. */
    if (rq != &percpu_data[__atomic_load_n(&t->cpu, __ATOMIC_ACQUIRE)]) {
        spin_unlock_irqrestore(&rq->rq_lock, flags);
        goto retry;
    }
    t->state = TASK_RUNNING;

    /* Re-check on_rq under lock — sched_balance may have enqueued it.
     * ACQUIRE loads: the picker's RELEASE stores of on_rq/on_cpu are
     * guaranteed visible even when we locked a stale rq (t->cpu may
     * have been read before the picker synced it) — without this the
     * wakeup re-enqueues a task that is already committed to another
     * CPU (double-book -> both CPUs run it -> stack clobber). */
    if (__atomic_load_n(&t->on_rq, __ATOMIC_ACQUIRE)) {
        spin_unlock_irqrestore(&rq->rq_lock, flags);
        return;
    }

    /* [FIX-doublebook] Re-check on_cpu: a task that is RUNNING on a
     * CPU (or committed to run by schedule()'s pick, on_cpu=1 set
     * under the rq_lock) must never be woken/re-enqueued. */
    if (__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE)) {
        spin_unlock_irqrestore(&rq->rq_lock, flags);
        return;
    }

    /* Wakeup boost: prevent starvation by raising vruntime floor */
    uint64_t wake_vruntime = rq->min_vruntime > EEVDF_LATENCY
        ? rq->min_vruntime - EEVDF_LATENCY : 0;
    if (t->vruntime < wake_vruntime)
        t->vruntime = wake_vruntime;

    enqueue_task(t, rq);
    /* Keep t->cpu in sync with the actual rq.  Release store under the
     * rq_lock: lockless readers pair with it.  The notify target is
     * CAPTURED here — after the unlock, t may be reclaimed by its own
     * CPU (a woken self-reaper), so t->cpu must never be read again. */
    __atomic_store_n(&t->cpu, rq->cpu_id, __ATOMIC_RELEASE);
    unsigned notify_target = rq->cpu_id;

    spin_unlock_irqrestore(&rq->rq_lock, flags);

    if ((int)notify_target != (int)cpu_id())
        sched_notify_remote_cpu(notify_target);
}

// Global PID counter — atomic because spawn/fork/exec may
// race on different CPUs.
static volatile uint64_t pid_counter = 1;

pid_t alloc_pid(void)
{
    /* __atomic_fetch_add builtin: the old atomic_fetch_add wrapper is
     * not declared in any header the arch-neutral core includes
     * (aarch64 compile check, Phase 2 Task 3). */
    return (pid_t)__atomic_fetch_add(&pid_counter, 1, __ATOMIC_SEQ_CST);
}

// ── User-space init task pointer ─────────────────────────
// Explicitly registered once after PID 1 /bin/init spawns via
// sched_boot_register_user_init(); used for orphan adoption and init
// exit protection.
task_t *user_init_task = NULL;
int64_t  user_init_pid = 0;

int sched_boot_register_user_init(int64_t pid)
{
    if (pid != 1)
        return -EINVAL;

    int rc = -ESRCH;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *found = NULL;
    list_t *pos = init_task_union.task.list.next;
    while (pos != &init_task_union.task.list) {
        task_t *t = container_of(pos, task_t, list);
        pos = task_list_next(pos);
        if (t->pid == pid) {
            found = t;
            break;
        }
    }
    task_t *cur_init = __atomic_load_n(&user_init_task, __ATOMIC_ACQUIRE);
    if (!found) {
        rc = -ESRCH;
    } else if (!(found->flags & PF_PROCESS)) {
        rc = -EINVAL;
    } else if (cur_init && cur_init != found) {
        rc = -EINVAL;
    } else {
        __atomic_store_n(&user_init_pid, pid, __ATOMIC_RELEASE);
        __atomic_store_n(&user_init_task, found, __ATOMIC_RELEASE);
        rc = 0;
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return rc;
}

// Per-CPU scheduler guard — set to 1 by task_init() on each CPU.
// schedule() returns immediately before this point (ticks before
// the scheduler is set up are harmless no-ops).

/*
 * Wake a blocked task if its condition is met (P2 protocol, spec
 * §5.2a).  The state snapshot is taken under the target rq_lock, the
 * condition runs while task_list_lock is held, the blocker is cleared
 * under task_list_lock, and only then is the wake published.  After
 * the outer unlock the task is NEVER read again: the waking thread
 * may complete its blocker cleanup and exit as soon as the blocker is
 * gone, so a caller must not touch @task past this function.
 */
/* task_list_lock protects blocker metadata; state also has rq-only writers. */

/* Snapshot a task's CPU and state under the runqueue lock of the CPU it
 * sits on.  The task may migrate between the lockless t->cpu read and
 * the lock acquisition, so the CPU is re-read under the lock and the
 * snapshot is retried when it changed — the returned pair is always
 * consistent with one runqueue.  @cpu_out / @state_out may be NULL.
 * Lock order: the caller's locks → rq_lock (rq_lock is innermost). */
void task_cpu_state_snapshot(task_t *task, uint32_t *cpu_out, int64_t *state_out)
{
    for (;;) {
        unsigned raw = __atomic_load_n(&task->cpu, __ATOMIC_ACQUIRE);
        unsigned cpu = (raw < num_cpus) ? raw : 0;
        percpu_t *rq = &percpu_data[cpu];
        uint64_t flags = spin_lock_irqsave(&rq->rq_lock);
        /* Compare the RAW values: a clamped index must not be compared
         * against the unclamped field (that would never match). */
        if (raw != __atomic_load_n(&task->cpu, __ATOMIC_ACQUIRE)) {
            spin_unlock_irqrestore(&rq->rq_lock, flags);
            continue;
        }
        int64_t state = task->state;
        spin_unlock_irqrestore(&rq->rq_lock, flags);
        if (cpu_out)
            *cpu_out = cpu;
        if (state_out)
            *state_out = state;
        return;
    }
}

static int64_t blocker_state_snapshot(task_t *task)
{
    int64_t state = 0;
    task_cpu_state_snapshot(task, NULL, &state);
    return state;
}

/* True while this task's thread group has a cooperative group stop in
 * flight and the task has not yet joined it.  Blocker wake sites treat
 * this like a pending abort signal: a member that blocks *after* the
 * stop was initiated carries no stop-signal bit of its own, so without
 * this hook it would never wake, never join, and the parent's
 * WUNTRACED report would hang forever.  Waking it yields -EINTR from
 * blocker_wait, and the signal-delivery path routes the task into the
 * group stop (signal_dequeue_action priority 2 fires even with no
 * pending signal).  File-local: group-stop wake logic lives here and
 * the host-test blocker runtime mirrors the fields it reads. */
static inline bool sched_group_stop_pending(const task_t *t)
{
    return t && t->tg &&
           !t->tg->exiting && !t->tg->execing &&
           __atomic_load_n(&t->tg->group_stop_active, __ATOMIC_ACQUIRE);
}

static void blocker_wake_locked(task_t *task)
{
    // Only wake blocked tasks whose condition is actually met, or
    // whose blocker asked to be interrupted by a pending signal (the
    // scanner's signal branch routes through here too — spec §5.2a:
    // both paths clear the blocker before the wake is published).
    // The type pre-check lives here (not at the call sites): the
    // public entry's lock-free pre-check could read a stale field.
    int64_t state = blocker_state_snapshot(task);
    if (state != TASK_INTERRUPTIBLE && state != TASK_UNINTERRUPTIBLE)
        return;
    if (task->blocker.type == BLOCKER_NONE)
        return;
    bool cond = task->blocker.check && task->blocker.check(task);
    uint64_t abort_mask = __atomic_load_n(&task->abort_wait_signals,
                                          __ATOMIC_ACQUIRE);
    bool signal_wake = !cond && task->blocker.signal_can_wake && abort_mask &&
                       (__atomic_load_n(&task->signal, __ATOMIC_ACQUIRE) &
                        abort_mask) != 0;
    /* A group stop initiated after this task blocked must still reach
     * it — see sched_group_stop_pending() in sched/internal.h. */
    bool stop_wake = !cond && task->blocker.signal_can_wake &&
                     sched_group_stop_pending(task);
    if (!cond && !signal_wake && !stop_wake)
        return;

    // Wake: clear the blocker FIRST (under task_list_lock, which the
    // caller holds) so a resumed waiter cannot observe (or
    // double-clear) it, then publish the wake.
    task->blocker.type = BLOCKER_NONE;
    task->blocker.check = NULL;
    __atomic_store_n(&task->abort_wait_signals, 0, __ATOMIC_RELEASE);
    task_wake(task);
}

/*
 * Public wakeup entry (explicit wakeups, e.g. do_exit's SIGCHLD fast
 * path and the legacy selftest hook).  Callers must guarantee the
 * task is alive (a parent link, a join object or a test barrier) —
 * this function takes task_list_lock and MUST NOT be called with it
 * already held (the scanner uses blocker_wake_locked).
 */
void blocker_wake(task_t *task)
{
    if (!task)
        return;
    uint64_t flags = spin_lock_irqsave(&task_list_lock);
    blocker_wake_locked(task);
    spin_unlock_irqrestore(&task_list_lock, flags);
}

bool sched_task_parent_waitable_locked(const task_t *self, const task_t *parent)
{
    if (!self || !parent || parent == self)
        return false;
    task_t *bsp_idle = percpu_data[0].idle;
    if (bsp_idle && parent == bsp_idle)
        return (self->flags & PF_KERNEL_WAIT) != 0;
    return (parent->flags & PF_PROCESS) != 0 &&
           __atomic_load_n(&parent->state, __ATOMIC_ACQUIRE) != TASK_ZOMBIE;
}

void sched_notify_wait_parent_locked(task_t *parent)
{
    task_t *bsp_idle = percpu_data[0].idle;
    if (!parent || parent == bsp_idle ||
        !(parent->flags & PF_PROCESS) ||
        __atomic_load_n(&parent->state, __ATOMIC_ACQUIRE) == TASK_ZOMBIE) {
        return;
    }
    __atomic_fetch_or(&parent->signal, (1ULL << SIGCHLD), __ATOMIC_RELEASE);
    blocker_wake_locked(parent);
#ifdef SIG_DFL
    if (parent->blocker.type == BLOCKER_NONE &&
        blocker_state_snapshot(parent) == TASK_INTERRUPTIBLE) {
        if (__atomic_load_n(&parent->kq_sig_interest, __ATOMIC_ACQUIRE) &
            (1ULL << SIGCHLD)) {
            task_wake(parent);
        } else if (!(parent->blocked & (1ULL << (SIGCHLD - 1)))) {
            void (*chld_handler)(int) = parent->sighand[SIGCHLD].sa_handler;
            if (chld_handler != SIG_DFL && chld_handler != SIG_IGN)
                task_wake(parent);
        }
    }
#endif
}

void sched_notify_stop_parent_locked(task_t *parent)
{
    task_t *bsp_idle = percpu_data[0].idle;
    if (!parent || parent == bsp_idle ||
        !(parent->flags & PF_PROCESS) ||
        __atomic_load_n(&parent->state, __ATOMIC_ACQUIRE) == TASK_ZOMBIE) {
        return;
    }
    bool post_sigchld = true;
    if (parent->sighand[SIGCHLD].sa_flags & SA_NOCLDSTOP)
        post_sigchld = false;
    if (post_sigchld)
        __atomic_fetch_or(&parent->signal, (1ULL << SIGCHLD), __ATOMIC_RELEASE);
    blocker_wake_locked(parent);
#ifdef SIG_DFL
    if (post_sigchld &&
        parent->blocker.type == BLOCKER_NONE &&
        blocker_state_snapshot(parent) == TASK_INTERRUPTIBLE) {
        if (__atomic_load_n(&parent->kq_sig_interest, __ATOMIC_ACQUIRE) &
            (1ULL << SIGCHLD)) {
            task_wake(parent);
        } else if (!(parent->blocked & (1ULL << (SIGCHLD - 1)))) {
            void (*chld_handler)(int) = parent->sighand[SIGCHLD].sa_handler;
            if (chld_handler != SIG_DFL && chld_handler != SIG_IGN)
                task_wake(parent);
        }
    }
#endif
}

static bool sched_pgrp_orphaned_for_stop_locked(pid_t pgrp);

void sched_do_stop(int sig, uint32_t expected_cont_seq)
{
    task_t *cur = current;
    if (!cur || cur->pid == 1 || (cur->flags & PF_KTHREAD))
        return;

    /* POSIX XSH 2.4.3: a member of an orphaned process group must not
     * stop in response to SIGTSTP/SIGTTIN/SIGTTOU — those are discar-
     * ded (the stop signal bit was already consumed at dequeue, so
     * dropping the stop here is the discard).  SIGSTOP keeps stopping.
     * Orphanhood is a GROUP-wide property (each member evaluated
     * against its own session): a fork+setsid child sharing its
     * parent's pgrp across sessions must not inherit the parent's
     * in-session ancestry as its own clearance. */
    if (sig != SIGSTOP) {
        uint64_t of = spin_lock_irqsave(&task_list_lock);
        bool orphaned = sched_pgrp_orphaned_for_stop_locked(cur->pgrp);
        spin_unlock_irqrestore(&task_list_lock, of);
        if (orphaned)
            return;
    }

    thread_group_t *tg = cur->tg;
    if (!tg) {
        uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
        if ((__atomic_load_n(&cur->signal, __ATOMIC_ACQUIRE) & (1ULL << SIGKILL)) != 0 ||
            __atomic_load_n(&cur->cont_seq, __ATOMIC_ACQUIRE) != expected_cont_seq) {
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            return;
        }
        uint32_t c = __atomic_load_n(&cur->cpu, __ATOMIC_ACQUIRE);
        percpu_t *rq = &percpu_data[c];
        uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
        cur->stop_sig = sig;
        cur->wait_stop_pending = true;
        cur->wait_cont_pending = false;
        __atomic_store_n(&cur->state, TASK_STOPPED, __ATOMIC_RELEASE);
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);

        sched_notify_stop_parent_locked(cur->parent);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);

        while (__atomic_load_n(&cur->state, __ATOMIC_ACQUIRE) == TASK_STOPPED)
            schedule();
        return;
    }

    /* Multi-threaded process group stop (lock order: task_list_lock -> tg->lock -> rq_lock). */
    uint64_t ipi_mask = 0;
    uint32_t my_cpu = cpu_id();

    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    uint64_t tgf = spin_lock_irqsave(&tg->lock);
    if (tg->exiting || tg->execing ||
        (__atomic_load_n(&cur->signal, __ATOMIC_ACQUIRE) & (1ULL << SIGKILL)) != 0 ||
        __atomic_load_n(&tg->cont_seq, __ATOMIC_ACQUIRE) != expected_cont_seq) {
        spin_unlock_irqrestore(&tg->lock, tgf);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        return;
    }

    if (!tg->group_stop_active) {
        tg->group_stop_active = true;
        tg->group_stop_sig = sig;
        tg->stopped_threads = 0;

        list_t *pos = tg->members.next;
        while (pos != &tg->members) {
            task_t *m = container_of(pos, task_t, tg_node);
            pos = pos->next;
            if (m == cur || m->state == TASK_ZOMBIE)
                continue;
            /* Make sure every member carries the stop signal bit.  A
             * member that never dequeued it (e.g. targeted via tgkill,
             * or blocked since before the post) would otherwise sleep
             * with no pending stop and never join — the initiator's
             * WUNTRACED report would hang.  Idempotent: members that
             * already have the bit keep it; SIGCONT clears the whole
             * stop mask. */
            __atomic_fetch_or(&m->signal, (uint64_t)1 << sig,
                              __ATOMIC_ACQ_REL);
            if (__atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == TASK_INTERRUPTIBLE) {
                task_wake(m);
            } else if (__atomic_load_n(&m->on_cpu, __ATOMIC_ACQUIRE) != 0) {
                uint32_t mc = __atomic_load_n(&m->cpu, __ATOMIC_ACQUIRE);
                if (mc != my_cpu && mc < 64)
                    ipi_mask |= (1ULL << mc);
            }
        }
    }

    uint32_t c = __atomic_load_n(&cur->cpu, __ATOMIC_ACQUIRE);
    percpu_t *rq = &percpu_data[c];
    uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
    __atomic_store_n(&cur->state, TASK_STOPPED, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&rq->rq_lock, rq_flags);

    tg->stopped_threads++;
    bool notify_parent = false;
    task_t *leader = tg->leader;
    task_t *parent = leader ? leader->parent : NULL;
    if (tg->stopped_threads >= __atomic_load_n(&tg->live_threads, __ATOMIC_ACQUIRE) &&
        leader && leader->state != TASK_ZOMBIE) {
        leader->stop_sig = tg->group_stop_sig;
        leader->wait_stop_pending = true;
        leader->wait_cont_pending = false;
        notify_parent = true;
    }
    spin_unlock_irqrestore(&tg->lock, tgf);

    if (notify_parent)
        sched_notify_stop_parent_locked(parent);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    while (ipi_mask) {
        unsigned target_cpu = (unsigned)__builtin_ctzll(ipi_mask);
        ipi_mask &= (ipi_mask - 1ULL);
        sched_notify_remote_cpu(target_cpu);
    }

    while (__atomic_load_n(&cur->state, __ATOMIC_ACQUIRE) == TASK_STOPPED)
        schedule();
}

bool sched_pgrp_is_orphaned_locked(pid_t pgrp, pid_t session)
{
    if (pgrp <= 0)
        return false;
    list_t *p = init_task_union.task.list.next;
    while (p != &init_task_union.task.list) {
        task_t *m = container_of(p, task_t, list);
        p = task_list_next(p);
        if ((m->flags & PF_KTHREAD) || m->state == TASK_ZOMBIE)
            continue;
        if (m->pgrp != pgrp)
            continue;
        task_t *par = m->parent;
        if (par && !(par->flags & PF_KTHREAD) &&
            par->state != TASK_ZOMBIE &&
            par->session == session &&
            par->pgrp != pgrp) {
            return false;
        }
    }
    return true;
}

/* Group-wide orphan test for the stop-discard gate (POSIX 2.4.3): the
 * process group is orphaned when EVERY live member's parent is outside
 * that member's session or is a zombie.  Unlike the session-scoped
 * sched_pgrp_is_orphaned_locked() (TTY path), members are evaluated
 * against their OWN session, and a parent in the member's session
 * clears the group even when it shares the member's pgrp — the session
 * is what matters for job-control notification reachability. */
static bool sched_pgrp_orphaned_for_stop_locked(pid_t pgrp)
{
    if (pgrp <= 0)
        return false;
    list_t *p = init_task_union.task.list.next;
    while (p != &init_task_union.task.list) {
        task_t *m = container_of(p, task_t, list);
        p = task_list_next(p);
        if ((m->flags & PF_KTHREAD) || m->state == TASK_ZOMBIE)
            continue;
        if (m->pgrp != pgrp)
            continue;
        task_t *par = m->parent;
        /* POSIX 2.4.3: a parent in the member's own session clears the
         * group regardless of which pgrp the parent belongs to. */
        if (par && !(par->flags & PF_KTHREAD) &&
            par->state != TASK_ZOMBIE &&
            par->session == m->session) {
            return false;
        }
    }
    return true;
}

static void sched_orphan_pgrp_cleanup_locked(pid_t pgrp, pid_t session)
{
    if (!sched_pgrp_is_orphaned_locked(pgrp, session))
        return;

    bool has_stopped = false;
    list_t *p = init_task_union.task.list.next;
    while (p != &init_task_union.task.list) {
        task_t *m = container_of(p, task_t, list);
        p = task_list_next(p);
        if ((m->flags & PF_KTHREAD) || m->state == TASK_ZOMBIE)
            continue;
        if (m->pgrp == pgrp &&
            __atomic_load_n(&m->state, __ATOMIC_ACQUIRE) == TASK_STOPPED) {
            has_stopped = true;
            break;
        }
    }
    if (!has_stopped)
        return;

    /* POSIX: send SIGHUP followed by SIGCONT to each process in the newly
     * orphaned process group containing stopped members. */
    p = init_task_union.task.list.next;
    while (p != &init_task_union.task.list) {
        task_t *m = container_of(p, task_t, list);
        p = task_list_next(p);
        if ((m->flags & PF_KTHREAD) || m->state == TASK_ZOMBIE)
            continue;
        if (m->pgrp != pgrp)
            continue;
        if ((m->flags & PF_THREAD) && m->tg && m->tg->leader &&
            m->tg->leader->state != TASK_ZOMBIE)
            continue;
        sched_signal_post_locked(m, SIGHUP);
        sched_signal_post_locked(m, SIGCONT);
    }
}

void sched_reparent_children_locked(task_t *self, list_t *reap_head)
{
    task_t *bsp_idle = percpu_data[0].idle;
    task_t *init_task = __atomic_load_n(&user_init_task, __ATOMIC_ACQUIRE);
    task_t *init_target = (init_task && self != init_task)
        ? init_task : NULL;
    task_t *reparent_to = init_target ? init_target : bsp_idle;
    bool notify_init_orphan = false;
    pid_t cand_pgrp[16];
    pid_t cand_sess[16];
    int ncand = 0;

    if (reparent_to) {
        list_t *p = init_task_union.task.list.next;
        while (p != &init_task_union.task.list) {
            task_t *child = container_of(p, task_t, list);
            p = task_list_next(p);
            if (child->parent != self)
                continue;
            child->parent = reparent_to;
            if (child->state != TASK_ZOMBIE && !(child->flags & PF_KTHREAD) &&
                child->pgrp > 0 && ncand < 16) {
                bool dup = false;
                for (int i = 0; i < ncand; i++) {
                    if (cand_pgrp[i] == child->pgrp && cand_sess[i] == child->session) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    cand_pgrp[ncand] = child->pgrp;
                    cand_sess[ncand] = child->session;
                    ncand++;
                }
            }
            if (child->state == TASK_ZOMBIE) {
                if (init_target) {
                    if (__atomic_load_n(&child->on_cpu, __ATOMIC_ACQUIRE) == 0)
                        notify_init_orphan = true;
                } else {
                    list_del(&child->list);
                    if (__atomic_load_n(&child->on_cpu, __ATOMIC_ACQUIRE) == 0) {
                        list_add_to_before(reap_head, &child->list);
                    } else {
                        child->list.next = NULL;
                        child->list.prev = NULL;
                        child->flags |= PF_SELF_REAP;
                    }
                }
            }
        }
    }

    for (int i = 0; i < ncand; i++)
        sched_orphan_pgrp_cleanup_locked(cand_pgrp[i], cand_sess[i]);

    if (notify_init_orphan)
        sched_notify_wait_parent_locked(init_target);
}

void task_publish_process_exit(task_t *self, uint64_t status, list_t *reap_head)
{
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    sched_reparent_children_locked(self, reap_head);

    task_t *parent = self->parent;
    bool waitable_parent = sched_task_parent_waitable_locked(self, parent);

    percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu, __ATOMIC_ACQUIRE)];
    uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
    self->exit_code = status;
    self->wait_stop_pending = false;
    self->wait_cont_pending = false;
    __atomic_store_n(&self->on_cpu, 1, __ATOMIC_RELEASE);
    if (!waitable_parent) {
        list_del(&self->list);
        self->list.next = NULL;
        self->list.prev = NULL;
        self->flags |= PF_SELF_REAP;
    }
    __atomic_store_n(&self->state, TASK_ZOMBIE, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&rq->rq_lock, rq_flags);

    spin_unlock_irqrestore(&task_list_lock, tl_flags);
}

/*
 * Scan all tasks for blocked ones whose conditions are now met.
 *
 * Called from schedule() under task_list_lock — the blocker-wakeup
 * backstop.  (The old zombie reaper is gone; this is NOT a reaper.)
 *
 * Also handles signal-based wakeup: if a blocker has signal_can_wake=true
 * and the blocked task has pending signals, wake it with -EINTR return.
 */
void sched_unblock_blocked(void)
{  // Caller MUST hold task_list_lock (only called from schedule()).
    list_t *pos = init_task_union.task.list.next;
    while (pos != &init_task_union.task.list) {
        if ((uintptr_t)pos < 0x1000) {
            log_err("[sched] unblock scan: corrupted list pointer %p, breaking\n",
                    (void *)pos);
            break;
        }
        task_t *t = container_of(pos, task_t, list);
        pos = task_list_next(pos);

        /* P2 (spec §5.2a): the scan may target ANY CPU's task — the
         * SGI wakeup delivered the notification cross-CPU, so the P1
         * skip-non-CPU0 restriction is gone.  The state snapshot is
         * taken under the target rq_lock (inside the helper); the
         * condition/signal handling both clear the blocker BEFORE the
         * wake is published. */
        if (blocker_state_snapshot(t) != TASK_INTERRUPTIBLE)
            continue;
        if (t->blocker.type == BLOCKER_NONE)
            continue;

        if (sched_hook_skip_blocker_scan(t))
            continue;
        bool was_scan_woken = t->blocker.check && t->blocker.check(t);
        uint64_t abort_mask = __atomic_load_n(&t->abort_wait_signals,
                                              __ATOMIC_ACQUIRE);
        bool signal_wake = t->blocker.signal_can_wake && abort_mask &&
                           (__atomic_load_n(&t->signal, __ATOMIC_ACQUIRE) &
                            abort_mask) != 0;
        bool stop_wake = t->blocker.signal_can_wake &&
                         sched_group_stop_pending(t);
        if (was_scan_woken || signal_wake || stop_wake) {
            blocker_wake_locked(t);
            sched_hook_ap_scan_woke(t);
            sched_hook_observe_scan_wake(t);
        }
        /* (both branches clear-then-wake inside blocker_wake_locked) */
    }
}

/*
 * Block the current task until condition is met or signal arrives.
 *
 * 1. Checks condition first via callback — if already true, returns 0 immediately.
 *    This closes the SMP race window that the old do_waitpid pattern had.
 * 2. If condition not met: installs blocker, marks as TASK_INTERRUPTIBLE.
 * 3. Double-checks condition (one more time — catches edge case between step 1 and 2).
 * 4. Calls schedule().
 * 5. On return: clears blocker, returns 0 (condition met) or -EINTR (signal woke us).
 */
int blocker_wait(blocker_check_t check, int type, bool signal_can_wake)
{
    task_t *self = current;
    // It doesn't make sense to call blocker_wait in an interrupt handler
    // or with a NULL check callback.
    if (!check)
        return -EINVAL;

    // P2 protocol (spec §5.2a): the callback, the blocker install, the
    // double-check, the immediate-return cleanup and the resume
    // cleanup all run UNDER task_list_lock; state changes nest the
    // target rq_lock (task_list_lock -> rq_lock, the frozen order).
    // schedule() and the test before-switch hook run with BOTH locks
    // released — a waker holding task_list_lock can then complete the
    // whole cleanup (clear blocker -> wake) before we sleep, and the
    // double-check below closes the lost-wakeup window.
    uint64_t entry_flags = spin_lock_irqsave(&task_list_lock);

    // Step 1: Check condition first — if already met, don't block at all.
    // This is the critical part that prevents lost-wakeup: even if the
    // caller already checked, we re-check here atomically before sleeping.
    if (check(self)) {
        spin_unlock_irqrestore(&task_list_lock, entry_flags);
        return 0;
    }

    // Step 2: Install blocker and publish interruptible-signal snapshot
    uint64_t abort_mask = signal_can_wake ? signal_abort_mask(self) : 0;
    self->blocker.type = type;
    self->blocker.check = check;
    self->blocker.signal_can_wake = signal_can_wake;
    __atomic_store_n(&self->abort_wait_signals, abort_mask, __ATOMIC_RELEASE);

    // Step 3: Set interruptible state (nested rq_lock under the
    // task_list_lock we already hold).
    {
        percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu,
                                                    __ATOMIC_ACQUIRE)];
        uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
        self->state = TASK_INTERRUPTIBLE;
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
    }

    // Step 4: Double-check condition (priority) and pending signals
    // (our state change is visible now; a concurrent waker might have
    // already run its cleanup — if so, don't call schedule()).
    if (check(self)) {
        self->blocker.type = BLOCKER_NONE;
        self->blocker.check = NULL;
        __atomic_store_n(&self->abort_wait_signals, 0, __ATOMIC_RELEASE);
        {
            percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu,
                                                        __ATOMIC_ACQUIRE)];
            uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
            self->state = TASK_RUNNING;
            spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
        }
        spin_unlock_irqrestore(&task_list_lock, entry_flags);
        return 0;
    }
    if ((abort_mask &&
         (__atomic_load_n(&self->signal, __ATOMIC_ACQUIRE) & abort_mask) != 0) ||
        sched_group_stop_pending(self)) {
        self->blocker.type = BLOCKER_NONE;
        self->blocker.check = NULL;
        __atomic_store_n(&self->abort_wait_signals, 0, __ATOMIC_RELEASE);
        {
            percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu,
                                                        __ATOMIC_ACQUIRE)];
            uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
            self->state = TASK_RUNNING;
            spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
        }
        spin_unlock_irqrestore(&task_list_lock, entry_flags);
        return -EINTR;
    }

    /* Keep local IRQs masked across task_list_lock release into schedule()
     * so a local timer tick cannot fire between unlock and context switch. */
    spin_unlock(&task_list_lock);

    // Step 5: Give up CPU. schedule() will run sched_unblock_blocked()
    // which finds us and wakes us when the condition is met.
    // We may also be woken explicitly by blocker_wake() from do_exit().
    sched_hook_before_block_switch(self);
    schedule();
    arch_local_irq_restore(entry_flags);
    // Woke up — clear blocker and check why (back under
    // task_list_lock: the waker cleared it under the same lock).
    uint64_t resume_flags = spin_lock_irqsave(&task_list_lock);
    self->blocker.type = BLOCKER_NONE;
    self->blocker.check = NULL;
    __atomic_store_n(&self->abort_wait_signals, 0, __ATOMIC_RELEASE);
    {
        percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu,
                                                    __ATOMIC_ACQUIRE)];
        uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
        self->state = TASK_RUNNING;
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
    }
    /* Callback can traverse the task list (waitpid); keep lifetime ownership
     * until the interruption decision is complete, without holding rq_lock.
     * Use our local abort_mask snapshot even if a remote waker cleared
     * self->abort_wait_signals; the group-stop hook reads live state (it
     * stays set until we join or SIGCONT lands). */
    bool interrupted = ((abort_mask &&
                         ((__atomic_load_n(&self->signal, __ATOMIC_ACQUIRE) &
                           abort_mask) != 0)) ||
                        sched_group_stop_pending(self)) &&
                       !check(self);
    spin_unlock_irqrestore(&task_list_lock, resume_flags);
    return interrupted ? -EINTR : 0;

}

void schedule(void)
{
    percpu_t *rq = this_cpu();
    if (!rq || !__atomic_load_n(&rq->scheduler_ok, __ATOMIC_ACQUIRE))
        return;

    /* IRQ-return preemption is filtered before reaching this point.
     * An explicit schedule under a spinlock is a caller bug. Never let
     * another task inherit this CPU's nonzero nesting depth. */
    lockdep_check_schedule(__FILE__, __LINE__);
    if (preempt_count()) {
        __atomic_store_n(&rq->need_resched, 1, __ATOMIC_RELEASE);
        return;
    }

    // [FIX] Nested-schedule guard (Linux preempt_count idea):
    // the resume path re-opens IRQs before the epilogue returns, so
    // a tick in that window calls do_resched -> schedule() on top of
    // this invocation.  Nested schedule() re-picks/re-switches and
    // corrupts the outer switch frames (RIP=2, rax=0x202 crash).
    // With the flag set, the nested call returns immediately: the
    // outer call has already chosen next and will finish switching.
    if (current->in_schedule) {
        sched_hook_observe_nested_schedule();
        return;
    }
    current->in_schedule = 1;
    // On-CPU: our kernel stack is in use.  A waiter must not free us
    // even after do_exit sets ZOMBIE (final schedule is still
    // running on this stack).
    __atomic_store_n(&current->on_cpu, 1, __ATOMIC_RELEASE);

    // [FIX] IRQs must stay OFF for the whole schedule() body.
    // Otherwise the tick's do_resched path re-enters schedule()
    // on top of this invocation (nested schedule), corrupting
    // run-queue state and interrupt frames — the intermittent #PF.
    // Saved in current->thread->sched_flags, NOT a per-CPU global:
    // the global gets overwritten by the next task calling
    // schedule() on this CPU, so on resume this task would restore
    // another task's flags.  Per-task storage survives any number
    // of intervening schedules by other tasks.
    current->thread->sched_flags = arch_local_irq_save();

    rq->schedule_count++;
    sched_hook_note_sched_entry(
        rq->cpu_id, current == rq->idle,
        __atomic_load_n(&rq->need_resched, __ATOMIC_RELAXED));

    // ── Hang detector ──────────────────────────────────
    if (rq->watchdog_counter >= HANG_THRESHOLD) {
        log_info("[hang] CPU %u recovered (watchdog=%lu ticks)\n",
                 (unsigned)cpu_id(), (unsigned long)rq->watchdog_counter);
        hang_dump_all();
    }
    rq->watchdog_counter = 0;

    // ── 1. Update current task's vruntime ──────────────────
    if (OS01_SCHED_CHARGE_ON_SWITCH)
        update_curr(current);

    // ── 2. Dequeue + conditional re-enqueue current ─────────
    {
        uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
        if (current->on_rq)
            dequeue_task(current, rq);
        if (current->state == TASK_RUNNING && current != rq->idle)
            enqueue_task(current, rq);
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
    }
    sched_hook_observe_block_enqueue(current);
    sched_hook_after_dequeue(current);

    // ── 3. Wake blocked tasks whose condition is now met ──
    // (was inside the old zombie-reaper critical section; now
    // standalone — this is the blocker-wakeup backstop, NOT a reaper.)
    // P1 policy (spec §4): the scan runs only where the architecture
    // admits it (x86 everywhere; aarch64 BSP only) — a closed gate
    // does not even take task_list_lock.
    if (arch_sched_scan_blockers()) {
        uint64_t ub_flags = spin_lock_irqsave(&task_list_lock);
        sched_unblock_blocked();
        spin_unlock_irqrestore(&task_list_lock, ub_flags);
    }

    // ── 3.5 Load balancing ───────────────────────────────
    sched_balance(rq);

    // ── 4. Pick next task (rbtree O(log n)) ─────────────────
    // The pending reschedule request is consumed HERE, inside the
    // rq_lock-protected pick decision (relaxed store: the lock orders
    // it against the remote release-store publishers).  A notification
    // that raced this section either published its task before the
    // lock (seen by pick_eevdf) or publishes need_resched after the
    // unlock — it can never be erased by this clear.
    task_t *next;
    {
        uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
        next = pick_eevdf(rq);
        if (next && next != rq->idle) {
            dequeue_task(next, rq);
            // [FIX-doublebook] next is COMMITTED to this CPU: from
            // now until switch_to + resume it is off-rq but about to
            // run.  Without on_cpu=1 here, another CPU's task_wake /
            // blocker_wake / sched_unblock_blocked sees on_rq==false
            // in the window and re-enqueues next onto ITS runqueue —
            // both CPUs then run the same task (stack clobber,
            // garbage rbp, RIP=user-data crash).  on_cpu=1 closes
            // the window: task_wake skips on_cpu tasks.
            // RELEASE: paired with task_wake's ACQUIRE on_cpu load.
            __atomic_store_n(&next->on_cpu, 1, __ATOMIC_RELEASE);
            sched_hook_note_mig_pick(next, rq->cpu_id);
            // [FIX-cpu-sync] keep t->cpu == the runqueue it sits on.
            // schedule() never updated next->cpu at pick time, so a
            // task could run on CPU0 with a stale t->cpu=1.  task_wake
            // locks percpu_data[t->cpu] (CPU1's rq) which does NOT
            // serialize against this CPU0 pick (CPU0's rq) — wakeup in
            // the pick->switch_to window re-enqueues next onto CPU1
            // and both CPUs run it.  Syncing cpu under the same lock
            // makes task_wake's lock == this lock -> on_rq/on_cpu
            // re-checks actually serialize.
            // RELEASE store: lockless readers (notify target capture,
            // the ARM scanner skip) pair with it.
            __atomic_store_n(&next->cpu, rq->cpu_id, __ATOMIC_RELEASE);
            if (next != current || next->vruntime >= next->deadline) {
                uint64_t cur_min = __atomic_load_n(&rq->min_vruntime,
                                                   __ATOMIC_RELAXED);
                if (next->vruntime > cur_min)
                    __atomic_store_n(&rq->min_vruntime, next->vruntime,
                                     __ATOMIC_RELAXED);
            }
        }
        __atomic_store_n(&rq->need_resched, 0, __ATOMIC_RELAXED);
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
    }

    // ── 5. Fallback to idle ─────────────────────────────────
    if (!next || next->state != TASK_RUNNING) {
        if (next)
            log_err("sched: orphan task %d (state=%ld), falling back to idle\n",
                    (int)next->pid, (long)next->state);
        next = rq->idle;
        if (!next) {
            arch_local_irq_restore(current->thread->sched_flags);
            current->in_schedule = 0;
            return;
        }
    }

    // ── 6. Preemption guard: a real switch needs a DIFFERENT task.
    //        Every next == current takes this no-switch IRQ-restore /
    //        guard-clear path, irrespective of vruntime — a self
    //        switch_to would only round-trip our own context, and the
    //        architecture tail must never finish/free the running task
    //        (spec §5.1: the scheduler skips every self-switch). Always
    //        skip idle→idle.
    if (next == current) {
        // need_resched was already consumed inside the pick decision
        // (the rq_lock-protected clear); nothing to clear here — a
        // post-unlock clear could erase a notification that arrived
        // after the decision.
        arch_local_irq_restore(current->thread->sched_flags);
        current->in_schedule = 0;
        return;
    }

    // Idle task thread->rip is 0 until its first switch_to.  Arm the
    // first continuation through the arch hook (x86 writes the common C
    // idle_task_resume, and only while rip is still 0 — never the
    // different assembly idle_resume in entry.S).  When schedule() runs
    // from the idle loop with an empty rbtree, next==current==idle and
    // the preemption guard already returned; the FIRST real switch-in
    // is what needs the continuation.
    if (next == rq->idle)
        arch_task_prepare_first_switch(next, idle_task_resume);

    // [DIAG-5]/[DIAG-5b]: verify our own previous context before
    // switch_to's asm writes through it.  The two x86 checks (sane
    // kernel-heap thread pointer; saved rsp inside our task_union) are
    // arch-owned — see arch_task_check_prev(); common core no longer
    // reads thread->rip / thread->rsp / thread->rsp0 directly.
    arch_task_check_prev(current);
    if (next != current)
        sched_hook_observe_switch_tasks(current, next);
    event_trace_emit(EVENT_SCHED_SWITCH, (uint64_t)current->pid, (uint64_t)next->pid);
    switch_to(current, next);
    // Resumed here when this task is switched back: we are running
    // again — stack in use, so on_cpu = 1.
    __atomic_store_n(&current->on_cpu, 1, __ATOMIC_RELEASE);
    // IRQs stay DISABLED (cli from switch_to).  Do NOT popfq here:
    // re-opening IRQs before the epilogue ret creates a tick window
    // where do_resched runs a nested schedule() over the live resume
    // frame -> RIP=2 (rbx==rbp, rsp-saved-0xf0 crash signature).
    // Callers restore IRQ state: iret/sysret to userspace, or an
    // explicit arch_local_irq_enable() in kernel-side loops.
    // Leave schedule() — allow a real (non-nested) call next time.
    current->in_schedule = 0;
}

// ── Idle task entry ─────────────────────────────────────────
// Called when switch_to first resumes an idle task that was
// never previously switched away from (thread->rip == 0).
// The idle task is always RUNNING but never on a runqueue —
// schedule() falls back to it when the rbtree is empty.
__attribute__((noreturn)) void sched_idle_loop(void)
{
    percpu_t *cpu = this_cpu();

    while (1) {
        arch_cpu_halt();
        if (__atomic_load_n(&cpu->need_resched, __ATOMIC_ACQUIRE)) {
            schedule();
            // schedule() returns with IRQs disabled; halt needs IRQs enabled.
            arch_local_irq_enable();
        }
    }
}

__attribute__((noreturn)) static void idle_task_resume(void)
{
    // First switch-IN does NOT resume through schedule()'s resume
    // label (thread->rip was 0, so we start here directly).  The
    // in_schedule guard set by that schedule() call is still 1 —
    // clear it, or every future schedule() on this CPU bails out as
    // "nested" and no other task ever runs (terminal hang).
    current->in_schedule = 0;
    // switch_to left IRQs disabled (cli).  hlt() needs IF=1 to be
    // woken by the tick — same as ap_entry() does for APs.
    arch_local_irq_enable();

    sched_idle_loop();
}

#ifndef OS01_HOST_TEST
#include <arch/context.h>
#include <fs/file.h>

/* Allocate a 16-byte-alignable FPU/SIMD save area.  Returns the raw
 * kmalloc pointer (for kfree); callers align up to 16 bytes before use. */
void *fpu_area_alloc(void)
{
    char *raw = (char *)kmalloc(ARCH_FPU_STATE_SIZE + 16);
    if (!raw)
        return NULL;
    char *aligned = (char *)(((uintptr_t)raw + 15) & ~(uintptr_t)15);
    memset(aligned, 0, ARCH_FPU_STATE_SIZE);
    arch_fpu_init_state(aligned);
    return raw;
}

void context_run_return_work(struct pt_regs *frame, enum context_return_mode mode)
{
    if (mode == CONTEXT_RETURN_FULL) {
        /* Leave need_resched pending. Deferred work may itself take a
         * lock held by the interrupted task. */
        if (preempt_count())
            return;
        arch_context_run_deferred_work();
        if (!arch_context_reschedule_return(frame))
            return;
    }
    arch_context_deliver_return_signals(frame, mode);
}

/* Locate a task by pid under task_list_lock and pin its fd table so a
 * /proc reader can inspect it without racing do_exit. */
files_t *task_files_pin_by_pid(int pid)
{
    files_t *fs = NULL;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *t = task_find_by_pid_locked(pid);
    if (t && t->files) {
        fs = t->files;
        files_pin(fs);
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return fs;
}
#endif /* !OS01_HOST_TEST */
