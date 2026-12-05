#ifndef _ARCH_VIRTIO_MMIO_H
#define _ARCH_VIRTIO_MMIO_H

/*
 * arch/virtio_mmio.h — architecture facade for virtio-mmio discovery
 * and early MMIO window mapping.
 *
 * The virtio-blk driver in kernel/driver/virtio_blk.c is arch-neutral;
 * each architecture (e.g. aarch64 DTB + TTBR1 early map) provides strong
 * overrides for these hooks when it exposes a virtio-mmio bus.
 * Architectures without virtio-mmio fall back to the weak no-op stubs.
 */

#include <stdint.h>
#include <stdbool.h>

/* DTB interrupt trigger flags as they appear in `interrupts` cell 3.
 * 0 means "not known / not usable". */
#define ARCH_VIRTIO_MMIO_TRIGGER_EDGE  1u
#define ARCH_VIRTIO_MMIO_TRIGGER_LEVEL 4u

struct arch_virtio_mmio_slot {
    uint64_t base;
    uint32_t irq;
    uint32_t trigger;      /* ARCH_VIRTIO_MMIO_TRIGGER_*, 0 = unknown */
    bool     dma_coherent; /* slot is declared DMA coherent by the firmware */
    bool     qemu_virt;    /* platform is the QEMU `virt` machine */
};

/* Map the platform's virtio-mmio MMIO window during pre-SMP boot if
 * required by the architecture's direct map.  Idempotent; returns 0 on
 * success or when no early mapping is needed. */
int arch_virtio_mmio_map_early(void);

/* Number of virtio-mmio slots discovered by the platform. */
uint32_t arch_virtio_mmio_slot_count(void);

/* Read slot `index` into `*out`.  Returns 0 on success, -ENOENT if out
 * of range. */
int arch_virtio_mmio_slot_get(uint32_t index,
                              struct arch_virtio_mmio_slot *out);

/* ── Platform interrupt ownership ───────────────────────────────────────
 * The driver asks the platform to own one interrupt line for a slot and
 * hands back a plain callback.  Request succeeds with 0; any negative
 * errno means the caller keeps polling and must NOT call release for that
 * line.  Install and release run serialized on the BSP with local IRQs
 * masked; a non-BSP caller gets -EPERM and changes nothing. */
typedef void (*arch_virtio_mmio_irq_fn)(uint64_t param);

int arch_virtio_mmio_irq_request(const struct arch_virtio_mmio_slot *slot,
                                 arch_virtio_mmio_irq_fn fn, uint64_t param);

/* Release a line this facade owns.  The SPI is masked and the mask is
 * confirmed before the handler is removed; a failure keeps the ownership
 * and returns a negative errno so the caller can retire the instance
 * without freeing memory the device may still reach. */
int arch_virtio_mmio_irq_release(uint32_t intid);

#endif /* _ARCH_VIRTIO_MMIO_H */
