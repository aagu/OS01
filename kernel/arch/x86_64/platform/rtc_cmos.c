/* kernel/arch/x86_64/platform/rtc_cmos.c -- x86_64 implementation of the
 * arch-neutral RTC wall-clock contract (kernel/include/driver/rtc.h).
 *
 * Implements rtc_read_datetime / rtc_write_datetime directly on the
 * legacy PC-AT CMOS RTC (I/O ports 0x70 / 0x71). All register numbers,
 * the BCD-vs-binary toggle (status register B bit 2), and the
 * "update in progress" check (status register A bit 7) are
 * specific to the MC146818 family and stay local to this file.
 */

#include <arch/x86_64/port_io.h>         // arch_inb / arch_outb (port I/O)
#include <arch/irq.h>        // arch_local_irq_save / arch_local_irq_restore
#include <arch/spinlock.h>   // spinlock_T / SPINLOCK_INIT
#include <driver/rtc.h>      // datetime_t

static spinlock_T cmos_lock = SPINLOCK_INIT;

// PC-AT CMOS RTC port pair. Local to this file -- never escape.
#define CMOS_ADDR 0x70u
#define CMOS_DATA 0x71u

// Bit 7 of register A is the "update in progress" flag. Polled
// before reading the date/time registers so a multi-byte read
// doesn't straddle an update cycle and yield garbage.
#define CMOS_STA_A_UIP  (1u << 7)

// Bit 1 of register B selects 24-hour (1) vs 12-hour (0) mode.
// Bit 2 of register B selects binary (1) vs BCD (0) encoding.
#define CMOS_STA_B_24H  (1u << 1)
#define CMOS_STA_B_BIN  (1u << 2)
#define CMOS_HOUR_PM    0x80u

// CMOS register indices for date/time. Local to MC146818.
#define CMOS_REG_SECOND    0x00u
#define CMOS_REG_MINUTE    0x02u
#define CMOS_REG_HOUR      0x04u
#define CMOS_REG_DAY       0x07u
#define CMOS_REG_MONTH     0x08u
#define CMOS_REG_YEAR      0x09u
#define CMOS_REG_STATUS_A  0x0Au
#define CMOS_REG_STATUS_B  0x0Bu
#define CMOS_REG_CENTURY   0x32u

// BCD→binary: two-digit packed BCD → 0..99.
#define BCD2BIN(v)  ((uint8_t)(((v) & 0x0fu) + (((v) >> 4) & 0x0fu) * 10u))
#define BIN2BCD(v)  ((uint8_t)((((v) / 10u) << 4) | ((v) % 10u)))

static inline uint8_t cmos_read(uint8_t reg)
{
    arch_irq_state_t flags = arch_local_irq_save();
    arch_outb(CMOS_ADDR, (uint8_t)(0x80u | reg));   // 0x80 = NMI disable bit
    uint8_t val = arch_inb(CMOS_DATA);
    arch_local_irq_restore(flags);
    return val;
}

static inline void cmos_write(uint8_t reg, uint8_t val)
{
    arch_irq_state_t flags = arch_local_irq_save();
    arch_outb(CMOS_ADDR, (uint8_t)(0x80u | reg));
    arch_outb(CMOS_DATA, val);
    arch_local_irq_restore(flags);
}

static inline bool cmos_is_updating(void)
{
    return (cmos_read(CMOS_REG_STATUS_A) & CMOS_STA_A_UIP) != 0;
}

static void cmos_sample_raw(datetime_t *raw, uint8_t *status_b)
{
    while (cmos_is_updating()) { /* spin */ }

    raw->second  = cmos_read(CMOS_REG_SECOND);
    raw->minute  = cmos_read(CMOS_REG_MINUTE);
    raw->hour    = cmos_read(CMOS_REG_HOUR);
    raw->day     = cmos_read(CMOS_REG_DAY);
    raw->month   = cmos_read(CMOS_REG_MONTH);
    raw->year    = cmos_read(CMOS_REG_YEAR);
    raw->century = cmos_read(CMOS_REG_CENTURY);
    *status_b    = cmos_read(CMOS_REG_STATUS_B);
}

static bool cmos_raw_equal(const datetime_t *a, const datetime_t *b)
{
    return a->second  == b->second  &&
           a->minute  == b->minute  &&
           a->hour    == b->hour    &&
           a->day     == b->day     &&
           a->month   == b->month   &&
           a->year    == b->year    &&
           a->century == b->century;
}

bool rtc_read_datetime(datetime_t *out)
{
    if (!out)
        return false;

    datetime_t cur, prev;
    uint8_t status_b = 0;

    cmos_sample_raw(&cur, &status_b);
    for (int tries = 0; tries < 8; tries++) {
        prev = cur;
        cmos_sample_raw(&cur, &status_b);
        if (cmos_raw_equal(&cur, &prev))
            break;
    }

    uint8_t hour_pm = cur.hour & CMOS_HOUR_PM;
    uint8_t hour_val = (status_b & CMOS_STA_B_24H) ? cur.hour
                                                   : (uint8_t)(cur.hour & ~CMOS_HOUR_PM);

    if ((status_b & CMOS_STA_B_BIN) == 0) {
        cur.second  = BCD2BIN(cur.second);
        cur.minute  = BCD2BIN(cur.minute);
        hour_val    = BCD2BIN(hour_val);
        cur.day     = BCD2BIN(cur.day);
        cur.month   = BCD2BIN(cur.month);
        cur.year    = BCD2BIN(cur.year);
        cur.century = BCD2BIN(cur.century);
    }

    if ((status_b & CMOS_STA_B_24H) == 0) {
        if (hour_pm && hour_val < 12u)
            hour_val = (uint8_t)(hour_val + 12u);
        else if (!hour_pm && hour_val == 12u)
            hour_val = 0u;
    }

    out->century = (cur.century >= 19u && cur.century <= 21u) ? cur.century : 0u;
    out->year    = cur.year;
    out->month   = cur.month;
    out->day     = cur.day;
    out->hour    = hour_val;
    out->minute  = cur.minute;
    out->second  = cur.second;
    return true;
}

bool rtc_write_datetime(const datetime_t *in)
{
    if (!in)
        return false;
    if (in->month < 1u || in->month > 12u ||
        in->day < 1u || in->day > 31u ||
        in->hour > 23u || in->minute > 59u || in->second > 59u ||
        in->year > 99u || in->century > 99u)
        return false;

    arch_irq_state_t flags = arch_local_irq_save();
    spin_lock(&cmos_lock);

    unsigned tries = 0;
    while (cmos_is_updating()) {
        if (++tries >= 100000u) {
            spin_unlock(&cmos_lock);
            arch_local_irq_restore(flags);
            return false;
        }
    }

    uint8_t status_b = cmos_read(CMOS_REG_STATUS_B);
    uint8_t sec  = in->second;
    uint8_t min  = in->minute;
    uint8_t hour = in->hour;
    uint8_t day  = in->day;
    uint8_t mon  = in->month;
    uint8_t year = in->year;
    uint8_t cent = in->century;
    uint8_t pm_bit = 0u;

    if ((status_b & CMOS_STA_B_24H) == 0u) {
        if (hour >= 12u) {
            pm_bit = CMOS_HOUR_PM;
            if (hour > 12u)
                hour = (uint8_t)(hour - 12u);
        } else if (hour == 0u) {
            hour = 12u;
        }
    }

    if ((status_b & CMOS_STA_B_BIN) == 0u) {
        sec  = BIN2BCD(sec);
        min  = BIN2BCD(min);
        hour = BIN2BCD(hour);
        day  = BIN2BCD(day);
        mon  = BIN2BCD(mon);
        year = BIN2BCD(year);
        if (cent != 0u)
            cent = BIN2BCD(cent);
    }

    hour |= pm_bit;

    cmos_write(CMOS_REG_SECOND, sec);
    cmos_write(CMOS_REG_MINUTE, min);
    cmos_write(CMOS_REG_HOUR,   hour);
    cmos_write(CMOS_REG_DAY,    day);
    cmos_write(CMOS_REG_MONTH,  mon);
    cmos_write(CMOS_REG_YEAR,   year);
    if (in->century != 0u)
        cmos_write(CMOS_REG_CENTURY, cent);

    spin_unlock(&cmos_lock);
    arch_local_irq_restore(flags);
    return true;
}
