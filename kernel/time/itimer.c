#include <time/itimer.h>
#include <time/timer.h>
#include <arch/irq.h>
#include <errno.h>
#include <sched/task.h>

static void itimer_ns_to_timeval_ceil(uint64_t ns, struct timeval *tv)
{
    uint64_t us = (ns / 1000ULL) + ((ns % 1000ULL) ? 1ULL : 0ULL);
    tv->tv_sec = us / 1000000ULL;
    tv->tv_usec = us % 1000000ULL;
}

static void itimer_ticks_to_timeval(uint64_t ticks, struct timeval *tv)
{
    tv->tv_sec = ticks / OS01_TICK_HZ;
    tv->tv_usec = (ticks % OS01_TICK_HZ) * (1000000ULL / OS01_TICK_HZ);
}

static bool itimer_valid_which(int which)
{
    return which == ITIMER_REAL || which == ITIMER_VIRTUAL || which == ITIMER_PROF;
}

void itimer_task_exit(struct task_struct *t)
{
    if (!t)
        return;
    itimer_real_disarm(t);
    t->it_virt_expire_ticks = 0;
    t->it_virt_interval_ticks = 0;
    t->it_prof_expire_ticks = 0;
    t->it_prof_interval_ticks = 0;
}

void itimer_virt_prof_tick(struct task_struct *cur, bool in_user)
{
    if (!cur || (cur->flags & PF_KTHREAD))
        return;

    if (in_user && cur->it_virt_expire_ticks > 0) {
        cur->it_virt_expire_ticks--;
        if (cur->it_virt_expire_ticks == 0) {
            __atomic_fetch_or(&cur->signal, (int64_t)SIG_BIT(SIGVTALRM), __ATOMIC_RELEASE);
            cur->it_virt_expire_ticks = cur->it_virt_interval_ticks;
        }
    }

    if (cur->it_prof_expire_ticks > 0) {
        cur->it_prof_expire_ticks--;
        if (cur->it_prof_expire_ticks == 0) {
            __atomic_fetch_or(&cur->signal, (int64_t)SIG_BIT(SIGPROF), __ATOMIC_RELEASE);
            cur->it_prof_expire_ticks = cur->it_prof_interval_ticks;
        }
    }
}

int64_t itimer_sys_setitimer(int which, const struct itimerval *knew,
                             struct itimerval *kold)
{
    if (!itimer_valid_which(which))
        return -EINVAL;

    struct itimerval zero = { { 0, 0 }, { 0, 0 } };
    const struct itimerval *src = knew ? knew : &zero;

    uint64_t val_ns = 0;
    uint64_t iv_ns = 0;
    if (!itimer_timeval_to_ns(&src->it_value, &val_ns) ||
        !itimer_timeval_to_ns(&src->it_interval, &iv_ns))
        return -EINVAL;

    task_t *t = current;
    if (!t)
        return -EINVAL;

    if (which == ITIMER_REAL) {
        uint64_t old_ns = 0;
        uint64_t old_iv_ns = 0;
        int rc = itimer_real_set(t, val_ns, iv_ns,
                                 kold ? &old_ns : NULL,
                                 kold ? &old_iv_ns : NULL);
        if (rc < 0)
            return rc;
        if (kold) {
            itimer_ns_to_timeval_ceil(old_ns, &kold->it_value);
            itimer_ns_to_timeval_ceil(old_iv_ns, &kold->it_interval);
        }
        return 0;
    }

    uint64_t val_ticks = itimer_ns_to_ticks_ceil(val_ns);
    uint64_t iv_ticks = itimer_ns_to_ticks_ceil(iv_ns);
    uint64_t old_val_ticks = 0;
    uint64_t old_iv_ticks = 0;

    arch_irq_state_t irq = arch_local_irq_save();
    if (which == ITIMER_VIRTUAL) {
        old_val_ticks = t->it_virt_expire_ticks;
        old_iv_ticks = t->it_virt_interval_ticks;
        t->it_virt_expire_ticks = val_ticks;
        t->it_virt_interval_ticks = iv_ticks;
    } else {
        old_val_ticks = t->it_prof_expire_ticks;
        old_iv_ticks = t->it_prof_interval_ticks;
        t->it_prof_expire_ticks = val_ticks;
        t->it_prof_interval_ticks = iv_ticks;
    }
    arch_local_irq_restore(irq);

    if (kold) {
        itimer_ticks_to_timeval(old_val_ticks, &kold->it_value);
        itimer_ticks_to_timeval(old_iv_ticks, &kold->it_interval);
    }
    return 0;
}

int64_t itimer_sys_getitimer(int which, struct itimerval *kout)
{
    if (!itimer_valid_which(which))
        return -EINVAL;
    if (!kout)
        return -EFAULT;

    task_t *t = current;
    if (!t)
        return -EINVAL;

    if (which == ITIMER_REAL) {
        uint64_t rem_ns = 0;
        uint64_t iv_ns = 0;
        itimer_real_get(t, &rem_ns, &iv_ns);
        itimer_ns_to_timeval_ceil(rem_ns, &kout->it_value);
        itimer_ns_to_timeval_ceil(iv_ns, &kout->it_interval);
        return 0;
    }

    uint64_t val_ticks = 0;
    uint64_t iv_ticks = 0;
    arch_irq_state_t irq = arch_local_irq_save();
    if (which == ITIMER_VIRTUAL) {
        val_ticks = t->it_virt_expire_ticks;
        iv_ticks = t->it_virt_interval_ticks;
    } else {
        val_ticks = t->it_prof_expire_ticks;
        iv_ticks = t->it_prof_interval_ticks;
    }
    arch_local_irq_restore(irq);

    itimer_ticks_to_timeval(val_ticks, &kout->it_value);
    itimer_ticks_to_timeval(iv_ticks, &kout->it_interval);
    return 0;
}

int64_t itimer_sys_alarm(unsigned int sec)
{
    task_t *t = current;
    if (!t)
        return 0;

    uint64_t delay_ns = (uint64_t)sec * 1000000000ULL;
    uint64_t old_ns = 0;
    int rc = itimer_real_set(t, delay_ns, 0, &old_ns, NULL);
    if (rc < 0)
        return rc;

    uint64_t rem_sec = itimer_alarm_round_sec(old_ns);
    if (rem_sec > (uint64_t)UINT32_MAX)
        rem_sec = (uint64_t)UINT32_MAX;
    return (int64_t)(unsigned int)rem_sec;
}
