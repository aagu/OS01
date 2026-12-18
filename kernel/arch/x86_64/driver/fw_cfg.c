/* kernel/arch/x86_64/driver/fw_cfg.c — QEMU x86_64 fw_cfg I/O port reader */
#include <selftest/ktest.h>
#include <arch/x86_64/port_io.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FW_CFG_PORT_SEL  0x510u
#define FW_CFG_PORT_DATA 0x511u
#define FW_CFG_SIGNATURE 0x0000u
#define FW_CFG_FILE_DIR  0x0019u

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static int fw_cfg_present(void)
{
    uint32_t eax = 1u, ebx = 0u, ecx = 0u, edx = 0u;
    __asm__ __volatile__("cpuid"
                         : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if ((ecx & (1u << 31)) == 0u)
        return 0;

    outw(FW_CFG_PORT_SEL, FW_CFG_SIGNATURE);
    char sig[4];
    for (int i = 0; i < 4; i++)
        sig[i] = (char)inb(FW_CFG_PORT_DATA);
    return (sig[0] == 'Q' && sig[1] == 'E' && sig[2] == 'M' && sig[3] == 'U');
}

int arch_fw_cfg_read_file(const char *name, char *buf, uint32_t max_len)
{
    if (!name || !buf || max_len == 0u)
        return -1;
    if (!fw_cfg_present())
        return -1;

    outw(FW_CFG_PORT_SEL, FW_CFG_FILE_DIR);
    uint8_t cnt_raw[4];
    for (int i = 0; i < 4; i++)
        cnt_raw[i] = inb(FW_CFG_PORT_DATA);
    uint32_t count = be32(cnt_raw);
    if (count > 256u)
        count = 256u;

    uint16_t sel = 0u;
    uint32_t fsize = 0u;
    int found = 0;

    for (uint32_t i = 0; i < count; i++) {
        uint8_t ent[64];
        for (int j = 0; j < 64; j++)
            ent[j] = inb(FW_CFG_PORT_DATA);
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
    outw(FW_CFG_PORT_SEL, sel);
    for (uint32_t i = 0; i < to_read; i++)
        buf[i] = (char)inb(FW_CFG_PORT_DATA);
    return (int)to_read;
}
