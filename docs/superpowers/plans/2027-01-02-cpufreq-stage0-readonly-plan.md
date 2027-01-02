# Cross-Architecture Read-Only CPU Frequency Observation Implementation Plan (`CPUFREQ-S0`)

**Date**: 2027-01-02

**Status**: Approved (2-Track Subagent Review Round 2)

**Spec**: [docs/superpowers/specs/2027-01-02-cpufreq-stage0-readonly-design.md](../specs/2027-01-02-cpufreq-stage0-readonly-design.md) (`APPROVE`, Round 2)

**Target Branch**: `feat/cpufreq-stage0-readonly`

**Base Commit**: `7e7334a`

**Milestones**: 3 vertical slices (each independently compiles for `x86_64-clang` and `aarch64-clang`, passes hosttests + catalog drift checks, and passes its acceptance gate)

## Milestone 1: Arch-Neutral Facade, Pure Decode Library & `/proc/cpufreq`

**Goal**: Land the architecture-neutral `cpufreq` subsystem (weak defaults, per-CPU leaf-lock cache, read-side staleness), pure-function decode helpers (`APERF`/`MPERF`, CPPC v2/v3 metadata, ACPI GAS `0x82`), and the `/proc/cpufreq` snapshot/formatter with full host unit tests and dual-arch build verification.

### Step 1.1 — Public Facade & Neutral Core

* **New `kernel/include/arch/cpufreq.h`**:

  * Define `CPUFREQ_MAX_SANE_KHZ (20000000u)`, `CPUFREQ_STALE_NS (3000000000ULL)`, `enum cpufreq_state`, `enum cpufreq_reason`, `enum cpufreq_source`, `enum cpufreq_cpc_space`, `struct cpufreq_sample`, `struct cpufreq_global_info`, and `struct cpufreq_cppc_raw`.

  * Declare weak hooks (`arch_cpufreq_init`, `arch_cpufreq_on_acpi_ready`, `arch_cpufreq_tick`, `arch_cpufreq_global_info`), neutral API (`cpufreq_subsys_init`, `cpufreq_publish`, `cpufreq_read`), and pure decode helpers (`cpufreq_decode_aperf_mperf`, `cpufreq_decode_cppc_meta`, `cpufreq_decode_gas_space`).

* **New `kernel/driver/cpufreq.c`**:

  * Mirror `kernel/driver/thermal.c`: allocate `cache[cap]` sized by `num_cpus` (fallback `1`), initialize per-slot `spinlock_T` + `CPUFREQ_UNSUPPORTED / BACKEND_UNAVAILABLE`, publish readiness, invoke `arch_cpufreq_init()` (which populates slots via `cpufreq_publish()`).

  * Implement `cpufreq_publish()` / `cpufreq_read()` with strict leaf-lock `irqsave` discipline; apply read-side 3 s staleness demotion **only** to `CPUFREQ_OK` (`CPUFREQ_STATIC_META` exempt).

  * Provide `__attribute__((weak))` defaults for all four `arch_cpufreq_*` hooks (explicitly including `__attribute__((weak)) void arch_cpufreq_tick(uint32_t cpu) { (void)cpu; }` so neutral `kernel/time/tick.c` links cleanly on `aarch64` `qemu-virt` and `rpi5`).

  * Register via `register_subsys_deps("cpufreq", cpufreq_subsys_init, ...)` depending on `"clocksource"` (matching `thermal.c`; OS01 has no `"percpu"` subsystem name) and always returning `0`.

* **New `kernel/driver/cpufreq_decode.c`**:

  * Standalone TU (only `<stdint.h>`, `<stddef.h>`, `<errno.h>`, `<arch/cpufreq.h>`) implementing:

    * `cpufreq_decode_aperf_mperf()` (`cur == prev` → `-ENODATA`, `cur < prev` or zero `d_mperf` → `-EAGAIN`, `__uint128_t` scaling, `(0, CPUFREQ_MAX_SANE_KHZ]` → `-ERANGE`).

    * `cpufreq_decode_cppc_meta()` (`revision >= 2`, `num_entries >= 21`, v3 MHz derivation when `num_entries >= 23 && nominal_mhz > 0`, v2 zero-kHz fallback).

    * `cpufreq_decode_gas_space()` (`len >= 15`, `buf[0] == 0x82`, `le16(buf+1) == 12`, `bit_width == 0 → NONE`, `0x00/0x0A/0x7F` mapping).

* **`kernel/Makefile`**: Add `driver/cpufreq.c` and `driver/cpufreq_decode.c` to `NEUTRAL_KERNEL_C_SOURCES`.

### Step 1.2 — `/proc/cpufreq` Snapshot & Formatter

* **`kernel/include/fs/procfs.h`**: Add `#define PROCFS_TYPE_CPUFREQ 23`.

* **`kernel/include/fs/procfs_fmt.h`**:

  * Add `PROCFS_CPUFREQ_MAX_CPUS (64u)`, `PROCFS_CPUFREQ_HDR_CAP (192u)`, `PROCFS_CPUFREQ_LINE_CAP (256u)`, `PROCFS_CPUFREQ_CAP (16576u)`.

  * Add `struct procfs_cpufreq_cpu`, `struct procfs_cpufreq_snap`, and `int procfs_fmt_cpufreq(...)`.

* **`kernel/fs/procfs_fmt.c`**:

  * Implement canonical underscore-consistent string tables (`state`, `reason`, `source`, `cpc_space`) and lock-free `procfs_fmt_cpufreq()` returning `-EOVERFLOW` on any truncation.

* **`kernel/fs/procfs_snap.c`**:

  * Implement `build_cpufreq()` heap-allocating (`kmalloc`, matching `build_stat()`, **never** on the kernel stack to satisfy `-Wframe-larger-than=512`) both `struct procfs_cpufreq_snap` and the `PROCFS_CPUFREQ_HDR_CAP + ncpu * PROCFS_CPUFREQ_LINE_CAP` text buffer; iterate all `0..ncpu-1` CPUs (emitting offline CPUs with `online=0` so contiguous IDs match `monitor`), copying `arch_cpufreq_global_info()` and per-CPU `cpufreq_read(i, &s)` under leaf locks, then formatting unlocked via `procfs_fmt_cpufreq()`.

  * Wire `PROCFS_TYPE_CPUFREQ` into `procfs_open_file()` and `procfs_generate_node()`.

* **`kernel/fs/procfs.c`**:

  * Increment `PROCFS_ROOT_TASK_INDEX` by 1, add `"cpufreq"` entry in `procfs_readdir()` and `procfs_iop_lookup()` with `child_size = PROCFS_CPUFREQ_CAP`, and handle `case PROCFS_TYPE_CPUFREQ:` in `procfs_read()`.

* **Hosttest link wiring**:

  * Update `hosttests/mk/monitor.mk` (`test_procfs_suite`) and `hosttests/mk/fs.mk` (`event_trace_procfs_snap.o`) so `procfs_snap.o` links cleanly with `cpufreq` production or weak stubs.

  * Update `hosttests/cases/test_event_trace.c` root `/proc` directory entry list to include `"cpufreq"`.

### Step 1.3 — M1 Automated Acceptance

* **New `hosttests/cases/test_cpufreq_decode.c`** (and extend `hosttests/cases/test_procfs_suite.c`):

  * Test all `cpufreq_decode_aperf_mperf()`, `cpufreq_decode_cppc_meta()`, and `cpufreq_decode_gas_space()` edge cases (including `d_aperf == 0 && d_mperf > 0 -> -ERANGE`, `cur == prev -> -ENODATA`, `cur < prev -> -EAGAIN`, `num_entries == 20 -> -EINVAL`, `num_entries == 21 -> 0`).

  * Test `procfs_fmt_cpufreq()` for `OK`, `STATIC_META`, `UNSUPPORTED`, `STALE`, worst-case 64-CPU max-length payload asserting `n <= PROCFS_CPUFREQ_CAP`, and exact `-EOVERFLOW` on `cap = n - 1`.

* Register new test binary/cases in `config/test-catalog.json` / `config/test-scenarios.json` and run:

  ```
  python3 scan_tests.py --check-drift
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host-case CASE=test_cpufreq_decode
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_procfs_suite
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_event_trace
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 kernel.bin
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=1 aarch64-uefi-kernel
  
  ```

## Milestone 2: `x86_64` `APERF`/`MPERF` & AArch64 uACPI `_CPC` Backends + Dual-Arch QEMU E2E

**Goal**: Implement both read-only hardware backends (`x86_64` per-CPU 1 Hz `APERF`/`MPERF` and AArch64 uACPI `_CPC` read-only metadata probe) and verify dual-arch `KERNEL_LOCKDEP=1` builds and headless QEMU E2E.

### Step 2.1 — `x86_64` `APERF`/`MPERF` Backend

* **New `kernel/arch/x86_64/cpu/cpufreq.c`** (auto-discovered via `ARCH_SOURCE_DIRS` in `kernel/Makefile`):

  * Implement `arch_cpufreq_init()`:

    * Probe `CPUID.01H:ECX[31]` (`hypervisor`), `CPUID.06H:ECX[0]` (`APERF`/`MPERF`), `CPUID.06H:EAX[2]` (`ARAT`), `CPUID.80000007H:EDX[8]` (`Invariant TSC`), and calibrated TSC `clocksource_freq_hz()`.

    * Apply fail-closed gate order (`HYPERVISOR` → `NO_APERF_MPERF` → `NO_INVARIANT_TSC` → `NO_BASE_FREQ`) and probe `MSR_IA32_MPERF (0xE7)` / `MSR_IA32_APERF (0xE8)` on BSP via `arch_rdmsr_safe()`.

    * Allocate `s_x86_state[cap]` (outside `percpu_t`), publish `s_x86_state_cap` + `s_sampling_enabled` with `__ATOMIC_RELEASE`.

  * Implement `arch_cpufreq_tick(uint32_t cpu)`:

    * Guard on `__atomic_load_n(&s_sampling_enabled, __ATOMIC_ACQUIRE)` and `cpu < s_x86_state_cap`.

    * Run every `OS01_TICK_HZ` ticks (`<time/clockevent.h>`, currently 100 Hz → 1 Hz): read `MPERF`/`APERF` via `arch_rdmsr_safe()` **outside** any lock, prime on first tick, decode via `cpufreq_decode_aperf_mperf()`, unconditionally update `prev = cur` on successful MSR reads, ignore `-ENODATA` (C-state idle), publish `OK` or `READ_ERROR` via `cpufreq_publish()`.

  * Implement `arch_cpufreq_global_info()` returning `"x86_aperf"`, `s_tsc_invariant`, `s_arat`.

* **Local tick hooks**:

  * `kernel/arch/x86_64/intr/apic/lapic_timer.c:216`: call `arch_cpufreq_tick(cpu_id())` immediately after `sched_account_tick(in_user)` inside the same single-accounting guard.

  * `kernel/time/tick.c:29`: call `arch_cpufreq_tick(cpu_id())` immediately after `sched_account_tick(in_user)` inside the PIT fallback guard (only when LAPIC timer is not accounting BSP).

### Step 2.2 — AArch64 uACPI `_CPC` Read-Only Probe Backend

* **New `kernel/include/acpi/acpi_cppc.h`** and **new `kernel/acpi/acpi_cppc.c`**:

  * Guard full implementation with `#if OS01_HAS_AML && !defined(UACPI_BAREBONES_MODE) && defined(__aarch64__)` and provide `static inline` no-op stubs in `kernel/include/acpi/acpi_cppc.h` otherwise (mirroring `acpi_thermal.h`/`acpi_fan.h`). Additionally, if MADT has zero GICC entries, `acpi_cppc_probe()` returns `0` quietly without logging warnings or invoking `arch_cpufreq_on_acpi_ready()`, guaranteeing zero interference on `x86_64` or `OS01_HAS_AML=0` builds.

  * Use file-scope `static` tables `s_madt_map[64]` and `s_cppc_entries[64]` to stay well under `-Wframe-larger-than=512` (clamping with a warning if `> 64` entries).

  * Implement `acpi_cppc_probe()`:

    * Read MADT via `uacpi_table_find_by_signature(ACPI_MADT_SIGNATURE, &madt_tbl)`, validate header/entry bounds (`entry->length >= 2`, `offset + entry->length <= madt_len`), parse GICC (`0x0B`, `len >= 76`, `flags & ((1u << 0) | (1u << 3))`), reject `(mpidr & 0xFF00000000ULL) != 0` or duplicate lower-24-bit affinity fail-closed, match against `percpu_data[cpu].arch_processor_id` (`cpu < percpu_table_capacity()`), and **always** call `uacpi_table_unref(&madt_tbl)` on every exit path.

    * Walk namespace for `_HID == "ACPI0007"` (parsing integer or overflow-checked base-10 string `_UID`) and legacy `UACPI_OBJECT_PROCESSOR`.

    * Evaluate `_CPC` (`uacpi_eval_typed(..., UACPI_OBJECT_PACKAGE_BIT, &pkg)`), validate `pkg->count >= 21 && num_entries >= 21 && pkg->count >= num_entries`, extract `pkg[2..5]`, inspect GAS address space at canonical indices `pkg[7]`, `pkg[13]`, `pkg[14]` via `cpufreq_decode_gas_space()`, extract `pkg[21..22]` when `>= 23`, **immediately call `uacpi_object_unref(pkg)`**, decode via `cpufreq_decode_cppc_meta()`, log one diagnostic line per CPU, and call `arch_cpufreq_on_acpi_ready()`.

    * Zero PCC shared-memory or doorbell accesses.

* **`kernel/acpi/acpi_core.c`**: Call `(void)acpi_cppc_probe();` right after `acpi_fan_probe()`.

* **`kernel/Makefile`**: Add `acpi/acpi_cppc.c` to `NEUTRAL_KERNEL_C_SOURCES`.

* **New `kernel/arch/aarch64/cpu/cpufreq.c`** (auto-discovered via `ARCH_SOURCE_DIRS`):

  * Implement `arch_cpufreq_init()` (initializes `backend_name = "none"`, `tsc_invariant = -1`, `arat = -1`), `arch_cpufreq_global_info()`, and `arch_cpufreq_on_acpi_ready()` (publishes `CPUFREQ_STATIC_META` with `CPC_PCC_ONLY` or `CPC_META_ONLY` for each mapped CPU when `acpi_cppc_available()`).

### Step 2.3 — M2 Automated Acceptance (Build Matrix + Dual-Arch QEMU E2E)

* Build matrix (all must exit `0` with zero `-Wframe-larger-than=512` warnings):

  ```
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=0 kernel.bin
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 kernel.bin
  for p in qemu-virt rpi5; do
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p KERNEL_LOCKDEP=0 aarch64-uefi-kernel
  done
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt KERNEL_LOCKDEP=1 aarch64-uefi-kernel
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt OS01_HAS_AML=0 aarch64-uefi-kernel
  
  ```

* Dual-arch QEMU E2E (extend existing procfs/monitor QEMU gate or add a targeted scenario in `qemutests/`):

  * Boot `x86_64` (`KERNEL_LOCKDEP=1`) and `aarch64` `qemu-virt` (`KERNEL_LOCKDEP=1`), verify `stat("/proc/cpufreq").st_size >= bytes_read`, `Version: 1`, `CpuCount` matches emitted `cpu<N>:` lines, `state=unsupported` (`reason=hypervisor` on x86_64, `reason=backend_unavailable` on aarch64 `virt`), and zero lockdep/panic diagnostics.

## Milestone 3: `user/monitor` Integration, Zero-FP Audit & Bare-Metal Checklist

**Goal**: Surface `/proc/cpufreq` in `user/monitor` (TUI + GUI) with strict parsing, pure-integer formatting, full host tests, QEMU smoke verification, and a bare-metal capture checklist for Ryzen 9 7845HX and Orange Pi 6 Plus.

### Step 3.1 — Collector (`user/monitor/collect.{h,c}`)

* Add `MONITOR_CPUFREQ_HDR_CAP (192)`, `MONITOR_CPUFREQ_LINE_CAP (256)`, `MONITOR_CPUFREQ_CAP (16576)` (with `_Static_assert` matching `PROCFS_CPUFREQ_CAP` where shared or verified in hosttest).

* Add `enum monitor_cpufreq_state`, `struct monitor_cpufreq_cpu_sample`, `struct monitor_cpufreq_sample`, and `bool cpufreq_present` / `bool cpufreq_error` fields on `struct monitor_sample`.

* Implement `monitor_parse_cpufreq()`:

  * Read up to `MONITOR_CPUFREQ_CAP + 1` bytes (`> cap` → `-EOVERFLOW`).

  * Enforce all 6 required header keys, `Version == 1`, `TscInvariant`/`Arat` in `{"0","1","na"}`, `CpuCount <= MONITOR_MAX_CPU`, zero duplicate header/line keys, strict base-10 contiguous `cpu0:`..`cpu<CpuCount-1>:`, `parsed_cpu_lines == CpuCount`, and ignore unknown keys.

  * Handle `open("/proc/cpufreq", O_RDONLY)` `ENOENT` gracefully (`cpufreq_present = false`, `cpufreq_error = false`); treat all other errors as `cpufreq_error = true`.

### Step 3.2 — Model & Pure-Integer Formatting (`user/monitor/model.{h,c}`, `render.c`, `monitor_wm_fmt.c`)

* **`user/monitor/model.{h,c}`**:

  * Add `freq_valid`, `freq_khz`, `freq_max_khz` to `struct monitor_cpu_row` and `cpufreq_available`, `freq_ok_count`, `freq_min_cur_khz`, `freq_max_cur_khz`, `freq_cap_max_khz` to `struct monitor_model`.

  * Aggregate strictly over `online == 1` CPUs; explicitly zero `freq_min_cur_khz`/`freq_max_cur_khz` when `freq_ok_count == 0`; clear all frequency fields on missing/error rounds.

* **Pure-integer `monitor_fmt_khz(uint32_t khz, char *out, size_t cap)`**:

  * `0` → `"--"`, `1..499` → `"<1 MHz"`, `500..999499` → `"%u MHz"`, `>= 999500` → `uint64_t centi_ghz = ((uint64_t)khz + 5000ULL) / 10000ULL`, `snprintf(out, cap, "%u.%02u GHz", (unsigned)(centi_ghz / 100ULL), (unsigned)(centi_ghz % 100ULL))`; return `-EOVERFLOW` on truncation.

* **`user/monitor/render.c` & `user/monitor/monitor_wm_fmt.c`**:

  * Render `Freq:` summary next to `Temp:` (`3.84 GHz`, `1.80-3.84 GHz`, `-- (cap 2.60 GHz)`, or `--`) and fixed-width `FREQ` column per CPU row, passing `>= 16`-byte stack buffers to `monitor_fmt_khz()` and falling back to `"--"` on `-EOVERFLOW`.

### Step 3.3 — M3 Automated Acceptance & Bare-Metal Checklist

* Extend `hosttests/cases/test_monitor_user_suite.c` (or add `test_monitor_cpufreq_parse`) covering all parser, aggregation (`online=0`, `freq_ok_count == 0`, `state=ok` with `max_khz=0`, `state=static_meta` with `cur_khz=0, base_khz=3000000, max_khz=0`, `ENOENT` vs `-EINVAL` non-carryover), and `monitor_fmt_khz()` edge cases (`0`, `1`, `499`, `500`, `999499`, `999500`, `999600`, `1000000`, `UINT32_MAX - 5000`, `UINT32_MAX`, small-buffer truncation).

* Register tests in `config/test-catalog.json` / `config/test-scenarios.json` and run:

  ```
  python3 scan_tests.py --check-drift
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang user
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang user
  
  ```

* Verify zero soft-FP symbols in built `monitor` binaries (`llvm-nm -u` check for `__adddf3`/`__muldf3`/`__floatunsidf`).

* Run dual-arch QEMU `monitor` smoke check against live `/proc/cpufreq`.

* **Bare-Metal Evidence Checklist** (save under `docs/superpowers/reports/2027-01-02-cpufreq-stage0-hw-checklist.md`):

  1. **AMD Ryzen 9 7845HX**: `cat /proc/cpufreq` at idle and under BusyBox CPU burn; confirm `Backend: x86_aperf`, `TscInvariant: 1`, `Arat: 1`, live `cur_khz` scaling, no `read_error` during C-state idle, and `monitor` TUI/GUI rendering.

  2. **Orange Pi 6 Plus (`BiosV1.4`)**: `dmesg | grep cpufreq` + `cat /proc/cpufreq`; record `_CPC` `rev`, `num_entries`, `cpc_space` (`pcc`/`ffh`/`sysmem`), `min_khz`/`base_khz`/`max_khz` across A720 vs A520 clusters, and confirm zero ACPI/EC errors.