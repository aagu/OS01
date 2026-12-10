#ifndef _ARCH_AARCH64_FB_REMAP_H
#define _ARCH_AARCH64_FB_REMAP_H

#include <stdint.h>

/* Each Ping-Pong framebuffer virtual slot is 64 MiB (16,384 x 4 KiB pages),
 * covering up to 4K@32bpp with generous stride alignment. */
#define AARCH64_FB_SLOT_SIZE (64ULL * 1024ULL * 1024ULL)

/* Map [new_pa, new_pa + aligned_len) into the inactive Ping-Pong VA slot
 * using pure 4 KiB Device-nGnRnE pages. On success, writes the new virtual
 * base and 4 KiB-aligned mapped byte length to *out_va and *out_mapped_size.
 * Caller must hold display_mutex and must not hold any spinlock. */
int aarch64_fb_remap_prepare(uint64_t new_pa, uint64_t new_len,
                             uint32_t **out_va, uint64_t *out_mapped_size);

/* Unmap the previously active slot and promote the prepared slot to active.
 * Must only be called after fb_commit_layout_locked() has published the new
 * mapping and drained all writers. */
void aarch64_fb_remap_commit(void);

/* Unmap and discard a prepared-but-uncommitted slot. Safe to call when no
 * slot is pending. */
void aarch64_fb_remap_abort(void);

#endif /* _ARCH_AARCH64_FB_REMAP_H */
