#ifndef _UAPI_RESOURCE_H
#define _UAPI_RESOURCE_H

#include <stdint.h>
#include <uapi/time.h>

/* Linux-compatible wait4()/getrusage() resource usage.  OS01 only
 * accounts ru_utime/ru_stime; the rest is zero-filled. */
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

#define OS01_RLIMIT_NOFILE   7
#define OS01_RLIM_INFINITY   UINT64_MAX

#ifndef _OS01_RLIMIT64_DEFINED
#define _OS01_RLIMIT64_DEFINED
struct os01_rlimit64 {
    uint64_t cur;
    uint64_t max;
};
#endif

#endif /* _UAPI_RESOURCE_H */
