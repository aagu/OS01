/* libgfx/gfx.h — public 2D graphics API for OS01.
 *
 * Spec (docs/superpowers/specs/2026-09-30-2d-graphics-api-design.md)
 * §3 + §4: a small client library over /dev/gfx0 that draws into
 * a private buffer and presents once per frame.  The handle is
 * opaque; this header does NOT expose the pixels field, the fd,
 * or any library-local clip state.
 *
 * Tasks:
 *   - Task 3: open / close / get_info / set_clip / present.
 *   - Task 4: pixel / hline / vline / line (Bresenham) / rect /
 *     fill_rect / sprite blit (opaque and color-key) / mask blit.
 *
 * Drawing API design (spec §4):
 *   - pixel, hline, vline, rect, fill_rect are `static inline`
 *     thin wrappers around `gfx__*_impl` archive functions in
 *     libgfx/line.c.  The inlines live here so callers see the
 *     surface directly, but they DO NOT touch the handle layout:
 *     the inlines are one-call deep into the archive, which can
 *     see `internal.h`.  This is how gfx.h stays a zero-pixel-
 *     pointer leak surface while keeping every primitive a real
 *     function call (no header inlining of internal layout).
 *   - line, sprite_blit, sprite_blit_mask are full archive
 *     functions declared here because their implementations are
 *     too large for `static inline` (Bresenham iteration,
 *     clipping, mask bit walking).
 *   - All primitives are view-local and intersect the
 *     library-local clip rectangle; out-of-view draws are silent
 *     no-ops.  No primitive allocates, opens a file, or issues
 *     any syscall — every draw writes only to the handle's
 *     pixels buffer in memory. */
#ifndef _LIBGFX_GFX_H
#define _LIBGFX_GFX_H

#include <stdint.h>
#include <stdbool.h>

/* The kernel UAPI ships through the sysroot (usr/include/uapi/gfx.h)
 * and defines gfx_view_desc_t / gfx_info_t / gfx_present_req_t plus
 * the ioctl numbers.  Including it here keeps the public ABI mirror
 * of the kernel — no copy/paste divergence possible. */
#include <uapi/gfx.h>

/* Opaque handle.  Internal layout lives in libgfx/internal.h, which
 * is NEVER installed to the sysroot.  Callers must not assume the
 * size or layout. */
typedef struct gfx_handle gfx_handle_t;

/* ── Lifecycle (Task 3) ────────────────────────────────────────
 * Open a view into /dev/gfx0 at full-screen rectangle (x,y,w,h),
 * where w and h are the configured view's LOCAL dimensions (the
 * kernel fills `info.width`/`info.height` from these).  Returns a
 * heap-allocated handle whose pixels buffer is allocated via
 * anonymous mmap and zeroed.
 *
 * Errors:
 *   - /dev/gfx0 missing or open() failure → NULL, errno=ENODEV
 *     (the library normalises the raw errno from open).
 *   - zero / out-of-range / overflowed view → NULL, errno=EINVAL
 *     (propagated from the kernel's GFX_CREATE_VIEW).
 *   - 16 view slots already in use → NULL, errno=EMFILE.
 *   - malloc/mmap failure → NULL, errno=ENOMEM.
 *
 * On any failure, every resource acquired so far (fd, handle,
 * pixels buffer) is released before returning. */
gfx_handle_t *gfx_open(uint32_t x, uint32_t y, uint32_t w, uint32_t h);

/* Release the handle, unmap the pixels buffer, and close the fd.
 * gfx_close(NULL) is a safe no-op. */
void gfx_close(gfx_handle_t *h);

/* Return the configured view's local dimensions.  gfx_get_info(NULL)
 * returns a zeroed gfx_info_t and sets errno=EINVAL; the call does
 * NOT issue any ioctl (the info was snapshotted at gfx_open). */
gfx_info_t gfx_get_info(const gfx_handle_t *h);

/* Set the library-local clip rectangle in LOCAL coordinates.  The
 * clip is purely a library convenience (spec §4); the kernel is
 * NEVER told, and gfx_present still uploads the full buffer.
 * gfx_set_clip(NULL,...) returns -1 with errno=EINVAL and issues
 * no ioctl. */
int gfx_set_clip(gfx_handle_t *h, int32_t x, int32_t y,
                 uint32_t w, uint32_t h_);

/* Issue exactly one GFX_PRESENT ioctl carrying the handle's pixels
 * buffer (a per-call pointer; the kernel never caches it) and the
 * configured stride.  Returns 0 on success; on kernel rejection
 * returns -1 and the ioctl wrapper sets errno (EFAULT for an
 * invalid buffer, ENOTTY for an unknown cmd, EINVAL for an
 * unconfigured view, etc.).  gfx_present(NULL,...) returns -1
 * with errno=EINVAL without issuing an ioctl. */
int gfx_present(gfx_handle_t *h);

/* Issue exactly one GFX_PRESENT_RECT ioctl carrying the handle's FULL
 * pixels buffer (a per-call pointer; the kernel never caches it) and
 * a view-local rectangle [x, x+w) × [y, y+h_).  Coordinates and size
 * are in VIEW-LOCAL pixels; the destination framebuffer coordinates
 * are view origin + (x, y).  pixels is the FULL view base (NOT a
 * packed rect); stride MUST equal info.stride (== view_w * 4).
 *
 * Behaviour contract (spec §4):
 *   - h == NULL → -1, errno=EINVAL, no ioctl issued.
 *   - w == 0 || h_ == 0 → -1, errno=EINVAL, no ioctl issued.
 *   - x + w > view_w || y + h_ > view_h (subtraction form, which also
 *     rejects UINT32_MAX overflow) → -1, errno=EINVAL, no ioctl.
 *   - Rectangle exactly equals the configured view (x==0 && y==0 &&
 *     w==view_w && h_==view_h) → call the OLD gfx_present (one
 *     GFX_PRESENT ioctl).  No fallback path: an ENOTTY from the old
 *     ioctl is NOT retried through GFX_PRESENT_RECT.
 *   - Any other valid (x, y, w, h_) tuple → exactly one GFX_PRESENT_RECT
 *     ioctl.  The request is RE-FORMED on every call from the
 *     handle's current state; no user pointer is cached.
 *   - gfx_set_clip has no effect on the request (the clip is
 *     library-local drawing state per spec §4).
 *   - Successful return (rc == 0) does NOT modify errno.
 *   - Failed return (rc == -1) propagates the ioctl errno verbatim
 *     (EFAULT/EACCES/EAGAIN/ESTALE/EIO/ENOTTY/...). */
int gfx_present_rect(gfx_handle_t *h,
                     uint32_t x, uint32_t y,
                     uint32_t w, uint32_t h_);

/* Submit a damage-region BATCH present (GFX_PRESENT_RECTS, spec
 * docs/superpowers/specs/2026-11-19-gfx-damage-batch-present-design.md
 * §4): exactly one ioctl carries up to GFX_PRESENT_RECTS_MAX
 * view-local rectangles from the handle's FULL pixels buffer.
 * Per-rect semantics are those of gfx_present_rect; the whole batch
 * is rejected by the kernel with zero framebuffer writes if ANY rect
 * is invalid.  Rects run in array order and may overlap.
 *
 * completed_out (may be NULL): on success receives count; on failure
 * receives the kernel-reported number of rects fully written before
 * the failure point, or 0 when the write-back did not land (k
 * unknown).  Short-circuit failures write 0.
 *
 * Behaviour contract:
 *   - h == NULL || rects == NULL (count > 0) → -1, errno=EINVAL, no ioctl.
 *   - count == 0 || count > GFX_PRESENT_RECTS_MAX → -1, errno=EINVAL,
 *     no ioctl (an empty batch is a caller bug at the library level).
 *   - ANY rect with w == 0 || h_ == 0 or subtraction-form overflow →
 *     -1, errno=EINVAL, no ioctl.
 *   - A rect covering the whole view is NOT routed to gfx_present —
 *     the batch ioctl carries it (this differs from gfx_present_rect's
 *     full-view dispatch, which is test-pinned for the single-rect
 *     path).
 *   - A valid list → exactly one GFX_PRESENT_RECTS ioctl, re-formed
 *     on every call; no user pointer is cached.
 *   - gfx_set_clip has no effect on the request.
 *   - Success does NOT modify errno; failure propagates the ioctl
 *     errno verbatim.  No ENOTTY fallback. */
int gfx_present_rects(gfx_handle_t *h,
                      const gfx_rect_t *rects, uint32_t count,
                      uint32_t *completed_out);

/* ── Ownership & Fallback (Display Ownership Plan) ─────────────
 * Exclusive display ownership, fallback role registration, and
 * display state query wrappers for /dev/gfx0.
 *
 * All wrappers return 0 on success, or -1 on error with errno set
 * from the underlying ioctl. On success, errno is NOT modified.
 * If any handle or output pointer argument is NULL, the functions
 * immediately return -1 with errno=EINVAL without issuing an ioctl.
 */

/* Request exclusive display ownership for this view.
 * Issues GFX_ACQUIRE ioctl with explicit third argument (uint64_t)0.
 * Returns 0 on success, -1 on failure (e.g. EBUSY if another GUI owns the screen). */
int gfx_acquire(gfx_handle_t *h);
int gfx_acquire_compositor(gfx_handle_t *h);

/* Relinquish exclusive display ownership, restoring fallback if registered
 * or returning to the kernel console.
 * Issues GFX_RELEASE ioctl with explicit third argument (uint64_t)0.
 * Returns 0 on success, -1 on failure. */
int gfx_release(gfx_handle_t *h);

/* Register this view as the fallback owner target.
 * Issues GFX_REGISTER_FALLBACK ioctl with explicit third argument (uint64_t)0.
 * Returns 0 on success, -1 on failure (e.g. EBUSY if a different fallback is active). */
int gfx_register_fallback(gfx_handle_t *h);

/* Query current display ownership generation and foreground/fallback role flags.
 * Issues GFX_GET_DISPLAY_STATE ioctl.
 * Returns 0 on success (populating *out), -1 on failure.
 * If h == NULL or out == NULL, immediately returns -1 with errno=EINVAL without issuing an ioctl. */
int gfx_get_display_state(gfx_handle_t *h, gfx_display_state_t *out);

/* Atomically transfer fallback role from old_h to new_h.
 * Issues GFX_REPLACE_FALLBACK ioctl on new_h->fd with req.old_fd = old_h->fd
 * and req.reserved = 0.
 * Returns 0 on success, -1 on failure. */
int gfx_replace_fallback(gfx_handle_t *old_h, gfx_handle_t *new_h);

/* ── Physical-input lease (GUI-2 plan Task 4) ───────────────────
 * The lease binds the physical keyboard (and mouse) to THIS view: the
 * input becomes exclusive — no other reader can steal the bytes and
 * the keyboard stops leaking into the console TTY — and the lease
 * lives and dies with the display ownership.
 *
 * `generation` is the lease generation (non-zero, monotonic) and
 * `initial_modifiers` the modifier snapshot the consumer starts from
 * (bit0 = Caps Lock, every other bit 0).
 *
 * ONLY CAPS MAY BE SEEDED from this snapshot.  The kernel reduces the
 * route's bind-time snapshot to the Caps latch alone, so the aggregate
 * Shift/Ctrl/Alt bits never cross the UAPI boundary:
 *   - EVERY key still held at bind time is isolated — the ordinary keys AND
 *     the modifiers — and it stays isolated until its break.  That break is
 *     swallowed, so the new consumer never sees the press and never receives
 *     the break as an orphaned UP.  The aggregate Shift/Ctrl/Alt bits would
 *     therefore describe presses the consumer never saw;
 *   - the Caps latch is the only bit that crosses the UAPI.  It is a STATE,
 *     not an edge, and the consumer has no other way to learn it. */
typedef struct {
    uint64_t generation;
    uint32_t initial_modifiers;
    uint32_t reserved;
} gfx_input_state_t;

/* Bind the physical input to this handle's view.
 * Issues the GFX_BIND_INPUT ioctl with the caller's descriptors.
 * `mouse_fd` may be -1 for a keyboard-only lease.
 * `out_state` is MANDATORY: it receives the lease generation and the
 * initial modifier snapshot (bit0 = Caps Lock).
 * Returns 0 on success, -1 on failure with errno set from the ioctl.
 * If h == NULL or out_state == NULL, immediately returns -1 with
 * errno=EINVAL without issuing an ioctl. */
int gfx_bind_input(gfx_handle_t *h, int keyboard_fd, int mouse_fd,
                   gfx_input_state_t *out_state);

/* Release THIS view's input lease.
 * Issues the GFX_UNBIND_INPUT ioctl; it only affects the caller's own
 * view and succeeds when nothing is bound.
 * Returns 0 on success, -1 on failure. */
int gfx_unbind_input(gfx_handle_t *h);

/* Borrow the underlying /dev/gfx0 file descriptor without transferring ownership.
 * Returns -1 with errno=EINVAL if h is NULL. */
int gfx_get_fd(const gfx_handle_t *h);

/* ── DISP-1A: Display capabilities, hardware cursor plane, display events ── */
int gfx_get_display_caps(gfx_handle_t *h, struct fb_caps *out);
int gfx_cursor_set_image(gfx_handle_t *h,
                         uint32_t width, uint32_t height,
                         uint32_t hot_x, uint32_t hot_y,
                         const uint32_t *argb_pixels);
int gfx_cursor_move(gfx_handle_t *h, int32_t x, int32_t y, bool visible);
int gfx_poll_display_event(gfx_handle_t *h, struct fb_display_event *out);


/* ── Archive-function declarations (Task 4) ────────────────────
 *
 * Each primitive routes through one `gfx__*_impl` function in
 * libgfx/line.c or libgfx/sprite.c.  The library uses the
 * `gfx__` prefix to mark "libgfx-internal implementation entry",
 * which prevents any naming clash with the public `gfx_pixel`
 * etc. wrappers below.  Callers should NEVER call these
 * directly — they take a `gfx_handle_t *` but assume the handle
 * is fully populated (caller-facing entry points have the NULL
 * guard + clip intersection baked in).
 *
 * The simple primitives (pixel / hline / vline / rect /
 * fill_rect) are exposed as `static inline` wrappers that
 * forward to the archive: callers see the short names, but the
 * archive is the only place that touches internal.h.  This is
 * how `gfx.h` stays a zero-pixel-pointer leak surface. */
void gfx__pixel_impl(gfx_handle_t *h,
                     int32_t x, int32_t y, uint32_t color);
void gfx__hline_impl(gfx_handle_t *h,
                     int32_t x, int32_t y, uint32_t w, uint32_t color);
void gfx__vline_impl(gfx_handle_t *h,
                     int32_t x, int32_t y, uint32_t h_, uint32_t color);
void gfx__rect_impl(gfx_handle_t *h,
                    int32_t x, int32_t y,
                    uint32_t w, uint32_t h_, uint32_t color);
void gfx__fill_rect_impl(gfx_handle_t *h,
                         int32_t x, int32_t y,
                         uint32_t w, uint32_t h_, uint32_t color);

/* gfx_line: integer Bresenham, both endpoints, all 8 octants.
 * Extreme endpoints (INT32_MIN / INT32_MAX) must not overflow or
 * loop forever; the implementation clips the line to the view /
 * library-local clip first, then iterates only the visible
 * segment. */
void gfx_line(gfx_handle_t *h,
              int32_t x0, int32_t y0,
              int32_t x1, int32_t y1, uint32_t color);

/* gfx_sprite_blit: opaque or color-keyed RGB32 sprite blit.
 * src_stride is the SOURCE byte stride (>= src_w*4); the source
 * row can have padding bytes that are simply not read.
 * use_color_key=false is fully opaque (every pixel copied);
 * use_color_key=true skips pixels that match color_key, INCLUDING
 * black (key=0).  Coordinates are view-local; the destination is
 * intersected with the view AND the library-local clip. */
void gfx_sprite_blit(gfx_handle_t *h, int32_t dx, int32_t dy,
                     const uint32_t *src, uint32_t src_stride,
                     uint32_t src_w, uint32_t src_h,
                     bool use_color_key, uint32_t color_key);

/* gfx_sprite_blit_scaled: opaque RGB32 sprite blit scaled via
 * 64-bit integer nearest-neighbor sampling into destination rect
 * [dst_x, dst_x + dst_w) x [dst_y, dst_y + dst_h), clipped to
 * view ∩ library-local clip.  Includes exact 2x fast path. */
void gfx_sprite_blit_scaled(gfx_handle_t *h,
                            int32_t dst_x, int32_t dst_y,
                            uint32_t dst_w, uint32_t dst_h,
                            const uint32_t *src, uint32_t src_stride,
                            uint32_t src_w, uint32_t src_h);

/* gfx_sprite_blit_mask: 1-bpp mask sprite blit.  mask_stride is
 * in BYTES (>= ceil(src_w/8)); mask is MSB-first (bit 7 = leftmost
 * src pixel).  A mask bit of 1 means "copy this pixel", 0 means
 * "keep destination".  Like gfx_sprite_blit, the destination is
 * intersected with the view and the library-local clip; mask
 * bits for pixels outside the destination rectangle are simply
 * not consulted. */
void gfx_sprite_blit_mask(gfx_handle_t *h, int32_t dx, int32_t dy,
                          const uint32_t *src, uint32_t src_stride,
                          const uint8_t *mask, uint32_t mask_stride,
                          uint32_t src_w, uint32_t src_h);

/* gfx_sprite_blit_argb: straight-alpha ARGB8888 (0xAARRGGBB) sprite
 * blit blended over the destination buffer.  src_stride is the SOURCE
 * byte stride (>= src_w*4).  Alpha 0 skips the pixel, 255 copies RGB24
 * directly (clearing the top byte), and 1..254 blends per-channel as
 * (src * a + dst * (255 - a) + 127) / 255.  Coordinates are view-local
 * and clipped to the view AND the library-local clip rectangle. */
void gfx_sprite_blit_argb(gfx_handle_t *h, int32_t dx, int32_t dy,
                          const uint32_t *src, uint32_t src_stride,
                          uint32_t src_w, uint32_t src_h);

/* gfx_draw_glyph: 1-bpp bitmap / glyph drawing primitive (MSB-first).
 * mask_stride is in BYTES (>= ceil(w/8)); bit 7 of mask_row[i] is
 * the leftmost pixel of byte i (1 = fgc).
 * If bg_opaque == true, bit 0 is written as bgc.
 * If bg_opaque == false, bit 0 is skipped (transparent background).
 * Coordinates dx, dy are view-local and clipped to the view AND
 * the library-local clip rectangle. */
void gfx_draw_glyph(gfx_handle_t *h, int32_t dx, int32_t dy,
                    const uint8_t *mask, uint32_t mask_stride,
                    uint32_t w, uint32_t h_,
                    uint32_t fgc, uint32_t bgc, bool bg_opaque);

/* gfx_draw_glyph_alpha: 8-bpp grayscale coverage glyph primitive.
 * alpha_stride is in BYTES (>= w); each byte is coverage 0..255.
 * Coverage 0 leaves destination untouched, 255 writes fgc (RGB24),
 * and 1..254 blends fgc over destination per-channel as
 * (fg * a + dst * (255 - a) + 127) / 255.  Coordinates dx, dy are
 * view-local and clipped to the view AND the library-local clip
 * rectangle. */
void gfx_draw_glyph_alpha(gfx_handle_t *h, int32_t dx, int32_t dy,
                          const uint8_t *alpha, uint32_t alpha_stride,
                          uint32_t w, uint32_t h_, uint32_t fgc);

/* gfx_scroll: shifts pixels within the view/clip by (dx, dy) and fills
 * newly exposed areas with fill_color.
 * dx > 0 shifts right, dx < 0 shifts left.
 * dy > 0 shifts down, dy < 0 shifts up.
 * Coordinates are view-local and clipped to the view AND the library-local clip.
 * If |dx| >= clip_w or |dy| >= clip_h, the entire visible area is filled. */
void gfx_scroll(gfx_handle_t *h, int32_t dx, int32_t dy, uint32_t fill_color);

/* ── Public `static inline` primitive wrappers (Task 4) ───────
 *
 * Each wrapper handles the caller's NULL-handle guard + the
 * argument-shape contract (zero-size → silent no-op) and then
 * forwards to the matching archive function.  The archive is
 * the only place that touches `internal.h`, so `gfx.h` does NOT
 * reveal `pixels` or any other handle field. */
static inline void gfx_pixel(gfx_handle_t *h,
                             int32_t x, int32_t y, uint32_t color)
{
    if (!h) return;
    gfx__pixel_impl(h, x, y, color);
}

static inline void gfx_hline(gfx_handle_t *h,
                             int32_t x, int32_t y,
                             uint32_t w, uint32_t color)
{
    if (!h) return;
    if (w == 0u) return;
    gfx__hline_impl(h, x, y, w, color);
}

static inline void gfx_vline(gfx_handle_t *h,
                             int32_t x, int32_t y,
                             uint32_t h_, uint32_t color)
{
    if (!h) return;
    if (h_ == 0u) return;
    gfx__vline_impl(h, x, y, h_, color);
}

static inline void gfx_rect(gfx_handle_t *h,
                            int32_t x, int32_t y,
                            uint32_t w, uint32_t h_, uint32_t color)
{
    if (!h) return;
    if (w == 0u || h_ == 0u) return;
    gfx__rect_impl(h, x, y, w, h_, color);
}

static inline void gfx_fill_rect(gfx_handle_t *h,
                                 int32_t x, int32_t y,
                                 uint32_t w, uint32_t h_, uint32_t color)
{
    if (!h) return;
    if (w == 0u || h_ == 0u) return;
    gfx__fill_rect_impl(h, x, y, w, h_, color);
}

#endif /* _LIBGFX_GFX_H */