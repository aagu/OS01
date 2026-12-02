/* @os01-test
 * id: test_init_backoff
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: init-backoff
 * scenarios: [sched.init.restart_backoff]
 */
#include "test_framework.h"
#include <string.h>

#include "../../user/init_backoff.h"

static void test_exponential_backoff_and_cap(void)
{
    struct init_backoff b;
    memset(&b, 0, sizeof(b));

    assert_true(init_backoff_can_start(&b, 0));

    /* 1st short-lived exit: 200 ms */
    init_backoff_on_start(&b, 1000);
    assert_eq(200u, init_backoff_on_exit(&b, 1010));
    assert_eq(1u, b.short_exits);
    assert_false(init_backoff_can_start(&b, 1209));
    assert_true(init_backoff_can_start(&b, 1210));

    /* 2nd short-lived exit: 400 ms */
    init_backoff_on_start(&b, 1210);
    assert_eq(400u, init_backoff_on_exit(&b, 1220));
    assert_eq(2u, b.short_exits);
    assert_false(init_backoff_can_start(&b, 1619));
    assert_true(init_backoff_can_start(&b, 1620));

    /* 3rd short-lived exit: 800 ms */
    init_backoff_on_start(&b, 1620);
    assert_eq(800u, init_backoff_on_exit(&b, 1630));

    /* 4th short-lived exit: 1600 ms (max) */
    init_backoff_on_start(&b, 2430);
    assert_eq(1600u, init_backoff_on_exit(&b, 2440));

    /* 5th short-lived exit: capped at 1600 ms */
    init_backoff_on_start(&b, 4040);
    assert_eq(1600u, init_backoff_on_exit(&b, 4050));
    assert_eq(5u, b.short_exits);
}

static void test_stable_run_resets_backoff(void)
{
    struct init_backoff b;
    memset(&b, 0, sizeof(b));

    init_backoff_on_start(&b, 1000);
    assert_eq(200u, init_backoff_on_exit(&b, 1050));
    init_backoff_on_start(&b, 1250);
    assert_eq(400u, init_backoff_on_exit(&b, 1300));
    assert_eq(2u, b.short_exits);

    /* Stable run >= INIT_STABLE_UPTIME_MS resets backoff and allows immediate restart */
    init_backoff_on_start(&b, 1700);
    assert_eq(0u, init_backoff_on_exit(&b, 1700 + INIT_STABLE_UPTIME_MS));
    assert_eq(0u, b.short_exits);
    assert_eq(0u, b.backoff_ms);
    assert_true(init_backoff_can_start(&b, 1700 + INIT_STABLE_UPTIME_MS));

    /* Subsequent short exit starts back at INIT_BACKOFF_BASE_MS */
    init_backoff_on_start(&b, 5000);
    assert_eq(INIT_BACKOFF_BASE_MS, init_backoff_on_exit(&b, 5010));
    assert_eq(1u, b.short_exits);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_exponential_backoff_and_cap),
    TEST_ENTRY(test_stable_run_resets_backoff),
TEST_LIST_END

int main(void)
{
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
