#include <errno.h>
#include <limits.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/time.h>
#include <uapi/resource.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <sched/process.h>
#include <sched/thread.h>
#include <uapi/thread.h>
#include <memory/slab.h>
#include <memory/uaccess.h>
#include <arch/clocksource.h>
#include <time/timekeeping.h>
#include <arch/spinlock.h>
#include <arch/syscall.h>
#include <kernel.h>
#include <log/log.h>
#include <selftest/x86_fork_lifecycle.h>

#ifndef SIG_BLOCK
#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
#endif

/* ── Shared native syscall handlers ────────────────────────────
 *
 * These four entries are the ones the AArch64 port serves as well,
 * so they live in their own translation unit instead of inside the
 * architecture-neutral dispatch families.  The unit stays free of any
 * per-architecture register access: the syscall context carries the
 * arguments, and the architecture-specific effect of exit() is
 * delegated to <arch/syscall.h>.
 */

int64_t sys_native_exit(syscall_ctx_t *ctx)
{
    // exit(int code) — terminate the current process.
    // Encode as Linux does: the exit code lives in the high byte
    // (code << 8) so waitpid() can tell a normal exit (WIFEXITED)
    // from a signal death (low byte = signal → WIFSIGNALED).
    uint64_t status = (ctx->args[0] & 0xff) << 8;
    arch_syscall_exit(status);
    __builtin_unreachable();
}

int64_t sys_native_fork(syscall_ctx_t *ctx)
{
    // fork() → child PID in the parent, 0 in the child's saved frame.
    // The architecture owns the frame fix-up.
    x86_fork_lifecycle_on_syscall_enter();
    int64_t pid = sched_fork(ctx ? ctx->arch_frame : NULL);
    x86_fork_lifecycle_on_syscall_return(pid);
    return pid;
}

int64_t sys_native_getpid(syscall_ctx_t *ctx)
{
    (void)ctx;
    return task_tgid(current);
}

int64_t sys_native_getppid(syscall_ctx_t *ctx)
{
    (void)ctx;
    task_t *leader = task_group_leader(current);
    return (leader && leader->parent) ? task_tgid(leader->parent) : 0;
}

int64_t sys_native_thread_create(syscall_ctx_t *ctx)
{
    const struct os01_thread_create_args *uargs =
        (const struct os01_thread_create_args *)(uintptr_t)ctx->args[0];
    if (!uargs)
        return -EFAULT;
    struct os01_thread_create_args kargs;
    if (copy_from_user_ft(&kargs, uargs, sizeof(kargs)) < 0)
        return -EFAULT;
    return sched_thread_create(&kargs, ctx ? ctx->arch_frame : NULL);
}

int64_t sys_native_gettid(syscall_ctx_t *ctx)
{
    (void)ctx;
    return current->pid;
}

int64_t sys_native_thread_exit(syscall_ctx_t *ctx)
{
    sched_thread_exit(ctx->args[0], 0);
    __builtin_unreachable();
}

int64_t sys_native_sched_yield(syscall_ctx_t *ctx)
{
    (void)ctx;
    sched_yield_current();
    return 0;
}

int64_t sys_native_tgkill(syscall_ctx_t *ctx)
{
    return sched_tgkill((int)ctx->args[0], (int)ctx->args[1], (int)ctx->args[2]);
}

int64_t sys_native_clock_gettime(syscall_ctx_t *ctx)
{
    // clock_gettime(clockid_t clk_id, struct timespec *tp)
    // CLOCK_REALTIME reports RTC-anchored wall clock (falling back to
    // monotonic uptime when no RTC is available); CLOCK_MONOTONIC
    // reports monotonic clocksource time.
    uint64_t clk_id = ctx->args[0];
    struct timespec *tp = (struct timespec *)ctx->args[1];
    if (clk_id != CLOCK_REALTIME && clk_id != CLOCK_MONOTONIC)
        return -EINVAL;
    if (!tp)
        return -EFAULT;
    uint64_t ns = (clk_id == CLOCK_REALTIME)
                ? timekeeping_real_ns()
                : arch_clocksource_read_ns();
    struct timespec kts = {
        .tv_sec  = ns / 1000000000ULL,
        .tv_nsec = ns % 1000000000ULL,
    };
    ssize_t r = copy_to_user_ft(tp, &kts, sizeof(kts));
    if (r < 0)
        return r;
    return 0;
}

int64_t sys_native_clock_settime(syscall_ctx_t *ctx)
{
    uint64_t clk_id = ctx->args[0];
    const struct timespec *tp = (const struct timespec *)ctx->args[1];
    if (clk_id != CLOCK_REALTIME)
        return -EINVAL;
    if (!tp)
        return -EFAULT;

    struct timespec kts;
    ssize_t r = copy_from_user_ft(&kts, tp, sizeof(kts));
    if (r < 0)
        return r;
    if (kts.tv_nsec >= 1000000000ULL || kts.tv_sec > TIMEKEEPING_MAX_EPOCH_SEC)
        return -EINVAL;

    uint64_t wall_ns = kts.tv_sec * 1000000000ULL + kts.tv_nsec;
    return timekeeping_set_real_ns(wall_ns);
}

static int64_t do_native_wait(int64_t pid, uint64_t status_addr,
                              int options, uint64_t rusage_addr)
{
    if (status_addr) {
        int rc = syscall_prepare_user_write(status_addr, sizeof(int));
        if (rc < 0)
            return rc;
    }
    if (rusage_addr) {
        int rc = syscall_prepare_user_write(rusage_addr, sizeof(struct rusage));
        if (rc < 0)
            return rc;
    }
    return do_wait4(pid, (int *)(uintptr_t)status_addr, options,
                    (struct rusage *)(uintptr_t)rusage_addr);
}

int64_t sys_native_waitpid(syscall_ctx_t *ctx)
{
    /* 3-arg ABI: callers only set args[0..2]; args[3] is uninitialized. */
    return do_native_wait((int64_t)(int)ctx->args[0], ctx->args[1],
                          (int)ctx->args[2], 0);
}

int64_t sys_native_wait4(syscall_ctx_t *ctx)
{
    return do_native_wait((int64_t)(int)ctx->args[0], ctx->args[1],
                          (int)ctx->args[2], ctx->args[3]);
}

static void free_deep_argv(char **kargv, char **kenvp)
{
    if (kargv) {
        for (size_t i = 0; kargv[i] != NULL; i++)
            kfree(kargv[i]);
        kfree(kargv);
    }
    if (kenvp) {
        for (size_t i = 0; kenvp[i] != NULL; i++)
            kfree(kenvp[i]);
        kfree(kenvp);
    }
}

static void free_partial_argv(char **arr, size_t filled)
{
    if (!arr)
        return;
    for (size_t i = 0; i < filled; i++)
        kfree(arr[i]);
    kfree(arr);
}

#ifdef OS01_SELFTEST
int64_t deep_copy_argv(const char *const *user_arr, char ***out_arr)
#else
static int64_t deep_copy_argv(const char *const *user_arr, char ***out_arr)
#endif
{
    *out_arr = NULL;
    if (user_arr == NULL)
        return 0;

    struct argv_scan {
        const char *ptrs[MAX_ARGV + 1];
        size_t lens[MAX_ARGV];
    };
    struct argv_scan *scan = (struct argv_scan *)kmalloc(sizeof(struct argv_scan));
    if (!scan)
        return -ENOMEM;

    size_t count = 0;
    bool null_found = false;
    int64_t ret = 0;

    for (size_t i = 0; i <= MAX_ARGV; i++) {
        uint64_t slot_addr = (uint64_t)(uintptr_t)&user_arr[i];
        if (syscall_strnlen_user(slot_addr, 0) < 0 ||
            syscall_strnlen_user(slot_addr + sizeof(uint64_t) - 1, 0) < 0) {
            ret = -EFAULT;
            goto out;
        }
        uint64_t p = 0;
        if (copy_from_user_ft(&p, &user_arr[i], sizeof(p)) < 0) {
            ret = -EFAULT;
            goto out;
        }
        if (p == 0) {
            count = i;
            null_found = true;
            break;
        }
        if (syscall_strnlen_user(p, 0) < 0) {
            ret = -EFAULT;
            goto out;
        }
        scan->ptrs[i] = (const char *)(uintptr_t)p;
    }
    if (!null_found) {
        ret = -E2BIG;
        goto out;
    }

    size_t total = 0;
    for (size_t i = 0; i < count; i++) {
        int n = syscall_strnlen_user((uint64_t)(uintptr_t)scan->ptrs[i],
                                     MAX_ARG_STRLEN);
        if (n < 0) {
            ret = -EFAULT;
            goto out;
        }
        if (n >= MAX_ARG_STRLEN) {
            ret = -E2BIG;
            goto out;
        }
        scan->lens[i] = (size_t)n + 1;
        total += scan->lens[i];
        if (total > MAX_ARG_TOTAL) {
            ret = -E2BIG;
            goto out;
        }
    }

    char **arr = (char **)kmalloc((count + 1) * sizeof(char *));
    if (!arr) {
        ret = -ENOMEM;
        goto out;
    }
    size_t filled = 0;
    for (size_t i = 0; i < count; i++) {
        char *kstr = (char *)kmalloc(scan->lens[i]);
        if (!kstr) {
            free_partial_argv(arr, filled);
            ret = -ENOMEM;
            goto out;
        }
        if (copy_from_user_ft(kstr, scan->ptrs[i], scan->lens[i]) < 0) {
            kfree(kstr);
            free_partial_argv(arr, filled);
            ret = -EFAULT;
            goto out;
        }
        arr[filled++] = kstr;
    }
    arr[count] = NULL;
    *out_arr = arr;
    ret = 0;

out:
    kfree(scan);
    return ret;
}

int64_t sys_native_exec(syscall_ctx_t *ctx)
{
    uint64_t u_path = ctx->args[0];
    const char *const *argv = (const char *const *)(uintptr_t)ctx->args[1];
    const char *const *envp = (const char *const *)(uintptr_t)ctx->args[2];

    if (argv != NULL && syscall_strnlen_user((uint64_t)(uintptr_t)argv, 0) < 0)
        return -EFAULT;
    if (envp != NULL && syscall_strnlen_user((uint64_t)(uintptr_t)envp, 0) < 0)
        return -EFAULT;

    int plen = syscall_strnlen_user(u_path, PATH_MAX);
    if (plen < 0)
        return -EFAULT;
    if (plen >= PATH_MAX)
        return -ENAMETOOLONG;

    char *path_copy = (char *)kmalloc((size_t)plen + 1);
    if (!path_copy)
        return -ENOMEM;
    if (copy_from_user_ft(path_copy, (const void *)(uintptr_t)u_path,
                          (size_t)plen + 1) < 0) {
        kfree(path_copy);
        return -EFAULT;
    }

    char **kargv = NULL;
    char **kenvp = NULL;
    if (argv != NULL) {
        int64_t r = deep_copy_argv(argv, &kargv);
        if (r < 0) {
            kfree(path_copy);
            return r;
        }
    }
    if (envp != NULL) {
        int64_t r = deep_copy_argv(envp, &kenvp);
        if (r < 0) {
            free_deep_argv(kargv, NULL);
            kfree(path_copy);
            return r;
        }
    }

    if (argv != NULL && envp != NULL) {
        size_t ac = 0;
        size_t ec = 0;
        while (kargv[ac])
            ac++;
        while (kenvp[ec])
            ec++;
        if (ac + ec > MAX_ARGV) {
            free_deep_argv(kargv, kenvp);
            kfree(path_copy);
            return -E2BIG;
        }
    }

    int64_t rc = sched_exec(ctx->arch_frame, path_copy,
                            (const char *const *)kargv,
                            (const char *const *)kenvp);
    if (rc == 0) {
        task_cmdline_apply_exec(current, path_copy, (const char *const *)kargv);
        ctx->suppress_writeback = true;
    }
    free_deep_argv(kargv, kenvp);
    kfree(path_copy);
    return rc;
}

int64_t sys_native_kill(syscall_ctx_t *ctx)
{
    int pid = (int)(int64_t)ctx->args[0];
    int sig = (int)ctx->args[1];

    if (sig < 0 || sig >= NSIG)
        return -EINVAL;

    if (pid > 0)
        return task_send_signal(pid, sig);
    if (pid == 0)
        return signal_pgrp(current->pgrp, sig);
    if (pid == -1) {
        uint64_t f = spin_lock_irqsave(&task_list_lock);
        int matched = 0;
        list_t *pos = init_task_union.task.list.next;
        while (pos != &init_task_union.task.list) {
            task_t *t = container_of(pos, task_t, list);
            pos = task_list_next(pos);
            if (t == current)
                continue;
            if (t->flags & PF_KTHREAD)
                continue;
            if (t->pid == 1)
                continue;
            if ((t->flags & PF_THREAD) && t->tg && t->tg->leader &&
                t->tg->leader->state != TASK_ZOMBIE)
                continue;
            if (sig != 0)
                sched_signal_post_locked(t, sig);
            matched++;
        }
        spin_unlock_irqrestore(&task_list_lock, f);
        return matched > 0 ? 0 : -ESRCH;
    }
    return signal_pgrp(-pid, sig);
}

static int64_t do_sigaction(int signum, const struct sigaction *act,
                            struct sigaction *oldact, bool strict_unmaskable)
{
    if (signum < 1 || signum >= NSIG)
        return -EINVAL;

    if (strict_unmaskable && act != NULL &&
        (signum == SIGKILL || signum == SIGSTOP))
        return -EINVAL;

    struct sigaction kact;
    if (act != NULL) {
        if (!syscall_check_user_range((uint64_t)(uintptr_t)act, sizeof(kact), false))
            return -EFAULT;
        if (copy_from_user_ft(&kact, act, sizeof(kact)) < 0)
            return -EFAULT;
    }

    if (oldact != NULL) {
        int rc = syscall_prepare_user_write((uint64_t)(uintptr_t)oldact, sizeof(struct sigaction));
        if (rc < 0)
            return rc;
        struct sigaction kold = {
            .sa_handler  = current->sighand[signum].sa_handler,
            .sa_flags    = current->sighand[signum].sa_flags,
            .sa_restorer = current->sighand[signum].sa_restorer,
            .sa_mask     = current->sighand[signum].sa_mask,
        };
        ssize_t user_copy_rc = copy_to_user_ft(oldact, &kold, sizeof(kold));
        if (user_copy_rc < 0)
            return user_copy_rc;
    }

    if (act != NULL && signum != SIGKILL && signum != SIGSTOP) {
        if ((uint64_t)(uintptr_t)kact.sa_restorer >= current->addr_limit ||
            (uint64_t)(uintptr_t)kact.sa_handler  >= current->addr_limit)
            return -EINVAL;
        current->sighand[signum].sa_handler  = kact.sa_handler;
        current->sighand[signum].sa_flags    = kact.sa_flags;
        current->sighand[signum].sa_restorer = kact.sa_restorer;
        current->sighand[signum].sa_mask     = kact.sa_mask;
    }
    return 0;
}

int64_t sys_native_signal(syscall_ctx_t *ctx)
{
    return do_sigaction((int)ctx->args[0],
                        (const struct sigaction *)(uintptr_t)ctx->args[1],
                        (struct sigaction *)(uintptr_t)ctx->args[2],
                        false);
}

int64_t sys_native_sigaction(syscall_ctx_t *ctx)
{
    if (ctx->args[3] != sizeof(uint64_t))
        return -EINVAL;
    return do_sigaction((int)ctx->args[0],
                        (const struct sigaction *)(uintptr_t)ctx->args[1],
                        (struct sigaction *)(uintptr_t)ctx->args[2],
                        true);
}

int64_t sys_native_sigqueue(syscall_ctx_t *ctx)
{
    int64_t pid = (int64_t)ctx->args[0];
    int sig = (int)ctx->args[1];
    uint64_t val = ctx->args[2];

    if (pid <= 0 || sig < 0 || sig >= NSIG)
        return -EINVAL;

    signal_info_t info = {
        .si_code  = SI_QUEUE,
        .sender_pid   = (int32_t)(current->tgid ? current->tgid : current->pid),
        .sender_uid   = 0,
        .sigval_raw = val,
    };
    return task_send_signal_info(pid, sig, &info);
}

int64_t sys_native_sigprocmask(syscall_ctx_t *ctx)
{
    int how = (int)ctx->args[0];
    const uint64_t *set = (const uint64_t *)(uintptr_t)ctx->args[1];
    uint64_t *oldset = (uint64_t *)(uintptr_t)ctx->args[2];

    if (oldset != NULL) {
        int rc = syscall_prepare_user_write((uint64_t)(uintptr_t)oldset, sizeof(uint64_t));
        if (rc < 0)
            return rc;
        uint64_t kold = (uint64_t)current->blocked;
        ssize_t user_copy_rc = copy_to_user_ft(oldset, &kold, sizeof(kold));
        if (user_copy_rc < 0)
            return user_copy_rc;
    }

    if (set != NULL) {
        if (!syscall_check_user_range((uint64_t)(uintptr_t)set, sizeof(uint64_t), false))
            return -EFAULT;
        uint64_t kset = 0;
        if (copy_from_user_ft(&kset, set, sizeof(kset)) < 0)
            return -EFAULT;
        switch (how) {
        case SIG_BLOCK:
            current->blocked |= (int64_t)kset;
            break;
        case SIG_UNBLOCK:
            current->blocked &= ~(int64_t)kset;
            break;
        case SIG_SETMASK:
            current->blocked = (int64_t)kset;
            break;
        default:
            return -EINVAL;
        }
        current->blocked &= ~((1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1)));
    }
    return 0;
}

int64_t sys_native_sigreturn(syscall_ctx_t *ctx)
{
    int64_t result = arch_syscall_sigreturn(ctx->arch_frame);
    if (result == 0)
        ctx->suppress_writeback = true;
    return result;
}
