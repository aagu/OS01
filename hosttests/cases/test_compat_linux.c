/* @os01-test
 * id: test_compat_linux
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: compat-linux
 * framework: none
 * scenarios: [sched.compat.linux]
 */
#include <errno.h>
#include "../include/test_framework.h"
#include <stdio.h>
#include <string.h>
#include <syscall/compat.h>
#include <syscall/dispatch.h>
#include <syscall/resource.h>
#include <uapi/syscall.h>
#include <sched/signal.h>
#include <uapi/resource.h>
#include <uapi/futex.h>
#include <uapi/thread.h>
#include <config/limits.h>
#include <sched/task.h>
#include <sched/resource.h>
#include <sched/pledge.h>
#include <uapi/pledge.h>

static task_t compat_fake_task;
task_t *host_test_current = &compat_fake_task;

bool syscall_check_user_range(uint64_t addr, uint64_t size, bool writable) {
    (void)size; (void)writable;
    return addr != 0;
}
ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg) {
    (void)on_fault; (void)arg;
    if (!src || !dst) return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}
ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg) {
    (void)on_fault; (void)arg;
    if (!dst || !src) return -EFAULT;
    memcpy(dst, src, n);
    return (ssize_t)n;
}

/* Mock families to intercept dispatch calls from production compatibility layer */
static syscall_ctx_t *last_dispatched_ctx;
static int64_t mock_dispatch_return = 0;

int64_t sys_fs_dispatch(syscall_ctx_t *ctx)   { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_mm_dispatch(syscall_ctx_t *ctx)   { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_time_dispatch(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_misc_dispatch(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_net_dispatch(syscall_ctx_t *ctx)  { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_socket_dispatch(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_proc_dispatch(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_resource_dispatch(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }

/* The shared native entries (kernel/syscall/sys_native.c) are
 * reached by the 1:1 remapped Linux numbers; they record the same
 * context and report the same mocked result as the family stubs. */
int64_t sys_native_exit(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_fork(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_waitpid(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_wait4(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_exec(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_kill(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_signal(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return 12345; }
int64_t sys_native_sigaction(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return 12345; }
int64_t sys_native_sigqueue(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return 12345; }

static int64_t last_sigqueue_pid;
static int last_sigqueue_sig;
static signal_info_t last_sigqueue_info;
static int64_t mock_sigqueue_ret = 0;
int64_t task_send_signal_info(int64_t pid, int sig, const signal_info_t *info)
{
    last_sigqueue_pid = pid;
    last_sigqueue_sig = sig;
    if (info) last_sigqueue_info = *info;
    return mock_sigqueue_ret;
}
int64_t sys_native_sigprocmask(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_sigreturn(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_getpid(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_getppid(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_clock_gettime(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_clock_settime(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_thread_create(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_gettid(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_thread_exit(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_sched_yield(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }
int64_t sys_native_tgkill(syscall_ctx_t *ctx) { last_dispatched_ctx = ctx; return mock_dispatch_return; }

static int clone_stub_calls;
static struct os01_thread_create_args clone_stub_args;
static int *clone_stub_ptid;
static int *clone_stub_ctid;
static bool clone_stub_set_tls;
static int64_t clone_stub_ret = 999;

int64_t sched_clone_thread(const struct os01_thread_create_args *args,
                           void *arch_frame,
                           int *parent_tid_ptr,
                           int *child_tid_ptr,
                           bool set_tls)
{
    (void)arch_frame;
    clone_stub_calls++;
    clone_stub_args = *args;
    clone_stub_ptid = parent_tid_ptr;
    clone_stub_ctid = child_tid_ptr;
    clone_stub_set_tls = set_tls;
    return clone_stub_ret;
}

struct test_linux_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

struct test_linux_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

static int run_compat_linux_dispatch(void)
{
    /* 1. Compile-time & type sanity */
    _Static_assert(sizeof(compat_syscall_nr_t) == 2, "compat_syscall_nr_t must be 2 bytes");
    _Static_assert(sizeof(struct test_linux_utsname) == 390, "Linux utsname must be 390 bytes");

    /* 2. Null context guard */
    if (compat_linux_dispatch(NULL) != -EINVAL) {
        printf("FAIL: compat_linux_dispatch(NULL) must return -EINVAL\n");
        return 1;
    }

    /* 3. Out of bounds & unmapped / unsupported return -ENOSYS */
    syscall_ctx_t ctx;

    // Out of bounds
    ctx = (syscall_ctx_t){ .nr = LINUX_X86_64_NR_MAX };
    if (compat_linux_dispatch(&ctx) != -ENOSYS || compat_linux_has_syscall(ctx.nr)) {
        printf("FAIL: out-of-bounds linux nr %lu must return -ENOSYS\n", ctx.nr);
        return 1;
    }

    ctx = (syscall_ctx_t){ .nr = 999 };
    if (compat_linux_dispatch(&ctx) != -ENOSYS || compat_linux_has_syscall(ctx.nr)) {
        printf("FAIL: linux nr 999 must return -ENOSYS\n");
        return 1;
    }

    // Unmapped entry (Linux nr 334 = rseq)
    ctx = (syscall_ctx_t){ .nr = 334 };
    if (compat_linux_dispatch(&ctx) != -ENOSYS || compat_linux_has_syscall(ctx.nr)) {
        printf("FAIL: unmapped linux nr 334 must return -ENOSYS\n");
        return 1;
    }

    // Removed broken mappings must return -ENOSYS (85=creat, 86=link, 162=sync, 164=settimeofday)
    const uint64_t removed_nrs[] = { 85, 86, 162, 164 };
    for (unsigned i = 0; i < sizeof(removed_nrs) / sizeof(removed_nrs[0]); i++) {
        uint64_t bad_nr = removed_nrs[i];
        ctx = (syscall_ctx_t){ .nr = bad_nr };
        if (compat_linux_dispatch(&ctx) != -ENOSYS ||
            compat_linux_has_syscall(bad_nr) ||
            compat_linux_lookup_nr(bad_nr) != COMPAT_UNMAPPED) {
            printf("FAIL: removed linux nr %lu must be unmapped and return -ENOSYS\n", bad_nr);
            return 1;
        }
    }

    // Explicit unsupported sentinel (Linux nr 25 = mremap)
    ctx = (syscall_ctx_t){ .nr = 25 };
    if (compat_linux_dispatch(&ctx) != -ENOSYS || compat_linux_has_syscall(ctx.nr)) {
        printf("FAIL: unsupported linux nr 25 must return -ENOSYS\n");
        return 1;
    }
    if (compat_linux_lookup_nr(25) != COMPAT_UNSUPPORTED) {
        printf("FAIL: lookup_nr(25) must return COMPAT_UNSUPPORTED\n");
        return 1;
    }

    /* 4. Validate key iconic Linux x86_64 1:1 mappings */
    struct {
        uint64_t linux_nr;
        compat_syscall_nr_t expected_os_nr;
    } test_mappings[] = {
        { 0,   SYS_read },
        { 1,   SYS_write },
        { 2,   SYS_open },
        { 3,   SYS_close },
        { 4,   SYS_stat },
        { 5,   SYS_fstat },
        { 6,   SYS_lstat },
        { 7,   SYS_poll },
        { 8,   SYS_lseek },
        { 9,   SYS_mmap },
        { 10,  SYS_mprotect },
        { 11,  SYS_munmap },
        { 12,  SYS_brk },
        { 14,  SYS_sigprocmask },
        { 15,  SYS_sigreturn },
        { 16,  SYS_ioctl },
        { 21,  SYS_access },
        { 23,  SYS_select },
        { 24,  SYS_sched_yield },
        { 32,  SYS_dup },
        { 33,  SYS_dup2 },
        { 35,  SYS_nanosleep },
        { 39,  SYS_getpid },
        { 41,  SYS_socket },
        { 42,  SYS_connect },
        { 43,  SYS_accept },
        { 44,  SYS_sendto },
        { 45,  SYS_recvfrom },
        { 46,  SYS_sendmsg },
        { 47,  SYS_recvmsg },
        { 48,  SYS_shutdown },
        { 49,  SYS_bind },
        { 50,  SYS_listen },
        { 51,  SYS_getsockname },
        { 53,  SYS_socketpair },
        { 54,  SYS_setsockopt },
        { 55,  SYS_getsockopt },
        { 57,  SYS_fork },
        { 59,  SYS_exec },
        { 60,  SYS_exit },
        { 62,  SYS_kill },
        { 72,  SYS_fcntl },
        { 77,  SYS_ftruncate },
        { 79,  SYS_getcwd },
        { 80,  SYS_chdir },
        { 82,  SYS_rename },
        { 83,  SYS_mkdir },
        { 84,  SYS_rmdir },
        { 87,  SYS_unlink },
        { 88,  SYS_symlink },
        { 89,  SYS_readlink },
        { 97,  SYS_getrlimit },
        { 100, SYS_times },
        { 110, SYS_getppid },
        { 158, SYS_arch_prctl },
        { 160, SYS_setrlimit },
        { 186, SYS_gettid },
        { 201, SYS_time },
        { 217, SYS_getdents64 },
        { 227, SYS_clock_settime },
        { 228, SYS_clock_gettime },
        { 231, SYS_exit },
        { 234, SYS_tgkill },
        { 262, SYS_fstatat },
        { 318, SYS_getrandom },
        { 319, SYS_memfd_create },
    };

    mock_dispatch_return = 12345;
    for (unsigned i = 0; i < sizeof(test_mappings) / sizeof(test_mappings[0]); i++) {
        uint64_t l_nr = test_mappings[i].linux_nr;
        compat_syscall_nr_t exp_nr = test_mappings[i].expected_os_nr;

        if (!compat_linux_has_syscall(l_nr)) {
            printf("FAIL: compat_linux_has_syscall(%lu) returned false\n", l_nr);
            return 1;
        }
        if (compat_linux_lookup_nr(l_nr) != exp_nr) {
            printf("FAIL: compat_linux_lookup_nr(%lu) = %d, expected %d\n",
                    l_nr, compat_linux_lookup_nr(l_nr), exp_nr);
            return 1;
        }

        ctx = (syscall_ctx_t){
            .nr = l_nr,
            .args = { 1, 2, 3, 4, 5, 6 },
        };
        last_dispatched_ctx = NULL;
        int64_t ret = compat_linux_dispatch(&ctx);
        if (ret != 12345 || last_dispatched_ctx != &ctx || ctx.nr != (uint64_t)exp_nr) {
            printf("FAIL: compat_linux_dispatch(%lu) did not remap to %d correctly (got ret=%ld, ctx.nr=%lu)\n",
                    l_nr, exp_nr, (long)ret, (unsigned long)ctx.nr);
            return 1;
        }
    }

    /* Validate COMPAT_ADAPTER lookup sentinels */
    const uint64_t adapter_nrs[] = { 22, 56, 63, 102, 104, 107, 108, 202, 218 };
    for (unsigned i = 0; i < sizeof(adapter_nrs) / sizeof(adapter_nrs[0]); i++) {
        uint64_t a_nr = adapter_nrs[i];
        if (!compat_linux_has_syscall(a_nr) ||
            compat_linux_lookup_nr(a_nr) != COMPAT_ADAPTER) {
            printf("FAIL: adapter linux nr %lu must report COMPAT_ADAPTER and has_syscall=true\n", a_nr);
            return 1;
        }
    }

    /* 5. arch_prctl: Linux 158 remaps to native 79 with the option and
     * value untouched. */
    if (!compat_linux_has_syscall(158) ||
        compat_linux_lookup_nr(158) != SYS_arch_prctl) {
        printf("FAIL: linux nr 158 must map to native 79\n");
        return 1;
    }
    ctx = (syscall_ctx_t){
        .nr = 158,
        .args = { 0x1002, 0x0000000020401000ULL, 0xdeadbeef, 4, 5, 6 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx || ctx.nr != SYS_arch_prctl ||
        ctx.args[0] != 0x1002 ||
        ctx.args[1] != 0x0000000020401000ULL ||
        ctx.args[2] != 0xdeadbeef) {
        printf("FAIL: linux nr 158 did not reach native 79 intact\n");
        return 1;
    }

    /* 6. Test domain adapter: rt_sigaction (nr 13) */
    ctx = (syscall_ctx_t){
        .nr = 13,
        .args = { 2, 0x1000, 0x2000, 4 }, // arg[3] = 4 (invalid)
    };
    if (compat_linux_dispatch(&ctx) != -EINVAL) {
        printf("FAIL: rt_sigaction with sigsetsize != 8 must fail with -EINVAL\n");
        return 1;
    }

    ctx = (syscall_ctx_t){
        .nr = 13,
        .args = { 2, 0x1000, 0x2000, 8 }, // arg[3] = 8 (valid)
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 || ctx.nr != SYS_sigaction) {
        printf("FAIL: rt_sigaction with sigsetsize == 8 must remap to SYS_sigaction\n");
        return 1;
    }

    /* 7. Test domain adapter: pipe (nr 22) */
    ctx = (syscall_ctx_t){
        .nr = 22,
        .args = { 0x4000, 0xdeadbeef, 0, 0, 0, 0 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx ||
        ctx.nr != SYS_pipe2 ||
        ctx.args[0] != 0x4000 ||
        ctx.args[1] != 0) {
        printf("FAIL: pipe(22) must remap to SYS_pipe2(fds, 0)\n");
        return 1;
    }

    /* 8. Test domain adapter: clone (nr 56) */
    ctx = (syscall_ctx_t){
        .nr = 56,
        .args = { 17 /* SIGCHLD */, 0, 0, 0, 0, 0 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx ||
        ctx.nr != SYS_fork) {
        printf("FAIL: clone(SIGCHLD, 0) must remap to SYS_fork\n");
        return 1;
    }
    /* CLONE_VM (0x100) must be rejected with -ENOSYS */
    ctx = (syscall_ctx_t){
        .nr = 56,
        .args = { 0x100 | 17, 0, 0, 0, 0, 0 },
    };
    if (compat_linux_dispatch(&ctx) != -ENOSYS) {
        printf("FAIL: clone with CLONE_VM must return -ENOSYS\n");
        return 1;
    }
    /* Non-zero child_stack without thread flags must be rejected with -ENOSYS */
    ctx = (syscall_ctx_t){
        .nr = 56,
        .args = { 17, 0x700000, 0, 0, 0, 0 },
    };
    if (compat_linux_dispatch(&ctx) != -ENOSYS) {
        printf("FAIL: clone with non-zero child_stack must return -ENOSYS\n");
        return 1;
    }
    /* Full thread-creation clone must invoke sched_clone_thread with args */
    int fake_ptid = 0, fake_ctid = 0;
    const uint64_t thread_flags = 0x00000100ULL | /* CLONE_VM */
                                  0x00000400ULL | /* CLONE_FILES */
                                  0x00000800ULL | /* CLONE_SIGHAND */
                                  0x00010000ULL | /* CLONE_THREAD */
                                  0x00080000ULL | /* CLONE_SETTLS */
                                  0x00100000ULL | /* CLONE_PARENT_SETTID */
                                  0x00200000ULL | /* CLONE_CHILD_CLEARTID */
                                  0x01000000ULL;  /* CLONE_CHILD_SETTID */
    clone_stub_calls = 0;
    ctx = (syscall_ctx_t){
        .nr = 56,
        .args = {
            thread_flags,
            0x700000ULL,
            (uint64_t)(uintptr_t)&fake_ptid,
            (uint64_t)(uintptr_t)&fake_ctid,
            0x800010ULL,
            0
        },
    };
    if (compat_linux_dispatch(&ctx) != 999 ||
        clone_stub_calls != 1 ||
        clone_stub_args.stack_top != 0x700000ULL ||
        clone_stub_args.tls_base != 0x800010ULL ||
        clone_stub_args.clear_child_tid != (uint64_t)(uintptr_t)&fake_ctid ||
        clone_stub_ptid != &fake_ptid ||
        clone_stub_ctid != &fake_ctid ||
        !clone_stub_set_tls) {
        printf("FAIL: thread clone did not forward arguments to sched_clone_thread\n");
        return 1;
    }
    /* Unaligned child_stack must return -EINVAL */
    ctx.args[1] = 0x700008ULL;
    if (compat_linux_dispatch(&ctx) != -EINVAL) {
        printf("FAIL: thread clone with unaligned stack must return -EINVAL\n");
        return 1;
    }
    /* CLONE_PARENT_SETTID with NULL pointer must return -EFAULT */
    ctx.args[1] = 0x700000ULL;
    ctx.args[2] = 0;
    if (compat_linux_dispatch(&ctx) != -EFAULT) {
        printf("FAIL: thread clone with NULL parent_tid must return -EFAULT\n");
        return 1;
    }
    /* CLONE_VFORK (0x4000) must be rejected with -ENOSYS */
    ctx.args[0] = thread_flags | 0x4000ULL;
    ctx.args[2] = (uint64_t)(uintptr_t)&fake_ptid;
    if (compat_linux_dispatch(&ctx) != -ENOSYS) {
        printf("FAIL: thread clone with CLONE_VFORK must return -ENOSYS\n");
        return 1;
    }

    /* 9. Test domain adapter: wait4 (nr 61) */
    ctx = (syscall_ctx_t){
        .nr = 61,
        .args = { 100, 0x2000, 1, 0x3000 }, // pid=100, status, WNOHANG, rusage
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 || ctx.nr != SYS_wait4) {
        printf("FAIL: wait4 must remap to SYS_wait4\n");
        return 1;
    }

    /* 10. Test domain adapter: uname (nr 63) */
    ctx = (syscall_ctx_t){ .nr = 63, .args = { 0 } };
    if (compat_linux_dispatch(&ctx) != -EFAULT) {
        printf("FAIL: uname(NULL) must return -EFAULT\n");
        return 1;
    }
    struct test_linux_utsname uts;
    memset(&uts, 0xAA, sizeof(uts));
    ctx = (syscall_ctx_t){ .nr = 63, .args = { (uint64_t)(uintptr_t)&uts } };
    if (compat_linux_dispatch(&ctx) != 0 ||
        strcmp(uts.sysname, "Linux") != 0 ||
        strcmp(uts.nodename, "os01") != 0 ||
        strcmp(uts.release, "5.15.0") != 0 ||
        strcmp(uts.version, "#1 SMP OS01") != 0 ||
        strcmp(uts.machine, "x86_64") != 0 ||
        strcmp(uts.domainname, "(none)") != 0) {
        printf("FAIL: uname(63) did not populate 390-byte Linux utsname correctly\n");
        return 1;
    }

    /* 11. Test domain adapters: getuid/getgid/geteuid/getegid & set_tid_address */
    const uint64_t id_nrs[] = { 102, 104, 107, 108 };
    for (unsigned i = 0; i < sizeof(id_nrs) / sizeof(id_nrs[0]); i++) {
        ctx = (syscall_ctx_t){ .nr = id_nrs[i] };
        if (compat_linux_dispatch(&ctx) != 0) {
            printf("FAIL: linux id syscall %lu must return 0\n", id_nrs[i]);
            return 1;
        }
    }

    compat_fake_task.pid = 42;
    ctx = (syscall_ctx_t){ .nr = 218, .args = { 0x5000 } };
    if (compat_linux_dispatch(&ctx) != 42) {
        printf("FAIL: set_tid_address(218) must return current->pid (42)\n");
        return 1;
    }

    /* 12. Test domain adapter: futex (nr 202) */
    /* FUTEX_WAIT_PRIVATE (0x80) with NULL timeout -> FUTEX_WAIT */
    ctx = (syscall_ctx_t){
        .nr = 202,
        .args = { 0x6000, 0x80, 7, 0, 0, 0 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx ||
        ctx.nr != SYS_futex ||
        ctx.args[1] != FUTEX_WAIT ||
        ctx.args[2] != 7) {
        printf("FAIL: futex FUTEX_WAIT_PRIVATE(NULL) must remap to FUTEX_WAIT\n");
        return 1;
    }

    /* FUTEX_WAIT_PRIVATE with valid timespec -> FUTEX_WAIT_TIMEOUT with ns */
    struct test_linux_timespec ts = { .tv_sec = 2, .tv_nsec = 500000000LL };
    ctx = (syscall_ctx_t){
        .nr = 202,
        .args = { 0x6000, 0x80, 9, (uint64_t)(uintptr_t)&ts, 0, 0 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx ||
        ctx.nr != SYS_futex ||
        ctx.args[1] != FUTEX_WAIT_TIMEOUT ||
        ctx.args[3] != 2500000000ULL) {
        printf("FAIL: futex FUTEX_WAIT_PRIVATE(ts) must remap to FUTEX_WAIT_TIMEOUT\n");
        return 1;
    }

    /* Negative tv_sec -> -EINVAL */
    struct test_linux_timespec bad_ts1 = { .tv_sec = -1, .tv_nsec = 0 };
    ctx = (syscall_ctx_t){
        .nr = 202,
        .args = { 0x6000, 0x80, 0, (uint64_t)(uintptr_t)&bad_ts1, 0, 0 },
    };
    if (compat_linux_dispatch(&ctx) != -EINVAL) {
        printf("FAIL: futex with negative tv_sec must return -EINVAL\n");
        return 1;
    }

    /* Negative tv_nsec -> -EINVAL */
    struct test_linux_timespec bad_ts2 = { .tv_sec = 0, .tv_nsec = -5 };
    ctx = (syscall_ctx_t){
        .nr = 202,
        .args = { 0x6000, 0x80, 0, (uint64_t)(uintptr_t)&bad_ts2, 0, 0 },
    };
    if (compat_linux_dispatch(&ctx) != -EINVAL) {
        printf("FAIL: futex with negative tv_nsec must return -EINVAL\n");
        return 1;
    }

    /* FUTEX_WAKE_PRIVATE (0x81) -> FUTEX_WAKE */
    ctx = (syscall_ctx_t){
        .nr = 202,
        .args = { 0x6000, 0x81, 1, 0, 0, 0 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx ||
        ctx.nr != SYS_futex ||
        ctx.args[1] != FUTEX_WAKE) {
        printf("FAIL: futex FUTEX_WAKE_PRIVATE must remap to FUTEX_WAKE\n");
        return 1;
    }

    /* FUTEX_FD (2) and FUTEX_CLOCK_REALTIME (0x100) must return -ENOSYS */
    ctx = (syscall_ctx_t){ .nr = 202, .args = { 0x6000, 2, 0, 0, 0, 0 } };
    if (compat_linux_dispatch(&ctx) != -ENOSYS) {
        printf("FAIL: futex FUTEX_FD (2) must return -ENOSYS\n");
        return 1;
    }
    ctx = (syscall_ctx_t){ .nr = 202, .args = { 0x6000, 0x100, 0, 0, 0, 0 } };
    if (compat_linux_dispatch(&ctx) != -ENOSYS) {
        printf("FAIL: futex FUTEX_CLOCK_REALTIME (0x100) must return -ENOSYS\n");
        return 1;
    }

    /* 13. Test domain adapter: prlimit64 (nr 302) */
    task_nofile_init(&compat_fake_task);
    compat_fake_task.pid = 42;
    if (!compat_linux_has_syscall(302)) {
        printf("FAIL: compat_linux_has_syscall(302) returned false\n");
        return 1;
    }
    ctx = (syscall_ctx_t){
        .nr = 302,
        .args = { 999, OS01_RLIMIT_NOFILE, 0, 0 }, // pid=999 (other) -> ESRCH
    };
    if (compat_linux_dispatch(&ctx) != -ESRCH) {
        printf("FAIL: prlimit64 with other pid must fail with -ESRCH\n");
        return 1;
    }
    ctx = (syscall_ctx_t){
        .nr = 302,
        .args = { 0, 999, 0, 0 }, // invalid resource -> EINVAL
    };
    if (compat_linux_dispatch(&ctx) != -EINVAL) {
        printf("FAIL: prlimit64 with bad resource must fail with -EINVAL\n");
        return 1;
    }
    ctx = (syscall_ctx_t){
        .nr = 302,
        .args = { 0, OS01_RLIMIT_NOFILE, 0, 0 }, // self query -> 0
    };
    if (compat_linux_dispatch(&ctx) != 0) {
        printf("FAIL: prlimit64 query must succeed with 0\n");
        return 1;
    }

    /* 14. Shared pledge enforcement on Linux compat path */
    compat_fake_task.pledge_deny_mask = 0;
    compat_fake_task.tg = NULL;
    if (task_pledge_narrow(&compat_fake_task, OS01_PLEDGE_STDIO, 0) != 0) {
        printf("FAIL: task_pledge_narrow(STDIO) failed\n");
        return 1;
    }
    mock_dispatch_return = 77;
    /* Linux open (nr 2) and openat (nr 257) must be blocked with -EPERM */
    ctx = (syscall_ctx_t){ .nr = 2, .args = { 0, 0, 0 } };
    if (compat_linux_dispatch(&ctx) != -EPERM) {
        printf("FAIL: Linux open (nr 2) must return -EPERM after dropping PATH_OPEN\n");
        return 1;
    }
    ctx = (syscall_ctx_t){ .nr = 257, .args = { (uint64_t)-100, 0, 0, 0 } };
    if (compat_linux_dispatch(&ctx) != -EPERM) {
        printf("FAIL: Linux openat (nr 257) must return -EPERM after dropping PATH_OPEN\n");
        return 1;
    }
    /* Linux read (nr 0) and write (nr 1) must still succeed */
    ctx = (syscall_ctx_t){ .nr = 0, .args = { 3, 0, 16 } };
    if (compat_linux_dispatch(&ctx) != 77) {
        printf("FAIL: Linux read (nr 0) must still pass under OS01_PLEDGE_STDIO\n");
        return 1;
    }
    ctx = (syscall_ctx_t){ .nr = 1, .args = { 1, 0, 16 } };
    if (compat_linux_dispatch(&ctx) != 77) {
        printf("FAIL: Linux write (nr 1) must still pass under OS01_PLEDGE_STDIO\n");
        return 1;
    }
    compat_fake_task.pledge_deny_mask = 0;

    /* 15. Test rt_sigaction (nr 13) and rt_sigqueueinfo (nr 129) */
    ctx = (syscall_ctx_t){
        .nr = 13,
        .args = { SIGUSR1, 0x1000, 0x2000, 8, 0, 0 },
    };
    last_dispatched_ctx = NULL;
    if (compat_linux_dispatch(&ctx) != 12345 ||
        last_dispatched_ctx != &ctx ||
        ctx.nr != SYS_sigaction ||
        ctx.args[0] != SIGUSR1) {
        printf("FAIL: rt_sigaction (nr 13) must dispatch to SYS_sigaction\n");
        return 1;
    }

    siginfo_t sq_info;
    memset(&sq_info, 0, sizeof(sq_info));
    sq_info.si_signo = SIGRTMIN_KERNEL + 2;
    sq_info.si_code = SI_QUEUE;
    sq_info.si_pid = 777;
    sq_info.si_uid = 0;
    sq_info.si_value.sival_int = 0x1234;
    ctx = (syscall_ctx_t){
        .nr = 129,
        .args = { 42, SIGRTMIN_KERNEL + 2, (uint64_t)(uintptr_t)&sq_info, 0, 0, 0 },
    };
    mock_sigqueue_ret = 0;
    last_sigqueue_pid = -1;
    last_sigqueue_sig = -1;
    if (compat_linux_dispatch(&ctx) != 0 ||
        last_sigqueue_pid != 42 ||
        last_sigqueue_sig != SIGRTMIN_KERNEL + 2 ||
        last_sigqueue_info.si_code != SI_QUEUE ||
        last_sigqueue_info.sender_pid != 777 ||
        last_sigqueue_info.sigval_raw != 0x1234ULL) {
        printf("FAIL: rt_sigqueueinfo (nr 129) must forward siginfo to task_send_signal_info\n");
        return 1;
    }

    puts("test_compat_linux: PASS");
    return 0;
}

static void case_compat_linux_dispatch(void)
{
    assert_eq(0, run_compat_linux_dispatch());
}

HOST_CASE(compat_linux, compat_linux_dispatch, NULL, case_compat_linux_dispatch, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
