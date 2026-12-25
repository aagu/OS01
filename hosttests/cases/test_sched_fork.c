/* @os01-test
 * id: test_sched_fork
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: sched-fork
 * scenarios: [sched.fork.orchestration]
 */
#include "test_framework.h"
#include "../mock/sched_fork_test_runtime.h"
#include <sched/process.h>
#include <arch/process.h>
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct arch_fork_child {
    int marker;
};

/* ── Spy / Fake State ─────────────────────────────────────────── */

uint32_t num_cpus = 4;

static task_t g_parent;
static task_t g_child;
static files_t g_parent_files;
static files_t g_dup_files;
static struct arch_fork_child g_arch_child;

static int g_validate_ret;
static int g_pick_cpu_ret;
static bool g_pick_cpu_alloc_mask;
static int g_clone_ret;
static bool g_clone_call_publish;
static int g_files_dup_fail;
static int g_prepare_ret;
static int g_publish_alloc_ret;
static bool g_publish_locked_reject;
static pid_t g_next_pid;

static int g_validate_calls;
static int g_pick_cpu_calls;
static int g_clone_calls;
static int g_prepare_calls;
static int g_commit_calls;
static int g_discard_calls;
static int g_files_dup_calls;
static int g_files_unpin_calls;
static int g_cpumask_free_calls;
static int g_sched_publish_calls;
static int g_nofile_inherit_calls;
static int g_pledge_inherit_calls;

static uint64_t g_captured_flags;
static unsigned g_captured_cpu;
static const char *g_captured_name;
static files_t *g_discard_files_at_discard;

#ifdef OS01_SELFTEST
static unsigned g_selftest_events[SCHED_FORK_EVENT_COUNT];
static int g_selftest_res_delta[SCHED_FORK_RES_COUNT];
#endif

static void reset_env(void)
{
    memset(&g_parent, 0, sizeof(g_parent));
    memset(&g_child, 0, sizeof(g_child));
    memset(&g_parent_files, 0, sizeof(g_parent_files));
    memset(&g_dup_files, 0, sizeof(g_dup_files));
    memset(&g_arch_child, 0, sizeof(g_arch_child));

    g_parent.pid = 10;
    g_parent.flags = PF_PROCESS;
    g_parent.files = &g_parent_files;
    g_parent.nofile_limit = 64;
    g_parent.pledge_deny_mask = (1ULL << 1);

    g_parent_files.id = 1;
    g_parent_files.refcount = 1;
    g_dup_files.id = 2;
    g_dup_files.refcount = 0;

    g_validate_ret = 0;
    g_pick_cpu_ret = 2;
    g_pick_cpu_alloc_mask = true;
    g_clone_ret = 0;
    g_clone_call_publish = true;
    g_files_dup_fail = 0;
    g_prepare_ret = 0;
    g_publish_alloc_ret = 0;
    g_publish_locked_reject = false;
    g_next_pid = 42;

    g_validate_calls = 0;
    g_pick_cpu_calls = 0;
    g_clone_calls = 0;
    g_prepare_calls = 0;
    g_commit_calls = 0;
    g_discard_calls = 0;
    g_files_dup_calls = 0;
    g_files_unpin_calls = 0;
    g_cpumask_free_calls = 0;
    g_sched_publish_calls = 0;
    g_nofile_inherit_calls = 0;
    g_pledge_inherit_calls = 0;

    g_captured_flags = 0;
    g_captured_cpu = 0;
    g_captured_name = (const char *)0x1;
    g_discard_files_at_discard = (files_t *)0x1;

#ifdef OS01_SELFTEST
    memset(g_selftest_events, 0, sizeof(g_selftest_events));
    memset(g_selftest_res_delta, 0, sizeof(g_selftest_res_delta));
#endif
}

/* ── Runtime & Arch Stubs ─────────────────────────────────────── */

task_t *arch_current_task(void)
{
    return &g_parent;
}

void cpumask_free(cpumask_t *m)
{
    if (m && m->bits) {
        g_cpumask_free_calls++;
        free(m->bits);
        m->bits = NULL;
    }
}

files_t *files_dup(files_t *fs)
{
    g_files_dup_calls++;
    if (!fs || g_files_dup_fail)
        return NULL;
    g_dup_files.refcount = 1;
    return &g_dup_files;
}

void files_unpin(files_t *fs)
{
    g_files_unpin_calls++;
    if (fs)
        fs->refcount--;
}

void task_nofile_inherit(task_t *child, task_t *parent)
{
    g_nofile_inherit_calls++;
    if (child && parent)
        child->nofile_limit = parent->nofile_limit;
}

void task_pledge_inherit(task_t *child, const task_t *parent)
{
    g_pledge_inherit_calls++;
    if (child && parent)
        child->pledge_deny_mask = parent->pledge_deny_mask;
}

int arch_fork_validate(task_t *parent, void *arch_frame)
{
    (void)parent;
    (void)arch_frame;
    g_validate_calls++;
    return g_validate_ret;
}

int arch_fork_pick_cpu(cpumask_t *allowed_out)
{
    g_pick_cpu_calls++;
    if (g_pick_cpu_alloc_mask && allowed_out) {
        allowed_out->bits = calloc(1, sizeof(uint64_t));
        if (allowed_out->bits && g_pick_cpu_ret >= 0)
            allowed_out->bits[0] = 1ULL << g_pick_cpu_ret;
    }
    return g_pick_cpu_ret;
}

int arch_fork_clone(task_t *parent, void *arch_frame,
                    sched_fork_publish_fn publish, void *ctx)
{
    (void)parent;
    (void)arch_frame;
    g_clone_calls++;
    if (!g_clone_call_publish)
        return g_clone_ret;
    int rc = publish(ctx, &g_arch_child);
    if (rc != 0)
        return rc;
    return g_clone_ret;
}

int arch_fork_prepare_child(task_t *tsk, task_t *parent,
                            void *arch_frame, struct arch_fork_child *child)
{
    (void)tsk;
    (void)parent;
    (void)arch_frame;
    (void)child;
    g_prepare_calls++;
    return g_prepare_ret;
}

void arch_fork_commit_child(task_t *tsk, struct arch_fork_child *child)
{
    (void)tsk;
    (void)child;
    g_commit_calls++;
}

void arch_fork_discard_child(task_t *tsk, struct arch_fork_child *child)
{
    (void)child;
    g_discard_calls++;
    g_discard_files_at_discard = tsk->files;
}

int sched_alloc_and_publish_task(unsigned cpu, const cpumask_t *allowed_cpus,
                                  uint64_t flags, const char *name,
                                  int (*prepare)(task_t *, void *),
                                  void (*commit)(task_t *, void *),
                                  void (*discard)(task_t *, void *),
                                  void *arg,
                                  task_t **out_task, int *out_pid)
{
    (void)allowed_cpus;
    g_sched_publish_calls++;
    g_captured_cpu = cpu;
    g_captured_flags = flags;
    g_captured_name = name;

    if (out_task)
        *out_task = NULL;
    if (out_pid)
        *out_pid = 0;

    if (g_publish_alloc_ret != 0)
        return g_publish_alloc_ret;

    memset(&g_child, 0, sizeof(g_child));
    g_child.pid = g_next_pid;
    g_child.flags = flags;

    int rc = prepare(&g_child, arg);
    if (rc != 0)
        return rc;

    if (g_publish_locked_reject) {
        if (discard)
            discard(&g_child, arg);
        return -EINVAL;
    }

    if (commit)
        commit(&g_child, arg);

    if (out_task)
        *out_task = &g_child;
    if (out_pid)
        *out_pid = (int)g_child.pid;
    return 0;
}

#ifdef OS01_SELFTEST
void sched_fork_test_record(pid_t parent_pid, enum sched_fork_test_event event,
                            pid_t child_pid)
{
    (void)parent_pid;
    (void)child_pid;
    if (event < SCHED_FORK_EVENT_COUNT)
        g_selftest_events[event]++;
}

void sched_fork_test_resource_delta(pid_t parent_pid,
                                    enum sched_fork_test_resource kind,
                                    int delta)
{
    (void)parent_pid;
    if (kind < SCHED_FORK_RES_COUNT)
        g_selftest_res_delta[kind] += delta;
}
#endif

/* ── Test Cases (Spec §4.1) ───────────────────────────────────── */

static void test_sched_fork_success_native_and_linux_abi(void)
{
    /* 1. Native ABI (PF_PROCESS) with parent->files != NULL */
    reset_env();
    int64_t pid = sched_fork((void *)0x1234);
    assert_eq(42, pid);
    assert_eq(PF_PROCESS, g_captured_flags);
    assert_eq(2, g_captured_cpu);
    assert_true(g_captured_name == NULL);
    assert_eq(1, g_nofile_inherit_calls);
    assert_eq(64, g_child.nofile_limit);
    assert_true(g_child.files == &g_dup_files);
    assert_eq(1, g_files_dup_calls);
    assert_eq(0, g_files_unpin_calls);
    assert_eq(1, g_cpumask_free_calls);
    assert_eq(1, g_commit_calls);
    assert_eq(0, g_discard_calls);
#ifdef OS01_SELFTEST
    assert_eq(1, g_selftest_events[SCHED_FORK_EVENT_PUBLISH_ENTER]);
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_TEMP_MASK]);
    assert_eq(1, g_selftest_res_delta[SCHED_FORK_RES_FILES]);
#endif

    /* 2. Linux ABI (PF_PROCESS | PF_LINUX_ABI) with parent->files == NULL */
    reset_env();
    g_parent.flags = PF_PROCESS | PF_LINUX_ABI;
    g_parent.files = NULL;
    g_next_pid = 99;
    pid = sched_fork((void *)0x5678);
    assert_eq(99, pid);
    assert_eq(PF_PROCESS | PF_LINUX_ABI, g_captured_flags);
    assert_true(g_child.files == NULL);
    assert_eq(0, g_files_dup_calls);
    assert_eq(0, g_files_unpin_calls);
    assert_eq(1, g_cpumask_free_calls);
    assert_eq(1, g_commit_calls);
}

static void test_sched_fork_validate_and_pre_publish_clone_fail(void)
{
    /* 1. Validate failure short-circuits before arch_fork_clone */
    reset_env();
    g_validate_ret = -EINVAL;
    int64_t rc = sched_fork(NULL);
    assert_eq(-EINVAL, rc);
    assert_eq(1, g_validate_calls);
    assert_eq(0, g_clone_calls);
    assert_eq(0, g_pick_cpu_calls);
    assert_eq(0, g_files_dup_calls);
    assert_eq(0, g_sched_publish_calls);

    /* 2. Clone fails before calling publish callback */
    reset_env();
    g_clone_call_publish = false;
    g_clone_ret = -ENOMEM;
    rc = sched_fork((void *)0x1234);
    assert_eq(-ENOMEM, rc);
    assert_eq(1, g_validate_calls);
    assert_eq(1, g_clone_calls);
    assert_eq(0, g_pick_cpu_calls);
    assert_eq(0, g_files_dup_calls);
    assert_eq(0, g_sched_publish_calls);
    assert_eq(0, g_cpumask_free_calls);
    assert_eq(0, g_files_unpin_calls);
}

static void test_sched_fork_pick_cpu_files_dup_and_prepare_failures(void)
{
    /* 1. arch_fork_pick_cpu fails (with no mask allocated) */
    reset_env();
    g_pick_cpu_alloc_mask = false;
    g_pick_cpu_ret = -EAGAIN;
    int64_t rc = sched_fork((void *)0x1234);
    assert_eq(-EAGAIN, rc);
    assert_eq(0, g_files_dup_calls);
    assert_eq(0, g_sched_publish_calls);
    assert_eq(0, g_cpumask_free_calls);

    /* 2. arch_fork_pick_cpu fails after allocating mask -> still freed */
    reset_env();
    g_pick_cpu_alloc_mask = true;
    g_pick_cpu_ret = -EAGAIN;
    rc = sched_fork((void *)0x1234);
    assert_eq(-EAGAIN, rc);
    assert_eq(1, g_cpumask_free_calls);
    assert_eq(0, g_files_dup_calls);
    assert_eq(0, g_sched_publish_calls);

    /* 3. files_dup fails -> -ENOMEM, mask freed, no publish */
    reset_env();
    g_files_dup_fail = 1;
    rc = sched_fork((void *)0x1234);
    assert_eq(-ENOMEM, rc);
    assert_eq(1, g_files_dup_calls);
    assert_eq(0, g_files_unpin_calls);
    assert_eq(1, g_cpumask_free_calls);
    assert_eq(0, g_sched_publish_calls);

    /* 4. sched_alloc_and_publish_task fails pre-prepare -> files unpinned once */
    reset_env();
    g_publish_alloc_ret = -ENOMEM;
    rc = sched_fork((void *)0x1234);
    assert_eq(-ENOMEM, rc);
    assert_eq(0, g_prepare_calls);
    assert_eq(1, g_files_dup_calls);
    assert_eq(1, g_files_unpin_calls);
    assert_eq(1, g_cpumask_free_calls);
#ifdef OS01_SELFTEST
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_TEMP_MASK]);
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_FILES]);
#endif

    /* 5. arch_fork_prepare_child fails -> no discard/commit, tsk->files == NULL, files_unpin once */
    reset_env();
    g_prepare_ret = -ENOMEM;
    rc = sched_fork((void *)0x1234);
    assert_eq(-ENOMEM, rc);
    assert_eq(1, g_prepare_calls);
    assert_eq(0, g_discard_calls);
    assert_eq(0, g_commit_calls);
    assert_true(g_child.files == NULL);
    assert_eq(1, g_files_unpin_calls);
    assert_eq(1, g_cpumask_free_calls);
#ifdef OS01_SELFTEST
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_TEMP_MASK]);
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_FILES]);
#endif
}

static void test_sched_fork_locked_reject_calls_discard_and_unpins_once(void)
{
    reset_env();
    g_publish_locked_reject = true;
    int64_t rc = sched_fork((void *)0x1234);
    assert_eq(-EINVAL, rc);
    assert_eq(1, g_prepare_calls);
    assert_eq(1, g_discard_calls);
    assert_eq(0, g_commit_calls);
    assert_true(g_discard_files_at_discard == NULL);
    assert_true(g_child.files == NULL);
    assert_eq(1, g_files_unpin_calls);
    assert_eq(1, g_cpumask_free_calls);
#ifdef OS01_SELFTEST
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_TEMP_MASK]);
    assert_eq(0, g_selftest_res_delta[SCHED_FORK_RES_FILES]);
#endif
}

HOST_CASE(sched_fork, test_sched_fork_success_native_and_linux_abi, NULL, test_sched_fork_success_native_and_linux_abi, NULL);
HOST_CASE(sched_fork, test_sched_fork_validate_and_pre_publish_clone_fail, NULL, test_sched_fork_validate_and_pre_publish_clone_fail, NULL);
HOST_CASE(sched_fork, test_sched_fork_pick_cpu_files_dup_and_prepare_failures, NULL, test_sched_fork_pick_cpu_files_dup_and_prepare_failures, NULL);
HOST_CASE(sched_fork, test_sched_fork_locked_reject_calls_discard_and_unpins_once, NULL, test_sched_fork_locked_reject_calls_discard_and_unpins_once, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
