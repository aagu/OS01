#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sched/task.h>
#include <sched/resource.h>
#include <syscall/dispatch.h>

static task_t itimer_fake_task;
task_t *host_test_current = &itimer_fake_task;

uint64_t timekeeping_real_ns(void)
{
    return 1000000000ULL;
}

uint64_t arch_clocksource_read_ns(void)
{
    return 1000000000ULL;
}

bool syscall_check_user_range(uint64_t addr, uint64_t size, bool writable)
{
    (void)addr;
    (void)size;
    (void)writable;
    return true;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (!src)
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (!dst)
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

int task_nofile_update(task_t *tsk, const struct os01_rlimit64 *new_limit,
                       struct os01_rlimit64 *old_limit)
{
    (void)tsk;
    (void)new_limit;
    (void)old_limit;
    return -ENOSYS;
}

int blocker_wait(bool (*cond)(struct task_struct *), int type, bool interruptible)
{
    (void)cond;
    (void)type;
    (void)interruptible;
    return 0;
}

int64_t sys_fs_dispatch(syscall_ctx_t *ctx)       { (void)ctx; return -EBADF; }
int64_t sys_mm_dispatch(syscall_ctx_t *ctx)       { (void)ctx; return -EBADF; }
int64_t sys_misc_dispatch(syscall_ctx_t *ctx)     { (void)ctx; return -EBADF; }
int64_t sys_net_dispatch(syscall_ctx_t *ctx)      { (void)ctx; return -EBADF; }
int64_t sys_proc_dispatch(syscall_ctx_t *ctx)     { (void)ctx; return -EBADF; }
int64_t sys_resource_dispatch(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }

int64_t sys_native_exit(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_fork(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_waitpid(syscall_ctx_t *ctx)       { (void)ctx; return -EBADF; }
int64_t sys_native_exec(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_kill(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_signal(syscall_ctx_t *ctx)        { (void)ctx; return -EBADF; }
int64_t sys_native_sigprocmask(syscall_ctx_t *ctx)   { (void)ctx; return -EBADF; }
int64_t sys_native_sigreturn(syscall_ctx_t *ctx)     { (void)ctx; return -EBADF; }
int64_t sys_native_getpid(syscall_ctx_t *ctx)        { (void)ctx; return -EBADF; }
int64_t sys_native_getppid(syscall_ctx_t *ctx)       { (void)ctx; return -EBADF; }
int64_t sys_native_clock_gettime(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
