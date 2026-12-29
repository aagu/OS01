// kernel/driver/fb.c — /dev/fb framebuffer device driver
//
// Provides mmap support for user-space direct framebuffer access,
// read for metadata query, write for raw data (with surrender support),
// and ioctl for framebuffer surrender to userspace.
//
// VMA_IO guards in fork_mm_copy, do_page_fault, and vma_free_all protect
// the MMIO pages from COW, demand paging, and premature freeing.

#include <driver/fb.h>
#include <driver/fb_cache.h>       // fb_cache_policy_get: shared FB cache policy
#include <log/log.h>
#include <core/printk.h>      // Pos, frame_buffer
#include <arch/fb_copy.h>    // fb_copy_rgb32: the framebuffer copy facade
#include <memory/vma.h>         // vma_t, VMA_IO, VMA_SHARED
#include <memory/vmm.h>
#include <sched/task.h>        // current
#include <memory/pmm.h>         // Phy_To_Virt
#include <memory/memory.h>      // PAGE_OFFSET, Virt_To_Phy, Phy_To_Virt
#include <tty/console.h>     // console_surrender_fb
#include <driver/serial.h>      // write_serial
#include <arch/clocksource.h>    // arch_clocksource_read_ns (terminal-cpu probe)
#include <fs/vfs.h>             // vfs_node_t, vfs_node_put
#include <fs/devfs.h>           // devfs_ops
#include <memory/uaccess.h>
#include <memory/slab.h>     // syscall_check_user_range, copy_*_ft
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>

// ── Surrender flag ───────────────────────────────────────────
// When true, userspace (terminal.elf) has taken over the
// framebuffer.  Kernel fb_write diverts to serial only.
static bool fb_surrendered = false;

void fb_set_surrendered_locked(bool surrendered)
{
    fb_surrendered = surrendered;
}

bool fb_is_surrendered_locked(void)
{
    return fb_surrendered;
}

// ── fb_read: return fb_info metadata ─────────────────────────
// offset=0  -> return fb_info struct
// offset>0  -> return 0 (EOF)
static int fb_read(struct vfs_node *node, uint64_t offset,
                   uint64_t size, void *buffer)
{
    (void)node;
    if (offset > 0 || size == 0)
        return 0;

    struct fb_info info;
    fb_snapshot_t snap;
    int rc = fb_snapshot_read(&snap);
    if (rc < 0) {
        return rc;
    }
    if (snap.state.info.width > 0) {
        info = snap.state.info;
    } else {
        info.width  = (uint32_t)Pos.XResolution;
        info.height = (uint32_t)Pos.YResolution;
        info.stride = (uint32_t)Pos.XResolution * 4; // 32 bpp = 4 bytes/pixel
        info.bpp    = 32;
        info.format = 0;  // raw RGB (no colour space info)
    }

    uint64_t copy_size = size < sizeof(info) ? size : sizeof(info);
    memcpy(buffer, &info, (size_t)copy_size);
    return (int)copy_size;
}

// ── fb_write: raw data to framebuffer (or serial if surrendered)
// Returns size (discard semantics -- no buffering).
static int fb_write(struct vfs_node *node, uint64_t offset,
                    uint64_t size, void *buffer)
{
    (void)node; (void)offset;
    if (!buffer || size == 0) return 0;

    bool surrendered;
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    surrendered = fb_surrendered;
    spin_unlock_irqrestore(&Pos.lock, flags);

    if (surrendered) {
        // FB surrendered: forward to serial only
        for (uint64_t i = 0; i < size; i++)
            write_serial(((char *)buffer)[i]);
    }
    // When not surrendered, discard writes silently.
    // (Before surrender, kernel printk uses color_printk/fb directly,
    //  not the /dev/fb device -- so fb_write is a no-op in that phase.)
    return (int)size;
}

// ── fb_mmap: map framebuffer into user space ─────────────────
// Two-phase device mapping.  Under the framebuffer control mutex the
// device validates the request and computes the first PA + user PTE
// flags (the cache policy published by the identified backend, so the
// user alias carries the same memory type as the kernel mapping).
// The MM transaction then owns the range, the old-leaf withdraw and
// the VMA; it takes mm->lock after the display mutex, which is the
// global order.  Raw mmap state is published only after the commit
// succeeded and before the control lock is released, so a failed
// prepare leaves both the old mapping and the raw state untouched.
static int fb_mmap(struct vfs_node *node, struct vma *vma_,
                   vfs_mmap_commit_fn commit, void *ctx)
{
    (void)node;
    vma_t *vma = (vma_t *)vma_;

    fb_control_lock();

    fb_snapshot_t snap;
    int rc = fb_snapshot_read(&snap);
    if (rc < 0) {
        fb_control_unlock();
        return rc;
    }

    // Must be SHARED
    if (!(vma->vm_flags & VMA_SHARED)) {
        fb_control_unlock();
        return -EINVAL;
    }

    // Must not exceed mapped framebuffer size
    uint64_t vma_size = vma->vm_end - vma->vm_start;
    if (snap.mapped_size == 0 || vma_size > snap.mapped_size) {
        fb_control_unlock();
        return -EINVAL;
    }

    /* PTE permissions plan: the framebuffer accepts R or RW only.
     * PROT_NONE, PROT_EXEC or unknown combinations are rejected in
     * the prepare phase — the old mapping stays untouched. */
    if (vma->vm_flags & VMA_PROT_EXEC) {
        fb_control_unlock();
        return -EINVAL;
    }
    if (!(vma->vm_flags & (VMA_PROT_READ | VMA_PROT_WRITE))) {
        fb_control_unlock();
        return -EINVAL;
    }

    bool is_writable = (vma->vm_flags & VMA_PROT_WRITE) != 0;
    if (is_writable) {
        if (!fb_is_raw_writable_allowed()) {
            fb_control_unlock();
            return -EPERM;
        }
        if (fb_is_compositor_active()) {
            fb_control_unlock();
            return -EACCES;
        }
        if (fb_has_owner_or_fallback()) {
            fb_control_unlock();
            return -EBUSY;
        }
    } else if (fb_is_compositor_active()) {
        fb_control_unlock();
        return -EACCES;
    }

    if (!commit) {
        fb_control_unlock();
        return -EINVAL;
    }

    /* The user alias maps the SAME physical pages as the kernel
     * mapping, so it must carry the SAME memory type.  The request is
     * SEMANTIC: only an explicit write-back policy becomes WB, every
     * other policy stays conservatively UC.  The MM commit side derives
     * the hardware leaf word from the validated VMA + this request. */
    enum vm_device_cache cache = fb_cache_policy_to_vm(fb_cache_policy_get());
    uint64_t fb_phys = (uint64_t)Pos.Phy_addr;

    rc = commit(ctx, fb_phys, cache);
    if (rc < 0) {
        /* The MM kept the old mapping and reported the failure. */
        fb_control_unlock();
        return rc;
    }

    // Commit succeeded: publish raw mmap state, then release the lock.
    fb_mark_raw_mmap_seen();
    if (is_writable)
        fb_mark_raw_writable_mmap_seen();

    fb_control_unlock();
    return 0;
}


static int fb_validate_rects(const struct fb_rect *rects, uint32_t count,
                             uint32_t fb_w, uint32_t fb_h)
{
    for (uint32_t i = 0u; i < count; ++i) {
        if (rects[i].w == 0u || rects[i].h == 0u ||
            rects[i].x > fb_w || rects[i].w > fb_w - rects[i].x ||
            rects[i].y > fb_h || rects[i].h > fb_h - rects[i].y) {
            return -EINVAL;
        }
    }
    return 0;
}

// ── fb_ioctl: device control ─────────────────────────────────
static int fb_ioctl(struct vfs_node *node, int cmd, void *arg)
{
    (void)node;

    switch (cmd) {
    case FBIOSURRENDER:
        // Userspace (terminal.elf) is taking over the framebuffer.
        // Stop kernel console rendering to the framebuffer, and
        // divert fb_write to serial only.
        fb_control_lock();
        if (fb_is_compositor_active()) {
            fb_control_unlock();
            return -EACCES;
        }
        console_surrender_fb();
        {
            uint64_t flags = spin_lock_irqsave(&Pos.lock);
            fb_surrendered = true;
            spin_unlock_irqrestore(&Pos.lock, flags);
        }
        fb_control_unlock();
        return 0;

    case FBIOGET_CURR_MODE: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_info), true))
            return -EFAULT;
        struct fb_info kinfo;
        int rc = fb_get_info(&kinfo);
        if (rc < 0) return rc;
        if (copy_to_user_ft(arg, &kinfo, sizeof(kinfo)) < 0)
            return -EFAULT;
        return 0;
    }

    case FBIOGET_STATE: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_state), true))
            return -EFAULT;
        struct fb_state kstate;
        int rc = fb_get_state(&kstate);
        if (rc < 0) return rc;
        if (copy_to_user_ft(arg, &kstate, sizeof(kstate)) < 0)
            return -EFAULT;
        return 0;
    }

    case FBIOGET_MODES: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_modes_req), true))
            return -EFAULT;
        uint32_t capacity = 0;
        if (copy_from_user_ft(&capacity, &((struct fb_modes_req *)arg)->capacity, sizeof(uint32_t)) < 0)
            return -EFAULT;
        struct fb_modes_req kmodes;
        int rc = fb_get_modes(capacity, &kmodes);
        if (rc < 0) return rc;
        if (copy_to_user_ft(arg, &kmodes, sizeof(kmodes)) < 0)
            return -EFAULT;
        return 0;
    }

    case FBIOSET_MODE: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_set_mode_req), false))
            return -EFAULT;
        struct fb_set_mode_req kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        return fb_set_mode(&kreq);
    }

    case FBIOGET_CAPS: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_caps), true))
            return -EFAULT;
        struct fb_caps kcaps;
        int rc = fb_backend_get_caps(&kcaps);
        if (rc < 0) return rc;
        if (copy_to_user_ft(arg, &kcaps, sizeof(kcaps)) < 0)
            return -EFAULT;
        return 0;
    }

    case FBIOFLUSH_RECTS: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_flush_rects_req), false))
            return -EFAULT;
        struct fb_flush_rects_req kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        if (kreq.count == 0u || kreq.count > FB_FLUSH_RECTS_MAX)
            return -EINVAL;
        if (kreq.rects == 0ULL)
            return -EFAULT;

        fb_snapshot_t snap;
        int rc = fb_snapshot_read(&snap);
        if (rc < 0) return rc;
        if (snap.compositor_active)
            return -EACCES;

        uint32_t fb_w = snap.state.info.width;
        uint32_t fb_h = snap.state.info.height;
        if (kreq.y_offset != 0u && kreq.y_offset != fb_h)
            return -EINVAL;

        size_t rects_bytes = (size_t)kreq.count * sizeof(struct fb_rect);
        if (uaccess_prefault(kreq.rects, rects_bytes, false) != 0)
            return -EFAULT;
        if (!syscall_check_user_range(kreq.rects, rects_bytes, false))
            return -EFAULT;
        struct fb_rect *krects = (struct fb_rect *)kmalloc(rects_bytes);
        if (!krects)
            return -ENOMEM;
        if (copy_from_user_ft(krects, (const void *)(uintptr_t)kreq.rects, rects_bytes) < 0) {
            kfree(krects);
            return -EFAULT;
        }
        rc = fb_validate_rects(krects, kreq.count, fb_w, fb_h);
        if (rc == 0) {
            rc = fb_backend_flush_rects(kreq.y_offset, krects, kreq.count);
        }
        kfree(krects);
        return rc;
    }

    case FBIOFLIP: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_flip_req), false))
            return -EFAULT;
        struct fb_flip_req kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        if (kreq.page_index > 1u || kreq.flags != 0u || kreq.reserved != 0u ||
            kreq.rect_count > FB_FLUSH_RECTS_MAX)
            return -EINVAL;
        if (kreq.rect_count > 0u && kreq.rects == 0ULL)
            return -EFAULT;

        fb_snapshot_t snap;
        int rc = fb_snapshot_read(&snap);
        if (rc < 0) return rc;
        if (snap.compositor_active)
            return -EACCES;

        uint32_t fb_w = snap.state.info.width;
        uint32_t fb_h = snap.state.info.height;
        if (fb_h == 0u || fb_h > 0x7FFFu || !fb_backend_can_pageflip(fb_h))
            return -ENOTSUP;

        struct fb_rect *krects = NULL;
        if (kreq.rect_count > 0u) {
            size_t rects_bytes = (size_t)kreq.rect_count * sizeof(struct fb_rect);
            if (uaccess_prefault(kreq.rects, rects_bytes, false) != 0)
                return -EFAULT;
            if (!syscall_check_user_range(kreq.rects, rects_bytes, false))
                return -EFAULT;
            krects = (struct fb_rect *)kmalloc(rects_bytes);
            if (!krects)
                return -ENOMEM;
            if (copy_from_user_ft(krects, (const void *)(uintptr_t)kreq.rects, rects_bytes) < 0) {
                kfree(krects);
                return -EFAULT;
            }
            rc = fb_validate_rects(krects, kreq.rect_count, fb_w, fb_h);
            if (rc < 0) {
                kfree(krects);
                return rc;
            }
        }
        uint16_t y_off = (uint16_t)(kreq.page_index * fb_h);
        rc = fb_backend_present_page(y_off, krects, kreq.rect_count);
        if (krects) kfree(krects);
        return rc;
    }

    case FBIOSET_CURSOR_IMAGE: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_cursor_image_req), false))
            return -EFAULT;
        struct fb_cursor_image_req kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        if (kreq.flags != 0u || kreq.reserved != 0u)
            return -EINVAL;
        if ((kreq.width == 0u) != (kreq.height == 0u))
            return -EINVAL;

        fb_snapshot_t snap;
        int rc = fb_snapshot_read(&snap);
        if (rc < 0) return rc;
        if (snap.compositor_active)
            return -EACCES;

        if (kreq.width == 0u) {
            if (kreq.hot_x != 0u || kreq.hot_y != 0u)
                return -EINVAL;
            return fb_backend_cursor_set_image(0u, 0u, 0u, 0u, NULL);
        }
        if (kreq.width > FB_CURSOR_MAX_SIZE || kreq.height > FB_CURSOR_MAX_SIZE ||
            kreq.hot_x >= kreq.width || kreq.hot_y >= kreq.height)
            return -EINVAL;
        if (kreq.pixels == 0ULL)
            return -EFAULT;

        size_t px_bytes = (size_t)kreq.width * (size_t)kreq.height * 4u;
        if (uaccess_prefault(kreq.pixels, px_bytes, false) != 0)
            return -EFAULT;
        if (!syscall_check_user_range(kreq.pixels, px_bytes, false))
            return -EFAULT;
        uint32_t *kpixels = (uint32_t *)kmalloc(px_bytes);
        if (!kpixels)
            return -ENOMEM;
        if (copy_from_user_ft(kpixels, (const void *)(uintptr_t)kreq.pixels, px_bytes) < 0) {
            kfree(kpixels);
            return -EFAULT;
        }
        rc = fb_backend_cursor_set_image(kreq.width, kreq.height,
                                         kreq.hot_x, kreq.hot_y, kpixels);
        kfree(kpixels);
        return rc;
    }

    case FBIOMOVE_CURSOR: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_cursor_move_req), false))
            return -EFAULT;
        struct fb_cursor_move_req kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        if (kreq.visible > 1u || kreq.reserved != 0u)
            return -EINVAL;

        fb_snapshot_t snap;
        int rc = fb_snapshot_read(&snap);
        if (rc < 0) return rc;
        if (snap.compositor_active)
            return -EACCES;

        return fb_backend_cursor_move(kreq.x, kreq.y, kreq.visible != 0u);
    }

    case FBIOPOLL_DISPLAY_EVT: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_display_event), true))
            return -EFAULT;
        struct fb_display_event kevt;
        int rc = fb_backend_poll_display_event(&kevt);
        if (rc < 0) return rc;
        if (copy_to_user_ft(arg, &kevt, sizeof(kevt)) < 0)
            return -EFAULT;
        return 0;
    }

    default:
        return -ENOTTY;
    }
}

// ── Public devfs_ops table ───────────────────────────────────
const struct devfs_ops fb_ops = {
    .read  = fb_read,
    .write = fb_write,
    .mmap  = fb_mmap,
    .ioctl = fb_ioctl,
};

// ── fb_get_info: snapshot live framebuffer metadata ─────────
int fb_get_info(struct fb_info *out)
{
    if (!out) return -EINVAL;
    fb_snapshot_t snap;
    int rc = fb_snapshot_read(&snap);
    if (rc < 0) {
        return rc;
    }
    if (snap.state.info.width > 0) {
        *out = snap.state.info;
        return 0;
    }
    out->width  = (uint32_t)Pos.XResolution;
    out->height = (uint32_t)Pos.YResolution;
    out->stride = (uint32_t)Pos.XResolution * 4u;
    out->bpp    = 32;
    out->format = 0u;
    return 0;
}

// ── fb_write_row_leased: copy row under an active lease ─────
//
// How a row reaches the framebuffer:
//
//   FB_WRITER_WIDE — the production writer.  The 32-bit sequential
//                    write verified on real hardware (~58x faster than
//                    the byte copy on a 1024x768 frame).
//   FB_WRITER_BYTE — the diagnostic A path of the present A/B
//                    fixture.  It MUST keep the historic byte copy,
//                    otherwise the on-hardware comparison loses its
//                    baseline.
//
// Both modes share the SAME lease, format and bounds checks and the
// SAME address computation — there is no second submit loop.
typedef enum {
    FB_WRITER_WIDE = 0,
#ifdef OS01_TEST_GFX_PRESENT_AB
    FB_WRITER_BYTE = 1,
#endif
} fb_writer_mode_t;

static int fb_write_row_at(const fb_lease_t *lease, uint32_t x, uint32_t y,
                           uint32_t y_offset, const void *pixels, uint32_t bytes,
                           fb_writer_mode_t mode)
{
    if (!lease || !lease->held) return -EINVAL;
    if (!pixels) return -EINVAL;
    if (!lease->snapshot.addr) return -EINVAL;

    uint32_t fb_w = lease->snapshot.state.info.width;
    uint32_t fb_h = lease->snapshot.state.info.height;
    if (fb_w == 0 || fb_h == 0) return -EINVAL;

    /* A row is a whole number of pixels.  A partial pixel would write
     * into the neighbouring pixel (or into the row padding), so it is
     * rejected BEFORE anything is written. */
    if (bytes % 4u != 0) return -EINVAL;

    // Overflow-safe rectangle checks:
    if (x > fb_w) return -EINVAL;
    if (bytes / 4u > fb_w - x) return -EINVAL;
    if (y >= fb_h) return -EINVAL;

    uint64_t stride = (uint64_t)lease->snapshot.state.info.stride;
    if (stride == 0) stride = (uint64_t)fb_w * 4u;

    uint64_t total_y = (uint64_t)y + (uint64_t)y_offset;
    uint64_t byte_offset = total_y * stride + (uint64_t)x * 4u;
    if (byte_offset < total_y * stride) return -EINVAL;
    if (byte_offset + (uint64_t)bytes < byte_offset) return -EINVAL;
    if (byte_offset + (uint64_t)bytes > lease->snapshot.mapped_size) return -EINVAL;

    uint8_t *dst = (uint8_t *)lease->snapshot.addr + byte_offset;
#ifdef OS01_TEST_GFX_PRESENT_AB
    if (mode == FB_WRITER_BYTE) {
        memcpy(dst, pixels, bytes);
    } else
#else
    (void)mode;
#endif
    {
        fb_copy_rgb32(dst, pixels, bytes);
    }
    return 0;
}

int fb_write_row_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                        const void *pixels, uint32_t bytes)
{
    return fb_write_row_at(lease, x, y, 0u, pixels, bytes, FB_WRITER_WIDE);
}

int fb_write_row_page_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                             uint32_t y_offset, const void *pixels,
                             uint32_t bytes)
{
    return fb_write_row_at(lease, x, y, y_offset, pixels, bytes, FB_WRITER_WIDE);
}

int fb_copy_page_leased(const fb_lease_t *lease, uint32_t dst_y_offset,
                        uint32_t src_y_offset)
{
    if (!lease || !lease->held || !lease->snapshot.addr) return -EINVAL;
    uint32_t fb_w = lease->snapshot.state.info.width;
    uint32_t fb_h = lease->snapshot.state.info.height;
    if (fb_w == 0 || fb_h == 0) return -EINVAL;
    if (dst_y_offset == src_y_offset) return 0;

    uint64_t stride = (uint64_t)lease->snapshot.state.info.stride;
    if (stride == 0) stride = (uint64_t)fb_w * 4u;

    uint64_t page_bytes = (uint64_t)fb_h * stride;
    uint64_t dst_off = (uint64_t)dst_y_offset * stride;
    uint64_t src_off = (uint64_t)src_y_offset * stride;
    if (dst_off + page_bytes < dst_off || dst_off + page_bytes > lease->snapshot.mapped_size)
        return -EINVAL;
    if (src_off + page_bytes < src_off || src_off + page_bytes > lease->snapshot.mapped_size)
        return -EINVAL;

    uint8_t *base = (uint8_t *)lease->snapshot.addr;
    uint32_t row_bytes = fb_w * 4u;
    for (uint32_t row = 0; row < fb_h; ++row) {
        fb_copy_rgb32(base + dst_off + (uint64_t)row * stride,
                      base + src_off + (uint64_t)row * stride,
                      row_bytes);
    }
    return 0;
}

#ifdef OS01_TEST_GFX_PRESENT_AB
/* Diagnostic A of the present A/B fixture: the historic byte copy. */
int fb_write_row_byte_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                             const void *pixels, uint32_t bytes)
{
    return fb_write_row_at(lease, x, y, 0u, pixels, bytes, FB_WRITER_BYTE);
}

int fb_write_row_wide_leased(const fb_lease_t *lease, uint32_t x, uint32_t y,
                             const void *pixels, uint32_t bytes)
{
    return fb_write_row_at(lease, x, y, 0u, pixels, bytes, FB_WRITER_WIDE);
}
#endif

// ── fb_write_row was removed ────────────────────────────────
//
// The single-lease wrapper had ZERO production callers: every writer
// (gfx.c's per-row present, the console glyph path, the logo) holds an
// explicit lease and calls fb_write_row_leased() directly.  Only the host
// tests ever referenced it, and they mock it themselves.  Roadmap parked
// item "QEMU 分辨率切换器收尾 follow-up" #5.

