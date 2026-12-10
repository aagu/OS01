// kernel/arch/aarch64/driver/fb_copy.c — the aarch64 strong implementation of
// the arch-neutral framebuffer copy facade (kernel/include/arch/fb_copy.h).
//
// Every architecture links exactly ONE strong fb_copy_rgb32(): the copy is
// selected by architecture and a missing implementation is a LINK error, not
// a silent weak default.  x86_64 keeps its wide 32-bit sequential store
// (kernel/arch/x86_64/driver/fb_copy.c); aarch64 keeps the plain byte copy.

#include <arch/fb_copy.h>
#include <string.h>

void fb_copy_rgb32(void *dst, const void *src, size_t bytes)
{
    memcpy(dst, src, bytes);
}
