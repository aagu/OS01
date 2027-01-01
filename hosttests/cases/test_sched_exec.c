/* @os01-test
 * id: test_sched_exec
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: sched-exec
 * scenarios: [sched.exec.image_replace]
 */
#include "test_framework.h"
#include <arch/process.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <memory/mm.h>
#include <sched/process.h>
#include <sched/task.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

bool g_sched_exec_irq_enabled = false;

/* ── Real globals expected by sched/exec.c, sched/task_mm.c, sched/identity.c ── */
union task_union init_task_union;
mm_t init_mm;
spinlock_T task_list_lock = SPINLOCK_INIT;
static task_t g_task;
task_t *host_test_current = &g_task;

uint64_t arch_clocksource_read_ns(void)
{
    return 1000000ULL;
}

static int release_calls = 0;
static bool release_saw_enabled_irq = false;
static mm_t *release_saw_mm = NULL;
static void *release_saw_ctx = NULL;

static int kfree_calls = 0;
static void *kfree_last_ptr = NULL;

size_t kfree(void *ptr)
{
    kfree_calls++;
    kfree_last_ptr = ptr;
    free(ptr);
    return 0;
}

static void reset_counters(void)
{
    release_calls = 0;
    release_saw_enabled_irq = false;
    release_saw_mm = NULL;
    release_saw_ctx = NULL;
    kfree_calls = 0;
    kfree_last_ptr = NULL;
}

static void mock_mm_release(mm_t *mm)
{
    release_calls++;
    release_saw_enabled_irq = mock_irq_state();
    release_saw_mm = mm;
    release_saw_ctx = mm->release_ctx;
    free(mm);
}

/* ── Arch exec stub state ── */
enum commit_lock_state {
    COMMIT_NONE = 0,
    COMMIT_LOCKED_AND_IRQ_MASKED = 1,
    COMMIT_BAD_LOCK_OR_IRQ = 2,
};

struct arch_exec_image {
    mm_t *new_mm;
    uint64_t abi_flag;
    uint64_t new_root;
    uint64_t old_root;
};

static int g_validate_rc = 0;
static int g_prepare_rc = 0;
static uint64_t g_prepare_abi_flag = PF_LINUX_ABI;
static mm_t *g_prepared_new_mm = NULL;
static int g_validate_calls = 0;
static int g_prepare_calls = 0;
static int g_commit_calls = 0;
static int g_finish_calls = 0;
static int observed_commit_state = COMMIT_NONE;
static uint64_t g_active_root = 0;
static int g_old_release_calls = 0;
static bool g_old_release_saw_enabled_irq = false;

static void old_mm_release(mm_t *mm)
{
    g_old_release_calls++;
    g_old_release_saw_enabled_irq = mock_irq_state();
    free(mm);
}

int arch_exec_validate(task_t *tsk, void *arch_frame, const char *path)
{
    (void)tsk;
    (void)arch_frame;
    (void)path;
    g_validate_calls++;
    return g_validate_rc;
}

int arch_exec_prepare(task_t *tsk, const char *path,
                      const char *const *argv, const char *const *envp,
                      struct arch_exec_image **out)
{
    (void)tsk;
    (void)path;
    (void)argv;
    (void)envp;
    g_prepare_calls++;
    if (g_prepare_rc != 0) {
        *out = NULL;
        return g_prepare_rc;
    }
    struct arch_exec_image *img = calloc(1, sizeof(*img));
    mm_t *new_mm = mm_alloc();
    new_mm->pgdir = (uint64_t *)(uintptr_t)0x200000ULL;
    new_mm->release = old_mm_release;
    img->new_mm = new_mm;
    img->abi_flag = g_prepare_abi_flag;
    img->new_root = (uint64_t)(uintptr_t)new_mm->pgdir;
    g_prepared_new_mm = new_mm;
    *out = img;
    return 0;
}

mm_t *arch_exec_commit(task_t *tsk, void *arch_frame,
                       struct arch_exec_image *image, uint64_t *out_abi_flag)
{
    (void)arch_frame;
    g_commit_calls++;
    if (spin_is_locked(&task_list_lock) && !mock_irq_state())
        observed_commit_state = COMMIT_LOCKED_AND_IRQ_MASKED;
    else
        observed_commit_state = COMMIT_BAD_LOCK_OR_IRQ;

    mm_t *old_mm = tsk->mm;
    image->old_root = g_active_root;
    tsk->mm = image->new_mm;
    g_active_root = image->new_root;
    if (out_abi_flag)
        *out_abi_flag = image->abi_flag;
    return old_mm;
}

void arch_exec_finish(struct arch_exec_image *image)
{
    g_finish_calls++;
    free(image);
}

static void reset_exec_env(bool irq_enabled)
{
    reset_counters();
    mock_set_irq_state(irq_enabled);
    memset(&init_task_union, 0, sizeof(init_task_union));
    list_init(&init_task_union.task.list);
    init_task_union.task.mm = &init_mm;
    init_task_union.task.pid = 0;
    spin_init(&task_list_lock);

    memset(&g_task, 0, sizeof(g_task));
    g_task.pid = 10;
    g_task.flags = PF_PROCESS;
    g_task.birth_id = 99;
    g_task.start_ns = 12345;
    g_task.runtime_ticks = 77;
    snprintf(g_task.comm, sizeof(g_task.comm), "old");
    list_init(&g_task.list);
    list_add_to_before(&init_task_union.task.list, &g_task.list);

    g_validate_rc = 0;
    g_prepare_rc = 0;
    g_prepare_abi_flag = PF_LINUX_ABI;
    g_prepared_new_mm = NULL;
    g_validate_calls = 0;
    g_prepare_calls = 0;
    g_commit_calls = 0;
    g_finish_calls = 0;
    observed_commit_state = COMMIT_NONE;
    g_active_root = 0x100000ULL;
    g_old_release_calls = 0;
    g_old_release_saw_enabled_irq = false;
}

/* ── Task 1 refcount/IRQ tests ── */

static void run_refcount_irq_contract_for_entry(bool entry_irq_state)
{
    reset_counters();
    mock_set_irq_state(entry_irq_state);

    mm_t *mm = mm_alloc();
    assert_true(mm != NULL);
    assert_eq(1U, mm->refcount);
    assert_true(mm->release == NULL);
    assert_true(mm->release_ctx == NULL);

    int ctx_marker = 0x55;
    mm->release = mock_mm_release;
    mm->release_ctx = &ctx_marker;

    mm_get(mm);
    assert_eq(2U, mm->refcount);

    mm_put(mm);
    assert_eq(1U, mm->refcount);
    assert_eq(0, release_calls);
    assert_eq(0, kfree_calls);
    assert_eq(entry_irq_state, mock_irq_state());

    mm_put(mm);
    assert_eq(1, release_calls);
    assert_true(release_saw_enabled_irq);
    assert_eq(mm, release_saw_mm);
    assert_eq(&ctx_marker, release_saw_ctx);
    assert_eq(0, kfree_calls);
    assert_eq(entry_irq_state, mock_irq_state());
}

static void test_mm_refcount_irq_enabled_entry(void)
{
    run_refcount_irq_contract_for_entry(true);
}

static void test_mm_refcount_irq_disabled_entry(void)
{
    run_refcount_irq_contract_for_entry(false);
}

static void test_mm_put_null_and_private_default_free(void)
{
    reset_counters();
    mock_set_irq_state(false);

    mm_put(NULL);
    assert_eq(0, release_calls);
    assert_eq(0, kfree_calls);
    assert_false(mock_irq_state());

    mm_t *priv = mm_alloc();
    assert_true(priv != NULL);
    assert_eq(1U, priv->refcount);
    assert_true(priv->release == NULL);

    mm_get(NULL);

    mm_put(priv);
    assert_eq(0, release_calls);
    assert_eq(1, kfree_calls);
    assert_eq((void *)priv, kfree_last_ptr);
    assert_false(mock_irq_state());
}

/* ── Task 2 sched_exec & task_mm_get_by_pid tests ── */

static void test_sched_exec_success_and_reader_pin(void)
{
    for (int irq = 0; irq < 2; irq++) {
        bool entry_irq = (irq == 1);
        reset_exec_env(entry_irq);

        mm_t *old_mm = mm_alloc();
        old_mm->pgdir = (uint64_t *)(uintptr_t)0x100000ULL;
        old_mm->release = old_mm_release;
        g_task.mm = old_mm;

        mm_t *reader_ref = task_mm_get_by_pid(10);
        assert_eq(old_mm, reader_ref);
        assert_eq(2U, old_mm->refcount);

        uint64_t frame_buf[4] = { 1, 2, 3, 4 };
        const char *argv[] = { "/bin/next", NULL };
        const char *envp[] = { NULL };

        assert_eq(0, sched_exec(frame_buf, "/bin/next", argv, envp));
        assert_eq(1, g_validate_calls);
        assert_eq(1, g_prepare_calls);
        assert_eq(COMMIT_LOCKED_AND_IRQ_MASKED, observed_commit_state);
        assert_eq(g_prepared_new_mm, g_task.mm);
        assert_str_eq("next", g_task.comm);
        assert_eq((uint64_t)(PF_PROCESS | PF_LINUX_ABI), g_task.flags);
        assert_eq(99ULL, g_task.birth_id);
        assert_eq(12345ULL, g_task.start_ns);
        assert_eq(77ULL, g_task.runtime_ticks);
        assert_eq(1, g_finish_calls);
        assert_eq(0, g_old_release_calls);
        assert_eq(entry_irq, mock_irq_state());

        mm_put(reader_ref);
        assert_eq(1, g_old_release_calls);
        assert_true(g_old_release_saw_enabled_irq);
        assert_eq(entry_irq, mock_irq_state());

        mm_put(g_task.mm);
        g_task.mm = NULL;
    }
}

static void test_sched_exec_no_reader_initial_and_exit_coexist(void)
{
    /* 1. No reader: old_mm released during sched_exec */
    reset_exec_env(true);
    mm_t *old_mm = mm_alloc();
    old_mm->pgdir = (uint64_t *)(uintptr_t)0x100000ULL;
    old_mm->release = old_mm_release;
    g_task.mm = old_mm;

    uint64_t frame_buf[2] = { 0 };
    const char *argv[] = { "/bin/first", NULL };
    assert_eq(0, sched_exec(frame_buf, "/bin/first", argv, NULL));
    assert_eq(1, g_old_release_calls);
    assert_true(g_old_release_saw_enabled_irq);

    /* 2. Exit while reader holds ref to current mm */
    mm_t *live_mm = g_task.mm;
    mm_t *reader = task_mm_get_by_pid(10);
    assert_eq(live_mm, reader);

    g_old_release_calls = 0;
    uint64_t fl = spin_lock_irqsave(&task_list_lock);
    mm_t *dead = g_task.mm;
    g_task.mm = NULL;
    spin_unlock_irqrestore(&task_list_lock, fl);
    mm_put(dead);
    assert_null(task_mm_get_by_pid(10));
    assert_eq(0, g_old_release_calls);

    mm_put(reader);
    assert_eq(1, g_old_release_calls);

    /* 3. Initial replacement when task.mm == NULL */
    reset_exec_env(false);
    g_task.mm = NULL;
    assert_eq(0, sched_exec(frame_buf, "/bin/init", argv, NULL));
    assert_eq(g_prepared_new_mm, g_task.mm);
    assert_eq(0, g_old_release_calls);
    mm_put(g_task.mm);
    g_task.mm = NULL;
}

static void dummy_sig_handler(int s) { (void)s; }
static void dummy_sig_restorer(void) {}

static void test_sched_exec_errors_preserve_state(void)
{
    int errs[2] = { -EFAULT, -ENOMEM };
    for (int i = 0; i < 2; i++) {
        reset_exec_env(i == 0);
        mm_t *old_mm = mm_alloc();
        old_mm->pgdir = (uint64_t *)(uintptr_t)0x100000ULL;
        old_mm->release = old_mm_release;
        g_task.mm = old_mm;
        snprintf(g_task.comm, sizeof(g_task.comm), "keep");
        g_task.sighand[1].sa_handler = dummy_sig_handler;

        if (i == 0)
            g_validate_rc = -EFAULT;
        else
            g_prepare_rc = -ENOMEM;

        uint64_t frame_buf[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
        uint64_t orig_frame[4];
        memcpy(orig_frame, frame_buf, sizeof(frame_buf));

        const char *argv[] = { "/bin/fail", NULL };
        assert_eq(errs[i], sched_exec(frame_buf, "/bin/fail", argv, NULL));
        assert_eq(0, g_commit_calls);
        assert_eq(0, g_finish_calls);
        assert_eq(old_mm, g_task.mm);
        assert_str_eq("keep", g_task.comm);
        assert_eq((uint64_t)PF_PROCESS, g_task.flags);
        assert_true(g_task.sighand[1].sa_handler == dummy_sig_handler);
        assert_eq(0, memcmp(orig_frame, frame_buf, sizeof(frame_buf)));
        assert_eq(0x100000ULL, g_active_root);
        assert_eq(i == 0, mock_irq_state());

        mm_put(old_mm);
        g_task.mm = NULL;
    }
}

static void test_sched_exec_comm_truncation_and_empty_basename(void)
{
    reset_exec_env(true);
    char long_path[128];
    strcpy(long_path, "/bin/");
    memset(long_path + 5, 'x', 70);
    long_path[75] = '\0';

    uint64_t frame_buf[2] = { 0 };
    assert_eq(0, sched_exec(frame_buf, long_path, NULL, NULL));
    assert_eq(63U, strlen(g_task.comm));
    for (int i = 0; i < 63; i++)
        assert_eq('x', g_task.comm[i]);

    /* Empty basename preserves existing comm */
    assert_eq(0, sched_exec(frame_buf, "/bin/", NULL, NULL));
    assert_eq(63U, strlen(g_task.comm));

    mm_put(g_task.mm);
    g_task.mm = NULL;
}

static void test_task_mm_get_by_pid_edge_cases(void)
{
    reset_exec_env(true);
    /* Missing PID */
    assert_null(task_mm_get_by_pid(9999));

    /* NULL mm */
    g_task.mm = NULL;
    assert_null(task_mm_get_by_pid(10));

    /* init_mm */
    g_task.mm = &init_mm;
    assert_null(task_mm_get_by_pid(10));
    assert_null(task_mm_get_by_pid(0));
}

static void test_sched_exec_resets_caught_signals_preserves_sig_ign(void)
{
    reset_exec_env(true);
    g_task.sighand[SIGINT].sa_handler = dummy_sig_handler;
    g_task.sighand[SIGINT].sa_flags = 0x42;
    g_task.sighand[SIGINT].sa_mask = 0x100;
    g_task.sighand[SIGINT].sa_restorer = dummy_sig_restorer;

    g_task.sighand[SIGPIPE].sa_handler = SIG_IGN;
    g_task.sighand[SIGPIPE].sa_flags = 0x11;
    g_task.sighand[SIGPIPE].sa_mask = 0x200;
    g_task.sighand[SIGPIPE].sa_restorer = dummy_sig_restorer;

    g_task.sighand[SIGTERM].sa_handler = SIG_DFL;

    uint64_t frame_buf[2] = { 0 };
    assert_eq(0, sched_exec(frame_buf, "/bin/next", NULL, NULL));

    assert_true(g_task.sighand[SIGINT].sa_handler == SIG_DFL);
    assert_eq(0ULL, g_task.sighand[SIGINT].sa_flags);
    assert_eq(0ULL, (uint64_t)g_task.sighand[SIGINT].sa_mask);
    assert_null(g_task.sighand[SIGINT].sa_restorer);

    assert_true(g_task.sighand[SIGPIPE].sa_handler == SIG_IGN);
    assert_eq(0ULL, g_task.sighand[SIGPIPE].sa_flags);
    assert_eq(0ULL, (uint64_t)g_task.sighand[SIGPIPE].sa_mask);
    assert_null(g_task.sighand[SIGPIPE].sa_restorer);

    assert_true(g_task.sighand[SIGTERM].sa_handler == SIG_DFL);

    mm_put(g_task.mm);
    g_task.mm = NULL;
}

void sched_exec_drain_siblings(task_t *leader) { (void)leader; }

HOST_CASE(sched_exec, test_mm_refcount_irq_enabled_entry, NULL, test_mm_refcount_irq_enabled_entry, NULL);
HOST_CASE(sched_exec, test_mm_refcount_irq_disabled_entry, NULL, test_mm_refcount_irq_disabled_entry, NULL);
HOST_CASE(sched_exec, test_mm_put_null_and_private_default_free, NULL, test_mm_put_null_and_private_default_free, NULL);
HOST_CASE(sched_exec, test_sched_exec_success_and_reader_pin, NULL, test_sched_exec_success_and_reader_pin, NULL);
HOST_CASE(sched_exec, test_sched_exec_no_reader_initial_and_exit_coexist, NULL, test_sched_exec_no_reader_initial_and_exit_coexist, NULL);
HOST_CASE(sched_exec, test_sched_exec_errors_preserve_state, NULL, test_sched_exec_errors_preserve_state, NULL);
HOST_CASE(sched_exec, test_sched_exec_comm_truncation_and_empty_basename, NULL, test_sched_exec_comm_truncation_and_empty_basename, NULL);
HOST_CASE(sched_exec, test_task_mm_get_by_pid_edge_cases, NULL, test_task_mm_get_by_pid_edge_cases, NULL);
HOST_CASE(sched_exec, test_sched_exec_resets_caught_signals_preserves_sig_ign, NULL, test_sched_exec_resets_caught_signals_preserves_sig_ign, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
