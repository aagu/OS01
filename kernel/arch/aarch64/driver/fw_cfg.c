/* kernel/arch/aarch64/driver/fw_cfg.c — QEMU AArch64 fw_cfg MMIO transport */
#include <arch/aarch64/fw_cfg.h>
#include <arch/fw_cfg.h>
#include <stdint.h>

#define FW_CFG_DATA_OFF  0x00u
#define FW_CFG_SEL_OFF   0x08u

static uint64_t g_fw_cfg_base = 0u;

void aarch64_fw_cfg_set_mmio(uint64_t base_va)
{
    g_fw_cfg_base = base_va;
}

int arch_fw_cfg_select(uint16_t sel)
{
    if (!g_fw_cfg_base)
        return -1;
    volatile uint16_t *r = (volatile uint16_t *)(uintptr_t)(g_fw_cfg_base + FW_CFG_SEL_OFF);
    *r = (uint16_t)((sel << 8) | (sel >> 8));
    return 0;
}

uint8_t arch_fw_cfg_read8(void)
{
    volatile uint8_t *r = (volatile uint8_t *)(uintptr_t)(g_fw_cfg_base + FW_CFG_DATA_OFF);
    return *r;
}
