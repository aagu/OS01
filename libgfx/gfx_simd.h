/* libgfx/gfx_simd.h — PRIVATE dual-arch SIMD span kernels (DISP-1B).
 *
 * Pure integer, zero floating-point, bit-exact with libgfx scalar rasterizers:
 *   - x86_64: baseline SSE2 (<emmintrin.h>)
 *   - aarch64: baseline ARMv8-A NEON (<arm_neon.h>)
 *   - fallback / reference: pure C11 scalar (*_scalar)
 *
 * Rule: PRIVATE header — NEVER installed to $(INSTALL_ROOT)/usr/include/.
 */
#ifndef _LIBGFX_GFX_SIMD_H
#define _LIBGFX_GFX_SIMD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Active SIMD backend name: "sse2", "neon", or "scalar". */
const char *gfx_simd_backend_name(void);

/* 1. Solid 32-bit span fill: dst[0..count-1] = color. */
void gfx_simd_fill_u32(uint32_t *dst, size_t count, uint32_t color);
void gfx_simd_fill_u32_scalar(uint32_t *dst, size_t count, uint32_t color);

/* 2. Opaque 32-bit row copy (non-overlapping; arbitrary byte alignment on src). */
void gfx_simd_blit_opaque(uint32_t *dst, const void *src, size_t count);
void gfx_simd_blit_opaque_scalar(uint32_t *dst, const void *src, size_t count);

/* 3. Straight-alpha Porter-Duff src-over ARGB8888 blend (arbitrary byte alignment on src).
 *    - a == 0: dst[i] left completely unchanged (including its high byte).
 *    - a == 255: dst[i] = dst_alpha_or | (src_argb & 0x00FFFFFFu).
 *    - 1..254: exact (sr*a + dr*(255-a) + 127) / 255 per channel, OR'd with dst_alpha_or. */
void gfx_simd_blit_argb(uint32_t *dst, const void *src, size_t count,
                        uint32_t dst_alpha_or);
void gfx_simd_blit_argb_scalar(uint32_t *dst, const void *src, size_t count,
                               uint32_t dst_alpha_or);

/* 4. 8-bpp grayscale alpha glyph blend over dst with uniform foreground RGB.
 *    - alpha[i] == 0: dst[i] left completely unchanged (including its high byte).
 *    - alpha[i] == 255: dst[i] = dst_alpha_or | (fg_rgb & 0x00FFFFFFu).
 *    - 1..254: exact (fg*a + dst*(255-a) + 127) / 255 per channel, OR'd with dst_alpha_or. */
void gfx_simd_draw_glyph_alpha(uint32_t *dst, const uint8_t *alpha,
                               size_t count, uint32_t fg_rgb,
                               uint32_t dst_alpha_or);
void gfx_simd_draw_glyph_alpha_scalar(uint32_t *dst, const uint8_t *alpha,
                                      size_t count, uint32_t fg_rgb,
                                      uint32_t dst_alpha_or);

/* 5. Uniform color + uniform alpha blend over dst (for translucent rect/rrect interiors).
 *    - alpha == 0: no-op.
 *    - alpha == 255: equivalent to gfx_simd_fill_u32(dst, count, dst_alpha_or | (src_rgb & 0x00FFFFFFu)).
 *    - 1..254: exact (src*a + dst*(255-a) + 127) / 255 per channel, OR'd with dst_alpha_or. */
void gfx_simd_blend_const(uint32_t *dst, size_t count, uint32_t src_rgb,
                          uint8_t alpha, uint32_t dst_alpha_or);
void gfx_simd_blend_const_scalar(uint32_t *dst, size_t count, uint32_t src_rgb,
                                 uint8_t alpha, uint32_t dst_alpha_or);

#ifdef __cplusplus
}
#endif

#endif /* _LIBGFX_GFX_SIMD_H */
