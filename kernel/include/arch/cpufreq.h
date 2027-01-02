#ifndef _ARCH_CPUFREQ_H
#define _ARCH_CPUFREQ_H

/*
 * arch/cpufreq.h — arch-neutral read-only CPU frequency facade (CPUFREQ-S0)
 *
 * Mirrors kernel/include/arch/thermal.h: weak backend hooks live in
 * kernel/driver/cpufreq.c and default to an explicit "unsupported"
 * sample instead of fabricating a frequency.  User space never talks to
 * this facade directly — procfs snapshots the cached samples
 * (cpufreq_read) and formats /proc/cpufreq lock-free.
 */

#include <stddef.h>
#include <stdint.h>

#define CPUFREQ_MAX_SANE_KHZ  UINT32_C(20000000)   /* 20 GHz upper sanity bound */
#define CPUFREQ_STALE_NS      UINT64_C(3000000000) /* 3 seconds, matching thermal */

enum cpufreq_state {
    CPUFREQ_OK = 0,           /* "ok"          : cur_khz valid & fresh */
    CPUFREQ_STATIC_META,      /* "static_meta" : min/max/base valid; no live cur_khz */
    CPUFREQ_UNSUPPORTED,      /* "unsupported" : hypervisor, missing feature, or no backend */
    CPUFREQ_READ_ERROR,       /* "read_error"  : transient MSR/decode failure */
    CPUFREQ_STALE,            /* "stale"       : read-side demotion: OK sample > 3s old */
};

enum cpufreq_reason {
    CPUFREQ_REASON_NONE = 0,             /* "none" */
    CPUFREQ_REASON_BACKEND_UNAVAILABLE,  /* "backend_unavailable" */
    CPUFREQ_REASON_HYPERVISOR,           /* "hypervisor" */
    CPUFREQ_REASON_NO_APERF_MPERF,       /* "no_aperf_mperf" */
    CPUFREQ_REASON_NO_INVARIANT_TSC,     /* "no_invariant_tsc" */
    CPUFREQ_REASON_NO_BASE_FREQ,         /* "no_base_freq" */
    CPUFREQ_REASON_NO_CPC,               /* "no_cpc" */
    CPUFREQ_REASON_CPC_PCC_ONLY,         /* "cpc_pcc_only" */
    CPUFREQ_REASON_CPC_META_ONLY,        /* "cpc_meta_only" */
    CPUFREQ_REASON_REG_READ,             /* "reg_read" */
    CPUFREQ_REASON_INVALID_DELTA,        /* "invalid_delta" */
};

enum cpufreq_source {
    CPUFREQ_SOURCE_NONE = 0,             /* "none" */
    CPUFREQ_SOURCE_X86_APERF_MPERF,      /* "x86_aperf" */
    CPUFREQ_SOURCE_ACPI_CPPC_META,       /* "acpi_cppc_meta" */
};

enum cpufreq_cpc_space {
    CPUFREQ_CPC_SPACE_NONE = 0,          /* "none" */
    CPUFREQ_CPC_SPACE_SYSMEM,            /* "sysmem" (ACPI GAS 0x00) */
    CPUFREQ_CPC_SPACE_PCC,               /* "pcc"    (ACPI GAS 0x0A) */
    CPUFREQ_CPC_SPACE_FFH,               /* "ffh"    (ACPI GAS 0x7F) */
    CPUFREQ_CPC_SPACE_OTHER,             /* "other" */
};

struct cpufreq_sample {
    uint32_t cur_khz;         /* meaningful only when state == CPUFREQ_OK */
    uint32_t base_khz;        /* nominal/base frequency in kHz (0 = unknown) */
    uint32_t min_khz;         /* minimum frequency in kHz (0 = unknown) */
    uint32_t max_khz;         /* maximum frequency in kHz (0 = unknown) */
    uint32_t state;           /* enum cpufreq_state */
    uint32_t reason;          /* enum cpufreq_reason */
    uint32_t source;          /* enum cpufreq_source */
    uint32_t cpc_space;       /* enum cpufreq_cpc_space */
    uint32_t cpu_id;
    uint64_t sampled_ns;      /* arch_clocksource_read_ns() */
};

/* Canonical Backend names (underscore-consistent, max 23 chars):
 * "x86_aperf" | "acpi_cppc" | "none" */
struct cpufreq_global_info {
    const char *backend_name;
    int8_t      tsc_invariant;/* 1=yes, 0=no, -1=na (aarch64) */
    int8_t      arat;         /* 1=yes, 0=no, -1=na (aarch64) */
};

/* Raw integer fields extracted from an ACPI _CPC package for pure decoding. */
struct cpufreq_cppc_raw {
    uint32_t num_entries;
    uint32_t revision;
    uint32_t highest_perf;
    uint32_t nominal_perf;
    uint32_t lowest_nonlinear_perf;
    uint32_t lowest_perf;
    uint32_t lowest_mhz;      /* CPPC v3 index 21 (0 if absent/non-integer) */
    uint32_t nominal_mhz;     /* CPPC v3 index 22 (0 if absent/non-integer) */
};

/* Weak backend hooks (defaults live in kernel/driver/cpufreq.c). */
int  arch_cpufreq_init(void);
int  arch_cpufreq_on_acpi_ready(void);
void arch_cpufreq_tick(uint32_t cpu);
void arch_cpufreq_global_info(struct cpufreq_global_info *out);

/* Arch-neutral subsystem & cache API. */
int  cpufreq_subsys_init(void);
void cpufreq_publish(uint32_t cpu, const struct cpufreq_sample *in);
void cpufreq_read(uint32_t cpu, struct cpufreq_sample *out);

/* Pure-function decode helpers (kernel/driver/cpufreq_decode.c). */
int cpufreq_decode_aperf_mperf(uint64_t prev_aperf, uint64_t prev_mperf,
                               uint64_t cur_aperf, uint64_t cur_mperf,
                               uint32_t base_khz, uint32_t *out_cur_khz);

int cpufreq_decode_cppc_meta(const struct cpufreq_cppc_raw *raw,
                             uint32_t *out_min_khz,
                             uint32_t *out_base_khz,
                             uint32_t *out_max_khz);

enum cpufreq_cpc_space cpufreq_decode_gas_space(const uint8_t *buf, size_t len);

#ifdef OS01_HOST_TEST
void cpufreq_test_reset(void);
#endif

#endif /* _ARCH_CPUFREQ_H */
