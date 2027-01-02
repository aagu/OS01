#include <errno.h>
#include <sched/pledge.h>
#include <arch/features.h>   // OS01_HAS_VFS: aarch64 serves the fs group
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
typedef struct syscall_entry {
    syscall_handler_t handler;
    const char *name;
} syscall_entry_t;
int64_t sys_fs_dispatch(syscall_ctx_t *ctx);
int64_t sys_mm_dispatch(syscall_ctx_t *ctx);
int64_t sys_time_dispatch(syscall_ctx_t *ctx);
int64_t sys_misc_dispatch(syscall_ctx_t *ctx);
int64_t sys_net_dispatch(syscall_ctx_t *ctx);
int64_t sys_socket_dispatch(syscall_ctx_t *ctx);
int64_t sys_proc_dispatch(syscall_ctx_t *ctx);
int64_t sys_resource_dispatch(syscall_ctx_t *ctx);
int64_t sys_native_exit(syscall_ctx_t *ctx);
int64_t sys_native_fork(syscall_ctx_t *ctx);
int64_t sys_native_waitpid(syscall_ctx_t *ctx);
int64_t sys_native_wait4(syscall_ctx_t *ctx);
int64_t sys_native_exec(syscall_ctx_t *ctx);
int64_t sys_native_kill(syscall_ctx_t *ctx);
int64_t sys_native_signal(syscall_ctx_t *ctx);
int64_t sys_native_sigaction(syscall_ctx_t *ctx);
int64_t sys_native_sigqueue(syscall_ctx_t *ctx);
int64_t sys_native_sigprocmask(syscall_ctx_t *ctx);
int64_t sys_native_sigreturn(syscall_ctx_t *ctx);
int64_t sys_native_getpid(syscall_ctx_t *ctx);
int64_t sys_native_getppid(syscall_ctx_t *ctx);
int64_t sys_native_clock_gettime(syscall_ctx_t *ctx);
int64_t sys_native_clock_settime(syscall_ctx_t *ctx);
int64_t sys_native_thread_create(syscall_ctx_t *ctx);
int64_t sys_native_gettid(syscall_ctx_t *ctx);
int64_t sys_native_thread_exit(syscall_ctx_t *ctx);
int64_t sys_native_sched_yield(syscall_ctx_t *ctx);
int64_t sys_native_tgkill(syscall_ctx_t *ctx);


/* The fixed UAPI number and trace name live beside their handler.
 *
 * The shared native entries (exit, getpid, getppid, clock_gettime,
 * fork) and the four VM numbers sit OUTSIDE the full-set block: they
 * are the entries every architecture serves, so the AArch64 port
 * compiles this very table with OS01_SYSCALL_A64_SUBSET=1 and hides
 * every other entry instead of carrying a second, divergent table. */
static const syscall_entry_t syscall_table[SYS_sigqueue + 1] = {
    [SYS_exit] = { sys_native_exit, "exit" },
    [SYS_getpid] = { sys_native_getpid, "getpid" },
    [SYS_getppid] = { sys_native_getppid, "getppid" },
    [SYS_clock_gettime] = { sys_native_clock_gettime, "clock_gettime" },

    /* The four VM numbers are served by both architectures: the x86
     * branch of sys_mm.c keeps the shared do_* / mm_set_brk path, the
     * AArch64 branch delegates to arch_syscall_user_vm().  SYS_futex
     * stays in the x86-only block below. */
    [SYS_brk] = { sys_mm_dispatch, "brk" },
    [SYS_mmap] = { sys_mm_dispatch, "mmap" },
    [SYS_mprotect] = { sys_mm_dispatch, "mprotect" },
    [SYS_munmap] = { sys_mm_dispatch, "munmap" },

    /* Fork and waitpid are the process numbers the AArch64 port serves:
     * the handlers, COW write paths, and ZOMBIE reaping are shared. */
    [SYS_fork] = { sys_native_fork, "fork" },
    [SYS_waitpid] = { sys_native_waitpid, "waitpid" },
    [SYS_exec] = { sys_native_exec, "exec" },
    [SYS_kill] = { sys_native_kill, "kill" },
    [SYS_signal] = { sys_native_signal, "signal" },
    [SYS_sigprocmask] = { sys_native_sigprocmask, "sigprocmask" },
    [SYS_sigreturn] = { sys_native_sigreturn, "sigreturn" },
/* The aarch64 product userspace serves a small misc group (getrandom
 * for the csu canary seed, sync/reboot for init's shutdown path,
 * uname).  Gated behind OS01_HAS_USERSPACE so the selftest variants
 * keep the frozen 15-entry subset contract; the handler lives in
 * kernel/arch/aarch64/syscall/sys_misc.c. */
#if defined(OS01_SYSCALL_A64_SUBSET) && OS01_HAS_USERSPACE
    [SYS_putchar] = { sys_misc_dispatch, "putchar" },
    [SYS_getrandom] = { sys_misc_dispatch, "getrandom" },
    [SYS_sync] = { sys_misc_dispatch, "sync" },
    [SYS_reboot] = { sys_misc_dispatch, "reboot" },
    [SYS_uname] = { sys_misc_dispatch, "uname" },
    [SYS_msync] = { sys_mm_dispatch, "msync" },
#endif
#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE
    [SYS_time] = { sys_time_dispatch, "time" },
    [SYS_gettimeofday] = { sys_time_dispatch, "gettimeofday" },
    [SYS_nanosleep] = { sys_time_dispatch, "nanosleep" },
    [SYS_times] = { sys_time_dispatch, "times" },
    [SYS_clock_settime] = { sys_native_clock_settime, "clock_settime" },
    [SYS_sigaction] = { sys_native_sigaction, "sigaction" },
    [SYS_sigqueue] = { sys_native_sigqueue, "sigqueue" },
    [SYS_alarm] = { sys_time_dispatch, "alarm" },
    [SYS_setitimer] = { sys_time_dispatch, "setitimer" },
    [SYS_getitimer] = { sys_time_dispatch, "getitimer" },
    [SYS_wait4] = { sys_native_wait4, "wait4" },
    [SYS_getrlimit] = { sys_resource_dispatch, "getrlimit" },
    [SYS_setrlimit] = { sys_resource_dispatch, "setrlimit" },
    [SYS_umask] = { sys_proc_dispatch, "umask" },
    [SYS_setpgid] = { sys_proc_dispatch, "setpgid" },
    [SYS_getpgid] = { sys_proc_dispatch, "getpgid" },
    [SYS_setsid] = { sys_proc_dispatch, "setsid" },
    [SYS_getsid] = { sys_proc_dispatch, "getsid" },
    [SYS_futex] = { sys_mm_dispatch, "futex" },
    [SYS_thread_create] = { sys_native_thread_create, "thread_create" },
    [SYS_gettid] = { sys_native_gettid, "gettid" },
    [SYS_thread_exit] = { sys_native_thread_exit, "thread_exit" },
    [SYS_sched_yield] = { sys_native_sched_yield, "sched_yield" },
    [SYS_tgkill] = { sys_native_tgkill, "tgkill" },
    [SYS_pledge] = { sys_proc_dispatch, "pledge" },
#endif

/* The fs syscall group is served by the arch-neutral kernel/syscall/sys_fs.c.
 * x86 serves it unconditionally; aarch64 serves it together with the VFS
 * gate (2026-11-18), the rest of the full-set entries stay hidden behind
 * OS01_SYSCALL_A64_SUBSET. */
#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_VFS
    [SYS_write] = { sys_fs_dispatch, "write" },
    [SYS_read] = { sys_fs_dispatch, "read" },
    [SYS_open] = { sys_fs_dispatch, "open" },
    [SYS_close] = { sys_fs_dispatch, "close" },
    [SYS_dup] = { sys_fs_dispatch, "dup" },
    [SYS_dup2] = { sys_fs_dispatch, "dup2" },
    [SYS_pipe] = { sys_fs_dispatch, "pipe" },
    [SYS_chdir] = { sys_fs_dispatch, "chdir" },
    [SYS_getcwd] = { sys_fs_dispatch, "getcwd" },
    [SYS_stat] = { sys_fs_dispatch, "stat" },
    [SYS_fstat] = { sys_fs_dispatch, "fstat" },
    [SYS_lseek] = { sys_fs_dispatch, "lseek" },
    [SYS_fcntl] = { sys_fs_dispatch, "fcntl" },
    [SYS_ioctl] = { sys_fs_dispatch, "ioctl" },
    [SYS_getdents64] = { sys_fs_dispatch, "getdents64" },
    [SYS_access] = { sys_fs_dispatch, "access" },
    [SYS_unlink] = { sys_fs_dispatch, "unlink" },
    [SYS_mkdir] = { sys_fs_dispatch, "mkdir" },
    [SYS_rmdir] = { sys_fs_dispatch, "rmdir" },
    [SYS_rename] = { sys_fs_dispatch, "rename" },
    [SYS_truncate] = { sys_fs_dispatch, "truncate" },
    [SYS_ftruncate] = { sys_fs_dispatch, "ftruncate" },
    [SYS_chmod] = { sys_fs_dispatch, "chmod" },
    [SYS_fchmod] = { sys_fs_dispatch, "fchmod" },
    [SYS_poll] = { sys_fs_dispatch, "poll" },
    [SYS_ppoll] = { sys_fs_dispatch, "ppoll" },
    [SYS_select] = { sys_fs_dispatch, "select" },
    [SYS_pselect6] = { sys_fs_dispatch, "pselect6" },
    [SYS_symlink] = { sys_fs_dispatch, "symlink" },
    [SYS_readlink] = { sys_fs_dispatch, "readlink" },
    [SYS_lstat] = { sys_fs_dispatch, "lstat" },
    [SYS_fstatat] = { sys_fs_dispatch, "fstatat" },
    [SYS_fsync] = { sys_fs_dispatch, "fsync" },
    [SYS_readv] = { sys_fs_dispatch, "readv" },
    [SYS_writev] = { sys_fs_dispatch, "writev" },
    [SYS_openat] = { sys_fs_dispatch, "openat" },
    [SYS_dup3] = { sys_fs_dispatch, "dup3" },
    [SYS_pipe2] = { sys_fs_dispatch, "pipe2" },
    [SYS_memfd_create] = { sys_fs_dispatch, "memfd_create" },
    [SYS_kqueue] = { sys_fs_dispatch, "kqueue" },
    [SYS_kevent] = { sys_fs_dispatch, "kevent" },
    [SYS_mount] = { sys_fs_dispatch, "mount" },
    [SYS_umount2] = { sys_fs_dispatch, "umount2" },
#endif /* !OS01_SYSCALL_A64_SUBSET || OS01_HAS_VFS */
#ifndef OS01_SYSCALL_A64_SUBSET
    [SYS_msync] = { sys_mm_dispatch, "msync" },
    [SYS_putchar] = { sys_misc_dispatch, "putchar" },
    [SYS_getrandom] = { sys_misc_dispatch, "getrandom" },
    [SYS_sync] = { sys_misc_dispatch, "sync" },
    [SYS_reboot] = { sys_misc_dispatch, "reboot" },
    [SYS_uname] = { sys_misc_dispatch, "uname" },
    [SYS_arch_prctl] = { sys_misc_dispatch, "arch_prctl" },
#endif
/* Socket syscalls are routed through the arch-neutral kernel/syscall/sys_socket.c:
 * AF_UNIX endpoints need VFS + userspace, not lwIP, so a product build with
 * ARCH_ENABLE_LWIP=0 still provides full local IPC (socket/bind/listen/accept/
 * connect/socketpair/sendto/recvfrom/getsockname/getpeername/getsockopt/
 * setsockopt/shutdown).  AArch64 selftest variants keep the frozen table
 * (OS01_HAS_USERSPACE=0). */
#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE
    [SYS_socket] = { sys_socket_dispatch, "socket" },
    [SYS_socketpair] = { sys_socket_dispatch, "socketpair" },
    [SYS_bind] = { sys_socket_dispatch, "bind" },
    [SYS_connect] = { sys_socket_dispatch, "connect" },
    [SYS_listen] = { sys_socket_dispatch, "listen" },
    [SYS_accept] = { sys_socket_dispatch, "accept" },
    [SYS_sendto] = { sys_socket_dispatch, "sendto" },
    [SYS_recvfrom] = { sys_socket_dispatch, "recvfrom" },
    [SYS_setsockopt] = { sys_socket_dispatch, "setsockopt" },
    [SYS_getsockopt] = { sys_socket_dispatch, "getsockopt" },
    [SYS_getsockname] = { sys_socket_dispatch, "getsockname" },
    [SYS_getpeername] = { sys_socket_dispatch, "getpeername" },
    [SYS_shutdown] = { sys_socket_dispatch, "shutdown" },
    [SYS_sendmsg] = { sys_socket_dispatch, "sendmsg" },
    [SYS_recvmsg] = { sys_socket_dispatch, "recvmsg" },
#endif
/* The IPv4-only interface query stays behind the lwIP gate (sys_net.c). */
#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_NET
    [SYS_getifaddr] = { sys_net_dispatch, "getifaddr" },
#endif
};
bool syscall_has_handler(uint64_t nr)
{
    return nr < (uint64_t)(sizeof(syscall_table) / sizeof(syscall_table[0])) &&
           syscall_table[nr].handler != 0;
}

const char *syscall_name(uint64_t nr)
{
    return nr < (uint64_t)(sizeof(syscall_table) / sizeof(syscall_table[0]))
               ? syscall_table[nr].name
               : 0;
}

int64_t syscall_dispatch(syscall_ctx_t *ctx)
{
    if (!ctx || !syscall_has_handler(ctx->nr))
        return -EINVAL;
    if (!syscall_pledge_allowed(ctx->nr))
        return -EPERM;
    return syscall_table[ctx->nr].handler(ctx);
}
