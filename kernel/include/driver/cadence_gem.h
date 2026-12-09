/* kernel/include/driver/cadence_gem.h — Architecture-neutral Cadence GEM (MACB) NIC driver */
#ifndef _DRIVER_CADENCE_GEM_H
#define _DRIVER_CADENCE_GEM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct net_device;

enum cadence_gem_dma_dir {
    CADENCE_GEM_DMA_TO_DEVICE        = 0, /* dc cvac + dsb sy */
    CADENCE_GEM_DMA_FROM_DEVICE_PREP = 1, /* dc civac + dsb sy */
    CADENCE_GEM_DMA_FROM_DEVICE_DONE = 2, /* dc ivac + dsb sy */
};

enum cadence_gem_phy_mode {
    CADENCE_GEM_PHY_MODE_UNKNOWN    = 0,
    CADENCE_GEM_PHY_MODE_RGMII      = 1,
    CADENCE_GEM_PHY_MODE_RGMII_ID   = 2,
    CADENCE_GEM_PHY_MODE_RGMII_RXID = 3,
    CADENCE_GEM_PHY_MODE_RGMII_TXID = 4,
};

struct cadence_gem_dma_buf {
    void    *va;
    uint64_t pa;
    size_t   size;
    void    *handle;   /* Platform page handle for dma_free */
};

struct cadence_gem_platform_ops {
    uint32_t (*read32)(void *ctx, uint32_t off);
    void     (*write32)(void *ctx, uint32_t off, uint32_t val);

    int  (*dma_alloc)(void *ctx, size_t size, size_t align, struct cadence_gem_dma_buf *out);
    void (*dma_free)(void *ctx, const struct cadence_gem_dma_buf *buf);
    void (*dma_sync)(void *ctx, void *va, size_t len, enum cadence_gem_dma_dir dir);

    void     (*udelay)(void *ctx, uint32_t us);
    uint64_t (*monotonic_ms)(void *ctx);
    bool     (*is_bsp)(void *ctx);

    /* Optional IRQ callbacks; if NULL, driver enters NIC_POLL directly */
    int  (*irq_prepare)(void *ctx, void (*isr)(void *), void *isr_arg, void **irq_out);
    int  (*irq_commit)(void *ctx, void *irq);
    int  (*irq_abort)(void *ctx, void *irq, bool device_mask_verified);
    int  (*irq_release)(void *ctx, void *irq, bool device_mask_verified);
};

struct cadence_gem_config {
    const char *name;                       /* Instance log label */
    uint32_t    dcache_line_size;           /* Runtime D-cache line size; must be <= 64 and divide 64 */
    bool        has_mac;
    uint8_t     mac[6];
    uint8_t     phy_mode;                   /* enum cadence_gem_phy_mode */
    bool        has_phy_addr;
    uint8_t     phy_addr;                   /* 0..31 */
    const struct cadence_gem_platform_ops *ops;
    void       *ops_ctx;
};

struct cadence_gem_dev;

int cadence_gem_probe(const struct cadence_gem_config *cfg, struct cadence_gem_dev **out);
int cadence_gem_remove(struct cadence_gem_dev *dev);
struct net_device *cadence_gem_net_device(struct cadence_gem_dev *dev);

#ifdef OS01_HOST_TEST
void cadence_gem_test_set_active_ops(struct cadence_gem_dev *dev, uint32_t active_ops);
#endif

#endif /* _DRIVER_CADENCE_GEM_H */
