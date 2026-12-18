/* @os01-test
 * id: test_testd_plan
 * layer: host
 * subsystem: test-framework
 * timing: strict
 * tier: pr
 * link: testd-plan
 * scenarios: [test_framework.testd.plan_parse]
 */
#include "test_framework.h"
#include "user/testd/plan_parse.h"
#include <string.h>

TEST_FUNC(test_parse_valid_plan)
{
    const char *src =
        "# Sample plan\n"
        "suite=smoke\n"
        "\n"
        "step id=echo_ok timeout=10 req=1 cmd=echo hello world\n"
        "step id=opt_step req=0 cmd=true\n";

    struct testd_plan plan;
    assert_eq(0, testd_parse_plan(src, strlen(src), &plan));
    assert_str_eq("smoke", plan.suite);
    assert_eq(0, plan.interactive);
    assert_eq(2, plan.step_count);
    assert_str_eq("echo_ok", plan.steps[0].id);
    assert_eq(10u, plan.steps[0].timeout_s);
    assert_eq(1, plan.steps[0].required);
    assert_str_eq("echo hello world", plan.steps[0].cmd);
    assert_str_eq("opt_step", plan.steps[1].id);
    assert_eq(30u, plan.steps[1].timeout_s);
    assert_eq(0, plan.steps[1].required);
    assert_str_eq("true", plan.steps[1].cmd);
}

TEST_FUNC(test_parse_interactive_mode)
{
    struct testd_plan plan;
    const char *src =
        "suite=gui_rpc\n"
        "mode=interactive\n";
    assert_eq(0, testd_parse_plan(src, strlen(src), &plan));
    assert_str_eq("gui_rpc", plan.suite);
    assert_eq(1, plan.interactive);
    assert_eq(0, plan.step_count);

    const char *src_plan = "suite=s\nmode=plan\n";
    assert_eq(0, testd_parse_plan(src_plan, strlen(src_plan), &plan));
    assert_eq(0, plan.interactive);
}

TEST_FUNC(test_parse_rejects_bad_lines)
{
    struct testd_plan plan;
    const char *missing_cmd = "step id=nocmd req=1\n";
    assert_eq(-1, testd_parse_plan(missing_cmd, strlen(missing_cmd), &plan));

    const char *bad_timeout = "step id=t timeout=0 cmd=true\n";
    assert_eq(-1, testd_parse_plan(bad_timeout, strlen(bad_timeout), &plan));

    const char *bad_req = "step id=r req=2 cmd=true\n";
    assert_eq(-1, testd_parse_plan(bad_req, strlen(bad_req), &plan));

    const char *bad_mode = "mode=unknown\n";
    assert_eq(-1, testd_parse_plan(bad_mode, strlen(bad_mode), &plan));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_parse_valid_plan),
    TEST_ENTRY(test_parse_interactive_mode),
    TEST_ENTRY(test_parse_rejects_bad_lines),
TEST_LIST_END

TEST_MAIN()
