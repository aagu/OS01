/* kernel/driver/fw_cfg.c — QEMU fw_cfg protocol parser (transport-neutral) */
#include <arch/fw_cfg.h>
#include <driver/fw_cfg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FW_CFG_SIGNATURE       0x0000u
#define FW_CFG_FILE_DIR        0x0019u
#define FW_CFG_DIR_MAX_ENTRIES 256u
#define FW_CFG_ENTRY_SIZE      64u
#define FW_CFG_NAME_MAX        56u

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

int arch_fw_cfg_read_file(const char *name, char *buf, uint32_t max_len)
{
    if (!name || !buf || max_len == 0u)
        return -1;

    if (arch_fw_cfg_select(FW_CFG_SIGNATURE) != 0)
        return -1;
    char sig[4];
    for (int i = 0; i < 4; i++)
        sig[i] = (char)arch_fw_cfg_read8();
    if (!(sig[0] == 'Q' && sig[1] == 'E' && sig[2] == 'M' && sig[3] == 'U'))
        return -1;

    if (arch_fw_cfg_select(FW_CFG_FILE_DIR) != 0)
        return -1;
    uint8_t cnt_raw[4];
    for (int i = 0; i < 4; i++)
        cnt_raw[i] = arch_fw_cfg_read8();
    uint32_t count = be32(cnt_raw);
    if (count > FW_CFG_DIR_MAX_ENTRIES)
        count = FW_CFG_DIR_MAX_ENTRIES;

    uint16_t sel = 0u;
    uint32_t fsize = 0u;
    int found = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint8_t ent[FW_CFG_ENTRY_SIZE];
        for (uint32_t j = 0; j < FW_CFG_ENTRY_SIZE; j++)
            ent[j] = arch_fw_cfg_read8();
        const char *ename = (const char *)(ent + 8);
        if (!found && strncmp(ename, name, FW_CFG_NAME_MAX) == 0) {
            fsize = be32(ent);
            sel = be16(ent + 4);
            found = 1;
        }
    }
    if (!found)
        return -1;

    uint32_t to_read = (fsize < max_len) ? fsize : max_len;
    if (arch_fw_cfg_select(sel) != 0)
        return -1;
    for (uint32_t i = 0; i < to_read; i++)
        buf[i] = (char)arch_fw_cfg_read8();
    return (int)to_read;
}
