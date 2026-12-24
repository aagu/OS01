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
#include <device/devres.h>
#include <device/pm.h>
#include <device/class.h>
#include <arch/spinlock.h>
#include <errno.h>
#include <string.h>

struct pci_device;
extern const char *pci_device_driver_name(const struct pci_device *pdev) __attribute__((weak));
extern unsigned int pci_udm_omitted_count(void) __attribute__((weak));
extern bool device_class_snapshot_node(const struct device *dev, char *devfs_path, size_t path_cap) __attribute__((weak));

static spinlock_T s_registry_lock = { .lock = 1UL };
static uint64_t s_next_device_id = 1;
static uint64_t s_next_reg_seq = 1;
static bool s_device_core_initialized = false;
static bool s_lifecycle_busy = false;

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
    spin_init(&s_registry_lock);
    s_device_core_initialized = false;
    s_lifecycle_busy = false;
    s_next_device_id = 1;
    s_next_reg_seq = 1;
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

uint64_t device_registry_lock_irqsave(void)
{
    return spin_lock_irqsave(&s_registry_lock);
}

void device_registry_unlock_irqrestore(uint64_t flags)
{
    spin_unlock_irqrestore(&s_registry_lock, flags);
}

unsigned int device_registry_roots_locked(struct device **out, unsigned int max_out)
{
    if (!out || max_out == 0) {
        return 0;
    }
    unsigned int n = 0;
    for (unsigned int i = 0; i < s_device_count && n < max_out; i++) {
        if (s_devices[i] && s_devices[i]->parent == NULL) {
            out[n++] = s_devices[i];
        }
    }
    return n;
}

static void snap_copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    for (; i + 1 < cap && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

int device_snapshot_copy(struct device_snapshot *out)
{
    if (!out) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));

    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    out->bus_count = s_bus_count;
    out->device_count = s_device_count;
    out->pci_omitted = pci_udm_omitted_count ? pci_udm_omitted_count() : 0u;

    for (unsigned int i = 0; i < s_device_count && i < DEVICE_MAX_DEVICES; i++) {
        const struct device *d = s_devices[i];
        if (!d) {
            continue;
        }
        struct device_snapshot_entry *e = &out->entries[i];
        e->id = d->id;
        e->parent_id = d->parent ? d->parent->id : 0ULL;
        snap_copy_str(e->name, sizeof(e->name), d->name);
        snap_copy_str(e->bus_name, sizeof(e->bus_name),
                      (d->bus && d->bus->name) ? d->bus->name : NULL);
        snap_copy_str(e->class_name, sizeof(e->class_name),
                      (d->dev_class && d->dev_class->name) ? d->dev_class->name : NULL);

        const char *drv_name = (d->driver && d->driver->name) ? d->driver->name : NULL;
        if (!drv_name && d->bus && d->bus->name &&
            strcmp(d->bus->name, "pci") == 0 && pci_device_driver_name) {
            drv_name = pci_device_driver_name((const struct pci_device *)d);
        }
        snap_copy_str(e->driver_name, sizeof(e->driver_name), drv_name);

        e->state = d->state;
        e->pm_state = d->pm_state;
        e->last_error = d->last_error;
        e->refcount = __atomic_load_n(&d->refcount, __ATOMIC_ACQUIRE);
        e->active_users = __atomic_load_n(&d->active_users, __ATOMIC_ACQUIRE);
        e->removing = d->removing;
        e->quarantined = d->quarantined;

        uint32_t nr = d->num_resources;
        if (nr > DEVICE_MAX_RESOURCES) {
            nr = DEVICE_MAX_RESOURCES;
        }
        e->num_resources = nr;
        for (uint32_t r = 0; r < nr; r++) {
            e->resources[r] = d->resources[r];
        }

        if (device_class_snapshot_node) {
            e->has_devfs = device_class_snapshot_node(d, e->devfs_path, sizeof(e->devfs_path));
        }
    }
    spin_unlock_irqrestore(&s_registry_lock, flags);
    return 0;
}

int device_lifecycle_try_begin(void)
{
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    if (s_lifecycle_busy) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -EBUSY;
    }
    s_lifecycle_busy = true;
    spin_unlock_irqrestore(&s_registry_lock, flags);
    return 0;
}

void device_lifecycle_end(void)
{
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    s_lifecycle_busy = false;
    spin_unlock_irqrestore(&s_registry_lock, flags);
}

void device_quarantine(struct device *dev, void *retained_owner)
{
    if (!dev) {
        return;
    }
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    dev->retained_owner = retained_owner;
    __atomic_store_n(&dev->quarantined, true, __ATOMIC_RELEASE);
    spin_unlock_irqrestore(&s_registry_lock, flags);
}

uint64_t device_alloc_id(void)
{
    return __atomic_fetch_add(&s_next_device_id, 1ULL, __ATOMIC_RELAXED);
}

/* ── Device lifecycle, topology & reference counting ─────────────────── */

void device_init(struct device *dev, const char *name, struct device *parent)
{
    if (!dev) {
        return;
    }
    memset(dev, 0, sizeof(*dev));
    spin_init(&dev->devres_lock);
    dev->devres_lock_init = true;
    dev->devres_head = NULL;
    dev->devres_quarantined_head = NULL;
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
#ifdef CONFIG_KERNEL_LOCKDEP
        if (dev->devres_lock_init) {
            lockdep_destroy_lock(&dev->devres_lock);
            dev->devres_lock_init = false;
        }
#endif
        if (!__atomic_load_n(&dev->quarantined, __ATOMIC_ACQUIRE) && dev->release) {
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

    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    if (dev->registered) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -EEXIST;
    }
    if (s_device_count >= DEVICE_MAX_DEVICES) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -ENOMEM;
    }
    if (dev->parent) {
        if (!dev->parent->registered || dev->parent->removing ||
            !device_get(dev->parent)) {
            spin_unlock_irqrestore(&s_registry_lock, flags);
            return -ENODEV;
        }
        /* Append to preserve discovery order among siblings */
        dev->sibling_next = NULL;
        struct device **pp = &dev->parent->children_head;
        while (*pp) {
            pp = &(*pp)->sibling_next;
        }
        *pp = dev;
    }
    if (dev->id == 0) {
        dev->id = device_alloc_id();
    }
    if (device_refcount(dev) == 0) {
        __atomic_store_n(&dev->refcount, 1u, __ATOMIC_RELEASE);
    }

    dev->reg_seq = s_next_reg_seq++;
    s_devices[s_device_count++] = dev;
    dev->registered = true;
    struct device_class *cls = dev->dev_class;
    spin_unlock_irqrestore(&s_registry_lock, flags);

    if (cls && cls->dev_add) {
        int rc = cls->dev_add(dev);
        if (rc != 0) {
            /* Roll back by object identity (never pop tail blindly) */
            flags = spin_lock_irqsave(&s_registry_lock);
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
            struct device *parent = dev->parent;
            if (parent) {
                unlink_child(parent, dev);
            }
            spin_unlock_irqrestore(&s_registry_lock, flags);
            if (parent) {
                device_put(parent);
            }
            return rc;
        }
    }

    return 0;
}

void device_unregister(struct device *dev)
{
    if (!dev) {
        return;
    }

    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    if (!dev->registered) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return;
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

    struct device *parent = dev->parent;
    if (parent) {
        unlink_child(parent, dev);
    }
    struct device_class *cls = dev->dev_class;
    spin_unlock_irqrestore(&s_registry_lock, flags);

    if (dev->state == DEV_BOUND) {
        device_unbind_driver(dev);
    }

    if (cls && cls->dev_remove) {
        cls->dev_remove(dev);
    }

    devres_release_all(dev);

    if (parent) {
        device_put(parent);
    }

    device_put(dev);
}

unsigned int device_count(void)
{
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    unsigned int n = s_device_count;
    spin_unlock_irqrestore(&s_registry_lock, flags);
    return n;
}

struct device *device_find_by_name(const char *name)
{
    if (!name || name[0] == '\0') {
        return NULL;
    }
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    struct device *found = NULL;
    for (unsigned int i = 0; i < s_device_count; i++) {
        if (s_devices[i] && strcmp(s_devices[i]->name, name) == 0) {
            found = device_get(s_devices[i]);
            break;
        }
    }
    spin_unlock_irqrestore(&s_registry_lock, flags);
    return found;
}

int device_for_each(int (*fn)(struct device *dev, void *ctx), void *ctx)
{
    if (!fn) {
        return -EINVAL;
    }
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    uint64_t max_seq = s_next_reg_seq - 1ULL;
    spin_unlock_irqrestore(&s_registry_lock, flags);

    uint64_t last_seq = 0;
    for (;;) {
        struct device *next = NULL;
        flags = spin_lock_irqsave(&s_registry_lock);
        for (unsigned int i = 0; i < s_device_count; i++) {
            struct device *d = s_devices[i];
            if (!d || d->reg_seq <= last_seq || d->reg_seq > max_seq) {
                continue;
            }
            next = device_get(d);
            last_seq = d->reg_seq;
            if (next) {
                break;
            }
        }
        spin_unlock_irqrestore(&s_registry_lock, flags);

        if (!next) {
            break;
        }
        int rc = fn(next, ctx);
        device_put(next);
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
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    uint64_t max_seq = s_next_reg_seq - 1ULL;
    spin_unlock_irqrestore(&s_registry_lock, flags);

    uint64_t last_seq = 0;
    for (;;) {
        struct device *next = NULL;
        flags = spin_lock_irqsave(&s_registry_lock);
        for (struct device *c = parent->children_head; c != NULL; c = c->sibling_next) {
            if (c->reg_seq <= last_seq || c->reg_seq > max_seq) {
                continue;
            }
            next = device_get(c);
            last_seq = c->reg_seq;
            if (next) {
                break;
            }
        }
        spin_unlock_irqrestore(&s_registry_lock, flags);

        if (!next) {
            break;
        }
        int rc = fn(next, ctx);
        device_put(next);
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

    devres_release_all(dev);
    dev->driver = NULL;
    dev->state = (rc == -ENODEV) ? DEV_UNBOUND : DEV_FAILED;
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
    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    dev->driver = NULL;
    if (dev->quarantined || dev->state == DEV_FAILED) {
        dev->state = DEV_FAILED;
    } else {
        dev->state = DEV_UNBOUND;
    }
    spin_unlock_irqrestore(&s_registry_lock, flags);
    devres_release_all(dev);
}

int bus_bind_device(struct device *dev)
{
    if (!dev || !dev->bus) {
        return -EINVAL;
    }

    uint64_t flags = spin_lock_irqsave(&s_registry_lock);
    if (!dev->registered || dev->removing || dev->quarantined) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -ENODEV;
    }
    if (dev->state != DEV_DISCOVERED) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -EALREADY;
    }

    struct bus_type *bus = dev->bus;
    const struct device_driver *matched_drv = NULL;
    int best_score = 0;
    bool conflict = false;
    for (unsigned int d = 0; d < s_driver_count; d++) {
        const struct device_driver *drv = s_drivers[d];
        if (!drv || drv->bus != bus) {
            continue;
        }
        int score = bus->match ? bus->match(dev, drv) : 1;
        if (score <= 0) {
            continue;
        }
        if (score > best_score) {
            best_score = score;
            matched_drv = drv;
            conflict = false;
        } else if (score == best_score) {
            conflict = true;
        }
    }

    if (best_score == 0) {
        dev->state = DEV_UNBOUND;
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -ENODEV;
    }
    if (conflict) {
        dev->state = DEV_FAILED;
        dev->last_error = -EEXIST;
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -EEXIST;
    }

    dev->state = DEV_PROBING;
    if (!device_get(dev)) {
        spin_unlock_irqrestore(&s_registry_lock, flags);
        return -ENODEV;
    }
    spin_unlock_irqrestore(&s_registry_lock, flags);

    int rc = 0;
    if (bus->probe) {
        rc = bus->probe(dev, matched_drv);
    } else if (matched_drv->probe) {
        rc = matched_drv->probe(dev);
    }

    if (rc != 0) {
        devres_release_all(dev);
    }

    flags = spin_lock_irqsave(&s_registry_lock);
    if (rc == 0) {
        dev->driver = matched_drv;
        dev->state = DEV_BOUND;
        dev->last_error = 0;
    } else {
        dev->driver = NULL;
        dev->state = DEV_FAILED;
        dev->last_error = rc;
    }
    spin_unlock_irqrestore(&s_registry_lock, flags);

    device_put(dev);
    return rc;
}

int bus_bind_all(struct bus_type *bus)
{
    if (!bus) {
        return -EINVAL;
    }
    if (bus->bind_all) {
        return bus->bind_all(bus);
    }

    int fatal_result = 0;

    for (unsigned int i = 0; i < s_device_count; i++) {
        struct device *dev = s_devices[i];
        if (!dev || dev->bus != bus) {
            continue;
        }
        if (dev->state != DEV_DISCOVERED && dev->state != DEV_UNBOUND) {
            continue;
        }

        const struct device_driver *best_drv = NULL;
        int best_score = 0;
        bool conflict = false;
        for (unsigned int d = 0; d < s_driver_count; d++) {
            const struct device_driver *drv = s_drivers[d];
            if (!drv || drv->bus != bus) {
                continue;
            }
            int score = bus->match ? bus->match(dev, drv) : 1;
            if (score <= 0) {
                continue;
            }
            if (score > best_score) {
                best_score = score;
                best_drv = drv;
                conflict = false;
            } else if (score == best_score) {
                conflict = true;
            }
        }

        if (best_score == 0) {
            dev->state = DEV_UNBOUND;
            dev->driver = NULL;
            continue;
        }
        if (conflict) {
            dev->state = DEV_FAILED;
            dev->last_error = -EEXIST;
            dev->driver = NULL;
            continue;
        }

        int rc = device_bind_driver(dev, best_drv);
        if (rc == DEVICE_UNSAFE) {
            fatal_result = DEVICE_UNSAFE;
        }
    }

    return fatal_result;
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
