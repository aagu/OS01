/* kernel/include/device/pm.h — UDM-4 dynamic hot-unplug & device-tree power management
 *
 * Concurrency preconditions (UDM-4 production-wiring prerequisites):
 * 1. Device registries and s_pm_log are currently lock-free / non-reentrant
 *    (valid for single-threaded boot/PM transitions); runtime IRQ/task-context
 *    hotplug requires adding a registry lock before production wiring.
 * 2. device_open_acquire() relies on static device storage and driver ops
 *    safely returning -ENODEV after disconnect() even if hot-unplug races
 *    with an in-flight open.
 */
#ifndef _DEVICE_PM_H
#define _DEVICE_PM_H

#include <device/device.h>
#include <stdbool.h>

/* ── Open-handle lifecycle & graceful hot-unplug degradation ────────── */

/* Task-level lifecycle transaction gate shared by PM and hot-unplug.
 * Returns 0 on acquisition or -EBUSY if another transaction is active. */
int  device_lifecycle_try_begin(void);
void device_lifecycle_end(void);

/* Acquire an active user/IO handle on a device (takes a structural
 * reference via device_get()).  Returns:
 *   0       on success
 *  -EINVAL  if dev is NULL
 *  -ENODEV  if dev is unregistered, removing, or quarantined
 *  -EAGAIN  if dev is suspended / suspending */
int  device_open_acquire(struct device *dev);
void device_open_release(struct device *dev);
bool device_is_accessible(const struct device *dev);

/* Safely hot-unplug dev and its entire descendant subtree bottom-up
 * (children first, then dev).  Marks each device removing=true so
 * subsequent opens fail with -ENODEV, invokes driver remove() and class
 * teardown, and unregisters the device while keeping it alive until all
 * existing active_users call device_open_release(). */
int  device_hot_unplug(struct device *dev);

/* ── Device-tree power management (ACPI S3 suspend / resume) ────────── */

/* Suspend a subtree or the entire device forest bottom-up (children
 * before parent).  On any driver suspend() failure, automatically rolls
 * back by resuming all devices suspended during this call top-down. */
int  device_pm_suspend_tree(struct device *root);
int  device_pm_suspend_all(void);

/* Resume a subtree or the entire device forest top-down (parent before
 * children).  Best-effort: continues resuming remaining devices if one
 * fails, returning the first error encountered. */
int  device_pm_resume_tree(struct device *root);
int  device_pm_resume_all(void);

/* Shut down the entire device forest bottom-up (children before parent)
 * for poweroff/reboot.  Best-effort: invokes bus->shutdown or drv->shutdown
 * on every bound, non-quarantined device to quiesce DMA and interrupts. */
void device_shutdown_all(void);

#endif /* _DEVICE_PM_H */
