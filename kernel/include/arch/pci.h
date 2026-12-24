/* kernel/include/arch/pci.h — Architecture-specific PCI backend interface */
#ifndef _ARCH_PCI_H
#define _ARCH_PCI_H

#include <stdint.h>
#include <stdbool.h>

struct pci_device;

struct pci_root {
    uint16_t domain;
    uint8_t bus;
};

struct pci_bdf {
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t fn;
};

enum pci_error_scope {
    PCI_ERROR_FUNCTION = 0,
    PCI_ERROR_ROOT,
};

#define PCI_SPACE_IO      1U
#define PCI_SPACE_MMIO32  2U
#define PCI_SPACE_MMIO64  3U

struct pci_backend {
    const struct pci_root *roots;
    unsigned int root_count;
    int (*read32)(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn, uint16_t offset, uint32_t *out, enum pci_error_scope *scope);
    int (*write32)(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn, uint16_t offset, uint32_t value, enum pci_error_scope *scope);
    int (*route_gsi)(const struct pci_device *pdev, uint32_t *out);

    /* Phase-1 extensions: zero/NULL preserves legacy x86_64 behavior */
    uint16_t max_config_offset;
    int (*translate_resource)(uint16_t domain, uint8_t space,
                              uint64_t pci_addr, uint64_t size,
                              uint64_t *out_cpu_addr);
    int (*bus_range)(uint16_t domain, uint8_t *out_bus_start, uint8_t *out_bus_end);
    int (*map_mmio)(uint16_t domain, uint64_t cpu_phys, uint64_t length, void **out_virt);
    bool (*can_size_bar)(struct pci_bdf bdf);
    uint64_t (*prepared_bar_size)(struct pci_bdf bdf, unsigned int index, uint64_t raw_pci_addr);

    /* Phase-2 extensions: zero/NULL preserves 1:1 identity DMA mapping */
    int (*translate_dma)(uint16_t domain, uint64_t cpu_phys, uint64_t size,
                         uint64_t *out_dma_addr);
    int (*translate_dma_to_cpu)(uint16_t domain, uint64_t dma_addr, uint64_t size,
                                uint64_t *out_cpu_phys);

    /* Phase-3 extension: optional MMIO unmap hook (NULL = direct-mapped no-op) */
    void (*unmap_mmio)(uint16_t domain, void *virt, uint64_t length);
};

const struct pci_backend *arch_pci_backend(void);

/* Architecture-level pre-probe readiness check for a PCI device
 * (default true; e.g. aarch64 verifies pre-authorized BAR0 windows). */
bool arch_pci_device_ready(const struct pci_device *pdev);

#endif /* _ARCH_PCI_H */
