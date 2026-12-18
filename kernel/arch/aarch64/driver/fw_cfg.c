/* kernel/arch/aarch64/driver/fw_cfg.c — QEMU AArch64 fw_cfg MMIO reader */
#include <arch/aarch64/fw_cfg.h>
#include <selftest/ktest.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FW_CFG_DATA_OFF  0x00u
#define FW_CFG_SEL_OFF   0x08u
#define FW_CFG_SIGNATURE 0x0000u
#define FW_CFG_FILE_DIR  0x0019u

static uint64_t g_fw_cfg_base = 0u;

void aarch64_fw_cfg_set_mmio(uint64_t base_va)
{
    g_fw_cfg_base = base_va;
}

static uint16_t bswap16(uint16_t x)
{
    return (uint16_t)((x << 8) | (x >> 8));
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void fw_sel(uint16_t sel)
{
    volatile uint16_t *r = (volatile uint16_t *)(uintptr_t)(g_fw_cfg_base + FW_CFG_SEL_OFF);
    *r = bswap16(sel);
}

static inline uint8_t fw_data8(void)
{
    volatile uint8_t *r = (volatile uint8_t *)(uintptr_t)(g_fw_cfg_base + FW_CFG_DATA_OFF);
    return *r;
}

int arch_fw_cfg_read_file(const char *name, char *buf, uint32_t max_len)
{
    if (!g_fw_cfg_base || !name || !buf || max_len == 0u)
        return -1;

    fw_sel(FW_CFG_SIGNATURE);
    char sig[4];
    for (int i = 0; i < 4; i++)
        sig[i] = (char)fw_data8();
    if (!(sig[0] == 'Q' && sig[1] == 'E' && sig[2] == 'M' && sig[3] == 'U'))
        return -1;

    fw_sel(FW_CFG_FILE_DIR);
    uint8_t cnt_raw[4];
    for (int i = 0; i < 4; i++)
        cnt_raw[i] = fw_data8();
    uint32_t count = be32(cnt_raw);
    if (count > 256u)
        count = 256u;

    uint16_t sel = 0u;
    uint32_t fsize = 0u;
    int found = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint8_t ent[64];
        for (int j = 0; j < 64; j++)
            ent[j] = fw_data8();
        const char *ename = (const char *)(ent + 8);
        if (!found && strncmp(ename, name, 56) == 0) {
            fsize = be32(ent);
            sel = be16(ent + 4);
            found = 1;
        }
    }
    if (!found)
        return -1;

    uint32_t to_read = (fsize < max_len) ? fsize : max_len;
    fw_sel(sel);
    for (uint32_t i = 0; i < to_read; i++)
        buf[i] = (char)fw_data8();
    return (int)to_read;
}
