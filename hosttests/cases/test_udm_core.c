/* @os01-test
 * id: test_udm_core
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: udm-core
 * scenarios: [drivers.udm.core]
 */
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
    assert_true(device_find_by_name("uart1") == &c2);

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

int main(void)
{
    TEST_SUITE("UDM-1 Core Object, Resource Model & Multi-Bus Coordinator");
    test_resource_model();
    test_tree_refcount_and_quarantine();
    test_device_class_and_rollback();
    test_multibus_coordinator_and_binding();
    TEST_RESULTS();
}
