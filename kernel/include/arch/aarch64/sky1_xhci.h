/* kernel/include/arch/aarch64/sky1_xhci.h — Orange Pi 6 Plus (CIX P1 / Sky1) xHCI provider */
#ifndef OS01_AARCH64_SKY1_XHCI_H
#define OS01_AARCH64_SKY1_XHCI_H

#include <core/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

#define AARCH64_SKY1_MAX_XHCI       10U
#define AARCH64_SKY1_XHCI_MMIO_LEN  0x8000ULL
#define AARCH64_SKY1_DMA_MIN_PA     0x80000000ULL

struct sky1_xhci_desc {
    const char *acpi_name; /* ACPI device name ("XHC0".."XHC5", "USB0".."USB3") */
    uint32_t    uid;       /* ACPI _UID (0..9) */
    uint64_t    mmio_base; /* Memory32Fixed MMIO base */
    uint64_t    mmio_size; /* Memory32Fixed MMIO length (0x8000) */
    uint32_t    gsiv;      /* GICv4 SPI GSIV (Level / ActiveHigh / Exclusive) */
    bool        coherent;  /* ACPI _CCA (false = non-coherent DMA) */
};

/* Return the DSDT-verified Sky1 xHCI controller descriptor table. */
const struct sky1_xhci_desc *sky1_xhci_default_table(uint32_t *out_count);

/* Pre-check and direct-map a table of Sky1 xHCI MMIO windows against the UEFI
 * memory map.  Returns 0 if at least one controller was prepared (or count == 0),
 * or a negative errno if boot_context / MMIO context initialization fails. */
int sky1_xhci_prepare_table(const struct boot_context *boot,
                            const struct sky1_xhci_desc *table,
                            uint32_t count);

/* Early boot hook called from arch_boot_controllers().  Active only on
 * AARCH64_PLATFORM=opi6plus with ACPI handoff present. */
int aarch64_sky1_xhci_prepare(const struct boot_context *boot);

/* Number of Sky1 xHCI controllers prepared during early boot. */
uint32_t sky1_xhci_prepared_count(void);

/* Direct attach helper for unit tests and platform probe. */
int sky1_xhci_attach_mmio(uint32_t index,
                          const struct sky1_xhci_desc *desc,
                          volatile uint8_t *mmio);

#ifdef OS01_HOST_TEST
void sky1_xhci__test_reset(void);
void sky1_xhci__test_set_prepared_slot(uint32_t idx,
                                       const struct sky1_xhci_desc *desc,
                                       volatile uint8_t *mmio_va);
void sky1_xhci__test_set_dma_window(uint64_t min_pa, uint64_t limit_pa);
int sky1_xhci__test_init(void);
int sky1_xhci__test_register(void);
#endif

#endif /* OS01_AARCH64_SKY1_XHCI_H */
