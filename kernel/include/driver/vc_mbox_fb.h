/*
 * kernel/include/driver/vc_mbox_fb.h
 *
 * Architecture-neutral VideoCore Property Mailbox framebuffer backend core.
 */

#ifndef _DRIVER_VC_MBOX_FB_H
#define _DRIVER_VC_MBOX_FB_H

#include <stdbool.h>
#include <stdint.h>

/* VideoCore Property Mailbox request/response status codes */
#define VC_MBOX_REQ_CODE            0x00000000U
#define VC_MBOX_RESP_OK             0x80000000U
#define VC_MBOX_TAG_RESP_BIT        0x80000000U
#define VC_MBOX_TAG_END             0x00000000U

/* VideoCore Framebuffer Property Tag IDs */
#define VC_MBOX_TAG_ALLOCATE_BUFFER    0x00040001U
#define VC_MBOX_TAG_GET_PHYSICAL_WH    0x00040003U
#define VC_MBOX_TAG_SET_PHYSICAL_WH    0x00048003U
#define VC_MBOX_TAG_SET_VIRTUAL_WH     0x00048004U
#define VC_MBOX_TAG_GET_DEPTH          0x00040005U
#define VC_MBOX_TAG_SET_DEPTH          0x00048005U
#define VC_MBOX_TAG_GET_PIXEL_ORDER    0x00040006U
#define VC_MBOX_TAG_SET_PIXEL_ORDER    0x00048006U
#define VC_MBOX_TAG_SET_ALPHA_MODE     0x00048007U
#define VC_MBOX_TAG_GET_PITCH          0x00040008U
#define VC_MBOX_TAG_SET_VIRTUAL_OFFSET 0x00048009U

/* VideoCore pixel order & alpha mode values */
#define VC_MBOX_PIXEL_ORDER_BGR     0U
#define VC_MBOX_ALPHA_MODE_IGNORED  2U

/* Low 1 GiB ARM physical address upper bound for bus-to-ARM masking */
#define VC_MBOX_FB_BUS_PA_MASK      0x3FFFFFFFU
#define VC_MBOX_FB_MAX_PA_LIMIT     0x40000000ULL

/* Atomic mode-set property message length in 32-bit words (156 bytes) */
#define VC_MBOX_FB_SET_MODE_WORDS   39U
#define VC_MBOX_FB_PROBE_WORDS      20U

struct vc_mbox_transport_ops {
    int (*property_call)(void *ctx, uint32_t *words, uint32_t word_count);
};

struct vc_fb_remap_ops {
    int  (*prepare)(void *ctx, uint64_t new_pa, uint64_t new_len,
                    uint32_t **out_va, uint64_t *out_mapped_size);
    void (*commit)(void *ctx);
    void (*abort)(void *ctx);
};

struct vc_mbox_fb_config {
    const struct vc_mbox_transport_ops *transport;
    void                               *transport_ctx;
    const struct vc_fb_remap_ops       *remap;
    void                               *remap_ctx;
    uint64_t                            max_fb_bytes;
    bool (*validate_fb_pa)(void *ctx, uint64_t pa, uint64_t size);
    void                               *validate_ctx;
};

int vc_mbox_fb_probe(const struct vc_mbox_fb_config *cfg);

#ifdef OS01_HOST_TEST
void vc_mbox_fb_reset_for_test(void);
#endif

#endif /* _DRIVER_VC_MBOX_FB_H */
