/* @os01-test
 * id: test_itimer_dispatch
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-dispatch
 */
#include "test_framework.h"
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <syscall/compat.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/time.h>

extern uint64_t itimer_stub_now_ns;
extern uintptr_t itimer_stub_fault_addr;
void itimer_dispatch_stub_reset(void);

static int64_t call_setitimer(int which, const struct itimerval *nv, struct itimerval *ov)
{
    syscall_ctx_t ctx = {
        .nr = SYS_setitimer,
        .args = { (uint64_t)(int64_t)which, (uint64_t)(uintptr_t)nv, (uint64_t)(uintptr_t)ov }
    };
    return syscall_dispatch(&ctx);
}

static int64_t call_getitimer(int which, struct itimerval *cur)
{
    syscall_ctx_t ctx = {
        .nr = SYS_getitimer,
        .args = { (uint64_t)(int64_t)which, (uint64_t)(uintptr_t)cur }
    };
    return syscall_dispatch(&ctx);
}

static int64_t call_alarm(unsigned int sec)
{
    syscall_ctx_t ctx = {
        .nr = SYS_alarm,
        .args = { (uint64_t)sec }
    };
    return syscall_dispatch(&ctx);
}

int main(void)
{
    _Static_assert(SYS_alarm == 85, "SYS_alarm must be 85");
    _Static_assert(SYS_setitimer == 86, "SYS_setitimer must be 86");
    _Static_assert(SYS_getitimer == 87, "SYS_getitimer must be 87");
    _Static_assert(sizeof(struct itimerval) == 32, "struct itimerval must be 32 bytes");
    _Static_assert(offsetof(struct itimerval, it_interval) == 0, "it_interval offset");
    _Static_assert(offsetof(struct itimerval, it_value) == 16, "it_value offset");
    _Static_assert(ITIMER_REAL == 0, "ITIMER_REAL must be 0");
    _Static_assert(ITIMER_VIRTUAL == 1, "ITIMER_VIRTUAL must be 1");
    _Static_assert(ITIMER_PROF == 2, "ITIMER_PROF must be 2");

    TEST_SUITE("itimer syscall dispatch & ABI");

    assert_true(syscall_has_handler(SYS_alarm));
    assert_true(syscall_has_handler(SYS_setitimer));
    assert_true(syscall_has_handler(SYS_getitimer));
    assert_str_eq("alarm", syscall_name(SYS_alarm));
    assert_str_eq("setitimer", syscall_name(SYS_setitimer));
    assert_str_eq("getitimer", syscall_name(SYS_getitimer));

    assert_eq(SYS_getitimer, compat_linux_lookup_nr(36));
    assert_eq(SYS_alarm, compat_linux_lookup_nr(37));
    assert_eq(SYS_setitimer, compat_linux_lookup_nr(38));

    itimer_dispatch_stub_reset();

    /* Invalid which & timeval validation */
    struct itimerval good = { .it_interval = { 0, 500000 }, .it_value = { 1, 250000 } };
    struct itimerval bad_usec = { .it_interval = { 0, 0 }, .it_value = { 0, 1000000 } };
    struct itimerval bad_iv_usec = { .it_interval = { 0, 1000000 }, .it_value = { 1, 0 } };
    struct itimerval bad_neg_sec = { .it_interval = { 0, 0 }, .it_value = { UINT64_MAX, 0 } };
    struct itimerval bad_max_ns = { .it_interval = { 0, 0 }, .it_value = { (UINT64_MAX / 2ULL) / 1000000000ULL + 1ULL, 0 } };
    struct itimerval old = {0}, cur = {0};

    assert_eq(-EINVAL, call_setitimer(3, &good, &old));
    assert_eq(-EINVAL, call_setitimer(-1, &good, &old));
    assert_eq(-EINVAL, call_getitimer(3, &cur));
    assert_eq(-EINVAL, call_setitimer(ITIMER_REAL, &bad_usec, &old));
    assert_eq(-EINVAL, call_setitimer(ITIMER_REAL, &bad_iv_usec, &old));
    assert_eq(-EINVAL, call_setitimer(ITIMER_REAL, &bad_neg_sec, &old));
    assert_eq(-EINVAL, call_setitimer(ITIMER_REAL, &bad_max_ns, &old));
    assert_eq(-EFAULT, call_getitimer(ITIMER_REAL, NULL));

    /* REAL set / get / NULL-new disarm only selected item */
    assert_eq(0, call_setitimer(ITIMER_REAL, &good, &old));
    assert_eq(0ULL, old.it_value.tv_sec);
    assert_eq(0ULL, old.it_value.tv_usec);

    struct itimerval virt_arm = { .it_interval = { 0, 20000 }, .it_value = { 0, 15000 } };
    assert_eq(0, call_setitimer(ITIMER_VIRTUAL, &virt_arm, NULL));

    itimer_stub_now_ns += 250000000ULL; /* +0.25s -> 1.00s left on REAL */
    assert_eq(0, call_getitimer(ITIMER_REAL, &cur));
    assert_eq(1ULL, cur.it_value.tv_sec);
    assert_eq(0ULL, cur.it_value.tv_usec);
    assert_eq(0ULL, cur.it_interval.tv_sec);
    assert_eq(500000ULL, cur.it_interval.tv_usec);

    /* NULL-new disarms REAL only, leaving VIRTUAL intact */
    assert_eq(0, call_setitimer(ITIMER_REAL, NULL, &old));
    assert_eq(1ULL, old.it_value.tv_sec);
    assert_eq(0ULL, old.it_value.tv_usec);
    assert_eq(0, call_getitimer(ITIMER_REAL, &cur));
    assert_eq(0ULL, cur.it_value.tv_sec);
    assert_eq(0ULL, cur.it_value.tv_usec);
    assert_eq(0ULL, cur.it_interval.tv_usec);

    /* VIRTUAL rounded up to 10ms tick (15000us -> 20000us = 2 ticks) */
    assert_eq(0, call_getitimer(ITIMER_VIRTUAL, &cur));
    assert_eq(20000ULL, cur.it_value.tv_usec);
    assert_eq(20000ULL, cur.it_interval.tv_usec);

    /* CPU zero it_value disables countdown while preserving it_interval */
    struct itimerval prof_disarm = { .it_interval = { 0, 30000 }, .it_value = { 0, 0 } };
    assert_eq(0, call_setitimer(ITIMER_PROF, &prof_disarm, NULL));
    assert_eq(0, call_getitimer(ITIMER_PROF, &cur));
    assert_eq(0ULL, cur.it_value.tv_sec);
    assert_eq(0ULL, cur.it_value.tv_usec);
    assert_eq(30000ULL, cur.it_interval.tv_usec);

    /* Bad old pointer returns -EFAULT, but new timer IS committed */
    struct itimerval fault_old;
    struct itimerval next_real = { .it_interval = { 0, 0 }, .it_value = { 2, 0 } };
    itimer_stub_fault_addr = (uintptr_t)&fault_old;
    assert_eq(-EFAULT, call_setitimer(ITIMER_REAL, &next_real, &fault_old));
    itimer_stub_fault_addr = 0;

    assert_eq(0, call_getitimer(ITIMER_REAL, &cur));
    assert_eq(2ULL, cur.it_value.tv_sec);

    /* alarm rounding & compat 36/37/38 */
    itimer_stub_now_ns += 600000000ULL; /* 1.4s remaining -> rounds to 1 */
    assert_eq(1LL, call_alarm(5));
    assert_eq(5LL, call_alarm(0)); /* cancel returns 5 */

    syscall_ctx_t c_set = {
        .nr = 38,
        .args = { ITIMER_REAL, (uint64_t)(uintptr_t)&next_real, 0 }
    };
    assert_eq(0LL, compat_linux_dispatch(&c_set));
    syscall_ctx_t c_get = {
        .nr = 36,
        .args = { ITIMER_REAL, (uint64_t)(uintptr_t)&cur }
    };
    assert_eq(0LL, compat_linux_dispatch(&c_get));
    assert_eq(2ULL, cur.it_value.tv_sec);
    syscall_ctx_t c_alm = { .nr = 37, .args = { 0 } };
    assert_eq(2LL, compat_linux_dispatch(&c_alm));

    TEST_RESULTS();
    return __test_stats.failed ? 1 : 0;
}
