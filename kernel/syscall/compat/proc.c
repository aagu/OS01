#include <syscall/compat.h>
#include <syscall/resource.h>
#include <uapi/syscall.h>
#include <uapi/resource.h>
#include <uapi/futex.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <sched/resource.h>
#include <sched/thread.h>
#include <uapi/thread.h>
#include <memory/uaccess.h>
#include <errno.h>
#include <string.h>
#include "internal.h"

struct linux_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

_Static_assert(sizeof(struct linux_utsname) == 390, "Linux utsname must be 390 bytes");

struct linux_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

int64_t compat_sys_rt_sigaction(syscall_ctx_t *ctx)
{
    /* Linux rt_sigaction expects sigsetsize == sizeof(sigset_t) == 8 on x86_64 */
    if (ctx->args[3] != 8)
        return -EINVAL;

    ctx->nr = SYS_sigaction;
    return syscall_dispatch(ctx);
}

int64_t compat_sys_rt_sigqueueinfo(syscall_ctx_t *ctx)
{
    int64_t pid = (int64_t)ctx->args[0];
    int sig = (int)ctx->args[1];
    const siginfo_t *uinfo = (const siginfo_t *)(uintptr_t)ctx->args[2];

    if (pid <= 0 || sig < 0 || sig >= NSIG)
        return -EINVAL;
    if (!uinfo || !syscall_check_user_range((uint64_t)(uintptr_t)uinfo, sizeof(siginfo_t), false))
        return -EFAULT;

    siginfo_t kinfo;
    if (copy_from_user_ft(&kinfo, uinfo, sizeof(kinfo)) < 0)
        return -EFAULT;

    int64_t self_pid = current->tgid ? current->tgid : current->pid;
    if (pid != self_pid && (kinfo.si_code >= 0 || kinfo.si_code == SI_TKILL))
        return -EPERM;

    signal_info_t info = {
        .si_code  = (int16_t)kinfo.si_code,
        .sender_pid = kinfo.si_pid,
        .sender_uid = kinfo.si_uid,
        .sigval_raw = (uint64_t)(uintptr_t)kinfo.si_value.sival_ptr,
    };
    return task_send_signal_info(pid, sig, &info);
}

#define LINUX_CLONE_VM              0x00000100ULL
#define LINUX_CLONE_FS              0x00000200ULL
#define LINUX_CLONE_FILES           0x00000400ULL
#define LINUX_CLONE_SIGHAND         0x00000800ULL
#define LINUX_CLONE_THREAD          0x00010000ULL
#define LINUX_CLONE_SYSVSEM         0x00040000ULL
#define LINUX_CLONE_SETTLS          0x00080000ULL
#define LINUX_CLONE_PARENT_SETTID   0x00100000ULL
#define LINUX_CLONE_CHILD_CLEARTID  0x00200000ULL
#define LINUX_CLONE_DETACHED        0x00400000ULL
#define LINUX_CLONE_CHILD_SETTID    0x01000000ULL

#define LINUX_CLONE_THREAD_REQ (LINUX_CLONE_VM | LINUX_CLONE_FILES | \
                                LINUX_CLONE_SIGHAND | LINUX_CLONE_THREAD)
#define LINUX_CLONE_THREAD_OPT (LINUX_CLONE_FS | LINUX_CLONE_SYSVSEM | \
                                LINUX_CLONE_SETTLS | LINUX_CLONE_PARENT_SETTID | \
                                LINUX_CLONE_CHILD_CLEARTID | LINUX_CLONE_DETACHED | \
                                LINUX_CLONE_CHILD_SETTID | 0xFFULL)

int64_t compat_sys_clone(syscall_ctx_t *ctx)
{
    uint64_t flags       = ctx->args[0];
    uint64_t child_stack = ctx->args[1];
    uint64_t parent_tid  = ctx->args[2];
    uint64_t child_tid   = ctx->args[3];
    uint64_t tls         = ctx->args[4];

    /* Fork-equivalent clone(exit_signal, child_stack=0, ...) */
    if ((flags & ~(uint64_t)0xFF) == 0 && child_stack == 0) {
        ctx->nr = SYS_fork;
        return syscall_dispatch(ctx);
    }

    /* Thread-creation clone (CLONE_VM|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD) */
    if ((flags & LINUX_CLONE_THREAD_REQ) != LINUX_CLONE_THREAD_REQ ||
        (flags & ~(LINUX_CLONE_THREAD_REQ | LINUX_CLONE_THREAD_OPT)) != 0)
        return -ENOSYS;

    if (child_stack == 0 || (child_stack & 0xFULL) != 0)
        return -EINVAL;

    int *ptid_ptr = NULL;
    int *ctid_ptr = NULL;
    if (flags & LINUX_CLONE_PARENT_SETTID) {
        if (!syscall_check_user_range(parent_tid, sizeof(int), true))
            return -EFAULT;
        ptid_ptr = (int *)(uintptr_t)parent_tid;
    }
    if (flags & (LINUX_CLONE_CHILD_SETTID | LINUX_CLONE_CHILD_CLEARTID)) {
        if (!syscall_check_user_range(child_tid, sizeof(int), true))
            return -EFAULT;
        if (flags & LINUX_CLONE_CHILD_SETTID)
            ctid_ptr = (int *)(uintptr_t)child_tid;
    }

    struct os01_thread_create_args args = {
        .entry           = 0,
        .stack_top       = child_stack,
        .arg             = 0,
        .tls_base        = (flags & LINUX_CLONE_SETTLS) ? tls : 0,
        .clear_child_tid = (flags & LINUX_CLONE_CHILD_CLEARTID) ? child_tid : 0,
        .flags           = 0,
    };
    return sched_clone_thread(&args, ctx->arch_frame, ptid_ptr, ctid_ptr,
                              (flags & LINUX_CLONE_SETTLS) != 0);
}

int64_t compat_sys_wait4(syscall_ctx_t *ctx)
{
    /* Linux wait4(pid, status, options, rusage) -> SYS_wait4.
     * Translate Linux option bits (WNOHANG=1, WUNTRACED=2, WCONTINUED=8)
     * to OS01 native wait4 bits (WNOHANG=1, WUNTRACED=4, WCONTINUED=8). */
    uint64_t linux_opts = ctx->args[2];
    if (linux_opts & ~11ULL)
        return -EINVAL;
    uint64_t os01_opts = 0;
    if (linux_opts & 1ULL)
        os01_opts |= WNOHANG;
    if (linux_opts & 2ULL)
        os01_opts |= WUNTRACED;
    if (linux_opts & 8ULL)
        os01_opts |= WCONTINUED;
    ctx->args[2] = os01_opts;
    ctx->nr = SYS_wait4;
    return syscall_dispatch(ctx);
}

int64_t compat_sys_uname(syscall_ctx_t *ctx)
{
    uint64_t uptr = ctx->args[0];
    if (!uptr)
        return -EFAULT;

    if (!syscall_check_user_range(uptr, sizeof(struct linux_utsname), true))
        return -EFAULT;

    struct linux_utsname u;
    memset(&u, 0, sizeof(u));
    memcpy(u.sysname, "Linux", sizeof("Linux"));
    memcpy(u.nodename, "os01", sizeof("os01"));
    memcpy(u.release, "5.15.0", sizeof("5.15.0"));
    memcpy(u.version, "#1 SMP OS01", sizeof("#1 SMP OS01"));
    memcpy(u.machine, "x86_64", sizeof("x86_64"));
    memcpy(u.domainname, "(none)", sizeof("(none)"));

    if (copy_to_user_ft((void *)uptr, &u, sizeof(u)) < 0)
        return -EFAULT;

    return 0;
}

int64_t compat_sys_getuid(syscall_ctx_t *ctx)
{
    (void)ctx;
    return 0;
}

int64_t compat_sys_getgid(syscall_ctx_t *ctx)
{
    (void)ctx;
    return 0;
}

int64_t compat_sys_geteuid(syscall_ctx_t *ctx)
{
    (void)ctx;
    return 0;
}

int64_t compat_sys_getegid(syscall_ctx_t *ctx)
{
    (void)ctx;
    return 0;
}

int64_t compat_sys_set_tid_address(syscall_ctx_t *ctx)
{
    (void)ctx;
    task_t *cur = current;
    if (!cur)
        return -ESRCH;
    return cur->pid;
}

int64_t compat_sys_futex(syscall_ctx_t *ctx)
{
    uint32_t raw_op = (uint32_t)ctx->args[1];

    /* Only allow FUTEX_WAIT (0), FUTEX_WAKE (1), and their _PRIVATE (0x80) forms */
    if ((raw_op & ~0x81u) != 0)
        return -ENOSYS;

    uint32_t cmd = raw_op & 1u;
    if (cmd == 0) {
        uint64_t ts_uptr = ctx->args[3];
        if (ts_uptr == 0) {
            ctx->args[1] = FUTEX_WAIT;
            ctx->nr = SYS_futex;
            return syscall_dispatch(ctx);
        }

        if (!syscall_check_user_range(ts_uptr, sizeof(struct linux_timespec), false))
            return -EFAULT;

        struct linux_timespec ts;
        if (copy_from_user_ft(&ts, (const void *)ts_uptr, sizeof(ts)) < 0)
            return -EFAULT;

        if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000LL)
            return -EINVAL;

        uint64_t sec = (uint64_t)ts.tv_sec;
        uint64_t nsec = (uint64_t)ts.tv_nsec;
        uint64_t timeout_ns;
        if (sec > (UINT64_MAX - nsec) / 1000000000ULL)
            timeout_ns = UINT64_MAX;
        else
            timeout_ns = sec * 1000000000ULL + nsec;

        ctx->args[1] = FUTEX_WAIT_TIMEOUT;
        ctx->args[3] = timeout_ns;
        ctx->nr = SYS_futex;
        return syscall_dispatch(ctx);
    }

    ctx->args[1] = FUTEX_WAKE;
    ctx->nr = SYS_futex;
    return syscall_dispatch(ctx);
}

int64_t compat_sys_prlimit64(syscall_ctx_t *ctx)
{
    if (!ctx)
        return -EINVAL;

    task_t *cur = current;
    if (!cur)
        return -ESRCH;

    int64_t pid = (int64_t)ctx->args[0];
    if (pid != 0 && pid != cur->pid)
        return -ESRCH;

    uint64_t resource = ctx->args[1];
    if (resource != OS01_RLIMIT_NOFILE)
        return -EINVAL;

    uint64_t new_uptr = ctx->args[2];
    uint64_t old_uptr = ctx->args[3];

    struct os01_rlimit64 new_lim;
    const struct os01_rlimit64 *p_new = NULL;

    if (new_uptr) {
        if (!syscall_check_user_range(new_uptr, sizeof(new_lim), false))
            return -EFAULT;
        if (copy_from_user_ft(&new_lim, (const void *)new_uptr, sizeof(new_lim)) < 0)
            return -EFAULT;
        p_new = &new_lim;
    }

    struct os01_rlimit64 old_lim;
    int rc = task_nofile_update(cur, p_new, old_uptr ? &old_lim : NULL);
    if (rc < 0)
        return rc;

    if (old_uptr) {
        if (!syscall_check_user_range(old_uptr, sizeof(old_lim), true))
            return -EFAULT;
        if (copy_to_user_ft((void *)old_uptr, &old_lim, sizeof(old_lim)) < 0)
            return -EFAULT;
    }

    return 0;
}
