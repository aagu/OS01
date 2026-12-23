/* kernel/include/driver/xhci_msc.h — xHCI USB Mass Storage hotplug interface */
#ifndef _DRIVER_XHCI_MSC_H
#define _DRIVER_XHCI_MSC_H

#include <stdbool.h>
#include <stdint.h>

struct xhci_controller;

/* Probe all active MSC slots on ctrl during boot (publish_runtime=false). */
int xhci_msc_probe_controller(struct xhci_controller *ctrl, uint8_t *next_disk);

/* Dynamically attach a single xHCI slot carrying a BOT MSC interface.
 * When publish_runtime is true, publishes /dev/<name> and scans GPT partitions. */
int xhci_msc_attach_slot(struct xhci_controller *ctrl, uint8_t slot_id,
                         bool publish_runtime);

/* Dynamically detach an MSC slot on unplug (marks transport dead, cascades
 * block_device_unregister to partitions + /dev + bcache, and recycles the
 * context slot once in-flight I/O drains). */
void xhci_msc_detach_slot(struct xhci_controller *ctrl, uint8_t slot_id);

#endif /* _DRIVER_XHCI_MSC_H */
