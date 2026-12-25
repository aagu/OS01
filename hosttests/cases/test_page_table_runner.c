/* @os01-test
 * id: test_page_table_runner
 * layer: host
 * subsystem: framework
 * timing: strict
 * tier: nightly
 * link: page-table-runner
 * acceptance: exit-status
 * scenarios: [framework.page.table_runner]
 */
/* A failed assertion must survive TEST_RESULTS and fail the process. */
#include "page_table_test_runner.h"
#include <sys/wait.h>
#include <unistd.h>
static void intentional_failure(void) { assert_true(0); }
static void case_intentional_failure_exits_nonzero(void)
{
    pid_t child = fork();
    assert_true(child >= 0);
    if (child == 0) {
        test_entry_t tests[] = {{"intentional failure", intentional_failure, NULL, NULL}};
        _exit(page_table_run_tests(tests, 1));
    }
    int status = 0;
    assert_eq(child, waitpid(child, &status, 0));
    assert_true(WIFEXITED(status) && WEXITSTATUS(status) == 1);
}

HOST_CASE(page_table_runner, intentional_failure_exits_nonzero, NULL, case_intentional_failure_exits_nonzero, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
