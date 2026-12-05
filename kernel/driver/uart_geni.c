/* kernel/driver/uart_geni.c — Arch-neutral polled driver for Qualcomm QUPv3
 * GENI SE UART.
 *
 * Assumes UEFI firmware (SPCR) already configured clocks, GPIOs, and 115200
 * 8N1.  TX is command-per-byte; RX drains the RX FIFO left armed by a
 * UART_START_READ S-command and re-arms it after the transfer completes
 * (upstream Linux qcom_geni_serial console-poll algorithm).  Register set is
 * the bounded RX whitelist only — no clock, power, packing, or stale-timer
 * takeover.
 */
#include <driver/uart_geni.h>
#include <arch/cpu.h>
#include <log/log.h>
#include <errno.h>

#define GENI_SE_STATUS              0x040U
#define GENI_TX_TRANS_LEN           0x270U
#define GENI_M_CMD0                 0x600U
#define GENI_M_IRQ_STATUS           0x610U
#define GENI_M_IRQ_CLEAR            0x618U
#define GENI_TX_FIFO0               0x700U
/* RX whitelist — the only registers the RX path may touch. */
#define GENI_S_CMD0                 0x630U
#define GENI_S_IRQ_STATUS           0x640U
#define GENI_S_IRQ_CLEAR            0x648U
#define GENI_RX_FIFOn               0x780U
#define GENI_RX_FIFO_STATUS         0x804U

#define GENI_M_CMD_ACTIVE           (1U << 0)
#define GENI_M_CMD_DONE             (1U << 0)
#define GENI_S_CMD_ACTIVE           (1U << 12)
#define GENI_UART_START_TX          (1U << 27)
#define GENI_OPCODE_MSK             (0x1FU << 27)
#define GENI_PARAMS_MSK             0x07FFFFFFU
#define GENI_UART_START_READ        0x1U
#define GENI_S_RX_FIFO_LAST_EN      (1U << 27)
#define GENI_RX_FIFO_WC_MSK         0x01FFFFFFU
#define GENI_RX_LAST                (1U << 31)
#define GENI_RX_LAST_BYTE_VALID_MSK (0x7U << 28)
#define GENI_RX_LAST_BYTE_VALID_SHFT 28
#define GENI_BYTES_PER_FIFO_WORD    4U
#define GENI_POLL_LIMIT             100000U

/* Fallback per-driver state if a caller leaves port->priv NULL. */
static struct uart_geni_priv s_default_geni_priv;

static inline struct uart_geni_priv *geni_priv(struct uart_port *port)
{
    if (port && port->priv)
        return (struct uart_geni_priv *)port->priv;
    return &s_default_geni_priv;
}

void uart_geni_priv_reset(struct uart_geni_priv *priv)
{
    if (!priv)
        priv = &s_default_geni_priv;
    priv->rx_word = 0U;
    priv->rx_bytes_left = 0U;
}

#ifdef OS01_HOST_TEST
extern uint32_t geni_host_r32(uint32_t off);
extern void geni_host_w32(uint32_t off, uint32_t v);
static inline uint32_t geni_r32(struct uart_port *port, uint32_t off)
{
    (void)port;
    return geni_host_r32(off);
}
static inline void geni_w32(struct uart_port *port, uint32_t off, uint32_t v)
{
    (void)port;
    geni_host_w32(off, v);
}
#else
static inline uint32_t geni_r32(struct uart_port *port, uint32_t off)
{
    volatile uint32_t *base = (volatile uint32_t *)port->mmio_base;
    return base[off / 4U];
}
static inline void geni_w32(struct uart_port *port, uint32_t off, uint32_t v)
{
    volatile uint32_t *base = (volatile uint32_t *)port->mmio_base;
    base[off / 4U] = v;
}
#endif

static void geni_op_init(struct uart_port *port)
{
    /* Firmware (UEFI SPCR) owns clocks/GPIOs/line settings; do not touch. */
    (void)port;
}

static void geni_op_putc_polled(struct uart_port *port, char c)
{
    if (!port || !port->mmio_base)
        return;
    for (uint32_t i = 0; i < GENI_POLL_LIMIT; ++i) {
        if ((geni_r32(port, GENI_SE_STATUS) & GENI_M_CMD_ACTIVE) == 0U)
            break;
        arch_nop();
    }
    geni_w32(port, GENI_M_IRQ_CLEAR, 0xffffffffU);
    geni_w32(port, GENI_TX_TRANS_LEN, 1U);
    geni_w32(port, GENI_M_CMD0, GENI_UART_START_TX);
    geni_w32(port, GENI_TX_FIFO0, (uint32_t)(uint8_t)c);
    for (uint32_t i = 0; i < GENI_POLL_LIMIT; ++i) {
        if ((geni_r32(port, GENI_M_IRQ_STATUS) & GENI_M_CMD_DONE) != 0U)
            break;
        arch_nop();
    }
    geni_w32(port, GENI_M_IRQ_CLEAR, GENI_M_CMD_DONE);
}

static void geni_rx_issue_read(struct uart_port *port)
{
    uint32_t cmd = geni_r32(port, GENI_S_CMD0);

    cmd &= ~(GENI_OPCODE_MSK | GENI_PARAMS_MSK);
    cmd |= GENI_UART_START_READ << 27;
    geni_w32(port, GENI_S_CMD0, cmd);
}

static void geni_op_rx_arm(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return;
    uint32_t se_status = geni_r32(port, GENI_SE_STATUS);
    uint32_t s_irq = geni_r32(port, GENI_S_IRQ_STATUS);
    uint32_t fifo = geni_r32(port, GENI_RX_FIFO_STATUS);

    log_info("[geni-rx] SE status=%lx s_irq=%lx fifo=%lx\n",
             (unsigned long)se_status, (unsigned long)s_irq,
             (unsigned long)fifo);
    if ((se_status & GENI_S_CMD_ACTIVE) == 0U)
        geni_rx_issue_read(port);
}

static void geni_op_rx_rearm(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return;
    uint32_t s_irq = geni_r32(port, GENI_S_IRQ_STATUS);

    if ((s_irq & GENI_S_RX_FIFO_LAST_EN) != 0U)
        geni_w32(port, GENI_S_IRQ_CLEAR, GENI_S_RX_FIFO_LAST_EN);
    if ((geni_r32(port, GENI_SE_STATUS) & GENI_S_CMD_ACTIVE) == 0U)
        geni_rx_issue_read(port);
}

static bool geni_op_rx_pending(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return false;

    struct uart_geni_priv *priv = geni_priv(port);
    if (priv->rx_bytes_left != 0U)
        return true;

    uint32_t status = geni_r32(port, GENI_RX_FIFO_STATUS);
    uint32_t word_cnt = status & GENI_RX_FIFO_WC_MSK;
    if (word_cnt == 0U)
        return false;

    priv->rx_bytes_left = GENI_BYTES_PER_FIFO_WORD;
    if (word_cnt == 1U && (status & GENI_RX_LAST) != 0U) {
        unsigned valid = (unsigned)((status & GENI_RX_LAST_BYTE_VALID_MSK) >>
                                    GENI_RX_LAST_BYTE_VALID_SHFT);
        if (valid != 0U)
            priv->rx_bytes_left = valid;
    }
    priv->rx_word = geni_r32(port, GENI_RX_FIFOn);
    return true;
}

static int geni_op_rx_getc(struct uart_port *port)
{
    if (!port || !port->mmio_base)
        return -ENODEV;

    struct uart_geni_priv *priv = geni_priv(port);
    if (priv->rx_bytes_left == 0U)
        return -EAGAIN;

    uint8_t c = (uint8_t)priv->rx_word;
    priv->rx_word >>= 8;
    priv->rx_bytes_left--;
    return (int)c;
}

static int geni_op_irq_rx_enable(struct uart_port *port, uint32_t flags)
{
    (void)port;
    (void)flags;
    return -ENODEV;
}

static int geni_op_irq_rx_mask(struct uart_port *port)
{
    (void)port;
    return -ENODEV;
}

const struct uart_ops uart_geni_ops = {
    .init          = geni_op_init,
    .putc_polled   = geni_op_putc_polled,
    .rx_pending    = geni_op_rx_pending,
    .rx_getc       = geni_op_rx_getc,
    .rx_arm        = geni_op_rx_arm,
    .rx_rearm      = geni_op_rx_rearm,
    .irq_rx_enable = geni_op_irq_rx_enable,
    .irq_rx_mask   = geni_op_irq_rx_mask,
    .irq_clear     = NULL,
};
