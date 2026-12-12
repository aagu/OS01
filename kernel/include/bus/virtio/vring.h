/* kernel/include/bus/virtio/vring.h — split virtqueue layout and accessors.
 *
 * Architecture neutral: the split-ring layout is defined by the virtio
 * specification, not by the transport that carries it.  The modern
 * virtio-mmio path (kernel/driver/virtio_blk.c, kernel/driver/
 * virtio_net_mmio.c) and the PCI Legacy path (kernel/arch/x86_64/
 * driver/virtio-net.c) share these types; the protocol core
 * (kernel/include/driver/virtio_net_core.h) only ever sees them through
 * a ring view.
 *
 * The accessors below are the only sanctioned way to touch a ring field:
 * they use memcpy so that a volatile ring stays a volatile ring without
 * the compiler tearing or reordering the access.
 */
#ifndef OS01_BUS_VIRTIO_VRING_H
#define OS01_BUS_VIRTIO_VRING_H

#include <stdint.h>
#include <stddef.h>

/* Descriptor flags (virtio 1.x, split virtqueue). */
#define VRING_DESC_F_NEXT  1u
#define VRING_DESC_F_WRITE 2u

/* Available-ring flags. */
#define VRING_AVAIL_F_NO_INTERRUPT 1u

/* Descriptor table entry — 16 bytes. */
struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

/* Available ring — the driver's half. */
struct vring_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
};

/* Used ring element — the device's half. */
struct vring_used_elem {
    uint32_t id;
    uint32_t len;
};

/* Used ring — the device's half. */
struct vring_used {
    uint16_t flags;
    uint16_t idx;
    struct vring_used_elem elem[];
};

_Static_assert(sizeof(struct vring_desc) == 16, "descriptor size");
_Static_assert(sizeof(struct vring_used_elem) == 8, "used element size");
_Static_assert(offsetof(struct vring_avail, ring) == 4, "avail ring offset");
_Static_assert(offsetof(struct vring_used, elem) == 4, "used ring offset");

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

#endif /* OS01_BUS_VIRTIO_VRING_H */
