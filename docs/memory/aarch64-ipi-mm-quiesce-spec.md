# AArch64 Cross-Core IPI Remote `mm` / TLB Quiesce — Design Spec

> **Status**: Approved  
> **Target**: `aarch64-clang` (GICv2 & GICv3, dynamic SMP)  
> **Roadmap Item**: `docs/roadmap.md` — *Single-Process Multithreading Follow-ups → AArch64 Cross-Core IPI Remote `mm` / TLB Quiesce*

---

## 1. Background & Problem Statement

OS01's single-process multithreading v1 (`0b8d801c..711f1142`) introduced 1:1 kernel threads (`PF_THREAD`) sharing `mm_t`, `files_t`, and `thread_group_t`. On `x86_64`, sibling threads already execute across all online cores using `tlb_shootdown()`. On `aarch64`, however, `arch_thread_pick_cpu()` (`kernel/arch/aarch64/sched/thread.c`) pinned both the parent and every created thread to the creator's current CPU (`allowed_cpus = {cpu}`).

That pinning was required because five coupled AArch64 M4 invariants assumed at most one CPU could hold a user `mm`'s `root_pa` in `TTBR0_EL1` at any time:

1. **Non-refcounted root publication (`vmm_gate.c`)**: `aarch64_pt_root_publish()` is idempotent (no reference count), while `aarch64_pt_root_unpublish_local()` unconditionally clears the slot. If CPU 0 and CPU 1 both install the same user `root_pa`, CPU 0 detaching immediately clears the registry entry while CPU 1's hardware `TTBR0_EL1` still points to `root_pa`.
2. **Local-only `aarch64_user_mm_quiesce()` (`user_mm.c`)**: `aarch64_user_mm_quiesce(mm)` only checks `aarch64_user_mm_root_busy(root)` and immediately returns `-EBUSY` if any CPU still has `root_pa` published. With sibling threads on remote cores, any `mmap`/`munmap`/`mprotect`/`brk`/demand-fault/COW/`fork` edit fails-stop inside `aarch64_vm_edit_begin()`.
3. **IRQ-masked quiesce deadlock & broken DAIF check (`user_vm.c`, `uaccess.c`, `vmm_backend.c`)**:
   - `aarch64_vm_edit_begin()` currently masks local IRQs (`arch_local_irq_save()`) *before* calling `aarch64_user_mm_quiesce(mm)`, and `el0_sync_entry` enters EL1 with `DAIF.I` masked. Waiting for remote IPI ACKs—or spinning for `mm->maps_edit_active`—with local IRQs masked causes an A–B / B–A deadlock whenever two cores concurrently edit `mm`s or issue `tlb_shootdown()`.
   - `copy_user_common()` and `syscall_prepare_user_write()` in `uaccess.c` currently call `aarch64_user_vm_prepare_copy()` while holding `state = arch_local_irq_save()`.
   - `vmm_irqs_disabled()` (`vmm_backend.c:227-232`) tests `(daif & (1UL << 1))` instead of bit 7 (`1UL << 7`), which is `RES0` in `mrs daif` and silently disables the IRQ-masked guard on real hardware.
4. **Remote detach races with EL1 `uaccess`, `vm_edit_begin`, `aarch64_user_frame_is_valid()`, and EL0 return**: If a quiesce IPI detaches a remote core's `TTBR0_EL1` to `g_kernel_root_pa` while a sibling thread is in EL0 or EL1, the sibling must never:
   - return to EL0 (`eret`) with `g_kernel_root_pa` installed,
   - spuriously fail `copy_from_user`/`copy_to_user`/`syscall_check_user_range`/`syscall_prepare_user_write` with `-EFAULT` because `TTBR0_EL1` was transiently detached,
   - spuriously fail `arch_context_reschedule_return()`, `aarch64_vm_native_enter()`, `arch_fork_validate()`, `arch_exec_validate()`, or `arch_syscall_sigreturn()` because `aarch64_user_frame_is_valid()` rejected `g_kernel_root_pa`,
   - double-release `published_refs` if SGI 5 interrupts `aarch64_user_restore_kernel_root()`, or
   - re-install `mm` via `aarch64_user_switch_mm()` while `mm->maps_edit_active == true`.
5. **GIC SGI allocation & enablement**: `gic_cpu_init_for()` (`gic_driver.c`) currently enables only SGIs `0..4` on both GICv2 and GICv3, and `ipi.c` maps only `IPI_VECTOR_TLB (0x40 → SGI 3)` and `IPI_VECTOR_RESCHED (0x41 → SGI 4)`.

---

## 2. Goals & Non-Goals

### Goals
- Remove v1 same-core `allowed_cpus` pinning in `kernel/arch/aarch64/sched/thread.c` so `PF_THREAD` tasks are scheduled and load-balanced across all ready AArch64 cores via `aarch64_user_pick_cpu()`.
- Implement a deadlock-free, cross-core IPI remote `mm` detach and inner-shareable ASID/TLB quiesce barrier for AArch64 (supporting both GICv2 and GICv3 and dynamic `num_cpus`).
- Preserve the M4 detached-root page-table edit invariant (`!aarch64_user_mm_root_busy(pgdir)` in `vmm_backend.c:prepare_4k_root()`).
- Keep the single-threaded / single-core fast path zero-IPI and lock-free with respect to the global quiesce lock.
- Keep `percpu_t` / `PERCPU_DATA_SIZE` unchanged and leave `x86_64` behavior and IDT vector space (`0x42..0x7f`) untouched.

### Non-Goals
- Replacing M4's detached-root `vm_edit_begin`/`vm_edit_end` model with concurrent live-root per-page user TLB shootdowns.
- Implementing `pthread_rwlock_*` / `pthread_barrier_*` / `pthread_atfork` (separate roadmap item).
- Modifying `x86_64` multithreading or `tlb_shootdown()`.

---

## 3. Architecture & Core Protocols

### 3.1 Refcounted Root Publication (`kernel/arch/aarch64/memory/vmm_gate.c`)

Replace the flat `uint64_t` published-root array with a **single struct array** so registry growth still performs exactly one `kzalloc` and one `kfree` (preserving `test_vmm_gate_migration.c:189`, which asserts `g_kfree_calls == 1u`):

```c
struct aarch64_pt_root_slot {
    uint64_t root_pa;
    uint32_t refs;
};
```

- Storage: `early_published_slots[AARCH64_PT_EARLY_ROOTS]` statically; dynamically grown to `published_slots` in `aarch64_pt_registry_init(ncpus)`.
- **Registry growth copy contract**: `aarch64_pt_registry_init(ncpus)` acquires `spin_lock_irqsave(&published_roots_lock)`, copies both `root_pa` and `refs` for every active (`root_pa != 0`) slot into the newly allocated table, swaps `published_slots` / `published_capacity`, unlocks, and frees the previous heap table (if any) once via `kfree()`.
- **IRQ-safe locking**: Upgrade `published_roots_lock` from `spin_lock`/`spin_unlock` to `spin_lock_irqsave`/`spin_unlock_irqrestore` in all registry operations (`aarch64_pt_registry_init`, `publish`, `unpublish_local`, `acquire`, `release`, `is_published`, `published_root_count`). This is mandatory because the SGI 5 quiesce handler runs in IRQ context and calls `aarch64_user_restore_kernel_root()` → `aarch64_pt_root_release()`.
- **Hosttest mock compatibility**: Add inline `spin_lock_irqsave(lock)` and `spin_unlock_irqrestore(lock, flags)` wrappers in `hosttests/mock/vmm_gate_test_runtime.h` (delegating to `spin_lock`/`spin_unlock` and returning `0`) so `vmm_gate_production.o` compiles cleanly in `test_foundational_primitives`, `test_smp_starting_gate`, and `test_vmm_gate_migration`.
- **Backward-compatible legacy API** (preserved for M1 kernel root, `el0.c` probe, and existing hosttests):
  - `bool aarch64_pt_root_publish(uint64_t root_pa)`: idempotent; if `root_pa` already exists, leaves `slot.refs` unchanged (≥ 1) and returns `true`; otherwise allocates an empty slot with `slot.root_pa = root_pa`, `slot.refs = 1`.
  - `void aarch64_pt_root_unpublish_local(uint64_t root_pa)`: clears slot `slot.root_pa = 0`, `slot.refs = 0`.
- **New refcounted API for formal user `mm` roots**:
  - `bool aarch64_pt_root_acquire(uint64_t root_pa)`: if `root_pa` is already present, increments `slot.refs` (with `UINT32_MAX` overflow guard via `vmm_gate_violation`) and returns `true`; otherwise allocates an empty slot with `slot.root_pa = root_pa`, `slot.refs = 1`. Calls `vmm_gate_violation` if full.
  - `void aarch64_pt_root_release(uint64_t root_pa)`: if `root_pa` is present and `slot.refs > 1`, decrements `slot.refs`; otherwise clears `slot.refs = 0` and `slot.root_pa = 0`.
- **Callers**:
  - `aarch64_user_install_mm()` calls `aarch64_pt_root_acquire(target_pa)` before switching `TTBR0_EL1`, and `aarch64_pt_root_release(old_pa)` after switching away from a previous user root but **before** publishing the new root in `percpu_data[cpu].user_live_*`.
  - `aarch64_user_restore_kernel_root()` calls `aarch64_pt_root_release(old_pa)` after switching `TTBR0_EL1` to `g_kernel_root_pa` and before clearing/overwriting `percpu_data[cpu].user_live_*`.

### 3.2 IRQ-Mask Query Fix (`kernel/include/arch/irq.h`, `vmm_backend.c`)

On AArch64, `msr daifset/daifclr` uses a 4-bit immediate where IRQ is bit 1 (`DAIF_IRQ_BIT = 1UL << 1`), whereas `mrs %0, daif` places `I` at **bit 7 (`1UL << 7`)** (bits `[5:0]` are `RES0`).

- Add `#define AARCH64_DAIF_REG_I_BIT (1UL << 7)` and `static inline bool arch_irqs_disabled(void)` in `kernel/include/arch/irq.h` (under `#elif defined(__aarch64__)`), reading `mrs %0, daif` and returning `(daif & AARCH64_DAIF_REG_I_BIT) != 0`.
- Fix `vmm_irqs_disabled()` in `kernel/arch/aarch64/memory/vmm_backend.c:227-232` to call `arch_irqs_disabled()` (testing bit 7 instead of bit 1).

### 3.3 IPI Vector & GIC SGI 5 Allocation

- Define `#define AARCH64_IPI_VECTOR_MM_QUIESCE 0x42` in `kernel/include/arch/aarch64/ipi.h` (arch-private so `x86_64`'s `0x42..0x7f` extended GSI vector pool is unaffected).
- In `kernel/arch/aarch64/intr/ipi.c`, add `#define AARCH64_IPI_SGI_MM_QUIESCE 5u` and map `AARCH64_IPI_VECTOR_MM_QUIESCE → AARCH64_IPI_SGI_MM_QUIESCE` in `ipi_vector_to_sgi()`.
- In `kernel/arch/aarch64/intr/gic_driver.c` (`gic_cpu_init_for`), enable SGIs `0..5` (inclusive) on both GICv3 (`gicv3_banked_config`) and GICv2 (`gic_irq_config`).
- In `kernel/arch/aarch64/intr/gic.c` (`gic_init`), register `aarch64_mm_quiesce_sgi_handler` on SGI 5 (`"mm-quiesce"`) before AP bring-up.

### 3.4 Dynamic Quiesce State (`user_mm.c`)

To avoid altering `percpu_t` / `PERCPU_DATA_SIZE` or adding AArch64-only fields to shared structs, per-CPU quiesce state is dynamically allocated once by `aarch64_mm_quiesce_init(uint32_t ncpus)` (called from `kernel/arch/aarch64/boot/main.c` right after `tlb_shootdown_init(num_cpus)`):

- `uint32_t *mm_quiesce_ack_gen` (length `ncpus`, zero-initialized)
- `uint32_t *mm_quiesce_target_gen` (length `ncpus`)
- `cpumask_t mm_quiesce_target_mask` (allocated with `cpumask_alloc_n(..., ncpus)`)
- `uint32_t mm_quiesce_capacity`
- `bool mm_quiesce_ready`
- `uint64_t g_quiesce_target_root_pa` (0 when idle; holds target `root_pa` during an active IPI round)
- `spinlock_T mm_quiesce_lock = { .lock = 1UL }` (plain spinlock, **acquired only with IRQs enabled**, never in IRQ context)

### 3.5 Strict Lock Hierarchy, IRQ Safety & Visibility Proof

The complete lock ordering across all participating paths is strictly:

```
mm_quiesce_lock (plain, IRQs ENABLED, never in IRQ; held across IPI ACK poll)
  └── published_roots_lock (irqsave, leaf; via aarch64_pt_root_is_published)
  (never nested with mm->lock or any other core lock)

mm->lock (irqsave)
  └── user_mm_records_lock (irqsave, leaf)
  └── published_roots_lock (irqsave, leaf)
```

Key invariants:
1. `mm_quiesce_lock` is **never** acquired while holding `mm->lock`, `rq_lock`, `task_list_lock`, `user_mm_records_lock`, or `published_roots_lock`, and is **never** acquired with local IRQs disabled. While held, it may nest only the leaf `published_roots_lock` (via `aarch64_pt_root_is_published()`); no path takes `mm_quiesce_lock` while holding `published_roots_lock`.
2. **Self-IRQ-safe root switch helpers**: Both `aarch64_user_install_mm()` and `aarch64_user_restore_kernel_root()` wrap their entire `TTBR0_EL1` write + `published_roots` acquire/release + `percpu_data[cpu].user_live_*` update inside `arch_local_irq_save()`/`arch_local_irq_restore()`. This makes it impossible for SGI 5 on the same CPU to interrupt mid-switch and double-release `published_refs`.
3. **Atomic release/acquire ordering on `percpu_data[cpu].user_live_*`**:
   - In `aarch64_user_runtime_init_cpu()`: release-store `user_live_root_is_user = 0`, `user_live_root_pa = g_kernel_root_pa`, `user_live_ttbr0 = g_kernel_root_pa`, `user_live_asid = 0`.
   - In `aarch64_user_install_mm(mm)`:
     1. Acquire `aarch64_pt_root_acquire(target_pa)`.
     2. Write `TTBR0_EL1` (`dsb ishst; msr ttbr0_el1, ttbr0; isb; [tlbi vmalle1 if asid==0]`).
     3. If switching from a previous user root (`old_was_user`), call `aarch64_pt_root_release(old_pa)` **before** updating the per-CPU published description.
     4. Release-store `pcpu->user_live_root_pa = target_pa`, `pcpu->user_live_ttbr0 = ttbr0`, `pcpu->user_live_asid = asid`, and **then** release-store `pcpu->user_live_root_is_user = 1`.
   - In `aarch64_user_restore_kernel_root()`:
     1. Write `TTBR0_EL1` to `g_kernel_root_pa` (`dsb ishst; msr ttbr0_el1, ...; isb; [tlbi vmalle1 if old_asid==0]`).
     2. Call `aarch64_pt_root_release(old_pa)`.
     3. Release-store `pcpu->user_live_root_is_user = 0` **before** release-storing `pcpu->user_live_root_pa = g_kernel_root_pa`, `pcpu->user_live_ttbr0 = g_kernel_root_pa`, `pcpu->user_live_asid = 0`.
4. **Atomic install gate (`aarch64_user_install_mm_if_allowed(mm)`)**:
   - Acquires `mm->lock` (`spin_lock_irqsave`).
   - Checks `mm->maps_edit_active`:
     - If `true`: unlocks `mm->lock`, ensures local CPU is on `g_kernel_root_pa` (`aarch64_user_restore_kernel_root()`), and returns `false`.
     - If `false`: calls `aarch64_user_install_mm(mm)`, then unlocks `mm->lock` and returns `true`.
5. **Happens-before guarantee**:
   - Any CPU `c` that installs `mm` *before* the editor sets `mm->maps_edit_active = true` releases `mm->lock` *after* release-storing `user_live_root_pa = root_pa` and `user_live_root_is_user = 1` and incrementing `published_refs`.
   - The editor acquires `mm->lock` (acquire), sets `mm->maps_edit_active = true`, and releases `mm->lock` *before* scanning `percpu_data[c].user_live_root_*`.
   - Therefore, every remote CPU holding `mm` is guaranteed visible to the editor's scan, and no remote CPU can newly install `mm` after `mm->maps_edit_active = true` until `aarch64_vm_edit_end()` clears it.

### 3.6 `aarch64_user_mm_quiesce(mm)` Protocol

```
int aarch64_user_mm_quiesce(struct mm_struct *mm):
  1. Validate mm != NULL && mm != &init_mm; run aarch64_user_mm_runtime_check().
  2. Lookup (root_pa, asid) under user_mm_records_lock; if absent → -EINVAL.
  3. Local hardware check: read TTBR0_EL1; if (ttbr0 & AARCH64_TTBR_BASE_MASK) == root_pa → -EBUSY.
  4. Fast path: if !aarch64_pt_root_is_published(&root_pa):
       aarch64_asid_tlbi(asid);
       return 0;
  5. Cross-core IPI path (remote CPU(s) still hold root_pa):
     a. Require local IRQs enabled: if arch_irqs_disabled() → return -EBUSY (fail-closed).
     b. Require mm_quiesce_ready: if !mm_quiesce_ready → return -EBUSY.
     c. spin_lock(&mm_quiesce_lock);  /* IRQs remain ENABLED */
     d. Re-check aarch64_pt_root_is_published(&root_pa); if false → unlock, aarch64_asid_tlbi(asid), return 0.
     e. cpumask_zero(&mm_quiesce_target_mask);
        For c in 0..num_cpus-1 (c != self):
          if online && ipi_ready &&
             load_acquire(percpu_data[c].user_live_root_is_user) &&
             load_acquire(percpu_data[c].user_live_root_pa) == root_pa:
            cpumask_set(c, &mm_quiesce_target_mask);
     f. If !cpumask_empty(&mm_quiesce_target_mask):
          store_release(&g_quiesce_target_root_pa, root_pa);
          for_each_cpu(c, &mm_quiesce_target_mask):
            mm_quiesce_target_gen[c] = load_relaxed(&mm_quiesce_ack_gen[c]) + 1;
          dsb_ishst();
          ipi_broadcast(AARCH64_IPI_VECTOR_MM_QUIESCE, &mm_quiesce_target_mask);
          poll while !cpumask_empty(&mm_quiesce_target_mask):
            for_each_cpu(c, &mm_quiesce_target_mask):
              if (int32_t)(load_acquire(&mm_quiesce_ack_gen[c]) - mm_quiesce_target_gen[c]) >= 0:
                cpumask_clear(c, &mm_quiesce_target_mask);
            if (++spins >= MM_QUIESCE_TIMEOUT_CYCLES):  /* 1,000,000,000ULL */
              store_release(&g_quiesce_target_root_pa, 0);
              spin_unlock(&mm_quiesce_lock);
              arch_local_irq_disable();
              vmm_gate_violation("mm-quiesce: IPI ACK timeout");
              arch_cpu_halt();
          store_release(&g_quiesce_target_root_pa, 0);
     g. spin_unlock(&mm_quiesce_lock);
  6. Final verification: if local TTBR0 PA == root_pa || aarch64_pt_root_is_published(&root_pa) → return -EBUSY.
  7. aarch64_asid_tlbi(asid);  /* dsb ishst; tlbi aside1is/vmalle1is; dsb ish; isb */
  8. return 0;
```

**Mid-detach / root-switch race analysis (Step 5e)**:
Consider CPU 1 switching away from `root_pa` (either `aarch64_user_restore_kernel_root()` or `aarch64_user_install_mm()` to another user root) concurrently with CPU 0 entering Step 5e. Both helpers run with IRQs masked and call `aarch64_pt_root_release(old_pa)` *after* the `TTBR0_EL1` switch but *before* publishing the new per-CPU root description:
- `aarch64_user_restore_kernel_root()`: hardware switch → `release(old_pa)` → clear `user_live_root_is_user = 0` → store kernel fields.
- `aarch64_user_install_mm()`: `acquire(target_pa)` → hardware switch → `release(old_pa)` → store target fields (ending with `user_live_root_is_user = 1`).
Case analysis:
- If CPU 1 has not yet called `aarch64_pt_root_release()`: `user_live_root_is_user` is still `1` and `user_live_root_pa` is still `root_pa`, so `target_mask` is **guaranteed** to include CPU 1. CPU 1 has IRQs masked through its stores; when it unmasks, it takes SGI 5 and ACKs, and by then `release(old_pa)` has already completed.
- If CPU 1 has already called `aarch64_pt_root_release()`: either the scanner still observes the old fields (CPU 1 is included in `target_mask`, takes a harmless no-op SGI 5 after its stores and ACKs) or it observes the newly published fields (CPU 1 is excluded, but the release completed before the stores the scanner observed, so the final `aarch64_pt_root_is_published(&root_pa)` check is false).
- Therefore, if `target_mask` is empty while `aarch64_pt_root_is_published(&root_pa)` is true, the root was published by a non-formal path (e.g. `el0.c` probe), and returning `-EBUSY` is exact.

### 3.7 SGI 5 Handler (`aarch64_mm_quiesce_sgi_handler`)

```c
void aarch64_mm_quiesce_sgi_handler(uint32_t intid, uint64_t param,
                                    struct pt_regs *regs)
{
    (void)intid; (void)param; (void)regs;
    uint32_t cpu = cpu_id();
    uint64_t target_pa = __atomic_load_n(&g_quiesce_target_root_pa, __ATOMIC_ACQUIRE);

    if (cpu < num_cpus) {
        percpu_t *pcpu = &percpu_data[cpu];
        if (target_pa != 0 &&
            __atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_root_pa, __ATOMIC_ACQUIRE) == target_pa) {
            aarch64_user_restore_kernel_root();
            __atomic_store_n(&pcpu->need_resched, 1, __ATOMIC_RELEASE);
        }
    }

    if (mm_quiesce_ack_gen && cpu < mm_quiesce_capacity) {
        __atomic_fetch_add(&mm_quiesce_ack_gen[cpu], 1, __ATOMIC_RELEASE);
    }
}
```

- Runs in IRQ context (`DAIF.I` masked). Takes no lock other than the IRQ-safe `published_roots_lock` inside `aarch64_user_restore_kernel_root()`.
- Does **not** spin-wait for `vm_edit_end()`. Returns immediately so the GIC EOIs SGI 5.
- Safe for both EL0-interrupted and EL1-interrupted contexts:
  - In EL1, `copy_user_common()`, `syscall_check_user_range()`, and `syscall_prepare_user_write()` run `user_copy.S` / `aarch64_user_range_precheck()` with `DAIF.I` masked, so SGI 5 can never interrupt an active `ldtrb`/`sttrb` user copy.
  - Non-uaccess EL1 kernel code accesses only `TTBR1_EL1` and is unaffected by switching `TTBR0_EL1` to `g_kernel_root_pa`.

### 3.8 Re-entry, Frame Validation & Synchronization Points

#### A. `aarch64_user_frame_is_valid()` vs `aarch64_user_frame_is_valid_allow_detached()` (`user_task.c`)

- **Strict `aarch64_user_frame_is_valid(frame)`** (requires `TTBR0_EL1 == expected_ttbr0` and `user_live_root_is_user == 1`):
  - Remains unchanged for **EL0 exception entry** sites (`dispatch.c:136` and `dispatch.c:178`), where the CPU just arrived from EL0 with `DAIF.I` masked so `mm->pgdir` MUST be live in `TTBR0_EL1`.
- **New `aarch64_user_frame_is_valid_allow_detached(frame)`**:
  - Performs all CPU, task, `mm`, `image_root`, and frame-pointer checks identically to `aarch64_user_frame_is_valid(frame)`, but accepts `TTBR0_EL1` equal to **either** `expected_ttbr0` (with `user_live_root_is_user == 1`) **or** `g_kernel_root_pa` (with `user_live_root_is_user == 0`).
  - Used at all post-entry EL1/return sites that can legitimately run after an SGI 5 remote detach or a deferred `aarch64_user_switch_mm()`:
    1. `arch_context_reschedule_return()` (`user_task.c:568, 600`) — allows SGI 5's `need_resched = 1` to actually trigger `schedule()`, and allows return after `schedule()` when `maps_edit_active` left `g_kernel_root_pa` installed (`aarch64_user_el0_return_sync()` will reinstall `mm` right before `eret`).
    2. `aarch64_vm_native_enter()` (`user_vm.c:124, 131-135`) — on non-hosttest targets, uses `aarch64_user_frame_is_valid_allow_detached(regs)` and accepts `root_pa == mm->pgdir` (published) OR `root_pa == aarch64_user_kernel_root_pa()` so `arch_do_signal_delivery()` (`signal.c:76`) succeeds after an SGI 5 detach. Under `OS01_HOST_TEST`, preserves existing strict checks.
    3. `aarch64_vm_edit_begin()` (`user_vm.c`) — on non-hosttest targets, accepts `live == mm->pgdir` (published) OR `live == aarch64_user_kernel_root_pa()`.
    4. `arch_fork_validate()` (`fork.c:51`), `arch_exec_validate()` (`exec.c:227`), and `arch_syscall_sigreturn()` (`signal.c:96`).

#### B. `aarch64_vm_edit_begin(mm)` & `aarch64_vm_edit_end()` (`kernel/arch/aarch64/memory/user_vm.c`)

1. Validate non-TTBR0 authorization (`owner`, `native_auth || fault_auth`, `!edit_active`, `irq_depth == 0`, `auth_task == tsk`, `mm == auth_mm == current_mm`, `mm->pgdir != NULL`, `auth_frame != NULL`).
2. Save `entry_irq = arch_local_irq_save()`.
3. Acquire `mm->maps_edit_active = true` under `mm->lock` (with local IRQs masked):
   - Loop:
     - `spin_lock_irqsave(&mm->lock)`
     - If `!mm->maps_edit_active`:
       - `mm->maps_edit_active = true;`
       - `spin_unlock_irqrestore(&mm->lock, flags);` (restores to **masked**, because IRQs were masked before `spin_lock_irqsave`!)
       - `exec_retire_a64_on_vm_edit_active(mm);`
       - Break.
     - Else (a sibling is editing `mm`):
       - `spin_unlock_irqrestore(&mm->lock, flags);`
       - **Detach local CPU** if still holding `mm` (`aarch64_user_restore_kernel_root()`).
       - **Enable IRQs (`arch_local_irq_enable()`)** so this core can service the sibling's SGI 5 / `tlb_shootdown` IPIs even when entered from `el0_sync_entry` (which masks `DAIF.I`).
       - Yield (`schedule()` / `arch_cpu_pause()`).
       - **Re-mask IRQs (`arch_local_irq_disable()`)** before looping back to retry `mm->lock`, guaranteeing step 4 is ALWAYS entered with local IRQs masked!
4. Once `mm->maps_edit_active == true` is owned by this thread (IRQs are **masked**):
   - Validate `auth_frame` and `TTBR0_EL1`:
     - Under `OS01_HOST_TEST`: preserve exact existing `aarch64_user_frame_is_valid()` + `live == mm->pgdir` + `root_published(live)` checks.
     - On target AArch64: validate `aarch64_user_frame_is_valid_allow_detached(auth_frame)` and verify `live = aarch64_user_vm_read_ttbr0()` is either `(uint64_t)(uintptr_t)mm->pgdir` (and published) OR `aarch64_user_kernel_root_pa()`. On mismatch, clear `mm->maps_edit_active = false` under `mm->lock`, call `exec_retire_a64_on_vm_edit_done(mm)`, restore `entry_irq`, and return `-EPERM`.
   - Record `owner->vm.edit_root_pa = (uint64_t)(uintptr_t)mm->pgdir` and `owner->vm.edit_irq = (uint64_t)entry_irq`.
   - Save TLS (`aarch64_user_vm_save_tls`), detach local CPU (`aarch64_user_restore_kernel_root()`), clear TLS (`aarch64_user_clear_tls()`), mark `owner->vm.edit_active = true`.
   - **Enable IRQs (`arch_local_irq_enable()`)** *before* calling `aarch64_user_mm_quiesce(mm)` (non-hosttest target path; under `OS01_HOST_TEST` keep existing behavior or match mock expectations — note: on target, IRQs must be enabled for cross-core IPIs, while on `-EBUSY`/`-EINVAL` fail-stop we re-mask IRQs immediately before `vmm_gate_violation()`).
   - Call `rc = aarch64_user_mm_quiesce(mm)`:
     - If `rc == -EBUSY || rc == -EINVAL`: call `arch_local_irq_disable()` **first** (ensuring `test_user_vm.c:864` `user_vm_test_irq_masked() == 1` and preventing IRQs from waking `wfi`), then `vmm_gate_violation(...)` + `arch_cpu_halt()`.
     - If other `rc != 0`: `arch_local_irq_disable()`, clear `owner->vm.edit_active = false`, atomically clear `mm->maps_edit_active = false` and reinstall `mm` under `mm->lock`, call `exec_retire_a64_on_vm_edit_done(mm)`, restore TLS and `entry_irq`, return `rc`.
5. In `aarch64_vm_edit_end()`:
   - Mask IRQs (`arch_local_irq_disable()`).
   - Acquire `mm->lock`: clear `mm->maps_edit_active = false` and call `aarch64_user_install_mm(mm)` atomically under `mm->lock`, then unlock `mm->lock`.
   - Restore TLS, clear `owner->vm.edit_active = false`, restore `owner->vm.edit_irq`, notify `exec_retire_a64_on_vm_edit_done(done_mm)`.

#### C. Context Switch (`aarch64_user_switch_mm` in `user_task.c`)

- Replace direct `aarch64_user_install_mm(next->mm)` with `aarch64_user_install_mm_if_allowed(next->mm)`.
- If `next->mm->maps_edit_active == true`, the CPU stays on `g_kernel_root_pa` (restoring it if `prev` was a user task). `next` will re-install `next->mm` before any `uaccess` or EL0 return.
- TLS save/restore in `aarch64_user_switch_mm()` still saves `prev`'s TLS (unless `aarch64_vm_task_editing(prev)`) and restores `next`'s TLS (unless `aarch64_vm_task_editing(next)`), even if `next`'s `TTBR0_EL1` is temporarily deferred to `g_kernel_root_pa`.

#### D. EL0 Return Barrier (`aarch64_user_el0_return_sync()`)

Called right before returning to `ARCH_CONTEXT_RESTORE_FRAME` (`eret`) in all three formal EL0 exit sites:
1. `aarch64_el0_irq()` (`kernel/arch/aarch64/intr/trap.c`, after `context_run_return_work()`)
2. `aarch64_el0_sync_route()` (`kernel/arch/aarch64/cpu/user_task.c`, before returning `true`)
3. `aarch64_user_first_entry()` (`kernel/arch/aarch64/cpu/user_task.c`, after `context_run_return_work()`, before `aarch64_el0_restore(frame)`)

```c
void aarch64_user_el0_return_sync(void)
{
    arch_local_irq_disable();
    task_t *t = arch_current_task();
    if (!aarch64_user_task_is_user(t) || !t->mm || aarch64_vm_task_editing(t))
        return; /* leaves IRQs disabled for ARCH_CONTEXT_RESTORE_FRAME */

    mm_t *mm = t->mm;
    for (;;) {
        uint64_t expected = aarch64_user_ttbr0_value(mm);
        percpu_t *pcpu = this_cpu();
        if (pcpu &&
            __atomic_load_n(&pcpu->user_live_root_is_user, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&pcpu->user_live_ttbr0, __ATOMIC_ACQUIRE) == expected &&
            !__atomic_load_n(&mm->maps_edit_active, __ATOMIC_ACQUIRE)) {
            return; /* fast path: TTBR0 installed, IRQs masked → ERET */
        }
        if (aarch64_user_install_mm_if_allowed(mm)) {
            return; /* installed atomically under mm->lock, IRQs masked → ERET */
        }
        /* mm->maps_edit_active is true: unmask IRQs and yield until edit ends. */
        arch_local_irq_enable();
        schedule();
        arch_cpu_pause();
        arch_local_irq_disable();
    }
}
```

Because `aarch64_user_el0_return_sync()` returns with `DAIF.I` masked and `ARCH_CONTEXT_RESTORE_FRAME` keeps `DAIF.I` masked until `eret`, no SGI 5 can detach `TTBR0_EL1` between the check and entering EL0.

#### E. `uaccess` Re-entry (`kernel/arch/aarch64/memory/uaccess.c`)

Provide `void aarch64_user_ensure_mm_installed(struct mm_struct *mm)` (same wait-and-install loop as `aarch64_user_el0_return_sync()`, restoring the caller's IRQ state on exit).

Apply this uniform retry-and-prepare pattern to **all three** `uaccess` entry points — `copy_user_common()`, `syscall_check_user_range()`, and `syscall_prepare_user_write()`:
1. Determine `cur_mm = aarch64_user_current_mm()` (if `cur_mm && cur_mm->pgdir && !aarch64_vm_task_editing(current)`).
2. Loop:
   - Call `aarch64_user_ensure_mm_installed(cur_mm)` (with IRQs not held masked by our window).
   - `state = arch_local_irq_save()`.
   - **Detached-TTBR0 check (without requiring `maps_edit_active`)**: If `aarch64_user_vm_read_ttbr0() != (uint64_t)(uintptr_t)cur_mm->pgdir`, a sibling's SGI 5 detached `TTBR0_EL1` in the window before `irq_save` (even if the sibling already finished `vm_edit_end()` and cleared `maps_edit_active`). Call `arch_local_irq_restore(state)` and `continue`.
   - Call `r = aarch64_user_range_precheck(...)` with IRQs masked.
   - If `r == AARCH64_RANGE_OK`: perform `user_copy.S` (in `copy_user_common`) or return `0` (in `check`/`prepare`), then `arch_local_irq_restore(state)` and return.
   - If `r == AARCH64_RANGE_DENIED`: `arch_local_irq_restore(state)` and return `-EFAULT`.
   - If `r == AARCH64_RANGE_PERMISSION` (in `copy_user_common` and `syscall_prepare_user_write`):
     - If already attempted `prepare_copy` once in this call: `arch_local_irq_restore(state)` and return `-EFAULT`.
     - **Release `arch_local_irq_restore(state)` BEFORE calling `aarch64_user_vm_prepare_copy(mm, ...)`** so `aarch64_vm_edit_begin()` never runs inside an outer IRQ-masked `uaccess` window.
     - Call `prc = aarch64_user_vm_prepare_copy(mm, ...)`. If `prc == -ENOMEM`, return `-ENOMEM`; if `prc != 0`, return `-EFAULT`.
     - Mark `prepared = true` and `continue` the loop (which re-runs `aarch64_user_ensure_mm_installed()`, `arch_local_irq_save()`, detached-TTBR0 check, and `aarch64_user_range_precheck()`).

#### F. Thread CPU Placement (`kernel/arch/aarch64/sched/thread.c`)

Replace the v1 same-core pinning in `arch_thread_pick_cpu(task_t *parent, cpumask_t *allowed_out)` with:
```c
int arch_thread_pick_cpu(task_t *parent, cpumask_t *allowed_out)
{
    (void)parent;
    if (!allowed_out)
        return -EINVAL;
    return aarch64_user_pick_cpu(allowed_out);
}
```
Both `parent->allowed_cpus` and the child's `allowed_out` now span all ready CPUs, enabling true multi-core execution and scheduler load balancing.

#### G. `exec` & `exit` Lifecycle

- `sched_exec_drain_siblings()` (`kernel/sched/exec.c:51`) already terminates and waits for all sibling threads before `arch_exec_commit()` switches `mm` and calls `mm_put(old_mm)`.
- `arch_exit_detach_mm()` calls `aarch64_user_restore_kernel_root()`, which now calls `aarch64_pt_root_release(old_pa)`. When the final thread exits, `mm_put(old_mm)` triggers `aarch64_user_image_destroy()` → `aarch64_user_mm_quiesce(old_mm)` (hits the fast path with `refs == 0`, runs `aarch64_asid_tlbi(asid)`).

---

## 4. Verification & Acceptance Criteria

1. **Host Unit Tests (`test-host` + `check-test-catalog` + `check-scenarios`)**:
   - Update `test_aarch64_ipi_broadcast.c` (verify `0x42 → SGI 5`, `0x43 → panic`) and `test_gicv3_mpidr_ipi.c` (verify SGI 5 bit enabled).
   - Add `hosttests/cases/test_aarch64_mm_quiesce.c` (registered in `config/test-scenarios.json` + `regen-test-catalog`) covering:
     - Refcounted `aarch64_pt_root_acquire` / `release` vs idempotent `publish` / `unpublish_local` (multi-CPU `refs=2` → release 1 stays busy → release 2 clears; registry growth preserves `refs` and performs single `kfree`).
     - `aarch64_user_mm_quiesce` fast path (0 remote CPUs → no IPI, ASID TLBI executed).
     - `aarch64_user_mm_quiesce` cross-core IPI path (remote CPUs holding `root_pa` targeted by SGI 5, non-matching CPUs excluded, ACK generation advances with wrap-safe comparison, remote root detached, ASID TLBI executed).
     - Local CPU still holding `root_pa` → `-EBUSY`; non-formal published root still busy after IPI → `-EBUSY`; IRQ-masked with remote holders → `-EBUSY`.
     - Timeout path triggers `vmm_gate_violation`, masks IRQs, and releases `mm_quiesce_lock`.
   - All existing host tests (`test_user_vm`, `test_foundational_primitives`, `test_vmm_gate_migration`, `test_smp_starting_gate`, `test_gicv3_*`, etc.) remain 100% green.
2. **Dual-Arch Build & Audit Gates**:
   - `python3 scripts/audit_libc_api.py --audit`
   - `PROFILE=x86_64-clang`: `lib`, `kernel.bin`, `validate-uefi`, `OS01_SYSTEST=1 user`
   - `PROFILE=aarch64-clang`: `kernel validate-uefi` (`kernel.elf` & `BOOTAA64.EFI`) for `qemu-virt`, `rpi5`, `dragon-q8b`; `lib`; `OS01_SYSTEST=1 user`
3. **Headless QEMU AArch64 SMP E2E**:
   - Extend `user/systest/test_thread.c` with a cross-core concurrent VM edit + uaccess stress case (`thread_cross_core_mm_quiesce`): multiple threads concurrently performing `mmap`/`munmap`/`mprotect`/demand-faults/COW writes + syscalls (`getpid`/`read`/`write` on pipe) on shared pages, verifying zero corruption, zero `-EFAULT`/`-EPERM`, and clean completion.
   - Pass `qemutests/aarch64_systest.py` on SMP=2 and SMP=4, plus `x86_64` `test-syscall` regression.
4. **Roadmap Update**:
   - Close/remove the *AArch64 Cross-Core IPI Remote `mm` / TLB Quiesce* item from `docs/roadmap.md`.
