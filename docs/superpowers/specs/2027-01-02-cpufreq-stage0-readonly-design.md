# Cross-Architecture Read-Only CPU Frequency Observation Design Spec (`CPUFREQ-S0`)

**Date**: 2027-01-02  
**Status**: Approved (2-Track Subagent Review Round 2)  
**Target Branch**: `feat/cpufreq-stage0-readonly`  
**Base Commit**: `7e7334a`  
**Primary Hardware Targets**:  
- `x86_64`: AMD Ryzen 9 7845HX (bare-metal UEFI)  
- `aarch64`: Orange Pi 6 Plus (CIX P1 / CD8160 / Sky1, `8×Cortex-A720 + 4×Cortex-A520`, ACPI-only UEFI `BiosV1.4`)  
**Dual-Arch Compatibility**: `x86_64-clang` and `aarch64-clang` (`qemu-virt`, `rpi5`, `opi6plus`)

---

## 1. Problem Statement & Goals

Before investing in active CPU frequency scaling (DVFS / governors), OS01 needs a low-risk, strictly read-only observability layer to answer two concrete bare-metal questions:

1. **What frequency are physical targets actually running at?** On bare-metal `x86_64` (Ryzen 9 7845HX), OS01 currently has no visibility into effective clock frequency or whether `Invariant TSC` / `ARAT` safety gates hold. On Orange Pi 6 Plus (CIX Sky1), OS01 has not yet inspected the firmware's ACPI `_CPC` (CPPC) tables to confirm whether cores boot locked at a low frequency or which register address space (`PCC`, `SystemMemory`, or `FFH`/AMU) `BiosV1.4` exposes.
2. **How should frequency telemetry surface to userspace without destabilizing existing contracts?** `user/monitor` already consumes `/proc/stat`, `/proc/thermal`, `/proc/meminfo`, and `/proc/<pid>/status` under strict bounded-read and `Version: 1` key-value contracts. Frequency telemetry must follow the same architecture-neutral facade, snapshot, and pure-function decode discipline established by `kernel/driver/thermal.c`.

### Goals

- Introduce an architecture-neutral, **strictly read-only** CPU frequency facade (`kernel/include/arch/cpufreq.h`, `kernel/driver/cpufreq.c`, `kernel/driver/cpufreq_decode.c`) mirroring `kernel/driver/thermal.c` (weak backend hooks, per-CPU leaf-lock cache slots, pure-function decode for hosttests, `register_subsys_deps` initialization).
- Implement an **`x86_64` `APERF`/`MPERF` backend** (`kernel/arch/x86_64/cpu/cpufreq.c`) that computes per-logical-CPU effective frequency at 1 Hz using `arch_rdmsr_safe()`, gated on `!hypervisor`, `CPUID.06H:ECX[0]`, `CPUID.80000007H:EDX[8]` (Invariant TSC), and an active calibrated TSC `clocksource_freq_hz()`, while also reporting `TscInvariant` and `Arat` (`CPUID.06H:EAX[2]`).
- Implement an **AArch64 ACPI `_CPC` read-only probe backend** (`kernel/acpi/acpi_cppc.c` + `kernel/arch/aarch64/cpu/cpufreq.c`) on top of uACPI 7.0.0 that parses `_CPC` static metadata (ACPI 6.4/6.5 CPPC v2/v3 package indices, optional MHz fields, and register GAS address spaces) and maps Processor `_UID` to logical `cpu_id` via MADT GICC—**without touching any PCC shared memory or doorbell**.
- Expose per-CPU frequency state via a dedicated **`/proc/cpufreq`** (`PROCFS_TYPE_CPUFREQ = 23`) using `procfs_snap.c` + `procfs_fmt.c` (`Version: 1`), leaving `/proc/stat` and `/proc/cpuinfo` unchanged.
- Integrate `/proc/cpufreq` into `user/monitor` (`collect` → `model` → `render` / `monitor_wm_fmt`) with graceful `ENOENT` fallback on older kernels and pure integer formatting (zero floating-point).

### Non-Goals (Out of Scope)

- **Raspberry Pi 5 (`bcm2835_mbox`) clock backend**: Explicitly deferred; `rpi5` builds cleanly and reports `state=unsupported reason=backend_unavailable`.
- **Any active frequency or voltage mutation**: No `MSR_AMD_CPPC_REQ`, no P-state writes, no PCC doorbell writes, no governors (`ondemand`/`schedutil`), no `cpuidle`/`_LPI`, and no thermal throttling feedback.
- **Boot/UEFI ABI or `libc` ABI changes**: Zero changes to `boot/uefi/`, `shared/include/arch/aarch64/acpi.h`, or `libc/`.
- **AMU (`FFH`) counter polling on AArch64**: Stage 0 records whether `_CPC` advertises `FFH` vs `PCC` vs `SystemMemory`; live `AMEVCNTR0*` polling is deferred until Sky1 hardware evidence confirms `BiosV1.4` exposes `FFH`.

---

## 2. Architecture-Neutral Facade & Data Model

### 2.1 Public Types, Canonical Wire Strings, and Hooks (`kernel/include/arch/cpufreq.h`)

Mirrors `kernel/include/arch/thermal.h` so both architectures compile `kernel/driver/cpufreq.c` and `kernel/driver/cpufreq_decode.c` unconditionally via `NEUTRAL_KERNEL_C_SOURCES`:

```c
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

/* Canonical Backend names (underscore-consistent with source strings, max 23 chars):
 * "x86_aperf" | "acpi_cppc" | "none" */
struct cpufreq_global_info {
    const char *backend_name;
    int8_t      tsc_invariant;/* 1=yes, 0=no, -1=na (aarch64) */
    int8_t      arat;         /* 1=yes, 0=no, -1=na (aarch64) */
};
```

**Weak backend hooks** (defaults in `kernel/driver/cpufreq.c` return `0` / `CPUFREQ_UNSUPPORTED` / `"none"`):
- `int  arch_cpufreq_init(void);`
- `int  arch_cpufreq_on_acpi_ready(void);`
- `void arch_cpufreq_tick(uint32_t cpu);` (called from local timer tick on `x86_64`; weak no-op elsewhere)
- `void arch_cpufreq_global_info(struct cpufreq_global_info *out);`

**Neutral API**:
- `int  cpufreq_subsys_init(void);` (registered via `register_subsys_deps("cpufreq", cpufreq_subsys_init, ...)` depending on `"clocksource"` — matching `kernel/driver/thermal.c`; OS01 has no `"percpu"` subsystem name and the per-CPU table is published before `SUBSYS_PHASE_STORAGE` — always returns `0` so absence never blocks boot)
- `void cpufreq_publish(uint32_t cpu, const struct cpufreq_sample *in);`
- `void cpufreq_read(uint32_t cpu, struct cpufreq_sample *out);`

### 2.2 Per-CPU Cache & Concurrency Contract (`kernel/driver/cpufreq.c`)

- **Dynamic sizing & release publication**: Mirrors `kernel/driver/thermal.c`. `cpufreq_subsys_init()` allocates `cache[cap]` for `num_cpus` (fallback `1`), initializes every slot's `spinlock_T` and default `CPUFREQ_UNSUPPORTED / BACKEND_UNAVAILABLE` sample, publishes `s_cpufreq_ready` with `__ATOMIC_RELEASE` so `arch_cpufreq_init()` can populate slots through `cpufreq_publish()`, then calls `arch_cpufreq_init()`. Any reader or tick arriving before publication sees `s_cpufreq_ready == 0` (`__ATOMIC_ACQUIRE`) and fails closed cleanly; pre-init readers never touch the locks.
- **Leaf-lock discipline (`KERNEL_LOCKDEP=1` & `ASSERT_CAN_SLEEP`)**:
  - `cpufreq_publish(cpu, in)` acquires `cache[cpu].lock` with `irqsave`, copies `struct cpufreq_sample` atomically as a group, and unlocks immediately.
  - `cache[cpu].lock` is a **strict leaf lock**: no MSR read, no AML evaluation, no memory allocation, and no other lock may ever be nested inside it.
  - Callers MUST NOT hold a scheduler runqueue lock, `task_list_lock`, or VFS lock when calling `cpufreq_publish()` or `cpufreq_read()`.
- **Read-side staleness rule**:
  - `cpufreq_read(cpu, out)` copies `cache[cpu]` under its leaf lock, then outside the lock checks: **only** when `out->state == CPUFREQ_OK` and `now_ns > out->sampled_ns && (now_ns - out->sampled_ns) > CPUFREQ_STALE_NS`, demotes `out->state = CPUFREQ_STALE` (leaving `cache[cpu]` unmodified).
  - `CPUFREQ_STATIC_META` is **exempt** from staleness demotion.

### 2.3 Pure-Function Decode Module (`kernel/driver/cpufreq_decode.c`)

Standalone, lock-free, allocation-free, zero arch headers (compiled directly in `hosttests`):

1. **`enum cpufreq_delta_status` + `int cpufreq_decode_aperf_mperf(uint64_t prev_aperf, uint64_t prev_mperf, uint64_t cur_aperf, uint64_t cur_mperf, uint32_t base_khz, uint32_t *out_cur_khz)`**:
   - Rejects `base_khz == 0` or `out_cur_khz == NULL` with `-EINVAL`.
   - **Distinguishes C-state idle from counter reset/overflow**:
     - If `cur_aperf == prev_aperf && cur_mperf == prev_mperf`: returns **`-ENODATA`** (core spent the entire interval in C-state where neither `APERF` nor `MPERF` increments — normal idle, NOT an error).
     - If `cur_aperf < prev_aperf || cur_mperf < prev_mperf` (hardware resets both MSRs to `0` on overflow of either) OR `cur_mperf == prev_mperf` while `cur_aperf > prev_aperf`: returns **`-EAGAIN`** (reset/wrap or invalid zero denominator; caller MUST update `prev = cur` to re-prime the baseline).
   - Computes `d_aperf = cur_aperf - prev_aperf`, `d_mperf = cur_mperf - prev_mperf`.
   - Computes `khz = ((__uint128_t)base_khz * (__uint128_t)d_aperf) / (__uint128_t)d_mperf`.
   - Rejects `khz == 0 || khz > CPUFREQ_MAX_SANE_KHZ` with `-ERANGE`.
   - Returns `0` and writes `*out_cur_khz = (uint32_t)khz`.
2. **`int cpufreq_decode_cppc_meta(const struct cpufreq_cppc_raw *raw, uint32_t *out_min_khz, uint32_t *out_base_khz, uint32_t *out_max_khz)`**:
   - Requires `raw != NULL`, `out_* != NULL`, `raw->revision >= 2`, and `raw->num_entries >= 21` (`CPPC_V2_NUM_ENT = 21`, indices `0..20`); rejects truncated packages with `-EINVAL`.
   - If CPPC v3 frequency fields are present (`raw->num_entries >= 23 && raw->nominal_mhz > 0`):
     - Overflow-checks `raw->nominal_mhz <= CPUFREQ_MAX_SANE_KHZ / 1000u`; sets `base_khz = raw->nominal_mhz * 1000u`.
     - If `raw->lowest_mhz > 0 && raw->lowest_mhz <= raw->nominal_mhz`, sets `min_khz = raw->lowest_mhz * 1000u`.
     - If `raw->highest_perf > 0 && raw->nominal_perf > 0 && raw->highest_perf >= raw->nominal_perf`: computes `max_khz = ((__uint128_t)base_khz * raw->highest_perf) / raw->nominal_perf` (clamped/rejected if `> CPUFREQ_MAX_SANE_KHZ`).
     - If `min_khz == 0 && raw->lowest_perf > 0 && raw->nominal_perf > 0 && raw->lowest_perf <= raw->nominal_perf`: derives `min_khz = ((__uint128_t)base_khz * raw->lowest_perf) / raw->nominal_perf`.
   - If `raw->nominal_mhz == 0` (CPPC v2 or v3 omitting MHz): returns `0` with `min_khz = base_khz = max_khz = 0` so caller still publishes `CPUFREQ_STATIC_META` + `cpc_space`.
3. **`enum cpufreq_cpc_space cpufreq_decode_gas_space(const uint8_t *buf, size_t len)`**:
   - Pure helper validating an ACPI Generic Register Descriptor (`0x82`) buffer: requires `buf != NULL && len >= 15u && buf[0] == 0x82u && (uint16_t)(buf[1] | ((uint16_t)buf[2] << 8)) == 12u`.
   - Checks `bit_width = buf[4]`: if `bit_width == 0u` (unimplemented null register descriptor), returns `CPUFREQ_CPC_SPACE_NONE`.
   - Maps `buf[3]` (`AddressSpaceId`): `0x00 -> SYSMEM`, `0x0A -> PCC`, `0x7F -> FFH`, else `OTHER`.

---

## 3. Architecture Backends

### 3.1 `x86_64` Backend: Per-CPU `APERF`/`MPERF` (`kernel/arch/x86_64/cpu/cpufreq.c`)

#### Boot-Time Probe (`arch_cpufreq_init()`)
1. Query `CPUID.01H:ECX[31]` (Hypervisor Present), `CPUID.06H:ECX[0]` (Hardware Coordination Feedback / `APERF`/`MPERF`), `CPUID.06H:EAX[2]` (ARAT), and `CPUID.80000007H:EDX[8]` (Invariant TSC, gated on `CPUID.80000000H:EAX >= 0x80000007`).
2. Store `s_tsc_invariant`, `s_arat`, and `s_backend_name = "x86_aperf"`.
3. Check active TSC clocksource frequency: in OS01 (`kernel/arch/x86_64/platform/time.c` + `kernel/time/clocksource.c:47`), `clocksource_freq_hz()` returns **strictly** the calibrated TSC frequency (`CPUID.15H` or `rtc_pie_calibrate`), and `0` if TSC calibration failed. Verify `clocksource_is_active()` (or `tsc_hz > 0`) and `tsc_hz >= 1000000ULL && tsc_hz / 1000ULL <= CPUFREQ_MAX_SANE_KHZ`; set `s_base_khz = (uint32_t)(tsc_hz / 1000ULL)`. (Note: on AMD Ryzen 9 7845HX, `MPERF` ticks at P0/nominal TSC rate, matching calibrated Invariant TSC frequency.)
4. Fail-closed gate checks (in order):
   - `hypervisor` → publish `UNSUPPORTED / HYPERVISOR` to all slots, leave `s_sampling_enabled = 0`.
   - `!has_aperf_mperf` → `UNSUPPORTED / NO_APERF_MPERF`.
   - `!tsc_invariant` → `UNSUPPORTED / NO_INVARIANT_TSC`.
   - `s_base_khz == 0` → `UNSUPPORTED / NO_BASE_FREQ`.
5. Probe `MSR_IA32_MPERF` (`0xE7`) and `MSR_IA32_APERF` (`0xE8`) on BSP via `arch_rdmsr_safe()`. On error (`-EIO`), publish `READ_ERROR / REG_READ` and leave `s_sampling_enabled = 0`.
6. Allocate `s_x86_state[cap]` (separate from `percpu_t` so assembly-visible `percpu_t` offsets are untouched), zero-initialize, and publish `s_x86_state_cap = cap` followed by `__atomic_store_n(&s_sampling_enabled, 1u, __ATOMIC_RELEASE)`.

#### 1 Hz Per-CPU Local Tick Sampling (`arch_cpufreq_tick(uint32_t cpu)`)
- **Single-accounting hook placement**: Called **inside the exact same BSP/AP guard** as `sched_account_tick(in_user)` in `kernel/arch/x86_64/intr/apic/lapic_timer.c:216` and `kernel/time/tick.c:29` so BSP is never double-ticked when LAPIC timer is active.
- **Acquire guard & zero-sleep IRQ safety**:
  - Fast path checks `__atomic_load_n(&s_sampling_enabled, __ATOMIC_ACQUIRE)` and `cpu < s_x86_state_cap`; returns immediately if not ready (eliminating any AP early-tick init race).
  - Increments `st->tick_accum`; when `< tick_hz` (`100u`), returns immediately.
  - At `tick_accum == tick_hz`: resets `tick_accum = 0`, reads `MSR_IA32_MPERF` (`0xE7`) and `MSR_IA32_APERF` (`0xE8`) via `arch_rdmsr_safe()` **strictly outside** any spinlock.
  - `#GP` (vector 13) is a synchronous exception unaffected by `IF == 0`, so `arch_msr_gp_fixup()` recovers cleanly inside IRQ context without sleeping or acquiring locks.
  - If either `arch_rdmsr_safe()` fails: sets `st->primed = false` and publishes `CPUFREQ_READ_ERROR / REG_READ`.
  - If `!st->primed`: stores `prev_aperf = cur_aperf`, `prev_mperf = cur_mperf`, `primed = true`, and returns (no premature `OK` before a real 1 s window).
  - Otherwise calls `cpufreq_decode_aperf_mperf(...)`:
    - `0`: updates `prev = cur`, publishes `CPUFREQ_OK / NONE` with `cur_khz`, `base_khz = s_base_khz`, `sampled_ns = arch_clocksource_read_ns()`.
    - `-ENODATA` (C-state idle, `cur == prev`): updates `prev = cur`; **does NOT publish an error** (leaves prior sample untouched; if core stays idle > 3 s, read-side staleness surfaces `stale`, or next active tick immediately refreshes `ok`).
    - `-EAGAIN` (counter reset/overflow, `cur < prev`): updates `prev = cur` to re-prime baseline and publishes `CPUFREQ_READ_ERROR / INVALID_DELTA` (recovers on next 1 s tick).
    - `-ERANGE`: updates `prev = cur` and publishes `CPUFREQ_READ_ERROR / INVALID_DELTA`.

---

### 3.2 AArch64 Backend: uACPI `_CPC` Read-Only Probe (`kernel/acpi/acpi_cppc.c` + `kernel/arch/aarch64/cpu/cpufreq.c`)

#### Architecture Split & Stack Discipline
- `kernel/acpi/acpi_cppc.c` is added to `NEUTRAL_KERNEL_C_SOURCES` alongside `acpi_thermal.c` and `acpi_fan.c` (compiled to inline no-op stubs when `UACPI_BAREBONES_MODE` or `!OS01_HAS_AML`).
- `kernel/acpi/acpi_core.c` invokes `(void)acpi_cppc_probe();` right after `acpi_fan_probe()` inside the async uACPI init kthread (sleepable context, `ASSERT_CAN_SLEEP` satisfied).
- **Stack frame safety (`-Wframe-larger-than=512`)**: All probe tables (`s_madt_map[64]`, `s_cppc_entries[64]`) are file-scope `static` (accessed exclusively by the single-threaded async ACPI init worker before `__ATOMIC_RELEASE` publication), never allocated on the stack.

#### MADT GICC `_UID` → Logical `cpu_id` Mapping (Zero UEFI ABI Change)
1. Calls `uacpi_table_find_by_signature(ACPI_MADT_SIGNATURE, &madt_tbl)`. On failure, returns `0` cleanly.
2. Validates `madt_tbl.hdr->length >= sizeof(struct acpi_madt)`.
3. Walks subtables starting at `offset = sizeof(struct acpi_madt)`:
   - Checks `offset + 2 <= madt_len`, `entry->length >= 2`, and `offset + entry->length <= madt_len` (prevents infinite loop or OOB read on corrupt tables).
   - For `entry->type == ACPI_MADT_ENTRY_TYPE_GICC` (`0x0B`) with `entry->length >= 76`:
     - Checks `flags & (ACPI_MADT_GICC_ENABLED | ACPI_MADT_GICC_ONLINE_CAPABLE)` (`(1u << 0) | (1u << 3)`).
     - Reads `gicc->acpi_id` (ACPI Processor UID, offset `+8`, `uint32_t`) and `gicc->mpidr` (offset `+68`, `uint64_t`).
     - **Aff3 safety guard**: In OS01, both BSP (`kernel/arch/aarch64/boot/main.c:1047`) and APs (`kernel/arch/aarch64/smp/smp.c:583`) store `mpidr_el1[31:0]` into `percpu_data[cpu].arch_processor_id`. If `(mpidr & 0xFF00000000ULL) != 0` (non-zero `Aff3`), log a warning and skip that entry fail-closed rather than aliasing.
     - Matches `(mpidr & 0x00FFFFFFu) == (percpu_data[cpu].arch_processor_id & 0x00FFFFFFu)` across `cpu < percpu_table_capacity()`; rejects duplicate lower-24-bit matches fail-closed.
4. **Always calls `uacpi_table_unref(&madt_tbl)`** on every exit path before proceeding.

#### `_CPC` Namespace Discovery & ACPI 6.4/6.5 Field Indices
1. Walks namespace for:
   - Devices with `_HID == "ACPI0007"`: evaluates `_UID` accepting **both** `UACPI_OBJECT_INTEGER` and `UACPI_OBJECT_STRING` (strict base-10 decimal parse for string `_UID`), mapping to `logical_cpu` via `s_madt_map`.
   - Legacy `UACPI_OBJECT_PROCESSOR` objects (`uacpi_eval_simple(node, NULL, &obj)` → `uacpi_object_get_processor_info()` → `id`), as fallback.
2. Evaluates `_CPC` via `uacpi_eval_typed(node, "_CPC", UACPI_OBJECT_PACKAGE_BIT, &pkg)`:
   - Validates `pkg->package->count >= 21` (`CPPC_V2_NUM_ENT`).
   - Extracts `num_entries = pkg[0]` and `revision = pkg[1]` (must be Integers, `num_entries >= 21`, `pkg->package->count >= num_entries`).
   - Extracts static performance integers if `UACPI_OBJECT_INTEGER` (0 if Register Buffer):
     - `pkg[2]` = `HighestPerformance`
     - `pkg[3]` = `NominalPerformance`
     - `pkg[4]` = `LowestNonlinearPerformance`
     - `pkg[5]` = `LowestPerformance`
   - Classifies register address spaces via `cpufreq_decode_gas_space()` on **ACPI 6.4/6.5 canonical indices**:
     - `pkg[7]` = `DesiredPerformanceRegister`
     - `pkg[13]` = `ReferencePerformanceCounterRegister`
     - `pkg[14]` = `DeliveredPerformanceCounterRegister`
     (Priority if mixed: record `PCC` if any of `{7, 13, 14}` uses `PCC`, else `FFH`, else `SYSMEM`, else `OTHER`/`NONE`.)
   - If `num_entries >= 23 && pkg->package->count >= 23`:
     - `pkg[21]` = `LowestFrequency` (MHz, if `UACPI_OBJECT_INTEGER`, else `0`)
     - `pkg[22]` = `NominalFrequency` (MHz, if `UACPI_OBJECT_INTEGER`, else `0`)
   - **Immediately calls `uacpi_object_unref(pkg)`** before touching any cpufreq state or locks.
   - Calls `cpufreq_decode_cppc_meta(...)` and records `s_cppc_entries[logical_cpu]`.
   - Logs one concise `log_info` line per CPU (or cluster summary): `[cpufreq] acpi_cppc cpu%u rev=%u ent=%u space=%s perf=%u/%u/%u mhz=%u/%u`.
3. Publishes via `arch_cpufreq_on_acpi_ready()`:
   - If `acpi_cppc_available()` is true, sets `s_backend_name = "acpi_cppc"` (`__ATOMIC_RELEASE`) and publishes each mapped CPU slot:
     - `state = CPUFREQ_STATIC_META`
     - `reason = (cpc_space == CPUFREQ_CPC_SPACE_PCC) ? CPUFREQ_REASON_CPC_PCC_ONLY : CPUFREQ_REASON_CPC_META_ONLY`
     - `source = CPUFREQ_SOURCE_ACPI_CPPC_META`
     - `cur_khz = 0`, `base_khz`, `min_khz`, `max_khz`, `cpc_space`, `sampled_ns = arch_clocksource_read_ns()`.

---

## 4. `/proc/cpufreq` Contract

### 4.1 Procfs Wiring & Single Source of Truth for Buffer Sizes
- `kernel/include/fs/procfs.h`: add `#define PROCFS_TYPE_CPUFREQ 23`.
- `kernel/include/fs/procfs_fmt.h`:
  ```c
  #define PROCFS_CPUFREQ_MAX_CPUS   64u
  #define PROCFS_CPUFREQ_HDR_CAP   192u  /* fixed ~91 B + Backend <= 23 B + margin */
  #define PROCFS_CPUFREQ_LINE_CAP  256u  /* worst-case u32/u64 line ~220 B + margin */
  #define PROCFS_CPUFREQ_CAP \
      (PROCFS_CPUFREQ_HDR_CAP + PROCFS_CPUFREQ_MAX_CPUS * PROCFS_CPUFREQ_LINE_CAP) /* 16576 B */
  ```
- `kernel/fs/procfs.c`: expose `"cpufreq"` in root `/proc` readdir and lookup with `child_size = PROCFS_CPUFREQ_CAP` (never a hardcoded literal), using the per-file snapshot lifecycle. Update `hosttests/cases/test_event_trace.c` root `/proc` entry list to include `"cpufreq"`.
- `kernel/fs/procfs_snap.c`: `build_cpufreq()` allocates `PROCFS_CPUFREQ_HDR_CAP + ncpu * PROCFS_CPUFREQ_LINE_CAP`, snapshots `arch_cpufreq_global_info()` and per-CPU `cpufreq_read(i, &s)` (each under its own leaf lock), then invokes `procfs_fmt_cpufreq()` completely unlocked.

### 4.2 Canonical Wire Format (`Version: 1`)

```text
Version: 1
SampleNs: 184239100421
Backend: x86_aperf
TscInvariant: 1
Arat: 1
CpuCount: 12
cpu0:	online=1 state=ok reason=none source=x86_aperf cpc_space=none cur_khz=3842000 base_khz=3000000 min_khz=0 max_khz=0 sampled_ns=184000000000
```

- **Canonical header keys** (all 6 required, no duplicates):
  - `Version: 1`
  - `SampleNs: <u64>`
  - `Backend: <x86_aperf|acpi_cppc|none>` (max 23 chars, underscore-consistent with `source`)
  - `TscInvariant: <0|1|na>`
  - `Arat: <0|1|na>`
  - `CpuCount: <u32>` (`0..64`)
- **Canonical per-CPU lines**: `cpu<N>:\t` (`N` contiguous `0..CpuCount-1`) with `online`, `state`, `reason`, `source`, `cpc_space`, `cur_khz`, `base_khz`, `min_khz`, `max_khz` (`uint32_t`), `sampled_ns` (`uint64_t`).
- **Worst-case byte count**: Header `<= 120` B (`< 192` B); per-CPU line with `uint32_t` max values and longest canonical enums (`static_meta`, `backend_unavailable`, `acpi_cppc_meta`, `sysmem`) is `<= 222` B (`< 256` B).

---

## 5. `user/monitor` Integration

### 5.1 Collector (`user/monitor/collect.{h,c}`)
- Shared constants byte-matched to `procfs_fmt.h`:
  - `MONITOR_CPUFREQ_HDR_CAP = 192`, `MONITOR_CPUFREQ_LINE_CAP = 256`, `MONITOR_CPUFREQ_CAP = 16576`.
- **Truncation-safe read**: `collect.c` reads up to `MONITOR_CPUFREQ_CAP + 1` bytes; if `bytes_read > MONITOR_CPUFREQ_CAP`, fail with `-EOVERFLOW` (never silently truncate).
- **Strict `monitor_parse_cpufreq(const char *buf, size_t len, struct monitor_cpufreq_sample *out)`**:
  - Requires all 6 header keys (`Version == 1`, non-empty `Backend`, `SampleNs`, `TscInvariant` in `{"0","1","na"}`, `Arat` in `{"0","1","na"}`, `CpuCount <= MONITOR_MAX_CPU`); rejects missing or duplicated header keys with `-EINVAL`.
  - Accepts `\t` or `' '` after `cpu<N>:`; parses `<N>` strictly as unsigned base-10 (no sign, no leading zeros except `"0"`, no hex/garbage); requires `N < CpuCount` and no duplicate `<N>`.
  - Rejects duplicate recognized `k=v` keys within a `cpu<N>:` line; ignores unknown keys on both header and `cpu<N>:` lines for forward compatibility.
  - Verifies `parsed_cpu_lines == CpuCount` (catches truncated or sparse payloads).
  - Does **not** reject `sampled_ns > SampleNs` (lockless cross-CPU snapshots can exhibit minor timestamp skew).
- **Error isolation**:
  - `open("/proc/cpufreq", O_RDONLY)` returning `ENOENT` sets `out->cpufreq_present = false` without failing collection (backward-compatible with older kernels; no new `os01_pledge` permissions needed beyond existing `/proc` read access).
  - Any other read or parse error sets `out->cpufreq_present = false` and `out->cpufreq_error = true` so the model clears all frequency fields rather than carrying stale values forward.

### 5.2 Model (`user/monitor/model.{h,c}`)
- Per-CPU row (`struct monitor_cpu_row`):
  - `freq_valid = (c->online == 1u && c->state == MONITOR_CPUFREQ_STATE_OK && c->cur_khz > 0u)`.
  - `freq_khz = freq_valid ? c->cur_khz : 0u`.
  - `freq_max_khz = (c->online == 1u) ? (c->max_khz ? c->max_khz : c->base_khz) : 0u`.
- Summary (`struct monitor_model`):
  - Aggregates **only** `online == 1` CPUs:
    - `freq_ok_count`: count of CPUs with `freq_valid == true`.
    - `freq_min_cur_khz` / `freq_max_cur_khz`: min/max `freq_khz` across `freq_valid` CPUs; **explicitly `0` when `freq_ok_count == 0`** (never left at a `UINT32_MAX` sentinel).
    - `freq_cap_max_khz`: max of `freq_max_khz` across online CPUs in `OK` or `STATIC_META` state (`0` when unadvertised; never divides by `freq_cap_max_khz`).
  - On missing or invalid `/proc/cpufreq` round, sets `cpufreq_available = false`, `freq_ok_count = 0`, `freq_min_cur_khz = 0`, `freq_max_cur_khz = 0`, `freq_cap_max_khz = 0`, and clears `freq_valid = false` on every row.

### 5.3 Pure-Integer Presentation (`user/monitor/render.c` & `user/monitor/monitor_wm_fmt.c`)
- **`int monitor_fmt_khz(uint32_t khz, char *out, size_t cap)`** (zero floating-point, minimum recommended `cap >= 16`):
  - `khz == 0`: writes `"--"`.
  - `khz >= 999500u` (eliminates `"1000 MHz"` discontinuity at `999500..999999` kHz): uses **`uint64_t` promotion** `uint64_t centi_ghz = ((uint64_t)khz + 5000ULL) / 10000ULL;` → `snprintf(out, cap, "%u.%02u GHz", (unsigned)(centi_ghz / 100ULL), (unsigned)(centi_ghz % 100ULL))` (no `uint32_t` wrap near `UINT32_MAX`).
  - `1u <= khz < 500u`: writes `"<1 MHz"`.
  - `500u <= khz < 999500u`: `uint32_t mhz = (khz + 500u) / 1000u;` → `snprintf(out, cap, "%u MHz", mhz)`.
  - Checks `snprintf` return against `cap`; on truncation writes `""` / returns `-EOVERFLOW` so narrow columns never emit half-truncated units like `"3.84 G"`.
- **TUI (`render.c`) & GUI (`monitor_wm_fmt.c`)**:
  - Summary strip next to `Temp:`: `Freq: 3.84 GHz` (`min == max`), `Freq: 1.80-3.84 GHz` (`min < max`), `Freq: -- (cap 2.60 GHz)` (`freq_ok_count == 0 && freq_cap_max_khz > 0`), or `Freq: --`.
  - Per-CPU table: fixed-width `FREQ` column (`%10s`, e.g., `  3.84 GHz` or `        --`).

---

## 6. Verification & Acceptance Strategy

1. **Host Unit Tests (`test-host` + catalog registration)**:
   - Register `test_cpufreq_decode`, `test_procfs_cpufreq_fmt`, and `test_monitor_cpufreq_parse` in `config/test-catalog.json` / `config/test-scenarios.json` and pass `python3 scan_tests.py --check-drift` + `make check-test-catalog`.
   - `test_cpufreq_decode`: 128-bit `APERF`/`MPERF` normal/boost ratios, C-state idle (`cur == prev` -> `-ENODATA`), counter wrap/reset (`cur < prev` -> `-EAGAIN`), zero `d_mperf` -> `-EAGAIN`, `> 20 GHz` -> `-ERANGE`; CPPC v3 MHz derivation, CPPC v2 (`num_entries == 21`) integer-only fallback, truncated package (`num_entries < 21`) -> `-EINVAL`, GAS `0x82` descriptor validation (`len < 15`, `le16 != 12`, `bit_width == 0`, `SYSMEM`/`PCC`/`FFH`/`OTHER`).
   - `test_procfs_cpufreq_fmt`: `Version: 1` output for all states, worst-case 64-CPU max-length payload (`<= PROCFS_CPUFREQ_CAP`, no `-EOVERFLOW`), exact `-EOVERFLOW` on undersized buffer, plus updating `test_event_trace.c` for `/proc/cpufreq`.
   - `test_monitor_cpufreq_parse`: valid `x86_aperf`/`acpi_cppc`/`none` payloads, `CpuCount` mismatch, out-of-range/sparse/duplicate `cpu<N>:`, duplicate header/line keys, missing required fields, `online=0` exclusion, `freq_ok_count == 0`, `state=ok` with `max_khz=0`, `ENOENT` vs `-EINVAL` non-carryover, and `monitor_fmt_khz()` boundaries (`0`, `1`, `499`, `500`, `999499`, `999500`, `999600`, `1000000`, `UINT32_MAX - 5000`, `UINT32_MAX`, small-buffer truncation).
2. **Dual-Arch Build & Static Audits**:
   - `PROFILE=x86_64-clang` (`KERNEL_LOCKDEP=0` and `KERNEL_LOCKDEP=1`) kernel + userland.
   - `PROFILE=aarch64-clang` (`qemu-virt` `KERNEL_LOCKDEP=0/1`, `rpi5` `KERNEL_LOCKDEP=0`, `OS01_HAS_AML=0`) kernel + userland (note: `dragon-q8b` is retired hardware).
   - Confirm zero soft-FP symbols in `user/monitor` (`nm` / `readelf` check).
3. **Dual-Arch QEMU E2E (`KERNEL_LOCKDEP=1`)**:
   - Verify `/proc/cpufreq` `stat()` `st_size >= bytes_read`, `Version: 1`, `CpuCount` matches emitted `cpu<N>:` lines, `state=unsupported` (`reason=hypervisor` on x86_64 QEMU, `reason=backend_unavailable` on aarch64 QEMU `virt`), zero lockdep/panic logs, and `monitor` smoke check passes.
4. **Bare-Metal Evidence Checklist (Post-Merge)**:
   - AMD Ryzen 9 7845HX: capture `cat /proc/cpufreq` at idle and under load (verifying live `cur_khz`, `TscInvariant: 1`, `Arat: 1`, C-state idle stability).
   - Orange Pi 6 Plus (`BiosV1.4`): capture `dmesg | grep cpufreq` and `cat /proc/cpufreq` to record `_CPC` revision, `num_entries`, `cpc_space`, and `min/base/max` kHz.
