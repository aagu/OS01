/* @os01-test
 * id: test_switch_complete
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: switch-complete
 * scenarios: [sched.switch.reclaim_ownership]
 */
/* test_switch_complete.c — common switch tail task_switch_complete()
 * (aarch64 EL1 scheduler plan Phase 1, Task 2).
 *
 * The REAL kernel/sched/kthread.c is host-compiled via
 * switch_complete_test_runtime.h (spy task_finish_switch / kfree and a
 * test-controlled current); everything asserted here runs against that
 * production object.  No test-local reimplementation of the tail exists.
 *
 * The bug this suite pins (spec §8.3 / plan Review Focus 1): reading
 * prev->thread / prev->fpu_save / prev->stack_alloc_base AFTER
 * task_finish_switch(prev) clears on_cpu is a read-after-free — a waiter
 * may free prev in that window.  The spy task_finish_switch poisons those
 * fields, so any late read frees a detectable sentinel pointer.
 *
 * Cases:
 *   1. self-reap: finish called once; exactly thread, fpu and raw stack
 *      freed, with the PRE-poison pointers (capture-before-finish proof)
 *      and in that order (raw stack last, spec §8.3), after finish;
 *   2. non-self-reap: finish called, nothing freed;
 *   3. actual_prev == current: neither finish nor free, even with
 *      PF_SELF_REAP set (never finish/free our own stack);
 *   4. self-reap with thread == NULL: only the non-NULL objects freed.
 */

#include "test_framework.h"
#include <errno.h>
/* Included explicitly because the test TU does not preinclude it; the
 * production TU gets it via -include on the Makefile rule (pattern of
 * test_monitor_accounting.c). */
#include "../mock/switch_complete_test_runtime.h"

static thread_t thd_obj;
static char fpu_buf[64] __attribute__((aligned(16)));
static char stk_buf[4096];
static task_t prev_task;

/* Control + spy state, task_finish_switch / kmalloc / kfree and
 * switch_tail_reset() moved into ../mock/switch_complete_test_runtime.h
 * (Phase 2, Task 1): the REAL kernel/sched/kthread.c now also carries the
 * kthread_alloc_and_publish() constructor, so the mock must provide the
 * whole constructor surface in every test TU that links the production
 * object — this file keeps only its local fixtures.
 */

/* ── Case 1: self-reap captures before finish, frees after ── */
static void suite_self_reap_capture(void)
{
    TEST_SUITE("self-reap capture-before-finish");
    switch_tail_reset();
    prev_task.flags = PF_SELF_REAP;
    prev_task.thread = &thd_obj;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = stk_buf;
    mock_poison_prev_on_rq_unlock = &prev_task;

    task_switch_complete(&prev_task);

    /* finish ran exactly once, on prev */
    assert_eq(1, spy_finish_calls);
    assert_true(spy_finish_last == &prev_task);

    /* exactly the three objects freed */
    assert_eq(3, spy_kfree_calls);

    /* THE ordering proof: the freed pointers are the PRE-poison values.
     * A tail that read prev->thread/fpu_save/stack_alloc_base after
     * task_finish_switch would hand kfree the poison sentinels. */
    assert_true((void *)spy_kfreed[0] == (void *)&thd_obj);
    assert_true(spy_kfreed[1] == (void *)fpu_buf);
    assert_true(spy_kfreed[2] == (void *)stk_buf);
    assert_true(spy_kfreed[0] != (void *)SWITCH_TAIL_POISON_THREAD);
    assert_true(spy_kfreed[1] != SWITCH_TAIL_POISON_FPU);
    assert_true(spy_kfreed[2] != SWITCH_TAIL_POISON_STACK);

    /* freed in ownership order, raw stack LAST (spec §8.3) */
    assert_true((void *)spy_kfreed[0] == (void *)&thd_obj);
    assert_true((void *)spy_kfreed[2] == (void *)stk_buf);

    /* every free happened after the finish publish */
    assert_true(spy_seq_finish < spy_seq_kfree[0]);
    assert_true(spy_seq_finish < spy_seq_kfree[2]);
}

/* ── Case 2: non-self-reap finishes but frees nothing ── */
static void suite_non_self_reap(void)
{
    TEST_SUITE("non-self-reap frees nothing");
    switch_tail_reset();
    prev_task.flags = 0; /* e.g. a plain PF_KTHREAD without SELF_REAP */
    prev_task.thread = &thd_obj;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = stk_buf;
    mock_poison_prev_on_rq_unlock = &prev_task;

    task_switch_complete(&prev_task);

    assert_eq(1, spy_finish_calls);
    assert_true(spy_finish_last == &prev_task);
    assert_eq(0, spy_kfree_calls);
}

/* ── Case 3: self-switch is a no-op even with PF_SELF_REAP ── */
static void suite_self_switch_noop(void)
{
    TEST_SUITE("self-switch no-op");
    switch_tail_reset();
    prev_task.flags = PF_SELF_REAP;
    prev_task.thread = &thd_obj;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = stk_buf;
    switch_tail_current = &prev_task; /* actual_prev == current */

    task_switch_complete(&prev_task);

    assert_eq(0, spy_finish_calls);
    assert_eq(0, spy_kfree_calls);
}

/* ── Case 4: self-reap with a NULL member frees only what exists ── */
static void suite_self_reap_null_thread(void)
{
    TEST_SUITE("self-reap null member");
    switch_tail_reset();
    prev_task.flags = PF_SELF_REAP;
    prev_task.thread = NULL;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = stk_buf;
    mock_poison_prev_on_rq_unlock = &prev_task;

    task_switch_complete(&prev_task);

    assert_eq(1, spy_finish_calls);
    assert_eq(2, spy_kfree_calls);
    assert_true(spy_kfreed[0] == (void *)fpu_buf);
    assert_true(spy_kfreed[1] == (void *)stk_buf);
}

static void suite_kthread_yield_irq_restore(void)
{
    TEST_SUITE("kthread_yield restores caller IRQ state");
    mock_irq_state = 0;
    mock_schedule_calls = 0;
    mock_irq_restore_calls = 0;
    mock_restore_after_schedule = 0;
    kthread_yield();
    assert_eq(1, mock_schedule_calls);
    assert_eq(1, mock_irq_restore_calls);
    assert_eq(1, mock_restore_after_schedule);
    assert_eq(0, mock_irq_state);

    mock_irq_state = 1;
    mock_schedule_calls = 0;
    mock_irq_restore_calls = 0;
    mock_restore_after_schedule = 0;
    kthread_yield();
    assert_eq(1, mock_schedule_calls);
    assert_eq(1, mock_irq_restore_calls);
    assert_eq(1, mock_restore_after_schedule);
    assert_eq(1, mock_irq_state);
}

/* ── Case 5: the PF_SELF_REAP stack-reclaim counter ────────────
 *
 * The counter is the measurement the kernel selftest
 * (kernel/selftest/test_kthread_self_reap.c) relies on: it counts the
 * stacks THIS path reclaimed, so an unrelated 64 KiB allocation (a
 * user-space exec/fork racing the selftest) cannot make it look like
 * a leak.  The three properties pinned here are exactly the ones the
 * selftest depends on:
 *   a. an unrelated allocation/free of the same slab size does not
 *      move the counter;
 *   b. a switch that is NOT self-reap does not move it;
 *   c. a self-reap switch that frees a stack moves it by exactly one. */
static void suite_self_reap_stack_counter(void)
{
    TEST_SUITE("self-reap stack counter");
    switch_tail_reset();

    uint64_t before = sched_self_reap_stack_count();

    /* (a) noise from an unrelated 64 KiB allocation — the exact
     * interference that made the CI selftest report a phantom leak. */
    void *noise = kmalloc(65536);
    assert_not_null(noise);
    kfree(noise);
    assert_true(sched_self_reap_stack_count() == before);

    /* (b) a plain switch reclaims nothing. */
    prev_task.flags = 0;
    prev_task.thread = &thd_obj;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = stk_buf;
    mock_poison_prev_on_rq_unlock = &prev_task;
    task_switch_complete(&prev_task);
    assert_true(sched_self_reap_stack_count() == before);

    /* (c) a self-reap switch that frees a stack counts exactly one. */
    prev_task.flags = PF_SELF_REAP;
    prev_task.thread = &thd_obj;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = stk_buf;
    mock_poison_prev_on_rq_unlock = &prev_task;
    task_switch_complete(&prev_task);
    assert_true(sched_self_reap_stack_count() == before + 1);

    /* A self-reap switch WITHOUT a stack frees no stack, so it must
     * not bump the counter either. */
    prev_task.flags = PF_SELF_REAP;
    prev_task.thread = &thd_obj;
    prev_task.fpu_save = fpu_buf;
    prev_task.stack_alloc_base = NULL;
    mock_poison_prev_on_rq_unlock = &prev_task;
    task_switch_complete(&prev_task);
    assert_true(sched_self_reap_stack_count() == before + 1);
}

static task_t g_idle_task;
static task_t g_init_task;
static task_t g_parent_task;
static task_t g_child_task;
static list_t g_parent_reap_head;

static int g_wait_cb_calls;
static bool g_wait_cb_tl_held;
static int g_wait_cb_rq_held;
static uint64_t g_wait_cb_signal;
static uint32_t g_wait_cb_child_on_cpu;
static task_t *g_watched_child;

static void reparent_parent_before_tail_finish(void)
{
    task_publish_process_exit(&g_parent_task, 0, &g_parent_reap_head);
    mock_poison_prev_on_rq_unlock = &g_child_task;
}

static void reparent_parent_only_before_tail_finish(void)
{
    task_publish_process_exit(&g_parent_task, 0, &g_parent_reap_head);
}

static bool init_wait_check_cb(task_t *waiter)
{
    g_wait_cb_calls++;
    g_wait_cb_tl_held = mock_task_list_lock_held;
    g_wait_cb_rq_held = mock_rq_lock_held_count;
    g_wait_cb_signal = (uint64_t)__atomic_load_n(&waiter->signal, __ATOMIC_ACQUIRE);
    g_wait_cb_child_on_cpu = g_watched_child
        ? __atomic_load_n(&g_watched_child->on_cpu, __ATOMIC_ACQUIRE)
        : 99u;
    return g_watched_child &&
           g_watched_child->state == TASK_ZOMBIE &&
           g_wait_cb_child_on_cpu == 0;
}

static bool unrelated_false_cb(task_t *waiter)
{
    (void)waiter;
    return false;
}

static bool task_on_global_list(const task_t *target)
{
    list_t *pos = init_task_union.task.list.next;
    while (pos && pos != &init_task_union.task.list) {
        if ((task_t *)((char *)pos - __builtin_offsetof(task_t, list)) == target)
            return true;
        pos = pos->next;
    }
    return false;
}

static void init_proc_task(task_t *t, int64_t pid, task_t *parent,
                           thread_t *thd, void *fpu, void *stk)
{
    memset(t, 0, sizeof(*t));
    list_init(&t->list);
    t->pid = pid;
    t->flags = PF_PROCESS;
    t->state = TASK_RUNNING;
    t->parent = parent;
    t->cpu = 0;
    t->allowed_cpus.bits = &sched_bsp_early_cpumask_word;
    t->on_cpu = 1;
    t->thread = thd;
    t->fpu_save = fpu;
    t->stack_alloc_base = stk;
}

static void reset_wait_cb_spy(task_t *watched)
{
    g_wait_cb_calls = 0;
    g_wait_cb_tl_held = false;
    g_wait_cb_rq_held = -1;
    g_wait_cb_signal = 0;
    g_wait_cb_child_on_cpu = 99u;
    g_watched_child = watched;
    mock_enqueue_calls = 0;
}

static void setup_idle_fixture(void)
{
    switch_tail_reset();
    memset(&g_idle_task, 0, sizeof(g_idle_task));
    g_idle_task.pid = 0;
    g_idle_task.flags = PF_KTHREAD;
    g_idle_task.state = TASK_RUNNING;
    g_idle_task.allowed_cpus.bits = &sched_bsp_early_cpumask_word;
    percpu_data[0].idle = &g_idle_task;
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
    mock_sched_this_cpu = &percpu_data[0];
}

static void suite_orphan_exit_handoff(void)
{
    TEST_SUITE("orphan exit handoff without init (3 interleavings)");

    /* (1) Parent reparents first; arriving child publishes ZOMBIE and self-reaps. */
    setup_idle_fixture();
    uint64_t self_reap_before = sched_self_reap_stack_count();
    init_proc_task(&g_parent_task, 10, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 11, &g_parent_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_parent_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);

    list_t child_reap_head;
    list_init(&g_parent_reap_head);
    list_init(&child_reap_head);

    task_publish_process_exit(&g_parent_task, 0, &g_parent_reap_head);
    assert_true(list_is_empty(&g_parent_reap_head));
    assert_true(g_child_task.parent == &g_idle_task);

    task_publish_process_exit(&g_child_task, 42, &child_reap_head);
    assert_true(list_is_empty(&child_reap_head));
    assert_true(g_child_task.state == TASK_ZOMBIE);
    assert_true((g_child_task.flags & PF_SELF_REAP) != 0);

    mock_poison_prev_on_rq_unlock = &g_child_task;
    task_switch_complete(&g_child_task);
    assert_eq(1, spy_finish_calls);
    assert_eq(3, spy_kfree_calls);
    assert_true((void *)spy_kfreed[0] == (void *)&thd_obj);
    assert_true(spy_kfreed[1] == (void *)fpu_buf);
    assert_true(spy_kfreed[2] == (void *)stk_buf);
    assert_true(spy_kfreed[0] != (void *)SWITCH_TAIL_POISON_THREAD);
    assert_true(sched_self_reap_stack_count() == self_reap_before + 1);
    list_init(&init_task_union.task.list);

    /* (2) Child publishes ZOMBIE first; parent reparenting happens before
     * child switch tail clears on_cpu — final reap belongs only to tail. */
    setup_idle_fixture();
    self_reap_before = sched_self_reap_stack_count();
    init_proc_task(&g_parent_task, 20, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 21, &g_parent_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_parent_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);

    list_init(&g_parent_reap_head);
    list_init(&child_reap_head);

    task_publish_process_exit(&g_child_task, 43, &child_reap_head);
    assert_true(list_is_empty(&child_reap_head));
    assert_true(g_child_task.state == TASK_ZOMBIE);
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);

    mock_on_before_task_list_lock = reparent_parent_before_tail_finish;
    task_switch_complete(&g_child_task);

    assert_true(list_is_empty(&g_parent_reap_head));
    assert_eq(1, spy_finish_calls);
    assert_eq(3, spy_kfree_calls);
    assert_true((void *)spy_kfreed[0] == (void *)&thd_obj);
    assert_true(spy_kfreed[1] == (void *)fpu_buf);
    assert_true(spy_kfreed[2] == (void *)stk_buf);
    assert_true(spy_kfreed[0] != (void *)SWITCH_TAIL_POISON_THREAD);
    assert_true(sched_self_reap_stack_count() == self_reap_before + 1);
    list_init(&init_task_union.task.list);

    /* (3) Child switch tail finishes first (on_cpu == 0, non-self-reap),
     * then parent exits and collects orphan zombie onto parent reap_head. */
    setup_idle_fixture();
    self_reap_before = sched_self_reap_stack_count();
    init_proc_task(&g_parent_task, 30, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 31, &g_parent_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_parent_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);

    list_init(&g_parent_reap_head);
    list_init(&child_reap_head);

    task_publish_process_exit(&g_child_task, 44, &child_reap_head);
    task_switch_complete(&g_child_task);
    assert_eq(0, spy_kfree_calls);
    assert_eq(0, (int)g_child_task.on_cpu);
    assert_true(sched_self_reap_stack_count() == self_reap_before);

    task_publish_process_exit(&g_parent_task, 0, &g_parent_reap_head);
    assert_false(list_is_empty(&g_parent_reap_head));
    assert_true(g_parent_reap_head.next == &g_child_task.list);
    assert_true(g_child_task.list.next == &g_parent_reap_head);
    assert_false(task_on_global_list(&g_child_task));
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);
    assert_true(sched_self_reap_stack_count() == self_reap_before);
    assert_eq(0, spy_kfree_calls);

    /* Caller drains reap_head outside lock via sched_free_reaped_task(). */
    while (g_parent_reap_head.next != &g_parent_reap_head) {
        list_t *n = g_parent_reap_head.next;
        list_del(n);
        task_t *orphan = (task_t *)((char *)n - __builtin_offsetof(task_t, list));
        sched_free_reaped_task(orphan);
    }
    assert_eq(3, spy_kfree_calls);
    assert_true((void *)spy_kfreed[0] == (void *)&thd_obj);
    assert_true(spy_kfreed[1] == (void *)fpu_buf);
    assert_true(spy_kfreed[2] == (void *)stk_buf);
    assert_true(sched_self_reap_stack_count() == self_reap_before);
    list_init(&init_task_union.task.list);
}

static void suite_orphan_exit_handoff_with_init(void)
{
    TEST_SUITE("orphan exit handoff with registered user init (3 interleavings)");

    /* (1) Parent exits first; child stays on global list, notifies init on tail finish. */
    setup_idle_fixture();
    uint64_t self_reap_before = sched_self_reap_stack_count();
    init_proc_task(&g_init_task, 1, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_parent_task, 40, &g_init_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 41, &g_parent_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_init_task.list);
    list_add_to_before(&init_task_union.task.list, &g_parent_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);
    assert_eq(0, sched_boot_register_user_init(1));

    g_init_task.state = TASK_INTERRUPTIBLE;
    g_init_task.on_cpu = 0;
    g_init_task.blocker.type = BLOCKER_WAITPID;
    g_init_task.blocker.check = init_wait_check_cb;
    reset_wait_cb_spy(&g_child_task);

    list_t child_reap_head;
    list_init(&g_parent_reap_head);
    list_init(&child_reap_head);

    task_publish_process_exit(&g_parent_task, 0, &g_parent_reap_head);
    assert_true(list_is_empty(&g_parent_reap_head));
    assert_true(g_child_task.parent == &g_init_task);
    assert_eq(0, g_wait_cb_calls);

    task_publish_process_exit(&g_child_task, 51, &child_reap_head);
    assert_true(list_is_empty(&child_reap_head));
    assert_true(task_on_global_list(&g_child_task));
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);
    assert_eq(0, g_wait_cb_calls); /* still on_cpu == 1; do not notify before reapable */

    task_switch_complete(&g_child_task);
    assert_eq(1, g_wait_cb_calls);
    assert_true(g_wait_cb_tl_held);
    assert_eq(0, g_wait_cb_rq_held);
    assert_eq(0, (int)g_wait_cb_child_on_cpu);
    assert_true((g_wait_cb_signal & (1ULL << (SIGCHLD - 1))) != 0);
    assert_eq(1, mock_enqueue_calls);
    assert_eq(TASK_RUNNING, (int)g_init_task.state);
    assert_eq(BLOCKER_NONE, g_init_task.blocker.type);
    assert_eq(0, spy_kfree_calls);
    assert_true(sched_self_reap_stack_count() == self_reap_before);
    list_init(&init_task_union.task.list);

    /* (2) Child publishes ZOMBIE first (parent alive); parent exits while child
     * still has on_cpu == 1; init is notified ONLY once child tail clears on_cpu. */
    setup_idle_fixture();
    self_reap_before = sched_self_reap_stack_count();
    init_proc_task(&g_init_task, 1, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_parent_task, 50, &g_init_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 51, &g_parent_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_init_task.list);
    list_add_to_before(&init_task_union.task.list, &g_parent_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);
    assert_eq(0, sched_boot_register_user_init(1));

    g_parent_task.state = TASK_INTERRUPTIBLE;
    g_parent_task.signal = 0;
    g_parent_task.blocker.type = BLOCKER_WAITPID;
    g_parent_task.blocker.check = unrelated_false_cb;

    g_init_task.state = TASK_INTERRUPTIBLE;
    g_init_task.on_cpu = 0;
    g_init_task.blocker.type = BLOCKER_WAITPID;
    g_init_task.blocker.check = init_wait_check_cb;
    reset_wait_cb_spy(&g_child_task);

    list_init(&g_parent_reap_head);
    list_init(&child_reap_head);

    task_publish_process_exit(&g_child_task, 52, &child_reap_head);
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);
    assert_eq(0, g_wait_cb_calls);

    mock_on_before_task_list_lock = reparent_parent_only_before_tail_finish;
    task_switch_complete(&g_child_task);

    assert_true(g_child_task.parent == &g_init_task);
    assert_true(task_on_global_list(&g_child_task));
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);
    assert_true(list_is_empty(&g_parent_reap_head));
    assert_eq(1, g_wait_cb_calls);
    assert_true(g_wait_cb_tl_held);
    assert_eq(0, g_wait_cb_rq_held);
    assert_true((g_wait_cb_signal & (1ULL << (SIGCHLD - 1))) != 0);
    assert_eq(1, mock_enqueue_calls);
    assert_eq(BLOCKER_WAITPID, g_parent_task.blocker.type);
    assert_true((g_parent_task.signal & (1ULL << (SIGCHLD - 1))) == 0);
    assert_eq(0, spy_kfree_calls);
    assert_true(sched_self_reap_stack_count() == self_reap_before);
    list_init(&init_task_union.task.list);

    /* (3) Child tail finishes first (on_cpu == 0), then parent exits:
     * init adopts off-CPU zombie onto list (not reap_head) and gets SIGCHLD + wake. */
    setup_idle_fixture();
    self_reap_before = sched_self_reap_stack_count();
    init_proc_task(&g_init_task, 1, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_parent_task, 60, &g_init_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 61, &g_parent_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_init_task.list);
    list_add_to_before(&init_task_union.task.list, &g_parent_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);
    assert_eq(0, sched_boot_register_user_init(1));

    g_parent_task.state = TASK_INTERRUPTIBLE;
    g_parent_task.signal = 0;
    g_parent_task.blocker.type = BLOCKER_WAITPID;
    g_parent_task.blocker.check = unrelated_false_cb;

    g_init_task.state = TASK_INTERRUPTIBLE;
    g_init_task.on_cpu = 0;
    g_init_task.blocker.type = BLOCKER_WAITPID;
    g_init_task.blocker.check = init_wait_check_cb;
    reset_wait_cb_spy(&g_child_task);

    list_init(&g_parent_reap_head);
    list_init(&child_reap_head);

    task_publish_process_exit(&g_child_task, 53, &child_reap_head);
    task_switch_complete(&g_child_task);
    assert_eq(0, (int)g_child_task.on_cpu);
    assert_eq(0, g_wait_cb_calls); /* init was NOT parent yet */
    assert_eq(BLOCKER_WAITPID, g_parent_task.blocker.type); /* unrelated false cb preserved */
    assert_true((g_parent_task.signal & (1ULL << (SIGCHLD - 1))) != 0);

    g_parent_task.signal = 0;
    task_publish_process_exit(&g_parent_task, 0, &g_parent_reap_head);
    assert_true(list_is_empty(&g_parent_reap_head));
    assert_true(task_on_global_list(&g_child_task));
    assert_true(g_child_task.parent == &g_init_task);
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);
    assert_eq(1, g_wait_cb_calls);
    assert_true(g_wait_cb_tl_held);
    assert_eq(0, g_wait_cb_rq_held);
    assert_true((g_wait_cb_signal & (1ULL << (SIGCHLD - 1))) != 0);
    assert_eq(1, mock_enqueue_calls);
    assert_eq(TASK_RUNNING, (int)g_init_task.state);
    assert_eq(BLOCKER_NONE, g_init_task.blocker.type);
    assert_eq(BLOCKER_WAITPID, g_parent_task.blocker.type);
    assert_true((g_parent_task.signal & (1ULL << (SIGCHLD - 1))) == 0);
    assert_eq(0, spy_kfree_calls);
    assert_true(sched_self_reap_stack_count() == self_reap_before);
    list_init(&init_task_union.task.list);
}

static void suite_idle_kernel_wait_policy(void)
{
    TEST_SUITE("BSP idle child PF_KERNEL_WAIT vs plain self-reap");

    /* Plain idle child: no PF_KERNEL_WAIT -> self-reap even when init exists. */
    setup_idle_fixture();
    init_proc_task(&g_init_task, 1, &g_idle_task, NULL, NULL, NULL);
    init_proc_task(&g_child_task, 70, &g_idle_task, &thd_obj, fpu_buf, stk_buf);
    list_add_to_before(&init_task_union.task.list, &g_init_task.list);
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);
    assert_eq(0, sched_boot_register_user_init(1));

    list_t reap;
    list_init(&reap);
    task_publish_process_exit(&g_child_task, 7, &reap);
    assert_true((g_child_task.flags & PF_SELF_REAP) != 0);
    assert_false(task_on_global_list(&g_child_task));
    mock_poison_prev_on_rq_unlock = &g_child_task;
    task_switch_complete(&g_child_task);
    assert_eq(3, spy_kfree_calls);
    list_init(&init_task_union.task.list);

    /* Waitable idle selftest child: PF_KERNEL_WAIT -> stays reapable, never signals idle. */
    setup_idle_fixture();
    g_idle_task.state = TASK_INTERRUPTIBLE;
    g_idle_task.signal = 0;
    g_idle_task.blocker.type = BLOCKER_WAITPID;
    g_idle_task.blocker.check = init_wait_check_cb;
    init_proc_task(&g_child_task, 71, &g_idle_task, &thd_obj, fpu_buf, stk_buf);
    g_child_task.flags |= PF_KERNEL_WAIT;
    list_add_to_before(&init_task_union.task.list, &g_child_task.list);
    reset_wait_cb_spy(&g_child_task);

    list_init(&reap);
    task_publish_process_exit(&g_child_task, 8, &reap);
    assert_true((g_child_task.flags & PF_SELF_REAP) == 0);
    assert_true(task_on_global_list(&g_child_task));
    task_switch_complete(&g_child_task);
    assert_eq(0, (int)g_child_task.on_cpu);
    assert_eq(0, spy_kfree_calls);
    assert_eq(0, g_wait_cb_calls);
    assert_eq(0, mock_enqueue_calls);
    assert_eq(0ULL, (uint64_t)g_idle_task.signal);
    list_init(&init_task_union.task.list);
}

static void suite_register_user_init(void)
{
    TEST_SUITE("sched_boot_register_user_init validation and idempotency");

    /* 1. Missing PID 1 -> -ESRCH */
    setup_idle_fixture();
    assert_eq(-ESRCH, sched_boot_register_user_init(1));
    assert_null(user_init_task);
    assert_eq(0, (int)user_init_pid);

    /* 2. Invalid PID != 1 -> -EINVAL */
    assert_eq(-EINVAL, sched_boot_register_user_init(0));
    assert_eq(-EINVAL, sched_boot_register_user_init(-1));
    assert_eq(-EINVAL, sched_boot_register_user_init(2));
    assert_null(user_init_task);
    assert_eq(0, (int)user_init_pid);

    /* 3. PID 1 exists as kthread (missing PF_PROCESS) -> -EINVAL */
    init_proc_task(&g_init_task, 1, &g_idle_task, NULL, NULL, NULL);
    g_init_task.flags = PF_KTHREAD;
    list_add_to_before(&init_task_union.task.list, &g_init_task.list);
    assert_eq(-EINVAL, sched_boot_register_user_init(1));
    assert_null(user_init_task);
    assert_eq(0, (int)user_init_pid);

    /* 4. PID 1 is PF_PROCESS -> succeeds, and re-registering same task is idempotent */
    g_init_task.flags = PF_PROCESS;
    assert_eq(0, sched_boot_register_user_init(1));
    assert_true(user_init_task == &g_init_task);
    assert_eq(1, (int)user_init_pid);
    assert_eq(0, sched_boot_register_user_init(1));
    assert_true(user_init_task == &g_init_task);
    assert_eq(1, (int)user_init_pid);
    list_init(&init_task_union.task.list);
}

HOST_CASE(switch_complete, suite_self_reap_capture, NULL, suite_self_reap_capture, NULL);
HOST_CASE(switch_complete, suite_non_self_reap, NULL, suite_non_self_reap, NULL);
HOST_CASE(switch_complete, suite_self_switch_noop, NULL, suite_self_switch_noop, NULL);
HOST_CASE(switch_complete, suite_self_reap_null_thread, NULL, suite_self_reap_null_thread, NULL);
HOST_CASE(switch_complete, suite_self_reap_stack_counter, NULL, suite_self_reap_stack_counter, NULL);
HOST_CASE(switch_complete, suite_kthread_yield_irq_restore, NULL, suite_kthread_yield_irq_restore, NULL);
HOST_CASE(switch_complete, suite_orphan_exit_handoff, NULL, suite_orphan_exit_handoff, NULL);
HOST_CASE(switch_complete, suite_orphan_exit_handoff_with_init, NULL, suite_orphan_exit_handoff_with_init, NULL);
HOST_CASE(switch_complete, suite_idle_kernel_wait_policy, NULL, suite_idle_kernel_wait_policy, NULL);
HOST_CASE(switch_complete, suite_register_user_init, NULL, suite_register_user_init, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
