/* @os01-test
 * id: test_serial_udm
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: serial-udm
 * scenarios: [drivers.serial.udm]
 */
#include "test_framework.h"
#include <bus/platform/platform.h>
#include <device/class.h>
#include <device/device.h>
#include <device/inspect.h>
#include <device/pm.h>
#include <device/resource.h>
#include <driver/serial.h>
#include <driver/serial_udm.h>
#include <driver/uart.h>
#include <driver/uart_geni.h>
#include <driver/uart_ns16550.h>
#include <driver/uart_pl011.h>
#include <errno.h>
#include <fs/devfs.h>
#include <fs/poll.h>
#include <fs/vfs.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Required OS01_HOST_TEST stubs for UART chip drivers & devfs ─────── */

uint32_t pl011_host_r32(uintptr_t addr)
{
    (void)addr;
    return 0;
}

void pl011_host_w32(uintptr_t addr, uint32_t val)
{
    (void)addr;
    (void)val;
}

uint32_t geni_host_r32(uintptr_t addr)
{
    (void)addr;
    return 0;
}

void geni_host_w32(uintptr_t addr, uint32_t val)
{
    (void)addr;
    (void)val;
}

void *devfs_get_private(vfs_node_t *node)
{
    return node ? node->fs_data : NULL;
}

/* ── Mock devfs publisher capturing chrdev registrations ─────────────── */

struct chrdev_pub {
    char                    path[64];
    void                   *priv;
    const struct devfs_ops *ops;
};

static struct chrdev_pub s_pubs[16];
static unsigned int      s_pub_count = 0;

static int mock_reg_chrdev(const char *path, void *priv, const struct devfs_ops *ops)
{
    if (s_pub_count < 16) {
        strncpy(s_pubs[s_pub_count].path, path, sizeof(s_pubs[s_pub_count].path) - 1);
        s_pubs[s_pub_count].path[sizeof(s_pubs[s_pub_count].path) - 1] = '\0';
        s_pubs[s_pub_count].priv = priv;
        s_pubs[s_pub_count].ops  = ops;
        s_pub_count++;
    }
    return 0;
}

static int mock_reg_blkdev(const char *path, struct block_device *blk)
{
    (void)path;
    (void)blk;
    return 0;
}

static const struct device_class_devfs_hooks s_mock_devfs = {
    .register_chrdev = mock_reg_chrdev,
    .register_blkdev = mock_reg_blkdev,
};

/* ── In-memory NS16550 loopback backend ──────────────────────────────── */

struct loopback_16550 {
    char     tx_buf[128];
    unsigned tx_len;
    char     rx_fifo[64];
    unsigned rx_head;
    unsigned rx_tail;
};

static struct loopback_16550 s_loop;

static uint8_t loop_reg_read(struct uart_port *port, uint32_t reg)
{
    (void)port;
    if (reg == 5) { /* LSR: THRE (bit 5) always ready; DR (bit 0) when rx_head < rx_tail */
        uint8_t lsr = 0x20;
        if (s_loop.rx_head < s_loop.rx_tail)
            lsr |= 0x01;
        return lsr;
    }
    if (reg == 0) { /* RBR */
        if (s_loop.rx_head < s_loop.rx_tail)
            return (uint8_t)s_loop.rx_fifo[s_loop.rx_head++];
        return 0;
    }
    return 0;
}

static void loop_reg_write(struct uart_port *port, uint32_t reg, uint8_t val)
{
    (void)port;
    if (reg == 0 && s_loop.tx_len < sizeof(s_loop.tx_buf)) { /* THR */
        s_loop.tx_buf[s_loop.tx_len++] = (char)val;
    }
}

static struct uart_ns16550_priv s_loop_16550_priv = {
    .reg_read  = loop_reg_read,
    .reg_write = loop_reg_write,
    .io_delay  = NULL,
    .divisor   = 3,
};

static void reset_all(void)
{
    device_core_reset_for_test();
    device_classes_reset_for_test();
    device_inspect_reset_for_test();
    serial_core_test_reset();
    serial_udm_test_reset();
    memset(s_pubs, 0, sizeof(s_pubs));
    s_pub_count = 0;
    memset(&s_loop, 0, sizeof(s_loop));
    device_class_set_devfs_hooks_for_test(&s_mock_devfs);

    assert_eq(0, device_core_init());
    assert_eq(0, device_classes_init());
    assert_eq(0, platform_bus_init());
}

/* ── Test 1: Compatible & ACPI HID matching across all 3 UART chips ──── */

static void test_ns16550_pl011_geni_compat_and_acpi_match(void)
{
    reset_all();
    device_class_set_devfs_ready(true);

    struct uart_port p_ns   = { .name = "com1",  .ops = &uart_ns16550_ops, .priv = &s_loop_16550_priv };
    struct uart_port p_pl   = { .name = "pl011", .ops = &uart_pl011_ops };
    struct uart_port p_geni = { .name = "geni",  .ops = &uart_geni_ops };

    struct serial_udm_device d_ns, d_pl, d_geni;
    memset(&d_ns, 0, sizeof(d_ns));
    memset(&d_pl, 0, sizeof(d_pl));
    memset(&d_geni, 0, sizeof(d_geni));

    struct serial_udm_config c_ns = {
        .device_name = "uart-com1",
        .compatible  = "ns16550a",
        .devfs_name  = "ttyS0",
        .port        = &p_ns,
    };
    struct serial_udm_config c_pl = {
        .device_name = "uart-pl011-0",
        .compatible  = "arm,pl011",
        .devfs_name  = "ttyAMA0",
        .port        = &p_pl,
    };
    struct serial_udm_config c_geni = {
        .device_name = "uart-geni-0",
        .compatible  = "qcom,geni-debug-uart",
        .devfs_name  = "ttyMSM0",
        .port        = &p_geni,
    };

    assert_eq(0, serial_udm_register_port(&d_ns, &c_ns));
    assert_eq(0, serial_udm_register_port(&d_pl, &c_pl));
    assert_eq(0, serial_udm_register_port(&d_geni, &c_geni));

    assert_eq(DEV_BOUND, d_ns.pdev.dev.state);
    assert_eq(DEV_BOUND, d_pl.pdev.dev.state);
    assert_eq(DEV_BOUND, d_geni.pdev.dev.state);
    assert_true(d_ns.pdev.dev.driver != NULL && strcmp(d_ns.pdev.dev.driver->name, "uart-ns16550") == 0);
    assert_true(d_pl.pdev.dev.driver != NULL && strcmp(d_pl.pdev.dev.driver->name, "uart-pl011") == 0);
    assert_true(d_geni.pdev.dev.driver != NULL && strcmp(d_geni.pdev.dev.driver->name, "uart-geni") == 0);
    assert_true(d_ns.pdev.dev.driver_data == &p_ns);
    assert_true(d_pl.pdev.dev.driver_data == &p_pl);
    assert_true(d_geni.pdev.dev.driver_data == &p_geni);
    assert_eq(3u, s_pub_count);

    /* ACPI _HID-only matching (compatible == NULL) */
    reset_all();
    device_class_set_devfs_ready(true);
    memset(&d_ns, 0, sizeof(d_ns));
    memset(&d_pl, 0, sizeof(d_pl));
    memset(&d_geni, 0, sizeof(d_geni));

    struct serial_udm_config a_ns = {
        .device_name = "uart-acpi-com1",
        .acpi_hid    = "PNP0501",
        .devfs_name  = "ttyS0",
        .port        = &p_ns,
    };
    struct serial_udm_config a_pl = {
        .device_name = "uart-acpi-pl011",
        .acpi_hid    = "ARMH0011",
        .devfs_name  = "ttyAMA0",
        .port        = &p_pl,
    };
    struct serial_udm_config a_geni = {
        .device_name = "uart-acpi-geni",
        .acpi_hid    = "QCOM0600",
        .devfs_name  = "ttyMSM0",
        .port        = &p_geni,
    };

    assert_eq(0, serial_udm_register_port(&d_ns, &a_ns));
    assert_eq(0, serial_udm_register_port(&d_pl, &a_pl));
    assert_eq(0, serial_udm_register_port(&d_geni, &a_geni));
    assert_true(strcmp(d_ns.pdev.dev.driver->name, "uart-ns16550") == 0);
    assert_true(strcmp(d_pl.pdev.dev.driver->name, "uart-pl011") == 0);
    assert_true(strcmp(d_geni.pdev.dev.driver->name, "uart-geni") == 0);
}

/* ── Test 2: ops mismatch rejected with DEV_FAILED & -ENODEV ─────────── */

static void test_ops_mismatch_rejected(void)
{
    reset_all();
    device_class_set_devfs_ready(true);

    struct uart_port p_wrong = { .name = "wrong", .ops = &uart_ns16550_ops };
    struct serial_udm_device sdev;
    memset(&sdev, 0, sizeof(sdev));

    struct serial_udm_config cfg = {
        .device_name = "uart-mismatch",
        .compatible  = "arm,pl011",
        .devfs_name  = "ttyAMA0",
        .port        = &p_wrong,
    };

    assert_eq(-ENODEV, serial_udm_register_port(&sdev, &cfg));
    assert_eq(DEV_FAILED, sdev.pdev.dev.state);
    assert_eq(-ENODEV, sdev.pdev.dev.last_error);
    assert_true(sdev.pdev.dev.driver_data == NULL);
    assert_eq(0u, s_pub_count);

    char buf[2048];
    size_t n = device_inspect_format(buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "uart-mismatch") != NULL);
    assert_true(strstr(buf, "state=failed") != NULL);
    assert_true(strstr(buf, "err=-19") != NULL);
}

/* ── Test 3: Resources, /proc/devices inspect, deferred/immediate pub ── */

static void test_resources_inspect_and_deferred_publish(void)
{
    reset_all();

    /* Invalid inputs */
    struct uart_port p_com1 = { .name = "com1", .ops = &uart_ns16550_ops, .priv = &s_loop_16550_priv };
    struct serial_udm_device d_com1;
    memset(&d_com1, 0, sizeof(d_com1));

    struct serial_udm_config bad_cfg = {
        .device_name = "uart-bad",
        .port        = &p_com1,
    };
    assert_eq(-EINVAL, serial_udm_register_port(NULL, &bad_cfg));
    assert_eq(-EINVAL, serial_udm_register_port(&d_com1, NULL));
    assert_eq(-EINVAL, serial_udm_register_port(&d_com1, &bad_cfg));

    /* Register COM1 BEFORE devfs is ready -> deferred publication */
    device_class_set_devfs_ready(false);
    struct serial_udm_config c_com1 = {
        .device_name  = "uart-com1",
        .compatible   = "ns16550a",
        .acpi_hid     = "PNP0501",
        .devfs_name   = "ttyS0",
        .port         = &p_com1,
        .io_kind      = SERIAL_UDM_RES_PIO,
        .io_base      = 0x3f8,
        .io_size      = 8,
        .io_res_name  = "com1-pio",
        .has_irq      = true,
        .irq_num      = 4,
        .irq_flags    = RESOURCE_F_IRQ_LEVEL,
        .irq_res_name = "com1-irq",
    };
    assert_eq(0, serial_udm_register_port(&d_com1, &c_com1));
    assert_eq(0u, s_pub_count);

    /* Publish deferred nodes */
    assert_eq(1, device_class_publish_all());
    assert_eq(1u, s_pub_count);
    assert_true(strcmp(s_pubs[0].path, "ttyS0") == 0);
    assert_true(s_pubs[0].priv == &p_com1);
    assert_true(s_pubs[0].ops != NULL);

    /* Idempotent re-registration does not duplicate publication */
    assert_eq(0, serial_udm_register_port(&d_com1, &c_com1));
    assert_eq(1u, s_pub_count);

    /* Register PL011 AFTER devfs is ready -> immediate publication */
    struct uart_port p_pl011 = { .name = "pl011", .ops = &uart_pl011_ops };
    struct serial_udm_device d_pl011;
    memset(&d_pl011, 0, sizeof(d_pl011));
    struct serial_udm_config c_pl011 = {
        .device_name    = "uart-pl011-0",
        .compatible     = "arm,pl011",
        .acpi_hid       = "ARMH0011",
        .devfs_name     = "ttyAMA0",
        .port           = &p_pl011,
        .io_kind        = SERIAL_UDM_RES_MMIO,
        .io_base        = 0x09000000ULL,
        .io_size        = 0x1000ULL,
        .io_res_name    = "pl011-mmio",
        .has_irq        = true,
        .irq_num        = 33,
        .irq_flags      = RESOURCE_F_IRQ_LEVEL,
        .irq_res_name   = "pl011-irq",
        .platform_flags = PLATFORM_DEV_F_FW_CONFIGURED,
    };
    assert_eq(0, serial_udm_register_port(&d_pl011, &c_pl011));
    assert_eq(2u, s_pub_count);
    assert_true(strcmp(s_pubs[1].path, "ttyAMA0") == 0);
    assert_true(s_pubs[1].priv == &p_pl011);

    /* Verify /proc/devices formatting */
    char buf[4096];
    size_t n = device_inspect_format(buf, sizeof(buf));
    assert_true(n > 0);
    assert_true(strstr(buf, "uart-com1") != NULL);
    assert_true(strstr(buf, "driver=uart-ns16550") != NULL);
    assert_true(strstr(buf, "class=tty") != NULL);
    assert_true(strstr(buf, "devfs=/dev/ttyS0") != NULL);
    assert_true(strstr(buf, "res pio 0x3f8..0x3ff size=0x8") != NULL);
    assert_true(strstr(buf, "res irq 4 flags=0x8 name=com1-irq") != NULL);

    assert_true(strstr(buf, "uart-pl011-0") != NULL);
    assert_true(strstr(buf, "driver=uart-pl011") != NULL);
    assert_true(strstr(buf, "devfs=/dev/ttyAMA0") != NULL);
    assert_true(strstr(buf, "res mmio 0x9000000..0x9000fff size=0x1000") != NULL);
    assert_true(strstr(buf, "res irq 33 flags=0x8 name=pl011-irq") != NULL);
}

/* ── Test 4: Per-port devfs_ops read / write / poll ──────────────────── */

static void test_devfs_ops_read_write_poll(void)
{
    reset_all();
    device_class_set_devfs_ready(true);

    struct uart_port p_com1 = {
        .name  = "com1",
        .ops   = &uart_ns16550_ops,
        .priv  = &s_loop_16550_priv,
        .flags = UART_F_CRLF_ON_LF,
    };
    struct serial_udm_device d_com1;
    memset(&d_com1, 0, sizeof(d_com1));

    struct serial_udm_config c_com1 = {
        .device_name = "uart-com1",
        .compatible  = "ns16550a",
        .devfs_name  = "ttyS0",
        .port        = &p_com1,
    };
    assert_eq(0, serial_udm_register_port(&d_com1, &c_com1));
    assert_eq(1u, s_pub_count);

    const struct devfs_ops *ops = s_pubs[0].ops;
    assert_true(ops != NULL && ops->read != NULL && ops->write != NULL && ops->poll != NULL);

    vfs_node_t node;
    memset(&node, 0, sizeof(node));
    node.fs_data = s_pubs[0].priv;

    /* Write with LF -> CRLF expansion on UART_F_CRLF_ON_LF port */
    assert_eq(3, ops->write(&node, 0, 3, (void *)"hi\n"));
    assert_eq(4u, s_loop.tx_len);
    assert_true(memcmp(s_loop.tx_buf, "hi\n\r", 4) == 0);
    assert_eq(0, ops->write(&node, 0, 0, (void *)"x"));

    /* Poll with empty RX: POLLOUT only */
    assert_eq((uint32_t)POLLOUT, ops->poll(s_pubs[0].priv, POLLIN | POLLOUT, NULL));

    /* Feed RX bytes and drain into serial_core ring */
    s_loop.rx_fifo[0] = 'A';
    s_loop.rx_fifo[1] = 'B';
    s_loop.rx_head = 0;
    s_loop.rx_tail = 2;
    assert_eq(2u, serial_core_rx_drain(&p_com1));
    assert_eq((uint32_t)(POLLIN | POLLOUT), ops->poll(s_pubs[0].priv, POLLIN | POLLOUT, NULL));

    /* Read back via devfs_ops (ring bytes first, then direct HW FIFO byte) */
    char ch = 0;
    assert_eq(0, ops->read(&node, 0, 0, &ch));
    assert_eq(1, ops->read(&node, 0, 1, &ch));
    assert_eq('A', ch);
    assert_eq(1, ops->read(&node, 0, 1, &ch));
    assert_eq('B', ch);

    s_loop.rx_fifo[0] = 'C';
    s_loop.rx_head = 0;
    s_loop.rx_tail = 1;
    assert_eq(1, ops->read(&node, 0, 1, &ch));
    assert_eq('C', ch);
    assert_eq((uint32_t)POLLOUT, ops->poll(s_pubs[0].priv, POLLIN | POLLOUT, NULL));

    /* NULL private_data / NULL priv error handling */
    vfs_node_t empty_node;
    memset(&empty_node, 0, sizeof(empty_node));
    assert_eq(-ENODEV, ops->read(&empty_node, 0, 1, &ch));
    assert_eq(-ENODEV, ops->write(&empty_node, 0, 1, (void *)"z"));
    assert_eq((uint32_t)POLLNVAL, ops->poll(NULL, POLLIN | POLLOUT, NULL));
}

/* ── Test 5: shutdown & remove lifecycle ─────────────────────────────── */

static void test_shutdown_and_remove(void)
{
    reset_all();
    device_class_set_devfs_ready(true);

    struct uart_port p_com1 = {
        .name = "com1",
        .ops  = &uart_ns16550_ops,
        .priv = &s_loop_16550_priv,
    };
    struct serial_udm_device d_com1;
    memset(&d_com1, 0, sizeof(d_com1));

    struct serial_udm_config c_com1 = {
        .device_name = "uart-com1",
        .compatible  = "ns16550a",
        .devfs_name  = "ttyS0",
        .port        = &p_com1,
    };
    assert_eq(0, serial_udm_register_port(&d_com1, &c_com1));
    assert_true(device_find_by_name("uart-com1") == &d_com1.pdev.dev);

    /* device_shutdown_all() keeps serial TX working for reboot/panic diagnostics */
    device_shutdown_all();
    assert_eq(2u, serial_core_write(&p_com1, "ok", 2));
    assert_eq(2u, s_loop.tx_len);
    assert_true(memcmp(s_loop.tx_buf, "ok", 2) == 0);

    /* Unregister invokes remove(), clears driver_data, and releases device slot */
    platform_device_unregister(&d_com1.pdev);
    assert_true(d_com1.pdev.dev.driver_data == NULL);
    assert_true(device_find_by_name("uart-com1") == NULL);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_ns16550_pl011_geni_compat_and_acpi_match),
    TEST_ENTRY(test_ops_mismatch_rejected),
    TEST_ENTRY(test_resources_inspect_and_deferred_publish),
    TEST_ENTRY(test_devfs_ops_read_write_poll),
    TEST_ENTRY(test_shutdown_and_remove),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("Serial UDM Platform Bridge");
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
