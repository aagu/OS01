#ifndef ARCH_AARCH64_Q8B_SDHCI_H
#define ARCH_AARCH64_Q8B_SDHCI_H

#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/q8b_rpmh.h>
#include <arch/aarch64/q8b_sdhci_profile.h>
#include <core/bootinfo.h>
#include <driver/sd_card.h>
#include <driver/sdhci.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Qualcomm sdhci-msm-v5 (SC8280XP SDCC2) vendor register offsets */
#define Q8B_SDHCI_CORE_DLL_CONFIG          0x200u
#define Q8B_SDHCI_CORE_DLL_STATUS          0x208u
#define Q8B_SDHCI_CORE_VENDOR_SPEC         0x20Cu
#define Q8B_SDHCI_CORE_VENDOR_SPEC_FUNC2   0x210u
#define Q8B_SDHCI_CORE_VENDOR_SPEC_CAP0    0x21Cu
#define Q8B_SDHCI_CORE_PWRCTL_STATUS       0x240u
#define Q8B_SDHCI_CORE_PWRCTL_MASK         0x244u
#define Q8B_SDHCI_CORE_PWRCTL_CLEAR        0x248u
#define Q8B_SDHCI_CORE_PWRCTL_CTL          0x24Cu
#define Q8B_SDHCI_CORE_MCI_VERSION         0x318u

/* CORE_DLL_CONFIG bits */
#define Q8B_SDHCI_CORE_DLL_EN              (1u << 16)
#define Q8B_SDHCI_CORE_CDR_EN              (1u << 17)

/* CORE_VENDOR_SPEC bits (verified against Linux drivers/mmc/host/sdhci-msm.c) */
#define Q8B_SDHCI_CORE_CLK_PWRSAVE         (1u << 1)
#define Q8B_SDHCI_CORE_HC_MCLK_SEL_DFLT    (2u << 8)
#define Q8B_SDHCI_CORE_HC_MCLK_SEL_MASK    (3u << 8)
#define Q8B_SDHCI_IO_PAD_PWR_SWITCH_EN     (1u << 15)
#define Q8B_SDHCI_IO_PAD_PWR_SWITCH        (1u << 16)
#define Q8B_SDHCI_HC_SELECT_IN_EN          (1u << 18)
#define Q8B_SDHCI_HC_SELECT_IN_MASK        (7u << 19)

/* CORE_PWRCTL_STATUS / CLEAR bits */
#define Q8B_SDHCI_PWRCTL_REQ_BUS_OFF       (1u << 0)
#define Q8B_SDHCI_PWRCTL_REQ_BUS_ON        (1u << 1)
#define Q8B_SDHCI_PWRCTL_REQ_IO_LOW        (1u << 2)
#define Q8B_SDHCI_PWRCTL_REQ_IO_HIGH       (1u << 3)
#define Q8B_SDHCI_PWRCTL_REQ_MASK          0x0Fu

/* CORE_PWRCTL_CTL ACK bits */
#define Q8B_SDHCI_PWRCTL_BUS_SUCCESS       (1u << 0)
#define Q8B_SDHCI_PWRCTL_IO_SUCCESS        (1u << 2)

/* SC8280XP GCC_SDCC2 register offsets relative to 0x00114000 */
#define Q8B_GCC_SDCC2_APPS_CBCR            0x04u
#define Q8B_GCC_SDCC2_AHB_CBCR             0x08u
#define Q8B_GCC_SDCC2_APPS_CMD_RCGR        0x0Cu
#define Q8B_GCC_SDCC2_APPS_CFG_RCGR        0x10u
#define Q8B_GCC_SDCC2_APPS_M               0x14u
#define Q8B_GCC_SDCC2_APPS_N               0x18u
#define Q8B_GCC_SDCC2_APPS_D               0x1Cu

#define Q8B_GCC_CBCR_CLK_ENABLE            (1u << 0)
#define Q8B_GCC_CBCR_CLK_OFF               (1u << 31)
#define Q8B_GCC_RCG_CMD_UPDATE             (1u << 0)
#define Q8B_GCC_RCG_CMD_ROOT_OFF           (1u << 31)
#define Q8B_GCC_RCG_CFG_MODE_DUAL_EDGE     (2u << 12)
#define Q8B_GCC_RCG_SRC_BI_TCXO            (0u << 8)
#define Q8B_GCC_RCG_SRC_GPLL0_OUT_EVEN     (6u << 8)

/* Injectable GCC_SDCC2 MMIO context for host testing and hardware control */
struct q8b_sdhci_gcc_io {
    void *ctx;
    uint32_t (*read32)(void *ctx, uint32_t off);
    void (*write32)(void *ctx, uint32_t off, uint32_t val);
    void (*udelay)(void *ctx, uint32_t us);
    uint64_t (*now_ms)(void *ctx);
};

/* Per-host vendor context attached to sdhci_host->vendor_ctx */
struct q8b_sdhci_vendor_ctx {
    const struct q8b_sdhci_gcc_io *gcc_io;
    bool gcc_enabled;
    uint32_t last_gcc_cfg;
};

int aarch64_q8b_sdhci_prepare(const struct boot_context *boot);
int q8b_sdhci_prepare_profile(const struct boot_context *boot,
                              const struct q8b_sdhci_profile *profile);
const struct q8b_sdhci_profile *aarch64_q8b_sdhci_prepared_profile(void);
bool aarch64_q8b_sdhci_smmu_mapped(void);
bool aarch64_q8b_sdhci_gcc_mapped(void);
bool aarch64_q8b_sdhci_rpmh_mapped(void);
const void *aarch64_q8b_sdhci_cmd_db_virt(void);

int q8b_sdhci_service_pwrctl(struct sdhci_host *host);
int q8b_sdhci_set_gcc_clock(const struct q8b_sdhci_gcc_io *gcc_io, uint32_t freq_hz);
int q8b_sdhci_restore_pmic_power(const struct q8b_sdhci_profile *profile,
                                 const void *cmd_db,
                                 size_t cmd_db_size,
                                 const struct q8b_rpmh_io *rpmh_io,
                                 bool power_cycle);
const struct sdhci_vendor_ops *q8b_sdhci_vendor_ops(void);
int q8b_sdhci_attach(const struct q8b_sdhci_profile *profile);
int q8b_sdhci_try_enable_adma2(const struct q8b_sdhci_profile *profile,
                               struct sdhci_host *host,
                               bool smmu_mapped,
                               const struct q8b_smmu_io *smmu_io);

#ifdef OS01_HOST_TEST
void q8b_sdhci__test_set_prepared(const struct q8b_sdhci_profile *profile,
                                  bool smmu_mapped);
void q8b_sdhci__test_reset_state(void);
int q8b_sdhci__test_register(void);
int q8b_sdhci__test_attach_with_ops(const struct q8b_sdhci_profile *profile,
                                    const struct sdhci_host_ops *ops,
                                    void *io_ctx,
                                    struct sd_card_dev **dev_out,
                                    block_device_t **bdev_out);
int q8b_sdhci__test_attach_full(const struct q8b_sdhci_profile *profile,
                                const struct sdhci_host_ops *ops,
                                void *io_ctx,
                                const struct q8b_sdhci_gcc_io *gcc_io,
                                const void *cmd_db,
                                size_t cmd_db_size,
                                const struct q8b_rpmh_io *rpmh_io,
                                struct sd_card_dev **dev_out,
                                block_device_t **bdev_out);
#endif

#endif /* ARCH_AARCH64_Q8B_SDHCI_H */
