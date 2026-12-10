/* kernel/driver/arch_fb_write.c — weak default arch_fb_write_begin/end.
 *
 * When OS01_HAS_FB_WRITER_LEASE is enabled (x86_64 and aarch64), the weak
 * default routes framebuffer writes through the display coordinator's
 * writer lease (fb_writer_begin/end) so mode transitions can drain all
 * concurrent writers safely.  x86_64 still provides its own strong symbol
 * in kernel/arch/x86_64/platform/fb_write.c; keeping __attribute__((weak))
 * here avoids any link collision.
 */

#include <arch/features.h>
#include <arch/fb_write.h>
#include <arch/fb_copy.h>
#include <core/printk.h>
#include <errno.h>
#include <string.h>

/* ── The arch-neutral framebuffer copy default ──────────────────
 *
 * The weak default of the fb_copy_rgb32() facade: a plain byte copy.
 * x86_64 overrides it with the wide 32-bit sequential store
 * (kernel/arch/x86_64/driver/fb_copy.c) — on real hardware that is
 * ~58x faster when a full frame is written.  Every other architecture
 * keeps this conservative default.
 */
__attribute__((weak))
void fb_copy_rgb32(void *dst, const void *src, size_t bytes)
{
    memcpy(dst, src, bytes);
}

__attribute__((weak))
int arch_fb_write_begin(struct fb_write_view *view)
{
    if (!view)
        return -EINVAL;

    /* The view is INVALID unless begin() returns 0: clear it first, so a
     * failure can never leave a stale framebuffer base behind. */
    view->snap = NULL;
    view->addr = NULL;
    view->xres = 0;
    view->yres = 0;

#if OS01_HAS_FB_WRITER_LEASE
    {
        int rc = fb_writer_begin(&view->lease, 0);
        if (rc < 0)
            return rc;

        view->snap = &view->lease.snapshot;
        view->addr = view->lease.snapshot.addr;
        view->xres = view->lease.snapshot.state.info.width;
        view->yres = view->lease.snapshot.state.info.height;

        if (!view->xres && Pos.XResolution > 0)
            view->xres = (uint32_t)Pos.XResolution;
        if (!view->yres && Pos.YResolution > 0)
            view->yres = (uint32_t)Pos.YResolution;

        if (!view->addr || view->xres == 0 || view->yres == 0) {
            fb_writer_end(&view->lease);
            view->snap = NULL;
            view->addr = NULL;
            view->xres = 0;
            view->yres = 0;
            return -ENODEV;
        }

        return 0;
    }
#else
    /* Pos.XResolution/YResolution are signed: a negative value must not be
     * cast into a huge unsigned resolution. */
    if (!Pos.FB_addr || Pos.XResolution <= 0 || Pos.YResolution <= 0)
        return -ENODEV;

    view->addr = Pos.FB_addr;
    view->xres = (uint32_t)Pos.XResolution;
    view->yres = (uint32_t)Pos.YResolution;

    return 0;
#endif
}

__attribute__((weak))
void arch_fb_write_end(struct fb_write_view *view)
{
    if (!view)
        return;

#if OS01_HAS_FB_WRITER_LEASE
    fb_writer_end(&view->lease);
#endif

    /* The view is INVALID after end(): clear every field, so "the view is
     * no longer live" is observable uniformly across the facade. */
    view->snap = NULL;
    view->addr = NULL;
    view->xres = 0;
    view->yres = 0;
}
