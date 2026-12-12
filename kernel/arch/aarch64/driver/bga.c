/*
 * kernel/arch/aarch64/driver/bga.c
 *
 * PCIe Bochs Display (QEMU -device bochs-display) MMIO backend for aarch64.
 * Provides bga_filter_modes() and bga_apply_mode() via BAR2 DISPI MMIO
 * registers (+0x500) so setres / FBIOGET_MODES / FBIOSET_MODE work on aarch64.
 */

#include <driver/bga.h>
#include <driver/fb_cache.h>
#include <driver/fb_state.h>
#include <driver/fb_test.h>
#include <arch/aarch64/pcie.h>
#include <arch/fb_copy.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <core/printk.h>
#include <log/log.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define BOCHS_MMIO_VBE_OFFSET 0x0500U
#define BOCHS_MMIO_BAR_INDEX  2U
#define BOCHS_VRAM_BAR_INDEX  0U
#define BOCHS_MMIO_MIN_SIZE   0x1000ULL

static bool s_bochs_bound = false;
static volatile uint8_t *s_mmio_base = NULL;

static uint16_t mmio_dispi_read16(uint16_t index)
{
    volatile const uint16_t *reg = (volatile const uint16_t *)
        (s_mmio_base + BOCHS_MMIO_VBE_OFFSET + ((uint32_t)index << 1));
    return *reg;
}

static void mmio_dispi_write16(uint16_t index, uint16_t val)
{
    volatile uint16_t *reg = (volatile uint16_t *)
        (s_mmio_base + BOCHS_MMIO_VBE_OFFSET + ((uint32_t)index << 1));
    *reg = val;
}

static const struct bochs_dispi_ops s_mmio_dispi_ops = {
    .read16  = mmio_dispi_read16,
    .write16 = mmio_dispi_write16,
};

static int bochs_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev) {
        return -EINVAL;
    }
    if (s_bochs_bound) {
        return -ENODEV;
    }

    const struct pci_bar *vram_bar = &pdev->bars[BOCHS_VRAM_BAR_INDEX];
    const struct pci_bar *mmio_bar = &pdev->bars[BOCHS_MMIO_BAR_INDEX];
    if (!vram_bar->valid ||
        (vram_bar->kind != PCI_BAR_MMIO32 && vram_bar->kind != PCI_BAR_MMIO64)) {
        log_warn("[bochs-display] invalid BAR0 kind=%d valid=%d\n",
                 (int)vram_bar->kind, (int)vram_bar->valid);
        return -ENODEV;
    }
    if (!mmio_bar->valid ||
        (mmio_bar->kind != PCI_BAR_MMIO32 && mmio_bar->kind != PCI_BAR_MMIO64)) {
        log_warn("[bochs-display] invalid BAR2 kind=%d valid=%d\n",
                 (int)mmio_bar->kind, (int)mmio_bar->valid);
        return -ENODEV;
    }

    /* Consume the BAR0 size measured during PCI enumeration (or cached from
     * early preparation); do not perform a second config-write probe here. */
    uint64_t vram_bar_size = vram_bar->size;
    if (vram_bar_size == 0ULL) {
        log_warn("[bochs-display] BAR0 size=0 (preserving GOP/no-fb)\n");
        return -ENODEV;
    }
    uint64_t mapped_vram_limit = (vram_bar_size > 0x4000000ULL)
                                     ? 0x4000000ULL
                                     : vram_bar_size;

    /* If another framebuffer (e.g. ramfb) is already active at a different
     * physical address, do not hijack it. */
    bool has_gop = (Pos.FB_addr != NULL);
    if (has_gop && vram_bar->address != (uint64_t)(uintptr_t)Pos.Phy_addr) {
        return -ENODEV;
    }

    /* Ensure PCI memory space decoding is enabled (EDK2 may leave
     * bochs-display disabled if no GOP driver bound to it). */
    uint32_t cmd_status = 0;
    if (pci_config_read32(pdev, 0x04U, &cmd_status) != 0) {
        return -ENODEV;
    }
    uint16_t orig_cmd = (uint16_t)(cmd_status & 0xFFFFU);
    if ((orig_cmd & 0x02U) == 0U) {
        if (pci_config_write32(pdev, 0x04U, (uint32_t)(orig_cmd | 0x02U)) != 0) {
            return -ENODEV;
        }
    }

    void *mmio_va = NULL;
    int mmio_rc = pci_iomap_range(pdev, BOCHS_MMIO_BAR_INDEX, 0ULL, BOCHS_MMIO_MIN_SIZE, &mmio_va);
    if (mmio_rc != 0 || !mmio_va) {
        log_warn("[bochs-display] BAR2 iomap failed rc=%d addr=0x%llx\n",
                 mmio_rc, (unsigned long long)mmio_bar->address);
        return -ENODEV;
    }
    s_mmio_base = (volatile uint8_t *)mmio_va;

    /* DISPI handshake & capability probe (QEMU -device bochs-display returns
     * 0 for GETCAPS before a mode is programmed, so allow zero fallback). */
    uint16_t orig_id = 0;
    bga_caps_t caps = {0};
    if (bochs_dispi_probe_caps(&s_mmio_dispi_ops, true, &caps, &orig_id) != 0) {
        log_warn("[bochs-display] DISPI probe failed\n");
        s_mmio_base = NULL;
        return -ENODEV;
    }

    uint64_t vram_capacity = mapped_vram_limit < caps.vram_bytes
                                 ? mapped_vram_limit
                                 : caps.vram_bytes;

    caps.vram_bytes = vram_capacity;

    /* Stage-5: consume the Stage-3 Normal-NC pre-map of the BAR0 VRAM
     * (pcie_prepare_bochs_bar0).  Probing runs after arch_boot_percpu()
     * set smp_starting and before the BSP publishes ipi_ready at
     * arch_boot_runtime() — a live page-table edit here would trip
     * vmm_gate_check(), so the mapping must come from the pre-map
     * record and never from aarch64_fb_remap_prepare(). */
    void *premap_va = NULL;
    uint64_t premap_size = 0;
    if (!aarch64_pcie_bochs_bar0_lookup(pdev, &premap_va, &premap_size)) {
        log_warn("[bochs-display] BAR0 Normal-NC pre-map missing "
                 "(bdf=%04x:%02x:%02x.%d addr=0x%llx)\n",
                 (unsigned)pdev->domain, (unsigned)pdev->bus,
                 (unsigned)pdev->slot, (unsigned)pdev->fn,
                 (unsigned long long)vram_bar->address);
        mmio_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
        s_mmio_base = NULL;
        return -ENODEV;
    }
    if (premap_size < vram_capacity) {
        log_warn("[bochs-display] BAR0 pre-map %llu MiB < vram capacity %llu MiB\n",
                 (unsigned long long)(premap_size >> 20),
                 (unsigned long long)(vram_capacity >> 20));
        mmio_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
        s_mmio_base = NULL;
        return -ENODEV;
    }
    uint32_t *vram_va = (uint32_t *)premap_va;
    uint64_t mapped_size = vram_capacity;

    if (!has_gop) {
        struct fb_info modes[FB_MAX_MODES];
        uint32_t nmodes = bga_filter_modes(&caps, vram_capacity, modes);
        if (nmodes == 0U) {
            mmio_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
            s_mmio_base = NULL;
            return -ENODEV;
        }
        /* Pick 1024x768 if available, otherwise the first valid mode. */
        struct fb_info init_info = modes[0];
        for (uint32_t i = 0; i < nmodes; i++) {
            if (modes[i].width == 1024U && modes[i].height == 768U) {
                init_info = modes[i];
                break;
            }
        }

        fb_cache_policy_set(FB_CACHE_POLICY_WRITECOMBINE);

        bochs_dispi_program_mode(&s_mmio_dispi_ops,
                                 (uint16_t)init_info.width,
                                 (uint16_t)init_info.height, 32U,
                                 VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED);
        fb_zero_rgb32(vram_va, (size_t)init_info.width * (size_t)init_info.height * 4U);

        uint64_t pos_flags = spin_lock_irqsave(&Pos.lock);
        Pos.Phy_addr = (uint32_t *)(uintptr_t)vram_bar->address;
        Pos.FB_addr = vram_va;
        Pos.FB_length = mapped_size;
        Pos.XResolution = init_info.width;
        Pos.YResolution = init_info.height;
        Pos.XPosition = 0;
        Pos.YPosition = 0;
        spin_unlock_irqrestore(&Pos.lock, pos_flags);

        fb_bootstrap_state(vram_bar->address, mapped_size, &init_info);
        fb_publish_initial_mapping(vram_va, mapped_size);
    } else {
        uint64_t initial_fb_size = (uint64_t)Pos.XResolution * (uint64_t)Pos.YResolution * 4ULL;
        if (vram_capacity < initial_fb_size) {
            mmio_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
            s_mmio_base = NULL;
            return -ENODEV;
        }
        if (fb_transition_begin(true) != 0) {
            mmio_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
            s_mmio_base = NULL;
            return -EBUSY;
        }
        /* The Normal-NC direct map from the Stage-3 record is already
         * live — no runtime remap/commit is needed to take over. */
    }

    int inst_rc = fb_install_backend(&caps, vram_va, mapped_size);
    if (inst_rc != 0) {
        log_warn("[bochs-display] fb_install_backend failed rc=%d\n", inst_rc);
        if (has_gop) {
            fb_transition_end();
        }
        mmio_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
        s_mmio_base = NULL;
        return inst_rc;
    }

    printk_fb_shadow_prepare();
    s_bochs_bound = true;
    bochs_dispi_register(&s_mmio_dispi_ops);
    pdev->driver_data = (void *)1;
    log_info("[bochs-display] bound %ux%u (vram=%u MiB, max=%ux%u)\n",
             (unsigned)Pos.XResolution, (unsigned)Pos.YResolution,
             (unsigned)(vram_capacity >> 20),
             (unsigned)caps.max_width, (unsigned)caps.max_height);
    return 0;
}

static const struct pci_device_id bochs_display_pci_ids[] = {
    {
        .vendor = BGA_PCI_VENDOR_ID,
        .device = BGA_PCI_DEVICE_ID,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = (PCI_CLASS_DISPLAY << 16) | (PCI_SUBCLASS_OTHER << 8),
        .class_mask = 0xFFFF00,
    },
    {
        .vendor = BGA_PCI_VENDOR_ID,
        .device = BGA_PCI_DEVICE_ID,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = (PCI_CLASS_DISPLAY << 16) | (PCI_SUBCLASS_VGA << 8),
        .class_mask = 0xFFFF00,
    },
};

const struct pci_driver bochs_display_pci_driver = {
    .name = "bochs-display",
    .id_table = bochs_display_pci_ids,
    .id_count = sizeof(bochs_display_pci_ids) / sizeof(bochs_display_pci_ids[0]),
    .probe = bochs_probe,
    .remove = NULL,
};

PCI_DRIVER_DECLARE(bochs_display_pci_driver);
