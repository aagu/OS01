#ifndef _BUS_VIRTIO_VIRTIO_PCI_H
#define _BUS_VIRTIO_VIRTIO_PCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct pci_device;

/* VirtIO 1.2 PCI vendor-specific capability (ID = 0x09) cfg_type values */
#define VIRTIO_PCI_CAP_COMMON_CFG 1U
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2U
#define VIRTIO_PCI_CAP_ISR_CFG    3U
#define VIRTIO_PCI_CAP_DEVICE_CFG 4U
#define VIRTIO_PCI_CAP_PCI_CFG    5U

/* VirtIO 1.2 PCI Common Configuration register offsets */
#define VIRTIO_PCI_COMMON_DFSELECT      0x00U
#define VIRTIO_PCI_COMMON_DF            0x04U
#define VIRTIO_PCI_COMMON_GFSELECT      0x08U
#define VIRTIO_PCI_COMMON_GF            0x0CU
#define VIRTIO_PCI_COMMON_MSIX          0x10U
#define VIRTIO_PCI_COMMON_NUMQ          0x12U
#define VIRTIO_PCI_COMMON_STATUS        0x14U
#define VIRTIO_PCI_COMMON_CFGGEN        0x15U
#define VIRTIO_PCI_COMMON_Q_SELECT      0x16U
#define VIRTIO_PCI_COMMON_Q_SIZE        0x18U
#define VIRTIO_PCI_COMMON_Q_MSIX        0x1AU
#define VIRTIO_PCI_COMMON_Q_ENABLE      0x1CU
#define VIRTIO_PCI_COMMON_Q_NOFF        0x1EU
#define VIRTIO_PCI_COMMON_Q_DESCLO      0x20U
#define VIRTIO_PCI_COMMON_Q_DESCHI      0x24U
#define VIRTIO_PCI_COMMON_Q_AVAILLO     0x28U
#define VIRTIO_PCI_COMMON_Q_AVAILHI     0x2CU
#define VIRTIO_PCI_COMMON_Q_USEDLO      0x30U
#define VIRTIO_PCI_COMMON_Q_USEDHI      0x34U

/* VirtIO 1.2 device status bits */
#define VIRTIO_PCI_STATUS_ACKNOWLEDGE   0x01U
#define VIRTIO_PCI_STATUS_DRIVER        0x02U
#define VIRTIO_PCI_STATUS_DRIVER_OK     0x04U
#define VIRTIO_PCI_STATUS_FEATURES_OK   0x08U
#define VIRTIO_PCI_STATUS_FAILED        0x80U

/* VirtIO 1.2 mandatory modern feature bit (bit 32) */
#define VIRTIO_PCI_F_VERSION_1          (1ULL << 32)

/* Sentinel indicating no MSI-X vector bound */
#define VIRTIO_MSI_NO_VECTOR            0xFFFFU

struct virtio_pci_cap_region {
    bool present;
    uint8_t bar;
    uint32_t offset;
    uint32_t length;
    volatile uint8_t *base;
};

struct virtio_pci_modern {
    struct pci_device *pdev;
    struct virtio_pci_cap_region common;
    struct virtio_pci_cap_region notify;
    struct virtio_pci_cap_region isr;
    struct virtio_pci_cap_region device;
    uint32_t notify_off_multiplier;
};

int virtio_pci_modern_init(struct virtio_pci_modern *vp, struct pci_device *pdev);
void virtio_pci_modern_reset(struct virtio_pci_modern *vp);
uint8_t virtio_pci_modern_get_status(struct virtio_pci_modern *vp);
void virtio_pci_modern_set_status(struct virtio_pci_modern *vp, uint8_t status);
uint64_t virtio_pci_modern_read_features(struct virtio_pci_modern *vp);
int virtio_pci_modern_finalize_features(struct virtio_pci_modern *vp, uint64_t features);
int virtio_pci_modern_set_config_msix(struct virtio_pci_modern *vp, uint16_t vec);
uint16_t virtio_pci_modern_queue_max_size(struct virtio_pci_modern *vp, uint16_t qidx);
int virtio_pci_modern_queue_enable(struct virtio_pci_modern *vp,
                                   uint16_t qidx, uint16_t qsize,
                                   uint64_t desc_pa, uint64_t avail_pa, uint64_t used_pa,
                                   uint16_t msix_vec,
                                   uint16_t *out_notify_off);
void virtio_pci_modern_queue_notify(struct virtio_pci_modern *vp,
                                    uint16_t qidx, uint16_t notify_off);
uint8_t virtio_pci_modern_read_isr(struct virtio_pci_modern *vp);
uint8_t virtio_pci_modern_config_gen(struct virtio_pci_modern *vp);
uint8_t virtio_pci_modern_dev_read8(struct virtio_pci_modern *vp, uint32_t offset);
uint16_t virtio_pci_modern_dev_read16(struct virtio_pci_modern *vp, uint32_t offset);
uint32_t virtio_pci_modern_dev_read32(struct virtio_pci_modern *vp, uint32_t offset);
void virtio_pci_modern_dev_write32(struct virtio_pci_modern *vp, uint32_t offset,
                                   uint32_t val);

#endif /* _BUS_VIRTIO_VIRTIO_PCI_H */
