/* @os01-test
 * id: test_waitpid
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: waitpid
 * framework: none
 * scenarios: [sched.wait.waitpid]
 */
#include "test_framework.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sched/task.h>
#include <sched/internal.h>
#include <percpu/percpu.h>
#include <memory/uaccess.h>
#include <syscall/dispatch.h>
#include <arch/syscall.h>
#include <arch/clocksource.h>
#include <uapi/syscall.h>
#include <uapi/resource.h>

/* ── Controlled host-test runtime for real wait.c + sys_native.c ── */

union task_union init_task_union;
static percpu_t mock_percpu_data[4];
percpu_t *percpu_data = mock_percpu_data;
spinlock_T task_list_lock;
static task_t g_parent;
task_t *host_test_current = &g_parent;

list_t *task_list_next(list_t *pos)
{
    return pos ? pos->next : NULL;
}

static int g_prepare_rc = 0;
static int g_prepare_calls = 0;
static int g_prepare_fail_call = 0; /* 1-based call index that fails; 0 = never */
static uint64_t g_prepare_last_addr = 0;
static uint64_t g_prepare_last_len = 0;

static enum {
    UACCESS_OK = 0,
    UACCESS_FAIL_PREPARE = 1,
} g_uaccess_mode = UACCESS_OK;

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable)
{
    (void)len;
    (void)writable;
    if (addr == 0 || g_uaccess_mode == UACCESS_FAIL_PREPARE)
        return false;
    return true;
}

int syscall_prepare_user_write(uint64_t addr, uint64_t len)
{
    g_prepare_calls++;
    g_prepare_last_addr = addr;
    g_prepare_last_len = len;
    if (g_uaccess_mode == UACCESS_FAIL_PREPARE)
        return -EFAULT;
    if (g_prepare_fail_call && g_prepare_calls == g_prepare_fail_call)
        return -EFAULT;
    return g_prepare_rc;
}

static int g_copy_to_user_calls = 0;
static ssize_t g_copy_to_user_rc = 0; /* 0 = normal copy */

ssize_t copy_to_user_ft_res(void *dst, const void *src, size_t n,
                            void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    g_copy_to_user_calls++;
    if (g_copy_to_user_rc < 0)
        return g_copy_to_user_rc;
    if (dst && src)
        memcpy(dst, src, n);
    return (ssize_t)n;
}

ssize_t copy_from_user_ft_res(void *dst, const void *src, size_t n,
                              void (*on_fault)(void *), void *arg)
{
    (void)on_fault;
    (void)arg;
    if (dst && src)
        memcpy(dst, src, n);
    return (ssize_t)n;
}

static int g_free_calls = 0;
static task_t *g_freed_tasks[8];

void sched_free_reaped_task(task_t *child)
{
    if (g_free_calls < 8)
        g_freed_tasks[g_free_calls] = child;
    g_free_calls++;
}

static int g_blocker_calls = 0;
static int g_blocker_last_type = -1;
static bool g_blocker_last_sig = false;
static void (*g_blocker_hook)(int call_idx, blocker_check_t check) = NULL;
static int g_blocker_rcs[8];

int blocker_wait(blocker_check_t check, int type, bool signal_can_wake)
{
    int idx = g_blocker_calls++;
    g_blocker_last_type = type;
    g_blocker_last_sig = signal_can_wake;
    if (g_blocker_hook)
        g_blocker_hook(idx, check);
    return g_blocker_rcs[idx];
}

/* Linker stubs for unused sys_native.c / log references. */
__attribute__((noreturn)) void arch_syscall_exit(uint64_t status)
{
    (void)status;
    abort();
}
int64_t sched_fork(void *arch_frame) { (void)arch_frame; return -ENOSYS; }
uint64_t arch_clocksource_read_ns(void) { return 0; }
uint64_t timekeeping_real_ns(void) { return 0; }
int timekeeping_set_real_ns(uint64_t wall_ns) { (void)wall_ns; return 0; }

static int g_wake_calls = 0;
void task_wake(task_t *t)
{
    if (t)
        t->state = TASK_RUNNING;
    g_wake_calls++;
}

static int g_send_sig_calls = 0;
static int g_send_sig_last_pid = 0;
static int g_send_sig_last_sig = 0;
static int g_send_sig_rc = 0;
void sched_signal_post_locked(task_t *target, int sig)
{
    if (!target || sig <= 0 || sig >= NSIG)
        return;
    __atomic_fetch_or(&target->signal, (1ULL << (sig - 1)), __ATOMIC_RELEASE);
    if (target->state == TASK_INTERRUPTIBLE)
        task_wake(target);
}
int task_send_signal(int pid, int sig)
{
    g_send_sig_calls++;
    g_send_sig_last_pid = pid;
    g_send_sig_last_sig = sig;
    return g_send_sig_rc;
}

static int g_pgrp_sig_calls = 0;
static pid_t g_pgrp_sig_last_pgrp = 0;
static int g_pgrp_sig_last_sig = 0;
static int g_pgrp_sig_rc = 0;
int signal_pgrp(pid_t pgrp, int sig)
{
    g_pgrp_sig_calls++;
    g_pgrp_sig_last_pgrp = pgrp;
    g_pgrp_sig_last_sig = sig;
    return g_pgrp_sig_rc;
}

static int g_sigreturn_calls = 0;
static void *g_sigreturn_last_frame = NULL;
static int64_t g_sigreturn_rc = 0;
int64_t arch_syscall_sigreturn(void *arch_frame)
{
    g_sigreturn_calls++;
    g_sigreturn_last_frame = arch_frame;
    return g_sigreturn_rc;
}
int g_log_level = 0;
void _log_err_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

void *kmalloc(size_t size) { return malloc(size); }
size_t kfree(void *address) { free(address); return 0; }

static bool g_strnlen_force_fault = false;
static uint64_t g_strnlen_fault_addr = 0;

int syscall_strnlen_user(uint64_t addr, size_t max)
{
    if (g_strnlen_force_fault || addr == 0 || addr == g_strnlen_fault_addr)
        return -EFAULT;
    if (max == 0)
        return 0;
    const char *s = (const char *)(uintptr_t)addr;
    size_t n = 0;
    while (n < max && s[n] != '\0')
        n++;
    return (int)n;
}

static int g_exec_calls = 0;
static int64_t g_exec_rc = 0;
static void *g_exec_frame = NULL;
static char g_exec_path[256];
static int g_exec_argc = 0;
static char g_exec_argv[8][64];
static int g_exec_envc = 0;
static char g_exec_envp[8][64];

void task_cmdline_apply_exec(task_t *tsk, const char *path,
                             const char *const *argv)
{
    (void)tsk; (void)path; (void)argv;
}

int64_t sched_exec(void *arch_frame, const char *path,
                   const char *const *argv, const char *const *envp)
{
    g_exec_calls++;
    g_exec_frame = arch_frame;
    if (path)
        snprintf(g_exec_path, sizeof(g_exec_path), "%s", path);
    else
        g_exec_path[0] = '\0';
    g_exec_argc = 0;
    if (argv) {
        while (argv[g_exec_argc] && g_exec_argc < 8) {
            snprintf(g_exec_argv[g_exec_argc], sizeof(g_exec_argv[0]), "%s",
                     argv[g_exec_argc]);
            g_exec_argc++;
        }
    }
    g_exec_envc = 0;
    if (envp) {
        while (envp[g_exec_envc] && g_exec_envc < 8) {
            snprintf(g_exec_envp[g_exec_envc], sizeof(g_exec_envp[0]), "%s",
                     envp[g_exec_envc]);
            g_exec_envc++;
        }
    }
    return g_exec_rc;
}

extern int64_t sys_native_waitpid(syscall_ctx_t *ctx);
extern int64_t sys_native_wait4(syscall_ctx_t *ctx);
extern int64_t sys_native_exec(syscall_ctx_t *ctx);
extern int64_t sys_native_kill(syscall_ctx_t *ctx);
extern int64_t sys_native_signal(syscall_ctx_t *ctx);
extern int64_t sys_native_sigprocmask(syscall_ctx_t *ctx);
extern int64_t sys_native_sigreturn(syscall_ctx_t *ctx);

static void reset_env(void)
{
    memset(&init_task_union, 0, sizeof(init_task_union));
    list_init(&init_task_union.task.list);
    init_task_union.task.flags = PF_KTHREAD;
    memset(mock_percpu_data, 0, sizeof(mock_percpu_data));
    percpu_data = mock_percpu_data;
    percpu_data[0].idle = &init_task_union.task;
    spin_init(&task_list_lock);
    host_test_current = &g_parent;

    memset(&g_parent, 0, sizeof(g_parent));
    g_parent.pid = 10;
    g_parent.pgrp = 10;
    g_parent.addr_limit = 0x0000800000000000ULL;
    g_parent.state = TASK_RUNNING;
    g_parent.flags = PF_PROCESS;
    list_add_to_before(&init_task_union.task.list, &g_parent.list);

    g_uaccess_mode = UACCESS_OK;
    g_wake_calls = 0;
    g_send_sig_calls = 0;
    g_send_sig_last_pid = 0;
    g_send_sig_last_sig = 0;
    g_send_sig_rc = 0;
    g_pgrp_sig_calls = 0;
    g_pgrp_sig_last_pgrp = 0;
    g_pgrp_sig_last_sig = 0;
    g_pgrp_sig_rc = 0;
    g_sigreturn_calls = 0;
    g_sigreturn_last_frame = NULL;
    g_sigreturn_rc = 0;

    g_prepare_rc = 0;
    g_prepare_calls = 0;
    g_prepare_fail_call = 0;
    g_prepare_last_addr = 0;
    g_prepare_last_len = 0;

    g_copy_to_user_calls = 0;
    g_copy_to_user_rc = 0;

    g_free_calls = 0;
    memset(g_freed_tasks, 0, sizeof(g_freed_tasks));

    g_blocker_calls = 0;
    g_blocker_last_type = -1;
    g_blocker_last_sig = false;
    g_blocker_hook = NULL;
    memset(g_blocker_rcs, 0, sizeof(g_blocker_rcs));

    g_strnlen_force_fault = false;
    g_strnlen_fault_addr = 0;
    g_exec_calls = 0;
    g_exec_rc = 0;
    g_exec_frame = NULL;
    memset(g_exec_path, 0, sizeof(g_exec_path));
    g_exec_argc = 0;
    memset(g_exec_argv, 0, sizeof(g_exec_argv));
    g_exec_envc = 0;
    memset(g_exec_envp, 0, sizeof(g_exec_envp));
}

static void init_child(task_t *c, int64_t pid, int64_t exit_code, int64_t state,
                       uint32_t on_cpu)
{
    memset(c, 0, sizeof(*c));
    c->pid = pid;
    c->parent = &g_parent;
    c->exit_code = exit_code;
    c->state = state;
    c->on_cpu = on_cpu;
    c->flags = PF_PROCESS;
    list_add_to_before(&init_task_union.task.list, &c->list);
}

static void test_waitpid_reap_specific_and_any(void)
{
    TEST_SUITE("waitpid reaps specific pid and sign-extended -1");
    reset_env();

    task_t c1, c2;
    init_child(&c1, 101, 0x2a << 8, TASK_ZOMBIE, 0);
    init_child(&c2, 102, 0x3b << 8, TASK_ZOMBIE, 0);

    int status = 0;
    syscall_ctx_t ctx = {
        .nr = SYS_waitpid,
        .args = { 102, (uint64_t)(uintptr_t)&status, 0 }
    };
    assert_eq(102, sys_native_waitpid(&ctx));
    assert_eq(1, g_prepare_calls);
    assert_eq((uint64_t)(uintptr_t)&status, g_prepare_last_addr);
    assert_eq(sizeof(int), g_prepare_last_len);
    assert_eq(1, g_copy_to_user_calls);
    assert_eq(0x3b << 8, status);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c2);
    assert_null(c2.list.next);
    assert_null(c2.list.prev);

    /* 32-bit -1 (0xffffffffULL) must sign-extend to -1 in sys_native_waitpid. */
    status = 0;
    ctx = (syscall_ctx_t){
        .nr = SYS_waitpid,
        .args = { 0xffffffffULL, (uint64_t)(uintptr_t)&status, 0 }
    };
    assert_eq(101, sys_native_waitpid(&ctx));
    assert_eq(0x2a << 8, status);
    assert_eq(2, g_free_calls);
    assert_true(g_freed_tasks[1] == &c1);
}

static void test_waitpid_null_status(void)
{
    TEST_SUITE("waitpid with NULL user_status skips prepare and copy");
    reset_env();

    task_t c1;
    init_child(&c1, 103, 0x11 << 8, TASK_ZOMBIE, 0);

    syscall_ctx_t ctx = {
        .nr = SYS_waitpid,
        .args = { 103, 0, 0 }
    };
    assert_eq(103, sys_native_waitpid(&ctx));
    assert_eq(0, g_prepare_calls);
    assert_eq(0, g_copy_to_user_calls);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c1);
}

static void test_waitpid_wnohang_and_on_cpu_guard(void)
{
    TEST_SUITE("waitpid WNOHANG returns 0 when running or zombie on_cpu==1");
    reset_env();

    task_t c_run, c_oncpu;
    init_child(&c_run, 104, 0, TASK_RUNNING, 0);
    init_child(&c_oncpu, 105, 0x77 << 8, TASK_ZOMBIE, 1);

    int status = -1;
    assert_eq(0, do_waitpid(104, &status, WNOHANG));
    assert_eq(0, do_waitpid(105, &status, WNOHANG));
    assert_eq(0, g_free_calls);
    assert_eq(-1, status);
    assert_not_null(c_run.list.next);
    assert_not_null(c_oncpu.list.next);

    /* Once on_cpu clears, WNOHANG reaps c_oncpu. */
    c_oncpu.on_cpu = 0;
    assert_eq(105, do_waitpid(105, &status, WNOHANG));
    assert_eq(0x77 << 8, status);
    assert_eq(1, g_free_calls);
}

static task_t *g_hook_child = NULL;
static bool g_unblock_on_call0 = false;
static bool g_unblock_on_call1 = false;

static void blocking_hook(int call_idx, blocker_check_t check)
{
    if (call_idx == 0) {
        g_unblock_on_call0 = check(&g_parent);
    } else if (call_idx == 1 && g_hook_child) {
        g_hook_child->state = TASK_ZOMBIE;
        g_hook_child->on_cpu = 0;
        g_hook_child->exit_code = 0x42 << 8;
        g_unblock_on_call1 = check(&g_parent);
    }
}

static void test_waitpid_blocking_wakeup_and_eintr_retry(void)
{
    TEST_SUITE("waitpid blocks via blocker_wait, re-scans on -EINTR, and reaps or returns -EINTR");
    reset_env();

    task_t c1;
    init_child(&c1, 106, 0, TASK_RUNNING, 1);
    g_hook_child = &c1;
    g_unblock_on_call0 = true;
    g_unblock_on_call1 = false;
    g_blocker_rcs[0] = -EINTR;
    g_blocker_rcs[1] = 0;
    g_blocker_hook = blocking_hook;

    int status = 0;
    assert_eq(-EINTR, do_waitpid(106, &status, 0));
    assert_eq(1, g_blocker_calls);
    assert_eq(BLOCKER_WAITPID, g_blocker_last_type);
    assert_true(g_blocker_last_sig);
    assert_false(g_unblock_on_call0);
    assert_eq(0, g_free_calls);
}

static void test_waitpid_echild_cases(void)
{
    TEST_SUITE("waitpid returns -ECHILD for missing/non-child/pgrp/reaped");
    reset_env();

    assert_eq(-ECHILD, do_waitpid(-1, NULL, 0));
    assert_eq(-ECHILD, do_waitpid(0, NULL, 0));
    assert_eq(-ECHILD, do_waitpid(-2, NULL, 0));

    task_t other_parent, foreign_child, own_child;
    memset(&other_parent, 0, sizeof(other_parent));
    other_parent.pid = 99;
    init_child(&foreign_child, 201, 0, TASK_ZOMBIE, 0);
    foreign_child.parent = &other_parent;

    assert_eq(-ECHILD, do_waitpid(201, NULL, 0));
    assert_eq(-ECHILD, do_waitpid(-1, NULL, 0));

    init_child(&own_child, 202, 0x05 << 8, TASK_ZOMBIE, 0);
    assert_eq(202, do_waitpid(202, NULL, 0));
    assert_eq(-ECHILD, do_waitpid(202, NULL, 0));
}

static void test_waitpid_bad_status_preserves_zombie_and_rejects_without_children(void)
{
    TEST_SUITE("sys_native_waitpid rejects bad status before reaping or -ECHILD");
    reset_env();

    /* No children + bad status -> -EFAULT / -ENOMEM takes precedence over -ECHILD. */
    g_prepare_rc = -EFAULT;
    syscall_ctx_t ctx = {
        .nr = SYS_waitpid,
        .args = { (uint64_t)-1, 0x1, 0 }
    };
    assert_eq(-EFAULT, sys_native_waitpid(&ctx));

    g_prepare_rc = -ENOMEM;
    assert_eq(-ENOMEM, sys_native_waitpid(&ctx));

    /* With a ZOMBIE child, bad status must NOT detach or free the child. */
    task_t c1;
    init_child(&c1, 107, 0x55 << 8, TASK_ZOMBIE, 0);
    g_prepare_rc = -EFAULT;
    ctx.args[0] = 107;
    assert_eq(-EFAULT, sys_native_waitpid(&ctx));
    assert_eq(0, g_free_calls);
    assert_not_null(c1.list.next);

    /* Retrying with a valid status pointer still reaps the preserved zombie. */
    int status = 0;
    g_prepare_rc = 0;
    ctx.args[1] = (uint64_t)(uintptr_t)&status;
    assert_eq(107, sys_native_waitpid(&ctx));
    assert_eq(0x55 << 8, status);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c1);
}

static void test_waitpid_late_copy_fault_still_frees_once(void)
{
    TEST_SUITE("waitpid late copy_to_user_ft -EFAULT frees child once and next wait is -ECHILD");
    reset_env();

    task_t c1;
    init_child(&c1, 108, 0x33 << 8, TASK_ZOMBIE, 0);

    int status = -1;
    g_prepare_rc = 0;
    g_copy_to_user_rc = -EFAULT;
    syscall_ctx_t ctx = {
        .nr = SYS_waitpid,
        .args = { 108, (uint64_t)(uintptr_t)&status, 0 }
    };
    assert_eq(-EFAULT, sys_native_waitpid(&ctx));
    assert_eq(1, g_copy_to_user_calls);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c1);
    assert_null(c1.list.next);
    assert_null(c1.list.prev);
    assert_eq(-1, status);

    /* Child is already detached & freed; retrying must return -ECHILD without double-free. */
    g_copy_to_user_rc = 0;
    assert_eq(-ECHILD, sys_native_waitpid(&ctx));
    assert_eq(1, g_free_calls);
}

static void test_waitpid_any_child_skips_on_cpu_zombie_for_ready_sibling(void)
{
    TEST_SUITE("waitpid(-1) skips ZOMBIE on_cpu==1 and reaps second ready ZOMBIE");
    reset_env();

    task_t c_oncpu, c_ready;
    init_child(&c_oncpu, 109, 0x21 << 8, TASK_ZOMBIE, 1);
    init_child(&c_ready, 110, 0x66 << 8, TASK_ZOMBIE, 0);

    int status = 0;
    assert_eq(110, do_waitpid(-1, &status, 0));
    assert_eq(0x66 << 8, status);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c_ready);
    assert_null(c_ready.list.next);
    assert_not_null(c_oncpu.list.next);

    /* Remaining on_cpu==1 zombie still yields 0 under WNOHANG, then reaps once off CPU. */
    assert_eq(0, do_waitpid(-1, &status, WNOHANG));
    c_oncpu.on_cpu = 0;
    assert_eq(109, do_waitpid(-1, &status, 0));
    assert_eq(0x21 << 8, status);
    assert_eq(2, g_free_calls);
    assert_true(g_freed_tasks[1] == &c_oncpu);
}

static void eintr_child_becomes_ready_hook(int call_idx, blocker_check_t check)
{
    if (call_idx == 0 && g_hook_child) {
        g_unblock_on_call0 = check(&g_parent);
        g_hook_child->state = TASK_ZOMBIE;
        g_hook_child->on_cpu = 0;
        g_hook_child->exit_code = 0x44 << 8;
    }
}

static void test_waitpid_eintr_rescan_reaps_newly_ready_child(void)
{
    TEST_SUITE("waitpid blocker -EINTR re-scans and reaps child that left CPU before rescan");
    reset_env();

    task_t c1;
    init_child(&c1, 111, 0, TASK_ZOMBIE, 1);
    g_hook_child = &c1;
    g_unblock_on_call0 = true;
    g_blocker_rcs[0] = -EINTR;
    g_blocker_hook = eintr_child_becomes_ready_hook;

    int status = 0;
    assert_eq(111, do_waitpid(111, &status, 0));
    assert_eq(0x44 << 8, status);
    assert_eq(1, g_blocker_calls);
    assert_false(g_unblock_on_call0);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c1);
}

static void test_wait4_fills_rusage_from_child_ticks(void)
{
    TEST_SUITE("wait4 fills ru_utime/ru_stime from child ticks at 100 Hz");
    reset_env();

    task_t c1;
    init_child(&c1, 120, 0x22 << 8, TASK_ZOMBIE, 0);
    c1.utime_ticks = 150; /* 1.5 s */
    c1.stime_ticks = 50;  /* 0.5 s */

    int status = 0;
    struct rusage ru;
    memset(&ru, 0xaa, sizeof(ru));
    syscall_ctx_t ctx = {
        .nr = SYS_wait4,
        .args = { 120, (uint64_t)(uintptr_t)&status, 0,
                  (uint64_t)(uintptr_t)&ru }
    };
    assert_eq(120, sys_native_wait4(&ctx));
    assert_eq(0x22 << 8, status);
    assert_eq(2, g_prepare_calls);
    assert_eq(2, g_copy_to_user_calls);
    assert_eq(1, g_free_calls);
    assert_eq(1, ru.ru_utime.tv_sec);
    assert_eq(500000, ru.ru_utime.tv_usec);
    assert_eq(0, ru.ru_stime.tv_sec);
    assert_eq(500000, ru.ru_stime.tv_usec);
    /* Fields the kernel does not account are zeroed, not leaked stack. */
    assert_eq(0, ru.ru_maxrss);
    assert_eq(0, ru.ru_nvcsw);
}

static void test_wait4_null_rusage_skips_copy(void)
{
    TEST_SUITE("wait4 with NULL rusage skips the second prepare/copy");
    reset_env();

    task_t c1;
    init_child(&c1, 121, 0, TASK_ZOMBIE, 0);

    int status = 0;
    syscall_ctx_t ctx = {
        .nr = SYS_wait4,
        .args = { 121, (uint64_t)(uintptr_t)&status, 0 }
    };
    assert_eq(121, sys_native_wait4(&ctx));
    assert_eq(1, g_prepare_calls);
    assert_eq(1, g_copy_to_user_calls);

    /* 3-arg SYS_waitpid must ignore uninitialized garbage in args[3]. */
    reset_env();
    task_t c2;
    init_child(&c2, 123, 0, TASK_ZOMBIE, 0);
    g_prepare_fail_call = 2; /* would fail if args[3] were checked */
    syscall_ctx_t ctx3 = {
        .nr = SYS_waitpid,
        .args = { 123, (uint64_t)(uintptr_t)&status, 0, 0xdeadbeefULL }
    };
    assert_eq(123, sys_native_waitpid(&ctx3));
    assert_eq(1, g_prepare_calls);
    assert_eq(1, g_copy_to_user_calls);
}

static void test_wait4_bad_rusage_pointer_preserves_zombie(void)
{
    TEST_SUITE("wait4 validates the rusage pointer before reaping");
    reset_env();

    task_t c1;
    init_child(&c1, 122, 0x44 << 8, TASK_ZOMBIE, 0);

    int status = 0;
    struct rusage ru;
    g_prepare_fail_call = 2; /* status ok, rusage prepare fails */
    syscall_ctx_t ctx = {
        .nr = SYS_wait4,
        .args = { 122, (uint64_t)(uintptr_t)&status, 0,
                  (uint64_t)(uintptr_t)&ru }
    };
    assert_eq(-EFAULT, sys_native_wait4(&ctx));
    assert_eq(2, g_prepare_calls);
    assert_eq(0, g_copy_to_user_calls);
    assert_eq(0, g_free_calls);
    assert_not_null(c1.list.next);

    /* Retrying with a valid rusage pointer still reaps the preserved zombie. */
    g_prepare_fail_call = 0;
    assert_eq(122, sys_native_wait4(&ctx));
    assert_eq(0x44 << 8, status);
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c1);
}

static void test_sys_native_exec(void)
{
    TEST_SUITE("sys_native_exec marshals path/argv/envp and sets suppress_writeback");
    reset_env();

    /* NULL / bad path returns -EFAULT without suppress_writeback. */
    syscall_ctx_t ctx = {
        .nr = SYS_exec,
        .args = { 0, 0, 0 },
        .arch_frame = &ctx,
        .suppress_writeback = false,
    };
    assert_eq(-EFAULT, sys_native_exec(&ctx));
    assert_false(ctx.suppress_writeback);
    assert_eq(0, g_exec_calls);

    g_strnlen_fault_addr = 0xdeadbeefULL;
    ctx.args[0] = 0xdeadbeefULL;
    assert_eq(-EFAULT, sys_native_exec(&ctx));
    assert_false(ctx.suppress_writeback);
    assert_eq(0, g_exec_calls);
    g_strnlen_fault_addr = 0;

    /* Path >= PATH_MAX (256) returns -ENAMETOOLONG. */
    char long_path[PATH_MAX + 8];
    memset(long_path, 'a', sizeof(long_path) - 1);
    long_path[sizeof(long_path) - 1] = '\0';
    ctx.args[0] = (uint64_t)(uintptr_t)long_path;
    assert_eq(-ENAMETOOLONG, sys_native_exec(&ctx));
    assert_false(ctx.suppress_writeback);
    assert_eq(0, g_exec_calls);

    /* Valid path + argv + envp -> deep copied and passed to sched_exec. */
    const char *argv[] = { "/bin/exec_child", "cow_arg", "tail", NULL };
    const char *envp[] = { "K=V", NULL };
    ctx = (syscall_ctx_t){
        .nr = SYS_exec,
        .args = {
            (uint64_t)(uintptr_t)"/bin/exec_child",
            (uint64_t)(uintptr_t)argv,
            (uint64_t)(uintptr_t)envp,
        },
        .arch_frame = &ctx,
        .suppress_writeback = false,
    };
    g_exec_rc = 0;
    assert_eq(0, sys_native_exec(&ctx));
    assert_true(ctx.suppress_writeback);
    assert_eq(1, g_exec_calls);
    assert_true(g_exec_frame == &ctx);
    assert_true(strcmp(g_exec_path, "/bin/exec_child") == 0);
    assert_eq(3, g_exec_argc);
    assert_true(strcmp(g_exec_argv[0], "/bin/exec_child") == 0);
    assert_true(strcmp(g_exec_argv[1], "cow_arg") == 0);
    assert_true(strcmp(g_exec_argv[2], "tail") == 0);
    assert_eq(1, g_exec_envc);
    assert_true(strcmp(g_exec_envp[0], "K=V") == 0);

    /* Failed sched_exec (-ENOENT) must NOT set suppress_writeback. */
    ctx.suppress_writeback = false;
    g_exec_rc = -ENOENT;
    assert_eq(-ENOENT, sys_native_exec(&ctx));
    assert_false(ctx.suppress_writeback);
    assert_eq(2, g_exec_calls);
}

static void dummy_sig_handler(int sig) { (void)sig; }
static void dummy_sig_restorer(void) {}

static void test_sys_native_signal_syscalls(void)
{
    TEST_SUITE("sys_native_kill / signal / sigprocmask / sigreturn");
    reset_env();

    /* 1. sys_native_kill */
    syscall_ctx_t ctx = { .nr = SYS_kill, .args = { 123, (uint64_t)(int64_t)-1, 0 } };
    assert_eq(-EINVAL, sys_native_kill(&ctx));
    ctx.args[1] = NSIG;
    assert_eq(-EINVAL, sys_native_kill(&ctx));
    assert_eq(0, g_send_sig_calls);

    /* sig == 0 -> POSIX liveness probe forwards to task_send_signal */
    g_send_sig_rc = 0;
    ctx = (syscall_ctx_t){ .nr = SYS_kill, .args = { 123, 0, 0 } };
    assert_eq(0, sys_native_kill(&ctx));
    assert_eq(1, g_send_sig_calls);
    assert_eq(123, g_send_sig_last_pid);
    assert_eq(0, g_send_sig_last_sig);

    /* pid > 0 -> task_send_signal */
    g_send_sig_rc = 0;
    ctx = (syscall_ctx_t){ .nr = SYS_kill, .args = { 42, SIGUSR1 } };
    assert_eq(0, sys_native_kill(&ctx));
    assert_eq(2, g_send_sig_calls);
    assert_eq(42, g_send_sig_last_pid);
    assert_eq(SIGUSR1, g_send_sig_last_sig);

    /* pid == 0 -> signal_pgrp(current->pgrp) */
    g_pgrp_sig_rc = 0;
    ctx = (syscall_ctx_t){ .nr = SYS_kill, .args = { 0, SIGTERM } };
    assert_eq(0, sys_native_kill(&ctx));
    assert_eq(1, g_pgrp_sig_calls);
    assert_eq(10, g_pgrp_sig_last_pgrp);
    assert_eq(SIGTERM, g_pgrp_sig_last_sig);

    /* pid < -1 -> signal_pgrp(-pid) */
    ctx = (syscall_ctx_t){ .nr = SYS_kill, .args = { (uint64_t)(int64_t)-77, SIGINT } };
    assert_eq(0, sys_native_kill(&ctx));
    assert_eq(2, g_pgrp_sig_calls);
    assert_eq(77, g_pgrp_sig_last_pgrp);
    assert_eq(SIGINT, g_pgrp_sig_last_sig);

    /* pid == -1 -> broadcast skips current, PF_KTHREAD, pid==1 */
    task_t t_init, t_kth, t_sleep, t_run;
    init_child(&t_init, 1, 0, TASK_RUNNING, 0);
    init_child(&t_kth, 20, 0, TASK_INTERRUPTIBLE, 0);
    t_kth.flags = PF_KTHREAD;
    init_child(&t_sleep, 21, 0, TASK_INTERRUPTIBLE, 0);
    init_child(&t_run, 22, 0, TASK_RUNNING, 0);

    /* pid == -1 with sig == 0 probes liveness without delivering or waking */
    ctx = (syscall_ctx_t){ .nr = SYS_kill, .args = { (uint64_t)(int64_t)-1, 0 } };
    assert_eq(0, sys_native_kill(&ctx));
    assert_eq(0ULL, (uint64_t)t_sleep.signal);
    assert_eq(0ULL, (uint64_t)t_run.signal);
    assert_eq(0, g_wake_calls);
    assert_eq(TASK_INTERRUPTIBLE, t_sleep.state);

    ctx = (syscall_ctx_t){ .nr = SYS_kill, .args = { (uint64_t)(int64_t)-1, SIGUSR1 } };
    assert_eq(0, sys_native_kill(&ctx));
    assert_eq(0ULL, (uint64_t)g_parent.signal);
    assert_eq(0ULL, (uint64_t)t_init.signal);
    assert_eq(0ULL, (uint64_t)t_kth.signal);
    assert_eq(1ULL << (SIGUSR1 - 1), (uint64_t)t_sleep.signal);
    assert_eq(1ULL << (SIGUSR1 - 1), (uint64_t)t_run.signal);
    assert_eq(1, g_wake_calls);
    assert_eq(TASK_RUNNING, t_sleep.state);

    /* 2. sys_native_signal */
    struct sigaction bad_act = {
        .sa_handler = (void (*)(int))(uintptr_t)g_parent.addr_limit,
        .sa_restorer = dummy_sig_restorer,
    };
    ctx = (syscall_ctx_t){ .nr = SYS_signal, .args = { SIGUSR1, (uint64_t)(uintptr_t)&bad_act, 0 } };
    assert_eq(-EINVAL, sys_native_signal(&ctx));

    struct sigaction act = {
        .sa_handler = dummy_sig_handler,
        .sa_restorer = dummy_sig_restorer,
        .sa_mask = 0x55,
    };
    struct sigaction oldact;
    memset(&oldact, 0xff, sizeof(oldact));
    ctx = (syscall_ctx_t){
        .nr = SYS_signal,
        .args = { SIGUSR1, (uint64_t)(uintptr_t)&act, (uint64_t)(uintptr_t)&oldact },
    };
    assert_eq(0, sys_native_signal(&ctx));
    assert_true(oldact.sa_handler == SIG_DFL);
    assert_true(g_parent.sighand[SIGUSR1].sa_handler == dummy_sig_handler);
    assert_true(g_parent.sighand[SIGUSR1].sa_restorer == dummy_sig_restorer);

    /* SIGKILL cannot be caught, returns 0 and leaves sighand[SIGKILL] untouched */
    ctx = (syscall_ctx_t){ .nr = SYS_signal, .args = { SIGKILL, (uint64_t)(uintptr_t)&act, 0 } };
    assert_eq(0, sys_native_signal(&ctx));
    assert_true(g_parent.sighand[SIGKILL].sa_handler == SIG_DFL);

    /* 3. sys_native_sigprocmask */
    uint64_t set = (1ULL << (SIGUSR1 - 1)) | (1ULL << (SIGKILL - 1)) | (1ULL << (SIGSTOP - 1));
    uint64_t oldset = 0;
    ctx = (syscall_ctx_t){
        .nr = SYS_sigprocmask,
        .args = { 0 /* SIG_BLOCK */, (uint64_t)(uintptr_t)&set, (uint64_t)(uintptr_t)&oldset },
    };
    assert_eq(0, sys_native_sigprocmask(&ctx));
    assert_eq(0ULL, oldset);
    assert_eq(1ULL << (SIGUSR1 - 1), (uint64_t)g_parent.blocked);

    uint64_t set2 = (1ULL << (SIGTERM - 1));
    ctx = (syscall_ctx_t){
        .nr = SYS_sigprocmask,
        .args = { 2 /* SIG_SETMASK */, (uint64_t)(uintptr_t)&set2, (uint64_t)(uintptr_t)&oldset },
    };
    assert_eq(0, sys_native_sigprocmask(&ctx));
    assert_eq(1ULL << (SIGUSR1 - 1), oldset);
    assert_eq(1ULL << (SIGTERM - 1), (uint64_t)g_parent.blocked);

    ctx = (syscall_ctx_t){
        .nr = SYS_sigprocmask,
        .args = { 1 /* SIG_UNBLOCK */, (uint64_t)(uintptr_t)&set2, 0 },
    };
    assert_eq(0, sys_native_sigprocmask(&ctx));
    assert_eq(0ULL, (uint64_t)g_parent.blocked);

    /* 4. sys_native_sigreturn */
    int dummy_frame = 0;
    g_sigreturn_rc = 0;
    ctx = (syscall_ctx_t){
        .nr = SYS_sigreturn,
        .arch_frame = &dummy_frame,
        .suppress_writeback = false,
    };
    assert_eq(0, sys_native_sigreturn(&ctx));
    assert_eq(1, g_sigreturn_calls);
    assert_true(ctx.suppress_writeback);
    assert_true(g_sigreturn_last_frame == &dummy_frame);

    g_sigreturn_rc = -EINVAL;
    ctx.suppress_writeback = false;
    assert_eq(-EINVAL, sys_native_sigreturn(&ctx));
    assert_false(ctx.suppress_writeback);
}

static void test_waitpid_idle_filtering_and_blocking_einval(void)
{
    TEST_SUITE("waitpid rejects idle blocking with -EINVAL and requires PF_KERNEL_WAIT for idle");
    reset_env();

    /* 1. BSP idle must never block in do_waitpid. */
    host_test_current = percpu_data[0].idle;
    assert_eq(-EINVAL, do_waitpid(-1, NULL, 0));
    assert_eq(-EINVAL, do_waitpid(101, NULL, 0));
    assert_eq(0, g_blocker_calls);

    /* 2. BSP idle with WNOHANG skips unmarked child and returns -ECHILD if no PF_KERNEL_WAIT. */
    task_t c_unmarked;
    init_child(&c_unmarked, 201, 0x12 << 8, TASK_ZOMBIE, 0);
    c_unmarked.parent = percpu_data[0].idle;
    assert_eq(-ECHILD, do_waitpid(-1, NULL, WNOHANG));
    assert_eq(-ECHILD, do_waitpid(201, NULL, WNOHANG));
    assert_eq(0, g_free_calls);
    assert_not_null(c_unmarked.list.next);

    /* 3. BSP idle with WNOHANG reaps PF_KERNEL_WAIT child only. */
    task_t c_waitable;
    init_child(&c_waitable, 202, 0x34 << 8, TASK_ZOMBIE, 0);
    c_waitable.parent = percpu_data[0].idle;
    c_waitable.flags = PF_PROCESS | PF_KERNEL_WAIT;
    assert_eq(202, do_waitpid(-1, NULL, WNOHANG));
    assert_eq(1, g_free_calls);
    assert_true(g_freed_tasks[0] == &c_waitable);
    assert_null(c_waitable.list.next);
    assert_not_null(c_unmarked.list.next);
    assert_eq(-ECHILD, do_waitpid(-1, NULL, WNOHANG));

    /* 4. Normal user init (PF_PROCESS, pid 1) reaps adopted PF_PROCESS without PF_KERNEL_WAIT. */
    reset_env();
    g_parent.pid = 1;
    g_parent.flags = PF_PROCESS;
    host_test_current = &g_parent;
    init_child(&c_unmarked, 203, 0x56 << 8, TASK_ZOMBIE, 0);
    assert_eq(203, do_waitpid(-1, NULL, WNOHANG));
    assert_eq(1, g_free_calls);
}

struct os01_thread_create_args;
int64_t sched_thread_create(const struct os01_thread_create_args *args, void *arch_frame)
{ (void)args; (void)arch_frame; return -ENOSYS; }
_Noreturn void sched_thread_exit(uint64_t status, uint32_t exit_flags)
{ (void)status; (void)exit_flags; for (;;) {} }
void sched_yield_current(void) {}
int sched_tgkill(int tgid, int tid, int sig)
{ (void)tgid; (void)tid; (void)sig; return -ENOSYS; }

HOST_CASE(waitpid, test_waitpid_reap_specific_and_any, NULL, test_waitpid_reap_specific_and_any, NULL);
HOST_CASE(waitpid, test_waitpid_null_status, NULL, test_waitpid_null_status, NULL);
HOST_CASE(waitpid, test_waitpid_wnohang_and_on_cpu_guard, NULL, test_waitpid_wnohang_and_on_cpu_guard, NULL);
HOST_CASE(waitpid, test_waitpid_blocking_wakeup_and_eintr_retry, NULL, test_waitpid_blocking_wakeup_and_eintr_retry, NULL);
HOST_CASE(waitpid, test_waitpid_echild_cases, NULL, test_waitpid_echild_cases, NULL);
HOST_CASE(waitpid, test_waitpid_bad_status_preserves_zombie_and_rejects_without_children, NULL, test_waitpid_bad_status_preserves_zombie_and_rejects_without_children, NULL);
HOST_CASE(waitpid, test_waitpid_late_copy_fault_still_frees_once, NULL, test_waitpid_late_copy_fault_still_frees_once, NULL);
HOST_CASE(waitpid, test_waitpid_any_child_skips_on_cpu_zombie_for_ready_sibling, NULL, test_waitpid_any_child_skips_on_cpu_zombie_for_ready_sibling, NULL);
HOST_CASE(waitpid, test_waitpid_eintr_rescan_reaps_newly_ready_child, NULL, test_waitpid_eintr_rescan_reaps_newly_ready_child, NULL);
HOST_CASE(waitpid, test_waitpid_idle_filtering_and_blocking_einval, NULL, test_waitpid_idle_filtering_and_blocking_einval, NULL);
HOST_CASE(waitpid, test_wait4_fills_rusage_from_child_ticks, NULL, test_wait4_fills_rusage_from_child_ticks, NULL);
HOST_CASE(waitpid, test_wait4_null_rusage_skips_copy, NULL, test_wait4_null_rusage_skips_copy, NULL);
HOST_CASE(waitpid, test_wait4_bad_rusage_pointer_preserves_zombie, NULL, test_wait4_bad_rusage_pointer_preserves_zombie, NULL);
HOST_CASE(waitpid, test_sys_native_exec, NULL, test_sys_native_exec, NULL);
HOST_CASE(waitpid, test_sys_native_signal_syscalls, NULL, test_sys_native_signal_syscalls, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)

int64_t task_send_signal_info(int64_t pid, int sig, const void *info) { (void)info; return task_send_signal(pid, sig); }
