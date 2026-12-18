#ifndef _DRIVER_PVPANIC_H
#define _DRIVER_PVPANIC_H

#include <stdint.h>

#define PVPANIC_PANICKED       (1u << 0)
#define PVPANIC_CRASH_LOADED   (1u << 1)
#define PVPANIC_PANICKED_CRASH (1u << 2)

#define PVPANIC_PCI_VENDOR_REDHAT 0x1B36u
#define PVPANIC_PCI_DEVICE_ID     0x0011u

/* Probe & initialize pvpanic (MMIO/PCI). Safe no-op when absent. */
void pvpanic_init(void);

/* Notify hypervisor of a fatal kernel event (panic or fatal trap).
 * Safe to call even if pvpanic is absent or from panic/IRQ context. */
void pvpanic_notify(uint8_t events);

/* Returns 1 if pvpanic hardware is attached, 0 otherwise. */
int pvpanic_present(void);

#ifdef OS01_HOST_TEST
void pvpanic_set_mmio_for_test(volatile uint8_t *reg);
void pvpanic_reset_for_test(void);
#endif

#endif /* _DRIVER_PVPANIC_H */
