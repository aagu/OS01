#ifndef _KERNEL_FB_H
#define _KERNEL_FB_H

#include <stdint.h>
#include <uapi/fb.h>
#include <driver/fb_state.h>

// Populate `out` from the live framebuffer state (Pos).  Returns
// 0 on success, -EINVAL on a NULL out.  Used by kernel/driver/gfx.c
// to validate view dimensions against the real framebuffer.
int fb_get_info(struct fb_info *out);

// Write `bytes` of pixel data from `pixels` (a kernel buffer)
// into the framebuffer at column `x`, row `y` under an active lease.
int fb_write_row_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                        const void *pixels, uint32_t bytes);

// Write a row into an alternate hardware page starting at scanline `y_offset`
// (for double-buffered BGA page-flipping).
int fb_write_row_page_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                             uint32_t y_offset, const void *pixels,
                             uint32_t bytes);

// Copy one full framebuffer page (starting at scanline `src_y_offset`) to
// another page (`dst_y_offset`) under an active lease.
int fb_copy_page_leased(const fb_lease_t *lease, uint32_t dst_y_offset,
                        uint32_t src_y_offset);

#ifdef OS01_TEST_GFX_PRESENT_AB
// Diagnostic A of the present A/B fixture: the historic BYTE copy.
// The normal writer above already uses the wide write, so the A/B
// comparison needs an explicit byte path to keep its baseline.
int fb_write_row_byte_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                             const void *pixels, uint32_t bytes);
// Diagnostic B of the present A/B fixture: the wide write.
int fb_write_row_wide_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                             const void *pixels, uint32_t bytes);
#endif

// NOTE: there is deliberately no lease-less `fb_write_row()` wrapper any
// more.  Every production writer goes through fb_write_row_leased() under
// an explicit lease (gfx.c holds one for the whole frame); the old
// single-lease wrapper had zero callers and was only ever mocked by the
// host tests.  Roadmap parked item "QEMU 分辨率切换器收尾 follow-up" #5.

void fb_set_surrendered_locked(bool surrendered);
bool fb_is_surrendered_locked(void);

struct devfs_ops;
extern const struct devfs_ops fb_ops;

#endif
