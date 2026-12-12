// kernel/arch/x86_64/driver/virtio-net.c — VirtIO-net driver for OS01
// Uses the LEGACY transport via BAR0 IO ports.
//
// The protocol lives in the shared, architecture neutral core
// (kernel/driver/virtio_net_core.c); this file only owns the PCI side:
// discovery, the legacy register sequence, the ring allocation, the
// interrupt mode selection and the teardown containment rules.

#include <driver/virtio-net.h>
#include <driver/virtio_net_core.h>
#include <bus/pci/pci.h>
#include <bus/pci/msi.h>
#include <bus/pci/driver.h>
#include <net/device.h>
#include <device/test_fault.h>
#include <ipc/mbox.h>
#include <intr/interrupt.h>
#include <arch/spinlock.h>
#include <arch/barrier.h>
#include <arch/irq.h>
#include <log/log.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#ifndef OS01_HOST_TEST
#include <percpu/percpu.h>
#endif

// ── IO port helpers ───────────────────────────────────────────────────
#ifndef OS01_HOST_TEST
static inline uint32_t vio_in32(uint16_t port) { uint32_t v; __asm__("inl %1, %0":"=a"(v):"Nd"(port)); return v; }
static inline void vio_out32(uint16_t port, uint32_t v) { __asm__("outl %0, %1"::"a"(v),"Nd"(port)); }
static inline uint16_t vio_in16(uint16_t port) { uint16_t v; __asm__("inw %1, %0":"=a"(v):"Nd"(port)); return v; }
static inline void vio_out16(uint16_t port, uint16_t v) { __asm__("outw %0, %1"::"a"(v),"Nd"(port)); }
static inline uint8_t  vio_in8(uint16_t port)  { uint8_t v; __asm__("inb %1, %0":"=a"(v):"Nd"(port)); return v; }
static inline void vio_out8(uint16_t port, uint8_t v)  { __asm__("outb %0, %1"::"a"(v),"Nd"(port)); }
#endif

// ── Protocol profile ──────────────────────────────────────────────────
// The PCI Legacy differences from the virtio-mmio path are expressed
// here; the core never branches on the transport name.
static const struct virtio_net_profile virtio_net_pci_profile = {
    .header_size          = VIRTIO_NET_HDR_SIZE,   /* 10 */
    .rx_payload_max       = 1599,
    .poll_limit           = 64,
    .tx_reserved          = 1,                    /* one slot stays free */
    .rx_num_buffers       = false,                /* the 10-byte header has none */
    .poll_returns_delivered = false,              /* poll returns the consumed count */
    .poll_after_xmit      = true,
    .report_irq_count     = false,                /* PCI keeps the counter at 0 */
};

// ── Boot CPU check ────────────────────────────────────────────────────
// The legacy transport may only be torn down from the CPU that owns the
// interrupt.  The host fixture owns the answer, so both the BSP and the
// AP context are reachable from a host test.
#ifdef OS01_HOST_TEST
extern bool virtio_net_test_on_boot_cpu;
#endif

static bool virtio_net_on_boot_cpu(void)
{
#ifdef OS01_HOST_TEST
    return virtio_net_test_on_boot_cpu;
#else
    return this_cpu() != NULL && cpu_id() == 0u;
#endif
}

// ── Legacy ring layout ────────────────────────────────────────────────
// The legacy split ring is one contiguous region: the descriptor table
// at offset 0, the available ring right behind it and the used ring on
// the next 4 KiB boundary.
static uint32_t virtio_net_ring_used_offset(uint16_t qsize)
{
    uint32_t span = 16u * qsize + 4u + 2u * qsize;
    return (span + 4095u) & ~4095u;
}

// ── Transport callbacks ───────────────────────────────────────────────
static int virtio_net_alloc_queue(void *ctx, uint16_t index,
                                  struct virtio_net_ring_view *out)
{
    struct virtio_net_instance *inst = ctx;
    uint16_t io = inst->io_base;

    vio_out16(io + VIRTIO_LEGACY_QUEUE_SELECT, index);
    uint16_t qsize = vio_in16(io + VIRTIO_LEGACY_QUEUE_SIZE);
    if (qsize == 0u)
        return -EIO;
    if (qsize > VIRTIO_NET_VQ_SIZE)
        qsize = VIRTIO_NET_VQ_SIZE;

    struct Page *pages = alloc_pages(ZONE_NORMAL, 2, 0);
    if (!pages)
        return -ENOMEM;
    uint64_t phys = pages->phy_address;

    /* The legacy PFN register holds a page frame number: the base must
     * be 4 KiB aligned and the frame number must fit in 32 bits.  Both
     * are checked BEFORE the address is published. */
    if ((phys & 0xFFFULL) != 0ULL || (phys >> 12) > 0xFFFFFFFFULL) {
        free_pages(pages, 2);
        return -EIO;
    }
    uint8_t *base = (uint8_t *)Phy_To_Virt((void *)(uintptr_t)phys);
    if (!base) {
        free_pages(pages, 2);
        return -ENOMEM;
    }

    uint32_t desc_sz = 16u * qsize;
    uint32_t used_off = virtio_net_ring_used_offset(qsize);
    memset(base, 0, used_off + 4u + 8u * qsize);

    out->desc = (volatile struct vring_desc *)base;
    out->avail = (volatile struct vring_avail *)(base + desc_sz);
    out->used = (volatile struct vring_used *)(base + used_off);
    out->size = qsize;

    if (index == VIRTIO_NET_RX_QUEUE) {
        inst->rx_page = pages;
        inst->rx_phys = phys;
        inst->rx_qsize = qsize;
    } else {
        inst->tx_page = pages;
        inst->tx_phys = phys;
        inst->tx_qsize = qsize;
    }
    return 0;
}

static int virtio_net_publish_queue(void *ctx, uint16_t index)
{
    struct virtio_net_instance *inst = ctx;
    uint16_t io = inst->io_base;
    uint64_t phys = (index == VIRTIO_NET_RX_QUEUE) ? inst->rx_phys
                                                   : inst->tx_phys;
    uint16_t qsize = (index == VIRTIO_NET_RX_QUEUE) ? inst->rx_qsize
                                                     : inst->tx_qsize;
    if (phys == 0u || qsize == 0u)
        return -EIO;

    vio_out16(io + VIRTIO_LEGACY_QUEUE_SELECT, index);
    vio_out16(io + VIRTIO_LEGACY_QUEUE_SIZE, qsize);
    vio_out32(io + VIRTIO_LEGACY_QUEUE_PFN, (uint32_t)(phys >> 12));

    if (index == VIRTIO_NET_RX_QUEUE)
        inst->rx_dma_published = true;
    else
        inst->tx_dma_published = true;
    return 0;
}

static void virtio_net_free_queue(void *ctx, uint16_t index)
{
    struct virtio_net_instance *inst = ctx;
    /* free_queue is safe on a slot that was never allocated. */
    if (index == VIRTIO_NET_RX_QUEUE) {
        if (inst->rx_page) {
            free_pages(inst->rx_page, 2);
            inst->rx_page = NULL;
        }
        inst->rx_phys = 0;
        inst->rx_dma_published = false;
    } else {
        if (inst->tx_page) {
            free_pages(inst->tx_page, 2);
            inst->tx_page = NULL;
        }
        inst->tx_phys = 0;
        inst->tx_dma_published = false;
    }
}

static void virtio_net_notify_queue(void *ctx, uint16_t index)
{
    struct virtio_net_instance *inst = ctx;
    vio_out16(inst->io_base + VIRTIO_LEGACY_QUEUE_NOTIFY, index);
}

static bool virtio_net_ack_irq(void *ctx)
{
    struct virtio_net_instance *inst = ctx;
    /* An MSI/MSI-X callback IS the event; an INTx line is read to
     * clear and only the queue bit asks for a wake-up. */
    if (inst->msix_owned)
        return true;
    uint8_t isr = vio_in8(inst->io_base + VIRTIO_LEGACY_ISR_STATUS);
    return (isr & VIRTIO_ISR_QUEUE_INTR) != 0u;
}

static int virtio_net_read_mac(void *ctx, uint8_t mac[6])
{
    struct virtio_net_instance *inst = ctx;
    for (int i = 0; i < 6; i++)
        mac[i] = vio_in8(inst->io_base + 0x14 + i);
    return 0;
}

static bool virtio_net_get_link(void *ctx)
{
    (void)ctx;
    return true;
}

static int virtio_net_stop_allowed(void *ctx)
{
    struct virtio_net_instance *inst = ctx;
    /* An instance whose interrupt was installed on the boot CPU may
     * only be torn down there: both an INTx line and an MSI-X vector
     * are owned by the installing CPU. */
    if ((inst->irq_owned || inst->msix_owned) && !virtio_net_on_boot_cpu())
        return -EPERM;
    return 0;
}

// ── Teardown containment ──────────────────────────────────────────────
static bool virtio_net_reset_confirm(struct virtio_net_instance *inst)
{
    uint16_t io = inst->io_base;
    vio_out8(io + VIRTIO_LEGACY_DEVICE_STATUS, 0);
    return vio_in8(io + VIRTIO_LEGACY_DEVICE_STATUS) == 0u;
}

static void virtio_net_release_irq(struct virtio_net_instance *inst)
{
    if (inst->msix_owned) {
        pci_free_irq_vectors(inst->pdev);
        inst->msix_owned = false;
    }
    if (inst->irq_owned) {
        unregister_irq(inst->gsi);
        inst->irq_owned = false;
    }
    /* Check that the device stopped generating interrupts. */
    (void)pci_interrupts_disable(inst->pdev);
}

static bool virtio_net_master_off_confirm(struct virtio_net_instance *inst)
{
    struct pci_device *pdev = inst->pdev;
    if (pci_set_bus_master(pdev, false) != 0)
        return false;
    uint32_t cmd = 0;
    if (pci_config_read32(pdev, 0x04, &cmd) != 0)
        return false;
    return (cmd & (1u << 2)) == 0u;
}

static bool virtio_net_decode_off_confirm(struct virtio_net_instance *inst)
{
    struct pci_device *pdev = inst->pdev;
    if (pci_set_decode(pdev, false, false) != 0)
        return false;
    uint32_t cmd = 0;
    if (pci_config_read32(pdev, 0x04, &cmd) != 0)
        return false;
    return (cmd & 3u) == 0u;   /* I/O and MMIO decode cleared */
}

/* Bring the device to a confirmed quiet state.
 *
 * The reset is confirmed first: a device that does not settle to zero
 * may still raise interrupts, so its callback stays installed.  The
 * bus master bit is cleared and read back in every case, and the I/O
 * decode is only closed when no interrupt owner needs the
 * read-to-clear any more.
 */
static void virtio_net_contain(struct virtio_net_instance *inst,
                                bool *reset_ok, bool *master_ok,
                                bool *decode_ok)
{
    /* From the reset to the callback release the local interrupts stay
     * masked: an MSI callback is captured outside the lock and the INTx
     * unregister has local semantics. */
    arch_irq_state_t flags = arch_local_irq_save();
    *reset_ok = virtio_net_reset_confirm(inst);
    if (*reset_ok)
        virtio_net_release_irq(inst);
    arch_local_irq_restore(flags);

    if (!*reset_ok)
        log_err("virtio-net: reset not confirmed; callback and DMA kept\n");

    *master_ok = virtio_net_master_off_confirm(inst);

    *decode_ok = true;
    if (!inst->irq_owned)
        *decode_ok = virtio_net_decode_off_confirm(inst);
}

static int virtio_net_quiesce(void *ctx)
{
    struct virtio_net_instance *inst = ctx;
    bool reset_ok, master_ok, decode_ok;
    virtio_net_contain(inst, &reset_ok, &master_ok, &decode_ok);

    if (reset_ok && master_ok && decode_ok) {
        inst->core.ready = false;
        return 0;
    }

    bool dma_exposed = inst->rx_dma_published || inst->tx_dma_published;
    if (dma_exposed && !reset_ok && !master_ok)
        return DEVICE_UNSAFE;
    return -EIO;
}

static const struct virtio_net_transport_ops virtio_net_pci_ops = {
    .alloc_queue   = virtio_net_alloc_queue,
    .publish_queue = virtio_net_publish_queue,
    .free_queue    = virtio_net_free_queue,
    .notify_queue  = virtio_net_notify_queue,
    .ack_irq       = virtio_net_ack_irq,
    .read_mac      = virtio_net_read_mac,
    .get_link      = virtio_net_get_link,
    .stop_allowed  = virtio_net_stop_allowed,
    .quiesce       = virtio_net_quiesce,
};

// ── Hardware setup ─────────────────────────────────────────────────────
static int virtio_net_setup_hw(struct virtio_net_instance *inst)
{
    uint16_t io = inst->io_base;

    // 1. Reset device
    vio_out8(io + VIRTIO_LEGACY_DEVICE_STATUS, 0);

    // 2. Set ACKNOWLEDGE and DRIVER
    vio_out8(io + VIRTIO_LEGACY_DEVICE_STATUS, VIRTIO_STATUS_ACKNOWLEDGE);
    vio_out8(io + VIRTIO_LEGACY_DEVICE_STATUS,
             VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);

    // 3. Negotiate features
    uint32_t host_feat = vio_in32(io + VIRTIO_LEGACY_HOST_FEATURES);
    if (!(host_feat & VIRTIO_NET_F_MAC))
        return -EIO;
    uint32_t guest_feat = host_feat & (VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS);
    vio_out32(io + VIRTIO_LEGACY_GUEST_FEATURES, guest_feat);
    vio_out8(io + VIRTIO_LEGACY_DEVICE_STATUS,
             VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
             VIRTIO_STATUS_FEATURES_OK);
    if (!(vio_in8(io + VIRTIO_LEGACY_DEVICE_STATUS) & VIRTIO_STATUS_FEATURES_OK))
        return -EIO;

    // 4. Select the queues, allocate the rings and publish the PFNs
    int rc = virtio_net_core_prepare_queues(&inst->core);
    if (rc != 0)
        return rc;

    // 5. Pre-fill the RX ring with buffers
    rc = virtio_net_core_prefill_rx(&inst->core);
    if (rc != 0)
        return rc;

    // 6. DRIVER_OK
    vio_out8(io + VIRTIO_LEGACY_DEVICE_STATUS,
             VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER |
             VIRTIO_STATUS_FEATURES_OK | VIRTIO_STATUS_DRIVER_OK);

    // 7. Read the MAC address (before the MSI-X capability may move the
    //    configuration window)
    rc = virtio_net_core_read_mac(&inst->core);
    if (rc != 0)
        return rc;
    memcpy(inst->mac, inst->core.mac, sizeof(inst->mac));

    // 8. Notify the RX queue now that DRIVER_OK is set
    virtio_net_core_kick_rx(&inst->core);
    return 0;
}

// ── Interrupt entry points ─────────────────────────────────────────────
// The IRQ entry only hands the event to the core: acknowledging,
// counting and waking belong to the core.
static void virtio_net_handler(uint64_t nr, uint64_t param, pt_regs_t *regs)
{
    (void)nr; (void)regs;
    struct virtio_net_instance *inst =
        (struct virtio_net_instance *)(uintptr_t)param;
    if (!inst)
        return;
    virtio_net_core_irq(&inst->core);
}

static void virtio_net_msi_handler(uint32_t irq, void *ctx, pt_regs_t *regs)
{
    (void)irq; (void)regs;
    struct virtio_net_instance *inst = ctx;
    if (!inst)
        return;
    virtio_net_core_irq(&inst->core);
}

// ── Modern Driver Model Probe ──────────────────────────────────────────
int virtio_net_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    if (!pdev) return -EINVAL;

    uint16_t vnet_bdf = arch9_obs_bdf_encode(pdev->bus, pdev->slot, pdev->fn);
    arch9_fault_on_probe_begin_bdf(vnet_bdf, "virtio-net");

    // Validate device identity: reject modern-only or different vendor/device
    if (pdev->vendor != 0x1af4 || pdev->device != 0x1000) {
        arch9_fault_on_probe_unbound_after_id();
        return -ENODEV;
    }

    if (id) {
        if (id->vendor != 0x1af4 || id->device != 0x1000) {
            arch9_fault_on_probe_unbound_after_id();
            return -ENODEV;
        }
    } else {
        if (pci_match_id(&virtio_net_pci_driver, pdev) == NULL) {
            arch9_fault_on_probe_unbound_after_id();
            return -ENODEV;
        }
    }

    // Validate BAR0 kind: must be PCI_BAR_IO
    if (pdev->bars[0].kind != PCI_BAR_IO || !pdev->bars[0].valid)
        return -EINVAL;

    uint16_t io_base = (uint16_t)(pdev->bars[0].address & 0xFFFF);
    if (io_base == 0) return -EINVAL;

    int rc = pci_set_bus_master(pdev, true);
    if (rc != 0) return rc;

    rc = pci_set_decode(pdev, true, false);
    if (rc != 0) {
        pci_set_bus_master(pdev, false);
        return rc;
    }

    struct virtio_net_instance *inst = kmalloc(sizeof(struct virtio_net_instance));
    if (!inst) {
        pci_set_decode(pdev, false, false);
        pci_set_bus_master(pdev, false);
        return -ENOMEM;
    }
    memset(inst, 0, sizeof(*inst));

    inst->pdev = pdev;
    inst->io_base = io_base;
    virtio_net_core_init(&inst->core, &virtio_net_pci_ops, inst,
                         &virtio_net_pci_profile);

    rc = virtio_net_setup_hw(inst);
    if (rc != 0)
        goto err_unwind;

    pdev->driver_data = inst;

    // Interrupt mode selection:
    // 1. Try cross-arch MSI-X / MSI (skip under irq-conflict fault on 2nd NIC so INTx conflict path runs)
    bool force_intx_conflict = arch9_fault_should_force_irq_conflict() &&
                               arch9_fault_get_nic_probe_count() >= 1;
    if (!force_intx_conflict &&
        pci_alloc_irq_vectors(pdev, 1U, 1U, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI) > 0) {
        if (pci_irq_request(pdev, 0U, virtio_net_msi_handler, inst, "virtio-net") == 0) {
            bool msix_vec_ok = true;
            if (pdev->msi.mode == PCI_IRQ_MODE_MSIX) {
                vio_out16(io_base + 0x14U, 0U);
                vio_out16(io_base + VIRTIO_LEGACY_QUEUE_SELECT, VIRTIO_NET_RX_QUEUE);
                vio_out16(io_base + 0x16U, 0U);
                uint16_t rx_vec = vio_in16(io_base + 0x16U);
                vio_out16(io_base + VIRTIO_LEGACY_QUEUE_SELECT, VIRTIO_NET_TX_QUEUE);
                vio_out16(io_base + 0x16U, 0U);
                uint16_t tx_vec = vio_in16(io_base + 0x16U);
                msix_vec_ok = (rx_vec != 0xFFFFU && tx_vec != 0xFFFFU);
            }
            if (msix_vec_ok) {
                inst->irq_mode = NIC_MSIX;
                inst->gsi = 0;
                inst->msix_owned = true;
                inst->irq_owned = false;
                arch9_fault_record_card_msix();
            } else {
                pci_free_irq_vectors(pdev);
                pci_set_intx(pdev, true);
            }
        } else {
            pci_free_irq_vectors(pdev);
            pci_set_intx(pdev, true);
        }
    }

    // 2. If MSI-X/MSI not owned, route GSI and attempt INTx registration
    if (!inst->msix_owned) {
        uint32_t gsi = 0;
        int route_rc = pci_route_gsi(pdev, &gsi);
        if (route_rc == 0) {
            uint32_t gsi_to_register = gsi;
            /* ARCH-9 Task 11: irq-conflict fault.  Redirect the second
             * NIC's candidate GSI to the first card's already-held slot
             * so the natural register_irq "already occupied" rejection
             * path runs. */
            if (force_intx_conflict) {
                gsi_to_register = arch9_fault_get_first_card_gsi();
                log_info("virtio-net: irq-conflict fault: redirecting GSI %u to first-card slot %u\n",
                          gsi, gsi_to_register);
            }
            int irq_res = register_irq(gsi_to_register, NULL, &virtio_net_handler,
                                       (uint64_t)(uintptr_t)inst,
                                       IRQF_TRIGGER_LEVEL, "virtio-net");
            if (irq_res == 1) {
                inst->irq_mode = NIC_INTX;
                inst->gsi = gsi_to_register;
                inst->irq_owned = true;
                arch9_fault_record_card_gsi(gsi_to_register);
            } else {
                // Conflict: fall back to NIC_POLL without stealing or modifying the GSI
                inst->irq_mode = NIC_POLL;
                inst->gsi = gsi;
                inst->irq_owned = false;
            }
        } else {
            inst->irq_mode = NIC_POLL;
            inst->irq_owned = false;
        }
    }

    // Prepare the published object.  The core fills MAC, MTU, parent,
    // ops and priv; the adapter only records the observations that
    // belong to the PCI side.
    rc = virtio_net_core_prepare_ndev(&inst->core, &pdev->dev, inst->irq_mode);
    if (rc != 0)
        goto err_unwind;
    snprintf(inst->core.ndev->name, sizeof(inst->core.ndev->name),
             "eth%u", net_device_count());
    /* /proc/netstat keeps the historical PCI value: the real mode stays
     * private to the driver and lives in the core. */
    inst->core.ndev->irq_mode = NIC_MSIX;

    /* ARCH-9 Task 9: mark initialized BEFORE net_device_register so
     * that get_link() observes a live device during the register-time
     * link query.  Mirrors the e1000 change so DHCP starts at boot. */
    inst->initialized = 1;

    /* ARCH-9 Task 11: per-BDF observation — see e1000.c. */
    arch9_fault_on_adapter_register_bdf(vnet_bdf);

#ifdef OS01_TEST_FAULT
    /* ARCH-9 whole-branch final review: see kernel/arch/x86_64/driver/e1000.c.
     * Same per-NIC mode line so the matrix's irq-conflict case can
     * grep `arch9-irq-mode: ... nic=eth0 mode=INTX` and
     * `... nic=eth1 mode=POLL` as the second-card POLL marker. */
    log_info("arch9-irq-mode: bdf=%04x:%02x:%02x.%d nic=%s mode=%s\n",
              (unsigned)pdev->domain, (unsigned)pdev->bus,
              (unsigned)pdev->slot, (unsigned)pdev->fn,
              inst->core.ndev->name,
              inst->irq_mode == NIC_INTX ? "INTX" :
              inst->irq_mode == NIC_MSIX ? "MSIX" : "POLL");
#endif

    rc = virtio_net_core_register_ndev(&inst->core);
    if (rc != 0) {
        (void)virtio_net_core_release_ndev_boot(&inst->core);
        inst->ndev = NULL;
        goto err_unwind;
    }
    inst->ndev = inst->core.ndev;

    {
        uint32_t msi_irq = 0;
        if (inst->msix_owned) {
            (void)pci_irq_vector_info(pdev, 0U, &msi_irq, NULL);
        }
        log_info("virtio-net: %s irq_mode=%s irq=%u\n",
                 inst->ndev->name,
                 inst->irq_mode == NIC_MSIX ? "MSIX" :
                 inst->irq_mode == NIC_INTX ? "INTx" : "POLL",
                 inst->msix_owned ? msi_irq : inst->gsi);
    }
    return 0;

err_unwind:
    {
        /* The core releases the packet pages and the rings once the
         * device is confirmed quiet. */
        int stop_rc = virtio_net_core_stop(&inst->core);
        if (stop_rc != 0) {
            /* Not confirmed quiet: keep every resource and isolate the
             * device so it is never probed again. */
            device_quarantine(&pdev->dev, inst);
            pdev->dev.quarantined = true;
            pdev->driver_data = inst;
            if (stop_rc == DEVICE_UNSAFE)
                return DEVICE_UNSAFE;
            return -EIO;
        }
    }
    if (inst->core.ndev) {
        (void)virtio_net_core_release_ndev_boot(&inst->core);
        inst->ndev = NULL;
    }
    kfree(inst);
    pdev->driver_data = NULL;
    return rc;
}

// ── Controlled Teardown & Quarantine ──────────────────────────────────
/* The published object may only be taken back inside the boot window:
 * a runtime remove keeps the object and the owner and isolates the
 * device so that it is not bound again. */
static bool virtio_net_boot_window_open(void)
{
    arch_irq_state_t flags = arch_local_irq_save();
    bool open = virtio_net_on_boot_cpu() && vfs_bootstrap_active();
    arch_local_irq_restore(flags);
    return open;
}

void virtio_net_remove(struct pci_device *pdev)
{
    if (!pdev) return;
    struct virtio_net_instance *inst = (struct virtio_net_instance *)pdev->driver_data;
    if (!inst) return;

    int rc = virtio_net_core_stop(&inst->core);
    if (rc == -EAGAIN || rc == -EPERM) {
        /* A stack hand-off is still in flight, or the caller is on the
         * wrong CPU: the void entry cannot wait.  The gate is closed,
         * the instance is retired and the device is isolated. */
        virtio_net_core_retire(&inst->core);
        device_quarantine(&pdev->dev, inst);
        pdev->dev.quarantined = true;
        return;
    }
    if (rc == DEVICE_UNSAFE || rc == -EIO) {
        /* The device did not reach a confirmed quiet state: the callback
         * context, the rings and the packet pages stay. */
        device_quarantine(&pdev->dev, inst);
        pdev->dev.quarantined = true;
        return;
    }

    if (inst->core.published) {
        if (!virtio_net_boot_window_open()) {
            /* Runtime remove: keep the published object and the owner. */
            log_warn("virtio-net: runtime remove keeps %s published\n",
                     inst->ndev ? inst->ndev->name : "eth?");
            device_quarantine(&pdev->dev, inst);
            pdev->dev.quarantined = true;
            return;
        }
        int urc = virtio_net_core_release_ndev_boot(&inst->core);
        if (urc != 0) {
            /* The unregister failed: the object stays and the device is
             * isolated. */
            device_quarantine(&pdev->dev, inst);
            pdev->dev.quarantined = true;
            return;
        }
        inst->ndev = NULL;
    }

    pdev->driver_data = NULL;
    kfree(inst);
}

// ── Driver Descriptor ──────────────────────────────────────────────────
static const struct pci_device_id virtio_net_ids[] = {
    {
        .vendor = 0x1af4,
        .device = 0x1000,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = 0,
        .class_mask = 0,
    },
};

static void virtio_net_shutdown(struct pci_device *pdev)
{
    if (!pdev)
        return;
    struct virtio_net_instance *inst = (struct virtio_net_instance *)pdev->driver_data;
    if (!inst)
        return;

    int rc = virtio_net_core_stop(&inst->core);
    if (rc == -EAGAIN || rc == -EPERM) {
        virtio_net_core_retire(&inst->core);
        device_quarantine(&pdev->dev, inst);
        pdev->dev.quarantined = true;
        return;
    }
    if (rc == DEVICE_UNSAFE || rc == -EIO) {
        device_quarantine(&pdev->dev, inst);
        pdev->dev.quarantined = true;
        return;
    }
    /* The published NIC object and its owner survive a system
     * shutdown. */
    pci_interrupts_disable(pdev);
    pci_set_bus_master(pdev, false);
}

const struct pci_driver virtio_net_pci_driver = {
    .name = "virtio-net",
    .id_table = virtio_net_ids,
    .id_count = sizeof(virtio_net_ids) / sizeof(virtio_net_ids[0]),
    .probe = virtio_net_probe,
    .remove = virtio_net_remove,
    .shutdown = virtio_net_shutdown,
};

PCI_DRIVER_DECLARE(virtio_net_pci_driver);
