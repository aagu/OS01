#ifndef _ARCH_AARCH64_CAPACITY_H
#define _ARCH_AARCH64_CAPACITY_H

#include <stdint.h>

/* Pure MIDR_EL1[31:0] -> raw microarchitecture capacity score decoder.
 * Host-testable without hardware dependencies. */
uint32_t aarch64_midr_raw_capacity(uint32_t midr);

/* Read MIDR_EL1 on the executing core and record its raw capacity into
 * percpu_data[cpu_id].  Called once per core right after percpu_init(). */
void aarch64_cpu_capacity_record_self(uint32_t cpu_id);

#endif /* _ARCH_AARCH64_CAPACITY_H */
