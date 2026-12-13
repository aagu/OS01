/* kernel/driver/virtio_net_core.c — shared VirtIO-net protocol core.
 *
 * Architecture neutral.  The core never sees a transport register: a
 * transport hands over ring views, DMA pages and a small callback set
 * (see <driver/virtio_net_core.h>).  Everything that differs between
 * the PCI Legacy and the virtio-mmio path is expressed through
 * struct virtio_net_profile.
 *
 * Data plane rules implemented here:
 *   - one frame per descriptor, RX descriptor length 2048 bytes;
 *   - TX frames plus their header must fit one 4 KiB page; a page that
 *     is not published yet is released immediately on a short copy and
 *     the avail ring and the doorbell stay untouched;
 *   - RX takes a bounded snapshot of the used ring, validates every id
 *     with a 256-bit bitmap before trusting any of them, and keeps the
 *     snapshot across polls so a budget never loses a frame;
 *   - TX reclaims by used id, so completions may arrive out of order;
 *     an unknown id or more completions than submissions faults the
 *     queue instead of freeing memory it does not own.
 */
#include <driver/virtio_net_core.h>

#include <arch/barrier.h>
#include <device/device.h>     /* DEVICE_UNSAFE */
#include <ipc/mbox.h>
#include <log/log.h>
#include <memory/memory.h>     /* Phy_To_Virt */
#include <memory/pmm.h>        /* alloc_4k_page / free_4k_page */
#include <memory/slab.h>       /* kmalloc / kfree */
#include <errno.h>
#include <string.h>

#include <lwip/err.h>
#include <lwip/pbuf.h>

static int core_dma_map(struct virtio_net_core *core, uint64_t pa,
                        uint64_t size, uint64_t *out_dma)
{
    if (!out_dma) {
        return -EINVAL;
    }
    if (core && core->ops && core->ops->dma_map) {
        return core->ops->dma_map(core->ctx, pa, size, out_dma);
    }
    *out_dma = pa;
    return 0;
}

/* ── Operation gate ─────────────────────────────────────────────────── */
/* The gate is the only place that decides whether the data plane may
 * run.  An admitted operation holds a reference until it returns, so a
 * stop that arrives during a stack hand-off sees the reference and
 * keeps every resource. */
static bool op_enter(struct virtio_net_core *core)
{
    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    bool ok = core->ready && !core->stopping && !core->retired;
    if (ok)
        core->active_ops++;
    spin_unlock_irqrestore(&core->op_lock, flags);
    return ok;
}

static void op_exit(struct virtio_net_core *core)
{
    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    if (core->active_ops)
        core->active_ops--;
    spin_unlock_irqrestore(&core->op_lock, flags);
}

/* ── TX completion reclaim (caller holds tx_lock) ───────────────────── */
static void warn_tx_fault(struct virtio_net_core *core, const char *why)
{
    if (core->warned_tx_fault)
        return;
    core->warned_tx_fault = true;
    log_warn("virtio-net-core: tx queue faulted (%s); in-flight %u\n",
             why, (unsigned)core->tx_inflight);
}

static int tx_reclaim_locked(struct virtio_net_core *core)
{
    if (core->tx_fault)
        return -EIO;
    volatile struct vring_used *used = core->tx.used;
    if (!used)
        return -EIO;
    uint16_t snapshot = __atomic_load_n(&used->idx, __ATOMIC_ACQUIRE);
    /* 16-bit unsigned difference: the cursor wraps at UINT16_MAX. */
    uint16_t pending = (uint16_t)(snapshot - core->tx_last_used_idx);
    if (pending == 0u)
        return 0;
    if (pending > core->tx_inflight) {
        /* More completions than submissions: never free DMA here. */
        core->tx_fault = true;
        warn_tx_fault(core, "too many completions");
        return -EIO;
    }
    arch_rmb();
    while (core->tx_last_used_idx != snapshot) {
        uint16_t u = core->tx_last_used_idx;
        uint32_t id = vring_load32(&used->elem[u % core->tx.size].id);
        if (id >= core->tx.size || !core->tx_busy[id] || !core->tx_buf_pa[id]) {
            core->tx_bad_id++;
            core->tx_fault = true;
            warn_tx_fault(core, "completion without an owner");
            return -EIO;
        }
        core->tx_last_used_idx = (uint16_t)(u + 1u);
        free_4k_page(core->tx_buf_pa[id]);
        core->tx_buf_pa[id] = 0;
        core->tx_buf_va[id] = NULL;
        core->tx_busy[id] = false;
        if (core->tx_inflight)
            core->tx_inflight--;
    }
    return 0;
}

/* ── net_device operations ──────────────────────────────────────────── */
static int core_xmit(struct net_device *dev, struct pbuf *p);
static unsigned core_poll_rx(struct net_device *dev, unsigned budget);

static bool core_get_link(struct net_device *dev)
{
    struct virtio_net_core *core = dev->priv;
    if (!core)
        return false;
    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    bool allowed = core->link_gate && !core->stopping && !core->retired;
    spin_unlock_irqrestore(&core->op_lock, flags);
    if (!allowed)
        return false;
    if (core->ops && core->ops->get_link)
        return core->ops->get_link(core->ctx);
    return true;
}

static int core_ndev_stop(struct net_device *dev)
{
    struct virtio_net_core *core = dev->priv;
    if (!core)
        return -EINVAL;
    return virtio_net_core_stop(core);
}

static uint64_t core_get_irq_count(const struct net_device *dev)
{
    const struct virtio_net_core *core = dev ? dev->priv : NULL;
    if (!core)
        return 0;
    return (uint64_t)__atomic_load_n(&core->irq_count, __ATOMIC_RELAXED);
}

static const struct net_device_ops virtio_net_core_ops = {
    .xmit = core_xmit,
    .poll_rx = core_poll_rx,
    .get_link = core_get_link,
    .stop = core_ndev_stop,
    .get_irq_count = core_get_irq_count,
};

/* ── Transmit ───────────────────────────────────────────────────────── */
static int core_xmit(struct net_device *dev, struct pbuf *p)
{
    struct virtio_net_core *core = dev->priv;
    if (!core || !p)
        return -EINVAL;
    if (p->tot_len == 0u)
        return -EINVAL;
    /* The header and the payload must share one 4 KiB page. */
    if ((size_t)p->tot_len + (size_t)core->profile.header_size >
        VIRTIO_NET_CORE_PAGE_SIZE)
        return -EMSGSIZE;
    if (!op_enter(core))
        return -ENODEV;

    int rc = 0;
    uint64_t flags = spin_lock_irqsave(&core->tx_lock);

    rc = tx_reclaim_locked(core);
    if (rc != 0) {
        rc = -EIO;
        goto out;
    }

    uint16_t reserved = core->profile.tx_reserved;
    uint16_t capacity = (core->tx.size > reserved) ?
                        (uint16_t)(core->tx.size - reserved) : 0u;
    if (core->tx_inflight >= capacity) {
        rc = -ENOMEM;   /* the queue is full */
        goto out;
    }

    uint16_t id = 0;
    while (id < core->tx.size && core->tx_busy[id])
        id++;
    if (id >= core->tx.size) {
        rc = -ENOMEM;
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
    /* The header starts zeroed: the specification asks for a zeroed
     * transmit header (including num_buffers). */
    memset(va, 0, core->profile.header_size);
    uint16_t copied = pbuf_copy_partial(p, va + core->profile.header_size,
                                        p->tot_len, 0);
    if (copied != p->tot_len) {
        /* The page was never published: release it and leave the avail
         * ring and the doorbell untouched. */
        free_4k_page(pa);
        rc = -EIO;
        goto out;
    }

    uint32_t total_len = (uint32_t)(core->profile.header_size + p->tot_len);
    uint64_t dma_addr = 0;
    if (core_dma_map(core, pa, (uint64_t)total_len, &dma_addr) != 0) {
        free_4k_page(pa);
        rc = -EIO;
        goto out;
    }

    core->tx_buf_pa[id] = pa;
    core->tx_buf_va[id] = va;
    core->tx_busy[id] = true;
    core->tx_inflight++;

    volatile struct vring_desc *desc = core->tx.desc;
    desc[id].addr = dma_addr;
    desc[id].len = total_len;
    desc[id].flags = 0;
    desc[id].next = 0;

    volatile struct vring_avail *avail = core->tx.avail;
    uint16_t idx = avail->idx;
    vring_store16(&avail->ring[idx % core->tx.size], (uint16_t)id);
    arch_wmb();
    __atomic_store_n(&avail->idx, (uint16_t)(idx + 1u), __ATOMIC_RELEASE);

out:
    spin_unlock_irqrestore(&core->tx_lock, flags);

    if (rc == 0) {
        arch_wmb();
        if (core->ops && core->ops->notify_queue)
            core->ops->notify_queue(core->ctx, VIRTIO_NET_CORE_TX_QUEUE);
        /* A polling transport drains the RX queue after a successful
         * transmit; an interrupt driven one does not. */
        if (core->profile.poll_after_xmit && core->irq_mode == NIC_POLL &&
            core->ndev)
            (void)core_poll_rx(core->ndev, core->profile.poll_limit);
    }

    op_exit(core);
    return rc;
}

/* ── Receive ────────────────────────────────────────────────────────── */
static void warn_rx_fault(struct virtio_net_core *core, const char *why)
{
    if (core->warned_rx_fault)
        return;
    core->warned_rx_fault = true;
    log_warn("virtio-net-core: rx queue faulted (%s)\n", why);
}

/* Pre-check every id of a snapshot: range first, then duplicates.  The
 * bitmap covers the 256 descriptor ids the core supports. */
static bool rx_snapshot_take_locked(struct virtio_net_core *core)
{
    if (core->rx_snapshot_valid)
        return true;
    volatile struct vring_used *used = core->rx.used;
    if (!used)
        return false;

    uint16_t snapshot = __atomic_load_n(&used->idx, __ATOMIC_ACQUIRE);
    uint16_t pending = (uint16_t)(snapshot - core->rx_last_used_idx);
    if (pending == 0u)
        return false;

    if (pending > core->rx.size) {
        core->rx_fault = true;
        core->rx_bad_id++;
        warn_rx_fault(core, "more completions than descriptors");
        return false;
    }

    arch_rmb();
    uint64_t seen[4] = { 0, 0, 0, 0 };
    for (uint16_t k = 0; k < pending; k++) {
        uint16_t u = (uint16_t)(core->rx_last_used_idx + k);
        uint32_t id = vring_load32(&used->elem[u % core->rx.size].id);
        if (id >= core->rx.size || !core->rx_buf_pa[id] ||
            (seen[id >> 6] & (UINT64_C(1) << (id & 63u))) != 0u) {
            core->rx_bad_id++;
            core->rx_fault = true;
            warn_rx_fault(core, "completion id out of range or duplicated");
            return false;
        }
        seen[id >> 6] |= UINT64_C(1) << (id & 63u);
    }

    core->rx_snapshot_end = snapshot;
    core->rx_snapshot_valid = true;
    return true;
}

static unsigned core_poll_rx(struct net_device *dev, unsigned budget)
{
    struct virtio_net_core *core = dev->priv;
    if (!core)
        return 0;
    if (!op_enter(core))
        return 0;

    /* Reclaim completed TX descriptors so burst-send pages do not linger
     * until the next core_xmit(). */
    {
        uint64_t tx_flags = spin_lock_irqsave(&core->tx_lock);
        if (core->tx_inflight != 0u)
            (void)tx_reclaim_locked(core);
        spin_unlock_irqrestore(&core->tx_lock, tx_flags);
    }

    if (budget > core->profile.poll_limit)
        budget = core->profile.poll_limit;

    unsigned consumed = 0;
    unsigned delivered = 0;

    while (consumed < budget) {
        struct pbuf *batch[VIRTIO_NET_CORE_RX_BATCH];
        unsigned batch_n = 0;
        bool refilled = false;

        uint64_t flags = spin_lock_irqsave(&core->rx_lock);

        if (!core->rx_fault && core->rx.size != 0u &&
            rx_snapshot_take_locked(core)) {
            volatile struct vring_used *used = core->rx.used;
            volatile struct vring_avail *avail = core->rx.avail;

            while (core->rx_snapshot_valid && !core->rx_fault &&
                   batch_n < VIRTIO_NET_CORE_RX_BATCH &&
                   consumed < budget &&
                   core->rx_last_used_idx != core->rx_snapshot_end) {
                uint16_t u = core->rx_last_used_idx;
                arch_rmb();
                uint32_t id = vring_load32(&used->elem[u % core->rx.size].id);
                uint32_t len = vring_load32(&used->elem[u % core->rx.size].len);
                core->rx_last_used_idx = (uint16_t)(u + 1u);
                consumed++;

                if (id >= core->rx.size || !core->rx_buf_pa[id]) {
                    /* Pre-checked already; defensive only. */
                    core->rx_bad_id++;
                    core->rx_fault = true;
                    warn_rx_fault(core, "completion without an owner");
                    break;
                }

                bool drop = false;
                uint32_t data_len = 0;
                if (len < core->profile.header_size ||
                    len > VIRTIO_NET_CORE_RX_BUF_SIZE) {
                    drop = true;
                } else if (core->profile.rx_num_buffers) {
                    /* A merged receive buffer is never negotiated, so a
                     * count above one means the device merged buffers
                     * this driver cannot follow. */
                    uint16_t num_buffers =
                        vring_load16(core->rx_buf_va[id] + 10u);
                    if (num_buffers > 1u) {
                        drop = true;
                    } else {
                        data_len = len - core->profile.header_size;
                    }
                } else {
                    data_len = len - core->profile.header_size;
                }
                if (!drop && (data_len == 0u ||
                              data_len > core->profile.rx_payload_max))
                    drop = true;

                if (!drop) {
                    struct pbuf *p = pbuf_alloc(PBUF_RAW,
                                                (uint16_t)data_len,
                                                PBUF_POOL);
                    if (!p) {
                        core->rx_dropped++;
                    } else if (pbuf_take(p,
                                         core->rx_buf_va[id] +
                                             core->profile.header_size,
                                         (uint16_t)data_len) != ERR_OK) {
                        pbuf_free(p);
                        core->rx_dropped++;
                    } else {
                        batch[batch_n++] = p;
                    }
                } else {
                    core->rx_dropped++;
                }

                /* Refill the descriptor: the frame was copied out. */
                volatile struct vring_desc *desc = core->rx.desc;
                desc[id].addr = core->rx_buf_dma[id];
                desc[id].len = VIRTIO_NET_CORE_RX_BUF_SIZE;
                desc[id].flags = VRING_DESC_F_WRITE;
                desc[id].next = 0;
                uint16_t idx = avail->idx;
                vring_store16(&avail->ring[idx % core->rx.size],
                              (uint16_t)id);
                arch_wmb();
                __atomic_store_n(&avail->idx, (uint16_t)(idx + 1u),
                                 __ATOMIC_RELEASE);
                refilled = true;
            }

            if (core->rx_snapshot_valid &&
                core->rx_last_used_idx == core->rx_snapshot_end)
                core->rx_snapshot_valid = false;

            if (refilled && !core->rx_fault) {
                arch_wmb();
                if (core->ops && core->ops->notify_queue)
                    core->ops->notify_queue(core->ctx,
                                             VIRTIO_NET_CORE_RX_QUEUE);
            }
        }

        spin_unlock_irqrestore(&core->rx_lock, flags);

        /* Hand the frames to the stack outside the ring lock.  The gate
         * reference is held until the hand-off returns. */
        for (unsigned i = 0; i < batch_n; i++) {
            if (net_receive(dev, batch[i]) == 0)
                delivered++;
            else
                pbuf_free(batch[i]);
        }

        if (batch_n == 0u && !refilled)
            break;   /* nothing more to consume in this snapshot */
    }

    op_exit(core);
    return core->profile.poll_returns_delivered ? delivered : consumed;
}

/* ── Core lifecycle ─────────────────────────────────────────────────── */
void virtio_net_core_init(struct virtio_net_core *core,
                           const struct virtio_net_transport_ops *ops,
                           void *ctx,
                           const struct virtio_net_profile *profile)
{
    if (!core)
        return;
    memset(core, 0, sizeof(*core));
    core->ops = ops;
    core->ctx = ctx;
    if (profile)
        core->profile = *profile;
    spin_init(&core->op_lock);
    spin_init(&core->rx_lock);
    spin_init(&core->tx_lock);
}

int virtio_net_core_prepare_queues(struct virtio_net_core *core)
{
    if (!core || !core->ops || !core->ops->alloc_queue ||
        !core->ops->publish_queue)
        return -EINVAL;

    int rc = core->ops->alloc_queue(core->ctx, VIRTIO_NET_CORE_RX_QUEUE,
                                    &core->rx);
    if (rc != 0)
        return rc;
    core->rx_allocated = true;
    if (core->rx.size == 0u || core->rx.size > VIRTIO_NET_CORE_MAX_QUEUE)
        return -EINVAL;

    rc = core->ops->publish_queue(core->ctx, VIRTIO_NET_CORE_RX_QUEUE);
    if (rc != 0)
        return rc;
    core->rx_published = true;

    rc = core->ops->alloc_queue(core->ctx, VIRTIO_NET_CORE_TX_QUEUE,
                                &core->tx);
    if (rc != 0)
        return rc;
    core->tx_allocated = true;
    if (core->tx.size == 0u || core->tx.size > VIRTIO_NET_CORE_MAX_QUEUE)
        return -EINVAL;

    rc = core->ops->publish_queue(core->ctx, VIRTIO_NET_CORE_TX_QUEUE);
    if (rc != 0)
        return rc;
    core->tx_published = true;
    return 0;
}

int virtio_net_core_prefill_rx(struct virtio_net_core *core)
{
    if (!core || !core->rx.desc || !core->rx.avail)
        return -EINVAL;
    uint16_t size = core->rx.size;
    if (size == 0u || size > VIRTIO_NET_CORE_MAX_QUEUE)
        return -EINVAL;

    for (uint16_t i = 0; i < size; i++) {
        uint64_t pa = alloc_4k_page();
        if (!pa)
            return -ENOMEM;
        uint8_t *va = (uint8_t *)Phy_To_Virt((void *)(uintptr_t)pa);
        if (!va) {
            free_4k_page(pa);
            return -ENOMEM;
        }
        uint64_t dma_addr = 0;
        int map_rc = core_dma_map(core, pa, VIRTIO_NET_CORE_PAGE_SIZE, &dma_addr);
        if (map_rc != 0) {
            free_4k_page(pa);
            return map_rc;
        }
        core->rx_buf_pa[i] = pa;
        core->rx_buf_va[i] = va;
        core->rx_buf_dma[i] = dma_addr;
        volatile struct vring_desc *desc = core->rx.desc;
        desc[i].addr = dma_addr;
        desc[i].len = VIRTIO_NET_CORE_RX_BUF_SIZE;
        desc[i].flags = VRING_DESC_F_WRITE;
        desc[i].next = 0;
        vring_store16(&core->rx.avail->ring[i], i);
    }
    arch_wmb();
    __atomic_store_n(&core->rx.avail->idx, size, __ATOMIC_RELEASE);
    return 0;
}

int virtio_net_core_read_mac(struct virtio_net_core *core)
{
    if (!core || !core->ops || !core->ops->read_mac)
        return -ENOTSUP;
    return core->ops->read_mac(core->ctx, core->mac);
}

void virtio_net_core_suppress_queue_irqs(struct virtio_net_core *core)
{
    if (!core)
        return;
    if (core->rx.avail) {
        vring_store16(&core->rx.avail->flags,
                      (uint16_t)(vring_load16(&core->rx.avail->flags) |
                                 VRING_AVAIL_F_NO_INTERRUPT));
    }
    if (core->tx.avail) {
        vring_store16(&core->tx.avail->flags,
                      (uint16_t)(vring_load16(&core->tx.avail->flags) |
                                 VRING_AVAIL_F_NO_INTERRUPT));
    }
}

void virtio_net_core_kick_rx(struct virtio_net_core *core)
{
    if (!core || !core->ops || !core->ops->notify_queue)
        return;
    core->ops->notify_queue(core->ctx, VIRTIO_NET_CORE_RX_QUEUE);
}

int virtio_net_core_prepare_ndev(struct virtio_net_core *core,
                                  struct device *parent,
                                  enum nic_irq_mode mode)
{
    if (!core)
        return -EINVAL;
    struct net_device *ndev = kmalloc(sizeof(*ndev));
    if (!ndev)
        return -ENOMEM;
    memset(ndev, 0, sizeof(*ndev));
    memcpy(ndev->mac, core->mac, sizeof(ndev->mac));
    ndev->mtu = 1500;
    ndev->link_up = true;
    ndev->parent = parent;
    ndev->ops = &virtio_net_core_ops;
    ndev->priv = core;
    ndev->irq_mode = mode;
    core->ndev = ndev;
    core->irq_mode = mode;
    return 0;
}

int virtio_net_core_register_ndev(struct virtio_net_core *core)
{
    if (!core || !core->ndev)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    core->link_gate = true;    /* the registration queries the link */
    spin_unlock_irqrestore(&core->op_lock, flags);

    int rc = net_device_register(core->ndev);
    if (rc != 0) {
        flags = spin_lock_irqsave(&core->op_lock);
        core->link_gate = false;
        spin_unlock_irqrestore(&core->op_lock, flags);
        return rc;
    }

    flags = spin_lock_irqsave(&core->op_lock);
    core->published = true;
    core->ready = true;
    spin_unlock_irqrestore(&core->op_lock, flags);
    return 0;
}

void virtio_net_core_irq(struct virtio_net_core *core)
{
    if (!core)
        return;

    /* The transport acknowledges its IRQ bits first: an owned INTx or
     * MMIO interrupt must be cleared even when the data plane gate is
     * already closed. */
    bool ack_wake = false;
    if (core->ops && core->ops->ack_irq)
        ack_wake = core->ops->ack_irq(core->ctx);

    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    bool open = !core->stopping && !core->retired;
    /* Only an interrupt that acknowledged a defined bit counts: an
     * undefined status bit alone is neither counted nor a wake. */
    bool wake = ack_wake && open;
    if (wake && core->profile.report_irq_count)
        core->irq_count++;
    spin_unlock_irqrestore(&core->op_lock, flags);

    if (wake)
        sys_mbox_wake();
}

int virtio_net_core_stop(struct virtio_net_core *core)
{
    if (!core)
        return -EINVAL;
    if (core->retired)
        return DEVICE_UNSAFE;

    /* The transport may refuse the stop before anything changes. */
    if (core->ops && core->ops->stop_allowed) {
        int rc = core->ops->stop_allowed(core->ctx);
        if (rc != 0)
            return rc;
    }

    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    core->stopping = true;
    uint32_t active = core->active_ops;
    spin_unlock_irqrestore(&core->op_lock, flags);

    if (active != 0u)
        return -EAGAIN;   /* the gate is closed, every resource stays */

    /* Quiesce: the transport revokes its IRQ and confirms the reset.
     * DEVICE_UNSAFE keeps the rings and the packet pages. */
    if (core->ops && core->ops->quiesce) {
        int rc = core->ops->quiesce(core->ctx);
        if (rc != 0)
            return rc;
    }

    for (uint16_t i = 0; i < VIRTIO_NET_CORE_MAX_QUEUE; i++) {
        if (core->rx_buf_pa[i]) {
            free_4k_page(core->rx_buf_pa[i]);
            core->rx_buf_pa[i] = 0;
            core->rx_buf_va[i] = NULL;
            core->rx_buf_dma[i] = 0;
        }
        if (core->tx_buf_pa[i]) {
            free_4k_page(core->tx_buf_pa[i]);
            core->tx_buf_pa[i] = 0;
            core->tx_buf_va[i] = NULL;
            core->tx_busy[i] = false;
        }
    }
    core->tx_inflight = 0;

    if (core->ops && core->ops->free_queue) {
        core->ops->free_queue(core->ctx, VIRTIO_NET_CORE_RX_QUEUE);
        core->ops->free_queue(core->ctx, VIRTIO_NET_CORE_TX_QUEUE);
    }
    core->rx_allocated = core->rx_published = false;
    core->tx_allocated = core->tx_published = false;

    flags = spin_lock_irqsave(&core->op_lock);
    core->ready = false;
    spin_unlock_irqrestore(&core->op_lock, flags);
    return 0;
}

void virtio_net_core_retire(struct virtio_net_core *core)
{
    if (!core)
        return;
    uint64_t flags = spin_lock_irqsave(&core->op_lock);
    core->stopping = true;
    core->ready = false;
    core->retired = true;   /* terminal state, resources retained */
    spin_unlock_irqrestore(&core->op_lock, flags);
}

int virtio_net_core_release_ndev_boot(struct virtio_net_core *core)
{
    if (!core || !core->ndev)
        return -EINVAL;

    if (!core->published) {
        /* Never published: the object is ours to give back. */
        kfree(core->ndev);
        core->ndev = NULL;
        return 0;
    }

    int rc = net_device_unregister_boot(core->ndev);
    if (rc != 0)
        return rc;   /* the object stays registered and alive */

    kfree(core->ndev);
    core->ndev = NULL;
    core->published = false;
    return 0;
}
