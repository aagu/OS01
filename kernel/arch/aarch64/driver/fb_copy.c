// kernel/arch/aarch64/driver/fb_copy.c — the aarch64 strong implementation of
// the arch-neutral framebuffer copy facade (kernel/include/arch/fb_copy.h).
//
// Every architecture links exactly ONE strong fb_copy_rgb32() and
// fb_zero_rgb32(): the copy is selected by architecture and a missing
// implementation is a LINK error instead of a silent weak default.
//
// Uses integer GPR wide sequential stores (64-bit when 8-byte aligned,
// 32-bit when 4-byte aligned, byte fallback otherwise) with volatile
// destination pointers so Clang does not lower the loop back to the
// byte-wide freestanding memcpy/memset.  Does not use kernel FP/SIMD.

#include <arch/fb_copy.h>
#include <stdint.h>
#include <string.h>

void fb_copy_rgb32(void *dst, const void *src, size_t bytes)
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

void fb_zero_rgb32(void *dst, size_t bytes)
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
