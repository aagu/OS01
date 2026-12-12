#ifndef _KERNEL_RTC_H
#define _KERNEL_RTC_H

#include <stdint.h>
#include <stdbool.h>

// ─────────────────────────────────────────────────────────
//  RTC — arch-neutral public API
//
//  OS01's RTC abstraction covers "read/write wall-clock datetime".
//  The hardware-specific register layout (CMOS indices, BCD packing,
//  PL031 MMIO, etc.) is invisible to kernel code outside the
//  per-arch rtc_*.c file.
//
//  Contract: each arch implements rtc_read_datetime /
//  rtc_write_datetime directly (no dispatch layer):
//
//    - x86_64: kernel/arch/x86_64/platform/rtc_cmos.c
//      (PC-AT CMOS RTC, ports 0x70/0x71)
//    - aarch64: kernel/arch/aarch64/platform/rtc.c
//      (PL031 MMIO / RPi5 PMIC mailbox / UEFI boot-time TLV)
//
//  Return convention: `true` if the read/write succeeded; `false`
//  if the arch has no RTC wired up (or dt is NULL). Callers should
//  treat `false` as "no wall clock available" and either fall back
//  to monotonic uptime or simply log.
// ─────────────────────────────────────────────────────────

typedef struct datetime
{
    uint8_t century;
    uint8_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} datetime_t;

bool rtc_read_datetime(datetime_t *dt);
bool rtc_write_datetime(const datetime_t *dt);

#endif /* _KERNEL_RTC_H */
