// kernel/driver/virtio_net_mmio.c — virtio-net over modern virtio-mmio.
//
// The protocol lives in the shared, architecture neutral core
// (kernel/driver/virtio_net_core.c).  This file owns the MMIO side only:
// slot discovery, the reset/ack and feature handshake, the ring
// allocation and publication, interrupt ownership through the arch
// facade, and the teardown rules that decide whether the DMA memory may
// go back.
//
// Teardown order: close the data-plane gate -> release the owned
// interrupt -> bounded reset confirmed by a status read of zero -> return
// the packet pages and the rings.  A step that cannot be confirmed
// retires the instance and keeps everything the device might still reach.

#include <driver/virtio_net_mmio.h>
#include <arch/virtio_mmio.h>
#include <arch/barrier.h>
#include <percpu/percpu.h>
#include <device/device.h>    // DEVICE_UNSAFE
#include <subsys/subsys.h>
#include <log/log.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

// ── Instance tracking ──────────────────────────────────────────────────
// The table holds instances that are probing, registered or retired; a
// retired entry keeps its base so the same slot is never probed again.
static struct virtio_net_mmio_instance *s_instances[VIRTIO_NET_MMIO_MAX_DEVS];
static uint32_t s_dev_count;

// ── Protocol profile ───────────────────────────────────────────────────
// The MMIO differences from the PCI Legacy path are expressed here; the
// core never branches on the transport name.
static const struct virtio_net_profile virtio_net_mmio_profile = {
    .header_size            = VIRTIO_NET_MMIO_HDR_SIZE,   /* 12 */
    .rx_payload_max         = VIRTIO_NET_MMIO_MAX_FRAME,  /* 1600 */
    .poll_limit             = VIRTIO_NET_MMIO_POLL_BATCH, /* 16 */
    .tx_reserved            = 0,                          /* every slot is usable */
    .rx_num_buffers         = true,                       /* the 12-byte header carries it */
    .poll_returns_delivered = true,                       /* poll returns the delivered count */
    .poll_after_xmit        = false,
    .report_irq_count       = true,                       /* netstat attribution */
};

static uint16_t pick_qsize(uint32_t num_max)
{
    uint32_t size = VIRTIO_NET_MMIO_VQ_SIZE;
    while (size > num_max && size > 1u)
        size >>= 1;
    if (size < VIRTIO_NET_MMIO_MIN_QSIZE || size > num_max)
        return 0;
    return (uint16_t)size;
}

static uint32_t retained_pages(const struct virtio_net_mmio_instance *inst)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < VIRTIO_NET_CORE_MAX_QUEUE; i++) {
        if (inst->core.rx_buf_pa[i]) n++;
        if (inst->core.tx_buf_pa[i]) n++;
    }
    if (inst->rx.desc_pa)  n++;
    if (inst->rx.avail_pa) n++;
    if (inst->rx.used_pa)  n++;
    if (inst->tx.desc_pa)  n++;
    if (inst->tx.avail_pa) n++;
    if (inst->tx.used_pa)  n++;
    return n;
}

// ── Transport callbacks ────────────────────────────────────────────────
static int mmio_alloc_queue(void *ctx, uint16_t index,
                            struct virtio_net_ring_view *out)
{
    struct virtio_net_mmio_instance *inst = ctx;
    struct virtio_mmio_ring *ring = (index == VIRTIO_NET_CORE_RX_QUEUE)
                                    ? &inst->rx : &inst->tx;

    uint32_t num_max = 0;
    int rc = virtio_mmio_queue_limit(&inst->dev, index, &num_max);
    if (rc != 0)
        return rc;
    uint16_t size = pick_qsize(num_max);
    if (size == 0u)
        return -ENODEV;

    rc = virtio_mmio_ring_alloc(ring, size, false);
    if (rc != 0)
        return rc;

    out->desc  = (volatile struct vring_desc *)ring->desc;
    out->avail = (volatile struct vring_avail *)ring->avail;
    out->used  = (volatile struct vring_used *)ring->used;
    out->size  = ring->size;

    if (index == VIRTIO_NET_CORE_RX_QUEUE)
        inst->rx_qsize = size;
    else
        inst->tx_qsize = size;
    return 0;
}

static int mmio_publish_queue(void *ctx, uint16_t index)
{
    struct virtio_net_mmio_instance *inst = ctx;
    struct virtio_mmio_ring *ring = (index == VIRTIO_NET_CORE_RX_QUEUE)
                                    ? &inst->rx : &inst->tx;
    if (ring->size == 0u)
        return -EIO;
    return virtio_mmio_queue_program(&inst->dev, index, ring);
}

static void mmio_free_queue(void *ctx, uint16_t index)
{
    struct virtio_net_mmio_instance *inst = ctx;
    /* Safe on a slot that was never allocated: ring_free() of a zeroed
     * ring releases nothing. */
    if (index == VIRTIO_NET_CORE_RX_QUEUE) {
        virtio_mmio_ring_free(&inst->rx);
        inst->rx_qsize = 0;
    } else {
        virtio_mmio_ring_free(&inst->tx);
        inst->tx_qsize = 0;
    }
}

static void mmio_notify_queue(void *ctx, uint16_t index)
{
    struct virtio_net_mmio_instance *inst = ctx;
    virtio_mmio_queue_notify(&inst->dev, index);
}

static bool mmio_ack_irq(void *ctx)
{
    struct virtio_net_mmio_instance *inst = ctx;
    uint32_t st    = virtio_mmio_irq_status(&inst->dev);
    uint32_t known = st & VMMIO_ISR_KNOWN_MASK;   /* undefined bits MUST be ignored */
    if (st & ~VMMIO_ISR_KNOWN_MASK) {
        if (!inst->warned_undef_isr) {            /* once per instance */
            inst->warned_undef_isr = true;
            log_warn("virtio-net-mmio: %lx undefined interrupt bits %lx ignored\n",
                     (unsigned long)inst->dev.base,
                     (unsigned long)(st & ~VMMIO_ISR_KNOWN_MASK));
        }
    }
    if (!known)
        return false;
    virtio_mmio_irq_ack(&inst->dev, known);       /* ack first, level-safe */
    return true;
}

static int mmio_read_mac(void *ctx, uint8_t mac[6])
{
    struct virtio_net_mmio_instance *inst = ctx;
    /* The MAC (and the status field, when negotiated) is read inside one
     * ConfigGeneration bracket; the link value itself is read live by
     * get_link(). */
    for (uint32_t attempt = 0; attempt < VIRTIO_NET_MMIO_CFG_RETRIES; attempt++) {
        int32_t before = virtio_mmio_config_generation(&inst->dev);
        for (uint32_t i = 0; i < 6u; i++)
            mac[i] = virtio_mmio_read8(&inst->dev, VMMIO_CONFIG + i);
        if (inst->have_status)
            (void)virtio_mmio_read16(&inst->dev, VMMIO_CONFIG + 6u);
        int32_t after = virtio_mmio_config_generation(&inst->dev);
        if (before == after)
            return 0;
    }
    return -EIO;
}

static bool mmio_get_link(void *ctx)
{
    struct virtio_net_mmio_instance *inst = ctx;
    /* Without VIRTIO_NET_F_STATUS the link is reported as usable; the status
     * field itself is one 16-bit aligned read. */
    return !inst->have_status ||
           (virtio_mmio_read16(&inst->dev, VMMIO_CONFIG + 6u) &
            VIRTIO_NET_MMIO_LINK_UP) != 0u;
}

static int mmio_stop_allowed(void *ctx)
{
    struct virtio_net_mmio_instance *inst = ctx;
    /* A non-BSP control caller may not touch an instance that holds an
     * IRQ; nothing changes and the caller may retry on the BSP. */
    if (!this_cpu() || cpu_id() != 0u) {
        (void)inst;
        return -EPERM;
    }
    return 0;
}

/* Bring the device to a confirmed quiet state: revoke the owned
 * interrupt first, then confirm the reset.  DEVICE_UNSAFE keeps every
 * resource the device might still reach. */
static int mmio_quiesce(void *ctx)
{
    struct virtio_net_mmio_instance *inst = ctx;

    if (inst->irq_owned) {
        int rc = arch_virtio_mmio_irq_release(inst->intid);
        if (rc != 0) {
            log_err("virtio-net-mmio: %lx irq %u mask not confirmed (%d); "
                    "%u DMA pages retained\n", (unsigned long)inst->dev.base,
                    (unsigned)inst->intid, rc, retained_pages(inst));
            virtio_net_core_retire(&inst->core);
            return DEVICE_UNSAFE;
        }
        inst->irq_owned = false;
    }

    if (inst->reset_confirmed)
        return 0;   /* a confirmed stop is idempotent */

    if (virtio_mmio_reset(&inst->dev, VIRTIO_NET_MMIO_RESET_SPIN_LIMIT) != 0) {
        log_err("virtio-net-mmio: %lx reset not confirmed; %u DMA pages retained\n",
                (unsigned long)inst->dev.base, retained_pages(inst));
        virtio_net_core_retire(&inst->core);
        return DEVICE_UNSAFE;
    }

    inst->reset_confirmed = true;
    return 0;
}

static const struct virtio_net_transport_ops virtio_net_mmio_ops = {
    .alloc_queue   = mmio_alloc_queue,
    .publish_queue = mmio_publish_queue,
    .free_queue    = mmio_free_queue,
    .notify_queue  = mmio_notify_queue,
    .ack_irq       = mmio_ack_irq,
    .read_mac      = mmio_read_mac,
    .get_link      = mmio_get_link,
    .stop_allowed  = mmio_stop_allowed,
    .quiesce       = mmio_quiesce,
};

// ── Interrupt entry ────────────────────────────────────────────────────
// The IRQ entry only hands the event to the core: acknowledging,
// counting and waking belong to the core.
static void virtio_net_mmio_irq(uint64_t param)
{
    struct virtio_net_mmio_instance *inst = (void *)(uintptr_t)param;
    if (!inst)
        return;
    virtio_net_core_irq(&inst->core);
}

// ── Probe ──────────────────────────────────────────────────────────────
/* A probe-time failure: log the stage, recycle in order and drop the
 * unpublished instance once the device is confirmed quiet. */
static void probe_fail(struct virtio_net_mmio_instance *inst, uint32_t idx,
                       const char *stage, int rc)
{
    log_err("virtio-net-mmio: %lx %s failed (%d)\n",
            (unsigned long)inst->dev.base, stage, rc);

    int stop_rc = virtio_net_core_stop(&inst->core);
    if (stop_rc != 0) {
        /* Not confirmed quiet: the slot, the rings and the packet pages
         * stay, and the slot is never probed again. */
        log_err("virtio-net-mmio: %lx teardown not confirmed (%d); %u DMA "
                "pages retained\n", (unsigned long)inst->dev.base, stop_rc,
                retained_pages(inst));
        virtio_net_core_retire(&inst->core);
        return;
    }

    if (inst->core.ndev) {
        (void)virtio_net_core_release_ndev_boot(&inst->core);
    }
    s_instances[idx] = NULL;
    free(inst);
}

static void probe_slot(uint32_t index)
{
    struct arch_virtio_mmio_slot slot;
    if (arch_virtio_mmio_slot_get(index, &slot) != 0)
        return;

    for (uint32_t i = 0; i < VIRTIO_NET_MMIO_MAX_DEVS; i++)
        if (s_instances[i] && s_instances[i]->dev.base == slot.base)
            return;   /* already tracked, including retired instances */

    int idx = -1;
    for (uint32_t i = 0; i < VIRTIO_NET_MMIO_MAX_DEVS; i++) {
        if (!s_instances[i]) {
            idx = (int)i;
            break;
        }
    }
    if (idx < 0)
        return;

    /* Read-only probe: an empty slot or another device type stays silent. */
    struct virtio_mmio_dev dev;
    if (!virtio_mmio_probe(&dev, slot.base, VIRTIO_NET_MMIO_DEVICE_ID))
        return;
    if (dev.version == 1u) {
        log_warn("virtio-net-mmio: %lx legacy v1 net skipped\n",
                 (unsigned long)slot.base);
        return;
    }
    if (dev.version != 2u)
        return;
    if (!slot.qemu_virt || !slot.dma_coherent) {
        log_warn("virtio-net-mmio: %lx DMA contract unconfirmed "
                 "(qemu_virt=%d dma_coherent=%d); skipped\n",
                 (unsigned long)slot.base, (int)slot.qemu_virt,
                 (int)slot.dma_coherent);
        return;
    }

    struct virtio_net_mmio_instance *inst = calloc(1, sizeof(*inst));
    if (!inst) {
        log_err("virtio-net-mmio: %lx instance allocation failed (-12)\n",
                (unsigned long)slot.base);
        return;
    }
    inst->dev = dev;
    inst->slot = slot;
    inst->intid = slot.irq;
    inst->irq_mode = NIC_POLL;
    virtio_net_core_init(&inst->core, &virtio_net_mmio_ops, inst,
                         &virtio_net_mmio_profile);
    s_instances[idx] = inst;   /* tracked before the first status write */

    int rc = virtio_mmio_reset_and_ack(&inst->dev,
                                       VIRTIO_NET_MMIO_RESET_SPIN_LIMIT);
    if (rc == -ETIMEDOUT) {
        /* The device never settled.  Nothing was published yet, but the
         * slot must not be touched again. */
        inst->retired = true;
        log_err("virtio-net-mmio: %lx initial reset not confirmed; %u DMA pages "
                "retained\n", (unsigned long)inst->dev.base,
                retained_pages(inst));
        return;
    }
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "reset/ack", rc);
        return;
    }

    virtio_mmio_write32(&inst->dev, VMMIO_DEVICE_FEATURES_SEL, 0);
    uint32_t offered = virtio_mmio_read32(&inst->dev, VMMIO_DEVICE_FEATURES);
    if (!(offered & VIRTIO_NET_MMIO_F_MAC)) {
        probe_fail(inst, (uint32_t)idx, "MAC feature", -ENOTSUP);
        return;
    }

    uint32_t got_lo = 0, got_hi = 0;
    rc = virtio_mmio_negotiate(&inst->dev,
                               VIRTIO_NET_MMIO_F_MAC | VIRTIO_NET_MMIO_F_STATUS,
                               VMMIO_F_VERSION_1_WORD, &got_lo, &got_hi);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "feature negotiation", rc);
        return;
    }
    if (!(got_lo & VIRTIO_NET_MMIO_F_MAC)) {
        probe_fail(inst, (uint32_t)idx, "MAC feature", -ENOTSUP);
        return;
    }
    inst->have_status = (got_lo & VIRTIO_NET_MMIO_F_STATUS) != 0u;

    /* Both rings: allocate, then publish to the device. */
    rc = virtio_net_core_prepare_queues(&inst->core);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "queue setup", rc);
        return;
    }

    rc = virtio_net_core_read_mac(&inst->core);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "config read", rc);
        return;
    }

    rc = virtio_net_core_prefill_rx(&inst->core);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "rx buffer", rc);
        return;
    }

    /* Take the interrupt while the device is still silent (DRIVER_OK = 0). */
    int irc = arch_virtio_mmio_irq_request(&slot, virtio_net_mmio_irq,
                                           (uint64_t)(uintptr_t)inst);
    if (irc == 0) {
        inst->irq_owned = true;
        inst->irq_mode = NIC_INTX;
    } else {
        log_warn("virtio-net-mmio: %lx irq=%u unavailable (%d); polling\n",
                 (unsigned long)inst->dev.base, (unsigned)slot.irq, irc);
        /* Suppress used-buffer notifications only; a configuration change
         * notification is not covered by the avail flag. */
        virtio_net_core_suppress_queue_irqs(&inst->core);
    }

    arch_wmb();
    virtio_mmio_set_driver_ok(&inst->dev);
    arch_mb();
    virtio_net_core_kick_rx(&inst->core);

    rc = virtio_net_core_prepare_ndev(&inst->core, NULL, inst->irq_mode);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "net_device allocation", rc);
        return;
    }

    rc = virtio_net_core_register_ndev(&inst->core);   /* queries the link */
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "net_device_register", rc);
        return;
    }
    s_dev_count++;

    const char *trigger_name = slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_EDGE ? "edge" :
                               slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_LEVEL ? "level" : "unknown";
    log_info("virtio-net-mmio: %s @ %lx MAC %02x:%02x:%02x:%02x:%02x:%02x "
             "irq=%u trigger=%s irq_mode=%s rxq=%u txq=%u\n",
             inst->core.ndev->name, (unsigned long)inst->dev.base,
             (unsigned)inst->core.mac[0], (unsigned)inst->core.mac[1],
             (unsigned)inst->core.mac[2], (unsigned)inst->core.mac[3],
             (unsigned)inst->core.mac[4], (unsigned)inst->core.mac[5],
             inst->intid, trigger_name, inst->irq_owned ? "irq" : "poll",
             (unsigned)inst->rx_qsize, (unsigned)inst->tx_qsize);
}

int virtio_net_mmio_init(void)
{
    uint32_t n = arch_virtio_mmio_slot_count();
    if (n == 0u)
        return 0;

    int rc = arch_virtio_mmio_map_early();
    if (rc != 0) {
        log_err("virtio-net-mmio: MMIO window map failed (%d)\n", rc);
        return rc;
    }

    for (uint32_t i = 0; i < n; i++)
        probe_slot(i);

    if (s_dev_count == 0u)
        log_warn("virtio-net-mmio: no net device found in %u MMIO slots\n", n);
    return 0;
}

// ── Subsys registration ────────────────────────────────────────────────
// OPTIONAL: no NIC, a failed probe or a missing IRQ must never block boot.
// The dependency on device-boot guarantees net_device_init() ran before the
// first registration, so a later net_device_init() cannot clear eth0.
#ifndef OS01_HOST_TEST
static const char *const virtio_net_mmio_requires[] = { "device-boot" };

static int virtio_net_mmio_subsys_register(void)
{
    if (arch_virtio_mmio_slot_count() == 0)
        return 0;

    return register_subsys_deps("virtio-net-mmio", virtio_net_mmio_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                virtio_net_mmio_requires, 1);
}
SUBSYS_INITCALL(virtio_net_mmio_subsys_register);
#endif
