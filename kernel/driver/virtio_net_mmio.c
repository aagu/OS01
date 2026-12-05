// kernel/driver/virtio_net_mmio.c — virtio-net over modern virtio-mmio.
//
// Per slot: probe, reset + ACKNOWLEDGE/DRIVER, feature negotiation, RX/TX
// split virtqueues, DMA buffers with explicit barriers, GIC SPI ownership
// through the arch facade, and a net_device registration.  Any failure
// recycles in the fixed order "stop submitting -> mask and sync the IRQ ->
// reset and wait for status 0 -> release", and a step that cannot be
// confirmed retires the instance with its DMA memory intact.

#include <driver/virtio_net_mmio.h>
#include <arch/virtio_mmio.h>
#include <arch/barrier.h>
#include <percpu/percpu.h>
#include <device/device.h>    // DEVICE_UNSAFE
#include <memory/memory.h>    // Phy_To_Virt, PAGE_4K_SIZE
#include <memory/pmm.h>
#include <ipc/mbox.h>
#include <lwip/pbuf.h>
#include <lwip/err.h>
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

static int virtio_net_mmio_xmit(struct net_device *dev, struct pbuf *p);
static unsigned virtio_net_mmio_poll_rx(struct net_device *dev, unsigned budget);
static bool virtio_net_mmio_get_link(struct net_device *dev);
static int virtio_net_mmio_stop(struct net_device *dev);
static uint64_t virtio_net_mmio_get_irq_count(const struct net_device *dev);

static const struct net_device_ops virtio_net_mmio_ops = {
    .xmit = virtio_net_mmio_xmit,
    .poll_rx = virtio_net_mmio_poll_rx,
    .get_link = virtio_net_mmio_get_link,
    .stop = virtio_net_mmio_stop,
    .get_irq_count = virtio_net_mmio_get_irq_count,
};

static void virtio_net_mmio_irq(uint64_t param);

// ── Operation gate ─────────────────────────────────────────────────────
// The gate only reads and updates state under op_lock; ring locks, MMIO and
// the protocol stack are touched after it is released.
static bool op_enter(struct virtio_net_mmio_instance *inst)
{
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    bool ok = inst->ready && !inst->stopping;
    if (ok)
        inst->active_ops++;
    spin_unlock_irqrestore(&inst->op_lock, flags);
    return ok;
}

static void op_exit(struct virtio_net_mmio_instance *inst)
{
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    if (inst->active_ops)
        inst->active_ops--;
    spin_unlock_irqrestore(&inst->op_lock, flags);
}

// ── TX completion reclaim (caller holds tx_lock) ───────────────────────
static int tx_reclaim_locked(struct virtio_net_mmio_instance *inst)
{
    if (inst->tx_fault)
        return -EIO;
    volatile struct vmmio_vring_used *used = (volatile void *)inst->tx.used;
    uint16_t snapshot = __atomic_load_n(&used->idx, __ATOMIC_ACQUIRE);
    uint16_t pending = (uint16_t)(snapshot - inst->tx.last_used_idx);
    if (pending == 0u)
        return 0;
    if (pending > inst->tx_inflight) {
        /* More completions than submissions: never free DMA on this batch. */
        inst->tx_fault = true;
        if (!inst->warned_tx_bad_id) {
            inst->warned_tx_bad_id = true;
            log_warn("virtio-net-mmio: %lx tx completions %u exceed in-flight %u; "
                     "queue faulted\n", (unsigned long)inst->dev.base,
                     (unsigned)pending, (unsigned)inst->tx_inflight);
        }
        return -EIO;
    }
    arch_rmb();
    while (inst->tx.last_used_idx != snapshot) {
        uint16_t u = inst->tx.last_used_idx;
        uint32_t id = vring_load32(&used->elem[u % inst->tx_qsize].id);
        if (id >= inst->tx_qsize || !inst->tx_busy[id] || !inst->tx_buf_pa[id]) {
            inst->tx_bad_id++;
            inst->tx_fault = true;
            if (!inst->warned_tx_bad_id) {
                inst->warned_tx_bad_id = true;
                log_warn("virtio-net-mmio: %lx tx completion id %u invalid; "
                         "queue faulted\n", (unsigned long)inst->dev.base,
                         (unsigned)id);
            }
            return -EIO;
        }
        inst->tx.last_used_idx = (uint16_t)(u + 1u);
        free_4k_page(inst->tx_buf_pa[id]);
        inst->tx_buf_pa[id] = 0;
        inst->tx_buf_va[id] = NULL;
        inst->tx_busy[id] = false;
        if (inst->tx_inflight)
            inst->tx_inflight--;
    }
    return 0;
}

// ── Transmit ───────────────────────────────────────────────────────────
static int virtio_net_mmio_xmit(struct net_device *dev, struct pbuf *p)
{
    if (!dev || !dev->priv)
        return -EINVAL;
    struct virtio_net_mmio_instance *inst = dev->priv;
    /* Cheap argument checks before any allocation or gate traffic. */
    if (!p || p->tot_len == 0u)
        return -EINVAL;
    if ((size_t)p->tot_len + VIRTIO_NET_MMIO_HDR_SIZE > PAGE_4K_SIZE)
        return -EMSGSIZE;
    if (!op_enter(inst))
        return -ENODEV;

    uint64_t flags = spin_lock_irqsave(&inst->tx_lock);
    int rc = tx_reclaim_locked(inst);
    if (rc != 0) {
        rc = -EIO;
        goto out;
    }

    uint32_t id = 0;
    while (id < inst->tx_qsize && inst->tx_busy[id])
        id++;
    if (id >= inst->tx_qsize) {
        rc = -ENOMEM;   /* queue full */
        goto out;
    }

    uint64_t pa = alloc_4k_page();
    if (!pa) {
        rc = -ENOMEM;
        goto out;
    }
    uint8_t *va = (uint8_t *)Phy_To_Virt((void *)(uintptr_t)pa);
    if (!va) {
        free_4k_page(pa);
        rc = -ENOMEM;
        goto out;
    }
    /* The 12-byte header starts zeroed, which includes num_buffers = 0:
     * the specification requires the driver to set it to zero on transmit. */
    memset(va, 0, VIRTIO_NET_MMIO_HDR_SIZE);
    uint16_t copied = pbuf_copy_partial(p, va + VIRTIO_NET_MMIO_HDR_SIZE,
                                        p->tot_len, 0);
    if (copied != p->tot_len) {
        free_4k_page(pa);   /* not published yet */
        rc = -EIO;
        goto out;
    }

    inst->tx_buf_pa[id] = pa;
    inst->tx_buf_va[id] = va;
    inst->tx_busy[id] = true;
    inst->tx_inflight++;

    volatile struct vmmio_vring_desc *desc = (volatile void *)inst->tx.desc;
    desc[id].addr = pa;
    desc[id].len = (uint32_t)(VIRTIO_NET_MMIO_HDR_SIZE + p->tot_len);
    desc[id].flags = 0;
    desc[id].next = 0;

    volatile struct vmmio_vring_avail *avail = (volatile void *)inst->tx.avail;
    uint16_t idx = avail->idx;
    vring_store16(&avail->ring[idx % inst->tx_qsize], (uint16_t)id);
    arch_wmb();
    __atomic_store_n(&avail->idx, (uint16_t)(idx + 1u), __ATOMIC_RELEASE);
    arch_wmb();
    virtio_mmio_queue_notify(&inst->dev, 1);
    rc = 0;

out:
    spin_unlock_irqrestore(&inst->tx_lock, flags);
    op_exit(inst);
    return rc;
}

// ── Receive ────────────────────────────────────────────────────────────
static unsigned virtio_net_mmio_poll_rx(struct net_device *dev, unsigned budget)
{
    if (!dev || !dev->priv)
        return 0;
    struct virtio_net_mmio_instance *inst = dev->priv;
    if (!op_enter(inst))
        return 0;

    struct pbuf *batch[VIRTIO_NET_MMIO_POLL_BATCH];
    unsigned batch_n = 0;
    unsigned consumed = 0;
    unsigned delivered = 0;
    bool refilled = false;

    uint64_t flags = spin_lock_irqsave(&inst->rx_lock);
    volatile struct vmmio_vring_used *used = (volatile void *)inst->rx.used;
    volatile struct vmmio_vring_avail *avail = (volatile void *)inst->rx.avail;

    if (!inst->rx_fault && budget != 0u) {
        if (!inst->rx_snapshot_valid) {
            uint16_t snapshot = __atomic_load_n(&used->idx, __ATOMIC_ACQUIRE);
            uint16_t pending = (uint16_t)(snapshot - inst->rx.last_used_idx);
            if (pending != 0u) {
                if (pending > inst->rx_qsize) {
                    inst->rx_fault = true;
                    if (!inst->warned_rx_bad_id) {
                        inst->warned_rx_bad_id = true;
                        log_warn("virtio-net-mmio: %lx rx completions %u exceed "
                                 "queue size %u; queue faulted\n",
                                 (unsigned long)inst->dev.base, (unsigned)pending,
                                 (unsigned)inst->rx_qsize);
                    }
                } else {
                    arch_rmb();
                    /* Validate every id of the snapshot before any of them is
                     * trusted: range first, then the duplicate bitmap. */
                    uint64_t seen = 0;
                    bool ids_ok = true;
                    for (uint16_t k = 0; k < pending; k++) {
                        uint16_t u = (uint16_t)(inst->rx.last_used_idx + k);
                        uint32_t id = vring_load32(
                            &used->elem[u % inst->rx_qsize].id);
                        if (id >= inst->rx_qsize || !inst->rx_buf_pa[id] ||
                            (seen & (UINT64_C(1) << id)) != 0u) {
                            inst->rx_bad_id++;
                            ids_ok = false;
                            break;
                        }
                        seen |= UINT64_C(1) << id;
                    }
                    if (!ids_ok) {
                        inst->rx_fault = true;
                        if (!inst->warned_rx_bad_id) {
                            inst->warned_rx_bad_id = true;
                            log_warn("virtio-net-mmio: %lx rx completion id "
                                     "invalid or duplicated; queue faulted\n",
                                     (unsigned long)inst->dev.base);
                        }
                    } else {
                        inst->rx_snapshot_end = snapshot;
                        inst->rx_snapshot_valid = true;
                    }
                }
            }
        }

        while (inst->rx_snapshot_valid && !inst->rx_fault && budget != 0u &&
               consumed < VIRTIO_NET_MMIO_POLL_BATCH &&
               inst->rx.last_used_idx != inst->rx_snapshot_end) {
            uint16_t u = inst->rx.last_used_idx;
            arch_rmb();   /* used element and buffer before the reads */
            uint32_t id = vring_load32(&used->elem[u % inst->rx_qsize].id);
            uint32_t len = vring_load32(&used->elem[u % inst->rx_qsize].len);
            inst->rx.last_used_idx = (uint16_t)(u + 1u);
            consumed++;
            budget--;

            if (id >= inst->rx_qsize || !inst->rx_buf_pa[id]) {
                inst->rx_bad_id++;
                inst->rx_fault = true;
                if (!inst->warned_rx_bad_id) {
                    inst->warned_rx_bad_id = true;
                    log_warn("virtio-net-mmio: %lx rx completion id %u invalid; "
                             "queue faulted\n", (unsigned long)inst->dev.base,
                             (unsigned)id);
                }
                break;   /* no refill for an entry we cannot trust */
            }

            bool drop = false;
            uint32_t data_len = 0;
            if (len < VIRTIO_NET_MMIO_HDR_SIZE ||
                len > VIRTIO_NET_MMIO_RX_BUF_SIZE) {
                drop = true;
            } else if (vring_load16(inst->rx_buf_va[id] + 10) > 1u) {
                /* VIRTIO_NET_F_MRG_RXBUF is never negotiated, so a frame
                 * always occupies exactly one descriptor.  A larger count
                 * means the device merged buffers we cannot follow. */
                drop = true;
            } else {
                /* num_buffers itself is NOT a validity check: the spec asks
                 * for 1 without MRG_RXBUF, but QEMU leaves the field zeroed
                 * in the 12-byte header, and requiring exactly 1 drops every
                 * frame.  The payload always starts after the 12-byte header. */
                data_len = len - VIRTIO_NET_MMIO_HDR_SIZE;
                if (data_len == 0u || data_len > VIRTIO_NET_MMIO_MAX_FRAME)
                    drop = true;
            }

            if (!drop) {
                struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)data_len, PBUF_POOL);
                if (!p) {
                    inst->rx_dropped++;
                } else if (pbuf_take(p, inst->rx_buf_va[id] +
                                     VIRTIO_NET_MMIO_HDR_SIZE,
                                     (u16_t)data_len) != ERR_OK) {
                    pbuf_free(p);
                    inst->rx_dropped++;
                } else {
                    batch[batch_n++] = p;
                }
            } else {
                inst->rx_dropped++;
            }

            /* Refill after the frame has been copied out. */
            uint16_t idx = avail->idx;
            vring_store16(&avail->ring[idx % inst->rx_qsize], (uint16_t)id);
            arch_wmb();
            __atomic_store_n(&avail->idx, (uint16_t)(idx + 1u),
                             __ATOMIC_RELEASE);
            refilled = true;
        }

        if (inst->rx_snapshot_valid &&
            inst->rx.last_used_idx == inst->rx_snapshot_end)
            inst->rx_snapshot_valid = false;

        if (refilled && !inst->rx_fault) {
            arch_wmb();
            virtio_mmio_queue_notify(&inst->dev, 0);
        }
    }
    spin_unlock_irqrestore(&inst->rx_lock, flags);

    /* Hand the copied frames to the stack in order, outside the ring lock. */
    for (unsigned i = 0; i < batch_n; i++) {
        if (net_receive(dev, batch[i]) == 0)
            delivered++;
        else
            pbuf_free(batch[i]);
    }

    uint64_t tflags = spin_lock_irqsave(&inst->tx_lock);
    (void)tx_reclaim_locked(inst);
    spin_unlock_irqrestore(&inst->tx_lock, tflags);

    op_exit(inst);
    return delivered;
}

static uint64_t virtio_net_mmio_get_irq_count(const struct net_device *dev)
{
    if (!dev || !dev->priv)
        return 0;
    const struct virtio_net_mmio_instance *inst = dev->priv;
    return (uint64_t)__atomic_load_n(&inst->irq_count, __ATOMIC_RELAXED);
}

static bool virtio_net_mmio_get_link(struct net_device *dev)
{
    if (!dev || !dev->priv)
        return false;
    struct virtio_net_mmio_instance *inst = dev->priv;
    if (!op_enter(inst))
        return false;
    /* Without VIRTIO_NET_F_STATUS the link is reported as usable; the status
     * field itself is one 16-bit aligned read. */
    bool up = !inst->have_status ||
              (virtio_mmio_read16(&inst->dev, VMMIO_CONFIG + 6u) &
               VIRTIO_NET_MMIO_LINK_UP) != 0u;
    op_exit(inst);
    return up;
}

// ── Interrupt callback ─────────────────────────────────────────────────
static void virtio_net_mmio_irq(uint64_t param)
{
    struct virtio_net_mmio_instance *inst = (void *)(uintptr_t)param;
    uint32_t st    = virtio_mmio_irq_status(&inst->dev);
    uint32_t known = st & VMMIO_ISR_KNOWN_MASK;      /* undefined bits MUST be ignored */
    if (st & ~VMMIO_ISR_KNOWN_MASK) {
        if (!inst->warned_undef_isr) {              /* once per instance */
            inst->warned_undef_isr = true;
            log_warn("virtio-net-mmio: %lx undefined interrupt bits %lx ignored\n",
                     (unsigned long)inst->dev.base,
                     (unsigned long)(st & ~VMMIO_ISR_KNOWN_MASK));
        }
    }
    if (known) {
        virtio_mmio_irq_ack(&inst->dev, known);     /* ack first, level-safe */
        __atomic_fetch_add(&inst->irq_count, 1, __ATOMIC_RELAXED);
        sys_mbox_wake();                            /* wake the tcpip thread */
    }
}

// ── Teardown ───────────────────────────────────────────────────────────
static uint32_t retained_pages(const struct virtio_net_mmio_instance *inst)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < VIRTIO_NET_MMIO_VQ_SIZE; i++) {
        if (inst->rx_buf_pa[i]) n++;
        if (inst->tx_buf_pa[i]) n++;
    }
    if (inst->rx.desc_pa)  n++;
    if (inst->rx.avail_pa) n++;
    if (inst->rx.used_pa)  n++;
    if (inst->tx.desc_pa)  n++;
    if (inst->tx.avail_pa) n++;
    if (inst->tx.used_pa)  n++;
    return n;
}

/* Mask and release the IRQ, confirm the reset, then free DMA memory.  A step
 * that cannot be confirmed retires the instance and keeps everything the
 * device might still reach.  Returns 0 or DEVICE_UNSAFE. */
static int teardown(struct virtio_net_mmio_instance *inst)
{
    if (inst->irq_owned) {
        int rc = arch_virtio_mmio_irq_release(inst->intid);
        if (rc != 0) {
            inst->retired = true;
            log_err("virtio-net-mmio: %lx irq %u mask not confirmed (%d); "
                    "%u DMA pages retained\n", (unsigned long)inst->dev.base,
                    (unsigned)inst->intid, rc, retained_pages(inst));
            return DEVICE_UNSAFE;
        }
        inst->irq_owned = false;
    }

    if (virtio_mmio_reset(&inst->dev, VIRTIO_NET_MMIO_RESET_SPIN_LIMIT) != 0) {
        inst->retired = true;
        log_err("virtio-net-mmio: %lx reset not confirmed; %u DMA pages retained\n",
                (unsigned long)inst->dev.base, retained_pages(inst));
        return DEVICE_UNSAFE;
    }

    for (uint32_t i = 0; i < VIRTIO_NET_MMIO_VQ_SIZE; i++) {
        if (inst->rx_buf_pa[i]) {
            free_4k_page(inst->rx_buf_pa[i]);
            inst->rx_buf_pa[i] = 0;
            inst->rx_buf_va[i] = NULL;
        }
        if (inst->tx_buf_pa[i]) {
            free_4k_page(inst->tx_buf_pa[i]);
            inst->tx_buf_pa[i] = 0;
            inst->tx_buf_va[i] = NULL;
            inst->tx_busy[i] = false;
        }
    }
    inst->tx_inflight = 0;
    virtio_mmio_ring_free(&inst->rx);
    virtio_mmio_ring_free(&inst->tx);
    inst->reset_confirmed = true;
    return 0;
}

static int virtio_net_mmio_stop(struct net_device *dev)
{
    if (!dev || !dev->priv)
        return -EINVAL;
    struct virtio_net_mmio_instance *inst = dev->priv;

    /* A non-BSP control caller may not touch an instance that holds an IRQ. */
    if (!this_cpu() || cpu_id() != 0u)
        return -EPERM;
    if (inst->retired)
        return DEVICE_UNSAFE;
    if (inst->reset_confirmed)
        return 0;

    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    inst->stopping = true;
    uint32_t active = inst->active_ops;
    spin_unlock_irqrestore(&inst->op_lock, flags);
    if (active != 0u)
        return -EAGAIN;   /* caller retries once the admitted ops left */

    return teardown(inst);
}

// ── Probe ──────────────────────────────────────────────────────────────
static uint16_t pick_qsize(uint32_t num_max)
{
    uint32_t size = VIRTIO_NET_MMIO_VQ_SIZE;
    while (size > num_max && size > 1u)
        size >>= 1;
    if (size < VIRTIO_NET_MMIO_MIN_QSIZE || size > num_max)
        return 0;
    return (uint16_t)size;
}

/* A probe-time failure: log the stage, close the gate, recycle in order and
 * drop the unpublished instance once the reset is confirmed. */
static void probe_fail(struct virtio_net_mmio_instance *inst, uint32_t idx,
                       const char *stage, int rc)
{
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    inst->stopping = true;
    spin_unlock_irqrestore(&inst->op_lock, flags);

    log_err("virtio-net-mmio: %lx %s failed (%d)\n",
            (unsigned long)inst->dev.base, stage, rc);
    if (teardown(inst) != 0)
        return;   /* retired: instance and DMA memory stay */
    free(inst->ndev);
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
    inst->intid = slot.irq;
    inst->irq_mode = NIC_POLL;
    spin_init(&inst->tx_lock);
    spin_init(&inst->rx_lock);
    spin_init(&inst->op_lock);
    s_instances[idx] = inst;   /* tracked before the first status write */

    int rc = virtio_mmio_reset_and_ack(&inst->dev,
                                       VIRTIO_NET_MMIO_RESET_SPIN_LIMIT);
    if (rc == -ETIMEDOUT) {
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

    uint32_t num_max = 0;
    rc = virtio_mmio_queue_limit(&inst->dev, 0, &num_max);
    uint16_t rx_qsize = (rc == 0) ? pick_qsize(num_max) : 0u;
    rc = virtio_mmio_queue_limit(&inst->dev, 1, &num_max);
    uint16_t tx_qsize = (rc == 0) ? pick_qsize(num_max) : 0u;
    if (rx_qsize == 0u || tx_qsize == 0u) {
        probe_fail(inst, (uint32_t)idx, "queue size", -ENODEV);
        return;
    }

    rc = virtio_mmio_ring_alloc(&inst->rx, rx_qsize, false);
    if (rc == 0)
        rc = virtio_mmio_queue_program(&inst->dev, 0, &inst->rx);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "rx queue", rc);
        return;
    }
    inst->rx_qsize = rx_qsize;

    rc = virtio_mmio_ring_alloc(&inst->tx, tx_qsize, false);
    if (rc == 0)
        rc = virtio_mmio_queue_program(&inst->dev, 1, &inst->tx);
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "tx queue", rc);
        return;
    }
    inst->tx_qsize = tx_qsize;

    /* MAC (and the status field, when negotiated) in one ConfigGeneration
     * bracket; the link value itself is read live by get_link(). */
    bool cfg_ok = false;
    for (uint32_t attempt = 0; attempt < VIRTIO_NET_MMIO_CFG_RETRIES; attempt++) {
        int32_t before = virtio_mmio_config_generation(&inst->dev);
        for (uint32_t i = 0; i < 6u; i++)
            inst->mac[i] = virtio_mmio_read8(&inst->dev, VMMIO_CONFIG + i);
        if (inst->have_status)
            (void)virtio_mmio_read16(&inst->dev, VMMIO_CONFIG + 6u);
        int32_t after = virtio_mmio_config_generation(&inst->dev);
        if (before == after) {
            cfg_ok = true;
            break;
        }
    }
    if (!cfg_ok) {
        probe_fail(inst, (uint32_t)idx, "config read", -EIO);
        return;
    }

    /* Pre-fill RX: one page per descriptor, then publish avail->idx. */
    volatile struct vmmio_vring_desc *rx_desc = (volatile void *)inst->rx.desc;
    volatile struct vmmio_vring_avail *rx_avail = (volatile void *)inst->rx.avail;
    for (uint16_t i = 0; i < rx_qsize; i++) {
        uint64_t pa = alloc_4k_page();
        if (!pa) {
            probe_fail(inst, (uint32_t)idx, "rx buffer", -ENOMEM);
            return;
        }
        uint8_t *va = (uint8_t *)Phy_To_Virt((void *)(uintptr_t)pa);
        if (!va) {
            free_4k_page(pa);
            probe_fail(inst, (uint32_t)idx, "rx buffer", -ENOMEM);
            return;
        }
        inst->rx_buf_pa[i] = pa;
        inst->rx_buf_va[i] = va;
        rx_desc[i].addr = pa;
        rx_desc[i].len = VIRTIO_NET_MMIO_RX_BUF_SIZE;
        rx_desc[i].flags = VRING_DESC_F_WRITE;
        rx_desc[i].next = 0;
        vring_store16(&rx_avail->ring[i], i);
    }
    arch_wmb();
    __atomic_store_n(&rx_avail->idx, rx_qsize, __ATOMIC_RELEASE);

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
        volatile struct vmmio_vring_avail *tx_avail =
            (volatile void *)inst->tx.avail;
        vring_store16(&rx_avail->flags,
                      (uint16_t)(vring_load16(&rx_avail->flags) |
                                 VRING_AVAIL_F_NO_INTERRUPT));
        vring_store16(&tx_avail->flags,
                      (uint16_t)(vring_load16(&tx_avail->flags) |
                                 VRING_AVAIL_F_NO_INTERRUPT));
    }

    arch_wmb();
    virtio_mmio_set_driver_ok(&inst->dev);
    arch_mb();
    virtio_mmio_queue_notify(&inst->dev, 0);

    uint64_t oflags = spin_lock_irqsave(&inst->op_lock);
    inst->ready = true;
    spin_unlock_irqrestore(&inst->op_lock, oflags);

    struct net_device *ndev = calloc(1, sizeof(*ndev));
    if (!ndev) {
        probe_fail(inst, (uint32_t)idx, "net_device allocation", -ENOMEM);
        return;
    }
    memcpy(ndev->mac, inst->mac, sizeof(ndev->mac));
    ndev->mtu = 1500;
    ndev->ops = &virtio_net_mmio_ops;
    ndev->priv = inst;
    ndev->irq_mode = inst->irq_mode;
    inst->ndev = ndev;

    rc = net_device_register(ndev);   /* calls get_link() synchronously */
    if (rc != 0) {
        probe_fail(inst, (uint32_t)idx, "net_device_register", rc);
        return;
    }
    s_dev_count++;

    const char *trigger_name = slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_EDGE ? "edge" :
                               slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_LEVEL ? "level" : "unknown";
    log_info("virtio-net-mmio: %s @ %lx MAC %02x:%02x:%02x:%02x:%02x:%02x "
             "irq=%u trigger=%s irq_mode=%s rxq=%u txq=%u\n",
             ndev->name, (unsigned long)inst->dev.base,
             (unsigned)inst->mac[0], (unsigned)inst->mac[1], (unsigned)inst->mac[2],
             (unsigned)inst->mac[3], (unsigned)inst->mac[4], (unsigned)inst->mac[5],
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
