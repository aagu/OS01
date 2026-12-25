/* @os01-test
 * id: test_aarch64_geni_console
 * layer: host
 * subsystem: drivers
 * timing: strict
 * tier: nightly
 * link: geni-console
 * scenarios: [driver.aarch64.geni_console]
 */
#include "test_framework.h"
#include <arch/console.h>
#include <arch/aarch64/console.h>
#include <arch/aarch64/uart.h>
#include <driver/uart.h>
#include <arch/aarch64/acpi.h>
#include <arch/aarch64/rp1_pcie.h>
#include <arch/aarch64/rp1_irq.h>
#include <arch/aarch64/gic.h>
#include <core/bootinfo.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Polymorphic uart_ops test helpers over the active console uart_port. */
static bool test_console_rx_pending(void)
{
    struct uart_port *port = aarch64_console_uart_port();
    return port && port->ops && port->ops->rx_pending && port->ops->rx_pending(port);
}
static uint32_t test_console_rx_getc(void)
{
    struct uart_port *port = aarch64_console_uart_port();
    int ch = (port && port->ops && port->ops->rx_getc) ? port->ops->rx_getc(port) : -1;
    return (ch < 0) ? 0U : (uint32_t)(uint8_t)ch;
}
static void test_console_rx_arm(void)
{
    struct uart_port *port = aarch64_console_uart_port();
    if (port && port->ops && port->ops->rx_arm)
        port->ops->rx_arm(port);
}
static void test_console_rx_rearm(void)
{
    struct uart_port *port = aarch64_console_uart_port();
    if (port && port->ops && port->ops->rx_rearm)
        port->ops->rx_rearm(port);
}

/* ── Fake GENI SE registers + RX FIFO (hardware semantics) ────────────── */
#define SE_STATUS_OFF           0x040U
#define SE_S_CMD0_OFF           0x630U
#define SE_S_IRQ_STATUS_OFF     0x640U
#define SE_S_IRQ_CLEAR_OFF      0x648U
#define SE_RX_FIFO_OFF          0x780U
#define SE_RX_FIFO_STATUS_OFF   0x804U

#define S_CMD_ACTIVE            (1U << 12)
#define S_RX_FIFO_LAST_EN       (1U << 27)
#define RX_LAST                 (1U << 31)
#define RX_LAST_BYTE_VALID_SHFT 28
#define START_READ_CMD          0x08000000U  /* UART_START_READ(0x1) << 27 */

/* Control registers (STATUS / S_CMD0 / S_IRQ_*) live in g_se[]; the RX FIFO
 * is modelled separately because reading a word must drain the count and
 * RX_LAST only applies while the transfer-final word is still queued. */
#define SE_IDX_STATUS 0U
#define SE_IDX_CMD0 1U
#define SE_IDX_S_IRQ_STATUS 2U
#define SE_IDX_S_IRQ_CLEAR 3U

static uint32_t g_se[4];
static uint32_t g_fifo_words[8];
static unsigned g_fifo_head, g_fifo_tail; /* queued words */
static bool g_fifo_last;                  /* final queued word is transfer-last */
static unsigned g_last_valid;             /* valid bytes in that final word */
static uint32_t g_s_irq_clear_writes;
static uint32_t g_s_cmd0_writes;

uint32_t geni_host_r32(uint32_t off)
{
    if (off == SE_STATUS_OFF)
        return g_se[SE_IDX_STATUS];
    if (off == SE_S_CMD0_OFF)
        return g_se[SE_IDX_CMD0];
    if (off == SE_S_IRQ_STATUS_OFF)
        return g_se[SE_IDX_S_IRQ_STATUS];
    if (off == SE_S_IRQ_CLEAR_OFF)
        return g_se[SE_IDX_S_IRQ_CLEAR];
    if (off == SE_RX_FIFO_STATUS_OFF) {
        unsigned wc = g_fifo_tail - g_fifo_head;
        if (wc == 0U)
            return 0U;
        if (g_fifo_last && wc == 1U)
            return wc | RX_LAST |
                   ((g_last_valid & 0x7U) << RX_LAST_BYTE_VALID_SHFT);
        return wc;
    }
    if (off == SE_RX_FIFO_OFF) {
        if (g_fifo_head >= g_fifo_tail)
            return 0U;
        return g_fifo_words[(g_fifo_head++) % (sizeof(g_fifo_words) /
                                               sizeof(g_fifo_words[0]))];
    }
    return 0U;
}

void geni_host_w32(uint32_t off, uint32_t v)
{
    if (off == SE_S_IRQ_CLEAR_OFF)
        g_s_irq_clear_writes++;
    if (off == SE_S_CMD0_OFF)
        g_s_cmd0_writes++;
    if (off == SE_STATUS_OFF)
        g_se[SE_IDX_STATUS] = v;
    if (off == SE_S_CMD0_OFF)
        g_se[SE_IDX_CMD0] = v;
    if (off == SE_S_IRQ_STATUS_OFF)
        g_se[SE_IDX_S_IRQ_STATUS] = v;
    if (off == SE_S_IRQ_CLEAR_OFF)
        g_se[SE_IDX_S_IRQ_CLEAR] = v;
}

/* ── Fake PL011 MMIO (must stay untouched on the GENI path) ───────────── */
static unsigned g_pl011_reads;
static unsigned g_pl011_writes;

uint32_t pl011_host_r32(uint32_t off)
{
    g_pl011_reads++;
    if (off == 0x18U) /* FR: RX FIFO always empty (RXFE set) */
        return 1U << 4;
    return 0U;
}

void pl011_host_w32(uint32_t off, uint32_t v)
{
    (void)off;
    (void)v;
    g_pl011_writes++;
}

/* ── Fake TTY + console environment ───────────────────────────────────── */
static char g_tty_buf[128];
static unsigned g_tty_len;
static struct tty_struct *g_fake_tty = (struct tty_struct *)0x1234;
static bool g_acpi_geni;   /* stubbed aarch64_acpi_parse reports GENI SPCR */

static void fifo_load(const uint32_t *words, unsigned n, bool last,
                      unsigned last_valid)
{
    g_fifo_head = 0;
    g_fifo_tail = 0;
    g_fifo_last = false;
    g_last_valid = 0;
    for (unsigned i = 0; i < n && i < 8U; ++i)
        g_fifo_words[g_fifo_tail++] = words[i];
    g_fifo_last = last;
    g_last_valid = last_valid;
}

int g_log_level = 3;
void _log_info_impl(const char *fmt, ...) { (void)fmt; }
void _log_warn_impl(const char *fmt, ...) { (void)fmt; }
void _log_err_impl(const char *fmt, ...) { (void)fmt; }

uint64_t dtb_pl011_base(void) { return UINT64_C(0x0a980000); }
uint32_t dtb_pl011_spi(void) { return 0U; }
uint32_t dtb_pl011_clock(void) { return 0U; }
int aarch64_acpi_parse(uint64_t rsdp, uint64_t max_phys,
                       struct aarch64_acpi_info *out,
                       uint64_t *cpu_mpidr, uint32_t cpu_mpidr_capacity)
{
    (void)rsdp; (void)max_phys; (void)cpu_mpidr; (void)cpu_mpidr_capacity;
    if (!g_acpi_geni || !out)
        return -1;
    out->spcr_iface = 0x13u;
    return 0;
}
bool aarch64_boot_console_firmware_configured(void) { return true; }
uint64_t aarch64_boot_early_console_pa(void) { return UINT64_C(0x0a980000); }


void tty_push_input(struct tty_struct *tty, char c)
{
    if (tty == g_fake_tty && g_tty_len < sizeof(g_tty_buf))
        g_tty_buf[g_tty_len++] = c;
}

uint64_t rp1_console_test_now(void) { return 0U; }
uint64_t rp1_console_test_freq(void) { return 54000000ULL; }

const struct aarch64_rp1_irq_desc *aarch64_rp1_irq_desc_get(void) { return NULL; }
const struct aarch64_rp1_irq_platform *aarch64_rp1_irq_platform_get(void) { return NULL; }
int rp1_irq_prepare(uint32_t source, enum rp1_irq_trigger trigger,
                    rp1_irq_handler_fn fn, void *arg, struct rp1_irq **out)
{
    (void)source; (void)trigger; (void)fn; (void)arg;
    *out = NULL;
    return -ENODEV;
}
int rp1_irq_commit(struct rp1_irq *irq) { (void)irq; return -ENODEV; }
int rp1_irq_abort(struct rp1_irq *irq, bool device_mask_verified)
{
    (void)irq; (void)device_mask_verified;
    return -EIO;
}
uint32_t rp1_irq_intid(const struct rp1_irq *irq) { (void)irq; return 0U; }

uint8_t gic_target_bit_get(uint32_t cpu) { (void)cpu; return 0U; }
int gic_register_handler(uint32_t intid, gic_handler_fn fn, uint64_t param, const char *name)
{
    (void)intid; (void)fn; (void)param; (void)name;
    return 0;
}
int gic_unregister_handler(uint32_t intid) { (void)intid; return 0; }
int gic_irq_configure(uint32_t intid, bool enable, uint8_t prio, uint8_t targets)
{
    (void)intid; (void)enable; (void)prio; (void)targets;
    return 0;
}
bool gic_is_v3(void) { return true; }
int gic_irq_configure_cpu(uint32_t intid, bool enable, uint8_t prio, uint32_t cpu)
{
    (void)intid; (void)enable; (void)prio; (void)cpu;
    return 0;
}

static void reset_env(bool acpi_geni)
{
    memset(g_se, 0, sizeof(g_se));
    g_s_irq_clear_writes = 0;
    g_s_cmd0_writes = 0;
    g_pl011_reads = 0;
    g_pl011_writes = 0;
    memset(g_tty_buf, 0, sizeof(g_tty_buf));
    g_tty_len = 0;
    g_acpi_geni = acpi_geni;

    extern void aarch64_console_test_reset(void);
    extern void aarch64_geni_uart_test_reset(void);
    aarch64_console_test_reset();
    aarch64_geni_uart_test_reset();
}

static void select_geni_uart(void)
{
    struct boot_context ctx;

    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    aarch64_uart_select_from_handoff(&ctx);
    assert_true(aarch64_uart_is_geni());
}

static void test_geni_uart_type_selection(void)
{
    struct boot_context ctx;

    /* ACPI-only handoff with a GENI SPCR selects the GENI UART. */
    reset_env(true);
    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    aarch64_uart_select_from_handoff(&ctx);
    assert_true(aarch64_uart_is_geni());

    /* DTB handoff keeps the PL011 path even with a parseable ACPI. */
    reset_env(true);
    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_DTB;
    aarch64_uart_select_from_handoff(&ctx);
    assert_false(aarch64_uart_is_geni());

    /* No ACPI keeps PL011. */
    reset_env(true);
    boot_context_init(&ctx);
    aarch64_uart_select_from_handoff(&ctx);
    assert_false(aarch64_uart_is_geni());
}

static void test_geni_rx_word_drain(void)
{
    /* One full FIFO word drains LSB-first into four bytes. */
    static const uint32_t words[1] = { 0x44434241U };

    reset_env(true);
    select_geni_uart();
    fifo_load(words, 1U, false, 0U); /* wc=1, not last */
    assert_true(test_console_rx_pending());
    assert_eq('A', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('B', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('C', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('D', test_console_rx_getc());
    assert_false(test_console_rx_pending());
    /* The PL011 register surface stayed silent. */
    assert_eq(0U, g_pl011_reads);
    assert_eq(0U, g_pl011_writes);
}

static void test_geni_rx_partial_last_word(void)
{
    static const uint32_t words[1] = { 0x00004241U };

    reset_env(true);
    select_geni_uart();
    /* wc=1 + RX_LAST + 2 valid bytes: only 'A'/'B' leave the word. */
    fifo_load(words, 1U, true, 2U);
    assert_true(test_console_rx_pending());
    assert_eq('A', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('B', test_console_rx_getc());
    assert_false(test_console_rx_pending());
}

static void test_geni_rx_last_zero_valid_means_full_word(void)
{
    static const uint32_t words[1] = { 0x44434241U };

    reset_env(true);
    select_geni_uart();
    /* RX_LAST with BYTE_VALID=0 is treated as a full 4-byte word. */
    fifo_load(words, 1U, true, 0U);
    assert_true(test_console_rx_pending());
    assert_eq('A', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('B', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('C', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('D', test_console_rx_getc());
    assert_false(test_console_rx_pending());
}

static void test_geni_rx_rearm(void)
{
    reset_env(true);
    select_geni_uart();

    /* Idle sequencer: re-arm issues UART_START_READ (params+opcode cleared). */
    g_se[SE_IDX_STATUS] = 0U;
    g_se[SE_IDX_S_IRQ_STATUS] = S_RX_FIFO_LAST_EN;
    g_se[SE_IDX_CMD0] = 0x5A5A5A5AU;
    g_se[SE_IDX_S_IRQ_CLEAR] = 0U;
    test_console_rx_rearm();
    assert_eq(1U, g_s_irq_clear_writes);
    assert_eq(S_RX_FIFO_LAST_EN, g_se[SE_IDX_S_IRQ_CLEAR]);
    assert_eq(START_READ_CMD, g_se[SE_IDX_CMD0]);

    /* Busy sequencer: the latch still clears but no command is issued. */
    g_se[SE_IDX_STATUS] = S_CMD_ACTIVE;
    g_se[SE_IDX_S_IRQ_STATUS] = S_RX_FIFO_LAST_EN;
    g_se[SE_IDX_CMD0] = 0x5A5A5A5AU;
    g_se[SE_IDX_S_IRQ_CLEAR] = 0U;
    unsigned clears = g_s_irq_clear_writes;
    unsigned writes = g_s_cmd0_writes;
    test_console_rx_rearm();
    assert_eq(clears + 1U, g_s_irq_clear_writes);
    assert_eq(writes, g_s_cmd0_writes);
    assert_eq(0x5A5A5A5AU, g_se[SE_IDX_CMD0]);

    /* No latch pending on an idle sequencer still re-arms the read. */
    g_se[SE_IDX_STATUS] = 0U;
    g_se[SE_IDX_S_IRQ_STATUS] = 0U;
    g_se[SE_IDX_CMD0] = 0U;
    writes = g_s_cmd0_writes;
    test_console_rx_rearm();
    assert_eq(writes + 1U, g_s_cmd0_writes);
    assert_eq(START_READ_CMD, g_se[SE_IDX_CMD0]);
}

static void test_geni_rx_arm_probe(void)
{
    /* Idle firmware sequencer: attach arms the read command. */
    reset_env(true);
    select_geni_uart();
    g_se[SE_IDX_STATUS] = 0U;
    test_console_rx_arm();
    assert_eq(START_READ_CMD, g_se[SE_IDX_CMD0]);

    /* Firmware-armed sequencer: attach must not touch S_CMD0. */
    reset_env(true);
    select_geni_uart();
    g_se[SE_IDX_STATUS] = S_CMD_ACTIVE;
    g_se[SE_IDX_CMD0] = 0xDEADBEEFU;
    test_console_rx_arm();
    assert_eq(0xDEADBEEFU, g_se[SE_IDX_CMD0]);
    assert_eq(0U, g_s_cmd0_writes);
}

static void test_geni_console_attach_and_poll(void)
{
    static const uint32_t one_word[1] = { 0x0000005AU };
    static const uint32_t burst[2] = { 0x31313131U, 0x32323232U };
    struct boot_context ctx;

    /* Full console path: ACPI GENI handoff -> attach arms RX -> poll drains. */
    reset_env(true);
    select_geni_uart();
    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_EARLY_MMIO |
                BOOT_CONTEXT_CONSOLE_FIRMWARE_CONFIGURED;
    ctx.early_mmio.console_base = UINT64_C(0x0a980000);
    aarch64_console_detect_mode(&ctx);
    assert_false(aarch64_console_uses_rp1_header(&ctx));

    arch_console_input_attach(g_fake_tty);
    assert_eq(START_READ_CMD, g_se[SE_IDX_CMD0]); /* armed at attach */

    /* Empty FIFO: the poll tick is a no-op. */
    serial_core_poll_all();
    assert_eq(0U, g_tty_len);

    /* One typed byte (last word, 1 valid byte) arrives; the poll drains it
     * and the re-arm tail re-issues the read after clearing the latch. */
    g_se[SE_IDX_S_IRQ_STATUS] = S_RX_FIFO_LAST_EN;
    fifo_load(one_word, 1U, true, 1U);
    serial_core_poll_all();
    assert_eq(1U, g_tty_len);
    assert_eq('Z', g_tty_buf[0]);
    assert_eq(S_RX_FIFO_LAST_EN, g_se[SE_IDX_S_IRQ_CLEAR]);
    assert_eq(START_READ_CMD, g_se[SE_IDX_CMD0]);

    /* A burst of two words queued in one tick drains in order. */
    g_tty_len = 0;
    g_se[SE_IDX_S_IRQ_STATUS] = 0U;
    fifo_load(burst, 2U, false, 0U);
    assert_true(test_console_rx_pending());
    assert_eq('1', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('1', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('1', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('1', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('2', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('2', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('2', test_console_rx_getc());
    assert_true(test_console_rx_pending());
    assert_eq('2', test_console_rx_getc());
    assert_false(test_console_rx_pending());
}

static void test_pl011_type_avoids_geni_mmio(void)
{
    struct boot_context ctx;

    /* PL011 handoff: the console attach/poll path never writes GENI SE
     * registers (DTB intid=0 falls back to the poll, drains via FR/DR). */
    reset_env(false);
    boot_context_init(&ctx);
    ctx.flags = BOOT_CONTEXT_HAS_ACPI;
    aarch64_uart_select_from_handoff(&ctx);
    assert_false(aarch64_uart_is_geni());
    aarch64_console_detect_mode(&ctx);
    arch_console_input_attach(g_fake_tty);
    assert_eq(0U, g_s_cmd0_writes);
    assert_eq(0U, g_s_irq_clear_writes);
    serial_core_poll_all();
    assert_eq(0U, g_tty_len);
    assert_eq(0U, g_s_cmd0_writes);
}

HOST_CASE(aarch64_geni_console, test_geni_uart_type_selection, NULL, test_geni_uart_type_selection, NULL);
HOST_CASE(aarch64_geni_console, test_geni_rx_word_drain, NULL, test_geni_rx_word_drain, NULL);
HOST_CASE(aarch64_geni_console, test_geni_rx_partial_last_word, NULL, test_geni_rx_partial_last_word, NULL);
HOST_CASE(aarch64_geni_console, test_geni_rx_last_zero_valid_means_full_word, NULL, test_geni_rx_last_zero_valid_means_full_word, NULL);
HOST_CASE(aarch64_geni_console, test_geni_rx_rearm, NULL, test_geni_rx_rearm, NULL);
HOST_CASE(aarch64_geni_console, test_geni_rx_arm_probe, NULL, test_geni_rx_arm_probe, NULL);
HOST_CASE(aarch64_geni_console, test_geni_console_attach_and_poll, NULL, test_geni_console_attach_and_poll, NULL);
HOST_CASE(aarch64_geni_console, test_pl011_type_avoids_geni_mmio, NULL, test_pl011_type_avoids_geni_mmio, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
