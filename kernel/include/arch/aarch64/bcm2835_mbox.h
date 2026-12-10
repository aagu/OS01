/*
 * kernel/include/arch/aarch64/bcm2835_mbox.h
 *
 * BCM2835 / BCM2712 VideoCore Property Mailbox transport (AArch64).
 */

#ifndef _ARCH_AARCH64_BCM2835_MBOX_H
#define _ARCH_AARCH64_BCM2835_MBOX_H

#include <stdbool.h>
#include <stdint.h>

struct boot_context;

/* Early boot setup (must run during arch_boot_controllers while smp_starting == 0).
 * Silently returns 0 on platforms without a brcm,bcm2835-mbox DTB node. */
int aarch64_bcm2835_mbox_prepare(const struct boot_context *ctx);

bool aarch64_bcm2835_mbox_is_ready(void);

/* Execute a synchronous Channel 8 Property Tags transaction.
 * words[0..word_count-1] is copied to the exclusive low-1GiB DMA page,
 * submitted to VideoCore, and copied back on success. */
int aarch64_bcm2835_mbox_property_call(uint32_t *words, uint32_t word_count);

#endif /* _ARCH_AARCH64_BCM2835_MBOX_H */
