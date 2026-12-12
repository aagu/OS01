// kernel/arch/x86_64/driver/fb_copy.c — the x86_64 implementation of
// the arch-neutral framebuffer copy facade.
//
// The copy is selected by architecture and every kernel links exactly
// one strong fb_copy_rgb32() and fb_zero_rgb32().
//
// The implementation lives in the x86 tree so the arch-neutral sources —
// kernel/driver/fb.c and kernel/core/printk.c — never have to name an
// x86 header.

#include <arch/fb_copy.h>
#include <arch/x86_64/fb_copy.h>

void fb_copy_rgb32(void *dst, const void *src, size_t bytes)
{
    x86_fb_copy_rgb32(dst, src, bytes);
}

void fb_zero_rgb32(void *dst, size_t bytes)
{
    x86_fb_zero_rgb32(dst, bytes);
}
