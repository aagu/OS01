#ifndef ARCH_AARCH64_Q8B_SDHCI_H
#define ARCH_AARCH64_Q8B_SDHCI_H

#include <arch/aarch64/q8b_platform_res.h>
#include <arch/aarch64/q8b_sdhci_profile.h>
#include <core/bootinfo.h>
#include <driver/sd_card.h>
#include <driver/sdhci.h>
#include <stdbool.h>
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

/* CORE_VENDOR_SPEC bits */
#define Q8B_SDHCI_CORE_CLK_PWRSAVE         (1u << 1)
#define Q8B_SDHCI_IO_PAD_PWR_SWITCH_EN     (1u << 15)
#define Q8B_SDHCI_IO_PAD_PWR_SWITCH        (1u << 16)
#define Q8B_SDHCI_HC_SELECT_IN_EN          (1u << 18)

/* CORE_PWRCTL_STATUS / CLEAR bits */
#define Q8B_SDHCI_PWRCTL_REQ_BUS_OFF       (1u << 0)
#define Q8B_SDHCI_PWRCTL_REQ_BUS_ON        (1u << 1)
#define Q8B_SDHCI_PWRCTL_REQ_IO_LOW        (1u << 2)
#define Q8B_SDHCI_PWRCTL_REQ_IO_HIGH       (1u << 3)
#define Q8B_SDHCI_PWRCTL_REQ_MASK          0x0Fu

/* CORE_PWRCTL_CTL ACK bits */
#define Q8B_SDHCI_PWRCTL_BUS_SUCCESS       (1u << 0)
#define Q8B_SDHCI_PWRCTL_IO_SUCCESS        (1u << 2)

int aarch64_q8b_sdhci_prepare(const struct boot_context *boot);
int q8b_sdhci_prepare_profile(const struct boot_context *boot,
                              const struct q8b_sdhci_profile *profile);
const struct q8b_sdhci_profile *aarch64_q8b_sdhci_prepared_profile(void);
bool aarch64_q8b_sdhci_smmu_mapped(void);

int q8b_sdhci_service_pwrctl(struct sdhci_host *host);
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
#endif

#endif /* ARCH_AARCH64_Q8B_SDHCI_H */
