#ifndef _KERNEL_TIME_DELAY_H
#define _KERNEL_TIME_DELAY_H

#include <stdint.h>

#ifdef OS01_HOST_TEST
static inline void udelay(uint32_t us) { (void)us; }
static inline void mdelay(uint32_t ms) { (void)ms; }
#else
void udelay(uint32_t us);
void mdelay(uint32_t ms);
#endif

#endif /* _KERNEL_TIME_DELAY_H */
