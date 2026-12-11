/* kernel/arch/aarch64/platform/rtc.c -- AArch64 strong override for the
 * arch-neutral RTC wall-clock hooks (kernel/include/arch/rtc.h).
 *
 * Hardware-first backend priority:
 *   1. ARM PrimeCell PL031 MMIO RTC (`arm,pl031` from DTB, e.g. QEMU virt)
 *   2. Raspberry Pi 5 PMIC RTC via BCM2835/BCM2712 Property Mailbox
 *      (RPI_FIRMWARE_GET_RTC_REG 0x00030087 / SET_RTC_REG 0x00038087, reg 0)
 *   3. UEFI RT->GetTime() snapshot carried in BOOT_EXT_A64_BOOT_TIME TLV
 *      (universal fallback for ACPI-only boards like Dragon Q8B or boards
 *       without an active hardware RTC driver), compensated by CNTPCT_EL0.
 *
 * All timestamps are treated as UTC without timezone overrides.
 */

#include <arch/rtc.h>
#include <arch/aarch64/rtc.h>
#include <arch/aarch64/bcm2835_mbox.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/boot_mmio.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/reg.h>
#include <arch/mmu.h>
#include <core/bootinfo.h>
#include <driver/rtc.h>
#include <log/log.h>
#include <time/timekeeping.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ARM PrimeCell PL031 register offsets */
#define PL031_RTCDR        0x000u  /* Data register: 32-bit Unix epoch seconds */
#define PL031_RTCLR        0x008u  /* Load register: set 32-bit Unix epoch seconds */
#define PL031_RTCCR        0x00Cu  /* Control register: bit 0 = RTC enable */
#define PL031_PERIPHID0    0xFE0u
#define PL031_PERIPHID1    0xFE4u
#define PL031_PERIPHID2    0xFE8u
#define PL031_PERIPHID3    0xFECu
#define PL031_MMIO_SIZE    0x1000u

/* Raspberry Pi 5 VideoCore Property Mailbox RTC tags (drivers/rtc/rtc-rpi.c) */
#define RPI_MBOX_TAG_GET_RTC_REG  0x00030087u
#define RPI_MBOX_TAG_SET_RTC_REG  0x00038087u
#define RPI_RTC_REG_TIME          0x00000000u

static volatile uint8_t *s_pl031_va;
static bool              s_pl031_ready;

static bool              s_uefi_time_ready;
static uint64_t          s_uefi_boot_epoch_sec;
static uint64_t          s_uefi_boot_cntpct;
static bool              s_uefi_has_cntpct;

static inline uint32_t pl031_read32(uint32_t off)
{
    uint32_t v = *(const volatile uint32_t *)(s_pl031_va + off);
    __asm__ __volatile__("dsb ld" ::: "memory");
    return v;
}

static inline void pl031_write32(uint32_t off, uint32_t val)
{
    __asm__ __volatile__("dsb st" ::: "memory");
    *(volatile uint32_t *)(s_pl031_va + off) = val;
    __asm__ __volatile__("dsb st" ::: "memory");
}

static bool rpi5_mbox_rtc_read_epoch(uint64_t *epoch_out)
{
    if (!epoch_out || !aarch64_bcm2835_mbox_is_ready())
        return false;

    uint32_t msg[8] = {
        8u * sizeof(uint32_t),     /* total buffer size */
        0u,                        /* request code */
        RPI_MBOX_TAG_GET_RTC_REG,  /* tag id */
        8u,                        /* value buffer size (2 x u32) */
        4u,                        /* request length (reg index) */
        RPI_RTC_REG_TIME,          /* reg 0 = RTC_TIME (Unix seconds) */
        0u,                        /* response value placeholder */
        0u                         /* end tag */
    };

    if (aarch64_bcm2835_mbox_property_call(msg, 8u) != 0)
        return false;

    /* Tag response bit 31 must be set and length >= 8 bytes (reg + value). */
    if ((msg[4] & 0x80000000u) == 0u || (msg[4] & 0x7fffffffu) < 8u)
        return false;

    uint32_t sec = msg[6];
    if (sec == 0u)
        return false;

    *epoch_out = (uint64_t)sec;
    return true;
}

static bool rpi5_mbox_rtc_write_epoch(uint32_t epoch_sec)
{
    if (!aarch64_bcm2835_mbox_is_ready())
        return false;

    uint32_t msg[8] = {
        8u * sizeof(uint32_t),
        0u,
        RPI_MBOX_TAG_SET_RTC_REG,
        8u,
        8u,
        RPI_RTC_REG_TIME,
        epoch_sec,
        0u
    };

    if (aarch64_bcm2835_mbox_property_call(msg, 8u) != 0)
        return false;
    return (msg[4] & 0x80000000u) != 0u;
}

void aarch64_rtc_prepare(const struct boot_context *bootctx)
{
    s_pl031_va = NULL;
    s_pl031_ready = false;
    s_uefi_time_ready = false;
    s_uefi_boot_epoch_sec = 0ULL;
    s_uefi_boot_cntpct = 0ULL;
    s_uefi_has_cntpct = false;

    /* 1. Try ARM PL031 MMIO RTC from DTB (QEMU virt, etc.). */
    uint64_t pl031_pa = dtb_pl031_base();
    uint64_t pl031_sz = dtb_pl031_size();
    if (bootctx && pl031_pa != 0ULL && pl031_sz >= PL031_MMIO_SIZE) {
        struct aarch64_boot_mmio_ctx mmio_ctx;
        if (aarch64_boot_mmio_ctx_init(bootctx, &mmio_ctx) == 0 &&
            aarch64_boot_mmio_map(&mmio_ctx, pl031_pa, PL031_MMIO_SIZE) == 0) {
            s_pl031_va = (volatile uint8_t *)(uintptr_t)(ARCH_PAGE_OFFSET + pl031_pa);
            uint32_t id0 = pl031_read32(PL031_PERIPHID0) & 0xFFu;
            uint32_t id1 = pl031_read32(PL031_PERIPHID1) & 0xFFu;
            if (id0 == 0x31u && (id1 & 0x0Fu) == 0x00u) {
                if ((pl031_read32(PL031_RTCCR) & 1u) == 0u)
                    pl031_write32(PL031_RTCCR, 1u);
                s_pl031_ready = true;
                log_info("[rtc] PL031 MMIO ready at pa=%lx\n",
                         (unsigned long)pl031_pa);
            } else {
                log_warn("[rtc] PL031 unexpected PeriphID id0=%x id1=%x, skipping\n",
                         (unsigned)id0, (unsigned)id1);
                s_pl031_va = NULL;
            }
        } else {
            log_warn("[rtc] failed to map PL031 MMIO pa=%lx\n",
                     (unsigned long)pl031_pa);
        }
    }

    /* 2. Parse optional UEFI RT->GetTime() boot_ext TLV as fallback. */
    if (bootctx && (bootctx->flags & BOOT_CONTEXT_HAS_EXT) != 0u &&
        bootctx->ext.phys != 0ULL) {
        const void *ext_base = (const void *)(uintptr_t)bootctx->ext.phys;
        const struct boot_time_info *bt = NULL;
        if (aarch64_boot_time_get(bootctx, ext_base, &bt) == BOOT_EXT_OK && bt) {
            datetime_t dt = {
                .century = (uint8_t)(bt->year / 100u),
                .year    = (uint8_t)(bt->year % 100u),
                .month   = bt->month,
                .day     = bt->day,
                .hour    = bt->hour,
                .minute  = bt->minute,
                .second  = bt->second,
            };
            uint64_t epoch_sec = 0ULL;
            if (timekeeping_datetime_to_epoch(&dt, &epoch_sec)) {
                s_uefi_boot_epoch_sec = epoch_sec;
                s_uefi_boot_cntpct = bt->cntpct;
                s_uefi_has_cntpct = (bt->flags & BOOT_TIME_FLAG_HAS_CNTPCT) != 0u;
                s_uefi_time_ready = true;
            }
        }
    }

    if (!s_pl031_ready && s_uefi_time_ready) {
        log_info("[rtc] UEFI boot_time fallback ready\n");
    }
}

bool arch_rtc_read(datetime_t *out)
{
    if (!out)
        return false;

    /* Priority 1: ARM PL031 MMIO hardware RTC */
    if (s_pl031_ready && s_pl031_va) {
        uint64_t epoch_sec = (uint64_t)pl031_read32(PL031_RTCDR);
        if (epoch_sec > 0ULL && aarch64_rtc_epoch_to_datetime(epoch_sec, out))
            return true;
    }

    /* Priority 2: Raspberry Pi 5 onboard PMIC hardware RTC via Mailbox */
    {
        uint64_t epoch_sec = 0ULL;
        if (rpi5_mbox_rtc_read_epoch(&epoch_sec) &&
            aarch64_rtc_epoch_to_datetime(epoch_sec, out))
            return true;
    }

    /* Priority 3: UEFI RT->GetTime() boot_ext TLV snapshot (+ CNTPCT delta) */
    if (s_uefi_time_ready) {
        uint64_t epoch_sec = s_uefi_boot_epoch_sec;
        if (s_uefi_has_cntpct) {
            uint64_t now_cnt = cntpct_el0();
            uint64_t freq = cntfrq_el0();
            if (freq > 0ULL && now_cnt >= s_uefi_boot_cntpct)
                epoch_sec += (now_cnt - s_uefi_boot_cntpct) / freq;
        }
        return aarch64_rtc_epoch_to_datetime(epoch_sec, out);
    }

    return false;
}

bool arch_rtc_write(const datetime_t *in)
{
    if (!in)
        return false;

    uint64_t epoch_sec = 0ULL;
    if (!timekeeping_datetime_to_epoch(in, &epoch_sec) ||
        epoch_sec > (uint64_t)UINT32_MAX)
        return false;

    if (s_pl031_ready && s_pl031_va) {
        pl031_write32(PL031_RTCLR, (uint32_t)epoch_sec);
        return true;
    }

    if (rpi5_mbox_rtc_write_epoch((uint32_t)epoch_sec))
        return true;

    return false;
}
