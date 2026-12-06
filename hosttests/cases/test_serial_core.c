/* @os01-test
 * id: test_serial_core
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: pr
 * link: serial-core
 * scenarios: [drivers.serial.core]
 */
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

TEST_LIST_BEGIN
    TEST_ENTRY(test_port_registration_and_capacity),
    TEST_ENTRY(test_tx_crlf_and_legacy_facade),
    TEST_ENTRY(test_rx_drain_tty_ring_and_rearm),
    TEST_ENTRY(test_poll_all_filters_flag_and_ring_overflow),
    TEST_ENTRY(test_ns16550_arch_neutral_ops),
TEST_LIST_END

int main(void)
{
    TEST_SUITE("Serial Core & Arch-Neutral UART");
    RUN_ALL_TESTS();
    return __test_stats.failed ? 1 : 0;
}
