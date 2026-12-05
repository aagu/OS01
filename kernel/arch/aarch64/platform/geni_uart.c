/* Minimal polled driver for Qualcomm QUPv3 GENI SE UART.
 * Assumes UEFI firmware (SPCR) already configured clocks, GPIOs, and 115200 8N1.
 * TX is command-per-byte; RX drains the RX FIFO left armed by a UART_START_READ
 * S-command and re-arms it after the transfer completes (upstream Linux
 * qcom_geni_serial console-poll algorithm).  Register set is the bounded RX
 * whitelist only — no clock, power, packing or stale-timer takeover: the SE
 * inherits the firmware's line configuration. */
#include <arch/aarch64/uart.h>
#include <arch/cpu.h>
#include <log/log.h>

#define GENI_SE_STATUS          0x040U
#define GENI_TX_TRANS_LEN       0x270U
#define GENI_M_CMD0             0x600U
#define GENI_M_IRQ_STATUS       0x610U
#define GENI_M_IRQ_CLEAR        0x618U
#define GENI_TX_FIFO0           0x700U
/* RX whitelist — the only registers the RX path may touch. */
#define GENI_S_CMD0             0x630U
#define GENI_S_IRQ_STATUS       0x640U
#define GENI_S_IRQ_CLEAR        0x648U
#define GENI_RX_FIFOn           0x780U
#define GENI_RX_FIFO_STATUS     0x804U

#define GENI_M_CMD_ACTIVE       (1U << 0)
#define GENI_M_CMD_DONE         (1U << 0)
#define GENI_S_CMD_ACTIVE       (1U << 12)   /* SE_GENI_STATUS.S_GENI_CMD_ACTIVE */
#define GENI_UART_START_TX      (1U << 27)
#define GENI_OPCODE_MSK         (0x1FU << 27)
#define GENI_PARAMS_MSK         0x07FFFFFFU
#define GENI_UART_START_READ    0x1U
#define GENI_S_RX_FIFO_LAST_EN  (1U << 27)   /* S_IRQ transfer-complete latch */
#define GENI_RX_FIFO_WC_MSK     0x01FFFFFFU
#define GENI_RX_LAST            (1U << 31)
#define GENI_RX_LAST_BYTE_VALID_MSK (0x7U << 28)
#define GENI_RX_LAST_BYTE_VALID_SHFT 28
#define GENI_BYTES_PER_FIFO_WORD 4U          /* firmware console packs 8-bit x4 */
#define GENI_POLL_LIMIT         100000U

#ifdef OS01_HOST_TEST
extern uint32_t geni_host_r32(uint32_t off);
extern void geni_host_w32(uint32_t off, uint32_t v);
static inline uint32_t geni_r32(volatile uint32_t *base, uint32_t off)
{
    (void)base;
    return geni_host_r32(off);
}
static inline void geni_w32(volatile uint32_t *base, uint32_t off, uint32_t v)
{
    (void)base;
    geni_host_w32(off, v);
}
#else
static inline uint32_t geni_r32(volatile uint32_t *base, uint32_t off)
{
    return base[off / 4U];
}
static inline void geni_w32(volatile uint32_t *base, uint32_t off, uint32_t v)
{
    base[off / 4U] = v;
}
#endif

void aarch64_geni_uart_putc(volatile uint32_t *base, char c)
{
    for (uint32_t i = 0; i < GENI_POLL_LIMIT; ++i) {
        if ((geni_r32(base, GENI_SE_STATUS) & GENI_M_CMD_ACTIVE) == 0U)
            break;
        arch_nop();
    }
    geni_w32(base, GENI_M_IRQ_CLEAR, 0xffffffffU);
    geni_w32(base, GENI_TX_TRANS_LEN, 1U);
    geni_w32(base, GENI_M_CMD0, GENI_UART_START_TX);
    geni_w32(base, GENI_TX_FIFO0, (uint32_t)(uint8_t)c);
    for (uint32_t i = 0; i < GENI_POLL_LIMIT; ++i) {
        if ((geni_r32(base, GENI_M_IRQ_STATUS) & GENI_M_CMD_DONE) != 0U)
            break;
        arch_nop();
    }
    geni_w32(base, GENI_M_IRQ_CLEAR, GENI_M_CMD_DONE);
}

/* ── Polled RX ── Bytes leave the FIFO packed into 32-bit words (LSB first).
 * One popped word is cached so callers drain byte-at-a-time through
 * rx_pending()/rx_get() pairs, mirroring the PL011 FR/DR surface. */

static uint32_t s_rx_word;
static unsigned s_rx_bytes_left;

#ifdef OS01_HOST_TEST
void aarch64_geni_uart_test_reset(void)
{
    s_rx_word = 0;
    s_rx_bytes_left = 0;
}
#endif

/* Issue UART_START_READ on the secondary sequencer when it is idle. */
static void geni_rx_issue_read(volatile uint32_t *base)
{
    uint32_t cmd = geni_r32(base, GENI_S_CMD0);

    cmd &= ~(GENI_OPCODE_MSK | GENI_PARAMS_MSK);
    cmd |= GENI_UART_START_READ << 27;
    geni_w32(base, GENI_S_CMD0, cmd);
}

/* Attach-time: read-only probe of the firmware-inherited RX state, then arm
 * the read command if the secondary sequencer is idle (firmware that left RX
 * armed keeps running untouched).  One diagnostic line per boot. */
void aarch64_geni_uart_rx_arm(volatile uint32_t *base)
{
    uint32_t se_status = geni_r32(base, GENI_SE_STATUS);
    uint32_t s_irq = geni_r32(base, GENI_S_IRQ_STATUS);
    uint32_t fifo = geni_r32(base, GENI_RX_FIFO_STATUS);

    log_info("[geni-rx] SE status=%lx s_irq=%lx fifo=%lx\n",
             (unsigned long)se_status, (unsigned long)s_irq,
             (unsigned long)fifo);
    if ((se_status & GENI_S_CMD_ACTIVE) == 0U)
        geni_rx_issue_read(base);
}

/* Per-drain tail: clear the transfer-complete latch, then re-arm when the
 * sequencer went idle (stale timeout or transfer length reached). */
void aarch64_geni_uart_rx_rearm(volatile uint32_t *base)
{
    uint32_t s_irq = geni_r32(base, GENI_S_IRQ_STATUS);

    if ((s_irq & GENI_S_RX_FIFO_LAST_EN) != 0U)
        geni_w32(base, GENI_S_IRQ_CLEAR, GENI_S_RX_FIFO_LAST_EN);
    if ((geni_r32(base, GENI_SE_STATUS) & GENI_S_CMD_ACTIVE) == 0U)
        geni_rx_issue_read(base);
}

bool aarch64_geni_uart_rx_pending(volatile uint32_t *base)
{
    uint32_t status;
    uint32_t word_cnt;

    if (s_rx_bytes_left != 0U)
        return true;
    status = geni_r32(base, GENI_RX_FIFO_STATUS);
    word_cnt = status & GENI_RX_FIFO_WC_MSK;
    if (word_cnt == 0U)
        return false;
    s_rx_bytes_left = GENI_BYTES_PER_FIFO_WORD;
    if (word_cnt == 1U && (status & GENI_RX_LAST) != 0U) {
        /* Partial final word of the read transfer; 0 means 4 valid bytes. */
        unsigned valid = (unsigned)((status & GENI_RX_LAST_BYTE_VALID_MSK) >>
                                    GENI_RX_LAST_BYTE_VALID_SHFT);
        if (valid != 0U)
            s_rx_bytes_left = valid;
    }
    s_rx_word = geni_r32(base, GENI_RX_FIFOn);
    return true;
}

char aarch64_geni_uart_rx_get(volatile uint32_t *base)
{
    char c;

    (void)base;
    c = (char)(uint8_t)s_rx_word;
    s_rx_word >>= 8;
    s_rx_bytes_left--;
    return c;
}
