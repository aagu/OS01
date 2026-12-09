/* kernel/include/driver/xhci_platform.h — shared DWC3 probe & platform xHCI attach helpers */
#ifndef _DRIVER_XHCI_PLATFORM_H
#define _DRIVER_XHCI_PLATFORM_H

#include <bus/platform/platform.h>
#include <device/device.h>
#include <driver/xhci.h>
#include <stdint.h>

/* Validate a DWC3 core through its global registers before any xHCI attach.
 * The caller supplies the mapped aperture (base, span) and the offset of the
 * DWC3 global registers inside it (0xC100 when co-located with the xHCI
 * capability window, 0 for a dedicated DWC3 window).  The window must cover
 * globals_offset + 0x44 bytes; the check is performed with subtraction so a
 * declared aperture shorter than the required register window is rejected
 * before the first MMIO read.  Returns 0 when the core is in host mode,
 * -EINVAL for bad pointers/lengths and -ENODEV for a legal window that is
 * not a Synopsys core in host mode. */
int xhci_dwc3_check_host(volatile uint8_t *base, uint64_t span,
                         uint32_t globals_offset);

/* Allocate and initialise a controller for a platform xHCI host: lock, MMIO
 * window, UDM parent, location string and capability parse.  On failure
 * *out is NULL and no object is left behind; DMA ops/context and boot
 * routing stay with the board caller. */
int xhci_platform_prepare(volatile uint8_t *mmio, uint64_t phys, uint64_t len,
                          struct device *parent, const char *loc,
                          struct xhci_controller **out);

/* Take ownership of a prepared controller and run the firmware takeover,
 * reset, DMA allocation, ring programming, run, publish and port probe
 * sequence.  Failure ownership follows the latest halt evidence: unconfirmed
 * halts keep the object (poisoned, DMA retained) and report DEVICE_UNSAFE
 * via device_fail_unsafe(); confirmed halts release.  A published controller
 * is owned by the xHCI controller table. */
int xhci_platform_start(struct xhci_controller *ctrl);

/* Register a single platform device and bind it to its driver using the
 * shared device/resource initialisation.  Raw add/register/bind errors are
 * propagated; the caller decides enumeration policy (skip vs stop). */
int xhci_platform_register_bind(struct platform_device *pdev,
                                const char *name, const char *compatible,
                                uint64_t phys, uint64_t span, void *probe_data);

#endif /* _DRIVER_XHCI_PLATFORM_H */
