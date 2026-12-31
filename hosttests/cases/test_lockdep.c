/* @os01-test
 * id: test_lockdep
 * layer: host
 * subsystem: sync
 * timing: strict
 * tier: pr
 * link: lockdep
 * framework: none
 * scenarios: [sync.lockdep.core]
 */
#include "test_framework.h"
#include <arch/spinlock.h>
#include <sync/lockdep.h>
#include <sched/preempt.h>
#include <string.h>

static lockdep_violation_t g_last_v;
static int g_v_count;

static void record_violation(const lockdep_violation_t *v)
{
    g_last_v = *v;
    g_v_count++;
}

static void reset_test_lockdep(void)
{
    lockdep_reset();
    memset(&g_last_v, 0, sizeof(g_last_v));
    g_v_count = 0;
    lockdep_set_violation_cb(record_violation);
}

TEST_FUNC(test_abba_two_node)
{
    reset_test_lockdep();
    spinlock_T a = SPINLOCK_INIT;
    spinlock_T b = SPINLOCK_INIT;
    spin_init(&a);
    spin_init(&b);

    /* Establish A -> B */
    spin_lock(&a);
    spin_lock(&b);
    spin_unlock(&b);
    spin_unlock(&a);
    assert_eq(0, g_v_count);

    /* Trigger B -> A */
    spin_lock(&b);
    spin_lock(&a);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_ABBA, (int)g_last_v.err);
    assert_true(g_last_v.cycle_len >= 2);
    spin_unlock(&a);
    spin_unlock(&b);
}

TEST_FUNC(test_abba_three_node)
{
    reset_test_lockdep();
    spinlock_T a = SPINLOCK_INIT;
    spinlock_T b = SPINLOCK_INIT;
    spinlock_T c = SPINLOCK_INIT;
    spin_init(&a);
    spin_init(&b);
    spin_init(&c);

    /* A -> B */
    spin_lock(&a);
    spin_lock(&b);
    spin_unlock(&b);
    spin_unlock(&a);

    /* B -> C */
    spin_lock(&b);
    spin_lock(&c);
    spin_unlock(&c);
    spin_unlock(&b);
    assert_eq(0, g_v_count);

    /* C -> A closes 3-node cycle */
    spin_lock(&c);
    spin_lock(&a);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_ABBA, (int)g_last_v.err);
    assert_eq(3, (int)g_last_v.cycle_len);
    spin_unlock(&a);
    spin_unlock(&c);
}

TEST_FUNC(test_subclass_cross_class_cycle_not_missed)
{
    reset_test_lockdep();
    spinlock_T rq[2];
    spinlock_T x = SPINLOCK_INIT;
    for (int i = 0; i < 2; i++) {
        spin_init(&rq[i]); /* same class */
    }
    spin_init(&x);

    /* Hold rq[0](0) -> rq[1](1), release rq[0](0), then acquire X.
     * Single-class DAG must record edge rq -> X. */
    spin_lock(&rq[0]);
    spin_lock_nested(&rq[1], 1);
    spin_unlock(&rq[0]);
    spin_lock(&x);
    spin_unlock(&x);
    spin_unlock(&rq[1]);
    assert_eq(0, g_v_count);

    /* Now acquire X -> rq[0](0): must catch AB-BA! */
    spin_lock(&x);
    spin_lock(&rq[0]);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_ABBA, (int)g_last_v.err);
    spin_unlock(&rq[0]);
    spin_unlock(&x);
}

TEST_FUNC(test_self_deadlock_and_subclass_rules)
{
    reset_test_lockdep();
    spinlock_T rq[2];
    for (int i = 0; i < 2; i++) {
        spin_init(&rq[i]);
    }

    /* Legal strictly-increasing subclass on distinct instances */
    spin_lock(&rq[0]);
    spin_lock_nested(&rq[1], 1);
    spin_unlock(&rq[1]);
    spin_unlock(&rq[0]);
    assert_eq(0, g_v_count);

    /* Illegal same-class nesting without increasing subclass */
    spin_lock(&rq[0]);
    spin_lock(&rq[1]);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SELF_DEADLOCK, (int)g_last_v.err);
    spin_unlock(&rq[1]);
    spin_unlock(&rq[0]);

    /* Illegal same-instance re-acquire even with higher subclass */
    g_v_count = 0;
    spin_lock(&rq[0]);
    lockdep_pre_acquire(&rq[0], LOCKDEP_KIND_SPIN, 1, 0,
                        "rq[0]", __FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SELF_DEADLOCK, (int)g_last_v.err);
    spin_unlock(&rq[0]);
}

TEST_FUNC(test_sleep_in_atomic)
{
    reset_test_lockdep();
    spinlock_T s = SPINLOCK_INIT;
    int fake_mutex = 0;
    spin_init(&s);
    LOCKDEP_INIT_LOCK(&fake_mutex, LOCKDEP_KIND_MUTEX, "fake_mutex");

    spin_lock(&s);
    lockdep_pre_acquire(&fake_mutex, LOCKDEP_KIND_MUTEX, 0, 0,
                        "fake_mutex", __FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);

    g_v_count = 0;
    lockdep_check_may_sleep(__FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);

    spin_unlock(&s);

    /* After releasing spinlock, sleeping is legal */
    g_v_count = 0;
    lockdep_check_may_sleep(__FILE__, __LINE__);
    assert_eq(0, g_v_count);
}

TEST_FUNC(test_mutex_eintr_no_stack_push)
{
    reset_test_lockdep();
    int fake_mutex = 0;
    LOCKDEP_INIT_LOCK(&fake_mutex, LOCKDEP_KIND_MUTEX, "fake_mutex");

    /* Simulate mutex_lock_interruptible returning -EINTR:
     * pre_acquire runs, post_acquire is NOT called. */
    lockdep_pre_acquire(&fake_mutex, LOCKDEP_KIND_MUTEX, 0, 0,
                        "fake_mutex", __FILE__, __LINE__);
    assert_eq(0, g_v_count);
    assert_eq(0, (int)lockdep_host_get_ctx()->depth);

    /* Task exit assertion must pass with 0 violations */
    lockdep_assert_no_locks(NULL, __FILE__, __LINE__);
    assert_eq(0, g_v_count);
}

TEST_FUNC(test_unlock_mismatch_and_non_lifo)
{
    reset_test_lockdep();
    spinlock_T a = SPINLOCK_INIT;
    spinlock_T b = SPINLOCK_INIT;
    spin_init(&a);
    spin_init(&b);

    /* Legal non-LIFO hand-over-hand unlock */
    spin_lock(&a);
    spin_lock(&b);
    spin_unlock(&a);
    spin_unlock(&b);
    assert_eq(0, g_v_count);
    assert_eq(0, (int)lockdep_host_get_ctx()->depth);

    /* Double unlock triggers LOCKDEP_ERR_UNLOCK_MISMATCH */
    spin_unlock(&b);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_UNLOCK_MISMATCH, (int)g_last_v.err);
}

TEST_FUNC(test_irq_safety_inversion)
{
    reset_test_lockdep();
    spinlock_T safe_lock = SPINLOCK_INIT;
    spinlock_T unsafe_lock = SPINLOCK_INIT;
    spin_init(&safe_lock);
    spin_init(&unsafe_lock);

    /* IRQ-safe lock used with irqsave in task ctx, then in IRQ ctx -> OK */
    uint64_t f = spin_lock_irqsave(&safe_lock);
    spin_unlock_irqrestore(&safe_lock, f);

    lockdep_irq_enter();
    spin_lock(&safe_lock);
    spin_unlock(&safe_lock);
    lockdep_irq_exit();
    assert_eq(0, g_v_count);

    /* IRQ-unsafe lock acquired without irqsave, then acquired in IRQ ctx -> VIOLATION */
    spin_lock(&unsafe_lock);
    spin_unlock(&unsafe_lock);
    assert_eq(0, g_v_count);

    lockdep_irq_enter();
    spin_lock(&unsafe_lock);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_IRQ_INVERSION, (int)g_last_v.err);
    spin_unlock(&unsafe_lock);
    lockdep_irq_exit();
}

TEST_FUNC(test_knuth_delete_and_address_reuse)
{
    reset_test_lockdep();
    spinlock_T pool[128];
    for (int i = 0; i < 128; i++) {
        spin_init(&pool[i]);
    }
    /* Delete even entries via Knuth Algorithm R */
    for (int i = 0; i < 128; i += 2) {
        lockdep_destroy_lock(&pool[i]);
    }
    /* Odd entries must still belong to the same class: locking two odd entries
     * without subclass must trigger SELF_DEADLOCK (proving probe chain intact). */
    spin_lock(&pool[1]);
    spin_lock(&pool[3]);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SELF_DEADLOCK, (int)g_last_v.err);
    spin_unlock(&pool[3]);
    spin_unlock(&pool[1]);

    /* Reuse deleted address under a brand-new class -> no self-deadlock with pool[1] */
    g_v_count = 0;
    spin_init(&pool[0]);
    spin_lock(&pool[1]);
    spin_lock(&pool[0]);
    assert_eq(0, g_v_count);
    spin_unlock(&pool[0]);
    spin_unlock(&pool[1]);
    assert_eq(0u, lockdep_overflow_flags());
}

TEST_FUNC(test_range_fast_path_and_overflow_guard)
{
    reset_test_lockdep();
    spinlock_T chunk[64];
    static lockdep_class_key_t range_key = {
        "bcache_chunk", __FILE__, __LINE__, 0, LOCKDEP_KIND_SPIN, 0
    };
    lockdep_register_range(chunk, sizeof(chunk), &range_key);
    for (int i = 0; i < 64; i++) {
        raw_spin_init(&chunk[i]);
    }

    /* Two distinct elements in the range share one class */
    spin_lock(&chunk[0]);
    spin_lock(&chunk[63]);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SELF_DEADLOCK, (int)g_last_v.err);
    spin_unlock(&chunk[63]);
    spin_unlock(&chunk[0]);

    /* Class table overflow guard: registering > LOCKDEP_MAX_CLASSES distinct
     * static locks must set LOCKDEP_OVF_CLASSES without crashing. */
    g_v_count = 0;
    spinlock_T many[LOCKDEP_MAX_CLASSES + 8];
    for (int i = 0; i < LOCKDEP_MAX_CLASSES + 8; i++) {
        raw_spin_init(&many[i]);
        spin_lock(&many[i]);
        spin_unlock(&many[i]);
    }
    assert_true((lockdep_overflow_flags() & LOCKDEP_OVF_CLASSES) != 0);
}

TEST_FUNC(test_schedule_in_atomic)
{
    reset_test_lockdep();
    spinlock_T a = SPINLOCK_INIT, b = SPINLOCK_INIT;
    spin_init(&a);
    spin_init(&b);
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(0, g_v_count);
    spin_lock(&a);
    uint64_t flags = spin_lock_irqsave(&b);
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SCHEDULE_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.lock_ptr == &b);
    spin_unlock_irqrestore(&b, flags);
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(2, g_v_count);
    assert_true(g_last_v.lock_ptr == &a);
    spin_unlock(&a);
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(2, g_v_count);
}


TEST_FUNC(test_assert_can_sleep_in_hardirq)
{
    reset_test_lockdep();
    irq_enter();
    assert_true(in_hardirq());
    assert_true(in_atomic());
    ASSERT_CAN_SLEEP();
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<hardirq>") == 0);
    irq_exit();
    assert_true(!in_hardirq());
    assert_true(!in_atomic());
}

TEST_FUNC(test_assert_can_sleep_in_softirq)
{
    reset_test_lockdep();
    softirq_enter();
    assert_true(in_softirq());
    assert_true(in_atomic());
    ASSERT_CAN_SLEEP();
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<softirq>") == 0);
    softirq_exit();
    assert_true(!in_softirq());
    assert_true(!in_atomic());
}

TEST_FUNC(test_assert_can_sleep_in_preempt_disabled)
{
    reset_test_lockdep();
    preempt_disable();
    assert_eq(1u, preempt_count());
    assert_true(in_atomic());
    ASSERT_CAN_SLEEP();
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<preempt_disabled>") == 0);
    preempt_enable();
    assert_eq(0u, preempt_count());
    assert_true(!in_atomic());
}

TEST_FUNC(test_mutex_acquire_in_atomic_contexts)
{
    reset_test_lockdep();
    int fake_mutex = 0;
    LOCKDEP_INIT_LOCK(&fake_mutex, LOCKDEP_KIND_MUTEX, "fake_mutex");

    /* hard-IRQ */
    irq_enter();
    lockdep_pre_acquire(&fake_mutex, LOCKDEP_KIND_MUTEX, 0, 0,
                        "fake_mutex", __FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.lock_ptr == &fake_mutex);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<hardirq>") == 0);
    irq_exit();

    /* softirq */
    g_v_count = 0;
    softirq_enter();
    lockdep_pre_acquire(&fake_mutex, LOCKDEP_KIND_MUTEX, 0, 0,
                        "fake_mutex", __FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<softirq>") == 0);
    softirq_exit();

    /* pure preempt_disable */
    g_v_count = 0;
    preempt_disable();
    lockdep_pre_acquire(&fake_mutex, LOCKDEP_KIND_MUTEX, 0, 0,
                        "fake_mutex", __FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<preempt_disabled>") == 0);
    preempt_enable();

    /* Priority: spinlock takes precedence over preempt_disable */
    g_v_count = 0;
    spinlock_T s = SPINLOCK_INIT;
    spin_init(&s);
    preempt_disable();
    spin_lock(&s);
    lockdep_pre_acquire(&fake_mutex, LOCKDEP_KIND_MUTEX, 0, 0,
                        "fake_mutex", __FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SLEEP_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<preempt_disabled>") != 0);
    spin_unlock(&s);
    preempt_enable();
}

TEST_FUNC(test_schedule_in_atomic_contexts)
{
    reset_test_lockdep();

    irq_enter();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SCHEDULE_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<hardirq>") == 0);
    irq_exit();

    g_v_count = 0;
    softirq_enter();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SCHEDULE_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<softirq>") == 0);
    softirq_exit();

    g_v_count = 0;
    preempt_disable();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(1, g_v_count);
    assert_eq(LOCKDEP_ERR_SCHEDULE_IN_ATOMIC, (int)g_last_v.err);
    assert_true(g_last_v.held_name != NULL &&
                strcmp(g_last_v.held_name, "<preempt_disabled>") == 0);
    preempt_enable();
}

TEST_FUNC(test_assert_can_sleep_balanced_nesting_normal_ctx)
{
    reset_test_lockdep();

    /* Normal task context baseline */
    ASSERT_CAN_SLEEP();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(0, g_v_count);

    /* Nested hard-IRQ balanced back to 0 */
    irq_enter();
    irq_enter();
    assert_eq(2u, irq_depth());
    irq_exit();
    assert_eq(1u, irq_depth());
    ASSERT_CAN_SLEEP();
    assert_eq(1, g_v_count);
    irq_exit();
    assert_eq(0u, irq_depth());
    g_v_count = 0;
    ASSERT_CAN_SLEEP();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(0, g_v_count);

    /* Nested softirq balanced back to 0 */
    softirq_enter();
    softirq_enter();
    assert_eq(2u, softirq_depth());
    softirq_exit();
    assert_eq(1u, softirq_depth());
    ASSERT_CAN_SLEEP();
    assert_eq(1, g_v_count);
    softirq_exit();
    assert_eq(0u, softirq_depth());
    g_v_count = 0;
    ASSERT_CAN_SLEEP();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(0, g_v_count);

    /* Nested preempt_disable balanced back to 0 */
    preempt_disable();
    preempt_disable();
    assert_eq(2u, preempt_count());
    preempt_enable();
    assert_eq(1u, preempt_count());
    ASSERT_CAN_SLEEP();
    assert_eq(1, g_v_count);
    preempt_enable();
    assert_eq(0u, preempt_count());
    g_v_count = 0;
    ASSERT_CAN_SLEEP();
    lockdep_check_schedule(__FILE__, __LINE__);
    assert_eq(0, g_v_count);
}

HOST_CASE(lockdep, test_schedule_in_atomic, NULL, test_schedule_in_atomic, NULL);
HOST_CASE(lockdep, test_assert_can_sleep_in_hardirq, NULL, test_assert_can_sleep_in_hardirq, NULL);
HOST_CASE(lockdep, test_assert_can_sleep_in_softirq, NULL, test_assert_can_sleep_in_softirq, NULL);
HOST_CASE(lockdep, test_assert_can_sleep_in_preempt_disabled, NULL, test_assert_can_sleep_in_preempt_disabled, NULL);
HOST_CASE(lockdep, test_mutex_acquire_in_atomic_contexts, NULL, test_mutex_acquire_in_atomic_contexts, NULL);
HOST_CASE(lockdep, test_schedule_in_atomic_contexts, NULL, test_schedule_in_atomic_contexts, NULL);
HOST_CASE(lockdep, test_assert_can_sleep_balanced_nesting_normal_ctx, NULL, test_assert_can_sleep_balanced_nesting_normal_ctx, NULL);
HOST_CASE(lockdep, test_abba_two_node, NULL, test_abba_two_node, NULL);
HOST_CASE(lockdep, test_abba_three_node, NULL, test_abba_three_node, NULL);
HOST_CASE(lockdep, test_subclass_cross_class_cycle_not_missed, NULL, test_subclass_cross_class_cycle_not_missed, NULL);
HOST_CASE(lockdep, test_self_deadlock_and_subclass_rules, NULL, test_self_deadlock_and_subclass_rules, NULL);
HOST_CASE(lockdep, test_sleep_in_atomic, NULL, test_sleep_in_atomic, NULL);
HOST_CASE(lockdep, test_mutex_eintr_no_stack_push, NULL, test_mutex_eintr_no_stack_push, NULL);
HOST_CASE(lockdep, test_unlock_mismatch_and_non_lifo, NULL, test_unlock_mismatch_and_non_lifo, NULL);
HOST_CASE(lockdep, test_irq_safety_inversion, NULL, test_irq_safety_inversion, NULL);
HOST_CASE(lockdep, test_knuth_delete_and_address_reuse, NULL, test_knuth_delete_and_address_reuse, NULL);
HOST_CASE(lockdep, test_range_fast_path_and_overflow_guard, NULL, test_range_fast_path_and_overflow_guard, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)