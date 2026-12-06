/* kernel/device/core.c — Unified device, bus, driver, class, and resource core (UDM-1)
 *
 * Zero heap allocation, architecture-neutral, safe for pre-slab / pre-GS
 * early boot and host unit tests.
 *
 * Concurrency precondition (UDM-4 production-wiring prerequisite):
 * The static registries (s_devices, s_buses, s_drivers, s_classes) and
 * children_head links are currently lock-free and assume single-threaded
 * boot-time mutation (SUBSYS_PHASE_6) or external serialization.  Before
 * wiring runtime IRQ/task-context hotplug (e.g., USB hot-unplug), protect
 * registry mutations and traversals with a dedicated spinlock.
 */
#include <device/device.h>
#include <errno.h>
#include <string.h>

static uint64_t s_next_device_id = 1;
static bool s_device_core_initialized = false;

static struct bus_type *s_buses[DEVICE_MAX_BUSES];
static unsigned int s_bus_count = 0;

static struct device *s_devices[DEVICE_MAX_DEVICES];
static unsigned int s_device_count = 0;

static const struct device_driver *s_drivers[DEVICE_MAX_DRIVERS];
static unsigned int s_driver_count = 0;

static struct device_class *s_classes[DEVICE_MAX_CLASSES];
static unsigned int s_class_count = 0;

static void copy_dev_name(char dst[64], const char *src)
{
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    for (; i < 63 && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

int device_core_init(void)
{
    if (s_device_core_initialized) {
        return 0;
    }
    s_device_core_initialized = true;
    s_next_device_id = 1;
    return 0;
}

#ifdef OS01_HOST_TEST
void device_core_reset_for_test(void)
{
    s_device_core_initialized = false;
    s_next_device_id = 1;
    memset(s_buses, 0, sizeof(s_buses));
    s_bus_count = 0;
    memset(s_devices, 0, sizeof(s_devices));
    s_device_count = 0;
    memset(s_drivers, 0, sizeof(s_drivers));
    s_driver_count = 0;
    memset(s_classes, 0, sizeof(s_classes));
    s_class_count = 0;
}
#endif

void device_quarantine(struct device *dev, void *retained_owner)
{
    if (!dev) {
        return;
    }
    dev->quarantined = true;
    dev->retained_owner = retained_owner;
}

uint64_t device_alloc_id(void)
{
    return s_next_device_id++;
}

/* ── Device lifecycle, topology & reference counting ─────────────────── */

void device_init(struct device *dev, const char *name, struct device *parent)
{
    if (!dev) {
        return;
    }
    memset(dev, 0, sizeof(*dev));
    dev->id = device_alloc_id();
    copy_dev_name(dev->name, name);
    dev->parent = parent;
    dev->state = DEV_DISCOVERED;
    __atomic_store_n(&dev->refcount, 1u, __ATOMIC_RELEASE);
}

struct device *device_get(struct device *dev)
{
    if (!dev) {
        return NULL;
    }
    uint32_t cur = __atomic_load_n(&dev->refcount, __ATOMIC_ACQUIRE);
    while (cur > 0) {
        if (__atomic_compare_exchange_n(&dev->refcount, &cur, cur + 1u,
                                        false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            return dev;
        }
    }
    return NULL;
}

void device_put(struct device *dev)
{
    if (!dev) {
        return;
    }
    uint32_t prev = __atomic_fetch_sub(&dev->refcount, 1u, __ATOMIC_ACQ_REL);
    if (prev == 1u) {
        if (!dev->quarantined && dev->release) {
            dev->release(dev);
        }
    }
}

uint32_t device_refcount(const struct device *dev)
{
    if (!dev) {
        return 0;
    }
    return __atomic_load_n(&dev->refcount, __ATOMIC_ACQUIRE);
}

static void unlink_child(struct device *parent, struct device *child)
{
    if (!parent || !child) {
        return;
    }
    struct device **pp = &parent->children_head;
    while (*pp) {
        if (*pp == child) {
            *pp = child->sibling_next;
            child->sibling_next = NULL;
            return;
        }
        pp = &(*pp)->sibling_next;
    }
}

int device_register(struct device *dev)
{
    if (!dev) {
        return -EINVAL;
    }
    if (dev->registered) {
        return -EEXIST;
    }
    if (s_device_count >= DEVICE_MAX_DEVICES) {
        return -ENOMEM;
    }
    if (dev->id == 0) {
        dev->id = device_alloc_id();
    }
    if (device_refcount(dev) == 0) {
        __atomic_store_n(&dev->refcount, 1u, __ATOMIC_RELEASE);
    }

    if (dev->parent) {
        device_get(dev->parent);
        /* Append to preserve discovery order among siblings */
        dev->sibling_next = NULL;
        struct device **pp = &dev->parent->children_head;
        while (*pp) {
            pp = &(*pp)->sibling_next;
        }
        *pp = dev;
    }

    s_devices[s_device_count++] = dev;
    dev->registered = true;

    if (dev->dev_class && dev->dev_class->dev_add) {
        int rc = dev->dev_class->dev_add(dev);
        if (rc != 0) {
            /* Roll back registration on class hook failure */
            s_devices[--s_device_count] = NULL;
            dev->registered = false;
            if (dev->parent) {
                unlink_child(dev->parent, dev);
                device_put(dev->parent);
            }
            return rc;
        }
    }

    return 0;
}

void device_unregister(struct device *dev)
{
    if (!dev || !dev->registered) {
        return;
    }

    if (dev->state == DEV_BOUND) {
        device_unbind_driver(dev);
    }

    if (dev->dev_class && dev->dev_class->dev_remove) {
        dev->dev_class->dev_remove(dev);
    }

    for (unsigned int i = 0; i < s_device_count; i++) {
        if (s_devices[i] == dev) {
            for (unsigned int j = i; j + 1 < s_device_count; j++) {
                s_devices[j] = s_devices[j + 1];
            }
            s_devices[--s_device_count] = NULL;
            break;
        }
    }

    dev->registered = false;

    if (dev->parent) {
        unlink_child(dev->parent, dev);
        device_put(dev->parent);
    }

    device_put(dev);
}

unsigned int device_count(void)
{
    return s_device_count;
}

struct device *device_find_by_name(const char *name)
{
    if (!name || name[0] == '\0') {
        return NULL;
    }
    for (unsigned int i = 0; i < s_device_count; i++) {
        if (s_devices[i] && strcmp(s_devices[i]->name, name) == 0) {
            return s_devices[i];
        }
    }
    return NULL;
}

int device_for_each(int (*fn)(struct device *dev, void *ctx), void *ctx)
{
    if (!fn) {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < s_device_count; i++) {
        if (!s_devices[i]) {
            continue;
        }
        int rc = fn(s_devices[i], ctx);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

int device_for_each_child(struct device *parent,
                          int (*fn)(struct device *child, void *ctx),
                          void *ctx)
{
    if (!parent || !fn) {
        return -EINVAL;
    }
    for (struct device *c = parent->children_head; c != NULL; c = c->sibling_next) {
        int rc = fn(c, ctx);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

/* ── Resource attachment & queries ───────────────────────────────────── */

int device_add_resource(struct device *dev, const struct resource *res)
{
    if (!dev || !resource_valid(res)) {
        return -EINVAL;
    }
    if (dev->num_resources >= DEVICE_MAX_RESOURCES) {
        return -ENOSPC;
    }
    dev->resources[dev->num_resources++] = *res;
    return 0;
}

const struct resource *device_get_resource(const struct device *dev,
                                           enum resource_type type,
                                           unsigned int index)
{
    if (!dev || type == RESOURCE_NONE) {
        return NULL;
    }
    unsigned int seen = 0;
    for (unsigned int i = 0; i < dev->num_resources; i++) {
        if (dev->resources[i].type == type) {
            if (seen == index) {
                return &dev->resources[i];
            }
            seen++;
        }
    }
    return NULL;
}

const struct resource *device_get_resource_by_name(const struct device *dev,
                                                   enum resource_type type,
                                                   const char *name)
{
    if (!dev || !name || name[0] == '\0') {
        return NULL;
    }
    for (unsigned int i = 0; i < dev->num_resources; i++) {
        if (type != RESOURCE_NONE && dev->resources[i].type != type) {
            continue;
        }
        if (dev->resources[i].name && strcmp(dev->resources[i].name, name) == 0) {
            return &dev->resources[i];
        }
    }
    return NULL;
}

unsigned int device_resource_count(const struct device *dev,
                                   enum resource_type type)
{
    if (!dev) {
        return 0;
    }
    if (type == RESOURCE_NONE) {
        return dev->num_resources;
    }
    unsigned int n = 0;
    for (unsigned int i = 0; i < dev->num_resources; i++) {
        if (dev->resources[i].type == type) {
            n++;
        }
    }
    return n;
}

/* ── Bus, driver & class registries ──────────────────────────────────── */

int bus_register(struct bus_type *bus)
{
    if (!bus || !bus->name || bus->name[0] == '\0') {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < s_bus_count; i++) {
        if (s_buses[i] == bus || strcmp(s_buses[i]->name, bus->name) == 0) {
            return -EEXIST;
        }
    }
    if (s_bus_count >= DEVICE_MAX_BUSES) {
        return -ENOMEM;
    }
    s_buses[s_bus_count++] = bus;
    return 0;
}

void bus_unregister(struct bus_type *bus)
{
    if (!bus) {
        return;
    }
    for (unsigned int i = 0; i < s_bus_count; i++) {
        if (s_buses[i] == bus) {
            for (unsigned int j = i; j + 1 < s_bus_count; j++) {
                s_buses[j] = s_buses[j + 1];
            }
            s_buses[--s_bus_count] = NULL;
            return;
        }
    }
}

struct bus_type *bus_find(const char *name)
{
    if (!name || name[0] == '\0') {
        return NULL;
    }
    for (unsigned int i = 0; i < s_bus_count; i++) {
        if (s_buses[i] && strcmp(s_buses[i]->name, name) == 0) {
            return s_buses[i];
        }
    }
    return NULL;
}

unsigned int bus_count(void)
{
    return s_bus_count;
}

struct bus_type *bus_get(unsigned int index)
{
    if (index >= s_bus_count) {
        return NULL;
    }
    return s_buses[index];
}

int driver_register(const struct device_driver *drv)
{
    if (!drv || !drv->name || drv->name[0] == '\0' || !drv->bus) {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < s_driver_count; i++) {
        if (s_drivers[i] == drv) {
            return -EEXIST;
        }
    }
    if (s_driver_count >= DEVICE_MAX_DRIVERS) {
        return -ENOMEM;
    }
    s_drivers[s_driver_count++] = drv;
    return 0;
}

void driver_unregister(const struct device_driver *drv)
{
    if (!drv) {
        return;
    }
    for (unsigned int i = 0; i < s_driver_count; i++) {
        if (s_drivers[i] == drv) {
            for (unsigned int j = i; j + 1 < s_driver_count; j++) {
                s_drivers[j] = s_drivers[j + 1];
            }
            s_drivers[--s_driver_count] = NULL;
            return;
        }
    }
}

unsigned int driver_count_for_bus(const struct bus_type *bus)
{
    if (!bus) {
        return 0;
    }
    unsigned int n = 0;
    for (unsigned int i = 0; i < s_driver_count; i++) {
        if (s_drivers[i] && s_drivers[i]->bus == bus) {
            n++;
        }
    }
    return n;
}

int device_class_register(struct device_class *cls)
{
    if (!cls || !cls->name || cls->name[0] == '\0') {
        return -EINVAL;
    }
    for (unsigned int i = 0; i < s_class_count; i++) {
        if (s_classes[i] == cls || strcmp(s_classes[i]->name, cls->name) == 0) {
            return -EEXIST;
        }
    }
    if (s_class_count >= DEVICE_MAX_CLASSES) {
        return -ENOMEM;
    }
    s_classes[s_class_count++] = cls;
    return 0;
}

struct device_class *device_class_find(const char *name)
{
    if (!name || name[0] == '\0') {
        return NULL;
    }
    for (unsigned int i = 0; i < s_class_count; i++) {
        if (s_classes[i] && strcmp(s_classes[i]->name, name) == 0) {
            return s_classes[i];
        }
    }
    return NULL;
}

/* ── Generic driver binding & bus summary ────────────────────────────── */

int device_bind_driver(struct device *dev, const struct device_driver *drv)
{
    if (!dev || !drv) {
        return -EINVAL;
    }
    if (dev->quarantined || dev->state == DEV_BOUND) {
        return -EBUSY;
    }
    if (dev->bus && drv->bus && dev->bus != drv->bus) {
        return -EINVAL;
    }

    dev->state = DEV_PROBING;
    int rc = 0;
    if (dev->bus && dev->bus->probe) {
        rc = dev->bus->probe(dev, drv);
    } else if (drv->probe) {
        rc = drv->probe(dev);
    }

    if (rc == 0) {
        dev->driver = drv;
        dev->state = DEV_BOUND;
        dev->last_error = 0;
        return 0;
    }

    dev->driver = NULL;
    dev->state = DEV_FAILED;
    dev->last_error = rc;
    return rc;
}

void device_unbind_driver(struct device *dev)
{
    if (!dev || dev->state != DEV_BOUND || !dev->driver) {
        return;
    }
    const struct device_driver *drv = dev->driver;
    if (dev->bus && dev->bus->remove) {
        dev->bus->remove(dev);
    } else if (drv->remove) {
        drv->remove(dev);
    }
    dev->driver = NULL;
    dev->state = DEV_UNBOUND;
}

int bus_bind_all(struct bus_type *bus)
{
    if (!bus) {
        return -EINVAL;
    }
    if (bus->bind_all) {
        return bus->bind_all(bus);
    }

    for (unsigned int i = 0; i < s_device_count; i++) {
        struct device *dev = s_devices[i];
        if (!dev || dev->bus != bus) {
            continue;
        }
        if (dev->state != DEV_DISCOVERED && dev->state != DEV_UNBOUND) {
            continue;
        }

        bool matched = false;
        for (unsigned int d = 0; d < s_driver_count; d++) {
            const struct device_driver *drv = s_drivers[d];
            if (!drv || drv->bus != bus) {
                continue;
            }
            if (bus->match && !bus->match(dev, drv)) {
                continue;
            }
            matched = true;
            int rc = device_bind_driver(dev, drv);
            if (rc == DEVICE_UNSAFE) {
                return DEVICE_UNSAFE;
            }
            if (rc == 0) {
                break;
            }
        }
        if (!matched) {
            dev->state = DEV_UNBOUND;
        }
    }

    return 0;
}

void bus_tally_generic(struct bus_type *bus,
                       unsigned int *total,
                       unsigned int *bound,
                       unsigned int *failed,
                       unsigned int *unbound,
                       unsigned int *skipped_absent_drivers)
{
    if (!bus) {
        return;
    }
    for (unsigned int i = 0; i < s_device_count; i++) {
        struct device *dev = s_devices[i];
        if (!dev || dev->bus != bus) {
            continue;
        }
        if (total) (*total)++;
        if (dev->state == DEV_BOUND) {
            if (bound) (*bound)++;
        } else if (dev->state == DEV_FAILED) {
            if (failed) (*failed)++;
        } else if (dev->state == DEV_UNBOUND) {
            if (unbound) (*unbound)++;
        }
    }

    if (skipped_absent_drivers) {
        for (unsigned int d = 0; d < s_driver_count; d++) {
            const struct device_driver *drv = s_drivers[d];
            if (!drv || drv->bus != bus) {
                continue;
            }
            unsigned int candidates = 0;
            for (unsigned int i = 0; i < s_device_count; i++) {
                struct device *dev = s_devices[i];
                if (!dev || dev->bus != bus) {
                    continue;
                }
                if (!bus->match || bus->match(dev, drv)) {
                    candidates++;
                }
            }
            if (candidates == 0) {
                (*skipped_absent_drivers)++;
            }
        }
    }
}
