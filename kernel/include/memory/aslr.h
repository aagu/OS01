#ifndef _MEMORY_ASLR_H
#define _MEMORY_ASLR_H

#include <stdint.h>
#include <memory/mm.h>

uint64_t aslr_derive_mmap_base(uint64_t raw_entropy);
int aslr_init_mmap_base(mm_t *mm);
uint64_t aslr_derive_stack_base(uint64_t raw_entropy);
int aslr_init_stack_base(mm_t *mm);
int aslr_get_pie_bias(uint64_t *out_bias);

#endif /* _MEMORY_ASLR_H */
