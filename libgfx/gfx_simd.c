/* libgfx/gfx_simd.c — Dual-arch SIMD 2D rasterization span kernels (DISP-1B).
 *
 * Bit-exact pure-integer 2D span operations:
 *   - Scalar reference implementations (*_scalar) are always compiled and
 *     exposed for host equivalence assertions and microbenchmarks.
 *   - On x86_64 with SSE2 (__x86_64__ && __SSE2__), uses baseline SSE2
 *     (<emmintrin.h>) with zero SSSE3/SSE4/AVX or FP instructions.
 *   - On aarch64 with NEON (__aarch64__ && __ARM_NEON), uses baseline
 *     ARMv8-A NEON (<arm_neon.h>) with zero FP instructions.
 *   - Exact division by 255 identity for sr, dr, a in [0..255]:
 *       x = sr * a + dr * (255 - a) + 128   (range [128, 65153], fits u16)
 *       out = (x + (x >> 8)) >> 8           (x + (x>>8) <= 65407 < 65536)
 *     Proven bit-exact to (sr * a + dr * (255 - a) + 127) / 255 across all
 *     256^3 = 16,777,216 input tuples.
 */

#include "gfx_simd.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
               "libgfx SIMD kernels require little-endian pixel layout");
#endif

#if !defined(GFX_SIMD_FORCE_SCALAR) && defined(__x86_64__) && defined(__SSE2__)
#define GFX_SIMD_USE_SSE2 1
#include <emmintrin.h>
#elif !defined(GFX_SIMD_FORCE_SCALAR) && defined(__aarch64__) && defined(__ARM_NEON)
#define GFX_SIMD_USE_NEON 1
#include <arm_neon.h>
#endif

/* ── Scalar reference helpers ─────────────────────────────────────── */

static inline uint32_t scalar_blend_rgb32(uint32_t dst, uint32_t src_rgb,
                                          uint32_t a, uint32_t dst_alpha_or)
{
    uint32_t inv = 255u - a;
    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8) & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t r = (sr * a + dr * inv + 127u) / 255u;
    uint32_t g = (sg * a + dg * inv + 127u) / 255u;
    uint32_t b = (sb * a + db * inv + 127u) / 255u;
    return dst_alpha_or | (r << 16) | (g << 8) | b;
}

void gfx_simd_fill_u32_scalar(uint32_t *dst, size_t count, uint32_t color)
{
    if (!dst || count == 0u) {
        return;
    }
    for (size_t i = 0u; i < count; ++i) {
        dst[i] = color;
    }
}

void gfx_simd_blit_opaque_scalar(uint32_t *dst, const void *src, size_t count)
{
    if (!dst || !src || count == 0u) {
        return;
    }
    memcpy(dst, src, count * sizeof(uint32_t));
}

void gfx_simd_blit_argb_scalar(uint32_t *dst, const void *src, size_t count,
                               uint32_t dst_alpha_or)
{
    if (!dst || !src || count == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)src;
    for (size_t i = 0u; i < count; ++i) {
        uint32_t argb;
        memcpy(&argb, sp + i * 4u, sizeof(argb));
        uint32_t a = argb >> 24;
        if (a == 0u) {
            continue;
        }
        if (a == 255u) {
            dst[i] = dst_alpha_or | (argb & 0x00FFFFFFu);
            continue;
        }
        dst[i] = scalar_blend_rgb32(dst[i], argb & 0x00FFFFFFu, a, dst_alpha_or);
    }
}

void gfx_simd_draw_glyph_alpha_scalar(uint32_t *dst, const uint8_t *alpha,
                                      size_t count, uint32_t fg_rgb,
                                      uint32_t dst_alpha_or)
{
    if (!dst || !alpha || count == 0u) {
        return;
    }
    uint32_t rgb = fg_rgb & 0x00FFFFFFu;
    uint32_t solid = dst_alpha_or | rgb;
    for (size_t i = 0u; i < count; ++i) {
        uint32_t a = alpha[i];
        if (a == 0u) {
            continue;
        }
        if (a == 255u) {
            dst[i] = solid;
            continue;
        }
        dst[i] = scalar_blend_rgb32(dst[i], rgb, a, dst_alpha_or);
    }
}

void gfx_simd_blend_const_scalar(uint32_t *dst, size_t count, uint32_t src_rgb,
                                 uint8_t alpha, uint32_t dst_alpha_or)
{
    if (!dst || count == 0u || alpha == 0u) {
        return;
    }
    uint32_t rgb = src_rgb & 0x00FFFFFFu;
    if (alpha == 255u) {
        gfx_simd_fill_u32_scalar(dst, count, dst_alpha_or | rgb);
        return;
    }
    uint32_t a = (uint32_t)alpha;
    for (size_t i = 0u; i < count; ++i) {
        dst[i] = scalar_blend_rgb32(dst[i], rgb, a, dst_alpha_or);
    }
}

/* ── Backend name ─────────────────────────────────────────────────── */

const char *gfx_simd_backend_name(void)
{
#if defined(GFX_SIMD_USE_SSE2)
    return "sse2";
#elif defined(GFX_SIMD_USE_NEON)
    return "neon";
#else
    return "scalar";
#endif
}

/* ── x86_64 Baseline SSE2 Implementation ──────────────────────────── */
#if defined(GFX_SIMD_USE_SSE2)

static inline __m128i sse2_div255_u16(__m128i x)
{
    return _mm_srli_epi16(_mm_add_epi16(x, _mm_srli_epi16(x, 8)), 8);
}

void gfx_simd_fill_u32(uint32_t *dst, size_t count, uint32_t color)
{
    if (!dst || count == 0u) {
        return;
    }
    __m128i v = _mm_set1_epi32((int)color);
    size_t i = 0u;
    for (; i + 16u <= count; i += 16u) {
        _mm_storeu_si128((__m128i *)(dst + i), v);
        _mm_storeu_si128((__m128i *)(dst + i + 4u), v);
        _mm_storeu_si128((__m128i *)(dst + i + 8u), v);
        _mm_storeu_si128((__m128i *)(dst + i + 12u), v);
    }
    for (; i + 4u <= count; i += 4u) {
        _mm_storeu_si128((__m128i *)(dst + i), v);
    }
    for (; i < count; ++i) {
        dst[i] = color;
    }
}

void gfx_simd_blit_opaque(uint32_t *dst, const void *src, size_t count)
{
    if (!dst || !src || count == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)src;
    size_t i = 0u;
    for (; i + 16u <= count; i += 16u) {
        __m128i v0 = _mm_loadu_si128((const __m128i *)(sp + i * 4u));
        __m128i v1 = _mm_loadu_si128((const __m128i *)(sp + (i + 4u) * 4u));
        __m128i v2 = _mm_loadu_si128((const __m128i *)(sp + (i + 8u) * 4u));
        __m128i v3 = _mm_loadu_si128((const __m128i *)(sp + (i + 12u) * 4u));
        _mm_storeu_si128((__m128i *)(dst + i), v0);
        _mm_storeu_si128((__m128i *)(dst + i + 4u), v1);
        _mm_storeu_si128((__m128i *)(dst + i + 8u), v2);
        _mm_storeu_si128((__m128i *)(dst + i + 12u), v3);
    }
    for (; i + 4u <= count; i += 4u) {
        __m128i v = _mm_loadu_si128((const __m128i *)(sp + i * 4u));
        _mm_storeu_si128((__m128i *)(dst + i), v);
    }
    if (i < count) {
        memcpy(dst + i, sp + i * 4u, (count - i) * sizeof(uint32_t));
    }
}

void gfx_simd_blit_argb(uint32_t *dst, const void *src, size_t count,
                        uint32_t dst_alpha_or)
{
    if (!dst || !src || count == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)src;
    const __m128i zero = _mm_setzero_si128();
    const __m128i v255 = _mm_set1_epi16(255);
    const __m128i v128 = _mm_set1_epi16(128);
    const __m128i v255_32 = _mm_set1_epi32(255);
    const __m128i mask_rgb = _mm_set1_epi32(0x00FFFFFF);
    const __m128i alpha_or_v = _mm_set1_epi32((int)dst_alpha_or);

    size_t i = 0u;
    for (; i + 4u <= count; i += 4u) {
        __m128i src_v = _mm_loadu_si128((const __m128i *)(sp + i * 4u));
        __m128i a32 = _mm_srli_epi32(src_v, 24);
        __m128i is_zero = _mm_cmpeq_epi32(a32, zero);
        if (_mm_movemask_epi8(is_zero) == 0xFFFF) {
            continue;
        }
        __m128i is_opaque = _mm_cmpeq_epi32(a32, v255_32);
        if (_mm_movemask_epi8(is_opaque) == 0xFFFF) {
            __m128i out_opaque = _mm_or_si128(_mm_and_si128(src_v, mask_rgb), alpha_or_v);
            _mm_storeu_si128((__m128i *)(dst + i), out_opaque);
            continue;
        }

        __m128i dst_v = _mm_loadu_si128((const __m128i *)(dst + i));

        /* Low 2 pixels: [B0, G0, R0, A0, B1, G1, R1, A1] */
        __m128i s_lo = _mm_unpacklo_epi8(src_v, zero);
        __m128i d_lo = _mm_unpacklo_epi8(dst_v, zero);
        __m128i a_lo = _mm_shufflelo_epi16(s_lo, _MM_SHUFFLE(3, 3, 3, 3));
        a_lo = _mm_shufflehi_epi16(a_lo, _MM_SHUFFLE(3, 3, 3, 3));
        __m128i inv_lo = _mm_sub_epi16(v255, a_lo);
        __m128i x_lo = _mm_add_epi16(
            _mm_add_epi16(_mm_mullo_epi16(s_lo, a_lo), _mm_mullo_epi16(d_lo, inv_lo)),
            v128);
        __m128i out_lo = sse2_div255_u16(x_lo);

        /* High 2 pixels: [B2, G2, R2, A2, B3, G3, R3, A3] */
        __m128i s_hi = _mm_unpackhi_epi8(src_v, zero);
        __m128i d_hi = _mm_unpackhi_epi8(dst_v, zero);
        __m128i a_hi = _mm_shufflelo_epi16(s_hi, _MM_SHUFFLE(3, 3, 3, 3));
        a_hi = _mm_shufflehi_epi16(a_hi, _MM_SHUFFLE(3, 3, 3, 3));
        __m128i inv_hi = _mm_sub_epi16(v255, a_hi);
        __m128i x_hi = _mm_add_epi16(
            _mm_add_epi16(_mm_mullo_epi16(s_hi, a_hi), _mm_mullo_epi16(d_hi, inv_hi)),
            v128);
        __m128i out_hi = sse2_div255_u16(x_hi);

        __m128i blended = _mm_packus_epi16(out_lo, out_hi);
        blended = _mm_or_si128(_mm_and_si128(blended, mask_rgb), alpha_or_v);
        __m128i final_v = _mm_or_si128(_mm_and_si128(is_zero, dst_v),
                                       _mm_andnot_si128(is_zero, blended));
        _mm_storeu_si128((__m128i *)(dst + i), final_v);
    }

    if (i < count) {
        gfx_simd_blit_argb_scalar(dst + i, sp + i * 4u, count - i, dst_alpha_or);
    }
}

void gfx_simd_draw_glyph_alpha(uint32_t *dst, const uint8_t *alpha,
                               size_t count, uint32_t fg_rgb,
                               uint32_t dst_alpha_or)
{
    if (!dst || !alpha || count == 0u) {
        return;
    }
    uint32_t rgb = fg_rgb & 0x00FFFFFFu;
    uint32_t solid = dst_alpha_or | rgb;

    const __m128i zero = _mm_setzero_si128();
    const __m128i v255 = _mm_set1_epi16(255);
    const __m128i v128 = _mm_set1_epi16(128);
    const __m128i mask_rgb = _mm_set1_epi32(0x00FFFFFF);
    const __m128i alpha_or_v = _mm_set1_epi32((int)dst_alpha_or);
    const __m128i fg_solid_v = _mm_set1_epi32((int)solid);
    const __m128i fg_u16 = _mm_unpacklo_epi8(_mm_set1_epi32((int)rgb), zero);

    size_t i = 0u;
    for (; i + 4u <= count; i += 4u) {
        uint32_t a4;
        memcpy(&a4, alpha + i, sizeof(a4));
        if (a4 == 0u) {
            continue;
        }
        if (a4 == 0xFFFFFFFFu) {
            _mm_storeu_si128((__m128i *)(dst + i), fg_solid_v);
            continue;
        }

        __m128i a_bytes = _mm_cvtsi32_si128((int)a4);
        __m128i a_u16 = _mm_unpacklo_epi8(a_bytes, zero);
        __m128i a_u32 = _mm_unpacklo_epi16(a_u16, zero);
        __m128i is_zero = _mm_cmpeq_epi32(a_u32, zero);

        __m128i a_pair = _mm_unpacklo_epi16(a_u16, a_u16);
        __m128i a_lo = _mm_unpacklo_epi32(a_pair, a_pair);
        __m128i a_hi = _mm_unpackhi_epi32(a_pair, a_pair);

        __m128i dst_v = _mm_loadu_si128((const __m128i *)(dst + i));
        __m128i d_lo = _mm_unpacklo_epi8(dst_v, zero);
        __m128i d_hi = _mm_unpackhi_epi8(dst_v, zero);

        __m128i inv_lo = _mm_sub_epi16(v255, a_lo);
        __m128i x_lo = _mm_add_epi16(
            _mm_add_epi16(_mm_mullo_epi16(fg_u16, a_lo), _mm_mullo_epi16(d_lo, inv_lo)),
            v128);
        __m128i out_lo = sse2_div255_u16(x_lo);

        __m128i inv_hi = _mm_sub_epi16(v255, a_hi);
        __m128i x_hi = _mm_add_epi16(
            _mm_add_epi16(_mm_mullo_epi16(fg_u16, a_hi), _mm_mullo_epi16(d_hi, inv_hi)),
            v128);
        __m128i out_hi = sse2_div255_u16(x_hi);

        __m128i blended = _mm_packus_epi16(out_lo, out_hi);
        blended = _mm_or_si128(_mm_and_si128(blended, mask_rgb), alpha_or_v);
        __m128i final_v = _mm_or_si128(_mm_and_si128(is_zero, dst_v),
                                       _mm_andnot_si128(is_zero, blended));
        _mm_storeu_si128((__m128i *)(dst + i), final_v);
    }

    if (i < count) {
        gfx_simd_draw_glyph_alpha_scalar(dst + i, alpha + i, count - i,
                                         fg_rgb, dst_alpha_or);
    }
}

void gfx_simd_blend_const(uint32_t *dst, size_t count, uint32_t src_rgb,
                          uint8_t alpha, uint32_t dst_alpha_or)
{
    if (!dst || count == 0u || alpha == 0u) {
        return;
    }
    uint32_t rgb = src_rgb & 0x00FFFFFFu;
    if (alpha == 255u) {
        gfx_simd_fill_u32(dst, count, dst_alpha_or | rgb);
        return;
    }

    uint16_t a = (uint16_t)alpha;
    uint16_t inv = (uint16_t)(255u - a);
    uint16_t sb_pre = (uint16_t)((rgb & 0xFFu) * a + 128u);
    uint16_t sg_pre = (uint16_t)(((rgb >> 8) & 0xFFu) * a + 128u);
    uint16_t sr_pre = (uint16_t)(((rgb >> 16) & 0xFFu) * a + 128u);

    const __m128i zero = _mm_setzero_si128();
    const __m128i inv_v = _mm_set1_epi16((short)inv);
    const __m128i src_pre = _mm_setr_epi16((short)sb_pre, (short)sg_pre, (short)sr_pre, 0,
                                           (short)sb_pre, (short)sg_pre, (short)sr_pre, 0);
    const __m128i mask_rgb = _mm_set1_epi32(0x00FFFFFF);
    const __m128i alpha_or_v = _mm_set1_epi32((int)dst_alpha_or);

    size_t i = 0u;
    for (; i + 4u <= count; i += 4u) {
        __m128i dst_v = _mm_loadu_si128((const __m128i *)(dst + i));
        __m128i d_lo = _mm_unpacklo_epi8(dst_v, zero);
        __m128i d_hi = _mm_unpackhi_epi8(dst_v, zero);

        __m128i x_lo = _mm_add_epi16(_mm_mullo_epi16(d_lo, inv_v), src_pre);
        __m128i x_hi = _mm_add_epi16(_mm_mullo_epi16(d_hi, inv_v), src_pre);
        __m128i out_lo = sse2_div255_u16(x_lo);
        __m128i out_hi = sse2_div255_u16(x_hi);

        __m128i blended = _mm_packus_epi16(out_lo, out_hi);
        blended = _mm_or_si128(_mm_and_si128(blended, mask_rgb), alpha_or_v);
        _mm_storeu_si128((__m128i *)(dst + i), blended);
    }

    if (i < count) {
        gfx_simd_blend_const_scalar(dst + i, count - i, src_rgb, alpha, dst_alpha_or);
    }
}

/* ── aarch64 Baseline ARMv8-A NEON Implementation ─────────────────── */
#elif defined(GFX_SIMD_USE_NEON)

static inline uint8x8_t neon_div255_u16_to_u8(uint16x8_t x)
{
    uint16x8_t q = vshrq_n_u16(vaddq_u16(x, vshrq_n_u16(x, 8)), 8);
    return vmovn_u16(q);
}

void gfx_simd_fill_u32(uint32_t *dst, size_t count, uint32_t color)
{
    if (!dst || count == 0u) {
        return;
    }
    uint32x4_t v = vdupq_n_u32(color);
    size_t i = 0u;
    for (; i + 16u <= count; i += 16u) {
        vst1q_u32(dst + i, v);
        vst1q_u32(dst + i + 4u, v);
        vst1q_u32(dst + i + 8u, v);
        vst1q_u32(dst + i + 12u, v);
    }
    for (; i + 4u <= count; i += 4u) {
        vst1q_u32(dst + i, v);
    }
    for (; i < count; ++i) {
        dst[i] = color;
    }
}

void gfx_simd_blit_opaque(uint32_t *dst, const void *src, size_t count)
{
    if (!dst || !src || count == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)src;
    uint8_t *dp = (uint8_t *)dst;
    size_t i = 0u;
    for (; i + 16u <= count; i += 16u) {
        uint8x16_t v0 = vld1q_u8(sp + i * 4u);
        uint8x16_t v1 = vld1q_u8(sp + (i + 4u) * 4u);
        uint8x16_t v2 = vld1q_u8(sp + (i + 8u) * 4u);
        uint8x16_t v3 = vld1q_u8(sp + (i + 12u) * 4u);
        vst1q_u8(dp + i * 4u, v0);
        vst1q_u8(dp + (i + 4u) * 4u, v1);
        vst1q_u8(dp + (i + 8u) * 4u, v2);
        vst1q_u8(dp + (i + 12u) * 4u, v3);
    }
    for (; i + 4u <= count; i += 4u) {
        uint8x16_t v = vld1q_u8(sp + i * 4u);
        vst1q_u8(dp + i * 4u, v);
    }
    if (i < count) {
        memcpy(dst + i, sp + i * 4u, (count - i) * sizeof(uint32_t));
    }
}

void gfx_simd_blit_argb(uint32_t *dst, const void *src, size_t count,
                        uint32_t dst_alpha_or)
{
    if (!dst || !src || count == 0u) {
        return;
    }
    const uint8_t *sp = (const uint8_t *)src;
    uint8_t *dp = (uint8_t *)dst;
    const uint8x8_t v0 = vdup_n_u8(0u);
    const uint8x8_t v255 = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t v_alpha_or = vdup_n_u8((uint8_t)(dst_alpha_or >> 24));

    size_t i = 0u;
    for (; i + 8u <= count; i += 8u) {
        uint8x8x4_t s = vld4_u8(sp + i * 4u);
        uint8x8_t a = s.val[3];
        if (vmaxv_u8(a) == 0u) {
            continue;
        }
        if (vminv_u8(a) == 255u) {
            s.val[3] = v_alpha_or;
            vst4_u8(dp + i * 4u, s);
            continue;
        }
        uint8x8x4_t d = vld4_u8(dp + i * 4u);
        uint8x8_t inv = vsub_u8(v255, a);
        uint8x8x4_t out;
        out.val[0] = neon_div255_u16_to_u8(
            vaddq_u16(vmlal_u8(vmull_u8(s.val[0], a), d.val[0], inv), v128));
        out.val[1] = neon_div255_u16_to_u8(
            vaddq_u16(vmlal_u8(vmull_u8(s.val[1], a), d.val[1], inv), v128));
        out.val[2] = neon_div255_u16_to_u8(
            vaddq_u16(vmlal_u8(vmull_u8(s.val[2], a), d.val[2], inv), v128));
        uint8x8_t is_zero = vceq_u8(a, v0);
        out.val[3] = vbsl_u8(is_zero, d.val[3], v_alpha_or);
        vst4_u8(dp + i * 4u, out);
    }

    if (i < count) {
        gfx_simd_blit_argb_scalar(dst + i, sp + i * 4u, count - i, dst_alpha_or);
    }
}

void gfx_simd_draw_glyph_alpha(uint32_t *dst, const uint8_t *alpha,
                               size_t count, uint32_t fg_rgb,
                               uint32_t dst_alpha_or)
{
    if (!dst || !alpha || count == 0u) {
        return;
    }
    uint8_t fg_b = (uint8_t)(fg_rgb & 0xFFu);
    uint8_t fg_g = (uint8_t)((fg_rgb >> 8) & 0xFFu);
    uint8_t fg_r = (uint8_t)((fg_rgb >> 16) & 0xFFu);
    uint8_t alpha_hi = (uint8_t)(dst_alpha_or >> 24);

    uint8_t *dp = (uint8_t *)dst;
    const uint8x8_t v0 = vdup_n_u8(0u);
    const uint8x8_t v255 = vdup_n_u8(255u);
    const uint16x8_t v128 = vdupq_n_u16(128u);
    const uint8x8_t v_fg_b = vdup_n_u8(fg_b);
    const uint8x8_t v_fg_g = vdup_n_u8(fg_g);
    const uint8x8_t v_fg_r = vdup_n_u8(fg_r);
    const uint8x8_t v_alpha_or = vdup_n_u8(alpha_hi);
    uint8x8x4_t v_solid;
    v_solid.val[0] = v_fg_b;
    v_solid.val[1] = v_fg_g;
    v_solid.val[2] = v_fg_r;
    v_solid.val[3] = v_alpha_or;

    size_t i = 0u;
    for (; i + 8u <= count; i += 8u) {
        uint8x8_t a = vld1_u8(alpha + i);
        if (vmaxv_u8(a) == 0u) {
            continue;
        }
        if (vminv_u8(a) == 255u) {
            vst4_u8(dp + i * 4u, v_solid);
            continue;
        }
        uint8x8x4_t d = vld4_u8(dp + i * 4u);
        uint8x8_t inv = vsub_u8(v255, a);
        uint8x8x4_t out;
        out.val[0] = neon_div255_u16_to_u8(
            vaddq_u16(vmlal_u8(vmull_u8(v_fg_b, a), d.val[0], inv), v128));
        out.val[1] = neon_div255_u16_to_u8(
            vaddq_u16(vmlal_u8(vmull_u8(v_fg_g, a), d.val[1], inv), v128));
        out.val[2] = neon_div255_u16_to_u8(
            vaddq_u16(vmlal_u8(vmull_u8(v_fg_r, a), d.val[2], inv), v128));
        uint8x8_t is_zero = vceq_u8(a, v0);
        out.val[3] = vbsl_u8(is_zero, d.val[3], v_alpha_or);
        vst4_u8(dp + i * 4u, out);
    }

    if (i < count) {
        gfx_simd_draw_glyph_alpha_scalar(dst + i, alpha + i, count - i,
                                         fg_rgb, dst_alpha_or);
    }
}

void gfx_simd_blend_const(uint32_t *dst, size_t count, uint32_t src_rgb,
                          uint8_t alpha, uint32_t dst_alpha_or)
{
    if (!dst || count == 0u || alpha == 0u) {
        return;
    }
    uint32_t rgb = src_rgb & 0x00FFFFFFu;
    if (alpha == 255u) {
        gfx_simd_fill_u32(dst, count, dst_alpha_or | rgb);
        return;
    }

    uint16_t a = (uint16_t)alpha;
    uint8x8_t inv = vdup_n_u8((uint8_t)(255u - a));
    uint16x8_t pre_b = vdupq_n_u16((uint16_t)((rgb & 0xFFu) * a + 128u));
    uint16x8_t pre_g = vdupq_n_u16((uint16_t)(((rgb >> 8) & 0xFFu) * a + 128u));
    uint16x8_t pre_r = vdupq_n_u16((uint16_t)(((rgb >> 16) & 0xFFu) * a + 128u));
    uint8x8_t v_alpha_or = vdup_n_u8((uint8_t)(dst_alpha_or >> 24));

    uint8_t *dp = (uint8_t *)dst;
    size_t i = 0u;
    for (; i + 8u <= count; i += 8u) {
        uint8x8x4_t d = vld4_u8(dp + i * 4u);
        uint8x8x4_t out;
        out.val[0] = neon_div255_u16_to_u8(vmlal_u8(pre_b, d.val[0], inv));
        out.val[1] = neon_div255_u16_to_u8(vmlal_u8(pre_g, d.val[1], inv));
        out.val[2] = neon_div255_u16_to_u8(vmlal_u8(pre_r, d.val[2], inv));
        out.val[3] = v_alpha_or;
        vst4_u8(dp + i * 4u, out);
    }

    if (i < count) {
        gfx_simd_blend_const_scalar(dst + i, count - i, src_rgb, alpha, dst_alpha_or);
    }
}

/* ── Pure Scalar Fallback ─────────────────────────────────────────── */
#else

void gfx_simd_fill_u32(uint32_t *dst, size_t count, uint32_t color)
{
    gfx_simd_fill_u32_scalar(dst, count, color);
}

void gfx_simd_blit_opaque(uint32_t *dst, const void *src, size_t count)
{
    gfx_simd_blit_opaque_scalar(dst, src, count);
}

void gfx_simd_blit_argb(uint32_t *dst, const void *src, size_t count,
                        uint32_t dst_alpha_or)
{
    gfx_simd_blit_argb_scalar(dst, src, count, dst_alpha_or);
}

void gfx_simd_draw_glyph_alpha(uint32_t *dst, const uint8_t *alpha,
                               size_t count, uint32_t fg_rgb,
                               uint32_t dst_alpha_or)
{
    gfx_simd_draw_glyph_alpha_scalar(dst, alpha, count, fg_rgb, dst_alpha_or);
}

void gfx_simd_blend_const(uint32_t *dst, size_t count, uint32_t src_rgb,
                          uint8_t alpha, uint32_t dst_alpha_or)
{
    gfx_simd_blend_const_scalar(dst, count, src_rgb, alpha, dst_alpha_or);
}

#endif
