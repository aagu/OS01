/* @os01-test
 * id: test_virtio_gpu_pci
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: virtio-gpu-pci
 * scenarios: [display.fb.virtio_gpu_pci]
 */
/*
 * Host tests for the architecture-neutral virtio-gpu-pci 2D driver.
 *
 * Links the real kernel/driver/virtio_gpu_pci.c and the real display
 * coordinator (kernel/driver/fb_state.c) against a fake virtio-pci
 * transport and a fake virtio-gpu device that processes controlq
 * descriptors from the rings the driver publishes.
 *
 * DMA addresses are deliberately translated with a non-zero offset so
 * the fake device proves every descriptor buffer and backing entry was
 * translated before being handed to the device.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <errno.h>
#include <stdlib.h>
#include <test_framework.h>

#include "fb_resolution_runtime.h"
#include <driver/virtio_gpu.h>
#include <driver/fb_backend.h>
#include <driver/fb_state.h>
#include <driver/fb_cache.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <bus/virtio/virtio_pci.h>
#include <bus/virtio/vring.h>
#include <device/device.h>
#include <device/devres.h>
#include <core/printk.h>
#include <memory/pmm.h>
#include <arch/barrier.h>

extern const struct pci_driver virtio_gpu_pci_driver;

/* ── Fake physical memory allocator ─────────────────────────────────── */

#define FAKE_DMA_OFFSET 0x0000100000000000ULL
#define FAKE_PAGE_SLOTS 16
#define FAKE_4K_SLOTS   128

struct fake_page_slot {
    bool used;
    int32_t blocks;
    void *buf;
    struct Page page;
};

static struct fake_page_slot g_pages[FAKE_PAGE_SLOTS];
static void *g_4k_pages[FAKE_4K_SLOTS];
static int g_alloc_pages_calls;
static int g_free_pages_calls;
static int g_free_pages_bad_count;
static int g_alloc_4k_calls;
static int g_free_4k_calls;
static int g_fail_alloc_pages;
static int g_fail_alloc_4k_after = -1;
static int g_fail_dma_translate;

static void *g_devm_ptrs[32];
static int g_devm_count;
static int g_quarantine_calls;

static void fake_free_live_allocations(void)
{
    for (int i = 0; i < FAKE_PAGE_SLOTS; i++) {
        if (g_pages[i].used) {
            free(g_pages[i].buf);
            memset(&g_pages[i], 0, sizeof(g_pages[i]));
        }
    }
    for (int i = 0; i < FAKE_4K_SLOTS; i++) {
        if (g_4k_pages[i]) {
            free(g_4k_pages[i]);
            g_4k_pages[i] = NULL;
        }
    }
    for (int i = 0; i < g_devm_count; i++) {
        free(g_devm_ptrs[i]);
        g_devm_ptrs[i] = NULL;
    }
    g_devm_count = 0;
}

static int fake_live_4k_count(void)
{
    int n = 0;
    for (int i = 0; i < FAKE_4K_SLOTS; i++)
        if (g_4k_pages[i]) n++;
    return n;
}

static int fake_live_page_slots(void)
{
    int n = 0;
    for (int i = 0; i < FAKE_PAGE_SLOTS; i++)
        if (g_pages[i].used) n++;
    return n;
}

struct Page *alloc_pages(int32_t zone_select, uint64_t number, uint64_t page_flags)
{
    (void)zone_select;
    (void)page_flags;
    if (g_fail_alloc_pages || number == 0 || number > 63)
        return NULL;
    for (int i = 0; i < FAKE_PAGE_SLOTS; i++) {
        if (g_pages[i].used)
            continue;
        void *buf = NULL;
        size_t bytes = (size_t)number * PAGE_2M_SIZE;
        if (posix_memalign(&buf, PAGE_2M_SIZE, bytes) != 0 || !buf)
            return NULL;
        memset(buf, 0, bytes);
        memset(&g_pages[i], 0, sizeof(g_pages[i]));
        g_pages[i].used = true;
        g_pages[i].blocks = (int32_t)number;
        g_pages[i].buf = buf;
        g_pages[i].page.phy_address = (uint64_t)(uintptr_t)buf;
        g_alloc_pages_calls++;
        return &g_pages[i].page;
    }
    return NULL;
}

void free_pages(struct Page *page, int32_t number)
{
    if (!page)
        return;
    for (int i = 0; i < FAKE_PAGE_SLOTS; i++) {
        if (&g_pages[i].page != page)
            continue;
        if (!g_pages[i].used) {
            g_free_pages_bad_count++;
            return;
        }
        if (number <= 0 || number != g_pages[i].blocks)
            g_free_pages_bad_count++;
        free(g_pages[i].buf);
        memset(&g_pages[i], 0, sizeof(g_pages[i]));
        g_free_pages_calls++;
        return;
    }
    g_free_pages_bad_count++;
}

uint64_t alloc_4k_page(void)
{
    if (g_fail_alloc_4k_after == 0)
        return 0;
    if (g_fail_alloc_4k_after > 0)
        g_fail_alloc_4k_after--;
    for (int i = 0; i < FAKE_4K_SLOTS; i++) {
        if (g_4k_pages[i])
            continue;
        void *p = NULL;
        if (posix_memalign(&p, PAGE_4K_SIZE, PAGE_4K_SIZE) != 0 || !p)
            return 0;
        memset(p, 0, PAGE_4K_SIZE);
        g_4k_pages[i] = p;
        g_alloc_4k_calls++;
        return (uint64_t)(uintptr_t)p;
    }
    return 0;
}

void free_4k_page(uint64_t phys)
{
    if (!phys)
        return;
    void *p = (void *)(uintptr_t)phys;
    for (int i = 0; i < FAKE_4K_SLOTS; i++) {
        if (g_4k_pages[i] == p) {
            free(p);
            g_4k_pages[i] = NULL;
            g_free_4k_calls++;
            return;
        }
    }
}

int pci_dma_translate(const struct pci_device *pdev, uint64_t cpu_phys,
                      uint64_t size, uint64_t *out_dma_addr)
{
    if (!pdev || !out_dma_addr || size == 0)
        return -EINVAL;
    if (g_fail_dma_translate)
        return -EIO;
    *out_dma_addr = cpu_phys + FAKE_DMA_OFFSET;
    return 0;
}

void *devm_kzalloc(struct device *dev, size_t size)
{
    (void)dev;
    void *p = calloc(1, size);
    if (p && g_devm_count < (int)(sizeof(g_devm_ptrs) / sizeof(g_devm_ptrs[0])))
        g_devm_ptrs[g_devm_count++] = p;
    return p;
}

int devm_quarantine_retain_ptr(struct device *dev, void *ptr)
{
    (void)dev;
    (void)ptr;
    return 0;
}

void device_quarantine(struct device *dev, void *retained_owner)
{
    if (dev) {
        dev->quarantined = true;
        dev->retained_owner = retained_owner;
    }
    g_quarantine_calls++;
}

int pci_register_driver(const struct pci_driver *driver)
{
    (void)driver;
    return 0;
}

void _log_err_impl(const char *fmt, ...)  { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_info_impl(const char *fmt, ...) { (void)fmt; }

/* ── Fake virtio-gpu device ─────────────────────────────────────────── */

#define FAKE_MAX_RES 16

struct fake_res {
    bool used;
    uint32_t id;
    uint32_t w;
    uint32_t h;
    uint64_t bytes;
};

struct fake_gpu {
    /* configuration 0 => defaults */
    bool init_fail;
    bool no_version_1;
    bool reject_features;
    bool fail_queue_enable;
    uint16_t queue_max;
    uint16_t notify_off;
    uint32_t init_w;
    uint32_t init_h;

    /* fault injection */
    uint32_t timeout_cmd;
    uint32_t fail_cmd;
    uint32_t fail_resp;

    /* transport state */
    uint8_t status;
    uint64_t features;
    uint16_t qsize;
    struct vring_desc *desc;
    struct vring_avail *avail;
    struct vring_used *used;
    uint16_t avail_last;

    /* observations */
    int get_display_info_calls;
    int create_2d_calls;
    int attach_calls;
    int set_scanout_calls;
    int unref_calls;
    int transfer_calls;
    int flush_calls;
    int notify_calls;
    int isr_reads;
    int notify_bad_off;
    uint16_t last_notify_off;

    uint32_t create_id;
    uint32_t create_w;
    uint32_t create_h;
    uint32_t create_format;
    uint32_t attach_nr_entries;
    uint32_t attach_reported_nr;
    uint64_t attach_total_len;
    bool attach_dma_ok;
    void *attach_first_host;

    uint32_t scanout_res_id;
    uint32_t scanout_w;
    uint32_t scanout_h;
    uint32_t unref_last_id;

    struct {
        uint32_t x, y, w, h, res_id;
        uint64_t offset;
    } last_xfer, last_flush;

    struct fake_res res[FAKE_MAX_RES];
    int bad_resource_refs;

    /* DISP-1A: cursorq and display event simulation */
    bool disable_cursorq;
    uint16_t cursor_qsize;
    uint16_t cursor_notify_off;
    struct vring_desc *cursor_desc;
    struct vring_avail *cursor_avail;
    struct vring_used *cursor_used;
    uint16_t cursor_avail_last;
    int cursor_update_calls;
    int cursor_move_calls;
    struct virtio_gpu_update_cursor last_cursor;
    bool timeout_cursorq;

    uint32_t events_read;
    uint32_t events_cleared;
};

static struct fake_gpu g_hw;

static void *fake_dma_to_host(uint64_t dma)
{
    if (dma < FAKE_DMA_OFFSET)
        return NULL;
    return (void *)(uintptr_t)(dma - FAKE_DMA_OFFSET);
}

static bool fake_is_live_backing_ptr(const void *host)
{
    for (int i = 0; i < FAKE_PAGE_SLOTS; i++) {
        if (!g_pages[i].used)
            continue;
        uintptr_t start = (uintptr_t)g_pages[i].buf;
        uintptr_t end = start + (uintptr_t)g_pages[i].blocks * PAGE_2M_SIZE;
        uintptr_t p = (uintptr_t)host;
        if (p >= start && p < end)
            return true;
    }
    for (int i = 0; i < FAKE_4K_SLOTS; i++) {
        if (!g_4k_pages[i])
            continue;
        uintptr_t start = (uintptr_t)g_4k_pages[i];
        uintptr_t end = start + PAGE_4K_SIZE;
        uintptr_t p = (uintptr_t)host;
        if (p >= start && p < end)
            return true;
    }
    return false;
}

static struct fake_res *fake_find_res(uint32_t id)
{
    for (int i = 0; i < FAKE_MAX_RES; i++) {
        if (g_hw.res[i].used && g_hw.res[i].id == id)
            return &g_hw.res[i];
    }
    return NULL;
}

static void fake_write_resp(void *resp_host, uint32_t type)
{
    struct virtio_gpu_ctrl_hdr *hdr = (struct virtio_gpu_ctrl_hdr *)resp_host;
    hdr->type = type;
    hdr->flags = 0;
    hdr->fence_id = 0;
    hdr->ctx_id = 0;
}

static void fake_handle_cmd(void *req_host, uint16_t head,
                            void *extra_host, uint32_t extra_len,
                            void *resp_host, uint32_t resp_len)
{
    struct virtio_gpu_ctrl_hdr *hdr = (struct virtio_gpu_ctrl_hdr *)req_host;
    uint32_t type = hdr->type;

    if (g_hw.timeout_cmd != 0 && type == g_hw.timeout_cmd)
        return; /* deliberately never complete: used->idx stays unchanged */

    if (g_hw.fail_cmd != 0 && type == g_hw.fail_cmd) {
        fake_write_resp(resp_host, g_hw.fail_resp ? g_hw.fail_resp
                                                  : VIRTIO_GPU_RESP_ERR_UNSPEC);
        return;
    }

    switch (type) {
    case VIRTIO_GPU_CMD_GET_DISPLAY_INFO: {
        g_hw.get_display_info_calls++;
        struct virtio_gpu_resp_display_info *r =
            (struct virtio_gpu_resp_display_info *)resp_host;
        if (resp_len >= sizeof(*r)) {
            memset(r, 0, sizeof(*r));
            r->hdr.type = VIRTIO_GPU_RESP_OK_DISPLAY_INFO;
            r->pmodes[0].enabled = 1;
            r->pmodes[0].r.width = g_hw.init_w ? g_hw.init_w : VIRTIO_GPU_DEFAULT_WIDTH;
            r->pmodes[0].r.height = g_hw.init_h ? g_hw.init_h : VIRTIO_GPU_DEFAULT_HEIGHT;
            return;
        }
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_ERR_UNSPEC);
        return;
    }
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_2D: {
        g_hw.create_2d_calls++;
        struct virtio_gpu_resource_create_2d *c =
            (struct virtio_gpu_resource_create_2d *)req_host;
        g_hw.create_id = c->resource_id;
        g_hw.create_w = c->width;
        g_hw.create_h = c->height;
        g_hw.create_format = c->format;
        for (int i = 0; i < FAKE_MAX_RES; i++) {
            if (!g_hw.res[i].used) {
                g_hw.res[i].used = true;
                g_hw.res[i].id = c->resource_id;
                g_hw.res[i].w = c->width;
                g_hw.res[i].h = c->height;
                g_hw.res[i].bytes = (uint64_t)c->width * c->height * 4ULL;
                break;
            }
        }
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_OK_NODATA);
        return;
    }
    case VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING: {
        g_hw.attach_calls++;
        struct virtio_gpu_resource_attach_backing *a =
            (struct virtio_gpu_resource_attach_backing *)req_host;
        struct fake_res *res = fake_find_res(a->resource_id);
        g_hw.attach_reported_nr = a->nr_entries;
        if (!res)
            g_hw.bad_resource_refs++;
        if (!extra_host || extra_len != a->nr_entries * sizeof(struct virtio_gpu_mem_entry)) {
            g_hw.attach_dma_ok = false;
        } else {
            struct virtio_gpu_mem_entry *e =
                (struct virtio_gpu_mem_entry *)extra_host;
            uint64_t total = 0;
            bool ok = (a->nr_entries > 0);
            for (uint32_t i = 0; i < a->nr_entries; i++) {
                void *host = fake_dma_to_host(e[i].addr);
                if (!host || e[i].length == 0 ||
                    !fake_is_live_backing_ptr(host))
                    ok = false;
                if (i == 0)
                    g_hw.attach_first_host = host;
                total += e[i].length;
            }
            g_hw.attach_nr_entries = a->nr_entries;
            g_hw.attach_total_len = total;
            g_hw.attach_dma_ok = ok;
            if (res && total < res->bytes)
                g_hw.bad_resource_refs++;
        }
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_OK_NODATA);
        return;
    }
    case VIRTIO_GPU_CMD_SET_SCANOUT: {
        g_hw.set_scanout_calls++;
        struct virtio_gpu_set_scanout *s =
            (struct virtio_gpu_set_scanout *)req_host;
        if (!fake_find_res(s->resource_id))
            g_hw.bad_resource_refs++;
        g_hw.scanout_res_id = s->resource_id;
        g_hw.scanout_w = s->r.width;
        g_hw.scanout_h = s->r.height;
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_OK_NODATA);
        return;
    }
    case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D: {
        g_hw.transfer_calls++;
        struct virtio_gpu_transfer_to_host_2d *t =
            (struct virtio_gpu_transfer_to_host_2d *)req_host;
        if (!fake_find_res(t->resource_id))
            g_hw.bad_resource_refs++;
        g_hw.last_xfer.x = t->r.x;
        g_hw.last_xfer.y = t->r.y;
        g_hw.last_xfer.w = t->r.width;
        g_hw.last_xfer.h = t->r.height;
        g_hw.last_xfer.res_id = t->resource_id;
        g_hw.last_xfer.offset = t->offset;
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_OK_NODATA);
        return;
    }
    case VIRTIO_GPU_CMD_RESOURCE_FLUSH: {
        g_hw.flush_calls++;
        struct virtio_gpu_resource_flush *f =
            (struct virtio_gpu_resource_flush *)req_host;
        if (!fake_find_res(f->resource_id))
            g_hw.bad_resource_refs++;
        g_hw.last_flush.x = f->r.x;
        g_hw.last_flush.y = f->r.y;
        g_hw.last_flush.w = f->r.width;
        g_hw.last_flush.h = f->r.height;
        g_hw.last_flush.res_id = f->resource_id;
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_OK_NODATA);
        return;
    }
    case VIRTIO_GPU_CMD_RESOURCE_UNREF: {
        g_hw.unref_calls++;
        struct virtio_gpu_resource_unref *u =
            (struct virtio_gpu_resource_unref *)req_host;
        g_hw.unref_last_id = u->resource_id;
        struct fake_res *res = fake_find_res(u->resource_id);
        if (res)
            res->used = false;
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_OK_NODATA);
        return;
    }
    default:
        fake_write_resp(resp_host, VIRTIO_GPU_RESP_ERR_UNSPEC);
        return;
    }
}

static void fake_process_queue(void)
{
    if (!g_hw.desc || !g_hw.avail || !g_hw.used || g_hw.qsize == 0)
        return;
    uint16_t idx = vring_load16(&g_hw.avail->idx);
    while (g_hw.avail_last != idx) {
        uint16_t slot = (uint16_t)(g_hw.avail_last % g_hw.qsize);
        uint16_t head = vring_load16(&g_hw.avail->ring[slot]);
        if (head >= g_hw.qsize)
            return;

        volatile struct vring_desc *desc =
            (volatile struct vring_desc *)g_hw.desc;
        void *req_host = fake_dma_to_host(desc[head].addr);
        uint16_t d1 = desc[head].next;
        bool has_extra = (desc[head].flags & VRING_DESC_F_NEXT) != 0 &&
                         d1 < g_hw.qsize &&
                         (desc[d1].flags & VRING_DESC_F_NEXT) != 0;
        uint16_t last = has_extra ? desc[d1].next : d1;
        if (!req_host || last >= g_hw.qsize)
            return;
        void *extra_host = has_extra ? fake_dma_to_host(desc[d1].addr) : NULL;
        uint32_t extra_len = has_extra ? desc[d1].len : 0;
        void *resp_host = fake_dma_to_host(desc[last].addr);
        uint32_t resp_len = desc[last].len;
        if (!resp_host)
            return;

        fake_handle_cmd(req_host, head, extra_host, extra_len, resp_host, resp_len);

        if (g_hw.timeout_cmd != 0 &&
            ((struct virtio_gpu_ctrl_hdr *)req_host)->type == g_hw.timeout_cmd) {
            /* Leave used->idx untouched; the driver must time out. */
            return;
        }

        uint16_t uidx = vring_load16(&g_hw.used->idx);
        struct vring_used_elem *elem = &g_hw.used->elem[uidx % g_hw.qsize];
        elem->id = head;
        elem->len = 0;
        arch_wmb();
        vring_store16(&g_hw.used->idx, (uint16_t)(uidx + 1u));
        g_hw.avail_last = (uint16_t)(g_hw.avail_last + 1u);
    }
}


static void fake_process_cursorq(void)
{
    if (!g_hw.cursor_desc || !g_hw.cursor_avail || !g_hw.cursor_used || g_hw.cursor_qsize == 0)
        return;
    uint16_t idx = vring_load16(&g_hw.cursor_avail->idx);
    while (g_hw.cursor_avail_last != idx) {
        uint16_t slot = (uint16_t)(g_hw.cursor_avail_last % g_hw.cursor_qsize);
        uint16_t head = vring_load16(&g_hw.cursor_avail->ring[slot]);
        if (head >= g_hw.cursor_qsize)
            return;
        volatile struct vring_desc *desc = (volatile struct vring_desc *)g_hw.cursor_desc;
        void *req_host = fake_dma_to_host(desc[head].addr);
        if (!req_host)
            return;
        struct virtio_gpu_update_cursor *c = (struct virtio_gpu_update_cursor *)req_host;
        if (g_hw.timeout_cursorq)
            return;
        g_hw.last_cursor = *c;
        if (c->hdr.type == VIRTIO_GPU_CMD_UPDATE_CURSOR)
            g_hw.cursor_update_calls++;
        else if (c->hdr.type == VIRTIO_GPU_CMD_MOVE_CURSOR)
            g_hw.cursor_move_calls++;

        uint16_t uidx = vring_load16(&g_hw.cursor_used->idx);
        struct vring_used_elem *elem = &g_hw.cursor_used->elem[uidx % g_hw.cursor_qsize];
        elem->id = head;
        elem->len = 0;
        arch_wmb();
        vring_store16(&g_hw.cursor_used->idx, (uint16_t)(uidx + 1u));
        g_hw.cursor_avail_last = (uint16_t)(g_hw.cursor_avail_last + 1u);
    }
}

int virtio_pci_modern_init(struct virtio_pci_modern *vp, struct pci_device *pdev)
{
    if (!vp || !pdev)
        return -EINVAL;
    if (g_hw.init_fail)
        return -ENODEV;
    memset(vp, 0, sizeof(*vp));
    vp->pdev = pdev;
    return 0;
}

void virtio_pci_modern_reset(struct virtio_pci_modern *vp)
{
    (void)vp;
    g_hw.status = 0;
}

uint8_t virtio_pci_modern_get_status(struct virtio_pci_modern *vp)
{
    (void)vp;
    return g_hw.status;
}

void virtio_pci_modern_set_status(struct virtio_pci_modern *vp, uint8_t status)
{
    (void)vp;
    g_hw.status = status;
}

uint64_t virtio_pci_modern_read_features(struct virtio_pci_modern *vp)
{
    (void)vp;
    if (g_hw.no_version_1)
        return 0;
    return VIRTIO_PCI_F_VERSION_1;
}

int virtio_pci_modern_finalize_features(struct virtio_pci_modern *vp, uint64_t features)
{
    (void)vp;
    if (g_hw.reject_features || (features & VIRTIO_PCI_F_VERSION_1) == 0)
        return -ENOTSUP;
    g_hw.features = features;
    g_hw.status |= VIRTIO_PCI_STATUS_FEATURES_OK;
    return 0;
}

int virtio_pci_modern_set_config_msix(struct virtio_pci_modern *vp, uint16_t vec)
{
    (void)vp;
    (void)vec;
    return 0;
}

uint16_t virtio_pci_modern_queue_max_size(struct virtio_pci_modern *vp, uint16_t qidx)
{
    (void)vp;
    if (qidx == VIRTIO_GPU_VQ_CONTROL)
        return g_hw.queue_max;
    if (qidx == VIRTIO_GPU_VQ_CURSOR && !g_hw.disable_cursorq)
        return g_hw.queue_max;
    return 0;
}

int virtio_pci_modern_queue_enable(struct virtio_pci_modern *vp,
                                   uint16_t qidx, uint16_t qsize,
                                   uint64_t desc_pa, uint64_t avail_pa, uint64_t used_pa,
                                   uint16_t msix_vec,
                                   uint16_t *out_notify_off)
{
    (void)vp;
    (void)msix_vec;
    if (g_hw.fail_queue_enable)
        return -EIO;
    if (!desc_pa || !avail_pa || !used_pa || qsize == 0)
        return -EINVAL;
    if (qidx == VIRTIO_GPU_VQ_CONTROL) {
        g_hw.qsize = qsize;
        g_hw.desc = (struct vring_desc *)(uintptr_t)desc_pa;
        g_hw.avail = (struct vring_avail *)(uintptr_t)avail_pa;
        g_hw.used = (struct vring_used *)(uintptr_t)used_pa;
        g_hw.avail_last = 0;
        if (out_notify_off)
            *out_notify_off = g_hw.notify_off;
        return 0;
    }
    if (qidx == VIRTIO_GPU_VQ_CURSOR && !g_hw.disable_cursorq) {
        g_hw.cursor_qsize = qsize;
        g_hw.cursor_desc = (struct vring_desc *)(uintptr_t)desc_pa;
        g_hw.cursor_avail = (struct vring_avail *)(uintptr_t)avail_pa;
        g_hw.cursor_used = (struct vring_used *)(uintptr_t)used_pa;
        g_hw.cursor_avail_last = 0;
        if (out_notify_off)
            *out_notify_off = g_hw.cursor_notify_off;
        return 0;
    }
    return -EIO;
}

void virtio_pci_modern_queue_notify(struct virtio_pci_modern *vp,
                                    uint16_t qidx, uint16_t notify_off)
{
    (void)vp;
    if (qidx == VIRTIO_GPU_VQ_CONTROL) {
        g_hw.notify_calls++;
        g_hw.last_notify_off = notify_off;
        if (notify_off != g_hw.notify_off)
            g_hw.notify_bad_off++;
        fake_process_queue();
        return;
    }
    if (qidx == VIRTIO_GPU_VQ_CURSOR) {
        g_hw.notify_calls++;
        if (notify_off != g_hw.cursor_notify_off)
            g_hw.notify_bad_off++;
        fake_process_cursorq();
    }
}

uint8_t virtio_pci_modern_read_isr(struct virtio_pci_modern *vp)
{
    (void)vp;
    g_hw.isr_reads++;
    return 0;
}

uint32_t virtio_pci_modern_dev_read32(struct virtio_pci_modern *vp, uint32_t offset)
{
    (void)vp;
    if (offset == VIRTIO_GPU_CFG_EVENTS_READ)
        return g_hw.events_read;
    return 0;
}

void virtio_pci_modern_dev_write32(struct virtio_pci_modern *vp, uint32_t offset,
                                   uint32_t val)
{
    (void)vp;
    if (offset == VIRTIO_GPU_CFG_EVENTS_CLEAR) {
        g_hw.events_cleared |= val;
        g_hw.events_read &= ~val;
    }
}

/* ── Test environment helpers ───────────────────────────────────────── */

static uint8_t g_boot_fb[1024 * 768 * 4];

static void fake_env_reset(void)
{
    fake_free_live_allocations();
    memset(&g_hw, 0, sizeof(g_hw));
    g_hw.queue_max = 64;
    g_hw.notify_off = 5;
    g_hw.cursor_notify_off = 6;
    g_hw.init_w = 1024;
    g_hw.init_h = 768;
    g_alloc_pages_calls = 0;
    g_free_pages_calls = 0;
    g_free_pages_bad_count = 0;
    g_alloc_4k_calls = 0;
    g_free_4k_calls = 0;
    g_fail_alloc_pages = 0;
    g_fail_alloc_4k_after = -1;
    g_fail_dma_translate = 0;
    g_quarantine_calls = 0;
}

static void fake_case_teardown(void)
{
    fake_env_reset();
}

static void bootstrap_display(uint32_t w, uint32_t h)
{
    struct fb_info info = {
        .width = w,
        .height = h,
        .stride = w * 4u,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    fb_resolution_runtime_reset();
    fb_bootstrap_state(0x30000000ULL, sizeof(g_boot_fb), &info);
    Pos.XResolution = (int32_t)w;
    Pos.YResolution = (int32_t)h;
    Pos.Phy_addr = (uint32_t *)(uintptr_t)0x30000000ULL;
    fb_publish_initial_mapping((uint32_t *)g_boot_fb, sizeof(g_boot_fb));
}

static int probe_device(struct pci_device *pdev)
{
    memset(pdev, 0, sizeof(*pdev));
    pdev->domain = 0;
    pdev->bus = 0;
    pdev->slot = 2;
    pdev->fn = 0;
    pdev->vendor = VIRTIO_PCI_VENDOR_ID;
    pdev->device = VIRTIO_PCI_DEVICE_ID_GPU;
    return virtio_gpu_pci_driver.probe(pdev, &virtio_gpu_pci_driver.id_table[0]);
}

static void setup_bound_device(struct pci_device *pdev)
{
    fake_env_reset();
    bootstrap_display(1024, 768);
    assert_eq(0, probe_device(pdev));
    assert_true(pdev->driver_data != NULL);
    assert_true(fb_has_backend());
}

/* ── Tests ──────────────────────────────────────────────────────────── */

static void test_protocol_layout_and_clip_math(void)
{
    assert_eq(24, sizeof(struct virtio_gpu_ctrl_hdr));
    assert_eq(16, sizeof(struct virtio_gpu_rect));
    assert_eq(24, sizeof(struct virtio_gpu_display_one));
    assert_eq(408, sizeof(struct virtio_gpu_resp_display_info));
    assert_eq(40, sizeof(struct virtio_gpu_resource_create_2d));
    assert_eq(32, sizeof(struct virtio_gpu_resource_unref));
    assert_eq(16, sizeof(struct virtio_gpu_mem_entry));
    assert_eq(32, sizeof(struct virtio_gpu_resource_attach_backing));
    assert_eq(48, sizeof(struct virtio_gpu_set_scanout));
    assert_eq(56, sizeof(struct virtio_gpu_transfer_to_host_2d));
    assert_eq(48, sizeof(struct virtio_gpu_resource_flush));

    /* Dirty-rect clipping and byte-offset arithmetic used by flush_rect. */
    uint32_t cur_w = 1024, cur_h = 768, stride = cur_w * 4;
    uint32_t x = 900, y = 700, w = 300, h = 200;
    assert_true(x < cur_w && y < cur_h);
    if (w > cur_w - x) w = cur_w - x;
    if (h > cur_h - y) h = cur_h - y;
    assert_eq(124, w);
    assert_eq(68, h);
    uint64_t offset = (uint64_t)y * (uint64_t)stride + (uint64_t)x * 4ULL;
    assert_eq((uint64_t)(700ULL * 4096ULL + 3600ULL), offset);

    /* No backend: flush_rect is a silent no-op. */
    bootstrap_display(1024, 768);
    assert_eq(0, fb_backend_flush_rect(0, 0, 10, 10));
}

static void test_probe_binds_and_flushes(void)
{
    struct pci_device pdev;
    setup_bound_device(&pdev);

    assert_eq(0, g_hw.notify_bad_off);
    assert_eq(1, g_hw.get_display_info_calls);
    /* 2 scanout resources (double-buffered) + 1 64x64 cursor resource */
    assert_eq(3, g_hw.create_2d_calls);
    assert_eq(64, g_hw.create_w);
    assert_eq(64, g_hw.create_h);
    assert_eq(VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM, g_hw.create_format);
    assert_eq(3, g_hw.attach_calls);
    assert_true(g_hw.attach_dma_ok);
    assert_true(g_hw.set_scanout_calls >= 1);
    assert_eq(1u, g_hw.scanout_res_id);
    assert_eq(1024, g_hw.scanout_w);
    assert_eq(768, g_hw.scanout_h);
    assert_eq(1, g_hw.transfer_calls);
    assert_eq(1, g_hw.flush_calls);
    assert_eq(0, g_hw.last_flush.x);
    assert_eq(0, g_hw.last_flush.y);
    assert_eq(1024, g_hw.last_flush.w);
    assert_eq(768, g_hw.last_flush.h);
    assert_eq(1u, g_hw.last_flush.res_id);
    assert_eq(0, g_hw.bad_resource_refs);
    assert_true(g_hw.notify_calls >= 3);
    assert_eq(5, g_hw.last_notify_off);

    /* The coordinator publishes the new mapping and physical base. */
    struct fb_state st;
    assert_eq(0, fb_get_state(&st));
    assert_eq(1024, st.info.width);
    assert_eq(768, st.info.height);
    assert_eq(4096, st.info.stride);
    assert_eq(32, st.info.bpp);
    assert_true(Pos.FB_addr != NULL);
    assert_true(Pos.FB_addr != NULL);
    assert_true((void *)Pos.Phy_addr == (void *)Pos.FB_addr);
    assert_true((void *)Pos.Phy_addr != (void *)(uintptr_t)0x30000000ULL);
    assert_eq(FB_CACHE_POLICY_WRITEBACK, fb_cache_policy_get());

    struct fb_modes_req modes;
    memset(&modes, 0, sizeof(modes));
    assert_eq(0, fb_get_modes(FB_MAX_MODES, &modes));
    assert_eq(10, modes.total);
    assert_eq(10, modes.count);

    /* flush_rect goes through fb_state without display_state_lock held
     * across the call and reaches the virtio-gpu transfer + flush pair. */
    int xfer_before = g_hw.transfer_calls;
    int flush_before = g_hw.flush_calls;
    assert_eq(0, fb_backend_flush_rect(10, 20, 30, 40));
    assert_eq(xfer_before + 1, g_hw.transfer_calls);
    assert_eq(flush_before + 1, g_hw.flush_calls);
    assert_eq(10, g_hw.last_xfer.x);
    assert_eq(20, g_hw.last_xfer.y);
    assert_eq(30, g_hw.last_xfer.w);
    assert_eq(40, g_hw.last_xfer.h);
    assert_eq((uint64_t)20 * 4096ULL + 10ULL * 4ULL, g_hw.last_xfer.offset);
    assert_eq(1u, g_hw.last_xfer.res_id);

    /* Out-of-bounds dirty rects clip; fully outside is a no-op. */
    assert_eq(0, fb_backend_flush_rect(1000, 700, 100, 100));
    assert_eq(24, g_hw.last_xfer.w);
    assert_eq(68, g_hw.last_xfer.h);
    assert_eq((uint64_t)700 * 4096ULL + 1000ULL * 4ULL, g_hw.last_xfer.offset);
    int xfer_after_clip = g_hw.transfer_calls;
    assert_eq(0, fb_backend_flush_rect(1024, 0, 10, 10));
    assert_eq(xfer_after_clip, g_hw.transfer_calls);

    /* Remove releases every page and reports nothing unsafe. */
    virtio_gpu_pci_driver.remove(&pdev);
    assert_true(pdev.driver_data == NULL);
    assert_eq(g_alloc_4k_calls, g_free_4k_calls);
    assert_eq(0, fake_live_4k_count());
    assert_eq(0, fake_live_page_slots());
    assert_eq(g_alloc_pages_calls, g_free_pages_calls);
    assert_eq(0, g_free_pages_bad_count);
}

static void test_mode_switch_and_rollback(void)
{
    struct pci_device pdev;
    setup_bound_device(&pdev);

    uint32_t first_id = 1u;
    void *first_va = (void *)Pos.FB_addr;

    /* Successful switch to 800x600: 2 new resources, 2 old resources unref'd,
     * new full-screen flush issued. */
    struct fb_set_mode_req req = { .width = 800, .height = 600, .bpp = 32 };
    int flush_before = g_hw.flush_calls;
    assert_eq(0, fb_set_mode(&req));
    assert_eq(5, g_hw.create_2d_calls);
    assert_eq(800, g_hw.create_w);
    assert_eq(600, g_hw.create_h);
    assert_eq(5, g_hw.attach_calls);
    assert_eq(2, g_hw.set_scanout_calls);
    assert_eq(2, g_hw.unref_calls);
    assert_eq(flush_before + 1, g_hw.flush_calls);
    assert_eq(2, g_hw.transfer_calls);
    assert_eq(800, g_hw.last_flush.w);
    assert_eq(600, g_hw.last_flush.h);
    assert_true((void *)Pos.FB_addr != first_va);

    struct fb_state st;
    assert_eq(0, fb_get_state(&st));
    assert_eq(800, st.info.width);
    assert_eq(600, st.info.height);
    assert_true(Pos.FB_addr != NULL);
    assert_true((void *)Pos.Phy_addr == (void *)Pos.FB_addr);

    /* Failure to create the new resource: rolled back to 800x600 and the
     * scanout is not touched. */
    int scanout_before = g_hw.set_scanout_calls;
    g_hw.timeout_cmd = 0;
    /* Make resource allocation fail inside the driver. */
    g_fail_alloc_pages = 1;
    struct fb_set_mode_req bad = { .width = 640, .height = 480, .bpp = 32 };
    assert_eq(-EIO, fb_set_mode(&bad));
    g_fail_alloc_pages = 0;
    assert_eq(scanout_before, g_hw.set_scanout_calls);
    assert_eq(0, fb_get_state(&st));
    assert_eq(800, st.info.width);
    assert_eq(600, st.info.height);

    /* Failure after create (scanout rejected by device response): the new
     * resource is removed again and the old scanout/state remains active. */
    uint32_t failed_res_id = 0;
    g_hw.fail_cmd = VIRTIO_GPU_CMD_SET_SCANOUT;
    g_hw.fail_resp = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
    assert_eq(-EIO, fb_set_mode(&bad));
    failed_res_id = g_hw.unref_last_id;
    g_hw.fail_cmd = 0;
    g_hw.fail_resp = 0;
    assert_eq(0, fb_get_state(&st));
    assert_eq(800, st.info.width);
    assert_eq(600, st.info.height);
    assert_true(!pdev.dev.quarantined);
    assert_true(failed_res_id != 0 && failed_res_id != first_id &&
                failed_res_id != g_hw.scanout_res_id);

    /* The backend stays usable after the rejected switch. */
    assert_eq(0, fb_set_mode(&bad));
    assert_eq(0, fb_get_state(&st));
    assert_eq(640, st.info.width);
    assert_eq(480, st.info.height);

    virtio_gpu_pci_driver.remove(&pdev);
    assert_eq(g_alloc_pages_calls, g_free_pages_calls);
    assert_eq(0, g_free_pages_bad_count);
}

static void test_queue_clamp_and_probe_failures(void)
{
    struct pci_device pdev;

    /* Queue size clamp: max 8 -> queue 8. */
    fake_env_reset();
    g_hw.queue_max = 8;
    bootstrap_display(1024, 768);
    assert_eq(0, probe_device(&pdev));
    assert_eq(8, g_hw.qsize);
    virtio_gpu_pci_driver.remove(&pdev);
    assert_eq(g_alloc_4k_calls, g_free_4k_calls);

    /* max 3 cannot hold the 3-descriptor chain -> probe rejected cleanly. */
    fake_env_reset();
    g_hw.queue_max = 3;
    bootstrap_display(1024, 768);
    assert_eq(-ENODEV, probe_device(&pdev));
    assert_true(pdev.driver_data == NULL);
    assert_true(!fb_has_backend());
    assert_eq(VIRTIO_PCI_STATUS_FAILED, g_hw.status);
    assert_eq(0, fake_live_4k_count());
    assert_eq(0, fake_live_page_slots());

    /* Missing VERSION_1 feature. */
    fake_env_reset();
    g_hw.no_version_1 = true;
    bootstrap_display(1024, 768);
    assert_eq(-ENOTSUP, probe_device(&pdev));
    assert_eq(VIRTIO_PCI_STATUS_FAILED, g_hw.status);
    assert_eq(0, fake_live_4k_count());

    /* FEATURES_OK rejected. */
    fake_env_reset();
    g_hw.reject_features = true;
    bootstrap_display(1024, 768);
    assert_eq(-ENOTSUP, probe_device(&pdev));
    assert_eq(VIRTIO_PCI_STATUS_FAILED, g_hw.status);

    /* Queue enable failure frees the ring pages it allocated. */
    fake_env_reset();
    g_hw.fail_queue_enable = true;
    bootstrap_display(1024, 768);
    assert_eq(-EIO, probe_device(&pdev));
    assert_eq(0, fake_live_4k_count());
    assert_eq(g_alloc_4k_calls, g_free_4k_calls);

    /* Allocation failure partway through probe cleans up earlier pages. */
    fake_env_reset();
    g_fail_alloc_4k_after = 4; /* 3 ring pages + cmd buffer, resp fails */
    bootstrap_display(1024, 768);
    assert_eq(-ENOMEM, probe_device(&pdev));
    assert_eq(0, fake_live_4k_count());
    assert_eq(0, fake_live_page_slots());
    assert_eq(g_alloc_4k_calls, g_free_4k_calls);
    assert_eq(0, g_free_pages_bad_count);
}

static void test_timeout_quarantine_retains_dma(void)
{
    struct pci_device pdev;
    setup_bound_device(&pdev);

    int live_4k_before = fake_live_4k_count();
    int live_pages_before = fake_live_page_slots();
    assert_true(live_4k_before > 0);
    assert_true(live_pages_before > 0);

    g_hw.timeout_cmd = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    int notify_before = g_hw.notify_calls;
    int isr_before = g_hw.isr_reads;
    assert_eq(-ETIMEDOUT, fb_backend_flush_rect(0, 0, 16, 16));
    assert_eq(notify_before + 1, g_hw.notify_calls);
    assert_eq(isr_before, g_hw.isr_reads);
    assert_true(pdev.dev.quarantined);
    assert_eq(1, g_quarantine_calls);

    /* Quarantined device: further flushes are no-ops and issue no commands. */
    assert_eq(0, fb_backend_flush_rect(0, 0, 16, 16));
    assert_eq(notify_before + 1, g_hw.notify_calls);
    assert_eq(isr_before, g_hw.isr_reads);

    /* The coordinator refuses further mode switches after quarantine. */
    struct fb_set_mode_req req = { .width = 640, .height = 480, .bpp = 32 };
    assert_eq(-EIO, fb_set_mode(&req));

    /* Removal must not recycle DMA pages the quarantined device may still
     * hold references to. */
    virtio_gpu_pci_driver.remove(&pdev);
    assert_true(pdev.driver_data == NULL);
    assert_eq(live_4k_before, fake_live_4k_count());
    assert_eq(live_pages_before, fake_live_page_slots());
    assert_eq(0, g_free_pages_bad_count);
}


static void test_disp1a_double_buffer_pageflip_and_batch_flush(void)
{
    struct pci_device pdev;
    setup_bound_device(&pdev);

    /* Capabilities advertise all 4 DISP-1A features */
    struct fb_caps caps;
    assert_eq(0, fb_backend_get_caps(&caps));
    assert_eq((uint32_t)(FB_CAP_BATCH_FLUSH | FB_CAP_PAGEFLIP |
                         FB_CAP_HW_CURSOR | FB_CAP_DISPLAY_EVENT),
              caps.flags);
    assert_eq(64u, caps.max_cursor_w);
    assert_eq(64u, caps.max_cursor_h);
    assert_eq(2u, caps.page_count);
    assert_true(fb_backend_can_pageflip(768));
    assert_true(!fb_backend_can_pageflip(600));

    /* Atomic present_page to page 1 (y_off = 768) with 2 dirty rects */
    struct fb_rect rects[2] = {
        { 10, 20, 40, 30 },
        { 100, 200, 50, 60 },
    };
    int xfer_before = g_hw.transfer_calls;
    int flush_before = g_hw.flush_calls;
    int scanout_before = g_hw.set_scanout_calls;

    assert_eq(0, fb_backend_present_page(768, rects, 2));
    assert_eq(xfer_before + 2, g_hw.transfer_calls);
    assert_eq(scanout_before + 1, g_hw.set_scanout_calls);
    assert_eq(flush_before + 2, g_hw.flush_calls);
    /* Page 1 uses res_id = 2 with resource-local offset (y=200, x=100) */
    assert_eq(2u, g_hw.scanout_res_id);
    assert_eq(2u, g_hw.last_xfer.res_id);
    assert_eq((uint64_t)200 * 4096ULL + 100ULL * 4ULL, g_hw.last_xfer.offset);
    assert_eq(2u, g_hw.last_flush.res_id);

    /* Batch flush_rects on page 0 (y_off = 0) does not flip scanout */
    assert_eq(0, fb_backend_flush_rects(0, rects, 2));
    assert_eq(scanout_before + 1, g_hw.set_scanout_calls);
    assert_eq(1u, g_hw.last_xfer.res_id);
    assert_eq(1u, g_hw.last_flush.res_id);

    /* Invalid y_off rejected */
    assert_eq(-EINVAL, fb_backend_present_page(123, rects, 1));
    assert_eq(-EINVAL, fb_backend_flush_rects(123, rects, 1));

    virtio_gpu_pci_driver.remove(&pdev);
    assert_eq(0, fake_live_4k_count());
    assert_eq(0, fake_live_page_slots());
}

static void test_disp1a_hw_cursor_plane(void)
{
    struct pci_device pdev;
    setup_bound_device(&pdev);

    /* Cannot show cursor before image upload */
    assert_eq(-EINVAL, fb_backend_cursor_move(10, 20, true));

    /* Upload 16x16 cursor image -> controlq TRANSFER_TO_HOST_2D on res_id=3 */
    uint32_t img[16 * 16];
    for (int i = 0; i < 16 * 16; i++) img[i] = 0xFFFFFFFFu;
    int xfer_before = g_hw.transfer_calls;
    assert_eq(0, fb_backend_cursor_set_image(16, 16, 2, 3, img));
    assert_eq(xfer_before + 1, g_hw.transfer_calls);
    assert_eq(3u, g_hw.last_xfer.res_id);
    assert_eq(64u, g_hw.last_xfer.w);
    assert_eq(64u, g_hw.last_xfer.h);

    /* First show -> UPDATE_CURSOR with res_id=3, hot_x=2, hot_y=3 */
    assert_eq(0, fb_backend_cursor_move(120, 80, true));
    assert_eq(1, g_hw.cursor_update_calls);
    assert_eq(0, g_hw.cursor_move_calls);
    assert_eq(3u, g_hw.last_cursor.resource_id);
    assert_eq(120u, g_hw.last_cursor.pos.x);
    assert_eq(80u, g_hw.last_cursor.pos.y);
    assert_eq(2u, g_hw.last_cursor.hot_x);
    assert_eq(3u, g_hw.last_cursor.hot_y);

    /* Subsequent visible move -> MOVE_CURSOR (fast path) */
    assert_eq(0, fb_backend_cursor_move(250, 300, true));
    assert_eq(1, g_hw.cursor_update_calls);
    assert_eq(1, g_hw.cursor_move_calls);
    assert_eq(250u, g_hw.last_cursor.pos.x);
    assert_eq(300u, g_hw.last_cursor.pos.y);

    /* Hide -> UPDATE_CURSOR with resource_id=0 */
    assert_eq(0, fb_backend_cursor_move(250, 300, false));
    assert_eq(2, g_hw.cursor_update_calls);
    assert_eq(0u, g_hw.last_cursor.resource_id);

    /* Cursorq timeout quarantines device */
    g_hw.timeout_cursorq = true;
    assert_eq(-ETIMEDOUT, fb_backend_cursor_move(10, 10, true));
    assert_eq(1, g_quarantine_calls);

    virtio_gpu_pci_driver.remove(&pdev);
}

static void test_disp1a_display_event_poll(void)
{
    struct pci_device pdev;
    setup_bound_device(&pdev);

    struct fb_display_event ev;
    assert_eq(0, fb_backend_poll_display_event(&ev));
    assert_eq(0u, ev.changed);
    assert_eq(1024u, ev.preferred_width);
    assert_eq(768u, ev.preferred_height);
    assert_eq(0ULL, ev.event_seq);

    /* Host signals VIRTIO_GPU_EVENT_DISPLAY and advertises 1600x900 */
    g_hw.events_read = VIRTIO_GPU_EVENT_DISPLAY;
    g_hw.init_w = 1600;
    g_hw.init_h = 900;
    int info_before = g_hw.get_display_info_calls;

    assert_eq(0, fb_backend_poll_display_event(&ev));
    assert_eq(1u, ev.changed);
    assert_eq(1600u, ev.preferred_width);
    assert_eq(900u, ev.preferred_height);
    assert_eq(1ULL, ev.event_seq);
    assert_eq(info_before + 1, g_hw.get_display_info_calls);
    assert_eq(VIRTIO_GPU_EVENT_DISPLAY, g_hw.events_cleared);
    assert_eq(0u, g_hw.events_read);

    /* Subsequent poll sees no new event */
    assert_eq(0, fb_backend_poll_display_event(&ev));
    assert_eq(0u, ev.changed);
    assert_eq(1ULL, ev.event_seq);

    virtio_gpu_pci_driver.remove(&pdev);
    assert_eq(0, fake_live_4k_count());
    assert_eq(0, fake_live_page_slots());
}

HOST_CASE(virtio_gpu_pci, test_protocol_layout_and_clip_math,
          NULL, test_protocol_layout_and_clip_math, fake_case_teardown);
HOST_CASE(virtio_gpu_pci, test_probe_binds_and_flushes,
          NULL, test_probe_binds_and_flushes, fake_case_teardown);
HOST_CASE(virtio_gpu_pci, test_mode_switch_and_rollback,
          NULL, test_mode_switch_and_rollback, fake_case_teardown);
HOST_CASE(virtio_gpu_pci, test_queue_clamp_and_probe_failures,
          NULL, test_queue_clamp_and_probe_failures, fake_case_teardown);
HOST_CASE(virtio_gpu_pci, test_timeout_quarantine_retains_dma,
          NULL, test_timeout_quarantine_retains_dma, fake_case_teardown);

HOST_CASE(virtio_gpu_pci, test_disp1a_double_buffer_pageflip_and_batch_flush,
          NULL, test_disp1a_double_buffer_pageflip_and_batch_flush, fake_case_teardown);
HOST_CASE(virtio_gpu_pci, test_disp1a_hw_cursor_plane,
          NULL, test_disp1a_hw_cursor_plane, fake_case_teardown);
HOST_CASE(virtio_gpu_pci, test_disp1a_display_event_poll,
          NULL, test_disp1a_display_event_poll, fake_case_teardown);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
