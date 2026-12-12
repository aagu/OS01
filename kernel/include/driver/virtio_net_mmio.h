#ifndef OS01_DRIVER_VIRTIO_NET_MMIO_H
#define OS01_DRIVER_VIRTIO_NET_MMIO_H

/*
 * driver/virtio_net_mmio.h — virtio-net over modern virtio-mmio.
 *
 * One instance per transport slot.  The adapter is architecture neutral:
 * slot discovery, early mapping and interrupt ownership go through
 * <arch/virtio_mmio.h>, register and ring mechanics through
 * <driver/virtio_mmio.h>, and the protocol (rings, pbufs, net_device,
 * stop) through the shared core in <driver/virtio_net_core.h>.
 */

#include <driver/virtio_mmio.h>
#include <driver/virtio_net_core.h>
#include <arch/virtio_mmio.h>
#include <net/device.h>

#define VIRTIO_NET_MMIO_VQ_SIZE          64u   /* queue depth cap (power of two) */
#define VIRTIO_NET_MMIO_MIN_QSIZE        4u
#define VIRTIO_NET_MMIO_RX_BUF_SIZE      2048u /* RX descriptor length (buffer is one page) */
#define VIRTIO_NET_MMIO_HDR_SIZE         12u   /* modern virtio_net_hdr_mrg_rxbuf */
#define VIRTIO_NET_MMIO_MAX_FRAME        1600u /* largest accepted RX payload */
#define VIRTIO_NET_MMIO_RESET_SPIN_LIMIT 1000000u /* reads while waiting for status 0 */
#define VIRTIO_NET_MMIO_CFG_RETRIES      4u    /* ConfigGeneration bracketing retries */
#define VIRTIO_NET_MMIO_POLL_BATCH       16u   /* frames consumed by one poll */

#define VIRTIO_NET_MMIO_DEVICE_ID        1u
/* Feature names carry the MMIO prefix: <driver/virtio-net.h> defines the
 * 64-bit PCI masks of the same features. */
#define VIRTIO_NET_MMIO_F_MAC            (1u << 5)  /* word 0 */
#define VIRTIO_NET_MMIO_F_STATUS         (1u << 16) /* word 0 */
#define VIRTIO_NET_MMIO_LINK_UP          1u         /* config status bit 0 */

#define VIRTIO_NET_MMIO_MAX_DEVS         4u

/* One slot: the transport device, both ring allocations, the interrupt
 * ownership and the protocol core. */
struct virtio_net_mmio_instance {
    struct virtio_mmio_dev        dev;
    struct virtio_mmio_ring       rx, tx;
    uint16_t                      rx_qsize, tx_qsize;
    struct arch_virtio_mmio_slot  slot;
    uint32_t                      intid;
    bool                          irq_owned;   /* only after arch_virtio_mmio_irq_request() == 0 */
    enum nic_irq_mode             irq_mode;    /* NIC_POLL / NIC_INTX */
    bool                          have_status; /* negotiated VIRTIO_NET_MMIO_F_STATUS */
    bool                          warned_undef_isr; /* undefined ISR bits warn once per instance */
    bool                          retired;     /* initial reset timeout: the slot is never probed again */
    bool                          reset_confirmed; /* a teardown confirmed status 0 */
    struct virtio_net_core        core;
};

int virtio_net_mmio_init(void);

#endif /* OS01_DRIVER_VIRTIO_NET_MMIO_H */
