/* @os01-test
 * id: test_gfx_simd
 * layer: host
 * subsystem: gui
 * timing: strict
 * tier: pr
 * scenarios: [gui.gfx.simd]
 */

#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "test_framework.h"
#include "internal.h"
#include "gfx_m3.h"
#include "gfx_simd.h"

#define GUARD_SENTINEL 0xDEADBEEFu
#define MAX_SPAN_LEN   257u
#define PAD_PIXELS     16u

static uint32_t prng_state = 0x12345678u;

static uint32_t xorshift32(void)
{
    uint32_t x = prng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    prng_state = x;
    return x;
}

static uint32_t scalar_blend_u32(uint32_t dst, uint32_t src_rgb, uint8_t a,
                                 uint32_t dst_alpha_or)
{
    if (a == 0u) {
        return dst;
    }
    if (a == 255u) {
        return dst_alpha_or | (src_rgb & 0x00FFFFFFu);
    }
    uint32_t inv = 255u - (uint32_t)a;
    uint32_t sr = (src_rgb >> 16) & 0xFFu;
    uint32_t sg = (src_rgb >> 8) & 0xFFu;
    uint32_t sb = src_rgb & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t rr = (sr * (uint32_t)a + dr * inv + 127u) / 255u;
    uint32_t rg = (sg * (uint32_t)a + dg * inv + 127u) / 255u;
    uint32_t rb = (sb * (uint32_t)a + db * inv + 127u) / 255u;
    return dst_alpha_or | (rr << 16) | (rg << 8) | rb;
}

static void fill_pattern_u32(uint32_t *buf, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        buf[i] = xorshift32();
    }
}

static void test_backend_name(void)
{
    const char *name = gfx_simd_backend_name();
    assert_true(name != NULL);
#if defined(__x86_64__) && defined(__SSE2__)
    assert_eq(strcmp(name, "sse2"), 0);
#elif defined(__aarch64__) && defined(__ARM_NEON)
    assert_eq(strcmp(name, "neon"), 0);
#else
    assert_eq(strcmp(name, "scalar"), 0);
#endif
}

static void test_div255_exact_math(void)
{
    /* Verify the exact /255 identity used by SSE2/NEON across key values and
     * all 256 alpha levels (100% bit-exact to (sr*a + dr*(255-a) + 127)/255). */
    static const uint8_t samples[] = {
        0, 1, 2, 3, 15, 31, 63, 64, 126, 127, 128, 129, 191, 192, 252, 253, 254, 255
    };
    const size_t ns = sizeof(samples) / sizeof(samples[0]);

    for (size_t si = 0; si < ns; si++) {
        uint32_t sr = samples[si];
        for (size_t di = 0; di < ns; di++) {
            uint32_t dr = samples[di];
            for (uint32_t a = 0; a <= 255u; a++) {
                uint32_t inv = 255u - a;
                uint32_t ref = (sr * a + dr * inv + 127u) / 255u;
                uint32_t x = sr * a + dr * inv + 128u;
                uint32_t fast = (x + (x >> 8)) >> 8;
                assert_eq(fast, ref);
            }
        }
    }

    /* Also exercise the actual SIMD blend_const kernel across all 256 alphas
     * on a 256-pixel ramp to confirm hardware vector path matches scalar. */
    uint32_t dst_simd[256];
    uint32_t dst_ref[256];
    for (uint32_t i = 0; i < 256u; i++) {
        uint32_t px = 0xAB000000u | (i << 16) | ((255u - i) << 8) | ((i * 37u) & 0xFFu);
        dst_simd[i] = px;
        dst_ref[i] = px;
    }
    for (uint32_t a = 0; a <= 255u; a++) {
        uint32_t fg = (a << 16) | (((a * 13u) & 0xFFu) << 8) | (255u - a);
        uint32_t aor = (a & 1u) ? 0xFF000000u : 0u;
        gfx_simd_blend_const(dst_simd, 256u, fg, (uint8_t)a, aor);
        gfx_simd_blend_const_scalar(dst_ref, 256u, fg, (uint8_t)a, aor);
        assert_eq(memcmp(dst_simd, dst_ref, sizeof(dst_simd)), 0);
    }
}

static void test_fill_u32_equivalence(void)
{
    uint32_t buf_simd[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint32_t buf_ref[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    const size_t total = sizeof(buf_simd) / sizeof(buf_simd[0]);

    for (size_t align = 0; align < 4u; align++) {
        for (size_t len = 0; len <= MAX_SPAN_LEN; len++) {
            for (size_t i = 0; i < total; i++) {
                buf_simd[i] = GUARD_SENTINEL;
                buf_ref[i] = GUARD_SENTINEL;
            }
            uint32_t color = 0xFF000000u | (xorshift32() & 0x00FFFFFFu);
            gfx_simd_fill_u32(buf_simd + PAD_PIXELS + align, len, color);
            gfx_simd_fill_u32_scalar(buf_ref + PAD_PIXELS + align, len, color);
            assert_eq(memcmp(buf_simd, buf_ref, sizeof(buf_simd)), 0);
            /* Verify guard pixels untouched. */
            assert_eq(buf_simd[PAD_PIXELS + align - 1u], GUARD_SENTINEL);
            assert_eq(buf_simd[PAD_PIXELS + align + len], GUARD_SENTINEL);
        }
    }
}

static void test_blit_opaque_equivalence(void)
{
    uint32_t dst_simd[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint32_t dst_ref[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint8_t src_bytes[(MAX_SPAN_LEN + 8u) * 4u];
    const size_t total = sizeof(dst_simd) / sizeof(dst_simd[0]);

    for (size_t i = 0; i < sizeof(src_bytes); i++) {
        src_bytes[i] = (uint8_t)(xorshift32() & 0xFFu);
    }

    for (size_t src_byte_off = 0; src_byte_off < 4u; src_byte_off++) {
        for (size_t dst_align = 0; dst_align < 4u; dst_align++) {
            for (size_t len = 0; len <= MAX_SPAN_LEN; len++) {
                for (size_t i = 0; i < total; i++) {
                    dst_simd[i] = GUARD_SENTINEL;
                    dst_ref[i] = GUARD_SENTINEL;
                }
                const void *src = src_bytes + src_byte_off;
                gfx_simd_blit_opaque(dst_simd + PAD_PIXELS + dst_align, src, len);
                gfx_simd_blit_opaque_scalar(dst_ref + PAD_PIXELS + dst_align, src, len);
                assert_eq(memcmp(dst_simd, dst_ref, sizeof(dst_simd)), 0);
                assert_eq(dst_simd[PAD_PIXELS + dst_align - 1u], GUARD_SENTINEL);
                assert_eq(dst_simd[PAD_PIXELS + dst_align + len], GUARD_SENTINEL);
            }
        }
    }
}

static void test_blit_argb_equivalence(void)
{
    uint32_t dst_simd[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint32_t dst_ref[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint8_t src_bytes[(MAX_SPAN_LEN + 8u) * 4u];
    const size_t total = sizeof(dst_simd) / sizeof(dst_simd[0]);
    static const uint32_t aor_cases[2] = { 0u, 0xFF000000u };

    for (size_t aor_i = 0; aor_i < 2u; aor_i++) {
        uint32_t dst_alpha_or = aor_cases[aor_i];
        for (size_t src_byte_off = 0; src_byte_off < 4u; src_byte_off++) {
            /* Populate src pixels with a mix of a==0, a==255, and 1..254. */
            for (size_t i = 0; i < MAX_SPAN_LEN; i++) {
                uint32_t px = xorshift32();
                if ((i % 7u) == 0u) {
                    px &= 0x00FFFFFFu; /* a == 0 */
                } else if ((i % 7u) == 1u) {
                    px |= 0xFF000000u; /* a == 255 */
                } else if ((i % 7u) == 2u) {
                    px = (1u << 24) | (px & 0x00FFFFFFu); /* a == 1 */
                } else if ((i % 7u) == 3u) {
                    px = (254u << 24) | (px & 0x00FFFFFFu); /* a == 254 */
                }
                memcpy(src_bytes + src_byte_off + i * 4u, &px, sizeof(px));
            }

            for (size_t len = 0; len <= MAX_SPAN_LEN; len++) {
                for (size_t i = 0; i < total; i++) {
                    dst_simd[i] = GUARD_SENTINEL;
                    dst_ref[i] = GUARD_SENTINEL;
                }
                /* Populate destination with non-zero high bytes (0xAB, 0x5A, etc.). */
                fill_pattern_u32(dst_simd + PAD_PIXELS + 1u, len);
                memcpy(dst_ref + PAD_PIXELS + 1u, dst_simd + PAD_PIXELS + 1u,
                       len * sizeof(uint32_t));

                const void *src = src_bytes + src_byte_off;
                gfx_simd_blit_argb(dst_simd + PAD_PIXELS + 1u, src, len, dst_alpha_or);
                gfx_simd_blit_argb_scalar(dst_ref + PAD_PIXELS + 1u, src, len, dst_alpha_or);

                assert_eq(memcmp(dst_simd, dst_ref, sizeof(dst_simd)), 0);
                assert_eq(dst_simd[PAD_PIXELS], GUARD_SENTINEL);
                assert_eq(dst_simd[PAD_PIXELS + 1u + len], GUARD_SENTINEL);
            }
        }
    }

    /* Explicit check: a == 0 preserves pre-existing non-zero dst high byte. */
    uint32_t dst_one[8];
    uint32_t src_zero[8];
    for (size_t i = 0; i < 8u; i++) {
        dst_one[i] = 0x5A112233u + (uint32_t)i;
        src_zero[i] = 0x00FFEEDDu; /* a == 0 */
    }
    gfx_simd_blit_argb(dst_one, src_zero, 8u, 0xFF000000u);
    for (size_t i = 0; i < 8u; i++) {
        assert_eq(dst_one[i], 0x5A112233u + (uint32_t)i);
    }
}

static void test_draw_glyph_alpha_equivalence(void)
{
    uint32_t dst_simd[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint32_t dst_ref[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint8_t alpha_buf[MAX_SPAN_LEN + 32u];
    const size_t total = sizeof(dst_simd) / sizeof(dst_simd[0]);
    static const uint32_t aor_cases[2] = { 0u, 0xFF000000u };

    for (size_t i = 0; i < sizeof(alpha_buf); i++) {
        if ((i % 5u) == 0u) {
            alpha_buf[i] = 0u;
        } else if ((i % 5u) == 1u) {
            alpha_buf[i] = 255u;
        } else {
            alpha_buf[i] = (uint8_t)(xorshift32() & 0xFFu);
        }
    }

    for (size_t aor_i = 0; aor_i < 2u; aor_i++) {
        uint32_t dst_alpha_or = aor_cases[aor_i];
        for (size_t alpha_off = 0; alpha_off < 8u; alpha_off += 3u) {
            for (size_t len = 0; len <= MAX_SPAN_LEN; len++) {
                for (size_t i = 0; i < total; i++) {
                    dst_simd[i] = GUARD_SENTINEL;
                    dst_ref[i] = GUARD_SENTINEL;
                }
                fill_pattern_u32(dst_simd + PAD_PIXELS + 2u, len);
                memcpy(dst_ref + PAD_PIXELS + 2u, dst_simd + PAD_PIXELS + 2u,
                       len * sizeof(uint32_t));
                uint32_t fg_rgb = 0xAA000000u | (xorshift32() & 0x00FFFFFFu);

                gfx_simd_draw_glyph_alpha(dst_simd + PAD_PIXELS + 2u,
                                          alpha_buf + alpha_off, len,
                                          fg_rgb, dst_alpha_or);
                gfx_simd_draw_glyph_alpha_scalar(dst_ref + PAD_PIXELS + 2u,
                                                 alpha_buf + alpha_off, len,
                                                 fg_rgb, dst_alpha_or);

                assert_eq(memcmp(dst_simd, dst_ref, sizeof(dst_simd)), 0);
                assert_eq(dst_simd[PAD_PIXELS + 1u], GUARD_SENTINEL);
                assert_eq(dst_simd[PAD_PIXELS + 2u + len], GUARD_SENTINEL);
            }
        }
    }
}

static void test_blend_const_equivalence(void)
{
    uint32_t dst_simd[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    uint32_t dst_ref[PAD_PIXELS + MAX_SPAN_LEN + PAD_PIXELS];
    const size_t total = sizeof(dst_simd) / sizeof(dst_simd[0]);
    static const uint8_t alphas[] = { 0, 1, 2, 17, 64, 127, 128, 191, 253, 254, 255 };
    static const uint32_t aor_cases[2] = { 0u, 0xFF000000u };

    for (size_t aor_i = 0; aor_i < 2u; aor_i++) {
        uint32_t dst_alpha_or = aor_cases[aor_i];
        for (size_t ai = 0; ai < sizeof(alphas) / sizeof(alphas[0]); ai++) {
            uint8_t alpha = alphas[ai];
            for (size_t len = 0; len <= MAX_SPAN_LEN; len++) {
                for (size_t i = 0; i < total; i++) {
                    dst_simd[i] = GUARD_SENTINEL;
                    dst_ref[i] = GUARD_SENTINEL;
                }
                fill_pattern_u32(dst_simd + PAD_PIXELS + 3u, len);
                memcpy(dst_ref + PAD_PIXELS + 3u, dst_simd + PAD_PIXELS + 3u,
                       len * sizeof(uint32_t));
                uint32_t src_rgb = 0xCC000000u | (xorshift32() & 0x00FFFFFFu);

                gfx_simd_blend_const(dst_simd + PAD_PIXELS + 3u, len,
                                     src_rgb, alpha, dst_alpha_or);
                gfx_simd_blend_const_scalar(dst_ref + PAD_PIXELS + 3u, len,
                                            src_rgb, alpha, dst_alpha_or);

                assert_eq(memcmp(dst_simd, dst_ref, sizeof(dst_simd)), 0);
                assert_eq(dst_simd[PAD_PIXELS + 2u], GUARD_SENTINEL);
                assert_eq(dst_simd[PAD_PIXELS + 3u + len], GUARD_SENTINEL);
            }
        }
    }
}

static void test_high_level_apis(void)
{
    const uint32_t W = 96u;
    const uint32_t H = 64u;
    uint32_t fb[96u * 64u];
    struct gfx_handle h;
    memset(&h, 0, sizeof(h));
    h.fd = -1;
    h.info.width = W;
    h.info.height = H;
    h.info.stride = W * 4u;
    h.pixels = fb;
    h.pixels_bytes = sizeof(fb);
    h.clip_x = 0;
    h.clip_y = 0;
    h.clip_w = W;
    h.clip_h = H;

    /* 1. gfx_fill_rect */
    memset(fb, 0, sizeof(fb));
    gfx_fill_rect(&h, 5, 7, 33, 11, 0xFF112233u);
    for (uint32_t y = 0; y < H; y++) {
        for (uint32_t x = 0; x < W; x++) {
            uint32_t expected = (x >= 5u && x < 38u && y >= 7u && y < 18u)
                                    ? 0xFF112233u
                                    : 0u;
            assert_eq(fb[y * W + x], expected);
        }
    }

    /* 2. gfx_sprite_blit (opaque, unaligned byte stride = 25*4 + 2 = 102) */
    uint8_t unaligned_sprite[12u * 102u];
    for (size_t i = 0; i < sizeof(unaligned_sprite); i++) {
        unaligned_sprite[i] = (uint8_t)((i * 29u + 7u) & 0xFFu);
    }
    gfx_sprite_blit(&h, 10, 12, (const uint32_t *)unaligned_sprite, 102u,
                    25u, 12u, false, 0u);
    for (uint32_t y = 0; y < 12u; y++) {
        for (uint32_t x = 0; x < 25u; x++) {
            uint32_t expected = 0u;
            memcpy(&expected, unaligned_sprite + y * 102u + x * 4u, 4u);
            assert_eq(fb[(12u + y) * W + (10u + x)], expected);
        }
    }

    /* 3. gfx_sprite_blit_argb (unaligned stride = 19*4 + 2 = 78, high-byte=0x00) */
    uint32_t fb_before[96u * 64u];
    for (size_t i = 0; i < W * H; i++) {
        fb[i] = 0x5A204060u;
        fb_before[i] = fb[i];
    }
    uint8_t unaligned_argb[9u * 78u];
    for (uint32_t y = 0; y < 9u; y++) {
        for (uint32_t x = 0; x < 19u; x++) {
            uint8_t a = (x == 0u) ? 0u : ((x == 1u) ? 255u : (uint8_t)((x * 13u + y * 17u) & 0xFFu));
            uint32_t px = ((uint32_t)a << 24) | 0x00C08040u;
            memcpy(unaligned_argb + y * 78u + x * 4u, &px, 4u);
        }
    }
    gfx_sprite_blit_argb(&h, 3, 4, (const uint32_t *)unaligned_argb, 78u, 19u, 9u);
    for (uint32_t y = 0; y < 9u; y++) {
        for (uint32_t x = 0; x < 19u; x++) {
            uint32_t spx = 0u;
            memcpy(&spx, unaligned_argb + y * 78u + x * 4u, 4u);
            uint8_t a = (uint8_t)(spx >> 24);
            uint32_t expected = scalar_blend_u32(fb_before[(4u + y) * W + (3u + x)],
                                                 spx, a, 0u);
            assert_eq(fb[(4u + y) * W + (3u + x)], expected);
        }
    }

    /* 4. gfx_draw_glyph_alpha (high-byte=0x00, a==0 untouched) */
    uint8_t glyph[10u * 17u];
    for (size_t i = 0; i < sizeof(glyph); i++) {
        glyph[i] = (i % 4u == 0u) ? 0u : (uint8_t)((i * 31u) & 0xFFu);
    }
    memcpy(fb_before, fb, sizeof(fb));
    gfx_draw_glyph_alpha(&h, 20, 20, glyph, 17u, 17u, 10u, 0x00E0A060u);
    for (uint32_t y = 0; y < 10u; y++) {
        for (uint32_t x = 0; x < 17u; x++) {
            uint32_t expected = scalar_blend_u32(fb_before[(20u + y) * W + (20u + x)],
                                                 0x00E0A060u, glyph[y * 17u + x], 0u);
            assert_eq(fb[(20u + y) * W + (20u + x)], expected);
        }
    }

    /* 5 & 6 & 7. gfx_m3_fill_rect, gfx_m3_fill_rrect, gfx_m3_blit_xrgb */
    gfx_surface_t surf;
    gfx_surface_init(&surf, fb, (int32_t)W, (int32_t)H, (int32_t)W);
    gfx_m3_fill_rect(&surf, 0, 0, (int32_t)W, (int32_t)H, 0xFF102030u);
    assert_eq(fb[0], 0xFF102030u);
    assert_eq(fb[(H - 1u) * W + (W - 1u)], 0xFF102030u);

    /* Translucent fill_rect (alpha = 128) */
    gfx_m3_fill_rect(&surf, 4, 4, 30, 20, 0x80F08040u);
    uint32_t expected_mid = scalar_blend_u32(0xFF102030u, 0x00F08040u, 128u, 0xFF000000u);
    assert_eq(fb[10u * W + 15u], expected_mid);

    /* Opaque and translucent fill_rrect interior checks */
    gfx_m3_fill_rrect(&surf, 10, 10, 40, 30, 8, 0xFF336699u);
    assert_eq(fb[25u * W + 30u], 0xFF336699u);
    gfx_m3_fill_rrect(&surf, 10, 10, 40, 30, 8, 0x80CC9966u);
    uint32_t expected_rrect = scalar_blend_u32(0xFF336699u, 0x00CC9966u, 128u, 0xFF000000u);
    assert_eq(fb[25u * W + 30u], expected_rrect);

    /* gfx_m3_blit_xrgb */
    uint32_t src_xrgb[12u * 8u];
    for (size_t i = 0; i < 12u * 8u; i++) {
        src_xrgb[i] = 0xFF000000u | (uint32_t)(i * 0x010203u);
    }
    gfx_m3_blit_xrgb(&surf, 50, 20, src_xrgb, 12u * 4u, 12u, 8u);
    for (uint32_t y = 0; y < 8u; y++) {
        for (uint32_t x = 0; x < 12u; x++) {
            assert_eq(fb[(20u + y) * W + (50u + x)], src_xrgb[y * 12u + x]);
        }
    }
}

static double elapsed_sec(struct timespec t0, struct timespec t1)
{
    double s = (double)(t1.tv_sec - t0.tv_sec);
    double ns = (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9;
    return s + ns;
}

static void test_microbenchmark_smoke(void)
{
    const char *full_env = getenv("OS01_SIMD_BENCH");
    const int full = (full_env != NULL && full_env[0] == '1');
    const size_t N = full ? (1280u * 800u) : 16384u;
    const int iters = full ? 60 : 4;

    uint32_t *dst = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint32_t *src = (uint32_t *)malloc(N * sizeof(uint32_t));
    uint8_t *alpha = (uint8_t *)malloc(N);
    assert_true(dst != NULL && src != NULL && alpha != NULL);

    for (size_t i = 0; i < N; i++) {
        dst[i] = 0xFF203040u;
        src[i] = 0x80C08040u;
        alpha[i] = (uint8_t)((i * 17u) & 0xFFu);
    }

    struct timespec t0, t1;
    double mpix = ((double)N * (double)iters) / 1e6;

    /* 1. fill_u32 */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_fill_u32_scalar(dst, N, 0xFF112233u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_fill_sc = elapsed_sec(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_fill_u32(dst, N, 0xFF112233u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_fill_si = elapsed_sec(t0, t1);

    /* 2. blit_opaque */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_blit_opaque_scalar(dst, src, N);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_blit_sc = elapsed_sec(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_blit_opaque(dst, src, N);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_blit_si = elapsed_sec(t0, t1);

    /* 3. blit_argb */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_blit_argb_scalar(dst, src, N, 0xFF000000u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_argb_sc = elapsed_sec(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_blit_argb(dst, src, N, 0xFF000000u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_argb_si = elapsed_sec(t0, t1);

    /* 4. draw_glyph_alpha */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_draw_glyph_alpha_scalar(dst, alpha, N, 0x00EAEAEAu, 0xFF000000u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_glyph_sc = elapsed_sec(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_draw_glyph_alpha(dst, alpha, N, 0x00EAEAEAu, 0xFF000000u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_glyph_si = elapsed_sec(t0, t1);

    /* 5. blend_const */
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_blend_const_scalar(dst, N, 0x004080C0u, 128u, 0xFF000000u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_const_sc = elapsed_sec(t0, t1);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int k = 0; k < iters; k++) gfx_simd_blend_const(dst, N, 0x004080C0u, 128u, 0xFF000000u);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double t_const_si = elapsed_sec(t0, t1);

    if (full) {
        printf("[bench/%s] fill_u32:         scalar=%.1f MPix/s  simd=%.1f MPix/s  speedup=%.2fx\n",
               gfx_simd_backend_name(), mpix / t_fill_sc, mpix / t_fill_si, t_fill_sc / t_fill_si);
        printf("[bench/%s] blit_opaque:      scalar=%.1f MPix/s  simd=%.1f MPix/s  speedup=%.2fx\n",
               gfx_simd_backend_name(), mpix / t_blit_sc, mpix / t_blit_si, t_blit_sc / t_blit_si);
        printf("[bench/%s] blit_argb:        scalar=%.1f MPix/s  simd=%.1f MPix/s  speedup=%.2fx\n",
               gfx_simd_backend_name(), mpix / t_argb_sc, mpix / t_argb_si, t_argb_sc / t_argb_si);
        printf("[bench/%s] draw_glyph_alpha: scalar=%.1f MPix/s  simd=%.1f MPix/s  speedup=%.2fx\n",
               gfx_simd_backend_name(), mpix / t_glyph_sc, mpix / t_glyph_si, t_glyph_sc / t_glyph_si);
        printf("[bench/%s] blend_const:      scalar=%.1f MPix/s  simd=%.1f MPix/s  speedup=%.2fx\n",
               gfx_simd_backend_name(), mpix / t_const_sc, mpix / t_const_si, t_const_sc / t_const_si);
    }

    free(alpha);
    free(src);
    free(dst);
}

HOST_CASE(gui_gfx_simd, backend_name, NULL, test_backend_name, NULL);
HOST_CASE(gui_gfx_simd, div255_exact_math, NULL, test_div255_exact_math, NULL);
HOST_CASE(gui_gfx_simd, fill_u32_equivalence, NULL, test_fill_u32_equivalence, NULL);
HOST_CASE(gui_gfx_simd, blit_opaque_equivalence, NULL, test_blit_opaque_equivalence, NULL);
HOST_CASE(gui_gfx_simd, blit_argb_equivalence, NULL, test_blit_argb_equivalence, NULL);
HOST_CASE(gui_gfx_simd, draw_glyph_alpha_equivalence, NULL, test_draw_glyph_alpha_equivalence, NULL);
HOST_CASE(gui_gfx_simd, blend_const_equivalence, NULL, test_blend_const_equivalence, NULL);
HOST_CASE(gui_gfx_simd, high_level_apis, NULL, test_high_level_apis, NULL);
HOST_CASE(gui_gfx_simd, microbenchmark_smoke, NULL, test_microbenchmark_smoke, NULL);

HOST_CASE_MAIN("hosttests")
