#ifndef _MEMORY_ASLR_H
#define _MEMORY_ASLR_H

#include <stdint.h>
#include <memory/mm.h>

uint64_t aslr_derive_mmap_base(uint64_t raw_entropy);
int aslr_init_mmap_base(mm_t *mm);
uint64_t aslr_derive_stack_base(uint64_t raw_entropy);
int aslr_init_stack_base(mm_t *mm);
int aslr_get_pie_bias(uint64_t *out_bias);
/* Sample a 4 KiB-aligned ELF interpreter load bias in
 * [ARCH_USER_INTERP_BIAS_BASE, ARCH_USER_INTERP_BIAS_END) using STRONG
 * entropy; fails closed with -EAGAIN leaving *out_bias intact. */
int aslr_get_interp_bias(uint64_t *out_bias);
/* Sample a 4 KiB-aligned bias in [base, base + (1<<(bits+12))) using
 * STRONG entropy; fails closed with -EAGAIN leaving *out_bias intact. */
int aslr_get_bias_window(uint64_t *out_bias, uint64_t base, uint32_t bits);

#endif /* _MEMORY_ASLR_H */
