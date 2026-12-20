/* @os01-test
 * id: test_cpumask_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: sched-cpumask
 * scenarios: [sched.cpumask.basic, sched.cpumask.task]
 */
/* Aggregated dynamic cpumask & sched cpumask host suite (12 cases). */
#include "test_framework.h"
#include "../mock/switch_complete_test_runtime.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <lib/cpumask.h>
#include <arch/smp.h>

static void cpumask_reset_env(uint32_t ncpus)
{
    switch_tail_reset();
    assert_eq(0, mock_set_num_cpus(ncpus));
}

/* =========================================================================
 * Section 1: Dynamic cpumask_t unit tests (from test_cpumask.c)
 * ========================================================================= */
static void test_cpumask_set_all_and_tail_masking(void)
{
    const uint32_t counts[] = {1, 8, 64, 65, 128};
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        uint32_t n = counts[i];
        cpumask_reset_env(n);

        cpumask_t m = {0};
        assert_eq(0, cpumask_alloc(&m));
        assert_true(m.bits != NULL);
        assert_true(cpumask_empty(&m));

        cpumask_set_all(&m);
        assert_false(cpumask_empty(&m));

        for (uint32_t c = 0; c < n; c++) {
            assert_true(cpumask_test(c, &m));
        }

        if (n >= 64) {
            assert_true(cpumask_test(63, &m));
        }
        if (n >= 65) {
            assert_true(cpumask_test(64, &m));
        }
        if (n == 128) {
            assert_true(cpumask_test(127, &m));
        }

        /* Out-of-range bits must remain 0, including tail-word high bits */
        size_t nw = cpumask_word_count();
        uint32_t rem = n % 64U;
        uint64_t expected_tail = (rem == 0) ? ~0ULL : ((1ULL << rem) - 1ULL);
        assert_true(m.bits[nw - 1] == expected_tail);
        assert_false(cpumask_test(n, &m));
        assert_false(cpumask_test(n + 63, &m));

        cpumask_free(&m);
        assert_true(m.bits == NULL);
        assert_eq((long)mock_kmalloc_calls, (long)spy_kfree_calls);
    }
}

static void test_cpumask_set_clear_copy_equal_zero(void)
{
    cpumask_reset_env(65);
    cpumask_t a = {0}, b = {0};
    assert_eq(0, cpumask_alloc(&a));
    assert_eq(0, cpumask_alloc(&b));

    cpumask_set(0, &a);
    cpumask_set(64, &a);
    cpumask_set(65, &a);   /* out of range: ignored */
    cpumask_set(999, &a);  /* out of range: ignored */

    assert_true(cpumask_test(0, &a));
    assert_true(cpumask_test(64, &a));
    assert_false(cpumask_test(1, &a));
    assert_false(cpumask_test(65, &a));
    assert_false(cpumask_equal(&a, &b));

    cpumask_copy(&b, &a);
    assert_true(cpumask_equal(&a, &b));

    cpumask_clear(64, &b);
    cpumask_clear(65, &b); /* out of range: ignored */
    assert_false(cpumask_test(64, &b));
    assert_false(cpumask_equal(&a, &b));

    cpumask_zero(&a);
    assert_true(cpumask_empty(&a));

    cpumask_free(&a);
    cpumask_free(&b);
    assert_eq((long)mock_kmalloc_calls, (long)spy_kfree_calls);
}

static void test_cpumask_iteration_first_next_for_each(void)
{
    cpumask_reset_env(128);
    cpumask_t m = {0};
    assert_eq(0, cpumask_alloc(&m));

    assert_true(cpumask_first(&m) >= 128);

    const uint32_t expected[] = {0, 7, 63, 64, 65, 127};
    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        cpumask_set(expected[i], &m);
    }

    uint32_t seen[8];
    size_t idx = 0;
    uint32_t cpu;
    for_each_cpu(cpu, &m) {
        assert_true(idx < 8);
        seen[idx++] = cpu;
    }

    assert_eq((long)(sizeof(expected) / sizeof(expected[0])), (long)idx);
    for (size_t i = 0; i < idx; i++) {
        assert_eq((long)expected[i], (long)seen[i]);
    }

    assert_true(cpumask_next(127, &m) >= 128);
    assert_true(cpumask_next(200, &m) >= 128);

    cpumask_free(&m);
}

static void test_cpumask_boundary_and_oom(void)
{
    cpumask_reset_env(0);
    assert_eq(0, (long)cpumask_word_count_n(0));
    assert_eq(0, (long)cpumask_word_count());

    cpumask_t m = {0};
    assert_true(cpumask_alloc_n(&m, 0) < 0);
    assert_true(m.bits == NULL);
    cpumask_free(&m); /* safe on NULL */

    /* Large ncpus should not wrap word count */
    size_t large_words = cpumask_word_count_n(UINT32_MAX);
    assert_true(large_words == (((size_t)UINT32_MAX + 63ULL) / 64ULL));

    /* OOM path */
    cpumask_reset_env(65);
    mock_kmalloc_fail_at = mock_kmalloc_calls + 1;
    assert_eq(-ENOMEM, cpumask_alloc(&m));
    assert_true(m.bits == NULL);
}

static void test_mock_set_num_cpus_rejects_above_capacity(void)
{
    cpumask_reset_env(4);
    assert_eq(4, (long)num_cpus);

    /* Fail-closed: rejecting n > TEST_MAX_CPUS must not mutate num_cpus */
    assert_eq(-EINVAL, mock_set_num_cpus(TEST_MAX_CPUS + 1u));
    assert_eq(4, (long)num_cpus);

    assert_eq(-EINVAL, mock_set_num_cpus(UINT32_MAX));
    assert_eq(4, (long)num_cpus);

    /* Exact capacity and zero remain valid */
    assert_eq(0, mock_set_num_cpus(TEST_MAX_CPUS));
    assert_eq((long)TEST_MAX_CPUS, (long)num_cpus);

    assert_eq(0, mock_set_num_cpus(0u));
    assert_eq(0, (long)num_cpus);
}

static void test_cpumask_alloc_n_capacity_contract(void)
{
    /* Case 1: mask allocated smaller (8 CPUs) than global num_cpus (65) */
    cpumask_reset_env(65);
    cpumask_t small = {0};
    cpumask_t wide = {0};
    assert_eq(0, cpumask_alloc_n(&small, 8));
    assert_eq(0, cpumask_alloc(&wide));
    assert_eq(8, (long)cpumask_capacity(&small));
    assert_eq(65, (long)cpumask_capacity(&wide));

    /* Out-of-capacity bits on small mask must be ignored (no OOB access) */
    cpumask_set(64, &small);
    assert_false(cpumask_test(64, &small));
    assert_true(cpumask_empty(&small));

    /* set_all / for_each_cpu only touch [0, 8) */
    cpumask_set_all(&small);
    uint32_t cpu, count = 0;
    for_each_cpu(cpu, &small) {
        assert_true(cpu < 8u);
        count++;
    }
    assert_eq(8, (long)count);

    /* Copy small(8) -> wide(65) zeroes bits above 8 */
    cpumask_set_all(&wide);
    cpumask_copy(&wide, &small);
    assert_true(cpumask_test(7, &wide));
    assert_false(cpumask_test(8, &wide));
    assert_false(cpumask_test(64, &wide));
    assert_true(cpumask_equal(&small, &wide));
    assert_true(cpumask_equal(&wide, &small));

    /* Setting bit 64 in wide breaks equality with small(8) */
    cpumask_set(64, &wide);
    assert_false(cpumask_equal(&small, &wide));
    assert_false(cpumask_equal(&wide, &small));

    /* Copy wide(65) -> small(8) truncates cleanly without OOB write */
    cpumask_zero(&small);
    cpumask_copy(&small, &wide);
    assert_true(cpumask_test(7, &small));
    assert_false(cpumask_test(64, &small));

    cpumask_free(&small);
    cpumask_free(&wide);
    assert_eq(0, (long)small.capacity);

    /* Case 2: mask allocated larger (128 CPUs) than global num_cpus (4) */
    cpumask_reset_env(4);
    cpumask_t big = {0};
    assert_eq(0, cpumask_alloc_n(&big, 128));
    assert_eq(128, (long)cpumask_capacity(&big));
    cpumask_set(127, &big);
    assert_true(cpumask_test(127, &big));
    assert_false(cpumask_empty(&big));
    assert_eq(127, (long)cpumask_first(&big));

    count = 0;
    uint32_t seen = 0;
    for_each_cpu(cpu, &big) {
        seen = cpu;
        count++;
    }
    assert_eq(1, (long)count);
    assert_eq(127, (long)seen);

    cpumask_free(&big);
}


/* =========================================================================
 * Section 2: Sched/SMP cpumask integration tests (from test_sched_cpumask.c)
 * ========================================================================= */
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


HOST_CASE(cpumask_suite, set_all_and_tail_masking, NULL, test_cpumask_set_all_and_tail_masking, NULL);
HOST_CASE(cpumask_suite, set_clear_copy_equal_zero, NULL, test_cpumask_set_clear_copy_equal_zero, NULL);
HOST_CASE(cpumask_suite, iteration_first_next_for_each, NULL, test_cpumask_iteration_first_next_for_each, NULL);
HOST_CASE(cpumask_suite, boundary_and_oom, NULL, test_cpumask_boundary_and_oom, NULL);
HOST_CASE(cpumask_suite, mock_set_num_cpus_rejects_above_capacity, NULL, test_mock_set_num_cpus_rejects_above_capacity, NULL);
HOST_CASE(cpumask_suite, alloc_n_capacity_contract, NULL, test_cpumask_alloc_n_capacity_contract, NULL);
HOST_CASE(cpumask_suite, task_struct_size_and_bsp_early_mask, NULL, test_task_struct_size_and_bsp_early_mask, NULL);
HOST_CASE(cpumask_suite, alloc_oom_rollback_and_reap_free, NULL, test_alloc_oom_rollback_and_reap_free, NULL);
HOST_CASE(cpumask_suite, pick_cpu_64, NULL, test_pick_cpu_64, NULL);
HOST_CASE(cpumask_suite, notify_remote_cpu_64, NULL, test_notify_remote_cpu_64, NULL);
HOST_CASE(cpumask_suite, pick_cpu_128, NULL, test_pick_cpu_128, NULL);
HOST_CASE(cpumask_suite, smp_boot_status_has_cpumask_online_mask, NULL, test_smp_boot_status_has_cpumask_online_mask, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
