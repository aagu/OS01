// kernel/core/printk.c — kernel-side console shared by x86_64 and aarch64
// (spec 2026-10-06).
//
// Both arches link this TU: x86_64 via the `core/*.c` wildcard in
// kernel/Makefile, aarch64 via the explicit addition to its KERNEL_C_SOURCES
// list. The colour drawing logic (putchark / putchar_at / color_printk)
// and the canonical PSF font reference live HERE — single source of
// truth, no per-arch duplication. Per-arch MMIO mapping is in
// kernel/arch/<arch>/runtime/printk_fb.c.
//
// vsprintf comes from -D__is_libk via stdio/vsprintf.c (in libk.a on
// both arches). serial_printk uses <driver/serial.h>'s write_serial_
// unlocked + serial_lock; both arches supply those (x86_64 via
// kernel/arch/x86_64/driver/serial.c, aarch64 via kernel/arch/aarch64/platform/serial.c).
//
// Geometry (2026-11-15): every framebuffer writer resolves ONE view
// (width, height, real byte pitch, writable range) and derives all its
// offsets from it.  A real panel is 1024x768 with a 4096-byte pitch,
// so the byte stride is LARGER than width*4 — the historic
// `xres * pixel_index` addressing was silently wrong on such a
// machine.  The x86 console also writes through the wide 32-bit store
// (kernel/include/arch/x86_64/fb_copy.h).

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include <arch/spinlock.h>
#include <arch/fb_copy.h>     // fb_copy_rows / fb_scroll_rows: the geometry
#include <driver/serial.h>
#include <driver/fb_state.h>
#include <driver/font.h>
#include <core/bootinfo.h>
#include <core/printk.h>
#include <log/klog_ring.h>
#include <arch/features.h>

/* The boot-log shadow needs the PMM, so it exists only in the x86
 * FB_SHADOW build.  Everything else degrades to the direct scroll. */
#if !defined(OS01_HOST_TEST) && defined(FB_SHADOW) && FB_SHADOW
#  include <memory/pmm.h>
#  include <memory/memory.h>
#  define PRINTK_FB_SHADOW 1
#else
#  define PRINTK_FB_SHADOW 0
#endif

/* The framebuffer writer-lease / snapshot subsystem (driver/fb_state.c,
 * fb_writer_begin/fb_writer_end) is active when OS01_HAS_FB_WRITER_LEASE is 1.
 * When absent, color_printk draws straight to the live Pos mapping with a
 * NULL snapshot. */
#define PRINTK_FB_WRITER_LEASE OS01_HAS_FB_WRITER_LEASE

/* ── Framebuffer view resolution ─────────────────────────────── */

bool printk_fb_view_resolve(const struct fb_snapshot *snap, printk_fb_view_t *out)
{
    if (!out) return false;

    uint8_t *fb;
    uint32_t width, height, stride;
    uint64_t fb_bytes;

    if (snap && snap->addr) {
        fb       = (uint8_t *)snap->addr;
        width    = snap->state.info.width;
        height   = snap->state.info.height;
        stride   = snap->state.info.stride;
        fb_bytes = snap->mapped_size;
    } else {
        /* The legacy path (aarch64, and the pre-lease x86 draws): the
         * Pos mirrors are the only description of the framebuffer, and
         * its size is not published there — the range stays
         * unbounded. */
        if (Pos.XResolution <= 0 || Pos.YResolution <= 0) return false;
        fb       = (uint8_t *)Pos.FB_addr;
        width    = (uint32_t)Pos.XResolution;
        height   = (uint32_t)Pos.YResolution;
        stride   = width * 4u;
        fb_bytes = 0;
    }

    if (!fb || width == 0 || height == 0) return false;
    if (stride < width * 4u) stride = width * 4u;

    /* A framebuffer whose last row does not fit in the mapping is
     * DEGRADED, not refused: the console keeps working on the rows it
     * can reach instead of going dark. */
    if (fb_bytes != 0) {
        uint64_t max_rows = fb_bytes / (uint64_t)stride;
        if (max_rows < height) height = (uint32_t)max_rows;
    }
    if (height == 0) return false;

    out->fb       = fb;
    out->width    = width;
    out->height   = height;
    out->stride   = stride;
    out->fb_bytes = fb_bytes;
    return true;
}

/* ── Cross-arch RAM shadow framebuffer (FB_SHADOW=1) ──────────
 *
 * The shadow holds the VISIBLE pixels of the framebuffer in a PACKED
 * row layout (row stride = width*4).  The framebuffer itself is
 * always addressed by its real pitch, so the shadow and the panel can
 * never disagree about the geometry.
 *
 * Deadlock-free locking invariant:
 *   - printk_fb_shadow_get() is pure read-only under Pos.lock and NEVER
 *     calls alloc_pages() or free_pages().
 *   - printk_fb_shadow_prepare() allocates unlocked, then acquires
 *     fb_writer_begin() + Pos.lock to re-verify geometry, seed via
 *     64-bit fb_copy_rgb32(), and swap g_fb_shadow atomically; any old
 *     pages are freed strictly outside all locks.
 *   - printk_fb_shadow_release() detaches under Pos.lock and calls
 *     free_pages() strictly outside Pos.lock.
 */
#if PRINTK_FB_SHADOW

static struct {
    struct Page *pages;
    uint64_t     n_pages;
    uint8_t     *virt;
    const void  *hw_fb;        /* mapping identity */
    uint32_t     width;
    uint32_t     height;
    uint32_t     stride;       /* the framebuffer byte pitch */
    uint64_t     fb_bytes;     /* the writable range */
} g_fb_shadow;

static bool printk_fb_shadow_matches_locked(const printk_fb_view_t *view)
{
    return g_fb_shadow.virt != NULL &&
           g_fb_shadow.hw_fb == (const void *)view->fb &&
           g_fb_shadow.width == view->width &&
           g_fb_shadow.height == view->height &&
           g_fb_shadow.stride == view->stride &&
           g_fb_shadow.fb_bytes == view->fb_bytes;
}

void printk_fb_shadow_release(void)
{
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    struct Page *old_pages = g_fb_shadow.pages;
    uint64_t old_n_pages = g_fb_shadow.n_pages;
    g_fb_shadow.pages    = NULL;
    g_fb_shadow.n_pages  = 0;
    g_fb_shadow.virt     = NULL;
    g_fb_shadow.hw_fb    = NULL;
    g_fb_shadow.width    = 0;
    g_fb_shadow.height   = 0;
    g_fb_shadow.stride   = 0;
    g_fb_shadow.fb_bytes = 0;
    spin_unlock_irqrestore(&Pos.lock, flags);

    if (old_pages && old_n_pages > 0)
        free_pages(old_pages, (int32_t)old_n_pages);
}

uint8_t *printk_fb_shadow_get(const printk_fb_view_t *view)
{
    if (!view || !printk_fb_view_ok(view)) return NULL;
    if (printk_fb_shadow_matches_locked(view))
        return g_fb_shadow.virt;
    return NULL;
}

void printk_fb_shadow_prepare(void)
{
    /* Step 1: Geometry probe (short lease, no Pos.lock held across PMM). */
    printk_fb_view_t probe_view;
    bool probe_ok = false;
#if PRINTK_FB_WRITER_LEASE
    fb_lease_t lease;
    if (fb_writer_begin(&lease, 0) < 0)
        return;
    probe_ok = printk_fb_view_resolve(&lease.snapshot, &probe_view);
    fb_writer_end(&lease);
#else
    uint64_t pflags = spin_lock_irqsave(&Pos.lock);
    probe_ok = printk_fb_view_resolve(NULL, &probe_view);
    spin_unlock_irqrestore(&Pos.lock, pflags);
#endif
    if (!probe_ok || !printk_fb_view_ok(&probe_view))
        return;

    /* Fast exit if shadow already matches this geometry. */
    uint64_t cflags = spin_lock_irqsave(&Pos.lock);
    bool already_ready = printk_fb_shadow_matches_locked(&probe_view);
    spin_unlock_irqrestore(&Pos.lock, cflags);
    if (already_ready)
        return;

    /* Step 2: Unlocked PMM headroom check & allocation (no locks/lease). */
    struct pmm_stats st = {0};
    pmm_get_stats(&st);
    if (st.managed_bytes == 0 || st.free_bytes == 0)
        return;

    size_t row_bytes = (size_t)probe_view.width * 4u;
    size_t need_bytes = row_bytes * (size_t)probe_view.height;
    uint64_t n_pages = (need_bytes + PAGE_2M_SIZE - 1) / PAGE_2M_SIZE;
    if (n_pages == 0 || st.free_bytes <= (n_pages + 8) * PAGE_2M_SIZE)
        return;

    struct Page *new_pages = alloc_pages(ZONE_NORMAL, n_pages, 0);
    if (!new_pages)
        return;
    uint8_t *new_virt = (uint8_t *)Phy_To_Virt(new_pages->phy_address);

    /* Step 3: Atomic lease + Pos.lock re-verify, 64-bit seed, and swap. */
#if PRINTK_FB_WRITER_LEASE
    if (fb_writer_begin(&lease, 0) < 0) {
        free_pages(new_pages, (int32_t)n_pages);
        return;
    }
#endif

    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    printk_fb_view_t live_view;
    bool live_ok = printk_fb_view_resolve(
#if PRINTK_FB_WRITER_LEASE
        &lease.snapshot,
#else
        NULL,
#endif
        &live_view);

    bool match = live_ok &&
                 live_view.fb == probe_view.fb &&
                 live_view.width == probe_view.width &&
                 live_view.height == probe_view.height &&
                 live_view.stride == probe_view.stride &&
                 live_view.fb_bytes == probe_view.fb_bytes;

    if (!match || printk_fb_shadow_matches_locked(&live_view)) {
        spin_unlock_irqrestore(&Pos.lock, flags);
#if PRINTK_FB_WRITER_LEASE
        fb_writer_end(&lease);
#endif
        free_pages(new_pages, (int32_t)n_pages);
        return;
    }

    bool seed_ok = true;
    for (uint32_t y = 0; y < live_view.height; y++) {
        uint64_t off;
        if (!printk_fb_row_offset(&live_view, y, &off)) {
            seed_ok = false;
            break;
        }
        fb_copy_rgb32(new_virt + (size_t)y * row_bytes,
                      live_view.fb + off, row_bytes);
    }

    if (!seed_ok) {
        spin_unlock_irqrestore(&Pos.lock, flags);
#if PRINTK_FB_WRITER_LEASE
        fb_writer_end(&lease);
#endif
        free_pages(new_pages, (int32_t)n_pages);
        return;
    }

    struct Page *old_pages = g_fb_shadow.pages;
    uint64_t old_n_pages = g_fb_shadow.n_pages;

    g_fb_shadow.pages    = new_pages;
    g_fb_shadow.n_pages  = n_pages;
    g_fb_shadow.virt     = new_virt;
    g_fb_shadow.hw_fb    = (const void *)live_view.fb;
    g_fb_shadow.width    = live_view.width;
    g_fb_shadow.height   = live_view.height;
    g_fb_shadow.stride   = live_view.stride;
    g_fb_shadow.fb_bytes = live_view.fb_bytes;

    spin_unlock_irqrestore(&Pos.lock, flags);
#if PRINTK_FB_WRITER_LEASE
    fb_writer_end(&lease);
#endif

    if (old_pages && old_n_pages > 0)
        free_pages(old_pages, (int32_t)old_n_pages);
}

#else  /* !PRINTK_FB_SHADOW */

void printk_fb_shadow_prepare(void) {}
void printk_fb_shadow_release(void) {}

uint8_t *printk_fb_shadow_get(const printk_fb_view_t *view)
{
    (void)view;
    return NULL;
}

#endif /* PRINTK_FB_SHADOW */

/* ── The scroll ──────────────────────────────────────────────── */

void printk_fb_scroll_view(const printk_fb_view_t *view, uint32_t shift_rows)
{
    if (!view || !printk_fb_view_ok(view)) return;
    if (shift_rows == 0 || shift_rows >= view->height) return;

    uint32_t row_bytes = view->width * 4u;

    /* The shadow path: scroll inside the packed RAM shadow and write
     * the visible rows back to the framebuffer with the wide write.
     * The framebuffer is addressed by its REAL pitch and the padding
     * is never touched.
     *
     * The RAM side also uses wide copies of disjoint rows. */
    uint8_t *shadow = printk_fb_shadow_get(view);
    if (shadow) {
        fb_scroll_packed(shadow, row_bytes, view->height, shift_rows);
        (void)fb_copy_rows(view, shadow, row_bytes, view->height);
        return;
    }

    /* No shadow (the PMM is not ready, the allocation failed, or the
     * build has no shadow at all): scroll the visible pixels in place,
     * row by row, using the real pitch. */
    (void)fb_scroll_rows(view, shift_rows);
}

void printk_fb_clear_view(const printk_fb_view_t *view)
{
    if (!view || !printk_fb_view_ok(view)) return;

    uint32_t row_bytes = view->width * 4u;
    uint8_t *shadow = printk_fb_shadow_get(view);
    if (shadow) {
        fb_zero_rgb32(shadow, (size_t)row_bytes * (size_t)view->height);
        (void)fb_copy_rows(view, shadow, row_bytes, view->height);
        return;
    }

    (void)fb_clear_rows(view);
}

void printk_fb_scroll_shadow_only(const printk_fb_view_t *view, uint8_t *shadow,
                                  uint32_t shift_rows)
{
    if (!view || !shadow || !printk_fb_view_ok(view)) return;
    if (shift_rows == 0 || shift_rows >= view->height) return;
    fb_scroll_packed(shadow, view->width * 4u, view->height, shift_rows);
}

void printk_fb_clear_shadow_only(const printk_fb_view_t *view, uint8_t *shadow)
{
    if (!view || !shadow || !printk_fb_view_ok(view)) return;
    fb_zero_rgb32(shadow, (size_t)view->width * 4u * (size_t)view->height);
}

void printk_fb_flush_shadow(const printk_fb_view_t *view, const uint8_t *shadow)
{
    if (!view || !shadow || !printk_fb_view_ok(view)) return;
    (void)fb_copy_rows(view, shadow, view->width * 4u, view->height);
}

void fb_console_plan_scroll(int orig_col, int orig_row,
                            int max_cols, int max_rows,
                            enum fb_console_ctrl_mode mode,
                            const char *buf, size_t len,
                            struct fb_scroll_plan *out)
{
    if (!out) return;
    out->scroll_lines = 0;
    out->clear_all = false;
    out->fallback = false;

    if (!buf || len == 0 || max_cols <= 0 || max_rows <= 0)
        return;

    if (orig_col < 0 || orig_row < 0) {
        if (mode == FB_CONSOLE_CTRL_PRINTK)
            out->fallback = true;
        return;
    }

    int col = orig_col;
    int row = orig_row;
    int scroll_lines = 0;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (mode == FB_CONSOLE_CTRL_TTY) {
            switch (c) {
            case '\n':
                col = 0;
                row++;
                break;
            case '\r':
                col = 0;
                break;
            case '\b':
            case 0x7F:
                if (col > 0) col--;
                break;
            case '\t':
                col = (col + 8) & ~7;
                break;
            default:
                if (c >= ' ')
                    col++;
                break;
            }
            if (col >= max_cols) {
                col = 0;
                row++;
            }
            if (row >= max_rows) {
                scroll_lines++;
                row = max_rows - 1;
            }
        } else {
            if (c == '\n') {
                col = 0;
                row++;
            } else if (c == '\r') {
                col = 0;
            } else if (c == '\b') {
                if (col == 0) {
                    out->fallback = true;
                    return;
                }
                col--;
            } else if (c == '\t') {
                int spaces = ((col + 8) & ~7) - col;
                for (int k = 0; k < spaces; k++) {
                    col++;
                    if (col >= max_cols) {
                        col = 0;
                        row++;
                    }
                    if (row >= max_rows) {
                        scroll_lines++;
                        row = max_rows - 1;
                    }
                }
                continue;
            } else {
                col++;
            }
            if (col >= max_cols) {
                col = 0;
                row++;
            }
            if (row >= max_rows) {
                scroll_lines++;
                row = max_rows - 1;
            }
        }
    }

    out->scroll_lines = scroll_lines;
    out->clear_all = (scroll_lines >= max_rows);
}

/* Font symbols — produced by the kernel/Makefile `ld -r -b binary`
 * recipe on driver/font.psf for both arches. */
extern volatile unsigned char _binary_kernel_font_psf_start;
extern volatile unsigned char _binary_kernel_font_psf_end;

psf2_t *font = (psf2_t *)&_binary_kernel_font_psf_start;

/* Canonical Pos — single global across the whole kernel. aarch64
 * boot_fb_init() / x86_64_boot_early() each populate the geometry and
 * call spin_init(&Pos.lock).
 *
 * The lock is statically initialised to UNLOCKED (spinlock_T contract:
 * 1 = unlocked; BSS zero would read as LOCKED). The per-arch boot paths
 * re-run spin_init() later, but log.c's FB target (LOG_TARGET_FB=1) can
 * reach printk_fb_write() from the very first log_*() call — on aarch64
 * that happens BEFORE boot_fb_init() — so the lock must be usable from
 * the start.  The literal .lock/.lock shape works for both the real
 * arch headers and the host-test mock spinlock_T. */
position Pos = {
    .lock = { .lock = 1UL },
};

/* Boot-time Pos initialisation shared by both architectures (declared in
 * core/printk.h).  The mapping pointer is cleared first so no stale
 * framebuffer address survives a mode switch or a headless call; the
 * architecture maps and publishes FB_addr afterwards. */
void printk_boot_fb_init(const struct GRAPHICS_INFO *gfx)
{
    Pos.FB_addr = NULL;
    spin_init(&Pos.lock);
    if (gfx) {
        Pos.Phy_addr     = (uint32_t *)(uintptr_t)gfx->FrameBufferBase;
        Pos.FB_length    = gfx->FrameBufferSize;
        Pos.XResolution  = (int32_t)gfx->HorizontalResolution;
        Pos.YResolution  = (int32_t)gfx->VerticalResolution;
    } else {
        Pos.Phy_addr     = NULL;
        Pos.FB_length    = 0;
        Pos.XResolution  = 0;
        Pos.YResolution  = 0;
    }
    Pos.XPosition = 0;
    Pos.YPosition = 0;
}

/* Separate per-function buffers — color_printk and serial_printk must
 * not share a buffer because int $0x80 / IRQ handlers can fire between
 * vsprintf and the putchark / write_serial_unlocked loops in either
 * function. */
static char buf_color[4096];
static char buf_serial[4096];

/* Snapshot-aware glyph writer.  Draws one glyph at the current cursor
 * cell (Pos.XPosition/YPosition).  When `snap` is provided, its mapped
 * address and geometry are used instead of the Pos mirrors so a writer
 * holding a lease renders into a consistent framebuffer; NULL falls back
 * to Pos.FB_addr / Pos.XResolution.  NULL-safe: a missing framebuffer
 * makes the draw a no-op. */
void putchark_snap(const struct fb_snapshot *snap, unsigned int FRcolor, unsigned int BKcolor, unsigned char c)
{
    printk_fb_view_t view;
    if (!printk_fb_view_resolve(snap, &view)) return;
    if (Pos.XPosition < 0 || Pos.YPosition < 0) return;

    uint32_t i = 0, j = 0;
    uint32_t *addr = NULL;
    int testval = 0;
    unsigned char *glyph = (unsigned char*)&_binary_kernel_font_psf_start + font->headersize +
            (c > 0 && c < font->numglyph ? c : 0) * font->bytesperglyph;

    uint32_t row_bytes = view.width * 4u;
    uint32_t pixel_row = (uint32_t)Pos.YPosition * font->height;
    uint32_t pixel_col = (uint32_t)Pos.XPosition * font->width;

    uint32_t *shadow = (uint32_t *)printk_fb_shadow_get(&view);
    for (i = 0; i < font->height; i++)
    {
        uint64_t off;
        if (!printk_fb_row_offset(&view, pixel_row + i, &off)) return;
        addr = (uint32_t *)(view.fb + off) + pixel_col;
        uint32_t *saddr = shadow ? (shadow + (size_t)(pixel_row + i) * row_bytes / 4 + pixel_col) : NULL;
        testval = 0x100;
        for (j = 0; j < font->width; j++)
        {
            testval = testval >> 1;
            uint32_t px = (*glyph & testval) ? FRcolor : BKcolor;
            *addr++ = px;
            if (saddr) *saddr++ = px;
        }
        glyph++;
    }
}

void putchark(unsigned int FRcolor, unsigned int BKcolor, unsigned char c)
{
    putchark_snap(NULL, FRcolor, BKcolor, c);
}

/* Snapshot-aware glyph writer at an explicit character-cell position.
 * Does NOT touch Pos.XPosition/YPosition or Pos.lock.  NULL-safe: a
 * missing framebuffer makes the draw a no-op. */
void putchar_at_snap(const struct fb_snapshot *snap, int col, int row,
                     unsigned int FRcolor, unsigned int BKcolor, unsigned char c)
{
    printk_fb_view_t view;
    if (!printk_fb_view_resolve(snap, &view)) return;

    int i = 0, j = 0;
    uint32_t *addr = NULL;
    int testval = 0;
    unsigned char *glyph = (unsigned char*)&_binary_kernel_font_psf_start
        + font->headersize
        + (c > 0 && c < font->numglyph ? c : 0) * font->bytesperglyph;

    uint32_t row_bytes = view.width * 4u;
    int pixel_row_start = row * (int)font->height;
    int pixel_col_start = col * (int)font->width;
    int max_rows = (int)(view.height / font->height);
    int max_cols = (int)(view.width / font->width);

    // Clamp to framebuffer bounds
    if (row < 0 || row >= max_rows) return;
    if (col < 0 || col >= max_cols) return;

    uint32_t *shadow = (uint32_t *)printk_fb_shadow_get(&view);
    for (i = 0; i < (int)font->height; i++) {
        uint64_t off;
        if (!printk_fb_row_offset(&view, (uint32_t)(pixel_row_start + i), &off)) return;
        addr = (uint32_t *)(view.fb + off) + pixel_col_start;
        uint32_t *saddr = shadow ? (shadow + (size_t)(pixel_row_start + i) * row_bytes / 4 + pixel_col_start) : NULL;
        testval = 0x100;
        for (j = 0; j < (int)font->width; j++) {
            testval = testval >> 1;
            uint32_t px = (*glyph & testval) ? FRcolor : BKcolor;
            *addr++ = px;
            if (saddr) *saddr++ = px;
        }
        glyph++;
    }
}

void putchar_at(int col, int row, unsigned int FRcolor, unsigned int BKcolor,
                unsigned char c)
{
    putchar_at_snap(NULL, col, row, FRcolor, BKcolor, c);
}

void putchar_at_shadow_only(const printk_fb_view_t *view, uint8_t *shadow,
                            int col, int row, unsigned int FRcolor,
                            unsigned int BKcolor, unsigned char c)
{
    if (!view || !shadow || !printk_fb_view_ok(view) || !font ||
        font->width == 0 || font->height == 0)
        return;

    int max_rows = (int)(view->height / font->height);
    int max_cols = (int)(view->width / font->width);
    if (row < 0 || row >= max_rows || col < 0 || col >= max_cols)
        return;

    unsigned char *glyph = (unsigned char *)&_binary_kernel_font_psf_start
        + font->headersize
        + (c > 0 && c < font->numglyph ? c : 0) * font->bytesperglyph;

    uint32_t *s32 = (uint32_t *)shadow;
    int pixel_row_start = row * (int)font->height;
    int pixel_col_start = col * (int)font->width;

    for (int i = 0; i < (int)font->height; i++) {
        uint32_t *saddr = s32 + (size_t)(pixel_row_start + i) * (size_t)view->width
                              + pixel_col_start;
        int testval = 0x100;
        for (int j = 0; j < (int)font->width; j++) {
            testval >>= 1;
            *saddr++ = (*glyph & testval) ? FRcolor : BKcolor;
        }
        glyph++;
    }
}

/* Render `len` bytes from `str` to the framebuffer under `Pos.lock`.
 * Caller MUST hold `Pos.lock`.  Returns 0 on success, or a negative
 * errno if no framebuffer writer lease is available (e.g. not yet
 * mapped, transitioning, or surrendered to userspace). */
static int color_write_fb_locked(unsigned int FRcolor, unsigned int BKcolor,
				 const char *str, int len)
{
	int count = 0;
	int line = 0;
	const struct fb_snapshot *snap = NULL;
#if PRINTK_FB_WRITER_LEASE
	fb_lease_t lease;
	int lrc = fb_writer_begin(&lease, 0);
	if (lrc < 0) {
		return lrc;
	}
	snap = &lease.snapshot;
#endif

	/* ONE geometry for the whole line: the glyphs, the cursor advance
	 * and the scroll all address the framebuffer the same way. */
	printk_fb_view_t view;
	bool have_view = printk_fb_view_resolve(snap, &view);
	uint32_t cur_xres = have_view ? view.width
	                              : (uint32_t)(Pos.XResolution > 0 ? Pos.XResolution : 0);
	uint32_t cur_yres = have_view ? view.height
	                              : (uint32_t)(Pos.YResolution > 0 ? Pos.YResolution : 0);

	int max_cols = (font && font->width > 0) ? (int)(cur_xres / font->width) : 0;
	int max_rows = (font && font->height > 0) ? (int)(cur_yres / font->height) : 0;

	if (have_view && max_cols > 0 && max_rows > 0 && len > 0) {
		struct fb_scroll_plan plan;
		fb_console_plan_scroll(Pos.XPosition, Pos.YPosition,
		                       max_cols, max_rows,
		                       FB_CONSOLE_CTRL_PRINTK,
		                       str, (size_t)len, &plan);
		if (!plan.fallback) {
			uint8_t *batch_shadow = NULL;
			if (plan.scroll_lines > 0) {
				batch_shadow = printk_fb_shadow_get(&view);
				if (batch_shadow) {
					if (plan.clear_all)
						printk_fb_clear_shadow_only(&view, batch_shadow);
					else
						printk_fb_scroll_shadow_only(&view, batch_shadow,
						                             (uint32_t)plan.scroll_lines * font->height);
				} else {
					if (plan.clear_all)
						printk_fb_clear_view(&view);
					else
						printk_fb_scroll_view(&view, (uint32_t)plan.scroll_lines * font->height);
				}
			}
			int col = Pos.XPosition;
			int row = Pos.YPosition - plan.scroll_lines;
			for (int idx = 0; idx < len; idx++) {
				unsigned char c = (unsigned char)str[idx];
				if (c == '\n') {
					row++;
					col = 0;
				} else if (c == '\r') {
					col = 0;
				} else if (c == '\b') {
					col--;
					if (row >= 0 && row < max_rows && col >= 0 && col < max_cols) {
						if (batch_shadow)
							putchar_at_shadow_only(&view, batch_shadow, col, row, FRcolor, BKcolor, ' ');
						else
							putchar_at_snap(snap, col, row, FRcolor, BKcolor, ' ');
					}
				} else if (c == '\t') {
					int spaces = ((col + 8) & ~7) - col;
					for (int k = 0; k < spaces; k++) {
						if (row >= 0 && row < max_rows && col >= 0 && col < max_cols) {
							if (batch_shadow)
								putchar_at_shadow_only(&view, batch_shadow, col, row, FRcolor, BKcolor, ' ');
							else
								putchar_at_snap(snap, col, row, FRcolor, BKcolor, ' ');
						}
						col++;
						if (col >= max_cols) {
							col = 0;
							row++;
						}
					}
					continue;
				} else {
					if (row >= 0 && row < max_rows && col >= 0 && col < max_cols) {
						if (batch_shadow)
							putchar_at_shadow_only(&view, batch_shadow, col, row, FRcolor, BKcolor, c);
						else
							putchar_at_snap(snap, col, row, FRcolor, BKcolor, c);
					}
					col++;
				}
				if (col >= max_cols) {
					col = 0;
					row++;
				}
			}
			if (batch_shadow)
				printk_fb_flush_shadow(&view, batch_shadow);
			if (row < 0) row = 0;
			if (row >= max_rows) row = max_rows - 1;
			Pos.XPosition = col;
			Pos.YPosition = row;
#if PRINTK_FB_WRITER_LEASE
			fb_writer_end(&lease);
#endif
			return 0;
		}
	}

	for(count = 0; count < len || line; count++)
	{
		if(line > 0)
		{
			count--;
			goto Label_tab;
		}
		if((unsigned char)*(str + count) == '\n')
		{
			Pos.YPosition++;
			Pos.XPosition = 0;
		}
		else if((unsigned char)*(str + count) == '\r')
		{
			Pos.XPosition = 0;
		}
		else if((unsigned char)*(str + count) == '\b')
		{
			Pos.XPosition--;
			if(Pos.XPosition < 0)
			{
				Pos.XPosition = (Pos.XResolution / font->width - 1) * font->width;
				Pos.YPosition--;
				if(Pos.YPosition < 0)
					Pos.YPosition = (Pos.YResolution / font->height - 1) * font->height;
			}
			putchark_snap(snap, FRcolor , BKcolor , ' ');
		}
		else if((unsigned char)*(str + count) == '\t')
		{
			line = ((Pos.XPosition + 8) & ~(8 - 1)) - Pos.XPosition;

Label_tab:
			line--;
			putchark_snap(snap, FRcolor , BKcolor , ' ');
			Pos.XPosition++;
		}
		else
		{
			putchark_snap(snap, FRcolor , BKcolor , (unsigned char)*(str + count));
			Pos.XPosition++;
		}


		if(Pos.XPosition >= (int32_t)(cur_xres / font->width))
		{
			Pos.YPosition++;
			Pos.XPosition = 0;
		}
		if(Pos.YPosition >= (int32_t)(cur_yres / font->height))
		{
			// Scroll framebuffer up by one character row.
			int rows = (int)(cur_yres / font->height);
			if (have_view && rows > 0)
				printk_fb_scroll_view(&view, font->height);
			if (rows > 0)
				Pos.YPosition = rows - 1;
		}

	}
#if PRINTK_FB_WRITER_LEASE
	fb_writer_end(&lease);
#endif
	return 0;
}

int printk_fb_write(unsigned int FRcolor, unsigned int BKcolor,
		    const char *buf, int len)
{
	if (!buf || len <= 0)
		return 0;
	uint64_t flags = spin_lock_irqsave(&Pos.lock);
	int rc = color_write_fb_locked(FRcolor, BKcolor, buf, len);
	spin_unlock_irqrestore(&Pos.lock, flags);
	return rc;
}

int color_printk(unsigned int FRcolor,unsigned int BKcolor,const char * fmt,...)
{
	int i = 0;
	int count = 0;
	va_list args;
	uint64_t flags = spin_lock_irqsave(&Pos.lock);

	va_start(args, fmt);
	i = vsprintf(buf_color, fmt, args);
	va_end(args);

	if (i > 0)
		klog_ring_append(buf_color, (size_t)i);

	int rc = color_write_fb_locked(FRcolor, BKcolor, buf_color, i);
	spin_unlock_irqrestore(&Pos.lock, flags);

	if (rc < 0) {
		// No framebuffer writer lease (transitioning, not yet mapped,
		// or failed): continue on serial only, leaving the screen
		// cursor untouched.  Drop Pos.lock BEFORE taking serial_lock
		// to prevent AB-BA deadlock.
		uint64_t sf = spin_lock_irqsave(&serial_lock);
		for(count = 0; count < i; count++)
		{
			write_serial_unlocked((unsigned char)*(buf_color + count));
		}
		spin_unlock_irqrestore(&serial_lock, sf);
	}

	return i;
}

int serial_printk(const char *fmt, ...)
{
    int i = 0;
    int count = 0;
    uint64_t sf = spin_lock_irqsave(&serial_lock);

    va_list args;
    va_start(args, fmt);
    i = vsprintf(buf_serial, fmt, args);
    va_end(args);

    if (i > 0)
        klog_ring_append(buf_serial, (size_t)i);

    for (count = 0; count < i; count++) {
        write_serial_unlocked((unsigned char)buf_serial[count]);
    }

    spin_unlock_irqrestore(&serial_lock, sf);
    return i;
}
