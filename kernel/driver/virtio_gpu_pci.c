/*
 * kernel/driver/virtio_gpu_pci.c — architecture-neutral Modern VirtIO-GPU
 * PCI (2D) display backend for OS01.
 *
 * Supports x86_64 (QEMU q35) and aarch64 (QEMU virt) via the modern
 * virtio-pci transport and the fb_backend_ops display coordinator contract.
 * The device is driven synchronously on controlq 0 with a single in-flight
 * command; completions are polled on the used ring (INTR is acknowledged by
 * reading the ISR register after every completion).
 */

#include <driver/virtio_gpu.h>
#include <driver/fb_backend.h>
#include <driver/fb_cache.h>
#include <driver/fb_state.h>
#include <core/printk.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <bus/virtio/virtio_pci.h>
#include <bus/virtio/vring.h>
#include <device/device.h>
#include <device/devres.h>
#include <log/log.h>
#include <sync/mutex.h>
#include <memory/pmm.h>
#include <memory/memory.h>
#include <arch/barrier.h>
#include <time/delay.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define VGPU_CMD_TIMEOUT_US   2000000u
#define VGPU_CMD_POLL_US      1000u
#define VGPU_VQ_MAX_SIZE      64u
#define VGPU_VQ_MIN_SIZE      4u
#define VGPU_MAX_BLOCKS       63u

/* A controlq descriptor chain needs at most 3 entries (req, extra, resp). */
struct virtio_gpu_vq {
    uint16_t size;
    uint16_t last_used_idx;
    uint16_t notify_off;
    struct vring_desc  *desc;
    struct vring_avail *avail;
    struct vring_used  *used;
    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;
};

/*
 * Backing RAM for one 2D resource.  alloc_pages(ZONE_NORMAL, n) hands out
 * n contiguous 2 MiB granules, so the direct-map VA is linear and the
 * whole buffer can be exposed as one virtual framebuffer mapping.
 */
struct virtio_gpu_resource {
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    void    *va;
    uint64_t pa;
    uint64_t size_bytes;
    struct Page *page;
    uint32_t nr_blocks;
};

struct virtio_gpu_pci_instance {
    struct pci_device *pdev;
    struct virtio_pci_modern vp;
    struct virtio_gpu_vq controlq;

    /* Pre-allocated 4 KiB DMA buffers. */
    void    *cmd_va;
    uint64_t cmd_pa;
    uint64_t cmd_dma;
    void    *resp_va;
    uint64_t resp_pa;
    uint64_t resp_dma;
    void    *attach_va;
    uint64_t attach_pa;
    uint64_t attach_dma;

    mutex_t cmd_mutex;
    bool    quarantined;

    uint32_t next_res_id;
    uint32_t max_width;
    uint32_t max_height;

    struct virtio_gpu_resource active;
    struct virtio_gpu_resource pending;
    bool pending_valid;
};

static const struct fb_info s_vgpu_std_modes[] = {
    {  640,  480,  640 * 4, 32, FB_FORMAT_RGB32 },
    {  800,  600,  800 * 4, 32, FB_FORMAT_RGB32 },
    { 1024,  768, 1024 * 4, 32, FB_FORMAT_RGB32 },
    { 1280,  720, 1280 * 4, 32, FB_FORMAT_RGB32 },
    { 1280,  800, 1280 * 4, 32, FB_FORMAT_RGB32 },
    { 1280, 1024, 1280 * 4, 32, FB_FORMAT_RGB32 },
    { 1366,  768, 1366 * 4, 32, FB_FORMAT_RGB32 },
    { 1440,  900, 1440 * 4, 32, FB_FORMAT_RGB32 },
    { 1600,  900, 1600 * 4, 32, FB_FORMAT_RGB32 },
    { 1920, 1080, 1920 * 4, 32, FB_FORMAT_RGB32 },
};

static uint16_t vgpu_clamp_qsize(uint16_t max_q)
{
    if (max_q < VGPU_VQ_MIN_SIZE)
        return 0;
    uint16_t q = VGPU_VQ_MAX_SIZE;
    while (q > max_q)
        q >>= 1;
    return (q >= VGPU_VQ_MIN_SIZE) ? q : 0;
}

static int vgpu_resp_to_errno(uint32_t type)
{
    switch (type) {
    case VIRTIO_GPU_RESP_OK_NODATA:
    case VIRTIO_GPU_RESP_OK_DISPLAY_INFO:
        return 0;
    case VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY:
        return -ENOMEM;
    case VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID:
    case VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID:
    case VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID:
    case VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER:
        return -EINVAL;
    default:
        return -EIO;
    }
}

static void *vgpu_alloc_4k_page(uint64_t *pa_out)
{
    uint64_t pa = alloc_4k_page();
    if (!pa)
        return NULL;
    void *va = (void *)Phy_To_Virt((void *)(uintptr_t)pa);
    if (!va) {
        free_4k_page(pa);
        return NULL;
    }
    memset(va, 0, PAGE_4K_SIZE);
    if (pa_out)
        *pa_out = pa;
    return va;
}

static int vgpu_alloc_dma_page(struct virtio_gpu_pci_instance *inst,
                               void **va_out, uint64_t *pa_out,
                               uint64_t *dma_out)
{
    uint64_t pa = 0;
    void *va = vgpu_alloc_4k_page(&pa);
    if (!va)
        return -ENOMEM;
    uint64_t dma = 0;
    int rc = pci_dma_translate(inst->pdev, pa, PAGE_4K_SIZE, &dma);
    if (rc != 0) {
        free_4k_page(pa);
        return rc;
    }
    *va_out = va;
    *pa_out = pa;
    *dma_out = dma;
    return 0;
}

static void vgpu_free_dma_page(void **va_ptr, uint64_t *pa_ptr, uint64_t *dma_ptr)
{
    if (pa_ptr && *pa_ptr) {
        free_4k_page(*pa_ptr);
        *pa_ptr = 0;
    }
    if (va_ptr)
        *va_ptr = NULL;
    if (dma_ptr)
        *dma_ptr = 0;
}

/*
 * Synchronous controlq submission supporting 2-desc (cmd -> resp) and
 * 3-desc (cmd -> extra_dma -> resp) chains.  All descriptor addresses are
 * DMA (bus) addresses already translated by the caller.
 * Caller MUST hold inst->cmd_mutex and MUST NOT hold display_state_lock.
 */
static int vgpu_submit_cmd_locked(struct virtio_gpu_pci_instance *inst,
                                  const void *req, uint32_t req_len,
                                  uint64_t extra_dma, uint32_t extra_len,
                                  void *resp_out, uint32_t resp_len)
{
    struct virtio_gpu_vq *vq = &inst->controlq;
    struct virtio_gpu_ctrl_hdr *resp_hdr;
    volatile struct vring_desc *desc;
    uint16_t avail_idx;
    uint16_t avail_slot;
    uint16_t used_target;
    uint32_t waited_us = 0;

    if (inst->quarantined)
        return -EIO;
    if (!req || req_len == 0 || req_len > PAGE_4K_SIZE || resp_len == 0 ||
        resp_len > PAGE_4K_SIZE)
        return -EINVAL;
    if (extra_len > PAGE_4K_SIZE || (extra_len > 0 && extra_dma == 0))
        return -EINVAL;
    if (!vq->desc || !vq->avail || !vq->used || vq->size < 3)
        return -ENODEV;

    memcpy(inst->cmd_va, req, req_len);
    memset(inst->resp_va, 0, resp_len);

    desc = (volatile struct vring_desc *)vq->desc;
    desc[0].addr  = inst->cmd_dma;
    desc[0].len   = req_len;
    desc[0].flags = VRING_DESC_F_NEXT;
    desc[0].next  = 1;

    if (extra_len == 0) {
        desc[1].addr  = inst->resp_dma;
        desc[1].len   = resp_len;
        desc[1].flags = VRING_DESC_F_WRITE;
        desc[1].next  = 0;
    } else {
        desc[1].addr  = extra_dma;
        desc[1].len   = extra_len;
        desc[1].flags = VRING_DESC_F_NEXT;
        desc[1].next  = 2;

        desc[2].addr  = inst->resp_dma;
        desc[2].len   = resp_len;
        desc[2].flags = VRING_DESC_F_WRITE;
        desc[2].next  = 0;
    }

    avail_idx  = vring_load16(&vq->avail->idx);
    avail_slot = (uint16_t)(avail_idx % vq->size);
    vring_store16(&vq->avail->ring[avail_slot], 0);
    arch_wmb();
    vring_store16(&vq->avail->idx, (uint16_t)(avail_idx + 1u));
    arch_wmb();

    virtio_pci_modern_queue_notify(&inst->vp, VIRTIO_GPU_VQ_CONTROL,
                                   vq->notify_off);

    used_target = (uint16_t)(vq->last_used_idx + 1u);
    while (vring_load16(&vq->used->idx) != used_target) {
        arch_rmb();
        if (waited_us >= VGPU_CMD_TIMEOUT_US) {
            log_err("virtio-gpu-pci: controlq timeout (%uus), quarantining device\n",
                    VGPU_CMD_TIMEOUT_US);
            inst->quarantined = true;
            device_quarantine(&inst->pdev->dev, inst);
            return -ETIMEDOUT;
        }
        udelay(VGPU_CMD_POLL_US);
        waited_us += VGPU_CMD_POLL_US;
    }
    arch_rmb();
    vq->last_used_idx = used_target;

    /* Acknowledge the (unused) legacy interrupt so INTR does not stay asserted. */
    (void)virtio_pci_modern_read_isr(&inst->vp);

    resp_hdr = (struct virtio_gpu_ctrl_hdr *)inst->resp_va;
    if (resp_out && resp_len > 0)
        memcpy(resp_out, inst->resp_va, resp_len);

    return vgpu_resp_to_errno(resp_hdr->type);
}

static int vgpu_cmd_get_display_info(struct virtio_gpu_pci_instance *inst,
                                     uint32_t *out_w, uint32_t *out_h)
{
    struct virtio_gpu_ctrl_hdr req;
    struct virtio_gpu_resp_display_info *resp;
    int rc;

    memset(&req, 0, sizeof(req));
    req.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_submit_cmd_locked(inst, &req, sizeof(req), 0, 0, NULL,
                                sizeof(struct virtio_gpu_resp_display_info));
    mutex_unlock(&inst->cmd_mutex);

    if (rc == 0) {
        resp = (struct virtio_gpu_resp_display_info *)inst->resp_va;
        if (resp->hdr.type == VIRTIO_GPU_RESP_OK_DISPLAY_INFO &&
            resp->pmodes[0].enabled &&
            resp->pmodes[0].r.width > 0 &&
            resp->pmodes[0].r.height > 0) {
            *out_w = resp->pmodes[0].r.width;
            *out_h = resp->pmodes[0].r.height;
        } else {
            *out_w = VIRTIO_GPU_DEFAULT_WIDTH;
            *out_h = VIRTIO_GPU_DEFAULT_HEIGHT;
        }
    }
    return rc;
}

static int vgpu_cmd_set_scanout(struct virtio_gpu_pci_instance *inst,
                                uint32_t scanout_id, uint32_t res_id,
                                uint32_t w, uint32_t h)
{
    struct virtio_gpu_set_scanout req;
    struct virtio_gpu_ctrl_hdr resp;
    int rc;

    memset(&req, 0, sizeof(req));
    req.hdr.type    = VIRTIO_GPU_CMD_SET_SCANOUT;
    req.r.width     = w;
    req.r.height    = h;
    req.scanout_id  = scanout_id;
    req.resource_id = res_id;

    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_submit_cmd_locked(inst, &req, sizeof(req), 0, 0, &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_cmd_resource_unref(struct virtio_gpu_pci_instance *inst, uint32_t res_id)
{
    struct virtio_gpu_resource_unref req;
    struct virtio_gpu_ctrl_hdr resp;
    int rc;

    if (res_id == 0)
        return 0;

    memset(&req, 0, sizeof(req));
    req.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    req.resource_id = res_id;

    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_submit_cmd_locked(inst, &req, sizeof(req), 0, 0, &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static void vgpu_free_resource_backing(struct virtio_gpu_pci_instance *inst,
                                       struct virtio_gpu_resource *res)
{
    if (!res)
        return;
    /* A quarantined device may still hold DMA references to this RAM: keep
     * the pages retained rather than recycling them under the device. */
    if (inst && inst->quarantined)
        return;
    if (res->page) {
        free_pages(res->page, (int32_t)res->nr_blocks);
        res->page = NULL;
    }
    res->va = NULL;
    res->pa = 0;
    res->nr_blocks = 0;
    res->size_bytes = 0;
    res->width = 0;
    res->height = 0;
    res->stride = 0;
}

static void vgpu_destroy_resource(struct virtio_gpu_pci_instance *inst,
                                  struct virtio_gpu_resource *res)
{
    if (!res)
        return;
    if (res->id != 0) {
        if (!inst->quarantined)
            (void)vgpu_cmd_resource_unref(inst, res->id);
        res->id = 0;
    }
    vgpu_free_resource_backing(inst, res);
}

/*
 * Allocate contiguous backing RAM, create a 2D resource, and attach the
 * backing with coalesced DMA mem_entry records.
 */
static int vgpu_create_resource(struct virtio_gpu_pci_instance *inst,
                                uint32_t w, uint32_t h,
                                struct virtio_gpu_resource *out)
{
    struct virtio_gpu_resource_create_2d create_req;
    struct virtio_gpu_resource_attach_backing attach_req;
    struct virtio_gpu_ctrl_hdr resp;
    struct virtio_gpu_mem_entry *entries;
    uint64_t bytes;
    uint32_t blocks;
    uint32_t nr_entries = 0;
    uint32_t res_id;
    uint64_t offset = 0;
    int rc;

    if (!inst || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    if (w == 0 || h == 0 || w > VIRTIO_GPU_MAX_WIDTH || h > VIRTIO_GPU_MAX_HEIGHT)
        return -EINVAL;

    bytes = (uint64_t)w * (uint64_t)h * 4ULL;
    blocks = (uint32_t)((bytes + PAGE_2M_SIZE - 1ULL) / PAGE_2M_SIZE);
    if (blocks == 0 || blocks > VGPU_MAX_BLOCKS)
        return -ENOMEM;

    out->page = alloc_pages(ZONE_NORMAL, blocks, PG_Kernel);
    if (!out->page)
        return -ENOMEM;
    out->nr_blocks = blocks;
    out->pa = out->page->phy_address;
    if (out->pa == 0 || (out->pa & (PAGE_2M_SIZE - 1ULL)) != 0) {
        rc = -ENOMEM;
        goto fail_backing;
    }
    out->va = (void *)Phy_To_Virt((void *)(uintptr_t)out->pa);
    if (!out->va) {
        rc = -ENOMEM;
        goto fail_backing;
    }
    out->size_bytes = bytes;
    out->width      = w;
    out->height     = h;
    out->stride     = w * 4u;
    memset(out->va, 0, (size_t)bytes);

    mutex_lock(&inst->cmd_mutex);
    inst->next_res_id++;
    if (inst->next_res_id == 0)
        inst->next_res_id = 1;
    res_id = inst->next_res_id;
    mutex_unlock(&inst->cmd_mutex);
    out->id = res_id;

    memset(&create_req, 0, sizeof(create_req));
    create_req.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    create_req.resource_id = out->id;
    create_req.format      = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    create_req.width       = w;
    create_req.height      = h;

    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_submit_cmd_locked(inst, &create_req, sizeof(create_req),
                                0, 0, &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    if (rc != 0) {
        out->id = 0;
        goto fail_backing;
    }

    entries = (struct virtio_gpu_mem_entry *)inst->attach_va;
    while (offset < bytes) {
        uint64_t chunk = bytes - offset;
        uint64_t dma = 0;
        if (chunk > PAGE_2M_SIZE)
            chunk = PAGE_2M_SIZE;
        rc = pci_dma_translate(inst->pdev, out->pa + offset, chunk, &dma);
        if (rc != 0)
            goto fail_resource;

        if (nr_entries > 0 &&
            entries[nr_entries - 1].addr <= dma &&
            dma - entries[nr_entries - 1].addr == entries[nr_entries - 1].length) {
            entries[nr_entries - 1].length += (uint32_t)chunk;
        } else {
            entries[nr_entries].addr    = dma;
            entries[nr_entries].length  = (uint32_t)chunk;
            entries[nr_entries].padding = 0;
            nr_entries++;
        }
        offset += chunk;
    }
    arch_wmb();

    memset(&attach_req, 0, sizeof(attach_req));
    attach_req.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    attach_req.resource_id = out->id;
    attach_req.nr_entries  = nr_entries;

    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_submit_cmd_locked(inst, &attach_req, sizeof(attach_req),
                                inst->attach_dma,
                                nr_entries * (uint32_t)sizeof(*entries),
                                &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    if (rc != 0)
        goto fail_resource;

    return 0;

fail_resource:
    vgpu_destroy_resource(inst, out);
    return rc;
fail_backing:
    vgpu_free_resource_backing(inst, out);
    return rc;
}

/* ==================== fb_backend_ops implementation ==================== */

static int vgpu_flush_rect(void *ctx, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    struct virtio_gpu_transfer_to_host_2d xfer;
    struct virtio_gpu_resource_flush flush;
    struct virtio_gpu_ctrl_hdr resp;
    uint32_t cur_w, cur_h, cur_stride, res_id;
    int rc;

    if (!inst || w == 0 || h == 0)
        return 0;

    mutex_lock(&inst->cmd_mutex);
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return 0;
    }

    cur_w      = inst->active.width;
    cur_h      = inst->active.height;
    cur_stride = inst->active.stride;
    res_id     = inst->active.id;

    if (res_id == 0 || cur_w == 0 || cur_h == 0 || x >= cur_w || y >= cur_h) {
        mutex_unlock(&inst->cmd_mutex);
        return 0;
    }

    if (w > cur_w - x) w = cur_w - x;
    if (h > cur_h - y) h = cur_h - y;

    arch_wmb();

    memset(&xfer, 0, sizeof(xfer));
    xfer.hdr.type    = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer.r.x         = x;
    xfer.r.y         = y;
    xfer.r.width     = w;
    xfer.r.height    = h;
    xfer.offset      = (uint64_t)y * (uint64_t)cur_stride + (uint64_t)x * 4ULL;
    xfer.resource_id = res_id;

    rc = vgpu_submit_cmd_locked(inst, &xfer, sizeof(xfer), 0, 0, &resp, sizeof(resp));
    if (rc == 0) {
        memset(&flush, 0, sizeof(flush));
        flush.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
        flush.r.x         = x;
        flush.r.y         = y;
        flush.r.width     = w;
        flush.r.height    = h;
        flush.resource_id = res_id;
        rc = vgpu_submit_cmd_locked(inst, &flush, sizeof(flush), 0, 0,
                                    &resp, sizeof(resp));
    }

    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static uint32_t vgpu_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                  uint64_t mapped_size,
                                  struct fb_info out[FB_MAX_MODES])
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    uint32_t count = 0;

    (void)mapped_size;
    if (!inst || !caps || !out || caps->max_bpp < 32u || caps->vram_bytes == 0)
        return 0;

    for (size_t i = 0; i < sizeof(s_vgpu_std_modes) / sizeof(s_vgpu_std_modes[0]); i++) {
        const struct fb_info *m = &s_vgpu_std_modes[i];
        uint64_t bytes = (uint64_t)m->width * (uint64_t)m->height * 4ULL;
        if (m->width <= caps->max_width && m->height <= caps->max_height &&
            bytes <= caps->vram_bytes && count < FB_MAX_MODES) {
            out[count++] = *m;
        }
    }
    return count;
}

static enum fb_backend_result vgpu_apply_mode(void *ctx,
                                              const struct fb_info *target,
                                              struct fb_mode_result *out)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    struct virtio_gpu_resource next_res;
    bool pending_busy;
    int rc;

    if (!inst || !target || !out)
        return FB_BACKEND_FAILED;
    if (inst->quarantined)
        return FB_BACKEND_FAILED;
    if (target->width == 0 || target->height == 0 || target->bpp != 32u ||
        target->width > inst->max_width || target->height > inst->max_height)
        return FB_BACKEND_ROLLED_BACK;

    mutex_lock(&inst->cmd_mutex);
    pending_busy = inst->pending_valid;
    mutex_unlock(&inst->cmd_mutex);
    if (pending_busy)
        return FB_BACKEND_ROLLED_BACK;

    rc = vgpu_create_resource(inst, target->width, target->height, &next_res);
    if (rc != 0)
        return inst->quarantined ? FB_BACKEND_FAILED : FB_BACKEND_ROLLED_BACK;

    rc = vgpu_cmd_set_scanout(inst, 0, next_res.id, target->width, target->height);
    if (rc != 0) {
        vgpu_destroy_resource(inst, &next_res);
        return inst->quarantined ? FB_BACKEND_FAILED : FB_BACKEND_ROLLED_BACK;
    }

    mutex_lock(&inst->cmd_mutex);
    inst->pending = next_res;
    inst->pending_valid = true;
    mutex_unlock(&inst->cmd_mutex);

    out->info.width   = target->width;
    out->info.height  = target->height;
    out->info.stride  = next_res.stride;
    out->info.bpp     = 32;
    out->info.format  = FB_FORMAT_RGB32;
    out->phys_addr    = next_res.pa;
    out->mapped_addr  = (uint32_t *)next_res.va;
    out->mapped_size  = next_res.size_bytes;

    return FB_BACKEND_APPLIED;
}

static void vgpu_post_commit(void *ctx, bool committed)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    struct virtio_gpu_resource retired;
    struct virtio_gpu_resource dropped;
    bool have_retired = false;
    bool have_dropped = false;
    uint32_t active_id;
    uint32_t active_w;
    uint32_t active_h;

    if (!inst)
        return;

    if (committed) {
        memset(&retired, 0, sizeof(retired));
        mutex_lock(&inst->cmd_mutex);
        if (inst->pending_valid) {
            retired = inst->active;
            have_retired = (retired.id != 0);
            inst->active = inst->pending;
            inst->pending_valid = false;
            memset(&inst->pending, 0, sizeof(inst->pending));
        }
        mutex_unlock(&inst->cmd_mutex);

        if (have_retired)
            vgpu_destroy_resource(inst, &retired);
        if (!inst->quarantined && inst->active.id != 0)
            (void)vgpu_flush_rect(inst, 0, 0, inst->active.width, inst->active.height);
    } else {
        memset(&dropped, 0, sizeof(dropped));
        mutex_lock(&inst->cmd_mutex);
        if (inst->pending_valid) {
            dropped = inst->pending;
            have_dropped = (dropped.id != 0);
            inst->pending_valid = false;
            memset(&inst->pending, 0, sizeof(inst->pending));
        }
        active_id = inst->active.id;
        active_w  = inst->active.width;
        active_h  = inst->active.height;
        mutex_unlock(&inst->cmd_mutex);

        if (have_dropped && !inst->quarantined && active_id != 0)
            (void)vgpu_cmd_set_scanout(inst, 0, active_id, active_w, active_h);
        if (have_dropped)
            vgpu_destroy_resource(inst, &dropped);
    }
}

static const struct fb_backend_ops s_vgpu_fb_ops = {
    .name         = "virtio-gpu-pci",
    .filter_modes = vgpu_filter_modes,
    .apply_mode   = vgpu_apply_mode,
    .post_commit  = vgpu_post_commit,
    .flush_rect   = vgpu_flush_rect,
};

/* ==================== PCI driver lifecycle ==================== */

static int vgpu_setup_queue(struct virtio_gpu_pci_instance *inst)
{
    struct virtio_gpu_vq *vq = &inst->controlq;
    uint64_t desc_pa = 0, avail_pa = 0, used_pa = 0;
    void *desc_va = NULL, *avail_va = NULL, *used_va = NULL;
    uint16_t qsize;
    int rc;

    qsize = vgpu_clamp_qsize(virtio_pci_modern_queue_max_size(&inst->vp,
                                                              VIRTIO_GPU_VQ_CONTROL));
    if (qsize == 0)
        return -ENODEV;

    desc_va  = vgpu_alloc_4k_page(&desc_pa);
    avail_va = vgpu_alloc_4k_page(&avail_pa);
    used_va  = vgpu_alloc_4k_page(&used_pa);
    if (!desc_va || !avail_va || !used_va) {
        rc = -ENOMEM;
        goto fail;
    }

    vq->size    = qsize;
    vq->desc    = (struct vring_desc *)desc_va;
    vq->avail   = (struct vring_avail *)avail_va;
    vq->used    = (struct vring_used *)used_va;
    vq->desc_pa = desc_pa;
    vq->avail_pa = avail_pa;
    vq->used_pa = used_pa;

    rc = virtio_pci_modern_queue_enable(&inst->vp, VIRTIO_GPU_VQ_CONTROL,
                                        qsize, desc_pa, avail_pa, used_pa,
                                        VIRTIO_MSI_NO_VECTOR, &vq->notify_off);
    if (rc != 0)
        goto fail;
    return 0;

fail:
    if (desc_va)  free_4k_page(desc_pa);
    if (avail_va) free_4k_page(avail_pa);
    if (used_va)  free_4k_page(used_pa);
    memset(vq, 0, sizeof(*vq));
    return rc;
}

static void vgpu_release_queue(struct virtio_gpu_pci_instance *inst)
{
    struct virtio_gpu_vq *vq = &inst->controlq;
    if (inst->quarantined)
        return;
    if (vq->desc_pa)  free_4k_page(vq->desc_pa);
    if (vq->avail_pa) free_4k_page(vq->avail_pa);
    if (vq->used_pa)  free_4k_page(vq->used_pa);
    memset(vq, 0, sizeof(*vq));
}

static void vgpu_release_buffers(struct virtio_gpu_pci_instance *inst)
{
    if (inst->quarantined)
        return;
    vgpu_free_dma_page(&inst->cmd_va, &inst->cmd_pa, &inst->cmd_dma);
    vgpu_free_dma_page(&inst->resp_va, &inst->resp_pa, &inst->resp_dma);
    vgpu_free_dma_page(&inst->attach_va, &inst->attach_pa, &inst->attach_dma);
}

static int virtio_gpu_pci_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    struct virtio_gpu_pci_instance *inst;
    struct fb_backend_caps caps;
    uint32_t init_w = VIRTIO_GPU_DEFAULT_WIDTH;
    uint32_t init_h = VIRTIO_GPU_DEFAULT_HEIGHT;
    uint64_t dev_features;
    int rc;

    (void)id;
    if (!pdev)
        return -EINVAL;
    if (fb_has_backend()) {
        log_info("virtio-gpu-pci: display backend already registered, skipping\n");
        return -EBUSY;
    }

    inst = (struct virtio_gpu_pci_instance *)devm_kzalloc(&pdev->dev, sizeof(*inst));
    if (!inst)
        return -ENOMEM;
    (void)devm_quarantine_retain_ptr(&pdev->dev, inst);

    inst->pdev = pdev;
    mutex_init(&inst->cmd_mutex);

    rc = virtio_pci_modern_init(&inst->vp, pdev);
    if (rc != 0)
        return rc;

    virtio_pci_modern_reset(&inst->vp);
    virtio_pci_modern_set_status(&inst->vp, VIRTIO_PCI_STATUS_ACKNOWLEDGE);
    virtio_pci_modern_set_status(&inst->vp,
        VIRTIO_PCI_STATUS_ACKNOWLEDGE | VIRTIO_PCI_STATUS_DRIVER);

    dev_features = virtio_pci_modern_read_features(&inst->vp);
    if ((dev_features & VIRTIO_PCI_F_VERSION_1) == 0ULL) {
        rc = -ENOTSUP;
        goto fail_status;
    }
    rc = virtio_pci_modern_finalize_features(&inst->vp, VIRTIO_PCI_F_VERSION_1);
    if (rc != 0)
        goto fail_status;

    rc = vgpu_setup_queue(inst);
    if (rc != 0)
        goto fail_status;

    rc = vgpu_alloc_dma_page(inst, &inst->cmd_va, &inst->cmd_pa, &inst->cmd_dma);
    if (rc != 0)
        goto fail_queue;
    rc = vgpu_alloc_dma_page(inst, &inst->resp_va, &inst->resp_pa, &inst->resp_dma);
    if (rc != 0)
        goto fail_buffers;
    rc = vgpu_alloc_dma_page(inst, &inst->attach_va, &inst->attach_pa, &inst->attach_dma);
    if (rc != 0)
        goto fail_buffers;

    virtio_pci_modern_set_status(&inst->vp,
        VIRTIO_PCI_STATUS_ACKNOWLEDGE | VIRTIO_PCI_STATUS_DRIVER | VIRTIO_PCI_STATUS_DRIVER_OK);

    rc = vgpu_cmd_get_display_info(inst, &init_w, &init_h);
    if (rc != 0)
        goto fail_device;
    if (init_w > VIRTIO_GPU_MAX_WIDTH || init_h > VIRTIO_GPU_MAX_HEIGHT) {
        rc = -ENODEV;
        goto fail_device;
    }

    /* Preserve the boot GOP resolution when valid so the initial scanout
     * matches fb_state/Pos geometry instead of shrinking to display_info
     * (e.g. 640x480 under virtio-vga), which would undersize active backing
     * RAM relative to fb_state.info and fail fb_write_row bounds checks. */
    {
        uint64_t pos_flags = spin_lock_irqsave(&Pos.lock);
        int32_t gop_w = Pos.XResolution;
        int32_t gop_h = Pos.YResolution;
        spin_unlock_irqrestore(&Pos.lock, pos_flags);
        if (gop_w > 0 && gop_h > 0 &&
            (uint32_t)gop_w <= VIRTIO_GPU_MAX_WIDTH &&
            (uint32_t)gop_h <= VIRTIO_GPU_MAX_HEIGHT) {
            init_w = (uint32_t)gop_w;
            init_h = (uint32_t)gop_h;
        }
    }

    inst->max_width  = (init_w > 1920u) ? init_w : 1920u;
    inst->max_height = (init_h > 1080u) ? init_h : 1080u;

    rc = vgpu_create_resource(inst, init_w, init_h, &inst->active);
    if (rc != 0)
        goto fail_device;

    rc = fb_transition_begin(true);
    if (rc != 0) {
        vgpu_free_resource_backing(inst, &inst->active);
        goto fail_device;
    }

    rc = vgpu_cmd_set_scanout(inst, 0, inst->active.id, init_w, init_h);
    if (rc == 0) {
        /* Bring the initial (zeroed) frame up before publishing the backend. */
        rc = vgpu_flush_rect(inst, 0, 0, init_w, init_h);
    }
    if (rc == 0) {
        fb_cache_policy_t old_policy = fb_cache_policy_get();
        memset(&caps, 0, sizeof(caps));
        caps.vram_bytes = (uint64_t)inst->max_width * (uint64_t)inst->max_height * 4ULL;
        caps.max_width  = inst->max_width;
        caps.max_height = inst->max_height;
        caps.max_bpp    = 32u;
        caps.flags      = FB_BACKEND_FLAG_DYNAMIC_REMAP;
        /* The scanout resource is ordinary cacheable RAM in the direct map. */
        fb_cache_policy_set(FB_CACHE_POLICY_WRITEBACK);
        rc = fb_install_backend_ops(&s_vgpu_fb_ops, inst, &caps,
                                    (uint32_t *)inst->active.va,
                                    inst->active.size_bytes);
        if (rc != 0) {
            fb_cache_policy_set(old_policy);
        } else {
            uint64_t pos_flags = spin_lock_irqsave(&Pos.lock);
            Pos.Phy_addr = (uint32_t *)(uintptr_t)inst->active.pa;
            spin_unlock_irqrestore(&Pos.lock, pos_flags);
        }
    }
    fb_transition_end();
    if (rc != 0) {
        vgpu_destroy_resource(inst, &inst->active);
        goto fail_device;
    }

    printk_fb_shadow_prepare();
    pdev->driver_data = inst;

    log_info("virtio-gpu-pci: bound %ux%u queue=%u\n", init_w, init_h,
             inst->controlq.size);
    return 0;

fail_device:
    if (!inst->quarantined)
        virtio_pci_modern_reset(&inst->vp);
    vgpu_free_resource_backing(inst, &inst->active);
    /* fall through */
fail_buffers:
    vgpu_release_buffers(inst);
fail_queue:
    vgpu_release_queue(inst);
fail_status:
    if (!inst->quarantined)
        virtio_pci_modern_set_status(&inst->vp, VIRTIO_PCI_STATUS_FAILED);
    return rc;
}

static void virtio_gpu_pci_remove(struct pci_device *pdev)
{
    struct virtio_gpu_pci_instance *inst;

    if (!pdev || !pdev->driver_data)
        return;
    inst = (struct virtio_gpu_pci_instance *)pdev->driver_data;
    if (inst->quarantined) {
        pdev->driver_data = NULL;
        return;
    }

    virtio_pci_modern_reset(&inst->vp);
    if (virtio_pci_modern_get_status(&inst->vp) != 0U) {
        inst->quarantined = true;
        device_quarantine(&pdev->dev, inst);
        return;
    }

    vgpu_free_resource_backing(inst, &inst->active);
    if (inst->pending_valid) {
        vgpu_free_resource_backing(inst, &inst->pending);
        memset(&inst->pending, 0, sizeof(inst->pending));
        inst->pending_valid = false;
    }
    vgpu_release_buffers(inst);
    vgpu_release_queue(inst);
    pdev->driver_data = NULL;
}

static const struct pci_device_id s_vgpu_pci_ids[] = {
    {
        .vendor = VIRTIO_PCI_VENDOR_ID,
        .device = VIRTIO_PCI_DEVICE_ID_GPU,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
    },
};

const struct pci_driver virtio_gpu_pci_driver = {
    .name     = "virtio-gpu-pci",
    .id_table = s_vgpu_pci_ids,
    .id_count = 1U,
    .probe    = virtio_gpu_pci_probe,
    .remove   = virtio_gpu_pci_remove,
};

PCI_DRIVER_DECLARE(virtio_gpu_pci_driver);

int virtio_gpu_pci_driver_init(void)
{
    return pci_register_driver(&virtio_gpu_pci_driver);
}
