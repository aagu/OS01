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
    if (child->parent != task_group_leader(waiter))
        return false;
    if (wait_caller_is_idle(waiter) && !(child->flags & PF_KERNEL_WAIT))
        return false;
    if (pid != -1 && (pid <= 0 || child->pid != pid))
        return false;
    return true;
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
 * Returns true when a waited-for child has become TASK_ZOMBIE and fully
 * left the CPU (on_cpu == 0), i.e. is immediately reapable.  The caller
 * (do_waitpid) re-scans the task list to actually reap it.
 */
static bool waitpid_should_unblock(task_t *waiter)
{
    int64_t target_pid = waiter->blocker_data.waited_pid;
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
        // Reapable only once the child fully left the CPU. A ZOMBIE
        // child still on_cpu==1 is mid-final-schedule — skip it and
        // keep scanning (do NOT return false: another child may be
        // ready).
        if (waitpid_is_ready(t))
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
// Block until a child with <pid> exits, or return immediately
// if WNOHANG is set and no child is ready.
//
// pid > 0  → wait for specific child
// pid == -1 → wait for any child
// Returns child PID on success, -ECHILD if no such child, -EINTR if interrupted.
int64_t do_waitpid(int64_t pid, int *user_status, int options)
{
    return do_wait4(pid, user_status, options, NULL);
}

int64_t do_wait4(int64_t pid, int *user_status, int options,
                 struct rusage *user_rusage)
{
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

        // Single lock-protected scan: determine existence and detach the
        // first reapable ZOMBIE child (on_cpu == 0).
        {
            uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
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
                // Gate on on_cpu==0: __switch_to's RELEASE store
                // guarantees the child's stack/thread/exit_code are no
                // longer in use. A ZOMBIE child still on_cpu==1 is not
                // reapable yet — treat it as "exists, keep waiting".
                if (!waitpid_is_ready(t))
                    continue;

                // Capture pid/exit_code BEFORE detaching and freeing
                // (kfree(stack_alloc_base) frees the task_union holding
                // the task_t, so t->pid is invalid after free below).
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
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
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

        int ret = blocker_wait(waitpid_should_unblock, BLOCKER_WAITPID, true);
        if (ret == -EINTR) {
            interrupted = true;
            continue;   // re-scan once, then return -EINTR if still none
        }
        // blocker_wait returned 0 → condition met; loop and reap.
        continue;
    }
}
