/* kernel/driver/serial_core.c — Arch-neutral serial core, port registry,
 * unified RX drain/poll fallback, and legacy driver/serial.h facade.
 */
#include <driver/uart.h>
#include <driver/serial.h>
#include <arch/cpu.h>
#include <arch/irq.h>
#include <errno.h>
#include <stddef.h>
#include <string.h>

/* Weak hook so minimal selftest/hosttest binaries without kernel/tty/tty.c
 * still link cleanly. */
extern void tty_push_input(tty_t *tty, char c) __attribute__((weak));

static struct uart_port *s_ports[SERIAL_MAX_PORTS];
static unsigned          s_port_count;
static struct uart_port *s_console_port;

/* Legacy global serial output lock kept for printk/log/tty_write/devfs
 * compatibility during the phased migration.  The console port shares
 * serial_lock as its TX lock so callers holding serial_lock and callers
 * using serial_core_putc() serialize on the exact same lock. */
spinlock_T serial_lock = SPINLOCK_INIT;

static inline spinlock_T *port_tx_lock(struct uart_port *port)
{
    return (port == s_console_port) ? &serial_lock : &port->tx_lock;
}

static inline bool ring_full(const struct uart_port *port)
{
    return ((port->rx_head + 1U) % UART_RX_RING_SIZE) == port->rx_tail;
}

static inline bool ring_empty(const struct uart_port *port)
{
    return port->rx_head == port->rx_tail;
}

void serial_core_port_init(struct uart_port *port, const char *name,
                           const struct uart_ops *ops, void *priv)
{
    if (!port)
        return;
    memset(port, 0, sizeof(*port));
    port->name = name;
    port->ops  = ops;
    port->priv = priv;
    spin_init(&port->tx_lock);
    spin_init(&port->rx_lock);
}

int serial_core_register_port(struct uart_port *port)
{
    if (!port || !port->ops)
        return -EINVAL;

    for (unsigned i = 0; i < s_port_count; ++i) {
        if (s_ports[i] == port)
            return 0;
    }
    if (s_port_count >= SERIAL_MAX_PORTS)
        return -ENOSPC;

    s_ports[s_port_count++] = port;
    return 0;
}

unsigned serial_core_port_count(void)
{
    return s_port_count;
}

struct uart_port *serial_core_get_port(unsigned index)
{
    if (index >= s_port_count)
        return NULL;
    return s_ports[index];
}

void serial_core_set_console_port(struct uart_port *port)
{
    s_console_port = port;
    if (port)
        port->flags |= UART_F_CONSOLE;
}

struct uart_port *serial_core_console_port(void)
{
    return s_console_port;
}

void serial_core_set_tty(struct uart_port *port, struct tty_struct *tty)
{
    if (!port)
        return;
    __atomic_store_n(&port->tty, tty, __ATOMIC_RELEASE);
}

void serial_core_set_poll_needed(struct uart_port *port, bool needed)
{
    if (!port)
        return;
    if (needed)
        __atomic_fetch_or(&port->flags, UART_F_POLL_NEEDED, __ATOMIC_RELEASE);
    else
        __atomic_fetch_and(&port->flags, ~UART_F_POLL_NEEDED, __ATOMIC_RELEASE);
}

void serial_core_putc_unlocked(struct uart_port *port, char c)
{
    if (!port || !port->ops || !port->ops->putc_polled)
        return;
    port->ops->putc_polled(port, c);
    if ((port->flags & UART_F_CRLF_ON_LF) != 0U && c == '\n')
        port->ops->putc_polled(port, '\r');
}

void serial_core_putc(struct uart_port *port, char c)
{
    if (!port)
        return;
    spinlock_T *lk = port_tx_lock(port);
    uint64_t flags = spin_lock_irqsave(lk);
    serial_core_putc_unlocked(port, c);
    spin_unlock_irqrestore(lk, flags);
}

size_t serial_core_write(struct uart_port *port, const char *buf, size_t len)
{
    if (!port || !buf || len == 0U)
        return 0U;
    spinlock_T *lk = port_tx_lock(port);
    uint64_t flags = spin_lock_irqsave(lk);
    for (size_t i = 0; i < len; ++i)
        serial_core_putc_unlocked(port, buf[i]);
    spin_unlock_irqrestore(lk, flags);
    return len;
}

void serial_core_putc_raw(struct uart_port *port, char c)
{
    if (!port || !port->ops || !port->ops->putc_polled)
        return;
    spinlock_T *lk = port_tx_lock(port);
    uint64_t flags = spin_lock_irqsave(lk);
    port->ops->putc_polled(port, c);
    spin_unlock_irqrestore(lk, flags);
}

size_t serial_core_write_raw(struct uart_port *port, const char *buf, size_t len)
{
    if (!port || !port->ops || !port->ops->putc_polled || !buf || len == 0U)
        return 0U;
    spinlock_T *lk = port_tx_lock(port);
    uint64_t flags = spin_lock_irqsave(lk);
    for (size_t i = 0; i < len; ++i)
        port->ops->putc_polled(port, buf[i]);
    spin_unlock_irqrestore(lk, flags);
    return len;
}

size_t serial_core_rx_drain(struct uart_port *port)
{
    if (!port || !port->ops || !port->ops->rx_pending || !port->ops->rx_getc)
        return 0U;

    size_t drained = 0U;
    uint64_t rxf = spin_lock_irqsave(&port->rx_lock);

    while (port->ops->rx_pending(port)) {
        int ch = port->ops->rx_getc(port);
        if (ch < 0)
            break;
        char c = (char)(uint8_t)ch;
        drained++;

        if (!ring_full(port)) {
            port->rx_ring[port->rx_head] = c;
            __sync_synchronize();
            port->rx_head = (port->rx_head + 1U) % UART_RX_RING_SIZE;
        }

        struct tty_struct *tty = __atomic_load_n(&port->tty, __ATOMIC_ACQUIRE);
        if (tty && tty_push_input)
            tty_push_input(tty, c);
    }

    if (port->ops->rx_rearm)
        port->ops->rx_rearm(port);

    spin_unlock_irqrestore(&port->rx_lock, rxf);
    return drained;
}

void serial_core_poll_all(void)
{
    for (unsigned i = 0; i < s_port_count; ++i) {
        struct uart_port *port = s_ports[i];
        if (!port)
            continue;
        if ((__atomic_load_n(&port->flags, __ATOMIC_ACQUIRE) & UART_F_POLL_NEEDED) == 0U)
            continue;
        (void)serial_core_rx_drain(port);
    }
}

bool serial_core_rx_available(struct uart_port *port)
{
    if (!port)
        return false;
    if (!ring_empty(port))
        return true;
    if (port->ops && port->ops->rx_pending)
        return port->ops->rx_pending(port);
    return false;
}

int serial_core_read_byte(struct uart_port *port, bool blocking)
{
    if (!port || !port->ops)
        return -ENODEV;

    uint64_t rxf = spin_lock_irqsave(&port->rx_lock);
    if (!ring_empty(port)) {
        uint8_t c = (uint8_t)port->rx_ring[port->rx_tail];
        port->rx_tail = (port->rx_tail + 1U) % UART_RX_RING_SIZE;
        spin_unlock_irqrestore(&port->rx_lock, rxf);
        return (int)c;
    }
    spin_unlock_irqrestore(&port->rx_lock, rxf);

    if (!port->ops->rx_pending || !port->ops->rx_getc)
        return -EAGAIN;

    if (!blocking) {
        if (!port->ops->rx_pending(port))
            return -EAGAIN;
        return port->ops->rx_getc(port);
    }

    while (!port->ops->rx_pending(port)) {
        /* Re-check ring in case an IRQ filled it while we waited. */
        rxf = spin_lock_irqsave(&port->rx_lock);
        if (!ring_empty(port)) {
            uint8_t c = (uint8_t)port->rx_ring[port->rx_tail];
            port->rx_tail = (port->rx_tail + 1U) % UART_RX_RING_SIZE;
            spin_unlock_irqrestore(&port->rx_lock, rxf);
            return (int)c;
        }
        spin_unlock_irqrestore(&port->rx_lock, rxf);
        arch_cpu_pause();
    }

    return port->ops->rx_getc(port);
}

#ifdef OS01_HOST_TEST
void serial_core_test_reset(void)
{
    memset(s_ports, 0, sizeof(s_ports));
    s_port_count = 0U;
    s_console_port = NULL;
    spin_init(&serial_lock);
}
#endif

/* ── Legacy <driver/serial.h> compatibility facade ─────────────────────── */

void serial_set_tty(tty_t *tty)
{
    serial_core_set_tty(s_console_port, tty);
}

void write_serial_unlocked(char c)
{
    serial_core_putc_unlocked(s_console_port, c);
}

void write_serial(char c)
{
    uint64_t flags = spin_lock_irqsave(&serial_lock);
    serial_core_putc_unlocked(s_console_port, c);
    spin_unlock_irqrestore(&serial_lock, flags);
}

char read_serial(void)
{
    int ch = serial_core_read_byte(s_console_port, true);
    return (ch < 0) ? 0 : (char)(uint8_t)ch;
}

bool serial_received(void)
{
    return serial_core_rx_available(s_console_port);
}

void serial_poll(void)
{
    if (!s_console_port || !__atomic_load_n(&s_console_port->tty, __ATOMIC_ACQUIRE))
        return;
    serial_core_poll_all();
}
