/* kernel/arch/x86_64/driver/fw_cfg.c — QEMU x86_64 fw_cfg I/O port transport */
#include <arch/fw_cfg.h>
#include <arch/x86_64/port_io.h>
#include <stdint.h>

#define FW_CFG_PORT_SEL  0x510u
#define FW_CFG_PORT_DATA 0x511u

int arch_fw_cfg_select(uint16_t sel)
{
    outw(FW_CFG_PORT_SEL, sel);
    return 0;
}

uint8_t arch_fw_cfg_read8(void)
{
    return inb(FW_CFG_PORT_DATA);
}
