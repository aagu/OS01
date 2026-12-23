#include <syscall/compat.h>
#include <syscall/resource.h>
#include <uapi/syscall.h>
#include <uapi/resource.h>
#include <uapi/futex.h>
#include <sched/task.h>
#include <sched/resource.h>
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

    ctx->nr = SYS_signal;
    return syscall_dispatch(ctx);
}

int64_t compat_sys_clone(syscall_ctx_t *ctx)
{
    /* Only allow fork-equivalent clone(exit_signal, child_stack=0, ...) */
    if ((ctx->args[0] & ~(uint64_t)0xFF) != 0 || ctx->args[1] != 0)
        return -ENOSYS;

    ctx->nr = SYS_fork;
    return syscall_dispatch(ctx);
}

int64_t compat_sys_wait4(syscall_ctx_t *ctx)
{
    /* Linux wait4(pid, status, options, rusage) -> SYS_wait4 */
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
