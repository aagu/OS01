/* kernel/include/driver/uart.h — Arch-neutral UART port abstraction and
 * serial core registry.
 *
 * Pure chip drivers (uart_ns16550, uart_pl011, uart_geni) implement
 * struct uart_ops with register I/O only.  serial_core owns concurrency
 * (tx_lock), RX ring buffering, TTY input forwarding, and 100 Hz poll
 * fallback across all registered ports.
 */
#ifndef _KERNEL_DRIVER_UART_H
#define _KERNEL_DRIVER_UART_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifndef OS01_HOST_SPINLOCK_T_PROVIDED
#include <arch/spinlock.h>
#endif

struct tty_struct;
struct uart_port;

#define UART_RX_RING_SIZE       256U
#define SERIAL_MAX_PORTS        8U

/* Port capability / policy flags */
#define UART_F_FW_CONFIGURED    (1U << 0) /* preserve firmware line/clock setup */
#define UART_F_CRLF_ON_LF       (1U << 1) /* emit '\r' after '\n' on polled TX  */
#define UART_F_POLL_NEEDED      (1U << 2) /* participate in serial_core_poll_all */
#define UART_F_CONSOLE          (1U << 3) /* system console port                */

/* Flags for uart_ops::irq_rx_enable */
#define UART_IRQ_RX_TIMEOUT     (1U << 0) /* also enable RX timeout IRQ (e.g. PL011 RTIM) */

struct uart_ops {
    void (*init)(struct uart_port *port);
    void (*putc_polled)(struct uart_port *port, char c);
    bool (*rx_pending)(struct uart_port *port);
    int  (*rx_getc)(struct uart_port *port);     /* >=0 byte, <0 no data */
    void (*rx_arm)(struct uart_port *port);      /* optional attach-time arm */
    void (*rx_rearm)(struct uart_port *port);    /* optional per-drain rearm */
    int  (*irq_rx_enable)(struct uart_port *port, uint32_t flags);
    int  (*irq_rx_mask)(struct uart_port *port);
    void (*irq_clear)(struct uart_port *port);
};

struct uart_port {
    const char            *name;
    const struct uart_ops *ops;
    volatile void         *mmio_base;
    uintptr_t              io_base;
    uint32_t               clock_hz;
    uint32_t               baud_rate;
    uint32_t               flags;
    void                  *priv;

    /* Core-managed TX lock, RX ring buffer, and bound TTY */
    spinlock_T             tx_lock;
    spinlock_T             rx_lock;
    volatile char          rx_ring[UART_RX_RING_SIZE];
    volatile uint32_t      rx_head;
    volatile uint32_t      rx_tail;
    struct tty_struct     *tty;
};

/* Port initialization and registration (zero heap allocation) */
void serial_core_port_init(struct uart_port *port, const char *name,
                           const struct uart_ops *ops, void *priv);
int  serial_core_register_port(struct uart_port *port);
unsigned serial_core_port_count(void);
struct uart_port *serial_core_get_port(unsigned index);

/* Console port binding */
void serial_core_set_console_port(struct uart_port *port);
struct uart_port *serial_core_console_port(void);
void serial_core_set_tty(struct uart_port *port, struct tty_struct *tty);
void serial_core_set_poll_needed(struct uart_port *port, bool needed);

/* TX primitives */
void   serial_core_putc_unlocked(struct uart_port *port, char c);
void   serial_core_putc(struct uart_port *port, char c);
size_t serial_core_write(struct uart_port *port, const char *buf, size_t len);
void   serial_core_putc_raw(struct uart_port *port, char c);
size_t serial_core_write_raw(struct uart_port *port, const char *buf, size_t len);

/* RX drain, polling, and /dev/serial read */
size_t serial_core_rx_drain(struct uart_port *port);
void   serial_core_poll_all(void);
bool   serial_core_rx_available(struct uart_port *port);
int    serial_core_read_byte(struct uart_port *port, bool blocking);

#ifdef OS01_HOST_TEST
void serial_core_test_reset(void);
#endif

#endif /* _KERNEL_DRIVER_UART_H */
