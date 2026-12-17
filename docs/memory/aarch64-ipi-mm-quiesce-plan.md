# AArch64 Cross-Core IPI Remote `mm` / TLB Quiesce — Implementation Plan

> **Status**: Approved  
> **Spec**: `docs/memory/aarch64-ipi-mm-quiesce-spec.md` (Approved)  
> **Branch**: `feat/aarch64-ipi-mm-quiesce`  
> **Author Identity**: `aagu <aaguisme@gmail.com>`

---

## 1. Commit & Phase Breakdown

All work is organized into 4 self-contained, bisectable commits on `feat/aarch64-ipi-mm-quiesce`:

| Phase / Commit | Scope | Gate |
|---|---|---|
| **Commit 1** | Docs: approved spec + approved plan (`docs/memory/aarch64-ipi-mm-quiesce-{spec,plan}.md`) | Clean git status |
| **Commit 2** | Primitives: refcounted `vmm_gate` root registry (`struct aarch64_pt_root_slot`), `arch_irqs_disabled()` DAIF bit-7 fix, SGI 5 vector/GIC enablement (`ipi.h`, `ipi.c`, `gic_driver.c`), updated existing hosttests | `test-host` green (`test_foundational_primitives`, `test_smp_starting_gate`, `test_vmm_gate_migration`, `test_aarch64_ipi_broadcast`, `test_gicv3_mpidr_ipi`, `test_user_vm`) + `aarch64-clang` `kernel` builds & links cleanly |
| **Commit 3** | Quiesce engine & runtime integration: `user_mm_quiesce.c`, `user_mm.c`, `gic.c` SGI 5 handler registration, `boot/main.c`, `user_task.c`, `user_vm.c`, `uaccess.c`, `trap.c`, `fork.c`, `exec.c`, `signal.c`, `sched/thread.c` unpinning | Dual-arch `kernel validate-uefi` (`x86_64-clang`, `aarch64-clang` for `qemu-virt`, `rpi5`, `dragon-q8b`) + `test-host` green |
| **Commit 4** | Verification & roadmap: new `test_aarch64_mm_quiesce.c` hosttest (`link: aarch64-mm-quiesce`) + `hosttests/mk/memory.mk` + `config/test-scenarios.json` + `regen-test-catalog`; cross-core stress test in `user/systest/test_thread.c`; close item in `docs/roadmap.md` | `audit_libc_api.py`, `check-test-catalog`, `check-scenarios`, `test-host`, QEMU AArch64 SMP=2 & SMP=4 `aarch64_systest.py`, `x86_64` `test-syscall` |

---

## 2. Detailed File-by-File Plan

### Phase 1 (Commit 1): Spec & Plan Documents
- `docs/memory/aarch64-ipi-mm-quiesce-spec.md` (Approved)
- `docs/memory/aarch64-ipi-mm-quiesce-plan.md` (Approved)

### Phase 2 (Commit 2): Refcounted `vmm_gate`, DAIF Bit-7 Fix, and SGI 5 Vector/Enablement

1. **`kernel/include/arch/irq.h`** (AArch64 section):
   - Add `#include <stdbool.h>` at the top of `kernel/include/arch/irq.h`.
   - Add `#define AARCH64_DAIF_REG_I_BIT (1UL << 7)` next to `DAIF_IRQ_BIT`.
   - Add `static inline bool arch_irqs_disabled(void)` reading `mrs %0, daif` and returning `(daif & AARCH64_DAIF_REG_I_BIT) != 0`.
2. **`kernel/arch/aarch64/memory/vmm_backend.c`**:
   - Guard `#include <arch/irq.h>` strictly inside `#ifdef __aarch64__` (so host-compiled `vmm_backend_production.o` never pulls `<arch/regs.h>`).
   - Fix `vmm_irqs_disabled()` (lines 227–232) to call `arch_irqs_disabled()` under `#ifdef __aarch64__` (testing bit 7 instead of bit 1).
3. **`kernel/include/arch/aarch64/vmm_gate.h` & `kernel/arch/aarch64/memory/vmm_gate.c`**:
   - Replace `uint64_t early_published_roots[...]` / `uint64_t *published_roots` with a single struct array:
     ```c
     struct aarch64_pt_root_slot {
         uint64_t root_pa;
         uint32_t refs;
     };
     ```
     (`early_published_slots[AARCH64_PT_EARLY_ROOTS]`, `published_slots`). Single `kzalloc` and single `kfree` on registry growth (`test_vmm_gate_migration.c:189` preserved).
   - Upgrade all `spin_lock(&published_roots_lock)` / `spin_unlock(&published_roots_lock)` calls to `spin_lock_irqsave` / `spin_unlock_irqrestore`.
   - In `aarch64_pt_registry_init(ncpus)`: copy both `root_pa` and `refs` for every active slot under `spin_lock_irqsave`.
   - Keep `aarch64_pt_root_publish(uint64_t root_pa)` idempotent (if found, preserve `refs >= 1`; if new, set `root_pa`, `refs = 1`) and `aarch64_pt_root_unpublish_local(uint64_t root_pa)` clearing `root_pa = 0, refs = 0`.
   - Declare and implement `bool aarch64_pt_root_acquire(uint64_t root_pa)` (increment `refs` if present with `UINT32_MAX` overflow check via `vmm_gate_violation`; else allocate slot with `refs = 1`) and `void aarch64_pt_root_release(uint64_t root_pa)` (decrement if `refs > 1`, else clear `root_pa = 0, refs = 0`).
4. **`hosttests/mock/vmm_gate_test_runtime.h`**:
   - Add `static inline uint64_t spin_lock_irqsave(spinlock_T *l) { spin_lock(l); return 0; }` and `static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t flags) { (void)flags; spin_unlock(l); }` so `vmm_gate_production.o` compiles cleanly.
5. **`kernel/include/arch/aarch64/ipi.h`**:
   - Add `#define AARCH64_IPI_VECTOR_MM_QUIESCE 0x42`.
   - Declare `void aarch64_mm_quiesce_sgi_handler(uint32_t intid, uint64_t param, struct pt_regs *regs);` and `int aarch64_mm_quiesce_init(uint32_t ncpus);`.
6. **`kernel/arch/aarch64/intr/ipi.c`**:
   - Add `#define AARCH64_IPI_SGI_MM_QUIESCE 5u`.
   - Map `AARCH64_IPI_VECTOR_MM_QUIESCE → AARCH64_IPI_SGI_MM_QUIESCE` in `ipi_vector_to_sgi()`.
7. **`kernel/arch/aarch64/intr/gic_driver.c`**:
   - In `gic_cpu_init_for()`, change both GICv3 (`for (uint32_t sgi = 0; sgi <= 4; ++sgi)`) and GICv2 (`for (uint32_t sgi = 0; sgi <= 4; ++sgi)`) loops to `sgi <= 5`.
   - *(SGI 5 handler registration in `gic.c` is intentionally deferred to Commit 3 alongside `user_mm_quiesce.c` so Commit 2 links cleanly with zero unresolved symbols.)*
8. **Existing hosttest updates (Commit 2)**:
   - `hosttests/cases/test_aarch64_ipi_broadcast.c`: add test verifying `AARCH64_IPI_VECTOR_MM_QUIESCE (0x42) → SGI 5`, and update `suite_unsupported_vector` to test `0x43`.
   - `hosttests/cases/test_gicv3_mpidr_ipi.c`: update expected enabled SGI mask at line 421 from `(1u<<0)..(1u<<4) | (1u<<30)` to include `(1u<<5)`.

### Phase 3 (Commit 3): Cross-Core IPI Quiesce Engine, Runtime Integration & Thread Unpinning

1. **New `kernel/arch/aarch64/memory/user_mm_quiesce.c`** (auto-discovered by `kernel/Makefile:328,361-362`; declarations in `kernel/include/arch/aarch64/user_mm.h`):
   - Self-contained C unit compilable on both AArch64 kernel and host clang (`-DOS01_HOST_TEST`) so `test_aarch64_mm_quiesce.c` exercises the exact production quiesce engine.
   - Uses a small local TTBR0 helper (`mm_quiesce_read_local_ttbr0_pa()`) that reads `mrs ttbr0_el1` on AArch64 and delegates to a mock hook under `OS01_HOST_TEST`, so both Step 3 and Step 6 (`local_ttbr0_pa == root_pa || aarch64_pt_root_is_published(&root_pa)`) work identically without depending on kernel-only `user_mm.c`.
   - Owns dynamic per-CPU quiesce arrays (`mm_quiesce_ack_gen`, `mm_quiesce_target_gen`, `mm_quiesce_target_mask`, `mm_quiesce_capacity`, `mm_quiesce_ready`, `g_quiesce_target_root_pa`, `mm_quiesce_lock`).
   - Implements:
     - `int aarch64_mm_quiesce_init(uint32_t ncpus)`: allocates arrays + `cpumask_alloc_n(&mm_quiesce_target_mask, ncpus)`, marks `mm_quiesce_ready = true`.
     - `void aarch64_mm_quiesce_sgi_handler(uint32_t intid, uint64_t param, struct pt_regs *regs)`: reads `g_quiesce_target_root_pa` (acquire); if local `percpu_data[cpu]` has `user_live_root_is_user` and `user_live_root_pa == target_pa`, calls `aarch64_user_restore_kernel_root()` and sets `need_resched = 1` (release); increments `mm_quiesce_ack_gen[cpu]` (release).
     - `int aarch64_mm_quiesce_root(uint64_t root_pa, uint8_t asid)`: executes Steps 3–7 of Spec §3.6:
       - Step 3: Local TTBR0 check (`mm_quiesce_read_local_ttbr0_pa() == root_pa`) → `-EBUSY`.
       - Step 4 (fast path): `!aarch64_pt_root_is_published(&root_pa)` → `aarch64_asid_tlbi(asid)` → `0`.
       - Step 5 (cross-core IPI path): check `!arch_irqs_disabled()` and `mm_quiesce_ready` (else `-EBUSY`), lock `mm_quiesce_lock` (IRQs enabled), re-check `is_published`, `cpumask_zero(&mm_quiesce_target_mask)`, scan `percpu_data[c]` for `online && ipi_ready && user_live_root_is_user && user_live_root_pa == root_pa` (`c != self`), broadcast `AARCH64_IPI_VECTOR_MM_QUIESCE`, poll wrap-safe `(int32_t)(ack - target) >= 0` clearing acknowledged CPUs from mask with `MM_QUIESCE_TIMEOUT_CYCLES = 1000000000ULL` (on timeout: clear `g_quiesce_target_root_pa`, unlock `mm_quiesce_lock`, `arch_local_irq_disable()`, `vmm_gate_violation("mm-quiesce: IPI ACK timeout")`, `arch_cpu_halt()`), clear `g_quiesce_target_root_pa`, unlock `mm_quiesce_lock`.
       - Step 6 (final busy check): if `mm_quiesce_read_local_ttbr0_pa() == root_pa || aarch64_pt_root_is_published(&root_pa)` → `-EBUSY`.
       - Step 7: `aarch64_asid_tlbi(asid)` → `return 0`.
2. **`kernel/arch/aarch64/memory/user_mm.c`**:
   - Update `aarch64_user_mm_quiesce(struct mm_struct *mm)` to validate `mm`, run `aarch64_user_mm_runtime_check()`, look up `(root_pa, asid)` under `user_mm_records_lock`, and delegate to `aarch64_mm_quiesce_root(root_pa, asid)`. (`aarch64_user_mm_destroy()` remains intact, preserving `test_smp_starting_gate.c:686-748`.)
3. **`kernel/arch/aarch64/intr/gic.c` & `kernel/arch/aarch64/boot/main.c`**:
   - In `gic.c:gic_init()`, register `aarch64_mm_quiesce_sgi_handler` on SGI 5 (`"mm-quiesce"`).
   - In `boot/main.c`, call `aarch64_mm_quiesce_init(num_cpus)` right after `tlb_shootdown_init(num_cpus)` (fail-closed if non-zero).
4. **`kernel/arch/aarch64/cpu/user_task.c` & `kernel/include/arch/aarch64/user_task.h`**:
   - In `aarch64_user_runtime_init_cpu()` (`user_task.c:303-306`), use `__atomic_store_n(..., __ATOMIC_RELEASE)` for `user_live_root_is_user`, `user_live_root_pa`, `user_live_ttbr0`, `user_live_asid`.
   - Wrap `aarch64_user_install_mm()` and `aarch64_user_restore_kernel_root()` in `arch_local_irq_save()`/`arch_local_irq_restore()`.
   - Switch `aarch64_user_install_mm()` / `aarch64_user_restore_kernel_root()` from `aarch64_pt_root_publish`/`unpublish_local` to `aarch64_pt_root_acquire`/`release`.
   - Use `__atomic_store_n(..., __ATOMIC_RELEASE)` on all `percpu_data[cpu].user_live_*` updates in the exact order specified in Spec §3.5:
     - `install_mm`: `acquire(target_pa)` → `msr ttbr0_el1` + `isb` → release-store `user_live_root_pa`, `user_live_ttbr0`, `user_live_asid` → release-store `user_live_root_is_user = 1` → `release(old_pa)` (if switching user roots).
     - `restore_kernel_root`: `msr ttbr0_el1` (`g_kernel_root_pa`) + `isb` → `release(old_pa)` → release-store `user_live_root_is_user = 0` → release-store `user_live_root_pa`, `user_live_ttbr0`, `user_live_asid`.
   - Add `bool aarch64_user_install_mm_if_allowed(struct mm_struct *mm)` (Spec §3.5.4).
   - Update `aarch64_user_switch_mm()` to use `aarch64_user_install_mm_if_allowed(next->mm)`.
   - Add `bool aarch64_user_frame_is_valid_allow_detached(const struct pt_regs *frame)` (Spec §3.8.A) and update `arch_context_reschedule_return()` (`user_task.c:568, 600`) to use it.
   - Add `void aarch64_user_el0_return_sync(void)` and `void aarch64_user_ensure_mm_installed(struct mm_struct *mm)` (Spec §3.8.D–E).
   - Call `aarch64_user_el0_return_sync()` in `aarch64_el0_sync_route()` (before returning `true`) and `aarch64_user_first_entry()` (after `context_run_return_work()`, before `aarch64_el0_restore(frame)`).
5. **`kernel/arch/aarch64/intr/trap.c`**:
   - Call `aarch64_user_el0_return_sync()` in `aarch64_el0_irq()` right after `context_run_return_work()`.
6. **`kernel/arch/aarch64/sched/fork.c`, `exec.c`, `kernel/arch/aarch64/intr/signal.c`**:
   - Switch `arch_fork_validate()` (`fork.c:51`), `arch_exec_validate()` (`exec.c:227`), and `arch_syscall_sigreturn()` (`signal.c:96`) to `aarch64_user_frame_is_valid_allow_detached()`.
7. **`kernel/arch/aarch64/memory/user_vm.c`**:
   - Keep `aarch64_user_vm_fault()` (`user_vm.c:406`) on strict `aarch64_user_frame_is_valid(regs)` (EL0 sync faults enter with `DAIF.I` masked so `TTBR0_EL1` is guaranteed live).
   - In `aarch64_vm_native_enter()`: under `#ifndef OS01_HOST_TEST`, use `aarch64_user_frame_is_valid_allow_detached(regs)` and accept `root_pa == mm->pgdir` (published) OR `root_pa == aarch64_user_kernel_root_pa()`. Under `OS01_HOST_TEST`, preserve existing strict checks.
   - In `aarch64_vm_edit_begin(mm)`: implement Spec §3.8.B, keeping the contention loop (`schedule()`/`arch_cpu_pause()`), detached-root check (`aarch64_user_frame_is_valid_allow_detached()`/`aarch64_user_kernel_root_pa()`), and pre-quiesce `arch_local_irq_enable()` strictly under `#ifndef OS01_HOST_TEST` so `user_vm_production.o` and `user_vm_backing_inval_production.o` compile and pass `test_user_vm` unchanged:
     - Under `#ifndef OS01_HOST_TEST`: contention loop on `mm->maps_edit_active` under `mm->lock` (detach local root, enable IRQs, `schedule()`/`arch_cpu_pause()`, **re-disable IRQs** before looping); preserve `exec_retire_a64_on_vm_edit_active(mm)` immediately after acquiring `maps_edit_active = true`; post-acquire `allow_detached` frame & TTBR0 check; detach local root, save/clear TLS, set `edit_active = true`, enable IRQs before `aarch64_user_mm_quiesce(mm)`.
     - On `-EBUSY || -EINVAL` (both target and hosttest): `arch_local_irq_disable()` **before** `vmm_gate_violation()` + `arch_cpu_halt()` (preserves `test_user_vm.c:864`).
     - On other non-zero `rc`: `arch_local_irq_disable()`, rollback `edit_active`, atomically clear `maps_edit_active` + reinstall `mm` under `mm->lock`, call `exec_retire_a64_on_vm_edit_done(mm)`, restore TLS & `entry_irq`.
   - In `aarch64_vm_edit_end()`: `arch_local_irq_disable()`, atomically clear `mm->maps_edit_active = false` + `aarch64_user_install_mm(mm)` under `mm->lock` (`#ifndef OS01_HOST_TEST`), restore TLS, clear `edit_active`, restore `edit_irq`, call `exec_retire_a64_on_vm_edit_done(done_mm)`.
8. **`kernel/arch/aarch64/memory/uaccess.c`**:
   - Apply Spec §3.8.E to `copy_user_common()`, `syscall_check_user_range()`, and `syscall_prepare_user_write()`:
     - Loop `aarch64_user_ensure_mm_installed(cur_mm)` → `state = arch_local_irq_save()` → retry if `aarch64_user_vm_read_ttbr0() != (uint64_t)(uintptr_t)cur_mm->pgdir` (without requiring `maps_edit_active`).
     - In `copy_user_common()`, keep `!win || win->present` inside the IRQ-masked window and preserve `user_copy_fault()` / `user_copy_fault_ret()` error returns.
     - On `AARCH64_RANGE_PERMISSION` (in `copy_user_common` and `syscall_prepare_user_write`): if not yet prepared, `arch_local_irq_restore(state)` **before** calling `aarch64_user_vm_prepare_copy()`, then set `prepared = true` and `continue` the loop.
9. **`kernel/arch/aarch64/sched/thread.c`**:
   - Include `<arch/aarch64/vmm_gate.h>`.
   - Replace v1 same-core pinning in `arch_thread_pick_cpu()` with `return aarch64_user_pick_cpu(allowed_out);`.

### Phase 4 (Commit 4): Hosttests, QEMU SMP Stress Test & Roadmap Update

1. **New `hosttests/cases/test_aarch64_mm_quiesce.c`** (with `@os01-test` header specifying `link: aarch64-mm-quiesce`):
   - Compiles real production `kernel/arch/aarch64/memory/vmm_gate.c` + `kernel/arch/aarch64/memory/user_mm_quiesce.c` with host mocks for `ipi_broadcast`, `aarch64_asid_tlbi`, `aarch64_user_restore_kernel_root`, `percpu_data[]`, `TTBR0_EL1`, and `arch_irqs_disabled()`.
   - Test suites:
     1. Refcounted `aarch64_pt_root_acquire`/`release` vs idempotent `publish`/`unpublish_local` (multi-CPU `refs=2 → 1 → 0`, registry growth preserves `refs` and calls `kfree` once).
     2. Fast path (0 remote holders → zero IPIs, `aarch64_asid_tlbi(asid)` invoked).
     3. Cross-core IPI path (CPU 1 & CPU 3 hold `root_pa`, CPU 2 holds another root → IPI target mask is `{1, 3}`, SGI 5 handler detaches remote roots, sets `need_resched`, advances `ack_gen` including uint32 wrap-around, `aarch64_asid_tlbi(asid)` invoked).
     4. Fail-closed paths: local TTBR0 still points to `root_pa` → `-EBUSY`; IRQ-masked with remote holders → `-EBUSY`; non-formal published root still busy after IPI → `-EBUSY`.
     5. Timeout path: remote CPU fails to ACK → `vmm_gate_violation` triggered with IRQs masked and `mm_quiesce_lock` released.
2. **Test registration**:
   - In `hosttests/mk/memory.mk`: define `LINK_CFLAGS_aarch64-mm-quiesce`, `LINK_GROUP_aarch64-mm-quiesce`, and the `$(TEST_BLD)/user_mm_quiesce_production.o` rule (following `test_vmm_gate_migration.c` / `memory.mk` conventions so `scan_tests.py` generates `.o`/`.elf` rules into `mk/generated/test-link-rules.mk`).
   - Register the scenario in `config/test-scenarios.json`.
   - Run `make regen-test-catalog` to regenerate `config/test-catalog.json`, `mk/generated/test-registry.mk`, and `mk/generated/test-link-rules.mk`.
3. **Userspace E2E stress test (`user/systest/test_thread.c`)**:
   - Add `thread_cross_core_mm_quiesce`: spawns 3 worker threads alongside main thread; workers concurrently loop `mmap`/`mprotect`/`munmap`/demand-fault writes and `pipe` `read`/`write` syscalls (exercising `copy_from_user`/`copy_to_user`, `vm_edit_begin` contention, remote SGI 5 detaches, and EL0 return sync) across multiple cores, asserting zero `-EFAULT`/`-EPERM`, intact memory patterns, and clean `pthread_join`.
4. **`docs/roadmap.md`**:
   - Remove the completed *AArch64 Cross-Core IPI Remote `mm` / TLB Quiesce* item from the active roadmap list.

---

## 3. Verification Matrix

1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4`
3. Dual-arch builds:
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel validate-uefi`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel validate-uefi`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 kernel validate-uefi`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b kernel validate-uefi`
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 lib` + systest user binary
4. Headless QEMU E2E:
   - `qemutests/aarch64_systest.py` with `SMP=2` and `SMP=4` (verifying `test_thread` including `thread_cross_core_mm_quiesce` passes)
   - `x86_64` `test-syscall` regression check
5. Patch export:
   - `git format-patch` + `APPLY.md` archived under output directory.
