/* kernel/arch/aarch64/platform/pl011.c — aarch64 console UART platform glue.
 *
 * Binds the arch-neutral PL011 (uart_pl011_ops) or Qualcomm QUPv3 GENI SE
 * (uart_geni_ops) backend to a static uart_port registered with serial_core.
 * Hardware-specific register logic lives in kernel/driver/uart_{pl011,geni}.c;
 * this TU owns only base-address resolution (DTB / early handoff PA),
 * handoff-time ops selection, and transitional early-boot print helpers
 * (kputs/kputu/kputx).
 */
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <arch/aarch64/acpi.h>
#include <arch/aarch64/boot_layout.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/device_window.h>
#include <arch/aarch64/uart.h>
#include <arch/mmu.h>
#include <core/bootinfo.h>
#include <driver/uart.h>
#include <driver/uart_pl011.h>
#include <driver/uart_geni.h>

#define PL011_BAUD_RATE 115200U

/* Boot-time ACPI parse target: arch_early_init() runs before pmm_init()/
 * slab_init() and must stay within the 512 B stack-frame budget. */
static struct aarch64_acpi_info s_boot_acpi;

static struct uart_geni_priv s_a64_geni_priv;
static struct uart_port      s_a64_console_port = {
    .name      = "aarch64-console",
    .ops       = &uart_pl011_ops,
    .baud_rate = PL011_BAUD_RATE,
    .flags     = UART_F_CONSOLE | UART_F_CRLF_ON_LF,
    .tx_lock   = { 1 },
    .rx_lock   = { 1 },
};
static bool s_a64_port_registered;

static inline volatile void *console_mmio_base(void)
{
    uint64_t pa = dtb_pl011_base();
    if (!pa)
        pa = aarch64_boot_early_console_pa();
    if (!pa)
        return NULL;
    return (volatile void *)(ARCH_PAGE_OFFSET + pa);
}

static struct uart_port *console_port_refresh(void)
{
    s_a64_console_port.mmio_base = console_mmio_base();
    s_a64_console_port.clock_hz  = dtb_pl011_clock();
    if (aarch64_boot_console_firmware_configured())
        s_a64_console_port.flags |= UART_F_FW_CONFIGURED;
    else
        s_a64_console_port.flags &= ~UART_F_FW_CONFIGURED;

    if (!s_a64_port_registered) {
        (void)serial_core_register_port(&s_a64_console_port);
        serial_core_set_console_port(&s_a64_console_port);
        s_a64_port_registered = true;
    }
    return &s_a64_console_port;
}

struct uart_port *aarch64_console_uart_port(void)
{
    return console_port_refresh();
}

void aarch64_uart_select_from_handoff(const struct boot_context *bootctx)
{
    const struct uart_ops *ops = &uart_pl011_ops;
    void *priv = NULL;
    const char *name = "pl011";

    if (bootctx &&
        (bootctx->flags & BOOT_CONTEXT_HAS_ACPI) != 0U &&
        (bootctx->flags & BOOT_CONTEXT_HAS_DTB) == 0U &&
        aarch64_acpi_parse(bootctx->firmware.acpi_rsdp,
                           (uint64_t)AARCH64_BOOT_MAP_END, &s_boot_acpi,
                           NULL, 0u) == 0 &&
        s_boot_acpi.spcr_iface == AARCH64_ACPI_SPCR_IFACE_QCOM_GENI) {
        ops  = &uart_geni_ops;
        priv = &s_a64_geni_priv;
        name = "geni-uart";
    }

    s_a64_console_port.name      = name;
    s_a64_console_port.ops       = ops;
    s_a64_console_port.priv      = priv;
    s_a64_console_port.baud_rate = PL011_BAUD_RATE;
    s_a64_console_port.flags     = UART_F_CONSOLE | UART_F_CRLF_ON_LF;
    (void)console_port_refresh();
}

bool aarch64_uart_is_geni(void)
{
    return s_a64_console_port.ops == &uart_geni_ops;
}

#ifdef OS01_HOST_TEST
void aarch64_geni_uart_test_reset(void)
{
    uart_geni_priv_reset(&s_a64_geni_priv);
    s_a64_port_registered = false;
}
#endif

/* ── Transitional wrappers (delegating polymorphically via uart_ops) ─── */

void pl011_init(void)
{
    struct uart_port *port = console_port_refresh();
    if (port->ops && port->ops->init)
        port->ops->init(port);
}

void pl011_geni_rx_arm(void)
{
    struct uart_port *port = console_port_refresh();
    if (port->ops && port->ops->rx_arm)
        port->ops->rx_arm(port);
}

void pl011_rx_rearm(void)
{
    struct uart_port *port = console_port_refresh();
    if (port->ops && port->ops->rx_rearm)
        port->ops->rx_rearm(port);
}

uint32_t pl011_dr_read(void)
{
    struct uart_port *port = console_port_refresh();
    if (!port->ops || !port->ops->rx_getc)
        return 0U;
    int ch = port->ops->rx_getc(port);
    return (ch < 0) ? 0U : (uint32_t)(uint8_t)ch;
}

void pl011_irq_rx_enable(void)
{
    struct uart_port *port = console_port_refresh();
    if (port->ops && port->ops->irq_rx_enable)
        (void)port->ops->irq_rx_enable(port, 0U);
}

int pl011_rp1_rx_irq_enable(void)
{
    struct uart_port *port = console_port_refresh();
    if (!port->ops || !port->ops->irq_rx_enable)
        return -ENODEV;
    return port->ops->irq_rx_enable(port, UART_IRQ_RX_TIMEOUT);
}

int pl011_rx_irq_mask(void)
{
    struct uart_port *port = console_port_refresh();
    if (!port->ops || !port->ops->irq_rx_mask)
        return -ENODEV;
    return port->ops->irq_rx_mask(port);
}

void pl011_clear_ints(void)
{
    struct uart_port *port = console_port_refresh();
    if (port->ops && port->ops->irq_clear)
        port->ops->irq_clear(port);
}

bool pl011_rx_pending(void)
{
    struct uart_port *port = console_port_refresh();
    if (!port->ops || !port->ops->rx_pending)
        return false;
    return port->ops->rx_pending(port);
}

void pl011_putc(char c)
{
    struct uart_port *port = console_port_refresh();
    serial_core_putc_unlocked(port, c);
}

/* ── Early-boot unbuffered print helpers ─────────────────────────────── */

void kputs(const char *s)
{
    while (*s)
        pl011_putc(*s++);
}

void kputu(uint64_t v)
{
    char buf[24];
    int i = 0;
    if (v == 0) {
        pl011_putc('0');
        return;
    }
    while (v > 0) {
        buf[i++] = '0' + (char)(v % 10);
        v /= 10;
    }
    while (i > 0)
        pl011_putc(buf[--i]);
}

void kputx(uint64_t v)
{
    static const char hex[] = "0123456789abcdef";
    char buf[17];
    int i = 16;
    if (v == 0) {
        pl011_putc('0');
        return;
    }
    while (v > 0 && i >= 0) {
        buf[--i] = hex[v & 0xFU];
        v >>= 4;
    }
    while (i < 16)
        pl011_putc(buf[i++]);
}
