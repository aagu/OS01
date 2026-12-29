/*
 * kernel/driver/virtio_gpu_pci.c — architecture-neutral Modern VirtIO-GPU
 * PCI (2D) display backend for OS01.
 *
 * Supports x86_64 (QEMU q35) and aarch64 (QEMU virt) via the modern
 * virtio-pci transport and the fb_backend_ops display coordinator contract.
 *
 * DISP-1A acceleration features:
 *  - Double-buffered 2D scanout resources (res_ids[2]) with atomic
 *    TRANSFER_TO_HOST_2D -> SET_SCANOUT -> RESOURCE_FLUSH page-flipping
 *    (automatic single-buffer fallback under memory pressure).
 *  - Batched multi-rectangle dirty-rect flushes (flush_rects).
 *  - Hardware cursor plane on cursorq (virtqueue 1) with 64x64 BGRA8888
 *    backing and synchronous controlq upload prior to cursorq activation.
 *  - Dynamic host display resolution change polling (VIRTIO_GPU_EVENT_DISPLAY).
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
#define VGPU_CURSOR_DIM       64u
#define VGPU_CURSOR_PAGES     4u   /* 64 * 64 * 4 = 16 KiB = 4 x 4 KiB pages */

/* A controlq descriptor chain needs at most 3 entries (req, extra, resp);
 * cursorq uses 1 device-readable descriptor. */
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
 * Backing RAM for one display mode (1 or 2 pages). alloc_pages(ZONE_NORMAL, n)
 * hands out n contiguous 2 MiB granules, so the direct-map VA is linear and
 * both pages are exposed as one contiguous virtual framebuffer mapping of
 * page_bytes * page_count bytes.
 */
struct virtio_gpu_resource {
    uint32_t res_ids[2];
    uint32_t page_count;      /* 1 (single-buffer fallback) or 2 (double-buffered) */
    uint32_t active_page;     /* 0 or 1 */
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint64_t page_bytes;      /* width * height * 4 */
    void    *va;
    uint64_t pa;
    uint64_t size_bytes;      /* page_bytes * page_count */
    struct Page *page;
    uint32_t nr_blocks;
};

struct virtio_gpu_pci_instance {
    struct pci_device *pdev;
    struct virtio_pci_modern vp;
    struct virtio_gpu_vq controlq;
    struct virtio_gpu_vq cursorq;

    /* Pre-allocated 4 KiB DMA buffers for controlq. */
    void    *cmd_va;
    uint64_t cmd_pa;
    uint64_t cmd_dma;
    void    *resp_va;
    uint64_t resp_pa;
    uint64_t resp_dma;
    void    *attach_va;
    uint64_t attach_pa;
    uint64_t attach_dma;

    /* Hardware cursor plane state (protected by cmd_mutex). */
    bool     cursor_available;
    bool     cursor_image_ready;
    bool     cursor_visible;
    uint32_t cursor_res_id;
    int32_t  cursor_x;
    int32_t  cursor_y;
    uint32_t cursor_hot_x;
    uint32_t cursor_hot_y;
    void    *cursor_cmd_va;
    uint64_t cursor_cmd_pa;
    uint64_t cursor_cmd_dma;
    void    *cursor_pix_va[VGPU_CURSOR_PAGES];
    uint64_t cursor_pix_pa[VGPU_CURSOR_PAGES];
    uint64_t cursor_pix_dma[VGPU_CURSOR_PAGES];

    /* Unified mutex serializing controlq, cursorq, resource & event state. */
    mutex_t cmd_mutex;
    bool    quarantined;

    uint32_t next_res_id;
    uint32_t max_width;
    uint32_t max_height;
    uint64_t display_event_seq;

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

static uint32_t vgpu_alloc_res_id_locked(struct virtio_gpu_pci_instance *inst)
{
    inst->next_res_id++;
    if (inst->next_res_id == 0)
        inst->next_res_id = 1;
    return inst->next_res_id;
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

/*
 * Synchronous cursorq submission (single device-readable descriptor, no
 * response buffer per VirtIO 1.2 §5.7.6.10).
 * Caller MUST hold inst->cmd_mutex.
 */
static int vgpu_submit_cursor_locked(struct virtio_gpu_pci_instance *inst,
                                     const struct virtio_gpu_update_cursor *req)
{
    struct virtio_gpu_vq *vq = &inst->cursorq;
    volatile struct vring_desc *desc;
    uint16_t avail_idx;
    uint16_t avail_slot;
    uint16_t used_target;
    uint32_t waited_us = 0;

    if (inst->quarantined)
        return -EIO;
    if (!inst->cursor_available || !req || !inst->cursor_cmd_va)
        return -ENOTSUP;
    if (!vq->desc || !vq->avail || !vq->used || vq->size < 1)
        return -ENODEV;

    memcpy(inst->cursor_cmd_va, req, sizeof(*req));
    arch_wmb();

    desc = (volatile struct vring_desc *)vq->desc;
    desc[0].addr  = inst->cursor_cmd_dma;
    desc[0].len   = (uint32_t)sizeof(*req);
    desc[0].flags = 0;
    desc[0].next  = 0;

    avail_idx  = vring_load16(&vq->avail->idx);
    avail_slot = (uint16_t)(avail_idx % vq->size);
    vring_store16(&vq->avail->ring[avail_slot], 0);
    arch_wmb();
    vring_store16(&vq->avail->idx, (uint16_t)(avail_idx + 1u));
    arch_wmb();

    virtio_pci_modern_queue_notify(&inst->vp, VIRTIO_GPU_VQ_CURSOR,
                                   vq->notify_off);

    used_target = (uint16_t)(vq->last_used_idx + 1u);
    while (vring_load16(&vq->used->idx) != used_target) {
        arch_rmb();
        if (waited_us >= VGPU_CMD_TIMEOUT_US) {
            log_err("virtio-gpu-pci: cursorq timeout (%uus), quarantining device\n",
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

    (void)virtio_pci_modern_read_isr(&inst->vp);
    return 0;
}

static int vgpu_cmd_get_display_info_locked(struct virtio_gpu_pci_instance *inst,
                                            uint32_t *out_w, uint32_t *out_h)
{
    struct virtio_gpu_ctrl_hdr req;
    const struct virtio_gpu_resp_display_info *resp;
    int rc;

    memset(&req, 0, sizeof(req));
    req.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

    /*
     * Read directly from inst->resp_va while holding inst->cmd_mutex so the
     * 408-byte display_info response does not sit on the kernel stack.
     */
    rc = vgpu_submit_cmd_locked(inst, &req, sizeof(req), 0, 0,
                                NULL, (uint32_t)sizeof(*resp));
    if (rc == 0) {
        resp = (const struct virtio_gpu_resp_display_info *)inst->resp_va;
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

static int vgpu_cmd_get_display_info(struct virtio_gpu_pci_instance *inst,
                                     uint32_t *out_w, uint32_t *out_h)
{
    int rc;
    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_cmd_get_display_info_locked(inst, out_w, out_h);
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_cmd_set_scanout_locked(struct virtio_gpu_pci_instance *inst,
                                       uint32_t scanout_id, uint32_t res_id,
                                       uint32_t w, uint32_t h)
{
    struct virtio_gpu_set_scanout req;
    struct virtio_gpu_ctrl_hdr resp;

    memset(&req, 0, sizeof(req));
    req.hdr.type    = VIRTIO_GPU_CMD_SET_SCANOUT;
    req.r.width     = w;
    req.r.height    = h;
    req.scanout_id  = scanout_id;
    req.resource_id = res_id;

    return vgpu_submit_cmd_locked(inst, &req, sizeof(req), 0, 0,
                                  &resp, sizeof(resp));
}

static int vgpu_cmd_set_scanout(struct virtio_gpu_pci_instance *inst,
                                uint32_t scanout_id, uint32_t res_id,
                                uint32_t w, uint32_t h)
{
    int rc;
    mutex_lock(&inst->cmd_mutex);
    rc = vgpu_cmd_set_scanout_locked(inst, scanout_id, res_id, w, h);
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
    res->page_bytes = 0;
    res->page_count = 0;
    res->active_page = 0;
    res->width = 0;
    res->height = 0;
    res->stride = 0;
}

static void vgpu_destroy_resource(struct virtio_gpu_pci_instance *inst,
                                  struct virtio_gpu_resource *res)
{
    if (!res)
        return;
    for (uint32_t i = 0; i < 2; i++) {
        if (res->res_ids[i] != 0) {
            if (!inst->quarantined)
                (void)vgpu_cmd_resource_unref(inst, res->res_ids[i]);
            res->res_ids[i] = 0;
        }
    }
    vgpu_free_resource_backing(inst, res);
}

/*
 * Attach a physically contiguous range [base_pa, base_pa + byte_len) to a 2D
 * resource. Handles arbitrary (non-2MiB-aligned) base_pa by splitting at 2 MiB
 * boundaries and coalescing contiguous DMA segments.
 */
static int vgpu_attach_backing_range(struct virtio_gpu_pci_instance *inst,
                                     uint32_t res_id,
                                     uint64_t base_pa, uint64_t byte_len)
{
    struct virtio_gpu_resource_attach_backing attach_req;
    struct virtio_gpu_ctrl_hdr resp;
    struct virtio_gpu_mem_entry *entries;
    uint32_t max_entries = (uint32_t)(PAGE_4K_SIZE / sizeof(*entries));
    uint32_t nr_entries = 0;
    uint64_t offset = 0;
    int rc;

    mutex_lock(&inst->cmd_mutex);
    entries = (struct virtio_gpu_mem_entry *)inst->attach_va;
    while (offset < byte_len) {
        uint64_t cur_pa = base_pa + offset;
        uint64_t to_boundary = PAGE_2M_SIZE - (cur_pa & (PAGE_2M_SIZE - 1ULL));
        uint64_t chunk = byte_len - offset;
        uint64_t dma = 0;

        if (chunk > to_boundary)
            chunk = to_boundary;

        rc = pci_dma_translate(inst->pdev, cur_pa, chunk, &dma);
        if (rc != 0) {
            mutex_unlock(&inst->cmd_mutex);
            return rc;
        }

        if (nr_entries > 0 &&
            entries[nr_entries - 1].addr <= dma &&
            dma - entries[nr_entries - 1].addr == entries[nr_entries - 1].length &&
            (uint64_t)entries[nr_entries - 1].length + chunk <= UINT32_MAX) {
            entries[nr_entries - 1].length += (uint32_t)chunk;
        } else {
            if (nr_entries >= max_entries) {
                mutex_unlock(&inst->cmd_mutex);
                return -ENOMEM;
            }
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
    attach_req.resource_id = res_id;
    attach_req.nr_entries  = nr_entries;

    rc = vgpu_submit_cmd_locked(inst, &attach_req, sizeof(attach_req),
                                inst->attach_dma,
                                nr_entries * (uint32_t)sizeof(*entries),
                                &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_create_2d_object(struct virtio_gpu_pci_instance *inst,
                                 uint32_t w, uint32_t h, uint32_t format,
                                 uint32_t *out_res_id)
{
    struct virtio_gpu_resource_create_2d create_req;
    struct virtio_gpu_ctrl_hdr resp;
    uint32_t res_id;
    int rc;

    mutex_lock(&inst->cmd_mutex);
    res_id = vgpu_alloc_res_id_locked(inst);

    memset(&create_req, 0, sizeof(create_req));
    create_req.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    create_req.resource_id = res_id;
    create_req.format      = format;
    create_req.width       = w;
    create_req.height      = h;

    rc = vgpu_submit_cmd_locked(inst, &create_req, sizeof(create_req),
                                0, 0, &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    if (rc == 0)
        *out_res_id = res_id;
    return rc;
}

/*
 * Allocate contiguous backing RAM (preferring 2 pages for tear-free
 * double-buffered page-flipping, falling back to 1 page under OOM), create
 * the 2D resource(s), and attach backing ranges.
 */
static int vgpu_create_resource(struct virtio_gpu_pci_instance *inst,
                                uint32_t w, uint32_t h,
                                struct virtio_gpu_resource *out)
{
    uint64_t page_bytes;
    uint32_t blocks_single;
    uint32_t blocks_double;
    uint32_t blocks = 0;
    uint32_t page_count = 0;
    int rc;

    if (!inst || !out)
        return -EINVAL;
    memset(out, 0, sizeof(*out));
    if (w == 0 || h == 0 || w > VIRTIO_GPU_MAX_WIDTH || h > VIRTIO_GPU_MAX_HEIGHT)
        return -EINVAL;

    page_bytes = (uint64_t)w * (uint64_t)h * 4ULL;
    blocks_single = (uint32_t)((page_bytes + PAGE_2M_SIZE - 1ULL) / PAGE_2M_SIZE);
    blocks_double = (uint32_t)((page_bytes * 2ULL + PAGE_2M_SIZE - 1ULL) / PAGE_2M_SIZE);

    if (blocks_single == 0 || blocks_single > VGPU_MAX_BLOCKS)
        return -ENOMEM;

    if (blocks_double <= VGPU_MAX_BLOCKS) {
        out->page = alloc_pages(ZONE_NORMAL, blocks_double, PG_Kernel);
        if (out->page) {
            blocks = blocks_double;
            page_count = 2u;
        }
    }
    if (!out->page) {
        out->page = alloc_pages(ZONE_NORMAL, blocks_single, PG_Kernel);
        if (!out->page)
            return -ENOMEM;
        blocks = blocks_single;
        page_count = 1u;
    }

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

    out->page_bytes  = page_bytes;
    out->page_count  = page_count;
    out->active_page = 0;
    out->size_bytes  = page_bytes * (uint64_t)page_count;
    out->width       = w;
    out->height      = h;
    out->stride      = w * 4u;
    memset(out->va, 0, (size_t)out->size_bytes);

    /* Create and attach page 0 resource. */
    rc = vgpu_create_2d_object(inst, w, h, VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM,
                               &out->res_ids[0]);
    if (rc != 0)
        goto fail_backing;

    rc = vgpu_attach_backing_range(inst, out->res_ids[0], out->pa, page_bytes);
    if (rc != 0)
        goto fail_resource;

    /* Create and attach page 1 resource when double-buffered. */
    if (out->page_count == 2u) {
        rc = vgpu_create_2d_object(inst, w, h, VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM,
                                   &out->res_ids[1]);
        if (rc == 0) {
            rc = vgpu_attach_backing_range(inst, out->res_ids[1],
                                           out->pa + page_bytes, page_bytes);
        }
        if (rc != 0) {
            if (inst->quarantined)
                goto fail_resource;
            /* Degrade cleanly to single-buffered mode if page 1 setup fails. */
            if (out->res_ids[1] != 0) {
                (void)vgpu_cmd_resource_unref(inst, out->res_ids[1]);
                out->res_ids[1] = 0;
            }
            out->page_count = 1u;
            out->size_bytes = page_bytes;
        }
    }

    return 0;

fail_resource:
    vgpu_destroy_resource(inst, out);
    return rc;
fail_backing:
    vgpu_free_resource_backing(inst, out);
    return rc;
}

/* ==================== Hardware cursor lifecycle ==================== */

static void vgpu_release_cursor_resources(struct virtio_gpu_pci_instance *inst)
{
    if (!inst)
        return;
    if (inst->cursor_res_id != 0) {
        if (!inst->quarantined)
            (void)vgpu_cmd_resource_unref(inst, inst->cursor_res_id);
        inst->cursor_res_id = 0;
    }
    if (!inst->quarantined) {
        vgpu_free_dma_page(&inst->cursor_cmd_va, &inst->cursor_cmd_pa,
                           &inst->cursor_cmd_dma);
        for (uint32_t i = 0; i < VGPU_CURSOR_PAGES; i++) {
            vgpu_free_dma_page(&inst->cursor_pix_va[i], &inst->cursor_pix_pa[i],
                               &inst->cursor_pix_dma[i]);
        }
    }
    inst->cursor_available = false;
    inst->cursor_image_ready = false;
    inst->cursor_visible = false;
}

static int vgpu_init_cursor_resource(struct virtio_gpu_pci_instance *inst)
{
    struct virtio_gpu_resource_attach_backing attach_req;
    struct virtio_gpu_ctrl_hdr resp;
    struct virtio_gpu_mem_entry *entries;
    uint32_t nr_entries = 0;
    int rc;

    rc = vgpu_alloc_dma_page(inst, &inst->cursor_cmd_va, &inst->cursor_cmd_pa,
                             &inst->cursor_cmd_dma);
    if (rc != 0)
        return rc;

    for (uint32_t i = 0; i < VGPU_CURSOR_PAGES; i++) {
        rc = vgpu_alloc_dma_page(inst, &inst->cursor_pix_va[i],
                                 &inst->cursor_pix_pa[i],
                                 &inst->cursor_pix_dma[i]);
        if (rc != 0)
            goto fail;
    }

    rc = vgpu_create_2d_object(inst, VGPU_CURSOR_DIM, VGPU_CURSOR_DIM,
                               VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM,
                               &inst->cursor_res_id);
    if (rc != 0)
        goto fail;

    mutex_lock(&inst->cmd_mutex);
    entries = (struct virtio_gpu_mem_entry *)inst->attach_va;
    for (uint32_t i = 0; i < VGPU_CURSOR_PAGES; i++) {
        uint64_t dma = inst->cursor_pix_dma[i];
        if (nr_entries > 0 &&
            entries[nr_entries - 1].addr <= dma &&
            dma - entries[nr_entries - 1].addr == entries[nr_entries - 1].length) {
            entries[nr_entries - 1].length += PAGE_4K_SIZE;
        } else {
            entries[nr_entries].addr    = dma;
            entries[nr_entries].length  = PAGE_4K_SIZE;
            entries[nr_entries].padding = 0;
            nr_entries++;
        }
    }
    arch_wmb();

    memset(&attach_req, 0, sizeof(attach_req));
    attach_req.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    attach_req.resource_id = inst->cursor_res_id;
    attach_req.nr_entries  = nr_entries;

    rc = vgpu_submit_cmd_locked(inst, &attach_req, sizeof(attach_req),
                                inst->attach_dma,
                                nr_entries * (uint32_t)sizeof(*entries),
                                &resp, sizeof(resp));
    mutex_unlock(&inst->cmd_mutex);
    if (rc != 0)
        goto fail;

    inst->cursor_available = true;
    inst->cursor_image_ready = false;
    inst->cursor_visible = false;
    return 0;

fail:
    vgpu_release_cursor_resources(inst);
    return rc;
}

/* ==================== fb_backend_ops implementation ==================== */

static int vgpu_flush_rects_locked(struct virtio_gpu_pci_instance *inst,
                                   uint32_t page_idx,
                                   const struct fb_rect *rects, uint32_t count,
                                   bool do_set_scanout)
{
    struct virtio_gpu_transfer_to_host_2d xfer;
    struct virtio_gpu_resource_flush flush;
    struct virtio_gpu_ctrl_hdr resp;
    struct fb_rect full_rect;
    uint32_t cur_w, cur_h, cur_stride, res_id;
    int rc = 0;

    if (inst->quarantined)
        return -EIO;
    if (page_idx >= inst->active.page_count)
        return -EINVAL;

    cur_w      = inst->active.width;
    cur_h      = inst->active.height;
    cur_stride = inst->active.stride;
    res_id     = inst->active.res_ids[page_idx];

    if (res_id == 0 || cur_w == 0 || cur_h == 0)
        return 0;

    if (!rects || count == 0) {
        full_rect.x = 0;
        full_rect.y = 0;
        full_rect.w = cur_w;
        full_rect.h = cur_h;
        rects = &full_rect;
        count = 1u;
    }

    arch_wmb();

    /* 1. Transfer every non-empty clipped rect using resource-local offset. */
    for (uint32_t i = 0; i < count; i++) {
        uint32_t rx = rects[i].x;
        uint32_t ry = rects[i].y;
        uint32_t rw = rects[i].w;
        uint32_t rh = rects[i].h;
        if (rw == 0 || rh == 0 || rx >= cur_w || ry >= cur_h)
            continue;
        if (rw > cur_w - rx) rw = cur_w - rx;
        if (rh > cur_h - ry) rh = cur_h - ry;

        memset(&xfer, 0, sizeof(xfer));
        xfer.hdr.type    = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
        xfer.r.x         = rx;
        xfer.r.y         = ry;
        xfer.r.width     = rw;
        xfer.r.height    = rh;
        xfer.offset      = (uint64_t)ry * (uint64_t)cur_stride + (uint64_t)rx * 4ULL;
        xfer.resource_id = res_id;

        rc = vgpu_submit_cmd_locked(inst, &xfer, sizeof(xfer), 0, 0,
                                    &resp, sizeof(resp));
        if (rc != 0)
            return rc;
    }

    /* 2. Flip scanout atomically if requested (double-buffered page flip). */
    if (do_set_scanout) {
        rc = vgpu_cmd_set_scanout_locked(inst, 0, res_id, cur_w, cur_h);
        if (rc != 0)
            return rc;
        inst->active.active_page = page_idx;
    }

    /* 3. Flush dirty rects to host display. */
    for (uint32_t i = 0; i < count; i++) {
        uint32_t rx = rects[i].x;
        uint32_t ry = rects[i].y;
        uint32_t rw = rects[i].w;
        uint32_t rh = rects[i].h;
        if (rw == 0 || rh == 0 || rx >= cur_w || ry >= cur_h)
            continue;
        if (rw > cur_w - rx) rw = cur_w - rx;
        if (rh > cur_h - ry) rh = cur_h - ry;

        memset(&flush, 0, sizeof(flush));
        flush.hdr.type    = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
        flush.r.x         = rx;
        flush.r.y         = ry;
        flush.r.width     = rw;
        flush.r.height    = rh;
        flush.resource_id = res_id;

        rc = vgpu_submit_cmd_locked(inst, &flush, sizeof(flush), 0, 0,
                                    &resp, sizeof(resp));
        if (rc != 0)
            return rc;
    }

    return 0;
}

static int vgpu_flush_rect(void *ctx, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    struct fb_rect r = { x, y, w, h };
    int rc;

    if (!inst || w == 0 || h == 0)
        return 0;

    mutex_lock(&inst->cmd_mutex);
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return 0;
    }
    rc = vgpu_flush_rects_locked(inst, inst->active.active_page, &r, 1u, false);
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_flush_rects(void *ctx, uint32_t y_off,
                            const struct fb_rect *rects, uint32_t count)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    uint32_t page_idx;
    int rc;

    if (!inst || !rects || count == 0)
        return -EINVAL;

    mutex_lock(&inst->cmd_mutex);
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return -EIO;
    }
    if (y_off == 0) {
        page_idx = 0;
    } else if (inst->active.page_count >= 2u && y_off == inst->active.height) {
        page_idx = 1u;
    } else {
        mutex_unlock(&inst->cmd_mutex);
        return -EINVAL;
    }

    rc = vgpu_flush_rects_locked(inst, page_idx, rects, count, false);
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static bool vgpu_can_pageflip(void *ctx, uint32_t height)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    bool ok;

    if (!inst || height == 0)
        return false;

    mutex_lock(&inst->cmd_mutex);
    ok = (!inst->quarantined &&
          inst->active.page_count >= 2u &&
          inst->active.res_ids[1] != 0 &&
          inst->active.height == height);
    mutex_unlock(&inst->cmd_mutex);
    return ok;
}

static int vgpu_set_scanout_y_offset(void *ctx, uint16_t y_off)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    uint32_t page_idx;
    int rc;

    if (!inst)
        return -EINVAL;

    mutex_lock(&inst->cmd_mutex);
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return -EIO;
    }
    if (y_off == 0) {
        page_idx = 0;
    } else if (inst->active.page_count >= 2u && y_off == inst->active.height) {
        page_idx = 1u;
    } else {
        mutex_unlock(&inst->cmd_mutex);
        return -EINVAL;
    }

    rc = vgpu_flush_rects_locked(inst, page_idx, NULL, 0, true);
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_present_page(void *ctx, uint16_t y_off,
                             const struct fb_rect *rects, uint32_t count)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    uint32_t page_idx;
    int rc;

    if (!inst)
        return -EINVAL;

    mutex_lock(&inst->cmd_mutex);
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return -EIO;
    }
    if (y_off == 0) {
        page_idx = 0;
    } else if (inst->active.page_count >= 2u && y_off == inst->active.height) {
        page_idx = 1u;
    } else {
        mutex_unlock(&inst->cmd_mutex);
        return -EINVAL;
    }

    rc = vgpu_flush_rects_locked(inst, page_idx, rects, count, true);
    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static uint32_t vgpu_clamp_cursor_coord(int32_t v, uint32_t limit)
{
    if (v <= 0 || limit == 0)
        return 0;
    if ((uint32_t)v >= limit)
        return limit - 1u;
    return (uint32_t)v;
}

static int vgpu_cursor_set_image(void *ctx, uint32_t width, uint32_t height,
                                 uint32_t hot_x, uint32_t hot_y,
                                 const uint32_t *argb_pixels)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    struct virtio_gpu_transfer_to_host_2d xfer;
    struct virtio_gpu_update_cursor cur_req;
    struct virtio_gpu_ctrl_hdr resp;
    int rc;

    if (!inst)
        return -EINVAL;

    mutex_lock(&inst->cmd_mutex);
    if (!inst->cursor_available) {
        mutex_unlock(&inst->cmd_mutex);
        return -ENOTSUP;
    }
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return -EIO;
    }

    /* Hide cursor when width == 0 && height == 0. */
    if (width == 0 && height == 0) {
        inst->cursor_visible = false;
        memset(&cur_req, 0, sizeof(cur_req));
        cur_req.hdr.type       = VIRTIO_GPU_CMD_UPDATE_CURSOR;
        cur_req.pos.scanout_id = 0;
        cur_req.pos.x          = vgpu_clamp_cursor_coord(inst->cursor_x, inst->active.width);
        cur_req.pos.y          = vgpu_clamp_cursor_coord(inst->cursor_y, inst->active.height);
        cur_req.resource_id    = 0;
        rc = vgpu_submit_cursor_locked(inst, &cur_req);
        mutex_unlock(&inst->cmd_mutex);
        return rc;
    }

    if (width == 0 || height == 0 || width > VGPU_CURSOR_DIM || height > VGPU_CURSOR_DIM ||
        hot_x >= width || hot_y >= height || !argb_pixels) {
        mutex_unlock(&inst->cmd_mutex);
        return -EINVAL;
    }

    /* Clear all 4 backing pages (64x64 transparent) and copy rows into 64px stride. */
    for (uint32_t p = 0; p < VGPU_CURSOR_PAGES; p++)
        memset(inst->cursor_pix_va[p], 0, PAGE_4K_SIZE);

    for (uint32_t row = 0; row < height; row++) {
        /* 64 pixels * 4 bytes = 256 bytes/row; 16 rows per 4 KiB page. */
        uint32_t page_idx = row / 16u;
        uint32_t row_in_page = row % 16u;
        uint8_t *dst = (uint8_t *)inst->cursor_pix_va[page_idx] +
                       (size_t)row_in_page * (VGPU_CURSOR_DIM * 4u);
        memcpy(dst, argb_pixels + (size_t)row * width, (size_t)width * 4u);
    }
    arch_wmb();

    /* Synchronously transfer cursor pixels on controlq BEFORE cursorq uses them. */
    memset(&xfer, 0, sizeof(xfer));
    xfer.hdr.type    = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer.r.x         = 0;
    xfer.r.y         = 0;
    xfer.r.width     = VGPU_CURSOR_DIM;
    xfer.r.height    = VGPU_CURSOR_DIM;
    xfer.offset      = 0;
    xfer.resource_id = inst->cursor_res_id;

    rc = vgpu_submit_cmd_locked(inst, &xfer, sizeof(xfer), 0, 0,
                                &resp, sizeof(resp));
    if (rc != 0) {
        mutex_unlock(&inst->cmd_mutex);
        return rc;
    }

    inst->cursor_hot_x = hot_x;
    inst->cursor_hot_y = hot_y;
    inst->cursor_image_ready = true;

    if (inst->cursor_visible) {
        memset(&cur_req, 0, sizeof(cur_req));
        cur_req.hdr.type       = VIRTIO_GPU_CMD_UPDATE_CURSOR;
        cur_req.pos.scanout_id = 0;
        cur_req.pos.x          = vgpu_clamp_cursor_coord(inst->cursor_x, inst->active.width);
        cur_req.pos.y          = vgpu_clamp_cursor_coord(inst->cursor_y, inst->active.height);
        cur_req.resource_id    = inst->cursor_res_id;
        cur_req.hot_x          = hot_x;
        cur_req.hot_y          = hot_y;
        rc = vgpu_submit_cursor_locked(inst, &cur_req);
    }

    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_cursor_move(void *ctx, int32_t x, int32_t y, bool visible)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    struct virtio_gpu_update_cursor cur_req;
    int rc = 0;

    if (!inst)
        return -EINVAL;

    mutex_lock(&inst->cmd_mutex);
    if (!inst->cursor_available) {
        mutex_unlock(&inst->cmd_mutex);
        return -ENOTSUP;
    }
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return -EIO;
    }
    if (visible && !inst->cursor_image_ready) {
        mutex_unlock(&inst->cmd_mutex);
        return -EINVAL;
    }

    inst->cursor_x = x;
    inst->cursor_y = y;

    if (visible != inst->cursor_visible) {
        memset(&cur_req, 0, sizeof(cur_req));
        cur_req.hdr.type       = VIRTIO_GPU_CMD_UPDATE_CURSOR;
        cur_req.pos.scanout_id = 0;
        cur_req.pos.x          = vgpu_clamp_cursor_coord(x, inst->active.width);
        cur_req.pos.y          = vgpu_clamp_cursor_coord(y, inst->active.height);
        cur_req.resource_id    = visible ? inst->cursor_res_id : 0;
        cur_req.hot_x          = visible ? inst->cursor_hot_x : 0;
        cur_req.hot_y          = visible ? inst->cursor_hot_y : 0;
        rc = vgpu_submit_cursor_locked(inst, &cur_req);
        if (rc == 0)
            inst->cursor_visible = visible;
    } else if (visible) {
        memset(&cur_req, 0, sizeof(cur_req));
        cur_req.hdr.type       = VIRTIO_GPU_CMD_MOVE_CURSOR;
        cur_req.pos.scanout_id = 0;
        cur_req.pos.x          = vgpu_clamp_cursor_coord(x, inst->active.width);
        cur_req.pos.y          = vgpu_clamp_cursor_coord(y, inst->active.height);
        cur_req.resource_id    = inst->cursor_res_id;
        cur_req.hot_x          = inst->cursor_hot_x;
        cur_req.hot_y          = inst->cursor_hot_y;
        rc = vgpu_submit_cursor_locked(inst, &cur_req);
    }

    mutex_unlock(&inst->cmd_mutex);
    return rc;
}

static int vgpu_poll_display_event(void *ctx, struct fb_display_event *out)
{
    struct virtio_gpu_pci_instance *inst = (struct virtio_gpu_pci_instance *)ctx;
    uint32_t events;
    uint32_t pref_w = 0, pref_h = 0;
    int rc = 0;

    if (!inst || !out)
        return -EINVAL;

    memset(out, 0, sizeof(*out));

    mutex_lock(&inst->cmd_mutex);
    if (inst->quarantined) {
        mutex_unlock(&inst->cmd_mutex);
        return -EIO;
    }

    events = virtio_pci_modern_dev_read32(&inst->vp, VIRTIO_GPU_CFG_EVENTS_READ);
    if ((events & VIRTIO_GPU_EVENT_DISPLAY) != 0u) {
        virtio_pci_modern_dev_write32(&inst->vp, VIRTIO_GPU_CFG_EVENTS_CLEAR,
                                      VIRTIO_GPU_EVENT_DISPLAY);
        rc = vgpu_cmd_get_display_info_locked(inst, &pref_w, &pref_h);
        if (rc == 0) {
            inst->display_event_seq++;
            out->changed = 1u;
            out->preferred_width = pref_w;
            out->preferred_height = pref_h;
            out->event_seq = inst->display_event_seq;
        }
    } else {
        out->changed = 0u;
        out->preferred_width = inst->active.width;
        out->preferred_height = inst->active.height;
        out->event_seq = inst->display_event_seq;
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

    rc = vgpu_cmd_set_scanout(inst, 0, next_res.res_ids[0], target->width, target->height);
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
    uint32_t active_id = 0;
    uint32_t active_w = 0;
    uint32_t active_h = 0;

    if (!inst)
        return;

    if (committed) {
        memset(&retired, 0, sizeof(retired));
        mutex_lock(&inst->cmd_mutex);
        if (inst->pending_valid) {
            retired = inst->active;
            have_retired = (retired.res_ids[0] != 0 || retired.res_ids[1] != 0);
            inst->active = inst->pending;
            inst->pending_valid = false;
            memset(&inst->pending, 0, sizeof(inst->pending));
        }
        active_id = inst->active.res_ids[inst->active.active_page];
        active_w  = inst->active.width;
        active_h  = inst->active.height;
        mutex_unlock(&inst->cmd_mutex);

        if (have_retired)
            vgpu_destroy_resource(inst, &retired);
        if (!inst->quarantined && active_id != 0)
            (void)vgpu_flush_rect(inst, 0, 0, active_w, active_h);
    } else {
        memset(&dropped, 0, sizeof(dropped));
        mutex_lock(&inst->cmd_mutex);
        if (inst->pending_valid) {
            dropped = inst->pending;
            have_dropped = (dropped.res_ids[0] != 0 || dropped.res_ids[1] != 0);
            inst->pending_valid = false;
            memset(&inst->pending, 0, sizeof(inst->pending));
        }
        active_id = inst->active.res_ids[inst->active.active_page];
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
    .name                 = "virtio-gpu-pci",
    .filter_modes         = vgpu_filter_modes,
    .apply_mode           = vgpu_apply_mode,
    .post_commit          = vgpu_post_commit,
    .can_pageflip         = vgpu_can_pageflip,
    .set_scanout_y_offset = vgpu_set_scanout_y_offset,
    .flush_rect           = vgpu_flush_rect,
    .flush_rects          = vgpu_flush_rects,
    .present_page         = vgpu_present_page,
    .cursor_set_image     = vgpu_cursor_set_image,
    .cursor_move          = vgpu_cursor_move,
    .poll_display_event   = vgpu_poll_display_event,
};

/* ==================== PCI driver lifecycle ==================== */

static int vgpu_setup_queue(struct virtio_gpu_pci_instance *inst,
                            uint16_t qidx, struct virtio_gpu_vq *vq)
{
    uint64_t desc_pa = 0, avail_pa = 0, used_pa = 0;
    void *desc_va = NULL, *avail_va = NULL, *used_va = NULL;
    uint16_t qsize;
    int rc;

    qsize = vgpu_clamp_qsize(virtio_pci_modern_queue_max_size(&inst->vp, qidx));
    if (qsize == 0)
        return -ENODEV;

    desc_va  = vgpu_alloc_4k_page(&desc_pa);
    avail_va = vgpu_alloc_4k_page(&avail_pa);
    used_va  = vgpu_alloc_4k_page(&used_pa);
    if (!desc_va || !avail_va || !used_va) {
        rc = -ENOMEM;
        goto fail;
    }

    vq->size     = qsize;
    vq->desc     = (struct vring_desc *)desc_va;
    vq->avail    = (struct vring_avail *)avail_va;
    vq->used     = (struct vring_used *)used_va;
    vq->desc_pa  = desc_pa;
    vq->avail_pa = avail_pa;
    vq->used_pa  = used_pa;

    rc = virtio_pci_modern_queue_enable(&inst->vp, qidx,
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

static void vgpu_release_queue(struct virtio_gpu_pci_instance *inst,
                               struct virtio_gpu_vq *vq)
{
    if (inst->quarantined || !vq)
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
    bool cursorq_ready = false;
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

    rc = vgpu_setup_queue(inst, VIRTIO_GPU_VQ_CONTROL, &inst->controlq);
    if (rc != 0)
        goto fail_status;

    /* Optional cursorq (virtqueue 1) for hardware cursor plane. */
    if (vgpu_setup_queue(inst, VIRTIO_GPU_VQ_CURSOR, &inst->cursorq) == 0)
        cursorq_ready = true;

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

    /* Initialize optional hardware cursor backing & 2D resource. */
    if (cursorq_ready) {
        if (vgpu_init_cursor_resource(inst) != 0) {
            if (inst->quarantined) {
                rc = -EIO;
                goto fail_device;
            }
            vgpu_release_queue(inst, &inst->cursorq);
            cursorq_ready = false;
        }
    }

    bool bootstrapped_fb = false;
    rc = fb_transition_begin(true);
    if (rc == -EAGAIN) {
        /* No UEFI GOP framebuffer was present at boot (e.g. aarch64 QEMU with
         * -device virtio-gpu-pci); bootstrap fb_state from our initial scanout. */
        struct fb_info init_info;
        memset(&init_info, 0, sizeof(init_info));
        init_info.width  = init_w;
        init_info.height = init_h;
        init_info.stride = init_w * 4u;
        init_info.bpp    = 32u;
        init_info.format = FB_FORMAT_RGB32;

        uint64_t pos_flags = spin_lock_irqsave(&Pos.lock);
        Pos.Phy_addr    = (uint32_t *)(uintptr_t)inst->active.pa;
        Pos.FB_addr     = (uint32_t *)inst->active.va;
        Pos.FB_length   = inst->active.size_bytes;
        Pos.XResolution = (int32_t)init_w;
        Pos.YResolution = (int32_t)init_h;
        Pos.XPosition   = 0;
        Pos.YPosition   = 0;
        spin_unlock_irqrestore(&Pos.lock, pos_flags);

        fb_bootstrap_state(inst->active.pa, inst->active.size_bytes, &init_info);
        fb_publish_initial_mapping((uint32_t *)inst->active.va, inst->active.size_bytes);
        bootstrapped_fb = true;
        rc = 0;
    } else if (rc != 0) {
        vgpu_release_cursor_resources(inst);
        vgpu_free_resource_backing(inst, &inst->active);
        goto fail_device;
    }

    rc = vgpu_cmd_set_scanout(inst, 0, inst->active.res_ids[0], init_w, init_h);
    if (rc == 0) {
        /* Bring the initial (zeroed) frame up before publishing the backend. */
        rc = vgpu_flush_rect(inst, 0, 0, init_w, init_h);
    }
    if (rc == 0) {
        fb_cache_policy_t old_policy = fb_cache_policy_get();
        memset(&caps, 0, sizeof(caps));
        caps.vram_bytes = (uint64_t)inst->max_width * (uint64_t)inst->max_height * 4ULL * 2ULL;
        caps.max_width  = inst->max_width;
        caps.max_height = inst->max_height;
        caps.max_bpp    = 32u;
        caps.flags      = FB_BACKEND_FLAG_DYNAMIC_REMAP |
                          FB_BACKEND_FLAG_BATCH_FLUSH |
                          FB_BACKEND_FLAG_DISPLAY_EVENT;
        if (inst->active.page_count >= 2u)
            caps.flags |= FB_BACKEND_FLAG_PAGEFLIP;
        if (inst->cursor_available)
            caps.flags |= FB_BACKEND_FLAG_HW_CURSOR;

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
    if (!bootstrapped_fb)
        fb_transition_end();
    if (rc != 0) {
        vgpu_release_cursor_resources(inst);
        vgpu_destroy_resource(inst, &inst->active);
        goto fail_device;
    }

    printk_fb_shadow_prepare();
    pdev->driver_data = inst;

    log_info("virtio-gpu-pci: bound %ux%u pages=%u hw_cursor=%u controlq=%u cursorq=%u\n",
             init_w, init_h, inst->active.page_count,
             inst->cursor_available ? 1u : 0u,
             inst->controlq.size, inst->cursorq.size);
    return 0;

fail_device:
    if (!inst->quarantined)
        virtio_pci_modern_reset(&inst->vp);
    vgpu_release_cursor_resources(inst);
    vgpu_free_resource_backing(inst, &inst->active);
    /* fall through */
fail_buffers:
    vgpu_release_buffers(inst);
fail_queue:
    vgpu_release_queue(inst, &inst->cursorq);
    vgpu_release_queue(inst, &inst->controlq);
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

    vgpu_release_cursor_resources(inst);
    vgpu_free_resource_backing(inst, &inst->active);
    if (inst->pending_valid) {
        vgpu_free_resource_backing(inst, &inst->pending);
        memset(&inst->pending, 0, sizeof(inst->pending));
        inst->pending_valid = false;
    }
    vgpu_release_buffers(inst);
    vgpu_release_queue(inst, &inst->cursorq);
    vgpu_release_queue(inst, &inst->controlq);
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
