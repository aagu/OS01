#ifndef OS01_AARCH64_UART_H
#define OS01_AARCH64_UART_H

#include <stdbool.h>
#include <stdint.h>

struct boot_context;
struct uart_port;

void aarch64_uart_select_from_handoff(const struct boot_context *bootctx);
bool aarch64_uart_is_geni(void);
struct uart_port *aarch64_console_uart_port(void);

int  pl011_rp1_rx_irq_enable(void);
int  pl011_rx_irq_mask(void);
void pl011_geni_rx_arm(void);
void pl011_rx_rearm(void);

#endif /* OS01_AARCH64_UART_H */
