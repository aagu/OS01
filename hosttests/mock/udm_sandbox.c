/* hosttests/mock/udm_sandbox.c — Architecture-neutral UDM Mock PCI/IRQ/DMA Driver Sandbox */
#include "udm_sandbox.h"
#include <arch/pci.h>
#include <bus/pci/pci.h>
#include <bus/pci/msi.h>
#include <device/device.h>
#include <sync/lockdep.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Heap tracking + deterministic OOM fault injection ──────────────── */

struct alloc_hdr {
    uint64_t          magic;
    size_t            size;
    struct alloc_hdr *prev;
    struct alloc_hdr *next;
    __attribute__((aligned(16))) uint8_t data[];
};

static struct alloc_hdr *s_alloc_head = NULL;

#define UDM_ALLOC_MAGIC 0x55444D414C4C4F43ULL /* "UDMALLOC" */

static int64_t  s_live_allocs = 0;
static uint64_t s_total_allocs = 0;
static uint64_t s_total_frees = 0;
static int      s_oom_countdown = -1;

void udm_sandbox_fail_kmalloc_after(int count)
{
    s_oom_countdown = count;
}

void udm_sandbox_clear_kmalloc_fail(void)
{
    s_oom_countdown = -1;
}

void *kmalloc(size_t size)
{
    if (s_oom_countdown >= 0) {
        if (s_oom_countdown == 0) {
            return NULL;
        }
        s_oom_countdown--;
    }
    size_t req = size ? size : 1;
    struct alloc_hdr *h = (struct alloc_hdr *)malloc(sizeof(struct alloc_hdr) + req);
    if (!h) {
        return NULL;
    }
    h->magic = UDM_ALLOC_MAGIC;
    h->size = req;
    h->prev = NULL;
    h->next = s_alloc_head;
    if (s_alloc_head) s_alloc_head->prev = h;
    s_alloc_head = h;
    s_live_allocs++;
    s_total_allocs++;
    return (void *)h->data;
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p) {
        memset(p, 0, size ? size : 1);
    }
    return p;
}

size_t kfree(void *ptr)
{
    if (!ptr) {
        return 0;
    }
    struct alloc_hdr *h = (struct alloc_hdr *)((uint8_t *)ptr - offsetof(struct alloc_hdr, data));
    if (h->magic != UDM_ALLOC_MAGIC) {
        fprintf(stderr, "[udm_sandbox] FATAL: kfree on corrupt/untracked pointer %p\n", ptr);
        abort();
    }
    size_t sz = h->size;
    if (h->prev) h->prev->next = h->next;
    else if (s_alloc_head == h) s_alloc_head = h->next;
    if (h->next) h->next->prev = h->prev;
    h->prev = h->next = NULL;
    h->magic = 0;
    s_live_allocs--;
    s_total_frees++;
    free(h);
    return sz;
}

/* ── Mock DMA / PMM page tracker ────────────────────────────────────── */

static int64_t s_active_dma_pages = 0;

void *udm_sandbox_dma_alloc(size_t pages, uint64_t *out_pa)
{
    if (pages == 0) {
        return NULL;
    }
    void *va = NULL;
    if (posix_memalign(&va, PAGE_SIZE, pages * PAGE_SIZE) != 0 || !va) {
        return NULL;
    }
    memset(va, 0, pages * PAGE_SIZE);
    s_active_dma_pages += (int64_t)pages;
    if (out_pa) {
        *out_pa = (uint64_t)(uintptr_t)va;
    }
    return va;
}

void udm_sandbox_dma_free(void *va, size_t pages)
{
    if (!va || pages == 0) {
        return;
    }
    s_active_dma_pages -= (int64_t)pages;
    free(va);
}

void *pmm_alloc_pages(size_t count)
{
    return udm_sandbox_dma_alloc(count, NULL);
}

void pmm_free_pages(void *addr, size_t count)
{
    udm_sandbox_dma_free(addr, count);
}

uint64_t pmm_alloc_page(void)
{
    uint64_t pa = 0;
    (void)udm_sandbox_dma_alloc(1, &pa);
    return pa;
}

void pmm_free_page(uint64_t pa)
{
    udm_sandbox_dma_free((void *)(uintptr_t)pa, 1);
}

uint64_t alloc_4k_page(void)
{
    return pmm_alloc_page();
}

void free_4k_page(uint64_t phys)
{
    pmm_free_page(phys);
}

void *kheap_alloc_pages(size_t count)
{
    return udm_sandbox_dma_alloc(count, NULL);
}

void kheap_free_pages(void *addr, size_t count)
{
    udm_sandbox_dma_free(addr, count);
}

/* ── Clock & panic & devfs stubs ────────────────────────────────────── */

static uint64_t s_clock_ns = 1000000ULL;
static uint64_t s_clock_step_ns = 100000ULL;

void udm_sandbox_set_clock_step_ns(uint64_t step_ns)
{
    s_clock_step_ns = step_ns;
}

uint64_t arch_clocksource_read_ns(void)
{
    uint64_t v = s_clock_ns;
    s_clock_ns += s_clock_step_ns;
    return v;
}


void kpanic(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    abort();
}

int devfs_register_chrdev(const char *name, void *private_data, const struct devfs_ops *ops)
{
    (void)name; (void)private_data; (void)ops;
    return 0;
}

int devfs_unregister_chrdev(const char *name)
{
    (void)name;
    return 0;
}

struct vfs_node;
void *devfs_get_private(struct vfs_node *node)
{
    (void)node;
    return NULL;
}

/* ── Mock GSI & MSI IRQ controller ──────────────────────────────────── */

struct gsi_slot {
    bool                active;
    arch_gsi_handler_fn handler;
    void               *ctx;
    char                name[32];
};

static struct gsi_slot s_gsis[UDM_SANDBOX_MAX_GSIS];
static int64_t  s_active_gsi_count = 0;
static int64_t  s_active_msi_count = 0;
static uint64_t s_invalid_irq_unreg_count = 0;
static uint64_t s_irq_fire_count = 0;
static uint64_t s_lockdep_violations = 0;
static int64_t  s_active_mmio_maps = 0;
static uint64_t s_total_mmio_maps = 0;
static uint64_t s_total_mmio_unmaps = 0;

static void sandbox_lockdep_cb(const lockdep_violation_t *v)
{
    s_lockdep_violations++;
    fprintf(stderr, "[udm_sandbox] LOCKDEP VIOLATION err=%d held=%s new=%s at %s:%u\n",
            (int)v->err,
            v->held_name ? v->held_name : "?",
            v->new_name ? v->new_name : "?",
            v->file ? v->file : "?",
            v->line);
}

int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn fn,
                          void *ctx, const char *name)
{
    if (gsi >= UDM_SANDBOX_MAX_GSIS || !fn) {
        return -EINVAL;
    }
    if (s_gsis[gsi].active) {
        return -EBUSY;
    }
    s_gsis[gsi].active = true;
    s_gsis[gsi].handler = fn;
    s_gsis[gsi].ctx = ctx;
    snprintf(s_gsis[gsi].name, sizeof(s_gsis[gsi].name), "%s", name ? name : "irq");
    s_active_gsi_count++;
    return 0;
}

int arch_irq_unregister_gsi(uint32_t gsi)
{
    if (gsi >= UDM_SANDBOX_MAX_GSIS || !s_gsis[gsi].active) {
        s_invalid_irq_unreg_count++;
        return -ENOENT;
    }
    memset(&s_gsis[gsi], 0, sizeof(s_gsis[gsi]));
    s_active_gsi_count--;
    return 0;
}

bool udm_sandbox_gsi_is_registered(uint32_t gsi)
{
    if (gsi >= UDM_SANDBOX_MAX_GSIS) {
        return false;
    }
    return s_gsis[gsi].active;
}

int udm_sandbox_fire_gsi(uint32_t gsi)
{
    if (gsi >= UDM_SANDBOX_MAX_GSIS || !s_gsis[gsi].active || !s_gsis[gsi].handler) {
        return -ENOENT;
    }
    s_irq_fire_count++;
    lockdep_irq_enter();
    s_gsis[gsi].handler(gsi, s_gsis[gsi].ctx, NULL);
    lockdep_irq_exit();
    return 0;
}

/* ── Mock PCI devices & backend ─────────────────────────────────────── */

static struct udm_sandbox_pci_dev s_pci_devs[UDM_SANDBOX_MAX_PCI_DEVS];
static uint64_t s_next_bar_phys = 0xE0000000ULL;

struct udm_sandbox_pci_dev *udm_sandbox_pci_find(
    uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn)
{
    for (unsigned i = 0; i < UDM_SANDBOX_MAX_PCI_DEVS; i++) {
        if (s_pci_devs[i].used &&
            s_pci_devs[i].domain == domain &&
            s_pci_devs[i].bus == bus &&
            s_pci_devs[i].slot == slot &&
            s_pci_devs[i].fn == fn) {
            return &s_pci_devs[i];
        }
    }
    return NULL;
}

struct udm_sandbox_pci_dev *udm_sandbox_pci_add_device(
    uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
    uint16_t vendor, uint16_t device_id, uint32_t class_code,
    uint32_t gsi, size_t bar0_size)
{
    for (unsigned i = 0; i < UDM_SANDBOX_MAX_PCI_DEVS; i++) {
        if (!s_pci_devs[i].used) {
            struct udm_sandbox_pci_dev *d = &s_pci_devs[i];
            memset(d, 0, sizeof(*d));
            d->used = true;
            d->domain = domain;
            d->bus = bus;
            d->slot = slot;
            d->fn = fn;
            d->gsi = gsi;
            d->cfg[0] = ((uint32_t)device_id << 16) | vendor;
            d->cfg[2] = (class_code << 8);
            d->cfg[3] = 0; /* Header type 0 */
            d->cfg[15] = 0x0100U; /* Interrupt pin = INTA */
            if (bar0_size > 0) {
                d->bar0_size = bar0_size;
                d->bar0_phys = s_next_bar_phys;
                s_next_bar_phys += (bar0_size + 0xFFFFULL) & ~0xFFFFULL;
                d->bar0_virt = (uint8_t *)calloc(1, bar0_size);
                d->cfg[4] = (uint32_t)(d->bar0_phys & 0xFFFFFFF0U);
            }
            return d;
        }
    }
    return NULL;
}

static int mock_pci_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                           uint16_t offset, uint32_t *val, enum pci_error_scope *scope)
{
    if (scope) *scope = (enum pci_error_scope)0;
    if (!val || (offset & 3U) != 0 || offset >= 256U) {
        return -EINVAL;
    }
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(domain, bus, slot, fn);
    if (!d) {
        *val = 0xFFFFFFFFU;
        return 0;
    }
    *val = d->cfg[offset >> 2];
    return 0;
}

static int mock_pci_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                            uint16_t offset, uint32_t val, enum pci_error_scope *scope)
{
    if (scope) *scope = (enum pci_error_scope)0;
    if ((offset & 3U) != 0 || offset >= 256U) {
        return -EINVAL;
    }
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(domain, bus, slot, fn);
    if (!d) {
        return -ENODEV;
    }
    d->cfg[offset >> 2] = val;
    return 0;
}

static int mock_pci_route_gsi(const struct pci_device *pdev, uint32_t *out_gsi)
{
    if (!pdev || !out_gsi) return -EINVAL;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        pdev->domain, pdev->bus, pdev->slot, pdev->fn);
    if (!d || d->gsi == 0) return -ENOENT;
    if (d->fail_intx_route) return -ENODEV;
    *out_gsi = d->gsi;
    return 0;
}

static int mock_pci_map_mmio(uint16_t domain, uint64_t cpu_phys, uint64_t len, void **out_virt)
{
    (void)domain; (void)len;
    if (!out_virt) return -EINVAL;
    for (unsigned i = 0; i < UDM_SANDBOX_MAX_PCI_DEVS; i++) {
        if (s_pci_devs[i].used && s_pci_devs[i].bar0_virt &&
            cpu_phys >= s_pci_devs[i].bar0_phys &&
            cpu_phys < s_pci_devs[i].bar0_phys + s_pci_devs[i].bar0_size) {
            *out_virt = s_pci_devs[i].bar0_virt + (cpu_phys - s_pci_devs[i].bar0_phys);
            s_active_mmio_maps++;
            s_total_mmio_maps++;
            return 0;
        }
    }
    return -ENOENT;
}

static void mock_pci_unmap_mmio(uint16_t domain, void *virt, uint64_t len)
{
    (void)domain;
    if (!virt || len == 0ULL) return;
    s_active_mmio_maps--;
    s_total_mmio_unmaps++;
}

int arch_mmio_map(uint64_t phys, uint64_t length, void **out_virt)
{
    if (!out_virt || length == 0ULL || phys > UINT64_MAX - length) {
        return -EINVAL;
    }
    *out_virt = NULL;
    void *va = calloc(1, (size_t)length);
    if (!va) {
        return -ENOMEM;
    }
    s_active_mmio_maps++;
    s_total_mmio_maps++;
    *out_virt = va;
    return 0;
}

void arch_mmio_unmap(void *virt, uint64_t length)
{
    if (!virt || length == 0ULL) {
        return;
    }
    s_active_mmio_maps--;
    s_total_mmio_unmaps++;
    free(virt);
}

static int mock_pci_bus_range(uint16_t domain, uint8_t *start_bus, uint8_t *end_bus)
{
    if (domain != 0) return -ENODEV;
    if (start_bus) *start_bus = 0;
    if (end_bus) *end_bus = 0;
    return 0;
}

static uint64_t mock_pci_prepared_bar_size(struct pci_bdf bdf, unsigned int bar_idx, uint64_t base)
{
    (void)base;
    if (bar_idx != 0) return 0;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        bdf.domain, bdf.bus, bdf.slot, bdf.fn);
    return d ? (uint64_t)d->bar0_size : 0;
}

static const struct pci_backend s_sandbox_pci_backend = {
    .read32            = mock_pci_read32,
    .write32           = mock_pci_write32,
    .route_gsi         = mock_pci_route_gsi,
    .map_mmio          = mock_pci_map_mmio,
    .bus_range         = mock_pci_bus_range,
    .prepared_bar_size = mock_pci_prepared_bar_size,
    .unmap_mmio        = mock_pci_unmap_mmio,
};

const struct pci_backend *arch_pci_backend(void)
{
    return &s_sandbox_pci_backend;
}

bool arch_pci_device_ready(const struct pci_device *pdev)
{
    if (!pdev) return false;
    return udm_sandbox_pci_find(pdev->domain, pdev->bus, pdev->slot, pdev->fn) != NULL;
}

/* Mock PCI MSI / INTx APIs */
int pci_alloc_irq_vectors(struct pci_device *pdev, uint16_t min_vecs,
                          uint16_t max_vecs, uint32_t flags)
{
    if (!pdev || min_vecs == 0 || max_vecs == 0) return -EINVAL;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        pdev->domain, pdev->bus, pdev->slot, pdev->fn);
    if (!d || d->fail_msi_alloc) return -ENOSPC;
    enum pci_irq_mode chosen = PCI_IRQ_MODE_NONE;
    if ((flags & PCI_IRQ_FLAG_MSIX) != 0U && !d->fail_msix_alloc) {
        chosen = PCI_IRQ_MODE_MSIX;
    } else if ((flags & PCI_IRQ_FLAG_MSI) != 0U) {
        chosen = PCI_IRQ_MODE_MSI;
    } else {
        return -ENOSPC;
    }
    uint32_t n = max_vecs > UDM_SANDBOX_MAX_MSI_VECS ? UDM_SANDBOX_MAX_MSI_VECS : max_vecs;
    d->msi_enabled = true;
    d->msi_vec_count = n;
    pdev->msi.mode = chosen;
    pdev->msi.nr_vectors = (uint16_t)n;
    return (int)n;
}

void pci_free_irq_vectors(struct pci_device *pdev)
{
    if (!pdev) return;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        pdev->domain, pdev->bus, pdev->slot, pdev->fn);
    if (!d) return;
    d->msi_enabled = false;
    d->msi_vec_count = 0;
    pdev->msi.mode = PCI_IRQ_MODE_NONE;
    pdev->msi.nr_vectors = 0;
}

int pci_irq_request(struct pci_device *pdev, uint16_t vec_idx,
                    pci_irq_handler_fn handler, void *ctx, const char *name)
{
    (void)name;
    if (!pdev || !handler) return -EINVAL;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        pdev->domain, pdev->bus, pdev->slot, pdev->fn);
    if (!d || !d->msi_enabled || vec_idx >= d->msi_vec_count) return -EINVAL;
    if (d->msi_handlers[vec_idx]) return -EBUSY;
    d->msi_handlers[vec_idx] = handler;
    d->msi_ctxs[vec_idx] = ctx;
    s_active_msi_count++;
    return 0;
}

int pci_irq_free(struct pci_device *pdev, uint16_t vec_idx)
{
    if (!pdev) return -EINVAL;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        pdev->domain, pdev->bus, pdev->slot, pdev->fn);
    if (!d || vec_idx >= UDM_SANDBOX_MAX_MSI_VECS || !d->msi_handlers[vec_idx]) {
        s_invalid_irq_unreg_count++;
        return -ENOENT;
    }
    d->msi_handlers[vec_idx] = NULL;
    d->msi_ctxs[vec_idx] = NULL;
    s_active_msi_count--;
    return 0;
}

int pci_irq_vector_info(const struct pci_device *pdev, uint16_t vec_idx,
                        uint32_t *out_arch_irq, struct pci_msi_msg *out_msg)
{
    if (!pdev) return -EINVAL;
    if (out_arch_irq) *out_arch_irq = 64U + vec_idx;
    if (out_msg) memset(out_msg, 0, sizeof(*out_msg));
    return 0;
}

int udm_sandbox_fire_msi(struct pci_device *pdev, uint32_t vec)
{
    if (!pdev || vec >= UDM_SANDBOX_MAX_MSI_VECS) return -EINVAL;
    struct udm_sandbox_pci_dev *d = udm_sandbox_pci_find(
        pdev->domain, pdev->bus, pdev->slot, pdev->fn);
    if (!d || !d->msi_handlers[vec]) return -ENOENT;
    s_irq_fire_count++;
    lockdep_irq_enter();
    d->msi_handlers[vec](64U + vec, d->msi_ctxs[vec], NULL);
    lockdep_irq_exit();
    return 0;
}

/* ── Reset & stats ──────────────────────────────────────────────────── */

void udm_sandbox_reclaim_retained_for_test(void)
{
    while (s_alloc_head) {
        struct alloc_hdr *h = s_alloc_head;
        s_alloc_head = h->next;
        if (s_alloc_head) s_alloc_head->prev = NULL;
        h->prev = h->next = NULL;
        h->magic = 0;
        s_live_allocs--;
        s_total_frees++;
        free(h);
    }
}

void udm_sandbox_teardown(void)
{
    for (unsigned i = 0; i < UDM_SANDBOX_MAX_PCI_DEVS; i++) {
        if (s_pci_devs[i].used && s_pci_devs[i].bar0_virt) {
            free(s_pci_devs[i].bar0_virt);
            s_pci_devs[i].bar0_virt = NULL;
        }
    }
    memset(s_pci_devs, 0, sizeof(s_pci_devs));
}

void udm_sandbox_reset(void)
{
    udm_sandbox_teardown();
    memset(s_gsis, 0, sizeof(s_gsis));
    s_live_allocs = 0;
    s_total_allocs = 0;
    s_total_frees = 0;
    s_oom_countdown = -1;
    s_active_gsi_count = 0;
    s_active_msi_count = 0;
    s_active_dma_pages = 0;
    s_invalid_irq_unreg_count = 0;
    s_irq_fire_count = 0;
    s_lockdep_violations = 0;
    s_active_mmio_maps = 0;
    s_total_mmio_maps = 0;
    s_total_mmio_unmaps = 0;
    s_next_bar_phys = 0xE0000000ULL;
    s_clock_ns = 1000000ULL;
    s_clock_step_ns = 100000ULL;

    lockdep_reset();
    lockdep_set_violation_cb(sandbox_lockdep_cb);

    device_core_reset_for_test();
    (void)device_core_init();
}

void udm_sandbox_get_stats(struct udm_sandbox_stats *out)
{
    if (!out) return;
    out->live_allocs = s_live_allocs;
    out->total_allocs = s_total_allocs;
    out->total_frees = s_total_frees;
    out->active_gsi_count = s_active_gsi_count;
    out->active_msi_count = s_active_msi_count;
    out->active_dma_pages = s_active_dma_pages;
    out->invalid_irq_unreg_count = s_invalid_irq_unreg_count;
    out->irq_fire_count = s_irq_fire_count;
    out->lockdep_violations = s_lockdep_violations;
    out->active_mmio_maps = s_active_mmio_maps;
    out->total_mmio_maps = s_total_mmio_maps;
    out->total_mmio_unmaps = s_total_mmio_unmaps;
}
