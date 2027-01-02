#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sched/task.h>
#include <sched/resource.h>
#include <syscall/dispatch.h>
#include <time/timer.h>

static task_t itimer_fake_task;
task_t *host_test_current = &itimer_fake_task;

uint64_t itimer_stub_now_ns = 1000000000ULL;
uintptr_t itimer_stub_fault_addr = 0;

void itimer_dispatch_stub_reset(void)
{
    memset(&itimer_fake_task, 0, sizeof(itimer_fake_task));
    itimer_fake_task.pid = 42;
    itimer_task_init(&itimer_fake_task);
    itimer_stub_now_ns = 1000000000ULL;
    itimer_stub_fault_addr = 0;
    timer_init();
}

uint64_t timekeeping_real_ns(void)
{
    return itimer_stub_now_ns;
}

uint64_t arch_clocksource_read_ns(void)
{
    return itimer_stub_now_ns;
}

int task_send_signal(int pid, int sig)
{
    (void)pid;
    (void)sig;
    return 0;
}

void register_softirq(int32_t nr, void (*action)(void *data), void *data)
{
    (void)nr;
    (void)action;
    (void)data;
}

void set_softirq_status(uint64_t status)
{
    (void)status;
}

int register_subsys(const char *name, int (*init)(void), int phase, int flags)
{
    (void)name;
    (void)init;
    (void)phase;
    (void)flags;
    return 0;
}

int g_log_level = 3;
void _log_info_impl(const char *f, ...) { (void)f; }

bool syscall_check_user_range(uint64_t addr, uint64_t size, bool writable)
{
    (void)size;
    (void)writable;
    if (itimer_stub_fault_addr != 0 && addr == (uint64_t)itimer_stub_fault_addr)
        return false;
    return addr != 0;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (!src || (itimer_stub_fault_addr != 0 &&
                 (uintptr_t)src == itimer_stub_fault_addr))
        return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (!dst || (itimer_stub_fault_addr != 0 &&
                 (uintptr_t)dst == itimer_stub_fault_addr))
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
int64_t sys_socket_dispatch(syscall_ctx_t *ctx)   { (void)ctx; return -EBADF; }
int64_t sys_proc_dispatch(syscall_ctx_t *ctx)     { (void)ctx; return -EBADF; }
int64_t sys_resource_dispatch(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }

int64_t sys_native_exit(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_fork(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_waitpid(syscall_ctx_t *ctx)       { (void)ctx; return -EBADF; }
int64_t sys_native_wait4(syscall_ctx_t *ctx)         { (void)ctx; return -EBADF; }
int64_t sys_native_exec(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_kill(syscall_ctx_t *ctx)          { (void)ctx; return -EBADF; }
int64_t sys_native_signal(syscall_ctx_t *ctx)        { (void)ctx; return -EBADF; }
int64_t sys_native_sigaction(syscall_ctx_t *ctx)     { (void)ctx; return -EBADF; }
int64_t sys_native_sigqueue(syscall_ctx_t *ctx)      { (void)ctx; return -EBADF; }
int64_t sys_native_sigprocmask(syscall_ctx_t *ctx)   { (void)ctx; return -EBADF; }
int64_t sys_native_sigreturn(syscall_ctx_t *ctx)     { (void)ctx; return -EBADF; }
int64_t sys_native_getpid(syscall_ctx_t *ctx)        { (void)ctx; return -EBADF; }
int64_t sys_native_getppid(syscall_ctx_t *ctx)       { (void)ctx; return -EBADF; }
int64_t sys_native_clock_gettime(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
int64_t sys_native_clock_settime(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
int64_t sys_native_thread_create(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
int64_t sys_native_gettid(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
int64_t sys_native_thread_exit(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
int64_t sys_native_sched_yield(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
int64_t sys_native_tgkill(syscall_ctx_t *ctx) { (void)ctx; return -EBADF; }
struct os01_thread_create_args;
int64_t sched_clone_thread(const struct os01_thread_create_args *args,
                           void *arch_frame,
                           int *parent_tid_ptr,
                           int *child_tid_ptr,
                           bool set_tls)
{
    (void)args; (void)arch_frame; (void)parent_tid_ptr; (void)child_tid_ptr; (void)set_tls;
    return -ENOSYS;
}

int64_t task_send_signal_info(int64_t pid, int sig, const void *info) { (void)pid; (void)sig; (void)info; return -38; }
