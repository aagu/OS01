#include <sched/process.h>
#include <sched/internal.h>
#include <sched/pledge.h>
#include <sched/resource.h>
#include <sched/task.h>
#include <sched/thread.h>
#include <arch/process.h>
#include <fs/file.h>
#include <lib/cpumask.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

struct sched_fork_ctx {
    task_t *parent;
    void *arch_frame;
    int child_pid;
};

struct sched_fork_publish_ctx {
    struct sched_fork_ctx *outer;
    struct arch_fork_child *arch_child;
    files_t *child_files;
};

static int sched_fork_task_prepare(task_t *tsk, void *arg)
{
    struct sched_fork_publish_ctx *pctx = arg;
    struct sched_fork_ctx *ctx = pctx->outer;

    task_nofile_inherit(tsk, ctx->parent);
    task_pledge_inherit(tsk, ctx->parent);

    int rc = arch_fork_prepare_child(tsk, ctx->parent, ctx->arch_frame,
                                     pctx->arch_child);
    if (rc != 0)
        return rc;

    /* Normalize child->parent to the calling process's thread group leader. */
    tsk->parent = task_group_leader(ctx->parent);
    /* Attach the duplicated file table only after arch preparation succeeds,
     * so a prepare failure never leaves a dangling files pointer on tsk. */
    tsk->files = pctx->child_files;
    return 0;
}

static void sched_fork_task_commit(task_t *tsk, void *arg)
{
    struct sched_fork_publish_ctx *pctx = arg;
    arch_fork_commit_child(tsk, pctx->arch_child);
}

static void sched_fork_task_discard(task_t *tsk, void *arg)
{
    struct sched_fork_publish_ctx *pctx = arg;
    tsk->files = NULL;
    arch_fork_discard_child(tsk, pctx->arch_child);
}

static void sched_fork_release_mask(pid_t parent_pid, cpumask_t *allowed)
{
#ifdef OS01_SELFTEST
    if (allowed->bits)
        sched_fork_test_resource_delta(parent_pid, SCHED_FORK_RES_TEMP_MASK, -1);
#else
    (void)parent_pid;
#endif
    cpumask_free(allowed);
}

static int sched_fork_publish(void *ctx_ptr, struct arch_fork_child *child)
{
    struct sched_fork_ctx *ctx = ctx_ptr;
    task_t *parent = ctx->parent;

#ifdef OS01_SELFTEST
    sched_fork_test_record(parent->pid, SCHED_FORK_EVENT_PUBLISH_ENTER, 0);
#endif

    cpumask_t allowed = {0};
    int cpu = arch_fork_pick_cpu(&allowed);
#ifdef OS01_SELFTEST
    if (allowed.bits)
        sched_fork_test_resource_delta(parent->pid, SCHED_FORK_RES_TEMP_MASK, 1);
#endif
    if (cpu < 0) {
        sched_fork_release_mask(parent->pid, &allowed);
        return cpu;
    }

    files_t *child_files = NULL;
    if (parent->files) {
        child_files = files_dup(parent->files);
        if (!child_files) {
            sched_fork_release_mask(parent->pid, &allowed);
            return -ENOMEM;
        }
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent->pid, SCHED_FORK_RES_FILES, 1);
#endif
    }

    struct sched_fork_publish_ctx pctx = {
        .outer = ctx,
        .arch_child = child,
        .child_files = child_files,
    };
    uint64_t child_flags = PF_PROCESS | (parent->flags & PF_LINUX_ABI);

    int rc = sched_alloc_and_publish_task((unsigned)cpu, &allowed, child_flags,
                                          NULL,
                                          sched_fork_task_prepare,
                                          sched_fork_task_commit,
                                          sched_fork_task_discard,
                                          &pctx,
                                          NULL, &ctx->child_pid);
    if (rc != 0 && child_files) {
#ifdef OS01_SELFTEST
        sched_fork_test_resource_delta(parent->pid, SCHED_FORK_RES_FILES, -1);
#endif
        files_unpin(child_files);
    }

    sched_fork_release_mask(parent->pid, &allowed);
    return rc;
}

int64_t sched_fork(void *arch_frame)
{
    task_t *parent = current;
    if (!parent)
        return -EINVAL;

    int rc = arch_fork_validate(parent, arch_frame);
    if (rc != 0)
        return rc;

    struct sched_fork_ctx ctx = {
        .parent = parent,
        .arch_frame = arch_frame,
        .child_pid = 0,
    };
    rc = arch_fork_clone(parent, arch_frame, sched_fork_publish, &ctx);
    if (rc != 0)
        return rc;

    return (int64_t)ctx.child_pid;
}
