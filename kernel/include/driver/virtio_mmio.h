#ifndef OS01_DRIVER_VIRTIO_MMIO_H
#define OS01_DRIVER_VIRTIO_MMIO_H

/*
 * driver/virtio_mmio.h — shared virtio-mmio transport layer.
 *
 * Mechanical register / ring operations only: no block or network
 * semantics.  Both kernel/driver/virtio_blk.c and
 * kernel/driver/virtio_net_mmio.c build on this; platform discovery,
 * early mapping and GIC SPI ownership stay behind <arch/virtio_mmio.h>.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct Page;
struct virtio_device;
struct arch_virtio_mmio_slot;

/* ── Register map (modern v2 and legacy v1 virtio-mmio) ─────────────── */
#define VMMIO_MAGIC               0x000
#define VMMIO_VERSION             0x004
#define VMMIO_DEVICE_ID           0x008
#define VMMIO_VENDOR_ID           0x00c
#define VMMIO_DEVICE_FEATURES     0x010
#define VMMIO_DEVICE_FEATURES_SEL 0x014
#define VMMIO_DRIVER_FEATURES     0x020
#define VMMIO_DRIVER_FEATURES_SEL 0x024
#define VMMIO_QUEUE_SEL           0x030
#define VMMIO_QUEUE_NUM_MAX       0x034
#define VMMIO_QUEUE_NUM           0x038
#define VMMIO_QUEUE_ALIGN         0x03c   /* legacy */
#define VMMIO_QUEUE_PFN           0x040   /* legacy */
#define VMMIO_QUEUE_READY         0x044
#define VMMIO_QUEUE_NOTIFY        0x050
#define VMMIO_INTERRUPT_STATUS    0x060
#define VMMIO_INTERRUPT_ACK       0x064
#define VMMIO_STATUS              0x070
#define VMMIO_QUEUE_DESC_LOW      0x080
#define VMMIO_QUEUE_DESC_HIGH     0x084
#define VMMIO_QUEUE_AVAIL_LOW     0x090
#define VMMIO_QUEUE_AVAIL_HIGH    0x094
#define VMMIO_QUEUE_USED_LOW      0x0a0
#define VMMIO_QUEUE_USED_HIGH     0x0a4
#define VMMIO_CONFIG_GENERATION   0x0fc
#define VMMIO_CONFIG              0x100
#define VMMIO_REG_SPAN            0x200

/* 'virt' — the transport's magic value. */
#define VIRTIO_MMIO_MAGIC_VALUE   0x74726976u

/* ── Device status bits ─────────────────────────────────────────────── */
#define VIRTIO_S_ACKNOWLEDGE        1u
#define VIRTIO_S_DRIVER             2u
#define VIRTIO_S_DRIVER_OK          4u
#define VIRTIO_S_FEATURES_OK        8u
#define VIRTIO_S_DEVICE_NEEDS_RESET 64u
#define VIRTIO_S_FAILED             128u

/* VIRTIO_F_VERSION_1 is feature bit 32, i.e. bit 0 of feature word 1.
 * Only the high-word mask is exported here: <driver/virtio-net.h> already
 * defines the 64-bit PCI mask of the same name. */
#define VMMIO_F_VERSION_1_WORD 1u

#define VRING_DESC_F_NEXT  1u
#define VRING_DESC_F_WRITE 2u

#define VRING_AVAIL_F_NO_INTERRUPT 1u

/* Interrupt status bits.  The specification requires the driver to ignore
 * undefined bits in InterruptStatus and to never set undefined bits when
 * writing InterruptACK. */
#define VMMIO_ISR_USED_BUFFER   (1u << 0)
#define VMMIO_ISR_CONFIG_CHANGE (1u << 1)
#define VMMIO_ISR_KNOWN_MASK    (VMMIO_ISR_USED_BUFFER | VMMIO_ISR_CONFIG_CHANGE)

struct virtio_mmio_dev {
    volatile uint32_t *regs;      /* Phy_To_Virt(base) */
    uint64_t           base;      /* slot PA (diagnostics) */
    uint32_t           version;   /* 1 or 2 */
    uint32_t           device_id;
};

struct virtio_mmio_ring {
    uint16_t       size;
    uint16_t       last_used_idx;
    volatile void *desc, *avail, *used;
    uint64_t       desc_pa, avail_pa, used_pa;
    struct Page   *legacy_pages;  /* legacy v1 two-page region owner; NULL for modern */
};

uint32_t virtio_mmio_read32(const struct virtio_mmio_dev *d, uint32_t off);
void     virtio_mmio_write32(struct virtio_mmio_dev *d, uint32_t off, uint32_t v);

/* The configuration space is accessed with byte alignment: read the MAC
 * with 8-bit accesses and the link status with a 2-byte aligned read; never
 * cover several fields with one 32-bit read. */
uint8_t  virtio_mmio_read8(const struct virtio_mmio_dev *d, uint32_t off);
uint16_t virtio_mmio_read16(const struct virtio_mmio_dev *d, uint32_t off);
int32_t  virtio_mmio_config_generation(const struct virtio_mmio_dev *d);
void     virtio_mmio_write_status(struct virtio_mmio_dev *d, uint32_t status);
/* Unsigned: status bit 7 (FAILED) would read as a negative int32_t. */
uint32_t virtio_mmio_read_status(const struct virtio_mmio_dev *d);

/* Probe: fill d->regs/base/version/device_id.  Returns false when MAGIC or
 * the wanted device id does not match.  Read-only — an untouched slot needs
 * no reset.  The caller decides whether the version is acceptable. */
bool virtio_mmio_probe(struct virtio_mmio_dev *d, uint64_t base,
                       uint32_t want_device_id);

/* Reset: write status = 0 and then poll it back to 0 within spin_limit
 * reads.  Until it reads back 0 the device may still access published
 * rings and buffers, so the caller must not release DMA memory. */
int virtio_mmio_reset(struct virtio_mmio_dev *d, uint32_t spin_limit);

/* reset, then ACKNOWLEDGE and ACKNOWLEDGE|DRIVER, each read back. */
int virtio_mmio_reset_and_ack(struct virtio_mmio_dev *d, uint32_t spin_limit);

/* Feature negotiation.  want_lo/hi is the desired set, got_lo/hi receives
 * what the device offers (v1 reports a zero high word). */
int  virtio_mmio_negotiate(struct virtio_mmio_dev *d, uint32_t want_lo,
                           uint32_t want_hi, uint32_t *got_lo, uint32_t *got_hi);
void virtio_mmio_set_driver_ok(struct virtio_mmio_dev *d);

/* Largest queue depth the device allows; 0 or UINT32_MAX means unusable. */
int virtio_mmio_queue_limit(struct virtio_mmio_dev *d, uint16_t qidx,
                            uint32_t *out);
/* Allocate and zero the ring pages.  A failed allocation returns only the
 * pages taken so far and leaves the hardware queue unconfigured. */
int  virtio_mmio_ring_alloc(struct virtio_mmio_ring *r, uint16_t size,
                            bool legacy);
void virtio_mmio_ring_free(struct virtio_mmio_ring *r);
/* Publish the ring.  modern confirms QueueReady = 0 first; legacy writes
 * QueuePFN last.  ring_free() does not unpublish a programmed queue. */
int  virtio_mmio_queue_program(struct virtio_mmio_dev *d, uint16_t qidx,
                                struct virtio_mmio_ring *r);
void virtio_mmio_queue_notify(struct virtio_mmio_dev *d, uint16_t qidx);

uint32_t virtio_mmio_irq_status(struct virtio_mmio_dev *d);
/* Masks to VMMIO_ISR_KNOWN_MASK internally; never writes the raw word. */
void     virtio_mmio_irq_ack(struct virtio_mmio_dev *d, uint32_t status);

struct vmmio_vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct vmmio_vring_avail {
    uint16_t flags, idx;
    uint16_t ring[];
};

struct vmmio_vring_used_elem {
    uint32_t id, len;
};

struct vmmio_vring_used {
    uint16_t flags, idx;
    struct vmmio_vring_used_elem elem[];
};

_Static_assert(sizeof(struct vmmio_vring_desc) == 16, "descriptor size");
_Static_assert(sizeof(struct vmmio_vring_used_elem) == 8, "used element size");
_Static_assert(offsetof(struct vmmio_vring_avail, ring) == 4, "avail ring offset");
_Static_assert(offsetof(struct vmmio_vring_used, elem) == 4, "used ring offset");

static inline void vring_store16(volatile void *p, uint16_t v)
{
    __builtin_memcpy((void *)p, &v, sizeof(v));
}

static inline uint16_t vring_load16(const volatile void *p)
{
    uint16_t v;
    __builtin_memcpy(&v, (const void *)p, sizeof(v));
    return v;
}

static inline uint32_t vring_load32(const volatile void *p)
{
    uint32_t v;
    __builtin_memcpy(&v, (const void *)p, sizeof(v));
    return v;
}

static inline uint64_t vring_load64(const volatile void *p)
{
    uint64_t v;
    __builtin_memcpy(&v, (const void *)p, sizeof(v));
    return v;
}

/* UDM VirtIO-MMIO scan & adapter accessors */
int virtio_mmio_scan(uint32_t device_id, const char *name_prefix,
                     uint32_t max_bound);
struct virtio_mmio_dev *virtio_mmio_from_device(struct virtio_device *vdev);
const struct arch_virtio_mmio_slot *
virtio_mmio_slot_from_device(struct virtio_device *vdev);

#endif /* OS01_DRIVER_VIRTIO_MMIO_H */
