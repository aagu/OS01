#ifndef _ARCH_X86_64_THERMAL_H
#define _ARCH_X86_64_THERMAL_H

#include <stdint.h>

/* Decode an Intel DTS (MSR_TEMPERATURE_TARGET, IA32_THERM_STATUS) pair
 * into millidegrees Celsius.  Pure function: no MSR access, no global
 * state.  Returns 0 on success; -EINVAL when status bit 31 = 0 or the
 * reading field is zero.  target is TjMax in deg C. */
int thermal_decode_core(uint64_t target, uint64_t status, int32_t *temp_mc);

#endif /* _ARCH_X86_64_THERMAL_H */
