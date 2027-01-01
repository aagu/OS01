#ifndef OS01_DRIVER_FW_CFG_H
#define OS01_DRIVER_FW_CFG_H

/*
 * driver/fw_cfg.h — transport-neutral QEMU fw_cfg protocol reader.
 */

#include <stdint.h>

#include <arch/fw_cfg.h>

/* Read the fw_cfg file named `name` into `buf[0..max_len)`. Returns the
 * number of bytes copied (truncated to max_len), or a negative value if
 * the transport, signature, or directory entry is absent. */
int arch_fw_cfg_read_file(const char *name, char *buf, uint32_t max_len);

#endif /* OS01_DRIVER_FW_CFG_H */
