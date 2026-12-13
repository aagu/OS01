#ifndef OS01_AARCH64_PCIE_H
#define OS01_AARCH64_PCIE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct boot_context;
struct pci_device;
struct aarch64_rp1_irq_platform;

#define AARCH64_PCIE_MAX_ROOTS    4U
#define AARCH64_PCIE_MAX_RANGES   8U
#define AARCH64_PCIE_MAX_DMA_RANGES 8U
#define AARCH64_PCIE_MAX_INTMAP   32U
#define AARCH64_GIC_MAX_ITS       4U
#define AARCH64_PCIE_MAX_MSI_MAPS 8U

enum aarch64_pcie_ctrl_kind {
    AARCH64_PCIE_CTRL_NONE = 0,
    AARCH64_PCIE_CTRL_ECAM_GENERIC = 1,
    AARCH64_PCIE_CTRL_BCM2712 = 2, /* Phase-2 RPi5 reservation */
};

struct aarch64_pcie_range {
    uint8_t space;        /* PCI_SPACE_IO / PCI_SPACE_MMIO32 / PCI_SPACE_MMIO64 */
    bool prefetchable;
    bool mapped;          /* true iff Stage-3 pre-mapped this window as Device-nGnRnE */
    uint64_t pci_base;
    uint64_t cpu_base;
    uint64_t size;
};

struct aarch64_pcie_dma_range {
    uint64_t pci_base;
    uint64_t cpu_base;
    uint64_t size;
};

struct aarch64_pcie_intmap_entry {
    uint32_t addr_hi;
    uint32_t int_pin;
    uint32_t gic_intid;
};

struct aarch64_pcie_v2m_desc {
    bool valid;
    uint32_t phandle;
    uint64_t reg_cpu_base;
    uint64_t reg_size;
    uint32_t msi_base_spi;
    uint32_t msi_num_spis;
};

struct aarch64_its_desc {
    bool     valid;
    uint32_t phandle;       /* DTB phandle (0 for ACPI) */
    uint32_t its_id;        /* ACPI MADT ITS ID (0 for DTB) */
    uint64_t reg_cpu_base;  /* GITS base (Control + Translate 128 KiB) */
    uint64_t reg_size;      /* >= 0x20000 */
};

struct aarch64_pcie_msi_map {
    uint32_t rid_base;      /* PCIe RequesterID base */
    uint32_t msi_phandle;   /* DTB ITS/v2m phandle or ACPI ITS ID */
    uint32_t out_base;      /* ITS DeviceID base */
    uint32_t length;        /* DTB: half-open length (0=all); IORT: closed id_count */
    bool     is_iort;       /* true: ACPI IORT semantics; false: DTB msi-map */
    bool     single_map;    /* IORT flags bit 0 (Single Mapping) */
};

struct aarch64_pcie_root_desc {
    bool valid;
    enum aarch64_pcie_ctrl_kind kind;
    uint16_t domain;
    uint8_t bus_start;
    uint8_t bus_end;
    uint32_t msi_phandle;
    uint32_t msi_map_count;
    struct aarch64_pcie_msi_map msi_maps[AARCH64_PCIE_MAX_MSI_MAPS];
    uint64_t reg_cpu_base;
    uint64_t reg_size;
    uint8_t range_count;
    struct aarch64_pcie_range ranges[AARCH64_PCIE_MAX_RANGES];
    bool has_int_map;
    uint8_t int_map_count;
    uint32_t int_map_mask[4];
    struct aarch64_pcie_intmap_entry int_map[AARCH64_PCIE_MAX_INTMAP];
    bool has_dma_ranges;
    uint8_t dma_range_count;
    struct aarch64_pcie_dma_range dma_ranges[AARCH64_PCIE_MAX_DMA_RANGES];
};

struct aarch64_pcie_topology {
    uint32_t root_count;
    struct aarch64_pcie_root_desc roots[AARCH64_PCIE_MAX_ROOTS];
    struct aarch64_pcie_v2m_desc v2m;
    uint32_t its_count;
    struct aarch64_its_desc its[AARCH64_GIC_MAX_ITS];
};

int aarch64_dtb_parse_pcie(const void *blob, uint32_t size,
                           struct aarch64_pcie_topology *out);
const struct aarch64_pcie_topology *aarch64_pcie_topology_get(void);
int aarch64_pcie_prepare(const struct boot_context *ctx);
bool aarch64_pcie_xhci_bar0_ready(const struct pci_device *pdev);
bool aarch64_pcie_bochs_bar0_lookup(const struct pci_device *pdev,
                                    void **out_va, uint64_t *out_size);
bool aarch64_v2m_query(const struct pci_device *pdev,
                       uint64_t *out_doorbell_phys,
                       uint32_t *out_base_spi,
                       uint32_t *out_num_spis);
int aarch64_pci_map_mmio_dev(const struct pci_device *pdev,
                             uint64_t cpu_phys,
                             uint64_t length,
                             void **out_virt);

typedef int (*aarch64_rp1_cfg_read32_fn)(const struct aarch64_rp1_irq_platform *p,
                                         uint16_t off, uint32_t *value);
typedef int (*aarch64_rp1_cfg_write32_fn)(const struct aarch64_rp1_irq_platform *p,
                                          uint16_t off, uint32_t value);

int aarch64_pcie_register_rp1_root(const struct aarch64_rp1_irq_platform *p,
                                   aarch64_rp1_cfg_read32_fn cfg_read32,
                                   aarch64_rp1_cfg_write32_fn cfg_write32);

#endif /* OS01_AARCH64_PCIE_H */
