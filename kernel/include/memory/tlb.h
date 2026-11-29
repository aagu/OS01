#ifndef _KERNEL_MEMORY_TLB_H
#define _KERNEL_MEMORY_TLB_H

#include <stdint.h>

int tlb_shootdown_init(uint32_t ncpus);
void tlb_shootdown(void);

#endif /* _KERNEL_MEMORY_TLB_H */
