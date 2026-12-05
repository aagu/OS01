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
#include <memory/pmm.h>
#include <memory/memory.h>     // Phy_To_Virt, PAGE_4K_SIZE
#include <errno.h>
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
    struct Page *pg = alloc_pages(ZONE_NORMAL_INDEX, 2, 0);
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
