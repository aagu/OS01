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

void poll_test_spinlock_acquire(spinlock_T *lock)
{
    (void)lock;
    assert_eq(0, s_lock_depth); /* No recursive spinlock acquisition */
    s_lock_depth++;
}

void poll_test_spinlock_release(spinlock_T *lock)
{
    (void)lock;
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

int main(void)
{
    TEST_SUITE("UDM-1 Core Object, Resource Model & Multi-Bus Coordinator");
    test_resource_model();
    test_tree_refcount_and_quarantine();
    test_device_class_and_rollback();
    test_multibus_coordinator_and_binding();
    test_registry_locking_and_targeted_bind();
    TEST_RESULTS();
}
