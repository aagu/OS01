/* kernel/bus/virtio/core.c — Unified VirtIO bus decoupling MMIO/PCI transports (UDM-2) */
#include <bus/virtio/virtio.h>
#include <errno.h>
#include <stddef.h>

static int virtio_bus_match(struct device *dev, const struct device_driver *drv)
{
    struct virtio_device *vdev = to_virtio_device(dev);
    const struct virtio_driver *vdrv = to_virtio_driver(drv);
    if (!vdev || !vdrv || !vdrv->id_table || vdrv->id_count == 0)
        return 0;

    for (unsigned int i = 0; i < vdrv->id_count; i++) {
        uint32_t id = vdrv->id_table[i];
        if (id == VIRTIO_DEV_ANY || id == vdev->device_id)
            return 1;
    }
    return 0;
}

static int virtio_bus_probe(struct device *dev, const struct device_driver *drv)
{
    struct virtio_device *vdev = to_virtio_device(dev);
    const struct virtio_driver *vdrv = to_virtio_driver(drv);
    if (!vdev || !vdrv || !vdev->transport)
        return -EINVAL;
    if (vdrv->probe)
        return vdrv->probe(vdev);
    if (drv->probe)
        return drv->probe(dev);
    return 0;
}

static void virtio_bus_remove(struct device *dev)
{
    struct virtio_device *vdev = to_virtio_device(dev);
    if (!vdev || !dev->driver)
        return;
    const struct virtio_driver *vdrv = to_virtio_driver(dev->driver);
    if (vdrv && vdrv->remove) {
        vdrv->remove(vdev);
    } else if (dev->driver->remove) {
        dev->driver->remove(dev);
    }
}

static void virtio_bus_shutdown(struct device *dev)
{
    struct virtio_device *vdev = to_virtio_device(dev);
    if (!vdev || !dev->driver)
        return;
    const struct virtio_driver *vdrv = to_virtio_driver(dev->driver);
    if (vdrv && vdrv->shutdown) {
        vdrv->shutdown(vdev);
    } else if (dev->driver->shutdown) {
        dev->driver->shutdown(dev);
    }
}

static struct bus_type s_virtio_bus = {
    .name          = "virtio",
    .enumerate     = NULL,
    .match         = virtio_bus_match,
    .probe         = virtio_bus_probe,
    .remove        = virtio_bus_remove,
    .shutdown      = virtio_bus_shutdown,
    .bind_all      = NULL,
    .tally_summary = NULL,
};

struct bus_type *virtio_bus_type_get(void)
{
    return &s_virtio_bus;
}

int virtio_bus_init(void)
{
    if (bus_find(s_virtio_bus.name))
        return 0;
    return bus_register(&s_virtio_bus);
}

int virtio_device_register(struct virtio_device *vdev)
{
    if (!vdev || !vdev->transport || vdev->device_id == 0)
        return -EINVAL;
    int rc = virtio_bus_init();
    if (rc != 0 && rc != -EEXIST)
        return rc;
    vdev->dev.bus = &s_virtio_bus;
    return device_register(&vdev->dev);
}

void virtio_device_unregister(struct virtio_device *vdev)
{
    if (!vdev)
        return;
    device_unregister(&vdev->dev);
}

int virtio_register_driver(struct virtio_driver *vdrv)
{
    if (!vdrv || !vdrv->driver.name || vdrv->driver.name[0] == '\0')
        return -EINVAL;
    int rc = virtio_bus_init();
    if (rc != 0 && rc != -EEXIST)
        return rc;
    vdrv->driver.bus = &s_virtio_bus;
    return driver_register(&vdrv->driver);
}

void virtio_unregister_driver(struct virtio_driver *vdrv)
{
    if (!vdrv)
        return;
    driver_unregister(&vdrv->driver);
}

/* ── Transport-agnostic convenience wrappers ─────────────────────────── */

uint64_t virtio_get_features(struct virtio_device *vdev)
{
    if (!vdev || !vdev->transport || !vdev->transport->get_features)
        return 0;
    return vdev->transport->get_features(vdev);
}

int virtio_finalize_features(struct virtio_device *vdev, uint64_t features)
{
    if (!vdev || !vdev->transport || !vdev->transport->finalize_features)
        return -ENOTSUP;
    return vdev->transport->finalize_features(vdev, features);
}

uint8_t virtio_get_status(struct virtio_device *vdev)
{
    if (!vdev || !vdev->transport || !vdev->transport->get_status)
        return 0;
    return vdev->transport->get_status(vdev);
}

void virtio_set_status(struct virtio_device *vdev, uint8_t status)
{
    if (!vdev || !vdev->transport || !vdev->transport->set_status)
        return;
    vdev->transport->set_status(vdev, status);
}

void virtio_reset(struct virtio_device *vdev)
{
    if (!vdev || !vdev->transport || !vdev->transport->reset)
        return;
    vdev->transport->reset(vdev);
}

int virtio_read_config(struct virtio_device *vdev, uint32_t offset,
                       void *buf, size_t len)
{
    if (!vdev || !vdev->transport || !vdev->transport->read_config)
        return -ENOTSUP;
    return vdev->transport->read_config(vdev, offset, buf, len);
}

int virtio_write_config(struct virtio_device *vdev, uint32_t offset,
                        const void *buf, size_t len)
{
    if (!vdev || !vdev->transport || !vdev->transport->write_config)
        return -ENOTSUP;
    return vdev->transport->write_config(vdev, offset, buf, len);
}

int virtio_notify_queue(struct virtio_device *vdev, uint16_t queue_index)
{
    if (!vdev || !vdev->transport || !vdev->transport->notify_queue)
        return -ENOTSUP;
    return vdev->transport->notify_queue(vdev, queue_index);
}
