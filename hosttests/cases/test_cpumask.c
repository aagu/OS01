/* @os01-test
 * id: test_cpumask
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: cpumask
 * scenarios: [sched.cpumask.basic]
 */
#include "test_framework.h"
#include "../mock/test_cpu_capacity.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <lib/cpumask.h>

/* ── Production environment doubles ── */
uint32_t num_cpus = 1;
static int fail_kzalloc = 0;
static size_t alloc_count = 0;
static size_t free_count = 0;

void *kzalloc(size_t size)
{
    if (fail_kzalloc || size == 0) {
        return NULL;
    }
    alloc_count++;
    return calloc(1, size);
}

void *kmalloc(size_t size)
{
    if (fail_kzalloc || size == 0) {
        return NULL;
    }
    alloc_count++;
    return malloc(size);
}

void kfree(void *ptr)
{
    if (ptr) {
        free_count++;
        free(ptr);
    }
}

static void reset_env(uint32_t ncpus)
{
    assert_eq(0, mock_set_num_cpus(ncpus));
    fail_kzalloc = 0;
    alloc_count = 0;
    free_count = 0;
}

static void test_cpumask_set_all_and_tail_masking(void)
{
    const uint32_t counts[] = {1, 8, 64, 65, 128};
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        uint32_t n = counts[i];
        reset_env(n);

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
        assert_eq((long)alloc_count, (long)free_count);
    }
}

static void test_cpumask_set_clear_copy_equal_zero(void)
{
    reset_env(65);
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
    assert_eq((long)alloc_count, (long)free_count);
}

static void test_cpumask_iteration_first_next_for_each(void)
{
    reset_env(128);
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
    reset_env(0);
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
    reset_env(65);
    fail_kzalloc = 1;
    assert_eq(-ENOMEM, cpumask_alloc(&m));
    assert_true(m.bits == NULL);
}

static void test_mock_set_num_cpus_rejects_above_capacity(void)
{
    reset_env(4);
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
    reset_env(65);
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
    reset_env(4);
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

int main(void)
{
    TEST_SUITE("cpumask test_cpumask");

    test_cpumask_set_all_and_tail_masking();
    test_cpumask_set_clear_copy_equal_zero();
    test_cpumask_iteration_first_next_for_each();
    test_cpumask_boundary_and_oom();
    test_mock_set_num_cpus_rejects_above_capacity();
    test_cpumask_alloc_n_capacity_contract();

    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
