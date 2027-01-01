#ifndef _ARCH_FW_CFG_H
#define _ARCH_FW_CFG_H

/*
 * arch/fw_cfg.h — architecture transport hooks for QEMU fw_cfg.
 *
 * The protocol parser in kernel/driver/fw_cfg.c is transport-neutral;
 * each architecture provides item selection and byte reads.
 */

#include <stdint.h>

/* Select fw_cfg item `sel`. Returns 0 on success, negative if no
 * transport is available. */
int arch_fw_cfg_select(uint16_t sel);

/* Read the next byte from the currently selected item. */
uint8_t arch_fw_cfg_read8(void);

#endif /* _ARCH_FW_CFG_H */
