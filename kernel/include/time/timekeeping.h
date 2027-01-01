#ifndef _KERNEL_TIMEKEEPING_H
#define _KERNEL_TIMEKEEPING_H

#include <stdint.h>
#include <stdbool.h>
#include <driver/rtc.h>

/* Convert a broken-down RTC datetime (UTC) to Unix epoch seconds.
 * Returns false if any field is out of range or before 1970-01-01. */
bool timekeeping_datetime_to_epoch(const datetime_t *dt, uint64_t *epoch_sec_out);

/* Convert Unix epoch seconds (UTC, >= 0) to broken-down datetime_t.
 * Exact inverse of timekeeping_datetime_to_epoch(); populates
 * century = full_year / 100 and year = full_year % 100.
 * Returns false if out is NULL or full_year exceeds 9999. */
bool timekeeping_epoch_to_datetime(uint64_t epoch_sec, datetime_t *out);

/* Anchor wall-clock time from the platform RTC + monotonic clocksource. */
void timekeeping_init(void);

/* Current wall-clock time in nanoseconds since 1970-01-01T00:00:00Z.
 * Falls back to arch_clocksource_read_ns() when no RTC is available. */
uint64_t timekeeping_real_ns(void);

/* Upper bound on settable wall-clock epoch seconds (~year 2540) to prevent
 * uint64_t nanosecond overflow and datetime conversion out-of-range. */
#define TIMEKEEPING_MAX_EPOCH_SEC 18000000000ULL
#define TIMEKEEPING_MAX_WALL_NS   (TIMEKEEPING_MAX_EPOCH_SEC * 1000000000ULL + 999999999ULL)

/* Set wall-clock time (nanoseconds since 1970-01-01T00:00:00Z) and
 * best-effort write back to the platform RTC. Returns 0 or -EINVAL. */
int timekeeping_set_real_ns(uint64_t wall_ns);

/* True if wall-clock time was anchored from an RTC or set via syscall. */
bool timekeeping_has_rtc(void);

#endif /* _KERNEL_TIMEKEEPING_H */
