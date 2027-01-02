# OS01 `rt_sigaction` Modern Signal Semantics Design Specification

**Date**: 2027-01-02  
**Status**: Revised (Addressing Review Findings)  
**Roadmap Item**: `docs/roadmap.md` → P5 ABI 扩展/兼容性 → `rt_sigaction`  
**Architectures**: `x86_64-clang` and `aarch64-clang` (dual-architecture parity)

---

## 1. Background & Problem Statement

OS01's existing signal subsystem provides the structural carrier for `sigaction` (`sa_handler`, `sa_flags`, `sa_restorer`, `sa_mask`), dual-architecture FPU-preserving signal frames (`720 B` on `x86_64`, `816 B` on `aarch64`), POSIX job control (`SIGSTOP`/`SIGTSTP`/`SIGCONT`), and interval timers. However, as recorded in `docs/roadmap.md` and `docs/syscall/syscall.md`, all three modern POSIX/Linux `rt_sigaction` semantics remain unimplemented (0/3):

1. **No native `SYS_sigaction` or `SYS_sigqueue`**:
   - The kernel only has `SYS_signal` (39); `compat_sys_rt_sigaction` validates `args[3] == 8` and rewrites `ctx->nr = SYS_signal`.
   - There is no syscall to enqueue a signal with a `union sigval` payload (`sigqueue` / `rt_sigqueueinfo`).
2. **Zero `SA_RESTART` consumption**:
   - `SA_RESTART` (`0x10000000`) is defined in `libc/include/signal.h`, stored in `sighand[sig].sa_flags`, and never read anywhere in `kernel/`.
   - Blocking syscalls (`read`, `write`, `waitpid`, `accept`, etc.) always return `-EINTR` when interrupted by a signal handler, even when `SA_RESTART` is set, or after `SIGSTOP`/`SIGCONT`.
3. **No `SA_SIGINFO` / `siginfo_t` / `si_value` delivery**:
   - `siginfo_t` and `union sigval` do not exist in `kernel/include/uapi/` or `libc/include/signal.h`.
   - `struct sigaction` lacks `sa_sigaction`.
   - Signal delivery only passes `sig` in `rdi` (`x86_64`) / `x0` (`aarch64`); it never constructs a `siginfo_t` on the user stack or populates `rsi`/`rdx` (`x1`/`x2`).
4. **No Real-Time Signals (`NSIG == 32`)**:
   - `NSIG` is 32 (signals `1..31`), with no `SIGRTMIN`..`SIGRTMAX`.
   - `task_t.signal` uses 1-indexed bits (`1ULL << sig`), which cannot represent signal 64 without undefined behavior (`1ULL << 64`), and diverges from 0-indexed `task_t.blocked` (`1ULL << (sig - 1)`).
   - No per-task signal queue exists, so multiple deliveries of real-time signals cannot be queued in FIFO order with per-instance `siginfo_t` payloads.

### Non-Goals
- `sigaltstack(2)` / `SA_ONSTACK` (separate future feature).
- Full `ucontext_t` / `mcontext_t` inspection and modification inside `SA_SIGINFO` handlers (third handler argument `ucontext` is passed as `NULL`; `sigreturn` continues to restore the full GPR + FPU `sigframe`).
- `sigwaitinfo(2)` / `sigtimedwait(2)` / `signalfd(2)` (can layer cleanly on top of the per-task `sigq` introduced here in a future task).
- `SA_NOCLDWAIT` auto-reaping (orthogonal to `rt_sigaction` core semantics; `SA_NOCLDSTOP` is already supported).

---

## 2. ABI & Data Structure Design

### 2.1 Signal Numbering & Unified 0-Indexed Bitmasks

Both kernel (`kernel/include/uapi/time.h`) and userspace (`libc/include/signal.h`) expand to full 64-signal coverage:

- `NSIG = 65` (valid signals `1..64`; signal `0` remains the null/existence-check signal).
- Kernel real-time range: `SIGRTMIN_KERNEL = 32`, `SIGRTMAX_KERNEL = 64`.
- Userspace POSIX macros in `<signal.h>`:
  - `#define SIGRTMIN 34` (reserves 32–33 for future pthread/runtime internal use, matching Linux/musl/glibc; kernel accepts all `32..64`)
  - `#define SIGRTMAX 64`
  - `#define SIGQUEUE_MAX 32` (and `_POSIX_SIGQUEUE_MAX 32`)
- **Unified 0-indexed bit representation**:
  - Introduce `#define SIG_BIT(sig) (1ULL << ((unsigned)((sig) - 1)))` in `kernel/include/sched/signal.h`.
  - Both `task_t.signal` (`uint64_t`) and `task_t.blocked` (`uint64_t`) use **0-indexed** bits (`bit 0` = `SIGHUP (1)`, `bit 63` = `SIGRTMAX (64)`).
  - `task_t.kq_sig_interest` is migrated to the exact same 0-indexed `SIG_BIT(sig)` convention so `kqueue` `EVFILT_SIGNAL` and `kevent()` wakeup stay in lockstep with `task->signal`.
  - Eliminates the historical `<< 1` mismatch between `signal` and `blocked`, eliminates `1ULL << 64` UB, and aligns `/proc/<pid>/status` `SigPnd` with Linux's 0-indexed convention (matching `SigBlk`, `SigIgn`, `SigCgt`).
  - `signal_deliverable_bits(task)` simplifies to:
    ```c
    uint64_t pending = __atomic_load_n(&task->signal, __ATOMIC_ACQUIRE);
    uint64_t unblocked = ~((uint64_t)task->blocked) | SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP);
    return pending & unblocked;
    ```
  - Lowest-numbered deliverable signal is `__builtin_ctzll(deliverable) + 1` (ensuring POSIX lowest-number-first priority across both standard and real-time signals, with `SIGKILL` still checked first).
- **Complete 0-indexed `SIG_BIT` & `NSIG=65` Migration Inventory**:
  - Kernel scheduler & signals: `kernel/include/sched/signal.h`, `kernel/sched/signal.c`, `kernel/sched/core.c` (including `kq_sig_interest` `SIGCHLD` checks at lines 410–411, 440–441), `kernel/sched/thread.c`, `kernel/sched/kthread.c`.
  - Arch & exec paths: `kernel/arch/x86_64/intr/context_return.c` (line 32), `kernel/arch/x86_64/intr/trap.c`, `kernel/arch/x86_64/sched/exec.c` (line 303 + `sigq`/`sigq_lock` init), `kernel/arch/aarch64/intr/signal.c`, `kernel/arch/aarch64/intr/syscall.c`, `kernel/arch/aarch64/cpu/user_task.c` (line 441 + `sigq`/`sigq_lock` init).
  - Subsystems: `kernel/fs/kqueue.c` (`EVFILT_SIGNAL` & `kq_sig_interest` at lines 585, 683, 869, 956), `kernel/time/itimer.c`, `kernel/sync/futex.c` (line 158), `kernel/sync/mutex.c` (lines 40, 51), `kernel/fs/procfs_snap.c`.
  - Kernel selftests: `kernel/selftest/test_aarch64_user_runtime.c` (line 250), `kernel/selftest/test_pgrp_signal.c` (lines 22, 99, 121, 140, 159), `kernel/selftest/test_tty_vintr.c` (line 29).
  - Hosttests & mocks:
    - `NSIG` 32 → 65 in `hosttests/mock/blocker_runtime.h` (line 84), `hosttests/mock/procfs_test_runtime.h` (line 88), `hosttests/mock/switch_complete_test_runtime.h` (line 77).
    - 0-indexed `task->signal` updates in `hosttests/mock/gfx_test_runtime.h` (line 122), `hosttests/mock/switch_complete_test_runtime.h` (lines 225–226), `hosttests/cases/test_arch_signal_delivery.c`, `hosttests/cases/test_aarch64_signal_delivery.c`, `hosttests/cases/test_accounting_suite.c`, `hosttests/cases/test_blocker_signal_suite.c`, `hosttests/cases/test_poll_suite.c` (lines 1112, 2449), `hosttests/cases/test_sync_primitives_suite.c` (lines 258, 276, 324), and `hosttests/cases/test_procfs_suite.c` (lines 515, 545: `SigPnd` 0-indexed hex mask for `SIGINT` = `0000000000000002`, matching `SIG_BIT(2)`).

### 2.2 `union sigval`, `siginfo_t`, and `struct sigaction`

Defined identically in `kernel/include/uapi/time.h` (kernel UAPI) and `libc/include/signal.h` (userspace; `libc/include/signal.h` adds `#include <sys/types.h>` so `pid_t` is self-contained for `sigqueue()`):

```c
union sigval {
    int   sival_int;
    void *sival_ptr;
};

#define SI_USER    0
#define SI_KERNEL  0x80
#define SI_QUEUE   (-1)
#define SI_TIMER   (-2)
#define SI_TKILL   (-6)

typedef struct siginfo {
    int si_signo;
    int si_errno;
    int si_code;
    int _pad0;
    union {
        int _pad[28];
        struct {
            int32_t      si_pid;
            uint32_t     si_uid;
            union sigval si_value;
        } _rt;
        struct {
            void        *si_addr;
        } _sigfault;
        struct {
            int32_t      si_pid;
            uint32_t     si_uid;
            int32_t      si_status;
        } _sigchld;
    } _sifields;
} siginfo_t;

#define si_pid    _sifields._rt.si_pid
#define si_uid    _sifields._rt.si_uid
#define si_value  _sifields._rt.si_value
#define si_int    _sifields._rt.si_value.sival_int
#define si_ptr    _sifields._rt.si_value.sival_ptr
#define si_addr   _sifields._sigfault.si_addr
#define si_status _sifields._sigchld.si_status
```

Compile-time ABI assertions (`_Static_assert`):
- `sizeof(union sigval) == 8`
- `sizeof(siginfo_t) == 128`
- `offsetof(siginfo_t, si_signo) == 0`
- `offsetof(siginfo_t, si_errno) == 4`
- `offsetof(siginfo_t, si_code) == 8`
- `offsetof(siginfo_t, _sifields._rt.si_pid) == 16`
- `offsetof(siginfo_t, _sifields._rt.si_uid) == 20`
- `offsetof(siginfo_t, _sifields._rt.si_value) == 24`

These offsets match Linux `x86_64` and `aarch64` `siginfo_t` verbatim, so both native OS01 binaries and `PF_LINUX_ABI` binaries share one layout without translation.

`struct sigaction` uses a C11/C++11 anonymous union to preserve exact 32-byte binary compatibility:

```c
#define SA_NOCLDSTOP  1
#define SA_NOCLDWAIT  2
#define SA_SIGINFO    4
#define SA_RESTORER   0x04000000
#define SA_RESTART    0x10000000
#define SA_NODEFER    0x40000000
#define SA_RESETHAND  0x80000000

struct sigaction {
    union {
        void (*sa_handler)(int);
        void (*sa_sigaction)(int, siginfo_t *, void *);
    };
    uint64_t   sa_flags;
    void     (*sa_restorer)(void);
    uint64_t   sa_mask; /* sigset_t in libc */
};
```

`_Static_assert(sizeof(struct sigaction) == 32)` and field offsets (`0`, `8`, `16`, `24`) remain unchanged.

### 2.3 Native & Compat Syscalls

1. **`SYS_sigaction` = 104** (`kernel/include/uapi/syscall.h` & `libc/include/sys/syscall.h`):
   - Signature: `sigaction(int signum, const struct sigaction *act, struct sigaction *oldact, size_t sigsetsize)`.
   - Validates `sigsetsize == sizeof(uint64_t)` (8); returns `-EINVAL` otherwise.
   - Rejects `signum < 1 || signum >= NSIG` with `-EINVAL`.
   - Rejects installing a non-NULL `act` for `SIGKILL` or `SIGSTOP` with `-EINVAL` (POSIX conformance; querying `oldact` with `act == NULL` succeeds).
   - Validates user pointers and copies `oldact` / `act` via `copy_to_user_ft` / `copy_from_user_ft`.
   - Rejects `act->sa_handler` / `act->sa_restorer` `>= current->addr_limit` with `-EINVAL`.
   - **Backward compatibility**: `SYS_signal` (39) calls the shared `do_sigaction(signum, act, oldact, /*strict_unmaskable=*/false)` helper (skipping `sigsetsize` check and preserving legacy `SYS_signal` behavior on `SIGKILL`/`SIGSTOP`), while `SYS_sigaction` passes `strict_unmaskable=true`.
   - **`compat_sys_rt_sigaction`**: in `kernel/syscall/compat/table_x86_64.c`, update `[13]` to `COMPAT_ADAPTER`; in `kernel/syscall/compat/dispatch.c`, `case 13:` calls `compat_sys_rt_sigaction`, which validates `args[3] == 8` and dispatches directly to `sys_native_sigaction`.
   - **`libc` `sigaction()`** (`libc/signal/sigaction.c`): unconditionally sets `local_act.sa_restorer = sigreturn_trampoline` and `local_act.sa_flags |= SA_RESTORER` when `act != NULL`, then invokes `syscall6(SYS_sigaction, signum, act ? &local_act : NULL, oldact, sizeof(sigset_t), 0, 0)`. The kernel continues to enforce `if (!restorer)` unconditionally regardless of `SA_RESTORER`.
2. **`SYS_sigqueue` = 105**:
   - Signature: `sigqueue(pid_t pid, int sig, uint64_t sigval_raw)`.
   - Rejects `pid <= 0` with `-EINVAL` (POSIX `sigqueue` targets a single process), `sig < 0 || sig >= NSIG` with `-EINVAL`.
   - `sig == 0`: performs existence/permission check (`-ESRCH` / `-EPERM` for kthreads) and returns `0`.
   - Constructs kernel `signal_info_t`: `si_code = SI_QUEUE`, `si_pid = (int32_t)current->tgid`, `si_uid = 0`, `si_value = sigval_raw`.
   - Enqueues via `task_send_signal_info(pid, sig, &info)`; returns `-EAGAIN` if the target's real-time signal queue is full (`OS01_SIGQUEUE_MAX`).
   - **`compat_sys_rt_sigqueueinfo` (Linux x86_64 nr 129)**:
     - Add `[129] = COMPAT_ADAPTER` in `kernel/syscall/compat/table_x86_64.c`.
     - Declare `compat_sys_rt_sigqueueinfo` in `kernel/syscall/compat/internal.h` and wire `case 129:` in `kernel/syscall/compat/dispatch.c`.
     - Copies `siginfo_t` from `args[2]` via `copy_from_user_ft`, rejects forged `si_code >= 0` or `si_code == SI_TKILL` when `pid != current->tgid` with `-EPERM`, and forwards to `task_send_signal_info()`.
   - **`libc` `sigqueue(pid_t pid, int sig, const union sigval value)`** (`libc/signal/sigqueue.c`, wired into `libc/Makefile`, declared in `libc/include/signal.h`, and registered in `API_GROUP_HEADERS["signal.h"]` in `scripts/audit_libc_api.py`): calls `syscall6(SYS_sigqueue, (uint64_t)pid, (uint64_t)sig, (uint64_t)(uintptr_t)value.sival_ptr, 0, 0, 0)`.
3. **`SYS_sigaction` and `SYS_sigqueue` in `kernel/syscall/dispatch.c`**:
   - Placed inside `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE` so both `x86_64` and `aarch64` userspace kernels serve them while preserving the frozen 15-entry AArch64 selftest subset contract.
   - `syscall_table` size updated from `SYS_clock_settime + 1` to `SYS_sigqueue + 1`.
   - `os01_pledge`: `SYS_sigaction` and `SYS_sigqueue` are allowed under `OS01_PLEDGE_STDIO` (same as `SYS_signal` and `SYS_kill`).

---

## 3. Per-Task Signal Queue & Delivery State Machine

### 3.1 `task_t` Layout & Lock Order

In `kernel/include/sched/task.h`:
- `sighand[NSIG]` expands from `32` to `65` entries (`+1056 B = +0x420 B`).
- `OS01_TASK_PF_ENTRY_CR2` in `kernel/include/arch/context.h` is updated from `0x650` to `0xa70` (enforced at compile time by `_Static_assert` in `kernel/arch/x86_64/intr/trap.c`).
- Append at the tail of `task_t`:
  ```c
  #define OS01_SIGQUEUE_MAX 32

  typedef struct sigqueue_entry {
      uint8_t  used;
      uint8_t  sig;       /* 1..64 */
      int16_t  si_code;
      int32_t  si_pid;
      uint32_t si_uid;
      uint32_t seq;       /* monotonic FIFO sequence */
      uint64_t si_value;  /* union sigval raw 64-bit payload */
  } sigqueue_entry_t;     /* 24 bytes */
  ```
  Fields appended to `task_t`:
  - `spinlock_T sigq_lock;` (leaf lock — never acquires another lock, never allocates, never logs)
  - `uint32_t sigq_seq;`
  - `sigqueue_entry_t sigq[OS01_SIGQUEUE_MAX];` (768 B inline, zero dynamic allocation in atomic/IRQ context)
  - `bool syscall_restart_pending;`
  - `uint64_t syscall_restart_nr;` (`x86_64`: original `regs->rax`)
  - `uint64_t syscall_restart_arg0;` (`aarch64`: original `regs->x0`)
- Total `task_t` size stays ~5 KiB out of `STACK_SIZE` (32 KiB), leaving ~27 KiB of kernel stack.
- **Lock order**: `timer_lock -> task_list_lock -> tg->lock -> sigq_lock` (and `sigq_lock` is strictly a leaf lock — it never nests `rq_lock`, `tg->lock`, or `task_list_lock`). `CONFIG_KERNEL_LOCKDEP=1` validates this at runtime.

### 3.2 Posting Semantics (`sched_signal_post_info_locked`)

- Existing `sched_signal_post_locked(target, sig)` becomes a thin wrapper calling `sched_signal_post_info_locked(target, sig, NULL)` (which synthesizes `SI_USER` / `SI_KERNEL` on delivery).
- **Atomicity invariant**: All mutations that pair `target->sigq[]` updates with `target->signal` bit updates (enqueue, drain-and-clear, stop-mask clear, handler commit) MUST execute both the `sigq` update and the `__atomic_fetch_or` / `__atomic_fetch_and` on `target->signal` **inside the same `target->sigq_lock` critical section**. This prevents a concurrent `sigqueue()` from inserting a new entry and setting `SIG_BIT(sig)` only for a concurrent non-locked drain to wipe it out.
- For **real-time signals (`sig >= 32 && sig <= 64`)**:
  - Acquire `target->sigq_lock`.
  - Allocate a free slot in `target->sigq[OS01_SIGQUEUE_MAX]`.
  - If no free slot exists:
    - If `info && info->si_code == SI_QUEUE` (i.e. `sigqueue()`): unlock and return `-EAGAIN`.
    - If `kill()` (non-queued fallback): still set `SIG_BIT(sig)` in `target->signal`, unlock, and return `0` so `kill()` never silently drops a signal on queue exhaustion.
  - Populate entry with `used = 1`, `sig`, `si_code`, `si_pid`, `si_uid`, `si_value`, `seq = ++target->sigq_seq`.
  - Set `SIG_BIT(sig)` in `target->signal` (`__atomic_fetch_or`).
  - Release `target->sigq_lock`.
  - Wake target if `TASK_INTERRUPTIBLE`.
- For **standard signals (`1 <= sig <= 31`)**:
  - Acquire `target->sigq_lock`:
    - Coalescing semantics: if `info` is provided and no `sigq` entry currently exists for `sig`, store one entry in a free slot (if available) so `SA_SIGINFO` handlers receive `si_pid`/`si_code`/`si_value`; if an entry already exists for `sig`, do not enqueue a duplicate.
    - Handle `SIGCONT` / stop-signal mutual clearing (`SIGNAL_STOP_MASK` / `SIG_BIT(SIGCONT)`) by draining matching `sigq` entries and clearing the corresponding `task->signal` bits atomically inside this same `sigq_lock` section.
    - Set `SIG_BIT(sig)` in `target->signal` (`__atomic_fetch_or`).
  - Release `target->sigq_lock`.
  - Perform existing `SIGCONT`/`SIGSTOP`/`SIGKILL`/wake logic.

### 3.3 Dequeue & Commit Semantics (`signal_dequeue_action` / `signal_commit_handler`)

- `struct signal_delivery_action` stores a compact 24-byte `siginfo` metadata block (`int16_t si_code; int32_t si_pid; uint32_t si_uid; uint64_t si_value; int8_t sigq_slot; uint32_t sigq_seq; uint64_t sa_flags;`) and expands it into the 128-byte `siginfo_t` directly on the heap-allocated staging buffer in `arch_do_signal_delivery()`. This keeps stack frames well under `-Wframe-larger-than=512` on both architectures.
- **Priority**: `SIGKILL` first → cooperative group stop → lowest-numbered deliverable signal (`__builtin_ctzll(deliverable) + 1`, so `1..31` before `32..64`, and `SIGRTMIN` before `SIGRTMAX`).
- **FIFO within same RT signal**: under `task->sigq_lock`, select the `used` entry with `entry.sig == sig` and minimum `(int32_t)(entry.seq - best_seq) < 0` (wrap-safe sequence comparison).
- **Default action for RT signals (`32..64`)**: POSIX specifies `SIG_DFL` for real-time signals is **terminate** (falls through to `SIGNAL_ACTION_TERMINATE`).
- **Atomic drain-and-clear for non-handler consumption**: Introduce helper `signal_drain_and_clear_mask(task, uint64_t mask)` that acquires `task->sigq_lock`, marks `used = 0` for all `sigq` entries with `SIG_BIT(entry.sig) & mask`, clears `mask` in `task->signal` via `__atomic_fetch_and(&task->signal, ~mask, __ATOMIC_ACQ_REL)`, and releases `task->sigq_lock`. Use this helper in:
  - `signal_clear_ignored()`
  - `signal_dequeue_action()` for `SIG_IGN`, default-ignored `SIG_DFL`, `SIGNAL_ACTION_TERMINATE`, `SIGNAL_ACTION_NO_RESTORER`, `SIGKILL`, and `SIGSTOP`/`SIGCONT` mask clears
  - `sched_signal_post_info_locked()` for `SIGCONT` / stop-signal mutual clears.
- **`signal_commit_handler(task, &act)`**:
  - Under `task->sigq_lock`:
    - If `act->sigq_slot >= 0` and slot matches `used && sig == act->sig && seq == act->sigq_seq`, mark `used = 0`.
    - Scan `task->sigq` for any remaining `used` entry with `entry.sig == act->sig`.
    - If **none** remain, clear `SIG_BIT(act->sig)` in `task->signal`. If more remain, keep `SIG_BIT(act->sig)` set for the next delivery pass.
  - Update `task->blocked`:
    - `uint64_t add_mask = act->sa_mask;`
    - If `!(act->sa_flags & SA_NODEFER)`: `add_mask |= SIG_BIT(act->sig);`
    - `add_mask &= ~(SIG_BIT(SIGKILL) | SIG_BIT(SIGSTOP));`
    - `task->blocked |= add_mask;`
  - If `act->sa_flags & SA_RESETHAND`:
    - Reset `task->sighand[act->sig].sa_handler = SIG_DFL;`, `sa_flags = 0;`, `sa_mask = 0;`, `sa_restorer = NULL;`.
- **Lifecycle**:
  - Task creation / `fork()` (`kernel/sched/kthread.c`, `kernel/arch/x86_64/sched/exec.c`, and `kernel/arch/aarch64/cpu/user_task.c`): zero child's `signal`, `sigq`, `sigq_seq`, `syscall_restart_pending`, and initialize `sigq_lock` (`spin_init(&tsk->sigq_lock)`).
  - `execve()`: `signal_reset_exec()` resets caught handlers to `SIG_DFL` while preserving `SIG_IGN`, and clears `syscall_restart_pending = false`.

---

## 4. `SA_RESTART` Syscall Restart Design (Dual-Arch)

### 4.1 Restartable Syscall Classification

Shared helper `bool syscall_is_restartable(uint64_t nr, const syscall_ctx_t *ctx)`:

- **Restartable (`true`)**:
  - `SYS_read`, `SYS_write`, `SYS_readv`, `SYS_writev`
  - `SYS_waitpid`, `SYS_wait4`
  - `SYS_accept`, `SYS_recvfrom`, `SYS_sendto`, `SYS_recvmsg`, `SYS_sendmsg`
  - `SYS_fcntl` (blocking `F_SETLKW`)
  - `SYS_ioctl`
  - `SYS_futex`: only when `ctx->args[1] == FUTEX_WAIT && ctx->args[3] == 0` (untimed native `FUTEX_WAIT`; `compat_sys_futex` already translates Linux `FUTEX_WAIT | FUTEX_PRIVATE_FLAG` to native `FUTEX_WAIT` before invoking `SYS_futex`).
- **Non-restartable (`false`)**:
  - `SYS_nanosleep`, `SYS_poll`, `SYS_ppoll`, `SYS_select`, `SYS_pselect6`, `SYS_kevent`, `FUTEX_WAIT_TIMEOUT` / timed `SYS_futex`, and all other syscalls.

### 4.2 Dual-Arch Frame Rewind Contract

1. **x86_64 (`do_system_call` in `kernel/arch/x86_64/intr/trap.c`)**:
   - Capture `uint64_t orig_rax = regs->rax;` before dispatch (preserves Linux syscall nr for `PF_LINUX_ABI` binaries and native nr for OS01 binaries).
   - After dispatch, if `!syscall_ctx.suppress_writeback && result == -EINTR && syscall_is_restartable(syscall_ctx.nr, &syscall_ctx)`:
     - `current->syscall_restart_pending = true;`
     - `current->syscall_restart_nr = orig_rax;`
   - Call `context_run_return_work(regs, CONTEXT_RETURN_SIGNAL_ONLY);`
   - Clear `current->syscall_restart_pending = false;`
   - Inside `arch_do_signal_delivery(regs)`:
     - If `SIGNAL_ACTION_HANDLE` and `current->syscall_restart_pending && (act.sa_flags & SA_RESTART)`:
       - Write `frame->rax = current->syscall_restart_nr;` and `frame->rip = regs->rip - 2;` (both `int $0x80` = `CD 80` and `syscall` = `0F 05` are 2 bytes; `syscall_entry` exits via `iretq`, and `rdi/rsi/rdx/r10/r8/r9` are preserved across syscall execution).
       - Clear `current->syscall_restart_pending = false;` after `copy_to_user_ft` succeeds.
     - If `saw_stop && act.kind == SIGNAL_ACTION_NONE && current->syscall_restart_pending`:
       - Rewind `regs->rax = current->syscall_restart_nr; regs->rip -= 2; current->syscall_restart_pending = false;` directly so `SIGSTOP`/`SIGCONT` transparently restarts the syscall.

2. **AArch64 (`aarch64_user_syscall` in `kernel/arch/aarch64/intr/syscall.c` & `arch_do_signal_delivery` in `kernel/arch/aarch64/intr/signal.c`)**:
   - Capture `uint64_t orig_x0 = regs->x0;` before dispatch (`x8` holds the syscall nr and is never overwritten).
   - After dispatch, if `!ctx.suppress_writeback && ret == -EINTR && syscall_is_restartable(ctx.nr, &ctx)`:
     - `cur->syscall_restart_pending = true;`
     - `cur->syscall_restart_arg0 = orig_x0;`
   - Call `context_run_return_work(regs, CONTEXT_RETURN_SIGNAL_ONLY);`
   - Clear `cur->syscall_restart_pending = false;`
   - Inside `arch_do_signal_delivery(regs)`:
     - If `SIGNAL_ACTION_HANDLE` and `cur->syscall_restart_pending && (act.sa_flags & SA_RESTART)`:
       - Write `frame->regs.x0 = cur->syscall_restart_arg0;` and `frame->regs.elr_el1 = regs->elr_el1 - 4;` (`svc #0` is 4 bytes; `x1..x5` and `x8` are preserved).
       - Clear `cur->syscall_restart_pending = false;` after `copy_to_user_ft` succeeds.
     - If `saw_stop && act.kind == SIGNAL_ACTION_NONE && cur->syscall_restart_pending`:
       - Rewind `regs->x0 = cur->syscall_restart_arg0; regs->elr_el1 -= 4; cur->syscall_restart_pending = false;` directly.

---

## 5. User Stack Layout for `SA_SIGINFO`

Both architectures preserve their existing `sigframe` layout and `sigreturn` ABI **without modification**:

### 5.1 x86_64 Stack Layout
- Without `SA_SIGINFO` (unchanged):
  - `new_rsp` (`% 16 == 8`): `[8 B trampoline addr]`
  - `new_rsp + 8` (`% 16 == 0`): `[720 B struct sigframe]`
- With `SA_SIGINFO`:
  - `total = 8 + sizeof(struct sigframe) + sizeof(siginfo_t)` = `8 + 720 + 128 = 856 B`
  - `new_rsp = ((regs->rsp - total - 8) & ~15UL) + 8` (`% 16 == 8`)
  - `new_rsp + 8` (`% 16 == 0`): `[720 B struct sigframe]`
  - `new_rsp + 728` (`% 16 == 0`): `[128 B siginfo_t]`
  - Registers on handler entry: `rdi = sig`, `rsi = new_rsp + 728`, `rdx = 0`.
  - On handler `ret`, `%rsp` pops the 8 B trampoline and points to `new_rsp + 8` (`struct sigframe`), so `sigreturn_trampoline` and `arch_syscall_sigreturn` work identically.

### 5.2 AArch64 Stack Layout
- Without `SA_SIGINFO` (unchanged):
  - `new_sp` (`% 16 == 0`): `[816 B struct aarch64_sigframe]`
- With `SA_SIGINFO`:
  - `total = sizeof(struct aarch64_sigframe) + sizeof(siginfo_t)` = `816 + 128 = 944 B`
  - `new_sp = (regs->sp_el0 - total) & ~0xfULL` (`% 16 == 0`)
  - `new_sp` (`% 16 == 0`): `[816 B struct aarch64_sigframe]`
  - `new_sp + 816` (`% 16 == 0`): `[128 B siginfo_t]`
  - Registers on handler entry: `x0 = sig`, `x1 = new_sp + 816`, `x2 = 0`, `x30 = act.restorer`.
  - On handler `ret`, `sp_el0` is still `new_sp` (`struct aarch64_sigframe`), so `sigreturn_trampoline` and `arch_syscall_sigreturn` work identically.

---

## 6. Verification & Acceptance Criteria

1. **Libc API & Catalog Gates**:
   - `python3 scripts/audit_libc_api.py --audit` → `[audit] OK` (registering `sigqueue` in `API_GROUP_HEADERS["signal.h"]` and self-contained `<signal.h>` with `<sys/types.h>`).
   - `make PROFILE=x86_64-clang check-test-catalog` → clean.
2. **Host Tests (`test-host`)**:
   - Existing `test_arch_signal_delivery`, `test_aarch64_signal_delivery`, `test_blocker_signal_suite`, `test_procfs_suite`, `test_poll_suite`, `test_sync_primitives_suite`, `test_waitpid`, `test_thread_group`, `test_accounting_suite` all pass after 0-indexed `SIG_BIT` + `NSIG=65` migration (including `blocker_runtime.h`, `procfs_test_runtime.h`, `switch_complete_test_runtime.h`).
   - New host test coverage for:
     - `SA_RESTART` frame rewind on both `x86_64` (`rip -= 2`, `rax = orig_nr`) and `aarch64` (`elr_el1 -= 4`, `x0 = orig_x0`), non-restart when `SA_RESTART` unset, and stop/continue restart.
     - `SA_SIGINFO` stack placement + `rsi`/`rdx` (`x1`/`x2`) + `siginfo_t` field verification (`si_signo`, `si_code`, `si_pid`, `si_value.sival_int`/`sival_ptr`).
     - `SA_NODEFER` and `SA_RESETHAND`.
     - Real-time signals (`SIGRTMIN`..`SIGRTMAX`): FIFO queueing of multiple instances of the same RT signal, lowest-numbered RT signal priority, `OS01_SIGQUEUE_MAX` overflow returning `-EAGAIN`, standard signal coalescing, and queue cleanup on `SIG_IGN`/fatal.
3. **Dual-Arch Kernel + UEFI + `KERNEL_LOCKDEP=1` Builds**:
   - `x86_64-clang`: `lib`, `kernel.bin` (`KERNEL_LOCKDEP=0` and `KERNEL_LOCKDEP=1`), `validate-uefi`, `OS01_SYSTEST=1` `systest`.
   - `aarch64-clang`: `lib`, `aarch64-uefi-kernel` (`qemu-virt`, `rpi5`, `opi6plus` / `KERNEL_LOCKDEP=1`), `BOOTAA64.EFI`, `OS01_SYSTEST=1` `systest`.
4. **Dual-Arch Headless QEMU E2E (`systest`)**:
   - New `user/systest/test_proc.c` cases covering real userspace end-to-end execution of:
     - `SA_RESTART` on blocking `read()` from a pipe (interrupted by `SIGUSR1` with `SA_RESTART` → restarts and reads data; without `SA_RESTART` → returns `-1` with `errno == EINTR`) and `nanosleep()` (NOT restarted even with `SA_RESTART`).
     - `SA_SIGINFO` + `sigqueue()` passing `sival_int` and `sival_ptr` payloads, checking `si_signo`, `si_code == SI_QUEUE`, `si_pid == sender_pid`, and `si_value`.
     - Real-time signals `SIGRTMIN`..`SIGRTMAX`: blocking `SIGRTMIN` and `SIGRTMIN+1`, queueing multiple values in reverse/mixed order, unblocking, and verifying exact priority (`SIGRTMIN` before `SIGRTMIN+1`) and FIFO ordering (`val1, val2, val3`) with `SA_SIGINFO`.
     - `SA_NODEFER` and `SA_RESETHAND`.
   - Verified on both `x86_64` and `aarch64` QEMU.
