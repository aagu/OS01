/* kernel/arch/x86_64/driver/serial.c — x86_64 COM1 platform glue over
 * arch-neutral uart_ns16550 and serial_core.
 */
#include <driver/serial.h>
#include <driver/uart.h>
#include <driver/uart_ns16550.h>
#include <intr/interrupt.h>
#include <log/log.h>
#include <arch/x86_64/port_io.h>
#include <arch/irq.h>
#include <subsys/subsys.h>
#include <stddef.h>

#define X86_SERIAL_COM1 0x3f8U

static uint8_t x86_com1_reg_read(struct uart_port *port, uint32_t reg)
{
    return arch_inb((uint16_t)(port->io_base + reg));
}

static void x86_com1_reg_write(struct uart_port *port, uint32_t reg, uint8_t val)
{
    arch_outb((uint16_t)(port->io_base + reg), val);
}

static void x86_com1_io_delay(struct uart_port *port)
{
    (void)port;
    /* I/O delay: allow the UART to update LSR bit 0 (Data Ready) before
     * the next rx_pending() check. */
    arch_inb(0x80);
}

static struct uart_ns16550_priv s_com1_priv = {
    .reg_read  = x86_com1_reg_read,
    .reg_write = x86_com1_reg_write,
    .io_delay  = x86_com1_io_delay,
    .divisor   = 3U, /* 38400 baud */
};

static struct uart_port s_com1_port;

static void serial_handler(uint64_t nr, uint64_t parameter __attribute__((unused)),
                           pt_regs_t *regs __attribute__((unused)))
{
    (void)nr;
    (void)serial_core_rx_drain(&s_com1_port);
}

void init_serial(void)
{
    serial_core_port_init(&s_com1_port, "com1", &uart_ns16550_ops, &s_com1_priv);
    s_com1_port.io_base   = X86_SERIAL_COM1;
    s_com1_port.baud_rate = 38400U;
    s_com1_port.flags     = UART_F_CONSOLE | UART_F_POLL_NEEDED;

    (void)serial_core_register_port(&s_com1_port);
    serial_core_set_console_port(&s_com1_port);

    /* IER stays 0x00 here; RX interrupt is enabled in init_serial_irq()
     * once the IOAPIC entry is unmasked. */
    s_com1_port.ops->init(&s_com1_port);
}

void init_serial_irq(void)
{
    uint32_t serial_gsi = arch_irq_isa_to_gsi(4);
    register_irq(serial_gsi, NULL, &serial_handler, 0, IRQF_TRIGGER_LEVEL, "serial");

    /* IOAPIC entry is now unmasked — safe to enable UART RX interrupts. */
    (void)s_com1_port.ops->irq_rx_enable(&s_com1_port, 0U);

    uint8_t ier = x86_com1_reg_read(&s_com1_port, 1U);
    uint8_t iir = x86_com1_reg_read(&s_com1_port, 2U);
    uint8_t mcr = x86_com1_reg_read(&s_com1_port, 4U);
    log_info("serial: IRQ4 registered (IER=%#x IIR=%#x MCR=%#x)\n",
             ier, iir, mcr);
}

static int _init_serial_irq_wrapper(void)
{
    init_serial_irq();
    return 0;
}

static int _serial_register(void)
{
    return register_subsys("serial", _init_serial_irq_wrapper,
                           SUBSYS_PHASE_5, 0);
}
SUBSYS_INITCALL(_serial_register);