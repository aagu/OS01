/* kernel/driver/uart_ns16550.c — Arch-neutral 16550A UART chip driver.
 *
 * Register I/O (PIO on x86_64 or MMIO on ARM/RISC-V/PCIe) is injected via
 * struct uart_ns16550_priv callbacks so this TU stays 100% arch-neutral.
 */
#include <driver/uart_ns16550.h>
#include <arch/cpu.h>
#include <errno.h>

#define NS16550_REG_RBR_THR  0U  /* Receiver Buffer / Transmitter Holding (DLAB=0) */
#define NS16550_REG_DLL      0U  /* Divisor Latch Low (DLAB=1) */
#define NS16550_REG_IER      1U  /* Interrupt Enable (DLAB=0) */
#define NS16550_REG_DLH      1U  /* Divisor Latch High (DLAB=1) */
#define NS16550_REG_FCR      2U  /* FIFO Control */
#define NS16550_REG_LCR      3U  /* Line Control */
#define NS16550_REG_MCR      4U  /* Modem Control */
#define NS16550_REG_LSR      5U  /* Line Status */

#define NS16550_LSR_DR       0x01U /* Data Ready */
#define NS16550_LSR_THRE     0x20U /* Transmitter Holding Register Empty */

static inline const struct uart_ns16550_priv *ns_priv(const struct uart_port *port)
{
    return port ? (const struct uart_ns16550_priv *)port->priv : NULL;
}

static void ns16550_init(struct uart_port *port)
{
    const struct uart_ns16550_priv *p = ns_priv(port);
    if (!p || !p->reg_write)
        return;

    uint16_t div = p->divisor ? p->divisor : 3U; /* default 38400 baud */

    p->reg_write(port, NS16550_REG_IER, 0x00U); /* Disable all interrupts */
    if ((port->flags & UART_F_FW_CONFIGURED) == 0U) {
        p->reg_write(port, NS16550_REG_LCR, 0x80U); /* Enable DLAB */
        p->reg_write(port, NS16550_REG_DLL, (uint8_t)(div & 0xFFU));
        p->reg_write(port, NS16550_REG_DLH, (uint8_t)((div >> 8) & 0xFFU));
        p->reg_write(port, NS16550_REG_LCR, 0x03U); /* 8N1 */
        p->reg_write(port, NS16550_REG_FCR, 0xC7U); /* Enable FIFO, clear, 14-byte trigger */
    }
    p->reg_write(port, NS16550_REG_MCR, 0x0BU); /* IRQs enabled (OUT2), RTS/DTR set */
}

static void ns16550_putc_polled(struct uart_port *port, char c)
{
    const struct uart_ns16550_priv *p = ns_priv(port);
    if (!p || !p->reg_read || !p->reg_write)
        return;

    while ((p->reg_read(port, NS16550_REG_LSR) & NS16550_LSR_THRE) == 0U)
        arch_cpu_pause();
    p->reg_write(port, NS16550_REG_RBR_THR, (uint8_t)c);
}

static bool ns16550_rx_pending(struct uart_port *port)
{
    const struct uart_ns16550_priv *p = ns_priv(port);
    if (!p || !p->reg_read)
        return false;
    return (p->reg_read(port, NS16550_REG_LSR) & NS16550_LSR_DR) != 0U;
}

static int ns16550_rx_getc(struct uart_port *port)
{
    const struct uart_ns16550_priv *p = ns_priv(port);
    if (!p || !p->reg_read)
        return -ENODEV;
    uint8_t c = p->reg_read(port, NS16550_REG_RBR_THR);
    if (p->io_delay)
        p->io_delay(port);
    return (int)c;
}

static int ns16550_irq_rx_enable(struct uart_port *port, uint32_t flags)
{
    const struct uart_ns16550_priv *p = ns_priv(port);
    (void)flags;
    if (!p || !p->reg_write)
        return -ENODEV;
    p->reg_write(port, NS16550_REG_IER, 0x01U); /* Data Available IRQ */
    return 0;
}

static int ns16550_irq_rx_mask(struct uart_port *port)
{
    const struct uart_ns16550_priv *p = ns_priv(port);
    if (!p || !p->reg_write)
        return -ENODEV;
    p->reg_write(port, NS16550_REG_IER, 0x00U);
    return 0;
}

const struct uart_ops uart_ns16550_ops = {
    .init          = ns16550_init,
    .putc_polled   = ns16550_putc_polled,
    .rx_pending    = ns16550_rx_pending,
    .rx_getc       = ns16550_rx_getc,
    .rx_arm        = NULL,
    .rx_rearm      = NULL,
    .irq_rx_enable = ns16550_irq_rx_enable,
    .irq_rx_mask   = ns16550_irq_rx_mask,
    .irq_clear     = NULL,
};
