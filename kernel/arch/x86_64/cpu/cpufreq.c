/*
 * kernel/arch/x86_64/cpu/cpufreq.c — read-only IA32_APERF/IA32_MPERF backend
 * (CPUFREQ-S0, Milestone 2)
 *
 * Samples per-CPU effective frequency at 1 Hz from the local tick path using
 * IA32_APERF (0xE8) and IA32_MPERF (0xE7) relative to the calibrated TSC base
 * frequency.  Fail-closed under hypervisors (CPUID.01H:ECX[31]), missing
 * APERF/MPERF (CPUID.06H:ECX[0]), non-invariant TSC (CPUID.80000007H:EDX[8]),
 * or uncalibrated base frequency.
 */

#include <arch/cpufreq.h>
#include <arch/clocksource.h>
#include <arch/x86_64/msr_safe.h>
#include <errno.h>
#include <log/log.h>
#include <memory/slab.h>
#include <percpu/percpu.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time/clockevent.h>
#include <time/clocksource.h>

#define MSR_IA32_MPERF 0x000000E7U
#define MSR_IA32_APERF 0x000000E8U

struct x86_cpufreq_cpu_state {
    uint64_t prev_aperf;
    uint64_t prev_mperf;
    uint32_t tick_acc;
    bool     primed;
};

static struct x86_cpufreq_cpu_state *s_x86_state;
static uint32_t                      s_x86_state_cap;
static uint32_t                      s_base_khz;
static int8_t                        s_tsc_invariant = -1;
static int8_t                        s_arat = -1;
static bool                          s_sampling_enabled;

static inline void x86_cpuid(uint32_t leaf, uint32_t subleaf,
                             uint32_t *eax, uint32_t *ebx,
                             uint32_t *ecx, uint32_t *edx)
{
    uint32_t a = leaf, b = 0, c = subleaf, d = 0;
    __asm__ __volatile__("cpuid"
                         : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (eax) *eax = a;
    if (ebx) *ebx = b;
    if (ecx) *ecx = c;
    if (edx) *edx = d;
}

static void publish_all_cpus(uint32_t cap, uint32_t state, uint32_t reason,
                             uint32_t base_khz)
{
    uint64_t now = arch_clocksource_read_ns();
    for (uint32_t cpu = 0; cpu < cap; ++cpu) {
        struct cpufreq_sample s;
        memset(&s, 0, sizeof(s));
        s.base_khz   = base_khz;
        s.state      = state;
        s.reason     = reason;
        s.source     = CPUFREQ_SOURCE_X86_APERF_MPERF;
        s.cpc_space  = CPUFREQ_CPC_SPACE_NONE;
        s.cpu_id     = cpu;
        s.sampled_ns = now;
        cpufreq_publish(cpu, &s);
    }
}

int arch_cpufreq_init(void)
{
    __atomic_store_n(&s_sampling_enabled, false, __ATOMIC_RELEASE);

    uint32_t max_basic = 0, max_ext = 0;
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;

    x86_cpuid(0x00000000U, 0U, &max_basic, &ebx, &ecx, &edx);
    x86_cpuid(0x80000000U, 0U, &max_ext, &ebx, &ecx, &edx);

    bool hypervisor = false;
    if (max_basic >= 1U) {
        x86_cpuid(0x00000001U, 0U, &eax, &ebx, &ecx, &edx);
        hypervisor = (ecx & (1U << 31)) != 0U;
    }

    bool has_aperf_mperf = false;
    int8_t arat = 0;
    if (max_basic >= 6U) {
        x86_cpuid(0x00000006U, 0U, &eax, &ebx, &ecx, &edx);
        has_aperf_mperf = (ecx & 1U) != 0U;
        arat = (eax & (1U << 2)) ? 1 : 0;
    }

    int8_t tsc_inv = 0;
    if (max_ext >= 0x80000007U) {
        x86_cpuid(0x80000007U, 0U, &eax, &ebx, &ecx, &edx);
        tsc_inv = (edx & (1U << 8)) ? 1 : 0;
    }

    __atomic_store_n(&s_tsc_invariant, tsc_inv, __ATOMIC_RELEASE);
    __atomic_store_n(&s_arat, arat, __ATOMIC_RELEASE);

    uint32_t cap = percpu_table_capacity();
    uint64_t tsc_hz = clocksource_freq_hz();
    uint64_t base_khz_64 = tsc_hz / 1000ULL;
    uint32_t base_khz = (base_khz_64 > 0ULL && base_khz_64 <= CPUFREQ_MAX_SANE_KHZ)
                            ? (uint32_t)base_khz_64
                            : 0U;

    /* Fail-closed gate order:
     *   HYPERVISOR -> NO_APERF_MPERF -> NO_INVARIANT_TSC -> NO_BASE_FREQ -> REG_READ
     */
    if (hypervisor) {
        publish_all_cpus(cap, CPUFREQ_UNSUPPORTED, CPUFREQ_REASON_HYPERVISOR, base_khz);
        log_info("[cpufreq] x86_aperf: hypervisor detected (CPUID.01H:ECX[31]); unsupported\n");
        return 0;
    }
    if (!has_aperf_mperf) {
        publish_all_cpus(cap, CPUFREQ_UNSUPPORTED, CPUFREQ_REASON_NO_APERF_MPERF, base_khz);
        log_info("[cpufreq] x86_aperf: CPUID.06H:ECX[0] missing; unsupported\n");
        return 0;
    }
    if (tsc_inv != 1) {
        publish_all_cpus(cap, CPUFREQ_UNSUPPORTED, CPUFREQ_REASON_NO_INVARIANT_TSC, base_khz);
        log_info("[cpufreq] x86_aperf: Invariant TSC (CPUID.80000007H:EDX[8]) missing; unsupported\n");
        return 0;
    }
    if (base_khz == 0U) {
        publish_all_cpus(cap, CPUFREQ_UNSUPPORTED, CPUFREQ_REASON_NO_BASE_FREQ, 0U);
        log_info("[cpufreq] x86_aperf: TSC base frequency unavailable (tsc_hz=%llu); unsupported\n",
                 (unsigned long long)tsc_hz);
        return 0;
    }

    uint64_t m0 = 0, a0 = 0;
    if (arch_rdmsr_safe(MSR_IA32_MPERF, &m0) != 0 ||
        arch_rdmsr_safe(MSR_IA32_APERF, &a0) != 0) {
        publish_all_cpus(cap, CPUFREQ_UNSUPPORTED, CPUFREQ_REASON_REG_READ, base_khz);
        log_warn("[cpufreq] x86_aperf: BSP MSR_IA32_MPERF/APERF probe faulted; unsupported\n");
        return 0;
    }

    if (cap == 0U)
        return 0;

    size_t bytes = (size_t)cap * sizeof(*s_x86_state);
    struct x86_cpufreq_cpu_state *arr = (struct x86_cpufreq_cpu_state *)kmalloc(bytes);
    if (!arr) {
        publish_all_cpus(cap, CPUFREQ_UNSUPPORTED, CPUFREQ_REASON_BACKEND_UNAVAILABLE, base_khz);
        log_warn("[cpufreq] x86_aperf: failed to allocate %u-CPU state\n", cap);
        return 0;
    }
    memset(arr, 0, bytes);

    s_x86_state = arr;
    s_x86_state_cap = cap;
    s_base_khz = base_khz;

    /* Before each CPU completes its first 1 Hz window, expose static base_khz. */
    publish_all_cpus(cap, CPUFREQ_STATIC_META, CPUFREQ_REASON_NONE, base_khz);

    __atomic_store_n(&s_sampling_enabled, true, __ATOMIC_RELEASE);
    log_info("[cpufreq] x86_aperf: armed (cpus=%u base=%u kHz tsc_inv=%d arat=%d)\n",
             cap, base_khz, (int)tsc_inv, (int)arat);
    return 0;
}

void arch_cpufreq_tick(uint32_t cpu)
{
    if (!__atomic_load_n(&s_sampling_enabled, __ATOMIC_ACQUIRE))
        return;
    if (!s_x86_state || cpu >= s_x86_state_cap)
        return;

    struct x86_cpufreq_cpu_state *st = &s_x86_state[cpu];
    if (++st->tick_acc < (uint32_t)OS01_TICK_HZ)
        return;
    st->tick_acc = 0U;

    /* Read MSRs outside any lock. */
    uint64_t cur_mperf = 0, cur_aperf = 0;
    if (arch_rdmsr_safe(MSR_IA32_MPERF, &cur_mperf) != 0 ||
        arch_rdmsr_safe(MSR_IA32_APERF, &cur_aperf) != 0) {
        st->primed = false;
        struct cpufreq_sample err;
        memset(&err, 0, sizeof(err));
        err.base_khz   = s_base_khz;
        err.state      = CPUFREQ_READ_ERROR;
        err.reason     = CPUFREQ_REASON_REG_READ;
        err.source     = CPUFREQ_SOURCE_X86_APERF_MPERF;
        err.cpc_space  = CPUFREQ_CPC_SPACE_NONE;
        err.cpu_id     = cpu;
        err.sampled_ns = arch_clocksource_read_ns();
        cpufreq_publish(cpu, &err);
        return;
    }

    if (!st->primed) {
        st->prev_aperf = cur_aperf;
        st->prev_mperf = cur_mperf;
        st->primed = true;
        return;
    }

    uint32_t cur_khz = 0U;
    int rc = cpufreq_decode_aperf_mperf(st->prev_aperf, st->prev_mperf,
                                        cur_aperf, cur_mperf,
                                        s_base_khz, &cur_khz);

    /* Unconditionally advance baselines on successful MSR reads. */
    st->prev_aperf = cur_aperf;
    st->prev_mperf = cur_mperf;

    if (rc == -ENODATA) {
        /* C-state idle (no C0 progress): keep last sample intact. */
        return;
    }

    struct cpufreq_sample s;
    memset(&s, 0, sizeof(s));
    s.base_khz   = s_base_khz;
    s.source     = CPUFREQ_SOURCE_X86_APERF_MPERF;
    s.cpc_space  = CPUFREQ_CPC_SPACE_NONE;
    s.cpu_id     = cpu;
    s.sampled_ns = arch_clocksource_read_ns();

    if (rc == 0) {
        s.cur_khz = cur_khz;
        s.state   = CPUFREQ_OK;
        s.reason  = CPUFREQ_REASON_NONE;
    } else {
        s.cur_khz = 0U;
        s.state   = CPUFREQ_READ_ERROR;
        s.reason  = CPUFREQ_REASON_INVALID_DELTA;
    }
    cpufreq_publish(cpu, &s);
}

void arch_cpufreq_global_info(struct cpufreq_global_info *out)
{
    if (!out)
        return;
    out->backend_name  = "x86_aperf";
    out->tsc_invariant = __atomic_load_n(&s_tsc_invariant, __ATOMIC_ACQUIRE);
    out->arat          = __atomic_load_n(&s_arat, __ATOMIC_ACQUIRE);
}
