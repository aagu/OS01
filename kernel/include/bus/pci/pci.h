/* kernel/include/bus/pci/pci.h — Architecture-agnostic PCI subsystem core definitions */
#ifndef _BUS_PCI_PCI_H
#define _BUS_PCI_PCI_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <errno.h>
#include <device/device.h>
#include <arch/pci.h>
#include <bus/pci/msi.h>

#define PCI_ID_ANY UINT32_MAX
#define BUS_UNAVAILABLE (-ENODEV)

/* ── Standard PCI class / subclass / prog_if codes ────────────────
 * Used by the AHCI / NIC descriptors' id_table class_value fields
 * and by host tests verifying class matching.  These were previously
 * declared in <driver/pci.h> (the legacy BDF/port-IO header removed
 * in ARCH-9 Task 9).  Keep them in the canonical bus/pci header so
 * arch-neutral drivers can match on class without depending on x86
 * port I/O types. */
#define PCI_CLASS_MASS_STORAGE   0x01
#define PCI_SUBCLASS_SATA        0x06
#define PCI_PROGIF_AHCI          0x01

#define PCI_CLASS_NETWORK          0x02
#define PCI_SUBCLASS_ETHERNET      0x00

#define PCI_CLASS_DISPLAY          0x03
#define PCI_SUBCLASS_VGA           0x00
#define PCI_SUBCLASS_OTHER         0x80

enum pci_bar_kind {
    PCI_BAR_NONE = 0,
    PCI_BAR_IO,
    PCI_BAR_MMIO32,
    PCI_BAR_MMIO64,
    PCI_BAR_UPPER,
};

struct pci_bar {
    enum pci_bar_kind kind;
    uint64_t address;
    uint64_t size;
    bool valid;
    bool prefetchable;
    uint8_t index;
    uint64_t bus_address;
    bool translated;
};

struct pci_device_id {
    uint32_t vendor;
    uint32_t device;
    uint32_t subvendor;
    uint32_t subdevice;
    uint32_t class_value;
    uint32_t class_mask;
};

struct pci_driver;

struct pci_device {
    struct device dev;
    uint16_t domain;
    uint8_t bus;
    uint8_t slot;
    uint8_t fn;
    uint32_t vendor;
    uint32_t device;
    uint32_t subvendor;
    uint32_t subdevice;
    uint32_t class_code; /* 24-bit: (class << 16) | (subclass << 8) | prog_if */
    struct pci_bar bars[6];
    const struct pci_driver *driver;
    void *driver_data;
    bool enum_error;
    struct pci_msi_state msi;
    struct pci_device *parent_bridge;
    uint8_t header_type;
    uint8_t secondary_bus;
    uint8_t subordinate_bus;
    struct pci_device *next;
};

#define PCI_MAX_BRIDGE_DEPTH 32U

/* PCI-to-PCI Bridge Arch Spec Table 9-1:
 * pin in 1..4 (INTA..INTD), slot in 0..31 -> swizzled pin in 1..4;
 * invalid pin (0 or >4) returns 0. */
static inline uint8_t pci_swizzle_intx_pin(uint8_t pin, uint8_t slot)
{
    if (pin < 1U || pin > 4U) {
        return 0U;
    }
    return (uint8_t)((((uint32_t)(pin - 1U) + (uint32_t)(slot & 0x1FU)) & 3U) + 1U);
}

struct bus_type *pci_bus_type_get(void);
int pci_bus_init(void);
int pci_enumerate(void);
int pci_bind_all(void);
struct pci_device *pci_device_get(unsigned int index);
unsigned int pci_device_count(void);
struct pci_device *pci_device_lookup(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn);
int pci_probe_bar_size(const struct pci_backend *backend, struct pci_bdf bdf,
                       unsigned int index, enum pci_bar_kind kind,
                       uint64_t *size, enum pci_error_scope *scope);
unsigned int pci_udm_omitted_count(void);
void pci_bus_register_discovered_devices(void);
const char *pci_device_driver_name(const struct pci_device *pdev);
const struct pci_device_id *pci_match_id(const struct pci_driver *drv, const struct pci_device *pdev);
int pci_bar_window(const struct pci_device *pdev, unsigned int index, enum pci_bar_kind required,
                   uint64_t offset, uint64_t length, uint64_t *physical);
int pci_iomap_range(const struct pci_device *pdev, unsigned int index,
                    uint64_t offset, uint64_t length, void **out_virt);
int pci_map_bar_mmio(const struct pci_device *pdev, unsigned int index,
                     uint64_t min_size, uint64_t *phys_out,
                     void **virt_out, uint64_t *len_out);
int pci_config_read32(struct pci_device *pdev, uint16_t offset, uint32_t *out);
int pci_config_write32(struct pci_device *pdev, uint16_t offset, uint32_t value);
int pci_set_bus_master(struct pci_device *pdev, bool enabled);
int pci_set_intx(struct pci_device *pdev, bool enabled);
int pci_set_decode(struct pci_device *pdev, bool io, bool mmio);
int pci_route_gsi(struct pci_device *pdev, uint32_t *out);
int pci_interrupts_disable(struct pci_device *pdev);
int pci_dma_translate(const struct pci_device *pdev, uint64_t cpu_phys,
                      uint64_t size, uint64_t *out_dma_addr);
int pci_dma_to_phys(const struct pci_device *pdev, uint64_t dma_addr,
                    uint64_t size, uint64_t *out_cpu_phys);

#ifdef OS01_HOST_TEST
void pci_core_reset_for_test(void);
void pci_bus_reset_for_test(void);
#endif

#endif /* _BUS_PCI_PCI_H */
