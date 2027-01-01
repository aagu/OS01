/* UEFI-only DTB handoff wrapper. Pure parsing lives in dtb_parse.c. */
#include <arch/aarch64/acpi.h>
#include <arch/aarch64/dtb.h>
#include <acpi/acpi_core.h>
#include <arch/aarch64/pcie.h>
#include <arch/pci.h>
#include <arch/aarch64/boot_ext.h>
#include <arch/aarch64/rp1_xhci.h>
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/rp1_eth.h>
#include <arch/aarch64/thermal_dtb.h>
#include <arch/aarch64/device_window.h>
#include <arch/aarch64/handoff_layout.h>
#include <arch/cpu.h>
#include <core/bootinfo.h>
#include <memory/memory.h>
#include <memory/pmm.h>
#include <memory/slab.h>
#include <stddef.h>

void kputs(const char *s);
void kputu(uint64_t v);
void kputx(uint64_t v);

static struct aarch64_platform_info platform;
static struct aarch64_pcie_topology s_pcie_topology;
static uint64_t s_smmuv3_bases[AARCH64_ACPI_MAX_SMMUV3];
static uint32_t s_smmuv3_count;
static struct aarch64_rp1_xhci_desc s_rp1_xhci_desc;
static struct aarch64_rp1_irq_desc s_rp1_irq_desc;
static struct aarch64_rp1_eth_desc s_rp1_eth_desc;
static struct aarch64_bcm2712_thermal_desc s_bcm2712_thermal_desc;
static struct aarch64_qcom_tsens_desc s_qcom_tsens_desc;

const struct aarch64_pcie_topology *aarch64_pcie_topology_get(void)
{
    return &s_pcie_topology;
}

const struct aarch64_rp1_xhci_desc *aarch64_rp1_xhci_desc_get(void)
{
    return &s_rp1_xhci_desc;
}

const struct aarch64_rp1_irq_desc *aarch64_rp1_irq_desc_get(void)
{
    return &s_rp1_irq_desc;
}

const struct aarch64_rp1_eth_desc *aarch64_rp1_eth_desc_get(void)
{
    return s_rp1_eth_desc.valid ? &s_rp1_eth_desc : NULL;
}

const struct aarch64_bcm2712_thermal_desc *aarch64_bcm2712_thermal_desc_get(void)
{
    return s_bcm2712_thermal_desc.valid ? &s_bcm2712_thermal_desc : NULL;
}

const struct aarch64_qcom_tsens_desc *aarch64_qcom_tsens_desc_get(void)
{
    return s_qcom_tsens_desc.valid ? &s_qcom_tsens_desc : NULL;
}

const struct aarch64_topology *dtb_topology(void) { return &platform.topology; }
uint32_t dtb_cpu_count(void) { return platform.topology.cpu_count; }
uint64_t dtb_gicd_base(void) { return platform.gicd_base; }
uint64_t dtb_gicc_base(void) { return platform.gicc_base; }
uint64_t dtb_gicr_base(void) { return platform.gicr_base; }
uint64_t dtb_gicd_size(void) { return platform.gicd_size; }
uint32_t dtb_gicr_stride(void) { return platform.gicr_stride; }
uint32_t dtb_gicr_region_count(void) { return platform.gicr_region_count; }
uint64_t dtb_gicr_region_base(uint32_t index)
{
    return index < platform.gicr_region_count
        ? platform.gicr_region[index].base : 0u;
}
uint64_t dtb_gicr_region_size(uint32_t index)
{
    return index < platform.gicr_region_count
        ? platform.gicr_region[index].size : 0u;
}
bool dtb_gicr_region_from_gicc(uint32_t index)
{
    return index < platform.gicr_region_count
        ? platform.gicr_region[index].from_gicc : false;
}
uint8_t dtb_gic_version(void) { return platform.gic_version; }
uint64_t dtb_pl011_base(void) { return platform.pl011_base; }
uint32_t dtb_pl011_spi(void) { return platform.pl011_spi; }
uint32_t dtb_pl011_clock(void) { return platform.pl011_clock; }
uint32_t dtb_cntp_ppi(void) { return platform.cntp_ppi; }
uint32_t dtb_virtio_mmio_count(void) { return platform.virtio_mmio_count; }
const struct aarch64_virtio_mmio_slot *dtb_virtio_mmio_get(uint32_t i)
{
    if (i >= platform.virtio_mmio_count) return NULL;
    return &platform.virtio_mmio[i];
}
uint64_t dtb_mbox_base(void) { return platform.mbox_base; }
uint64_t dtb_mbox_size(void) { return platform.mbox_size; }
uint64_t dtb_pl031_base(void) { return platform.pl031_base; }
uint64_t dtb_pl031_size(void) { return platform.pl031_size; }
bool dtb_is_qemu_virt(void) { return platform.qemu_virt; }
enum psci_conduit dtb_psci_conduit(void) { return platform.topology.conduit; }
uint32_t dtb_psci_method(void)
{
    switch (platform.topology.conduit) {
    case PSCI_CONDUIT_SMC: return 0;
    case PSCI_CONDUIT_HVC: return 1;
    default: return UINT32_MAX;
    }
}
uint64_t dtb_mpidr(uint32_t i)
{
    return i < platform.topology.cpu_count ? platform.topology.mpidr[i] : UINT64_MAX;
}
uint32_t mpidr_to_logical_id(uint64_t mpidr)
{
    mpidr &= AARCH64_MPIDR_AFFINITY_MASK;
    for (uint32_t i = 0; i < platform.topology.cpu_count; ++i)
        if (platform.topology.mpidr[i] == mpidr) return i;
    return UINT32_MAX;
}

static __attribute__((noreturn)) void dtb_fatal(const char *reason)
{
    kputs("[dtb] FATAL: ");
    kputs(reason);
    kputs("\n");
#ifdef OS01_HOST_TEST
    extern void abort(void) __attribute__((noreturn));
    abort();
#else
    for (;;) __asm__ __volatile__("wfi" ::: "memory");
#endif
}

static uint64_t dtb_read_mpidr_el1(void)
{
#ifdef OS01_HOST_TEST
    extern uint64_t aarch64_host_read_mpidr_el1(void);
    return aarch64_host_read_mpidr_el1();
#else
    uint64_t bsp;
    __asm__ __volatile__("mrs %0, mpidr_el1" : "=r"(bsp));
    return bsp;
#endif
}

static uint64_t dtb_acpi_max_phys(void)
{
#ifdef OS01_HOST_TEST
    return 0u;
#else
    return (uint64_t)AARCH64_BOOT_MAP_END;
#endif
}

static uint64_t *alloc_mpidr_table(uint32_t cpu_count)
{
    if (cpu_count == 0u)
        return NULL;
    uint64_t bytes = (uint64_t)cpu_count * sizeof(uint64_t);
    uint64_t pa = 0u;
    if (bytes <= 4096u) {
        pa = alloc_4k_page();
    } else {
        struct Page *p = alloc_pages(ZONE_NORMAL, 1u, 0u);
        if (p)
            pa = p->phy_address;
    }
    if (!pa)
        dtb_fatal("out of memory for CPU MPIDR table");
#ifdef OS01_HOST_TEST
    return (uint64_t *)(uintptr_t)pa;
#else
    return (uint64_t *)(uintptr_t)Phy_To_Virt(pa);
#endif
}

static __attribute__((noinline)) void
acpi_populate_pcie_ranges(const struct boot_context *handoff, const void *ext_base)
{
    const struct boot_pci_bars_info *bars = NULL;
    if (aarch64_pci_bars_get(handoff, ext_base, &bars) != BOOT_EXT_OK || !bars) {
        return;
    }

    const uint64_t merge_gap = UINT64_C(0x1000000); /* 16 MiB */
    bool overflow_warned = false;

    for (uint32_t i = 0u; i < bars->count; ++i) {
        const struct boot_pci_bar_entry *e = &bars->entries[i];
        uint8_t space = (e->space == BOOT_PCI_BAR_SPACE_MMIO32)
                            ? PCI_SPACE_MMIO32
                            : PCI_SPACE_MMIO64;
        uint64_t e_end = e->pci_addr + e->size;

        struct aarch64_pcie_root_desc *root = NULL;
        for (uint32_t r = 0u; r < s_pcie_topology.root_count; ++r) {
            if (s_pcie_topology.roots[r].valid &&
                s_pcie_topology.roots[r].domain == e->domain &&
                e->bus >= s_pcie_topology.roots[r].bus_start &&
                e->bus <= s_pcie_topology.roots[r].bus_end) {
                root = &s_pcie_topology.roots[r];
                break;
            }
        }
        if (!root) {
            for (uint32_t r = 0u; r < s_pcie_topology.root_count; ++r) {
                if (s_pcie_topology.roots[r].valid &&
                    s_pcie_topology.roots[r].domain == e->domain) {
                    root = &s_pcie_topology.roots[r];
                    break;
                }
            }
        }
        if (!root) {
            continue;
        }

        uint64_t cpu_addr = e->cpu_addr;
        if (cpu_addr == e->pci_addr &&
            e->pci_addr >= UINT64_C(0x40000000) &&
            e->pci_addr < UINT64_C(0x50000000) &&
            root->reg_cpu_base >= UINT64_C(0x400000000)) {
            /* Qualcomm SC8280XP UEFI GetBarAttributes() reports the PCI bus
             * address with AddrTranslationOffset=0; DSDT _CRS places each
             * controller's 256 MiB MMIO32 aperture at ECAM_base + 0x10000000. */
            cpu_addr = (root->reg_cpu_base + UINT64_C(0x10000000)) +
                       (e->pci_addr - UINT64_C(0x40000000));
        }
        uint64_t delta = cpu_addr - e->pci_addr;

        bool merged = false;
        for (uint8_t k = 0u; k < root->range_count; ++k) {
            struct aarch64_pcie_range *rng = &root->ranges[k];
            if (rng->space != space || (rng->cpu_base - rng->pci_base) != delta) {
                continue;
            }
            uint64_t r_start = rng->pci_base;
            uint64_t r_end = rng->pci_base + rng->size;
            uint64_t new_start = (e->pci_addr < r_start) ? e->pci_addr : r_start;
            uint64_t new_end = (e_end > r_end) ? e_end : r_end;

            bool near = false;
            if (e_end <= r_start) {
                near = (r_start - e_end) <= merge_gap;
            } else if (e->pci_addr >= r_end) {
                near = (e->pci_addr - r_end) <= merge_gap;
            } else {
                near = true; /* overlapping */
            }
            if (!near) {
                continue;
            }
            rng->pci_base = new_start;
            rng->cpu_base = new_start + delta;
            rng->size = new_end - new_start;
            if ((e->flags & BOOT_PCI_BAR_FLAG_PREFETCH) != 0u) {
                rng->prefetchable = true;
            }
            merged = true;
            break;
        }

        if (!merged) {
            if (root->range_count >= AARCH64_PCIE_MAX_RANGES) {
                if (!overflow_warned) {
                    kputs("[acpi] warn: PCIe ranges truncated to max ranges\n");
                    overflow_warned = true;
                }
                continue;
            }
            struct aarch64_pcie_range *rng = &root->ranges[root->range_count++];
            rng->space = space;
            rng->prefetchable = ((e->flags & BOOT_PCI_BAR_FLAG_PREFETCH) != 0u);
            rng->mapped = false;
            rng->pci_base = e->pci_addr;
            rng->cpu_base = cpu_addr;
            rng->size = e->size;
        }
    }
}

static __attribute__((noinline)) void acpi_init_platform(const struct boot_context *handoff)
{
    /* The 512 B stack-frame budget (qemutests/stack_frame_audit.py) forbids
     * the 568 B ACPI parse result from living on the stack.  dtb_init()
     * runs from arch_boot_controllers(), i.e. after arch_boot_memory() ran
     * pmm_init() -> slab_init(), so the heap is up and the parse result
     * moves there.  The platform info is built straight into the global
     * `platform` — the same pattern this file already uses for
     * s_pcie_topology / s_rp1_xhci_desc / s_rp1_irq_desc.  Every failure
     * below is fatal (dtb_fatal() halts the BSP), so a half-filled
     * `platform` is never observable by a reader. */
    struct aarch64_acpi_info *acpi = kmalloc(sizeof(*acpi));
    if (!acpi) {
        dtb_fatal("ACPI parse buffer allocation failed");
    }
    for (uint32_t i = 0; i < sizeof(*acpi); ++i)
        ((uint8_t *)acpi)[i] = 0;

#if defined(OS01_HAS_AML) && (OS01_HAS_AML != 0) && !defined(OS01_HOST_TEST)
    aarch64_acpi_set_rsdp(handoff->firmware.acpi_rsdp);
#endif
    /* First (count-only) pass: no MPIDR table yet. */
    if (aarch64_acpi_parse(handoff->firmware.acpi_rsdp,
                           dtb_acpi_max_phys(), acpi, NULL, 0u) != 0)
        dtb_fatal("ACPI tables invalid or outside UEFI handoff copy");
    if (acpi->cpu_count == 0u || acpi->gicd_base == 0u)
        dtb_fatal("ACPI missing CPUs or GICD");

    uint64_t *mpidr_buf = alloc_mpidr_table(acpi->cpu_count);
    /* Second pass fills the caller-owned MPIDR table. */
    if (aarch64_acpi_parse(handoff->firmware.acpi_rsdp,
                           dtb_acpi_max_phys(), acpi,
                           mpidr_buf, acpi->cpu_count) != 0)
        dtb_fatal("ACPI CPU MPIDR table invalid or duplicate");

    /* `platform`'s address does not escape in this path, so a plain
     * zeroing loop could be elided as a dead store; the volatile form
     * (the idiom this file already uses for its other statics) keeps
     * the "fully zeroed before filling" guarantee. */
    for (uint32_t i = 0; i < sizeof(platform); ++i)
        ((volatile uint8_t *)&platform)[i] = 0;
    platform.topology.conduit = acpi->psci_use_hvc ? PSCI_CONDUIT_HVC : PSCI_CONDUIT_SMC;
    platform.topology.psci_compatible = true;
    platform.topology.mpidr = mpidr_buf;
    platform.topology.mpidr_capacity = acpi->cpu_count;
    platform.topology.cpu_count = acpi->cpu_count;
    platform.gicd_base = acpi->gicd_base;
    platform.gicd_size = 0x10000u;   /* GICv3 distributor frame */
    platform.gicc_base = acpi->gicc_base;
    platform.gicr_base = acpi->gicr_base;
    platform.gic_version = acpi->gic_version;
    platform.gicr_stride = 0u; /* 0 => adaptive 128 KiB / 256 KiB (VLPIS) */
    uint32_t nr_regions = acpi->gicr_region_count;
    if (nr_regions == 0u && acpi->gicr_base != 0u) {
        /* GICC-only single-frame redistributor descriptor fallback. */
        platform.gicr_region[0].base = acpi->gicr_base;
        platform.gicr_region[0].size = UINT64_C(0x20000);
        platform.gicr_region[0].from_gicc = true;
        nr_regions = 1u;
    } else {
        if (nr_regions > AARCH64_GIC_MAX_REDIST_REGIONS)
            nr_regions = AARCH64_GIC_MAX_REDIST_REGIONS;
        for (uint32_t i = 0; i < nr_regions; i++) {
            platform.gicr_region[i].base = acpi->gicr_region[i].base;
            platform.gicr_region[i].size = acpi->gicr_region[i].size;
            platform.gicr_region[i].from_gicc = acpi->gicr_region[i].from_gicc;
            if (platform.gicr_region[i].size == 0u)
                platform.gicr_region[i].size =
                    (uint64_t)acpi->cpu_count * 0x20000u;
        }
    }
    platform.gicr_region_count = nr_regions;
    platform.pl011_base = acpi->spcr_base;
    /* Orange Pi 6 Plus (CIX Sky1): firmware exposes \_SB.COM2 PL011 @
     * 0x040D0000 via DBG2 (no SPCR; DBG2 carries no GSIV), while the DSDT
     * _CRS publishes Interrupt (Level, ActiveHigh, Exclusive) {0x14A} =
     * GSIV 330. Supply the verified pairing so console RX arms its GIC
     * interrupt instead of falling back to the 100 Hz serial poll. */
    if (acpi->spcr_iface == AARCH64_ACPI_SPCR_IFACE_PL011 &&
        acpi->spcr_base == UINT64_C(0x040D0000) &&
        acpi->gicd_base == UINT64_C(0x0E010000)) {
        platform.pl011_spi = 330u;
    }
    platform.wdt_refresh_base = acpi->wdt_refresh_base;
    platform.wdt_control_base = acpi->wdt_control_base;
    platform.cntp_ppi = (acpi->cntp_ppi >= 16u && acpi->cntp_ppi < 32u)
        ? acpi->cntp_ppi : 30u;

    /* QEMU virt booted with -M virt,acpi=on exposes PL011 @ 0x09000000,
     * GICD @ 0x08000000, HVC PSCI conduit, and 32 virtio-mmio slots at
     * 0x0a000000 + i * 0x200 (GIC SPI 48 + i). Populate these descriptors
     * so early rootfs virtio-blk and PL011 IRQ work before AML _CRS runs. */
    const bool is_qemu_virt_acpi =
        (acpi->spcr_iface == AARCH64_ACPI_SPCR_IFACE_PL011 &&
         acpi->gicd_base == UINT64_C(0x08000000) &&
         acpi->spcr_base == UINT64_C(0x09000000));
    if (is_qemu_virt_acpi) {
        platform.qemu_virt = true;
        platform.pl011_spi = 33u;
        platform.virtio_mmio_count = AARCH64_VIRTIO_MMIO_MAX;
        for (uint32_t i = 0u; i < AARCH64_VIRTIO_MMIO_MAX; ++i) {
            platform.virtio_mmio[i].base =
                UINT64_C(0x0a000000) + (uint64_t)i * UINT64_C(0x200);
            platform.virtio_mmio[i].spi = 48u + i;
            platform.virtio_mmio[i].trigger = 1u; /* rising-edge */
            platform.virtio_mmio[i].dma_coherent = true;
        }
    }

    if (platform.topology.cpu_count == 0 || platform.gicd_base == 0)
        dtb_fatal("ACPI missing CPUs or GICD");

    uint64_t bsp = dtb_read_mpidr_el1() & AARCH64_MPIDR_AFFINITY_MASK;
    uint32_t bsp_index = platform.topology.cpu_count;
    for (uint32_t i = 0; i < platform.topology.cpu_count; ++i) {
        if (platform.topology.mpidr[i] == bsp) {
            bsp_index = i;
            break;
        }
    }
    if (bsp_index == platform.topology.cpu_count)
        dtb_fatal("BSP MPIDR missing from ACPI MADT");
    for (uint32_t i = bsp_index; i > 0u; --i)
        platform.topology.mpidr[i] = platform.topology.mpidr[i - 1u];
    platform.topology.mpidr[0] = bsp;

    for (uint32_t i = 0; i < sizeof(s_pcie_topology); ++i)
        ((volatile uint8_t *)&s_pcie_topology)[i] = 0;
    for (uint32_t i = 0; i < sizeof(s_bcm2712_thermal_desc); ++i)
        ((volatile uint8_t *)&s_bcm2712_thermal_desc)[i] = 0;
    for (uint32_t i = 0; i < sizeof(s_qcom_tsens_desc); ++i)
        ((volatile uint8_t *)&s_qcom_tsens_desc)[i] = 0;
    if (acpi->spcr_iface == AARCH64_ACPI_SPCR_IFACE_QCOM_GENI) {
        s_qcom_tsens_desc.valid       = true;
        s_qcom_tsens_desc.tm_pa       = QCOM_SC8280XP_TSENS0_TM_PA;
        s_qcom_tsens_desc.tm_size     = QCOM_SC8280XP_TSENS_MMIO_SIZE;
        s_qcom_tsens_desc.srot_pa     = QCOM_SC8280XP_TSENS0_SROT_PA;
        s_qcom_tsens_desc.srot_size   = QCOM_SC8280XP_TSENS_MMIO_SIZE;
        s_qcom_tsens_desc.sensor_mask = QCOM_SC8280XP_TSENS0_CPU_MASK;
    }

    /* Import ACPI IORT Type 4 SMMUv3 MMIO bases for early bypass verification. */
    s_smmuv3_count = 0u;
    for (uint32_t i = 0u; i < acpi->smmuv3_count && i < AARCH64_ACPI_MAX_SMMUV3; ++i) {
        if (acpi->smmuv3[i].base_addr != 0u) {
            s_smmuv3_bases[s_smmuv3_count++] = acpi->smmuv3[i].base_addr;
        }
    }

    /* Import ACPI MADT Type 0x0F ITS descriptors into PCIe topology. */
    uint32_t its_n = acpi->its_count;
    if (its_n > AARCH64_GIC_MAX_ITS)
        its_n = AARCH64_GIC_MAX_ITS;
    for (uint32_t i = 0u; i < its_n; ++i) {
        s_pcie_topology.its[i].valid = true;
        s_pcie_topology.its[i].phandle = 0u;
        s_pcie_topology.its[i].its_id = acpi->its[i].its_id;
        s_pcie_topology.its[i].reg_cpu_base = acpi->its[i].base_addr;
        s_pcie_topology.its[i].reg_size = acpi->its[i].size
            ? acpi->its[i].size : UINT64_C(0x20000);
    }
    s_pcie_topology.its_count = its_n;

    const struct boot_pci_allowlist_info *allowlist = NULL;
    const void *ext_base = NULL;
    if ((handoff->flags & BOOT_CONTEXT_HAS_EXT) != 0u && handoff->ext.phys != 0u) {
#ifdef OS01_HOST_TEST
        ext_base = (const void *)(uintptr_t)handoff->ext.phys;
#else
        ext_base = (handoff->ext.phys < UINT64_C(0xffff000000000000))
            ? (const void *)(uintptr_t)Phy_To_Virt(handoff->ext.phys)
            : (const void *)(uintptr_t)handoff->ext.phys;
#endif
    }
    int al_rc = aarch64_pci_allowlist_get(handoff, ext_base, &allowlist);

    if (al_rc == BOOT_EXT_OK) {
        uint32_t out_count = 0u;
        bool truncated = false;
        for (uint32_t i = 0; i < acpi->mcfg_count; ++i) {
            if (allowlist != NULL) {
                bool matched = false;
                for (uint32_t j = 0; j < allowlist->count; ++j) {
                    if (allowlist->entries[j].domain == acpi->mcfg[i].segment) {
                        matched = true;
                        break;
                    }
                }
                if (!matched)
                    continue;
            }
            if (out_count >= AARCH64_PCIE_MAX_ROOTS) {
                truncated = true;
                break;
            }
            uint8_t bus_start = acpi->mcfg[i].bus_start;
            uint8_t bus_end   = acpi->mcfg[i].bus_end;
            s_pcie_topology.roots[out_count].valid        = true;
            s_pcie_topology.roots[out_count].kind         = AARCH64_PCIE_CTRL_ECAM_GENERIC;
            s_pcie_topology.roots[out_count].domain       = acpi->mcfg[i].segment;
            s_pcie_topology.roots[out_count].bus_start    = bus_start;
            s_pcie_topology.roots[out_count].bus_end      = bus_end;
            s_pcie_topology.roots[out_count].reg_cpu_base =
                acpi->mcfg[i].base_addr + ((uint64_t)bus_start << 20);
            s_pcie_topology.roots[out_count].reg_size     =
                ((uint64_t)(bus_end - bus_start) + UINT64_C(1)) << 20;
            s_pcie_topology.roots[out_count].range_count  = 0u;
            out_count++;
        }
        if (truncated)
            kputs("[acpi] warn: MCFG entries truncated to max roots\n");
        s_pcie_topology.root_count = out_count;
        /* Attach ACPI IORT RID -> ITS DeviceID mappings per PCI segment. */
        for (uint32_t r = 0u; r < out_count; ++r) {
            struct aarch64_pcie_root_desc *root = &s_pcie_topology.roots[r];
            for (uint32_t m = 0u; m < acpi->iort_map_count; ++m) {
                const struct aarch64_acpi_iort_map *im = &acpi->iort_maps[m];
                if (im->segment != (uint32_t)root->domain)
                    continue;
                if (root->msi_map_count >= AARCH64_PCIE_MAX_MSI_MAPS)
                    break;
                struct aarch64_pcie_msi_map *dst =
                    &root->msi_maps[root->msi_map_count++];
                dst->rid_base    = im->input_base;
                dst->msi_phandle = im->its_id;
                dst->out_base    = im->output_base;
                dst->length      = im->id_count;
                dst->is_iort     = true;
                dst->single_map  = im->single_map;
            }
        }
        acpi_populate_pcie_ranges(handoff, ext_base);
        if (acpi->gicd_base == UINT64_C(0x0E010000)) {
            /* CIX Sky1 / Orange Pi 6 Plus DSDT _CRS spans PCI4..PCI0
             * contiguously on segment 0 (ECAM @ 0x20000000):
             *   MMIO32 0x30000000..0x7FFFFFFF (1.25 GiB, 1:1 identity)
             *   MMIO64 0x0800000000..0x1BFFFFFFFF (80 GiB, 1:1 identity)
             * Populate these apertures so devices left with Command=0 by
             * firmware (e.g. dual RTL8126 on buses 0x31 / 0x61) translate
             * cleanly even if UEFI GetBarAttributes() omitted their BARs. */
            for (uint32_t r = 0u; r < out_count; ++r) {
                struct aarch64_pcie_root_desc *root = &s_pcie_topology.roots[r];
                /* reg_cpu_base is the active ECAM window for bus_start
                 * (MCFG base + bus_start << 20); recover the MCFG base. */
                uint64_t ecam_base = root->reg_cpu_base -
                                     ((uint64_t)root->bus_start << 20);
                if (root->domain != 0u || ecam_base != UINT64_C(0x20000000)) {
                    continue;
                }
                bool has_sky1_mmio32 = false;
                bool has_sky1_mmio64 = false;
                for (uint8_t k = 0u; k < root->range_count; ++k) {
                    const struct aarch64_pcie_range *rng = &root->ranges[k];
                    if (rng->space == PCI_SPACE_MMIO32 &&
                        rng->pci_base <= UINT64_C(0x30000000) &&
                        rng->pci_base + rng->size >= UINT64_C(0x80000000)) {
                        has_sky1_mmio32 = true;
                    }
                    if (rng->space == PCI_SPACE_MMIO64 &&
                        rng->pci_base <= UINT64_C(0x0800000000) &&
                        rng->pci_base + rng->size >= UINT64_C(0x1C00000000)) {
                        has_sky1_mmio64 = true;
                    }
                }
                if (!has_sky1_mmio32 && root->range_count < AARCH64_PCIE_MAX_RANGES) {
                    struct aarch64_pcie_range *rng = &root->ranges[root->range_count++];
                    rng->space = PCI_SPACE_MMIO32;
                    rng->prefetchable = false;
                    rng->mapped = false;
                    rng->pci_base = UINT64_C(0x30000000);
                    rng->cpu_base = UINT64_C(0x30000000);
                    rng->size = UINT64_C(0x50000000);
                }
                if (!has_sky1_mmio64 && root->range_count < AARCH64_PCIE_MAX_RANGES) {
                    struct aarch64_pcie_range *rng = &root->ranges[root->range_count++];
                    rng->space = PCI_SPACE_MMIO64;
                    rng->prefetchable = true;
                    rng->mapped = false;
                    rng->pci_base = UINT64_C(0x0800000000);
                    rng->cpu_base = UINT64_C(0x0800000000);
                    rng->size = UINT64_C(0x1400000000);
                }
            }
        }
        if (is_qemu_virt_acpi) {
            for (uint32_t r = 0u; r < out_count; ++r) {
                struct aarch64_pcie_root_desc *root = &s_pcie_topology.roots[r];
                if (root->range_count == 0u &&
                    root->reg_cpu_base == UINT64_C(0x4010000000)) {
                    root->ranges[0].space = PCI_SPACE_MMIO32;
                    root->ranges[0].prefetchable = false;
                    root->ranges[0].mapped = false;
                    root->ranges[0].pci_base = UINT64_C(0x10000000);
                    root->ranges[0].cpu_base = UINT64_C(0x10000000);
                    root->ranges[0].size = UINT64_C(0x2eff0000);
                    root->ranges[1].space = PCI_SPACE_MMIO64;
                    root->ranges[1].prefetchable = true;
                    root->ranges[1].mapped = false;
                    root->ranges[1].pci_base = UINT64_C(0x8000000000);
                    root->ranges[1].cpu_base = UINT64_C(0x8000000000);
                    root->ranges[1].size = UINT64_C(0x8000000000);
                    root->range_count = 2u;
                }
            }
        }
    }

    kfree(acpi);

    kputs("[acpi] /cpus: ");
    kputu(platform.topology.cpu_count);
    kputs(" CPUs, BSP MPIDR=0x");
    kputx(platform.topology.mpidr[0]);
    kputs("\n");
    kputs("[smp] topology source=uefi-acpi cpus=");
    kputu(platform.topology.cpu_count);
    kputs("\n");
    kputs("[acpi] uart=0x");
    kputx(platform.pl011_base);
    kputs(" spi=");
    kputu(platform.pl011_spi);
    kputs(" gicd=0x");
    kputx(platform.gicd_base);
    kputs(" gicr=0x");
    kputx(platform.gicr_base);
    kputs(" ver=");
    kputu(platform.gic_version);
    kputs("\n");
}

void dtb_init(const struct boot_context *handoff)
{
    /* Validate the dynamically allocated DTB buffer: must be 8-byte
     * aligned, inside the M0 early identity map [0, AARCH64_BOOT_MAP_END),
     * and disjoint from the kernel boot block. */
#ifndef OS01_HOST_TEST
    const uint64_t map_end = (uint64_t)AARCH64_BOOT_MAP_END;
    const uint64_t b_start = (uint64_t)AARCH64_BOOT_BLOCK_BASE;
    const uint64_t b_end = (uint64_t)AARCH64_BOOT_BLOCK_END;
#endif
    if (!boot_context_valid(handoff))
        dtb_fatal("UEFI handoff invalid");
    if (!(handoff->flags & BOOT_CONTEXT_HAS_DTB)) {
        if (handoff->flags & BOOT_CONTEXT_HAS_ACPI) {
            acpi_init_platform(handoff);
            return;
        }
        dtb_fatal("UEFI handoff has no DTB");
    }
    uint64_t addr = handoff->firmware.dtb;
#ifdef OS01_HOST_TEST
    if (addr == 0 || (addr & 7))
        dtb_fatal("DTB header outside UEFI handoff copy");
#else
    if (addr == 0 || addr >= map_end || 40 > map_end - addr || (addr & 7))
        dtb_fatal("DTB header outside UEFI handoff copy");
    if (addr < b_end && addr + 40 > b_start)
        dtb_fatal("DTB header outside UEFI handoff copy");
#endif
#ifdef OS01_HOST_TEST
    const uint8_t *b = (const uint8_t *)(uintptr_t)addr;
#else
    const uint8_t *b = (addr < UINT64_C(0xffff000000000000))
        ? (const uint8_t *)(uintptr_t)Phy_To_Virt(addr)
        : (const uint8_t *)(uintptr_t)addr;
#endif
    uint32_t size = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 |
                    (uint32_t)b[6] << 8 | b[7];
#ifdef OS01_HOST_TEST
    if (size < 40)
        dtb_fatal("DTB size outside UEFI handoff copy");
#else
    if (size < 40 || size > map_end - addr)
        dtb_fatal("DTB size outside UEFI handoff copy");
    if (addr < b_end && addr + size > b_start)
        dtb_fatal("DTB size outside UEFI handoff copy");
#endif
    uint64_t bsp = dtb_read_mpidr_el1();
    uint32_t cpu_count = 0u;
    int count_rc = aarch64_dtb_count_cpus(b, size, &cpu_count);
    if (count_rc == -1) dtb_fatal("malformed UEFI DTB");
    if (cpu_count == 0u) dtb_fatal("invalid CPU topology");

    /* Parse straight into the global `platform`: the parser zeroes its
     * out struct itself, so this replaces the former zeroed 648 B stack
     * temporary plus the copy into `platform` — same result, and it
     * keeps the frame inside the 512 B budget (stack_frame_audit.py).
     * Every failure below is fatal (dtb_fatal() halts the BSP), so a
     * half-filled `platform` is never observable.  The parser preserves
     * the caller-supplied mpidr table pointer across its zeroing. */
    platform.topology.mpidr = alloc_mpidr_table(cpu_count);
    platform.topology.mpidr_capacity = cpu_count;
    int rc = aarch64_dtb_parse_for_console(
        b, size, bsp, aarch64_boot_early_console_pa(),
        aarch64_boot_console_firmware_configured(), &platform);
    if (rc == -1) dtb_fatal("malformed UEFI DTB");
    if (rc == -2) dtb_fatal("invalid CPU topology");
    if (rc == -3) dtb_fatal("invalid PSCI binding");
    if (rc) dtb_fatal("unsupported or missing platform devices");
    if (aarch64_dtb_parse_pcie(b, size, &s_pcie_topology) < 0) {
        for (uint32_t i = 0; i < sizeof(s_pcie_topology); ++i)
            ((volatile uint8_t *)&s_pcie_topology)[i] = 0;
        kputs("[dtb] warn: PCIe DTB parse failed; disabling PCIe\n");
    }
    if (aarch64_dtb_parse_rp1_xhci(b, size, &s_rp1_xhci_desc) < 0) {
        for (uint32_t i = 0; i < sizeof(s_rp1_xhci_desc); ++i)
            ((volatile uint8_t *)&s_rp1_xhci_desc)[i] = 0;
    }
    if (aarch64_dtb_parse_rp1_irq(b, size, platform.gicd_base,
                                  aarch64_boot_early_console_pa(),
                                  &s_rp1_irq_desc) < 0) {
        for (uint32_t i = 0; i < sizeof(s_rp1_irq_desc); ++i)
            ((volatile uint8_t *)&s_rp1_irq_desc)[i] = 0;
    }
    if (aarch64_dtb_parse_rp1_eth(b, size, &s_rp1_eth_desc) < 0) {
        for (uint32_t i = 0; i < sizeof(s_rp1_eth_desc); ++i)
            ((volatile uint8_t *)&s_rp1_eth_desc)[i] = 0;
    }
    for (uint32_t i = 0; i < sizeof(s_qcom_tsens_desc); ++i)
        ((volatile uint8_t *)&s_qcom_tsens_desc)[i] = 0;
    if (aarch64_dtb_parse_bcm2712_thermal(b, size, &s_bcm2712_thermal_desc) < 0) {
        for (uint32_t i = 0; i < sizeof(s_bcm2712_thermal_desc); ++i)
            ((volatile uint8_t *)&s_bcm2712_thermal_desc)[i] = 0;
    }
    kputs("[dtb] /cpus: ");
    kputu(platform.topology.cpu_count);
    kputs(" CPUs, BSP MPIDR=0x");
    kputx(platform.topology.mpidr[0]);
    kputs("\n");
    kputs("[smp] topology source=uefi-dtb cpus=");
    kputu(platform.topology.cpu_count);
    kputs("\n");
    /* The translated device addresses, for bring-up on boards whose buses
     * remap them: a wrong PL011 here is a console printing into nowhere, a
     * wrong GIC is a silent hang at the first interrupt. */
    kputs("[dtb] pl011=0x");
    kputx(platform.pl011_base);
    kputs(" spi=");
    kputu(platform.pl011_spi);
    kputs(" clk=");
    kputu(platform.pl011_clock);
    kputs(" gicd=0x");
    kputx(platform.gicd_base);
    kputs(" gicc=0x");
    kputx(platform.gicc_base);
    kputs("\n");
}

uint64_t dtb_wdt_control_base(void) { return platform.wdt_control_base; }
uint64_t dtb_wdt_refresh_base(void) { return platform.wdt_refresh_base; }
uint32_t dtb_smmuv3_count(void) { return s_smmuv3_count; }
uint64_t dtb_smmuv3_base(uint32_t i) { return (i < s_smmuv3_count) ? s_smmuv3_bases[i] : 0u; }

const char *arch_platform_name(void)
{
#if defined(AARCH64_PLATFORM_ID) && (AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_OPI6PLUS)
    return "opi6plus";
#elif defined(AARCH64_PLATFORM_ID) && (AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_DRAGON_Q8B)
    return "dragon-q8b";
#elif defined(AARCH64_PLATFORM_ID) && (AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_RPI5)
    return "rpi5";
#elif defined(AARCH64_BOOT_BLOCK_BASE) && (AARCH64_BOOT_BLOCK_BASE >= 0x80000000ULL)
    return "dragon-q8b";
#else
    return dtb_is_qemu_virt() ? "qemu-virt" : "rpi5";
#endif
}
