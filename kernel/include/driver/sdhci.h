#ifndef _DRIVER_SDHCI_H
#define _DRIVER_SDHCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Standard SDHCI Host Controller Specification v3.0 register offsets */
#define SDHCI_DMA_ADDRESS         0x00u
#define SDHCI_BLOCK_SIZE          0x04u
#define SDHCI_BLOCK_COUNT         0x06u
#define SDHCI_ARGUMENT            0x08u
#define SDHCI_TRANSFER_MODE       0x0Cu
#define SDHCI_COMMAND             0x0Eu
#define SDHCI_RESPONSE_0          0x10u
#define SDHCI_RESPONSE_1          0x14u
#define SDHCI_RESPONSE_2          0x18u
#define SDHCI_RESPONSE_3          0x1Cu
#define SDHCI_BUFFER_DATA_PORT    0x20u
#define SDHCI_PRESENT_STATE       0x24u
#define SDHCI_HOST_CONTROL        0x28u
#define SDHCI_POWER_CONTROL       0x29u
#define SDHCI_BLOCK_GAP_CONTROL   0x2Au
#define SDHCI_WAKE_UP_CONTROL     0x2Bu
#define SDHCI_CLOCK_CONTROL       0x2Cu
#define SDHCI_TIMEOUT_CONTROL     0x2Eu
#define SDHCI_SOFTWARE_RESET      0x2Fu
#define SDHCI_INT_STATUS          0x30u
#define SDHCI_ERR_INT_STATUS      0x32u
#define SDHCI_INT_ENABLE          0x34u
#define SDHCI_SIGNAL_ENABLE       0x38u
#define SDHCI_ACMD12_ERR          0x3Cu
#define SDHCI_HOST_CONTROL2       0x3Eu
#define SDHCI_CAPABILITIES        0x40u
#define SDHCI_CAPABILITIES_1      0x44u
#define SDHCI_ADMA_ERROR          0x54u
#define SDHCI_ADMA_ADDRESS_LO     0x58u
#define SDHCI_ADMA_ADDRESS_HI     0x5Cu
#define SDHCI_HOST_VERSION        0xFEu

/* SDHCI_SOFTWARE_RESET bits */
#define SDHCI_RESET_ALL           0x01u
#define SDHCI_RESET_CMD           0x02u
#define SDHCI_RESET_DATA          0x04u

/* SDHCI_PRESENT_STATE bits */
#define SDHCI_CMD_INHIBIT         (1u << 0)
#define SDHCI_DATA_INHIBIT        (1u << 1)
#define SDHCI_SPACE_AVAILABLE     (1u << 10)
#define SDHCI_DATA_AVAILABLE      (1u << 11)
#define SDHCI_CARD_PRESENT        (1u << 16)
#define SDHCI_CARD_STATE_STABLE   (1u << 17)
#define SDHCI_CARD_DETECT_PIN     (1u << 18)
#define SDHCI_WRITE_PROTECT       (1u << 19)
#define SDHCI_DAT0_LINE_LEVEL     (1u << 20)

/* SDHCI_TRANSFER_MODE bits */
#define SDHCI_TRNS_DMA            (1u << 0)
#define SDHCI_TRNS_BLK_CNT_EN     (1u << 1)
#define SDHCI_TRNS_ACMD12         (1u << 2)
#define SDHCI_TRNS_READ           (1u << 4)
#define SDHCI_TRNS_MULTI          (1u << 5)

/* SDHCI_COMMAND bits */
#define SDHCI_CMD_RESP_NONE       0x00u
#define SDHCI_CMD_RESP_LONG       0x01u
#define SDHCI_CMD_RESP_SHORT      0x02u
#define SDHCI_CMD_RESP_SHORT_BUSY 0x03u
#define SDHCI_CMD_CRC             0x08u
#define SDHCI_CMD_INDEX           0x10u
#define SDHCI_CMD_DATA            0x20u
#define SDHCI_MAKE_CMD(c, f)      ((uint16_t)((((uint16_t)(c) & 0x3Fu) << 8) | ((uint16_t)(f) & 0xFFu)))

/* SDHCI_HOST_CONTROL bits */
#define SDHCI_CTRL_4BITBUS        (1u << 1)
#define SDHCI_CTRL_HISPD          (1u << 2)
#define SDHCI_CTRL_DMA_MASK       (3u << 3)
#define SDHCI_CTRL_SDMA           (0u << 3)
#define SDHCI_CTRL_ADMA32         (2u << 3)
#define SDHCI_CTRL_ADMA64         (3u << 3)

/* SDHCI_POWER_CONTROL bits */
#define SDHCI_POWER_ON            0x01u
#define SDHCI_POWER_180           0x0Au
#define SDHCI_POWER_300           0x0Cu
#define SDHCI_POWER_330           0x0Eu

/* SDHCI_CLOCK_CONTROL bits */
#define SDHCI_CLOCK_INT_EN        (1u << 0)
#define SDHCI_CLOCK_INT_STABLE    (1u << 1)
#define SDHCI_CLOCK_CARD_EN       (1u << 2)
#define SDHCI_DIV_SHIFT           8u
#define SDHCI_DIV_HI_SHIFT        6u
#define SDHCI_DIV_MASK            0xFFu
#define SDHCI_DIV_HI_MASK         0x300u

/* SDHCI_HOST_CONTROL2 bits */
#define SDHCI_CTRL2_UHS_MASK      0x0007u
#define SDHCI_CTRL2_UHS_SDR12     0x0000u
#define SDHCI_CTRL2_UHS_SDR25     0x0001u
#define SDHCI_CTRL2_UHS_SDR50     0x0002u
#define SDHCI_CTRL2_UHS_SDR104    0x0003u
#define SDHCI_CTRL2_1V8_SIG       (1u << 3)
#define SDHCI_CTRL2_HOST_VER4     (1u << 12)

/* SDHCI_INT_STATUS / INT_ENABLE / SIGNAL_ENABLE bits */
#define SDHCI_INT_RESPONSE        (1u << 0)
#define SDHCI_INT_DATA_END        (1u << 1)
#define SDHCI_INT_BLK_GAP         (1u << 2)
#define SDHCI_INT_DMA_END         (1u << 3)
#define SDHCI_INT_SPACE_AVAIL     (1u << 4)
#define SDHCI_INT_DATA_AVAIL      (1u << 5)
#define SDHCI_INT_CARD_INSERT     (1u << 6)
#define SDHCI_INT_CARD_REMOVE     (1u << 7)
#define SDHCI_INT_ERROR           (1u << 15)
#define SDHCI_INT_TIMEOUT         (1u << 16)
#define SDHCI_INT_CRC             (1u << 17)
#define SDHCI_INT_END_BIT         (1u << 18)
#define SDHCI_INT_INDEX           (1u << 19)
#define SDHCI_INT_DATA_TIMEOUT    (1u << 20)
#define SDHCI_INT_DATA_CRC        (1u << 21)
#define SDHCI_INT_DATA_END_BIT    (1u << 22)
#define SDHCI_INT_BUS_POWER       (1u << 23)
#define SDHCI_INT_ACMD12ERR       (1u << 24)
#define SDHCI_INT_ADMA_ERROR      (1u << 25)

#define SDHCI_INT_CMD_ERR_MASK \
    (SDHCI_INT_TIMEOUT | SDHCI_INT_CRC | SDHCI_INT_END_BIT | SDHCI_INT_INDEX)
#define SDHCI_INT_DATA_ERR_MASK \
    (SDHCI_INT_DATA_TIMEOUT | SDHCI_INT_DATA_CRC | SDHCI_INT_DATA_END_BIT | SDHCI_INT_ADMA_ERROR)
#define SDHCI_INT_ALL_ERR_MASK \
    (SDHCI_INT_ERROR | SDHCI_INT_CMD_ERR_MASK | SDHCI_INT_DATA_ERR_MASK | \
     SDHCI_INT_BUS_POWER | SDHCI_INT_ACMD12ERR)

/* Capabilities bits */
#define SDHCI_CAP_BASE_CLK_SHIFT  8u
#define SDHCI_CAP_BASE_CLK_MASK   0xFFu
#define SDHCI_CAP_ADMA2           (1u << 19)
#define SDHCI_CAP_HIGHSPEED       (1u << 21)
#define SDHCI_CAP_64BIT_BUS       (1u << 28)

/* Host quirks */
#define SDHCI_QUIRK_BROKEN_CARD_DETECTION  (1u << 0)
#define SDHCI_QUIRK_RESET_CMD_BEFORE_SEND  (1u << 1)

/* Transfer limits */
#define SDHCI_BLOCK_SIZE_DEFAULT  512u
#define SDHCI_MAX_BLOCKS_PER_XFER 128u
#define SDHCI_ADMA2_MAX_PAGES     16u

/* Command flags */
#define SDHCI_CMD_FLAG_RESP_NONE  (0u << 0)
#define SDHCI_CMD_FLAG_RESP_R1    (1u << 0)
#define SDHCI_CMD_FLAG_RESP_R1B   (2u << 0)
#define SDHCI_CMD_FLAG_RESP_R2    (3u << 0)
#define SDHCI_CMD_FLAG_RESP_R3    (4u << 0)
#define SDHCI_CMD_FLAG_RESP_R6    (5u << 0)
#define SDHCI_CMD_FLAG_RESP_R7    (6u << 0)
#define SDHCI_CMD_FLAG_RESP_MASK  0x0Fu

/* Data flags */
#define SDHCI_DATA_READ           (1u << 0)
#define SDHCI_DATA_WRITE          (1u << 1)

/* SDHCI v3.0 64-bit ADMA2 descriptor (12 bytes, HOST_VER4_ENABLE = 0) */
#define SDHCI_ADMA2_DESC_VALID    (1u << 0)
#define SDHCI_ADMA2_DESC_END      (1u << 1)
#define SDHCI_ADMA2_DESC_INT      (1u << 2)
#define SDHCI_ADMA2_DESC_ACT_NOP  (0u << 4)
#define SDHCI_ADMA2_DESC_ACT_TRAN (2u << 4)
#define SDHCI_ADMA2_DESC_ACT_LINK (3u << 4)
#define SDHCI_ADMA2_PAGE_SIZE     4096u

struct sdhci_adma2_desc64 {
    uint16_t attr;
    uint16_t len;
    uint32_t addr_lo;
    uint32_t addr_hi;
} __attribute__((packed));

_Static_assert(sizeof(struct sdhci_adma2_desc64) == 12u,
               "SDHCI v3.0 64-bit ADMA2 descriptor must be 12 bytes");

struct sdhci_host;

struct sdhci_cmd {
    uint8_t opcode;
    uint32_t arg;
    uint32_t flags;
    uint32_t resp[4];
};

struct sdhci_data {
    uint8_t *buf;
    uint32_t block_size;
    uint32_t block_count;
    uint32_t flags;
};

struct sdhci_vendor_ops {
    int (*reset)(struct sdhci_host *host, uint8_t mask);
    int (*set_power)(struct sdhci_host *host, bool on, uint32_t voltage_mv);
    int (*set_clock)(struct sdhci_host *host, uint32_t freq_hz);
    int (*prepare_1v8_takeover)(struct sdhci_host *host);
    int (*prepare_cold_takeover)(struct sdhci_host *host);
};

struct sdhci_host_ops {
    uint8_t (*read8)(void *ctx, uint32_t off);
    uint16_t (*read16)(void *ctx, uint32_t off);
    uint32_t (*read32)(void *ctx, uint32_t off);
    void (*write8)(void *ctx, uint32_t off, uint8_t val);
    void (*write16)(void *ctx, uint32_t off, uint16_t val);
    void (*write32)(void *ctx, uint32_t off, uint32_t val);
    void (*udelay)(void *ctx, uint32_t us);
    uint64_t (*now_ms)(void *ctx);
    /* Optional cooperative scheduler yield for long I/O waits */
    void (*yield)(void *ctx);
    /* Optional Phase 2 DMA page allocator callbacks */
    int (*alloc_dma_page)(void *ctx, void **virt_out, uint64_t *phys_out);
    void (*free_dma_page)(void *ctx, void *virt, uint64_t phys);
};

struct sdhci_host {
    const struct sdhci_host_ops *ops;
    const struct sdhci_vendor_ops *vendor_ops;
    void *io_ctx;
    void *vendor_ctx;
    uint32_t quirks;
    uint32_t caps_lo;
    uint32_t caps_hi;
    uint16_t host_version;
    uint32_t base_clock_hz;
    uint32_t clock_hz;
    bool initialized;
    bool takeover_1v8;
    bool high_speed;
    bool cmd_reset_pending;
    bool cmd_reset_always;
    bool use_adma2;
    uint32_t adma_fallback_count;
    void *adma_desc_virt;
    uint64_t adma_desc_phys;
    void *adma_pages_virt[SDHCI_ADMA2_MAX_PAGES];
    uint64_t adma_pages_phys[SDHCI_ADMA2_MAX_PAGES];
    uint32_t adma_page_count;
};

int sdhci_init(struct sdhci_host *host);
int sdhci_reset(struct sdhci_host *host, uint8_t mask);
int sdhci_set_power(struct sdhci_host *host, bool on, uint32_t voltage_mv);
int sdhci_set_clock(struct sdhci_host *host, uint32_t freq_hz);
int sdhci_set_bus_width(struct sdhci_host *host, uint8_t width);
int sdhci_set_high_speed(struct sdhci_host *host, bool enable);
bool sdhci_card_present(struct sdhci_host *host);
int sdhci_send_cmd(struct sdhci_host *host, struct sdhci_cmd *cmd,
                   struct sdhci_data *data);
void sdhci_disable_irqs(struct sdhci_host *host);
int sdhci_adma2_init(struct sdhci_host *host);
void sdhci_adma2_fini(struct sdhci_host *host);

#endif /* _DRIVER_SDHCI_H */
