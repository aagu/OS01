#ifndef OS01_AARCH64_RTC_H
#define OS01_AARCH64_RTC_H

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

#endif /* OS01_AARCH64_RTC_H */
