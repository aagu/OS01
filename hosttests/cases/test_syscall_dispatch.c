/* @os01-test
 * id: test_syscall_dispatch
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: syscall-dispatch
 * framework: none
 * scenarios: [sched.syscall.a64_subset]
 */
/* @os01-test
 * id: test_syscall_dispatch_subset
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * scenarios: []
 */
#include <errno.h>
#include "../include/test_framework.h"
#include <stdio.h>
#include <string.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>

/* Family stand-ins record the production dispatcher input, catching missing
 * registrations, dropped sixth arguments, or accidental context mutation.
 * Handler behavior remains covered by the syscall E2E suite. */
static syscall_ctx_t *received;
int64_t sys_fs_dispatch(syscall_ctx_t *ctx)
{
    received = ctx;
    return -EBADF;
}

int64_t sys_mm_dispatch(syscall_ctx_t *ctx) { received = ctx; return -EBADF; }
int64_t sys_time_dispatch(syscall_ctx_t *ctx) { received = ctx; return -EBADF; }
int64_t sys_misc_dispatch(syscall_ctx_t *ctx) { received = ctx; return -EBADF; }
/* The socket group is the entry set the aarch64 product kernel opens
 * here, so its stand-in reports a dedicated sentinel: a row wired to the
 * wrong family can no longer hide behind the shared -EBADF value. */
#define NET_DISPATCH_MARK (-1012)
/* socketpair plus the four local-capable entries are routed by
 * sys_socket_dispatch (which then picks local vs IPv4); the remaining
 * transport rows still reach sys_net_dispatch directly. */
#define SOCKET_DISPATCH_MARK (-1013)
int64_t sys_net_dispatch(syscall_ctx_t *ctx) { received = ctx; return NET_DISPATCH_MARK; }
int64_t sys_socket_dispatch(syscall_ctx_t *ctx) { received = ctx; return SOCKET_DISPATCH_MARK; }
int64_t sys_proc_dispatch(syscall_ctx_t *ctx) { received = ctx; return -EBADF; }
int64_t sys_resource_dispatch(syscall_ctx_t *ctx) { received = ctx; return -EBADF; }

/* The four shared native entries live in kernel/syscall/sys_native.c.  Their
 * stand-ins are distinguishable from each other AND from the family stubs, so
 * a table entry wired to the wrong handler cannot hide behind a sibling's
 * value. */
#define NATIVE_EXIT_MARK          (-1001)
#define NATIVE_FORK_MARK          (-1005)
#define NATIVE_WAITPID_MARK       (-1006)
#define NATIVE_EXEC_MARK          (-1007)
#define NATIVE_KILL_MARK          (-1008)
#define NATIVE_SIGNAL_MARK        (-1009)
#define NATIVE_SIGPROCMASK_MARK   (-1010)
#define NATIVE_SIGRETURN_MARK     (-1011)
#define NATIVE_GETPID_MARK        (-1002)
#define NATIVE_GETPPID_MARK       (-1003)
#define NATIVE_CLOCK_GETTIME_MARK (-1004)
#define NATIVE_THREAD_CREATE_MARK  113
#define NATIVE_GETTID_MARK         114
#define NATIVE_THREAD_EXIT_MARK    115
#define NATIVE_SCHED_YIELD_MARK    116
#define NATIVE_TGKILL_MARK         117

int64_t sys_native_exit(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_EXIT_MARK;
}

int64_t sys_native_fork(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_FORK_MARK;
}

int64_t sys_native_waitpid(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_WAITPID_MARK;
}

int64_t sys_native_wait4(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_WAITPID_MARK;
}

int64_t sys_native_exec(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_EXEC_MARK;
}

int64_t sys_native_kill(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_KILL_MARK;
}

int64_t sys_native_signal(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_SIGNAL_MARK;
}

int64_t sys_native_sigaction(syscall_ctx_t *ctx)
{
    received = ctx;
    return 104104;
}

int64_t sys_native_sigqueue(syscall_ctx_t *ctx)
{
    received = ctx;
    return 105105;
}

int64_t sys_native_sigprocmask(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_SIGPROCMASK_MARK;
}

int64_t sys_native_sigreturn(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_SIGRETURN_MARK;
}

int64_t sys_native_getpid(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_GETPID_MARK;
}

int64_t sys_native_getppid(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_GETPPID_MARK;
}

int64_t sys_native_clock_gettime(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_CLOCK_GETTIME_MARK;
}

int64_t sys_native_clock_settime(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_CLOCK_GETTIME_MARK;
}

int64_t sys_native_thread_create(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_THREAD_CREATE_MARK;
}

int64_t sys_native_gettid(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_GETTID_MARK;
}

int64_t sys_native_thread_exit(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_THREAD_EXIT_MARK;
}

int64_t sys_native_sched_yield(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_SCHED_YIELD_MARK;
}

int64_t sys_native_tgkill(syscall_ctx_t *ctx)
{
    received = ctx;
    return NATIVE_TGKILL_MARK;
}

/* The value the shared native handler must report for `nr`; every other
 * entry belongs to a family stub. */
static int64_t expected_return(uint64_t nr)
{
    switch (nr) {
    case SYS_exit:          return NATIVE_EXIT_MARK;
    case SYS_fork:          return NATIVE_FORK_MARK;
    case SYS_waitpid:       return NATIVE_WAITPID_MARK;
    case SYS_exec:          return NATIVE_EXEC_MARK;
    case SYS_kill:          return NATIVE_KILL_MARK;
    case SYS_signal:        return NATIVE_SIGNAL_MARK;
    case SYS_sigprocmask:   return NATIVE_SIGPROCMASK_MARK;
    case SYS_sigreturn:     return NATIVE_SIGRETURN_MARK;
    case SYS_getpid:        return NATIVE_GETPID_MARK;
    case SYS_getppid:       return NATIVE_GETPPID_MARK;
    case SYS_clock_gettime: return NATIVE_CLOCK_GETTIME_MARK;
    case SYS_clock_settime: return NATIVE_CLOCK_GETTIME_MARK;
    case SYS_thread_create: return NATIVE_THREAD_CREATE_MARK;
    case SYS_gettid:        return NATIVE_GETTID_MARK;
    case SYS_thread_exit:   return NATIVE_THREAD_EXIT_MARK;
    case SYS_sched_yield:   return NATIVE_SCHED_YIELD_MARK;
    case SYS_tgkill:        return NATIVE_TGKILL_MARK;
    case SYS_socket:        return SOCKET_DISPATCH_MARK;
    case SYS_socketpair:    return SOCKET_DISPATCH_MARK;
    case SYS_bind:          return SOCKET_DISPATCH_MARK;
    case SYS_connect:       return SOCKET_DISPATCH_MARK;
    case SYS_listen:        return SOCKET_DISPATCH_MARK;
    case SYS_accept:        return SOCKET_DISPATCH_MARK;
    case SYS_sendto:        return SOCKET_DISPATCH_MARK;
    case SYS_recvfrom:      return SOCKET_DISPATCH_MARK;
    case SYS_setsockopt:    return SOCKET_DISPATCH_MARK;
    case SYS_getsockopt:    return SOCKET_DISPATCH_MARK;
    case SYS_getsockname:   return SOCKET_DISPATCH_MARK;
    case SYS_getpeername:   return SOCKET_DISPATCH_MARK;
    case SYS_getifaddr:     return NET_DISPATCH_MARK;
    case SYS_shutdown:      return SOCKET_DISPATCH_MARK;
    case SYS_sendmsg:       return SOCKET_DISPATCH_MARK;
    case SYS_recvmsg:       return SOCKET_DISPATCH_MARK;
    default:                return -EBADF;
    }
}

/* The 13 socket numbers are pinned literally AND through their SYS_*
 * macro, so a renumbered UAPI header or a drifted table row fails here
 * instead of silently moving an ABI contract.  The full x86 table and
 * the aarch64 product configuration walk the very same rows. */
struct net_syscall_row {
    uint64_t nr;
    uint64_t macro;
    const char *name;
};

static const struct net_syscall_row net_rows[] = {
    { 52, SYS_socket,      "socket" },
    { 89, SYS_socketpair,  "socketpair" },
    { 90, SYS_sendmsg,     "sendmsg" },
    { 91, SYS_recvmsg,     "recvmsg" },
    { 53, SYS_bind,        "bind" },
    { 54, SYS_connect,     "connect" },
    { 55, SYS_listen,      "listen" },
    { 56, SYS_accept,      "accept" },
    { 57, SYS_sendto,      "sendto" },
    { 58, SYS_recvfrom,    "recvfrom" },
    { 59, SYS_setsockopt,  "setsockopt" },
    { 60, SYS_getsockopt,  "getsockopt" },
    { 61, SYS_getsockname, "getsockname" },
    { 62, SYS_getpeername, "getpeername" },
    { 63, SYS_getifaddr,   "getifaddr" },
    { 64, SYS_shutdown,    "shutdown" },
};

static int check_net_rows(void)
{
    for (unsigned i = 0; i < sizeof(net_rows) / sizeof(net_rows[0]); i++) {
        const struct net_syscall_row *row = &net_rows[i];

        if (row->macro != row->nr) {
            fprintf(stderr, "net syscall %llu drifted from its SYS_* macro (%llu)\n",
                    (unsigned long long)row->nr, (unsigned long long)row->macro);
            return 1;
        }
        if (!syscall_has_handler(row->nr)) {
            fprintf(stderr, "net syscall %llu must have a handler\n",
                    (unsigned long long)row->nr);
            return 1;
        }
        const char *name = syscall_name(row->nr);
        if (!name || strcmp(name, row->name) != 0) {
            fprintf(stderr, "net syscall %llu must be named \"%s\"\n",
                    (unsigned long long)row->nr, row->name);
            return 1;
        }

        syscall_ctx_t ctx = { .nr = row->nr,
            .args = { 11, 22, 33, 44, 55, 66 }, .arch_frame = NULL };
        ctx.arch_frame = &ctx;
        received = NULL;
        int64_t ret = syscall_dispatch(&ctx);
        if (ret != expected_return(row->nr) || received != &ctx) {
            fprintf(stderr, "socket syscall %llu did not reach its family\n",
                    (unsigned long long)row->nr);
            return 1;
        }
        if (received->nr != row->nr || received->arch_frame != &ctx ||
            received->suppress_writeback) {
            fprintf(stderr, "net syscall %llu did not preserve its context\n",
                    (unsigned long long)row->nr);
            return 1;
        }
        for (unsigned j = 0; j < 6; j++) {
            if (received->args[j] != 11 * (j + 1)) {
                fprintf(stderr, "net syscall %llu dropped argument %u\n",
                        (unsigned long long)row->nr, j);
                return 1;
            }
        }
    }
    return 0;
}

static int run_syscall_dispatch_table(void)
{
    syscall_ctx_t ctx = { .nr = UINT64_MAX };

    /* An empty context never reaches a handler. */
    if (syscall_dispatch(NULL) != -EINVAL)
        return 1;

#ifdef OS01_SYSCALL_A64_SUBSET
    /* ── AArch64 subset ─────────────────────────────────────────
     * The AArch64 port compiles the SAME table with the five shared
     * native entries (including fork, the one process number M4
     * opens) plus the four anonymous-VM numbers (brk/mmap/mprotect/
     * munmap).  Every other number must be absent: a leftover entry
     * would let an unsupported number reach user mode through the
     * AArch64 SVC path. */
    static const uint64_t shared[] = {
        SYS_exit, SYS_getpid, SYS_getppid, SYS_clock_gettime, SYS_fork,
        SYS_waitpid, SYS_exec, SYS_kill, SYS_signal, SYS_sigprocmask,
        SYS_sigreturn, SYS_brk, SYS_mmap, SYS_mprotect, SYS_munmap,
    };
    for (unsigned i = 0; i < sizeof(shared) / sizeof(shared[0]); i++) {
        if (!syscall_has_handler(shared[i])) {
            fprintf(stderr, "shared syscall %llu must have a handler\n",
                    (unsigned long long)shared[i]);
            return 1;
        }
        if (!syscall_name(shared[i])) {
            fprintf(stderr, "shared syscall %llu must have a trace name\n",
                    (unsigned long long)shared[i]);
            return 1;
        }
        ctx = (syscall_ctx_t){ .nr = shared[i],
            .args = { 11, 22, 33, 44, 55, 66 }, .arch_frame = &ctx };
        received = NULL;
        int64_t ret = syscall_dispatch(&ctx);
        if (ret != expected_return(shared[i]) || received != &ctx ||
            ctx.arch_frame != &ctx || ctx.suppress_writeback) {
            fprintf(stderr, "shared syscall %llu did not reach its own handler\n",
                    (unsigned long long)shared[i]);
            return 1;
        }
        for (unsigned j = 0; j < 6; j++)
            if (ctx.args[j] != 11 * (j + 1)) return 1;
    }

    /* The fs syscall group is served together with the VFS gate
     * (kernel/syscall/sys_fs.c, OS01_HAS_VFS=1 on aarch64 since
     * 2026-11-18). */
    if (!syscall_has_handler(SYS_read) || !syscall_has_handler(SYS_open) ||
        !syscall_has_handler(SYS_close) || !syscall_has_handler(SYS_kqueue) ||
        !syscall_has_handler(SYS_kevent)) {
        fprintf(stderr, "AArch64 VFS-gated fs group must be served\n");
        return 1;
    }

    /* The time, resource, proc, futex, and putchar syscall groups are served on
     * aarch64 product userspace (OS01_HAS_USERSPACE=1). */
    if (!syscall_has_handler(SYS_time) || !syscall_has_handler(SYS_gettimeofday) ||
        !syscall_has_handler(SYS_nanosleep) || !syscall_has_handler(SYS_times) ||
        !syscall_has_handler(SYS_getrlimit) || !syscall_has_handler(SYS_setrlimit) ||
        !syscall_has_handler(SYS_umask) || !syscall_has_handler(SYS_setpgid) ||
        !syscall_has_handler(SYS_getpgid) || !syscall_has_handler(SYS_setsid) ||
        !syscall_has_handler(SYS_getsid) || !syscall_has_handler(SYS_putchar) ||
        !syscall_has_handler(SYS_futex) || !syscall_has_handler(SYS_pledge)) {
        fprintf(stderr, "AArch64 userspace time/proc/resource/futex/putchar group must be served\n");
        return 1;
    }

    /* The socket group is served on the aarch64 product kernel
     * (OS01_HAS_NET=1); the shared 13 rows above prove every number
     * reaches sys_net_dispatch.  Numbers the port still does not
     * serve: arch_prctl, an out-of-range number, and a high-bit
     * polluted number. */
    if (check_net_rows())
        return 1;
    if (syscall_has_handler(SYS_arch_prctl) ||
        syscall_has_handler(UINT64_MAX) ||
        syscall_has_handler((1ULL << 32) | SYS_getpid)) {
        fprintf(stderr, "AArch64 subset exposes an unsupported syscall\n");
        return 1;
    }
    const uint64_t hidden[] = {
        SYS_arch_prctl, UINT64_MAX,
        (1ULL << 32) | SYS_getpid,
    };
    for (unsigned i = 0; i < sizeof(hidden) / sizeof(hidden[0]); i++) {
        ctx.nr = hidden[i];
        if (syscall_dispatch(&ctx) != -EINVAL) {
            fprintf(stderr, "hidden syscall %llu must dispatch to -EINVAL\n",
                    (unsigned long long)hidden[i]);
            return 1;
        }
    }
#else
    /* ── Full x86 table ─────────────────────────────────────────
     * The x86 port keeps the complete set: every registered number
     * still reaches a handler and the context survives untouched. */
    /* SYS_getpeername IS number 62, so the old "62 is unregistered"
     * probe cannot be kept alongside the new "getpeername has a
     * handler" assertion: ``!has(62) || has(62)`` is true for every
     * table and this block returned 1 without printing anything.
     * An out-of-range number (UINT64_MAX) still pins the
     * unregistered-number contract. */
    if (!syscall_has_handler(SYS_getpeername) ||
        syscall_has_handler(UINT64_MAX) ||
        !syscall_name(SYS_getpeername) ||
        strcmp(syscall_name(SYS_getpeername), "getpeername") != 0)
        return 1;
    /* arch_prctl is a real x86-only misc entry: number 79, trace name
     * "arch_prctl", reached through sys_misc_dispatch with both
     * arguments intact. */
    if (!syscall_has_handler(SYS_arch_prctl) || !syscall_name(SYS_arch_prctl) ||
        strcmp(syscall_name(SYS_arch_prctl), "arch_prctl") != 0) {
        fprintf(stderr, "native syscall 79 must be arch_prctl\n");
        return 1;
    }
    /* 62 is SYS_getpeername and now reaches sys_net_dispatch, so it
     * must no longer dispatch to -EINVAL.  Only an out-of-range number
     * still pins the unregistered-dispatch contract. */
    ctx.nr = UINT64_MAX;
    if (syscall_dispatch(&ctx) != -EINVAL)
        return 1;
    if (check_net_rows())
        return 1;
    const uint64_t calls[] = {
        SYS_write, SYS_read, SYS_open, SYS_close, SYS_dup, SYS_dup2,
        SYS_pipe, SYS_chdir, SYS_getcwd, SYS_stat, SYS_fstat, SYS_lseek,
        SYS_fcntl, SYS_ioctl, SYS_getdents64, SYS_access, SYS_unlink,
        SYS_mkdir, SYS_rmdir, SYS_rename, SYS_truncate, SYS_ftruncate,
        SYS_chmod, SYS_fchmod, SYS_poll, SYS_ppoll, SYS_select,
        SYS_pselect6, SYS_symlink, SYS_readlink, SYS_lstat, SYS_fstatat,
        SYS_getrlimit, SYS_setrlimit, SYS_msync, SYS_fsync,
        SYS_brk, SYS_mmap, SYS_mprotect, SYS_munmap, SYS_futex,
        SYS_time, SYS_gettimeofday, SYS_clock_gettime, SYS_clock_settime, SYS_nanosleep, SYS_times,
        SYS_putchar, SYS_getrandom, SYS_sync, SYS_reboot, SYS_uname,
        SYS_socket, SYS_socketpair, SYS_connect, SYS_sendto, SYS_recvfrom, SYS_bind,
        SYS_listen, SYS_accept, SYS_setsockopt, SYS_getsockname,
        SYS_getpeername, SYS_getifaddr, SYS_getsockopt, SYS_shutdown,
        SYS_sendmsg, SYS_recvmsg, SYS_memfd_create, SYS_kqueue, SYS_kevent,
        SYS_exit, SYS_getpid, SYS_exec, SYS_fork, SYS_waitpid, SYS_getppid,
        SYS_umask, SYS_kill, SYS_signal, SYS_sigprocmask, SYS_sigreturn,
        SYS_setpgid, SYS_getpgid, SYS_setsid, SYS_getsid, SYS_pledge,
        SYS_arch_prctl,
    };
    for (unsigned i = 0; i < sizeof(calls) / sizeof(calls[0]); i++) {
        ctx = (syscall_ctx_t){ .nr = calls[i],
            .args = { 11, 22, 33, 44, 55, 66 }, .arch_frame = &ctx };
        received = NULL;
        if (!syscall_has_handler(ctx.nr) ||
            syscall_dispatch(&ctx) != expected_return(ctx.nr) ||
            received != &ctx || ctx.arch_frame != &ctx || ctx.suppress_writeback) {
            fprintf(stderr, "syscall %llu did not preserve dispatch context\n",
                    (unsigned long long)ctx.nr);
            return 1;
        }
        for (unsigned j = 0; j < 6; j++)
            if (ctx.args[j] != 11 * (j + 1)) return 1;
    }
#endif
    puts("syscall dispatch: PASS");
    return 0;
}

static void case_syscall_dispatch_table(void)
{
    assert_eq(0, run_syscall_dispatch_table());
}

HOST_CASE(syscall_dispatch, syscall_dispatch_table, NULL, case_syscall_dispatch_table, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

int64_t task_send_signal_info(int64_t pid, int sig, const void *info) { (void)pid; (void)sig; (void)info; return -38; }
