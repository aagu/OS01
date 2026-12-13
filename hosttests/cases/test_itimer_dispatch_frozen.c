/* @os01-test
 * id: test_itimer_dispatch_frozen
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: pr
 * link: itimer-dispatch-frozen
 */
#include <errno.h>
#include <stdio.h>
#include <syscall/dispatch.h>
#include <uapi/syscall.h>

int main(void)
{
    static const uint64_t shared[] = {
        SYS_exit, SYS_getpid, SYS_getppid, SYS_clock_gettime, SYS_fork,
        SYS_waitpid, SYS_exec, SYS_kill, SYS_signal, SYS_sigprocmask,
        SYS_sigreturn, SYS_brk, SYS_mmap, SYS_mprotect, SYS_munmap,
    };
    for (unsigned i = 0; i < sizeof(shared) / sizeof(shared[0]); i++) {
        if (!syscall_has_handler(shared[i])) {
            fprintf(stderr, "FAIL: frozen subset missing shared syscall %llu\n",
                    (unsigned long long)shared[i]);
            return 1;
        }
    }

    if (!syscall_has_handler(SYS_read) || !syscall_has_handler(SYS_open) ||
        !syscall_has_handler(SYS_close)) {
        fprintf(stderr, "FAIL: frozen subset missing VFS syscall\n");
        return 1;
    }

    const uint64_t hidden[] = {
        SYS_alarm, SYS_setitimer, SYS_getitimer,
        SYS_time, SYS_nanosleep, SYS_socket, SYS_socketpair,
    };
    for (unsigned i = 0; i < sizeof(hidden) / sizeof(hidden[0]); i++) {
        if (syscall_has_handler(hidden[i])) {
            fprintf(stderr, "FAIL: frozen subset exposed hidden syscall %llu\n",
                    (unsigned long long)hidden[i]);
            return 1;
        }
        syscall_ctx_t ctx = { .nr = hidden[i] };
        if (syscall_dispatch(&ctx) != -EINVAL) {
            fprintf(stderr, "FAIL: frozen hidden syscall %llu must return -EINVAL\n",
                    (unsigned long long)hidden[i]);
            return 1;
        }
    }

    /* The socket group stays hidden on the frozen (OS01_HAS_NET=0)
     * configuration: every native number 52..64 must have no handler, no
     * trace name, and dispatch straight to -EINVAL. */
    for (uint64_t nr = 52; nr <= 64; nr++) {
        if (syscall_has_handler(nr)) {
            fprintf(stderr, "FAIL: frozen subset exposed socket syscall %llu\n",
                    (unsigned long long)nr);
            return 1;
        }
        if (syscall_name(nr)) {
            fprintf(stderr, "FAIL: frozen subset named socket syscall %llu\n",
                    (unsigned long long)nr);
            return 1;
        }
        syscall_ctx_t ctx = { .nr = nr };
        if (syscall_dispatch(&ctx) != -EINVAL) {
            fprintf(stderr, "FAIL: frozen socket syscall %llu must return -EINVAL\n",
                    (unsigned long long)nr);
            return 1;
        }
    }

    /* socketpair (89) is a product-userspace number: the frozen
     * selftest table must hide it too. */
    if (syscall_has_handler(SYS_socketpair) || syscall_name(SYS_socketpair)) {
        fprintf(stderr, "FAIL: frozen subset exposed SYS_socketpair\n");
        return 1;
    }
    {
        syscall_ctx_t ctx = { .nr = SYS_socketpair };
        if (syscall_dispatch(&ctx) != -EINVAL) {
            fprintf(stderr, "FAIL: frozen SYS_socketpair must return -EINVAL\n");
            return 1;
        }
    }

    puts("test_itimer_dispatch_frozen: PASS");
    return 0;
}
