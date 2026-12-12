#ifndef _ARCH_X86_64_FB_COPY_H
#define _ARCH_X86_64_FB_COPY_H

// kernel/include/arch/x86_64/fb_copy.h — the x86_64 implementation of
// the arch-neutral framebuffer copy facade (kernel/include/arch/fb_copy.h),
// linked by kernel/arch/x86_64/driver/fb_copy.c.
//
// The x86 wide write: sequential 64-bit (when 8-byte aligned) or 32-bit
// (when 4-byte aligned) store loops instead of a byte copy.  On real
// hardware the byte copy of a full frame costs ~550 ms, the 32-bit wide
// write ~9 ms (see
// docs/superpowers/plans/2026-11-15-x86-framebuffer-wide-write.md), and
// 64-bit halves bus store transactions further.
//
// This header carries the PRIMITIVE only; the arch-neutral geometry
// helpers (row offsets, packed write-back, in-place scroll) live in
// kernel/include/arch/fb_copy.h and call fb_copy_rgb32()/fb_zero_rgb32().
//
// It is NOT a general-purpose memcpy replacement and it does not
// introduce kernel SIMD.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* x86_fb_copy_rgb32 — the wide write.
 *
 * Copy `bytes` of RGB32 pixel data from `src` to `dst`.
 *
 * Preconditions the CALLER must have established:
 *   * `dst` points into a framebuffer pixel region whose format and
 *     bounds have already been validated;
 *   * `src` and `dst` MUST NOT overlap.
 */
static inline void x86_fb_copy_rgb32(void *dst, const void *src, size_t bytes)
{
    if (bytes == 0)
        return;

    uintptr_t align = (uintptr_t)dst | (uintptr_t)src | (uintptr_t)bytes;
    if ((align & 7u) == 0) {
        volatile uint64_t *out = (volatile uint64_t *)dst;
        const uint64_t *in = (const uint64_t *)src;
        size_t n = bytes / 8u;
        for (size_t i = 0; i < n; ++i)
            out[i] = in[i];
        return;
    }

    if ((align & 3u) == 0) {
        volatile uint32_t *out = (volatile uint32_t *)dst;
        const uint32_t *in = (const uint32_t *)src;
        size_t n = bytes / 4u;
        for (size_t i = 0; i < n; ++i)
            out[i] = in[i];
        return;
    }

    memcpy(dst, src, bytes);
}

/* x86_fb_zero_rgb32 — the wide zero-fill. */
static inline void x86_fb_zero_rgb32(void *dst, size_t bytes)
{
    if (bytes == 0)
        return;

    uintptr_t align = (uintptr_t)dst | (uintptr_t)bytes;
    if ((align & 7u) == 0) {
        volatile uint64_t *out = (volatile uint64_t *)dst;
        size_t n = bytes / 8u;
        for (size_t i = 0; i < n; ++i)
            out[i] = 0;
        return;
    }

    if ((align & 3u) == 0) {
        volatile uint32_t *out = (volatile uint32_t *)dst;
        size_t n = bytes / 4u;
        for (size_t i = 0; i < n; ++i)
            out[i] = 0;
        return;
    }

    memset(dst, 0, bytes);
}

#endif /* _ARCH_X86_64_FB_COPY_H */
