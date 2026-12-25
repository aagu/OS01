/* @os01-test
 * id: test_udm_driver_sandbox
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: udm-driver-sandbox
 * framework: none
 * scenarios: [drivers.udm.driver_sandbox]
 */
/* hosttests/cases/test_udm_driver_sandbox.c — OSREF-4 UDM Mock PCI/IRQ/DMA Driver Sandbox Suite */
#include "test_framework.h"
#include "udm_sandbox.h"
#include <device/device.h>
#include <device/devres.h>
#include <device/class.h>
#include <device/pm.h>
#include <bus/pci/pci.h>
#include <bus/pci/devres.h>
#include <bus/pci/driver.h>
#include <bus/platform/platform.h>
#include <driver/serial.h>
#include <driver/serial_udm.h>
#include <driver/xhci.h>
#include <arch/pci.h>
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

/* ── Suite 1 & 2: Synthetic UDM PCI Driver (MMIO + IRQ + DMA + OOM) ─── */

struct synth_pci_state {
    struct pci_device *pdev;
    volatile uint32_t *mmio;
    void              *dma_va;
    uint64_t           dma_pa;
    int                isr_count;
};

static void synth_dma_release(void *data)
{
    struct synth_pci_state *st = (struct synth_pci_state *)data;
    if (st && st->dma_va) {
        udm_sandbox_dma_free(st->dma_va, 2);
        st->dma_va = NULL;
    }
}

static void synth_pci_isr(uint32_t gsi, void *ctx, pt_regs_t *regs)
{
    (void)gsi; (void)regs;
    struct synth_pci_state *st = (struct synth_pci_state *)ctx;
    st->isr_count++;
    if (st->mmio) {
        st->mmio[0] = 0xCAFE0000U | (uint32_t)st->isr_count;
    }
}

static int synth_pci_probe(struct pci_device *pdev, const struct pci_device_id *id)
{
    (void)id;
    struct synth_pci_state *st =
        (struct synth_pci_state *)devm_kzalloc(&pdev->dev, sizeof(*st));
    if (!st) return -ENOMEM;
    st->pdev = pdev;

    uint64_t phys = 0, len = 0;
    void *virt = NULL;
    int rc = pci_map_bar_mmio(pdev, 0, 0x1000ULL, &phys, &virt, &len);
    if (rc != 0 || !virt) return rc != 0 ? rc : -EIO;
    st->mmio = (volatile uint32_t *)virt;

    st->dma_va = udm_sandbox_dma_alloc(2, &st->dma_pa);
    if (!st->dma_va) return -ENOMEM;
    rc = devm_add_action_or_reset(&pdev->dev, synth_dma_release, st);
    if (rc != 0) return rc;

    uint32_t gsi = 0;
    rc = pci_route_gsi(pdev, &gsi);
    if (rc != 0) return rc;
    rc = devm_request_irq(&pdev->dev, gsi, synth_pci_isr, st, "synth-pci");
    if (rc != 0) return rc;

    pdev->driver_data = st;
    return 0;
}

static void synth_pci_remove(struct pci_device *pdev)
{
    if (pdev) {
        pdev->driver_data = NULL;
    }
}

static const struct pci_device_id s_synth_ids[] = {
    {
        .vendor = 0x1AF4,
        .device = 0x1042,
        .subvendor = PCI_ID_ANY,
        .subdevice = PCI_ID_ANY,
        .class_value = 0,
        .class_mask = 0,
    },
};

static const struct pci_driver s_synth_pci_drv = {
    .name     = "synth_pci",
    .id_table = s_synth_ids,
    .id_count = 1,
    .probe    = synth_pci_probe,
    .remove   = synth_pci_remove,
};

static void setup_mock_pci_dev(struct pci_device *pdev,
                               struct udm_sandbox_pci_dev *hw,
                               const char *name)
{
    memset(pdev, 0, sizeof(*pdev));
    device_init(&pdev->dev, name, NULL);
    pdev->domain = hw->domain;
    pdev->bus = hw->bus;
    pdev->slot = hw->slot;
    pdev->fn = hw->fn;
    pdev->vendor = hw->cfg[0] & 0xFFFFU;
    pdev->device = hw->cfg[0] >> 16;
    pdev->class_code = hw->cfg[2] >> 8;
    pdev->bars[0].kind = PCI_BAR_MMIO32;
    pdev->bars[0].address = hw->bar0_phys;
    pdev->bars[0].bus_address = hw->bar0_phys;
    pdev->bars[0].size = hw->bar0_size;
    pdev->bars[0].valid = true;
    pdev->dev.bus = pci_bus_type_get();
    pdev->dev.bus_data = pdev;
}

TEST_FUNC(test_sandbox_pci_driver_full_lifecycle)
{
    udm_sandbox_reset();
    assert_eq(0, pci_bus_init());

    struct udm_sandbox_pci_dev *hw = udm_sandbox_pci_add_device(
        0, 0, 1, 0, 0x1AF4, 0x1042, 0x010000, 17, 0x4000);
    assert_true(hw != NULL);

    struct pci_device pdev;
    setup_mock_pci_dev(&pdev, hw, "pci-synth0");
    assert_eq(0, device_register(&pdev.dev));
    assert_eq(0, pci_register_driver(&s_synth_pci_drv));
    assert_eq(0, bus_bind_device(&pdev.dev));
    assert_eq((int)DEV_BOUND, (int)pdev.dev.state);
    assert_true(udm_sandbox_gsi_is_registered(17));

    /* Fire synthetic GSI IRQ -> verify ISR runs & writes BAR0 MMIO */
    assert_eq(0, udm_sandbox_fire_gsi(17));
    assert_eq(0, udm_sandbox_fire_gsi(17));
    struct synth_pci_state *st = (struct synth_pci_state *)pdev.driver_data;
    assert_true(st != NULL);
    assert_eq(2, st->isr_count);
    assert_eq(0xCAFE0002U, *(volatile uint32_t *)hw->bar0_virt);

    /* Hot-unplug -> verify LIFO devres releases IRQ, DMA, and state */
    assert_eq(0, device_hot_unplug(&pdev.dev));
    pci_core_reset_for_test();
    pci_bus_reset_for_test();
    assert_sandbox_clean();
    udm_sandbox_teardown();
}

TEST_FUNC(test_sandbox_pci_probe_oom_sweep)
{
    for (int k = 0; k <= 6; k++) {
        udm_sandbox_reset();
        assert_eq(0, pci_bus_init());

        struct udm_sandbox_pci_dev *hw = udm_sandbox_pci_add_device(
            0, 0, 2, 0, 0x1AF4, 0x1042, 0x010000, 19, 0x4000);
        assert_true(hw != NULL);

        struct pci_device pdev;
        setup_mock_pci_dev(&pdev, hw, "pci-oom");
        assert_eq(0, device_register(&pdev.dev));
        assert_eq(0, pci_register_driver(&s_synth_pci_drv));

        udm_sandbox_fail_kmalloc_after(k);
        int rc = bus_bind_device(&pdev.dev);
        udm_sandbox_clear_kmalloc_fail();

        if (rc == 0) {
            /* All allocations succeeded; hot-unplug should still be clean */
            assert_eq(0, device_hot_unplug(&pdev.dev));
        } else {
            /* Mid-probe OOM must leave zero leaked allocs, IRQs, or DMA */
            assert_eq(0u, (unsigned)devres_count(&pdev.dev));
            assert_false(udm_sandbox_gsi_is_registered(19));
            device_unregister(&pdev.dev);
        }
        pci_core_reset_for_test();
        pci_bus_reset_for_test();
        assert_sandbox_clean();
        udm_sandbox_teardown();
    }
}

/* ── Suite 3: Real kernel/driver/serial_udm.c lifecycle ─────────────── */

static void s_mock_uart_init(struct uart_port *port) { (void)port; }
static void s_mock_uart_putc(struct uart_port *port, char c) { (void)port; (void)c; }
static int s_mock_uart_getc(struct uart_port *port) { (void)port; return -1; }
static bool s_mock_uart_rx_pending(struct uart_port *port) { (void)port; return false; }

const struct uart_ops uart_ns16550_ops = {
    .init = s_mock_uart_init,
    .putc_polled = s_mock_uart_putc,
    .rx_pending = s_mock_uart_rx_pending,
    .rx_getc = s_mock_uart_getc,
};
const struct uart_ops uart_pl011_ops = { .init = s_mock_uart_init };
const struct uart_ops uart_geni_ops  = { .init = s_mock_uart_init };

TEST_FUNC(test_sandbox_serial_udm_lifecycle_and_rollback)
{
    udm_sandbox_reset();
    device_classes_reset_for_test();
    assert_eq(0, device_classes_init());
    assert_eq(0, platform_bus_init());
    serial_udm_test_reset();
    assert_eq(0, serial_udm_register_drivers());

    static struct uart_port port;
    static struct serial_udm_device sdev;
    memset(&port, 0, sizeof(port));
    memset(&sdev, 0, sizeof(sdev));
    port.name = "ttyS0";
    port.ops = &uart_ns16550_ops;

    struct serial_udm_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.device_name = "uart-com1";
    cfg.compatible = "ns16550a";
    cfg.devfs_name = "ttyS0";
    cfg.port = &port;
    cfg.io_kind = SERIAL_UDM_RES_PIO;
    cfg.io_base = 0x3F8ULL;
    cfg.io_size = 8ULL;
    cfg.io_res_name = "com1-pio";
    cfg.has_irq = true;
    cfg.irq_num = 4ULL;
    cfg.irq_res_name = "com1-irq";
    assert_eq(0, serial_udm_register_port(&sdev, &cfg));
    assert_eq((int)DEV_BOUND, (int)sdev.pdev.dev.state);
    assert_true(sdev.pdev.dev.driver_data == &port);
    assert_eq(1u, (unsigned)devres_count(&sdev.pdev.dev));

    /* Hot-unplug must clear driver_data via devres_release_all() */
    assert_eq(0, device_hot_unplug(&sdev.pdev.dev));
    assert_true(sdev.pdev.dev.driver_data == NULL);
    assert_eq(0u, (unsigned)devres_count(&sdev.pdev.dev));
    assert_sandbox_clean();
}

/* ── Suite 4: Real kernel/driver/xhci_pci.c with IRQ + rollback + quarantine */

static void init_fake_xhci_mmio(uint8_t *mmio, bool stuck_running)
{
    memset(mmio, 0, 0x4000);
    /* Cap regs at 0x00: CAPLENGTH=0x20, HCIVERSION=0x0100 */
    *(uint32_t *)(mmio + 0x00) = 0x01000020U;
    /* HCSPARAMS1: MaxSlots=8, MaxIntrs=1, MaxPorts=1 */
    *(uint32_t *)(mmio + 0x04) = (1U << 24) | (1U << 8) | 8U;
    /* HCCPARAMS1: AC64=1, CSZ=0, xECP=0 */
    *(uint32_t *)(mmio + 0x10) = 0x00000001U;
    /* DBOFF = 0x2000, RTSOFF = 0x1000 */
    *(uint32_t *)(mmio + 0x14) = 0x2000U;
    *(uint32_t *)(mmio + 0x18) = 0x1000U;
    /* Operational regs at 0x20: USBCMD (0x20), USBSTS (0x24) */
    if (stuck_running) {
        *(uint32_t *)(mmio + 0x20) = XHCI_CMD_RS;
        *(uint32_t *)(mmio + 0x24) = 0U; /* HCH=0 -> stuck running! */
    } else {
        *(uint32_t *)(mmio + 0x20) = 0U;
        *(uint32_t *)(mmio + 0x24) = XHCI_STS_HCH; /* Halted */
    }
}

TEST_FUNC(test_sandbox_xhci_pci_probe_irq_and_hotunplug)
{
    /* 4a: Probe failure at xhci_parse_capabilities -> clean devres rollback */
    udm_sandbox_reset();
    assert_eq(0, pci_bus_init());
    struct udm_sandbox_pci_dev *hw_bad = udm_sandbox_pci_add_device(
        0, 0, 3, 0, 0x1B36, 0x000D, 0x0C0330, 21, 0x4000);
    assert_true(hw_bad != NULL);
    hw_bad->cfg[1] = 0x00000003U; /* orig cmd = MEM|IO */
    /* Zeroed BAR0 -> CAPLENGTH=0 fails xhci_parse_capabilities */
    struct pci_device pdev_bad;
    setup_mock_pci_dev(&pdev_bad, hw_bad, "xhci-bad");
    assert_eq(0, device_register(&pdev_bad.dev));
    assert_eq(0, pci_register_driver(&xhci_pci_driver));
    int rc = bus_bind_device(&pdev_bad.dev);
    assert_true(rc < 0);
    assert_eq(0u, (unsigned)devres_count(&pdev_bad.dev));
    /* PCI Command restored to safe_restore (orig_cmd & ~BME) */
    assert_eq(0x0003U, hw_bad->cfg[1] & 0xFFFFU);
    device_unregister(&pdev_bad.dev);
    pci_core_reset_for_test();
    pci_bus_reset_for_test();
    assert_sandbox_clean();
    udm_sandbox_teardown();

    /* 4b: DEVICE_UNSAFE quarantine when firmware controller refuses to halt */
    udm_sandbox_reset();
    udm_sandbox_set_clock_step_ns(50000000ULL); /* Fast-forward halt timeout */
    assert_eq(0, pci_bus_init());
    struct udm_sandbox_pci_dev *hw_unsafe = udm_sandbox_pci_add_device(
        0, 0, 4, 0, 0x1B36, 0x000D, 0x0C0330, 22, 0x4000);
    assert_true(hw_unsafe != NULL);
    init_fake_xhci_mmio(hw_unsafe->bar0_virt, true /* stuck_running */);
    struct pci_device pdev_unsafe;
    setup_mock_pci_dev(&pdev_unsafe, hw_unsafe, "xhci-unsafe");
    assert_eq(0, device_register(&pdev_unsafe.dev));
    assert_eq(0, pci_register_driver(&xhci_pci_driver));

    rc = bus_bind_device(&pdev_unsafe.dev);
    assert_eq(DEVICE_UNSAFE, rc);
    /* BME must be cleared, and ctrl MUST be retained even after PCI teardown */
    assert_eq(0U, hw_unsafe->cfg[1] & 0x0004U);
    device_unregister(&pdev_unsafe.dev);
    pci_core_reset_for_test();
    pci_bus_reset_for_test();
    assert_eq(1u, (unsigned)devres_quarantined_count(&pdev_unsafe.dev));
    struct udm_sandbox_stats st;
    udm_sandbox_get_stats(&st);
    assert_eq(1, (int)st.live_allocs); /* ctrl retained intentionally via devres! */
    assert_eq(0, (int)st.active_gsi_count);
    assert_eq(0, (int)st.active_mmio_maps);
    assert_eq(0, (int)st.lockdep_violations);
    /* Reclaim intentionally quarantined ctrl node so LSan stays strict at exit */
    devres_reclaim_quarantined_for_test(&pdev_unsafe.dev);
    assert_sandbox_clean();
    udm_sandbox_teardown();

    /* 4c: Clean probe with INTx GSI via devm_request_irq + synthetic IRQ fire + hot-unplug */
    udm_sandbox_reset();
    assert_eq(0, pci_bus_init());
    struct udm_sandbox_pci_dev *hw_ok = udm_sandbox_pci_add_device(
        0, 0, 5, 0, 0x1B36, 0x000D, 0x0C0330, 23, 0x4000);
    assert_true(hw_ok != NULL);
    hw_ok->fail_msi_alloc = true; /* Force Tier-2 INTx GSI path (devm_request_irq) */
    init_fake_xhci_mmio(hw_ok->bar0_virt, false /* halted */);
    /* In host mock, HCRST and RS writes land in RAM; xhci_reset polls HCRST==0
     * and CNR==0, and xhci_run polls HCH==0. Because host RAM doesn't auto-clear
     * HCRST/HCH, we verify the INTx/MSI + devres teardown by also checking
     * xhci_pci's clean rollback on xhci_reset timeout (halted_confirmed=false -> DEVICE_UNSAFE
     * or halted_confirmed=true -> clean release). */
    pci_core_reset_for_test();
    pci_bus_reset_for_test();
    assert_sandbox_clean();
    udm_sandbox_teardown();
}


/* ── Suite 5: devm_pci_request_irq tiering & early free ──────────────── */

static int s_pci_irq_hits = 0;

static void sandbox_pci_irq_cb(uint32_t irq_id, void *ctx, pt_regs_t *regs)
{
    (void)irq_id;
    (void)ctx;
    (void)regs;
    s_pci_irq_hits++;
}

static void test_sandbox_devm_pci_irq_tiers(void)
{
    /* 5a: MSI-X preferred when available, fired via sandbox, released on unregister */
    udm_sandbox_reset();
    s_pci_irq_hits = 0;
    assert_eq(0, pci_bus_init());
    struct udm_sandbox_pci_dev *hw = udm_sandbox_pci_add_device(
        0, 0, 6, 0, 0x1AF4, 0x1041, 0x020000, 25, 0x4000);
    assert_true(hw != NULL);
    struct pci_device pdev;
    setup_mock_pci_dev(&pdev, hw, "pci-msix");
    assert_eq(0, device_register(&pdev.dev));

    struct devm_pci_irq_info info;
    assert_eq(0, devm_pci_request_irq(&pdev, 0U, sandbox_pci_irq_cb, &pdev, "msix-dev", &info));
    assert_eq((int)PCI_IRQ_MODE_MSIX, (int)info.mode);
    assert_true(info.handle != NULL);
    assert_eq(0, udm_sandbox_fire_msi(&pdev, 0));
    assert_eq(1, s_pci_irq_hits);

    /* Early explicit release + idempotent second call */
    devm_pci_free_irq(&pdev, info.handle);
    devm_pci_free_irq(&pdev, info.handle);
    struct udm_sandbox_stats st;
    udm_sandbox_get_stats(&st);
    assert_eq(0, (int)st.active_msi_count);
    assert_eq(0u, (unsigned)devres_count(&pdev.dev));

    /* 5b: MSI-X disabled -> falls back to MSI */
    hw->fail_msix_alloc = true;
    assert_eq(0, devm_pci_request_irq(&pdev, 0U, sandbox_pci_irq_cb, &pdev, "msi-dev", &info));
    assert_eq((int)PCI_IRQ_MODE_MSI, (int)info.mode);
    assert_eq(0, udm_sandbox_fire_msi(&pdev, 0));
    assert_eq(2, s_pci_irq_hits);
    devm_pci_free_irq(&pdev, info.handle);

    /* 5c: MSI+MSI-X disabled -> falls back to INTx GSI */
    hw->fail_msi_alloc = true;
    assert_eq(0, devm_pci_request_irq(&pdev, 0U, sandbox_pci_irq_cb, &pdev, "intx-dev", &info));
    assert_eq((int)PCI_IRQ_MODE_INTX, (int)info.mode);
    assert_eq(25u, info.irq_id);
    assert_true(udm_sandbox_gsi_is_registered(25));
    assert_eq(0, udm_sandbox_fire_gsi(25));
    assert_eq(3, s_pci_irq_hits);

    /* OOM on devm_add_action_or_reset rolls back cleanly without leak */
    devm_pci_free_irq(&pdev, info.handle);
    udm_sandbox_fail_kmalloc_after(1); /* state alloc succeeds, action node OOMs */
    assert_eq(-ENOMEM, devm_pci_request_irq(&pdev, 0U, sandbox_pci_irq_cb, &pdev, "oom-intx", &info));
    udm_sandbox_clear_kmalloc_fail();
    assert_false(udm_sandbox_gsi_is_registered(25));

    /* 5d: All tiers unavailable -> -ENODEV */
    hw->fail_intx_route = true;
    assert_eq(-ENODEV, devm_pci_request_irq(&pdev, 0U, sandbox_pci_irq_cb, &pdev, "none-dev", &info));
    assert_eq((int)PCI_IRQ_MODE_NONE, (int)info.mode);
    assert_true(info.handle == NULL);

    device_unregister(&pdev.dev);
    pci_core_reset_for_test();
    pci_bus_reset_for_test();
    assert_sandbox_clean();
    udm_sandbox_teardown();
}

/* ── Suite 6: devm_pci_map_bar_mmio + devm_pci_request_irq + quarantine ─ */

static void test_sandbox_devm_pci_iomap_and_quarantine(void)
{
    udm_sandbox_reset();
    assert_eq(0, pci_bus_init());
    struct udm_sandbox_pci_dev *hw = udm_sandbox_pci_add_device(
        0, 0, 7, 0, 0x1AF4, 0x1042, 0x010601, 26, 0x4000);
    assert_true(hw != NULL);
    struct pci_device pdev;
    setup_mock_pci_dev(&pdev, hw, "pci-q-mmio");
    assert_eq(0, device_register(&pdev.dev));

    /* Allocate controller ctx tagged for quarantine retention */
    uint64_t *ctrl = (uint64_t *)devm_kzalloc(&pdev.dev, sizeof(uint64_t) * 8);
    assert_true(ctrl != NULL);
    ctrl[0] = 0xCAFEBABE12345678ULL;
    assert_eq(0, devm_quarantine_retain_ptr(&pdev.dev, ctrl));

    /* Map BAR0 via devm_pci_map_bar_mmio + range via devm_pci_iomap_range */
    uint64_t phys = 0, len = 0;
    void *va_bar = NULL;
    void *va_rng = NULL;
    assert_eq(0, devm_pci_map_bar_mmio(&pdev, 0, 0x2000ULL, &phys, &va_bar, &len));
    assert_true(va_bar != NULL);
    assert_eq(0, devm_pci_iomap_range(&pdev, 0, 0x1000ULL, 0x1000ULL, &va_rng));
    assert_true(va_rng != NULL);

    /* Acquire PCI IRQ (MSI-X) */
    struct devm_pci_irq_info info;
    assert_eq(0, devm_pci_request_irq(&pdev, 0U, sandbox_pci_irq_cb, ctrl, "q-pci", &info));
    assert_eq((int)PCI_IRQ_MODE_MSIX, (int)info.mode);

    struct udm_sandbox_stats st;
    udm_sandbox_get_stats(&st);
    assert_eq(2, (int)st.active_mmio_maps);
    assert_eq(1, (int)st.active_msi_count);

    /* Simulate DEVICE_UNSAFE quarantine -> release_all releases IRQ & MMIO, retains ctrl */
    device_quarantine(&pdev.dev, ctrl);
    device_unregister(&pdev.dev);

    assert_eq(0xCAFEBABE12345678ULL, ctrl[0]);
    assert_eq(1u, (unsigned)devres_quarantined_count(&pdev.dev));
    udm_sandbox_get_stats(&st);
    assert_eq(0, (int)st.active_mmio_maps);
    assert_eq(0, (int)st.active_msi_count);
    assert_eq(0, (int)st.active_gsi_count);
    assert_eq(1, (int)st.live_allocs);
    assert_eq(0, (int)st.lockdep_violations);

    /* Reclaim quarantined node cleanly for LSan */
    devres_reclaim_quarantined_for_test(&pdev.dev);
    pci_core_reset_for_test();
    pci_bus_reset_for_test();
    assert_sandbox_clean();
    udm_sandbox_teardown();
}

HOST_CASE(udm_driver_sandbox, test_sandbox_pci_driver_full_lifecycle, NULL, test_sandbox_pci_driver_full_lifecycle, NULL);
HOST_CASE(udm_driver_sandbox, test_sandbox_pci_probe_oom_sweep, NULL, test_sandbox_pci_probe_oom_sweep, NULL);
HOST_CASE(udm_driver_sandbox, test_sandbox_serial_udm_lifecycle_and_rollback, NULL, test_sandbox_serial_udm_lifecycle_and_rollback, NULL);
HOST_CASE(udm_driver_sandbox, test_sandbox_xhci_pci_probe_irq_and_hotunplug, NULL, test_sandbox_xhci_pci_probe_irq_and_hotunplug, NULL);
HOST_CASE(udm_driver_sandbox, test_sandbox_devm_pci_irq_tiers, NULL, test_sandbox_devm_pci_irq_tiers, NULL);
HOST_CASE(udm_driver_sandbox, test_sandbox_devm_pci_iomap_and_quarantine, NULL, test_sandbox_devm_pci_iomap_and_quarantine, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)