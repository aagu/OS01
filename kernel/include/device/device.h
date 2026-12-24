/* kernel/include/device/device.h — Unified device, driver, bus, and class model (UDM-1) */
#ifndef _DEVICE_DEVICE_H
#define _DEVICE_DEVICE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <device/resource.h>
#include <arch/spinlock.h>

#define DEVICE_UNSAFE        1
#define DEVICE_MAX_RESOURCES 8
#define DEVICE_MAX_BUSES     8
#define DEVICE_MAX_DEVICES   128
#define DEVICE_MAX_DRIVERS   64
#define DEVICE_MAX_CLASSES   16

struct bus_type;
struct device_driver;
struct device_class;
struct devres_node;

enum device_state {
    DEV_DISCOVERED = 0,
    DEV_PROBING,
    DEV_BOUND,
    DEV_UNBOUND,
    DEV_FAILED,
};

enum device_power_state {
    DEV_PM_ACTIVE = 0,
    DEV_PM_SUSPENDING,
    DEV_PM_SUSPENDED,
    DEV_PM_RESUMING,
};

struct device {
    uint64_t id;
    char name[64];
    struct device *parent;
    enum device_state state;
    int last_error;
    bool quarantined;
    void *retained_owner;

    /* UDM-1: bus / driver / class binding and tree topology */
    struct bus_type *bus;
    const struct device_driver *driver;
    struct device_class *dev_class;
    void *driver_data;
    void *bus_data;

    struct device *children_head;
    struct device *sibling_next;

    /* UDM-1: atomic reference count and optional release hook */
    uint32_t refcount;
    void (*release)(struct device *dev);

    /* UDM-1: inline resource table (zero heap allocation) */
    struct resource resources[DEVICE_MAX_RESOURCES];
    uint32_t num_resources;
    bool registered;

    /* UDM-4: hot-unplug graceful degradation & power management state */
    bool removing;
    uint32_t active_users;
    enum device_power_state pm_state;
    int pm_last_error;
    uint64_t reg_seq;

    /* OSREF-4: managed device resources (LIFO) */
    spinlock_T devres_lock;
    bool devres_lock_init;
    struct devres_node *devres_head;
    struct devres_node *devres_quarantined_head;
};

struct device_driver {
    const char      *name;
    struct bus_type *bus;
    int  (*probe)(struct device *dev);
    void (*remove)(struct device *dev);
    int  (*suspend)(struct device *dev);
    int  (*resume)(struct device *dev);
    void (*shutdown)(struct device *dev);
    void *bus_priv;
};

struct device_class {
    const char *name;
    int  (*dev_add)(struct device *dev);
    void (*dev_remove)(struct device *dev);
};

struct bus_type {
    const char *name;
    int  (*enumerate)(struct bus_type *bus);
    int  (*match)(struct device *dev, const struct device_driver *drv);
    int  (*probe)(struct device *dev, const struct device_driver *drv);
    void (*remove)(struct device *dev);
    void (*shutdown)(struct device *dev);
    /* Optional bus-owned bind pass and summary tallying (used by buses
     * that maintain their own device/driver tables during UDM migration). */
    int  (*bind_all)(struct bus_type *bus);
    void (*tally_summary)(struct bus_type *bus,
                          unsigned int *total,
                          unsigned int *bound,
                          unsigned int *failed,
                          unsigned int *unbound,
                          unsigned int *skipped_absent_drivers);
};

/* Core initialization & ID allocation */
int device_core_init(void);
void device_quarantine(struct device *dev, void *retained_owner);
uint64_t device_alloc_id(void);

/* Device lifecycle, topology & reference counting */
void device_init(struct device *dev, const char *name, struct device *parent);
int device_register(struct device *dev);
void device_unregister(struct device *dev);
struct device *device_get(struct device *dev);
void device_put(struct device *dev);
uint32_t device_refcount(const struct device *dev);
unsigned int device_count(void);
struct device *device_find_by_name(const char *name);
int device_for_each(int (*fn)(struct device *dev, void *ctx), void *ctx);
int device_for_each_child(struct device *parent,
                          int (*fn)(struct device *child, void *ctx),
                          void *ctx);

/* Resource attachment & queries */
int device_add_resource(struct device *dev, const struct resource *res);
const struct resource *device_get_resource(const struct device *dev,
                                           enum resource_type type,
                                           unsigned int index);
const struct resource *device_get_resource_by_name(const struct device *dev,
                                                   enum resource_type type,
                                                   const char *name);
unsigned int device_resource_count(const struct device *dev,
                                   enum resource_type type);

/* Bus, driver & class registries + generic binding */
int bus_register(struct bus_type *bus);
void bus_unregister(struct bus_type *bus);
struct bus_type *bus_find(const char *name);
unsigned int bus_count(void);
struct bus_type *bus_get(unsigned int index);

int driver_register(const struct device_driver *drv);
void driver_unregister(const struct device_driver *drv);
unsigned int driver_count_for_bus(const struct bus_type *bus);

int device_class_register(struct device_class *cls);
struct device_class *device_class_find(const char *name);

int device_bind_driver(struct device *dev, const struct device_driver *drv);
void device_unbind_driver(struct device *dev);
int bus_bind_device(struct device *dev);
int bus_bind_all(struct bus_type *bus);

/* Internal registry spinlock helpers shared with pm.c and inspect.c */
uint64_t     device_registry_lock_irqsave(void);
void         device_registry_unlock_irqrestore(uint64_t flags);
unsigned int device_registry_roots_locked(struct device **out, unsigned int max_out);

/* Plain-value device tree snapshot copied atomically under registry lock */
struct device_snapshot_entry {
    uint64_t                id;
    uint64_t                parent_id;
    char                    name[64];
    char                    bus_name[32];
    char                    class_name[16];
    char                    driver_name[32];
    enum device_state       state;
    enum device_power_state pm_state;
    int                     last_error;
    uint32_t                refcount;
    uint32_t                active_users;
    bool                    removing;
    bool                    quarantined;
    struct resource         resources[DEVICE_MAX_RESOURCES];
    uint32_t                num_resources;
    bool                    has_devfs;
    char                    devfs_path[64];
};

struct device_snapshot {
    unsigned int                 bus_count;
    unsigned int                 device_count;
    unsigned int                 pci_omitted;
    struct device_snapshot_entry entries[DEVICE_MAX_DEVICES];
};

int device_snapshot_copy(struct device_snapshot *out);
void bus_tally_generic(struct bus_type *bus,
                       unsigned int *total,
                       unsigned int *bound,
                       unsigned int *failed,
                       unsigned int *unbound,
                       unsigned int *skipped_absent_drivers);

#ifdef OS01_HOST_TEST
void device_core_reset_for_test(void);
#endif

#endif /* _DEVICE_DEVICE_H */
