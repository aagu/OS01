#ifndef _SYS_SYSCALL_H
#define _SYS_SYSCALL_H

#include <stdint.h>
#ifndef OS01_HOST_TEST
#include <libc_arch/syscall.h>
#endif

// ── Syscall numbers ───────────────────────────────────────
#define SYS_putchar  0
#define SYS_write    1    // write(fd, buf, len)  — fd-based
#define SYS_exit     2
#define SYS_brk      3
#define SYS_getpid   4
#define SYS_exec     5
#define SYS_read     6    // read(fd, buf, len)   — fd-based
#define SYS_open     7
#define SYS_close    8
#define SYS_dup      9
#define SYS_dup2    10
#define SYS_fork    11
#define SYS_waitpid 12
#define SYS_pipe    13
#define SYS_chdir   14
#define SYS_getcwd  15
#define SYS_stat    16
#define SYS_fstat   17
#define SYS_lseek   18
#define SYS_fcntl   19
#define SYS_ioctl   20
#define SYS_getdents64 21
#define SYS_access  22
#define SYS_unlink  23
#define SYS_mkdir   24
#define SYS_rmdir   25
#define SYS_rename  26
#define SYS_truncate 27
#define SYS_ftruncate 28
#define SYS_time        29
#define SYS_gettimeofday 30
#define SYS_nanosleep   31
#define SYS_chmod       32
#define SYS_fchmod      33
#define SYS_times       34
#define SYS_uname       35
#define SYS_getppid     36
#define SYS_umask       37
#define SYS_kill        38
#define SYS_signal      39
#define SYS_sync        40
#define SYS_reboot      41
#define SYS_sigprocmask 42
#define SYS_sigreturn  43
#define SYS_mmap        44
#define SYS_mprotect    45
#define SYS_munmap      46
#define SYS_futex      47
#define SYS_poll       48
#define SYS_ppoll      49   // v1: stub (returns -ENOSYS)
#define SYS_select     50   // v1: adaptor on top of do_poll
#define SYS_pselect6   51   // v1: adaptor on top of do_poll

// ── Socket networking (Phase 10) ───────────────────────────
#define SYS_socket        52
#define SYS_bind          53
#define SYS_connect       54
#define SYS_listen        55
#define SYS_accept        56
#define SYS_sendto        57
#define SYS_recvfrom      58
#define SYS_setsockopt    59
#define SYS_getsockopt    60
#define SYS_getsockname   61
#define SYS_getpeername   62
#define SYS_getifaddr     63
#define SYS_shutdown      64
#define SYS_clock_gettime 65
#define SYS_getrandom     66
#define SYS_setpgid       67
#define SYS_getpgid       68
#define SYS_setsid        69
#define SYS_getsid        70

// ── Symlink support ───────────────────────────────────────
#define SYS_symlink       71   // symlink(target, linkpath)
#define SYS_readlink      72   // readlink(path, buf, bufsz)
#define SYS_lstat         73   // lstat(path, buf)
#define SYS_fstatat       74   // fstatat(dirfd, path, buf, flags)
#define SYS_getrlimit     75   // getrlimit(resource, rlim)
#define SYS_setrlimit     76   // setrlimit(resource, rlim)
#define SYS_msync         77   // msync(addr, length, flags)
#define SYS_fsync         78   // fsync(fd)
#define SYS_arch_prctl    79   // arch_prctl(op, arg) — raw FS base control
#define SYS_readv         80   // readv(fd, iov, iovcnt)
#define SYS_writev        81   // writev(fd, iov, iovcnt)
#define SYS_openat        82   // openat(dirfd, path, flags, mode)
#define SYS_dup3          83   // dup3(oldfd, newfd, flags)
#define SYS_pipe2         84   // pipe2(fds, flags)
#define SYS_alarm         85   // alarm(seconds)
#define SYS_setitimer     86   // setitimer(which, new_value, old_value)
#define SYS_getitimer     87   // getitimer(which, curr_value)
#define SYS_wait4         88   // wait4(pid, status, options, rusage)
#define SYS_socketpair    89   // socketpair(domain, type, protocol, sv)
#define SYS_sendmsg       90   // sendmsg(sockfd, msg, flags)
#define SYS_recvmsg       91   // recvmsg(sockfd, msg, flags)
#define SYS_memfd_create  92   // memfd_create(name, flags)
#define SYS_thread_create 93   // thread_create(const struct os01_thread_create_args *args)
#define SYS_gettid        94   // gettid()
#define SYS_thread_exit   95   // thread_exit(int status)
#define SYS_sched_yield   96   // sched_yield()
#define SYS_tgkill        97   // tgkill(int tgid, int tid, int sig)
#define SYS_kqueue        98   // kqueue()
#define SYS_kevent        99   // kevent(kq, changelist, nchanges, eventlist, nevents, timeout)
#define SYS_pledge        100  // os01_pledge(allow_mask, flags)
#define SYS_mount         101  // mount(source, target, fstype, mountflags, data)
#define SYS_umount2       102  // umount2(target, flags)
#define SYS_clock_settime 103  // clock_settime(clk_id, tp)
#define SYS_sigaction     104  // sigaction(signum, act, oldact, sigsetsize)
#define SYS_sigqueue      105  // sigqueue(pid, sig, sigval_raw)

// Compile-time cross-check: libc SYS_* values must mirror kernel/include/uapi/syscall.h.
// If the kernel side changes these numbers, update this assertion or libc will
// dispatch the wrong syscall. test/cases/test_bootinfo_abi.c documents the same
// pattern (see also the explicit _Static_assert block below).
_Static_assert(SYS_getifaddr == 63, "SYS_getifaddr drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_symlink   == 71, "SYS_symlink drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_readlink  == 72, "SYS_readlink drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_lstat     == 73, "SYS_lstat drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_fstatat   == 74, "SYS_fstatat drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_getrlimit == 75, "SYS_getrlimit drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_setrlimit == 76, "SYS_setrlimit drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_arch_prctl == 79, "SYS_arch_prctl drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_alarm     == 85, "SYS_alarm drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_setitimer == 86, "SYS_setitimer drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_getitimer == 87, "SYS_getitimer drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_wait4     == 88, "SYS_wait4 drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_socketpair == 89, "SYS_socketpair drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_sendmsg == 90, "SYS_sendmsg drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_recvmsg == 91, "SYS_recvmsg drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_memfd_create == 92, "SYS_memfd_create drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_thread_create == 93, "SYS_thread_create drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_gettid == 94, "SYS_gettid drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_thread_exit == 95, "SYS_thread_exit drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_sched_yield == 96, "SYS_sched_yield drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_tgkill == 97, "SYS_tgkill drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_kqueue == 98, "SYS_kqueue drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_kevent == 99, "SYS_kevent drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_pledge == 100, "SYS_pledge drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_mount == 101, "SYS_mount drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_umount2 == 102, "SYS_umount2 drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_clock_settime == 103, "SYS_clock_settime drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_sigaction == 104, "SYS_sigaction drift vs kernel/include/uapi/syscall.h");
_Static_assert(SYS_sigqueue == 105, "SYS_sigqueue drift vs kernel/include/uapi/syscall.h");

// ── Generic syscall helper ─────────────────────────────────
// The declarations below are given C language linkage so a C++ consumer
// sees the same symbol names as a C consumer: without it the C++ name
// would be mangled and a C++ caller could never bind to the C library's
// symbol.  The header-local `static inline` wrappers keep their own
// (internal) linkage; they are never referenced across a library
// boundary.  NOTE: sys/syscall.h also provides a raw `fork()` wrapper,
// which shadows the POSIX `fork()` declared by <unistd.h>; that
// shadowing is pre-existing and is recorded for the task that owns fork().
#ifdef __cplusplus
extern "C" {
#endif

#ifdef OS01_HOST_TEST
int64_t host_test_syscall(uint64_t nr, uint64_t arg1, uint64_t arg2, uint64_t arg3) __attribute__((weak));
static inline int64_t syscall(uint64_t nr, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    if (host_test_syscall)
        return host_test_syscall(nr, arg1, arg2, arg3);
    return -38; /* -ENOSYS */
}
#else
static inline int64_t syscall(uint64_t nr, uint64_t arg1, uint64_t arg2, uint64_t arg3)
{
    return __arch_syscall3(nr, arg1, arg2, arg3);
}
#endif

// 2-arg alias for clarity at call sites
static inline int64_t syscall2(uint64_t nr, uint64_t arg1, uint64_t arg2) {
    return syscall(nr, arg1, arg2, 0);
}

// 3-arg alias for clarity at call sites (same as syscall(nr, a1, a2, a3))
static inline int64_t syscall3(uint64_t nr,
                                uint64_t arg1, uint64_t arg2, uint64_t arg3) {
    return syscall(nr, arg1, arg2, arg3);
}

// 4-arg syscall (dispatched via <libc_arch/syscall.h>)
static inline int64_t syscall4(uint64_t nr,
                                uint64_t arg1, uint64_t arg2, uint64_t arg3,
                                uint64_t arg4) {
#ifdef OS01_HOST_TEST
    (void)nr; (void)arg1; (void)arg2; (void)arg3; (void)arg4;
    return -38; /* -ENOSYS */
#else
    return __arch_syscall4(nr, arg1, arg2, arg3, arg4);
#endif
}

// ── Convenience wrappers (inline for hot paths) ────────────

static inline int64_t exec(const char *path, char *const argv[], char *const envp[])
{
    return syscall(SYS_exec, (uint64_t)path, (uint64_t)argv, (uint64_t)envp);
}

// NOTE: fork() lives in <unistd.h> (libc/unistd/fork.c) so pthread_atfork()
// handlers run around SYS_fork.
// NOTE: exit() lives in <stdlib.h>, not here. <stdlib.h> declares the
// POSIX exit(3) which routes through atexit handlers before the SYS_exit
// syscall; a raw syscall-only wrapper in this header would shadow that
// definition and recreate the AAGU-4.6 dead-chain bug. Use _exit() from
// <unistd.h> when you genuinely want the syscall without atexit.
static inline int sync(void)
{
    return (int)syscall(SYS_sync, 0, 0, 0);
}

#define RB_AUTOBOOT   0x01234567
#define RB_POWER_OFF  0x4321FEDC
#define RB_HALT_SYSTEM 0xCDEF0123

static inline int reboot(int cmd)
{
    return (int)syscall(SYS_reboot, (uint64_t)cmd, 0, 0);
}

// ── 6-argument syscall (for mmap, dispatched via <libc_arch/syscall.h>) ──

static inline int64_t syscall6(uint64_t nr,
                                uint64_t arg1, uint64_t arg2, uint64_t arg3,
                                uint64_t arg4, uint64_t arg5, uint64_t arg6)
{
#ifdef OS01_HOST_TEST
    (void)nr; (void)arg1; (void)arg2; (void)arg3;
    (void)arg4; (void)arg5; (void)arg6;
    return -38; /* -ENOSYS */
#else
    return __arch_syscall6(nr, arg1, arg2, arg3, arg4, arg5, arg6);
#endif
}

#ifdef __cplusplus
}
#endif

#endif
