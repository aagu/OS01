/* kernel/device/class.c — Standard UDM-3 device classes & unified devfs auto-publishing
 *
 * Zero heap allocation, architecture-neutral.  Manages the five canonical
 * classes (tty, block, net, input, display) and centralizes /dev node
 * publication so drivers no longer scatter ad-hoc devfs_register_* calls.
 */
#include <device/class.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <string.h>

/* Weak references into devfs so minimal hosttests can run without VFS */
extern int devfs_register_path(const char *path, void *private_data,
                               const struct devfs_ops *ops) __attribute__((weak));
extern int devfs_register_blkdev_path(const char *path,
                                      struct block_device *dev) __attribute__((weak));

struct class_node_slot {
    struct device           *dev;
    enum device_class_id     cls_id;
    struct device_class_node node;
    bool                     in_use;
};

static spinlock_T s_class_lock = { .lock = 1UL };
static struct class_node_slot s_slots[DEVICE_MAX_DEVICES];
static bool s_classes_initialized = false;
static bool s_devfs_ready = false;

#ifdef OS01_HOST_TEST
static const struct device_class_devfs_hooks *s_test_hooks = NULL;
#endif

static const char *const s_class_names[DEVICE_CLASS_COUNT] = {
    [DEVICE_CLASS_TTY]     = "tty",
    [DEVICE_CLASS_BLOCK]   = "block",
    [DEVICE_CLASS_NET]     = "net",
    [DEVICE_CLASS_INPUT]   = "input",
    [DEVICE_CLASS_DISPLAY] = "display",
};

static struct class_node_slot *find_slot(const struct device *dev)
{
    if (!dev)
        return NULL;
    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        if (s_slots[i].in_use && s_slots[i].dev == dev)
            return &s_slots[i];
    }
    return NULL;
}

static struct class_node_slot *alloc_slot(struct device *dev)
{
    struct class_node_slot *existing = find_slot(dev);
    if (existing)
        return existing;
    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        if (!s_slots[i].in_use) {
            memset(&s_slots[i], 0, sizeof(s_slots[i]));
            s_slots[i].dev = dev;
            s_slots[i].in_use = true;
            return &s_slots[i];
        }
    }
    return NULL;
}

static int publish_slot(struct class_node_slot *slot)
{
    if (!slot)
        return 0;

    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    if (!slot->in_use || slot->node.kind == DEV_NODE_NONE || slot->node.published) {
        spin_unlock_irqrestore(&s_class_lock, flags);
        return 0;
    }
    if (slot->node.devfs_path[0] == '\0' || slot->node.devfs_path[0] == '/') {
        spin_unlock_irqrestore(&s_class_lock, flags);
        return -EINVAL;
    }
    if (!s_devfs_ready) {
        spin_unlock_irqrestore(&s_class_lock, flags);
        return 0; /* Deferred until device_class_publish_all() */
    }
    struct device *dev = slot->dev;
    struct device_class_node node_copy = slot->node;
    spin_unlock_irqrestore(&s_class_lock, flags);

    int rc = -ENOTSUP;
    if (node_copy.kind == DEV_NODE_CHRDEV) {
#ifdef OS01_HOST_TEST
        if (s_test_hooks && s_test_hooks->register_chrdev) {
            rc = s_test_hooks->register_chrdev(node_copy.devfs_path,
                                               node_copy.priv,
                                               node_copy.chr_ops);
        } else
#endif
        if (devfs_register_path) {
            rc = devfs_register_path(node_copy.devfs_path,
                                     node_copy.priv,
                                     node_copy.chr_ops);
        }
    } else if (node_copy.kind == DEV_NODE_BLKDEV) {
#ifdef OS01_HOST_TEST
        if (s_test_hooks && s_test_hooks->register_blkdev) {
            rc = s_test_hooks->register_blkdev(node_copy.devfs_path,
                                               node_copy.blk_dev);
        } else
#endif
        if (devfs_register_blkdev_path) {
            rc = devfs_register_blkdev_path(node_copy.devfs_path,
                                            node_copy.blk_dev);
        }
    }

    if (rc == 0) {
        flags = spin_lock_irqsave(&s_class_lock);
        if (slot->in_use && slot->dev == dev &&
            strcmp(slot->node.devfs_path, node_copy.devfs_path) == 0) {
            slot->node.published = true;
        }
        spin_unlock_irqrestore(&s_class_lock, flags);
        return 0;
    }
    return rc;
}

static int builtin_class_dev_add(struct device *dev)
{
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    struct class_node_slot *slot = find_slot(dev);
    spin_unlock_irqrestore(&s_class_lock, flags);
    if (!slot)
        return 0;
    return publish_slot(slot);
}

static void builtin_class_dev_remove(struct device *dev)
{
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    struct class_node_slot *slot = find_slot(dev);
    if (slot) {
        slot->node.published = false;
        slot->in_use = false;
        slot->dev = NULL;
    }
    spin_unlock_irqrestore(&s_class_lock, flags);
}

static struct device_class s_builtin_classes[DEVICE_CLASS_COUNT] = {
    [DEVICE_CLASS_TTY]     = { .name = "tty",     .dev_add = builtin_class_dev_add, .dev_remove = builtin_class_dev_remove },
    [DEVICE_CLASS_BLOCK]   = { .name = "block",   .dev_add = builtin_class_dev_add, .dev_remove = builtin_class_dev_remove },
    [DEVICE_CLASS_NET]     = { .name = "net",     .dev_add = builtin_class_dev_add, .dev_remove = builtin_class_dev_remove },
    [DEVICE_CLASS_INPUT]   = { .name = "input",   .dev_add = builtin_class_dev_add, .dev_remove = builtin_class_dev_remove },
    [DEVICE_CLASS_DISPLAY] = { .name = "display", .dev_add = builtin_class_dev_add, .dev_remove = builtin_class_dev_remove },
};

int device_classes_init(void)
{
    if (s_classes_initialized)
        return 0;

    for (unsigned int i = 0; i < DEVICE_CLASS_COUNT; i++) {
        int rc = device_class_register(&s_builtin_classes[i]);
        if (rc != 0 && rc != -EEXIST)
            return rc;
    }

    s_classes_initialized = true;
    return 0;
}

struct device_class *device_class_get(enum device_class_id id)
{
    if (id >= DEVICE_CLASS_COUNT)
        return NULL;
    return &s_builtin_classes[id];
}

const char *device_class_name(enum device_class_id id)
{
    if (id >= DEVICE_CLASS_COUNT)
        return "unknown";
    return s_class_names[id];
}

int device_class_bind_node(struct device *dev, enum device_class_id id,
                           const struct device_class_node *node)
{
    if (!dev || id >= DEVICE_CLASS_COUNT)
        return -EINVAL;

    int rc = device_classes_init();
    if (rc != 0)
        return rc;

    dev->dev_class = &s_builtin_classes[id];

    if (node && node->kind != DEV_NODE_NONE) {
        if (node->devfs_path[0] == '\0' || node->devfs_path[0] == '/')
            return -EINVAL;
        uint64_t flags = spin_lock_irqsave(&s_class_lock);
        struct class_node_slot *slot = alloc_slot(dev);
        if (!slot) {
            spin_unlock_irqrestore(&s_class_lock, flags);
            return -ENOMEM;
        }
        slot->cls_id = id;
        slot->node = *node;
        slot->node.published = false;
        bool should_pub = dev->registered && s_devfs_ready;
        spin_unlock_irqrestore(&s_class_lock, flags);
        if (should_pub) {
            return publish_slot(slot);
        }
    }

    return 0;
}

const struct device_class_node *device_class_get_node(const struct device *dev)
{
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    struct class_node_slot *slot = find_slot(dev);
    const struct device_class_node *res = slot ? &slot->node : NULL;
    spin_unlock_irqrestore(&s_class_lock, flags);
    return res;
}

bool device_class_snapshot_node(const struct device *dev, char *devfs_path, size_t path_cap)
{
    if (devfs_path && path_cap > 0)
        devfs_path[0] = '\0';
    if (!dev)
        return false;
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    struct class_node_slot *slot = find_slot(dev);
    bool published = false;
    if (slot && slot->in_use && slot->node.published) {
        published = true;
        if (devfs_path && path_cap > 0) {
            size_t i = 0;
            for (; i + 1 < path_cap && slot->node.devfs_path[i] != '\0'; i++)
                devfs_path[i] = slot->node.devfs_path[i];
            devfs_path[i] = '\0';
        }
    }
    spin_unlock_irqrestore(&s_class_lock, flags);
    return published;
}

void device_class_set_devfs_ready(bool ready)
{
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    s_devfs_ready = ready;
    spin_unlock_irqrestore(&s_class_lock, flags);
}

bool device_class_devfs_is_ready(void)
{
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    bool r = s_devfs_ready;
    spin_unlock_irqrestore(&s_class_lock, flags);
    return r;
}

int device_class_publish_all(void)
{
    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    s_devfs_ready = true;
    spin_unlock_irqrestore(&s_class_lock, flags);

    int published_now = 0;
    int first_err = 0;

    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        flags = spin_lock_irqsave(&s_class_lock);
        struct class_node_slot *slot = &s_slots[i];
        bool candidate = slot->in_use && slot->dev && slot->dev->registered &&
                         slot->node.kind != DEV_NODE_NONE && !slot->node.published;
        spin_unlock_irqrestore(&s_class_lock, flags);
        if (!candidate)
            continue;
        int rc = publish_slot(slot);
        if (rc != 0) {
            if (first_err == 0)
                first_err = rc;
            continue;
        }
        published_now++;
    }

    return first_err != 0 ? first_err : published_now;
}

int device_class_publish_block_node(const struct block_device *bdev, bool *owned)
{
    if (owned)
        *owned = false;
    if (!bdev)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&s_class_lock);
    struct class_node_slot *match = NULL;
    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        if (s_slots[i].in_use &&
            s_slots[i].cls_id == DEVICE_CLASS_BLOCK &&
            s_slots[i].node.kind == DEV_NODE_BLKDEV &&
            s_slots[i].node.blk_dev == bdev) {
            match = &s_slots[i];
            break;
        }
    }
    if (!match) {
        spin_unlock_irqrestore(&s_class_lock, flags);
        return 0;
    }
    if (owned)
        *owned = true;
    bool ready = s_devfs_ready;
    bool already_pub = match->node.published;
    spin_unlock_irqrestore(&s_class_lock, flags);

    if (!ready || already_pub)
        return 0;
    return publish_slot(match);
}

struct class_count_ctx {
    struct device_class *target;
    unsigned int         count;
};

static int count_class_cb(struct device *dev, void *ctx)
{
    struct class_count_ctx *c = (struct class_count_ctx *)ctx;
    if (dev && dev->dev_class == c->target)
        c->count++;
    return 0;
}

unsigned int device_class_count_devices(enum device_class_id id)
{
    if (id >= DEVICE_CLASS_COUNT)
        return 0;
    struct class_count_ctx ctx = {
        .target = &s_builtin_classes[id],
        .count  = 0,
    };
    (void)device_for_each(count_class_cb, &ctx);
    return ctx.count;
}

#ifdef OS01_HOST_TEST
void device_classes_reset_for_test(void)
{
    spin_init(&s_class_lock);
    memset(s_slots, 0, sizeof(s_slots));
    s_classes_initialized = false;
    s_devfs_ready = false;
    s_test_hooks = NULL;
}

void device_class_set_devfs_hooks_for_test(const struct device_class_devfs_hooks *hooks)
{
    s_test_hooks = hooks;
}
#endif
