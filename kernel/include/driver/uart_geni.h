/* kernel/include/driver/uart_geni.h — Arch-neutral Qualcomm QUPv3 GENI SE UART backend */
#ifndef _KERNEL_DRIVER_UART_GENI_H
#define _KERNEL_DRIVER_UART_GENI_H

#include <stdint.h>
#include <driver/uart.h>

struct uart_geni_priv {
    uint32_t rx_word;
    unsigned rx_bytes_left;
};

extern const struct uart_ops uart_geni_ops;

void uart_geni_priv_reset(struct uart_geni_priv *priv);

#endif /* _KERNEL_DRIVER_UART_GENI_H */
