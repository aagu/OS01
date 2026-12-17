/* kernel/arch/aarch64/sched/fork.c — AArch64 process fork backend. */

#include <arch/process.h>
#include <arch/aarch64/user_image.h>
#include <arch/aarch64/user_mm.h>
#include <arch/aarch64/user_task.h>
#include <arch/aarch64/user_vm.h>
#include <arch/aarch64/user_vm_policy.h>
#include <arch/aarch64/vmm_gate.h>
#include <errno.h>
#include <lib/cpumask.h>
#include <memory/slab.h>
#include <percpu/percpu.h>
#include <sched/internal.h>
#include <sched/task.h>
#include <selftest/exec.h>
#include <string.h>
#if AARCH64_EL0_TEST
#include <selftest/aarch64_user_fork_cow.h>
#endif

/* ── fork: clone the address space, then publish the child ──────
 *
 * The transaction order is fixed: the clone (user_vm_clone_fork)
 * borrows every parent page, commits the checked COW references and
 * lowers the parent's writable leaves, and only then publishes the
 * child task.  Publication is the last fallible step.  Any failure
 * rolls the clone back and releases the empty child image/owner while
 * the parent root is detached (IRQs enabled); the parent root is
 * restored exactly once by aarch64_vm_edit_end(). */

struct arch_fork_child {
    struct aarch64_user_task *owner;
};

struct arch_fork_clone_ctx {
    sched_fork_publish_fn publish;
    void *publish_ctx;
    struct arch_fork_child child;
};

static int arch_fork_clone_publish(void *arg)
{
    struct arch_fork_clone_ctx *cctx = arg;
    return cctx->publish(cctx->publish_ctx, &cctx->child);
}

int arch_fork_validate(task_t *parent, void *arch_frame)
{
    const pt_regs_t *regs = (const pt_regs_t *)arch_frame;
    if (!regs || !aarch64_user_frame_is_valid_allow_detached(regs))
        return -EFAULT;
    if (!parent || !aarch64_user_task_is_user(parent))
        return -EINVAL;
    struct aarch64_user_task *parent_owner = parent->thread->user_task;
    if (!parent_owner || !parent_owner->image || !parent->mm)
        return -EINVAL;
    return 0;
}

int arch_fork_pick_cpu(cpumask_t *allowed_out)
{
    int selected = aarch64_user_pick_cpu(allowed_out);
    if (selected < 0)
        return selected;
    return exec_retire_test_fork_cpu(arch_current_task(), allowed_out, selected);
}

int arch_fork_clone(task_t *parent, void *arch_frame,
                    sched_fork_publish_fn publish, void *ctx)
{
    (void)arch_frame;
    if (!parent || !publish || !aarch64_user_task_is_user(parent))
        return -EINVAL;

    struct aarch64_user_task *parent_owner = parent->thread->user_task;
    struct mm_struct *parent_mm = parent->mm;
    if (!parent_owner || !parent_owner->image || !parent_mm)
        return -EINVAL;

    struct aarch64_user_image *child_image = NULL;
    int rc = aarch64_user_image_fork_shell(parent_owner->image, &child_image);
    if (rc)
        return rc;

    struct aarch64_user_task *child_owner = kmalloc(sizeof(*child_owner));
    if (!child_owner) {
        aarch64_user_image_destroy(child_image);
        return -ENOMEM;
    }
    memset(child_owner, 0, sizeof(*child_owner));
    child_owner->image         = child_image;
    child_owner->catalog       = parent_owner->catalog;
    child_owner->catalog_count = parent_owner->catalog_count;
    child_owner->catalog_index = parent_owner->catalog_index;

    rc = aarch64_vm_edit_begin(parent_mm);
    if (rc) {
        aarch64_user_image_destroy(child_image);
        kfree(child_owner);
        return rc;
    }

    struct arch_fork_clone_ctx cctx = {
        .publish     = publish,
        .publish_ctx = ctx,
        .child       = { .owner = child_owner },
    };

    rc = user_vm_clone_fork(parent_mm, aarch64_user_image_mm(child_image),
                            arch_fork_clone_publish, &cctx);
    if (rc)
        aarch64_user_image_destroy(child_image);

    aarch64_vm_edit_end();

    if (rc) {
        kfree(child_owner);
        return rc;
    }
    return 0;
}

int arch_fork_prepare_child(task_t *tsk, task_t *parent,
                            void *arch_frame, struct arch_fork_child *child)
{
    if (!tsk || !parent || !arch_frame || !child || !child->owner)
        return -EINVAL;

    struct user_task_prepare_ctx pctx = {
        .owner       = child->owner,
        .parent      = parent,
        .frame       = (const pt_regs_t *)arch_frame,
        .files       = NULL,
        .files_state = NULL,
    };
    return user_task_prepare(tsk, &pctx);
}

void arch_fork_commit_child(task_t *tsk, struct arch_fork_child *child)
{
    (void)tsk;
    (void)child;
}

void arch_fork_discard_child(task_t *tsk, struct arch_fork_child *child)
{
    (void)child;
    user_task_discard(tsk, NULL);
}
