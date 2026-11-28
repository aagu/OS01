/* @os01-test
 * id: test_softirq_claim
 * layer: host
 * subsystem: intr
 * timing: strict
 * tier: pr
 */
#include "test_framework.h"

#include "../../kernel/intr/softirq.c"

static int g_rearm_calls;
static int g_rearm_budget;
static int g_coalesce_calls;
static int g_single_calls;
static uint64_t g_seen_status_inside_single;

static void rearm_action(void *data)
{
    (void)data;
    g_rearm_calls++;
    if (g_rearm_budget > 0) {
        g_rearm_budget--;
        set_softirq_status(TIMER_SIRQ);
    }
}

static void coalesce_action(void *data)
{
    (void)data;
    g_coalesce_calls++;
}

static void single_action(void *data)
{
    (void)data;
    g_single_calls++;
    g_seen_status_inside_single = get_softirq_status();
}

/* (a) Re-raising the same bit inside its action must survive and be
 * delivered on the next do_softirq(), not wiped by a post-action clear. */
static void test_softirq_rearm_inside_action_preserved(void)
{
    softirq_init();
    g_rearm_calls = 0;
    g_rearm_budget = 1;
    register_softirq(0, rearm_action, NULL);

    set_softirq_status(TIMER_SIRQ);
    do_softirq();
    assert_eq(1, g_rearm_calls);
    assert_eq((uint64_t)TIMER_SIRQ, get_softirq_status());

    do_softirq();
    assert_eq(2, g_rearm_calls);
    assert_eq(0ULL, get_softirq_status());
}

/* (b) Multiple raises of the same bit before claim coalesce into one execution. */
static void test_softirq_coalesces_before_claim(void)
{
    softirq_init();
    g_coalesce_calls = 0;
    register_softirq(1, coalesce_action, NULL);

    set_softirq_status(1ULL << 1);
    set_softirq_status(1ULL << 1);
    do_softirq();

    assert_eq(1, g_coalesce_calls);
    assert_eq(0ULL, get_softirq_status());
}

/* (c) Claimed bit is cleared from shared softirq_status before action runs,
 * and remains clear after action returns when not re-raised. */
static void test_softirq_shared_bit_cleared_on_claim_and_after_action(void)
{
    softirq_init();
    g_single_calls = 0;
    g_seen_status_inside_single = ~0ULL;
    register_softirq(2, single_action, NULL);

    set_softirq_status(1ULL << 2);
    do_softirq();

    assert_eq(1, g_single_calls);
    assert_eq(0ULL, g_seen_status_inside_single);
    assert_eq(0ULL, get_softirq_status());
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_softirq_rearm_inside_action_preserved),
    TEST_ENTRY(test_softirq_coalesces_before_claim),
    TEST_ENTRY(test_softirq_shared_bit_cleared_on_claim_and_after_action),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("softirq exchange-claim");
    RUN_ALL_TESTS();
    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
