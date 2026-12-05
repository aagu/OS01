/* @os01-test
 * id: test_itimer_dispatch_a64
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-dispatch-a64
 */
#include "test_framework.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/time.h>

void itimer_dispatch_stub_reset(void);

int main(void)
{
    TEST_SUITE("itimer aarch64 product dispatch");

    assert_true(syscall_has_handler(SYS_alarm));
    assert_true(syscall_has_handler(SYS_setitimer));
    assert_true(syscall_has_handler(SYS_getitimer));

    itimer_dispatch_stub_reset();

    struct itimerval tv = { .it_interval = { 0, 0 }, .it_value = { 3, 0 } };
    struct itimerval cur = {0};
    syscall_ctx_t c_set = {
        .nr = SYS_setitimer,
        .args = { ITIMER_REAL, (uint64_t)(uintptr_t)&tv, 0 }
    };
    assert_eq(0LL, syscall_dispatch(&c_set));

    syscall_ctx_t c_get = {
        .nr = SYS_getitimer,
        .args = { ITIMER_REAL, (uint64_t)(uintptr_t)&cur }
    };
    assert_eq(0LL, syscall_dispatch(&c_get));
    assert_eq(3ULL, cur.it_value.tv_sec);

    syscall_ctx_t c_alm = { .nr = SYS_alarm, .args = { 0 } };
    assert_eq(3LL, syscall_dispatch(&c_alm));

    /* The product configuration serves the socket group (OS01_HAS_NET=1);
     * arch_prctl stays an x86-only misc entry. */
    assert_true(syscall_has_handler(SYS_socket));
    assert_false(syscall_has_handler(SYS_arch_prctl));
    assert_true(syscall_has_handler(SYS_getpeername));

    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
