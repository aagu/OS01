/* @os01-test
 * id: test_udm_hotplug_pm
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: udm-hotplug-pm
 * scenarios: [drivers.udm.hotplug_pm]
 */
#include "test_framework.h"
#include <device/device.h>
#include <device/pm.h>
#include <device/inspect.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Event trace recorder ───────────────────────────────────────────── */
static const char *s_events[32];
static unsigned int s_event_count = 0;

static void record_event(const char *ev)
{
    if (s_event_count < 32) {
        s_events[s_event_count++] = ev;
    }
}

static void reset_events(void)
{
    memset(s_events, 0, sizeof(s_events));
    s_event_count = 0;
}

/* ── Mock bus & driver tracking remove / suspend / resume order ─────── */
static struct bus_type s_mock_bus = {
    .name = "hotplug-test",
};

static const char *s_fail_suspend_name = NULL;
static struct device *s_contend_target = NULL;
static struct device *s_open_check_parent = NULL;
static struct device *s_open_check_sibling = NULL;
static int s_contend_unplug_rc = 0;
static int s_contend_pm_rc = 0;
static int s_open_parent_rc = 0;
static int s_open_sibling_rc = 0;

static int mock_probe(struct device *dev)
{
    (void)dev;
    return 0;
}

static void mock_remove(struct device *dev)
{
    record_event(dev->name);
    if (s_open_check_parent) {
        s_open_parent_rc = device_open_acquire(s_open_check_parent);
        s_open_check_parent = NULL;
    }
    if (s_open_check_sibling) {
        s_open_sibling_rc = device_open_acquire(s_open_check_sibling);
        s_open_check_sibling = NULL;
    }
}

static int mock_suspend(struct device *dev)
{
    if (s_contend_target) {
        struct device *t = s_contend_target;
        s_contend_target = NULL;
        s_contend_unplug_rc = device_hot_unplug(t);
        s_contend_pm_rc = device_pm_suspend_tree(t);
    }
    if (s_fail_suspend_name && strcmp(dev->name, s_fail_suspend_name) == 0) {
        return -EBUSY;
    }
    record_event(dev->name);
    return 0;
}

static int mock_resume(struct device *dev)
{
    record_event(dev->name);
    return 0;
}

static void mock_shutdown(struct device *dev)
{
    record_event(dev->name);
}

static const struct device_driver s_mock_drv = {
    .name     = "mock-pm-drv",
    .bus      = &s_mock_bus,
    .probe    = mock_probe,
    .remove   = mock_remove,
    .suspend  = mock_suspend,
    .resume   = mock_resume,
    .shutdown = mock_shutdown,
};

static int s_release_count = 0;
static struct device *s_last_released = NULL;

static void mock_release(struct device *dev)
{
    s_release_count++;
    s_last_released = dev;
}

/* ── Test 1: Hot-unplug with active open handles & graceful -ENODEV ─── */

static void test_hot_unplug_graceful_degradation(void)
{
    device_core_reset_for_test();
    reset_events();
    s_release_count = 0;
    s_last_released = NULL;

    assert_eq(0, device_core_init());
    assert_eq(0, bus_register(&s_mock_bus));
    assert_eq(0, driver_register(&s_mock_drv));

    struct device usb_kbd;
    device_init(&usb_kbd, "usb-kbd0", NULL);
    usb_kbd.bus = &s_mock_bus;
    usb_kbd.release = mock_release;
    assert_eq(0, device_register(&usb_kbd));
    assert_eq(0, device_bind_driver(&usb_kbd, &s_mock_drv));
    assert_true(device_is_accessible(&usb_kbd));

    /* Two user fds open the USB keyboard */
    assert_eq(0, device_open_acquire(&usb_kbd));
    assert_eq(0, device_open_acquire(&usb_kbd));
    assert_eq(3u, device_refcount(&usb_kbd)); /* 1 structural + 2 opens */
    assert_eq(2u, usb_kbd.active_users);

    /* Physical hot-unplug while both fds are still open */
    assert_eq(0, device_hot_unplug(&usb_kbd));
    assert_true(usb_kbd.removing);
    assert_false(device_is_accessible(&usb_kbd));
    assert_eq(1u, s_event_count);
    assert_eq(0, strcmp(s_events[0], "usb-kbd0")); /* remove() invoked */
    assert_eq(-ENODEV, device_open_acquire(&usb_kbd)); /* New opens degrade */
    assert_eq(0, s_release_count); /* Still alive for existing 2 fds */
    assert_eq(2u, device_refcount(&usb_kbd));

    /* Closing first fd keeps device alive */
    device_open_release(&usb_kbd);
    assert_eq(1u, usb_kbd.active_users);
    assert_eq(0, s_release_count);

    /* Closing last fd drops refcount to 0 -> invokes release() once */
    device_open_release(&usb_kbd);
    assert_eq(0u, usb_kbd.active_users);
    assert_eq(0u, device_refcount(&usb_kbd));
    assert_eq(1, s_release_count);
    assert_true(s_last_released == &usb_kbd);
}

/* ── Test 2: Bottom-up recursive subtree hot-unplug & quarantine ────── */

static void test_recursive_hot_unplug_and_quarantine(void)
{
    device_core_reset_for_test();
    reset_events();
    s_release_count = 0;

    assert_eq(0, device_core_init());
    assert_eq(0, bus_register(&s_mock_bus));
    assert_eq(0, driver_register(&s_mock_drv));

    struct device hub, if0, if1;
    device_init(&hub, "usb-hub0", NULL);
    hub.bus = &s_mock_bus;
    hub.release = mock_release;
    assert_eq(0, device_register(&hub));
    assert_eq(0, device_bind_driver(&hub, &s_mock_drv));

    device_init(&if0, "usb-hid0", &hub);
    if0.bus = &s_mock_bus;
    if0.release = mock_release;
    assert_eq(0, device_register(&if0));
    assert_eq(0, device_bind_driver(&if0, &s_mock_drv));

    device_init(&if1, "usb-msc0", &hub);
    if1.bus = &s_mock_bus;
    if1.release = mock_release;
    assert_eq(0, device_register(&if1));
    assert_eq(0, device_bind_driver(&if1, &s_mock_drv));

    /* Quarantine if1 so its release() must stay suppressed even on unplug */
    int dma_owner = 7;
    device_quarantine(&if1, &dma_owner);

    /* Unplugging hub tears down children first (if0, if1), then hub */
    assert_eq(0, device_hot_unplug(&hub));
    assert_eq(3u, s_event_count);
    assert_eq(0, strcmp(s_events[0], "usb-hid0"));
    assert_eq(0, strcmp(s_events[1], "usb-msc0"));
    assert_eq(0, strcmp(s_events[2], "usb-hub0"));
    assert_eq(0u, device_count());
    assert_eq(2, s_release_count); /* if0 + hub released; quarantined if1 suppressed */
}

/* ── Test 3: Device-tree suspend (bottom-up) & resume (top-down) ────── */

static void test_pm_suspend_resume_order_and_rollback(void)
{
    device_core_reset_for_test();
    reset_events();
    s_fail_suspend_name = NULL;

    assert_eq(0, device_core_init());
    assert_eq(0, bus_register(&s_mock_bus));
    assert_eq(0, driver_register(&s_mock_drv));

    struct device root, hub, leaf0, leaf1;
    device_init(&root, "xhci0", NULL);
    root.bus = &s_mock_bus;
    assert_eq(0, device_register(&root));
    assert_eq(0, device_bind_driver(&root, &s_mock_drv));

    device_init(&hub, "hub0", &root);
    hub.bus = &s_mock_bus;
    assert_eq(0, device_register(&hub));
    assert_eq(0, device_bind_driver(&hub, &s_mock_drv));

    device_init(&leaf0, "kbd0", &hub);
    leaf0.bus = &s_mock_bus;
    assert_eq(0, device_register(&leaf0));
    assert_eq(0, device_bind_driver(&leaf0, &s_mock_drv));

    device_init(&leaf1, "mouse0", &hub);
    leaf1.bus = &s_mock_bus;
    assert_eq(0, device_register(&leaf1));
    assert_eq(0, device_bind_driver(&leaf1, &s_mock_drv));

    /* Suspend all: bottom-up (leaf0, leaf1, hub, root) */
    assert_eq(0, device_pm_suspend_all());
    assert_eq(4u, s_event_count);
    assert_eq(0, strcmp(s_events[0], "kbd0"));
    assert_eq(0, strcmp(s_events[1], "mouse0"));
    assert_eq(0, strcmp(s_events[2], "hub0"));
    assert_eq(0, strcmp(s_events[3], "xhci0"));
    assert_eq(DEV_PM_SUSPENDED, root.pm_state);
    assert_eq(DEV_PM_SUSPENDED, leaf0.pm_state);

    /* Suspended device rejects new opens with -EAGAIN & Inspect shows pm=suspended */
    assert_eq(-EAGAIN, device_open_acquire(&leaf0));
    char snap[1024];
    assert_true(device_inspect_format(snap, sizeof(snap)) > 0);
    assert_true(strstr(snap, "pm=suspended") != NULL);

    /* Resume all: top-down (root, hub, leaf0, leaf1) */
    reset_events();
    assert_eq(0, device_pm_resume_all());
    assert_eq(4u, s_event_count);
    assert_eq(0, strcmp(s_events[0], "xhci0"));
    assert_eq(0, strcmp(s_events[1], "hub0"));
    assert_eq(0, strcmp(s_events[2], "kbd0"));
    assert_eq(0, strcmp(s_events[3], "mouse0"));
    assert_eq(DEV_PM_ACTIVE, root.pm_state);
    assert_eq(DEV_PM_ACTIVE, leaf0.pm_state);
    assert_eq(0, device_open_acquire(&leaf0));
    device_open_release(&leaf0);

    /* Failure rollback: hub0 fails suspend -> kbd0 and mouse0 auto-resumed */
    reset_events();
    s_fail_suspend_name = "hub0";
    assert_eq(-EBUSY, device_pm_suspend_all());
    /* kbd0 suspended, mouse0 suspended, hub0 fails -> mouse0 resumed, kbd0 resumed */
    assert_eq(4u, s_event_count);
    assert_eq(0, strcmp(s_events[0], "kbd0"));
    assert_eq(0, strcmp(s_events[1], "mouse0"));
    assert_eq(0, strcmp(s_events[2], "mouse0"));
    assert_eq(0, strcmp(s_events[3], "kbd0"));
    assert_eq(DEV_PM_ACTIVE, leaf0.pm_state);
    assert_eq(DEV_PM_ACTIVE, leaf1.pm_state);
    assert_eq(DEV_PM_ACTIVE, hub.pm_state);
    assert_eq(-EBUSY, hub.pm_last_error);
    assert_eq(DEV_PM_ACTIVE, root.pm_state);

    s_fail_suspend_name = NULL;
    assert_eq(0, device_hot_unplug(&root));
}

/* ── Test 4: Lifecycle transaction gate, interleaving & depth guard ─── */

static void test_lifecycle_gate_and_depth_guard(void)
{
    device_core_reset_for_test();
    reset_events();
    s_fail_suspend_name = NULL;
    s_contend_target = NULL;
    s_open_check_parent = NULL;
    s_open_check_sibling = NULL;
    s_release_count = 0;

    assert_eq(0, device_core_init());
    assert_eq(0, bus_register(&s_mock_bus));
    assert_eq(0, driver_register(&s_mock_drv));

    struct device root, c1, c2, other;
    device_init(&root, "pm-root", NULL);
    root.bus = &s_mock_bus;
    root.release = mock_release;
    device_init(&c1, "pm-c1", &root);
    c1.bus = &s_mock_bus;
    c1.release = mock_release;
    device_init(&c2, "pm-c2", &root);
    c2.bus = &s_mock_bus;
    c2.release = mock_release;
    device_init(&other, "pm-other", NULL);
    other.bus = &s_mock_bus;
    other.release = mock_release;

    assert_eq(0, device_register(&root));
    assert_eq(0, device_register(&c1));
    assert_eq(0, device_register(&c2));
    assert_eq(0, device_register(&other));
    assert_eq(0, device_bind_driver(&root, &s_mock_drv));
    assert_eq(0, device_bind_driver(&c1, &s_mock_drv));
    assert_eq(0, device_bind_driver(&c2, &s_mock_drv));
    assert_eq(0, device_bind_driver(&other, &s_mock_drv));

    /* 1. Direct lifecycle gate contention */
    assert_eq(0, device_lifecycle_try_begin());
    assert_eq(-EBUSY, device_lifecycle_try_begin());
    assert_eq(-EBUSY, device_hot_unplug(&other));
    assert_eq(-EBUSY, device_pm_suspend_tree(&other));
    device_lifecycle_end();

    /* 2. Concurrent PM/unplug contention inside suspend callback */
    s_contend_target = &other;
    s_contend_unplug_rc = 0;
    s_contend_pm_rc = 0;
    assert_eq(0, device_pm_suspend_tree(&root));
    assert_eq(-EBUSY, s_contend_unplug_rc);
    assert_eq(-EBUSY, s_contend_pm_rc);

    /* Non-ACTIVE subtree refuses hot-unplug with -EBUSY */
    assert_eq(-EBUSY, device_hot_unplug(&root));
    assert_true(root.registered);
    assert_false(root.removing);
    assert_eq(0, device_pm_resume_tree(&root));

    /* 3. Entire subtree rejects new opens BEFORE first remove() callback */
    reset_events();
    s_open_check_parent = &root;
    s_open_check_sibling = &c2;
    s_open_parent_rc = 0;
    s_open_sibling_rc = 0;
    assert_eq(0, device_hot_unplug(&root));
    assert_eq(-ENODEV, s_open_parent_rc);
    assert_eq(-ENODEV, s_open_sibling_rc);
    assert_eq(3, s_release_count);

    /* Repeated unplug on already-removed target is a no-op */
    assert_eq(0, device_hot_unplug(&root));
    assert_eq(0, device_hot_unplug(&other));
    assert_eq(4, s_release_count);

    /* 4. Deep chain (>16) fails and leaves tree state untouched */
    struct device chain[19];
    for (unsigned int i = 0; i < 19; i++) {
        char nm[16];
        nm[0] = 'd';
        nm[1] = (char)('a' + (i % 26));
        nm[2] = '\0';
        device_init(&chain[i], nm, i == 0 ? NULL : &chain[i - 1]);
        chain[i].bus = &s_mock_bus;
        assert_eq(0, device_register(&chain[i]));
        assert_eq(0, device_bind_driver(&chain[i], &s_mock_drv));
    }
    reset_events();
    assert_true(device_hot_unplug(&chain[0]) < 0);
    assert_eq(0u, s_event_count);
    for (unsigned int i = 0; i < 19; i++) {
        assert_true(chain[i].registered);
        assert_false(chain[i].removing);
        assert_eq(DEV_PM_ACTIVE, chain[i].pm_state);
    }
    assert_true(device_pm_suspend_tree(&chain[0]) < 0);
    assert_eq(0u, s_event_count);
    for (unsigned int i = 0; i < 19; i++) {
        assert_eq(DEV_PM_ACTIVE, chain[i].pm_state);
    }

    /* Clean up deep chain from leaf to root */
    for (int i = 18; i >= 0; i--) {
        device_unregister(&chain[i]);
    }
    assert_eq(0u, device_count());
}

static void mock_bus_shutdown(struct device *dev)
{
    record_event(dev->name);
}

static struct bus_type s_bus_shutdown_bus = {
    .name     = "bus-shutdown-test",
    .shutdown = mock_bus_shutdown,
};

/* ── Test 5: Global bottom-up device_shutdown_all() order & filtering ── */

static void test_device_shutdown_all_order_and_filtering(void)
{
    device_core_reset_for_test();
    reset_events();

    assert_eq(0, device_core_init());
    assert_eq(0, bus_register(&s_mock_bus));
    assert_eq(0, bus_register(&s_bus_shutdown_bus));
    assert_eq(0, driver_register(&s_mock_drv));

    struct device root, mid, leaf, unbound, quar, bus_only;
    device_init(&root, "root", NULL);
    device_init(&mid, "mid", &root);
    device_init(&leaf, "leaf", &mid);
    device_init(&unbound, "unbound", &root);
    device_init(&quar, "quar", &root);
    device_init(&bus_only, "bus_only", &root);

    root.bus = &s_mock_bus;
    mid.bus = &s_mock_bus;
    leaf.bus = &s_mock_bus;
    unbound.bus = &s_mock_bus;
    quar.bus = &s_mock_bus;
    bus_only.bus = &s_bus_shutdown_bus;

    assert_eq(0, device_register(&root));
    assert_eq(0, device_register(&mid));
    assert_eq(0, device_register(&leaf));
    assert_eq(0, device_register(&unbound));
    assert_eq(0, device_register(&quar));
    assert_eq(0, device_register(&bus_only));

    assert_eq(0, device_bind_driver(&root, &s_mock_drv));
    assert_eq(0, device_bind_driver(&mid, &s_mock_drv));
    assert_eq(0, device_bind_driver(&leaf, &s_mock_drv));
    assert_eq(0, device_bind_driver(&quar, &s_mock_drv));
    quar.quarantined = true;

    /* Simulate a PCI-style device: DEV_BOUND with dev->driver == NULL,
     * relying on bus->shutdown(). */
    bus_only.state = DEV_BOUND;

    reset_events();
    device_shutdown_all();

    /* Expect leaf, mid, bus_only, root (children before parents),
     * skipping unbound and quarantined devices. */
    assert_eq(4u, s_event_count);

    int idx_leaf = -1, idx_mid = -1, idx_bus_only = -1, idx_root = -1;
    for (unsigned int i = 0; i < s_event_count; i++) {
        if (strcmp(s_events[i], "leaf") == 0) idx_leaf = (int)i;
        else if (strcmp(s_events[i], "mid") == 0) idx_mid = (int)i;
        else if (strcmp(s_events[i], "bus_only") == 0) idx_bus_only = (int)i;
        else if (strcmp(s_events[i], "root") == 0) idx_root = (int)i;
    }
    assert_true(idx_leaf >= 0 && idx_mid >= 0 && idx_bus_only >= 0 && idx_root >= 0);
    assert_true(idx_leaf < idx_mid);
    assert_true(idx_mid < idx_root);
    assert_true(idx_bus_only < idx_root);
}

int main(void)
{
    TEST_SUITE("UDM-4 Dynamic Hot-Unplug & Device-Tree Power Management");
    test_hot_unplug_graceful_degradation();
    test_recursive_hot_unplug_and_quarantine();
    test_pm_suspend_resume_order_and_rollback();
    test_lifecycle_gate_and_depth_guard();
    test_device_shutdown_all_order_and_filtering();
    TEST_RESULTS();
}
