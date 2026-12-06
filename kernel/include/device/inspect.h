/* kernel/include/device/inspect.h — Read-only device tree & root-device diagnostic snapshot (UDM-3) */
#ifndef _DEVICE_INSPECT_H
#define _DEVICE_INSPECT_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum root_diag_stage {
    ROOT_DIAG_NONE = 0,
    ROOT_DIAG_BUS_ENUM,
    ROOT_DIAG_BLOCK_REGISTER,
    ROOT_DIAG_ROOT_MATCH,
    ROOT_DIAG_MOUNTED,
};

struct root_device_diag {
    enum root_diag_stage stage;
    char                 source[32];    /* e.g. "pci-ahci", "virtio-mmio", "usb-msc" */
    char                 selected_disk[32];
    char                 selected_part[32];
    unsigned int         candidates;
    int                  last_error;
};

/* Record root-device discovery/mount progress (usable from early boot
 * failure path AND readable later from /proc/devices). */
void device_inspect_set_root_diag(enum root_diag_stage stage,
                                  const char *source,
                                  unsigned int candidates,
                                  const char *selected_disk,
                                  const char *selected_part,
                                  int last_error);
const struct root_device_diag *device_inspect_get_root_diag(void);

#define DEVICE_INSPECT_MAX_TEXT (256u * 1024u)

/* Format a complete, bounded, read-only Inspect snapshot of the device
 * tree, resources, devfs nodes, and root-device diagnostic state into buf.
 * Returns number of bytes written (excluding NUL terminator). */
size_t device_inspect_format(char *buf, size_t bufsz);

/* Format the single-line root_diag string using only fixed stack storage
 * and the single-writer root diagnostic copy (safe for early fatal paths).
 * If fatal_rc != 0, overrides the formatted err= field without mutating
 * stored state. */
size_t device_inspect_format_root_diag(char *buf, size_t cap, int64_t fatal_rc);

#ifdef OS01_HOST_TEST
void device_inspect_reset_for_test(void);
#endif

#endif /* _DEVICE_INSPECT_H */
