/* kernel/include/arch/aarch64/q8b_fan.h — Radxa Dragon Q8B LPG ch3 fan platform driver */
#ifndef OS01_ARCH_AARCH64_Q8B_FAN_H
#define OS01_ARCH_AARCH64_Q8B_FAN_H

#include <arch/aarch64/q8b_spmi.h>
#include <stdbool.h>
#include <stdint.h>

struct boot_context;

/* PMC8280C (USID=0x2) fan-related peripheral PPIDs */
#define Q8B_PPID_LPG_CH3            0x2EBU
#define Q8B_PPID_GPIO_08            0x28FU

/* LPG ch3 register offsets & expected values (verified on Dragon Q8B) */
#define Q8B_LPG_PERPH_TYPE_REG      0x04U
#define Q8B_LPG_PERPH_SUBTYPE_REG   0x05U
#define Q8B_LPG_TYPE_EXPECTED       0x13U
#define Q8B_LPG_SUBTYPE_PWM         0x0BU

#define Q8B_LPG_SLICE_SIZE_REG      0x40U
#define Q8B_LPG_PWM_SIZE_CLK_REG    0x41U
#define Q8B_LPG_PWM_FREQ_PREDIV_REG 0x42U
#define Q8B_LPG_PWM_TYPE_CFG_REG    0x43U
#define Q8B_LPG_PWM_VALUE_LSB_REG   0x44U
#define Q8B_LPG_PWM_VALUE_MSB_REG   0x45U
#define Q8B_LPG_ENABLE_CTL_REG      0x46U
#define Q8B_LPG_PWM_SYNC_REG        0x47U

#define Q8B_LPG_PWM_MAX_RAW         63U
#define Q8B_LPG_PWM_FREQ_HZ         25000U

/* GPIO_08 read-only verification registers */
#define Q8B_GPIO_MODE_CTL_REG       0x40U
#define Q8B_GPIO_DIG_OUT_SRC_REG    0x44U
#define Q8B_GPIO_EN_CTL_REG         0x46U

struct q8b_fan_hw_state {
    const struct q8b_spmi_io *io;
    uint16_t lpg_apid;
    uint16_t gpio8_apid;
    bool     has_gpio8;
    uint64_t lpg_chnl_pa;
    bool     config_synced;
};

/*
 * M1 boot-time MMIO pre-mapping hook called from aarch64 boot/main.c while
 * TTBR1 2 MiB device block mapping is still active. Safe no-op on non-Q8B
 * platforms.
 */
int aarch64_q8b_fan_prepare(const struct boot_context *ctx);

/*
 * Hardware verification & LPG ch3 raw PWM read/write helpers exposed for
 * deterministic host testing with mock struct q8b_spmi_io.
 */
int q8b_fan_hw_verify(const struct q8b_fan_hw_state *hw);
int q8b_fan_hw_get_raw(void *priv, uint32_t *raw_out);
int q8b_fan_hw_set_raw(void *priv, uint32_t raw);

#endif /* OS01_ARCH_AARCH64_Q8B_FAN_H */
