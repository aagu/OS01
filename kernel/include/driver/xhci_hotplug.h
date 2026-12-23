/* kernel/include/driver/xhci_hotplug.h — xHCI unified hotplug & HID worker (kernel-private) */
#ifndef _KERNEL_DRIVER_XHCI_HOTPLUG_H
#define _KERNEL_DRIVER_XHCI_HOTPLUG_H

#include <stdbool.h>
#include <stdint.h>

int xhci_hotplug_start_worker(void);
bool xhci_hotplug_worker_started(void);
void xhci_hotplug_service_once(uint64_t now_ns);

#ifdef OS01_HOST_TEST
void xhci_hotplug__test_reset(void);
#endif

#endif /* _KERNEL_DRIVER_XHCI_HOTPLUG_H */
