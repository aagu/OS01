#include <sched/task.h>
#include <sched/thread.h>
#include <sched/internal.h>
#include <percpu/percpu.h>
#include <arch/spinlock.h>
#include <memory/uaccess.h>
#include <core/debug.h>
#include <log/log.h>
#include <selftest/exec.h>
#include <selftest/sched_selftest_hooks.h>
#include <kernel.h>
#include <errno.h>
#include <uapi/resource.h>
#include <time/clockevent.h>

static inline bool wait_caller_is_idle(const task_t *waiter)
{
    if (!waiter)
        return false;
    if (percpu_data && percpu_data[0].idle && waiter == percpu_data[0].idle)
        return true;
    return (waiter->flags & PF_KTHREAD) != 0;
}

static bool waitpid_matches(task_t *waiter, task_t *child, int64_t pid)
{
    if (!waiter || !child)
        return false;
    if (child->flags & PF_THREAD)
        return false;
    task_t *leader = task_group_leader(waiter);
    if (child->parent != leader)
        return false;
    if (wait_caller_is_idle(waiter) && !(child->flags & PF_KERNEL_WAIT))
        return false;
    if (pid > 0)
        return child->pid == pid;
    if (pid == -1)
        return true;
    if (pid == 0)
        return child->pgrp == leader->pgrp;
    /* pid < -1: match children in process group -pid */
    return child->pgrp == (pid_t)(-pid);
}

static bool waitpid_is_ready(task_t *child)
{
    if (!child ||
        child->state != TASK_ZOMBIE ||
        __atomic_load_n(&child->on_cpu, __ATOMIC_ACQUIRE) != 0)
        return false;
    if (child->tg && __atomic_load_n(&child->tg->live_threads, __ATOMIC_ACQUIRE) > 0)
        return false;
    return true;
}

/*
 * Blocker condition callback for do_waitpid.
 * Returns true when a waited-for child has become reapable TASK_ZOMBIE,
 * or has a pending WUNTRACED/WCONTINUED state change matching options.
 */
static bool waitpid_should_unblock(task_t *waiter)
{
    int64_t target_pid = waiter->blocker_data.waited_pid;
    int options = waiter->waited_options;
    list_t *pos = init_task_union.task.list.next;

    while (pos != &init_task_union.task.list) {
        if ((uintptr_t)pos < 0x1000) {
            log_err("[sched] task-list corruption at %p, breaking\n", (void *)pos);
            break;
        }
        task_t *t = container_of(pos, task_t, list);
        pos = task_list_next(pos);

        if (!waitpid_matches(waiter, t, target_pid))
            continue;
        if (waitpid_is_ready(t))
            return true;
        if ((options & WUNTRACED) && t->wait_stop_pending)
            return true;
        if ((options & WCONTINUED) && t->wait_cont_pending)
            return true;
    }
    return false;
}

/* Tick counters are sampled at OS01_TICK_HZ. */
static void wait_ticks_to_timeval(uint64_t ticks, struct timeval *tv)
{
    tv->tv_sec = ticks / OS01_TICK_HZ;
    tv->tv_usec = (ticks % OS01_TICK_HZ) * (1000000ULL / OS01_TICK_HZ);
}

// ── do_waitpid / do_wait4 ─────────────────────────────────
// Block until a matching child exits (or stops/continues if WUNTRACED /
// WCONTINUED is set), or return 0 immediately if WNOHANG is set.
//
// pid > 0  → wait for specific child
// pid == -1 → wait for any child
// pid == 0  → wait for any child in caller's process group
// pid < -1  → wait for any child in process group -pid
// Returns child PID on success, -ECHILD if no such child, -EINTR if interrupted.
int64_t do_waitpid(int64_t pid, int *user_status, int options)
{
    return do_wait4(pid, user_status, options, NULL);
}

int64_t do_wait4(int64_t pid, int *user_status, int options,
                 struct rusage *user_rusage)
{
    if (options & ~(WNOHANG | WUNTRACED | WCONTINUED))
        return -EINVAL;

    if (wait_caller_is_idle(current) && !(options & WNOHANG))
        return -EINVAL;

    exec_retire_test_before_wait(current, pid);

    bool interrupted = false;

    for (;;) {
        task_t   *child          = NULL;
        int64_t   child_pid      = -1;
        uint64_t  child_birth_id = 0;
        int64_t   exit_code      = 0;
        uint64_t  child_utime    = 0;
        uint64_t  child_stime    = 0;
        bool      exists         = false;
        bool      non_zombie     = false;

        // Single lock-protected scan: prioritize reapable ZOMBIE (on_cpu == 0),
        // otherwise report pending WUNTRACED stop or WCONTINUED continue.
        {
            uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
            task_t *stop_cand = NULL;
            task_t *cont_cand = NULL;
            list_t *pos = init_task_union.task.list.next;
            while (pos != &init_task_union.task.list) {
                if ((uintptr_t)pos < 0x1000) {
                    log_err("[sched] task-list corruption at %p, breaking\n", (void *)pos);
                    break;
                }
                task_t *t = container_of(pos, task_t, list);
                pos = task_list_next(pos);

                if (!waitpid_matches(current, t, pid))
                    continue;
                exists = true;

                if (waitpid_is_ready(t)) {
                    child          = t;
                    child_pid      = t->pid;
                    child_birth_id = t->birth_id;
                    exit_code      = t->exit_code;
                    child_utime    = t->utime_ticks + (t->tg ? t->tg->dead_utime_ticks : 0);
                    child_stime    = t->stime_ticks + (t->tg ? t->tg->dead_stime_ticks : 0);
                    list_del(&t->list);
                    t->list.next = NULL;
                    t->list.prev = NULL;
                    break;
                }

                if (!stop_cand && (options & WUNTRACED) && t->wait_stop_pending)
                    stop_cand = t;
                else if (!cont_cand && (options & WCONTINUED) && t->wait_cont_pending)
                    cont_cand = t;
            }

            if (!child && stop_cand) {
                non_zombie = true;
                child_pid  = stop_cand->pid;
                exit_code  = WAIT_STATUS_STOPPED(stop_cand->stop_sig);
                child_utime = stop_cand->utime_ticks +
                              (stop_cand->tg ? stop_cand->tg->dead_utime_ticks : 0);
                child_stime = stop_cand->stime_ticks +
                              (stop_cand->tg ? stop_cand->tg->dead_stime_ticks : 0);
                stop_cand->wait_stop_pending = false;
            } else if (!child && cont_cand) {
                non_zombie = true;
                child_pid  = cont_cand->pid;
                exit_code  = WAIT_STATUS_CONTINUED;
                child_utime = cont_cand->utime_ticks +
                              (cont_cand->tg ? cont_cand->tg->dead_utime_ticks : 0);
                child_stime = cont_cand->stime_ticks +
                              (cont_cand->tg ? cont_cand->tg->dead_stime_ticks : 0);
                cont_cand->wait_cont_pending = false;
            }
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
        }

        if (non_zombie) {
            ssize_t status_rc = 0;
            if (user_status) {
                int status = (int)exit_code;
                status_rc = copy_to_user_ft(user_status, &status, sizeof(status));
            }
            ssize_t rusage_rc = 0;
            if (user_rusage) {
                struct rusage ru = { 0 };
                wait_ticks_to_timeval(child_utime, &ru.ru_utime);
                wait_ticks_to_timeval(child_stime, &ru.ru_stime);
                rusage_rc = copy_to_user_ft(user_rusage, &ru, sizeof(ru));
            }
            sched_hook_note_wait_status((int)pid, (int)child_pid,
                                        (int)exit_code, (int)status_rc);
            if (status_rc < 0)
                return status_rc;
            if (rusage_rc < 0)
                return rusage_rc;
            return child_pid;
        }

        if (child) {
            // Cat B write-back: copy status to user via _ft, then
            // UNCONDITIONALLY reclaim the child.  NEVER return inside
            // the _ft failure branch — that would leak the child's
            // thread/fpu_save/stack_alloc_base slabs.
            ssize_t status_rc = 0;
            if (user_status) {
                int status = (int)exit_code;
                status_rc = copy_to_user_ft(user_status, &status, sizeof(status));
            }

            /* Snapshot under the lock above; the only fields OS01
             * accounts are utime/stime, so everything else stays zero. */
            ssize_t rusage_rc = 0;
            if (user_rusage) {
                struct rusage ru = { 0 };
                wait_ticks_to_timeval(child_utime, &ru.ru_utime);
                wait_ticks_to_timeval(child_stime, &ru.ru_stime);
                rusage_rc = copy_to_user_ft(user_rusage, &ru, sizeof(ru));
            }

            // Synchronous reclamation (no more schedule() reaper).
            // Order: free the two standalone slabs first, then the
            // task_union (which contains the task_t itself).
            sched_free_reaped_task(child);
            exec_retire_test_task_freed(child_pid, child_birth_id);

            debug_task("waitpid: pid=%d reaped child %d (exit=%d)\n",
                          (int)current->pid, (int)child_pid, (int)exit_code);
            sched_hook_note_wait_status((int)pid, (int)child_pid,
                                        (int)exit_code, (int)status_rc);
            if (status_rc < 0)
                return status_rc;
            if (rusage_rc < 0)
                return rusage_rc;
            return child_pid;
        }

        // If blocker_wait() returned -EINTR, we re-scanned once to reap
        // any concurrently exited zombie; if none was found, return -EINTR so
        // userspace can deliver the pending signal instead of spinning.
        if (interrupted)
            return -EINTR;

        if (!exists)
            return -ECHILD;

        if (options & WNOHANG)
            return 0;

        current->blocker_data.waited_pid = pid;
        current->waited_options = options;

        int ret = blocker_wait(waitpid_should_unblock, BLOCKER_WAITPID, true);
        if (ret == -EINTR) {
            interrupted = true;
            continue;   // re-scan once, then return -EINTR if still none
        }
        // blocker_wait returned 0 → condition met; loop and reap.
        continue;
    }
}
