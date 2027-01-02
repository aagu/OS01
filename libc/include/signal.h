#ifndef _SIGNAL_H
#define _SIGNAL_H

#include <sys/cdefs.h>
#include <sys/types.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Signal numbers */
#define SIGHUP    1
#define SIGINT    2
#define SIGQUIT   3
#define SIGILL    4
#define SIGTRAP   5
#define SIGABRT   6
#define SIGBUS    7
#define SIGFPE    8
#define SIGKILL   9
#define SIGUSR1  10
#define SIGSEGV  11
#define SIGUSR2  12
#define SIGPIPE  13
#define SIGALRM  14
#define SIGTERM  15
#define SIGSTKFLT 16
#define SIGCHLD  17
#define SIGCONT  18
#define SIGSTOP  19
#define SIGTSTP  20
#define SIGTTIN  21
#define SIGTTOU  22
#define SIGURG   23
#define SIGXCPU  24
#define SIGXFSZ  25
#define SIGVTALRM 26
#define SIGPROF  27
#define SIGWINCH 28
#define SIGPOLL  29
#define SIGPWR   30
#define SIGSYS   31

/* Real-time signals (POSIX.1b) */
#define SIGRTMIN  34
#define SIGRTMAX  64
#define NSIG      65

#ifndef SIGQUEUE_MAX
#define SIGQUEUE_MAX 32
#endif
#ifndef _POSIX_SIGQUEUE_MAX
#define _POSIX_SIGQUEUE_MAX 32
#endif

/* sigset_t - signal set type (64-bit bitmask covering signals 1..64) */
typedef unsigned long sigset_t;

/* sigprocmask how values */
#define SIG_BLOCK    0
#define SIG_UNBLOCK  1
#define SIG_SETMASK  2

int sigprocmask(int how, const sigset_t *set, sigset_t *oldset);

/* Special signal handler values */
#define SIG_DFL  ((void (*)(int))0)
#define SIG_IGN  ((void (*)(int))1)
#define SIG_ERR  ((void (*)(int))-1)

/* sigaction flags */
#define SA_NOCLDSTOP  1
#define SA_NOCLDWAIT  2
#define SA_SIGINFO    4
#define SA_RESTORER   0x04000000
#define SA_RESTART    0x10000000
#define SA_NODEFER    0x40000000
#define SA_RESETHAND  0x80000000

/* si_code values */
#define SI_USER    0
#define SI_KERNEL  0x80
#define SI_QUEUE   (-1)
#define SI_TIMER   (-2)
#define SI_TKILL   (-6)

#ifndef _OS01_SIGINFO_DEFINED
#define _OS01_SIGINFO_DEFINED
union sigval {
    int   sival_int;
    void *sival_ptr;
};

typedef struct siginfo {
    int si_signo;
    int si_errno;
    int si_code;
    int _pad0;
    union {
        int _pad[28];
        struct {
            int32_t      _pid;
            uint32_t     _uid;
            union sigval _sigval;
        } _rt;
        struct {
            void        *_addr;
        } _sigfault;
        struct {
            int32_t      _pid;
            uint32_t     _uid;
            int32_t      _status;
        } _sigchld;
    } _sifields;
} siginfo_t;

#define si_pid    _sifields._rt._pid
#define si_uid    _sifields._rt._uid
#define si_value  _sifields._rt._sigval
#define si_int    _sifields._rt._sigval.sival_int
#define si_ptr    _sifields._rt._sigval.sival_ptr
#define si_addr   _sifields._sigfault._addr
#define si_status _sifields._sigchld._status
#endif

/* sigaction structure (32 bytes, matches Linux x86_64/aarch64 ABI) */
struct sigaction {
    union {
        void (*sa_handler)(int);
        void (*sa_sigaction)(int, siginfo_t *, void *);
    };
    uint64_t   sa_flags;
    void     (*sa_restorer)(void);
    sigset_t   sa_mask;
};

int sigaction(int signum, const struct sigaction *act, struct sigaction *oldact);
int sigqueue(pid_t pid, int sig, const union sigval value);
int kill(int64_t pid, int sig);

/* BSD-style signal */
typedef void (*sighandler_t)(int);
sighandler_t signal(int signum, sighandler_t handler);

/* sigreturn trampoline — provided by crt, linked into every user program */
extern void sigreturn_trampoline(void);

/* Signal set manipulation */
#define sigemptyset(set) (*(set) = 0)
#define sigfillset(set)  (*(set) = ~0UL)
#define sigaddset(set, n) (*(set) |= (1UL << ((n)-1)))
#define sigdelset(set, n) (*(set) &= ~(1UL << ((n)-1)))
#define sigismember(set, n) (!!(*(set) & (1UL << ((n)-1))))

int raise(int sig);
int sigsuspend(const sigset_t *mask);
int sigpending(sigset_t *set);

#ifdef __cplusplus
}
#endif

#endif /* _SIGNAL_H */
