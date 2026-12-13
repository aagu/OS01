/* kernel/driver/virtio_net_pci.c — architecture-neutral Modern VirtIO 1.0+
 * PCI network device driver (0x1af4:0x1041).
 *
 * Uses Modern VirtIO PCI transport (bus/virtio/virtio_pci.h), shared
 * virtio_net_core protocol engine, PCI DMA translation (pci_dma_translate),
 * and three-tier IRQ selection (MSI-X -> INTx via arch_irq_register_gsi -> Poll).
 */
#include <bus/pci/driver.h>
#include <bus/pci/msi.h>
#include <bus/pci/pci.h>
#include <bus/virtio/virtio_pci.h>
#include <driver/virtio_net_core.h>
#include <arch/irq.h>
#include <device/device.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <errno.h>
#include <string.h>

#define VIRTIO_NET_PCI_VENDOR       0x1AF4U
#define VIRTIO_NET_PCI_DEVICE       0x1041U

#define VIRTIO_NET_F_MAC            (1ULL << 5)
#define VIRTIO_NET_F_STATUS         (1ULL << 16)
#define VIRTIO_NET_S_LINK_UP        0x0001U

#define VIRTIO_NET_PCI_HDR_SIZE     12U
#define VIRTIO_NET_PCI_MAX_PAYLOAD  1514U
#define VIRTIO_NET_PCI_MIN_QSIZE    4U
#define VIRTIO_NET_PCI_MAX_QSIZE    64U
#define VIRTIO_NET_PCI_NUM_QUEUES   2U

struct virtio_net_pci_queue {
    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;
    void *desc_va;
    void *avail_va;
    void *used_va;
    uint16_t size;
    uint16_t notify_off;
    bool allocated;
};

struct virtio_net_pci_instance {
    struct pci_device *pdev;
    struct virtio_pci_modern vp;
    struct virtio_net_core core;
    struct virtio_net_pci_queue queues[VIRTIO_NET_PCI_NUM_QUEUES];
    uint64_t features;
    enum nic_irq_mode irq_mode;
    uint32_t intx_gsi;
    bool msix_allocated;
    bool msix_requested;
    bool intx_registered;
};

static uint16_t vnp_clamp_qsize(uint16_t max_q)
{
    if (max_q < VIRTIO_NET_PCI_MIN_QSIZE) {
        return 0U;
    }
    uint16_t q = max_q;
    if (q > VIRTIO_NET_PCI_MAX_QSIZE) {
        q = VIRTIO_NET_PCI_MAX_QSIZE;
    }
    /* Round down to power of two */
    uint16_t p = 1U;
    while ((uint16_t)(p << 1) <= q && (uint16_t)(p << 1) != 0U) {
        p <<= 1;
    }
    return (p >= VIRTIO_NET_PCI_MIN_QSIZE) ? p : 0U;
}

static void vnp_irq_handler(uint32_t irq, void *ctx, pt_regs_t *regs)
{
    (void)irq;
    (void)regs;
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst) {
        return;
    }
    virtio_net_core_irq(&inst->core);
}

static int vnp_alloc_queue(void *ctx, uint16_t index, struct virtio_net_ring_view *out)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst || !out || index >= VIRTIO_NET_PCI_NUM_QUEUES) {
        return -EINVAL;
    }
    struct virtio_net_pci_queue *q = &inst->queues[index];
    uint16_t max_q = virtio_pci_modern_queue_max_size(&inst->vp, index);
    uint16_t qsize = vnp_clamp_qsize(max_q);
    if (qsize == 0U) {
        return -ENOTSUP;
    }

    uint64_t desc_pa = alloc_4k_page();
    uint64_t avail_pa = alloc_4k_page();
    uint64_t used_pa = alloc_4k_page();
    if (!desc_pa || !avail_pa || !used_pa) {
        if (desc_pa) free_4k_page(desc_pa);
        if (avail_pa) free_4k_page(avail_pa);
        if (used_pa) free_4k_page(used_pa);
        return -ENOMEM;
    }

    void *desc_va = Phy_To_Virt((void *)(uintptr_t)desc_pa);
    void *avail_va = Phy_To_Virt((void *)(uintptr_t)avail_pa);
    void *used_va = Phy_To_Virt((void *)(uintptr_t)used_pa);
    if (!desc_va || !avail_va || !used_va) {
        free_4k_page(desc_pa);
        free_4k_page(avail_pa);
        free_4k_page(used_pa);
        return -ENOMEM;
    }

    memset(desc_va, 0, 4096U);
    memset(avail_va, 0, 4096U);
    memset(used_va, 0, 4096U);

    q->desc_pa = desc_pa;
    q->avail_pa = avail_pa;
    q->used_pa = used_pa;
    q->desc_va = desc_va;
    q->avail_va = avail_va;
    q->used_va = used_va;
    q->size = qsize;
    q->allocated = true;

    out->desc = (volatile struct vring_desc *)desc_va;
    out->avail = (volatile struct vring_avail *)avail_va;
    out->used = (volatile struct vring_used *)used_va;
    out->size = qsize;
    return 0;
}

static int vnp_publish_queue(void *ctx, uint16_t index)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst || index >= VIRTIO_NET_PCI_NUM_QUEUES) {
        return -EINVAL;
    }
    struct virtio_net_pci_queue *q = &inst->queues[index];
    if (!q->allocated) {
        return -EINVAL;
    }
    uint16_t msix_vec = (inst->irq_mode == NIC_MSIX) ? 0U : VIRTIO_MSI_NO_VECTOR;
    return virtio_pci_modern_queue_enable(&inst->vp, index, q->size,
                                          q->desc_pa, q->avail_pa, q->used_pa,
                                          msix_vec, &q->notify_off);
}

static void vnp_free_queue(void *ctx, uint16_t index)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst || index >= VIRTIO_NET_PCI_NUM_QUEUES) {
        return;
    }
    struct virtio_net_pci_queue *q = &inst->queues[index];
    if (!q->allocated) {
        return;
    }
    if (q->desc_pa) free_4k_page(q->desc_pa);
    if (q->avail_pa) free_4k_page(q->avail_pa);
    if (q->used_pa) free_4k_page(q->used_pa);
    memset(q, 0, sizeof(*q));
}

static void vnp_notify_queue(void *ctx, uint16_t index)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst || index >= VIRTIO_NET_PCI_NUM_QUEUES || !inst->queues[index].allocated) {
        return;
    }
    virtio_pci_modern_queue_notify(&inst->vp, index, inst->queues[index].notify_off);
}

static bool vnp_ack_irq(void *ctx)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst) {
        return false;
    }
    if (inst->irq_mode == NIC_MSIX) {
        return true;
    }
    if (inst->irq_mode == NIC_INTX) {
        return virtio_pci_modern_read_isr(&inst->vp) != 0U;
    }
    return false;
}

static int vnp_read_mac(void *ctx, uint8_t mac[6])
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst || !mac) {
        return -EINVAL;
    }
    if ((inst->features & VIRTIO_NET_F_MAC) == 0ULL || !inst->vp.device.base) {
        mac[0] = 0x52U; mac[1] = 0x54U; mac[2] = 0x00U;
        mac[3] = 0x12U; mac[4] = 0x34U; mac[5] = 0x56U;
        return 0;
    }
    for (uint32_t i = 0U; i < 6U; i++) {
        mac[i] = virtio_pci_modern_dev_read8(&inst->vp, i);
    }
    return 0;
}

static bool vnp_get_link(void *ctx)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst) {
        return false;
    }
    if ((inst->features & VIRTIO_NET_F_STATUS) == 0ULL || !inst->vp.device.base) {
        return true;
    }
    uint16_t st = virtio_pci_modern_dev_read16(&inst->vp, 6U);
    return (st & VIRTIO_NET_S_LINK_UP) != 0U;
}

static void vnp_release_irqs(struct virtio_net_pci_instance *inst)
{
    if (!inst || !inst->pdev) {
        return;
    }
    if (inst->msix_allocated) {
        pci_free_irq_vectors(inst->pdev);
        inst->msix_allocated = false;
        inst->msix_requested = false;
    }
    if (inst->intx_registered) {
        (void)pci_set_intx(inst->pdev, false);
        (void)arch_irq_unregister_gsi(inst->intx_gsi);
        inst->intx_registered = false;
        inst->intx_gsi = 0U;
    }
}

static int vnp_quiesce(void *ctx)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst) {
        return -EINVAL;
    }
    vnp_release_irqs(inst);
    virtio_pci_modern_reset(&inst->vp);
    if (virtio_pci_modern_get_status(&inst->vp) != 0U) {
        return DEVICE_UNSAFE;
    }
    return 0;
}

static int vnp_dma_map(void *ctx, uint64_t cpu_pa, uint64_t size, uint64_t *out_dma_addr)
{
    struct virtio_net_pci_instance *inst = (struct virtio_net_pci_instance *)ctx;
    if (!inst || !inst->pdev) {
        return -EINVAL;
    }
    return pci_dma_translate(inst->pdev, cpu_pa, size, out_dma_addr);
}

static const struct virtio_net_transport_ops s_vnp_ops = {
    .alloc_queue = vnp_alloc_queue,
    .publish_queue = vnp_publish_queue,
    .free_queue = vnp_free_queue,
    .notify_queue = vnp_notify_queue,
    .ack_irq = vnp_ack_irq,
    .read_mac = vnp_read_mac,
    .get_link = vnp_get_link,
    .stop_allowed = NULL,
    .quiesce = vnp_quiesce,
    .dma_map = vnp_dma_map,
};

static const struct virtio_net_profile s_vnp_profile = {
    .header_size = VIRTIO_NET_PCI_HDR_SIZE,
    .rx_payload_max = VIRTIO_NET_PCI_MAX_PAYLOAD,
    .poll_limit = 16U,
    .tx_reserved = 1U,
    .rx_num_buffers = true,
    .poll_returns_delivered = true,
    .poll_after_xmit = true,
    .report_irq_count = true,
};

static void vnp_setup_irqs(struct virtio_net_pci_instance *inst)
{
    /* Tier 1: MSI-X */
    int nvec = pci_alloc_irq_vectors(inst->pdev, 1U, 1U, PCI_IRQ_FLAG_MSIX);
    if (nvec >= 1) {
        inst->msix_allocated = true;
        if (pci_irq_request(inst->pdev, 0U, vnp_irq_handler, inst, "virtio-net-pci") == 0 &&
            virtio_pci_modern_set_config_msix(&inst->vp, VIRTIO_MSI_NO_VECTOR) == 0) {
            inst->msix_requested = true;
            inst->irq_mode = NIC_MSIX;
            return;
        }
        pci_free_irq_vectors(inst->pdev);
        inst->msix_allocated = false;
        inst->msix_requested = false;
    }

    /* Tier 2: INTx via arch_irq_register_gsi */
    uint32_t gsi = 0U;
    if (pci_route_gsi(inst->pdev, &gsi) == 0 &&
        arch_irq_register_gsi(gsi, vnp_irq_handler, inst, "virtio-net-pci") == 0) {
        if (pci_set_intx(inst->pdev, true) == 0) {
            inst->intx_gsi = gsi;
            inst->intx_registered = true;
            inst->irq_mode = NIC_INTX;
            return;
        }
        (void)arch_irq_unregister_gsi(gsi);
    }

    /* Tier 3: Poll fallback */
    inst->irq_mode = NIC_POLL;
    log_info("virtio-net-pci: %04x:%02x:%02x.%u falling back to polling mode\n",
             (unsigned int)inst->pdev->domain, (unsigned int)inst->pdev->bus,
             (unsigned int)inst->pdev->slot, (unsigned int)inst->pdev->fn);
}

static int virtio_net_pci_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev) {
        return -EINVAL;
    }

    struct virtio_net_pci_instance *inst = kmalloc(sizeof(*inst));
    if (!inst) {
        return -ENOMEM;
    }
    memset(inst, 0, sizeof(*inst));
    inst->pdev = pdev;
    inst->irq_mode = NIC_POLL;

    int rc = virtio_pci_modern_init(&inst->vp, pdev);
    if (rc != 0) {
        log_warn("virtio-net-pci: %04x:%02x:%02x.%u modern_init failed rc=%d\n",
                 (unsigned int)pdev->domain, (unsigned int)pdev->bus,
                 (unsigned int)pdev->slot, (unsigned int)pdev->fn, rc);
        kfree(inst);
        return rc;
    }

    virtio_pci_modern_reset(&inst->vp);
    virtio_pci_modern_set_status(&inst->vp, VIRTIO_PCI_STATUS_ACKNOWLEDGE);
    virtio_pci_modern_set_status(&inst->vp,
        (uint8_t)(VIRTIO_PCI_STATUS_ACKNOWLEDGE | VIRTIO_PCI_STATUS_DRIVER));

    uint64_t dev_feats = virtio_pci_modern_read_features(&inst->vp);
    uint64_t want = dev_feats & (VIRTIO_PCI_F_VERSION_1 | VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS);
    rc = virtio_pci_modern_finalize_features(&inst->vp, want);
    if (rc != 0) {
        log_warn("virtio-net-pci: %04x:%02x:%02x.%u finalize_features failed rc=%d\n",
                 (unsigned int)pdev->domain, (unsigned int)pdev->bus,
                 (unsigned int)pdev->slot, (unsigned int)pdev->fn, rc);
        virtio_pci_modern_set_status(&inst->vp, VIRTIO_PCI_STATUS_FAILED);
        kfree(inst);
        return rc;
    }
    inst->features = want;

    /* Select IRQ mode BEFORE queue publication so MSI-X vector 0 can be bound */
    vnp_setup_irqs(inst);

    virtio_net_core_init(&inst->core, &s_vnp_ops, inst, &s_vnp_profile);

    rc = virtio_net_core_prepare_queues(&inst->core);
    if (rc != 0) {
        goto fail_stop;
    }
    if (inst->irq_mode == NIC_POLL) {
        virtio_net_core_suppress_queue_irqs(&inst->core);
    }

    rc = virtio_net_core_read_mac(&inst->core);
    if (rc != 0) {
        goto fail_stop;
    }
    rc = virtio_net_core_prefill_rx(&inst->core);
    if (rc != 0) {
        goto fail_stop;
    }
    rc = virtio_net_core_prepare_ndev(&inst->core, &pdev->dev, inst->irq_mode);
    if (rc != 0) {
        goto fail_stop;
    }

    uint8_t st = virtio_pci_modern_get_status(&inst->vp);
    virtio_pci_modern_set_status(&inst->vp, (uint8_t)(st | VIRTIO_PCI_STATUS_DRIVER_OK));
    virtio_net_core_kick_rx(&inst->core);

    rc = virtio_net_core_register_ndev(&inst->core);
    if (rc != 0) {
        goto fail_stop;
    }

    pdev->driver_data = inst;
    log_info("virtio-net-pci: bound %04x:%02x:%02x.%u mode=%s mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
             (unsigned int)pdev->domain, (unsigned int)pdev->bus,
             (unsigned int)pdev->slot, (unsigned int)pdev->fn,
             inst->irq_mode == NIC_MSIX ? "msix" :
             (inst->irq_mode == NIC_INTX ? "intx" : "poll"),
             inst->core.mac[0], inst->core.mac[1], inst->core.mac[2],
             inst->core.mac[3], inst->core.mac[4], inst->core.mac[5]);
    return 0;

fail_stop:
    log_warn("virtio-net-pci: %04x:%02x:%02x.%u probe failed rc=%d\n",
             (unsigned int)pdev->domain, (unsigned int)pdev->bus,
             (unsigned int)pdev->slot, (unsigned int)pdev->fn, rc);
    if (virtio_net_core_stop(&inst->core) == DEVICE_UNSAFE) {
        virtio_net_core_retire(&inst->core);
        device_quarantine(&pdev->dev, inst);
        return DEVICE_UNSAFE;
    }
    (void)virtio_net_core_release_ndev_boot(&inst->core);
    virtio_pci_modern_set_status(&inst->vp, VIRTIO_PCI_STATUS_FAILED);
    kfree(inst);
    return rc;
}

static void virtio_net_pci_teardown(struct pci_device *pdev)
{
    if (!pdev || !pdev->driver_data) {
        return;
    }
    struct virtio_net_pci_instance *inst =
        (struct virtio_net_pci_instance *)pdev->driver_data;

    int rc = virtio_net_core_stop(&inst->core);
    if (rc == DEVICE_UNSAFE) {
        virtio_net_core_retire(&inst->core);
        device_quarantine(&pdev->dev, inst);
        return;
    }
    (void)virtio_net_core_release_ndev_boot(&inst->core);
    pdev->driver_data = NULL;
    kfree(inst);
}

static const struct pci_device_id virtio_net_pci_ids[] = {
    {
        .vendor = VIRTIO_NET_PCI_VENDOR,
        .device = VIRTIO_NET_PCI_DEVICE,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
    },
};

const struct pci_driver virtio_net_modern_pci_driver = {
    .name = "virtio-net-pci",
    .id_table = virtio_net_pci_ids,
    .id_count = 1U,
    .probe = virtio_net_pci_probe,
    .remove = virtio_net_pci_teardown,
    .shutdown = virtio_net_pci_teardown,
};

PCI_DRIVER_DECLARE(virtio_net_modern_pci_driver);
