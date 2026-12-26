# Task system and EEVDF scheduler

**EEVDF (Earliest Eligible Virtual Deadline First) scheduler with per-CPU rbtree runqueues** — Linux 6.6-style O(log n) fair scheduling with SMP work-stealing load balancing. The old O(n) round-robin global-list design has been replaced.

> **Complexity note**: EEVDF is overkill for 2 CPUs / single-digit task counts but was implemented for correctness and future-proofing. See [scheduler-complexity.md](scheduler-complexity.md) for an assessment of which parts are mandatory vs. optional, and when a refactor is worth it.

## How preemption works

1. **PIT hardirq** (`driver/pit.c` — `pit_handler`): fires at 100Hz, increments `jiffies`, sets `this_cpu()->need_resched = 1`
2. **LAPIC timer IRQ** (APs only): fires at 100Hz, sets `this_cpu()->need_resched = 1`
3. **Interrupt return** (`arch/x86_64/intr/entry.S` — `ret_from_intr`): reads `%gs:8` (percpu `need_resched`), calls `schedule()` if set
4. **`schedule()`**: acquires per-CPU `rq_lock` with `spin_lock_irqsave`, runs `update_curr`/`dequeue_task`/zombie reaper/`sched_balance`/`pick_eevdf`/`switch_to`

## Key structures

```c
task_t:
    list_t list;              // linked into global task list (for waitpid/zombie scanning only)
    volatile int64_t state;   // TASK_RUNNING/INTERRUPTIBLE/UNINTERRUPTIBLE/ZOMBIE/STOPPED
    uint64_t flags;           // PF_KTHREAD (bit 0), PF_PROCESS (bit 1), PF_THREAD (bit 2),
                              // PF_LINUX_ABI (bit 3), PF_REAPED (bit 4)
    mm_t *mm;                 // memory descriptor (NULL for pure kthreads)
    thread_t *thread;         // saved context for switch_to
    uint64_t addr_limit;      // 0x00007FFFFFFFFFFF for user, 0xffff800000000000 for kernel
    int64_t pid;              // process ID (atomic counter)
    int64_t signal;           // pending signal mask
    int64_t blocked;          // blocked signal mask (bit N = signal N+1 blocked)
    uint32_t cpu;             // CPU affinity — which CPU owns this task (for SMP)
    uint32_t on_cpu;          // 1 if currently executing on a CPU
    uint32_t on_rq;           // 1 if enqueued in per-CPU rbtree runqueue
    uint32_t in_schedule;     // guard: 1 while schedule() holds rq_lock
    blocker_t blocker;        // BLOCKER_NONE/BLOCKER_WAITPID/etc.
    blocker_data_t blocker_data; // waited_child, waited_pid
    void *fpu_save;           // 512-byte FXSAVE area
    void *stack_alloc_base;   // original malloc ptr (before STACK_SIZE alignment)
    struct files_struct *files; // per-process fd table
    struct task_struct *parent; // parent process
    int64_t exit_code;
    list_t wait_list;         // tasks waiting on this process
    struct sigaction sighand[NSIG]; // signal handlers

    // EEVDF fields
    uint64_t vruntime;        // virtual runtime, advanced 1 per tick while running
    uint64_t deadline;        // vruntime + EEVDF_MIN_SLICE, used as rbtree sort key
    rbtree_node_t rb_node;    // node in per-CPU runqueue rbtree

thread_t:
    uint64_t rsp0;            // TSS.rsp0 — kernel stack base for ring-3→ring-0
    uint64_t rip;             // saved instruction pointer
    uint64_t rsp;             // saved stack pointer (top of stack)
    uint64_t fs;              // FS segment selector
    uint64_t gs;              // GS selector (NOT restored — GS base is per-CPU via MSR)
    uint64_t cr3;             // page table base (physical address)
    uint64_t cr2;             // faulting address from page fault
    uint64_t trap_nr;         // exception/interrupt number
    uint64_t error_code;      // hardware error code

mm_t:
    uint64_t *pml4;           // PML4 physical address for CR3
    uint64_t start_code, end_code;
    uint64_t start_data, end_data;
    uint64_t start_rodata, end_rodata;
    uint64_t start_brk, end_brk;   // heap boundaries
    uint64_t start_stack;          // user stack base (0x800000)
    list_t vma_list;              // sorted by vm_start
    uint64_t mmap_base;           // start search for mmap
```

Tasks embed a 32KB stack via `union task_union { task_t task; char stack[32768]; }`, 32KB-aligned in `.data.init_task`.

## Per-CPU runqueue

Each CPU has a private rbtree runqueue in `percpu_t`:

```
run_queue:    rbtree_root_t — sorted by deadline (earliest deadline = first)
rq_lock:      spinlock_T — protects all rbtree operations on this CPU
nr_running:   uint32_t — count of tasks on runqueue (excluding idle)
```

Access pattern: `spin_lock_irqsave(&percpu_data[cpu].rq_lock)` before any `rbtree_insert`/`rbtree_erase`/`rbtree_first`.

## EEVDF algorithm

### Constants

```c
EEVDF_MIN_SLICE = 10   // time slice = 10 ticks = 100ms
EEVDF_LATENCY   = 40   // eligibility window = 40 ticks = 400ms
```

### Core functions

1. **`update_curr`**: advances `current->vruntime += 1` each tick. If `vruntime >= deadline`, re-enqueues with `deadline = vruntime + EEVDF_MIN_SLICE`.
2. **`cmp_deadline(a, b)`**: rbtree comparator — earlier deadline sorts first.
3. **`enqueue_task(task, rq)`**: sets `deadline = vruntime + EEVDF_MIN_SLICE`, calls `rbtree_insert` into the per-CPU `run_queue`.
4. **`dequeue_task(task, rq)`**: calls `rbtree_erase` from the per-CPU `run_queue`.
5. **`pick_eevdf(rq)`**: returns `rbtree_first` — the task with the earliest deadline. If the first task's `vruntime > min_vruntime + EEVDF_LATENCY`, advances `min_vruntime`.

### Task wakeup boost

When a task wakes from blocking, its `vruntime` is raised to `min_vruntime - EEVDF_LATENCY` (floor at 0) to prevent starvation from accumulated sleep time.

## SMP load balancing

`sched_balance(rq)` — called by `schedule()` on the local CPU **before** `pick_eevdf`:

1. Find the busiest CPU (max `nr_running`, tiebreak on max `min_vruntime`)
2. Gate: only pull if `src.nr_running > local.nr_running + 1` (≥2 task gap — oscillation guard)
3. Steal count = `max(1, (src - local) / 2)` — convergence-based, not overcorrection
4. Steal from the **tail** of the source rbtree (largest deadline = least likely to run soon)
5. Double-lock both `rq_lock`s (address-ordered, single IRQ save)
6. Normalize each stolen task's `vruntime` to `max(vruntime, target.min_vruntime)`
7. Enqueue on local runqueue

**AArch64 pull-only user task migration**: On AArch64 (`pull_aarch64_user_task(dst, src)`), `sched_balance()` pulls at most one `PF_PROCESS` task per call from `src` (only when `src` has >1 runnable task, `(p->allowed_cpus >> dst) & 1`, `on_cpu == 0`, `p->irq_return_migratable == true`, and `!aarch64_vm_task_editing(p)`), without sending an SGI or resetting `src->min_vruntime`. Idle CPUs trigger `sched_idle_balance()` on an 8-tick per-CPU cadence (`aarch64_sched_tick_take_idle_balance()` in `arch_aarch64_idle_step()`).

**CPU selection at creation time**: `sched_pick_cpu()` picks the CPU with the lowest `nr_running`. `sched_notify_remote()` sends an IPI reschedule to the target CPU if a task was placed on a remote idle CPU.

## Task states

| State | Value | Meaning |
|-------|-------|---------|
| `TASK_RUNNING` | `1 << 0` | Runnable or currently executing |
| `TASK_INTERRUPTIBLE` | `1 << 1` | Sleeping, can be woken by signal |
| `TASK_UNINTERRUPTIBLE` | `1 << 2` | Sleeping, cannot be interrupted |
| `TASK_ZOMBIE` | `1 << 3` | Exited, awaiting reaping |
| `TASK_STOPPED` | `1 << 4` | Stopped by signal |

## Context switching

- `get_current_task()`: `RSP & ~(STACK_SIZE - 1)` — masks lower 15 bits to find task base
- `switch_to(prev, next)`: inline asm saves prev RSP → loads next RSP → pushes next->rip → `jmp __switch_to`
- `__switch_to(prev, next)`: updates per-CPU TSS.rsp0 via `this_cpu()->tss`, swaps FS selector (GS base is per-CPU, never touched), switches CR3 if needed
- **Kernel threads** (PF_KTHREAD): `thd->rip` = `kernel_thread_func` which pops pt_regs from stack
- **User processes**: `thd->rip` = `ret_from_intr` (RESTORE_ALL + iretq path)
- **Per-CPU scheduler guard**: `this_cpu()->scheduler_ok` — set by `ap_entry()` / `sched_boot_start()`. Timer ticks before this is set are no-ops.
- **`on_cpu`/`on_rq`/`in_schedule`**: atomic ACQUIRE/RELEASE semantics prevent double-book (one task on two CPUs). See [scheduler-complexity.md](scheduler-complexity.md) for the race analysis.

## Task creation

### spawn_user_task(path, argv)
1. Checks VFS runtime gate via `vfs_bootstrap_active()` — rejects with `-EAGAIN` if VFS bootstrap is still active.
2. Selects candidate CPU via `sched_pick_cpu_mask()` and verifies placement eligibility via `spawn_boot_target_allowed(cpu)` (online and (`scheduler_ok` or BSP creation window open)).
3. Opens ELF via `vfs_lookup(path)`
4. Validates ELF header with `elf_validate()`
5. Allocates `task_union` (32KB-aligned malloc) + `thread_t` + `mm_t` via malloc/calloc
6. Creates fresh PML4 (vmm_alloc_map), copies kernel entries from init PML4 (slots 256-511)
7. Loads ELF segments into new address space via `elf_load()`
8. Maps the user stack at `X86_USER_STACK_BASE` (0x20400000) as **512 × 4 KiB resident leaves** inside one private anonymous RW/NX `VMA_STACK` VMA, with a single unmapped 4 KiB guard page directly below (the VMM still supports 2 MiB pages elsewhere — see [`../memory/memory.md`](../memory/memory.md)「用户栈」)
9. Sets up `pt_regs` on kernel stack: CS=USER_CS, SS/DS/ES=USER_DS, RSP=USER_STACK_TOP, RIP=entry_point, RFLAGS IF=1
10. Sets `thd->rip = ret_from_intr` → first entry through RESTORE_ALL → iretq to ring 3
11. Acquires `task_list_lock -> rq_lock` in strict lock hierarchy and re-verifies placement eligibility and VFS runtime state. On failure: unlocks, rolls back unpublished task memory/mappings, and returns `-EAGAIN`.
12. Atomically inserts into `task_list` (`list_add_to_before`) and enqueues to target runqueue (`enqueue_task`) under both locks, then releases `rq_lock` then `task_list_lock`.
13. Sends IPI reschedule to target CPU if different from current
14. Tracks `/bin/init` globally on first publication, returns PID on success (PID 1 for init), -errno on error.

### sched_fork(arch_frame) — 统一的子任务发布事务

fork 的全部编排收敛到架构中立的 `sched_fork()`（`kernel/sched/fork.c`），
唯一 syscall 入口是 `sys_native_fork()`（`kernel/syscall/sys_native.c`）。

1. **校验与选核**：`arch_fork_validate()` 校验父任务与用户态帧；`arch_fork_pick_cpu()` 选核并填 `allowed_cpus`。
2. **构造子地址空间**：`arch_fork_clone()` 由各架构后端实现，构造完成后经 `publish` 回调交回公共层。
3. **发布**：`sched_alloc_and_publish_task()`（`kernel/sched/kthread.c`）统一分配 PID、建立父子关系、在 `task_list_lock → rq_lock` 内插入任务表并入队运行队列。
4. **三段钩子**：`prepare`（`arch_fork_prepare_child()`：挂 mm/cr3、初始化内核栈与用户返回帧，**用户返回帧的返回值置 0**）→ `commit`（`arch_fork_commit_child()`：在 `task_list_lock` 与目标 `rq_lock` 下提交，**不可失败、不分配、不阻塞**）→ `discard`（`arch_fork_discard_child()`：锁内拒绝发布后撤销 prepare 挂载的架构状态）。

**回滚契约**：子地址空间构造失败、prepare 失败与发布失败三条路径都必须让父进程的映射、引用数、
任务表与运行队列恢复原状——文件表在 prepare 成功之后才挂到子任务上（避免 prepare 失败留下悬空
`files` 指针），discard 路径负责撤销，父进程文件表引用由 `files_unpin()` 归还。

### kernel_thread(fn, arg, flags)
- Creates a synthetic pt_regs with `rbx=fn`, `rdx=arg`, `rip=kernel_thread_func`
- Calls `do_fork()` → child pops regs and calls `fn(arg)` via `kernel_thread_func`

### create_kthread(fn, arg, name)
- Creates a PF_KTHREAD task (no user address space) that runs `fn(arg)`, then calls `do_exit(0)`
- Returns `task_t*` (or NULL on malloc failure) — lower-level than kernel_thread, no synthetic pt_regs needed
- Used for background kernel services (e.g. deferred-free reaper, mutex test threads)

### sched_exec(arch_frame, path, argv, envp) — 统一的地址空间替换

exec 的准备、提交与退休边界收敛到架构中立的 `sched_exec()`（`kernel/sched/exec.c`）。

1. **准备**：`arch_exec_validate()` 校验后，架构后端 `arch_exec_prepare()` 装载新映像（ELF 校验与段映射、用户栈建立、argv/envp 写入并设置入口寄存器），**所有可能失败的动作都在这一步完成**。
2. **提交**：`sched_exec_commit_prepared()` 在 `task_list_lock`（IRQ off）内换根（`arch_exec_commit()`）、更新 `comm` 与 `PF_LINUX_ABI` 标志，然后解锁。
3. **退休**：解锁后 `mm_put(old_mm)` 释放旧地址空间——**旧根切离之后**才回收。

因此并发读取进程状态时，每个快照只对应旧映像或新映像。读取方应使用
`task_mm_get_by_pid()`（见下「mm 引用契约」）：它在 `task_list_lock` 内取 `mm` 引用，锁外使用。
x86_64 的 `PT_INTERP` 路径仍走同一套提交 / 退休边界。

### do_waitpid(pid, user_status, options)

- 匹配与就绪判定是**退出侧与等待侧共用**的 helper（`kernel/sched/wait.c`）：`waitpid_matches()` / `waitpid_is_ready()` / `waitpid_should_unblock()`
- Scans global task list for children of current matching `pid`
- If a child is `TASK_ZOMBIE` without `PF_REAPED`: copies `exit_code` to `user_status`, sets `PF_REAPED`, frees `thread_t*` and `stack_alloc_base`, returns child PID
- If `TASK_ZOMBIE` with `PF_REAPED` already set: returns -ECHILD (already reaped by a prior waiter)
- With `WNOHANG`: returns 0 if no child has exited (does not block)
- Without `WNOHANG`: sets `blocker` to `BLOCKER_WAITPID` and calls `schedule()` — task re-wakes when a child exits (blocker_check_t callback returns true). 等待走 `blocker_wait()` 的**先查后挂 + 双重复查**，消除 lost-wakeup 窗口

### Blocker framework

Tasks register a blocking condition instead of busy-waiting:

- `blocker_t.type`: `BLOCKER_NONE` (not blocked), `BLOCKER_WAITPID` (waiting on child), or device-specific types
- `blocker_t.check`: `blocker_check_t` callback — returns `true` when wake condition met
- `blocker_t.signal_can_wake`: if true, a pending signal breaks the block
- `schedule()` skips blocked tasks whose `check` callback returns `false`
- `blocker_data_t`: per-type payload (`waited_child`, `waited_pid`)
- `blocker_wait(check, type, signal_can_wake)`: installs blocker, marks TASK_INTERRUPTIBLE, calls schedule(). Returns 0 (condition met) or -EINTR (signal woke us)

## Task exit

- `sched_process_exit(status)`（`kernel/sched/exit.c`）：统一的进程退出路径，顺序是**摘除地址空间 → 退休引用 → 收尾 → 发布僵尸 → 接管孤儿**
  - `arch_exit_detach_mm()` 在 `task_list_lock` 内摘除地址空间（架构后端：`kernel/arch/x86_64/sched/exit.c` / `kernel/arch/aarch64/sched/exit.c`）
  - `mm_put(old_mm)` 在锁外退休引用
  - `arch_exit_finish()` 收尾架构状态
  - `task_publish_process_exit()`（`kernel/sched/core.c`）发布僵尸：孤儿改挂 init / idle，`PF_SELF_REAP` 路径就地回收，并向等待的父进程发 SIGCHLD
  - `sched_free_reaped_task()` 释放已回收的任务
- **僵尸可见性**：已摘除地址空间的僵尸**仍可读取身份**（PID / 父进程 / 出生 ID），页表根与任务资源各回收一次
- **等待复用同一套判定**：`waitpid_matches()` / `waitpid_is_ready()` / `waitpid_should_unblock()` 被退出侧与等待侧共用

## Key files

| File | Purpose |
|------|---------|
| `kernel/sched/fair.c` | EEVDF selection and run queue operations |
| `kernel/sched/core.c` | Scheduling, task wakeup and switch completion |
| `kernel/sched/fork.c` | `sched_fork()` — unified child-task publication transaction |
| `kernel/sched/exec.c` | `sched_exec()` — unified address-space replacement (prepare / commit / retire) |
| `kernel/sched/exit.c` | `sched_process_exit()` — unified exit + orphan adoption |
| `kernel/sched/wait.c` | `do_waitpid()` + shared matching / readiness predicates |
| `kernel/sched/task_mm.c` | `task_mm_get_by_pid()` — take the mm reference under the lock, use it outside |
| `kernel/sched/balance.c` | `sched_balance` load balancing |
| `kernel/include/arch/fork.h` | The six `arch_fork_*` backend hooks |
| `kernel/arch/x86_64/smp/smp.c` | `ap_entry()`, `smp_boot_aps()` — AP bringup and idle loop |
| `kernel/arch/x86_64/intr/entry.S` | `ret_from_intr` → need_resched check → schedule() |
| `kernel/include/sched/task.h` | `task_t` definition with EEVDF fields |
| `kernel/include/percpu/percpu.h` | `percpu_t` with `run_queue`, `rq_lock`, `nr_running` |

## Known pitfalls

1. **`~32768` ≠ `~(STACK_SIZE - 1)`**. Always use `~(STACK_SIZE - 1)` or `-STACK_SIZE` to clear all 15 low bits of RSP.
2. **`memcpy(dest, src, size)`** — first arg is destination. Copy pt_regs TO the new task stack.
3. **TSS.rsp0** must point to the current task's kernel stack (base of task_union + STACK_SIZE), set by `__switch_to`. Not a fixed exception stack.
4. **__switch_to** sets TSS.rsp0 to `next->thread->rsp0`, enabling ring-3 interrupts to land on the correct kernel stack.
5. **GS must never be reloaded from a selector** — `kernel_thread_func` and `__switch_to` skip GS. Loading a selector clobbers the per-CPU MSR base.
6. **on_cpu/on_rq access must use atomic ACQUIRE/RELEASE** — non-atomic access causes lost-update races across CPUs. The double-book bug (one task on two CPUs) was a 4-layer fix around this.
7. **After layout changes**: run the corresponding layout checks.

## Related

- [docs/sched/scheduler-complexity.md](scheduler-complexity.md) — 复杂度评估、风险地图、重构触发条件
- [docs/smp/smp.md](../smp/smp.md) — SMP bringup, IPI, percpu, load balancing details
- [docs/signal/signal.md](../signal/signal.md) — 信号投递机制（与调度器在 ret_from_intr 交汇）
