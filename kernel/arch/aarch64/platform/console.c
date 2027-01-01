// kernel/arch/aarch64/platform/console.c — aarch64 backend of the
// <arch/console.h> facade: UART console IRQ routing (RP1 MSI-X on RPi5
// rp1-header, direct GIC SPI on normal DTB, or 100 Hz serial_core poll
// fallback) over arch-neutral uart_ops + serial_core.

#include <arch/console.h>
#include <arch/aarch64/console.h>
#include <arch/aarch64/uart.h>
#include <arch/aarch64/gic.h>
#include <arch/aarch64/ipi.h>
#include <arch/aarch64/dtb.h>
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/rp1_irq.h>
#include <arch/cpu.h>
#include <core/bootinfo.h>
#include <driver/serial.h>
#include <driver/uart.h>
#include <tty/tty.h>
#include <log/log.h>
#include <stdbool.h>
#include <stdint.h>

#define AARCH64_RP1_HEADER_UART_PA UINT64_C(0x1f00030000)

#ifdef OS01_HOST_TEST
uint64_t rp1_console_test_now(void);
uint64_t rp1_console_test_freq(void);
#define console_counter_now()  rp1_console_test_now()
#define console_counter_freq() rp1_console_test_freq()
#define console_irq_save()     0UL
#define console_irq_restore(f) ((void)(f))
#else
#include <arch/aarch64/reg.h>
#define console_counter_now()  cntpct_el0()
#define console_counter_freq() cntfrq_el0()
static inline unsigned long console_irq_save(void)
{
    unsigned long daif;
    __asm__ __volatile__("mrs %0, daif\n\tmsr daifset, #2\n\tisb"
                         : "=r"(daif) :: "memory");
    return daif;
}
static inline void console_irq_restore(unsigned long daif)
{
    __asm__ __volatile__("msr daif, %0\n\tisb" :: "r"(daif) : "memory");
}
#endif

extern void keyboard_set_tty(tty_t *tty) __attribute__((weak));

#ifndef OS01_SELFTEST
static bool s_console_rp1_header;
static struct rp1_irq *s_console_rp1_irq;
#endif

#if defined(AARCH64_RP1_IRQ_DIAGNOSTIC) && AARCH64_RP1_IRQ_DIAGNOSTIC
static unsigned long s_diag_irq_count;
static unsigned long s_diag_irq_bytes;
#endif

#ifdef OS01_HOST_TEST
void aarch64_console_test_reset(void)
{
    struct uart_port *port = aarch64_console_uart_port();
    if (port) {
        serial_core_set_tty(port, NULL);
        serial_core_set_poll_needed(port, false);
        port->rx_head = 0U;
        port->rx_tail = 0U;
    }
#ifndef OS01_SELFTEST
    s_console_rp1_header = false;
    s_console_rp1_irq = NULL;
#endif
#if defined(AARCH64_RP1_IRQ_DIAGNOSTIC) && AARCH64_RP1_IRQ_DIAGNOSTIC
    s_diag_irq_count = 0;
    s_diag_irq_bytes = 0;
#endif
}
#endif

bool aarch64_console_uses_rp1_header(const struct boot_context *ctx)
{
    if (!boot_context_valid(ctx))
        return false;
    if ((ctx->flags & BOOT_CONTEXT_HAS_DTB) == 0u ||
        (ctx->flags & BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED) == 0u ||
        (ctx->flags & BOOT_CONTEXT_HAS_EARLY_MMIO) == 0u)
        return false;
    return ctx->early_mmio.console_base == AARCH64_RP1_HEADER_UART_PA;
}

void aarch64_console_detect_mode(const struct boot_context *ctx)
{
#ifndef OS01_SELFTEST
    s_console_rp1_header = aarch64_console_uses_rp1_header(ctx);
#else
    (void)ctx;
#endif
}

#ifndef OS01_SELFTEST
/* Normal DTB direct GIC SPI handler (level-triggered EOI contract). */
static void aarch64_console_rx_handler(uint32_t intid, uint64_t param,
                                       struct pt_regs *regs)
{
    (void)intid; (void)param; (void)regs;
    struct uart_port *port = aarch64_console_uart_port();
    if (!port)
        return;

    /* Clear the latched PL011 RX/RT status before draining.  Draining
     * first leaves a window where a byte arriving after the final
     * FIFO-empty check is wiped by the later ICR write while still
     * unread, permanently stalling RX. */
    if (port->ops && port->ops->irq_clear)
        port->ops->irq_clear(port);
    (void)serial_core_rx_drain(port);
}

/* RP1 MSI-X callback: drain FIFO without writing full PL011_ICR. */
static void rp1_console_rx_cb(void *arg)
{
    (void)arg;
    struct uart_port *port = aarch64_console_uart_port();
    size_t drained = serial_core_rx_drain(port);
#if defined(AARCH64_RP1_IRQ_DIAGNOSTIC) && AARCH64_RP1_IRQ_DIAGNOSTIC
    __atomic_add_fetch(&s_diag_irq_count, 1UL, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_diag_irq_bytes, (unsigned long)drained, __ATOMIC_RELAXED);
#else
    (void)drained;
#endif
}
#endif

void aarch64_console_diag_tick(void)
{
#if defined(AARCH64_RP1_IRQ_DIAGNOSTIC) && AARCH64_RP1_IRQ_DIAGNOSTIC
    log_info("[rp1-rx] irq=%lu irq_bytes=%lu\n",
             __atomic_load_n(&s_diag_irq_count, __ATOMIC_RELAXED),
             __atomic_load_n(&s_diag_irq_bytes, __ATOMIC_RELAXED));
#endif
}

#ifndef OS01_SELFTEST
static void rp1_attach_fallback(struct uart_port *port, const char *reason)
{
    if (port && port->ops && port->ops->irq_rx_mask)
        (void)port->ops->irq_rx_mask(port);
    serial_core_set_poll_needed(port, true);
    log_warn("aarch64: PL011 console RX fallback (%s), using 100 Hz poll fallback\n",
             reason);
}
#endif

void arch_console_input_attach(struct tty_struct *tty)
{
    if (keyboard_set_tty)
        keyboard_set_tty(tty);

    struct uart_port *port = aarch64_console_uart_port();
#ifdef OS01_SELFTEST
    serial_core_set_tty(port, tty);
    return;
#else
    unsigned long irq_flags = console_irq_save();
    serial_core_set_tty(port, tty);

    if (s_console_rp1_header) {
#if defined(AARCH64_RP1_IRQ_FORCE_POLL) && AARCH64_RP1_IRQ_FORCE_POLL
        rp1_attach_fallback(port, "forced-poll");
        console_irq_restore(irq_flags);
        return;
#endif
        const struct aarch64_rp1_irq_desc *desc = aarch64_rp1_irq_desc_get();
        const struct aarch64_rp1_irq_platform *plat = aarch64_rp1_irq_platform_get();
        if (!desc || !desc->valid || !desc->uart_valid || !plat) {
            rp1_attach_fallback(port, "no-provider");
            console_irq_restore(irq_flags);
            return;
        }

        if (rp1_irq_prepare(desc->uart_source, RP1_IRQ_LEVEL_HIGH,
                            rp1_console_rx_cb, NULL, &s_console_rp1_irq) != 0) {
            rp1_attach_fallback(port, "prepare-failed");
            console_irq_restore(irq_flags);
            return;
        }

#if defined(AARCH64_RP1_IRQ_DIAGNOSTIC) && AARCH64_RP1_IRQ_DIAGNOSTIC
        log_info("[rp1-rx] pre-arm\n");
        {
            uint64_t freq = console_counter_freq();
            uint64_t wait_ticks = (freq / 1000ULL) * 100ULL;
            uint64_t t0 = console_counter_now();
            while ((console_counter_now() - t0) < wait_ticks) {
                if (port && port->ops && port->ops->rx_pending &&
                    port->ops->rx_pending(port))
                    break;
            }
        }
#endif

        if (!port || !port->ops || !port->ops->irq_rx_enable ||
            port->ops->irq_rx_enable(port, UART_IRQ_RX_TIMEOUT) != 0) {
            bool mask_ok = (port && port->ops && port->ops->irq_rx_mask &&
                            port->ops->irq_rx_mask(port) == 0);
            (void)rp1_irq_abort(s_console_rp1_irq, mask_ok);
            s_console_rp1_irq = NULL;
            serial_core_set_poll_needed(port, true);
            log_warn("aarch64: PL011 console RX fallback (imsc-enable-failed), using 100 Hz poll fallback\n");
            console_irq_restore(irq_flags);
            return;
        }

        if (rp1_irq_commit(s_console_rp1_irq) != 0) {
            bool mask_ok = (port && port->ops && port->ops->irq_rx_mask &&
                            port->ops->irq_rx_mask(port) == 0);
            (void)rp1_irq_abort(s_console_rp1_irq, mask_ok);
            s_console_rp1_irq = NULL;
            serial_core_set_poll_needed(port, true);
            log_warn("aarch64: PL011 console RX fallback (commit-failed), using 100 Hz poll fallback\n");
            console_irq_restore(irq_flags);
            return;
        }

        serial_core_set_poll_needed(port, false);
        log_info("aarch64: PL011 console RX armed via RP1 source=%u intid=%u\n",
                 (unsigned)desc->uart_source,
                 (unsigned)rp1_irq_intid(s_console_rp1_irq));
        console_irq_restore(irq_flags);
        return;
    }

    /* QCOM GENI (Dragon Q8B): the ACPI handoff carries no GIC SPI for the
     * console SE (MADT never lists it), so RX inherits the firmware-armed
     * read command and rides the 100 Hz serial_core poll fallback. */
    if (port && port->ops && port->ops->rx_arm) {
        port->ops->rx_arm(port);
        serial_core_set_poll_needed(port, true);
        log_info("aarch64: GENI console RX armed (polled)\n");
        console_irq_restore(irq_flags);
        return;
    }

    uint32_t intid = dtb_pl011_spi();   /* QEMU virt: 33 (SPI 1), from DTB */
    /* GICv3 routes SPIs by full MPIDR (GICD_IROUTER), so no banked target
     * byte is required; GICv2 keeps the validated banked byte. */
    bool target_ok = gic_is_v3() || gic_target_bit_get(0) != 0;
    if (intid == 0 || !target_ok ||
        gic_register_handler(intid, aarch64_console_rx_handler, 0,
                             "pl011-console") != 0) {
        serial_core_set_poll_needed(port, true);
        log_warn("aarch64: PL011 console RX IRQ not armed (intid=%u), using 100 Hz poll fallback\n",
                 intid);
        console_irq_restore(irq_flags);
        return;
    }
    if (gic_irq_configure_cpu(intid, true, 0x00, 0u) != 0) {
        (void)gic_unregister_handler(intid);
        serial_core_set_poll_needed(port, true);
        log_warn("aarch64: PL011 console RX IRQ config failed (intid=%u), using 100 Hz poll fallback\n",
                 intid);
        console_irq_restore(irq_flags);
        return;
    }
    int imsc_rc = -1;
    if (port && port->ops && port->ops->irq_rx_enable)
        imsc_rc = port->ops->irq_rx_enable(port, UART_IRQ_RX_TIMEOUT);
    if (imsc_rc != 0) {
        (void)gic_irq_configure_cpu(intid, false, 0x00, 0u);
        (void)gic_unregister_handler(intid);
        if (port && port->ops && port->ops->irq_rx_mask)
            (void)port->ops->irq_rx_mask(port);
        serial_core_set_poll_needed(port, true);
        log_warn("aarch64: PL011 console RX IRQ enable failed (intid=%u), using 100 Hz poll fallback\n",
                 intid);
        console_irq_restore(irq_flags);
        return;
    }
    serial_core_set_poll_needed(port, false);
    log_info("aarch64: PL011 console RX armed intid=%u\n", intid);
    console_irq_restore(irq_flags);
#endif
}

extern void console_putchar(char c) __attribute__((weak));

void arch_console_putchar(char c)
{
    if (console_putchar)
        console_putchar(c);
    else
        write_serial(c);
}
