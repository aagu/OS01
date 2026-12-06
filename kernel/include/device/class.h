/* kernel/include/device/class.h — Standard UDM-3 device classes & unified devfs publishing */
#ifndef _DEVICE_CLASS_H
#define _DEVICE_CLASS_H

#include <device/device.h>
#include <stdbool.h>
#include <stddef.h>

struct devfs_ops;
struct block_device;

enum device_class_id {
    DEVICE_CLASS_TTY = 0,
    DEVICE_CLASS_BLOCK,
    DEVICE_CLASS_NET,
    DEVICE_CLASS_INPUT,
    DEVICE_CLASS_DISPLAY,
    DEVICE_CLASS_COUNT,
};

enum device_node_kind {
    DEV_NODE_NONE = 0,
    DEV_NODE_CHRDEV,
    DEV_NODE_BLKDEV,
};

struct device_class_node {
    enum device_node_kind   kind;
    char                    devfs_path[64]; /* Relative path under /dev, e.g. "ttyS0" */
    const struct devfs_ops *chr_ops;        /* Used when kind == DEV_NODE_CHRDEV */
    struct block_device    *blk_dev;        /* Used when kind == DEV_NODE_BLKDEV */
    void                   *priv;           /* Private data for chrdev */
    bool                    published;
};

/* Optional devfs publisher hooks (defaults to devfs_register_path /
 * devfs_register_blkdev_path when linked; injectable for hosttests). */
struct device_class_devfs_hooks {
    int (*register_chrdev)(const char *path, void *priv, const struct devfs_ops *ops);
    int (*register_blkdev)(const char *path, struct block_device *blk);
};

int  device_classes_init(void);
struct device_class *device_class_get(enum device_class_id id);
const char *device_class_name(enum device_class_id id);

/* Bind a device to one of the five canonical classes and attach its
 * optional devfs publication descriptor.  If the device is already
 * registered and devfs is ready, publishes immediately; otherwise
 * publication happens automatically on device_register() or
 * device_class_publish_all(). */
int  device_class_bind_node(struct device *dev, enum device_class_id id,
                            const struct device_class_node *node);
const struct device_class_node *device_class_get_node(const struct device *dev);
bool device_class_snapshot_node(const struct device *dev, char *devfs_path, size_t path_cap);

/* Mark devfs ready and publish all pending class nodes (idempotent).
 * Returns the number of newly published nodes (>=0) or negative errno. */
int  device_class_publish_all(void);
int  device_class_publish_block_node(const struct block_device *bdev, bool *owned);
void device_class_set_devfs_ready(bool ready);
bool device_class_devfs_is_ready(void);

unsigned int device_class_count_devices(enum device_class_id id);

#ifdef OS01_HOST_TEST
void device_classes_reset_for_test(void);
void device_class_set_devfs_hooks_for_test(const struct device_class_devfs_hooks *hooks);
#endif

#endif /* _DEVICE_CLASS_H */
