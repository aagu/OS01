#ifndef OS01_USER_COMMON_TIME_SYNC_H
#define OS01_USER_COMMON_TIME_SYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TIME_SYNC_FLOOR_EPOCH 1735689600ULL /* 2025-01-01T00:00:00Z */
#define TIME_SYNC_CEIL_EPOCH  4102444800ULL /* 2100-01-01T00:00:00Z */

int time_sync_get_realtime_epoch(uint64_t *out_epoch);
int time_sync_parse_sntp_reply(const uint8_t *buf, size_t len,
                               const uint8_t expected_orig[8],
                               uint64_t *out_epoch);
int time_sync_parse_http_date(const char *val, uint64_t *out_epoch);
int time_sync_parse_http_date_headers(const char *headers, size_t len,
                                      uint64_t *out_epoch);

/* Calibrate CLOCK_REALTIME via SNTP v4 (UDP/123) with HTTP/1.0 HEAD Date:
 * fallback. Returns 0 on success, -1 on failure. */
int time_sync_now(const char *ntp_override,
                  const char *http_override,
                  bool quiet,
                  uint64_t *out_epoch);

/* Optional progress notification for interactive callers.  The callback
 * receives a short stage name while probing, and NULL right before
 * time_sync_now prints its result (or returns). */
typedef void (*time_sync_progress_fn)(const char *stage, void *arg);
void time_sync_set_progress_callback(time_sync_progress_fn fn, void *arg);

#ifdef OS01_HOST_TEST
void time_sync_set_hooks(int (*get_rt)(uint64_t *out_epoch),
                         int (*set_rt)(uint64_t epoch));
#endif

#endif /* OS01_USER_COMMON_TIME_SYNC_H */
