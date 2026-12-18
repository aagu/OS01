/* @os01-test
 * id: test_ktest_config
 * layer: host
 * subsystem: test-framework
 * timing: strict
 * tier: pr
 * link: ktest-config
 * scenarios: [test_framework.ktest.runtime_config]
 */
#include "test_framework.h"
#include <selftest/ktest.h>

TEST_FUNC(test_ktest_parse_and_failpoint)
{
    ktest_config_reset();
    assert_eq(0, KTEST_FAILPOINT("ahci_dma"));
    assert_eq(0, ktest_expect_panic());
    assert_null(ktest_suite_filter());

    assert_eq(0, ktest_config_parse("ktest.fault=ahci_dma,ktest.suite=blk ktest.expect_panic=1"));
    assert_eq(1, KTEST_FAILPOINT("ahci_dma"));
    assert_eq(0, KTEST_FAILPOINT("nvme_irq"));
    assert_str_eq("ahci_dma", ktest_fault_name());
    assert_str_eq("blk", ktest_suite_filter());
    assert_eq(1, ktest_expect_panic());

    /* Wildcard activates all failpoints */
    assert_eq(0, ktest_config_parse("ktest.fault=*"));
    assert_eq(1, KTEST_FAILPOINT("anything"));
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_ktest_parse_and_failpoint),
TEST_LIST_END

TEST_MAIN()
