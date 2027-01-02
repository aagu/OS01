/* @os01-test
 * id: test_pledge
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: pledge
 * framework: none
 * scenarios: [sched.syscall.pledge]
 */
#include <errno.h>
#include "../include/test_framework.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <sched/pledge.h>
#include <sched/task.h>
#include <sched/thread.h>
#include <syscall/dispatch.h>
#include <uapi/pledge.h>
#include <uapi/syscall.h>

static task_t g_task_a;
static task_t g_task_b;
static thread_group_t g_tg;

task_t *host_test_current = NULL;

/* Family dispatch stubs to observe whether syscall_dispatch() reached the handler. */
static int g_fs_calls = 0;
static int g_proc_calls = 0;

int64_t sys_fs_dispatch(syscall_ctx_t *ctx)       { (void)ctx; g_fs_calls++; return 42; }
int64_t sys_mm_dispatch(syscall_ctx_t *ctx)       { (void)ctx; return 0; }
int64_t sys_time_dispatch(syscall_ctx_t *ctx)     { (void)ctx; return 0; }
int64_t sys_misc_dispatch(syscall_ctx_t *ctx)     { (void)ctx; return 0; }
int64_t sys_net_dispatch(syscall_ctx_t *ctx)      { (void)ctx; return 0; }
int64_t sys_socket_dispatch(syscall_ctx_t *ctx)   { (void)ctx; return 0; }
int64_t sys_proc_dispatch(syscall_ctx_t *ctx)     { (void)ctx; g_proc_calls++; return 0; }
int64_t sys_resource_dispatch(syscall_ctx_t *ctx) { (void)ctx; return 0; }

int64_t sys_native_exit(syscall_ctx_t *ctx)          { (void)ctx; return 0; }
int64_t sys_native_fork(syscall_ctx_t *ctx)          { (void)ctx; return 0; }
int64_t sys_native_waitpid(syscall_ctx_t *ctx)       { (void)ctx; return 0; }
int64_t sys_native_wait4(syscall_ctx_t *ctx)         { (void)ctx; return 0; }
int64_t sys_native_exec(syscall_ctx_t *ctx)          { (void)ctx; return 0; }
int64_t sys_native_kill(syscall_ctx_t *ctx)          { (void)ctx; return 0; }
int64_t sys_native_signal(syscall_ctx_t *ctx)        { (void)ctx; return 0; }
int64_t sys_native_sigaction(syscall_ctx_t *ctx)     { (void)ctx; return 0; }
int64_t sys_native_sigqueue(syscall_ctx_t *ctx)      { (void)ctx; return 0; }
int64_t sys_native_sigprocmask(syscall_ctx_t *ctx)   { (void)ctx; return 0; }
int64_t sys_native_sigreturn(syscall_ctx_t *ctx)     { (void)ctx; return 0; }
int64_t sys_native_getpid(syscall_ctx_t *ctx)        { (void)ctx; return 0; }
int64_t sys_native_getppid(syscall_ctx_t *ctx)       { (void)ctx; return 0; }
int64_t sys_native_clock_gettime(syscall_ctx_t *ctx) { (void)ctx; return 0; }
int64_t sys_native_clock_settime(syscall_ctx_t *ctx) { (void)ctx; return 0; }
int64_t sys_native_thread_create(syscall_ctx_t *ctx) { (void)ctx; return 0; }
int64_t sys_native_gettid(syscall_ctx_t *ctx)        { (void)ctx; return 0; }
int64_t sys_native_thread_exit(syscall_ctx_t *ctx)   { (void)ctx; return 0; }
int64_t sys_native_sched_yield(syscall_ctx_t *ctx)   { (void)ctx; return 0; }
int64_t sys_native_tgkill(syscall_ctx_t *ctx)        { (void)ctx; return 0; }

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg));  \
            return 1;                                                          \
        }                                                                      \
    } while (0)

static void reset_tasks(void)
{
    memset(&g_task_a, 0, sizeof(g_task_a));
    memset(&g_task_b, 0, sizeof(g_task_b));
    memset(&g_tg, 0, sizeof(g_tg));
    g_task_a.pid = 100;
    g_task_a.flags = PF_PROCESS;
    g_task_b.pid = 101;
    g_task_b.flags = PF_PROCESS;
    host_test_current = &g_task_a;
    g_fs_calls = 0;
    g_proc_calls = 0;
}

static int test_validation_and_monotonic(void)
{
    reset_tasks();

    /* Initial state: unrestricted */
    CHECK(task_pledge_get_deny_mask(&g_task_a) == 0,
          "initial deny mask must be 0");
    CHECK(syscall_pledge_allowed(SYS_open), "open initially allowed");
    CHECK(syscall_pledge_allowed(SYS_openat), "openat initially allowed");
    CHECK(syscall_pledge_allowed(SYS_read), "read initially allowed");

    /* NULL task / invalid flags / unknown promise bits -> -EINVAL */
    CHECK(task_pledge_narrow(NULL, OS01_PLEDGE_STDIO, 0) == -ESRCH,
          "NULL task must return -ESRCH");
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_STDIO, 1) == -EINVAL,
          "non-zero flags must return -EINVAL");
    CHECK(task_pledge_narrow(&g_task_a, 1ULL << 2, 0) == -EINVAL,
          "unknown promise bit must return -EINVAL");
    CHECK(task_pledge_narrow(&g_task_a, UINT64_MAX, 0) == -EINVAL,
          "all-ones unknown mask must return -EINVAL");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == 0,
          "failed calls must not mutate deny mask");

    /* Allowing ALL is a no-op */
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_ALL, 0) == 0,
          "OS01_PLEDGE_ALL must succeed");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == 0,
          "OS01_PLEDGE_ALL leaves deny mask at 0");

    /* Drop PATH_OPEN */
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_STDIO, 0) == 0,
          "dropping PATH_OPEN must succeed");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == OS01_PLEDGE_PATH_OPEN,
          "deny mask must record dropped PATH_OPEN");

    /* Re-enabling PATH_OPEN must fail with -EPERM and leave mask unchanged */
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_ALL, 0) == -EPERM,
          "re-enabling ALL must fail with -EPERM");
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_PATH_OPEN, 0) == -EPERM,
          "re-enabling PATH_OPEN must fail with -EPERM");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == OS01_PLEDGE_PATH_OPEN,
          "failed re-enable must not change deny mask");

    /* Idempotent repeat of STDIO succeeds */
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_STDIO, 0) == 0,
          "idempotent STDIO must succeed");

    /* Further narrow to 0 succeeds; re-enabling STDIO fails with -EPERM */
    CHECK(task_pledge_narrow(&g_task_a, 0, 0) == 0,
          "narrowing to 0 must succeed");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == OS01_PLEDGE_ALL,
          "deny mask must be OS01_PLEDGE_ALL after narrowing to 0");
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_STDIO, 0) == -EPERM,
          "re-enabling STDIO after dropping it must fail with -EPERM");

    return 0;
}

static int test_dispatch_gating(void)
{
    reset_tasks();

    syscall_ctx_t ctx = { .nr = SYS_open };
    CHECK(syscall_dispatch(&ctx) == 42 && g_fs_calls == 1,
          "SYS_open reaches handler before pledge");

    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_STDIO, 0) == 0,
          "narrow to STDIO");

    /* SYS_open and SYS_openat blocked before reaching sys_fs_dispatch */
    g_fs_calls = 0;
    ctx = (syscall_ctx_t){ .nr = SYS_open };
    CHECK(syscall_dispatch(&ctx) == -EPERM && g_fs_calls == 0,
          "SYS_open blocked with -EPERM without invoking handler");

    ctx = (syscall_ctx_t){ .nr = SYS_openat };
    CHECK(syscall_dispatch(&ctx) == -EPERM && g_fs_calls == 0,
          "SYS_openat blocked with -EPERM without invoking handler");

    /* Existing-FD syscalls and process/pledge syscalls remain allowed */
    const uint64_t allowed_fs[] = {
        SYS_read, SYS_write, SYS_close, SYS_fstat, SYS_lseek,
    };
    for (unsigned i = 0; i < sizeof(allowed_fs) / sizeof(allowed_fs[0]); i++) {
        g_fs_calls = 0;
        ctx = (syscall_ctx_t){ .nr = allowed_fs[i] };
        CHECK(syscall_dispatch(&ctx) == 42 && g_fs_calls == 1,
              "allowed fs syscall must still dispatch");
    }

    g_proc_calls = 0;
    ctx = (syscall_ctx_t){ .nr = SYS_pledge };
    CHECK(syscall_dispatch(&ctx) == 0 && g_proc_calls == 1,
          "SYS_pledge itself remains dispatchable");

    /* Kernel threads and NULL current are never blocked by pledge */
    g_task_a.flags |= PF_KTHREAD;
    CHECK(syscall_pledge_allowed(SYS_open), "PF_KTHREAD bypasses pledge");
    host_test_current = NULL;
    CHECK(syscall_pledge_allowed(SYS_open), "NULL current bypasses pledge");

    return 0;
}

static int test_fork_and_thread_group_sharing(void)
{
    reset_tasks();

    /* Fork inheritance (single-threaded parent -> child) */
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_STDIO, 0) == 0,
          "parent drops PATH_OPEN");
    task_pledge_inherit(&g_task_b, &g_task_a);
    CHECK(task_pledge_get_deny_mask(&g_task_b) == OS01_PLEDGE_PATH_OPEN,
          "child inherits parent deny mask");

    /* Child narrowing does not mutate single-threaded parent */
    CHECK(task_pledge_narrow(&g_task_b, 0, 0) == 0,
          "child narrows further to 0");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == OS01_PLEDGE_PATH_OPEN,
          "parent mask isolated from child");

    /* Thread group sharing: worker narrows, leader immediately sees it */
    reset_tasks();
    g_task_a.tg = &g_tg;
    g_task_b.tg = &g_tg;

    CHECK(task_pledge_narrow(&g_task_b, OS01_PLEDGE_STDIO, 0) == 0,
          "worker thread narrows shared thread_group");
    CHECK(task_pledge_get_deny_mask(&g_task_a) == OS01_PLEDGE_PATH_OPEN,
          "leader observes worker narrowing immediately");

    host_test_current = &g_task_a;
    CHECK(!syscall_pledge_allowed(SYS_open),
          "leader open blocked after worker narrowed");
    CHECK(!syscall_pledge_allowed(SYS_openat),
          "leader openat blocked after worker narrowed");
    CHECK(!syscall_pledge_allowed(SYS_clock_settime),
          "pledged task blocked from clock_settime");
    CHECK(syscall_pledge_mask_allows(0, SYS_clock_settime),
          "unpledged task allowed clock_settime");
    CHECK(task_pledge_narrow(&g_task_a, OS01_PLEDGE_ALL, 0) == -EPERM,
          "leader cannot widen group mask back to ALL");

    /* Fork from a threaded task inherits tg->pledge_deny_mask */
    task_t child;
    memset(&child, 0, sizeof(child));
    child.pid = 102;
    child.flags = PF_PROCESS;
    task_pledge_inherit(&child, &g_task_a);
    CHECK(child.pledge_deny_mask == OS01_PLEDGE_PATH_OPEN,
          "forked child inherits thread_group deny mask");

    return 0;
}

static void case_validation_and_monotonic(void) { assert_eq(0, test_validation_and_monotonic()); }
static void case_dispatch_gating(void) { assert_eq(0, test_dispatch_gating()); }
static void case_fork_and_thread_group_sharing(void) { assert_eq(0, test_fork_and_thread_group_sharing()); }

HOST_CASE(pledge, validation_and_monotonic, NULL, case_validation_and_monotonic, NULL);
HOST_CASE(pledge, dispatch_gating, NULL, case_dispatch_gating, NULL);
HOST_CASE(pledge, fork_and_thread_group_sharing, NULL, case_fork_and_thread_group_sharing, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

int64_t task_send_signal_info(int64_t pid, int sig, const void *info) { (void)pid; (void)sig; (void)info; return -38; }
