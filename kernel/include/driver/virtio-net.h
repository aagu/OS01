// kernel/include/driver/virtio-net.h — VirtIO-net driver for OS01 (PCI Legacy)
#ifndef _DRIVER_VIRTIO_NET_H
#define _DRIVER_VIRTIO_NET_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <arch/spinlock.h>
#include <net/device.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <driver/virtio_net_core.h>

#include <arch/cpu.h>
#include <intr/interrupt.h>

struct Page;

// ── PCI IDs ─────────────────────────────────────────────────────
#define VIRTIO_PCI_VENDOR_ID             0x1AF4
#define VIRTIO_PCI_DEVICE_ID_NET_MODERN  0x1041  // modern only
#define VIRTIO_PCI_DEVICE_ID_NET_LEGACY  0x1000  // legacy/transitional

// ── Legacy virtio register offsets (from BAR0 IO base) ──────────
#define VIRTIO_LEGACY_HOST_FEATURES   0x00
#define VIRTIO_LEGACY_GUEST_FEATURES  0x04
#define VIRTIO_LEGACY_QUEUE_PFN       0x08
#define VIRTIO_LEGACY_QUEUE_SIZE      0x0C
#define VIRTIO_LEGACY_QUEUE_SELECT    0x0E
#define VIRTIO_LEGACY_QUEUE_NOTIFY    0x10
#define VIRTIO_LEGACY_DEVICE_STATUS   0x12
#define VIRTIO_LEGACY_ISR_STATUS      0x13

// ── Device Status bits ──────────────────────────────────────────
#define VIRTIO_STATUS_ACKNOWLEDGE        (1 << 0)
#define VIRTIO_STATUS_DRIVER             (1 << 1)
#define VIRTIO_STATUS_FAILED             (1 << 7)
#define VIRTIO_STATUS_FEATURES_OK        (1 << 3)
#define VIRTIO_STATUS_DRIVER_OK          (1 << 2)
#define VIRTIO_STATUS_DEVICE_NEEDS_RESET (1 << 6)

// ── Feature bits ────────────────────────────────────────────────
#define VIRTIO_F_VERSION_1          (1ULL << 32)
#define VIRTIO_NET_F_MAC            (1ULL << 5)   // device provides MAC
#define VIRTIO_NET_F_STATUS         (1ULL << 16)  // link status reporting

// ── Queue indices ───────────────────────────────────────────────
#define VIRTIO_NET_RX_QUEUE         0
#define VIRTIO_NET_TX_QUEUE         1

// ── ISR bits ────────────────────────────────────────────────────
#define VIRTIO_ISR_QUEUE_INTR     (1 << 0)
#define VIRTIO_ISR_DEVICE_INTR    (1 << 1)

// ── Protocol constants ──────────────────────────────────────────
#define VIRTIO_NET_VQ_SIZE     256    /* queue depth cap */
#define VIRTIO_NET_RX_BUF_SIZE 2048   /* RX descriptor length */
#define VIRTIO_NET_HDR_SIZE    10     /* legacy virtio_net_hdr */

/* The VFS bootstrap window flag.  It is true from fs_boot_prepare()
 * until kernel_start_userspace() ends the bootstrap, so it separates
 * the boot-time device teardown from the runtime one.  The definition
 * lives in kernel/fs/vfs.c; it is declared here so that a net driver
 * does not pull the VFS headers in. */
extern bool vfs_bootstrap_active(void);

// ── Driver instance state ───────────────────────────────────────
struct virtio_net_instance {
    struct pci_device *pdev;
    uint16_t           io_base;
    uint8_t            mac[6];

    // Published object (owned by the core).
    struct net_device *ndev;

    // Interrupt & mode.  irq_mode is the REAL mode of this instance and
    // stays private to the driver: net_device.irq_mode keeps its
    // historical zero value (NIC_MSIX) for /proc/netstat.
    enum nic_irq_mode  irq_mode;
    uint32_t           gsi;
    bool               irq_owned;
    bool               msix_owned;

    // The shared protocol core.
    struct virtio_net_core core;

    // Legacy ring allocation records: one 2 MiB region per queue.
    struct Page       *rx_page;
    struct Page       *tx_page;
    uint64_t           rx_phys;
    uint64_t           tx_phys;
    uint16_t           rx_qsize;
    uint16_t           tx_qsize;
    bool               rx_dma_published;   // the PFN reached the device
    bool               tx_dma_published;

    bool               initialized;
};

// ── Driver API ──────────────────────────────────────────────────
int   virtio_net_probe(struct pci_device *pdev, const struct pci_device_id *id);
void  virtio_net_remove(struct pci_device *pdev);
extern const struct pci_driver virtio_net_pci_driver;

#endif // _DRIVER_VIRTIO_NET_H
