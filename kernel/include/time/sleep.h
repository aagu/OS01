#ifndef _KERNEL_TIME_SLEEP_H
#define _KERNEL_TIME_SLEEP_H

#include <stdint.h>

/*
 * Sleep for at least `ms` milliseconds.
 *
 * Once the scheduler and clocksource are active on a real task context,
 * sleeps via timer-backed wait_queue without busy-waiting. Before the
 * scheduler is running (early single-core boot), degrades to mdelay().
 */
void ksleep_ms(uint64_t ms);

#endif /* _KERNEL_TIME_SLEEP_H */
