#ifndef ARCH_AARCH64_RP1_ETH_H
#define ARCH_AARCH64_RP1_ETH_H

#include <core/bootinfo.h>
#include <stdbool.h>
#include <stdint.h>

#define AARCH64_RP1_ETH_MMIO_MIN_SIZE 0x1000ULL
#define AARCH64_RP1_ETH_BAR1_LIMIT    0x400000ULL

enum aarch64_rp1_phy_mode {
    AARCH64_RP1_PHY_MODE_UNKNOWN    = 0,
    AARCH64_RP1_PHY_MODE_RGMII      = 1,
    AARCH64_RP1_PHY_MODE_RGMII_ID   = 2,
    AARCH64_RP1_PHY_MODE_RGMII_RXID = 3,
    AARCH64_RP1_PHY_MODE_RGMII_TXID = 4,
};

struct aarch64_rp1_eth_desc {
    bool     valid;
    uint64_t rc_reg_base;      /* BCM2712 RC 寄存器物理基址（用于解码 BAR1/DMA） */
    uint64_t rc_reg_size;
    uint64_t rp1_child_base;   /* RP1 ranges 子域起始地址 */
    uint64_t eth_offset;       /* 相对 BAR1 偏移，预期 0x100000 */
    uint64_t eth_size;         /* 预期 0x4000 */
    bool     irq_valid;
    uint32_t irq_source;       /* 预期 RP1_INT_ETH = 6 */
    uint32_t irq_flags;        /* 预期 IRQ_TYPE_LEVEL_HIGH = 4 */
    bool     has_mac;
    uint8_t  mac[6];
    uint8_t  phy_mode;         /* enum aarch64_rp1_phy_mode，缺省 RGMII_ID */
    bool     has_phy_addr;
    uint8_t  phy_addr;         /* 0..31，预期 1 */
};

int aarch64_dtb_parse_rp1_eth(const void *blob, uint32_t size,
                              struct aarch64_rp1_eth_desc *out);

const struct aarch64_rp1_eth_desc *aarch64_rp1_eth_desc_get(void);

int aarch64_rp1_eth_prepare(const struct boot_context *ctx);

#ifdef OS01_HOST_TEST
void rp1_eth__test_reset(void);
bool rp1_eth__test_is_prepared(void);
int  rp1_eth__test_init(void);
int  rp1_eth__test_remove(void);
#endif

#endif /* ARCH_AARCH64_RP1_ETH_H */
