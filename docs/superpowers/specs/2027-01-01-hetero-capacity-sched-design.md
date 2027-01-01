# Heterogeneous Capacity-Aware Scheduling Design Spec (`HETERO-SCHED`)

**Date**: 2027-01-01  
**Status**: Approved (Subagent Review Round 2)  
**Target Branch**: `feat/hetero-capacity-sched`  
**Primary Hardware Target**: Orange Pi 6 Plus (CIX P1 / CD8160 / Sky1, `8×Cortex-A720 + 4×Cortex-A520`, AArch64 ACPI)  
**Dual-Arch Compatibility**: `x86_64-clang` and `aarch64-clang` (`qemu-virt`, `rpi5`, `opi6plus`)

---

## 1. Problem Statement & Goals

Orange Pi 6 Plus (`opi6plus`) is OS01's first bare-metal heterogeneous (`big.LITTLE`) SMP platform, exposing 12 online cores (`8×Cortex-A720` + `4×Cortex-A520`). Currently, OS01's scheduler treats all CPUs as symmetric:

1. **`aarch64_user_pick_cpu()` (`kernel/arch/aarch64/memory/vmm_gate.c`)** uses blind round-robin (`user_pick_rr_cursor`) across all ready CPUs, ignoring both runqueue depth (`nr_running`) and core performance. Even on an otherwise idle board, ~1/3 of newly spawned processes and threads are placed onto slow Cortex-A520 cores while Cortex-A720 cores sit idle.
2. **`sched_pick_cpu_mask()` (`kernel/sched/balance.c`)** selects purely by minimum `nr_running`, treating A520 and A720 identically.
3. **`sched_balance()` & `pull_user_task()` (`kernel/sched/balance.c`)** compare raw `nr_running` counts:
   - An idle A520 little core can steal a runnable task off an A720 big core even when the A720 only has `nr_running == 1` (downgrading performance).
   - An idle or lightly loaded A720 big core does not prioritize rescuing a queued task stuck on an A520 little core, nor does non-idle balancing account for the ~2.6× throughput difference between A720 and A520.
4. **No observability**: User space has no `/proc` interface to inspect per-CPU capacity, tier (`big`/`little`/`sym`), or AArch64 `MIDR_EL1` identity.

### Goals

- Discover per-CPU microarchitecture identity (`MIDR_EL1`) during AArch64 BSP/AP bring-up and compute normalized integer CPU capacity on a `[1, 1024]` scale (`SCHED_CAPACITY_SCALE = 1024`).
- Make task placement (`sched_pick_cpu_mask`, `aarch64_user_pick_cpu`) and AArch64 load balancing (`sched_balance`, `pull_user_task`) capacity-aware with a provably oscillation-free imbalance gate.
- Guarantee **zero behavioral regression** on symmetric platforms (`x86_64`, QEMU `virt`, Raspberry Pi 5 `4×A76`) and existing host tests that zero-initialize `percpu_data` or compile `vmm_gate.c`/`balance.c` standalone.
- Expose per-CPU topology and capacity via a new read-only `/proc/cpuinfo` node without altering `/proc/stat`'s existing format.

### Non-Goals (Out of Scope)

- Dynamic frequency scaling (ACPI CPPC / SCMI) or frequency-invariant PELT utilization tracking (deferred to a future CPPC milestone).
- New user-space syscalls (`sched_setaffinity`, `setpriority`/`nice`, or energy-efficiency hints) and `libc` ABI changes.
- Energy-Aware Scheduling (EAS) power-model tables or thermal throttling feedback into capacity.
- Refactoring the `x86_64` `#else` (non-migration) branch of `sched_balance()`, as `x86_64` targets are currently symmetric (`cap == 1024`).

---

## 2. Per-CPU Capacity Model & Data Structures

### 2.1 Constants, Types, and Header-Only Accessors (`kernel/include/sched/capacity.h`)

To avoid introducing new link dependencies into standalone hosttest targets that compile `kernel/arch/aarch64/memory/vmm_gate.c` (`hosttests/mk/memory.mk:678, 1180`) or `kernel/sched/balance.c` (`hosttests/mk/sched.mk`) without `capacity.c`, hot-path read/math helpers live as `static inline` functions in `kernel/include/sched/capacity.h`:

```c
#define SCHED_CAPACITY_SHIFT  10u
#define SCHED_CAPACITY_SCALE  (1u << SCHED_CAPACITY_SHIFT) /* 1024 */
#define SCHED_CAPACITY_MIN    1u

enum sched_cpu_tier {
    SCHED_CPU_TIER_SYM    = 0, /* Symmetric system (min_cap == max_cap) */
    SCHED_CPU_TIER_LITTLE = 1, /* cap < 512  (e.g. A520: 386) */
    SCHED_CPU_TIER_MID    = 2, /* 512 <= cap < 768 */
    SCHED_CPU_TIER_BIG    = 3, /* cap >= 768 (e.g. A720: 1024) */
};

static inline uint32_t sched_cpu_capacity_of(const percpu_t *cpu)
{
    if (!cpu)
        return SCHED_CAPACITY_SCALE;
    uint32_t cap = __atomic_load_n(&cpu->cpu_capacity, __ATOMIC_ACQUIRE);
    return cap == 0u ? SCHED_CAPACITY_SCALE : cap;
}

static inline uint32_t sched_cpu_capacity(uint32_t cpu)
{
    if (!percpu_data || cpu >= num_cpus)
        return SCHED_CAPACITY_SCALE;
    return sched_cpu_capacity_of(&percpu_data[cpu]);
}

static inline uint64_t sched_cpu_load_per_cap(uint64_t nr, uint32_t cap)
{
    if (cap == 0u)
        cap = SCHED_CAPACITY_SCALE;
    return (nr << 20) / (uint64_t)cap;
}
```

### 2.2 `percpu_t` Layout Extension (`kernel/include/percpu/percpu.h`)

Add two 32-bit fields (8 bytes total) **after** `syscall_user_rsp` (offset 216) and **before** the 8-byte `ipi_ready` / `tlb_ack_gen` tail:

```c
    uint64_t syscall_rsp0;           // offset 208 (UNCHANGED)
    uint64_t syscall_user_rsp;       // offset 216 (UNCHANGED)
    uint32_t cpu_capacity;           // offset 224: normalized [1..1024] (0 => 1024)
    uint32_t cpu_arch_id;            // offset 228: AArch64 MIDR_EL1[31:0], 0 on x86_64
    // ── M3 shootdown tail (last 8 bytes, memset-skipped) ──
    uint32_t ipi_ready;              // offset 232 (sizeof - 8)
    uint32_t tlb_ack_gen;            // offset 236 (sizeof - 4)
```

- `PERCPU_DATA_SIZE` bumps from `232` to `240` across all 4 pinned sites:
  1. `kernel/include/percpu/percpu.h:23` (`#define PERCPU_DATA_SIZE 240`)
  2. `kernel/include/arch/aarch64/boot_offsets.h:43` (fallback `#define PERCPU_DATA_SIZE 240`)
  3. `hosttests/mock/slab_include/percpu/percpu.h:46-47` (comment and `char _pad[240 - 8 - 8 - 4 - 4 - 4 - 4 - 4];`)
  4. `hosttests/cases/test_smp_boot_sync_suite.c:84` (`assert_true(sizeof(percpu_t) == PERCPU_DATA_SIZE);`, replacing hardcoded `232`)
- Assembly consumers:
  - `PERCPU_CPU_ID_OFFSET` (`16`), `PERCPU_SYSCALL_RSP0_OFFSET` (`208`), and `PERCPU_SYSCALL_USER_RSP_OFFSET` (`216`) remain **unchanged** (`kernel/arch/x86_64/intr/entry.S` unaffected).
  - `kernel/arch/aarch64/boot/secondary_entry.S:135` uses `mov x8, #PERCPU_DATA_SIZE` symbolically and picks up `240` automatically on rebuild.
  - Existing `_Static_assert`s in `percpu.h` and `percpu.c` enforce exact size and tail offsets at compile time.
- **`percpu_init()` (`kernel/percpu/percpu.c`)**: After `memset(&percpu_data[cpu], 0, sizeof(percpu_t) - 8)`, initialize:
  ```c
  percpu_data[cpu].cpu_capacity = SCHED_CAPACITY_SCALE;
  percpu_data[cpu].cpu_arch_id  = 0u;
  ```
- **Backward compatibility with hosttests**: `sched_cpu_capacity_of()` treats `0` (from fixtures that zero-init `percpu_data` without `percpu_init()`) as `SCHED_CAPACITY_SCALE` (`1024`).

### 2.3 Arch-Neutral Capacity Lifecycle API (`kernel/sched/capacity.c`)

- `void sched_cpu_capacity_set_raw(uint32_t cpu, uint32_t raw_cap, uint32_t arch_id)`:
  - Validates `cpu < percpu_table_capacity()`. Clamps `raw_cap == 0` to `SCHED_CAPACITY_SCALE`.
  - Release-stores `cpu_arch_id` and `cpu_capacity = raw_cap` into `percpu_data[cpu]`.
- `void sched_capacity_finalize(uint32_t ncpus)`:
  - Idempotent; called once on the BSP after all APs have executed `arch_smp_ap_cpu_init` (and before APs enter the scheduler / `subsys_prepare_cpus()`).
  - Scans `0..ncpus-1`, reading each CPU's raw capacity (defaulting `0` to `SCHED_CAPACITY_SCALE`), computing `max_raw` and `min_raw`.
  - Normalizes each CPU's capacity:
    ```c
    uint32_t norm = (uint32_t)(((uint64_t)raw * SCHED_CAPACITY_SCALE) / max_raw);
    if (norm < SCHED_CAPACITY_MIN) norm = SCHED_CAPACITY_MIN;
    if (norm > SCHED_CAPACITY_SCALE) norm = SCHED_CAPACITY_SCALE;
    ```
  - Release-stores normalized `percpu_data[i].cpu_capacity`, updates global `g_cap_max`, `g_cap_min`, and `g_asymmetric = (min_norm < max_norm)`.
  - Emits one concise boot log line:
    `[sched] capacity: asymmetric=1 cpus=12 big=8 little=4 range=386..1024`
- `bool sched_is_asymmetric(void)` / `uint32_t sched_capacity_min(void)` / `uint32_t sched_capacity_max(void)` / `enum sched_cpu_tier sched_cpu_tier(uint32_t cpu)` / `const char *sched_cpu_tier_name(enum sched_cpu_tier tier)`.

---

## 3. AArch64 `MIDR_EL1` Discovery & Capacity Table

### 3.1 Pure Decoder (`kernel/arch/aarch64/cpu/capacity.c`)

`uint32_t aarch64_midr_raw_capacity(uint32_t midr)` is a pure, freestanding function (zero hardware dependencies, directly host-testable):

- `implementer = (midr >> 24) & 0xFFu`
- `part = (midr >> 4) & 0xFFFu`
- ARM Ltd (`implementer == 0x41u`):
  - Prime cores (`Cortex-X1 0xD44`, `X2 0xD48`, `X3 0xD4E`, `X4 0xD82`, `X925 0xD85`): `1024`
  - Big cores (`Cortex-A72 0xD08`, `A76 0xD0B`, `A78 0xD41`, `A710 0xD47`, `A715 0xD4D`, `A720 0xD81`, `A725 0xD87`): `900`
  - Little cores (`Cortex-A510 0xD46`, `A520 0xD80`): `340`
  - Legacy Little cores (`Cortex-A53 0xD03`, `A55 0xD05`): `300`
- Unknown implementer (e.g., QEMU `max` `0x00`) or unlisted part: `SCHED_CAPACITY_SCALE` (`1024`).

**Normalization check on key platforms**:
- **Orange Pi 6 Plus (CIX P1)**: `8×A720 (900)` + `4×A520 (340)` → `max_raw = 900`:
  - A720: `900 * 1024 / 900 = 1024` (`big`)
  - A520: `340 * 1024 / 900 = 386` (`little`, ~37.7% of A720, matching real IPC × clock ratio on CIX P1)
  - `asymmetric = true`
- **Raspberry Pi 5**: `4×A76 (900)` → `max_raw = 900`: all 4 normalize to `1024`, `asymmetric = false`.
- **QEMU `virt` (`-cpu cortex-a72` or `-cpu max`)**: all cores have identical `MIDR_EL1` → all normalize to `1024`, `asymmetric = false`.
- **x86_64**: no arch override needed; `percpu_init` sets `1024` → `asymmetric = false`.

### 3.2 Boot-Time Capture Ordering

1. **BSP (`kernel/arch/aarch64/boot/main.c::arch_boot_percpu`, right after line 1048)**: Immediately after `percpu_init(0, mpidr_bsp)` and before `online = 1` release store (line 1049), call `aarch64_cpu_capacity_record_self(0)` which reads `midr_el1()` and calls `sched_cpu_capacity_set_raw(0, aarch64_midr_raw_capacity((uint32_t)midr), (uint32_t)midr)`.
2. **Each AP (`kernel/arch/aarch64/smp/smp.c::arch_smp_ap_cpu_init`, right after line 582)**: Immediately after `percpu_init(cpu_id, mpidr_ap)` (which runs *before* `smp_ap_common_entry` publishes `online = 1` at `kernel/core/smp.c:163` and *before* the BSP observes the boot ACK), call `aarch64_cpu_capacity_record_self(cpu_id)`.
   - `OPI6P-M1` (`b312e77`) already seeds `vpidr_el2` from `midr_el1` before `eret` in `head.S` and `secondary_entry.S`, so EL1 `mrs midr_el1` returns the true per-core Cortex-A720/A520 MIDR on every AP.
3. **Finalize (`kernel/core/smp.c::arch_boot_aps`, between lines 144 and 145)**: Immediately after `arch_smp_boot_aps()` returns `0` and before `arch_smp_post_boot_hook(num_cpus)` / `subsys_prepare_cpus()`, call `sched_capacity_finalize(num_cpus)`.
   - Verified: `arch_boot_aps()` executes on both `aarch64` and `x86_64`, including the single-CPU (`num_cpus == 1`) path.

---

## 4. Capacity-Aware Placement & Load Balancing

### 4.1 Task Placement (`sched_pick_cpu_for_mask` in `kernel/include/sched/capacity.h`)

To keep both `kernel/sched/balance.c` and standalone `kernel/arch/aarch64/memory/vmm_gate.c` (`test_vmm_gate_suite`) self-contained without cross-TU hosttest link breakage, provide a header-only `static inline` selection helper in `kernel/include/sched/capacity.h`:

```c
static inline unsigned sched_pick_cpu_for_mask(uint32_t ncpus,
                                               const cpumask_t *allowed,
                                               bool allow_all,
                                               bool require_ipi_ready,
                                               uint32_t caller_cpu,
                                               uint32_t *rr_cursor);
```

- **Explicit `ncpus` bound**: `sched_pick_cpu_mask()` passes `num_cpus`, while `aarch64_user_pick_cpu()` passes `dtb_cpu_count()`, preventing divergence in hosttest fixtures (`test_vmm_gate_suite.c`).
- **Eligibility**: `i ∈ [0, ncpus)` with `online && scheduler_ok && (!require_ipi_ready || ipi_ready) && (allow_all || cpumask_test(i, allowed))`.
- **Selection algorithm**:
  1. **Idle CPUs (`nr == 0`) strictly beat busy CPUs (`nr > 0`)**:
     - Among idle CPUs, **higher `cap` strictly wins** (all 8 idle A720 big cores are chosen before any A520 little core).
  2. **When all eligible CPUs are busy (`nr > 0`)**:
     - Minimize projected post-placement load-per-capacity: `sched_cpu_load_per_cap((uint64_t)nr + 1ULL, cap)`.
     - Tiebreak on equal projected load: higher `cap` wins.
  3. **Equal-tier tie-breaking & lock-free CAS**:
     - When `rr_cursor != NULL` (`aarch64_user_pick_cpu`): wrap the scan in a lock-free `__atomic_compare_exchange_n` CAS loop on `*rr_cursor` (preserving `vmm_gate.c:367–388`'s exact concurrency contract):
       - Load `cur = __atomic_load_n(rr_cursor, __ATOMIC_RELAXED)`, `start = cur % ncpus`.
       - Scan `off = 0..ncpus-1`, `c = (start + off) % ncpus`; first candidate with strictly better `(is_idle, cap / projected_load)` wins, breaking equal-tier ties in circular scan order starting from `start`.
       - Compute `next = (best + 1u) % ncpus` and attempt `__atomic_compare_exchange_n(rr_cursor, &cur, next, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)`. Retry on CAS failure so concurrent `fork`/`exec` callers never pick the same idle core from a stale cursor.
     - When `rr_cursor == NULL` (`sched_pick_cpu_mask` / `sched_pick_cpu`): scan `i = 0..ncpus-1`, breaking equal-tier ties with `i == caller_cpu` first, then lowest `cpu_id` (exact legacy behavior).

**Callers**:
- `sched_pick_cpu_mask(allowed)` (`balance.c`): `sched_pick_cpu_for_mask(num_cpus, allowed, false, false, cpu_id(), NULL)`.
- `sched_pick_cpu()` (`balance.c`): `sched_pick_cpu_for_mask(num_cpus, NULL, true, false, cpu_id(), NULL)` (fallback `0`).
- `aarch64_user_pick_cpu(allowed_cpus)` (`vmm_gate.c`): keeps its exact readiness gate (`smp_starting`, `ipi_ready_count_get() < ncpus`, BSP boot-5 creation window returning `0`, building `allowed_cpus`), then calls `sched_pick_cpu_for_mask(ncpus, allowed_cpus, false, true, 0u, &user_pick_rr_cursor)`.

**Symmetric verification**:
- On symmetric topologies (`cap == 1024`), `sched_pick_cpu_mask` is bit-for-bit identical to legacy `min_nr` selection.
- In `test_vmm_gate_suite.c:263–297` (`user_pick_rr_cursor` starts at `1`, 2 idle symmetric CPUs), `aarch64_user_pick_cpu()` returns `1, 0` as expected.

### 4.2 Capacity-Aware & Misfit-Aware Load Balancing (`sched_balance` & `pull_user_task`)

Define a pure, host-testable `static inline` helper `sched_should_pull()` in `kernel/include/sched/capacity.h`:

```c
static inline bool sched_should_pull(uint32_t dst_nr, uint32_t dst_cap,
                                     uint32_t src_nr, uint32_t src_cap)
{
    if (src_nr == 0u)
        return false;
    if (dst_cap == 0u) dst_cap = SCHED_CAPACITY_SCALE;
    if (src_cap == 0u) src_cap = SCHED_CAPACITY_SCALE;

    uint64_t dst_after = (uint64_t)dst_nr + 1ULL;

    /* 1. Symmetric pair: exact legacy gate (idle steal or gap >= 2). */
    if (dst_cap == src_cap)
        return (dst_nr == 0u) || ((uint64_t)src_nr > dst_after);

    /* 2. Big pulling from Little (dst_cap > src_cap):
     *    - Idle big ALWAYS rescues a queued task from little (misfit rescue).
     *    - Busy big pulls only if src_nr >= 2 AND src load/cap strictly
     *      exceeds dst's post-move load/cap. */
    if (dst_cap > src_cap) {
        if (dst_nr == 0u)
            return true;
        if (src_nr < 2u)
            return false;
        return sched_cpu_load_per_cap((uint64_t)src_nr, src_cap) >
               sched_cpu_load_per_cap(dst_after, dst_cap);
    }

    /* 3. Little pulling from Big (dst_cap < src_cap):
     *    - Anti-downgrade guard: never steal the sole task off a big core.
     *    - Idle little pulls if big has >= 2 tasks (offload queued overflow).
     *    - Busy little pulls only if src_nr >= 2 AND src load/cap strictly
     *      exceeds dst's post-move load/cap. */
    if (src_nr < 2u)
        return false;
    if (dst_nr == 0u)
        return true;
    return sched_cpu_load_per_cap((uint64_t)src_nr, src_cap) >
           sched_cpu_load_per_cap(dst_after, dst_cap);
}
```

#### Proof of Zero Oscillation (Lyapunov Stability)

For any pair `(B, L)` with `cap_B > cap_L` and runqueue counts `(n_B, n_L)`:
- **Idle rescue (`n_B = 0, n_L = 1`)**: Big pulls → `(1, 0)`. Little checks `sched_should_pull(0, cap_L, 1, cap_B)` → `false` (`src_nr < 2`). **No bounce.**
- **Overflow offload (`n_B = 2, n_L = 0`)**: Little pulls → `(1, 1)`. Big checks `sched_should_pull(1, cap_B, 1, cap_L)` → `false` (`src_nr < 2`). **No bounce.**
- **General busy transfer**: Suppose `src` transfers 1 task to `dst`, yielding `(src' = src - 1, dst' = dst + 1)`. The move only fired because `load(src) > load(dst + 1) = load(dst')`. For the reverse move (`dst' → src'`) to fire, it would require `load(dst') > load(src' + 1) = load(src)`, which contradicts `load(dst') < load(src)`. **No 2-cycle oscillation is possible for any `(n_B, n_L, cap_B, cap_L)`.**

#### Scope & Integration in `kernel/sched/balance.c`

- **Active `#if OS01_HAS_SCHED_USER_MIGRATION` branch (AArch64)**:
  - Extend `struct sched_balance_cand` (preallocated per-CPU by `sched_balance_init()`; zero heap allocation during balance, explicit alignment with zero implicit padding):
    ```c
    struct sched_balance_cand {
        uint32_t cpu;
        uint32_t nr;
        uint32_t cap;
        uint32_t _pad;
        uint64_t load; /* sched_cpu_load_per_cap((uint64_t)nr, cap) */
    };
    ```
  - Filter candidates with `sched_should_pull(local_nr, local_cap, nr, cap)`.
  - Sort candidates by: (1) higher `load` first, (2) lower `cap` first on tie (rescue misfit little tasks before pulling from peer big cores), (3) lower `cpu` ID first on tie.
  - Inside `pull_user_task()`, replace lines 221–224 with:
    ```c
    if (!sched_should_pull(dst_nr, sched_cpu_capacity_of(dst),
                           src_nr, sched_cpu_capacity_of(src)))
        goto out_unlock;
    ```
  - No change to lock ordering (address-ordered `rq_lock` double-lock), `allowed_cpus` enforcement, `on_cpu`/`pid == 1`/`init_pid` guards, or `vruntime` normalization.
- **`#else` branch (`x86_64`)**: Intentionally left unchanged in this milestone; `x86_64` targets are symmetric (`cap == 1024`) and do not allocate `balance_cands`.

---

## 5. Observability: `/proc/cpuinfo`

To keep `/proc/stat`'s format and existing parsers (`user/monitor/collect.c`, `user/dynamic_smp_probe.c`, `test_procfs_suite.c`) 100% untouched, expose CPU topology and capacity via a new read-only `/proc/cpuinfo` node:

### Snapshot & Format (`kernel/include/fs/procfs_fmt.h`, `procfs_snap.c`, `procfs_fmt.c`)

```c
#define PROCFS_CPUINFO_HDR_CAP   128u
#define PROCFS_CPUINFO_LINE_CAP   96u

struct procfs_cpuinfo_cpu {
    uint32_t online;
    uint32_t capacity;
    uint32_t tier;     /* enum sched_cpu_tier */
    uint32_t arch_id;  /* AArch64 MIDR_EL1[31:0], 0 on x86_64 */
};

struct procfs_cpuinfo_snap {
    uint32_t asymmetric;
    uint32_t max_capacity;
    uint32_t min_capacity;
    uint32_t ncpu;
    struct procfs_cpuinfo_cpu cpu[];
};
```

Output format (OS01 key-value convention):

```text
Version:	1
Asymmetric:	1
MaxCapacity:	1024
MinCapacity:	386
cpu0:	online=1 capacity=1024 tier=big arch_id=0x410fd810
...
cpu8:	online=1 capacity=386 tier=little arch_id=0x410fd800
```

### Exact `procfs` Wiring

1. `kernel/include/fs/procfs.h`: define `#define PROCFS_TYPE_CPUINFO 22`.
2. `kernel/fs/procfs.c`:
   - Increment `PROCFS_ROOT_TASK_INDEX` (`13 → 14` under `CONFIG_KERNEL_EVENT_TRACE`, `12 → 13` otherwise).
   - Add `case 12:` in `procfs_readdir()` (before `#ifdef CONFIG_KERNEL_EVENT_TRACE` `case PROCFS_ROOT_TASK_INDEX - 1:`) emitting `"cpuinfo"` with `PROCFS_ENCODE(PROCFS_TYPE_CPUINFO, 0)`.
   - Add `if (strcmp(name, "cpuinfo") == 0)` in `procfs_iop_lookup()`.
   - Add `case PROCFS_TYPE_CPUINFO:` to `procfs_read()` fallback switch (line 546).
3. `kernel/fs/procfs_snap.c`:
   - Add `build_cpuinfo(struct procfs_snapshot **out)` mirroring `build_stat()` (with overflow-checked `PROCFS_CPUINFO_HDR_CAP + ncpu * PROCFS_CPUINFO_LINE_CAP`, reading `percpu_data[cpu].online`, `sched_cpu_capacity(cpu)`, `sched_cpu_tier(cpu)`, `percpu_data[cpu].cpu_arch_id`).
   - Wire `PROCFS_TYPE_CPUINFO` into both `procfs_open_file()` and `procfs_generate_node()`.
4. **Hosttest build wiring**: Link `kernel/sched/capacity.c` (or provide minimal mock stubs) in `hosttests/mk/monitor.mk` (`test_procfs_suite`) and `hosttests/mk/fs.mk` (`event_trace_procfs_snap.o`) so `procfs_snap.c` resolves `sched_is_asymmetric()`, `sched_capacity_max()`, `sched_capacity_min()`, and `sched_cpu_tier()`.

---

## 6. Verification & Acceptance Strategy

1. **Host Unit Tests (`test-host`)**:
   - New `hosttests/cases/test_sched_capacity.c` (registered in `config/test-catalog.json` & `config/test-scenarios.json`):
     - `aarch64_midr_raw_capacity()` decoding for Cortex-X4/A720/A76/A520/A55/unknown/QEMU-max.
     - `sched_capacity_finalize()` normalization for OPI6PLUS (`8×A720 + 4×A520 → 1024/386, asymmetric=1`), RPi5 (`4×A76 → 1024, asymmetric=0`), and zero-initialized fallback (`0 → 1024`).
     - `sched_pick_cpu_for_mask()` across idle big-first, idle overflow to little, busy capacity-proportional placement, `rr_cursor` CAS spreading, narrow `allowed_cpus` mask honoring, and symmetric equivalence.
     - `sched_should_pull()` & `sched_balance()` tests: misfit rescue (`big=0, little=1`), anti-downgrade (`little=0, big=1` refused), overflow offload (`little=0, big=2` allowed), `UINT32_MAX` no-wrap boundary check, exhaustive zero-oscillation check across all `(n_B, n_L) ∈ [0..16]²` and capacity ratios, and existing `test_sched_aarch64_migration` regression.
   - Extend `hosttests/cases/test_procfs_suite.c`: format and snapshot tests for `/proc/cpuinfo` (symmetric and asymmetric fixtures, `-EOVERFLOW` guard).
   - Existing layout/offset & scheduler suites: `test_mm_header_suite`, `test_smp_boot_sync_suite`, `test_sched_layout_offsets`, `test_vmm_gate_suite`, `test_cpumask_suite`, `test_sched_aarch64_migration` all pass with `PERCPU_DATA_SIZE == 240`.
2. **Dual-Arch Build & Audits**:
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel` (plus `rpi5`)
   - `python3 scripts/audit_libc_api.py --audit`
3. **Dual-Arch QEMU E2E**:
   - `x86_64` and `aarch64` QEMU boot + `cat /proc/cpuinfo` verification (`Asymmetric: 0`, all CPUs `capacity=1024 tier=sym`).
   - `aarch64` systest & migration E2E regression green.
4. **OPI6PLUS Real-Hardware Verification Checklist** (`docs/superpowers/reports/2027-01-01-opi6p-hetero-sched-hw-checklist.md`):
   - Boot log shows `[sched] capacity: asymmetric=1 cpus=12 big=8 little=4 range=386..1024`.
   - `cat /proc/cpuinfo` lists 8 `tier=big` (`0x...d81.`) and 4 `tier=little` (`0x...d80.`).
   - Light workload (1–4 busy loops or interactive desktop `wm` + `terminal`) lands exclusively on big cores (verified via `/proc/stat` busy deltas).
   - Heavy workload (12+ parallel tasks) utilizes all 12 cores without oscillation or lockdep warnings.
