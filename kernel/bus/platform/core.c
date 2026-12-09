/* kernel/bus/platform/core.c — Platform bus core (DTB compatible + ACPI HID) (UDM-2) */
#include <bus/platform/platform.h>
#include <errno.h>
#include <string.h>

static int platform_bus_match(struct device *dev, const struct device_driver *drv)
{
    struct platform_device *pdev = to_platform_device(dev);
    const struct platform_driver *pdrv = to_platform_driver(drv);
    if (!pdev || !pdrv)
        return 0;

    if (pdev->compatible[0] != '\0' && pdrv->compat_table) {
        for (unsigned i = 0; pdrv->compat_table[i] != NULL; i++) {
            if (strcmp(pdev->compatible, pdrv->compat_table[i]) == 0)
                return 1;
        }
    }

    if (pdev->acpi_hid[0] != '\0' && pdrv->acpi_hid_table) {
        for (unsigned i = 0; pdrv->acpi_hid_table[i] != NULL; i++) {
            if (strcmp(pdev->acpi_hid, pdrv->acpi_hid_table[i]) == 0)
                return 1;
        }
    }

    return 0;
}

static int platform_bus_probe(struct device *dev, const struct device_driver *drv)
{
    struct platform_device *pdev = to_platform_device(dev);
    const struct platform_driver *pdrv = to_platform_driver(drv);
    if (!pdev || !pdrv)
        return -EINVAL;
    if (pdrv->probe)
        return pdrv->probe(pdev);
    if (drv->probe)
        return drv->probe(dev);
    return 0;
}

static void platform_bus_remove(struct device *dev)
{
    struct platform_device *pdev = to_platform_device(dev);
    if (!pdev || !dev->driver)
        return;
    const struct platform_driver *pdrv = to_platform_driver(dev->driver);
    if (pdrv && pdrv->remove) {
        pdrv->remove(pdev);
    } else if (dev->driver->remove) {
        dev->driver->remove(dev);
    }
}

static void platform_bus_shutdown(struct device *dev)
{
    struct platform_device *pdev = to_platform_device(dev);
    if (!pdev || !dev->driver)
        return;
    const struct platform_driver *pdrv = to_platform_driver(dev->driver);
    if (pdrv && pdrv->shutdown) {
        pdrv->shutdown(pdev);
    } else if (dev->driver->shutdown) {
        dev->driver->shutdown(dev);
    }
}

static struct bus_type s_platform_bus = {
    .name          = "platform",
    .enumerate     = NULL,
    .match         = platform_bus_match,
    .probe         = platform_bus_probe,
    .remove        = platform_bus_remove,
    .shutdown      = platform_bus_shutdown,
    .bind_all      = NULL,
    .tally_summary = NULL,
};

struct bus_type *platform_bus_type_get(void)
{
    return &s_platform_bus;
}

int platform_bus_init(void)
{
    if (bus_find(s_platform_bus.name))
        return 0;
    return bus_register(&s_platform_bus);
}

int platform_device_register(struct platform_device *pdev)
{
    if (!pdev)
        return -EINVAL;
    int rc = platform_bus_init();
    if (rc != 0 && rc != -EEXIST)
        return rc;
    pdev->dev.bus = &s_platform_bus;
    return device_register(&pdev->dev);
}

void platform_device_unregister(struct platform_device *pdev)
{
    if (!pdev)
        return;
    device_unregister(&pdev->dev);
}

int platform_driver_register(struct platform_driver *pdrv)
{
    if (!pdrv || !pdrv->driver.name || pdrv->driver.name[0] == '\0')
        return -EINVAL;
    int rc = platform_bus_init();
    if (rc != 0 && rc != -EEXIST)
        return rc;
    pdrv->driver.bus = &s_platform_bus;
    return driver_register(&pdrv->driver);
}

void platform_driver_unregister(struct platform_driver *pdrv)
{
    if (!pdrv)
        return;
    driver_unregister(&pdrv->driver);
}
