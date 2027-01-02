#include <signal.h>
#include <errno.h>
#include <sys/syscall.h>

int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact) {
    struct sigaction local_act;
    if (act) {
        local_act = *act;
        /* POSIX callers do not initialize sa_restorer (may hold stack garbage). */
        local_act.sa_restorer = sigreturn_trampoline;
        local_act.sa_flags |= SA_RESTORER;
        act = &local_act;
    }
    int64_t ret = syscall4(SYS_sigaction, (uint64_t)signum,
                           (uint64_t)(uintptr_t)act,
                           (uint64_t)(uintptr_t)oldact,
                           sizeof(sigset_t));
    if (ret < 0) {
        errno = (int)(-ret);
        return -1;
    }
    return 0;
}
