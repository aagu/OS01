#ifndef _BUS_PCI_PCI_CFG_RW_H
#define _BUS_PCI_PCI_CFG_RW_H

#include <stdint.h>

/*
 * Raw PCI configuration space 8/16/32-bit accessors with width-specific
 * bounds and alignment checks, backed by arch_pci_backend()->read32/write32
 * with RMW serialization.
 *
 * Returns:
 *   0        on success
 *   -ENOTSUP when segment != 0 or offset >= 0x100 on legacy CF8/CFC backends
 *   -EINVAL  on misaligned offset, NULL output pointer, or invalid BDF
 *   -ENODEV  when no PCI backend is available
 */
int pci_raw_cfg_read8(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                      uint16_t offset, uint8_t *out);
int pci_raw_cfg_read16(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint16_t *out);
int pci_raw_cfg_read32(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint32_t *out);

int pci_raw_cfg_write8(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                       uint16_t offset, uint8_t value);
int pci_raw_cfg_write16(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint16_t value);
int pci_raw_cfg_write32(uint16_t segment, uint8_t bus, uint8_t slot, uint8_t fn,
                        uint16_t offset, uint32_t value);

#endif /* _BUS_PCI_PCI_CFG_RW_H */
