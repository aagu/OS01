/* kernel/device/pm.c — UDM-4 dynamic hot-unplug & device-tree power management
 *
 * Zero heap allocation, architecture-neutral.
 * - Hot-unplug: bottom-up subtree teardown with active_users graceful
 *   degradation (-ENODEV on new opens, deferred release() until last
 *   open handle closes, quarantine suppression preserved).
 * - Power management: bottom-up suspend with automatic top-down rollback
 *   on error, and top-down resume for ACPI S3 integration.
 */
#include <device/pm.h>
#include <errno.h>
#include <stddef.h>

#define PM_MAX_TREE_DEPTH 16u

/* ── Open-handle tracking & graceful degradation ────────────────────── */

bool device_is_accessible(const struct device *dev)
{
    if (!dev)
        return false;
    uint64_t flags = device_registry_lock_irqsave();
    bool ok = dev->registered && !dev->removing && !dev->quarantined &&
              dev->pm_state == DEV_PM_ACTIVE;
    device_registry_unlock_irqrestore(flags);
    return ok;
}

int device_open_acquire(struct device *dev)
{
    if (!dev)
        return -EINVAL;

    uint64_t flags = device_registry_lock_irqsave();
    if (!dev->registered || dev->removing || dev->quarantined) {
        device_registry_unlock_irqrestore(flags);
        return -ENODEV;
    }
    if (dev->pm_state != DEV_PM_ACTIVE) {
        device_registry_unlock_irqrestore(flags);
        return -EAGAIN;
    }
    if (!device_get(dev)) {
        device_registry_unlock_irqrestore(flags);
        return -ENODEV;
    }
    __atomic_fetch_add(&dev->active_users, 1u, __ATOMIC_ACQ_REL);
    device_registry_unlock_irqrestore(flags);
    return 0;
}

void device_open_release(struct device *dev)
{
    if (!dev)
        return;
    uint32_t cur = __atomic_load_n(&dev->active_users, __ATOMIC_ACQUIRE);
    while (cur > 0) {
        if (__atomic_compare_exchange_n(&dev->active_users, &cur, cur - 1u,
                                        false, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            device_put(dev);
            return;
        }
    }
}

/* ── Bottom-up recursive hot-unplug ─────────────────────────────────── */

static struct device *s_unplug_list[DEVICE_MAX_DEVICES];

static int collect_unplug_postorder(struct device *dev, unsigned int depth,
                                    unsigned int *count)
{
    if (!dev)
        return 0;
    if (depth > PM_MAX_TREE_DEPTH)
        return -ELOOP;
    if (dev->pm_state != DEV_PM_ACTIVE)
        return -EBUSY;

    for (struct device *c = dev->children_head; c != NULL; c = c->sibling_next) {
        int rc = collect_unplug_postorder(c, depth + 1u, count);
        if (rc != 0)
            return rc;
    }

    if (*count >= DEVICE_MAX_DEVICES)
        return -E2BIG;
    s_unplug_list[(*count)++] = dev;
    return 0;
}

int device_hot_unplug(struct device *dev)
{
    if (!dev)
        return -EINVAL;

    int rc = device_lifecycle_try_begin();
    if (rc != 0)
        return rc;

    unsigned int count = 0;
    uint64_t flags = device_registry_lock_irqsave();
    if (!dev->registered) {
        device_registry_unlock_irqrestore(flags);
        device_lifecycle_end();
        return 0;
    }

    rc = collect_unplug_postorder(dev, 0u, &count);
    if (rc != 0) {
        device_registry_unlock_irqrestore(flags);
        device_lifecycle_end();
        return rc;
    }

    /* Mark removing on the entire target subtree before any remove() runs */
    for (unsigned int i = 0; i < count; i++) {
        __atomic_store_n(&s_unplug_list[i]->removing, true, __ATOMIC_RELEASE);
        device_get(s_unplug_list[i]);
    }
    device_registry_unlock_irqrestore(flags);

    for (unsigned int i = 0; i < count; i++) {
        struct device *d = s_unplug_list[i];
        s_unplug_list[i] = NULL;
        if (d->registered) {
            device_unregister(d);
        }
        device_put(d);
    }

    device_lifecycle_end();
    return 0;
}

/* ── Device-tree suspend (bottom-up + rollback) & resume (top-down) ─── */

struct pm_suspend_log {
    struct device *devs[DEVICE_MAX_DEVICES];
    unsigned int   count;
};

/* Static BSS logs protected by device_lifecycle_try_begin/end. */
static struct pm_suspend_log s_pm_log;
static struct device *s_pm_plan[DEVICE_MAX_DEVICES];

static int collect_pm_postorder(struct device *dev, unsigned int depth,
                                unsigned int *count)
{
    if (!dev)
        return 0;
    if (depth > PM_MAX_TREE_DEPTH)
        return -ELOOP;

    for (struct device *c = dev->children_head; c != NULL; c = c->sibling_next) {
        int rc = collect_pm_postorder(c, depth + 1u, count);
        if (rc != 0)
            return rc;
    }

    if (*count >= DEVICE_MAX_DEVICES)
        return -E2BIG;
    s_pm_plan[(*count)++] = dev;
    return 0;
}

static int collect_pm_preorder(struct device *dev, unsigned int depth,
                               unsigned int *count)
{
    if (!dev)
        return 0;
    if (depth > PM_MAX_TREE_DEPTH)
        return -ELOOP;
    if (*count >= DEVICE_MAX_DEVICES)
        return -E2BIG;
    s_pm_plan[(*count)++] = dev;

    for (struct device *c = dev->children_head; c != NULL; c = c->sibling_next) {
        int rc = collect_pm_preorder(c, depth + 1u, count);
        if (rc != 0)
            return rc;
    }
    return 0;
}

static int pm_resume_one(struct device *dev)
{
    if (!dev)
        return 0;

    uint64_t flags = device_registry_lock_irqsave();
    if (dev->quarantined || dev->removing || dev->pm_state != DEV_PM_SUSPENDED) {
        device_registry_unlock_irqrestore(flags);
        return 0;
    }
    dev->pm_state = DEV_PM_RESUMING;
    const struct device_driver *drv = (dev->state == DEV_BOUND) ? dev->driver : NULL;
    device_registry_unlock_irqrestore(flags);

    int rc = 0;
    if (drv && drv->resume) {
        rc = drv->resume(dev);
    }

    flags = device_registry_lock_irqsave();
    if (rc == 0) {
        dev->pm_state = DEV_PM_ACTIVE;
        dev->pm_last_error = 0;
    } else {
        dev->pm_last_error = rc;
        dev->pm_state = DEV_PM_ACTIVE; /* Leave active so error is observable */
    }
    device_registry_unlock_irqrestore(flags);
    return rc;
}

static void pm_rollback_log(struct pm_suspend_log *log)
{
    /* Reverse order of bottom-up suspend is top-down resume! */
    for (unsigned int i = log->count; i > 0; i--) {
        (void)pm_resume_one(log->devs[i - 1]);
    }
    log->count = 0;
}

static int pm_suspend_one(struct device *dev, struct pm_suspend_log *log)
{
    uint64_t flags = device_registry_lock_irqsave();
    if (dev->quarantined || dev->removing || dev->pm_state == DEV_PM_SUSPENDED) {
        device_registry_unlock_irqrestore(flags);
        return 0;
    }
    dev->pm_state = DEV_PM_SUSPENDING;
    const struct device_driver *drv = (dev->state == DEV_BOUND) ? dev->driver : NULL;
    device_registry_unlock_irqrestore(flags);

    int rc = 0;
    if (drv && drv->suspend) {
        rc = drv->suspend(dev);
    }

    flags = device_registry_lock_irqsave();
    if (rc != 0) {
        dev->pm_last_error = rc;
        dev->pm_state = DEV_PM_ACTIVE;
        device_registry_unlock_irqrestore(flags);
        return rc;
    }
    dev->pm_state = DEV_PM_SUSPENDED;
    dev->pm_last_error = 0;
    device_registry_unlock_irqrestore(flags);

    if (log->count < DEVICE_MAX_DEVICES) {
        log->devs[log->count++] = dev;
    }
    return 0;
}

static int pm_run_suspend_plan(unsigned int count)
{
    s_pm_log.count = 0;
    int rc = 0;
    for (unsigned int i = 0; i < count; i++) {
        rc = pm_suspend_one(s_pm_plan[i], &s_pm_log);
        if (rc != 0) {
            pm_rollback_log(&s_pm_log);
            break;
        }
    }
    for (unsigned int i = 0; i < count; i++) {
        device_put(s_pm_plan[i]);
        s_pm_plan[i] = NULL;
    }
    return rc;
}

int device_pm_suspend_tree(struct device *root)
{
    if (!root)
        return -EINVAL;

    int rc = device_lifecycle_try_begin();
    if (rc != 0)
        return rc;

    unsigned int count = 0;
    uint64_t flags = device_registry_lock_irqsave();
    rc = collect_pm_postorder(root, 0u, &count);
    if (rc != 0) {
        device_registry_unlock_irqrestore(flags);
        device_lifecycle_end();
        return rc;
    }
    for (unsigned int i = 0; i < count; i++) {
        device_get(s_pm_plan[i]);
    }
    device_registry_unlock_irqrestore(flags);

    rc = pm_run_suspend_plan(count);
    device_lifecycle_end();
    return rc;
}

static struct device *s_pm_roots[DEVICE_MAX_DEVICES];

int device_pm_suspend_all(void)
{
    int rc = device_lifecycle_try_begin();
    if (rc != 0)
        return rc;

    unsigned int count = 0;
    uint64_t flags = device_registry_lock_irqsave();
    unsigned int nroots = device_registry_roots_locked(s_pm_roots, DEVICE_MAX_DEVICES);
    for (unsigned int i = 0; i < nroots; i++) {
        rc = collect_pm_postorder(s_pm_roots[i], 0u, &count);
        if (rc != 0) {
            device_registry_unlock_irqrestore(flags);
            device_lifecycle_end();
            return rc;
        }
    }
    for (unsigned int i = 0; i < count; i++) {
        device_get(s_pm_plan[i]);
    }
    device_registry_unlock_irqrestore(flags);

    rc = pm_run_suspend_plan(count);
    device_lifecycle_end();
    return rc;
}

static int pm_run_resume_plan(unsigned int count)
{
    int first_err = 0;
    for (unsigned int i = 0; i < count; i++) {
        int rc = pm_resume_one(s_pm_plan[i]);
        if (first_err == 0 && rc != 0)
            first_err = rc;
    }
    for (unsigned int i = 0; i < count; i++) {
        device_put(s_pm_plan[i]);
        s_pm_plan[i] = NULL;
    }
    return first_err;
}

int device_pm_resume_tree(struct device *root)
{
    if (!root)
        return -EINVAL;

    int rc = device_lifecycle_try_begin();
    if (rc != 0)
        return rc;

    unsigned int count = 0;
    uint64_t flags = device_registry_lock_irqsave();
    rc = collect_pm_preorder(root, 0u, &count);
    if (rc != 0) {
        device_registry_unlock_irqrestore(flags);
        device_lifecycle_end();
        return rc;
    }
    for (unsigned int i = 0; i < count; i++) {
        device_get(s_pm_plan[i]);
    }
    device_registry_unlock_irqrestore(flags);

    rc = pm_run_resume_plan(count);
    device_lifecycle_end();
    return rc;
}

int device_pm_resume_all(void)
{
    int rc = device_lifecycle_try_begin();
    if (rc != 0)
        return rc;

    unsigned int count = 0;
    uint64_t flags = device_registry_lock_irqsave();
    unsigned int nroots = device_registry_roots_locked(s_pm_roots, DEVICE_MAX_DEVICES);
    for (unsigned int i = 0; i < nroots; i++) {
        rc = collect_pm_preorder(s_pm_roots[i], 0u, &count);
        if (rc != 0) {
            device_registry_unlock_irqrestore(flags);
            device_lifecycle_end();
            return rc;
        }
    }
    for (unsigned int i = 0; i < count; i++) {
        device_get(s_pm_plan[i]);
    }
    device_registry_unlock_irqrestore(flags);

    rc = pm_run_resume_plan(count);
    device_lifecycle_end();
    return rc;
}

/* ── Device-tree shutdown (bottom-up, best-effort) ──────────────────── */

static void pm_shutdown_one(struct device *dev)
{
    if (!dev)
        return;

    uint64_t flags = device_registry_lock_irqsave();
    if (dev->quarantined || dev->removing || dev->state != DEV_BOUND) {
        device_registry_unlock_irqrestore(flags);
        return;
    }
    struct bus_type *bus = dev->bus;
    const struct device_driver *drv = dev->driver;
    device_registry_unlock_irqrestore(flags);

    if (bus && bus->shutdown) {
        bus->shutdown(dev);
    } else if (drv && drv->shutdown) {
        drv->shutdown(dev);
    }
}

void device_shutdown_all(void)
{
    if (device_lifecycle_try_begin() != 0)
        return;

    unsigned int count = 0;
    uint64_t flags = device_registry_lock_irqsave();
    unsigned int nroots = device_registry_roots_locked(s_pm_roots, DEVICE_MAX_DEVICES);
    for (unsigned int i = 0; i < nroots; i++) {
        if (collect_pm_postorder(s_pm_roots[i], 0u, &count) != 0)
            break;
    }
    for (unsigned int i = 0; i < count; i++) {
        device_get(s_pm_plan[i]);
    }
    device_registry_unlock_irqrestore(flags);

    for (unsigned int i = 0; i < count; i++) {
        struct device *d = s_pm_plan[i];
        s_pm_plan[i] = NULL;
        pm_shutdown_one(d);
        device_put(d);
    }

    device_lifecycle_end();
}
