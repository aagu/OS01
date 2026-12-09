/* kernel/include/bus/platform/platform.h — Platform bus (DTB compatible + ACPI HID) (UDM-2) */
#ifndef _BUS_PLATFORM_PLATFORM_H
#define _BUS_PLATFORM_PLATFORM_H

#include <device/device.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define PLATFORM_DEV_F_FW_CONFIGURED (1u << 0)
#define PLATFORM_DEV_F_DMA_COHERENT  (1u << 1)

struct platform_device {
    struct device dev;
    char          compatible[64];
    char          acpi_hid[16];
    uint32_t      clock_hz;
    uint32_t      platform_flags;
};

struct platform_driver {
    struct device_driver driver;
    const char *const   *compat_table;   /* NULL-terminated list of DTB compatible strings */
    const char *const   *acpi_hid_table; /* NULL-terminated list of ACPI _HID strings */
    int  (*probe)(struct platform_device *pdev);
    void (*remove)(struct platform_device *pdev);
    void (*shutdown)(struct platform_device *pdev);
};

static inline struct platform_device *to_platform_device(struct device *dev)
{
    if (!dev)
        return NULL;
    return (struct platform_device *)((char *)dev - offsetof(struct platform_device, dev));
}

static inline const struct platform_driver *to_platform_driver(const struct device_driver *drv)
{
    if (!drv)
        return NULL;
    return (const struct platform_driver *)((const char *)drv - offsetof(struct platform_driver, driver));
}

struct bus_type *platform_bus_type_get(void);
int  platform_bus_init(void);
int  platform_device_register(struct platform_device *pdev);
void platform_device_unregister(struct platform_device *pdev);
int  platform_driver_register(struct platform_driver *pdrv);
void platform_driver_unregister(struct platform_driver *pdrv);

#endif /* _BUS_PLATFORM_PLATFORM_H */
