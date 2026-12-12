#ifndef _SYS_RESOURCE_H
#define _SYS_RESOURCE_H 1

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/time.h>
#include <stdint.h>

/* Linux-compatible rusage layout; must match kernel/include/uapi/resource.h. */
#ifndef _OS01_RUSAGE_DEFINED
#define _OS01_RUSAGE_DEFINED
struct rusage {
    struct timeval ru_utime;
    struct timeval ru_stime;
    int64_t ru_maxrss;
    int64_t ru_ixrss;
    int64_t ru_idrss;
    int64_t ru_isrss;
    int64_t ru_minflt;
    int64_t ru_majflt;
    int64_t ru_nswap;
    int64_t ru_inblock;
    int64_t ru_oublock;
    int64_t ru_msgsnd;
    int64_t ru_msgrcv;
    int64_t ru_nsignals;
    int64_t ru_nvcsw;
    int64_t ru_nivcsw;
};
#endif

#define RLIMIT_CPU   0
#define RLIMIT_FSIZE 1
#define RLIMIT_DATA  2
#define RLIMIT_STACK 3
#define RLIMIT_CORE  4
#define RLIMIT_RSS   5
#define RLIMIT_NPROC 6
#define RLIMIT_NOFILE 7
#define RLIMIT_MEMLOCK 8
#define RLIMIT_AS    9
#define RLIMIT_MSGQUEUE 12
#define RLIMIT_NICE  13
#define RLIMIT_RTPRIO 14
#define RLIMIT_SIGPENDING 15

#define RLIM_INFINITY ((unsigned long)-1)

typedef unsigned long rlim_t;

struct rlimit {
    unsigned long rlim_cur;
    unsigned long rlim_max;
};

#ifndef _OS01_RLIMIT64_DEFINED
#define _OS01_RLIMIT64_DEFINED
struct os01_rlimit64 {
    uint64_t cur;
    uint64_t max;
};
#endif

#ifdef __cplusplus
extern "C" {
#endif
int getrlimit(int resource, struct rlimit *rlim);
int setrlimit(int resource, const struct rlimit *rlim);
#ifdef __cplusplus
}
#endif

#endif /* _SYS_RESOURCE_H */
