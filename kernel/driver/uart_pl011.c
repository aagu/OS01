/* kernel/driver/uart_pl011.c — Pure ARM PL011 UART chip driver.
 *
 * Implements struct uart_ops for PL011 MMIO registers only — zero GENI
 * dispatch, zero TTY coupling, zero global locks.
 */
#include <driver/uart_pl011.h>
#include <arch/cpu.h>
#include <errno.h>

#define PL011_DEFAULT_CLK_HZ    16000000U
#define PL011_DEFAULT_BAUD      115200U

/* Register offsets (32-bit, little-endian). */
#define PL011_DR                0x00U   /* Data Register                */
#define PL011_FR                0x18U   /* Flag Register                */
#define PL011_IBRD              0x24U   /* Integer Baud-Rate Divisor    */
#define PL011_FBRD              0x28U   /* Fractional Baud-Rate Divisor */
#define PL011_LCR_H             0x2CU   /* Line Control Register        */
#define PL011_CR                0x30U   /* Control Register             */
#define PL011_IMSC              0x38U   /* Interrupt Mask Set/Clear     */
#define PL011_ICR               0x44U   /* Interrupt Clear Register     */

/* FR bit positions. */
#define PL011_FR_RXFE           (1U << 4) /* Receive FIFO empty         */
#define PL011_FR_TXFF           (1U << 5) /* Transmit FIFO full         */

/* IMSC bits. */
#define PL011_IMSC_RXIM         (1U << 4)
#define PL011_IMSC_RTIM         (1U << 6)

static inline void pl011_reg_w32(struct uart_port *port, uint32_t off, uint32_t v)
{
#ifdef OS01_HOST_TEST
    extern void pl011_host_w32(uint32_t off, uint32_t v);
    (void)port;
    pl011_host_w32(off, v);
#else
    volatile uint32_t *base = (volatile uint32_t *)port->mmio_base;
    base[off / 4U] = v;
#endif
}

static inline uint32_t pl011_reg_r32(struct uart_port *port, uint32_t off)
{
#ifdef OS01_HOST_TEST
    extern uint32_t pl011_host_r32(uint32_t off);
    (void)port;
    return pl011_host_r32(off);
#else
    volatile uint32_t *base = (volatile uint32_t *)port->mmio_base;
    return base[off / 4U];
#endif
}

static void pl011_calc_divisors(uint32_t clk_hz, uint32_t baud,
                                uint32_t *ibrd_out, uint32_t *fbrd_out)
{
    if (clk_hz == 0U)
        clk_hz = PL011_DEFAULT_CLK_HZ;
    if (baud == 0U)
        baud = PL011_DEFAULT_BAUD;
    uint64_t div64 = ((uint64_t)clk_hz * 4U + baud / 2U) / baud;
    uint64_t ibrd = div64 >> 6;
    uint64_t fbrd = div64 & 0x3FU;
    if (ibrd == 0U || ibrd > 0xFFFFU) {
        ibrd = 8U;
        fbrd = 44U;
    }
    *ibrd_out = (uint32_t)ibrd;
    *fbrd_out = (uint32_t)fbrd;
}

static void pl011_op_init(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return;

    /* Disable UART while configuring. */
    pl011_reg_w32(port, PL011_CR, 0U);

    /* Mask and clear all interrupts — early boot is polled. */
    pl011_reg_w32(port, PL011_IMSC, 0U);
    pl011_reg_w32(port, PL011_ICR, 0x7FFU);

    if ((port->flags & UART_F_FW_CONFIGURED) == 0U) {
        uint32_t ibrd = 0U, fbrd = 0U;
        pl011_calc_divisors(port->clock_hz, port->baud_rate, &ibrd, &fbrd);
        pl011_reg_w32(port, PL011_IBRD, ibrd);
        pl011_reg_w32(port, PL011_FBRD, fbrd);

        /* 8N1, FIFO enabled. */
        pl011_reg_w32(port, PL011_LCR_H, (1U << 4) | (1U << 5) | (1U << 6));
    }

    /* Re-enable UART: UARTEN | TXE | RXE. */
    pl011_reg_w32(port, PL011_CR, (1U << 0) | (1U << 8) | (1U << 9));
}

static void pl011_op_putc_polled(struct uart_port *port, char c)
{
    if (!port || !port->mmio_base)
        return;
    while ((pl011_reg_r32(port, PL011_FR) & PL011_FR_TXFF) != 0U)
        arch_nop();
    pl011_reg_w32(port, PL011_DR, (uint32_t)(uint8_t)c);
}

static bool pl011_op_rx_pending(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return false;
    return (pl011_reg_r32(port, PL011_FR) & PL011_FR_RXFE) == 0U;
}

static int pl011_op_rx_getc(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return -ENODEV;
    return (int)(pl011_reg_r32(port, PL011_DR) & 0xFFU);
}

static int pl011_op_irq_rx_enable(struct uart_port *port, uint32_t flags)
{
    if (!port || !port->mmio_base)
        return -ENODEV;
    uint32_t mask = PL011_IMSC_RXIM;
    if ((flags & UART_IRQ_RX_TIMEOUT) != 0U)
        mask |= PL011_IMSC_RTIM;
    pl011_reg_w32(port, PL011_IMSC, mask);
    if ((flags & UART_IRQ_RX_TIMEOUT) != 0U) {
        uint32_t rb = pl011_reg_r32(port, PL011_IMSC);
        return (rb & mask) == mask ? 0 : -EIO;
    }
    return 0;
}

static int pl011_op_irq_rx_mask(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return -ENODEV;
    pl011_reg_w32(port, PL011_IMSC, 0U);
    return pl011_reg_r32(port, PL011_IMSC) == 0U ? 0 : -EIO;
}

static void pl011_op_irq_clear(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return;
    pl011_reg_w32(port, PL011_ICR, 0x7FFU);
}

const struct uart_ops uart_pl011_ops = {
    .init          = pl011_op_init,
    .putc_polled   = pl011_op_putc_polled,
    .rx_pending    = pl011_op_rx_pending,
    .rx_getc       = pl011_op_rx_getc,
    .rx_arm        = NULL,
    .rx_rearm      = NULL,
    .irq_rx_enable = pl011_op_irq_rx_enable,
    .irq_rx_mask   = pl011_op_irq_rx_mask,
    .irq_clear     = pl011_op_irq_clear,
};
