/* kernel/include/driver/virtio_net_core.h — shared VirtIO-net protocol core.
 *
 * The core owns the virtio-net protocol: packet header handling, pbuf
 * ownership, split-ring data plane, net_device publication and the
 * operation gate.  It is architecture neutral and transport agnostic:
 * a transport supplies ring views, DMA pages and a handful of
 * callbacks, and never appears in this header.
 *
 * Transports:
 *   - PCI Legacy  (kernel/arch/x86_64/driver/virtio-net.c)
 *   - virtio-mmio (kernel/driver/virtio_net_mmio.c)
 */
#ifndef OS01_DRIVER_VIRTIO_NET_CORE_H
#define OS01_DRIVER_VIRTIO_NET_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include <arch/spinlock.h>
#include <bus/virtio/vring.h>
#include <net/device.h>

/* ── Protocol constants ────────────────────────────────────────────── */
#define VIRTIO_NET_CORE_RX_QUEUE      0u
#define VIRTIO_NET_CORE_TX_QUEUE      1u

/* RX descriptor length: one 4 KiB page carries the header and payload. */
#define VIRTIO_NET_CORE_RX_BUF_SIZE   2048u

/* A TX frame plus its header must fit in one 4 KiB page. */
#define VIRTIO_NET_CORE_PAGE_SIZE     4096u

/* Deepest split queue the core supports (the pre-check bitmap covers
 * exactly 256 descriptor ids). */
#define VIRTIO_NET_CORE_MAX_QUEUE     256u

/* Local pbuf batch handed to the stack outside the ring lock. */
#define VIRTIO_NET_CORE_RX_BATCH      16u

/* ── Ring view ─────────────────────────────────────────────────────── */
/* The CPU view of one split ring.  The transport owns the memory and
 * guarantees that desc/avail/used stay valid until free_queue(). */
struct virtio_net_ring_view {
    volatile struct vring_desc *desc;
    volatile struct vring_avail *avail;
    volatile struct vring_used *used;
    uint16_t size;
};

/* ── Transport contract ────────────────────────────────────────────── */
/* Every callback is optional except alloc_queue/publish_queue/
 * notify_queue; NULL callbacks degrade to "no link source", "stop is
 * always allowed" and "quiesce succeeds". */
struct virtio_net_transport_ops {
    /* Allocate one queue and hand back its ring view. */
    int  (*alloc_queue)(void *ctx, uint16_t index, struct virtio_net_ring_view *out);
    /* Publish the queue address to the device. */
    int  (*publish_queue)(void *ctx, uint16_t index);
    /* Release a queue; safe on a slot that was never allocated. */
    void (*free_queue)(void *ctx, uint16_t index);
    /* Ring the doorbell for one queue. */
    void (*notify_queue)(void *ctx, uint16_t index);
    /* Acknowledge the transport IRQ; returns whether the stack should
     * be woken.  Called before any counting or wake decision. */
    bool (*ack_irq)(void *ctx);
    /* Read the configured MAC address. */
    int  (*read_mac)(void *ctx, uint8_t mac[6]);
    /* Current link state. */
    bool (*get_link)(void *ctx);
    /* May the caller stop this instance right now?  A non-zero return
     * (e.g. -EPERM from an AP) leaves the core state untouched. */
    int  (*stop_allowed)(void *ctx);
    /* Confirm that the device is quiet: IRQ revoked and the device
     * reset read back zero.  DEVICE_UNSAFE keeps every resource. */
    int  (*quiesce)(void *ctx);
    /* Optional CPU PA -> bus DMA address translation (NULL = identity). */
    int  (*dma_map)(void *ctx, uint64_t cpu_pa, uint64_t size, uint64_t *out_dma_addr);
};

/* ── Transport profile ─────────────────────────────────────────────── */
/* The protocol differences between the two transports are expressed
 * here, never by branching on the transport name. */
struct virtio_net_profile {
    uint16_t header_size;         /* virtio_net_hdr length in bytes */
    uint16_t rx_payload_max;      /* largest accepted RX payload */
    uint16_t poll_limit;          /* frames consumed by one poll */
    uint16_t tx_reserved;         /* queue slots kept unused */
    bool     rx_num_buffers;      /* the header carries num_buffers */
    bool     poll_returns_delivered; /* poll returns delivered, not consumed */
    bool     poll_after_xmit;      /* poll the RX queue after a TX submit */
    bool     report_irq_count;     /* expose the IRQ counter */
};

/* ── Core instance ─────────────────────────────────────────────────── */
struct virtio_net_core {
    const struct virtio_net_transport_ops *ops;
    void                    *ctx;
    struct virtio_net_profile profile;

    /* Rings */
    struct virtio_net_ring_view rx;
    struct virtio_net_ring_view tx;
    bool rx_allocated, rx_published;
    bool tx_allocated, tx_published;

    /* Operation gate: stops new I/O, counts the admitted operations. */
    spinlock_T op_lock;
    spinlock_T rx_lock;
    spinlock_T tx_lock;
    uint32_t   active_ops;
    bool       ready;      /* data plane may be used */
    bool       stopping;   /* gate closed */
    bool       retired;    /* terminal state, resources retained */
    bool       link_gate;  /* get_link may consult the transport */
    bool       published;  /* the net_device reached the registry */

    /* RX */
    uint64_t rx_buf_pa[VIRTIO_NET_CORE_MAX_QUEUE];
    uint8_t *rx_buf_va[VIRTIO_NET_CORE_MAX_QUEUE];
    uint64_t rx_buf_dma[VIRTIO_NET_CORE_MAX_QUEUE];
    uint16_t rx_last_used_idx;
    uint16_t rx_snapshot_end;
    bool     rx_snapshot_valid;
    bool     rx_fault;
    bool     tx_fault;
    bool     warned_rx_fault;
    bool     warned_tx_fault;

    /* TX */
    uint64_t tx_buf_pa[VIRTIO_NET_CORE_MAX_QUEUE];
    uint8_t *tx_buf_va[VIRTIO_NET_CORE_MAX_QUEUE];
    bool     tx_busy[VIRTIO_NET_CORE_MAX_QUEUE];
    uint16_t tx_inflight;
    uint16_t tx_last_used_idx;

    /* Published object */
    uint8_t           mac[6];
    struct net_device *ndev;
    enum nic_irq_mode  irq_mode;   /* the real mode, private to the core */
    uint32_t           irq_count;

    /* Diagnostics */
    uint32_t rx_dropped;
    uint32_t rx_bad_id;
    uint32_t tx_bad_id;
};

/* ── Core API ──────────────────────────────────────────────────────── */
void virtio_net_core_init(struct virtio_net_core *core,
                           const struct virtio_net_transport_ops *ops,
                           void *ctx,
                           const struct virtio_net_profile *profile);
int  virtio_net_core_prepare_queues(struct virtio_net_core *core);
int  virtio_net_core_prefill_rx(struct virtio_net_core *core);
int  virtio_net_core_read_mac(struct virtio_net_core *core);
void virtio_net_core_suppress_queue_irqs(struct virtio_net_core *core);
void virtio_net_core_kick_rx(struct virtio_net_core *core);
int  virtio_net_core_prepare_ndev(struct virtio_net_core *core,
                                  struct device *parent, enum nic_irq_mode mode);
int  virtio_net_core_register_ndev(struct virtio_net_core *core);
void virtio_net_core_irq(struct virtio_net_core *core);
int  virtio_net_core_stop(struct virtio_net_core *core);
void virtio_net_core_retire(struct virtio_net_core *core);
int  virtio_net_core_release_ndev_boot(struct virtio_net_core *core);

#endif /* OS01_DRIVER_VIRTIO_NET_CORE_H */
