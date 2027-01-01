/* kernel/arch/aarch64/platform/pl011.c — aarch64 console UART platform glue.
 *
 * Binds the arch-neutral PL011 (uart_pl011_ops) or Qualcomm QUPv3 GENI SE
 * (uart_geni_ops) backend to a static uart_port registered with serial_core.
 * Hardware-specific register logic lives in kernel/driver/uart_{pl011,geni}.c;
 * this TU owns only base-address resolution (DTB / early handoff PA),
 * handoff-time ops selection, early-boot print helpers (kputs/kputu/kputx),
 * and the minimal pl011_* primitives required by boot/main.c, early_print.c,
 * and intr/spi_test.c.
 */
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <string.h>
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
#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)
#include <device/resource.h>
#include <driver/serial_udm.h>
#include <log/log.h>
#include <subsys/subsys.h>
#endif

#define PL011_BAUD_RATE 115200U

struct a64_uart_udm_meta {
    const char *device_name;
    const char *compatible;
    const char *acpi_hid;
    const char *devfs_name;
    uint64_t    io_size;
    const char *io_res_name;
    const char *irq_res_name;
};

static const struct a64_uart_udm_meta s_a64_pl011_meta = {
    .device_name  = "uart-pl011-0",
    .compatible   = "arm,pl011",
    .acpi_hid     = "ARMH0011",
    .devfs_name   = "ttyAMA0",
    .io_size      = 0x1000U,
    .io_res_name  = "pl011-mmio",
    .irq_res_name = "pl011-irq",
};

static const struct a64_uart_udm_meta s_a64_geni_meta = {
    .device_name  = "uart-geni-0",
    .compatible   = "qcom,geni-debug-uart",
    .acpi_hid     = "QCOM0600",
    .devfs_name   = "ttyMSM0",
    .io_size      = 0x4000U,
    .io_res_name  = "geni-mmio",
    .irq_res_name = NULL,
};

static const struct a64_uart_udm_meta *s_a64_udm_meta = &s_a64_pl011_meta;

/* Boot-time ACPI parse target: arch_early_init() runs before pmm_init()/
 * slab_init() and must stay within the 512 B stack-frame budget. */
static struct aarch64_acpi_info s_boot_acpi;

static struct uart_geni_priv s_a64_geni_priv;
static struct uart_port      s_a64_console_port = {
    .name      = "aarch64-console",
    .ops       = &uart_pl011_ops,
    .baud_rate = PL011_BAUD_RATE,
    .flags     = UART_F_CONSOLE | UART_F_CRLF_ON_LF,
    .tx_lock   = SPINLOCK_INIT,
    .rx_lock   = SPINLOCK_INIT,
};
static bool     s_a64_port_registered;
/* Cached in high-half .bss during early boot while TTBR0 still maps
 * .boot.data; post-TTBR0 runtime (IRQ handlers, poll ticks, userspace
 * console writes) MUST NOT dereference low-VA .boot.data symbols. */
static bool     s_a64_boot_cached;
static bool     s_a64_fw_configured;
static uint64_t s_a64_early_pa;

static inline void console_cache_boot_handoff(bool force)
{
    if (!s_a64_boot_cached || force) {
        s_a64_early_pa      = aarch64_boot_early_console_pa();
        s_a64_fw_configured = aarch64_boot_console_firmware_configured();
        s_a64_boot_cached   = true;
    }
}

static inline volatile void *console_mmio_base(void)
{
    uint64_t pa = dtb_pl011_base();
    if (!pa)
        pa = s_a64_early_pa;
    if (!pa)
        return NULL;
    return (volatile void *)(ARCH_PAGE_OFFSET + pa);
}

static struct uart_port *console_port_refresh(bool force_boot_read)
{
    console_cache_boot_handoff(force_boot_read);
    s_a64_console_port.mmio_base = console_mmio_base();
    s_a64_console_port.clock_hz  = dtb_pl011_clock();
    if (s_a64_fw_configured)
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
    return console_port_refresh(false);
}

void aarch64_uart_select_from_handoff(const struct boot_context *bootctx)
{
    const struct uart_ops *ops = &uart_pl011_ops;
    void *priv = NULL;
    const char *name = "pl011";
    const struct a64_uart_udm_meta *meta = &s_a64_pl011_meta;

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
        meta = &s_a64_geni_meta;
    }

    s_a64_udm_meta               = meta;
    s_a64_console_port.name      = name;
    s_a64_console_port.ops       = ops;
    s_a64_console_port.priv      = priv;
    s_a64_console_port.baud_rate = PL011_BAUD_RATE;
    s_a64_console_port.flags     = UART_F_CONSOLE | UART_F_CRLF_ON_LF;
    (void)console_port_refresh(true);
}

bool aarch64_uart_is_geni(void)
{
    return s_a64_console_port.ops == &uart_geni_ops;
}

#ifdef OS01_HOST_TEST
void aarch64_geni_uart_test_reset(void)
{
    uart_geni_priv_reset(&s_a64_geni_priv);
    s_a64_udm_meta        = &s_a64_pl011_meta;
    s_a64_port_registered = false;
    s_a64_boot_cached     = false;
    s_a64_fw_configured   = false;
    s_a64_early_pa        = 0;
}
#endif

/* ── Early-boot & PL011 hardware selftest (spi_test.c) primitives ────── */

void pl011_init(void)
{
    struct uart_port *port = console_port_refresh(true);
    if (port->ops && port->ops->init)
        port->ops->init(port);
}

uint32_t pl011_dr_read(void)
{
    struct uart_port *port = console_port_refresh(false);
    if (!port->ops || !port->ops->rx_getc)
        return 0U;
    int ch = port->ops->rx_getc(port);
    return (ch < 0) ? 0U : (uint32_t)(uint8_t)ch;
}

void pl011_irq_rx_enable(void)
{
    struct uart_port *port = console_port_refresh(false);
    if (port->ops && port->ops->irq_rx_enable)
        (void)port->ops->irq_rx_enable(port, 0U);
}

void pl011_clear_ints(void)
{
    struct uart_port *port = console_port_refresh(false);
    if (port->ops && port->ops->irq_clear)
        port->ops->irq_clear(port);
}

void pl011_putc(char c)
{
    struct uart_port *port = console_port_refresh(false);
    serial_core_putc_unlocked(port, c);
}

/* ── Early-boot unbuffered print helpers ─────────────────────────────── */

void kputs(const char *s)
{
    if (!s)
        return;
    struct uart_port *port = console_port_refresh(false);
    serial_core_write(port, s, strlen(s));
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

#if !defined(OS01_HOST_TEST) && !defined(OS01_SELFTEST)
static struct serial_udm_device s_a64_console_udm_dev;

static int init_aarch64_serial_udm(void)
{
    uint64_t pa = dtb_pl011_base();
    if (pa == 0U)
        pa = s_a64_early_pa;
    if (pa == 0U)
        return 0;

    const struct a64_uart_udm_meta *meta = s_a64_udm_meta;
    uint32_t spi = dtb_pl011_spi();
    bool has_irq = (spi != 0U && meta->irq_res_name != NULL);
    uint32_t pflags = ((s_a64_console_port.flags & UART_F_FW_CONFIGURED) != 0U)
                      ? PLATFORM_DEV_F_FW_CONFIGURED
                      : 0U;

    struct serial_udm_config cfg = {
        .device_name    = meta->device_name,
        .compatible     = meta->compatible,
        .acpi_hid       = meta->acpi_hid,
        .devfs_name     = meta->devfs_name,
        .port           = &s_a64_console_port,
        .io_kind        = SERIAL_UDM_RES_MMIO,
        .io_base        = pa,
        .io_size        = meta->io_size,
        .io_res_name    = meta->io_res_name,
        .has_irq        = has_irq,
        .irq_num        = (uint64_t)spi,
        .irq_flags      = RESOURCE_F_IRQ_LEVEL,
        .irq_res_name   = meta->irq_res_name,
        .clock_hz       = s_a64_console_port.clock_hz,
        .platform_flags = pflags,
    };

    int rc = serial_udm_register_port(&s_a64_console_udm_dev, &cfg);
    if (rc != 0)
        log_warn("serial-udm: failed to register %s (rc=%d)\n",
                 meta->device_name, rc);
    return rc;
}

static const char *const s_a64_serial_udm_requires[] = { "device-boot" };

static int _a64_serial_udm_register(void)
{
    return register_subsys_deps("serial-udm", init_aarch64_serial_udm,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                s_a64_serial_udm_requires, 1);
}
SUBSYS_INITCALL(_a64_serial_udm_register);
#endif
