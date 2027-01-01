#ifndef _SYS_TIME_H
#define _SYS_TIME_H

#include <sys/cdefs.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _OS01_TIMEVAL_DEFINED
#define _OS01_TIMEVAL_DEFINED
struct timeval {
    uint64_t tv_sec;    /* seconds */
    uint64_t tv_usec;   /* microseconds */
};
#endif

#ifndef _OS01_TIMEZONE_DEFINED
#define _OS01_TIMEZONE_DEFINED
struct timezone {
    int tz_minuteswest; /* minutes west of Greenwich */
    int tz_dsttime;     /* type of DST correction */
};
#endif

#ifndef _OS01_TIMESPEC_DEFINED
#define _OS01_TIMESPEC_DEFINED
struct timespec {
    uint64_t tv_sec;    /* seconds */
    uint64_t tv_nsec;   /* nanoseconds */
};
#endif

#define ITIMER_REAL    0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF    2

#ifndef _OS01_ITIMERVAL_DEFINED
#define _OS01_ITIMERVAL_DEFINED
struct itimerval {
    struct timeval it_interval; /* reload */
    struct timeval it_value;    /* remaining / delay */
};
#endif

int gettimeofday(struct timeval *tv, struct timezone *tz);
int nanosleep(const struct timespec *req, struct timespec *rem);
int utimes(const char *filename, const struct timeval times[2]);
int setitimer(int which, const struct itimerval *new_value,
              struct itimerval *old_value);
int getitimer(int which, struct itimerval *curr_value);

/* clock_gettime(2) — clock ids */
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
int clock_gettime(int clk_id, struct timespec *tp);
int clock_settime(int clk_id, const struct timespec *tp);

#ifdef __cplusplus
}
#endif

#endif
