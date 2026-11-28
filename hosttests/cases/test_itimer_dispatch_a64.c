/* @os01-test
 * id: test_itimer_dispatch_a64
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-dispatch-a64
 */
#include <errno.h>
#include <stdio.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>

int main(void)
{
    const uint64_t nrs[] = { SYS_alarm, SYS_setitimer, SYS_getitimer };
    for (unsigned i = 0; i < 3; i++) {
        if (!syscall_has_handler(nrs[i])) {
            fprintf(stderr, "FAIL: a64 product missing handler for %llu\n",
                    (unsigned long long)nrs[i]);
            return 1;
        }
        syscall_ctx_t ctx = { .nr = nrs[i] };
        if (syscall_dispatch(&ctx) != -ENOSYS) {
            fprintf(stderr, "FAIL: a64 product nr %llu expected -ENOSYS\n",
                    (unsigned long long)nrs[i]);
            return 1;
        }
    }

    if (syscall_has_handler(SYS_socket) ||
        syscall_has_handler(SYS_arch_prctl) ||
        syscall_has_handler(SYS_getpeername)) {
        fprintf(stderr, "FAIL: a64 product exposed unsupported syscall\n");
        return 1;
    }

    puts("test_itimer_dispatch_a64: PASS");
    return 0;
}
