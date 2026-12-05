// kernel/arch/aarch64/driver/virtio_mmio_irq.c — BSP GIC SPI ownership for
// the arch-neutral virtio-mmio drivers.
//
// A small INTID -> callback table in front of the generic GIC handler
// registry.  Request and release run on the BSP with local IRQs masked, so
// the table entry and the controller state for one SPI are never touched
// concurrently with a dispatch of the same line.  The SPI is routed to the
// BSP only, so nothing outside this masked window can hold a stale
// dispatch of a line this facade owns.

#include <arch/virtio_mmio.h>
#include <arch/aarch64/gic.h>
#include <arch/irq.h>
#include <percpu/percpu.h>
#include <errno.h>

#define VIRTIO_MMIO_IRQ_SLOTS 8u

struct virtio_mmio_irq_entry {
    uint32_t                intid;
    arch_virtio_mmio_irq_fn fn;     /* NULL marks a free entry */
    uint64_t                param;
};

static struct virtio_mmio_irq_entry s_table[VIRTIO_MMIO_IRQ_SLOTS];

static struct virtio_mmio_irq_entry *entry_find(uint32_t intid)
{
    for (uint32_t i = 0; i < VIRTIO_MMIO_IRQ_SLOTS; i++)
        if (s_table[i].fn && s_table[i].intid == intid)
            return &s_table[i];
    return NULL;
}

static struct virtio_mmio_irq_entry *entry_alloc(void)
{
    for (uint32_t i = 0; i < VIRTIO_MMIO_IRQ_SLOTS; i++)
        if (!s_table[i].fn)
            return &s_table[i];
    return NULL;
}

static void entry_clear(struct virtio_mmio_irq_entry *e)
{
    e->intid = 0;
    e->fn = NULL;
    e->param = 0;
}

/* Generic GIC handler: look the line up in this facade's table and run the
 * driver's callback with the parameter it registered.  No ring work, no
 * memory release and no lock acquisition happens here. */
static void virtio_mmio_trampoline(uint32_t intid, uint64_t param,
                                  pt_regs_t *regs)
{
    (void)param;
    (void)regs;
    struct virtio_mmio_irq_entry *e = entry_find(intid);
    if (e && e->fn)
        e->fn(e->param);
}

int arch_virtio_mmio_irq_request(const struct arch_virtio_mmio_slot *slot,
                                 arch_virtio_mmio_irq_fn fn, uint64_t param)
{
    arch_irq_state_t flags = arch_local_irq_save();
    int rc;

    if (!this_cpu() || cpu_id() != 0u) {
        rc = -EPERM;
        goto out;
    }
    if (!slot || !fn) {
        rc = -EINVAL;
        goto out;
    }
    /* Only the QEMU virt transport is taken over, and only with a trigger
     * mode this controller can program. */
    if (!slot->qemu_virt ||
        (slot->trigger != ARCH_VIRTIO_MMIO_TRIGGER_EDGE &&
         slot->trigger != ARCH_VIRTIO_MMIO_TRIGGER_LEVEL)) {
        rc = -EINVAL;
        goto out;
    }
    uint32_t intid = slot->irq;
    if (intid < GIC_INTID_SPI_FIRST || intid > GIC_INTID_SPI_LAST) {
        rc = -EINVAL;
        goto out;
    }

    struct gic_dev *dev = gic_dev_current();
    if (!dev) {
        rc = -ENODEV;
        goto out;
    }

    struct gic_spi_state saved;
    if (gic_spi_get_state(dev, intid, &saved) != 0) {
        rc = -EINVAL;
        goto out;
    }
    /* The line must be quiet and unowned before this facade takes it. */
    if (saved.enable || saved.active) {
        rc = -EBUSY;
        goto out;
    }
    if (gic_get_handler(intid, NULL) != NULL || entry_find(intid) != NULL) {
        rc = -EBUSY;
        goto out;
    }
    struct virtio_mmio_irq_entry *e = entry_alloc();
    if (!e) {
        rc = -ENOSPC;
        goto out;
    }

    bool want_edge = (slot->trigger == ARCH_VIRTIO_MMIO_TRIGGER_EDGE);
    bool trigger_changed = (saved.edge != want_edge);
    if (trigger_changed && gic_spi_set_edge(dev, intid, want_edge) != 0) {
        rc = -EIO;
        goto out;
    }

    /* The caller keeps the device reset with DRIVER_OK clear, so this is the
     * only point where a stale pending bit may be cleared. */
    gic_clear_pending(dev, intid);

    e->intid = intid;
    e->fn = fn;
    e->param = param;

    int reg = gic_register_handler(intid, virtio_mmio_trampoline, 0,
                                   "virtio-mmio");
    if (reg != 0) {
        entry_clear(e);
        if (trigger_changed)
            (void)gic_spi_set_edge(dev, intid, saved.edge);
        rc = (reg == -2) ? -EBUSY : -EIO;
        goto out;
    }

    /* Route to the BSP and enable; the driver-side ordering guarantees the
     * routing is settled before the enable becomes visible. */
    if (gic_irq_configure_cpu(intid, true, 0x00, 0u) != 0) {
        (void)gic_unregister_handler(intid);
        entry_clear(e);
        if (trigger_changed)
            (void)gic_spi_set_edge(dev, intid, saved.edge);
        rc = -EIO;
        goto out;
    }
    rc = 0;

out:
    arch_local_irq_restore(flags);
    return rc;
}

int arch_virtio_mmio_irq_release(uint32_t intid)
{
    arch_irq_state_t flags = arch_local_irq_save();
    int rc;

    if (!this_cpu() || cpu_id() != 0u) {
        rc = -EPERM;
        goto out;
    }
    struct virtio_mmio_irq_entry *e = entry_find(intid);
    if (!e) {
        rc = -ENOENT;
        goto out;
    }
    struct gic_dev *dev = gic_dev_current();
    if (!dev) {
        rc = -ENODEV;
        goto out;
    }
    /* Only ever unregister the handler this facade installed. */
    if (gic_get_handler(intid, NULL) != virtio_mmio_trampoline) {
        rc = -EIO;
        goto out;
    }
    rc = gic_spi_disable_sync(dev, intid);
    if (rc != 0)
        goto out;   /* keep entry + handler: the caller must retire */
    if (gic_unregister_handler(intid) != 0) {
        rc = -EIO;
        goto out;
    }
    entry_clear(e);
    rc = 0;

out:
    arch_local_irq_restore(flags);
    return rc;
}
