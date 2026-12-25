/* @os01-test
 * id: test_fb_write_no_lease
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: fb-write-no-lease
 * scenarios: [display.fb.write_no_lease]
 */
/*
 * hosttests/cases/test_fb_write_no_lease.c
 *
 * The framebuffer write view built with OS01_HAS_FB_WRITER_LEASE=0
 * (kernel/driver/fb_state.c, the same TU the kernel links) plus the
 * PRODUCTION aarch64 copy TU (kernel/arch/aarch64/driver/fb_copy.c).
 *
 * What is proven here:
 *   1. without the writer-lease capability the view is a DIRECT draw:
 *      the address and the geometry come from the live Pos, there is no
 *      snapshot and no lease, and nothing ever registers an active
 *      writer;
 *   2. a missing mapping, a zero width and a NEGATIVE height (Pos is
 *      signed) are each refused with -ENODEV and leave an invalid view;
 *   3. the production aarch64 fb_copy_rgb32() copies exactly the
 *      requested bytes — aligned, unaligned and zero-length — and never
 *      touches the bytes around them.
 *
 * The binary deliberately never calls fb_bootstrap_state(): the
 * capability-0 path has no coordinator to consult.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <test_framework.h>

#include <core/printk.h>      /* position Pos */
#include <driver/fb_state.h>  /* struct fb_write_view, fb_write_begin/end */
#include <arch/fb_copy.h>     /* fb_copy_rgb32 — the aarch64 production TU */

static uint32_t g_fb_buf[64];

/* Make the view observably LIVE before a call that must refuse it, so a
 * refusal that forgets to invalidate the view cannot pass unnoticed. */
static void view_prefill(struct fb_write_view *view)
{
    memset(view, 0, sizeof(*view));
    view->snap = &view->lease.snapshot;
    view->addr = g_fb_buf;
    view->xres = 123;
    view->yres = 456;
    view->lease.held = true;
}

static void assert_view_invalid(const struct fb_write_view *view)
{
    assert_null(view->snap);
    assert_null(view->addr);
    assert_eq(0, view->xres);
    assert_eq(0, view->yres);
    assert_true(!view->lease.held);
    assert_eq(0, (int)fb_active_writers_count());
}

/* ── The capability-0 view is a direct Pos draw ── */
TEST_FUNC(test_fb_write_direct)
{
    struct fb_write_view view;
    int rc;

    uint32_t *saved_addr = Pos.FB_addr;
    uint64_t  saved_len  = Pos.FB_length;
    int32_t   saved_x    = Pos.XResolution;
    int32_t   saved_y    = Pos.YResolution;

    spin_init(&Pos.lock);
    Pos.FB_addr = g_fb_buf;
    Pos.FB_length = sizeof(g_fb_buf);
    Pos.XResolution = 800;
    Pos.YResolution = 600;

    /* 1. A published mapping with positive geometry: the view mirrors Pos,
     * carries NO snapshot and holds NO lease. */
    view_prefill(&view);
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    assert_eq(0, rc);
    assert_true(view.addr == Pos.FB_addr);
    assert_null(view.snap);
    assert_true(!view.lease.held);
    assert_eq(800, view.xres);
    assert_eq(600, view.yres);
    assert_eq(0, (int)fb_active_writers_count());

    /* end() invalidates the four observable fields. */
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    assert_view_invalid(&view);

    /* 2. No mapping at all. */
    Pos.FB_addr = NULL;
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    assert_eq(-ENODEV, rc);
    assert_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);   /* end() after a refused begin() is safe */
    spin_unlock_irqrestore(&Pos.lock, flags);

    /* 3. A zero width. */
    Pos.FB_addr = g_fb_buf;
    Pos.XResolution = 0;
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    assert_eq(-ENODEV, rc);
    assert_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    /* 4. A NEGATIVE height: Pos is signed and must never be cast into a
     * huge unsigned resolution. */
    Pos.XResolution = 800;
    Pos.YResolution = -1;
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    assert_eq(-ENODEV, rc);
    assert_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    /* A refused view still leaves the mapping usable. */
    Pos.YResolution = 600;
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    assert_eq(0, rc);
    assert_true(view.addr == g_fb_buf);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    assert_view_invalid(&view);

    Pos.FB_addr = saved_addr;
    Pos.FB_length = saved_len;
    Pos.XResolution = saved_x;
    Pos.YResolution = saved_y;
}

#define COPY_SENTINEL 0xA5

static void assert_sentinels(const uint8_t *buf, size_t from, size_t to)
{
    for (size_t i = from; i < to; i++) {
        assert_eq(COPY_SENTINEL, buf[i]);
    }
}

/* ── The production aarch64 copy never writes outside its range ── */
TEST_FUNC(test_aarch64_fb_copy_bounds)
{
    static uint64_t src_words[4] __attribute__((aligned(16)));
    static uint64_t dst_words[8] __attribute__((aligned(16)));
    uint8_t *src = (uint8_t *)src_words;
    uint8_t *dst = (uint8_t *)dst_words;

    for (size_t i = 0; i < sizeof(src_words); i++) {
        src[i] = (uint8_t)(0x10 + i);
    }

    /* 1. An 8-byte aligned copy of 8 bytes. */
    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_copy_rgb32(dst + 8, src, 8);
    assert_mem_eq(src, dst + 8, 8);
    assert_sentinels(dst, 0, 8);
    assert_sentinels(dst, 16, sizeof(dst_words));

    /* 2. The same length at offset 1 on both sides: 7 unaligned bytes. */
    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_copy_rgb32(dst + 9, src + 1, 7);
    assert_mem_eq(src + 1, dst + 9, 7);
    assert_sentinels(dst, 0, 9);
    assert_sentinels(dst, 16, sizeof(dst_words));

    /* 3. A 4-byte aligned (not 8-byte aligned) copy of 12 bytes. */
    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_copy_rgb32(dst + 12, src + 4, 12);
    assert_mem_eq(src + 4, dst + 12, 12);
    assert_sentinels(dst, 0, 12);
    assert_sentinels(dst, 24, sizeof(dst_words));

    /* 4. A multi-qword 8-byte aligned copy of 24 bytes. */
    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_copy_rgb32(dst + 8, src, 24);
    assert_mem_eq(src, dst + 8, 24);
    assert_sentinels(dst, 0, 8);
    assert_sentinels(dst, 32, sizeof(dst_words));

    /* 5. A zero-length copy writes nothing at all. */
    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_copy_rgb32(dst + 8, src, 0);
    assert_sentinels(dst, 0, sizeof(dst_words));

    /* 6. fb_zero_rgb32: 8-byte aligned, 4-byte aligned, unaligned, and 0-byte. */
    static const uint8_t zeros[24] = {0};

    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_zero_rgb32(dst + 8, 24);
    assert_mem_eq(zeros, dst + 8, 24);
    assert_sentinels(dst, 0, 8);
    assert_sentinels(dst, 32, sizeof(dst_words));

    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_zero_rgb32(dst + 12, 12);
    assert_mem_eq(zeros, dst + 12, 12);
    assert_sentinels(dst, 0, 12);
    assert_sentinels(dst, 24, sizeof(dst_words));

    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_zero_rgb32(dst + 9, 7);
    assert_mem_eq(zeros, dst + 9, 7);
    assert_sentinels(dst, 0, 9);
    assert_sentinels(dst, 16, sizeof(dst_words));

    memset(dst, COPY_SENTINEL, sizeof(dst_words));
    fb_zero_rgb32(dst + 8, 0);
    assert_sentinels(dst, 0, sizeof(dst_words));
}

HOST_CASE(fb_write_no_lease, test_fb_write_direct, NULL, test_fb_write_direct, NULL);
HOST_CASE(fb_write_no_lease, test_aarch64_fb_copy_bounds, NULL, test_aarch64_fb_copy_bounds, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
