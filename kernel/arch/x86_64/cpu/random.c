// kernel/arch/x86_64/cpu/random.c — x86_64 硬件熵原语
//
// 降级状态机（STRONG×4 → WEAK×4 → NONE）在 kernel/arch/random.c 统一实现。
#include <arch/random.h>
#include <arch/x86_64/cpuid.h>
#include <arch/x86_64/random.h>

#define RDRAND_RETRY_MAX 10   // Intel SDM Vol. 2 §RDSEED

bool arch_random_weak64(uint64_t *out)
{
    for (int i = 0; i < RDRAND_RETRY_MAX; i++) {
        uint64_t v;
        unsigned char cf;
        __asm__ __volatile__("rdrand %0; setc %1" : "=r"(v), "=qm"(cf) : : "cc");
        if (cf) {
            *out = v;
            return true;
        }
    }
    return false;
}

bool arch_random_strong64(uint64_t *out)
{
    for (int i = 0; i < RDRAND_RETRY_MAX; i++) {
        uint64_t v;
        unsigned char cf;
        __asm__ __volatile__("rdseed %0; setc %1" : "=r"(v), "=qm"(cf) : : "cc");
        if (cf) {
            *out = v;
            return true;
        }
    }
    return false;
}

uint32_t arch_random_probe_caps(void)
{
    uint32_t eax, ebx, ecx, edx;
    uint32_t caps = 0;

    cpuid(1, &eax, &ebx, &ecx, &edx);
    if (ecx & CPUID_FEAT_ECX_RDRAND)
        caps |= ARCH_RANDOM_CAP_WEAK;

    cpuid_count(7, 0, &eax, &ebx, &ecx, &edx);
    if (ebx & CPUID_FEAT_EBX_RDSEED)
        caps |= ARCH_RANDOM_CAP_STRONG;

    return caps;
}
