/*
 * kernel/include/driver/fb_backend.h
 *
 * Architecture-neutral display backend contract for the central
 * framebuffer state coordinator (kernel/driver/fb_state.c).
 */

#ifndef _DRIVER_FB_BACKEND_H
#define _DRIVER_FB_BACKEND_H

#include <stdbool.h>
#include <stdint.h>
#include <uapi/fb.h>

/* Mode switches or rollbacks may relocate the framebuffer physical address,
 * virtual mapping, or mapped length (e.g. VideoCore Mailbox on RPi 5). */
#define FB_BACKEND_FLAG_DYNAMIC_REMAP (1U << 0)

typedef struct fb_backend_caps {
    uint64_t vram_bytes;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t max_bpp;
    uint32_t flags;
} fb_backend_caps_t;

enum fb_backend_result {
    FB_BACKEND_APPLIED = 0,
    FB_BACKEND_ROLLED_BACK,
    FB_BACKEND_FAILED
};

struct fb_mode_result {
    struct fb_info info;   /* Hardware-effective width/height/stride/bpp/format */
    uint64_t phys_addr;    /* 0 means physical base address unchanged */
    uint32_t *mapped_addr; /* NULL means virtual mapping unchanged */
    uint64_t mapped_size;  /* 0 means mapped size unchanged */
};

struct fb_backend_ops {
    const char *name;
    /* Invoked while holding display_state_lock: must be lockless, non-sleeping,
     * and perform no hardware I/O. */
    uint32_t (*filter_modes)(void *ctx, const fb_backend_caps_t *caps,
                             uint64_t mapped_size,
                             struct fb_info out[FB_MAX_MODES]);
    /* Invoked while holding display_mutex after all active writers have drained
     * (no spinlocks held). */
    enum fb_backend_result (*apply_mode)(void *ctx,
                                         const struct fb_info *target,
                                         struct fb_mode_result *out);
    /* Optional: invoked after fb_set_mode() commits or discards the result of
     * apply_mode(). committed=true means the coordinator published the new
     * layout (backend promotes pending state and unmaps any superseded VA slot);
     * committed=false means the result was discarded (backend drops pending
     * state and aborts any prepared VA slot). */
    void (*post_commit)(void *ctx, bool committed);
    /* Optional: return true if the backend supports hardware page-flipping
     * for the given visible height (e.g. virtual height >= 2 * height). */
    bool (*can_pageflip)(void *ctx, uint32_t height);
    /* Optional: set the hardware scanout Y offset (in pixels).  Returns 0
     * on success or a negative errno on failure. */
    int (*set_scanout_y_offset)(void *ctx, uint16_t y_off);
    /* Optional: flush dirty rect [x,y,w,h] to scanout.  Called without
     * display_state_lock; returns 0 on success or a negative errno. */
    int (*flush_rect)(void *ctx, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
};

#endif /* _DRIVER_FB_BACKEND_H */
