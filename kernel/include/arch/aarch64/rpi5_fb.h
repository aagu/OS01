/*
 * kernel/include/arch/aarch64/rpi5_fb.h
 *
 * Raspberry Pi 5 onboard HDMI display backend (VideoCore Property Mailbox).
 */

#ifndef _ARCH_AARCH64_RPI5_FB_H
#define _ARCH_AARCH64_RPI5_FB_H

struct boot_context;

/* Early boot preparation (must run in arch_boot_controllers while smp_starting == 0).
 * Prepares the BCM2712 Property Mailbox transport if present in DTB. */
int aarch64_rpi5_fb_prepare(const struct boot_context *ctx);

#endif /* _ARCH_AARCH64_RPI5_FB_H */
