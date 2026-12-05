#ifndef OS01_DRIVER_VIRTIO_NET_MMIO_H
#define OS01_DRIVER_VIRTIO_NET_MMIO_H

/*
 * driver/virtio_net_mmio.h — virtio-net over modern virtio-mmio.
 *
 * One instance per transport slot.  The driver is architecture neutral:
 * slot discovery, early mapping and interrupt ownership go through
 * <arch/virtio_mmio.h>, register and ring mechanics through
 * <driver/virtio_mmio.h>.
 */

#include <driver/virtio_mmio.h>
#include <net/device.h>
#include <arch/spinlock.h>

#define VIRTIO_NET_MMIO_VQ_SIZE          64u   /* queue depth cap (power of two) */
#define VIRTIO_NET_MMIO_MIN_QSIZE        4u
#define VIRTIO_NET_MMIO_RX_BUF_SIZE      2048u /* RX descriptor length (buffer is one page) */
#define VIRTIO_NET_MMIO_HDR_SIZE         12u   /* modern virtio_net_hdr_mrg_rxbuf */
#define VIRTIO_NET_MMIO_MAX_FRAME        1600u /* same receive ceiling as the x86 driver */
#define VIRTIO_NET_MMIO_RESET_SPIN_LIMIT 1000000u /* reads while waiting for status 0 */
#define VIRTIO_NET_MMIO_CFG_RETRIES      4u    /* ConfigGeneration bracketing retries */
#define VIRTIO_NET_MMIO_POLL_BATCH       16u   /* local pbuf batch of one poll */

#define VIRTIO_NET_MMIO_DEVICE_ID        1u
/* Feature names carry the MMIO prefix: <driver/virtio-net.h> defines the
 * 64-bit PCI masks of the same features. */
#define VIRTIO_NET_MMIO_F_MAC            (1u << 5)  /* word 0 */
#define VIRTIO_NET_MMIO_F_STATUS         (1u << 16) /* word 0 */
#define VIRTIO_NET_MMIO_LINK_UP          1u         /* config status bit 0 */

#define VIRTIO_NET_MMIO_MAX_DEVS         4u

struct virtio_net_mmio_instance {
    struct virtio_mmio_dev  dev;
    struct virtio_mmio_ring rx, tx;
    uint16_t                rx_qsize, tx_qsize;
    uint8_t                 mac[6];
    bool                    have_status;   /* negotiated VIRTIO_NET_MMIO_F_STATUS */
    struct net_device      *ndev;
    uint32_t                intid;
    bool                    irq_owned;     /* only after arch_virtio_mmio_irq_request() == 0 */
    enum nic_irq_mode       irq_mode;      /* NIC_POLL / NIC_INTX */
    spinlock_T              tx_lock;       /* TX ring + tx_buf[] */
    spinlock_T              rx_lock;       /* RX ring + rx_buf[] + refill */
    spinlock_T              op_lock;       /* op gate: stopping + active_ops */
    uint32_t                active_ops;    /* xmit/poll_rx/get_link not yet left */
    bool                    stopping;      /* gate closed: new ops are refused */
    /* RX: descriptor i <-> rx_buf[i]; a refill writes the used id back into
     * the current avail slot. */
    uint64_t                rx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *rx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    /* TX: descriptor i <-> tx_buf[i]; tx_busy[i] = submitted, not reclaimed. */
    uint64_t                tx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *tx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    bool                    tx_busy[VIRTIO_NET_MMIO_VQ_SIZE];
    uint16_t                tx_inflight;
    bool                    rx_fault, tx_fault; /* set under the ring lock, until stop */
    volatile uint32_t       irq_count;     /* diagnostic counter */
    uint32_t                rx_dropped, rx_bad_id, tx_bad_id;
    bool                    warned_rx_bad_id, warned_tx_bad_id;
    uint16_t                rx_snapshot_end;
    bool                    rx_snapshot_valid;
    bool                    warned_undef_isr; /* undefined ISR bits warn once per instance */
    bool                    ready, retired;    /* ready gates publication; retired is control-only */
    bool                    reset_confirmed;   /* set after a successful stop */
};

int virtio_net_mmio_init(void);

#endif /* OS01_DRIVER_VIRTIO_NET_MMIO_H */
