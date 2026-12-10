// kernel/driver/virtio_mmio.c — shared virtio-mmio transport layer.
//
// Register access, status/feature handshake, ring page allocation, queue
// publication, notify and interrupt acknowledgement for modern (v2) and
// legacy (v1) virtio-mmio.  No block or network semantics live here.
//
// The weak arch facade defaults also live in this translation unit so that
// architectures without a virtio-mmio bus link without extra stubs.

#include <driver/virtio_mmio.h>
#include <arch/virtio_mmio.h>
#include <arch/cpu.h>          // arch_cpu_pause
#include <bus/virtio/virtio.h>
#include <device/device.h>
#include <device/resource.h>
#include <memory/pmm.h>
#include <memory/memory.h>     // Phy_To_Virt, PAGE_4K_SIZE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ── Weak defaults for architectures without virtio-mmio ──────────────────
__attribute__((weak)) int arch_virtio_mmio_map_early(void)
{
    return 0;
}

__attribute__((weak)) uint32_t arch_virtio_mmio_slot_count(void)
{
    return 0;
}

__attribute__((weak)) int arch_virtio_mmio_slot_get(
    uint32_t index, struct arch_virtio_mmio_slot *out)
{
    (void)index;
    (void)out;
    return -ENOENT;
}

__attribute__((weak)) int arch_virtio_mmio_irq_request(
    const struct arch_virtio_mmio_slot *slot, arch_virtio_mmio_irq_fn fn,
    uint64_t param)
{
    (void)slot;
    (void)fn;
    (void)param;
    return -ENOTSUP;
}

__attribute__((weak)) int arch_virtio_mmio_irq_release(uint32_t intid)
{
    (void)intid;
    return -ENOTSUP;
}

// ── Register access ─────────────────────────────────────────────────────
uint32_t virtio_mmio_read32(const struct virtio_mmio_dev *d, uint32_t off)
{
    return d->regs[off / 4u];
}

void virtio_mmio_write32(struct virtio_mmio_dev *d, uint32_t off, uint32_t v)
{
    d->regs[off / 4u] = v;
}

uint8_t virtio_mmio_read8(const struct virtio_mmio_dev *d, uint32_t off)
{
    const volatile uint8_t *p = (const volatile uint8_t *)d->regs;
    return p[off];
}

uint16_t virtio_mmio_read16(const struct virtio_mmio_dev *d, uint32_t off)
{
    const volatile uint16_t *p = (const volatile uint16_t *)d->regs;
    return p[off / 2u];
}

int32_t virtio_mmio_config_generation(const struct virtio_mmio_dev *d)
{
    return (int32_t)virtio_mmio_read32(d, VMMIO_CONFIG_GENERATION);
}

void virtio_mmio_write_status(struct virtio_mmio_dev *d, uint32_t status)
{
    virtio_mmio_write32(d, VMMIO_STATUS, status);
}

uint32_t virtio_mmio_read_status(const struct virtio_mmio_dev *d)
{
    return virtio_mmio_read32(d, VMMIO_STATUS);
}

// ── Probe / reset / status handshake ────────────────────────────────────
bool virtio_mmio_probe(struct virtio_mmio_dev *d, uint64_t base,
                       uint32_t want_device_id)
{
    if (!d)
        return false;
    memset(d, 0, sizeof(*d));
    d->base = base;
    d->regs = (volatile uint32_t *)Phy_To_Virt((void *)(uintptr_t)base);
    if (!d->regs)
        return false;
    uint32_t magic = virtio_mmio_read32(d, VMMIO_MAGIC);
    d->version = virtio_mmio_read32(d, VMMIO_VERSION);
    d->device_id = virtio_mmio_read32(d, VMMIO_DEVICE_ID);
    return magic == VIRTIO_MMIO_MAGIC_VALUE && d->device_id == want_device_id;
}

int virtio_mmio_reset(struct virtio_mmio_dev *d, uint32_t spin_limit)
{
    if (!d)
        return -EINVAL;
    virtio_mmio_write_status(d, 0);
    for (uint32_t i = 0; i < spin_limit; i++) {
        if (virtio_mmio_read_status(d) == 0u)
            return 0;
        arch_cpu_pause();
    }
    return -ETIMEDOUT;
}

/* Write `bits` and require the device to report exactly those bits back,
 * with neither DEVICE_NEEDS_RESET nor FAILED set. */
static int status_expect(struct virtio_mmio_dev *d, uint32_t bits)
{
    virtio_mmio_write_status(d, bits);
    uint32_t st = virtio_mmio_read_status(d);
    if ((st & bits) != bits)
        return -EIO;
    if (st & (VIRTIO_S_DEVICE_NEEDS_RESET | VIRTIO_S_FAILED))
        return -EIO;
    return 0;
}

int virtio_mmio_reset_and_ack(struct virtio_mmio_dev *d, uint32_t spin_limit)
{
    int rc = virtio_mmio_reset(d, spin_limit);
    if (rc)
        return rc;
    rc = status_expect(d, VIRTIO_S_ACKNOWLEDGE);
    if (rc)
        return rc;
    return status_expect(d, VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER);
}

int virtio_mmio_negotiate(struct virtio_mmio_dev *d, uint32_t want_lo,
                          uint32_t want_hi, uint32_t *got_lo, uint32_t *got_hi)
{
    if (!d)
        return -EINVAL;
    if (d->version == 1u) {
        virtio_mmio_write32(d, VMMIO_DEVICE_FEATURES_SEL, 0);
        uint32_t lo = virtio_mmio_read32(d, VMMIO_DEVICE_FEATURES);
        if (got_lo) *got_lo = lo;
        if (got_hi) *got_hi = 0u;
        virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES_SEL, 0);
        virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES, want_lo & lo);
        return 0;
    }
    if (d->version != 2u)
        return -ENOTSUP;

    virtio_mmio_write32(d, VMMIO_DEVICE_FEATURES_SEL, 0);
    uint32_t lo = virtio_mmio_read32(d, VMMIO_DEVICE_FEATURES);
    virtio_mmio_write32(d, VMMIO_DEVICE_FEATURES_SEL, 1);
    uint32_t hi = virtio_mmio_read32(d, VMMIO_DEVICE_FEATURES);
    if (got_lo) *got_lo = lo;
    if (got_hi) *got_hi = hi;
    if (!(hi & VMMIO_F_VERSION_1_WORD))
        return -ENOTSUP;

    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES_SEL, 0);
    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES, want_lo & lo);
    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES_SEL, 1);
    virtio_mmio_write32(d, VMMIO_DRIVER_FEATURES, want_hi & hi);

    virtio_mmio_write_status(d, virtio_mmio_read_status(d) | VIRTIO_S_FEATURES_OK);
    if (!(virtio_mmio_read_status(d) & VIRTIO_S_FEATURES_OK))
        return -EPROTO;
    return 0;
}

void virtio_mmio_set_driver_ok(struct virtio_mmio_dev *d)
{
    virtio_mmio_write_status(d, virtio_mmio_read_status(d) | VIRTIO_S_DRIVER_OK);
}

// ── Queues ──────────────────────────────────────────────────────────────
int virtio_mmio_queue_limit(struct virtio_mmio_dev *d, uint16_t qidx,
                            uint32_t *out)
{
    if (!d || !out)
        return -EINVAL;
    virtio_mmio_write32(d, VMMIO_QUEUE_SEL, qidx);
    uint32_t v = virtio_mmio_read32(d, VMMIO_QUEUE_NUM_MAX);
    if (v == 0u || v == UINT32_MAX)
        return -ENODEV;
    *out = v;
    return 0;
}

int virtio_mmio_ring_alloc(struct virtio_mmio_ring *r, uint16_t size,
                           bool legacy)
{
    if (!r || size == 0u)
        return -EINVAL;
    memset(r, 0, sizeof(*r));

    size_t desc_bytes = (size_t)size * 16u;
    size_t avail_bytes = 4u + 2u * (size_t)size;
    size_t used_bytes = 4u + 8u * (size_t)size;

    if (!legacy) {
        if (desc_bytes > PAGE_4K_SIZE || avail_bytes > PAGE_4K_SIZE ||
            used_bytes > PAGE_4K_SIZE)
            return -EINVAL;
        uint64_t pa[3] = { 0, 0, 0 };
        void *va[3] = { NULL, NULL, NULL };
        for (uint32_t i = 0; i < 3u; i++) {
            pa[i] = alloc_4k_page();
            if (!pa[i])
                goto modern_fail;
            va[i] = Phy_To_Virt((void *)(uintptr_t)pa[i]);
            if (!va[i])
                goto modern_fail;
            memset(va[i], 0, PAGE_4K_SIZE);
        }
        r->size = size;
        r->desc = va[0];  r->desc_pa = pa[0];
        r->avail = va[1]; r->avail_pa = pa[1];
        r->used = va[2];  r->used_pa = pa[2];
        return 0;

    modern_fail:
        for (uint32_t i = 0; i < 3u; i++)
            if (pa[i])
                free_4k_page(pa[i]);
        memset(r, 0, sizeof(*r));
        return -ENOMEM;
    }

    /* legacy: desc + avail share the first page, used starts at the second. */
    size_t avail_off = (desc_bytes + 1u) & ~(size_t)1u;
    if (avail_off + avail_bytes > PAGE_4K_SIZE || used_bytes > PAGE_4K_SIZE)
        return -EINVAL;
    /* ZONE_NORMAL is the selector enum; the *_INDEX globals are zone-array
     * indices whose values track the memory layout (they only matched the
     * enum on the layouts where this driver happened to work). */
    struct Page *pg = alloc_pages(ZONE_NORMAL, 2, 0);
    if (!pg)
        return -ENOMEM;
    uint64_t region_pa = pg[0].phy_address;
    void *region = Phy_To_Virt((void *)(uintptr_t)region_pa);
    if (!region || (region_pa & (PAGE_4K_SIZE - 1u))) {
        free_pages(pg, 2);
        return -ENOMEM;
    }
    memset(region, 0, 2 * PAGE_4K_SIZE);
    r->size = size;
    r->desc = region;
    r->desc_pa = region_pa;
    r->avail = (volatile void *)((uint8_t *)region + avail_off);
    r->avail_pa = region_pa + avail_off;
    r->used = (volatile void *)((uint8_t *)region + PAGE_4K_SIZE);
    r->used_pa = region_pa + PAGE_4K_SIZE;
    r->legacy_pages = pg;
    return 0;
}

void virtio_mmio_ring_free(struct virtio_mmio_ring *r)
{
    if (!r)
        return;
    if (r->legacy_pages) {
        free_pages(r->legacy_pages, 2);
    } else {
        if (r->desc_pa)  free_4k_page(r->desc_pa);
        if (r->avail_pa) free_4k_page(r->avail_pa);
        if (r->used_pa)  free_4k_page(r->used_pa);
    }
    memset(r, 0, sizeof(*r));
}

int virtio_mmio_queue_program(struct virtio_mmio_dev *d, uint16_t qidx,
                               struct virtio_mmio_ring *r)
{
    if (!d || !r || r->size == 0u)
        return -EINVAL;
    virtio_mmio_write32(d, VMMIO_QUEUE_SEL, qidx);
    if (d->version == 1u) {
        virtio_mmio_write32(d, VMMIO_QUEUE_NUM, r->size);
        virtio_mmio_write32(d, VMMIO_QUEUE_ALIGN, PAGE_4K_SIZE);
        virtio_mmio_write32(d, VMMIO_QUEUE_PFN,
                            (uint32_t)(r->desc_pa >> 12));
        return 0;
    }
    if (virtio_mmio_read32(d, VMMIO_QUEUE_READY) != 0u)
        return -EBUSY;
    virtio_mmio_write32(d, VMMIO_QUEUE_NUM, r->size);
    virtio_mmio_write32(d, VMMIO_QUEUE_DESC_LOW,  (uint32_t)(r->desc_pa & 0xffffffffu));
    virtio_mmio_write32(d, VMMIO_QUEUE_DESC_HIGH, (uint32_t)(r->desc_pa >> 32));
    virtio_mmio_write32(d, VMMIO_QUEUE_AVAIL_LOW, (uint32_t)(r->avail_pa & 0xffffffffu));
    virtio_mmio_write32(d, VMMIO_QUEUE_AVAIL_HIGH,(uint32_t)(r->avail_pa >> 32));
    virtio_mmio_write32(d, VMMIO_QUEUE_USED_LOW,  (uint32_t)(r->used_pa & 0xffffffffu));
    virtio_mmio_write32(d, VMMIO_QUEUE_USED_HIGH, (uint32_t)(r->used_pa >> 32));
    virtio_mmio_write32(d, VMMIO_QUEUE_READY, 1u);
    return 0;
}

void virtio_mmio_queue_notify(struct virtio_mmio_dev *d, uint16_t qidx)
{
    virtio_mmio_write32(d, VMMIO_QUEUE_NOTIFY, qidx);
}

// ── Interrupts ──────────────────────────────────────────────────────────
uint32_t virtio_mmio_irq_status(struct virtio_mmio_dev *d)
{
    return virtio_mmio_read32(d, VMMIO_INTERRUPT_STATUS);
}

void virtio_mmio_irq_ack(struct virtio_mmio_dev *d, uint32_t status)
{
    status &= VMMIO_ISR_KNOWN_MASK;
    if (status)
        virtio_mmio_write32(d, VMMIO_INTERRUPT_ACK, status);
}

// ── UDM VirtIO-MMIO transport adapter & scan ────────────────────────────
struct virtio_mmio_adapter {
    struct virtio_device         vdev;
    struct virtio_mmio_dev       mmio;
    struct arch_virtio_mmio_slot slot;
};

static const struct virtio_transport_ops s_virtio_mmio_transport_ops;

static struct virtio_mmio_adapter *mmio_adapter_from_vdev(struct virtio_device *vdev)
{
    if (!vdev || vdev->transport != &s_virtio_mmio_transport_ops || !vdev->transport_priv)
        return NULL;
    return (struct virtio_mmio_adapter *)vdev->transport_priv;
}

static uint64_t vmmio_transport_get_features(struct virtio_device *vdev)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs)
        return 0;
    if (a->mmio.version == 1u) {
        virtio_mmio_write32(&a->mmio, VMMIO_DEVICE_FEATURES_SEL, 0u);
        return (uint64_t)virtio_mmio_read32(&a->mmio, VMMIO_DEVICE_FEATURES);
    }
    if (a->mmio.version != 2u)
        return 0;
    virtio_mmio_write32(&a->mmio, VMMIO_DEVICE_FEATURES_SEL, 0u);
    uint32_t lo = virtio_mmio_read32(&a->mmio, VMMIO_DEVICE_FEATURES);
    virtio_mmio_write32(&a->mmio, VMMIO_DEVICE_FEATURES_SEL, 1u);
    uint32_t hi = virtio_mmio_read32(&a->mmio, VMMIO_DEVICE_FEATURES);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static int vmmio_transport_finalize_features(struct virtio_device *vdev, uint64_t features)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs)
        return -EINVAL;
    if (a->mmio.version == 1u) {
        virtio_mmio_write32(&a->mmio, VMMIO_DRIVER_FEATURES_SEL, 0u);
        virtio_mmio_write32(&a->mmio, VMMIO_DRIVER_FEATURES, (uint32_t)features);
        return 0;
    }
    if (a->mmio.version != 2u)
        return -ENOTSUP;
    virtio_mmio_write32(&a->mmio, VMMIO_DRIVER_FEATURES_SEL, 0u);
    virtio_mmio_write32(&a->mmio, VMMIO_DRIVER_FEATURES, (uint32_t)features);
    virtio_mmio_write32(&a->mmio, VMMIO_DRIVER_FEATURES_SEL, 1u);
    virtio_mmio_write32(&a->mmio, VMMIO_DRIVER_FEATURES, (uint32_t)(features >> 32));
    virtio_mmio_write_status(&a->mmio,
                             virtio_mmio_read_status(&a->mmio) | VIRTIO_S_FEATURES_OK);
    if (!(virtio_mmio_read_status(&a->mmio) & VIRTIO_S_FEATURES_OK))
        return -ENODEV;
    return 0;
}

static uint8_t vmmio_transport_get_status(struct virtio_device *vdev)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs)
        return 0;
    return (uint8_t)virtio_mmio_read_status(&a->mmio);
}

static void vmmio_transport_set_status(struct virtio_device *vdev, uint8_t status)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs)
        return;
    virtio_mmio_write_status(&a->mmio, status);
}

static void vmmio_transport_reset(struct virtio_device *vdev)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs)
        return;
    virtio_mmio_write_status(&a->mmio, 0u);
}

static bool vmmio_config_bounds_ok(uint32_t offset, size_t len)
{
    const size_t cfg_span = (size_t)(VMMIO_REG_SPAN - VMMIO_CONFIG);
    return (size_t)offset <= cfg_span && len <= cfg_span - (size_t)offset;
}

static int vmmio_transport_read_config(struct virtio_device *vdev, uint32_t offset,
                                       void *buf, size_t len)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs || (len > 0u && !buf) || !vmmio_config_bounds_ok(offset, len))
        return -EINVAL;
    const volatile uint8_t *cfg =
        (const volatile uint8_t *)a->mmio.regs + VMMIO_CONFIG + offset;
    uint8_t *dst = (uint8_t *)buf;
    for (size_t i = 0; i < len; i++)
        dst[i] = cfg[i];
    return 0;
}

static int vmmio_transport_write_config(struct virtio_device *vdev, uint32_t offset,
                                        const void *buf, size_t len)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs || (len > 0u && !buf) || !vmmio_config_bounds_ok(offset, len))
        return -EINVAL;
    volatile uint8_t *cfg =
        (volatile uint8_t *)a->mmio.regs + VMMIO_CONFIG + offset;
    const uint8_t *src = (const uint8_t *)buf;
    for (size_t i = 0; i < len; i++)
        cfg[i] = src[i];
    return 0;
}

static int vmmio_transport_notify_queue(struct virtio_device *vdev, uint16_t queue_index)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (!a || !a->mmio.regs)
        return -EINVAL;
    virtio_mmio_queue_notify(&a->mmio, queue_index);
    return 0;
}

static const struct virtio_transport_ops s_virtio_mmio_transport_ops = {
    .get_features      = vmmio_transport_get_features,
    .finalize_features = vmmio_transport_finalize_features,
    .get_status        = vmmio_transport_get_status,
    .set_status        = vmmio_transport_set_status,
    .reset             = vmmio_transport_reset,
    .read_config       = vmmio_transport_read_config,
    .write_config      = vmmio_transport_write_config,
    .notify_queue      = vmmio_transport_notify_queue,
};

struct virtio_mmio_dev *virtio_mmio_from_device(struct virtio_device *vdev)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    return a ? &a->mmio : NULL;
}

const struct arch_virtio_mmio_slot *
virtio_mmio_slot_from_device(struct virtio_device *vdev)
{
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    return a ? &a->slot : NULL;
}

static void vmmio_adapter_release(struct device *dev)
{
    struct virtio_device *vdev = to_virtio_device(dev);
    struct virtio_mmio_adapter *a = mmio_adapter_from_vdev(vdev);
    if (a)
        free(a);
}

int virtio_mmio_scan(uint32_t device_id, const char *name_prefix,
                     uint32_t max_bound)
{
    if (device_id == 0u || device_id == VIRTIO_DEV_ANY ||
        !name_prefix || name_prefix[0] == '\0' || max_bound == 0u)
        return -EINVAL;

    uint32_t count = arch_virtio_mmio_slot_count();
    if (count == 0u)
        return 0;

    int rc = arch_virtio_mmio_map_early();
    if (rc != 0)
        return rc;

    uint32_t bound = 0u;
    for (uint32_t i = 0; i < count && bound < max_bound; i++) {
        struct arch_virtio_mmio_slot slot;
        memset(&slot, 0, sizeof(slot));
        if (arch_virtio_mmio_slot_get(i, &slot) != 0)
            break;

        struct virtio_mmio_dev probe_mmio;
        if (!virtio_mmio_probe(&probe_mmio, slot.base, device_id))
            continue;
        if (probe_mmio.version != 1u && probe_mmio.version != 2u)
            continue;

        char dev_name[sizeof(((struct device *)0)->name)];
        int n = snprintf(dev_name, sizeof(dev_name), "%s%u", name_prefix, bound);
        if (n < 0 || (size_t)n >= sizeof(dev_name))
            return -ENAMETOOLONG;

        struct virtio_mmio_adapter *a =
            (struct virtio_mmio_adapter *)calloc(1, sizeof(*a));
        if (!a)
            return -ENOMEM;

        a->mmio = probe_mmio;
        a->slot = slot;

        device_init(&a->vdev.dev, dev_name, NULL);
        a->vdev.dev.release = vmmio_adapter_release;
        a->vdev.device_id = probe_mmio.device_id;
        a->vdev.vendor_id = virtio_mmio_read32(&a->mmio, VMMIO_VENDOR_ID);
        a->vdev.transport = &s_virtio_mmio_transport_ops;
        a->vdev.transport_priv = a;

        uint32_t mmio_flags = slot.dma_coherent ? RESOURCE_F_DMA_COHERENT : 0u;
        struct resource mmio_res = resource_mmio(slot.base, VMMIO_REG_SPAN,
                                                 mmio_flags, "virtio-mmio");
        rc = device_add_resource(&a->vdev.dev, &mmio_res);
        if (rc != 0) {
            device_put(&a->vdev.dev);
            return rc;
        }

        if (slot.irq != 0u) {
            uint32_t irq_flags = 0u;
            if (slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_EDGE)
                irq_flags |= RESOURCE_F_IRQ_EDGE;
            else if (slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_LEVEL)
                irq_flags |= RESOURCE_F_IRQ_LEVEL;
            struct resource irq_res = resource_irq(slot.irq, irq_flags,
                                                    "virtio-mmio-irq");
            rc = device_add_resource(&a->vdev.dev, &irq_res);
            if (rc != 0) {
                device_put(&a->vdev.dev);
                return rc;
            }
        }

        rc = virtio_device_register(&a->vdev);
        if (rc != 0) {
            device_put(&a->vdev.dev);
            return rc;
        }

        rc = bus_bind_device(&a->vdev.dev);
        if (rc == 0) {
            bound++;
            continue;
        }

        if (rc == DEVICE_UNSAFE || a->vdev.dev.quarantined) {
            void *owner = a->vdev.dev.retained_owner ? a->vdev.dev.retained_owner : a;
            device_quarantine(&a->vdev.dev, owner);
            uint64_t flags = device_registry_lock_irqsave();
            a->vdev.dev.state = DEV_FAILED;
            a->vdev.dev.last_error = DEVICE_UNSAFE;
            device_registry_unlock_irqrestore(flags);
            return DEVICE_UNSAFE;
        }

        virtio_device_unregister(&a->vdev);
        if (rc == -ENOMEM)
            return -ENOMEM;
    }

    return 0;
}
