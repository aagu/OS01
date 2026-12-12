/*
 * kernel/arch/x86_64/driver/bga.c
 *
 * PCI Bochs Graphic Adapter (BGA) Backend Driver for QEMU Standard VGA.
 * (Spec §2.1, §2.2, §2.3, §4)
 */

#include <driver/bga.h>
#include <driver/fb_state.h>
#include <driver/fb_cache.h>
#include <driver/fb_test.h>
#include <arch/x86_64/fb_map.h>
#include <core/printk.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <arch/x86_64/port_io.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* s_candidate_modes[], bga_filter_modes(), bga_apply_mode(), and
 * bga_sample_regs() live in the shared kernel/driver/bga.c. */

#if !defined(__x86_64__) || defined(OS01_HOST_TEST_NON_X86)

/* ── Non-x86 Architecture Stub (Spec §1, §4) ─────────────────────── */
/* Non-x86 branches must return -ENODEV and contain no x86 port operations. */

int bga_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)pdev;
    (void)id;
    return -ENODEV;
}

static const struct pci_device_id bga_pci_ids[] = {
    {
        .vendor = BGA_PCI_VENDOR_ID,
        .device = BGA_PCI_DEVICE_ID,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = (PCI_CLASS_DISPLAY << 16) | (PCI_SUBCLASS_VGA << 8),
        .class_mask = 0xFFFF00,
    },
};

const struct pci_driver bga_pci_driver = {
    .name = "bga",
    .id_table = bga_pci_ids,
    .id_count = sizeof(bga_pci_ids) / sizeof(bga_pci_ids[0]),
    .probe = bga_probe,
    .remove = NULL,
};

PCI_DRIVER_DECLARE(bga_pci_driver);

#ifdef OS01_HOST_TEST
void bga_set_transport_for_test(bga_io_read_fn r_io, bga_io_write_fn w_io,
                                bga_pci_read_fn r_pci, bga_pci_write_fn w_pci)
{
    (void)r_io; (void)w_io; (void)r_pci; (void)w_pci;
}

void bga_reset_for_test(void)
{
    bochs_dispi_unregister();
}
#endif

#else

/* ── x86_64 Production & x86 Host Test Implementation ───────────── */

static bool g_bga_bound = false;

#ifdef OS01_HOST_TEST
static uint16_t default_io_read16(uint16_t port) { (void)port; return 0; }
static void default_io_write16(uint16_t port, uint16_t val) { (void)port; (void)val; }
static int default_pci_read32(struct pci_device *pdev, uint16_t off, uint32_t *val)
{
    (void)pdev; (void)off; if (val) *val = 0; return 0;
}
static int default_pci_write32(struct pci_device *pdev, uint16_t off, uint32_t val)
{
    (void)pdev; (void)off; (void)val; return 0;
}

static bga_io_read_fn   s_io_read16 = default_io_read16;
static bga_io_write_fn  s_io_write16 = default_io_write16;
static bga_pci_read_fn  s_pci_read32 = default_pci_read32;
static bga_pci_write_fn s_pci_write32 = default_pci_write32;

void bga_set_transport_for_test(bga_io_read_fn r_io, bga_io_write_fn w_io,
                                bga_pci_read_fn r_pci, bga_pci_write_fn w_pci)
{
    s_io_read16 = r_io ? r_io : default_io_read16;
    s_io_write16 = w_io ? w_io : default_io_write16;
    s_pci_read32 = r_pci ? r_pci : default_pci_read32;
    s_pci_write32 = w_pci ? w_pci : default_pci_write32;
}

void bga_reset_for_test(void)
{
    g_bga_bound = false;
    bochs_dispi_unregister();
    s_io_read16 = default_io_read16;
    s_io_write16 = default_io_write16;
    s_pci_read32 = default_pci_read32;
    s_pci_write32 = default_pci_write32;
}

#define bga_inw(port)          s_io_read16(port)
#define bga_outw(port, val)    s_io_write16(port, val)
#define bga_pci_read(p, o, v)  s_pci_read32(p, o, v)
#define bga_pci_write(p, o, v) s_pci_write32(p, o, v)

#else

#define bga_inw(port)          arch_inw(port)
#define bga_outw(port, val)    arch_outw(port, val)
#define bga_pci_read(p, o, v)  pci_config_read32(p, o, v)
#define bga_pci_write(p, o, v) pci_config_write32(p, o, v)

#endif

static uint16_t x86_dispi_read16(uint16_t index)
{
    bga_outw(VBE_DISPI_IOPORT_INDEX, index);
    return bga_inw(VBE_DISPI_IOPORT_DATA);
}

static void x86_dispi_write16(uint16_t index, uint16_t val)
{
    bga_outw(VBE_DISPI_IOPORT_INDEX, index);
    bga_outw(VBE_DISPI_IOPORT_DATA, val);
}

static uint16_t x86_dispi_save_index(void)
{
    return bga_inw(VBE_DISPI_IOPORT_INDEX);
}

static void x86_dispi_restore_index(uint16_t saved)
{
    bga_outw(VBE_DISPI_IOPORT_INDEX, saved);
}

static const struct bochs_dispi_ops s_x86_dispi_ops = {
    .read16        = x86_dispi_read16,
    .write16       = x86_dispi_write16,
    .save_index    = x86_dispi_save_index,
    .restore_index = x86_dispi_restore_index,
};

int bga_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    if (!pdev) {
        return -EINVAL;
    }

    /* Accept at most one matching backend */
    if (g_bga_bound) {
        return -ENODEV;
    }

    /* 1. Close writer admission and drain writers during boot probe */
    int tr_rc = fb_transition_begin(true);
    if (tr_rc != 0) {
        return -EBUSY;
    }

    /* 2. Read initial BAR0 and command */
    uint32_t orig_bar0 = 0;
    if (bga_pci_read(pdev, 0x10, &orig_bar0) != 0) {
        fb_transition_end();
        return -ENODEV;
    }

    /* Reject I/O BAR */
    if (orig_bar0 & 0x01) {
        fb_transition_end();
        return -ENODEV;
    }

    bool is_64 = ((orig_bar0 & 0x06) == 0x04);
    uint32_t orig_bar1 = 0;
    if (is_64) {
        if (bga_pci_read(pdev, 0x14, &orig_bar1) != 0) {
            fb_transition_end();
            return -ENODEV;
        }
    }

    uint64_t bar_base = (orig_bar0 & 0xFFFFFFF0ULL);
    if (is_64) {
        bar_base |= ((uint64_t)orig_bar1 << 32);
    }

    /* Check GOP base matching */
    if (bar_base != (uint64_t)Pos.Phy_addr) {
        fb_transition_end();
        return -ENODEV;
    }

    uint32_t cmd_status = 0;
    if (bga_pci_read(pdev, 0x04, &cmd_status) != 0) {
        fb_transition_end();
        return -ENODEV;
    }
    uint16_t orig_cmd = cmd_status & 0xFFFF;

    /* 3. Disable decode (clear bit 0 IO, bit 1 MMIO). Write low 16 only. */
    if (bga_pci_write(pdev, 0x04, (orig_cmd & ~0x03) & 0xFFFF) != 0) {
        fb_transition_end();
        return -ENODEV;
    }

    /* Sizing probe */
    uint32_t mask0 = 0;
    bga_pci_write(pdev, 0x10, 0xFFFFFFFFU);
    bga_pci_read(pdev, 0x10, &mask0);

    uint32_t mask1 = 0;
    if (is_64) {
        bga_pci_write(pdev, 0x14, 0xFFFFFFFFU);
        bga_pci_read(pdev, 0x14, &mask1);
    }

    /* Restore BAR(s) */
    bga_pci_write(pdev, 0x10, orig_bar0);
    if (is_64) {
        bga_pci_write(pdev, 0x14, orig_bar1);
    }

    /* Restore Command */
    bga_pci_write(pdev, 0x04, orig_cmd & 0xFFFF);

    /* Read back verification */
    uint32_t v_bar0 = 0, v_bar1 = 0, v_cmd = 0;
    bga_pci_read(pdev, 0x10, &v_bar0);
    if (is_64) {
        bga_pci_read(pdev, 0x14, &v_bar1);
    }
    bga_pci_read(pdev, 0x04, &v_cmd);

    if (v_bar0 != orig_bar0 || (is_64 && v_bar1 != orig_bar1) || (v_cmd & 0xFFFF) != orig_cmd) {
        fb_mark_failed();
        return -EIO;
    }

    /* Sizing math */
    uint64_t bar_size = 0;
    if (!is_64) {
        uint32_t m0 = mask0 & 0xFFFFFFF0U;
        if (m0 == 0) {
            fb_transition_end();
            return -ENODEV;
        }
        bar_size = (~m0) + 1;
        if ((m0 | (bar_size - 1)) != 0xFFFFFFFFU) {
            fb_transition_end();
            return -ENODEV;
        }
    } else {
        uint64_t m = ((uint64_t)mask1 << 32) | (mask0 & 0xFFFFFFF0ULL);
        if (m == 0) {
            fb_transition_end();
            return -ENODEV;
        }
        bar_size = (~m) + 1;
        if ((m | (bar_size - 1)) != 0xFFFFFFFFFFFFFFFFULL) {
            fb_transition_end();
            return -ENODEV;
        }
    }

    if (bar_base + bar_size < bar_base || bar_base + bar_size < bar_size) {
        fb_transition_end();
        return -ENODEV;
    }

    /* 4. DISPI handshake & capability probe */
    uint16_t orig_index = x86_dispi_save_index();
    uint16_t orig_id = 0;
    bga_caps_t caps = {0};
    if (bochs_dispi_probe_caps(&s_x86_dispi_ops, false, &caps, &orig_id) != 0) {
        x86_dispi_restore_index(orig_index);
        fb_transition_end();
        return -ENODEV;
    }

    /* 5. Check initial layout */
    uint16_t cur_bpp    = x86_dispi_read16(VBE_DISPI_INDEX_BPP);
    uint16_t cur_x_off  = x86_dispi_read16(VBE_DISPI_INDEX_X_OFFSET);
    uint16_t cur_y_off  = x86_dispi_read16(VBE_DISPI_INDEX_Y_OFFSET);
    uint16_t cur_virt_w = x86_dispi_read16(VBE_DISPI_INDEX_VIRT_WIDTH);

    if (cur_bpp != 32 || cur_x_off != 0 || cur_y_off != 0 || cur_virt_w != (uint16_t)Pos.XResolution) {
        x86_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
        x86_dispi_restore_index(orig_index);
        fb_transition_end();
        return -ENODEV;
    }

    /* 6. Verify capacity against initial framebuffer */
    uint64_t vram_capacity = bar_size < caps.vram_bytes ? bar_size : caps.vram_bytes;
    uint64_t initial_fb_size = (uint64_t)Pos.XResolution * (uint64_t)Pos.YResolution * 4ULL;
    if (vram_capacity < initial_fb_size) {
        x86_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
        x86_dispi_restore_index(orig_index);
        fb_transition_end();
        return -ENODEV;
    }

    /* 7. Checked mapping of full VRAM
     *
     * Cache policy: this backend is the QEMU Standard VGA RAM backend.
     * Its BAR0 is plain host RAM -- QEMU creates that region with
     * memory_region_init_ram_flags_nomigrate() and the host-side VGA
     * scanout reads exactly those bytes -- so the framebuffer pages
     * are ordinary cacheable memory, not device registers (BAR2 is
     * the register window and stays uncacheable).
     *
     * Publishing that fact here is what lets the kernel mapping, the
     * /dev/fb user alias and the early boot alias share one policy:
     * x86 forbids accessing the same physical page under two different
     * memory types (IA32_PAT: avoid memory-type aliasing).
     *
     * The assumption "BAR0 is RAM" belongs to THIS backend, not to the
     * generic gfx layer: any other framebuffer backend (and the generic
     * GOP fallback) keeps the conservative uncacheable default.
     *
     * TRANSACTION: the policy is handed to the mapper as the CANDIDATE
     * for THIS mapping.  fb_x86_map_checked() publishes the global
     * policy only after the leaf entries are installed and verified, and
     * restores the page table while leaving the global policy untouched
     * on failure.  So after a failed probe the kernel mapping is still
     * the fallback (uncacheable) one AND the policy still says
     * uncacheable -- the /dev/fb alias cannot disagree with the kernel
     * mapping.  (Publishing the policy BEFORE the mapping would be the
     * bug: a failed probe would leave WB policy over a UC mapping.) */
    uint32_t *mapped_addr = NULL;
    int map_rc = fb_x86_map_checked(bar_base, vram_capacity,
                                     FB_CACHE_POLICY_WRITEBACK, &mapped_addr);
    if (map_rc != 0) {
        /* Mapping failed: the page table was restored and the global
         * policy was not touched, so the fallback state is consistent
         * (uncacheable mapping + uncacheable policy). */
        bga_outw(VBE_DISPI_IOPORT_INDEX, VBE_DISPI_INDEX_ID);
        bga_outw(VBE_DISPI_IOPORT_DATA, orig_id);
        bga_outw(VBE_DISPI_IOPORT_INDEX, orig_index);
        fb_transition_end();
        return -ENODEV;
    }

    /* 8. Install backend into coordinator */
    caps.vram_bytes = vram_capacity;
    int inst_rc = fb_install_backend(&caps, mapped_addr, vram_capacity);

    /* Restore original ID and index on all probe exits */
    x86_dispi_write16(VBE_DISPI_INDEX_ID, orig_id);
    x86_dispi_restore_index(orig_index);

    if (inst_rc != 0) {
        /* The backend install failed AFTER the mapping was installed.
         * The mapping is write-back and the published policy is
         * write-back too -- the mapper commits both together -- so the
         * two still agree and no alias is created.  Rolling the policy
         * back to uncacheable here would be the bug: the kernel
         * mapping would stay write-back while the /dev/fb alias became
         * uncacheable. */
        fb_transition_end();
        return inst_rc;
    }

    printk_fb_shadow_prepare();
    g_bga_bound = true;
    bochs_dispi_register(&s_x86_dispi_ops);
    pdev->driver_data = (void *)1;
    return 0;
}

static const struct pci_device_id bga_pci_ids[] = {
    {
        .vendor = BGA_PCI_VENDOR_ID,
        .device = BGA_PCI_DEVICE_ID,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = (PCI_CLASS_DISPLAY << 16) | (PCI_SUBCLASS_VGA << 8),
        .class_mask = 0xFFFF00,
    },
};

const struct pci_driver bga_pci_driver = {
    .name = "bga",
    .id_table = bga_pci_ids,
    .id_count = sizeof(bga_pci_ids) / sizeof(bga_pci_ids[0]),
    .probe = bga_probe,
    .remove = NULL,
};

PCI_DRIVER_DECLARE(bga_pci_driver);

#endif
