#ifndef KERNEL_SCHED_THREAD_H
#define KERNEL_SCHED_THREAD_H

#include <sched/task.h>
#include <arch/spinlock.h>
#include <memory/slab.h>
#include <stdbool.h>
#include <stdint.h>

#define THREAD_EXIT_NO_CLEAR_TID (1U << 0)

typedef struct thread_group {
    spinlock_T lock;
    int64_t tgid;            /* process ID (equals leader->pid) */
    task_t *leader;          /* main thread (PF_PROCESS, !PF_THREAD) */
    list_t members;          /* all member tasks via task_t.tg_node */
    uint32_t refcount;       /* lifetime refcount (1 per task pointing to tg) */
    uint32_t live_threads;   /* threads that have not yet exited */
    bool exiting;            /* group exit in progress */
    bool execing;            /* leader is draining siblings for execve */
    bool leader_exited;      /* leader exited via thread_exit while workers alive */
    int64_t exit_code;       /* process exit status to publish to parent */
    task_t *exec_waiter;     /* leader sleeping until live_threads == 1 */
    uint64_t dead_utime_ticks; /* accumulated utime from exited worker threads */
    uint64_t dead_stime_ticks; /* accumulated stime from exited worker threads */
    uint64_t pledge_deny_mask; /* process-wide monotonic syscall deny mask */
    /* ── POSIX job control (group stop/continue) ── */
    bool     group_stop_active; /* thread group stop in progress */
    int      group_stop_sig;    /* signal that initiated group stop */
    uint32_t stopped_threads;   /* members currently in TASK_STOPPED */
    uint32_t cont_seq;          /* monotonic SIGCONT epoch (group) */
} thread_group_t;

static inline int64_t task_tgid(const task_t *t)
{
    if (!t)
        return 0;
    if (t->tg)
        return t->tg->tgid;
    return t->tgid > 0 ? t->tgid : t->pid;
}

static inline task_t *task_group_leader(task_t *t)
{
    if (!t)
        return NULL;
    return (t->tg && t->tg->leader) ? t->tg->leader : t;
}

static inline void thread_group_get(thread_group_t *tg)
{
    if (!tg)
        return;
    __atomic_fetch_add(&tg->refcount, 1, __ATOMIC_RELAXED);
}

static inline void thread_group_put(thread_group_t *tg)
{
    if (!tg)
        return;
    if (__atomic_sub_fetch(&tg->refcount, 1, __ATOMIC_ACQ_REL) == 0)
        kfree(tg);
}

struct os01_thread_create_args;

/* Create a new user thread in the calling process's thread group. */
int64_t sched_thread_create(const struct os01_thread_create_args *args, void *arch_frame);

/* Create a new user thread via Linux SYS_clone(CLONE_THREAD|...) semantics,
 * resuming the child from arch_frame on args->stack_top with return value 0. */
int64_t sched_clone_thread(const struct os01_thread_create_args *args,
                           void *arch_frame,
                           int *parent_tid_ptr,
                           int *child_tid_ptr,
                           bool set_tls);

/* Ensure leader has an initialized thread_group_t (lazy creation). */
thread_group_t *thread_group_ensure(task_t *leader);

/* Exit only the calling thread (clears clear_child_tid unless NO_CLEAR_TID). */
_Noreturn void sched_thread_exit(uint64_t status, uint32_t exit_flags);

/* Exit the entire thread group (SYS_exit / fatal signal). */
_Noreturn void sched_group_exit(uint64_t status);

/* Kill and wait for all sibling worker threads before execve commits. */
void sched_exec_drain_siblings(task_t *leader);

/* Directed signal to thread tid in process tgid. */
int sched_tgkill(int tgid, int tid, int sig);

/* Cooperative yield for user threads. */
void sched_yield_current(void);

#endif /* KERNEL_SCHED_THREAD_H */
