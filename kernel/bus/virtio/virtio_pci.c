/* Architecture-neutral Modern VirtIO 1.0+ PCI transport (VirtIO 1.2 §4.1.4). */
#include <bus/virtio/virtio_pci.h>
#include <bus/pci/pci.h>
#include <bus/pci/devres.h>
#include <arch/barrier.h>
#include <errno.h>
#include <string.h>

#define VIRTIO_PCI_COMMON_MIN_LEN 0x38U

static inline uint8_t vp_mmio_read8(volatile uint8_t *base, uint32_t off)
{
    uint8_t v = *(volatile uint8_t *)(base + off);
    arch_rmb();
    return v;
}

static inline uint16_t vp_mmio_read16(volatile uint8_t *base, uint32_t off)
{
    uint16_t v = *(volatile uint16_t *)(base + off);
    arch_rmb();
    return v;
}

static inline uint32_t vp_mmio_read32(volatile uint8_t *base, uint32_t off)
{
    uint32_t v = *(volatile uint32_t *)(base + off);
    arch_rmb();
    return v;
}

static inline void vp_mmio_write8(volatile uint8_t *base, uint32_t off, uint8_t val)
{
    arch_wmb();
    *(volatile uint8_t *)(base + off) = val;
}

static inline void vp_mmio_write16(volatile uint8_t *base, uint32_t off, uint16_t val)
{
    arch_wmb();
    *(volatile uint16_t *)(base + off) = val;
}

static inline void vp_mmio_write32(volatile uint8_t *base, uint32_t off, uint32_t val)
{
    arch_wmb();
    *(volatile uint32_t *)(base + off) = val;
}

static int vp_map_cap_region(struct pci_device *pdev,
                             struct virtio_pci_cap_region *reg,
                             uint32_t min_len)
{
    if (!reg->present || reg->length < min_len) {
        return -ENOENT;
    }
    if (reg->bar >= 6U) {
        return -EINVAL;
    }
    void *va = NULL;
    int rc = devm_pci_iomap_range(pdev, reg->bar, reg->offset, reg->length, &va);
    if (rc != 0 || !va) {
        return (rc != 0) ? rc : -EIO;
    }
    reg->base = (volatile uint8_t *)va;
    return 0;
}

int virtio_pci_modern_init(struct virtio_pci_modern *vp, struct pci_device *pdev)
{
    if (!vp || !pdev) {
        return -EINVAL;
    }
    memset(vp, 0, sizeof(*vp));
    vp->pdev = pdev;

    uint32_t cmd_sts = 0U;
    int rc = pci_config_read32(pdev, 0x04U, &cmd_sts);
    if (rc != 0) {
        return rc;
    }
    if ((cmd_sts & (1U << 20)) == 0U) {
        return -ENOTSUP;
    }

    uint32_t cap_reg = 0U;
    rc = pci_config_read32(pdev, 0x34U, &cap_reg);
    if (rc != 0) {
        return rc;
    }

    uint64_t cap_visited[4] = { 0ULL, 0ULL, 0ULL, 0ULL };
    uint8_t ptr = (uint8_t)(cap_reg & 0xFCU);
    for (uint32_t steps = 0U; ptr >= 0x40U && steps < 48U; steps++) {
        uint32_t idx = (uint32_t)(ptr >> 6);
        uint64_t bit = 1ULL << (ptr & 63U);
        if ((cap_visited[idx] & bit) != 0ULL) {
            return -ELOOP;
        }
        cap_visited[idx] |= bit;

        uint32_t dw0 = 0U;
        rc = pci_config_read32(pdev, ptr, &dw0);
        if (rc != 0) {
            return rc;
        }
        uint8_t cap_id = (uint8_t)(dw0 & 0xFFU);
        uint8_t next = (uint8_t)((dw0 >> 8) & 0xFCU);
        uint8_t cap_len = (uint8_t)((dw0 >> 16) & 0xFFU);
        uint8_t cfg_type = (uint8_t)((dw0 >> 24) & 0xFFU);

        if (cap_id == 0x09U && cap_len >= 16U && (uint32_t)ptr + 16U <= 0x100U) {
            uint32_t dw1 = 0U, dw2 = 0U, dw3 = 0U;
            if (pci_config_read32(pdev, (uint16_t)(ptr + 4U), &dw1) != 0 ||
                pci_config_read32(pdev, (uint16_t)(ptr + 8U), &dw2) != 0 ||
                pci_config_read32(pdev, (uint16_t)(ptr + 12U), &dw3) != 0) {
                return -EIO;
            }
            uint8_t bar = (uint8_t)(dw1 & 0xFFU);
            struct virtio_pci_cap_region *dst = NULL;
            if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG && !vp->common.present) {
                dst = &vp->common;
            } else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG && !vp->notify.present) {
                if (cap_len < 20U || (uint32_t)ptr + 20U > 0x100U) {
                    return -EINVAL;
                }
                uint32_t mult = 0U;
                if (pci_config_read32(pdev, (uint16_t)(ptr + 16U), &mult) != 0) {
                    return -EIO;
                }
                vp->notify_off_multiplier = mult;
                dst = &vp->notify;
            } else if (cfg_type == VIRTIO_PCI_CAP_ISR_CFG && !vp->isr.present) {
                dst = &vp->isr;
            } else if (cfg_type == VIRTIO_PCI_CAP_DEVICE_CFG && !vp->device.present) {
                dst = &vp->device;
            }

            if (dst && bar < 6U && dw3 > 0U) {
                dst->present = true;
                dst->bar = bar;
                dst->offset = dw2;
                dst->length = dw3;
            }
        }
        ptr = next;
    }

    if (!vp->common.present || !vp->notify.present || !vp->isr.present) {
        return -ENOENT;
    }

    rc = vp_map_cap_region(pdev, &vp->common, VIRTIO_PCI_COMMON_MIN_LEN);
    if (rc != 0) {
        return rc;
    }
    rc = vp_map_cap_region(pdev, &vp->notify, 2U);
    if (rc != 0) {
        return rc;
    }
    rc = vp_map_cap_region(pdev, &vp->isr, 1U);
    if (rc != 0) {
        return rc;
    }
    if (vp->device.present) {
        rc = vp_map_cap_region(pdev, &vp->device, 1U);
        if (rc != 0) {
            return rc;
        }
    }

    rc = pci_set_decode(pdev, false, true);
    if (rc != 0) {
        return rc;
    }
    rc = pci_set_bus_master(pdev, true);
    if (rc != 0) {
        return rc;
    }

    return 0;
}

void virtio_pci_modern_reset(struct virtio_pci_modern *vp)
{
    if (!vp || !vp->common.base) {
        return;
    }
    vp_mmio_write8(vp->common.base, VIRTIO_PCI_COMMON_STATUS, 0U);
    (void)vp_mmio_read8(vp->common.base, VIRTIO_PCI_COMMON_STATUS);
}

uint8_t virtio_pci_modern_get_status(struct virtio_pci_modern *vp)
{
    if (!vp || !vp->common.base) {
        return 0U;
    }
    return vp_mmio_read8(vp->common.base, VIRTIO_PCI_COMMON_STATUS);
}

void virtio_pci_modern_set_status(struct virtio_pci_modern *vp, uint8_t status)
{
    if (!vp || !vp->common.base) {
        return;
    }
    vp_mmio_write8(vp->common.base, VIRTIO_PCI_COMMON_STATUS, status);
}

uint64_t virtio_pci_modern_read_features(struct virtio_pci_modern *vp)
{
    if (!vp || !vp->common.base) {
        return 0ULL;
    }
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_DFSELECT, 0U);
    uint32_t lo = vp_mmio_read32(vp->common.base, VIRTIO_PCI_COMMON_DF);
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_DFSELECT, 1U);
    uint32_t hi = vp_mmio_read32(vp->common.base, VIRTIO_PCI_COMMON_DF);
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

int virtio_pci_modern_finalize_features(struct virtio_pci_modern *vp, uint64_t features)
{
    if (!vp || !vp->common.base) {
        return -EINVAL;
    }
    if ((features & VIRTIO_PCI_F_VERSION_1) == 0ULL) {
        return -ENOTSUP;
    }
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_GFSELECT, 0U);
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_GF, (uint32_t)(features & 0xFFFFFFFFULL));
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_GFSELECT, 1U);
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_GF, (uint32_t)(features >> 32));

    uint8_t status = virtio_pci_modern_get_status(vp);
    virtio_pci_modern_set_status(vp, (uint8_t)(status | VIRTIO_PCI_STATUS_FEATURES_OK));
    if ((virtio_pci_modern_get_status(vp) & VIRTIO_PCI_STATUS_FEATURES_OK) == 0U) {
        return -ENOTSUP;
    }
    return 0;
}

int virtio_pci_modern_set_config_msix(struct virtio_pci_modern *vp, uint16_t vec)
{
    if (!vp || !vp->common.base) {
        return -EINVAL;
    }
    vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_MSIX, vec);
    uint16_t rb = vp_mmio_read16(vp->common.base, VIRTIO_PCI_COMMON_MSIX);
    if (vec != VIRTIO_MSI_NO_VECTOR && rb != vec) {
        return -EIO;
    }
    return 0;
}

uint16_t virtio_pci_modern_queue_max_size(struct virtio_pci_modern *vp, uint16_t qidx)
{
    if (!vp || !vp->common.base) {
        return 0U;
    }
    vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_Q_SELECT, qidx);
    return vp_mmio_read16(vp->common.base, VIRTIO_PCI_COMMON_Q_SIZE);
}

int virtio_pci_modern_queue_enable(struct virtio_pci_modern *vp,
                                   uint16_t qidx, uint16_t qsize,
                                   uint64_t desc_pa, uint64_t avail_pa, uint64_t used_pa,
                                   uint16_t msix_vec,
                                   uint16_t *out_notify_off)
{
    if (!vp || !vp->common.base || !vp->pdev || qsize == 0U ||
        desc_pa == 0ULL || avail_pa == 0ULL || used_pa == 0ULL) {
        return -EINVAL;
    }

    uint64_t desc_len = (uint64_t)qsize * 16ULL;
    uint64_t avail_len = 6ULL + (uint64_t)qsize * 2ULL;
    uint64_t used_len = 6ULL + (uint64_t)qsize * 8ULL;

    uint64_t desc_dma = 0ULL;
    uint64_t avail_dma = 0ULL;
    uint64_t used_dma = 0ULL;
    int rc = pci_dma_translate(vp->pdev, desc_pa, desc_len, &desc_dma);
    if (rc != 0) {
        return rc;
    }
    rc = pci_dma_translate(vp->pdev, avail_pa, avail_len, &avail_dma);
    if (rc != 0) {
        return rc;
    }
    rc = pci_dma_translate(vp->pdev, used_pa, used_len, &used_dma);
    if (rc != 0) {
        return rc;
    }

    vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_Q_SELECT, qidx);
    uint16_t max_q = vp_mmio_read16(vp->common.base, VIRTIO_PCI_COMMON_Q_SIZE);
    if (max_q == 0U || qsize > max_q) {
        return -EINVAL;
    }

    uint16_t notify_off = vp_mmio_read16(vp->common.base, VIRTIO_PCI_COMMON_Q_NOFF);
    uint64_t notify_byte_off = (uint64_t)notify_off * (uint64_t)vp->notify_off_multiplier;
    if (notify_byte_off > (uint64_t)vp->notify.length ||
        (uint64_t)vp->notify.length - notify_byte_off < 2ULL) {
        return -ERANGE;
    }

    vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_Q_SIZE, qsize);
    if (msix_vec != VIRTIO_MSI_NO_VECTOR) {
        vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_Q_MSIX, msix_vec);
        if (vp_mmio_read16(vp->common.base, VIRTIO_PCI_COMMON_Q_MSIX) != msix_vec) {
            return -EIO;
        }
    } else {
        vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_Q_MSIX, VIRTIO_MSI_NO_VECTOR);
    }

    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_Q_DESCLO, (uint32_t)(desc_dma & 0xFFFFFFFFULL));
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_Q_DESCHI, (uint32_t)(desc_dma >> 32));
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_Q_AVAILLO, (uint32_t)(avail_dma & 0xFFFFFFFFULL));
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_Q_AVAILHI, (uint32_t)(avail_dma >> 32));
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_Q_USEDLO, (uint32_t)(used_dma & 0xFFFFFFFFULL));
    vp_mmio_write32(vp->common.base, VIRTIO_PCI_COMMON_Q_USEDHI, (uint32_t)(used_dma >> 32));

    vp_mmio_write16(vp->common.base, VIRTIO_PCI_COMMON_Q_ENABLE, 1U);
    if (vp_mmio_read16(vp->common.base, VIRTIO_PCI_COMMON_Q_ENABLE) != 1U) {
        return -EIO;
    }

    if (out_notify_off) {
        *out_notify_off = notify_off;
    }
    return 0;
}

void virtio_pci_modern_queue_notify(struct virtio_pci_modern *vp,
                                    uint16_t qidx, uint16_t notify_off)
{
    if (!vp || !vp->notify.base) {
        return;
    }
    uint64_t byte_off = (uint64_t)notify_off * (uint64_t)vp->notify_off_multiplier;
    if (byte_off > (uint64_t)vp->notify.length ||
        (uint64_t)vp->notify.length - byte_off < 2ULL) {
        return;
    }
    vp_mmio_write16(vp->notify.base, (uint32_t)byte_off, qidx);
}

uint8_t virtio_pci_modern_read_isr(struct virtio_pci_modern *vp)
{
    if (!vp || !vp->isr.base) {
        return 0U;
    }
    return vp_mmio_read8(vp->isr.base, 0U);
}

uint8_t virtio_pci_modern_config_gen(struct virtio_pci_modern *vp)
{
    if (!vp || !vp->common.base) {
        return 0U;
    }
    return vp_mmio_read8(vp->common.base, VIRTIO_PCI_COMMON_CFGGEN);
}

uint8_t virtio_pci_modern_dev_read8(struct virtio_pci_modern *vp, uint32_t offset)
{
    if (!vp || !vp->device.base || offset >= vp->device.length) {
        return 0U;
    }
    return vp_mmio_read8(vp->device.base, offset);
}

uint16_t virtio_pci_modern_dev_read16(struct virtio_pci_modern *vp, uint32_t offset)
{
    if (!vp || !vp->device.base || offset > vp->device.length ||
        vp->device.length - offset < 2U) {
        return 0U;
    }
    return vp_mmio_read16(vp->device.base, offset);
}

uint32_t virtio_pci_modern_dev_read32(struct virtio_pci_modern *vp, uint32_t offset)
{
    if (!vp || !vp->device.base || offset > vp->device.length ||
        vp->device.length - offset < 4U) {
        return 0U;
    }
    return vp_mmio_read32(vp->device.base, offset);
}

void virtio_pci_modern_dev_write32(struct virtio_pci_modern *vp, uint32_t offset,
                                   uint32_t val)
{
    if (!vp || !vp->device.base || offset > vp->device.length ||
        vp->device.length - offset < 4U) {
        return;
    }
    vp_mmio_write32(vp->device.base, offset, val);
}
