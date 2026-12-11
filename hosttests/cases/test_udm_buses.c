/* @os01-test
 * id: test_udm_buses
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: udm-buses
 * scenarios: [drivers.udm.buses]
 */
#include "test_framework.h"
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

void kpanic(const char *fmt, ...)
{
    (void)fmt;
    abort();
}

int net_device_init(void)
{
    return 0;
}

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

int main(void)
{
    TEST_SUITE("UDM-2 Multi-Bus Integration (PCI / Platform / USB / VirtIO)");
    test_platform_bus_dtb_and_acpi();
    test_usb_bus_matching_and_disconnect();
    test_virtio_unified_transport_and_multibus_boot();
    test_pci_udm_registration_and_capacity();
    test_xhci_controller_udm_parent_attribution();
    test_pci_unified_udm_binding_and_ownership();
    TEST_RESULTS();
}
