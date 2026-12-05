#ifndef OS01_AARCH64_UART_H
#define OS01_AARCH64_UART_H

#include <stdbool.h>
#include <stdint.h>

enum aarch64_uart_type {
    AARCH64_UART_PL011 = 0,
    AARCH64_UART_QCOM_GENI = 1,
};

struct boot_context;

void aarch64_uart_select_from_handoff(const struct boot_context *bootctx);
bool aarch64_uart_is_geni(void);
void aarch64_geni_uart_putc(volatile uint32_t *base, char c);
/* GENI SE UART polled RX (Q8B): byte extraction from the RX FIFO and the
 * S-command lifecycle.  All take the SE base the TX path already uses. */
bool aarch64_geni_uart_rx_pending(volatile uint32_t *base);
char aarch64_geni_uart_rx_get(volatile uint32_t *base);
void aarch64_geni_uart_rx_arm(volatile uint32_t *base);
void aarch64_geni_uart_rx_rearm(volatile uint32_t *base);
int pl011_rp1_rx_irq_enable(void);
int pl011_rx_irq_mask(void);
void pl011_geni_rx_arm(void);
void pl011_rx_rearm(void);

#endif /* OS01_AARCH64_UART_H */
