/* kernel/bus/usb/core.c — Architecture-neutral USB interface bus core (UDM-2) */
#include <bus/usb/usb.h>
#include <errno.h>
#include <stddef.h>

const struct usb_device_id *usb_match_id(const struct usb_driver *udrv,
                                         const struct usb_interface_device *udev)
{
    if (!udrv || !udev || !udrv->id_table || udrv->id_count == 0)
        return NULL;

    for (unsigned int i = 0; i < udrv->id_count; i++) {
        const struct usb_device_id *id = &udrv->id_table[i];
        if (id->vendor_id != USB_ID_ANY_U16 && id->vendor_id != udev->vendor_id)
            continue;
        if (id->product_id != USB_ID_ANY_U16 && id->product_id != udev->product_id)
            continue;
        if (id->interface_class != USB_ID_ANY_U8 &&
            id->interface_class != udev->interface_class)
            continue;
        if (id->interface_subclass != USB_ID_ANY_U8 &&
            id->interface_subclass != udev->interface_subclass)
            continue;
        if (id->interface_protocol != USB_ID_ANY_U8 &&
            id->interface_protocol != udev->interface_protocol)
            continue;
        return id;
    }

    return NULL;
}

static int usb_bus_match(struct device *dev, const struct device_driver *drv)
{
    struct usb_interface_device *udev = to_usb_interface_device(dev);
    const struct usb_driver *udrv = to_usb_driver(drv);
    return usb_match_id(udrv, udev) != NULL ? 1 : 0;
}

static int usb_bus_probe(struct device *dev, const struct device_driver *drv)
{
    struct usb_interface_device *udev = to_usb_interface_device(dev);
    const struct usb_driver *udrv = to_usb_driver(drv);
    if (!udev || !udrv)
        return -EINVAL;
    const struct usb_device_id *id = usb_match_id(udrv, udev);
    if (!id)
        return -ENODEV;
    if (udrv->probe)
        return udrv->probe(udev, id);
    if (drv->probe)
        return drv->probe(dev);
    return 0;
}

static void usb_bus_remove(struct device *dev)
{
    struct usb_interface_device *udev = to_usb_interface_device(dev);
    if (!udev || !dev->driver)
        return;
    const struct usb_driver *udrv = to_usb_driver(dev->driver);
    if (udrv && udrv->disconnect) {
        udrv->disconnect(udev);
    } else if (dev->driver->remove) {
        dev->driver->remove(dev);
    }
}

static void usb_bus_shutdown(struct device *dev)
{
    if (!dev || !dev->driver)
        return;
    if (dev->driver->shutdown)
        dev->driver->shutdown(dev);
}

static struct bus_type s_usb_bus = {
    .name          = "usb",
    .enumerate     = NULL,
    .match         = usb_bus_match,
    .probe         = usb_bus_probe,
    .remove        = usb_bus_remove,
    .shutdown      = usb_bus_shutdown,
    .bind_all      = NULL,
    .tally_summary = NULL,
};

struct bus_type *usb_bus_type_get(void)
{
    return &s_usb_bus;
}

int usb_bus_init(void)
{
    if (bus_find(s_usb_bus.name))
        return 0;
    return bus_register(&s_usb_bus);
}

int usb_interface_register(struct usb_interface_device *udev)
{
    if (!udev)
        return -EINVAL;
    int rc = usb_bus_init();
    if (rc != 0 && rc != -EEXIST)
        return rc;
    udev->dev.bus = &s_usb_bus;
    return device_register(&udev->dev);
}

void usb_interface_unregister(struct usb_interface_device *udev)
{
    if (!udev)
        return;
    device_unregister(&udev->dev);
}

int usb_register_driver(struct usb_driver *udrv)
{
    if (!udrv || !udrv->driver.name || udrv->driver.name[0] == '\0')
        return -EINVAL;
    int rc = usb_bus_init();
    if (rc != 0 && rc != -EEXIST)
        return rc;
    udrv->driver.bus = &s_usb_bus;
    return driver_register(&udrv->driver);
}

void usb_unregister_driver(struct usb_driver *udrv)
{
    if (!udrv)
        return;
    driver_unregister(&udrv->driver);
}
