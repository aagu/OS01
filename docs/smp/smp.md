# SMP — Symmetric Multi-Processing

OS01 supports a boot-time dynamic CPU count: `num_cpus` is discovered from the firmware topology (x86 MADT, AArch64 DTB/ACPI) and every per-CPU table is sized from it. There is no compile-time CPU cap. Default QEMU invocation is `-smp 2` (see root `Makefile`).

**Scheduling**: EEVDF O(log n) per-CPU rbtree runqueues + `sched_balance()` work stealing. See [docs/sched/scheduler.md](../sched/scheduler.md) and [docs/sched/scheduler-complexity.md](../sched/scheduler-complexity.md).

## Architecture overview

```
Phase 0: per-CPU data (GS base)               kernel/include/percpu/percpu.h
Phase 1: AP enumeration (MADT LAPIC/x2APIC)    kernel/arch/x86_64/intr/apic/acpi.c
Phase 2: AP trampoline + INIT-SIPI-SIPI        kernel/arch/x86_64/trampoline.S, kernel/arch/x86_64/smp/smp.c
Phase 3: interrupt controllers (APIC, PIC)     kernel/arch/x86_64/platform/subsys.c (subsys phase 3)
Phase 4: timers (timer, PIT, LAPIC timer)      kernel/arch/x86_64/platform/subsys.c (subsys phase 4)
Phase 5: device IRQs (keyboard, serial)         kernel/arch/x86_64/platform/subsys.c (subsys phase 5)
Phase 6: storage (AHCI)                        kernel/arch/x86_64/platform/subsys.c (subsys phase 6)
Phase 7: CPU affinity + per-CPU idle           kernel/sched/core.c, kernel/arch/x86_64/smp/smp.c
Phase 8: TSC sync and warp check               cpu.h rdtsc(), smp.c comparison

## Per-CPU data

`kernel/include/percpu/percpu.h` — `percpu_t` struct:

| Offset | Field | Purpose |
|--------|-------|---------|
| 0 | `self` | Self-pointer (GS:0 loads this) |
| 8 | `need_resched` | Per-CPU reschedule flag (entry.S reads via `%gs:8`) |
| 16 | `cpu_id` | Logical CPU number (0..num_cpus-1) |
| 20 | `arch_processor_id` | APIC ID (x86) / MPIDR_EL1 (aarch64) |
| 24 | `online` | Runtime online: 1 only after the CPU ITSELF published its local-init completion (release); construction leaves it 0 — see BOOT-1 contracts below |
| 28 | `scheduler_ok` | Per-CPU guard (schedule() returns before this is set) |
| 32 | `tss` | Pointer to this CPU's TSS descriptor |
| 40 | `tlb_wanted` | Atomic flag: TLB invalidation requested |
| 44 | `tlb_ack` | Atomic counter: shootdown acknowledgement |
| 48 | `run_queue` | Per-CPU rbtree runqueue (rbtree_root_t, sorted by EEVDF deadline) |
| 64 | `rq_lock` | Per-CPU spinlock protecting rbtree operations |
| 72 | `nr_running` | Count of tasks on runqueue (excludes idle; used for load balancing) |
| 76 | `min_vruntime` | EEVDF eligibility floor for this CPU |
| 88 | `idle` | This CPU's idle task pointer |
| 96 | `schedule_count` | Number of schedule() invocations on this CPU |
| 104 | `watchdog_counter` | Incremented each timer tick, reset by schedule() |
| 112 | `tsc_boot` | TSC value at AP boot time (for warp check) |

**Critical**: `self` and `need_resched` offsets are hardcoded in `entry.S`. Do NOT reorder these fields.

Access via:
- `this_cpu()` — reads GS:0 self-pointer → returns `percpu_t*`
- `cpu_id()` — returns `this_cpu()->cpu_id`
- GS base installed via `wrmsr(IA32_GS_BASE, &percpu_data[cpu])` — set ONCE per CPU, **never reload GS selector** (it clobbers the MSR base with a GDT value)

## AP enumeration

`kernel/intr/apic/acpi.c` — MADT parser in `parse_madt()`:
- Type 0 (LAPIC): 8-bit APIC ID, 8-bit ACPI processor ID, 32-bit flags (bit 0 = enabled)
- Type 9 (x2APIC): 32-bit APIC ID, 32-bit ACPI processor UID (ACPI 5.0+)
- The LAPIC table is allocated from the first-pass MADT count (no compile-time `MAX_LAPICS`)
- An over-capacity topology fails closed before the AP boot stage rather than silently truncating

Enumeration flow in `kernel_main()`:
```c
// Phase 3-6: Subsystem framework
arch_register_subsys();     // registers APIC/PIC/timer/keyboard/AHCI
subsys_init_all();          // runs phases 3-6

// ... VFS, devfs, filesystem init ...

// Phase 7: Walk MADT LAPIC entries, fill percpu_data[]
for each enabled LAPIC/x2APIC:
    percpu_init(cpu_idx, apic_id);
    if cpu_idx == 0:
        percpu_data[0].tss = &init_tss[0];
        percpu_install_gs(0);      // BSP can use this_cpu() now
        __atomic_store_n(&percpu_data[0].online, 1, __ATOMIC_RELEASE);
    else:
        // Constructed but NOT online — construction never publishes
        // (BOOT-1): smp_boot_aps() wakes them and each AP publishes
        // its own online
num_cpus = cpu_idx;  // runtime count

smp_boot_aps();

// CPU subsystem preparation on BSP (executor=BSP, target=0..num_cpus-1)
subsys_prepare_cpus();

## AP trampoline

`kernel/arch/x86_64/trampoline.S` — copied to physical `0x8000` at runtime.

### Three-stage transition
```
Real mode (16-bit)
  → Disable 8259 PIC
  → lgdt trampoline_gdt (physical address embedded)
  → CR0.PE=1 → far jump to 32-bit protected mode

Protected mode (32-bit)
  → Load DS/ES/FS/GS/SS = 0x10
  → CR4.PAE=1
  → Load PML4 from trampoline_data.cr3
  → EFER.LME=1
  → CR0.PG=1 → far jump to 64-bit long mode

Long mode (64-bit)
  → Load DS/ES/SS = 0x20
  → wrmsr IA32_GS_BASE = trampoline_data.gs_base
  → movq $rsp, trampoline_data.stack
  → call *trampoline_data.entry  → ap_entry()
```

### Embedding
```
trampoline.S → clang -c → .o → ld.lld -T trampoline.ld → .elf (0x8000)
             → llvm-objcopy -O binary → .bin (552 bytes)
             → ld -r -b binary → trampoline_bin.o → linked into kernel.elf
```
Symbols: `_binary_arch_x86_64_trampoline_bin_start` / `_end`.

### Trampoline data
At fixed offset `0x200` from binary start (= physical `0x8200`):

| Offset | Field | Size | Set by BSP before SIPI |
|--------|-------|------|------------------------|
| 0 | cr3 | 8B | BSP's PML4 (identity + higher-half) |
| 8 | gs_base | 8B | `&percpu_data[cpu]` |
| 16 | stack | 8B | AP idle task kernel stack top |
| 24 | entry | 8B | `ap_entry` function pointer |
| 32 | apic_id | 4B | AP's LAPIC ID |
| 36 | cpu_id | 4B | Logical CPU number |

### INIT-SIPI-SIPI sequence
```
BSP sends INIT IPI (delivery mode 5, assert level)
  → wait ~10ms (INIT deassert delay)
  → deassert INIT
  → wait
  → send SIPI (delivery mode 6, vector = 0x8000 >> 12 = 0x08)
  → wait ~200μs
  → send second SIPI (Intel SDM: reliability)
  → BOOT-1 two-stage handshake:
      stage 2: x86_smp_wait_u32_acquire(&online, 5000000) — bounded
               acquire poll of the AP's OWN publication
      TSC go/sample handshake (release/acquire; tsc_boot written
      before sampled; sampling timeout keeps offset=0 and is NOT a
      boot failure)
      stage 3: x86_smp_wait_u32_acquire(&scheduler_ok, 5000000),
      then acquire re-check online ∧ ipi_ready, log
      "[boot-1] ready cpu=..."; only then is the trampoline data
      refilled for the next AP
  Any failure (prepare/online/scheduler/invariant) hits the noreturn
  boot_fatal_cpu(): "[boot-1] FATAL cpu=.. stage=.." + kpanic — the
  pre-BOOT-1 "free idle + continue" degradation is gone, so no
  resource a late AP may use is ever released.  After all discovered
  CPUs: one "[boot-1] complete discovered=N ready=N" (N includes BSP)
```

ICR usage:
- `LAPIC_ICR_HIGH` (0x310): destination APIC ID in bits 24-31 — **write first**
- `LAPIC_ICR_LOW` (0x300): vector + delivery mode + flags — **writing triggers send**
- Poll Delivery Status (bit 12) before sending next IPI

### GDT/IDT/CS/DS restoration
The trampoline GDT has 32-bit CS at selector 0x08. After jumping to the kernel, `ap_entry()` must restore the kernel's descriptor tables before enabling interrupts:

1. `lgdt` → kernel GDT (0x08 = 64-bit CS)
2. `lidt` → kernel IDT (was never set by trampoline)
3. Reload DS/ES/SS = `KERNEL_DS` (trampoline used 0x20 → NULL in kernel GDT)
4. Reload CS = `KERNEL_CS` via `push $0x08; lretq` (trampoline CS=0x18 → NULL)

Without these, any interrupt delivery would raise #GP because the IDT gate references selector 0x08 which is 32-bit CS in the trampoline GDT.

## Atomic operations and spinlocks

`kernel/include/arch/x86_64/cpu.h`:
- `atomic_fetch_add`, `atomic_fetch_sub`, `atomic_inc`, `atomic_read`, `atomic_write`, `atomic_cas`, `atomic_xchg` — all with `lock` prefix

`kernel/include/arch/x86_64/spinlock.h`:
- `spin_lock(lock)`: `lock decq` with `pause`-based spin-wait
- `spin_unlock(lock)`: stores `1` to release
- `spin_trylock(lock)`: uses `xchgq` for non-blocking attempt
- `spin_lock_irqsave(lock)` / `spin_unlock_irqrestore(lock, flags)`: saves RFLAGS via `pushfq` + `cli` before locking, restores IF bit 9 after unlock. Prevents the classic SMP deadlock where an IRQ handler on the same CPU spins forever on a lock held by the interrupted code.

SMP locks in use:
- `Pos.lock` — framebuffer output (color_printk)
- `serial_lock` — COM1 output (serial_printk), prevents interleaved multi-core lines
- `rq_lock` (per-CPU) — per-CPU runqueue rbtree, protects enqueue/dequeue/pick/sched_balance
- `tasklist_lock` — global task list (for waitpid/zombie scanning only)
- `subpage_lock` — COW page pool (pmm.c), protects sub-page allocation/free
- `futex_hash_lock` — per-bucket lock in futex hash table (futex.c)
- `tty_lock` — per-TTY cooked_lock (tty.c), protects input ring buffer
- `pipe_lock` — per-file lock in pipe I/O (file.c)

## IPI infrastructure

Vectors (see `kernel/include/intr/ipi.h`):
- `IPI_VECTOR_TLB = 0x40` — TLB shootdown
- `IPI_VECTOR_RESCHED = 0x41` — reschedule request

Sending (`kernel/intr/apic/ipi.c`):
- `ipi_send(dest_apic_id, vector)`: writes ICR high dword (destination), then low dword (triggers send). Polls Delivery Status (bit 12) before send with timeout.
- `ipi_broadcast(vector, exclude_self)`: iterates `num_cpus` calling `ipi_send()` for each online CPU.

Receiving:
- Assembly stubs (`_intr_stub_tlb`, `_intr_stub_resched`) generated at file scope via `DEFINE_INTR_STUB`
- Registered via `REGISTER_INTR_HANDLER` at runtime in `ipi_init()`
- Dispatch through `generic_intr_dispatch` → `ret_from_intr` → `RESTORE_ALL` → `iretq`
- Handlers: `ipi_tlb_handler` (flush TLB + ACK) and `ipi_resched_handler` (set `need_resched`)

## TLB shootdown

`kernel/memory/tlb.c` — `tlb_shootdown()`:

```
Initiator CPU:
  1. For each other online CPU: set tlb_wanted = 1
  2. ipi_broadcast(IPI_VECTOR_TLB, exclude_self=1)
  3. Local flush_tlb() (reload CR3)
  4. Spin-wait for all targets' tlb_ack counters

Target CPU (ipi_tlb_handler):
  1. if (tlb_wanted) { flush_tlb(); tlb_ack++; tlb_wanted = 0; }
  2. lapic_eoi()
```

Fast path when `num_cpus ≤ 1`: falls through to local `flush_tlb()` only.

Injection points:
- `x86_vmm_map_2m()` — when `pagemap == kernel_map && num_cpus > 1`
- `vmm_init()` — unconditionally (safe: num_cpus still 0 during init)
- `frame_buffer_init()` — unconditionally

## LAPIC timer

`kernel/intr/apic/lapic_timer.c`:

Calibration (`lapic_timer_calibrate()`):
1. Mask timer, set divisor to divide-by-1 (or ÷16 if counter overflow)
2. Load maximum count (0xFFFFFFFF)
3. Wait one PIT tick (10ms) — spin on `jiffies`
4. Read current count → elapsed = 0xFFFFFFFF - count
5. `lapic_timer_hz = elapsed * 100`

Start (`lapic_timer_start(freq)`):
- Sets divisor (from calibration)
- Configures LVT Timer: vector in bits 0-7, periodic mode (bit 17)
- Writes initial count → counter begins decrementing

Per-CPU handler (`lapic_timer_handler`):
- Sets `this_cpu()->need_resched = 1`
- Sends EOI
- Called from `lapic_timer_stub` (assembly) → `ret_from_intr`

BSP keeps PIT (IRQ0) as tick source; APs use LAPIC timer (`ap_entry()` calls `lapic_timer_start(100)`). BSP also starts LAPIC timer after `smp_boot_aps()`.

## EEVDF scheduler with SMP load balancing

**Per-CPU rbtree runqueues** (`percpu_t.run_queue`, sorted by EEVDF deadline) replace the old global task list. Each CPU has its own `rq_lock` spinlock protecting rbtree insert/erase/first operations.

### CPU selection at creation time

`sched_pick_cpu()` — picks the CPU with the lowest `nr_running` at task creation time:
- `spawn_user_task()`: calls `sched_pick_cpu()` → enqueues under target CPU's `rq_lock`
- `do_fork()`: enqueues on current CPU
- BSP idle: `init_task_union.task.cpu = 0`
- AP idle: `create_idle_task(cpu_num)` sets `tsk->cpu = cpu_num`

`sched_notify_remote()` sends an IPI reschedule to the target CPU if a task was placed on a CPU other than the current one.

### Work stealing (sched_balance)

Called by `schedule()` **before** `pick_eevdf()` on the local CPU:

1. Find busiest CPU (max `nr_running`, tiebreak on max `min_vruntime`)
2. Gate: only pull if `src.nr_running > local.nr_running + 1` (oscillation guard)
3. Steal count = `max(1, (src - local) / 2)` — convergence, not overcorrection
4. Steal from **rbtree tail** (largest deadline = least likely to run soon)
5. Double-lock both `rq_lock`s (address-ordered, single IRQ save)
6. Normalize stolen tasks' `vruntime` to target CPU's `min_vruntime`
7. Enqueue on local runqueue

### Per-CPU TSS

Each AP gets its own GDT and dynamically allocated TSS (`percpu.tss_hw = &ap_tss[cpu]`); the BSP keeps `TSS64_Table`. This eliminates the old race where two CPUs would clobber each other's `rsp0`.

## TSC sync

`kernel/include/arch/x86_64/cpu.h`:
- `rdtsc()` — reads full 64-bit TSC
- `rdtscp_serialized()` — CPUID serialisation + RDTSC

`kernel/arch/x86_64/smp/smp.c`:
- AP samples `tsc_boot = rdtsc()` in `ap_entry()` after marking online
- BSP compares: `bsp_tsc = rdtsc()`, `diff = bsp_tsc - ap_tsc`
- Flags `WARP` if `|diff| > 5,000,000` (~2ms at 2.4GHz)
- `IA32_TSC_ADJUST` MSR (0x3B) defined for future runtime adjustment (not yet used)

## Clean-build requirement

The Makefile does NOT track header dependencies. After changing any struct definition (`percpu_t`, `task_t`, `tss_struct`, etc.), a full `make clean && make` is required. Stale `.o` files with mismatched `sizeof()` produce silent ABI mismatches that manifest as cryptic crashes.

## 统一 SMP 启动状态快照契约

> 2026-11-29 闭环（roadmap parked 项「统一 SMP 启动评审 deferred minors」）。设计底账：[`docs/superpowers/specs/2026-11-29-smp-boot-status-failure-snapshot-design.md`](../superpowers/specs/2026-11-29-smp-boot-status-failure-snapshot-design.md)。

### 快照结构

`kernel/include/arch/smp.h` 的 `struct arch_smp_boot_status` 由 `arch_smp_last_status()` 只读暴露。**成功路径与失败路径都完整填充**：

| 字段 | 语义 | 失败路径的取值 |
|------|------|----------------|
| `requested` | 本次请求的 CPU 总数（含 BSP） | 失败瞬间真实请求数，**不是 0** |
| `online` | 已完成**该架构握手契约**并确认上线的 CPU 数（含 BSP） | 失败瞬间真实上线数；**前置校验被拒时为 0**（该请求一个 CPU 都没拉起） |
| `online_mask` | 上述 CPU 的位图（bit i = 逻辑 CPU i 已确认上线） | 失败瞬间真实位图；**前置校验被拒时为 0** |
| `failed_cpu` | 失败的逻辑 CPU ID | 失败核 |
| `failed_stage` | 失败阶段（`SMP_STAGE_*`） | 失败阶段 |
| `arch_rc` | 架构底层错误码（如 PSCI rc 或 `-ETIMEDOUT`） | 底层错误码 |

跨架构一致语义：**`online` = 完成该架构握手契约的 CPU 数（含 BSP）**——x86_64 要求 `online` + `ipi_ready` + `scheduler_ok` 全部满足；aarch64 要求 boot ACK 被 BSP 观测到。

### 失败记录的两段式

失败记录拆成两段，两架构共用同一份实现：

1. **架构层填进度**：在失败发生的当刻，把当时的真实 `requested` / `online` / `online_mask` 写进快照。
2. **公共 helper 写失败三元组**：`arch_smp_status_fail(&st, cpu, stage, arch_rc)` **只写** `failed_cpu` / `failed_stage` / `arch_rc`，**绝不触碰**三个进度字段。

把失败记录收敛到公共 helper 是为了让两架构的失败路径形状一致、语义由构造保证相同；进度字段由架构层填是因为 helper 无从替架构推导当时的真实进度。

**每次尝试都从零重置**：两架构在 `arch_smp_boot_aps()` 入口就把三元组整体复位（x86_64 直接赋 `requested` / `online = 0` / `online_mask = 0`，aarch64 调 `a64_smp_status_progress(cpu_count, 0, 0ULL)`），再按失败点填真实值。这样第二次调用不会继承上一次尝试的进度，两架构在前置校验被拒时都报告 `(cpu_count, 0, 0)`——语义完全对称。

### 自洽性检查

`arch_smp_status_consistent()` 校验快照是否自洽：置位数 == `online`、`online` <= `requested`、置位不越过 `requested` 指定的 CPU 范围。`requested >= 64` 时按 64 位字窗口逐字统计，最后一个字按 `requested` 的余数掩码单独校验。

**刻意不使用 `__builtin_popcountll`**：x86_64 内核 freestanding 且无 `-mpopcnt`，clang 会把 popcount 降级成 `__popcountdi2` libcall，而 compiler-rt 对内核是 opt-in、`runtime/builtins/` 不含 popcount——那是链接期事故。改用逐位清点的 `arch_smp_popcount64()`，对两架构同时 freestanding 安全。

### 读取方与日志

`kernel/core/smp.c` 是快照的唯一读取方：失败分支只读 `failed_cpu` / `failed_stage`；成功分支才校验三个进度字段（不匹配则 `smp_boot_fail(0, SMP_STAGE_INVARIANT, -EIO)`）。**快照字段暴露到 `[boot-1] FATAL` 日志行是独立任务**——该行是 5 个 QEMU 套件共享的行锚定严格正则契约，改动会升级成跨套件变更。

### 宿主验证

`hosttests/cases/test_smp_boot_unified.c` 直接 `#include <arch/smp.h>` 调用上述 inline——测的是生产代码里的**同一份实现**，不是复刻。覆盖：失败记录保留进度字段、进度字段不被失败记录改写、自洽性判据的正反例、popcount helper 的边界值。

---

## SMP 负载均衡实施总结（已完成）

> 负载均衡（`sched_balance()`）的设计与运行语义见上文「EEVDF scheduler with SMP load balancing」。本节记录实现期的加固、AP 启动 bug 修复与变更清单。

### SMP 前置条件（6 项加固）

| 提交 | 说明 |
|------|------|
| `90da765` | PMM alloc_pages/free_pages 全局 spinlock |
| `052f3e6` | Slab kmalloc/kfree 递归 per-CPU spinlock |
| `7b1b52e` | softirq_status 原子操作 + timer_list_lock + AP TIMER_SIRQ |
| `29d129c` | fork_mm_copy flush_tlb() → tlb_shootdown() |
| `40ccd3d` | task_wake 重试模式（t->cpu/on_rq 迁移竞态） |
| `b3465ff` | AP 启动 3 个修复（wrmsr EDX:EAX、CR4 SSE、IST 栈重定向） |

### AP 启动 Bug 修复（验证中发现）

| Bug | 症状 | 修复 |
|-----|------|------|
| wrmsr EDX:EAX 分割 | AP #PF at ret_from_intr (GS base 错误) | trampoline.S 添加 `movq %rax,%rdx; shrq $32,%rdx` |
| CR4_OSFXSR\|OSXMMEXCPT 缺失 | AP 用户任务 #UD on movups/movaps (SSE) | trampoline.S `orl $(CR4_PAE\|CR4_OSFXSR\|CR4_OSXMMEXCPT)` |
| kill_current_user_task IST 栈重定向 | #PF at RIP=0 after task kill | iretq → direct RSP switch + call do_exit |

### 文件变更

| 类别 | 文件 | 说明 |
|------|------|------|
| **修改** | `kernel/sched/task.c` | sched_pick_cpu、sched_notify_remote、sched_balance、task_wake 重试、do_fork/spawn/schedule 集成、idle_task_resume、nr_running |
| **修改** | `kernel/include/percpu/percpu.h` | +`uint32_t nr_running` |
| **修改** | `kernel/memory/slab.c` | per-CPU 递归 slab_lock |
| **修改** | `kernel/memory/pmm.c` | pmm_lock for alloc_pages/free_pages |
| **修改** | `kernel/intr/softirq.c` | lock orq/andq atomic softirq_status |
| **修改** | `kernel/time/timer.c` | timer_lock + do_timer 解锁回调模式 |
| **修改** | `kernel/intr/apic/lapic_timer.c` | AP TIMER_SIRQ + softirq.h include |
| **修改** | `kernel/arch/x86_64/trampoline.S` | wrmsr EDX:EAX + CR4 SSE bits |
| **修改** | `kernel/arch/x86_64/intr/trap.c` | kill_current_user_task RSP switch |
| **新增** | `libc/rbtree/rbtree.c` | rbtree_last、rbtree_prev |
| **新增** | `user/smp_stress.c` | CPU-bound 多进程负载均衡验证 |

**总计: 15+ commits, 12 files, 126/126 systest pass (-smp 2)**
