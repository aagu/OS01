#include <syscall/dispatch.h>
#include <uapi/syscall.h>
#include <errno.h>
#include <sched/task.h>
#include <memory/uaccess.h>
#include <uapi/time.h>
#include <arch/clocksource.h>
#include <time/timekeeping.h>
#include <time/itimer.h>
#include <log/log.h>
#include <string.h>

// ── nanosleep blocker condition ────────────────────────────
// Condition callback for blocker_wait(): true once the sleep deadline
// (current->wakeup_ns) has been reached.  sched_unblock_blocked()
// runs this from every schedule() (i.e. every tick) and wakes the
// sleeping task when it returns true.
static bool nanosleep_should_unblock(struct task_struct *waiter)
{
    return arch_clocksource_read_ns() >= waiter->wakeup_ns;
}

int64_t sys_time_dispatch(syscall_ctx_t *ctx)
{
    int64_t syscall_result = -EINVAL;
    switch (ctx->nr) {
    case SYS_time: {
        // time(time_t *tloc) → wall-clock seconds since Unix epoch.
        uint64_t sec = timekeeping_real_ns() / 1000000000ULL;
        uint64_t *tloc = (uint64_t *)ctx->args[0];
        if (tloc) {
            ssize_t r = copy_to_user_ft(tloc, &sec, sizeof(sec));
            if (r < 0) { syscall_result = r; break; }
        }
        syscall_result = (int64_t)sec;
        break;
    }
    case SYS_gettimeofday: {
        // gettimeofday(struct timeval *tv, struct timezone *tz) → 0.
        // Both pointers may be NULL (POSIX).
        uint64_t ns = timekeeping_real_ns();
        struct timeval *tv = (struct timeval *)ctx->args[0];
        struct timezone *tz = (struct timezone *)ctx->args[1];
        if (tv) {
            struct timeval ktv = {
                .tv_sec  = ns / 1000000000ULL,
                .tv_usec = (ns % 1000000000ULL) / 1000ULL,
            };
            ssize_t r = copy_to_user_ft(tv, &ktv, sizeof(ktv));
            if (r < 0) { syscall_result = r; break; }
        }
        if (tz) {
            struct timezone ktz = { 0, 0 };
            ssize_t r = copy_to_user_ft(tz, &ktz, sizeof(ktz));
            if (r < 0) { syscall_result = r; break; }
        }
        syscall_result = 0;
        break;
    }
    case SYS_nanosleep: {
        // nanosleep(const struct timespec *req, struct timespec *rem).
        // req → kernel copy; rem ← kernel copy on -EINTR (NULL legal).
        const struct timespec *req = (const struct timespec *)ctx->args[0];
        struct timespec *rem = (struct timespec *)ctx->args[1];
        uint64_t ns = 0;
        if (req) {
            // entry fast reject: 16 B must be mapped readable
            if (!syscall_check_user_range((uint64_t)req, sizeof(*req), false)) {
                syscall_result = -EFAULT;
                break;
            }
            struct timespec kreq;
            if (copy_from_user_ft(&kreq, req, sizeof(kreq)) < 0) {
                syscall_result = -EFAULT;
                break;
            }
            ns = kreq.tv_sec * 1000000000ULL + kreq.tv_nsec;
        }

        uint64_t target_ns = arch_clocksource_read_ns() + ns;
        current->wakeup_ns = target_ns;

        // Real sleep via the blocker framework: sched_unblock_blocked()
        // (run from every schedule(), i.e. every tick) wakes us once
        // clocksource reaches target_ns.  The loop absorbs spurious wakes.
        int r;
        do {
            r = blocker_wait(nanosleep_should_unblock, BLOCKER_NANOSLEEP, true);
        } while (r == 0 && arch_clocksource_read_ns() < target_ns);
        current->wakeup_ns = 0;

        if (r == -EINTR) {
            // Interrupted by a signal before the deadline: report the
            // remaining time (guarded against unsigned underflow).
            uint64_t now_ns = arch_clocksource_read_ns();
            uint64_t remain_ns = (now_ns < target_ns) ? (target_ns - now_ns) : 0;
            if (rem) {
                struct timespec krem = {
                    .tv_sec  = remain_ns / 1000000000ULL,
                    .tv_nsec = remain_ns % 1000000000ULL,
                };
                ssize_t wr = copy_to_user_ft(rem, &krem, sizeof(krem));
                if (wr < 0) { syscall_result = wr; break; }
            }
            syscall_result = -EINTR;
        } else {
            syscall_result = 0;
        }
        break;
    }
    case SYS_times: {
        // times(struct tms *buf) — stub: return 0.
        // NULL → skip; otherwise zero-init user struct.
        struct tms *buf = (struct tms *)ctx->args[0];
        if (buf) {
            struct tms kbuf;
            memset(&kbuf, 0, sizeof(kbuf));
            ssize_t r = copy_to_user_ft(buf, &kbuf, sizeof(kbuf));
            if (r < 0) { syscall_result = r; break; }
        }
        syscall_result = 0;
        break;
    }
    case SYS_alarm:
        syscall_result = itimer_sys_alarm((unsigned int)ctx->args[0]);
        break;
    case SYS_setitimer: {
        int which = (int)ctx->args[0];
        const struct itimerval *unew = (const struct itimerval *)ctx->args[1];
        struct itimerval *uold = (struct itimerval *)ctx->args[2];
        if (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF) {
            syscall_result = -EINVAL;
            break;
        }
        struct itimerval knew;
        if (!unew) {
            static int null_new_logged = 0;
            if (!__atomic_exchange_n(&null_new_logged, 1, __ATOMIC_RELAXED))
                log_info("setitimer: NULL new treated as disarm\n");
            memset(&knew, 0, sizeof(knew));
        } else {
            if (!syscall_check_user_range((uint64_t)unew, sizeof(knew), false) ||
                copy_from_user_ft(&knew, unew, sizeof(knew)) < 0) {
                syscall_result = -EFAULT;
                break;
            }
        }
        struct itimerval kold;
        int64_t rc = itimer_sys_setitimer(which, &knew, uold ? &kold : NULL);
        if (rc < 0) {
            syscall_result = rc;
            break;
        }
        if (uold) {
            if (!syscall_check_user_range((uint64_t)uold, sizeof(kold), true) ||
                copy_to_user_ft(uold, &kold, sizeof(kold)) < 0) {
                syscall_result = -EFAULT;
                break;
            }
        }
        syscall_result = 0;
        break;
    }
    case SYS_getitimer: {
        int which = (int)ctx->args[0];
        struct itimerval *ucur = (struct itimerval *)ctx->args[1];
        if (which != ITIMER_REAL && which != ITIMER_VIRTUAL && which != ITIMER_PROF) {
            syscall_result = -EINVAL;
            break;
        }
        if (!ucur) {
            syscall_result = -EFAULT;
            break;
        }
        struct itimerval kcur;
        int64_t rc = itimer_sys_getitimer(which, &kcur);
        if (rc < 0) {
            syscall_result = rc;
            break;
        }
        if (!syscall_check_user_range((uint64_t)ucur, sizeof(kcur), true) ||
            copy_to_user_ft(ucur, &kcur, sizeof(kcur)) < 0) {
            syscall_result = -EFAULT;
            break;
        }
        syscall_result = 0;
        break;
    }
    default:
        break;
    }
    return syscall_result;
}
