#ifndef OS01_AARCH64_RTC_H
#define OS01_AARCH64_RTC_H

#include <stdbool.h>
#include <stdint.h>
#include <driver/rtc.h>

struct boot_context;

/* Prepare AArch64 RTC backends during arch_boot_controllers() (after dtb_init
 * and aarch64_rpi5_fb_prepare/bcm2835_mbox_prepare, before SUBSYS_PHASE_TIME).
 *
 * Backend priority in rtc_read_datetime():
 *   1. ARM PL031 MMIO RTC (`arm,pl031` in DTB, e.g. QEMU virt)
 *   2. Raspberry Pi 5 onboard PMIC RTC via VideoCore Property Mailbox
 *   3. UEFI RT->GetTime() snapshot passed via BOOT_EXT_A64_BOOT_TIME TLV
 */
void aarch64_rtc_prepare(const struct boot_context *bootctx);

/* Convert Unix epoch seconds (UTC, >= 0) to broken-down datetime_t.
 * Uses Howard Hinnant's civil-from-days algorithm (exact inverse of
 * timekeeping_datetime_to_epoch()).  Populates century = full_year / 100
 * and year = full_year % 100; returns false if out pointer is NULL or
 * full_year exceeds uint8_t century representation (> 9999). */
static inline bool aarch64_rtc_epoch_to_datetime(uint64_t epoch_sec, datetime_t *out)
{
    if (!out)
        return false;

    uint64_t days_u = epoch_sec / 86400ULL;
    uint64_t rem = epoch_sec % 86400ULL;

    /* Guard against overflow beyond year 9999 (days ~ 2,932,896). */
    if (days_u > 2932896ULL)
        return false;

    int64_t z = (int64_t)days_u + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);                  /* [0, 146096] */
    uint64_t yoe = (doe - doe / 1460ULL + doe / 36524ULL - doe / 146096ULL) / 365ULL;
    int64_t y = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365ULL * yoe + yoe / 4ULL - yoe / 100ULL);
    uint64_t mp = (5ULL * doy + 2ULL) / 153ULL;                   /* [0, 11] */
    uint64_t d = doy - (153ULL * mp + 2ULL) / 5ULL + 1ULL;        /* [1, 31] */
    uint64_t m = mp + (mp < 10ULL ? 3ULL : (uint64_t)-9);         /* [1, 12] */
    y += (m <= 2ULL) ? 1 : 0;

    if (y < 1970 || y > 9999)
        return false;

    out->century = (uint8_t)((uint64_t)y / 100ULL);
    out->year    = (uint8_t)((uint64_t)y % 100ULL);
    out->month   = (uint8_t)m;
    out->day     = (uint8_t)d;
    out->hour    = (uint8_t)(rem / 3600ULL);
    out->minute  = (uint8_t)((rem % 3600ULL) / 60ULL);
    out->second  = (uint8_t)(rem % 60ULL);
    return true;
}

#endif /* OS01_AARCH64_RTC_H */
