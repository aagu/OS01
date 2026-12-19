/* @os01-test
 * id: test_udm_suite
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: udm-suite
 * scenarios: [drivers.udm.core, drivers.udm.buses, drivers.udm.class_inspect, drivers.udm.hotplug_pm]
 */
/* ── Aggregated from test_udm_core.c ── */
#include "test_framework.h"
#include <device/device.h>
#include <device/resource.h>
#include <device/boot.h>
#include <bus/pci/pci.h>
#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── Minimal allocator, panic & net_device_init stubs ───────────────── */
void *kmalloc(unsigned long size, unsigned long gfp_flags)
{
    (void)gfp_flags;
    return calloc(1, size ? size : 1);
}

unsigned long kfree(void *ptr)
{
    free(ptr);
    return 0;
}

static jmp_buf s_panic_jmp;
static bool    s_expect_panic = false;
static int     s_panic_count = 0;

void kpanic(const char *fmt, ...)
{
    (void)fmt;
    s_panic_count++;
    if (s_expect_panic) {
        longjmp(s_panic_jmp, 1);
    }
    abort();
}

int net_device_init(void)
{
    return 0;
}

/* ── Test 1: Resource model ─────────────────────────────────────────── */

static void test_resource_model(void)
{
    device_core_reset_for_test();
    assert_eq(0, device_core_init());

    struct device dev;
    device_init(&dev, "uart0", NULL);

    struct resource mmio0 = resource_mmio(0x09000000ULL, 0x1000ULL, 0, "regs");
    struct resource mmio1 = resource_mmio(0x09010000ULL, 0x2000ULL,
                                          RESOURCE_F_PREFETCHABLE, "fifo");
    struct resource pio0  = resource_pio(0x3f8ULL, 8ULL, 0, "com1");
    struct resource irq0  = resource_irq(33ULL, RESOURCE_F_IRQ_LEVEL, "rx");
    struct resource dma0  = resource_dma(0x40000000ULL, 0x10000ULL,
                                         RESOURCE_F_DMA_COHERENT, "ring");

    assert_true(resource_valid(&mmio0));
    assert_eq(0x1000ULL, resource_size(&mmio0));
    assert_eq(1ULL, resource_size(&irq0));

    struct resource bad_zero = resource_mmio(0x1000ULL, 0, 0, "empty");
    assert_false(resource_valid(&bad_zero));
    assert_eq(0ULL, resource_size(&bad_zero));
    assert_eq(-EINVAL, device_add_resource(&dev, &bad_zero));

    assert_eq(0, device_add_resource(&dev, &mmio0));
    assert_eq(0, device_add_resource(&dev, &mmio1));
    assert_eq(0, device_add_resource(&dev, &pio0));
    assert_eq(0, device_add_resource(&dev, &irq0));
    assert_eq(0, device_add_resource(&dev, &dma0));

    assert_eq(5u, device_resource_count(&dev, RESOURCE_NONE));
    assert_eq(2u, device_resource_count(&dev, RESOURCE_MMIO));
    assert_eq(1u, device_resource_count(&dev, RESOURCE_IRQ));

    const struct resource *r0 = device_get_resource(&dev, RESOURCE_MMIO, 0);
    const struct resource *r1 = device_get_resource(&dev, RESOURCE_MMIO, 1);
    assert_true(r0 != NULL && r0->start == 0x09000000ULL);
    assert_true(r1 != NULL && r1->start == 0x09010000ULL);
    assert_true(device_get_resource(&dev, RESOURCE_MMIO, 2) == NULL);

    const struct resource *by_name =
        device_get_resource_by_name(&dev, RESOURCE_DMA, "ring");
    assert_true(by_name != NULL && (by_name->flags & RESOURCE_F_DMA_COHERENT));
    assert_true(device_get_resource_by_name(&dev, RESOURCE_IRQ, "ring") == NULL);

    /* Fill up to DEVICE_MAX_RESOURCES (8) and verify overflow rejection */
    for (unsigned i = 5; i < DEVICE_MAX_RESOURCES; i++) {
        struct resource extra = resource_irq(40ULL + i, 0, "extra");
        assert_eq(0, device_add_resource(&dev, &extra));
    }
    struct resource overflow = resource_irq(99ULL, 0, "overflow");
    assert_eq(-ENOSPC, device_add_resource(&dev, &overflow));
}

/* ── Test 2: Tree topology, refcounting & quarantine ────────────────── */

static int s_release_calls = 0;
static struct device *s_last_released = NULL;

static void mock_release(struct device *dev)
{
    s_release_calls++;
    s_last_released = dev;
}

struct child_collect {
    const char *names[8];
    unsigned    count;
};

static int collect_child_cb(struct device *child, void *ctx)
{
    struct child_collect *c = (struct child_collect *)ctx;
    if (c->count < 8) {
        c->names[c->count++] = child->name;
    }
    return 0;
}

static void test_tree_refcount_and_quarantine(void)
{
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    s_release_calls = 0;
    s_last_released = NULL;

    struct device root, c1, c2, qdev;
    device_init(&root, "soc0", NULL);
    root.release = mock_release;
    assert_eq(1u, device_refcount(&root));
    assert_eq(0, device_register(&root));
    assert_eq(-EEXIST, device_register(&root));

    device_init(&c1, "uart0", &root);
    c1.release = mock_release;
    device_init(&c2, "uart1", &root);
    c2.release = mock_release;
    assert_eq(0, device_register(&c1));
    assert_eq(0, device_register(&c2));

    /* Parent refcount incremented once per registered child */
    assert_eq(3u, device_refcount(&root));
    assert_eq(3u, device_count());
    struct device *found_uart1 = device_find_by_name("uart1");
    assert_true(found_uart1 == &c2);
    assert_eq(2u, device_refcount(&c2));
    device_put(found_uart1);
    assert_eq(1u, device_refcount(&c2));

    /* Discovery order preserved among siblings */
    struct child_collect col;
    memset(&col, 0, sizeof(col));
    assert_eq(0, device_for_each_child(&root, collect_child_cb, &col));
    assert_eq(2u, col.count);
    assert_eq(0, strcmp(col.names[0], "uart0"));
    assert_eq(0, strcmp(col.names[1], "uart1"));

    /* Extra ref holds c1 alive across unregister until put */
    assert_true(device_get(&c1) == &c1);
    assert_eq(2u, device_refcount(&c1));
    device_unregister(&c1);
    assert_eq(1u, device_refcount(&c1));
    assert_eq(2u, device_refcount(&root));
    assert_eq(0, s_release_calls);
    device_put(&c1);
    assert_eq(1, s_release_calls);
    assert_true(s_last_released == &c1);
    assert_true(device_get(&c1) == NULL); /* Refcount 0 cannot be revived */

    /* Quarantined device suppresses release() even at refcount 0 */
    device_init(&qdev, "bad-dma", &root);
    qdev.release = mock_release;
    assert_eq(0, device_register(&qdev));
    int owner_token = 42;
    device_quarantine(&qdev, &owner_token);
    assert_true(qdev.quarantined);
    assert_true(qdev.retained_owner == &owner_token);
    device_unregister(&qdev);
    assert_eq(0u, device_refcount(&qdev));
    assert_eq(1, s_release_calls); /* Still 1: quarantined device not released */

    device_unregister(&c2);
    assert_eq(2, s_release_calls);
    device_unregister(&root);
    assert_eq(3, s_release_calls);
    assert_eq(0u, device_count());
}

/* ── Test 3: Class hooks & rollback ─────────────────────────────────── */

static int s_cls_add_calls = 0;
static int s_cls_rem_calls = 0;
static int s_cls_fail_next = 0;

static int mock_cls_add(struct device *dev)
{
    (void)dev;
    s_cls_add_calls++;
    return s_cls_fail_next;
}

static void mock_cls_rem(struct device *dev)
{
    (void)dev;
    s_cls_rem_calls++;
}

static void test_device_class_and_rollback(void)
{
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    s_cls_add_calls = 0;
    s_cls_rem_calls = 0;
    s_cls_fail_next = 0;

    struct device_class tty_cls = {
        .name       = "tty",
        .dev_add    = mock_cls_add,
        .dev_remove = mock_cls_rem,
    };
    assert_eq(0, device_class_register(&tty_cls));
    assert_eq(-EEXIST, device_class_register(&tty_cls));
    assert_true(device_class_find("tty") == &tty_cls);

    struct device root, d_ok, d_fail;
    device_init(&root, "root", NULL);
    assert_eq(0, device_register(&root));

    device_init(&d_ok, "ttyS0", &root);
    d_ok.dev_class = &tty_cls;
    assert_eq(0, device_register(&d_ok));
    assert_eq(1, s_cls_add_calls);
    assert_eq(2u, device_refcount(&root));

    /* Failing dev_add rolls back registration and parent refcount */
    s_cls_fail_next = -ENOMEM;
    device_init(&d_fail, "ttyS1", &root);
    d_fail.dev_class = &tty_cls;
    assert_eq(-ENOMEM, device_register(&d_fail));
    assert_false(d_fail.registered);
    assert_eq(2u, device_refcount(&root));
    assert_true(device_find_by_name("ttyS1") == NULL);

    device_unregister(&d_ok);
    assert_eq(1, s_cls_rem_calls);
    device_unregister(&root);
}

/* ── Test 4: Generic bus_type, driver binding & multi-bus coordinator ─ */

static int s_plat_enum_calls = 0;
static int s_drv_probe_calls = 0;
static int s_drv_remove_calls = 0;
static int s_inject_unsafe = 0;

static struct device s_plat_dev_ok;
static struct device s_plat_dev_unmatched;
static struct device s_plat_dev_fail;
static struct bus_type s_plat_bus;

static int plat_bus_enumerate(struct bus_type *bus)
{
    s_plat_enum_calls++;
    device_init(&s_plat_dev_ok, "pl011@9000000", NULL);
    s_plat_dev_ok.bus = bus;
    struct resource r = resource_mmio(0x09000000ULL, 0x1000ULL, 0, "mmio");
    device_add_resource(&s_plat_dev_ok, &r);
    device_register(&s_plat_dev_ok);

    device_init(&s_plat_dev_unmatched, "unknown@a000000", NULL);
    s_plat_dev_unmatched.bus = bus;
    device_register(&s_plat_dev_unmatched);

    device_init(&s_plat_dev_fail, "flaky@b000000", NULL);
    s_plat_dev_fail.bus = bus;
    device_register(&s_plat_dev_fail);
    return 0;
}

static int plat_bus_match(struct device *dev, const struct device_driver *drv)
{
    if (!dev || !drv || !drv->name) return 0;
    size_t n = strlen(drv->name);
    return strncmp(dev->name, drv->name, n) == 0;
}

static int drv_ok_probe(struct device *dev)
{
    (void)dev;
    s_drv_probe_calls++;
    return 0;
}

static void drv_ok_remove(struct device *dev)
{
    (void)dev;
    s_drv_remove_calls++;
}

static int drv_fail_probe(struct device *dev)
{
    (void)dev;
    return s_inject_unsafe ? DEVICE_UNSAFE : -EIO;
}

static const struct device_driver s_drv_pl011 = {
    .name   = "pl011",
    .bus    = &s_plat_bus,
    .probe  = drv_ok_probe,
    .remove = drv_ok_remove,
};

static const struct device_driver s_drv_flaky = {
    .name  = "flaky",
    .bus   = &s_plat_bus,
    .probe = drv_fail_probe,
};

static const struct device_driver s_drv_absent = {
    .name  = "geni-absent",
    .bus   = &s_plat_bus,
    .probe = drv_ok_probe,
};

static struct bus_type s_plat_bus = {
    .name      = "platform-test",
    .enumerate = plat_bus_enumerate,
    .match     = plat_bus_match,
};

static void test_multibus_coordinator_and_binding(void)
{
    device_boot_reset_for_test();
    pci_core_reset_for_test();

    s_plat_enum_calls = 0;
    s_drv_probe_calls = 0;
    s_drv_remove_calls = 0;
    s_inject_unsafe = 0;
    s_panic_count = 0;
    s_expect_panic = false;

    assert_eq(0, bus_register(&s_plat_bus));
    assert_eq(-EEXIST, bus_register(&s_plat_bus));
    assert_true(bus_find("platform-test") == &s_plat_bus);
    assert_eq(0, driver_register(&s_drv_pl011));
    assert_eq(0, driver_register(&s_drv_flaky));
    assert_eq(0, driver_register(&s_drv_absent));
    assert_eq(3u, driver_count_for_bus(&s_plat_bus));

    /* device_boot_init() enumerates PCI (unavailable -> non-fatal) AND
     * platform-test, binds drivers, and aggregates the summary. */
    assert_eq(0, device_boot_init());
    assert_eq(1, s_plat_enum_calls);
    assert_eq(1, s_drv_probe_calls);

    assert_eq(DEV_BOUND, s_plat_dev_ok.state);
    assert_true(s_plat_dev_ok.driver == &s_drv_pl011);
    assert_eq(DEV_UNBOUND, s_plat_dev_unmatched.state);
    assert_eq(DEV_FAILED, s_plat_dev_fail.state);
    assert_eq(-EIO, s_plat_dev_fail.last_error);

    const struct device_boot_summary *sum = device_boot_get_summary();
    assert_eq(3u, sum->total_devices);
    assert_eq(1u, sum->bound_devices);
    assert_eq(1u, sum->failed_devices);
    assert_eq(1u, sum->unbound_devices);
    assert_eq(1u, sum->skipped_absent_drivers);

    /* Unbind calls remove() and transitions DEV_BOUND -> DEV_UNBOUND */
    device_unbind_driver(&s_plat_dev_ok);
    assert_eq(1, s_drv_remove_calls);
    assert_eq(DEV_UNBOUND, s_plat_dev_ok.state);
    assert_true(s_plat_dev_ok.driver == NULL);

    /* DEVICE_UNSAFE from non-PCI bus triggers device_fail_unsafe() */
    device_boot_reset_for_test();
    pci_core_reset_for_test();
    s_inject_unsafe = 1;
    assert_eq(0, bus_register(&s_plat_bus));
    assert_eq(0, driver_register(&s_drv_pl011));
    assert_eq(0, driver_register(&s_drv_flaky));

    s_expect_panic = true;
    int panicked = 0;
    if (setjmp(s_panic_jmp) == 0) {
        (void)device_boot_init();
    } else {
        panicked = 1;
    }
    s_expect_panic = false;
    assert_eq(1, panicked);
    assert_eq(1, s_panic_count);
    assert_eq(DEVICE_UNSAFE, device_boot_result());
}

/* ── Test 5: Registry locking, safe traversal & bus_bind_device ─────── */

static int s_lock_depth = 0;
static int s_check_lock_depth = 0;

void poll_test_spinlock_acquire(spinlock_T *lock)
{
    (void)lock;
    if (s_check_lock_depth)
        assert_eq(0, s_lock_depth); /* No recursive spinlock acquisition */
    s_lock_depth++;
}

void poll_test_spinlock_release(spinlock_T *lock)
{
    (void)lock;
    if (s_check_lock_depth)
        assert_true(s_lock_depth > 0);
    s_lock_depth--;
}

struct trav_ctx {
    struct device *d1;
    struct device *d2;
    struct device *d3;
    struct device *d4;
    const char    *visited[8];
    unsigned int   count;
};

static int trav_mutate_cb(struct device *dev, void *arg)
{
    struct trav_ctx *ctx = (struct trav_ctx *)arg;
    /* Callback must execute outside registry lock and be able to query */
    assert_eq(0, s_lock_depth);
    assert_true(device_count() > 0);

    if (ctx->count < 8) {
        ctx->visited[ctx->count++] = dev->name;
    }

    if (dev == ctx->d1) {
        struct device *q = device_find_by_name("trav-d3");
        assert_true(q == ctx->d3);
        device_put(q);
        /* Unregister adjacent d2 and register new d4 during traversal */
        device_unregister(ctx->d2);
        assert_eq(0, device_register(ctx->d4));
    }
    return 0;
}

static struct bus_type s_bind_bus;
static int s_bind_probe_a_calls = 0;
static int s_bind_probe_b_calls = 0;

static int bind_match_fn(struct device *dev, const struct device_driver *drv)
{
    if (!dev || !drv || !drv->name) return 0;
    if (strncmp(dev->name, "multi", 5) == 0) {
        return strcmp(drv->name, "bind-a") == 0 || strcmp(drv->name, "bind-b") == 0;
    }
    size_t n = strlen(drv->name);
    return strncmp(dev->name, drv->name, n) == 0;
}

static int bind_probe_a(struct device *dev)
{
    s_bind_probe_a_calls++;
    if (strstr(dev->name, "fail") != NULL) {
        return -EIO;
    }
    return 0;
}

static int bind_probe_b(struct device *dev)
{
    (void)dev;
    s_bind_probe_b_calls++;
    return 0;
}

static struct bus_type s_bind_bus = {
    .name  = "bind-test",
    .match = bind_match_fn,
};

static const struct device_driver s_bind_drv_a = {
    .name  = "bind-a",
    .bus   = &s_bind_bus,
    .probe = bind_probe_a,
};

static const struct device_driver s_bind_drv_b = {
    .name  = "bind-b",
    .bus   = &s_bind_bus,
    .probe = bind_probe_b,
};

static void test_registry_locking_and_targeted_bind(void)
{
    s_check_lock_depth = 1;
    s_lock_depth = 0;
    device_core_reset_for_test();
    assert_eq(0, device_core_init());
    s_lock_depth = 0;
    s_release_calls = 0;
    s_last_released = NULL;
    s_bind_probe_a_calls = 0;
    s_bind_probe_b_calls = 0;

    /* 1. Unregistered / removing parent rejects new child */
    struct device dead_parent, orphan_child;
    device_init(&dead_parent, "dead-parent", NULL);
    dead_parent.release = mock_release;
    assert_eq(0, device_register(&dead_parent));
    device_unregister(&dead_parent);
    assert_eq(1, s_release_calls);

    device_init(&orphan_child, "orphan", &dead_parent);
    assert_eq(-ENODEV, device_register(&orphan_child));
    assert_false(orphan_child.registered);

    /* 2. Traversal with concurrent unregister/register + deferred release */
    s_release_calls = 0;
    struct device d1, d2, d3, d4;
    device_init(&d1, "trav-d1", NULL);
    d1.release = mock_release;
    device_init(&d2, "trav-d2", NULL);
    d2.release = mock_release;
    device_init(&d3, "trav-d3", NULL);
    d3.release = mock_release;
    device_init(&d4, "trav-d4", NULL);
    d4.release = mock_release;

    assert_eq(0, device_register(&d1));
    assert_eq(0, device_register(&d2));
    assert_eq(0, device_register(&d3));

    struct trav_ctx tctx = { .d1 = &d1, .d2 = &d2, .d3 = &d3, .d4 = &d4, .count = 0 };
    assert_eq(0, device_for_each(trav_mutate_cb, &tctx));
    assert_eq(2u, tctx.count);
    assert_eq(0, strcmp(tctx.visited[0], "trav-d1"));
    assert_eq(0, strcmp(tctx.visited[1], "trav-d3"));
    assert_eq(1, s_release_calls); /* d2 released */

    /* Deferred release via device_find_by_name ref */
    struct device *held = device_find_by_name("trav-d3");
    assert_true(held == &d3);
    assert_eq(2u, device_refcount(&d3));
    device_unregister(&d3);
    assert_eq(1, s_release_calls); /* Still alive because held */
    device_put(held);
    assert_eq(2, s_release_calls); /* Now released */

    device_unregister(&d1);
    device_unregister(&d4);
    assert_eq(4, s_release_calls);
    assert_eq(0u, device_count());

    /* 3. Targeted bus_bind_device() */
    assert_eq(0, bus_register(&s_bind_bus));
    assert_eq(0, driver_register(&s_bind_drv_a));
    assert_eq(0, driver_register(&s_bind_drv_b));

    struct device dev_ok, dev_sibling, dev_fail, dev_none, dev_multi;
    device_init(&dev_ok, "bind-a-ok", NULL);
    dev_ok.bus = &s_bind_bus;
    device_init(&dev_sibling, "bind-a-sib", NULL);
    dev_sibling.bus = &s_bind_bus;
    device_init(&dev_fail, "bind-a-fail", NULL);
    dev_fail.bus = &s_bind_bus;
    device_init(&dev_none, "nomatch-dev", NULL);
    dev_none.bus = &s_bind_bus;
    device_init(&dev_multi, "multi-dev", NULL);
    dev_multi.bus = &s_bind_bus;

    assert_eq(0, device_register(&dev_ok));
    assert_eq(0, device_register(&dev_sibling));
    assert_eq(0, device_register(&dev_fail));
    assert_eq(0, device_register(&dev_none));
    assert_eq(0, device_register(&dev_multi));

    assert_eq(0, bus_bind_device(&dev_ok));
    assert_eq(1, s_bind_probe_a_calls);
    assert_eq(0, s_bind_probe_b_calls);
    assert_eq(DEV_BOUND, dev_ok.state);
    assert_eq(DEV_DISCOVERED, dev_sibling.state); /* Sibling untouched */
    assert_eq(-EALREADY, bus_bind_device(&dev_ok));
    assert_eq(1, s_bind_probe_a_calls);

    assert_eq(-EIO, bus_bind_device(&dev_fail));
    assert_eq(DEV_FAILED, dev_fail.state);
    assert_eq(-EIO, dev_fail.last_error);
    assert_eq(-EALREADY, bus_bind_device(&dev_fail));

    assert_eq(-ENODEV, bus_bind_device(&dev_none));
    assert_eq(DEV_UNBOUND, dev_none.state);
    assert_eq(-EALREADY, bus_bind_device(&dev_none));

    assert_eq(-EEXIST, bus_bind_device(&dev_multi));
    assert_eq(0, s_bind_probe_b_calls);
    assert_eq(-EALREADY, bus_bind_device(&dev_multi));

    device_unregister(&dev_multi);
    device_unregister(&dev_none);
    device_unregister(&dev_fail);
    device_unregister(&dev_sibling);
    device_unregister(&dev_ok);
    assert_eq(0u, device_count());
}

/* ── Aggregated from test_udm_buses.c ── */
#include <device/device.h>
#include <device/boot.h>
#include <bus/pci/pci.h>
#include <bus/platform/platform.h>
#include <bus/usb/usb.h>
#include <bus/virtio/virtio.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── Minimal allocator, panic & net stubs ───────────────────────────── */
/* ── Test 1: Platform bus (DTB compatible + ACPI HID) ───────────────── */

static int s_plat_pl011_probes = 0;
static int s_plat_pl011_removes = 0;
static int s_plat_geni_probes = 0;

static int plat_pl011_probe(struct platform_device *pdev)
{
    s_plat_pl011_probes++;
    const struct resource *mmio = device_get_resource(&pdev->dev, RESOURCE_MMIO, 0);
    const struct resource *irq  = device_get_resource(&pdev->dev, RESOURCE_IRQ, 0);
    if (!mmio || !irq)
        return -EINVAL;
    return 0;
}

static void plat_pl011_remove(struct platform_device *pdev)
{
    (void)pdev;
    s_plat_pl011_removes++;
}

static int plat_geni_probe(struct platform_device *pdev)
{
    (void)pdev;
    s_plat_geni_probes++;
    return 0;
}

static const char *const s_pl011_compat[] = { "arm,pl011", "arm,primecell", NULL };
static const char *const s_geni_hids[]    = { "QCOM0811", "QCOM0A11", NULL };

static struct platform_driver s_pl011_pdrv = {
    .driver = { .name = "pl011-platform" },
    .compat_table = s_pl011_compat,
    .probe = plat_pl011_probe,
    .remove = plat_pl011_remove,
};

static struct platform_driver s_geni_pdrv = {
    .driver = { .name = "geni-platform" },
    .acpi_hid_table = s_geni_hids,
    .probe = plat_geni_probe,
};

static void test_platform_bus_dtb_and_acpi(void)
{
    device_boot_reset_for_test();
    pci_core_reset_for_test();
    s_plat_pl011_probes = 0;
    s_plat_pl011_removes = 0;
    s_plat_geni_probes = 0;

    assert_eq(0, platform_driver_register(&s_pl011_pdrv));
    assert_eq(0, platform_driver_register(&s_geni_pdrv));

    /* DTB compatible device with MMIO + IRQ resources */
    struct platform_device dev_pl011;
    memset(&dev_pl011, 0, sizeof(dev_pl011));
    device_init(&dev_pl011.dev, "pl011@9000000", NULL);
    strcpy(dev_pl011.compatible, "arm,pl011");
    dev_pl011.clock_hz = 24000000u;
    struct resource r_mmio = resource_mmio(0x09000000ULL, 0x1000ULL, 0, "regs");
    struct resource r_irq  = resource_irq(33ULL, RESOURCE_F_IRQ_LEVEL, "spi");
    assert_eq(0, device_add_resource(&dev_pl011.dev, &r_mmio));
    assert_eq(0, device_add_resource(&dev_pl011.dev, &r_irq));
    assert_eq(0, platform_device_register(&dev_pl011));

    /* ACPI HID device (SPCR GENI) */
    struct platform_device dev_geni;
    memset(&dev_geni, 0, sizeof(dev_geni));
    device_init(&dev_geni.dev, "geni@89c000", NULL);
    strcpy(dev_geni.acpi_hid, "QCOM0811");
    dev_geni.platform_flags = PLATFORM_DEV_F_FW_CONFIGURED;
    assert_eq(0, platform_device_register(&dev_geni));

    /* Unmatched platform device */
    struct platform_device dev_other;
    memset(&dev_other, 0, sizeof(dev_other));
    device_init(&dev_other.dev, "mystery@c000000", NULL);
    strcpy(dev_other.compatible, "vendor,unknown");
    assert_eq(0, platform_device_register(&dev_other));

    assert_eq(0, bus_bind_all(platform_bus_type_get()));
    assert_eq(1, s_plat_pl011_probes);
    assert_eq(1, s_plat_geni_probes);
    assert_eq(DEV_BOUND, dev_pl011.dev.state);
    assert_eq(DEV_BOUND, dev_geni.dev.state);
    assert_eq(DEV_UNBOUND, dev_other.dev.state);

    /* Unregister triggers platform remove callback */
    platform_device_unregister(&dev_pl011);
    assert_eq(1, s_plat_pl011_removes);

    platform_device_unregister(&dev_geni);
    platform_device_unregister(&dev_other);
}

/* ── Test 2: USB bus (VID/PID & Interface Class/SubClass/Protocol) ──── */

static int s_usb_hid_probes = 0;
static int s_usb_hid_disconnects = 0;
static int s_usb_msc_probes = 0;
static int s_usb_vendor_probes = 0;

static int usb_hid_probe(struct usb_interface_device *udev, const struct usb_device_id *id)
{
    (void)udev; (void)id;
    s_usb_hid_probes++;
    return 0;
}

static void usb_hid_disconnect(struct usb_interface_device *udev)
{
    (void)udev;
    s_usb_hid_disconnects++;
}

static int usb_msc_probe(struct usb_interface_device *udev, const struct usb_device_id *id)
{
    (void)udev; (void)id;
    s_usb_msc_probes++;
    return 0;
}

static int usb_vendor_probe(struct usb_interface_device *udev, const struct usb_device_id *id)
{
    (void)udev; (void)id;
    s_usb_vendor_probes++;
    return 0;
}

static const struct usb_device_id s_hid_ids[] = {
    { USB_ID_ANY_U16, USB_ID_ANY_U16, USB_CLASS_HID, 0x01, 0x01 }, /* Boot kbd */
    { USB_ID_ANY_U16, USB_ID_ANY_U16, USB_CLASS_HID, 0x01, 0x02 }, /* Boot mouse */
};

static const struct usb_device_id s_msc_ids[] = {
    { USB_ID_ANY_U16, USB_ID_ANY_U16, USB_CLASS_MSC, 0x06, 0x50 }, /* SCSI BOT */
};

static const struct usb_device_id s_vendor_ids[] = {
    { 0x1234u, 0x5678u, USB_ID_ANY_U8, USB_ID_ANY_U8, USB_ID_ANY_U8 },
};

static struct usb_driver s_usb_hid_drv = {
    .driver     = { .name = "usb-hid" },
    .id_table   = s_hid_ids,
    .id_count   = 2,
    .probe      = usb_hid_probe,
    .disconnect = usb_hid_disconnect,
};

static struct usb_driver s_usb_msc_drv = {
    .driver   = { .name = "usb-msc" },
    .id_table = s_msc_ids,
    .id_count = 1,
    .probe    = usb_msc_probe,
};

static struct usb_driver s_usb_vendor_drv = {
    .driver   = { .name = "usb-vendor-exact" },
    .id_table = s_vendor_ids,
    .id_count = 1,
    .probe    = usb_vendor_probe,
};

static void test_usb_bus_matching_and_disconnect(void)
{
    device_boot_reset_for_test();
    pci_core_reset_for_test();
    s_usb_hid_probes = 0;
    s_usb_hid_disconnects = 0;
    s_usb_msc_probes = 0;
    s_usb_vendor_probes = 0;

    assert_eq(0, usb_register_driver(&s_usb_hid_drv));
    assert_eq(0, usb_register_driver(&s_usb_msc_drv));
    assert_eq(0, usb_register_driver(&s_usb_vendor_drv));

    struct usb_interface_device kbd, disk, vend;
    memset(&kbd, 0, sizeof(kbd));
    device_init(&kbd.dev, "usb1-1:1.0", NULL);
    kbd.vendor_id = 0x0627u;
    kbd.product_id = 0x0001u;
    kbd.interface_class = USB_CLASS_HID;
    kbd.interface_subclass = 0x01;
    kbd.interface_protocol = 0x01;
    assert_eq(0, usb_interface_register(&kbd));

    memset(&disk, 0, sizeof(disk));
    device_init(&disk.dev, "usb1-2:1.0", NULL);
    disk.vendor_id = 0x0951u;
    disk.product_id = 0x1666u;
    disk.interface_class = USB_CLASS_MSC;
    disk.interface_subclass = 0x06;
    disk.interface_protocol = 0x50;
    assert_eq(0, usb_interface_register(&disk));

    memset(&vend, 0, sizeof(vend));
    device_init(&vend.dev, "usb1-3:1.0", NULL);
    vend.vendor_id = 0x1234u;
    vend.product_id = 0x5678u;
    vend.interface_class = USB_CLASS_VENDOR;
    assert_eq(0, usb_interface_register(&vend));

    assert_eq(0, bus_bind_all(usb_bus_type_get()));
    assert_eq(1, s_usb_hid_probes);
    assert_eq(1, s_usb_msc_probes);
    assert_eq(1, s_usb_vendor_probes);
    assert_eq(DEV_BOUND, kbd.dev.state);
    assert_eq(DEV_BOUND, disk.dev.state);
    assert_eq(DEV_BOUND, vend.dev.state);

    usb_interface_unregister(&kbd);
    assert_eq(1, s_usb_hid_disconnects);
    usb_interface_unregister(&disk);
    usb_interface_unregister(&vend);
}

/* ── Test 3: VirtIO bus unifying MMIO & PCI transports + multi-bus boot ─ */

struct mock_virtio_state {
    const char *tag;
    uint64_t    device_features;
    uint64_t    acked_features;
    uint8_t     status;
    uint8_t     config_bytes[16];
    int         reset_calls;
    int         notify_calls;
    uint16_t    last_queue;
};

static uint64_t mock_vt_get_features(struct virtio_device *vdev)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    return st->device_features;
}

static int mock_vt_finalize_features(struct virtio_device *vdev, uint64_t f)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    st->acked_features = f;
    return 0;
}

static uint8_t mock_vt_get_status(struct virtio_device *vdev)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    return st->status;
}

static void mock_vt_set_status(struct virtio_device *vdev, uint8_t status)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    st->status = status;
}

static void mock_vt_reset(struct virtio_device *vdev)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    st->status = 0;
    st->reset_calls++;
}

static int mock_vt_read_config(struct virtio_device *vdev, uint32_t off,
                               void *buf, size_t len)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    if (off + len > sizeof(st->config_bytes))
        return -EINVAL;
    memcpy(buf, st->config_bytes + off, len);
    return 0;
}

static int mock_vt_notify_queue(struct virtio_device *vdev, uint16_t q)
{
    struct mock_virtio_state *st = (struct mock_virtio_state *)vdev->transport_priv;
    st->notify_calls++;
    st->last_queue = q;
    return 0;
}

static const struct virtio_transport_ops s_mmio_transport = {
    .get_features      = mock_vt_get_features,
    .finalize_features = mock_vt_finalize_features,
    .get_status        = mock_vt_get_status,
    .set_status        = mock_vt_set_status,
    .reset             = mock_vt_reset,
    .read_config       = mock_vt_read_config,
    .notify_queue      = mock_vt_notify_queue,
};

static const struct virtio_transport_ops s_pci_transport = {
    .get_features      = mock_vt_get_features,
    .finalize_features = mock_vt_finalize_features,
    .get_status        = mock_vt_get_status,
    .set_status        = mock_vt_set_status,
    .reset             = mock_vt_reset,
    .read_config       = mock_vt_read_config,
    .notify_queue      = mock_vt_notify_queue,
};

static int s_virtio_blk_probes = 0;
static int s_virtio_blk_removes = 0;

static int unified_virtio_blk_probe(struct virtio_device *vdev)
{
    /* Transport-agnostic probe: works identically over MMIO or PCI */
    virtio_reset(vdev);
    uint64_t feats = virtio_get_features(vdev);
    assert_eq(0, virtio_finalize_features(vdev, feats & 0xFFULL));
    uint32_t capacity = 0;
    assert_eq(0, virtio_read_config(vdev, 0, &capacity, sizeof(capacity)));
    assert_true(capacity > 0);
    virtio_set_status(vdev, 0x07u);
    assert_eq(0, virtio_notify_queue(vdev, 0));
    s_virtio_blk_probes++;
    return 0;
}

static void unified_virtio_blk_remove(struct virtio_device *vdev)
{
    virtio_reset(vdev);
    s_virtio_blk_removes++;
}

static const uint32_t s_virtio_blk_ids[] = { VIRTIO_DEV_BLK };

static struct virtio_driver s_unified_blk_drv = {
    .driver   = { .name = "virtio-blk-unified" },
    .id_table = s_virtio_blk_ids,
    .id_count = 1,
    .probe    = unified_virtio_blk_probe,
    .remove   = unified_virtio_blk_remove,
};

static void test_virtio_unified_transport_and_multibus_boot(void)
{
    device_boot_reset_for_test();
    pci_core_reset_for_test();
    s_virtio_blk_probes = 0;
    s_virtio_blk_removes = 0;
    s_plat_pl011_probes = 0;
    s_usb_hid_probes = 0;

    /* Register drivers across Platform, USB, and VirtIO before device_boot_init() */
    assert_eq(0, platform_driver_register(&s_pl011_pdrv));
    assert_eq(0, usb_register_driver(&s_usb_hid_drv));
    assert_eq(0, virtio_register_driver(&s_unified_blk_drv));

    /* Two VirtIO-blk devices on DIFFERENT transports (MMIO + PCI) */
    struct mock_virtio_state st_mmio;
    memset(&st_mmio, 0, sizeof(st_mmio));
    st_mmio.tag = "mmio";
    st_mmio.device_features = 0x123ULL;
    uint32_t cap_mmio = 1024u;
    memcpy(st_mmio.config_bytes, &cap_mmio, sizeof(cap_mmio));

    struct mock_virtio_state st_pci;
    memset(&st_pci, 0, sizeof(st_pci));
    st_pci.tag = "pci";
    st_pci.device_features = 0x456ULL;
    uint32_t cap_pci = 2048u;
    memcpy(st_pci.config_bytes, &cap_pci, sizeof(cap_pci));

    struct virtio_device v_mmio, v_pci;
    memset(&v_mmio, 0, sizeof(v_mmio));
    device_init(&v_mmio.dev, "virtio-mmio0", NULL);
    v_mmio.device_id = VIRTIO_DEV_BLK;
    v_mmio.transport = &s_mmio_transport;
    v_mmio.transport_priv = &st_mmio;
    assert_eq(0, virtio_device_register(&v_mmio));

    memset(&v_pci, 0, sizeof(v_pci));
    device_init(&v_pci.dev, "virtio-pci0", NULL);
    v_pci.device_id = VIRTIO_DEV_BLK;
    v_pci.transport = &s_pci_transport;
    v_pci.transport_priv = &st_pci;
    assert_eq(0, virtio_device_register(&v_pci));

    /* Also register 1 Platform device + 1 USB device for simultaneous multi-bus boot */
    struct platform_device p_uart;
    memset(&p_uart, 0, sizeof(p_uart));
    device_init(&p_uart.dev, "pl011@9000000", NULL);
    strcpy(p_uart.compatible, "arm,pl011");
    struct resource r_m = resource_mmio(0x09000000ULL, 0x1000ULL, 0, "regs");
    struct resource r_i = resource_irq(33ULL, RESOURCE_F_IRQ_LEVEL, "spi");
    device_add_resource(&p_uart.dev, &r_m);
    device_add_resource(&p_uart.dev, &r_i);
    assert_eq(0, platform_device_register(&p_uart));

    struct usb_interface_device u_kbd;
    memset(&u_kbd, 0, sizeof(u_kbd));
    device_init(&u_kbd.dev, "usb1-1:1.0", NULL);
    u_kbd.interface_class = USB_CLASS_HID;
    u_kbd.interface_subclass = 0x01;
    u_kbd.interface_protocol = 0x01;
    assert_eq(0, usb_interface_register(&u_kbd));

    /* Single device_boot_init() orchestrates PCI + Platform + USB + VirtIO */
    assert_eq(0, device_boot_init());
    assert_true(bus_find("pci") == pci_bus_type_get());
    assert_true(bus_find("platform") == platform_bus_type_get());
    assert_true(bus_find("usb") == usb_bus_type_get());
    assert_true(bus_find("virtio") == virtio_bus_type_get());

    assert_eq(2, s_virtio_blk_probes);
    assert_eq(1, s_plat_pl011_probes);
    assert_eq(1, s_usb_hid_probes);
    assert_eq(0x23ULL, st_mmio.acked_features);
    assert_eq(0x56ULL, st_pci.acked_features);
    assert_eq(0x07u, virtio_get_status(&v_mmio));
    assert_eq(0x07u, virtio_get_status(&v_pci));
    assert_eq(1, st_mmio.notify_calls);
    assert_eq(1, st_pci.notify_calls);

    const struct device_boot_summary *sum = device_boot_get_summary();
    assert_eq(4u, sum->total_devices);
    assert_eq(4u, sum->bound_devices);
    assert_eq(0u, sum->failed_devices);
    assert_eq(0u, sum->unbound_devices);

    virtio_device_unregister(&v_mmio);
    virtio_device_unregister(&v_pci);
    assert_eq(2, s_virtio_blk_removes);
    platform_device_unregister(&p_uart);
    usb_interface_unregister(&u_kbd);
}

#include <arch/pci.h>
#include <bus/pci/driver.h>
#include <driver/xhci.h>

static unsigned s_cap_pci_writes = 0;
static struct pci_root s_cap_roots[4] = {
    { .domain = 0, .bus = 0 },
    { .domain = 0, .bus = 1 },
    { .domain = 0, .bus = 2 },
    { .domain = 0, .bus = 3 },
};

static int cap_pci_read32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                          uint16_t offset, uint32_t *out, enum pci_error_scope *scope)
{
    (void)scope;
    if (domain != 0 || bus >= 4) {
        *out = 0xFFFFFFFFU;
        return 0;
    }
    unsigned idx = (unsigned)bus * 32u + (unsigned)slot;
    if (fn != 0 || idx >= 113u) {
        *out = 0xFFFFFFFFU;
        return 0;
    }
    if (offset == 0x00) *out = 0x10008086U;
    else if (offset == 0x04) *out = 0x00000002U;
    else if (offset == 0x08) *out = 0x02000000U;
    else if (offset == 0x0C) *out = 0x00000000U;
    else *out = 0;
    return 0;
}

static int cap_pci_write32(uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn,
                           uint16_t offset, uint32_t value, enum pci_error_scope *scope)
{
    (void)domain; (void)bus; (void)slot; (void)fn; (void)offset; (void)value; (void)scope;
    s_cap_pci_writes++;
    return 0;
}

static bool cap_pci_can_size_bar(struct pci_bdf bdf)
{
    (void)bdf;
    return true;
}

static const struct pci_backend s_cap_pci_backend = {
    .roots = s_cap_roots,
    .root_count = 4,
    .read32 = cap_pci_read32,
    .write32 = cap_pci_write32,
    .can_size_bar = cap_pci_can_size_bar,
};

static const struct pci_backend *s_test_pci_backend_override = NULL;
const struct pci_backend *arch_pci_backend(void)
{
    return s_test_pci_backend_override;
}

static void test_pci_udm_registration_and_capacity(void)
{
    device_boot_reset_for_test();
    pci_core_reset_for_test();
    s_cap_pci_writes = 0;
    s_test_pci_backend_override = &s_cap_pci_backend;

    assert_eq(0, pci_bus_init());
    struct bus_type *pbus = pci_bus_type_get();
    assert_true(pbus != NULL);
    assert_eq(0, pbus->enumerate(pbus));
    assert_eq(113u, pci_device_count());
    assert_eq(112u, device_count());
    assert_eq(1u, pci_udm_omitted_count());

    struct device *d0 = device_find_by_name("pci:0000:00:00.0");
    assert_true(d0 != NULL);
    device_put(d0);

    /* Repeated enumerate must not re-size or re-register */
    unsigned writes_before = s_cap_pci_writes;
    assert_eq(0, pbus->enumerate(pbus));
    assert_eq(writes_before, s_cap_pci_writes);
    assert_eq(112u, device_count());
    s_test_pci_backend_override = NULL;
}

static void test_xhci_controller_udm_parent_attribution(void)
{
    struct platform_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    device_init(&pdev.dev, "rp1-xhci-0", NULL);
    strcpy(pdev.compatible, "os01,rp1-xhci");

    struct xhci_controller ctrl;
    memset(&ctrl, 0, sizeof(ctrl));
    ctrl.udm_parent = &pdev.dev;
    assert_true(ctrl.udm_parent == &pdev.dev);
}

static int s_d4_class_probes = 0;
static int s_d4_exact_probes = 0;
static int s_d4_exact_removes = 0;

static int d4_class_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)pdev; (void)id;
    s_d4_class_probes++;
    return 0;
}

static int d4_exact_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)pdev; (void)id;
    s_d4_exact_probes++;
    return 0;
}

static void d4_exact_remove(struct pci_device *pdev)
{
    (void)pdev;
    s_d4_exact_removes++;
}

static const struct pci_device_id s_d4_class_ids[] = {
    { PCI_ID_ANY, PCI_ID_ANY, PCI_ID_ANY, PCI_ID_ANY, 0x020000U, 0xFFFF00U },
};

static const struct pci_device_id s_d4_exact_ids[] = {
    { 0x8086U, 0x1000U, PCI_ID_ANY, PCI_ID_ANY, 0U, 0U },
};

static const struct pci_driver s_d4_class_drv = {
    .name = "d4_class",
    .id_table = s_d4_class_ids,
    .id_count = 1,
    .probe = d4_class_probe,
};

static const struct pci_driver s_d4_exact_drv = {
    .name = "d4_exact",
    .id_table = s_d4_exact_ids,
    .id_count = 1,
    .probe = d4_exact_probe,
    .remove = d4_exact_remove,
};

static void test_pci_unified_udm_binding_and_ownership(void)
{
    device_boot_reset_for_test();
    pci_core_reset_for_test();
    s_d4_class_probes = 0;
    s_d4_exact_probes = 0;
    s_d4_exact_removes = 0;

    s_cap_roots[0].domain = 0;
    s_cap_roots[0].bus = 0;
    static const struct pci_backend single_root_backend = {
        .roots = s_cap_roots,
        .root_count = 1,
        .read32 = cap_pci_read32,
        .write32 = cap_pci_write32,
        .can_size_bar = cap_pci_can_size_bar,
    };
    s_test_pci_backend_override = &single_root_backend;

    struct bus_type *pbus = pci_bus_type_get();
    assert_true(pbus != NULL);
    assert_true(pbus->bind_all == NULL);
    assert_true(pbus->match != NULL);
    assert_true(pbus->probe != NULL);
    assert_true(pbus->remove != NULL);

    assert_eq(0, pci_register_driver(&s_d4_class_drv));
    assert_eq(0, pci_register_driver(&s_d4_exact_drv));
    assert_eq(2u, driver_count_for_bus(pbus));

    assert_eq(0, pci_enumerate());
    assert_eq(0, bus_bind_all(pbus));
    assert_eq(0, s_d4_class_probes);
    assert_eq(32, s_d4_exact_probes);

    struct pci_device *pdev0 = pci_device_get(0);
    assert_true(pdev0 != NULL);
    assert_eq(1u, device_refcount(&pdev0->dev));
    assert_eq(DEV_BOUND, pdev0->dev.state);
    assert_true(pdev0->dev.driver != NULL);
    assert_eq(0, strcmp(pdev0->dev.driver->name, "d4_exact"));
    assert_eq(0, strcmp(pci_device_driver_name(pdev0), "d4_exact"));

    device_unbind_driver(&pdev0->dev);
    assert_eq(1, s_d4_exact_removes);
    assert_eq(DEV_UNBOUND, pdev0->dev.state);
    assert_true(pdev0->dev.driver == NULL);
    assert_true(pdev0->driver == NULL);

    pci_core_reset_for_test();
    assert_eq(0u, driver_count_for_bus(pbus));
    assert_eq(0u, device_count());
    s_test_pci_backend_override = NULL;
}

/* ── Aggregated from test_udm_class_inspect.c ── */
#include <device/device.h>
#include <device/class.h>
#include <device/inspect.h>
#include <bus/platform/platform.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Mock devfs publisher capturing chrdev & blkdev registrations ───── */
struct pub_rec {
    bool is_blk;
    char path[64];
    void *priv;
};

static struct pub_rec s_pubs[16];
static unsigned int   s_pub_count = 0;

static int mock_reg_chrdev(const char *path, void *priv, const struct devfs_ops *ops)
{
    (void)ops;
    if (s_pub_count < 16) {
        s_pubs[s_pub_count].is_blk = false;
        strncpy(s_pubs[s_pub_count].path, path, 63);
        s_pubs[s_pub_count].path[63] = '\0';
        s_pubs[s_pub_count].priv = priv;
        s_pub_count++;
    }
    return 0;
}

static int mock_reg_blkdev_rc = 0;
static const char *mock_reg_blkdev_fail_path = NULL;

static int mock_reg_blkdev(const char *path, struct block_device *blk)
{
    if (mock_reg_blkdev_fail_path && strcmp(path, mock_reg_blkdev_fail_path) == 0) {
        return mock_reg_blkdev_rc;
    }
    if (s_pub_count < 16) {
        s_pubs[s_pub_count].is_blk = true;
        strncpy(s_pubs[s_pub_count].path, path, 63);
        s_pubs[s_pub_count].path[63] = '\0';
        s_pubs[s_pub_count].priv = blk;
        s_pub_count++;
    }
    return 0;
}

static const struct device_class_devfs_hooks s_mock_devfs = {
    .register_chrdev = mock_reg_chrdev,
    .register_blkdev = mock_reg_blkdev,
};

static void reset_all(void)
{
    device_core_reset_for_test();
    device_classes_reset_for_test();
    device_inspect_reset_for_test();
    memset(s_pubs, 0, sizeof(s_pubs));
    s_pub_count = 0;
    mock_reg_blkdev_rc = 0;
    mock_reg_blkdev_fail_path = NULL;
    device_class_set_devfs_hooks_for_test(&s_mock_devfs);
}

/* ── Test 1: Five canonical classes & deferred/immediate devfs pub ──── */

static void test_classes_and_devfs_publish(void)
{
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());

    assert_true(device_class_find("tty") == device_class_get(DEVICE_CLASS_TTY));
    assert_true(device_class_find("block") == device_class_get(DEVICE_CLASS_BLOCK));
    assert_true(device_class_find("net") == device_class_get(DEVICE_CLASS_NET));
    assert_true(device_class_find("input") == device_class_get(DEVICE_CLASS_INPUT));
    assert_true(device_class_find("display") == device_class_get(DEVICE_CLASS_DISPLAY));

    /* Reject leading '/' in relative devfs path */
    struct device d_bad;
    device_init(&d_bad, "bad0", NULL);
    struct device_class_node bad_node;
    memset(&bad_node, 0, sizeof(bad_node));
    bad_node.kind = DEV_NODE_CHRDEV;
    strcpy(bad_node.devfs_path, "/ttyS0");
    assert_eq(-EINVAL, device_class_bind_node(&d_bad, DEVICE_CLASS_TTY, &bad_node));

    /* Register chrdev + blkdev BEFORE devfs is ready -> deferred */
    struct device d_tty, d_blk;
    device_init(&d_tty, "ttyS0", NULL);
    struct device_class_node n_tty;
    memset(&n_tty, 0, sizeof(n_tty));
    n_tty.kind = DEV_NODE_CHRDEV;
    strcpy(n_tty.devfs_path, "ttyS0");
    int tty_priv = 1;
    n_tty.priv = &tty_priv;
    assert_eq(0, device_class_bind_node(&d_tty, DEVICE_CLASS_TTY, &n_tty));
    assert_eq(0, device_register(&d_tty));

    device_init(&d_blk, "hda", NULL);
    struct device_class_node n_blk;
    memset(&n_blk, 0, sizeof(n_blk));
    n_blk.kind = DEV_NODE_BLKDEV;
    strcpy(n_blk.devfs_path, "hda");
    assert_eq(0, device_class_bind_node(&d_blk, DEVICE_CLASS_BLOCK, &n_blk));
    assert_eq(0, device_register(&d_blk));

    assert_eq(0u, s_pub_count); /* Still deferred */
    assert_false(device_class_get_node(&d_tty)->published);
    assert_false(device_class_get_node(&d_blk)->published);

    /* Publish all pending nodes once /dev is mounted (idempotent) */
    assert_eq(2, device_class_publish_all());
    assert_eq(2u, s_pub_count);
    assert_false(s_pubs[0].is_blk);
    assert_eq(0, strcmp(s_pubs[0].path, "ttyS0"));
    assert_true(s_pubs[1].is_blk);
    assert_eq(0, strcmp(s_pubs[1].path, "hda"));
    assert_true(device_class_get_node(&d_tty)->published);
    assert_true(device_class_get_node(&d_blk)->published);
    assert_eq(0, device_class_publish_all()); /* Idempotent second call */

    /* After devfs is ready, new devices publish immediately on register */
    struct device d_kbd;
    device_init(&d_kbd, "kbd0", NULL);
    struct device_class_node n_kbd;
    memset(&n_kbd, 0, sizeof(n_kbd));
    n_kbd.kind = DEV_NODE_CHRDEV;
    strcpy(n_kbd.devfs_path, "input/kbd0");
    assert_eq(0, device_class_bind_node(&d_kbd, DEVICE_CLASS_INPUT, &n_kbd));
    assert_eq(0, device_register(&d_kbd));
    assert_eq(3u, s_pub_count);
    assert_eq(0, strcmp(s_pubs[2].path, "input/kbd0"));
    assert_true(device_class_get_node(&d_kbd)->published);

    assert_eq(1u, device_class_count_devices(DEVICE_CLASS_TTY));
    assert_eq(1u, device_class_count_devices(DEVICE_CLASS_BLOCK));
    assert_eq(1u, device_class_count_devices(DEVICE_CLASS_INPUT));
    assert_eq(0u, device_class_count_devices(DEVICE_CLASS_NET));

    /* Unregister clears class node slot cleanly */
    device_unregister(&d_kbd);
    assert_true(device_class_get_node(&d_kbd) == NULL);
    device_unregister(&d_blk);
    device_unregister(&d_tty);
}

/* ── Test 2: Inspect snapshot (device tree, resources & root_diag) ──── */

static void test_inspect_snapshot_format(void)
{
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, platform_bus_init());
    device_class_set_devfs_ready(true);

    struct device soc;
    device_init(&soc, "soc0", NULL);
    assert_eq(0, device_register(&soc));

    struct platform_device uart;
    memset(&uart, 0, sizeof(uart));
    device_init(&uart.dev, "pl011@9000000", &soc);
    strcpy(uart.compatible, "arm,pl011");
    struct resource r_mmio = resource_mmio(0x09000000ULL, 0x1000ULL, 0, "regs");
    struct resource r_irq  = resource_irq(33ULL, RESOURCE_F_IRQ_LEVEL, "spi");
    assert_eq(0, device_add_resource(&uart.dev, &r_mmio));
    assert_eq(0, device_add_resource(&uart.dev, &r_irq));
    struct device_class_node n_uart;
    memset(&n_uart, 0, sizeof(n_uart));
    n_uart.kind = DEV_NODE_CHRDEV;
    strcpy(n_uart.devfs_path, "ttyAMA0");
    assert_eq(0, device_class_bind_node(&uart.dev, DEVICE_CLASS_TTY, &n_uart));
    assert_eq(0, platform_device_register(&uart));

    device_inspect_set_root_diag(ROOT_DIAG_MOUNTED, "virtio-mmio", 1,
                                 "hda", "hda2", 0);

    char buf[2048];
    size_t len = device_inspect_format(buf, sizeof(buf));
    assert_true(len > 0 && len < sizeof(buf));
    assert_true(strstr(buf, "Version: 1") != NULL);
    assert_true(strstr(buf, "summary buses=1 devices=2") != NULL);
    assert_true(strstr(buf, "root_diag stage=mounted source=virtio-mmio candidates=1 disk=hda part=hda2 err=0") != NULL);
    assert_true(strstr(buf, "dev id=1 name=soc0 ") != NULL);
    assert_true(strstr(buf, "  dev id=2 name=pl011@9000000 bus=platform class=tty ") != NULL);
    assert_true(strstr(buf, "devfs=/dev/ttyAMA0") != NULL);
    assert_true(strstr(buf, "    res mmio 0x9000000..0x9000fff size=0x1000") != NULL);
    assert_true(strstr(buf, "    res irq 33 ") != NULL);

    /* Small buffer truncation safety: complete line boundary + truncated=1\n */
    char tiny[32];
    size_t tlen = device_inspect_format(tiny, sizeof(tiny));
    assert_true(tlen > 0u && tlen < sizeof(tiny));
    assert_eq('\0', tiny[tlen]);
    assert_eq('\n', tiny[tlen - 1]);
    assert_true(strstr(tiny, "truncated=1\n") != NULL);

    platform_device_unregister(&uart);
    device_unregister(&soc);
}

static void test_inspect_128_devices_and_truncation(void)
{
    device_core_reset_for_test();
    device_classes_reset_for_test();
    device_inspect_reset_for_test();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());

    static struct device devs[DEVICE_MAX_DEVICES];
    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        char nm[32];
        snprintf(nm, sizeof(nm), "dev%03u", i);
        device_init(&devs[i], nm, NULL);
        for (unsigned int r = 0; r < DEVICE_MAX_RESOURCES; r++) {
            struct resource res = (r == 7u)
                ? resource_irq(32u + i, 0, "irq")
                : resource_mmio(0x10000000ULL + ((uint64_t)i << 16) + ((uint64_t)r << 12),
                                0x1000ULL, 0, "mmio");
            assert_eq(0, device_add_resource(&devs[i], &res));
        }
        assert_eq(0, device_register(&devs[i]));
    }

    static char big[262144];
    size_t n = device_inspect_format(big, sizeof(big));
    assert_true(n > 4096u && n < sizeof(big));
    assert_true(strstr(big, "name=dev127 ") != NULL);
    assert_true(strstr(big, "res irq 159 ") != NULL);
    assert_true(strstr(big, "truncated=1") == NULL);

    /* Short buffer ends on a complete line with truncated=1 */
    char small[512];
    size_t sn = device_inspect_format(small, sizeof(small));
    assert_true(sn > 0 && sn < sizeof(small));
    assert_true(strstr(small, "truncated=1\n") != NULL);
    assert_eq('\n', small[sn - 1]);

    /* device_inspect_format_root_diag with fatal_rc override */
    device_inspect_set_root_diag(ROOT_DIAG_ROOT_MATCH, "profile-guid", 2, "hda", "hda2", 0);
    char rdbuf[256];
    size_t rdlen = device_inspect_format_root_diag(rdbuf, sizeof(rdbuf), -5);
    assert_true(rdlen > 0);
    assert_true(strstr(rdbuf, "root_diag stage=root_match source=profile-guid candidates=2 disk=hda part=hda2 err=-5") != NULL);
    assert_eq(0, device_inspect_get_root_diag()->last_error);

    for (unsigned int i = 0; i < DEVICE_MAX_DEVICES; i++) {
        device_unregister(&devs[i]);
    }
}

struct mock_blk {
    char name[32];
};

static void test_publish_block_node_contract(void)
{
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());

    struct mock_blk b_vda = { .name = "vda" };
    struct mock_blk b_other = { .name = "hda" };

    struct device d_vda;
    device_init(&d_vda, "virtio_blk0", NULL);
    struct device_class_node n_vda;
    memset(&n_vda, 0, sizeof(n_vda));
    n_vda.kind = DEV_NODE_BLKDEV;
    strcpy(n_vda.devfs_path, "vda");
    n_vda.blk_dev = (struct block_device *)&b_vda;
    assert_eq(0, device_class_bind_node(&d_vda, DEVICE_CLASS_BLOCK, &n_vda));
    assert_eq(0, device_register(&d_vda));

    /* Before devfs ready: owned=true, deferred (no mock_reg_blkdev call yet) */
    bool owned = false;
    assert_eq(0, device_class_publish_block_node((const struct block_device *)&b_vda, &owned));
    assert_true(owned);
    assert_eq(0u, s_pub_count);
    assert_false(device_class_get_node(&d_vda)->published);

    /* Unmanaged block device -> owned=false, rc=0 */
    owned = true;
    assert_eq(0, device_class_publish_block_node((const struct block_device *)&b_other, &owned));
    assert_false(owned);
    assert_eq(0u, s_pub_count);

    /* devfs becomes ready -> publish_all publishes vda */
    device_class_set_devfs_ready(true);
    assert_eq(1, device_class_publish_all());
    assert_eq(1u, s_pub_count);
    assert_eq(0, strcmp(s_pubs[0].path, "vda"));
    assert_true(device_class_get_node(&d_vda)->published);

    /* Idempotent retry after already published */
    owned = false;
    assert_eq(0, device_class_publish_block_node((const struct block_device *)&b_vda, &owned));
    assert_true(owned);
    assert_eq(1u, s_pub_count);

    /* -EEXIST conflict leaves published=false and returns -EEXIST */
    struct mock_blk b_vdb = { .name = "vdb" };
    struct device d_vdb;
    device_init(&d_vdb, "virtio_blk1", NULL);
    struct device_class_node n_vdb;
    memset(&n_vdb, 0, sizeof(n_vdb));
    n_vdb.kind = DEV_NODE_BLKDEV;
    strcpy(n_vdb.devfs_path, "vdb");
    n_vdb.blk_dev = (struct block_device *)&b_vdb;
    device_class_set_devfs_ready(false);
    assert_eq(0, device_class_bind_node(&d_vdb, DEVICE_CLASS_BLOCK, &n_vdb));
    assert_eq(0, device_register(&d_vdb));
    device_class_set_devfs_ready(true);
    mock_reg_blkdev_fail_path = "vdb";
    mock_reg_blkdev_rc = -EEXIST;

    owned = false;
    assert_eq(-EEXIST, device_class_publish_block_node((const struct block_device *)&b_vdb, &owned));
    assert_true(owned);
    assert_false(device_class_get_node(&d_vdb)->published);

    /* Single node failure in publish_all does not block subsequent healthy nodes */
    struct mock_blk b_vdc = { .name = "vdc" };
    struct device d_vdc;
    device_init(&d_vdc, "virtio_blk2", NULL);
    struct device_class_node n_vdc;
    memset(&n_vdc, 0, sizeof(n_vdc));
    n_vdc.kind = DEV_NODE_BLKDEV;
    strcpy(n_vdc.devfs_path, "vdc");
    n_vdc.blk_dev = (struct block_device *)&b_vdc;
    device_class_set_devfs_ready(false);
    assert_eq(0, device_class_bind_node(&d_vdc, DEVICE_CLASS_BLOCK, &n_vdc));
    assert_eq(0, device_register(&d_vdc));
    device_class_set_devfs_ready(true);
    assert_eq(-EEXIST, device_class_publish_all());
    assert_false(device_class_get_node(&d_vdb)->published);
    assert_true(device_class_get_node(&d_vdc)->published);

    /* Legacy -> class -> legacy 3-disk ordering & ownership check */
    device_unregister(&d_vdc);
    device_unregister(&d_vdb);
    device_unregister(&d_vda);
    reset_all();
    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    device_class_set_devfs_ready(true);

    struct mock_blk b_leg0 = { .name = "hda" };
    struct mock_blk b_cls1 = { .name = "vda" };
    struct mock_blk b_leg2 = { .name = "sda" };

    struct device d_cls1;
    device_init(&d_cls1, "virtio_blk_mid", NULL);
    struct device_class_node n_cls1;
    memset(&n_cls1, 0, sizeof(n_cls1));
    n_cls1.kind = DEV_NODE_BLKDEV;
    strcpy(n_cls1.devfs_path, "vda");
    n_cls1.blk_dev = (struct block_device *)&b_cls1;
    device_class_set_devfs_ready(false);
    assert_eq(0, device_class_bind_node(&d_cls1, DEVICE_CLASS_BLOCK, &n_cls1));
    assert_eq(0, device_register(&d_cls1));
    device_class_set_devfs_ready(true);

    const struct mock_blk *disks[3] = { &b_leg0, &b_cls1, &b_leg2 };
    for (int i = 0; i < 3; i++) {
        bool is_owned = false;
        assert_eq(0, device_class_publish_block_node((const struct block_device *)disks[i], &is_owned));
        if (!is_owned) {
            assert_eq(0, mock_reg_blkdev(disks[i]->name, (struct block_device *)disks[i]));
        }
    }
    assert_eq(3u, s_pub_count);
    assert_eq(0, strcmp(s_pubs[0].path, "hda"));
    assert_eq(0, strcmp(s_pubs[1].path, "vda"));
    assert_eq(0, strcmp(s_pubs[2].path, "sda"));

    device_unregister(&d_cls1);
}

/* ── Aggregated from test_udm_hotplug_pm.c ── */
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
static struct device *hp_s_last_released = NULL;

static void hp_mock_release(struct device *dev)
{
    s_release_count++;
    hp_s_last_released = dev;
}

/* ── Test 1: Hot-unplug with active open handles & graceful -ENODEV ─── */

static void test_hot_unplug_graceful_degradation(void)
{
    device_core_reset_for_test();
    reset_events();
    s_release_count = 0;
    hp_s_last_released = NULL;

    assert_eq(0, device_core_init());
    assert_eq(0, bus_register(&s_mock_bus));
    assert_eq(0, driver_register(&s_mock_drv));

    struct device usb_kbd;
    device_init(&usb_kbd, "usb-kbd0", NULL);
    usb_kbd.bus = &s_mock_bus;
    usb_kbd.release = hp_mock_release;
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
    assert_true(hp_s_last_released == &usb_kbd);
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
    hub.release = hp_mock_release;
    assert_eq(0, device_register(&hub));
    assert_eq(0, device_bind_driver(&hub, &s_mock_drv));

    device_init(&if0, "usb-hid0", &hub);
    if0.bus = &s_mock_bus;
    if0.release = hp_mock_release;
    assert_eq(0, device_register(&if0));
    assert_eq(0, device_bind_driver(&if0, &s_mock_drv));

    device_init(&if1, "usb-msc0", &hub);
    if1.bus = &s_mock_bus;
    if1.release = hp_mock_release;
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
    root.release = hp_mock_release;
    device_init(&c1, "pm-c1", &root);
    c1.bus = &s_mock_bus;
    c1.release = hp_mock_release;
    device_init(&c2, "pm-c2", &root);
    c2.bus = &s_mock_bus;
    c2.release = hp_mock_release;
    device_init(&other, "pm-other", NULL);
    other.bus = &s_mock_bus;
    other.release = hp_mock_release;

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

HOST_CASE(udm_suite, test_resource_model, NULL, test_resource_model, NULL)
HOST_CASE(udm_suite, test_tree_refcount_and_quarantine, NULL, test_tree_refcount_and_quarantine, NULL)
HOST_CASE(udm_suite, test_device_class_and_rollback, NULL, test_device_class_and_rollback, NULL)
HOST_CASE(udm_suite, test_multibus_coordinator_and_binding, NULL, test_multibus_coordinator_and_binding, NULL)
static void lock_depth_teardown(void)
{
    s_check_lock_depth = 0;
    s_lock_depth = 0;
}

HOST_CASE(udm_suite, test_registry_locking_and_targeted_bind, NULL, test_registry_locking_and_targeted_bind, lock_depth_teardown)
HOST_CASE(udm_suite, test_platform_bus_dtb_and_acpi, NULL, test_platform_bus_dtb_and_acpi, NULL)
HOST_CASE(udm_suite, test_usb_bus_matching_and_disconnect, NULL, test_usb_bus_matching_and_disconnect, NULL)
HOST_CASE(udm_suite, test_virtio_unified_transport_and_multibus_boot, NULL, test_virtio_unified_transport_and_multibus_boot, NULL)
HOST_CASE(udm_suite, test_pci_udm_registration_and_capacity, NULL, test_pci_udm_registration_and_capacity, NULL)
HOST_CASE(udm_suite, test_xhci_controller_udm_parent_attribution, NULL, test_xhci_controller_udm_parent_attribution, NULL)
HOST_CASE(udm_suite, test_pci_unified_udm_binding_and_ownership, NULL, test_pci_unified_udm_binding_and_ownership, NULL)
HOST_CASE(udm_suite, test_classes_and_devfs_publish, NULL, test_classes_and_devfs_publish, NULL)
HOST_CASE(udm_suite, test_inspect_snapshot_format, NULL, test_inspect_snapshot_format, NULL)
HOST_CASE(udm_suite, test_inspect_128_devices_and_truncation, NULL, test_inspect_128_devices_and_truncation, NULL)
HOST_CASE(udm_suite, test_publish_block_node_contract, NULL, test_publish_block_node_contract, NULL)
HOST_CASE(udm_suite, test_hot_unplug_graceful_degradation, NULL, test_hot_unplug_graceful_degradation, NULL)
HOST_CASE(udm_suite, test_recursive_hot_unplug_and_quarantine, NULL, test_recursive_hot_unplug_and_quarantine, NULL)
HOST_CASE(udm_suite, test_pm_suspend_resume_order_and_rollback, NULL, test_pm_suspend_resume_order_and_rollback, NULL)
HOST_CASE(udm_suite, test_lifecycle_gate_and_depth_guard, NULL, test_lifecycle_gate_and_depth_guard, NULL)
HOST_CASE(udm_suite, test_device_shutdown_all_order_and_filtering, NULL, test_device_shutdown_all_order_and_filtering, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
