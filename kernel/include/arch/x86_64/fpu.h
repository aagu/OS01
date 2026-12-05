#ifndef OS01_X86_64_FPU_H
#define OS01_X86_64_FPU_H

#include <stdint.h>
#include <string.h>

/* x86_64 FXSAVE64 / FXRSTOR64 save-area layout (Intel SDM Vol. 2A).
 *
 * The hardware area is 512 bytes and MUST be 16-byte aligned, otherwise
 * FXSAVE64/FXRSTOR64 raises #GP(0).  Key offsets:
 *   [0   .. 1]   FCW        (x87 FPU Control Word; default 0x037F)
 *   [24  .. 27]  MXCSR      (SSE Control/Status Register; default 0x1F80)
 *   [28  .. 31]  MXCSR_MASK (supported MXCSR bits written by FXSAVE;
 *                            0 means use Intel default 0x0000FFBF)
 *   [32  .. 159] ST0..ST7 / MM0..MM7
 *   [160 .. 415] XMM0..XMM15
 */
#define X86_FXSAVE_SIZE              512u
#define X86_FXSAVE_FCW_OFFSET        0u
#define X86_FXSAVE_MXCSR_OFFSET      24u
#define X86_FXSAVE_MXCSR_MASK_OFFSET 28u
#define X86_MXCSR_DEFAULT_MASK       0x0000FFBFu

static inline void x86_fpu_save(void *aligned_area)
{
    __asm__ __volatile__(
#ifndef OS01_HOST_TEST
        "clts                \n\t"
#endif
        "fxsave64 (%0)       \n\t"
        :: "r"(aligned_area) : "memory"
    );
}

static inline void x86_fpu_restore(const void *aligned_area)
{
    __asm__ __volatile__(
#ifndef OS01_HOST_TEST
        "clts                \n\t"
#endif
        "fxrstor64 (%0)      \n\t"
        :: "r"(aligned_area) : "memory"
    );
}

/* Probe the CPU's supported MXCSR bitmask once using a caller-provided
 * 16-byte-aligned 512-byte scratch buffer (avoiding a 512-byte kernel stack
 * buffer under -Wframe-larger-than=512).  Per Intel SDM Vol. 2A FXSAVE,
 * bytes [28..31] are zeroed before FXSAVE and if hardware leaves 0, the
 * architectural default 0x0000FFBF applies. */
static inline uint32_t x86_fpu_probe_mxcsr_mask(void *scratch_aligned_512b)
{
    static uint32_t cached_mask = 0;
    uint32_t mask = __atomic_load_n(&cached_mask, __ATOMIC_RELAXED);
    if (mask != 0)
        return mask;

    uint32_t zero = 0;
    memcpy((uint8_t *)scratch_aligned_512b + X86_FXSAVE_MXCSR_MASK_OFFSET,
           &zero, sizeof(zero));
    x86_fpu_save(scratch_aligned_512b);
    memcpy(&mask,
           (const uint8_t *)scratch_aligned_512b + X86_FXSAVE_MXCSR_MASK_OFFSET,
           sizeof(mask));
    if (mask == 0)
        mask = X86_MXCSR_DEFAULT_MASK;
    __atomic_store_n(&cached_mask, mask, __ATOMIC_RELAXED);
    return mask;
}

/* Mask reserved bits out of a user-supplied FXSAVE area's MXCSR field so
 * FXRSTOR64 in ring 0 can never raise #GP(0) on forged frames. */
static inline void x86_fpu_sanitize_mxcsr(void *fxsave_area, uint32_t mxcsr_mask)
{
    uint32_t mxcsr = 0;
    memcpy(&mxcsr, (const uint8_t *)fxsave_area + X86_FXSAVE_MXCSR_OFFSET,
           sizeof(mxcsr));
    mxcsr &= mxcsr_mask;
    memcpy((uint8_t *)fxsave_area + X86_FXSAVE_MXCSR_OFFSET, &mxcsr,
           sizeof(mxcsr));
}

#endif /* OS01_X86_64_FPU_H */
