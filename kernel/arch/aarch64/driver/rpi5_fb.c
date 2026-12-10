/*
 * kernel/arch/aarch64/driver/rpi5_fb.c
 *
 * Raspberry Pi 5 onboard HDMI display backend wiring:
 *   - Early boot (arch_boot_controllers, smp_starting == 0): prepares the
 *     BCM2712 Property Mailbox transport.
 *   - SUBSYS_PHASE_STORAGE ("rpi5-fb", optional, depends on "device-boot"):
 *     probes the VideoCore framebuffer via the arch-neutral vc_mbox_fb core
 *     without touching page tables directly (respecting the SMP VMM Gate).
 */

#include <arch/aarch64/rpi5_fb.h>
#include <arch/aarch64/bcm2835_mbox.h>
#include <arch/aarch64/fb_remap.h>
#include <arch/aarch64/ram.h>
#include <driver/fb_state.h>
#include <driver/vc_mbox_fb.h>
#include <log/log.h>
#include <subsys/subsys.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int aarch64_rpi5_fb_prepare(const struct boot_context *ctx)
{
    int rc = aarch64_bcm2835_mbox_prepare(ctx);
    if (rc != 0) {
        log_warn("[rpi5-fb] mailbox prepare failed rc=%d; display backend disabled\n", rc);
    }
    return rc;
}

static bool rpi5_fb_validate_pa(void *ctx, uint64_t pa, uint64_t size)
{
    (void)ctx;
    if (size == 0ULL || pa > UINT64_MAX - size) {
        return false;
    }

    uint64_t fb_end = pa + size;
    uint64_t k_start = aarch64_boot_image_start_addr();
    uint64_t k_end = aarch64_kernel_lma_end_addr();

    if (k_end > k_start && pa < k_end && fb_end > k_start) {
        return false;
    }
    return true;
}

static int rpi5_mbox_property_call(void *ctx, uint32_t *words, uint32_t word_count)
{
    (void)ctx;
    return aarch64_bcm2835_mbox_property_call(words, word_count);
}

static int rpi5_fb_remap_prepare(void *ctx, uint64_t new_pa, uint64_t new_len,
                                 uint32_t **out_va, uint64_t *out_mapped_size)
{
    (void)ctx;
    return aarch64_fb_remap_prepare(new_pa, new_len, out_va, out_mapped_size);
}

static void rpi5_fb_remap_commit(void *ctx)
{
    (void)ctx;
    aarch64_fb_remap_commit();
}

static void rpi5_fb_remap_abort(void *ctx)
{
    (void)ctx;
    aarch64_fb_remap_abort();
}

static const struct vc_mbox_transport_ops s_rpi5_mbox_transport_ops = {
    .property_call = rpi5_mbox_property_call,
};

static const struct vc_fb_remap_ops s_rpi5_fb_remap_ops = {
    .prepare = rpi5_fb_remap_prepare,
    .commit  = rpi5_fb_remap_commit,
    .abort   = rpi5_fb_remap_abort,
};

static const struct vc_mbox_fb_config s_rpi5_fb_cfg = {
    .transport      = &s_rpi5_mbox_transport_ops,
    .transport_ctx  = NULL,
    .remap          = &s_rpi5_fb_remap_ops,
    .remap_ctx      = NULL,
    .max_fb_bytes   = AARCH64_FB_SLOT_SIZE,
    .validate_fb_pa = rpi5_fb_validate_pa,
    .validate_ctx   = NULL,
};

static int rpi5_fb_init(void)
{
    if (!aarch64_bcm2835_mbox_is_ready()) {
        return 0;
    }
    if (fb_has_backend()) {
        return 0;
    }

    int rc = vc_mbox_fb_probe(&s_rpi5_fb_cfg);
    if (rc != 0) {
        log_warn("[rpi5-fb] probe failed rc=%d; keeping boot framebuffer\n", rc);
    }
    return rc;
}

static const char *const s_rpi5_fb_deps[] = { "device-boot" };

static int rpi5_fb_register(void)
{
    return register_subsys_deps("rpi5-fb", rpi5_fb_init,
                                SUBSYS_PHASE_STORAGE,
                                SUBSYS_FLAG_OPTIONAL,
                                s_rpi5_fb_deps, 1);
}

SUBSYS_INITCALL(rpi5_fb_register);
