/* @os01-test
 * id: test_sched_cpumask
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: sched-cpumask
 * scenarios: [sched.cpumask.task]
 */
#include "test_framework.h"
#include "../mock/switch_complete_test_runtime.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>

#include <lib/cpumask.h>
#include <arch/smp.h>

static thread_t init_thread;
int64_t user_init_pid = 1;
int g_log_level = 6;
void _log_err_impl(const char *f, ...) { (void)f; }
void arch_sched_notify_remote(unsigned cpu) { (void)cpu; }
void sched_free_reaped_task(task_t *child);
void dequeue_task(task_t *task, percpu_t *rq) { (void)task; (void)rq; }
rbtree_node_t *rbtree_last(rbtree_root_t *root) { (void)root; return NULL; }
rbtree_node_t *rbtree_prev(rbtree_node_t *node) { (void)node; return NULL; }

static int dummy_prepare(task_t *tsk, void *arg)
{
    (void)tsk;
    (void)arg;
    return 0;
}

static void setup_env(uint32_t ncpus)
{
    switch_tail_reset();
    assert_eq(0, mock_set_num_cpus(ncpus));
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
    init_task_union.task.thread = &init_thread;
    init_task_union.task.cpu = 0;
    init_task_union.task.pid = 0;
    init_task_union.task.pgrp = 1;
    init_task_union.task.session = 1;
    switch_tail_current = &init_task_union.task;
}

static void test_task_struct_size_and_bsp_early_mask(void)
{
    assert_eq((long)sizeof(cpumask_t), (long)sizeof(((task_t *)0)->allowed_cpus));
    assert_true(sizeof(((task_t *)0)->allowed_cpus) <= 16u);

    setup_env(1);
    assert_true(init_task_union.task.allowed_cpus.bits != NULL);
    assert_true(cpumask_test(0, &init_task_union.task.allowed_cpus));

    uint64_t *early_ptr = init_task_union.task.allowed_cpus.bits;
    assert_eq(0, sched_init_bsp_cpumask(65));
    num_cpus = 65;

    assert_true(init_task_union.task.allowed_cpus.bits != NULL);
    assert_true(init_task_union.task.allowed_cpus.bits != early_ptr);
    assert_eq(65, (long)cpumask_capacity(&init_task_union.task.allowed_cpus));
    assert_true(cpumask_test(0, &init_task_union.task.allowed_cpus));
    assert_false(cpumask_test(64, &init_task_union.task.allowed_cpus));

    uint64_t *full_ptr = init_task_union.task.allowed_cpus.bits;
    sched_boot_publish_idle();
    assert_true(init_task_union.task.allowed_cpus.bits == full_ptr);
    assert_true(cpumask_test(0, &init_task_union.task.allowed_cpus));
}

static void test_alloc_oom_rollback_and_reap_free(void)
{
    setup_env(65);
    assert_eq(0, sched_init_bsp_cpumask(65));
    percpu_data[64].online = 1;
    percpu_data[64].scheduler_ok = 1;

    cpumask_t allowed = {0};
    assert_eq(0, cpumask_alloc(&allowed));
    cpumask_set_all(&allowed);

    /* Fail the cpumask allocation inside sched_alloc_and_publish_task */
    task_t *out_tsk = NULL;
    int out_pid = -1;
    size_t live_before = mock_kmalloc_live_bytes;
    mock_kmalloc_fail_at = mock_kmalloc_calls + 3; /* 1: task_union, 2: thd, 3: allowed_cpus.bits */
    int rc = sched_alloc_and_publish_task(0, &allowed, PF_KTHREAD, "oom-mask",
                                          dummy_prepare, NULL, NULL, NULL,
                                          &out_tsk, &out_pid);
    assert_eq(-ENOMEM, rc);
    assert_true(out_tsk == NULL);
    assert_eq((long)live_before, (long)mock_kmalloc_live_bytes);

    /* Succeed and then free via sched_free_reaped_task */
    mock_kmalloc_fail_at = 0;
    rc = sched_alloc_and_publish_task(64, &allowed, PF_KTHREAD, "ok-64",
                                      dummy_prepare, NULL, NULL, NULL,
                                      &out_tsk, &out_pid);
    assert_eq(0, rc);
    assert_true(out_tsk != NULL);
    assert_true(out_tsk->allowed_cpus.bits != NULL);
    assert_true(out_tsk->allowed_cpus.bits != allowed.bits);
    assert_true(cpumask_test(64, &out_tsk->allowed_cpus));

    list_del(&out_tsk->list);
    sched_free_reaped_task(out_tsk);
    assert_true(out_tsk->allowed_cpus.bits == NULL);
    cpumask_free(&allowed);
}

static void test_pick_cpu_64(void)
{
    setup_env(65);
    percpu_data[64].online = 1;
    percpu_data[64].scheduler_ok = 1;

    cpumask_t allowed = {0};
    assert_eq(0, cpumask_alloc(&allowed));
    cpumask_set(64, &allowed);

    unsigned picked = sched_pick_cpu_mask(&allowed);
    assert_eq(64, (long)picked);
    cpumask_free(&allowed);
}

static void test_notify_remote_cpu_64(void)
{
    /* P3 (remove-nr-cpus): the x86 normal user-creation path publishes
     * its remote wake through sched_notify_remote_cpu() — a ready
     * CPU 64 (the high word of the dynamic mask) must be admitted,
     * and an out-of-topology target must be refused. */
    setup_env(65);
    percpu_data[64].online = 1;
    percpu_data[64].scheduler_ok = 1;

    sched_notify_remote_cpu(64);
    assert_eq(1, (long)percpu_data[64].need_resched);
    assert_eq(0, (long)percpu_data[0].need_resched);

    sched_notify_remote_cpu(65);
    assert_eq(0, (long)percpu_data[65].need_resched);
}

static void test_pick_cpu_128(void)
{
    setup_env(128);
    assert_eq(0, sched_init_bsp_cpumask(128));
    percpu_data[127].online = 1;
    percpu_data[127].scheduler_ok = 1;

    cpumask_t allowed = {0};
    assert_eq(0, cpumask_alloc(&allowed));
    cpumask_set(127, &allowed);

    unsigned picked = sched_pick_cpu_mask(&allowed);
    assert_eq(127, (long)picked);

    sched_notify_remote_cpu(127);
    assert_eq(1, (long)percpu_data[127].need_resched);
    assert_eq(0, (long)percpu_data[0].need_resched);

    sched_notify_remote_cpu(128);
    assert_eq(0, (long)percpu_data[128].need_resched);
    cpumask_free(&allowed);
}

static void test_smp_boot_status_has_cpumask_online_mask(void)
{
    struct arch_smp_boot_status st;
    memset(&st, 0, sizeof(st));
    assert_eq((long)sizeof(cpumask_t), (long)sizeof(st.online_mask));
}

int main(void)
{
    TEST_SUITE("sched cpumask test_sched_cpumask");

    test_task_struct_size_and_bsp_early_mask();
    test_alloc_oom_rollback_and_reap_free();
    test_pick_cpu_64();
    test_notify_remote_cpu_64();
    test_pick_cpu_128();
    test_smp_boot_status_has_cpumask_online_mask();

    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
