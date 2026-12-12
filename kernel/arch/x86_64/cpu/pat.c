#include <arch/x86_64/pat.h>
#include <arch/x86_64/msr.h>
#include <arch/x86_64/mmu.h>
#include <stdint.h>

#define MSR_IA32_PAT        0x277U
#define CPUID_FEAT_EDX_PAT  (1U << 16)
#define PAT_MEMTYPE_WC      0x01ULL

static bool g_x86_pat_wc_ready = false;

static bool x86_cpuid_has_pat(void)
{
    uint32_t eax = 1, ebx = 0, ecx = 0, edx = 0;
    __asm__ __volatile__(
        "cpuid"
        : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
        :
        : "memory"
    );
    return (edx & CPUID_FEAT_EDX_PAT) != 0;
}

void x86_pat_init(void)
{
    if (!x86_cpuid_has_pat()) {
        return;
    }

    uint64_t pat = rdmsr(MSR_IA32_PAT);
    /* Reassign PAT1 (byte 1, PWT=1, PCD=0, PAT=0) from WT (0x04) to WC (0x01). */
    pat = (pat & ~(0xFFULL << 8)) | (PAT_MEMTYPE_WC << 8);
    wrmsr(MSR_IA32_PAT, pat);

    /* Reload CR3 to flush non-global TLB entries and serialize the PAT update. */
    arch_switch_mm(arch_get_page_table());

    __atomic_store_n(&g_x86_pat_wc_ready, true, __ATOMIC_RELEASE);
}

bool x86_pat_wc_supported(void)
{
    return __atomic_load_n(&g_x86_pat_wc_ready, __ATOMIC_ACQUIRE);
}
