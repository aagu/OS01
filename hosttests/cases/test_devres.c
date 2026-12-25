/* @os01-test
 * id: test_devres
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: devres-lockdep
 * framework: none
 * scenarios: [drivers.udm.devres]
 */
/* hosttests/cases/test_devres.c — OSREF-4 UDM devres unit & real-lockdep suite */
#include "test_framework.h"
#include "udm_sandbox.h"
#include <device/device.h>
#include <device/devres.h>
#include <device/pm.h>
#include <sync/lockdep.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

static void assert_sandbox_clean(void)
{
    struct udm_sandbox_stats st;
    udm_sandbox_get_stats(&st);
    assert_eq(0, (int)st.live_allocs);
    assert_eq(0, (int)st.active_gsi_count);
    assert_eq(0, (int)st.active_msi_count);
    assert_eq(0, (int)st.active_dma_pages);
    assert_eq(0, (int)st.invalid_irq_unreg_count);
    assert_eq(0, (int)st.lockdep_violations);
}

/* ── LIFO order tracking ────────────────────────────────────────────── */

static int s_order_log[32];
static int s_order_len = 0;

static void reset_order_log(void)
{
    s_order_len = 0;
    memset(s_order_log, 0, sizeof(s_order_log));
}

static void record_action(void *data)
{
    int id = (int)(intptr_t)data;
    if (s_order_len < 32) {
        s_order_log[s_order_len++] = id;
    }
}

static int s_irq_hits = 0;
static void dummy_gsi_handler(uint32_t gsi, void *ctx, pt_regs_t *regs)
{
    (void)gsi; (void)ctx; (void)regs;
    s_irq_hits++;
}

/* ── Test 1: devm_kmalloc / devm_kzalloc alignment, zeroing & release ─ */

static int mem_probe(struct device *dev)
{
    uint8_t *a = (uint8_t *)devm_kmalloc(dev, 64);
    uint8_t *b = (uint8_t *)devm_kzalloc(dev, 128);
    if (!a || !b) return -ENOMEM;
    assert_eq(0u, (unsigned)((uintptr_t)a & 7u));
    assert_eq(0u, (unsigned)((uintptr_t)b & 7u));
    for (int i = 0; i < 128; i++) {
        assert_eq(0, (int)b[i]);
    }
    a[0] = 0x5A;
    b[127] = 0xA5;
    assert_eq(2u, (unsigned)devres_count(dev));
    return 0;
}

static void mem_remove(struct device *dev)
{
    /* devres must still be intact during drv->remove() */
    assert_eq(2u, (unsigned)devres_count(dev));
}

TEST_FUNC(test_devm_kmalloc_kzalloc_lifo)
{
    udm_sandbox_reset();

    struct device dev;
    device_init(&dev, "mem0", NULL);
    assert_eq(0, device_register(&dev));

    /* Edge cases: NULL/zero/overflow */
    assert_true(devm_kmalloc(NULL, 16) == NULL);
    assert_true(devm_kmalloc(&dev, 0) == NULL);
    assert_true(devm_kmalloc(&dev, SIZE_MAX) == NULL);
    assert_eq(0u, (unsigned)devres_count(&dev));

    struct device_driver drv = {
        .name = "mem_drv",
        .probe = mem_probe,
        .remove = mem_remove,
    };
    assert_eq(0, device_bind_driver(&dev, &drv));
    assert_eq(2u, (unsigned)devres_count(&dev));

    device_unbind_driver(&dev);
    assert_eq(0u, (unsigned)devres_count(&dev));

    device_unregister(&dev);
    assert_sandbox_clean();
}

/* ── Test 2: Early devm_kfree & invalid pointer safety ──────────────── */

TEST_FUNC(test_devm_kfree_early_and_invalid)
{
    udm_sandbox_reset();
    struct device dev;
    device_init(&dev, "kfree0", NULL);

    void *p1 = devm_kmalloc(&dev, 32);
    void *p2 = devm_kmalloc(&dev, 64);
    void *p3 = devm_kmalloc(&dev, 48);
    assert_true(p1 && p2 && p3);
    assert_eq(3u, (unsigned)devres_count(&dev));

    devm_kfree(&dev, p2);
    assert_eq(2u, (unsigned)devres_count(&dev));

    /* Unknown / NULL / already-freed pointers are safe no-ops */
    int stack_var = 0;
    devm_kfree(&dev, NULL);
    devm_kfree(NULL, p1);
    devm_kfree(&dev, &stack_var);
    assert_eq(2u, (unsigned)devres_count(&dev));

    devres_release_all(&dev);
    assert_eq(0u, (unsigned)devres_count(&dev));
    device_put(&dev);
    assert_sandbox_clean();
}

/* ── Test 3: Actions LIFO order + devm_remove_action + IRQ ──────────── */

TEST_FUNC(test_devm_action_lifo_and_remove)
{
    udm_sandbox_reset();
    reset_order_log();
    s_irq_hits = 0;

    struct device dev;
    device_init(&dev, "act0", NULL);

    assert_eq(0, devm_add_action(&dev, record_action, (void *)(intptr_t)1));
    assert_eq(0, devm_add_action(&dev, record_action, (void *)(intptr_t)2));
    assert_eq(0, devm_request_irq(&dev, 11, dummy_gsi_handler, &dev, "act0-irq"));
    assert_eq(0, devm_add_action(&dev, record_action, (void *)(intptr_t)3));
    assert_eq(0, devm_add_action(&dev, record_action, (void *)(intptr_t)4));
    assert_eq(5u, (unsigned)devres_count(&dev));
    assert_true(udm_sandbox_gsi_is_registered(11));

    /* Remove middle action (id=2) without running it */
    assert_eq(0, devm_remove_action(&dev, record_action, (void *)(intptr_t)2));
    assert_eq(-ENOENT, devm_remove_action(&dev, record_action, (void *)(intptr_t)2));
    assert_eq(4u, (unsigned)devres_count(&dev));

    devres_release_all(&dev);
    assert_eq(0u, (unsigned)devres_count(&dev));
    assert_false(udm_sandbox_gsi_is_registered(11));

    /* Expected LIFO unwind: 4, 3, 1 (2 was removed) */
    assert_eq(3, s_order_len);
    assert_eq(4, s_order_log[0]);
    assert_eq(3, s_order_log[1]);
    assert_eq(1, s_order_log[2]);

    device_put(&dev);
    assert_sandbox_clean();
}

/* ── Test 4: devm_add_action_or_reset on OOM ────────────────────────── */

TEST_FUNC(test_devm_action_or_reset_oom)
{
    udm_sandbox_reset();
    reset_order_log();

    struct device dev;
    device_init(&dev, "oom0", NULL);

    udm_sandbox_fail_kmalloc_after(0);
    int rc = devm_add_action_or_reset(&dev, record_action, (void *)(intptr_t)77);
    udm_sandbox_clear_kmalloc_fail();

    assert_eq(-ENOMEM, rc);
    assert_eq(1, s_order_len);
    assert_eq(77, s_order_log[0]);
    assert_eq(0u, (unsigned)devres_count(&dev));

    device_put(&dev);
    assert_sandbox_clean();
}

/* ── Test 5: Automatic rollback on probe failure (bind & bus_bind) ──── */

static int failing_probe(struct device *dev)
{
    void *m = devm_kzalloc(dev, 96);
    if (!m) return -ENOMEM;
    if (devm_add_action(dev, record_action, (void *)(intptr_t)10) != 0)
        return -ENOMEM;
    if (devm_request_irq(dev, 14, dummy_gsi_handler, dev, "fail-irq") != 0)
        return -EBUSY;
    if (devm_add_action(dev, record_action, (void *)(intptr_t)20) != 0)
        return -ENOMEM;
    return -EIO;
}

TEST_FUNC(test_probe_failure_auto_rollback)
{
    udm_sandbox_reset();
    reset_order_log();

    struct device dev;
    device_init(&dev, "fail0", NULL);
    assert_eq(0, device_register(&dev));

    struct device_driver drv = {
        .name = "fail_drv",
        .probe = failing_probe,
    };
    assert_eq(-EIO, device_bind_driver(&dev, &drv));
    assert_eq((int)DEV_FAILED, (int)dev.state);
    assert_eq(0u, (unsigned)devres_count(&dev));
    assert_false(udm_sandbox_gsi_is_registered(14));
    assert_eq(2, s_order_len);
    assert_eq(20, s_order_log[0]);
    assert_eq(10, s_order_log[1]);

    device_unregister(&dev);
    assert_sandbox_clean();
}

/* ── Test 6: Re-entrant release callback (kfree + remove + add) ─────── */

struct reentrant_ctx {
    struct device *dev;
    void          *early_mem;
    int            nested_ran;
};

static void nested_action(void *data)
{
    struct reentrant_ctx *c = (struct reentrant_ctx *)data;
    c->nested_ran++;
}

static void reentrant_action(void *data)
{
    struct reentrant_ctx *c = (struct reentrant_ctx *)data;
    /* Free an earlier devm_kmalloc, remove an earlier action, and add a new one */
    devm_kfree(c->dev, c->early_mem);
    (void)devm_remove_action(c->dev, record_action, (void *)(intptr_t)99);
    (void)devm_add_action(c->dev, nested_action, c);
}

TEST_FUNC(test_reentrant_release_callback)
{
    udm_sandbox_reset();
    reset_order_log();

    struct device dev;
    device_init(&dev, "reent0", NULL);

    void *m = devm_kzalloc(&dev, 64);
    assert_true(m != NULL);
    assert_eq(0, devm_add_action(&dev, record_action, (void *)(intptr_t)99));
    struct reentrant_ctx ctx = { .dev = &dev, .early_mem = m, .nested_ran = 0 };
    assert_eq(0, devm_add_action(&dev, reentrant_action, &ctx));

    devres_release_all(&dev);
    assert_eq(0u, (unsigned)devres_count(&dev));
    assert_eq(1, ctx.nested_ran);
    assert_eq(0, s_order_len); /* action 99 was removed before it could run */

    device_put(&dev);
    assert_sandbox_clean();
}

/* ── Test 7: Subtree hot-unplug devres teardown + address reuse ─────── */

static int tree_probe(struct device *dev)
{
    int id = (int)(intptr_t)dev->driver_data;
    if (!devm_kzalloc(dev, 40)) return -ENOMEM;
    if (devm_add_action(dev, record_action, (void *)(intptr_t)id) != 0)
        return -ENOMEM;
    if (devm_request_irq(dev, (uint32_t)(20 + id), dummy_gsi_handler, dev, "tree") != 0)
        return -EBUSY;
    return 0;
}

TEST_FUNC(test_hot_unplug_subtree_devres)
{
    udm_sandbox_reset();
    reset_order_log();

    struct device_driver drv = {
        .name = "tree_drv",
        .probe = tree_probe,
    };

    /* Run twice at the same stack addresses to test lockdep_destroy_lock hygiene */
    for (int iter = 0; iter < 2; iter++) {
        reset_order_log();
        struct device parent, child1, child2;
        device_init(&parent, "root0", NULL);
        parent.driver_data = (void *)(intptr_t)1;
        assert_eq(0, device_register(&parent));
        assert_eq(0, device_bind_driver(&parent, &drv));

        device_init(&child1, "child1", &parent);
        child1.driver_data = (void *)(intptr_t)2;
        assert_eq(0, device_register(&child1));
        assert_eq(0, device_bind_driver(&child1, &drv));

        device_init(&child2, "child2", &parent);
        child2.driver_data = (void *)(intptr_t)3;
        assert_eq(0, device_register(&child2));
        assert_eq(0, device_bind_driver(&child2, &drv));

        assert_eq(0, device_hot_unplug(&parent));
        assert_eq(3, s_order_len);
        /* Parent (id=1) must tear down strictly AFTER both children */
        assert_eq(1, s_order_log[2]);
        assert_sandbox_clean();
    }
}

/* ── Test 8: Real CONFIG_KERNEL_LOCKDEP liveness & IRQ context check ── */

static int s_probe_violations = 0;
static void probe_violation_cb(const lockdep_violation_t *v)
{
    (void)v;
    s_probe_violations++;
}

TEST_FUNC(test_lockdep_active_and_irq_safe)
{
    /* Positive liveness self-check: prove lockdep is genuinely active */
    lockdep_reset();
    s_probe_violations = 0;
    lockdep_set_violation_cb(probe_violation_cb);

    spinlock_T la = SPINLOCK_INIT;
    spinlock_T lb = SPINLOCK_INIT;
    spin_init(&la);
    spin_init(&lb);
    spin_lock(&la);
    spin_lock(&lb);
    spin_unlock(&lb);
    spin_unlock(&la);
    assert_eq(0, s_probe_violations);

    spin_lock(&lb);
    spin_lock(&la);
    spin_unlock(&la);
    spin_unlock(&lb);
    assert_eq(1, s_probe_violations);

    /* Now exercise full devres + IRQ firing + hot-unplug with 0 violations */
    udm_sandbox_reset();
    s_irq_hits = 0;

    struct device dev;
    device_init(&dev, "irq0", NULL);
    assert_eq(0, device_register(&dev));
    assert_eq(0, devm_request_irq(&dev, 18, dummy_gsi_handler, &dev, "irq0"));
    assert_eq(0, udm_sandbox_fire_gsi(18));
    assert_eq(1, s_irq_hits);

    assert_eq(0, device_hot_unplug(&dev));
    assert_sandbox_clean();
}


/* ── Suite 9: DEVICE_UNSAFE quarantine-retain semantics & dynamic LIFO ── */

struct quarantine_test_ctx {
    struct device *dev;
    void          *owner;
    int            normal_ran;
    int            retained_ran;
    int            trigger_quarantine;
};

static void q_action_normal(void *data)
{
    struct quarantine_test_ctx *c = (struct quarantine_test_ctx *)data;
    c->normal_ran++;
}

static void q_action_retained(void *data)
{
    struct quarantine_test_ctx *c = (struct quarantine_test_ctx *)data;
    c->retained_ran++;
}

static void q_action_trigger(void *data)
{
    struct quarantine_test_ctx *c = (struct quarantine_test_ctx *)data;
    if (c->trigger_quarantine) {
        device_quarantine(c->dev, c->owner);
    }
}

static void test_devres_quarantine_retain_ptr_and_action(void)
{
    /* 9a: Normal path (!quarantined) releases & frees tagged nodes completely */
    udm_sandbox_reset();
    struct device dev_ok;
    device_init(&dev_ok, "q-ok", NULL);
    assert_eq(0, device_register(&dev_ok));

    void *mem_ok = devm_kzalloc(&dev_ok, 128);
    assert_true(mem_ok != NULL);
    assert_eq(0, devm_quarantine_retain_ptr(&dev_ok, mem_ok));
    assert_eq(-ENOENT, devm_quarantine_retain_ptr(&dev_ok, &dev_ok));
    assert_eq(-EINVAL, devm_quarantine_retain_ptr(NULL, mem_ok));

    struct quarantine_test_ctx ctx_ok = { .dev = &dev_ok, .owner = mem_ok };
    assert_eq(0, devm_add_action(&dev_ok, q_action_retained, &ctx_ok));
    assert_eq(0, devm_quarantine_retain_action(&dev_ok, q_action_retained, &ctx_ok));
    assert_eq(-ENOENT, devm_quarantine_retain_action(&dev_ok, q_action_normal, &ctx_ok));
    assert_eq(0, devm_add_action(&dev_ok, q_action_normal, &ctx_ok));

    devres_release_all(&dev_ok);
    assert_eq(1, ctx_ok.normal_ran);
    assert_eq(1, ctx_ok.retained_ran);
    assert_eq(0u, (unsigned)devres_count(&dev_ok));
    assert_eq(0u, (unsigned)devres_quarantined_count(&dev_ok));
    device_unregister(&dev_ok);
    assert_sandbox_clean();

    /* 9b: Dynamic quarantine mid-LIFO + Lockdep-safe post-device_put reclaim */
    udm_sandbox_reset();
    struct device dev_q;
    device_init(&dev_q, "q-unsafe", NULL);
    assert_eq(0, device_register(&dev_q));

    /* Bottom of stack: tagged ctrl mem + tagged DMA-free action */
    uint32_t *ctrl_mem = (uint32_t *)devm_kzalloc(&dev_q, sizeof(uint32_t) * 16);
    assert_true(ctrl_mem != NULL);
    ctrl_mem[0] = 0xDEADBEEFU;
    assert_eq(0, devm_quarantine_retain_ptr(&dev_q, ctrl_mem));

    struct quarantine_test_ctx ctx_q = {
        .dev = &dev_q,
        .owner = ctrl_mem,
        .trigger_quarantine = 1,
    };
    assert_eq(0, devm_add_action(&dev_q, q_action_retained, &ctx_q));
    assert_eq(0, devm_quarantine_retain_action(&dev_q, q_action_retained, &ctx_q));

    /* Middle of stack: untagged action that triggers device_quarantine() mid-LIFO */
    assert_eq(0, devm_add_action(&dev_q, q_action_trigger, &ctx_q));

    /* Top of stack: untagged normal action & IRQ (MUST still release!) */
    assert_eq(0, devm_request_irq(&dev_q, 24, dummy_gsi_handler, &dev_q, "q-irq"));
    assert_eq(0, devm_add_action(&dev_q, q_action_normal, &ctx_q));

    /* Unregister triggers devres_release_all() -> device_put() (refcount 1->0,
     * destroying devres_lock under CONFIG_KERNEL_LOCKDEP=1!) */
    device_unregister(&dev_q);

    /* Normal action & IRQ released; retained action skipped; ctrl_mem still valid! */
    assert_eq(1, ctx_q.normal_ran);
    assert_eq(0, ctx_q.retained_ran);
    assert_eq(0xDEADBEEFU, ctrl_mem[0]);
    assert_eq(0u, (unsigned)devres_count(&dev_q));
    assert_eq(2u, (unsigned)devres_quarantined_count(&dev_q));

    /* Idempotence check: second release_all does not touch quarantined list */
    devres_release_all(&dev_q);
    assert_eq(2u, (unsigned)devres_quarantined_count(&dev_q));

    struct udm_sandbox_stats st;
    udm_sandbox_get_stats(&st);
    assert_eq(0, (int)st.active_gsi_count);
    assert_eq(2, (int)st.live_allocs); /* ctrl_mem + retained action node */
    assert_eq(0, (int)st.lockdep_violations);

    /* Post-device_put Lockdep-safe teardown reclaim for LSan */
    devres_reclaim_quarantined_for_test(&dev_q);
    assert_eq(0u, (unsigned)devres_quarantined_count(&dev_q));
    assert_sandbox_clean();
}

/* ── Suite 10: Bus-neutral devm_mmio_map / devm_mmio_unmap ────────────── */

static void test_devres_mmio_map_lifo_and_early_unmap(void)
{
    udm_sandbox_reset();
    struct device dev;
    device_init(&dev, "mmio0", NULL);
    assert_eq(0, device_register(&dev));

    void *va1 = NULL;
    void *va2 = NULL;

    /* Invalid arguments */
    assert_eq(-EINVAL, devm_mmio_map(NULL, 0x10000ULL, 0x1000ULL, &va1));
    assert_eq(-EINVAL, devm_mmio_map(&dev, 0x10000ULL, 0ULL, &va1));
    assert_eq(-EINVAL, devm_mmio_map(&dev, 0x10000ULL, 0x1000ULL, NULL));
    assert_eq(-EINVAL, devm_mmio_map(&dev, UINT64_MAX - 0x10ULL, 0x100ULL, &va1));

    /* Two managed MMIO windows */
    assert_eq(0, devm_mmio_map(&dev, 0xFE000000ULL, 0x1000ULL, &va1));
    assert_true(va1 != NULL);
    ((volatile uint32_t *)va1)[0] = 0x12345678U;
    assert_eq(0, devm_mmio_map(&dev, 0xFE002000ULL, 0x2000ULL, &va2));
    assert_true(va2 != NULL);

    struct udm_sandbox_stats st;
    udm_sandbox_get_stats(&st);
    assert_eq(2, (int)st.active_mmio_maps);
    assert_eq(2u, (unsigned)devres_count(&dev));

    /* Early unmap of va1 */
    devm_mmio_unmap(&dev, va1);
    udm_sandbox_get_stats(&st);
    assert_eq(1, (int)st.active_mmio_maps);
    assert_eq(1u, (unsigned)devres_count(&dev));

    /* OOM injection during devm_mmio_map */
    void *va_oom = (void *)0x1;
    udm_sandbox_fail_kmalloc_after(0);
    assert_eq(-ENOMEM, devm_mmio_map(&dev, 0xFE004000ULL, 0x1000ULL, &va_oom));
    assert_true(va_oom == NULL);
    udm_sandbox_clear_kmalloc_fail();

    /* Remaining va2 released automatically on unregister */
    device_unregister(&dev);
    udm_sandbox_get_stats(&st);
    assert_eq(0, (int)st.active_mmio_maps);
    assert_eq(2, (int)st.total_mmio_maps);
    assert_eq(2, (int)st.total_mmio_unmaps);
    assert_sandbox_clean();
}

HOST_CASE(devres, test_devm_kmalloc_kzalloc_lifo, NULL, test_devm_kmalloc_kzalloc_lifo, NULL);
HOST_CASE(devres, test_devm_kfree_early_and_invalid, NULL, test_devm_kfree_early_and_invalid, NULL);
HOST_CASE(devres, test_devm_action_lifo_and_remove, NULL, test_devm_action_lifo_and_remove, NULL);
HOST_CASE(devres, test_devm_action_or_reset_oom, NULL, test_devm_action_or_reset_oom, NULL);
HOST_CASE(devres, test_probe_failure_auto_rollback, NULL, test_probe_failure_auto_rollback, NULL);
HOST_CASE(devres, test_reentrant_release_callback, NULL, test_reentrant_release_callback, NULL);
HOST_CASE(devres, test_hot_unplug_subtree_devres, NULL, test_hot_unplug_subtree_devres, NULL);
HOST_CASE(devres, test_lockdep_active_and_irq_safe, NULL, test_lockdep_active_and_irq_safe, NULL);
HOST_CASE(devres, test_devres_quarantine_retain_ptr_and_action, NULL, test_devres_quarantine_retain_ptr_and_action, NULL);
HOST_CASE(devres, test_devres_mmio_map_lifo_and_early_unmap, NULL, test_devres_mmio_map_lifo_and_early_unmap, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)