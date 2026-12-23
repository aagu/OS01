/* kernel/include/driver/usb_devfs.h — USB devfs node interface */
#ifndef _DRIVER_USB_DEVFS_H
#define _DRIVER_USB_DEVFS_H

#include <stdint.h>
#include <stddef.h>
#include <driver/xhci.h>

#define USB_DEVFS_NAMESPACE "usb"
#define USB_DEVFS_ID_MAX    32
#define USB_DEVFS_PATH_MAX  64
#define USB_DEVFS_FMT_MAX   128

typedef enum {
    USB_ATTR_BUS = 0,
    USB_ATTR_DEVNUM,
    USB_ATTR_PORT,
    USB_ATTR_VENDOR,
    USB_ATTR_PRODUCT,
    USB_ATTR_CLASS,
    USB_ATTR_SUBCLASS,
    USB_ATTR_PROTOCOL,
    USB_ATTR_SPEED,
    USB_ATTR_DESCRIPTORS,
    USB_ATTR_COUNT
} usb_attr_id_t;

/*
 * Reference-counted immutable snapshot of a USB device slot's devfs
 * attributes. Decouples /dev/usb/<bus>-<port>/<attr> lifetime from the
 * underlying xHCI slot so hot-unplugging and reclaiming a slot never
 * causes UAF during concurrent devfs reads.
 */
typedef struct usb_devfs_slot {
    uint32_t refcount;
    uint8_t  bus_id;
    uint8_t  slot_id;
    uint8_t  port_num;
    uint8_t  depth;
    uint32_t route;
    uint8_t  speed;
    struct usb_device_descriptor desc;
    uint8_t *raw_descriptors;
    uint16_t raw_descriptors_len;
} usb_devfs_slot_t;

typedef struct {
    usb_devfs_slot_t *slot;
    uint8_t bus_id;
    uint8_t attr;
} usb_attr_ctx_t;

struct vfs_node;

usb_devfs_slot_t *usb_devfs_snapshot_create(uint8_t bus_id, const struct xhci_slot *slot);
void usb_devfs_slot_get(usb_devfs_slot_t *snap);
void usb_devfs_slot_put(usb_devfs_slot_t *snap);

int usb_devfs_format_attr(const struct xhci_slot *slot, uint8_t bus_id,
                           usb_attr_id_t attr, char *buf, size_t size);
int usb_devfs_format_snapshot_attr(const usb_devfs_slot_t *snap,
                                    usb_attr_id_t attr, char *buf, size_t size);
int usb_devfs_register_snapshot(usb_devfs_slot_t *snap);
int usb_devfs_register_slot(uint8_t bus_id, const struct xhci_slot *slot);
int usb_devfs_format_dev_name(uint8_t bus_id, uint8_t root_port,
                              uint8_t depth, uint32_t route,
                              char *buf, size_t size);
int usb_devfs_unregister_location(uint8_t bus_id, uint8_t root_port,
                                  uint8_t depth, uint32_t route);
int usb_devfs_unregister_slot(uint8_t bus_id, uint8_t port_num);
int usb_devfs_register_all(void);
int usb_attr_read(struct vfs_node *node, uint64_t offset, uint64_t size, void *buffer);

#endif /* _DRIVER_USB_DEVFS_H */
