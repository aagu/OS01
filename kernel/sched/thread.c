#include <sched/thread.h>
#include <sched/internal.h>
#include <sched/signal.h>
#include <sched/pledge.h>
#include <sched/resource.h>
#include <uapi/thread.h>
#include <lib/cpumask.h>
#include <arch/process.h>
#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <core/debug.h>
#include <core/panic.h>
#include <fs/file.h>
#include <memory/mm.h>
#include <memory/uaccess.h>
#include <sync/futex.h>
#include <sync/lockdep.h>
#include <time/itimer.h>
#include <selftest/exec.h>
#include <errno.h>
#include <kernel.h>
#include <memory/slab.h>
#include <string.h>

thread_group_t *thread_group_ensure(task_t *leader)
{
    if (!leader)
        return NULL;

    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    if (leader->tg) {
        thread_group_t *existing = leader->tg;
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        return existing;
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    thread_group_t *tg = (thread_group_t *)kmalloc(sizeof(thread_group_t));
    if (!tg)
        return NULL;
    memset(tg, 0, sizeof(thread_group_t));

    spin_init(&tg->lock);
    tg->tgid = leader->pid;
    tg->leader = leader;
    list_init(&tg->members);
    tg->refcount = 1;
    tg->live_threads = 1;
    tg->exiting = false;
    tg->execing = false;
    tg->leader_exited = false;
    tg->exit_code = 0;
    tg->exec_waiter = NULL;

    tl_flags = spin_lock_irqsave(&task_list_lock);
    if (leader->tg) {
        thread_group_t *existing = leader->tg;
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        kfree(tg);
        return existing;
    }
    tg->pledge_deny_mask = __atomic_load_n(&leader->pledge_deny_mask, __ATOMIC_ACQUIRE);
    __atomic_store_n(&leader->tg, tg, __ATOMIC_RELEASE);
    leader->tgid = leader->pid;
    list_init(&leader->tg_node);
    list_add_to_before(&tg->members, &leader->tg_node);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return tg;
}

static void thread_clear_child_tid_if_needed(task_t *self, uint32_t exit_flags)
{
    if (exit_flags & THREAD_EXIT_NO_CLEAR_TID) {
        self->clear_child_tid = NULL;
        return;
    }
    int *ctid = self->clear_child_tid;
    self->clear_child_tid = NULL;
    if (!ctid || !self->mm || !self->mm->pgdir)
        return;

    int zero = 0;
    /* copy_to_user_ft returns bytes copied (>= 0) on success, < 0 on fault. */
    if (copy_to_user_ft(ctid, &zero, sizeof(zero)) >= 0) {
        do_futex_wake(ctid, 1);
    }
}

_Noreturn void sched_thread_exit(uint64_t status, uint32_t exit_flags)
{
    task_t *self = current;
    thread_group_t *tg = self->tg;

    /* Clear clear_child_tid + futex wake BEFORE detaching self->mm. */
    thread_clear_child_tid_if_needed(self, exit_flags);

    if (!tg) {
        sched_process_exit_single(status);
    }

    /* Fast check: if we are the leader and the ONLY live thread left, run
     * the normal single-thread process exit path directly. */
    bool leader_is_last = false;
    int64_t final_status = (int64_t)status;
    {
        uint64_t tgf = spin_lock_irqsave(&tg->lock);
        if (self == tg->leader && tg->live_threads <= 1) {
            if (tg->exiting)
                final_status = tg->exit_code;
            else
                tg->exit_code = (int64_t)status;
            __atomic_store_n(&tg->live_threads, 0, __ATOMIC_RELEASE);
            leader_is_last = true;
        }
        spin_unlock_irqrestore(&tg->lock, tgf);
    }

    if (leader_is_last) {
        sched_process_exit_single((uint64_t)final_status);
    }

    /* Detach mm and files references held by this thread. */
    void *arch_retired = NULL;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    mm_t *old_mm = arch_exit_detach_mm(self, &arch_retired);
    uintptr_t old_root = old_mm ? (uintptr_t)old_mm->pgdir : 0;
    files_t *fs = self->files;
    self->files = NULL;
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    arch_local_irq_enable();
    exec_retire_test_after_detach(self);
    if (fs)
        files_unpin(fs);
    if (old_mm) {
        mm_put(old_mm);
        exec_retire_test_record(self, OWNER_PUT, old_root, 0);
    }
    arch_exit_finish(self, arch_retired, status);
    itimer_task_exit(self);

    arch_local_irq_disable();
    list_t reap_head;
    list_init(&reap_head);

    tl_flags = spin_lock_irqsave(&task_list_lock);
    uint64_t tgf = spin_lock_irqsave(&tg->lock);

    if (self == tg->leader) {
        /* Leader exiting while workers are still alive: stay on task_list as
         * TASK_ZOMBIE without waking parent yet; the last worker wakes parent
         * once live_threads reaches 0. */
        if (!tg->exiting)
            tg->exit_code = (int64_t)status;
        tg->leader_exited = true;
        uint32_t rem = __atomic_sub_fetch(&tg->live_threads, 1, __ATOMIC_ACQ_REL);
        if (rem == 0) {
            /* All workers raced and finished before we grabbed tg->lock. */
            int64_t code = tg->exit_code;
            spin_unlock_irqrestore(&tg->lock, tgf);
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
            task_publish_process_exit(self, (uint64_t)code, &reap_head);
        } else {
            int64_t code = tg->exit_code;
            spin_unlock_irqrestore(&tg->lock, tgf);
            percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu, __ATOMIC_ACQUIRE)];
            uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
            self->exit_code = code;
            __atomic_store_n(&self->on_cpu, 1, __ATOMIC_RELEASE);
            __atomic_store_n(&self->state, TASK_ZOMBIE, __ATOMIC_RELEASE);
            spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
            spin_unlock_irqrestore(&task_list_lock, tl_flags);
        }
    } else {
        /* Worker thread (PF_THREAD): roll up CPU ticks, remove from tg->members, and self-reap. */
        tg->dead_utime_ticks += self->utime_ticks;
        tg->dead_stime_ticks += self->stime_ticks;
        if (!list_is_empty(&self->tg_node))
            list_del_init(&self->tg_node);
        uint32_t rem = __atomic_sub_fetch(&tg->live_threads, 1, __ATOMIC_ACQ_REL);

        task_t *exec_waiter = NULL;
        if (tg->execing && rem == 1 && tg->exec_waiter)
            exec_waiter = tg->exec_waiter;

        task_t *notify_parent = NULL;
        if (rem == 0 && tg->leader_exited && tg->leader) {
            task_t *leader = tg->leader;
            leader->exit_code = tg->exit_code;
            sched_reparent_children_locked(leader, &reap_head);
            task_t *parent = leader->parent;
            if (sched_task_parent_waitable_locked(leader, parent)) {
                if (__atomic_load_n(&leader->on_cpu, __ATOMIC_ACQUIRE) == 0)
                    notify_parent = parent;
            } else {
                list_del(&leader->list);
                if (__atomic_load_n(&leader->on_cpu, __ATOMIC_ACQUIRE) == 0) {
                    list_add_to_before(&reap_head, &leader->list);
                } else {
                    leader->list.next = NULL;
                    leader->list.prev = NULL;
                    leader->flags |= PF_SELF_REAP;
                }
            }
        }

        spin_unlock_irqrestore(&tg->lock, tgf);

        if (exec_waiter)
            task_wake(exec_waiter);
        if (notify_parent)
            sched_notify_wait_parent_locked(notify_parent);

        percpu_t *rq = &percpu_data[__atomic_load_n(&self->cpu, __ATOMIC_ACQUIRE)];
        uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);
        self->exit_code = status;
        __atomic_store_n(&self->on_cpu, 1, __ATOMIC_RELEASE);
        list_del(&self->list);
        self->list.next = NULL;
        self->list.prev = NULL;
        self->flags |= PF_SELF_REAP;
        __atomic_store_n(&self->state, TASK_ZOMBIE, __ATOMIC_RELEASE);
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);

        spin_unlock_irqrestore(&task_list_lock, tl_flags);
    }

    while (!list_is_empty(&reap_head)) {
        list_t *node = reap_head.next;
        list_del(node);
        node->next = NULL;
        node->prev = NULL;
        task_t *orphan = container_of(node, task_t, list);
        sched_free_reaped_task(orphan);
    }

    lockdep_assert_no_locks(self, __FILE__, (uint32_t)__LINE__);
    schedule();
    for (;;)
        arch_cpu_halt();
}

_Noreturn void sched_group_exit(uint64_t status)
{
    task_t *self = current;
    thread_group_t *tg = self->tg;

    if (!tg) {
        sched_process_exit_single(status);
    }

    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    uint64_t tgf = spin_lock_irqsave(&tg->lock);

    /* If the leader is draining siblings for execve, workers killed by
     * SIGKILL must exit only themselves without setting tg->exiting or
     * sending SIGKILL back to the leader. */
    if (tg->execing && (self->flags & PF_THREAD)) {
        spin_unlock_irqrestore(&tg->lock, tgf);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        sched_thread_exit(0, THREAD_EXIT_NO_CLEAR_TID);
    }

    if (!tg->exiting) {
        tg->exiting = true;
        tg->group_stop_active = false;
        tg->stopped_threads = 0;
        tg->exit_code = (int64_t)status;

        list_t *pos = tg->members.next;
        while (pos != &tg->members) {
            task_t *m = container_of(pos, task_t, tg_node);
            pos = pos->next;
            if (m == self || m->state == TASK_ZOMBIE)
                continue;
            __atomic_fetch_or(&m->signal, (int64_t)SIG_BIT(SIGKILL), __ATOMIC_RELEASE);
            int64_t mst = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
            if (mst == TASK_INTERRUPTIBLE || mst == TASK_STOPPED)
                task_wake(m);
        }
    }

    int64_t code = tg->exit_code;
    spin_unlock_irqrestore(&tg->lock, tgf);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    sched_thread_exit((uint64_t)code, THREAD_EXIT_NO_CLEAR_TID);
}

void sched_exec_drain_siblings(task_t *leader)
{
    if (!leader || !leader->tg)
        return;

    thread_group_t *tg = leader->tg;

    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    uint64_t tgf = spin_lock_irqsave(&tg->lock);
    if (__atomic_load_n(&tg->live_threads, __ATOMIC_ACQUIRE) <= 1) {
        spin_unlock_irqrestore(&tg->lock, tgf);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        return;
    }

    tg->execing = true;
    tg->group_stop_active = false;
    tg->stopped_threads = 0;
    tg->exec_waiter = leader;

    list_t *pos = tg->members.next;
    while (pos != &tg->members) {
        task_t *m = container_of(pos, task_t, tg_node);
        pos = pos->next;
        if (m == leader || m->state == TASK_ZOMBIE)
            continue;
        __atomic_fetch_or(&m->signal, (int64_t)SIG_BIT(SIGKILL), __ATOMIC_RELEASE);
        int64_t mst = __atomic_load_n(&m->state, __ATOMIC_ACQUIRE);
        if (mst == TASK_INTERRUPTIBLE || mst == TASK_STOPPED)
            task_wake(m);
    }
    spin_unlock_irqrestore(&tg->lock, tgf);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    for (;;) {
        tgf = spin_lock_irqsave(&tg->lock);
        if (__atomic_load_n(&tg->live_threads, __ATOMIC_ACQUIRE) <= 1) {
            tg->exec_waiter = NULL;
            tg->execing = false;
            spin_unlock_irqrestore(&tg->lock, tgf);
            break;
        }
        leader->state = TASK_UNINTERRUPTIBLE;
        spin_unlock_irqrestore(&tg->lock, tgf);

        schedule();
        arch_local_irq_enable();
    }
    leader->state = TASK_RUNNING;
}

int sched_tgkill(int tgid, int tid, int sig)
{
    if (tgid <= 0 || tid <= 0 || sig < 0 || sig >= NSIG)
        return -EINVAL;

    int ret = 0;
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    task_t *target = task_find_by_pid_locked(tid);
    if (!target || (target->flags & PF_KTHREAD) || task_tgid(target) != tgid) {
        ret = -ESRCH;
    } else if (sig != 0) {
        sched_signal_post_locked(target, sig);
    }
    spin_unlock_irqrestore(&task_list_lock, tl_flags);
    return ret;
}

void sched_yield_current(void)
{
    schedule();
    arch_local_irq_enable();
}

struct sched_thread_ctx {
    task_t *parent;
    task_t *leader;
    thread_group_t *tg;
    void *arch_frame;
    const struct os01_thread_create_args *args;
    files_t *shared_files;
    int *parent_tid_ptr;
    int *child_tid_ptr;
    bool is_clone;
};

static int sched_thread_validate_args(const task_t *parent,
                                      const struct os01_thread_create_args *args,
                                      bool is_clone)
{
    if (!parent || !args || !parent->mm || parent->mm == &init_mm)
        return -EINVAL;

    uint64_t limit = parent->addr_limit;
    if (!is_clone && (args->entry == 0 || args->entry >= limit))
        return -EINVAL;
    if (args->stack_top == 0 || args->stack_top >= limit ||
        (args->stack_top & 0xfULL) != 0)
        return -EINVAL;
    if (args->tls_base >= limit)
        return -EINVAL;
    if (args->clear_child_tid >= limit)
        return -EINVAL;
    return 0;
}

static void sched_thread_task_discard(task_t *tsk, void *arg)
{
    struct sched_thread_ctx *ctx = (struct sched_thread_ctx *)arg;
    tsk->files = NULL;
    if (tsk->tg) {
        tsk->tg = NULL;
        thread_group_put(ctx->tg);
    }
    arch_thread_discard_child(tsk);
    if (tsk->fpu_save) {
        kfree(tsk->fpu_save);
        tsk->fpu_save = NULL;
    }
    if (tsk->mm) {
        mm_t *m = tsk->mm;
        tsk->mm = NULL;
        mm_put(m);
    }
}

static int sched_thread_task_prepare(task_t *tsk, void *arg)
{
    struct sched_thread_ctx *ctx = (struct sched_thread_ctx *)arg;
    task_t *parent = ctx->parent;
    const struct os01_thread_create_args *args = ctx->args;

    if (!tsk)
        return -EINVAL;

    int rc = sched_thread_validate_args(parent, args, ctx->is_clone);
    if (rc != 0)
        return rc;

    void *fpu = fpu_area_alloc();
    if (!fpu)
        return -ENOMEM;

    tsk->fpu_save = fpu;
    tsk->addr_limit = parent->addr_limit;
    mm_get(parent->mm);
    tsk->mm = parent->mm;

    tsk->parent = ctx->leader->parent;
    tsk->tgid = ctx->tg->tgid;
    tsk->tg = ctx->tg;
    thread_group_get(ctx->tg);
    tsk->clear_child_tid = (int *)(uintptr_t)args->clear_child_tid;
    task_nofile_inherit(tsk, parent);
    task_pledge_inherit(tsk, parent);

    rc = arch_thread_prepare_child(tsk, parent, ctx->arch_frame, args);
    if (rc != 0) {
        sched_thread_task_discard(tsk, arg);
        return rc;
    }

    if (ctx->child_tid_ptr) {
        int tid = (int)tsk->pid;
        if (copy_to_user_ft(ctx->child_tid_ptr, &tid, sizeof(tid)) < 0) {
            sched_thread_task_discard(tsk, arg);
            return -EFAULT;
        }
    }
    if (ctx->parent_tid_ptr) {
        int tid = (int)tsk->pid;
        if (copy_to_user_ft(ctx->parent_tid_ptr, &tid, sizeof(tid)) < 0) {
            sched_thread_task_discard(tsk, arg);
            return -EFAULT;
        }
    }

    tsk->files = ctx->shared_files;
    return 0;
}

static void sched_thread_task_commit(task_t *tsk, void *arg)
{
    struct sched_thread_ctx *ctx = (struct sched_thread_ctx *)arg;
    thread_group_t *tg = ctx->tg;
    uint64_t tgf = spin_lock_irqsave(&tg->lock);
    list_add_to_before(&tg->members, &tsk->tg_node);
    __atomic_add_fetch(&tg->live_threads, 1, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&tg->lock, tgf);
}

static int64_t sched_thread_create_internal(const struct os01_thread_create_args *args,
                                            void *arch_frame,
                                            int *parent_tid_ptr,
                                            int *child_tid_ptr,
                                            bool is_clone)
{
    task_t *parent = current;
    if (!parent || !args || !(parent->flags & PF_PROCESS))
        return -EINVAL;
    if (args->stack_top == 0)
        return -EINVAL;
    if (!is_clone && (args->flags != 0 || args->entry == 0))
        return -EINVAL;

    task_t *leader = task_group_leader(parent);
    thread_group_t *tg = thread_group_ensure(leader);
    if (!tg)
        return -ENOMEM;

    /* Reject thread creation if group exit or exec drain is already in progress. */
    {
        uint64_t tgf = spin_lock_irqsave(&tg->lock);
        bool busy = tg->exiting || tg->execing;
        spin_unlock_irqrestore(&tg->lock, tgf);
        if (busy)
            return -EINVAL;
    }

    cpumask_t allowed = {0};
    int cpu = arch_thread_pick_cpu(parent, &allowed);
    if (cpu < 0) {
        cpumask_free(&allowed);
        return cpu;
    }

    files_t *shared_files = parent->files;
    if (shared_files)
        files_pin(shared_files);

    struct sched_thread_ctx ctx = {
        .parent = parent,
        .leader = leader,
        .tg = tg,
        .arch_frame = arch_frame,
        .args = args,
        .shared_files = shared_files,
        .parent_tid_ptr = parent_tid_ptr,
        .child_tid_ptr = child_tid_ptr,
        .is_clone = is_clone,
    };

    uint64_t flags = PF_PROCESS | PF_THREAD | (parent->flags & PF_LINUX_ABI);
    int child_tid = 0;
    int rc = sched_alloc_and_publish_task((unsigned)cpu, &allowed, flags,
                                          leader->comm,
                                          sched_thread_task_prepare,
                                          sched_thread_task_commit,
                                          sched_thread_task_discard,
                                          &ctx,
                                          NULL, &child_tid);
    if (rc != 0 && shared_files)
        files_unpin(shared_files);

    cpumask_free(&allowed);
    return (rc == 0) ? (int64_t)child_tid : (int64_t)rc;
}

int64_t sched_thread_create(const struct os01_thread_create_args *args, void *arch_frame)
{
    return sched_thread_create_internal(args, arch_frame, NULL, NULL, false);
}

int64_t sched_clone_thread(const struct os01_thread_create_args *args,
                           void *arch_frame,
                           int *parent_tid_ptr,
                           int *child_tid_ptr,
                           bool set_tls)
{
    if (!args)
        return -EINVAL;
    struct os01_thread_create_args kargs = *args;
    kargs.entry = 0;
    kargs.flags = set_tls ? 1ULL : 0ULL;
    return sched_thread_create_internal(&kargs, arch_frame,
                                        parent_tid_ptr, child_tid_ptr, true);
}
