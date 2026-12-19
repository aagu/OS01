/* @os01-test
 * id: test_serial_suite
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: serial-suite
 * scenarios: [drivers.serial.core, drivers.serial.udm]
 */
/* ── Aggregated from test_serial_core.c ── */
#include "test_framework.h"
#include <driver/uart.h>
#include <driver/uart_ns16550.h>
#include <driver/serial.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── Mock TTY input sink ─────────────────────────────────────────────── */
static char g_tty_buf[512];
static unsigned g_tty_len;
static struct tty_struct *g_fake_tty = (struct tty_struct *)0x2000;

void tty_push_input(struct tty_struct *tty, char c)
{
    if (tty == g_fake_tty && g_tty_len < sizeof(g_tty_buf))
        g_tty_buf[g_tty_len++] = c;
}

/* ── Mock generic UART backend ───────────────────────────────────────── */
struct mock_uart {
    char tx_buf[128];
    unsigned tx_len;
    char rx_fifo[512];
    unsigned rx_head;
    unsigned rx_tail;
    unsigned rearm_calls;
    unsigned init_calls;
};

static void mock_init(struct uart_port *port)
{
    struct mock_uart *m = (struct mock_uart *)port->priv;
    m->init_calls++;
}

static void mock_putc(struct uart_port *port, char c)
{
    struct mock_uart *m = (struct mock_uart *)port->priv;
    if (m->tx_len < sizeof(m->tx_buf))
        m->tx_buf[m->tx_len++] = c;
}

static bool mock_rx_pending(struct uart_port *port)
{
    struct mock_uart *m = (struct mock_uart *)port->priv;
    return m->rx_head < m->rx_tail;
}

static int mock_rx_getc(struct uart_port *port)
{
    struct mock_uart *m = (struct mock_uart *)port->priv;
    if (m->rx_head >= m->rx_tail)
        return -EAGAIN;
    return (int)(uint8_t)m->rx_fifo[m->rx_head++];
}

static void mock_rx_rearm(struct uart_port *port)
{
    struct mock_uart *m = (struct mock_uart *)port->priv;
    m->rearm_calls++;
}

static const struct uart_ops mock_ops = {
    .init        = mock_init,
    .putc_polled = mock_putc,
    .rx_pending  = mock_rx_pending,
    .rx_getc     = mock_rx_getc,
    .rx_rearm    = mock_rx_rearm,
};

static void mock_push_rx(struct mock_uart *m, const char *s, unsigned n)
{
    for (unsigned i = 0; i < n && m->rx_tail < sizeof(m->rx_fifo); ++i)
        m->rx_fifo[m->rx_tail++] = s[i];
}

static void reset_test_state(void)
{
    serial_core_test_reset();
    memset(g_tty_buf, 0, sizeof(g_tty_buf));
    g_tty_len = 0;
}

/* ── Tests ───────────────────────────────────────────────────────────── */

static void test_port_registration_and_capacity(void)
{
    reset_test_state();
    struct uart_port ports[SERIAL_MAX_PORTS + 1];
    struct mock_uart mocks[SERIAL_MAX_PORTS + 1];
    memset(mocks, 0, sizeof(mocks));

    /* NULL / missing ops rejected */
    assert_eq(-EINVAL, serial_core_register_port(NULL));
    serial_core_port_init(&ports[0], "bad", NULL, NULL);
    assert_eq(-EINVAL, serial_core_register_port(&ports[0]));

    for (unsigned i = 0; i < SERIAL_MAX_PORTS; ++i) {
        serial_core_port_init(&ports[i], "mock", &mock_ops, &mocks[i]);
        assert_eq(0, serial_core_register_port(&ports[i]));
    }
    assert_eq(SERIAL_MAX_PORTS, serial_core_port_count());

    /* Duplicate registration is idempotent */
    assert_eq(0, serial_core_register_port(&ports[0]));
    assert_eq(SERIAL_MAX_PORTS, serial_core_port_count());

    /* Exceeding SERIAL_MAX_PORTS fails cleanly */
    serial_core_port_init(&ports[SERIAL_MAX_PORTS], "extra", &mock_ops, &mocks[SERIAL_MAX_PORTS]);
    assert_eq(-ENOSPC, serial_core_register_port(&ports[SERIAL_MAX_PORTS]));
    assert_eq(NULL, serial_core_get_port(SERIAL_MAX_PORTS));
}

static void test_tx_crlf_and_legacy_facade(void)
{
    reset_test_state();
    struct uart_port port;
    struct mock_uart mock;
    memset(&mock, 0, sizeof(mock));

    serial_core_port_init(&port, "con0", &mock_ops, &mock);
    port.flags = UART_F_CRLF_ON_LF;
    assert_eq(0, serial_core_register_port(&port));
    serial_core_set_console_port(&port);

    write_serial('A');
    write_serial_unlocked('\n');
    assert_eq(3U, mock.tx_len);
    assert_eq('A', mock.tx_buf[0]);
    assert_eq('\n', mock.tx_buf[1]);
    assert_eq('\r', mock.tx_buf[2]);

    /* Non-CRLF port emits raw '\n' */
    mock.tx_len = 0;
    port.flags &= ~UART_F_CRLF_ON_LF;
    assert_eq(2U, (unsigned)serial_core_write(&port, "X\n", 2U));
    assert_eq(2U, mock.tx_len);
    assert_eq('X', mock.tx_buf[0]);
    assert_eq('\n', mock.tx_buf[1]);

    /* Raw TX bypasses UART_F_CRLF_ON_LF (for TTY OPOST|ONLCR & binary mode) */
    mock.tx_len = 0;
    port.flags |= UART_F_CRLF_ON_LF;
    serial_core_putc_raw(&port, '\n');
    assert_eq(2U, (unsigned)serial_core_write_raw(&port, "R\n", 2U));
    assert_eq(3U, mock.tx_len);
    assert_eq('\n', mock.tx_buf[0]);
    assert_eq('R', mock.tx_buf[1]);
    assert_eq('\n', mock.tx_buf[2]);
}

static void test_rx_drain_tty_ring_and_rearm(void)
{
    reset_test_state();
    struct uart_port port;
    struct mock_uart mock;
    memset(&mock, 0, sizeof(mock));

    serial_core_port_init(&port, "con0", &mock_ops, &mock);
    assert_eq(0, serial_core_register_port(&port));
    serial_core_set_console_port(&port);
    serial_set_tty(g_fake_tty);

    mock_push_rx(&mock, "hi!", 3U);
    assert_true(serial_received());

    size_t n = serial_core_rx_drain(&port);
    assert_eq(3U, (unsigned)n);
    assert_eq(1U, mock.rearm_calls);

    /* Forwarded to TTY */
    assert_eq(3U, g_tty_len);
    assert_eq(0, memcmp(g_tty_buf, "hi!", 3U));

    /* Also buffered in rx_ring for /dev/serial read_serial() */
    assert_true(serial_received());
    assert_eq('h', read_serial());
    assert_eq('i', read_serial());
    assert_eq('!', read_serial());
    assert_false(serial_received());
}

static void test_poll_all_filters_flag_and_ring_overflow(void)
{
    reset_test_state();
    struct uart_port p_polled, p_irq;
    struct mock_uart m_polled, m_irq;
    memset(&m_polled, 0, sizeof(m_polled));
    memset(&m_irq, 0, sizeof(m_irq));

    serial_core_port_init(&p_polled, "p0", &mock_ops, &m_polled);
    serial_core_port_init(&p_irq,    "p1", &mock_ops, &m_irq);
    serial_core_set_poll_needed(&p_polled, true);
    serial_core_set_poll_needed(&p_irq, false);

    assert_eq(0, serial_core_register_port(&p_polled));
    assert_eq(0, serial_core_register_port(&p_irq));

    /* Push more bytes than UART_RX_RING_SIZE - 1 to verify bounded drop */
    char burst[300];
    for (unsigned i = 0; i < sizeof(burst); ++i)
        burst[i] = (char)('a' + (i % 26U));
    mock_push_rx(&m_polled, burst, sizeof(burst));
    mock_push_rx(&m_irq, "Z", 1U);

    serial_core_poll_all();

    /* p_polled was drained; p_irq was NOT touched by poll_all */
    assert_eq(sizeof(burst), m_polled.rx_head);
    assert_eq(1U, m_polled.rearm_calls);
    assert_eq(0U, m_irq.rx_head);
    assert_eq(0U, m_irq.rearm_calls);

    /* Exactly UART_RX_RING_SIZE - 1 bytes retained in ring */
    unsigned retained = 0;
    while (serial_core_read_byte(&p_polled, false) >= 0)
        retained++;
    assert_eq(UART_RX_RING_SIZE - 1U, retained);
}

/* ── 16550A arch-neutral chip driver test ────────────────────────────── */
struct fake_16550 {
    uint8_t regs[8];
    uint8_t dll;
    uint8_t dlh;
    char tx_out[16];
    unsigned tx_n;
    unsigned delay_calls;
};

static uint8_t fake_ns_read(struct uart_port *port, uint32_t reg)
{
    struct fake_16550 *f = (struct fake_16550 *)port->mmio_base;
    if (reg == 0U) {
        f->regs[5] &= ~0x01U; /* clear DR on read */
        return f->regs[0];
    }
    return f->regs[reg & 7U];
}

static void fake_ns_write(struct uart_port *port, uint32_t reg, uint8_t val)
{
    struct fake_16550 *f = (struct fake_16550 *)port->mmio_base;
    bool dlab = (f->regs[3] & 0x80U) != 0U;
    if (dlab && reg == 0U) { f->dll = val; return; }
    if (dlab && reg == 1U) { f->dlh = val; return; }
    f->regs[reg & 7U] = val;
    if (!dlab && reg == 0U && f->tx_n < sizeof(f->tx_out))
        f->tx_out[f->tx_n++] = (char)val;
}

static void fake_ns_delay(struct uart_port *port)
{
    struct fake_16550 *f = (struct fake_16550 *)port->mmio_base;
    f->delay_calls++;
}

static void test_ns16550_arch_neutral_ops(void)
{
    reset_test_state();
    struct fake_16550 hw;
    memset(&hw, 0, sizeof(hw));
    hw.regs[5] = 0x20U; /* THRE set */

    struct uart_ns16550_priv priv = {
        .reg_read  = fake_ns_read,
        .reg_write = fake_ns_write,
        .io_delay  = fake_ns_delay,
        .divisor   = 3U,
    };
    struct uart_port port;
    serial_core_port_init(&port, "ns0", &uart_ns16550_ops, &priv);
    port.mmio_base = &hw;

    port.ops->init(&port);
    assert_eq(3U, hw.dll);
    assert_eq(0U, hw.dlh);
    assert_eq(0x03U, hw.regs[3]); /* 8N1 */
    assert_eq(0xC7U, hw.regs[2]); /* FIFO */
    assert_eq(0x0BU, hw.regs[4]); /* MCR */
    assert_eq(0x00U, hw.regs[1]); /* IER masked at init */

    assert_eq(0, port.ops->irq_rx_enable(&port, 0U));
    assert_eq(0x01U, hw.regs[1]);

    port.ops->putc_polled(&port, 'K');
    assert_eq(1U, hw.tx_n);
    assert_eq('K', hw.tx_out[0]);

    hw.regs[0] = 'Q';
    hw.regs[5] |= 0x01U; /* DR set */
    assert_true(port.ops->rx_pending(&port));
    assert_eq('Q', port.ops->rx_getc(&port));
    assert_eq(1U, hw.delay_calls);
    assert_false(port.ops->rx_pending(&port));

    assert_eq(0, port.ops->irq_rx_mask(&port));
    assert_eq(0x00U, hw.regs[1]);
}

/* ── Aggregated from test_serial_udm.c ── */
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

HOST_CASE(serial_suite, test_port_registration_and_capacity, NULL, test_port_registration_and_capacity, NULL)
HOST_CASE(serial_suite, test_tx_crlf_and_legacy_facade, NULL, test_tx_crlf_and_legacy_facade, NULL)
HOST_CASE(serial_suite, test_rx_drain_tty_ring_and_rearm, NULL, test_rx_drain_tty_ring_and_rearm, NULL)
HOST_CASE(serial_suite, test_poll_all_filters_flag_and_ring_overflow, NULL, test_poll_all_filters_flag_and_ring_overflow, NULL)
HOST_CASE(serial_suite, test_ns16550_arch_neutral_ops, NULL, test_ns16550_arch_neutral_ops, NULL)
HOST_CASE(serial_suite, test_ns16550_pl011_geni_compat_and_acpi_match, NULL, test_ns16550_pl011_geni_compat_and_acpi_match, NULL)
HOST_CASE(serial_suite, test_ops_mismatch_rejected, NULL, test_ops_mismatch_rejected, NULL)
HOST_CASE(serial_suite, test_resources_inspect_and_deferred_publish, NULL, test_resources_inspect_and_deferred_publish, NULL)
HOST_CASE(serial_suite, test_devfs_ops_read_write_poll, NULL, test_devfs_ops_read_write_poll, NULL)
HOST_CASE(serial_suite, test_shutdown_and_remove, NULL, test_shutdown_and_remove, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
