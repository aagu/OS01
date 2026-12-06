/* kernel/include/bus/usb/usb.h — Architecture-neutral USB interface bus (UDM-2) */
#ifndef _BUS_USB_USB_H
#define _BUS_USB_USB_H

#include <device/device.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define USB_ID_ANY_U16 0xFFFFu
#define USB_ID_ANY_U8  0xFFu

/* Standard USB Interface Class codes */
#define USB_CLASS_AUDIO  0x01u
#define USB_CLASS_CDC    0x02u
#define USB_CLASS_HID    0x03u
#define USB_CLASS_MSC    0x08u
#define USB_CLASS_HUB    0x09u
#define USB_CLASS_VENDOR 0xFFu

struct usb_device_id {
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t  interface_class;
    uint8_t  interface_subclass;
    uint8_t  interface_protocol;
};

struct usb_interface_device {
    struct device dev;
    uint8_t       slot_id;
    uint8_t       port_num;
    uint8_t       interface_num;
    uint8_t       speed;
    uint16_t      vendor_id;
    uint16_t      product_id;
    uint8_t       interface_class;
    uint8_t       interface_subclass;
    uint8_t       interface_protocol;
    void         *controller_ctx;
};

struct usb_driver {
    struct device_driver       driver;
    const struct usb_device_id *id_table;
    unsigned int               id_count;
    int  (*probe)(struct usb_interface_device *udev, const struct usb_device_id *id);
    void (*disconnect)(struct usb_interface_device *udev);
};

static inline struct usb_interface_device *to_usb_interface_device(struct device *dev)
{
    if (!dev)
        return NULL;
    return (struct usb_interface_device *)((char *)dev - offsetof(struct usb_interface_device, dev));
}

static inline const struct usb_driver *to_usb_driver(const struct device_driver *drv)
{
    if (!drv)
        return NULL;
    return (const struct usb_driver *)((const char *)drv - offsetof(struct usb_driver, driver));
}

struct bus_type *usb_bus_type_get(void);
int  usb_bus_init(void);
int  usb_interface_register(struct usb_interface_device *udev);
void usb_interface_unregister(struct usb_interface_device *udev);
int  usb_register_driver(struct usb_driver *udrv);
void usb_unregister_driver(struct usb_driver *udrv);
const struct usb_device_id *usb_match_id(const struct usb_driver *udrv,
                                         const struct usb_interface_device *udev);

#endif /* _BUS_USB_USB_H */
