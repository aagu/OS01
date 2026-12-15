#include "fb_mode_fixture.h"
#include <driver/fb_backend.h>
#include <driver/fb_state.h>
#include <errno.h>
#include <stddef.h>

static const struct fb_set_mode_req *fixture_modes;
static uint32_t fixture_mode_count;

static uint32_t fixture_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                     uint64_t mapped_size,
                                     struct fb_info out[FB_MAX_MODES])
{
    (void)ctx;
    (void)caps;
    (void)mapped_size;
    for (uint32_t index = 0; index < fixture_mode_count; index++) {
        const struct fb_set_mode_req *mode = &fixture_modes[index];
        out[index] = (struct fb_info) {
            .width = mode->width,
            .height = mode->height,
            .stride = mode->width * 4,
            .bpp = 32,
            .format = FB_FORMAT_RGB32,
        };
    }
    return fixture_mode_count;
}

static enum fb_backend_result fixture_apply_mode(void *ctx,
                                                 const struct fb_info *target,
                                                 struct fb_mode_result *out)
{
    (void)ctx;
    out->info = *target;
    out->phys_addr = 0;
    out->mapped_addr = NULL;
    out->mapped_size = 0;
    return FB_BACKEND_APPLIED;
}

static const struct fb_backend_ops s_fixture_ops = {
    .name = "fixture",
    .filter_modes = fixture_filter_modes,
    .apply_mode = fixture_apply_mode,
};

int fb_mode_fixture_install(uint32_t *addr, uint64_t mapped_size,
                            const struct fb_set_mode_req *modes, uint32_t count)
{
    if (!modes || count == 0 || count > FB_MAX_MODES)
        return -EINVAL;

    const fb_backend_caps_t caps = { .vram_bytes = mapped_size };
    fixture_modes = modes;
    fixture_mode_count = count;
    int result = fb_install_backend_ops(&s_fixture_ops, NULL, &caps, addr, mapped_size);
    fixture_modes = NULL;
    fixture_mode_count = 0;
    return result;
}
