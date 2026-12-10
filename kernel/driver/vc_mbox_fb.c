/*
 * kernel/driver/vc_mbox_fb.c
 *
 * Architecture-neutral VideoCore Property Mailbox framebuffer backend core.
 * Implements capability probing, lockless mode filtering, 39-word atomic
 * mode switching, address/size validation, dynamic remap coordination, and
 * rollback state management.
 */

#include <driver/vc_mbox_fb.h>
#include <driver/fb_backend.h>
#include <driver/fb_state.h>
#include <core/printk.h>
#include <log/log.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Standard 32bpp candidate modes (aligned with BGA candidate set) */
static const struct fb_info s_vc_candidate_modes[] = {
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

#define VC_CANDIDATE_MODES_COUNT \
    (sizeof(s_vc_candidate_modes) / sizeof(s_vc_candidate_modes[0]))

struct vc_fb_active_state {
    struct fb_info info;
    uint64_t       phys_addr;
    uint64_t       mapped_size;
};

struct vc_mbox_fb_state {
    struct vc_mbox_fb_config  cfg;
    struct vc_fb_active_state cur;
    struct vc_fb_active_state pending;
    bool                      pending_valid;
    bool                      pending_remap;
    bool                      probed;
};

static struct vc_mbox_fb_state s_vc_fb;

struct vc_mode_hw_reply {
    struct fb_info info;
    uint64_t       phys_addr;
    uint64_t       alloc_size;
};

static bool vc_mbox_tag_ok(uint32_t resp_code_len)
{
    return (resp_code_len & VC_MBOX_TAG_RESP_BIT) != 0;
}

static int vc_mbox_execute_set_mode(struct vc_mbox_fb_state *st,
                                    uint32_t target_w, uint32_t target_h,
                                    struct vc_mode_hw_reply *reply_out)
{
    uint32_t msg[VC_MBOX_FB_SET_MODE_WORDS];

    msg[0]  = VC_MBOX_FB_SET_MODE_WORDS * 4U;
    msg[1]  = VC_MBOX_REQ_CODE;

    /* Tag 1: SET_PHYSICAL_WH (words 2..6) */
    msg[2]  = VC_MBOX_TAG_SET_PHYSICAL_WH;
    msg[3]  = 8U;
    msg[4]  = 8U;
    msg[5]  = target_w;
    msg[6]  = target_h;

    /* Tag 2: SET_VIRTUAL_WH (words 7..11) */
    msg[7]  = VC_MBOX_TAG_SET_VIRTUAL_WH;
    msg[8]  = 8U;
    msg[9]  = 8U;
    msg[10] = target_w;
    msg[11] = target_h;

    /* Tag 3: SET_VIRTUAL_OFFSET (words 12..16) */
    msg[12] = VC_MBOX_TAG_SET_VIRTUAL_OFFSET;
    msg[13] = 8U;
    msg[14] = 8U;
    msg[15] = 0U;
    msg[16] = 0U;

    /* Tag 4: SET_DEPTH (words 17..20) */
    msg[17] = VC_MBOX_TAG_SET_DEPTH;
    msg[18] = 4U;
    msg[19] = 4U;
    msg[20] = 32U;

    /* Tag 5: SET_PIXEL_ORDER (words 21..24) */
    msg[21] = VC_MBOX_TAG_SET_PIXEL_ORDER;
    msg[22] = 4U;
    msg[23] = 4U;
    msg[24] = VC_MBOX_PIXEL_ORDER_BGR;

    /* Tag 6: SET_ALPHA_MODE (words 25..28) */
    msg[25] = VC_MBOX_TAG_SET_ALPHA_MODE;
    msg[26] = 4U;
    msg[27] = 4U;
    msg[28] = VC_MBOX_ALPHA_MODE_IGNORED;

    /* Tag 7: ALLOCATE_BUFFER (words 29..33): value_buf_size=8, req_len=4 */
    msg[29] = VC_MBOX_TAG_ALLOCATE_BUFFER;
    msg[30] = 8U;
    msg[31] = 4U;
    msg[32] = 4096U;
    msg[33] = 0U;

    /* Tag 8: GET_PITCH (words 34..37) */
    msg[34] = VC_MBOX_TAG_GET_PITCH;
    msg[35] = 4U;
    msg[36] = 0U;
    msg[37] = 0U;

    /* End tag (word 38) */
    msg[38] = VC_MBOX_TAG_END;

    int rc = st->cfg.transport->property_call(st->cfg.transport_ctx,
                                              msg, VC_MBOX_FB_SET_MODE_WORDS);
    if (rc != 0) {
        return rc;
    }

    if (msg[1] != VC_MBOX_RESP_OK) {
        return -EIO;
    }

    if (!vc_mbox_tag_ok(msg[4]) ||
        !vc_mbox_tag_ok(msg[9]) ||
        !vc_mbox_tag_ok(msg[14]) ||
        !vc_mbox_tag_ok(msg[19]) ||
        !vc_mbox_tag_ok(msg[23]) ||
        !vc_mbox_tag_ok(msg[27]) ||
        !vc_mbox_tag_ok(msg[31]) ||
        !vc_mbox_tag_ok(msg[36])) {
        return -EIO;
    }

    uint32_t actual_w     = msg[5];
    uint32_t actual_h     = msg[6];
    uint32_t actual_vw    = msg[10];
    uint32_t actual_vh    = msg[11];
    uint32_t actual_depth = msg[20];
    uint32_t alloc_bus    = msg[32];
    uint32_t alloc_size32 = msg[33];
    uint32_t actual_pitch = msg[37];

    if (actual_w != target_w || actual_h != target_h ||
        actual_vw != target_w || actual_vh != target_h ||
        actual_depth != 32U) {
        return -EIO;
    }

    if (actual_pitch < (uint64_t)actual_w * 4ULL || (actual_pitch & 3U) != 0) {
        return -EIO;
    }

    if (alloc_bus == 0 || alloc_size32 == 0) {
        return -EIO;
    }

    uint64_t new_pa = (uint64_t)(alloc_bus & VC_MBOX_FB_BUS_PA_MASK);
    uint64_t alloc_size = (uint64_t)alloc_size32;
    uint64_t min_bytes = (uint64_t)actual_pitch * (uint64_t)actual_h;

    if (new_pa == 0 || (new_pa & 0xFFFULL) != 0) {
        return -EIO;
    }
    if (alloc_size < min_bytes || alloc_size > st->cfg.max_fb_bytes) {
        return -EIO;
    }
    if (new_pa > VC_MBOX_FB_MAX_PA_LIMIT ||
        alloc_size > VC_MBOX_FB_MAX_PA_LIMIT - new_pa) {
        return -EIO;
    }
    if (st->cfg.validate_fb_pa &&
        !st->cfg.validate_fb_pa(st->cfg.validate_ctx, new_pa, alloc_size)) {
        return -EIO;
    }

    reply_out->info.width  = actual_w;
    reply_out->info.height = actual_h;
    reply_out->info.stride = actual_pitch;
    reply_out->info.bpp    = 32U;
    reply_out->info.format = FB_FORMAT_RGB32;
    reply_out->phys_addr   = new_pa;
    reply_out->alloc_size  = alloc_size;
    return 0;
}

static uint32_t vc_mbox_fb_filter_modes(void *ctx,
                                        const fb_backend_caps_t *caps,
                                        uint64_t mapped_size,
                                        struct fb_info out[FB_MAX_MODES])
{
    (void)ctx;
    (void)mapped_size;

    if (!caps || !out || caps->max_bpp < 32U || caps->vram_bytes == 0) {
        return 0;
    }

    uint32_t count = 0;
    bool native_seen = false;

    for (size_t i = 0; i < VC_CANDIDATE_MODES_COUNT; i++) {
        const struct fb_info *cand = &s_vc_candidate_modes[i];
        if (cand->width > caps->max_width || cand->height > caps->max_height) {
            continue;
        }
        uint64_t req_bytes = (uint64_t)cand->width * 4ULL * (uint64_t)cand->height;
        if (req_bytes > caps->vram_bytes) {
            continue;
        }
        if (cand->width == caps->max_width && cand->height == caps->max_height) {
            native_seen = true;
        }
        if (count < FB_MAX_MODES) {
            out[count++] = *cand;
        }
    }

    if (!native_seen && caps->max_width > 0 && caps->max_height > 0 &&
        count < FB_MAX_MODES) {
        uint64_t native_bytes = (uint64_t)caps->max_width * 4ULL * (uint64_t)caps->max_height;
        if (native_bytes <= caps->vram_bytes) {
            out[count].width  = caps->max_width;
            out[count].height = caps->max_height;
            out[count].stride = caps->max_width * 4U;
            out[count].bpp    = 32U;
            out[count].format = FB_FORMAT_RGB32;
            count++;
        }
    }

    return count;
}

static enum fb_backend_result vc_mbox_fb_apply_mode(void *ctx,
                                                    const struct fb_info *target,
                                                    struct fb_mode_result *out)
{
    struct vc_mbox_fb_state *st = (struct vc_mbox_fb_state *)ctx;
    if (!st || !st->probed || !target || !out) {
        return FB_BACKEND_FAILED;
    }

    st->pending_valid = false;
    st->pending_remap = false;

    struct vc_mode_hw_reply reply;
    int rc = vc_mbox_execute_set_mode(st, target->width, target->height, &reply);
    if (rc == 0) {
        if (reply.phys_addr == st->cur.phys_addr &&
            reply.alloc_size <= st->cur.mapped_size) {
            out->info        = reply.info;
            out->phys_addr   = 0;
            out->mapped_addr = NULL;
            out->mapped_size = 0;

            st->pending.info        = reply.info;
            st->pending.phys_addr   = st->cur.phys_addr;
            st->pending.mapped_size = st->cur.mapped_size;
            st->pending_valid       = true;
            st->pending_remap       = false;
            return FB_BACKEND_APPLIED;
        }

        uint32_t *new_va = NULL;
        uint64_t  new_mapped_size = 0;
        rc = st->cfg.remap->prepare(st->cfg.remap_ctx,
                                    reply.phys_addr, reply.alloc_size,
                                    &new_va, &new_mapped_size);
        if (rc == 0 && new_va != NULL && new_mapped_size >= reply.alloc_size) {
            out->info        = reply.info;
            out->phys_addr   = reply.phys_addr;
            out->mapped_addr = new_va;
            out->mapped_size = new_mapped_size;

            st->pending.info        = reply.info;
            st->pending.phys_addr   = reply.phys_addr;
            st->pending.mapped_size = new_mapped_size;
            st->pending_valid       = true;
            st->pending_remap       = true;
            return FB_BACKEND_APPLIED;
        }

        /* Remap prepare failed (or returned an invalid size): clean up slot */
        st->cfg.remap->abort(st->cfg.remap_ctx);
    }

    /* Mode switch or remap failed: attempt to restore previous valid mode */
    struct vc_mode_hw_reply rb;
    int rb_rc = vc_mbox_execute_set_mode(st, st->cur.info.width, st->cur.info.height, &rb);
    if (rb_rc != 0) {
        log_err("[rpi5-fb] mode switch and rollback both failed (rc=%d, rb_rc=%d)\n",
                rc, rb_rc);
        return FB_BACKEND_FAILED;
    }

    if (rb.phys_addr == st->cur.phys_addr && rb.alloc_size <= st->cur.mapped_size) {
        out->info        = rb.info;
        out->phys_addr   = 0;
        out->mapped_addr = NULL;
        out->mapped_size = 0;
        return FB_BACKEND_ROLLED_BACK;
    }

    uint32_t *rb_va = NULL;
    uint64_t  rb_mapped_size = 0;
    int map_rc = st->cfg.remap->prepare(st->cfg.remap_ctx,
                                        rb.phys_addr, rb.alloc_size,
                                        &rb_va, &rb_mapped_size);
    if (map_rc != 0 || rb_va == NULL || rb_mapped_size < rb.alloc_size) {
        st->cfg.remap->abort(st->cfg.remap_ctx);
        log_err("[rpi5-fb] rollback remap prepare failed (rc=%d)\n", map_rc);
        return FB_BACKEND_FAILED;
    }

    out->info        = rb.info;
    out->phys_addr   = rb.phys_addr;
    out->mapped_addr = rb_va;
    out->mapped_size = rb_mapped_size;

    st->pending.info        = rb.info;
    st->pending.phys_addr   = rb.phys_addr;
    st->pending.mapped_size = rb_mapped_size;
    st->pending_valid       = true;
    st->pending_remap       = true;
    return FB_BACKEND_ROLLED_BACK;
}

static void vc_mbox_fb_post_commit(void *ctx, bool committed)
{
    struct vc_mbox_fb_state *st = (struct vc_mbox_fb_state *)ctx;
    if (!st) {
        return;
    }

    if (committed) {
        if (st->pending_valid) {
            st->cur = st->pending;
        }
        if (st->pending_remap) {
            st->cfg.remap->commit(st->cfg.remap_ctx);
        }
    } else {
        if (st->pending_remap) {
            st->cfg.remap->abort(st->cfg.remap_ctx);
        }
    }

    st->pending_valid = false;
    st->pending_remap = false;
}

static const struct fb_backend_ops s_vc_mbox_ops = {
    .name         = "vc-mbox-fb",
    .filter_modes = vc_mbox_fb_filter_modes,
    .apply_mode   = vc_mbox_fb_apply_mode,
    .post_commit  = vc_mbox_fb_post_commit,
};

int vc_mbox_fb_probe(const struct vc_mbox_fb_config *cfg)
{
    if (!cfg || !cfg->transport || !cfg->transport->property_call ||
        !cfg->remap || !cfg->remap->prepare || !cfg->remap->commit || !cfg->remap->abort ||
        cfg->max_fb_bytes == 0) {
        return -EINVAL;
    }

    if (fb_has_backend()) {
        return -EBUSY;
    }

    fb_snapshot_t snap;
    if (fb_snapshot_read(&snap) != 0 || !snap.addr || snap.mapped_size == 0) {
        return -ENODEV;
    }

    /* Read-only capability query (never mutates hardware or page tables) */
    uint32_t msg[VC_MBOX_FB_PROBE_WORDS];
    msg[0]  = VC_MBOX_FB_PROBE_WORDS * 4U;
    msg[1]  = VC_MBOX_REQ_CODE;

    /* Tag 1: GET_PHYSICAL_WH (words 2..6) */
    msg[2]  = VC_MBOX_TAG_GET_PHYSICAL_WH;
    msg[3]  = 8U;
    msg[4]  = 0U;
    msg[5]  = 0U;
    msg[6]  = 0U;

    /* Tag 2: GET_DEPTH (words 7..10) */
    msg[7]  = VC_MBOX_TAG_GET_DEPTH;
    msg[8]  = 4U;
    msg[9]  = 0U;
    msg[10] = 0U;

    /* Tag 3: GET_PITCH (words 11..14) */
    msg[11] = VC_MBOX_TAG_GET_PITCH;
    msg[12] = 4U;
    msg[13] = 0U;
    msg[14] = 0U;

    /* Tag 4: GET_PIXEL_ORDER (words 15..18) */
    msg[15] = VC_MBOX_TAG_GET_PIXEL_ORDER;
    msg[16] = 4U;
    msg[17] = 0U;
    msg[18] = 0U;

    /* End tag (word 19) */
    msg[19] = VC_MBOX_TAG_END;

    int rc = cfg->transport->property_call(cfg->transport_ctx,
                                           msg, VC_MBOX_FB_PROBE_WORDS);
    if (rc != 0) {
        log_warn("[rpi5-fb] mailbox probe call failed (rc=%d)\n", rc);
        return rc;
    }

    if (msg[1] != VC_MBOX_RESP_OK ||
        !vc_mbox_tag_ok(msg[4]) ||
        !vc_mbox_tag_ok(msg[9])) {
        log_warn("[rpi5-fb] mailbox probe returned invalid response (code=0x%x)\n", msg[1]);
        return -EIO;
    }

    uint32_t phys_w      = msg[5];
    uint32_t phys_h      = msg[6];
    uint32_t depth       = msg[10];
    uint32_t pitch       = vc_mbox_tag_ok(msg[13]) ? msg[14] : 0U;
    uint32_t pixel_order = vc_mbox_tag_ok(msg[17]) ? msg[18] : 0U;

    if (phys_w == 0 || phys_h == 0) {
        log_warn("[rpi5-fb] firmware reported invalid physical size %ux%u\n", phys_w, phys_h);
        return -ENODEV;
    }

    if (depth != 32U) {
        log_warn("[rpi5-fb] firmware depth=%u != 32; set framebuffer_depth=32 in config.txt\n",
                 depth);
        return -ENODEV;
    }

    struct fb_info cur_info = snap.state.info;
    if (cur_info.width > 0 && pitch >= cur_info.width * 4U && (pitch & 3U) == 0) {
        cur_info.stride = pitch;
    }

    int tr_rc = fb_transition_begin(true);
    if (tr_rc < 0) {
        return tr_rc;
    }

    if (cur_info.stride != snap.state.info.stride) {
        fb_sync_initial_stride(cur_info.stride);
    }

    memset(&s_vc_fb, 0, sizeof(s_vc_fb));
    s_vc_fb.cfg             = *cfg;
    s_vc_fb.cur.info        = cur_info;
    s_vc_fb.cur.phys_addr   = (uint64_t)(uintptr_t)Pos.Phy_addr;
    s_vc_fb.cur.mapped_size = snap.mapped_size;
    s_vc_fb.pending_valid   = false;
    s_vc_fb.pending_remap   = false;
    s_vc_fb.probed          = true;

    fb_backend_caps_t caps = {
        .vram_bytes = cfg->max_fb_bytes,
        .max_width  = phys_w,
        .max_height = phys_h,
        .max_bpp    = 32U,
        .flags      = FB_BACKEND_FLAG_DYNAMIC_REMAP,
    };

    int inst_rc = fb_install_backend_ops(&s_vc_mbox_ops, &s_vc_fb, &caps,
                                         snap.addr, snap.mapped_size);
    if (inst_rc != 0) {
        s_vc_fb.probed = false;
        fb_transition_end();
        return inst_rc;
    }

    log_info("[rpi5-fb] bound %ux%u@32bpp (pitch=%u, pixel_order=%u, pa=0x%llx, mapped=%llu)\n",
             cur_info.width, cur_info.height, cur_info.stride, pixel_order,
             (unsigned long long)s_vc_fb.cur.phys_addr,
             (unsigned long long)s_vc_fb.cur.mapped_size);
    return 0;
}

#ifdef OS01_HOST_TEST
void vc_mbox_fb_reset_for_test(void)
{
    memset(&s_vc_fb, 0, sizeof(s_vc_fb));
}
#endif
