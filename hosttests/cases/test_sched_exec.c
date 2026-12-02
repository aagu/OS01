/* @os01-test
 * id: test_sched_exec
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: sched-exec
 */
#include "test_framework.h"
#include <arch/irq.h>
#include <memory/mm.h>
#include <sched/task.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

bool g_sched_exec_irq_enabled = false;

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

TEST_LIST_BEGIN
    TEST_ENTRY(test_mm_refcount_irq_enabled_entry),
    TEST_ENTRY(test_mm_refcount_irq_disabled_entry),
    TEST_ENTRY(test_mm_put_null_and_private_default_free),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("sched_exec");
    RUN_ALL_TESTS();
    TEST_RESULTS();
    return __test_stats.failed > 0 ? 1 : 0;
}
