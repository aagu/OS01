// kernel/driver/gfx.c — /dev/gfx0 — bounded framebuffer present device
//
// Spec (docs/superpowers/specs/2026-09-30-2d-graphics-api-design.md)
// §3 ("Components and kernel interfaces") + §4 ("ABI and userspace
// API").  Task 2 of the gfx 2D API plan.
//
// Concurrency
//   - The 16-entry view table is protected by g_gfx_table.lock.
//   - open() does NOT touch the table; it just allocates a
//     per-file gfx_view.  The first GFX_CREATE_VIEW that succeeds
//     assigns one slot.
//   - The lock covers allocation, configuration, and release only.
//     GFX_PRESENT snapshots the immutable view rect under the
//     lock, then DROPS the lock before any syscall_check_user_range
//     or copy_*_ft call — those primitives may longjmp on a user
//     fault and holding a spinlock across a longjmp would leak it.
//   - release_file() runs from file_free (Task 1 dispatch path),
//     invoked exactly once when the last file_put drops the
//     refcount to zero.  It clears the slot under the lock and
//     frees the gfx_view struct.
//
// Memory safety
//   - Every ioctl argument (gfx_view_desc_t, gfx_info_t,
//     gfx_present_req_t) is staged through syscall_check_user_range
//     + copy_*_ft; no struct is dereferenced directly.  An unconfigured
//     view returns EINVAL for GET_INFO / PRESENT.
//   - GFX_PRESENT walks the view row-by-row.  The heap row buffer is
//     freed on EVERY return path; a fault on row N leaves the first
//     N-1 rows visible (spec §4: "前面行可能已更新，下一次完整
//     present 可恢复").  The fb_write_row validation rejects an
//     out-of-range row before the first copy_from_user_ft call so
//     a hostile caller can't escape the view rectangle.
//
// What this does NOT do
//   - No mmap callback (userspace hands in pixel buffers per
//     present; the kernel never maps them).
//   - No vsync / page-flip / hardware double buffering.
//   - No per-process / per-view isolation beyond the device's
//     open/close model.  /dev/fb remains a kernel-side-bypass that
//     other tasks can use; that risk is acknowledged in spec §2 and
//     parked for the window-server phase.

#include <driver/gfx.h>
#include <driver/fb.h>
#include <driver/wm_control.h>
#include <fs/poll.h>
#include <errno.h>
#include <string.h>

#ifdef OS01_HOST_TEST
#pragma weak wm_ctl_init
#pragma weak wm_ctl_publish
#pragma weak wm_ctl_take
#pragma weak wm_ctl_reply
#pragma weak wm_ctl_poll
#pragma weak fb_wm_bind
#pragma weak fb_wm_unbind
#endif

#ifdef OS01_HOST_TEST
__attribute__((weak)) bool fb_backend_can_pageflip(uint32_t height)
{
    (void)height;
    return false;
}
__attribute__((weak)) int fb_backend_set_y_offset(uint16_t y_off)
{
    (void)y_off;
    return -ENODEV;
}
__attribute__((weak)) int fb_backend_flush_rect(uint32_t x, uint32_t y,
                                                uint32_t w, uint32_t h)
{
    (void)x; (void)y; (void)w; (void)h;
    return 0;
}
__attribute__((weak)) int fb_backend_get_caps(struct fb_caps *out)
{
    if (!out) return -EINVAL;
    memset(out, 0, sizeof(*out));
    out->max_flush_rects = FB_FLUSH_RECTS_MAX;
    out->page_count = 1u;
    return 0;
}
__attribute__((weak)) int fb_backend_flush_rects(uint32_t y_off,
                                                 const struct fb_rect *rects,
                                                 uint32_t count)
{
    (void)y_off;
    if (!rects || count == 0u) return 0;
    for (uint32_t i = 0u; i < count; ++i) {
        int rc = fb_backend_flush_rect(rects[i].x, rects[i].y,
                                       rects[i].w, rects[i].h);
        if (rc < 0) return rc;
    }
    return 0;
}
__attribute__((weak)) int fb_backend_present_page(uint16_t y_off,
                                                  const struct fb_rect *rects,
                                                  uint32_t count)
{
    (void)rects; (void)count;
    return fb_backend_set_y_offset(y_off);
}
__attribute__((weak)) int fb_backend_cursor_set_image(uint32_t width, uint32_t height,
                                                      uint32_t hot_x, uint32_t hot_y,
                                                      const uint32_t *argb_pixels)
{
    (void)width; (void)height; (void)hot_x; (void)hot_y; (void)argb_pixels;
    return -ENOTSUP;
}
__attribute__((weak)) int fb_backend_cursor_move(int32_t x, int32_t y, bool visible)
{
    (void)x; (void)y; (void)visible;
    return -ENOTSUP;
}
__attribute__((weak)) int fb_backend_poll_display_event(struct fb_display_event *out)
{
    if (!out) return -EINVAL;
    memset(out, 0, sizeof(*out));
    return 0;
}
__attribute__((weak)) int fb_owner_check(const void *cookie, uint64_t expected_mode)
{
    (void)cookie; (void)expected_mode;
    return 0;
}
__attribute__((weak)) int fb_write_row_page_leased(const fb_lease_t *lease,
                                                   uint32_t x, uint32_t y,
                                                   uint32_t y_offset,
                                                   const void *pixels,
                                                   uint32_t bytes)
{
    (void)y_offset;
    return fb_write_row_leased(lease, x, y, pixels, bytes);
}
__attribute__((weak)) int fb_copy_page_leased(const fb_lease_t *lease,
                                              uint32_t dst_y_offset,
                                              uint32_t src_y_offset)
{
    (void)lease;
    (void)dst_y_offset;
    (void)src_y_offset;
    return 0;
}
#endif
#include <driver/fb_state.h>
#include <uapi/gfx.h>
#include <trace/event.h>
#include <fs/file.h>
#include <fs/devfs.h>
#include <sched/task.h>
#include <memory/uaccess.h>      // syscall_check_user_range, copy_*_ft
#include <memory/slab.h>         // kmalloc, kfree
#include <arch/spinlock.h>       // spinlock_T, spin_lock_irqsave
#include <arch/clocksource.h>    // arch_clocksource_read_ns (terminal-cpu probe)
#include <core/printk.h>         // serial_printk                (terminal-cpu probe)
#include <log/log.h>             // log_debug                  (partial-present stats)
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>              // free — file_alloc uses calloc, not kmalloc

// ── The input device ops ─────────────────────────────────────
// The keyboard / mouse device ops live in kernel/driver/{keyboard,mouse}.c,
// while this device is architecture-neutral.  The references are weak so
// a platform without an input chain still links: there the ops do not exist,
// no input can be bound, and every bind is refused with EINVAL.
extern const struct devfs_ops keyboard_ops __attribute__((weak));
extern const struct devfs_ops mouse_ops __attribute__((weak));

// ── Per-file view state is declared in kernel/include/driver/gfx.h
//    so the test TU can reference the struct.  Here we only operate
//    on the slots table.

// ── Global view table ───────────────────────────────────────
// 16 fixed slots (spec §3 — 固定视图表最多 16 个).  Each slot is
// either NULL (free) or points at a gfx_view_t (configured).  The
// gfx_view_t itself is owned by the open file (f->dev_private) so
// release_file can match the slot clearing with the free.
typedef struct gfx_view_table {
    spinlock_T lock;
    gfx_view_t *slots[GFX_MAX_VIEWS];
} gfx_view_table_t;

static gfx_view_table_t g_gfx_table;

// ── Init ───────────────────────────────────────────────────
// Called from x86_64_boot_device_nodes (after devfs_init so the
// registration slot is open).  Lazily re-runnable; subsequent calls
// are no-ops.
void gfx_init(void)
{
    static int initialized = 0;
    if (initialized) return;
    initialized = 1;
    spin_init(&g_gfx_table.lock);
    for (int i = 0; i < GFX_MAX_VIEWS; i++) g_gfx_table.slots[i] = NULL;
    if (wm_ctl_init)
        wm_ctl_init();
    if (wm_ctl_publish)
        (void)wm_ctl_publish();
}

// ── gfx_open: allocate the per-file view struct ─────────────
// Returns a custom FD_DEV file_t whose dev_private points at a
// zeroed gfx_view.  No slot in the global table is reserved here;
// that happens on the first successful GFX_CREATE_VIEW.
static int gfx_open(const char *name, file_t **out_file)
{
    (void)name;
    if (!out_file) return -EINVAL;

    file_t *f = file_alloc();
    if (!f) return -ENOMEM;

    gfx_view_t *v = (gfx_view_t *)kmalloc(sizeof(*v));
    if (!v) {
        // file_alloc uses calloc(1, sizeof(file_t)) — bare calloc,
        // not kmalloc.  Use the production file_free so vfs_node_put
        // (NULL — file_alloc zeroed node) and the slab-free stay
        // symmetric with the success path.
        free(f);
        return -ENOMEM;
    }
    memset(v, 0, sizeof(*v));
    v->slot = -1;
    v->configured = false;

    f->type = FD_DEV;
    f->dev_private = v;
    *out_file = f;
    return 0;
}

// ── gfx_release_file: free the slot + view ──────────────────
// Fires from file_free (Task 1) on the final file_put.  We do
// NOT free(f) here — file_free does that immediately after.
static void gfx_pageflip_reset(gfx_view_t *v)
{
    if (!v || !v->pf_active) {
        return;
    }
    if (v->pf_front_page != 0u) {
        fb_lease_t lease;
        if (fb_gfx_writer_begin(&lease, v->mode_seq, v) == 0) {
            uint32_t fb_h = lease.snapshot.state.info.height;
            (void)fb_copy_page_leased(&lease, 0u, v->pf_front_page * fb_h);
            __sync_synchronize();
            (void)fb_backend_set_y_offset(0u);
            fb_writer_end(&lease);
        } else {
            (void)fb_backend_set_y_offset(0u);
        }
    }
    v->pf_active = false;
    v->pf_need_full_sync = false;
    v->pf_front_page = 0u;
    v->pf_prev_count = 0u;
}

static void gfx_hw_cursor_cleanup(gfx_view_t *v)
{
    if (!v || !v->hw_cursor_used) {
        return;
    }
    if (fb_owner_check(v, 0ULL) == 0) {
        (void)fb_backend_cursor_set_image(0u, 0u, 0u, 0u, NULL);
    }
    v->hw_cursor_used = false;
}

static bool gfx_rect_overlaps(const gfx_rect_t *a, const gfx_rect_t *b)
{
    uint64_t ax2 = (uint64_t)a->x + (uint64_t)a->w;
    uint64_t ay2 = (uint64_t)a->y + (uint64_t)a->h;
    uint64_t bx2 = (uint64_t)b->x + (uint64_t)b->w;
    uint64_t by2 = (uint64_t)b->y + (uint64_t)b->h;
    return (uint64_t)a->x < bx2 && (uint64_t)b->x < ax2 &&
           (uint64_t)a->y < by2 && (uint64_t)b->y < ay2;
}

static void gfx_coalesce_upload_rects(gfx_rect_t *rects, uint32_t *count)
{
    bool merged = true;
    while (merged && *count > 1u) {
        merged = false;
        for (uint32_t i = 0; i < *count; ++i) {
            for (uint32_t j = i + 1u; j < *count; ++j) {
                if (!gfx_rect_overlaps(&rects[i], &rects[j])) {
                    continue;
                }
                uint32_t x1 = rects[i].x < rects[j].x ? rects[i].x : rects[j].x;
                uint32_t y1 = rects[i].y < rects[j].y ? rects[i].y : rects[j].y;
                uint64_t ax2 = (uint64_t)rects[i].x + (uint64_t)rects[i].w;
                uint64_t ay2 = (uint64_t)rects[i].y + (uint64_t)rects[i].h;
                uint64_t bx2 = (uint64_t)rects[j].x + (uint64_t)rects[j].w;
                uint64_t by2 = (uint64_t)rects[j].y + (uint64_t)rects[j].h;
                uint64_t x2 = ax2 > bx2 ? ax2 : bx2;
                uint64_t y2 = ay2 > by2 ? ay2 : by2;
                uint64_t area_u = (x2 - x1) * (y2 - y1);
                uint64_t area_sum = (uint64_t)rects[i].w * (uint64_t)rects[i].h +
                                    (uint64_t)rects[j].w * (uint64_t)rects[j].h;
                if (area_u <= area_sum) {
                    rects[i].x = x1;
                    rects[i].y = y1;
                    rects[i].w = (uint32_t)(x2 - x1);
                    rects[i].h = (uint32_t)(y2 - y1);
                    rects[j] = rects[*count - 1u];
                    (*count)--;
                    merged = true;
                    break;
                }
            }
            if (merged) {
                break;
            }
        }
    }
}

static void gfx_release_file(file_t *f)
{
    if (!f || !f->dev_private) return;
    gfx_view_t *v = (gfx_view_t *)f->dev_private;

    gfx_hw_cursor_cleanup(v);
    gfx_pageflip_reset(v);

    // Detach view unconditionally from display coordinator before
    // clearing slot and freeing view memory.
    fb_owner_detach(v);

    uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
    if (v->slot >= 0 && v->slot < GFX_MAX_VIEWS &&
        g_gfx_table.slots[v->slot] == v) {
        g_gfx_table.slots[v->slot] = NULL;
    }
    v->slot = -1;
    v->configured = false;
    spin_unlock_irqrestore(&g_gfx_table.lock, flags);

    kfree(v);
    f->dev_private = NULL;
}

// ── gfx_ioctl_create_view ──────────────────────────────────
// Validate the view dimensions against the live framebuffer, then
// find a free slot and bind it.  Allocated slot + configured fields
// are stamped under the table lock; the caller's file is the only
// window into the slot for the duration.
static int gfx_ioctl_create_view(file_t *f, const gfx_view_desc_t *kdesc)
{
    gfx_view_t *v = (gfx_view_t *)f->dev_private;
    if (!v || !kdesc) return -EINVAL;

    fb_snapshot_t snap;
    int grc = fb_snapshot_read(&snap);
    if (grc < 0) return grc;
    if (snap.compositor_active) return -EACCES;

    // Spec §3 — only RGB32 framebuffers are supported.  A different
    // bpp / format means libgfx's stride assumption (width*4) would
    // be wrong, and silently accepting it would corrupt the fb.
    if (snap.state.info.format != GFX_FORMAT_RGB32) return -EINVAL;

    uint32_t fb_w = snap.state.info.width;
    uint32_t fb_h = snap.state.info.height;

    // Spec §3 — w, h non-zero.  Spec §4 — overflow-safe subtraction
    // form so UINT32_MAX w / h is rejected even when x or y is 0.
    if (kdesc->w == 0 || kdesc->h == 0) return -EINVAL;
    if (kdesc->w > UINT32_MAX / 4u)    return -EINVAL;
    if (kdesc->x > fb_w)              return -EINVAL;
    if (kdesc->w > fb_w - kdesc->x)   return -EINVAL;
    if (kdesc->y > fb_h)              return -EINVAL;
    if (kdesc->h > fb_h - kdesc->y)   return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);

    // Reconfigure rejection — the spec says the view is bound to a
    // single (x,y,w,h) rectangle for its lifetime; a second
    // GFX_CREATE_VIEW on the same file returns EINVAL.
    if (v->configured) {
        spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        return -EINVAL;
    }

    int slot = -1;
    for (int i = 0; i < GFX_MAX_VIEWS; i++) {
        if (g_gfx_table.slots[i] == NULL) { slot = i; break; }
    }
    if (slot < 0) {
        // 16 slots full — libgfx maps this to errno=EMFILE per spec §5.
        spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        return -EMFILE;
    }

    g_gfx_table.slots[slot] = v;
    v->slot        = slot;
    v->desc_x      = kdesc->x;
    v->desc_y      = kdesc->y;
    v->desc_w      = kdesc->w;
    v->desc_h      = kdesc->h;
    v->format      = GFX_FORMAT_RGB32;
    v->mode_seq    = snap.state.generation;
    v->configured  = true;

    spin_unlock_irqrestore(&g_gfx_table.lock, flags);
    return 0;
}

// ── gfx_ioctl_get_info ─────────────────────────────────────
// Snapshot under lock, then drop the lock and write the result back
// to userspace via copy_to_user_ft.  An unconfigured view returns
// EINVAL so libgfx can map that to errno.
static int gfx_ioctl_get_info(file_t *f, gfx_info_t *kinfo)
{
    gfx_view_t *v = (gfx_view_t *)f->dev_private;
    if (!v || !kinfo) return -EINVAL;

    uint32_t w, h, format;
    {
        uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
        if (!v->configured) {
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
            return -EINVAL;
        }
        w      = v->desc_w;
        h      = v->desc_h;
        format = v->format;
        spin_unlock_irqrestore(&g_gfx_table.lock, flags);
    }

    kinfo->width  = w;
    kinfo->height = h;
    kinfo->stride = w * 4u;
    kinfo->format = format;
    return 0;
}

// ── Partial-present stats (spec §8) ─────────────────────────────
//
// Per-ioctl instrumentation (NOT per-logical-frame: that's the
// display layer's job in Task 3).  Three numbers:
//   - full_success_ns / rect_success_ns : wall time of the success path
//     for full vs rect ioctls (terminal-cpu probe style; logged via
//     log_debug, not serial_printk, per the binding "新代码不新增
//     serial_printk" constraint).
//   - row_bytes_written : cumulative bytes written via fb_write_row_leased
//     across successful rows; on the rect path, per-success-row is w*4.
//     The "prefix" counter folds in the rows a previous FAILED rect
//     present successfully wrote before tripping — a lower bound for
//     the failed attempt's actual write volume, since the fault path
//     can longjmp with the row_count register clobbered.
//   - failed_attempts : any rect present that returned a negative
//     errno (EFAULT, ENOMEM, ESTALE, EACCES, EIO, EINVAL, ...).
//
// All counters are 64-bit atomic loads/stores so SMP racing updates
// don't lose a sample.  The log_debug throttle is 1 Hz (we sample the
// timestamp and skip the print if < 1 s since the previous one).
//
// The longjmp path MUST NOT read setjmp-volatile-changed locals;
// `prefix_bytes_this_attempt` is `volatile` so the compiler keeps the
// store across the longjmp and we can fold it into row_bytes_written
// on the next successful call.

static struct {
    uint64_t full_success_ns;
    uint64_t rect_success_ns;
    uint64_t batch_success_ns;
    uint64_t full_count;
    uint64_t rect_count;
    uint64_t batch_count;
    uint64_t row_bytes_written;          /* full path: stride per row */
    uint64_t prefix_bytes_to_fold;       /* unconsumed success prefix
                                          * from a failed attempt */
    uint64_t failed_attempts;
    uint64_t last_log_ns;
} g_present_stats;

static uint64_t atomic_load_u64(uint64_t *p)
{
    /* __atomic_load_n with __ATOMIC_RELAXED is the cheapest portable
     * primitive; the kernel's own inline asm atomic ops (x86_64 lock;
     * aarch64 ldar) match.  We avoid pulling in arch/spinlock.h's
     * spinlock type because stats counters are not lock-protected
     * invariants — torn mid-update is harmless (one sample lost). */
    return __atomic_load_n(p, __ATOMIC_RELAXED);
}

static void atomic_add_u64(uint64_t *p, uint64_t v)
{
    __atomic_add_fetch(p, v, __ATOMIC_RELAXED);
}

/* Fold any pending failure-prefix into the cumulative row-byte
 * counter.  Called at the top of every successful present so the
 * bytes a previous failed attempt successfully wrote are accounted
 * for before the new attempt's bytes land.  The volatile
 * read+compare-exchange pattern avoids a torn 0/prefix sequence when
 * a failure on another CPU races. */
static void fold_prefix_bytes(void)
{
    for (;;) {
        uint64_t cur = atomic_load_u64(&g_present_stats.prefix_bytes_to_fold);
        if (cur == 0) return;
        if (__atomic_compare_exchange_n(&g_present_stats.prefix_bytes_to_fold,
                                        &cur, 0, 0,
                                        __ATOMIC_ACQ_REL,
                                        __ATOMIC_RELAXED)) {
            atomic_add_u64(&g_present_stats.row_bytes_written, cur);
            return;
        }
    }
}

static void stats_log_maybe(uint64_t now_ns)
{
    uint64_t last = atomic_load_u64(&g_present_stats.last_log_ns);
    /* 1 second minimum spacing.  A torn read could let through two
     * samples within < 1 s — harmless for a stats line. */
    if (now_ns - last < (uint64_t)1000000000ULL) return;
    if (!__atomic_compare_exchange_n(&g_present_stats.last_log_ns,
                                     &last, now_ns, 0,
                                     __ATOMIC_ACQ_REL,
                                     __ATOMIC_RELAXED)) {
        return;     /* someone else logged */
    }

    uint64_t full_ns   = atomic_load_u64(&g_present_stats.full_success_ns);
    uint64_t rect_ns   = atomic_load_u64(&g_present_stats.rect_success_ns);
    uint64_t batch_ns  = atomic_load_u64(&g_present_stats.batch_success_ns);
    uint64_t full_n    = atomic_load_u64(&g_present_stats.full_count);
    uint64_t rect_n    = atomic_load_u64(&g_present_stats.rect_count);
    uint64_t batch_n   = atomic_load_u64(&g_present_stats.batch_count);
    uint64_t bytes     = atomic_load_u64(&g_present_stats.row_bytes_written);
    uint64_t failed    = atomic_load_u64(&g_present_stats.failed_attempts);
    uint64_t avg_full  = full_n  ? full_ns  / full_n  : 0;
    uint64_t avg_rect  = rect_n  ? rect_ns  / rect_n  : 0;
    uint64_t avg_batch = batch_n ? batch_ns / batch_n : 0;

    log_debug("gfx_present_stats: full=%llu avg_ns=%llu rect=%llu avg_ns=%llu "
              "batch=%llu batch_avg_ns=%llu "
              "bytes=%llu failed=%llu\n",
              full_n, avg_full, rect_n, avg_rect, batch_n, avg_batch,
              bytes, failed);
}

// ── gfx_ioctl_present ──────────────────────────────────────
// Spec §4: present validates the request struct's user range,
// snapshots the view rect under the lock, drops the lock, then
// acquires a frame-wide lease and walks the view row-by-row.
// Each row:
//   (a) re-checks the per-row user sub-range with
//       syscall_check_user_range (snapshot, not a pin),
//   (b) fault-tolerant copies the row bytes into a heap row buffer,
//   (c) calls fb_write_row_leased(&lease, x, y + row, buf, stride).
//
// On any fault, kfree the row buffer, release the lease, and return
// -EFAULT — earlier rows may already be visible on the fb (spec §4).
static int gfx_ioctl_present(file_t *f, gfx_present_req_t *ureq,
                             gfx_test_present_ab_t *probe)
{
    /* ── Terminal-CPU probe (Phase 1 instrumentation) ───────────────
     * Wall-time cost of a successful present, accumulated and dumped
     * every 256 calls. Counts only the rc==0 success path; error
     * returns are silently excluded so they don't bias the average.
     * Removed once we have the numbers (commit tty-cpu-probe done).
     */
    static uint64_t s_present_ns;
    static uint64_t s_present_count;
    uint64_t t_present0 = arch_clocksource_read_ns();

    gfx_view_t *v = (gfx_view_t *)f->dev_private;
    if (!v) return -EINVAL;

    // Stage 1: validate + copy the request struct.
    gfx_present_req_t kreq;
#ifdef OS01_TEST_GFX_PRESENT_AB
    if (probe) {
        kreq = probe->present;
        probe->copy_ns = 0;
        probe->fb_ns = 0;
    } else
#else
    (void)probe;
#endif
    {
        if (!ureq) return -EINVAL;
        if (!syscall_check_user_range((uint64_t)ureq, sizeof(kreq), false))
            return -EFAULT;
        if (copy_from_user_ft(&kreq, ureq, sizeof(kreq)) < 0)
            return -EFAULT;
    }

    // Stage 2: snapshot the view rectangle and mode_seq under the table lock.
    // The lock is dropped before any user-range check or copy_*_ft
    // call (those primitives may longjmp on user fault; holding a
    // spinlock across a longjmp would leak it).
    uint32_t v_x, v_y, v_w, v_h;
    uint64_t v_mode_seq;
    {
        uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
        if (!v->configured) {
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
            return -EINVAL;
        }
        v_x = v->desc_x;
        v_y = v->desc_y;
        v_w = v->desc_w;
        v_h = v->desc_h;
        v_mode_seq = v->mode_seq;
        spin_unlock_irqrestore(&g_gfx_table.lock, flags);
    }

    // Stage 3: validate stride / reserved / total byte count.  The
    // multiplication MUST be done in uint64_t — v_h * stride is at
    // most 2^32 * 2^32 (overflow), which would otherwise let a
    // hostile stride pass a malformed length to syscall_check_user_range.
    uint32_t expected_stride = v_w * 4u;
    if (kreq.stride != expected_stride) return -EINVAL;
    if (kreq.reserved != 0)             return -EINVAL;
    if (kreq.pixels == 0)               return -EFAULT;
    if (v_h != 0) {
        uint64_t total_bytes = (uint64_t)v_h * (uint64_t)kreq.stride;
        if (total_bytes > (uint64_t)SIZE_MAX) return -EINVAL;
        if (!syscall_check_user_range(kreq.pixels, total_bytes, false))
            return -EFAULT;
    }

    // Stage 4: acquire lease covering the entire frame.
    fb_lease_t lease;
    int lrc = fb_gfx_writer_begin(&lease, v_mode_seq, v);
    if (lrc < 0) return lrc;

    /* Row-by-row present path. Terminal-cpu investigation (commit
     * tty-cpu-probe-v1) confirmed two redundant costs inside the
     * prior loop:
     *
     *   1. The per-row syscall_check_user_range was redundant —
     *      Stage 3 already range-checked the whole
     *      [pixels, pixels + v_h*stride) user region.
     *   2. The per-row setjmp in copy_from_user_ft was hoistable:
     *      arm current->fault_jmp ONCE for the loop and memcpy
     *      inline per row. A fault on any row longjmps to the
     *      cleanup below; spec §4 already accepts that early rows
     *      may have become visible by then.
     *
     * On QEMU TCG these are near-free because clang folds the
     * setjmp/longjmp pair into IR intrinsic calls and the kernel's
     * TLB is hot, so the per-iteration wall time is dominated by
     * fb_write_row_leased (47.9 µs / row in the recorded run, ≈33 ns
     * per pixel). On bare metal the savings should be visible —
     * each redundant setjmp+PT walk is a few µs, and 1080 of them
     * × 1-2 present/s adds up. See
     * docs/roadmap.md parked "terminal 长时间占用 CPU 约 16%" for
     * the full investigation and follow-up.
     */
    size_t row_buf_size = (size_t)kreq.stride;
    void *row_buf = kmalloc(row_buf_size);
    if (!row_buf) {
        fb_writer_end(&lease);
        return -ENOMEM;
    }

    int rc = 0;
    struct uaccess_fault_state uf;
    uaccess_fault_begin(uf) {
        for (uint32_t row = 0; row < v_h; row++) {
            uint64_t row_addr = kreq.pixels + (uint64_t)row * (uint64_t)kreq.stride;
#ifdef OS01_TEST_GFX_PRESENT_AB
            uint64_t before_copy = probe ? arch_clocksource_read_ns() : 0;
#endif
            if (uaccess_copy_from_user_fast(row_buf, (const void *)(uintptr_t)row_addr,
                                            (size_t)kreq.stride) < 0) {
                rc = -EFAULT;
                break;
            }
            int wrc;
#ifdef OS01_TEST_GFX_PRESENT_AB
            if (probe) {
                uint64_t before_fb = arch_clocksource_read_ns();
                /* A = the historic byte copy, B = the wide write.  The
                 * normal present path below uses the wide writer. */
                wrc = probe->wide
                    ? fb_write_row_wide_leased(&lease, v_x, v_y + row, row_buf, kreq.stride)
                    : fb_write_row_byte_leased(&lease, v_x, v_y + row, row_buf, kreq.stride);
                uint64_t after_fb = arch_clocksource_read_ns();
                probe->copy_ns += before_fb - before_copy;
                probe->fb_ns += after_fb - before_fb;
            } else
#endif
                wrc = fb_write_row_leased(&lease, v_x, v_y + row, row_buf, kreq.stride);
            if (wrc < 0) { rc = wrc; break; }
        }
    } else {
        rc = -EFAULT;
    }
    uaccess_fault_end(uf);

    kfree(row_buf);
    fb_writer_end(&lease);
    fb_backend_flush_rect(v_x, v_y, v_w, v_h);

    /* No explicit store fence here, and none is needed.
     *
     * fb_writer_end() (called just above) takes the display state lock.
     * The x86 spinlock's spin_lock() is a LOCK-prefixed read-modify-write
     * ("lock decq") with a "memory" clobber, i.e. a full barrier: it is
     * strictly stronger than the sfence that used to sit at this point.
     * An sfence here would therefore be redundant.
     *
     * What this ordering does NOT provide: any display-completion or
     * vsync semantics.  The host-side scanout samples the same physical
     * memory independently of this present, so a frame can still be
     * observed half-updated.  Removing that requires page flipping /
     * double buffering, which this driver does not implement (see the
     * "What this does NOT do" note at the top of this file). */

    if (rc < 0) return rc;

    /* Fold any pending failed-attempt prefix bytes from a previous
     * rect/full present into the cumulative counter, then add THIS
     * attempt's bytes (v_h * stride for the full path).  Spec §8:
     * kernel gfx counts row-write bytes per success row; the rect
     * path's prefix folding rule applies symmetrically here. */
    fold_prefix_bytes();
    atomic_add_u64(&g_present_stats.row_bytes_written,
                   (uint64_t)v_h * (uint64_t)kreq.stride);

    /* Phase 1 instrumentation: aggregate cost & rate, dump every 256
     * successful presents so a QEMU 10 s run leaves multiple points. */
    {
        uint64_t dt = arch_clocksource_read_ns() - t_present0;
        atomic_add_u64(&g_present_stats.full_success_ns, dt);
        atomic_add_u64(&g_present_stats.full_count, 1);
        s_present_ns += dt;
        s_present_count++;
        if ((s_present_count & 0xffu) == 0) {
            log_debug("gfx_present: count=%llu total_ns=%llu avg_ns=%llu\n",
                      s_present_count, s_present_ns,
                      s_present_ns / s_present_count);
        }
    }
    stats_log_maybe(arch_clocksource_read_ns());
    return 0;
}

// ── gfx_ioctl_present_rect — Task 1 partial-rectangle path ─────
//
// Spec §4+§5.  Owns one fb_gfx_writer_begin lease across the rect's
// rows, validates geometry/stride/user-range with NO implicit
// clipping, and walks the bounce-per-row path with a single fault
// context (per-prefix byte counter is volatile — see fold rule above).
//
// Error returns: -EFAULT (user range fault / fault mid-memcpy),
// -EINVAL (geometry / stride / reserved / unconfigured view),
// -EACCES / -EAGAIN / -ESTALE / -EIO / -EBUSY / -ENOMEM from the
// lease and kmalloc paths, propagated unchanged.
static int gfx_ioctl_present_rect(file_t *f, gfx_present_rect_req_t *ureq)
{
    uint64_t t_present0 = arch_clocksource_read_ns();

    gfx_view_t *v = (gfx_view_t *)f->dev_private;
    if (!v || !ureq) return -EINVAL;

    // Stage 1: validate + copy the request struct.
    if (!syscall_check_user_range((uint64_t)ureq,
                                  sizeof(gfx_present_rect_req_t), false))
        return -EFAULT;
    gfx_present_rect_req_t kreq;
    if (copy_from_user_ft(&kreq, ureq, sizeof(kreq)) < 0)
        return -EFAULT;

    // Stage 2: snapshot the view rectangle + mode_seq under the lock,
    // then drop the lock BEFORE any user-range check / setjmp arm.
    uint32_t v_x, v_y, v_w, v_h;
    uint64_t v_mode_seq;
    {
        uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
        if (!v->configured) {
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
            return -EINVAL;
        }
        v_x = v->desc_x;
        v_y = v->desc_y;
        v_w = v->desc_w;
        v_h = v->desc_h;
        v_mode_seq = v->mode_seq;
        spin_unlock_irqrestore(&g_gfx_table.lock, flags);
    }

    // Stage 3: geometry (subtraction form, rejects zero + UINT32_MAX).
    if (kreq.w == 0 || kreq.h == 0)             return -EINVAL;
    if (kreq.x > v_w || kreq.w > v_w - kreq.x)  return -EINVAL;
    if (kreq.y > v_h || kreq.h > v_h - kreq.y)  return -EINVAL;
    if (kreq.reserved != 0)                     return -EINVAL;

    // Spec §4: stride MUST equal view_w * 4.  Reject anything else,
    // including zero stride (would silently underwrite the buffer).
    uint32_t expected_stride = v_w * 4u;
    if (kreq.stride != expected_stride)         return -EINVAL;

    // Stage 4: address arithmetic.  Everything in uint64_t with
    // explicit overflow rejection — the geometry subtractions above
    // do not catch a hostile stride passed as `pixels` (per spec
    // §5 the user pointer must lie in the user range and the
    // envelope must be representable).
    if (kreq.pixels == 0)                       return -EFAULT;
    uint64_t y_term = (uint64_t)kreq.y * (uint64_t)kreq.stride;
    uint64_t x_term = (uint64_t)kreq.x * 4u;
    if (y_term + x_term < y_term)               return -EFAULT;   /* y*stride overflow */
    uint64_t first = kreq.pixels + y_term + x_term;
    if (first < kreq.pixels)                    return -EFAULT;   /* + y*stride overflow */
    /* (h-1)*stride + w*4 */
    uint64_t last_row_off = ((uint64_t)kreq.h - 1u) * (uint64_t)kreq.stride;
    if (last_row_off / (uint64_t)kreq.stride != (uint64_t)kreq.h - 1u) return -EFAULT;
    uint64_t last_row_bytes = last_row_off + (uint64_t)kreq.w * 4u;
    if (last_row_bytes < last_row_off)          return -EFAULT;
    uint64_t length = last_row_bytes;
    if (!syscall_check_user_range(first, length, false))
        return -EFAULT;

    // Stage 5: acquire one lease covering the entire frame.  The
    // lease's snapshot gives us the destination base + mode_seq; we
    // never read live Pos again, so a concurrent mode flip does not
    // tear our writes.
    fb_lease_t lease;
    int lrc = fb_gfx_writer_begin(&lease, v_mode_seq, v);
    if (lrc < 0) return lrc;

    // Stage 6: bounce = exactly w*4 bytes.  Spec §5 rejects
    // allocating anything larger; the per-row copy is always w*4.
    uint32_t row_bytes = kreq.w * 4u;
    void *row_buf = kmalloc(row_bytes);
    if (!row_buf) {
        fb_writer_end(&lease);
        atomic_add_u64(&g_present_stats.failed_attempts, 1);
        return -ENOMEM;
    }

    volatile uint64_t prefix_bytes_this_attempt = 0;

    int rc = 0;
    struct uaccess_fault_state uf;
    uaccess_fault_begin(uf) {
        for (uint32_t i = 0; i < kreq.h; i++) {
            uint64_t row_addr = kreq.pixels +
                                ((uint64_t)kreq.y + (uint64_t)i) *
                                (uint64_t)kreq.stride +
                                (uint64_t)kreq.x * 4u;
            if (uaccess_copy_from_user_fast(row_buf, (const void *)(uintptr_t)row_addr,
                                            (size_t)row_bytes) < 0) {
                atomic_add_u64(&g_present_stats.prefix_bytes_to_fold,
                              prefix_bytes_this_attempt);
                rc = -EFAULT;
                break;
            }
            int wrc = fb_write_row_leased(&lease,
                                          v_x + kreq.x,
                                          v_y + kreq.y + i,
                                          row_buf, row_bytes);
            if (wrc < 0) { rc = wrc; break; }
            prefix_bytes_this_attempt += (uint64_t)row_bytes;
        }
    } else {
        /* Longjmp from inline-memcpy fault.  Spec §5: early rows
         * may have become visible; we count the SUCCESSFUL rows
         * (prefix_bytes_this_attempt) into the prefix-to-fold
         * accumulator and report EFAULT. */
        atomic_add_u64(&g_present_stats.prefix_bytes_to_fold,
                      prefix_bytes_this_attempt);
        rc = -EFAULT;
    }
    uaccess_fault_end(uf);

    kfree(row_buf);
    fb_writer_end(&lease);
    fb_backend_flush_rect(v_x + kreq.x, v_y + kreq.y, kreq.w, kreq.h);

    /* No explicit store fence here, and none is needed -- see the
     * comment in gfx_ioctl_present(): fb_writer_end() takes the display
     * state lock, whose x86 LOCK-prefixed read-modify-write is a full
     * barrier, strictly stronger than an sfence.  It provides store
     * ordering only; it says nothing about vsync or display
     * completion. */

    if (rc < 0) {
        atomic_add_u64(&g_present_stats.failed_attempts, 1);
        return rc;
    }

    /* Success path.  Fold any pending failed-prefix bytes BEFORE we
     * add this attempt's bytes — that way the cumulative
     * row_bytes_written is monotonic and the per-second log keeps
     * reading in the same order as the writes happened. */
    fold_prefix_bytes();

    /* `rows_written * row_bytes == prefix_bytes_this_attempt` on the
     * success path; add it directly to the cumulative counter. */
    atomic_add_u64(&g_present_stats.row_bytes_written, prefix_bytes_this_attempt);

    uint64_t dt = arch_clocksource_read_ns() - t_present0;
    atomic_add_u64(&g_present_stats.rect_success_ns, dt);
    atomic_add_u64(&g_present_stats.rect_count, 1);
    stats_log_maybe(arch_clocksource_read_ns());
    return 0;
}

// ── gfx_ioctl_present_rects — damage-region BATCH present ─────
//
// Spec 2026-11-19 §5 (docs/superpowers/specs/2026-11-19-gfx-damage-
// batch-present-design.md).  Per-rect semantics are exactly those of
// gfx_ioctl_present_rect, but one ioctl carries up to
// GFX_PRESENT_RECTS_MAX view-local rects from ONE full-view buffer:
// single lease, single fault context, one shared max_w*4 bounce.
// ANY invalid rect (or bad count / reserved / completed_rects-in /
// stride / rects array) rejects the WHOLE batch with zero fb writes.
// Rects run in array order and may overlap (later wins).
//
// completed_rects is IN/OUT: caller transmits 0 (else EINVAL); on
// success we write back count; on failure the number of rects FULLY
// completed before the failure point.  The write-back is best-effort
// (copy_to_user_ft after the fault context is restored); it never
// changes the return value or errno.
static int gfx_ioctl_present_rects(file_t *f, gfx_present_rects_req_t *ureq)
{
    uint64_t t_present0 = arch_clocksource_read_ns();

    gfx_view_t *v = (gfx_view_t *)f->dev_private;
    if (!v || !ureq) return -EINVAL;

    // Stage 1: validate + copy the request struct.
    if (!syscall_check_user_range((uint64_t)ureq,
                                  sizeof(gfx_present_rects_req_t), false))
        return -EFAULT;
    gfx_present_rects_req_t kreq;
    if (copy_from_user_ft(&kreq, ureq, sizeof(kreq)) < 0)
        return -EFAULT;

    // Best-effort write-back helper point: on every path from here
    // down, kreq.completed_rects carries k (0 for pre-execution
    // rejections) and is copied back before returning.
#define RECTS_WRITEBACK()                                          \
    do {                                                           \
        copy_to_user_ft(ureq, &kreq, sizeof(kreq));                \
    } while (0)

    // Stage 2: snapshot the view rectangle + mode_seq under the lock,
    // then drop the lock BEFORE any user-range check / setjmp arm.
    uint32_t v_x, v_y, v_w, v_h;
    uint64_t v_mode_seq;
    {
        uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
        if (!v->configured) {
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
            return -EINVAL;
        }
        v_x = v->desc_x;
        v_y = v->desc_y;
        v_w = v->desc_w;
        v_h = v->desc_h;
        v_mode_seq = v->mode_seq;
        spin_unlock_irqrestore(&g_gfx_table.lock, flags);
    }

    // Stage 3: batch-level request fields.
    if (kreq.reserved != 0)                       return -EINVAL;
    if (kreq.completed_rects != 0)                return -EINVAL;
    if (kreq.count == 0 || kreq.count > GFX_PRESENT_RECTS_MAX) return -EINVAL;
    uint32_t expected_stride = v_w * 4u;
    if (kreq.stride != expected_stride)           return -EINVAL;

    // Stage 4: stage the rect array through the fault-tolerant path.
    uint64_t array_bytes = (uint64_t)kreq.count * sizeof(gfx_rect_t);
    if (array_bytes / sizeof(gfx_rect_t) != (uint64_t)kreq.count)
        return -EFAULT;
    if (!syscall_check_user_range((uint64_t)kreq.rects, array_bytes, false)) {
        kreq.completed_rects = 0;
        RECTS_WRITEBACK();
        return -EFAULT;
    }
    gfx_rect_t *krects = kmalloc((size_t)array_bytes);
    if (!krects) {
        RECTS_WRITEBACK();
        return -ENOMEM;
    }
    if (copy_from_user_ft(krects, (const void *)(uintptr_t)kreq.rects,
                          (size_t)array_bytes) < 0) {
        kfree(krects);
        kreq.completed_rects = 0;
        RECTS_WRITEBACK();
        return -EFAULT;
    }

    // Stage 5: per-rect validation, single pass — geometry
    // (subtraction form), overflow-safe envelope math, user range.
    // ANY failure rejects the whole batch with zero fb writes.
    uint32_t max_w = 0;
    uint32_t bx = UINT32_MAX, by = UINT32_MAX, bx2 = 0, by2 = 0;
    for (uint32_t i = 0; i < kreq.count; i++) {
        const gfx_rect_t *r = &krects[i];
        if (r->w == 0 || r->h == 0) {
            kfree(krects);
            RECTS_WRITEBACK();
            return -EINVAL;
        }
        if (r->x > v_w || r->w > v_w - r->x) {
            kfree(krects);
            RECTS_WRITEBACK();
            return -EINVAL;
        }
        if (r->y > v_h || r->h > v_h - r->y) {
            kfree(krects);
            RECTS_WRITEBACK();
            return -EINVAL;
        }
        if (r->w > max_w) max_w = r->w;
        if (r->x < bx) bx = r->x;
        if (r->y < by) by = r->y;
        if (r->x + r->w > bx2) bx2 = r->x + r->w;
        if (r->y + r->h > by2) by2 = r->y + r->h;

        if (kreq.pixels == 0) {
            kfree(krects);
            kreq.completed_rects = 0;
            RECTS_WRITEBACK();
            return -EFAULT;
        }
        uint64_t y_term = (uint64_t)r->y * (uint64_t)kreq.stride;
        uint64_t x_term = (uint64_t)r->x * 4u;
        if (y_term + x_term < y_term) {
            kfree(krects);
            kreq.completed_rects = 0;
            RECTS_WRITEBACK();
            return -EFAULT;
        }
        uint64_t first = kreq.pixels + y_term + x_term;
        if (first < kreq.pixels) {
            kfree(krects);
            kreq.completed_rects = 0;
            RECTS_WRITEBACK();
            return -EFAULT;
        }
        uint64_t last_row_off = ((uint64_t)r->h - 1u) * (uint64_t)kreq.stride;
        if (last_row_off / (uint64_t)kreq.stride != (uint64_t)r->h - 1u) {
            kfree(krects);
            kreq.completed_rects = 0;
            RECTS_WRITEBACK();
            return -EFAULT;
        }
        uint64_t length = last_row_off + (uint64_t)r->w * 4u;
        if (length < last_row_off) {
            kfree(krects);
            kreq.completed_rects = 0;
            RECTS_WRITEBACK();
            return -EFAULT;
        }
        if (!syscall_check_user_range(first, length, false)) {
            kfree(krects);
            kreq.completed_rects = 0;
            RECTS_WRITEBACK();
            return -EFAULT;
        }
    }

    // Stage 6: one lease for the whole batch; destination geometry
    // comes from the lease snapshot only.
    fb_lease_t lease;
    int lrc = fb_gfx_writer_begin(&lease, v_mode_seq, v);
    if (lrc < 0) {
        kfree(krects);
        RECTS_WRITEBACK();
        return lrc;
    }
    /* Event tracing counts only compositor-lease presents: keep this
     * lease's flag, the lease itself ends before the success path. */
    const bool trace_compositor = lease.snapshot.compositor_active;

    /* Stage 6.5: Check hardware double-buffered BGA page-flip eligibility
     * for the full-screen compositor. When active, all writes target the
     * off-screen back page (y_offset = back_page * fb_h), then an atomic
     * VBE_DISPI_INDEX_Y_OFFSET flip publishes the complete frame tear-free. */
    uint32_t fb_w = lease.snapshot.state.info.width;
    uint32_t fb_h = lease.snapshot.state.info.height;
    uint64_t fb_stride = (uint64_t)lease.snapshot.state.info.stride;
    if (fb_stride == 0u) fb_stride = (uint64_t)fb_w * 4u;

    bool use_pageflip =
        lease.snapshot.compositor_active &&
        v_x == 0u && v_y == 0u && v_w == fb_w && v_h == fb_h &&
        fb_h <= 0x7FFFu &&
        (uint64_t)fb_h * 2u * fb_stride <= lease.snapshot.mapped_size &&
        fb_backend_can_pageflip(fb_h);

    gfx_rect_t *upload_rects = krects;
    uint32_t upload_count = kreq.count;
    uint32_t upload_max_w = max_w;
    bool upload_rects_owned = false;
    uint32_t back_page = 0u;
    uint32_t back_y_off = 0u;

    if (use_pageflip) {
        uint64_t full_bytes = (uint64_t)v_h * (uint64_t)kreq.stride;
        if (!syscall_check_user_range(kreq.pixels, full_bytes, false)) {
            use_pageflip = false;
        } else {
            back_page = v->pf_active ? (1u - v->pf_front_page) : 1u;
            back_y_off = back_page * fb_h;

            if (!v->pf_active || v->pf_need_full_sync) {
                upload_rects = kmalloc(sizeof(gfx_rect_t));
                if (!upload_rects) {
                    use_pageflip = false;
                    upload_rects = krects;
                } else {
                    upload_rects[0] = (gfx_rect_t){ 0u, 0u, fb_w, fb_h };
                    upload_count = 1u;
                    upload_max_w = fb_w;
                    upload_rects_owned = true;
                }
            } else {
                uint32_t total_cap = v->pf_prev_count + kreq.count;
                upload_rects = kmalloc((size_t)total_cap * sizeof(gfx_rect_t));
                if (!upload_rects) {
                    use_pageflip = false;
                    upload_rects = krects;
                } else {
                    uint32_t n = 0u;
                    for (uint32_t i = 0; i < v->pf_prev_count; ++i) {
                        upload_rects[n++] = v->pf_prev_rects[i];
                    }
                    for (uint32_t i = 0; i < kreq.count; ++i) {
                        upload_rects[n++] = krects[i];
                    }
                    gfx_coalesce_upload_rects(upload_rects, &n);
                    upload_count = n;
                    upload_max_w = 0u;
                    for (uint32_t i = 0; i < n; ++i) {
                        if (upload_rects[i].w > upload_max_w) {
                            upload_max_w = upload_rects[i].w;
                        }
                    }
                    upload_rects_owned = true;
                }
            }
        }
    }

    // Stage 7: one shared bounce buffer sized to the widest upload rect.
    void *row_buf = kmalloc((size_t)upload_max_w * 4u);
    if (!row_buf) {
        if (upload_rects_owned) kfree(upload_rects);
        fb_writer_end(&lease);
        kfree(krects);
        atomic_add_u64(&g_present_stats.failed_attempts, 1);
        RECTS_WRITEBACK();
        return -ENOMEM;
    }

    volatile uint64_t prefix_bytes_this_attempt = 0;
    volatile uint32_t completed = 0;

    int rc = 0;
    struct uaccess_fault_state uf;
    uaccess_fault_begin(uf) {
        for (uint32_t i = 0; i < upload_count; i++) {
            const gfx_rect_t *r = &upload_rects[i];
            uint32_t row_bytes = r->w * 4u;
            for (uint32_t row = 0; row < r->h; row++) {
                uint64_t row_addr = kreq.pixels +
                                    ((uint64_t)r->y + (uint64_t)row) *
                                    (uint64_t)kreq.stride +
                                    (uint64_t)r->x * 4u;
                if (uaccess_copy_from_user_fast(row_buf,
                                                (const void *)(uintptr_t)row_addr,
                                                (size_t)row_bytes) < 0) {
                    atomic_add_u64(&g_present_stats.prefix_bytes_to_fold,
                                  prefix_bytes_this_attempt);
                    rc = -EFAULT;
                    break;
                }
                int wrc = use_pageflip
                    ? fb_write_row_page_leased(&lease,
                                               v_x + r->x,
                                               v_y + r->y + row,
                                               back_y_off,
                                               row_buf, row_bytes)
                    : fb_write_row_leased(&lease,
                                          v_x + r->x,
                                          v_y + r->y + row,
                                          row_buf, row_bytes);
                if (wrc < 0) { rc = wrc; break; }
                prefix_bytes_this_attempt += (uint64_t)row_bytes;
            }
            if (rc < 0) break;
            if (!use_pageflip) {
                completed++;
            }
        }
    } else {
        /* Longjmp from an inline-memcpy fault: the failing rect's
         * partial rows may be visible (counted in the prefix), rects
         * after it were not attempted. */
        atomic_add_u64(&g_present_stats.prefix_bytes_to_fold,
                      prefix_bytes_this_attempt);
        rc = -EFAULT;
    }
    uaccess_fault_end(uf);

    struct fb_rect *flush_list = NULL;
    uint32_t flush_count = 0u;
    uint16_t flip_y_off = 0u;
    bool do_present_page = false;

    if (use_pageflip) {
        if (rc == 0) {
            __sync_synchronize();
            flush_list = (struct fb_rect *)kmalloc((size_t)upload_count * sizeof(struct fb_rect));
            if (flush_list) {
                for (uint32_t i = 0u; i < upload_count; ++i) {
                    flush_list[i].x = v_x + upload_rects[i].x;
                    flush_list[i].y = v_y + upload_rects[i].y;
                    flush_list[i].w = upload_rects[i].w;
                    flush_list[i].h = upload_rects[i].h;
                }
                flush_count = upload_count;
            }
            flip_y_off = (uint16_t)back_y_off;
            do_present_page = true;
        } else {
            /* Back buffer may be partially written; keep front page intact
             * and force a clean full sync on the next valid frame. */
            v->pf_need_full_sync = true;
        }
    } else if (completed > 0u) {
        flush_list = (struct fb_rect *)kmalloc((size_t)completed * sizeof(struct fb_rect));
        if (flush_list) {
            for (uint32_t i = 0u; i < completed; ++i) {
                flush_list[i].x = v_x + krects[i].x;
                flush_list[i].y = v_y + krects[i].y;
                flush_list[i].w = krects[i].w;
                flush_list[i].h = krects[i].h;
            }
            flush_count = completed;
        }
    }

    kfree(row_buf);
    if (upload_rects_owned) kfree(upload_rects);
    fb_writer_end(&lease);

    if (do_present_page) {
        if (fb_backend_present_page(flip_y_off, flush_list, flush_count) == 0) {
            bool was_active = v->pf_active;
            v->pf_active = true;
            v->pf_front_page = back_page;
            /* Frame 0 initialized page 1; Frame 1 initializes page 0;
             * Frame 2+ has both pages synchronized for partial deltas. */
            v->pf_need_full_sync = !was_active;
            v->pf_prev_count = kreq.count;
            memcpy(v->pf_prev_rects, krects,
                   (size_t)kreq.count * sizeof(gfx_rect_t));
            completed = kreq.count;
        } else {
            v->pf_need_full_sync = true;
            rc = -EIO;
        }
    } else if (!use_pageflip) {
        if (flush_list && flush_count > 0u) {
            (void)fb_backend_flush_rects(0u, flush_list, flush_count);
        } else if (bx != UINT32_MAX && by != UINT32_MAX) {
            (void)fb_backend_flush_rect(v_x + bx, v_y + by, bx2 - bx, by2 - by);
        }
    }

    if (flush_list) kfree(flush_list);
    kfree(krects);

    /* Best-effort write-back — a fault here does not change rc. */
    kreq.completed_rects = completed;
    RECTS_WRITEBACK();

    if (rc < 0) {
        atomic_add_u64(&g_present_stats.failed_attempts, 1);
        return rc;
    }

    /* Success path — same fold-then-add ordering as the rect path. */
    fold_prefix_bytes();
    atomic_add_u64(&g_present_stats.row_bytes_written,
                   prefix_bytes_this_attempt);

    {
        uint64_t dt = arch_clocksource_read_ns() - t_present0;
        atomic_add_u64(&g_present_stats.batch_success_ns, dt);
        atomic_add_u64(&g_present_stats.batch_count, 1);
    }
    stats_log_maybe(arch_clocksource_read_ns());
    /* arg1 is the caller's original rect count; page-flip coalescing only
     * changes the upload set, never kreq.count. */
    if (trace_compositor)
        event_trace_emit(EVENT_WM_FRAME, (uint64_t)current->pid, kreq.count);
    return 0;
#undef RECTS_WRITEBACK
}

// ── gfx_input_file_check ─────────────────────────────────────
// The input descriptor must be READABLE and must belong to the
// expected input device.  The device identity is checked against the
// EXACT device ops — never against a path string, a PID or a node
// name, so a recycled descriptor can never be mistaken for the device.
static int gfx_input_file_check(file_t *f, const struct devfs_ops *expected)
{
    if (!f) return -EBADF;
    if (f->type != FD_DEV) return -EINVAL;
    /* The access mode is the low two bits of the open flags: O_RDONLY
     * 0, O_WRONLY 1, O_RDWR 2 (there is no O_ACCMODE in this tree), so
     * a write-only descriptor is rejected even when it carries other
     * flags (O_APPEND, O_TRUNC, ...). */
    if ((f->flags & 3) == O_WRONLY) return -EINVAL;
    const struct devfs_ops *ops = devfs_get_file_ops(f);
    if (!ops || !expected || ops != expected) return -EINVAL;
    return 0;
}

// ── gfx_ioctl_file — Task 1 dispatch ────────────────────────
// This is the ops->ioctl_file callback; devfs_ioctl_file prefers
// it over the node-only callback.  Every command stages its
// argument via syscall_check_user_range + copy_*_ft (no direct
// dereference of a user pointer).
static int gfx_ioctl_file(file_t *f, int cmd, void *arg)
{
    if (!f) return -EINVAL;

    switch (cmd) {
    case GFX_CREATE_VIEW: {
        if (!arg) return -EINVAL;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_view_desc_t), false))
            return -EFAULT;
        gfx_view_desc_t kdesc;
        if (copy_from_user_ft(&kdesc, arg, sizeof(kdesc)) < 0)
            return -EFAULT;
        return gfx_ioctl_create_view(f, &kdesc);
    }
    case GFX_GET_INFO: {
        if (!arg) return -EINVAL;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_info_t), true))
            return -EFAULT;
        gfx_info_t kinfo;
        int grc = gfx_ioctl_get_info(f, &kinfo);
        if (grc < 0) return grc;
        {
            ssize_t user_copy_rc = copy_to_user_ft(arg, &kinfo, sizeof(kinfo));
            if (user_copy_rc < 0) return user_copy_rc;
        }
        return 0;
    }
    case GFX_PRESENT: {
        // gfx_ioctl_present itself does syscall_check_user_range +
        // copy_from_user_ft on the request struct.
        return gfx_ioctl_present(f, (gfx_present_req_t *)arg, NULL);
    }
#ifdef OS01_TEST_GFX_PRESENT_AB
    case GFX_TEST_PRESENT_AB: {
        gfx_test_present_ab_t probe;
        if (!syscall_check_user_range((uintptr_t)arg, sizeof(probe), true) ||
            copy_from_user_ft(&probe, arg, sizeof(probe)) < 0)
            return -EFAULT;
        if (probe.wide > 1 || probe.reserved)
            return -EINVAL;
        int rc = gfx_ioctl_present(f, NULL, &probe);
        if (rc < 0)
            return rc;
        return copy_to_user_ft(arg, &probe, sizeof(probe)) < 0 ? -EFAULT : 0;
    }
#endif
    case GFX_PRESENT_RECT: {
        // Same staging pattern as GFX_PRESENT — the rect handler
        // itself does syscall_check_user_range + copy_from_user_ft
        // on the 32 B request struct.
        return gfx_ioctl_present_rect(f, (gfx_present_rect_req_t *)arg);
    }
    case GFX_PRESENT_RECTS: {
        // Damage-region batch present: the handler stages the 32 B
        // request struct AND the rect array through the
        // fault-tolerant path; per-rect validation rejects the whole
        // batch before any fb write.
        return gfx_ioctl_present_rects(f, (gfx_present_rects_req_t *)arg);
    }
    case GFX_ACQUIRE: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        uint64_t mode_seq;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            mode_seq = v->mode_seq;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }
        return fb_owner_acquire(v, mode_seq);
    }
    case GFX_ACQUIRE_EX: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_acquire_req_t), false))
            return -EFAULT;
        gfx_acquire_req_t kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        if (kreq.reserved != 0)
            return -EINVAL;
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        uint64_t mode_seq;
        gfx_view_desc_t rect;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            mode_seq = v->mode_seq;
            rect.x = v->desc_x;
            rect.y = v->desc_y;
            rect.w = v->desc_w;
            rect.h = v->desc_h;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }
        return fb_owner_acquire_ex(v, mode_seq, kreq.flags, &rect);
    }
    case GFX_RELEASE: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }
        gfx_hw_cursor_cleanup(v);
        gfx_pageflip_reset(v);
        return fb_owner_release(v);
    }
    case GFX_REGISTER_FALLBACK: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;

        fb_snapshot_t snap;
        int s_rc = fb_snapshot_read(&snap);
        if (s_rc < 0) return s_rc;

        uint64_t mode_seq;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            if (v->desc_x != 0 || v->desc_y != 0 ||
                v->desc_w != snap.state.info.width ||
                v->desc_h != snap.state.info.height) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            mode_seq = v->mode_seq;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }
        return fb_owner_register_fallback(v, mode_seq);
    }
    case GFX_GET_DISPLAY_STATE: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_display_state_t), true))
            return -EFAULT;

        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }

        gfx_display_state_t kstate;
        int grc = fb_owner_get_state(v, &kstate);
        if (grc < 0) return grc;

        if (copy_to_user_ft(arg, &kstate, sizeof(kstate)) < 0)
            return -EFAULT;
        return 0;
    }
    case GFX_REPLACE_FALLBACK: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_replace_fallback_t), false))
            return -EFAULT;

        gfx_replace_fallback_t kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;

        if (kreq.reserved != 0)
            return -EINVAL;

        gfx_view_t *new_v = (gfx_view_t *)f->dev_private;
        if (!new_v) return -EINVAL;

        fb_snapshot_t snap;
        int s_rc = fb_snapshot_read(&snap);
        if (s_rc < 0) return s_rc;

        uint64_t new_mode_seq;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!new_v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            if (new_v->desc_x != 0 || new_v->desc_y != 0 ||
                new_v->desc_w != snap.state.info.width ||
                new_v->desc_h != snap.state.info.height) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            new_mode_seq = new_v->mode_seq;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }

        if (kreq.old_fd < 0 || kreq.old_fd >= NOFILE) return -EBADF;

        file_t *old_file = files_get_file(current->files, kreq.old_fd);
        if (!old_file) return -EBADF;

        if (old_file->type != FD_DEV) {
            file_put(old_file);
            return -EINVAL;
        }

        const struct devfs_ops *ops = devfs_get_file_ops(old_file);
        if (!old_file->node || ops != &gfx_ops) {
            file_put(old_file);
            return -EINVAL;
        }

        gfx_view_t *old_v = NULL;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            old_v = (gfx_view_t *)old_file->dev_private;
            if (!old_v || !old_v->configured || old_v->slot < 0 ||
                old_v->slot >= GFX_MAX_VIEWS ||
                g_gfx_table.slots[old_v->slot] != old_v) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                file_put(old_file);
                return -EINVAL;
            }
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }

        int rrc = fb_owner_replace_fallback(old_v, new_v, new_mode_seq);
        file_put(old_file);
        return rrc;
    }
    case GFX_BIND_INPUT: {
        if (!arg) return -EFAULT;
        // INOUT: the whole struct must be readable AND writable.
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_bind_input_t), false))
            return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(gfx_bind_input_t), true))
            return -EFAULT;

        gfx_bind_input_t kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;

        // v1 has no flags, and every reserved / result field must be 0
        // on entry: the kernel writes the result fields itself.
        if (kreq.flags != 0 || kreq.reserved != 0 || kreq.reserved2 != 0 ||
            kreq.generation != 0 || kreq.initial_modifiers != 0)
            return -EINVAL;

        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;

        uint64_t mode_seq;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            mode_seq = v->mode_seq;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }

        // The input descriptors are taken as a TEMPORARY reference: the
        // lease holds no file reference, so the final close of a bound
        // raw file still fires — and still revokes the lease.
        if (kreq.keyboard_fd < 0 || kreq.keyboard_fd >= NOFILE)
            return -EBADF;
        file_t *kbd_file = files_get_file(current->files, kreq.keyboard_fd);
        if (!kbd_file) return -EBADF;

        file_t *mouse_file = NULL;
        if (kreq.mouse_fd >= 0) {
            if (kreq.mouse_fd >= NOFILE) {
                file_put(kbd_file);
                return -EBADF;
            }
            mouse_file = files_get_file(current->files, kreq.mouse_fd);
            if (!mouse_file) {
                file_put(kbd_file);
                return -EBADF;
            }
        } else if (kreq.mouse_fd < -1) {
            /* Only -1 means "keyboard only"; every other negative value
             * is a bad descriptor, exactly like a bad keyboard_fd. */
            file_put(kbd_file);
            return -EBADF;
        }

        int crc = gfx_input_file_check(kbd_file, &keyboard_ops);
        if (crc == 0 && mouse_file)
            crc = gfx_input_file_check(mouse_file, &mouse_ops);
        if (crc < 0) {
            file_put(kbd_file);
            if (mouse_file) file_put(mouse_file);
            return crc;
        }

        // The bind does NOT acquire the display: the caller must own
        // the view already.  The owner / mode check and the lease
        // commit happen inside the display control lock.
        uint64_t generation = 0;
        uint32_t modifiers = 0;
        int brc = fb_input_bind(v, mode_seq, kbd_file, mouse_file,
                                &generation, &modifiers);

        file_put(kbd_file);
        if (mouse_file) file_put(mouse_file);

        if (brc < 0) return brc;

        // The result is copied out with EVERY lock dropped — a user
        // address is never touched while a lock is held.
        gfx_bind_input_t kout = kreq;
        kout.generation = generation;
        kout.initial_modifiers = modifiers;
        kout.reserved2 = 0;
        if (copy_to_user_ft(arg, &kout, sizeof(kout)) < 0) {
            // The caller never learned the generation: roll this
            // binding back.  The CAPTURED generation is used, so an old
            // rollback can never revoke a newer lease of the same view.
            fb_input_unbind(v, generation, 0);
            return -EFAULT;
        }
        return 0;
    }
    case GFX_UNBIND_INPUT: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        // Only the CALLER'S OWN view is affected; unbinding when
        // nothing is bound succeeds, and a revoked record may still be
        // cleaned up.
        fb_input_unbind(v, 0, 0);
        return 0;
    }
    case GFX_WM_BIND: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        if (v->wm_ctl_state == GFX_WM_CTL_BOUND) return -EBUSY;
        if (v->wm_ctl_state == GFX_WM_CTL_REVOKED) return -ESTALE;
        if (!fb_wm_bind) return -ENODEV;
        int rc = fb_wm_bind(v);
        if (rc == 0)
            v->wm_ctl_state = GFX_WM_CTL_BOUND;
        return rc;
    }
    case GFX_WM_TAKE: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        if (!wm_ctl_take) return -ENODEV;
        return wm_ctl_take(v, arg);
    }
    case GFX_WM_REPLY: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        if (!wm_ctl_reply) return -ENODEV;
        return wm_ctl_reply(v, arg);
    }
    case GFX_WM_UNBIND: {
        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        if (!fb_wm_unbind) return 0;
        int rc = fb_wm_unbind(v);
        if (rc == 0 && v->wm_ctl_state == GFX_WM_CTL_BOUND)
            v->wm_ctl_state = GFX_WM_CTL_REVOKED;
        return rc;
    }
    case GFX_GET_DISPLAY_CAPS: {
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
    case GFX_CURSOR_SET_IMAGE: {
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

        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        uint64_t mode_seq;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            mode_seq = v->mode_seq;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }

        int orc = fb_owner_check(v, mode_seq);
        if (orc < 0) return orc;

        if (kreq.width == 0u) {
            if (kreq.hot_x != 0u || kreq.hot_y != 0u)
                return -EINVAL;
            int rc = fb_backend_cursor_set_image(0u, 0u, 0u, 0u, NULL);
            if (rc == 0) v->hw_cursor_used = false;
            return rc;
        }
        if (kreq.width > FB_CURSOR_MAX_SIZE || kreq.height > FB_CURSOR_MAX_SIZE ||
            kreq.hot_x >= kreq.width || kreq.hot_y >= kreq.height)
            return -EINVAL;
        if (kreq.pixels == 0ULL)
            return -EFAULT;

        size_t px_bytes = (size_t)kreq.width * (size_t)kreq.height * 4u;
        // The icon buffer is app .rodata in the ld.so mmap window: on x86_64
        // it is demand-paged and typically not yet faulted in when the WM
        // enables the cursor plane (before its first render).  Kernel-mode
        // #PF longjmps instead of demand-paging, so the strict range precheck
        // would return -EFAULT for a perfectly valid buffer.  Prefault
        // explicitly (sleepable syscall context) before checking/copying.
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
        int rc = fb_backend_cursor_set_image(kreq.width, kreq.height,
                                             kreq.hot_x, kreq.hot_y, kpixels);
        kfree(kpixels);
        if (rc == 0) v->hw_cursor_used = true;
        return rc;
    }
    case GFX_CURSOR_MOVE: {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg, sizeof(struct fb_cursor_move_req), false))
            return -EFAULT;
        struct fb_cursor_move_req kreq;
        if (copy_from_user_ft(&kreq, arg, sizeof(kreq)) < 0)
            return -EFAULT;
        if (kreq.visible > 1u || kreq.reserved != 0u)
            return -EINVAL;

        gfx_view_t *v = (gfx_view_t *)f->dev_private;
        if (!v) return -EINVAL;
        uint64_t mode_seq;
        {
            uint64_t flags = spin_lock_irqsave(&g_gfx_table.lock);
            if (!v->configured) {
                spin_unlock_irqrestore(&g_gfx_table.lock, flags);
                return -EINVAL;
            }
            mode_seq = v->mode_seq;
            spin_unlock_irqrestore(&g_gfx_table.lock, flags);
        }

        int orc = fb_owner_check(v, mode_seq);
        if (orc < 0) return orc;

        return fb_backend_cursor_move(kreq.x, kreq.y, kreq.visible != 0u);
    }
    case GFX_POLL_DISPLAY_EVT: {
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

static uint32_t gfx_poll_file(file_t *f, uint32_t requested, poll_table_t *pt)
{
    if (!f || !f->dev_private)
        return POLLNVAL;
    gfx_view_t *v = (gfx_view_t *)f->dev_private;
    if (v->wm_ctl_state == GFX_WM_CTL_NEVER)
        return POLLIN | POLLRDNORM | POLLOUT | POLLWRNORM;
    if (v->wm_ctl_state == GFX_WM_CTL_REVOKED)
        return POLLHUP;
    if (!wm_ctl_poll)
        return POLLHUP;
    uint32_t mask = wm_ctl_poll(v, requested, pt);
    if (mask & POLLHUP)
        v->wm_ctl_state = GFX_WM_CTL_REVOKED;
    return mask;
}

// ── Public devfs ops table (kernel/include/driver/gfx.h) ────
// No mmap / no read / no write — gfx0 is ioctl-only.
const struct devfs_ops gfx_ops = {
    .open         = gfx_open,
    .ioctl_file   = gfx_ioctl_file,
    .poll_file    = gfx_poll_file,
    .release_file = gfx_release_file,
};
