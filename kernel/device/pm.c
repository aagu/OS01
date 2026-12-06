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

/* ── Open-handle tracking & graceful degradation ────────────────────── */

bool device_is_accessible(const struct device *dev)
{
    if (!dev || !dev->registered)
        return false;
    if (dev->removing || dev->quarantined)
        return false;
    if (dev->pm_state != DEV_PM_ACTIVE)
        return false;
    return true;
}

int device_open_acquire(struct device *dev)
{
    if (!dev)
        return -EINVAL;
    if (!dev->registered || __atomic_load_n(&dev->removing, __ATOMIC_ACQUIRE) ||
        dev->quarantined)
        return -ENODEV;
    if (dev->pm_state != DEV_PM_ACTIVE)
        return -EAGAIN;

    if (!device_get(dev))
        return -ENODEV;

    __atomic_fetch_add(&dev->active_users, 1u, __ATOMIC_ACQ_REL);

    /* Re-check after incrementing active_users to close the common TOCTOU
     * window with device_hot_unplug().  Full runtime IRQ/task-context
     * hotplug still relies on static device storage and post-disconnect
     * driver ops safely returning -ENODEV until registry locking lands. */
    if (!dev->registered || __atomic_load_n(&dev->removing, __ATOMIC_ACQUIRE) ||
        dev->quarantined) {
        device_open_release(dev);
        return -ENODEV;
    }
    if (dev->pm_state != DEV_PM_ACTIVE) {
        device_open_release(dev);
        return -EAGAIN;
    }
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

static void hot_unplug_recursive(struct device *dev, unsigned int depth)
{
    if (!dev || depth > 16u)
        return;

    /* Mark removing immediately so new opens degrade to -ENODEV */
    __atomic_store_n(&dev->removing, true, __ATOMIC_RELEASE);

    /* Unplug children first; snapshot next sibling before child unlinks */
    struct device *child = dev->children_head;
    while (child) {
        struct device *next = child->sibling_next;
        hot_unplug_recursive(child, depth + 1u);
        child = next;
    }

    if (dev->registered) {
        device_unregister(dev);
    }
}

int device_hot_unplug(struct device *dev)
{
    if (!dev)
        return -EINVAL;
    hot_unplug_recursive(dev, 0u);
    return 0;
}

/* ── Device-tree suspend (bottom-up + rollback) & resume (top-down) ─── */

struct pm_suspend_log {
    struct device *devs[DEVICE_MAX_DEVICES];
    unsigned int   count;
};

/* Static BSS rollback log keeps kernel stack frames well below 512 B. */
static struct pm_suspend_log s_pm_log;

static int pm_resume_one(struct device *dev)
{
    if (!dev || dev->quarantined || dev->removing)
        return 0;
    if (dev->pm_state != DEV_PM_SUSPENDED)
        return 0;

    dev->pm_state = DEV_PM_RESUMING;
    int rc = 0;
    if (dev->state == DEV_BOUND && dev->driver && dev->driver->resume) {
        rc = dev->driver->resume(dev);
    }
    if (rc == 0) {
        dev->pm_state = DEV_PM_ACTIVE;
        dev->pm_last_error = 0;
    } else {
        dev->pm_last_error = rc;
        dev->pm_state = DEV_PM_ACTIVE; /* Leave active so error is observable */
    }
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

static int pm_suspend_subtree(struct device *dev, struct pm_suspend_log *log,
                              unsigned int depth)
{
    if (!dev || depth > 16u)
        return 0;
    if (dev->quarantined || dev->removing)
        return 0;

    /* 1. Suspend all children first (bottom-up) */
    for (struct device *c = dev->children_head; c != NULL; c = c->sibling_next) {
        int rc = pm_suspend_subtree(c, log, depth + 1u);
        if (rc != 0)
            return rc;
    }

    /* 2. Suspend this device */
    if (dev->pm_state == DEV_PM_SUSPENDED)
        return 0;

    dev->pm_state = DEV_PM_SUSPENDING;
    int rc = 0;
    if (dev->state == DEV_BOUND && dev->driver && dev->driver->suspend) {
        rc = dev->driver->suspend(dev);
    }
    if (rc != 0) {
        dev->pm_last_error = rc;
        dev->pm_state = DEV_PM_ACTIVE;
        return rc;
    }

    dev->pm_state = DEV_PM_SUSPENDED;
    dev->pm_last_error = 0;
    if (log->count < DEVICE_MAX_DEVICES) {
        log->devs[log->count++] = dev;
    }
    return 0;
}

int device_pm_suspend_tree(struct device *root)
{
    if (!root)
        return -EINVAL;
    s_pm_log.count = 0;
    int rc = pm_suspend_subtree(root, &s_pm_log, 0u);
    if (rc != 0) {
        pm_rollback_log(&s_pm_log);
    }
    return rc;
}

struct pm_all_suspend_ctx {
    struct pm_suspend_log *log;
    int                    err;
};

static int suspend_roots_cb(struct device *dev, void *ctx)
{
    struct pm_all_suspend_ctx *sc = (struct pm_all_suspend_ctx *)ctx;
    if (!dev || dev->parent != NULL)
        return 0;
    int rc = pm_suspend_subtree(dev, sc->log, 0u);
    if (rc != 0) {
        sc->err = rc;
        return rc;
    }
    return 0;
}

int device_pm_suspend_all(void)
{
    s_pm_log.count = 0;
    struct pm_all_suspend_ctx ctx = { .log = &s_pm_log, .err = 0 };
    int rc = device_for_each(suspend_roots_cb, &ctx);
    if (rc != 0) {
        pm_rollback_log(&s_pm_log);
        return rc;
    }
    return 0;
}

static int pm_resume_subtree(struct device *dev, unsigned int depth)
{
    if (!dev || depth > 16u)
        return 0;
    if (dev->quarantined || dev->removing)
        return 0;

    /* 1. Resume parent first (top-down) */
    int first_err = pm_resume_one(dev);

    /* 2. Resume children (best-effort across siblings) */
    for (struct device *c = dev->children_head; c != NULL; c = c->sibling_next) {
        int rc = pm_resume_subtree(c, depth + 1u);
        if (first_err == 0 && rc != 0)
            first_err = rc;
    }
    return first_err;
}

int device_pm_resume_tree(struct device *root)
{
    if (!root)
        return -EINVAL;
    return pm_resume_subtree(root, 0u);
}

static int resume_roots_cb(struct device *dev, void *ctx)
{
    int *first_err = (int *)ctx;
    if (!dev || dev->parent != NULL)
        return 0;
    int rc = pm_resume_subtree(dev, 0u);
    if (*first_err == 0 && rc != 0)
        *first_err = rc;
    return 0;
}

int device_pm_resume_all(void)
{
    int first_err = 0;
    (void)device_for_each(resume_roots_cb, &first_err);
    return first_err;
}
