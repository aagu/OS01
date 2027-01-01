# Heterogeneous Capacity-Aware Scheduling Implementation Plan (`HETERO-SCHED`)

**Date**: 2027-01-01  
**Spec**: [`docs/superpowers/specs/2027-01-01-hetero-capacity-sched-design.md`](../specs/2027-01-01-hetero-capacity-sched-design.md) (`APPROVE`)  
**Target Branch**: `feat/hetero-capacity-sched`  
**Milestones**: 2 vertical slices (each independently builds, passes host tests, and passes dual-arch kernel/UEFI verification)

---

## Milestone 1: Per-CPU Capacity Core, AArch64 `MIDR_EL1` Discovery & `/proc/cpuinfo`

**Goal**: Land the `percpu_t` layout extension (`232 → 240`), arch-neutral capacity lifecycle + header-only helpers, AArch64 `MIDR_EL1` discovery/normalization, and `/proc/cpuinfo` observability with full host tests and dual-arch compilation.

### Step 1.1 — `percpu_t` Layout Extension (`PERCPU_DATA_SIZE 232 → 240`)
- **`kernel/include/percpu/percpu.h`**:
  - Bump `#define PERCPU_DATA_SIZE 240` (keep `PERCPU_CPU_ID_OFFSET=16`, `PERCPU_SYSCALL_RSP0_OFFSET=208`, `PERCPU_SYSCALL_USER_RSP_OFFSET=216` unchanged).
  - Add `uint32_t cpu_capacity;` (offset 224) and `uint32_t cpu_arch_id;` (offset 228) immediately before `ipi_ready` / `tlb_ack_gen`.
  - Extend `struct sched_balance_cand` to `{ uint32_t cpu; uint32_t nr; uint32_t cap; uint32_t _pad; uint64_t load; }`.
- **`kernel/include/arch/aarch64/boot_offsets.h`**: Update fallback `#define PERCPU_DATA_SIZE 240`.
- **`hosttests/mock/slab_include/percpu/percpu.h`**: Update comment and `char _pad[240 - 8 - 8 - 4 - 4 - 4 - 4 - 4];`.
- **`hosttests/cases/test_smp_boot_sync_suite.c:84`**: Update hardcoded `sizeof(percpu_t) == 232` to `PERCPU_DATA_SIZE` (or remove redundant line 84 since line 85 already asserts `== PERCPU_DATA_SIZE`).
- **`kernel/percpu/percpu.c`**: In `percpu_init()`, initialize `percpu_data[cpu].cpu_capacity = SCHED_CAPACITY_SCALE;` and `cpu_arch_id = 0u;` after `memset(&percpu_data[cpu], 0, sizeof(percpu_t) - 8)`.

### Step 1.2 — Capacity Header & Arch-Neutral Core
- **New `kernel/include/sched/capacity.h`**:
  - Include only `<stdint.h>`, `<stdbool.h>`, `<stddef.h>`, `<percpu/percpu.h>` (cleanly short-circuited by `_KERNEL_PERCPU_H` in hosttest mocks without pulling in `<sched/task.h>` or `<arch/percpu.h>`), and `<lib/cpumask.h>`.
  - Constants (`SCHED_CAPACITY_SHIFT`, `SCHED_CAPACITY_SCALE`, `SCHED_CAPACITY_MIN`), `enum sched_cpu_tier`.
  - Header-only `static inline` hot-path helpers: `sched_cpu_capacity_of()`, `sched_cpu_capacity()`, `sched_cpu_load_per_cap()`, `sched_should_pull()`, and `sched_pick_cpu_for_mask()` (preserving the `__atomic_compare_exchange_n` CAS loop on `*rr_cursor` and explicit `uint32_t ncpus`).
  - Declarations for `sched_cpu_capacity_set_raw()`, `sched_capacity_finalize()`, `sched_is_asymmetric()`, `sched_capacity_min()`, `sched_capacity_max()`, `sched_cpu_tier()`, `sched_cpu_tier_name()`.
- **New `kernel/sched/capacity.c`**:
  - Implement `sched_cpu_capacity_set_raw()`, idempotent `sched_capacity_finalize(uint32_t ncpus)` (normalization + `[sched] capacity: asymmetric=...` boot log), `sched_is_asymmetric()`, `sched_capacity_min()`, `sched_capacity_max()`, `sched_cpu_tier()`, `sched_cpu_tier_name()`.
- **`kernel/Makefile`**: Add `sched/capacity.c` to both the x86_64 kernel source list (~line 196) and `SCHED_COMMON_COMPILE_TUS` (~line 1075).
- **`kernel/core/smp.c`**: In `arch_boot_aps()` (between lines 144 and 145, right after `log_info("[boot-1] complete ...")` and before `arch_smp_post_boot_hook(num_cpus)`), call `sched_capacity_finalize(num_cpus)`.

### Step 1.3 — AArch64 `MIDR_EL1` Discovery
- **New `kernel/include/arch/aarch64/capacity.h`** and **new `kernel/arch/aarch64/cpu/capacity.c`**:
  - Pure freestanding `uint32_t aarch64_midr_raw_capacity(uint32_t midr)` covering Cortex-X1/X2/X3/X4/X925 (`1024`), A72/A76/A78/A710/A715/A720/A725 (`900`), A510/A520 (`340`), A53/A55 (`300`), and fallback (`1024`).
  - `void aarch64_cpu_capacity_record_self(uint32_t cpu_id)` guarded by `#if !defined(OS01_HOST_TEST) && !__STDC_HOSTED__` reading `midr_el1()` and calling `sched_cpu_capacity_set_raw()`.
  - *Build note*: `kernel/arch/aarch64/cpu/capacity.c` is automatically picked up by the `ARCH_SOURCE_DIRS` wildcard in `kernel/Makefile:382,407` (no edit to `kernel/arch/aarch64/make.config` needed).
- **`kernel/arch/aarch64/boot/main.c`**: Call `aarch64_cpu_capacity_record_self(0)` immediately after `percpu_init(0, mpidr_bsp)` (line 1048) and before `online = 1` release store (line 1049).
- **`kernel/arch/aarch64/smp/smp.c`**: Call `aarch64_cpu_capacity_record_self(cpu_id)` immediately after `percpu_init(cpu_id, mpidr_ap)` (line 582).

### Step 1.4 — `/proc/cpuinfo` Observability
- **`kernel/include/fs/procfs.h`**: Add `#define PROCFS_TYPE_CPUINFO 22` (next after `PROCFS_TYPE_TRACE 21`).
- **`kernel/include/fs/procfs_fmt.h`**: Add `PROCFS_CPUINFO_HDR_CAP`, `PROCFS_CPUINFO_LINE_CAP`, `struct procfs_cpuinfo_cpu`, `struct procfs_cpuinfo_snap`, and `procfs_fmt_cpuinfo()`.
- **`kernel/fs/procfs_fmt.c`**: Implement `procfs_fmt_cpuinfo()` emitting `Version`, `Asymmetric`, `MaxCapacity`, `MinCapacity`, and `cpuN:\tonline=... capacity=... tier=... arch_id=0x%08x\n`.
- **`kernel/fs/procfs_snap.c`**: Add `build_cpuinfo()` mirroring `build_stat()`, and wire `PROCFS_TYPE_CPUINFO` into both `procfs_open_file()` and `procfs_generate_node()`.
- **`kernel/fs/procfs.c`**: Increment `PROCFS_ROOT_TASK_INDEX` (`13→14` under `CONFIG_KERNEL_EVENT_TRACE`, `12→13` otherwise), add `case 12:` (`"cpuinfo"`) in `procfs_readdir()` before `#ifdef CONFIG_KERNEL_EVENT_TRACE`, add `"cpuinfo"` in `procfs_iop_lookup()`, and add `case PROCFS_TYPE_CPUINFO:` in `procfs_read()`.
- **Hosttest link wiring**: Link `sched_capacity.o` (or provide minimal stubs in their mock runtime) in `hosttests/mk/monitor.mk` (`test_procfs_suite`, lines 175–182) and `hosttests/mk/fs.mk` (`event_trace_procfs_snap.o`, lines 780, 800).

### Step 1.5 — M1 Automated Acceptance
- **New `hosttests/mock/sched_capacity_test_runtime.h`** and **new `hosttests/cases/test_sched_capacity.c`**:
  - `sched_capacity_test_runtime.h` follows `vmm_gate_test_runtime.h`'s preinclude pattern: defines `#define _KERNEL_PERCPU_H` with minimal `percpu_t` (`cpu_id`, `online`, `scheduler_ok`, `ipi_ready`, `nr_running`, `cpu_capacity`, `cpu_arch_id`), `percpu_data`, `percpu_table_capacity()`, `num_cpus`, and `log_info` no-op stub.
  - In `hosttests/mk/sched.mk`, compile `sched_capacity_prod.o` (`kernel/sched/capacity.c`), `aarch64_capacity_prod.o` (`kernel/arch/aarch64/cpu/capacity.c`), and `test_sched_capacity.o` with `-DOS01_HOST_TEST -include $(TEST_MOCK)/sched_capacity_test_runtime.h`, and link with `$(TEST_BLD)/cpumask_production.o`.
  - M1 test cases: `aarch64_midr_raw_capacity` decoding, `sched_capacity_finalize` normalization (OPI6PLUS `8×A720 + 4×A520 → 1024/386`, RPi5 `4×A76 → 1024`, QEMU `max`, zero-fallback), `sched_pick_cpu_for_mask`, and `sched_should_pull` unit/Lyapunov-stability matrix.
  - Register `test_sched_capacity` in `config/test-catalog.json` and `config/test-scenarios.json`.
- Extend `hosttests/cases/test_procfs_suite.c` with `/proc/cpuinfo` formatting, snapshot, and `-EOVERFLOW` tests.
- Run:
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang clean && TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt clean && TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel
  ```
  *(Clean rebuild required because `PERCPU_DATA_SIZE` changed and `Makefile` does not track struct-layout header deps for `.S` files.)*

---

## Milestone 2: Capacity-Aware Placement, Oscillation-Free Asymmetric Balancing & E2E Verification

**Goal**: Wire capacity-aware CPU selection into `balance.c` and `vmm_gate.c`, upgrade AArch64 `sched_balance()` / `pull_user_task()` with `sched_should_pull()` and load-per-capacity sorting, and complete full dual-arch QEMU E2E + OPI6PLUS hardware checklist.

### Step 2.1 — Capacity-Aware Placement (`balance.c` & `vmm_gate.c`)
- **`kernel/sched/balance.c`**:
  - Include `<sched/capacity.h>` and replace `sched_pick_cpu_internal()` body with `sched_pick_cpu_for_mask(num_cpus, allowed, allow_all, false, cpu_id(), NULL)`.
- **`kernel/arch/aarch64/memory/vmm_gate.c`**:
  - Include `<sched/capacity.h>`.
  - In `aarch64_user_pick_cpu(cpumask_t *allowed_cpus)`, keep the exact readiness checks (`smp_starting`, `ipi_ready_count_get() < ncpus`, BSP boot-5 creation window, building `allowed_cpus`), and replace the blind round-robin loop (lines 367–388) with `sched_pick_cpu_for_mask(ncpus, allowed_cpus, false, true, 0u, &user_pick_rr_cursor)`. Return `-EAGAIN` (and free `allowed_cpus`) if `picked >= ncpus`.
- **Hosttest mock sync for standalone `vmm_gate.c`**:
  - In `hosttests/mock/vmm_gate_test_runtime.h` (lines 48–55): add `uint32_t nr_running;` and `uint32_t cpu_capacity;` to its reduced `percpu_t` AND add `extern uint32_t num_cpus;` (resolved by `test_vmm_gate_suite.c:138` and weak `hosttests/mock/vmm_gate_test_stubs.c:18`).
  - In `hosttests/cases/test_vmm_gate_suite.c` (lines 115–119): add matching `uint32_t nr_running;` and `uint32_t cpu_capacity;` fields to `vmm_test_percpu_t`.

### Step 2.2 — Capacity-Aware & Misfit-Aware Load Balancing (`balance.c`)
- **`kernel/sched/balance.c` (`#if OS01_HAS_SCHED_USER_MIGRATION` branch)**:
  - In `sched_balance(percpu_t *rq)`:
    - Compute `local_cap = sched_cpu_capacity_of(rq)`.
    - Filter candidates using `sched_should_pull(local_nr, local_cap, nr, cap)`.
    - Populate `cands[count] = { .cpu = i, .nr = nr, .cap = cap, ._pad = 0u, .load = sched_cpu_load_per_cap((uint64_t)nr, cap) }`.
    - Sort `cands[0..count-1]` by: (1) `load` descending, (2) `cap` ascending (big rescues misfit little before pulling from peer big), (3) `cpu` ascending.
  - In `pull_user_task(percpu_t *dst, percpu_t *src)`:
    - Replace lines 221–224 with `if (!sched_should_pull(dst_nr, sched_cpu_capacity_of(dst), src_nr, sched_cpu_capacity_of(src))) goto out_unlock;`.
- Leave the `#else` (x86_64) branch of `sched_balance()` unchanged.

### Step 2.3 — M2 Host Unit Tests
- **In `hosttests/cases/test_sched_capacity.c`**:
  - Placement suite: OPI6PLUS `8×1024 + 4×386` topology — idle tasks 1..8 all land on big cores; tasks 9..12 land on idle little cores; tasks 13+ distribute proportionally (~2.6× more on big); `rr_cursor` CAS spreads across equal-tier idle cores; narrow `allowed_cpus` mask honored; symmetric topology matches legacy behavior.
  - Exhaustive brute-force zero-oscillation test: for every `(cap_B, cap_L) ∈ {(1024, 386), (1024, 512), (1024, 256)}` and `(n_B, n_L) ∈ [0..16]²`, verify that whenever `sched_should_pull` returns `true`, the reverse `sched_should_pull` on `(src - 1, dst + 1)` returns `false`, plus `UINT32_MAX` no-wrap check.
- **In `hosttests/cases/test_sched_aarch64_migration.c`** (exercises real `balance.c` + `fair.c` + `rbtree` under `sched_notify_test_runtime.h`):
  - Misfit rescue: `big(nr=0)` pulls queued user task from `little(nr=1)`.
  - Anti-downgrade: `little(nr=0)` refuses to pull sole user task from `big(nr=1)`.
  - Overflow offload: `little(nr=0)` pulls from `big(nr=2)`.
  - Candidate priority: idle `big` rescues `little(nr=1)` before pulling from peer `big(nr=1)`.
- **In `hosttests/cases/test_vmm_gate_suite.c`**:
  - Add asymmetric capacity test verifying `aarch64_user_pick_cpu()` picks idle big core over idle little core while preserving `1, 0` on symmetric CPUs.

### Step 2.4 — Dual-Arch Verification, QEMU E2E & OPI6PLUS Checklist
- **Full host tests & audits**:
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  python3 scripts/audit_libc_api.py --audit
  ```
- **Dual-arch kernel + UEFI**:
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
  for p in qemu-virt rpi5; do
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p build/aarch64-clang/uefi/BOOTAA64.EFI
  done
  ```
- **Dual-arch QEMU E2E**:
  - Run `aarch64` systest (`qemutests/aarch64_systest.py`) and verify `/proc/cpuinfo` reports `Asymmetric: 0` and `tier=sym` on QEMU `virt`.
  - Run `x86_64` QEMU smoke verifying `/proc/cpuinfo` and zero scheduler regressions.
- **OPI6PLUS Hardware Checklist**:
  - Author `docs/superpowers/reports/2027-01-01-opi6p-hetero-sched-hw-checklist.md` with step-by-step verification on Orange Pi 6 Plus (boot log `[sched] capacity: asymmetric=1 cpus=12 big=8 little=4 range=386..1024`, `cat /proc/cpuinfo`, light-load `/proc/stat` big-core exclusivity, 12-core saturation & `lockdep` clean check).

---

## Commit Split Plan

1. `docs(sched): add heterogeneous capacity-aware scheduling spec and plan`
2. `feat(sched): add per-CPU capacity core, AArch64 MIDR discovery, and /proc/cpuinfo` (M1)
3. `feat(sched): enable capacity-aware placement and asymmetric load balancing` (M2)
4. `docs(reports): add OPI6PLUS heterogeneous scheduler hardware verification checklist`
