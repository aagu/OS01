/*
 * kernel/driver/bga.c
 *
 * Shared Bochs DISPI mode table, capability filter, and mode-switch /
 * rollback state machine for x86_64 BGA (I/O ports 0x1CE/0x1CF) and
 * aarch64 bochs-display (BAR2 +0x500 MMIO).
 */

#include <driver/bga.h>
#include <driver/fb_backend.h>
#include <driver/fb_state.h>
#include <driver/fb_test.h>
#include <core/printk.h>
#include <errno.h>
#include <stddef.h>

/* Standard candidate modes (Spec §2.3) */
static const struct fb_info s_candidate_modes[] = {
    {  640,  480,  640 * 4, 32, FB_FORMAT_RGB32 },
    {  800,  600,  800 * 4, 32, FB_FORMAT_RGB32 },
    { 1024,  768, 1024 * 4, 32, FB_FORMAT_RGB32 },
    { 1280,  720, 1280 * 4, 32, FB_FORMAT_RGB32 },
    { 1280,  800, 1280 * 4, 32, FB_FORMAT_RGB32 },
    { 1280, 1024, 1280 * 4, 32, FB_FORMAT_RGB32 },
    { 1440,  900, 1440 * 4, 32, FB_FORMAT_RGB32 },
    { 1600,  900, 1600 * 4, 32, FB_FORMAT_RGB32 },
    { 1920, 1080, 1920 * 4, 32, FB_FORMAT_RGB32 },
};

#define CANDIDATE_MODES_COUNT \
    (sizeof(s_candidate_modes) / sizeof(s_candidate_modes[0]))

static const struct bochs_dispi_ops *s_dispi_ops = NULL;

void bochs_dispi_register(const struct bochs_dispi_ops *ops)
{
    s_dispi_ops = ops;
}

void bochs_dispi_unregister(void)
{
    s_dispi_ops = NULL;
}

bool bochs_dispi_is_bound(void)
{
    return s_dispi_ops != NULL;
}

bool bochs_dispi_can_pageflip(uint32_t height)
{
    const struct bochs_dispi_ops *ops = s_dispi_ops;
    if (!ops || !ops->read16 || !ops->write16 || height == 0U || height > 0x7FFFU) {
        return false;
    }
    uint16_t orig_index = ops->save_index ? ops->save_index() : 0U;
    uint16_t virt_h = ops->read16(VBE_DISPI_INDEX_VIRT_HEIGHT);
    if (ops->restore_index) {
        ops->restore_index(orig_index);
    }
    return virt_h >= (uint16_t)(height * 2U);
}

int bochs_dispi_set_y_offset(uint16_t y_off)
{
    const struct bochs_dispi_ops *ops = s_dispi_ops;
    if (!ops || !ops->read16 || !ops->write16) {
        return -ENODEV;
    }
    uint16_t orig_index = ops->save_index ? ops->save_index() : 0U;
    ops->write16(VBE_DISPI_INDEX_Y_OFFSET, y_off);
    uint16_t rb = ops->read16(VBE_DISPI_INDEX_Y_OFFSET);
    if (ops->restore_index) {
        ops->restore_index(orig_index);
    }
    return (rb == y_off) ? 0 : -EIO;
}

uint32_t bga_filter_modes(const bga_caps_t *caps, uint64_t mapped_size,
                          struct fb_info out[FB_MAX_MODES])
{
    if (!caps || !out || caps->max_bpp < 32) {
        return 0;
    }

    uint64_t effective_capacity =
        caps->vram_bytes < mapped_size ? caps->vram_bytes : mapped_size;
    uint32_t count = 0;

    for (size_t i = 0; i < CANDIDATE_MODES_COUNT; i++) {
        const struct fb_info *cand = &s_candidate_modes[i];
        if (cand->width > caps->max_width || cand->height > caps->max_height) {
            continue;
        }
        uint64_t req_bytes =
            (uint64_t)cand->width * 4ULL * (uint64_t)cand->height;
        if (req_bytes > effective_capacity) {
            continue;
        }
        if (count < FB_MAX_MODES) {
            out[count++] = *cand;
        }
    }

    return count;
}

void bochs_dispi_program_mode(const struct bochs_dispi_ops *ops,
                              uint16_t width, uint16_t height, uint16_t bpp,
                              uint16_t enable_flags)
{
    ops->write16(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    ops->write16(VBE_DISPI_INDEX_XRES, width);
    ops->write16(VBE_DISPI_INDEX_YRES, height);
    ops->write16(VBE_DISPI_INDEX_BPP, bpp);
    ops->write16(VBE_DISPI_INDEX_ENABLE, enable_flags);
    ops->write16(VBE_DISPI_INDEX_BANK, 0);
    ops->write16(VBE_DISPI_INDEX_VIRT_WIDTH, width);
    ops->write16(VBE_DISPI_INDEX_VIRT_HEIGHT, height);
    ops->write16(VBE_DISPI_INDEX_X_OFFSET, 0);
    ops->write16(VBE_DISPI_INDEX_Y_OFFSET, 0);
}

int bochs_dispi_probe_caps(const struct bochs_dispi_ops *ops,
                           bool allow_zero_getcaps,
                           bga_caps_t *caps_out,
                           uint16_t *orig_id_out)
{
    if (!ops || !ops->read16 || !ops->write16 || !caps_out || !orig_id_out) {
        return -EINVAL;
    }

    uint16_t orig_id = ops->read16(VBE_DISPI_INDEX_ID);
    ops->write16(VBE_DISPI_INDEX_ID, VBE_DISPI_ID5);
    uint16_t read_id = ops->read16(VBE_DISPI_INDEX_ID);
    if (read_id != VBE_DISPI_ID5) {
        ops->write16(VBE_DISPI_INDEX_ID, orig_id);
        return -ENODEV;
    }

    uint16_t mem_64k = ops->read16(VBE_DISPI_INDEX_VIDEO_MEMORY_64K);
    uint64_t vram_bytes = ((uint64_t)mem_64k) * 64ULL * 1024ULL;
    if (vram_bytes == 0ULL) {
        ops->write16(VBE_DISPI_INDEX_ID, orig_id);
        return -ENODEV;
    }

    uint16_t orig_enable = ops->read16(VBE_DISPI_INDEX_ENABLE);
    ops->write16(VBE_DISPI_INDEX_ENABLE, orig_enable | VBE_DISPI_GETCAPS);
    uint32_t max_w = ops->read16(VBE_DISPI_INDEX_XRES);
    uint32_t max_h = ops->read16(VBE_DISPI_INDEX_YRES);
    uint32_t max_bpp = ops->read16(VBE_DISPI_INDEX_BPP);
    ops->write16(VBE_DISPI_INDEX_ENABLE, orig_enable);

    if (max_w == 0U || max_h == 0U || max_bpp < 32U) {
        if (!allow_zero_getcaps) {
            ops->write16(VBE_DISPI_INDEX_ID, orig_id);
            return -ENODEV;
        }
        max_w = 1920U;
        max_h = 1200U;
        max_bpp = 32U;
    }

    caps_out->vram_bytes = vram_bytes;
    caps_out->max_width = max_w;
    caps_out->max_height = max_h;
    caps_out->max_bpp = max_bpp;
    *orig_id_out = orig_id;
    return 0;
}

struct dispi_regs {
    uint16_t enable;
    uint16_t xres;
    uint16_t yres;
    uint16_t bpp;
    uint16_t virt_w;
    uint16_t virt_h;
    uint16_t x_off;
    uint16_t y_off;
    uint16_t bank;
};

static void dispi_snapshot(const struct bochs_dispi_ops *ops,
                           struct dispi_regs *r, int filter_step)
{
    r->enable = ops->read16(VBE_DISPI_INDEX_ENABLE);
    r->xres   = ops->read16(VBE_DISPI_INDEX_XRES);
    r->yres   = ops->read16(VBE_DISPI_INDEX_YRES);
    r->bpp    = ops->read16(VBE_DISPI_INDEX_BPP);
    r->virt_w = ops->read16(VBE_DISPI_INDEX_VIRT_WIDTH);
    r->virt_h = ops->read16(VBE_DISPI_INDEX_VIRT_HEIGHT);
    uint16_t x_off = ops->read16(VBE_DISPI_INDEX_X_OFFSET);
    r->x_off = (filter_step >= 0)
                   ? fb_test_filter_readback(filter_step,
                                             VBE_DISPI_INDEX_X_OFFSET, x_off)
                   : x_off;
    r->y_off = ops->read16(VBE_DISPI_INDEX_Y_OFFSET);
    r->bank  = ops->read16(VBE_DISPI_INDEX_BANK);
}

static bool dispi_matches(const struct dispi_regs *rb, uint16_t w, uint16_t h,
                          uint16_t bpp, uint16_t virt_w, uint16_t x_off,
                          uint16_t y_off, uint16_t bank, uint16_t enable)
{
    return (rb->xres == w &&
            rb->yres == h &&
            rb->bpp == bpp &&
            rb->virt_w == virt_w &&
            rb->x_off == x_off &&
            rb->y_off == y_off &&
            rb->bank == bank &&
            rb->virt_h >= h &&
            (rb->enable & (VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED)) ==
            (enable & (VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED)));
}

enum bga_result bga_apply_mode(const struct fb_info *target)
{
    const struct bochs_dispi_ops *ops = s_dispi_ops;
    if (!ops || !ops->read16 || !ops->write16 || !target || target->bpp != 32U) {
        return BGA_FAILED;
    }

    uint16_t orig_index = ops->save_index ? ops->save_index() : 0;

    struct dispi_regs old_regs;
    dispi_snapshot(ops, &old_regs, -1);

    uint16_t req_enable =
        VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED | VBE_DISPI_NOCLEARMEM;
    bochs_dispi_program_mode(ops, (uint16_t)target->width,
                             (uint16_t)target->height, 32U, req_enable);

    struct dispi_regs rb;
    dispi_snapshot(ops, &rb, FB_TEST_STEP_APPLY);
    if (dispi_matches(&rb, (uint16_t)target->width, (uint16_t)target->height,
                      32U, (uint16_t)target->width, 0U, 0U, 0U, req_enable)) {
        if (ops->restore_index) {
            ops->restore_index(orig_index);
        }
        return BGA_APPLIED;
    }

    /* Readback mismatch: rollback to previous mode with NOCLEARMEM */
    ops->write16(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_DISABLED);
    ops->write16(VBE_DISPI_INDEX_XRES, old_regs.xres);
    ops->write16(VBE_DISPI_INDEX_YRES, old_regs.yres);
    ops->write16(VBE_DISPI_INDEX_BPP, old_regs.bpp);
    ops->write16(VBE_DISPI_INDEX_ENABLE, old_regs.enable | VBE_DISPI_NOCLEARMEM);
    ops->write16(VBE_DISPI_INDEX_BANK, old_regs.bank);
    ops->write16(VBE_DISPI_INDEX_VIRT_WIDTH, old_regs.virt_w);
    ops->write16(VBE_DISPI_INDEX_VIRT_HEIGHT, old_regs.virt_h);
    ops->write16(VBE_DISPI_INDEX_X_OFFSET, old_regs.x_off);
    ops->write16(VBE_DISPI_INDEX_Y_OFFSET, old_regs.y_off);

    struct dispi_regs roll;
    dispi_snapshot(ops, &roll, FB_TEST_STEP_ROLLBACK);
    bool roll_match = dispi_matches(&roll, old_regs.xres, old_regs.yres,
                                    old_regs.bpp, old_regs.virt_w,
                                    old_regs.x_off, old_regs.y_off,
                                    old_regs.bank, old_regs.enable);

    if (ops->restore_index) {
        ops->restore_index(orig_index);
    }
    return roll_match ? BGA_ROLLED_BACK : BGA_FAILED;
}

static uint32_t bga_fb_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                    uint64_t mapped_size,
                                    struct fb_info out[FB_MAX_MODES])
{
    (void)ctx;
    if (!caps) {
        return 0;
    }
    bga_caps_t bga_caps = {
        .vram_bytes = caps->vram_bytes,
        .max_width  = caps->max_width,
        .max_height = caps->max_height,
        .max_bpp    = caps->max_bpp,
    };
    return bga_filter_modes(&bga_caps, mapped_size, out);
}

static enum fb_backend_result bga_fb_apply_mode(void *ctx,
                                                const struct fb_info *target,
                                                struct fb_mode_result *out)
{
    (void)ctx;
    enum bga_result bres = bga_apply_mode(target);
    if (bres == BGA_APPLIED) {
        out->info = *target;
        out->phys_addr = 0;
        out->mapped_addr = NULL;
        out->mapped_size = 0;
        return FB_BACKEND_APPLIED;
    }
    if (bres == BGA_ROLLED_BACK) {
        out->phys_addr = 0;
        out->mapped_addr = NULL;
        out->mapped_size = 0;
        return FB_BACKEND_ROLLED_BACK;
    }
    return FB_BACKEND_FAILED;
}

static bool bga_fb_can_pageflip(void *ctx, uint32_t height)
{
    (void)ctx;
    return bochs_dispi_can_pageflip(height);
}

static int bga_fb_set_scanout_y_offset(void *ctx, uint16_t y_off)
{
    (void)ctx;
    return bochs_dispi_set_y_offset(y_off);
}

const struct fb_backend_ops bga_fb_backend_ops = {
    .name                 = "bga",
    .filter_modes         = bga_fb_filter_modes,
    .apply_mode           = bga_fb_apply_mode,
    .post_commit          = NULL,
    .can_pageflip         = bga_fb_can_pageflip,
    .set_scanout_y_offset = bga_fb_set_scanout_y_offset,
};

int bga_commit_probe(const bga_caps_t *caps, uint32_t *mapped_addr,
                     uint64_t mapped_size,
                     const struct bochs_dispi_ops *dispi_ops)
{
    if (!caps || !dispi_ops) {
        return -EINVAL;
    }

    fb_backend_caps_t bcaps = {
        .vram_bytes = caps->vram_bytes,
        .max_width  = caps->max_width,
        .max_height = caps->max_height,
        .max_bpp    = caps->max_bpp,
        .flags      = 0,
    };
    int inst_rc = fb_install_backend_ops(&bga_fb_backend_ops, NULL,
                                         &bcaps, mapped_addr, mapped_size);
    if (inst_rc != 0) {
        return inst_rc;
    }

    printk_fb_shadow_prepare();
    bochs_dispi_register(dispi_ops);
    return 0;
}

#ifdef FB_RESOLUTION_TEST
int bga_sample_regs(uint16_t out[11])
{
    const struct bochs_dispi_ops *ops = s_dispi_ops;
    if (!ops || !ops->read16 || !out) {
        return -ENODEV;
    }
    uint16_t orig_index = ops->save_index ? ops->save_index() : 0;
    for (uint16_t i = 0; i <= (uint16_t)VBE_DISPI_INDEX_VIDEO_MEMORY_64K; i++) {
        out[i] = ops->read16(i);
    }
    if (ops->restore_index) {
        ops->restore_index(orig_index);
    }
    return 0;
}
#endif
