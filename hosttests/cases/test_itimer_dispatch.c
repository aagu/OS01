/* @os01-test
 * id: test_itimer_dispatch
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-dispatch
 */
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <syscall/compat.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <uapi/time.h>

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

    if (!syscall_has_handler(SYS_alarm) ||
        !syscall_has_handler(SYS_setitimer) ||
        !syscall_has_handler(SYS_getitimer)) {
        fprintf(stderr, "FAIL: itimer syscalls missing handler\n");
        return 1;
    }

    if (strcmp(syscall_name(SYS_alarm), "alarm") != 0 ||
        strcmp(syscall_name(SYS_setitimer), "setitimer") != 0 ||
        strcmp(syscall_name(SYS_getitimer), "getitimer") != 0) {
        fprintf(stderr, "FAIL: itimer syscall trace names mismatch\n");
        return 1;
    }

    const uint64_t nrs[] = { SYS_alarm, SYS_setitimer, SYS_getitimer };
    for (unsigned i = 0; i < 3; i++) {
        syscall_ctx_t ctx = { .nr = nrs[i] };
        int64_t ret = syscall_dispatch(&ctx);
        if (ret != -ENOSYS) {
            fprintf(stderr, "FAIL: native nr %llu expected -ENOSYS, got %lld\n",
                    (unsigned long long)nrs[i], (long long)ret);
            return 1;
        }
    }

    if (compat_linux_lookup_nr(36) != SYS_getitimer ||
        compat_linux_lookup_nr(37) != SYS_alarm ||
        compat_linux_lookup_nr(38) != SYS_setitimer) {
        fprintf(stderr, "FAIL: compat x86_64 table 36/37/38 mapping mismatch\n");
        return 1;
    }

    const uint64_t compat_nrs[] = { 36, 37, 38 };
    for (unsigned i = 0; i < 3; i++) {
        syscall_ctx_t ctx = { .nr = compat_nrs[i] };
        int64_t ret = compat_linux_dispatch(&ctx);
        if (ret != -ENOSYS) {
            fprintf(stderr, "FAIL: compat nr %llu expected -ENOSYS, got %lld\n",
                    (unsigned long long)compat_nrs[i], (long long)ret);
            return 1;
        }
    }

    puts("test_itimer_dispatch: PASS");
    return 0;
}
