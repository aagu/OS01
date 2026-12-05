/* kernel/include/driver/uart_ns16550.h — Arch-neutral 16550A UART backend */
#ifndef _KERNEL_DRIVER_UART_NS16550_H
#define _KERNEL_DRIVER_UART_NS16550_H

#include <stdint.h>
#include <driver/uart.h>

struct uart_ns16550_priv {
    uint8_t (*reg_read)(struct uart_port *port, uint32_t reg);
    void    (*reg_write)(struct uart_port *port, uint32_t reg, uint8_t val);
    void    (*io_delay)(struct uart_port *port); /* optional */
    uint16_t divisor; /* e.g. 3 for 38400 baud on 1.8432 MHz base clock */
};

extern const struct uart_ops uart_ns16550_ops;

#endif /* _KERNEL_DRIVER_UART_NS16550_H */
