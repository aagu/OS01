/* @os01-test
 * id: test_pvpanic
 * layer: host
 * subsystem: test-framework
 * timing: strict
 * tier: pr
 * link: pvpanic
 * scenarios: [test_framework.pvpanic.notify]
 */
#include "test_framework.h"
#include <driver/pvpanic.h>

TEST_FUNC(test_pvpanic_absent_noop)
{
    pvpanic_reset_for_test();
    assert_eq(0, pvpanic_present());
    pvpanic_notify(PVPANIC_PANICKED);
    assert_eq(0, pvpanic_present());
}

TEST_FUNC(test_pvpanic_notify_masks_supported_bits)
{
    volatile uint8_t reg = PVPANIC_PANICKED | PVPANIC_CRASH_LOADED;
    pvpanic_set_mmio_for_test(&reg);
    assert_eq(1, pvpanic_present());

    reg = 0;
    pvpanic_notify(PVPANIC_PANICKED | PVPANIC_PANICKED_CRASH);
    assert_eq(PVPANIC_PANICKED, reg);

    reg = 0;
    pvpanic_notify(PVPANIC_PANICKED_CRASH);
    assert_eq(PVPANIC_PANICKED, reg);

    pvpanic_reset_for_test();
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_pvpanic_absent_noop),
    TEST_ENTRY(test_pvpanic_notify_masks_supported_bits),
TEST_LIST_END

TEST_MAIN()
