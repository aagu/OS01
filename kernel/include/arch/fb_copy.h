#ifndef _ARCH_FB_COPY_H
#define _ARCH_FB_COPY_H

// kernel/include/arch/fb_copy.h — the ARCH-NEUTRAL framebuffer copy
// facade and the VISIBLE-row geometry helpers.
//
// The implementation is selected by ARCHITECTURE: every kernel links
// exactly ONE strong fb_copy_rgb32() and fb_zero_rgb32(), so a missing
// implementation is a link error instead of a silent weak default.
//
//   kernel/arch/x86_64/driver/fb_copy.c    wide 64/32-bit sequential store
//   kernel/arch/aarch64/driver/fb_copy.c   wide 64/32-bit sequential store
//
// The geometry helpers are pure address arithmetic: they compute WHERE
// a visible pixel row lives in a framebuffer whose real byte pitch may
// be larger than width*4 (a 1024x768 panel with a 4096-byte pitch is
// the common real-hardware case), and they refuse to touch a pixel they
// cannot prove is inside the mapped range.
//
// Everything here is header-only so the host regression can exercise the
// very same code against a plain RAM buffer — no PMM, no device, no
// framebuffer involved.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <core/printk.h>   /* printk_fb_view_t */

/* ── fb_copy_rgb32 — the framebuffer copy primitive ────────────
 *
 * Copy `bytes` of RGB32 pixel data from `src` to `dst`.
 *
 * Preconditions the CALLER must have established:
 *   * `dst` points into a framebuffer pixel region whose format and
 *     bounds have already been validated;
 *   * `src` and `dst` MUST NOT overlap.
 *
 * The production use is a RAM -> pixel copy (the kernel row buffer
 * into the framebuffer).  The same primitive serves the framebuffer's
 * own row moves, where the source and destination rows are disjoint.
 */
void fb_copy_rgb32(void *dst, const void *src, size_t bytes);

/* ── fb_zero_rgb32 — the framebuffer zero-fill primitive ───────
 *
 * Zero `bytes` of RGB32 pixel data at `dst` using wide sequential
 * stores (64-bit when 8-byte aligned, 32-bit when 4-byte aligned,
 * byte fallback otherwise).
 */
void fb_zero_rgb32(void *dst, size_t bytes);

/* ── Geometry helpers ─────────────────────────────────────────── */

/* The geometry is usable when there is a framebuffer, a non-empty
 * visible area and a pitch that can hold one visible row. */
static inline bool fb_view_ok(const printk_fb_view_t *v)
{
    return printk_fb_view_ok(v);
}

/* Byte offset of the FIRST VISIBLE pixel of pixel row `y`.
 *
 * Fails when the row does not fit inside the writable range.  The
 * check covers the WHOLE pitch extent of the row, not just its
 * visible pixels: a framebuffer whose last row is truncated is a
 * broken geometry, and a writer must refuse it instead of painting a
 * partial frame.
 *
 * A `fb_bytes` of 0 means "unbounded" (the legacy no-snapshot path,
 * where the framebuffer size is not published).
 */
static inline bool fb_row_offset(const printk_fb_view_t *v, uint32_t y,
                                 uint64_t *off)
{
    return printk_fb_row_offset(v, y, off);
}

/* Copy `rows` VISIBLE pixel rows (`row_bytes` each) out of a PACKED
 * RAM source into the framebuffer, honouring the real byte pitch.
 *
 * The whole destination range is validated BEFORE the first store, so
 * a short mapping means NOTHING is written — a partially written frame
 * is worse than an unwritten one.
 */
static inline bool fb_copy_rows(const printk_fb_view_t *v, const uint8_t *src,
                                uint32_t row_bytes, uint32_t rows)
{
    if (!fb_view_ok(v) || !src)
        return false;
    if (row_bytes < v->width * 4u)
        return false;
    if (rows > v->height)
        return false;

    for (uint32_t y = 0; y < rows; y++) {
        uint64_t off;
        if (!fb_row_offset(v, y, &off))
            return false;
    }

    for (uint32_t y = 0; y < rows; y++) {
        uint64_t off;
        (void)fb_row_offset(v, y, &off);
        fb_copy_rgb32(v->fb + off,
                      src + (uint64_t)y * (uint64_t)row_bytes,
                      row_bytes);
    }
    return true;
}

/* Clear all VISIBLE pixel rows of the framebuffer to zero, honouring
 * the real byte pitch and never touching row padding.
 */
static inline bool fb_clear_rows(const printk_fb_view_t *v)
{
    if (!fb_view_ok(v))
        return false;

    uint32_t row_bytes = v->width * 4u;

    for (uint32_t y = 0; y < v->height; y++) {
        uint64_t off;
        if (!fb_row_offset(v, y, &off))
            return false;
    }

    for (uint32_t y = 0; y < v->height; y++) {
        uint64_t off;
        (void)fb_row_offset(v, y, &off);
        fb_zero_rgb32(v->fb + off, row_bytes);
    }
    return true;
}

/* Move `rows` rows of `row_bytes` each INSIDE a PACKED RAM buffer: the
 * rows at `src_row` move to `dst_row`.
 *
 * The source and destination row ranges MUST NOT overlap. Moving one
 * row at a time lets the scroll use the wide copy.
 */
static inline bool fb_move_rows_packed(uint8_t *buf, uint32_t row_bytes,
                                       uint32_t dst_row, uint32_t src_row,
                                       uint32_t rows)
{
    if (!buf || row_bytes == 0 || rows == 0) return false;
    if (dst_row == src_row) return true;
    /* Overlap test: the two ranges must be disjoint. */
    if (dst_row + rows > src_row && src_row + rows > dst_row) return false;

    fb_copy_rgb32(buf + (size_t)dst_row * (size_t)row_bytes,
                  buf + (size_t)src_row * (size_t)row_bytes,
                  (size_t)row_bytes * (size_t)rows);
    return true;
}

/* Scroll a packed RAM shadow up, then clear the exposed rows.
 * The caller has validated the buffer, geometry and 0 < shift < height.
 *
 * Uses inline non-volatile 64-bit forward word-copy (dst < src strictly)
 * and 64-bit zero loops instead of byte-wide libk memmove()/memset().
 */
static inline void fb_scroll_packed(uint8_t *buf, uint32_t row_bytes,
                                    uint32_t height, uint32_t shift)
{
    size_t copy_bytes = (size_t)(height - shift) * (size_t)row_bytes;
    size_t zero_bytes = (size_t)shift * (size_t)row_bytes;
    uint8_t *dst = buf;
    const uint8_t *src = buf + zero_bytes;

    if ((((uintptr_t)dst | (uintptr_t)src) & 7u) == 0u) {
        size_t qwords = copy_bytes >> 3;
        uint64_t *d64 = (uint64_t *)dst;
        const uint64_t *s64 = (const uint64_t *)src;
        for (size_t i = 0; i < qwords; i++)
            d64[i] = s64[i];
        dst += qwords << 3;
        src += qwords << 3;
        copy_bytes &= 7u;
    } else if ((((uintptr_t)dst | (uintptr_t)src) & 3u) == 0u) {
        size_t dwords = copy_bytes >> 2;
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        for (size_t i = 0; i < dwords; i++)
            d32[i] = s32[i];
        dst += dwords << 2;
        src += dwords << 2;
        copy_bytes &= 3u;
    }
    if (copy_bytes >= 4u && ((((uintptr_t)dst | (uintptr_t)src) & 3u) == 0u)) {
        *(uint32_t *)dst = *(const uint32_t *)src;
        dst += 4;
        src += 4;
        copy_bytes -= 4;
    }
    for (size_t i = 0; i < copy_bytes; i++)
        dst[i] = src[i];

    uint8_t *z = buf + (size_t)(height - shift) * (size_t)row_bytes;
    if (((uintptr_t)z & 7u) == 0u) {
        size_t qwords = zero_bytes >> 3;
        uint64_t *z64 = (uint64_t *)z;
        for (size_t i = 0; i < qwords; i++)
            z64[i] = 0ULL;
        z += qwords << 3;
        zero_bytes &= 7u;
    } else if (((uintptr_t)z & 3u) == 0u) {
        size_t dwords = zero_bytes >> 2;
        uint32_t *z32 = (uint32_t *)z;
        for (size_t i = 0; i < dwords; i++)
            z32[i] = 0U;
        z += dwords << 2;
        zero_bytes &= 3u;
    }
    if (zero_bytes >= 4u && (((uintptr_t)z & 3u) == 0u)) {
        *(uint32_t *)z = 0U;
        z += 4;
        zero_bytes -= 4;
    }
    for (size_t i = 0; i < zero_bytes; i++)
        z[i] = 0U;
}

/* Scroll the VISIBLE pixel rows up by `shift` pixel rows, in place.
 *
 * Every visible row moves up by `shift` rows and the bottom `shift`
 * visible rows are cleared.  The row PADDING (the bytes between the
 * end of the visible area and the end of the pitch) is never touched.
 */
static inline bool fb_scroll_rows(const printk_fb_view_t *v, uint32_t shift)
{
    if (!fb_view_ok(v) || shift == 0 || shift >= v->height)
        return false;

    uint32_t row_bytes = v->width * 4u;

    for (uint32_t y = 0; y < v->height; y++) {
        uint64_t off;
        if (!fb_row_offset(v, y, &off))
            return false;
    }

    /* The source and destination rows are disjoint: the stride is at
     * least one visible row wide and `shift` is at least one row. */
    for (uint32_t y = 0; y + shift < v->height; y++) {
        uint64_t dst_off, src_off;
        (void)fb_row_offset(v, y, &dst_off);
        (void)fb_row_offset(v, y + shift, &src_off);
        fb_copy_rgb32(v->fb + dst_off, v->fb + src_off, row_bytes);
    }

    for (uint32_t y = v->height - shift; y < v->height; y++) {
        uint64_t off;
        (void)fb_row_offset(v, y, &off);
        fb_zero_rgb32(v->fb + off, row_bytes);
    }
    return true;
}

#endif /* _ARCH_FB_COPY_H */
