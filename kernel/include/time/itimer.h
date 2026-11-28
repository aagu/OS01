#ifndef _KERNEL_TIME_ITIMER_H
#define _KERNEL_TIME_ITIMER_H

#include <stdbool.h>
#include <stdint.h>
#include <time/clockevent.h>
#include <uapi/time.h>

#define ITIMER_TICK_PERIOD_NS (1000000000ULL / OS01_TICK_HZ) /* 10ms */

/* 值域换算：delay_ns → 入队 tick 数（非零 delay 最少 1 tick）；上取整 */
static inline uint64_t itimer_ns_to_ticks_ceil(uint64_t delay_ns)
{
    if (delay_ns == 0)
        return 0;
    return (delay_ns / ITIMER_TICK_PERIOD_NS) +
           ((delay_ns % ITIMER_TICK_PERIOD_NS) ? 1ULL : 0ULL);
}

/* 周期锚定：deadline 起步、找第一个严格 > now 的锚点；无循环。
   返回 0 = 周期已超出可表示范围，调用方必须关闭定时器（spec §5.3.5）。*/
static inline uint64_t itimer_next_anchor(uint64_t now_ns, uint64_t deadline_ns,
                                          uint64_t interval_ns)
{
    if (interval_ns == 0)
        return 0;
    if (now_ns < deadline_ns)
        return deadline_ns;
    uint64_t elapsed = now_ns - deadline_ns;
    uint64_t step = interval_ns - (elapsed % interval_ns);
    if (step > UINT64_MAX - now_ns)
        return 0;
    return now_ns + step;
}

/* alarm 返回值：v6.12 alarm_setitimer 规则逐字 */
static inline uint64_t itimer_alarm_round_sec(uint64_t rem_ns)
{
    if (rem_ns == 0)
        return 0;
    uint64_t sec = rem_ns / 1000000000ULL;
    uint64_t sub = rem_ns % 1000000000ULL;
    if (sec == 0 || sub >= 500000000ULL)
        sec++;
    return sec;
}

/* timeval 校验/换算：tv_usec >= 1000000 或 tv_sec > INT64_MAX 拒（含负值编码）；
   to_ns 溢出安全（sec*1e9+usec*1e3 不溢出），上限 = UINT64_MAX/2 ns */
static inline bool itimer_timeval_valid(const struct timeval *tv)
{
    if (!tv)
        return false;
    return tv->tv_sec <= (uint64_t)INT64_MAX && tv->tv_usec < 1000000ULL;
}

static inline bool itimer_timeval_to_ns(const struct timeval *tv, uint64_t *out)
{
    if (!itimer_timeval_valid(tv) || !out)
        return false;
    const uint64_t max_ns = UINT64_MAX / 2ULL;
    if (tv->tv_sec > max_ns / 1000000000ULL)
        return false;
    uint64_t sec_ns = tv->tv_sec * 1000000000ULL;
    uint64_t usec_ns = tv->tv_usec * 1000ULL;
    if (usec_ns > max_ns - sec_ns)
        return false;
    *out = sec_ns + usec_ns;
    return true;
}

/* now + delay 不溢出且 delay ≤ 上限；用于入队前核验（spec §5.3.5 末条）*/
static inline bool itimer_delay_representable(uint64_t now_ns, uint64_t delay_ns)
{
    return delay_ns <= (UINT64_MAX / 2ULL) && delay_ns <= (UINT64_MAX - now_ns);
}

static inline uint64_t itimer_remaining_ns(bool queued, uint64_t now_ns, uint64_t deadline_ns)
{
    if (!queued)
        return 0;
    if (now_ns >= deadline_ns)
        return 1000ULL;
    return deadline_ns - now_ns;
}

/* 已排队且到期：ns 快照为 1000，µs 结果为 1；
   未排队 → 0；否则 ns 上取整到 µs（spec §5.3.5 第三条）*/
static inline uint64_t itimer_remaining_us(bool queued, uint64_t now_ns,
                                           uint64_t deadline_ns)
{
    uint64_t rem_ns = itimer_remaining_ns(queued, now_ns, deadline_ns);
    if (rem_ns == 0)
        return 0;
    return (rem_ns / 1000ULL) + ((rem_ns % 1000ULL) ? 1ULL : 0ULL);
}

struct task_struct;

/* Disarm all interval timers for an exiting task before ZOMBIE publication. */
void itimer_task_exit(struct task_struct *t);

/* Per-tick VIRTUAL/PROF accounting & expiration from IRQ context (spec §5.4.1). */
void itimer_virt_prof_tick(struct task_struct *cur, bool in_user);

int64_t itimer_sys_setitimer(int which, const struct itimerval *knew,
                             struct itimerval *kold);
int64_t itimer_sys_getitimer(int which, struct itimerval *kout);
int64_t itimer_sys_alarm(unsigned int sec);

#endif
