/* kernel/include/bus/virtio/virtio.h — Unified VirtIO bus decoupling MMIO/PCI transports (UDM-2) */
#ifndef _BUS_VIRTIO_VIRTIO_H
#define _BUS_VIRTIO_VIRTIO_H

#include <device/device.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Standard VirtIO device IDs (VirtIO 1.2 specification) */
#define VIRTIO_DEV_NET     1u
#define VIRTIO_DEV_BLK     2u
#define VIRTIO_DEV_CONSOLE 3u
#define VIRTIO_DEV_RNG     4u
#define VIRTIO_DEV_GPU     16u
#define VIRTIO_DEV_INPUT   18u
#define VIRTIO_DEV_ANY     0xFFFFFFFFu

struct virtio_device;

struct virtio_transport_ops {
    uint64_t (*get_features)(struct virtio_device *vdev);
    int      (*finalize_features)(struct virtio_device *vdev, uint64_t features);
    uint8_t  (*get_status)(struct virtio_device *vdev);
    void     (*set_status)(struct virtio_device *vdev, uint8_t status);
    void     (*reset)(struct virtio_device *vdev);
    int      (*read_config)(struct virtio_device *vdev, uint32_t offset,
                            void *buf, size_t len);
    int      (*write_config)(struct virtio_device *vdev, uint32_t offset,
                             const void *buf, size_t len);
    int      (*notify_queue)(struct virtio_device *vdev, uint16_t queue_index);
};

struct virtio_device {
    struct device                      dev;
    uint32_t                           device_id;
    uint32_t                           vendor_id;
    const struct virtio_transport_ops *transport;
    void                              *transport_priv;
};

struct virtio_driver {
    struct device_driver driver;
    const uint32_t      *id_table;
    unsigned int         id_count;
    int  (*probe)(struct virtio_device *vdev);
    void (*remove)(struct virtio_device *vdev);
    void (*shutdown)(struct virtio_device *vdev);
};

static inline struct virtio_device *to_virtio_device(struct device *dev)
{
    if (!dev)
        return NULL;
    return (struct virtio_device *)((char *)dev - offsetof(struct virtio_device, dev));
}

static inline const struct virtio_driver *to_virtio_driver(const struct device_driver *drv)
{
    if (!drv)
        return NULL;
    return (const struct virtio_driver *)((const char *)drv - offsetof(struct virtio_driver, driver));
}

struct bus_type *virtio_bus_type_get(void);
int  virtio_bus_init(void);
int  virtio_device_register(struct virtio_device *vdev);
void virtio_device_unregister(struct virtio_device *vdev);
int  virtio_register_driver(struct virtio_driver *vdrv);
void virtio_unregister_driver(struct virtio_driver *vdrv);

/* Transport-agnostic convenience wrappers */
uint64_t virtio_get_features(struct virtio_device *vdev);
int      virtio_finalize_features(struct virtio_device *vdev, uint64_t features);
uint8_t  virtio_get_status(struct virtio_device *vdev);
void     virtio_set_status(struct virtio_device *vdev, uint8_t status);
void     virtio_reset(struct virtio_device *vdev);
int      virtio_read_config(struct virtio_device *vdev, uint32_t offset,
                            void *buf, size_t len);
int      virtio_write_config(struct virtio_device *vdev, uint32_t offset,
                             const void *buf, size_t len);
int      virtio_notify_queue(struct virtio_device *vdev, uint16_t queue_index);

#endif /* _BUS_VIRTIO_VIRTIO_H */
