# OS01 `rt_sigaction` Implementation Plan

**Date**: 2027-01-02  
**Design Spec**: `docs/superpowers/specs/2027-01-02-rt-sigaction-design.md`  
**Branch**: `feat/rt-sigaction`  
**Architectures**: `x86_64-clang` and `aarch64-clang`

---

## Milestone Overview (Vertical Slices)

Each milestone is a self-contained vertical slice covering ABI/code implementation, automated verification, and green CI gates before advancing:

- **M1 — Unified 64-Signal ABI, Per-Task RT `sigq`, `SYS_sigaction`/`SYS_sigqueue` & `libc`**
  - Expands `NSIG` to `65`, migrates `task->signal` and `task->kq_sig_interest` to 0-indexed `SIG_BIT(sig)`, adds `union sigval`/`siginfo_t`/`sa_sigaction`, inline `sigq[32]` behind leaf `sigq_lock`, `SYS_sigaction` (104) & `SYS_sigqueue` (105), Linux compat `rt_sigaction`/`rt_sigqueueinfo`, `libc` `sigaction()`/`sigqueue()`, and full hosttest migration + RT queue unit tests.
- **M2 — Dual-Arch `SA_SIGINFO` Stack Delivery, `SA_RESTART` Frame Rewind & `SA_NODEFER`/`SA_RESETHAND`**
  - Implements `SA_SIGINFO` user stack delivery (`siginfo_t` after `sigframe`/`aarch64_sigframe`, `rsi`/`rdx` on `x86_64`, `x1`/`x2` on `aarch64`), `SA_RESTART` syscall classification and dual-arch rewind (`rip -= 2` / `elr_el1 -= 4`) including stop/continue restart, `SA_NODEFER`/`SA_RESETHAND` semantics, and comprehensive dual-arch hosttests.
- **M3 — Dual-Arch `systest` E2E, `KERNEL_LOCKDEP=1` / UEFI Matrix & Docs**
  - Adds userspace E2E tests in `user/systest/test_proc.c` covering `SA_RESTART`, `nanosleep` non-restart, `SA_SIGINFO`+`sigqueue`, RT signal priority + FIFO ordering, `SA_NODEFER`, and `SA_RESETHAND`; verifies full dual-arch kernel + UEFI + `KERNEL_LOCKDEP=1` builds and headless QEMU E2E on both `x86_64` and `aarch64`; updates `docs/roadmap.md`, `docs/signal/signal.md`, and `docs/syscall/syscall.md`.

---

## M1: Unified 64-Signal ABI, Per-Task RT `sigq`, `SYS_sigaction`/`SYS_sigqueue` & `libc`

### 1.1 Kernel UAPI & `task_t` Layout
- `kernel/include/uapi/time.h`:
  - Bump `NSIG` 32 → 65; add `SIGRTMIN_KERNEL = 32`, `SIGRTMAX_KERNEL = 64`.
  - Define `union sigval`, `SI_USER`/`SI_KERNEL`/`SI_QUEUE`/`SI_TIMER`/`SI_TKILL`, 128-byte `siginfo_t` with POSIX accessor macros (`si_pid`, `si_uid`, `si_value`, `si_int`, `si_ptr`, `si_addr`, `si_status`), and `_Static_assert` checks for size/offsets.
  - Add `SA_NOCLDWAIT`, `SA_SIGINFO`, `SA_RESTORER`, `SA_RESTART`, `SA_NODEFER`, `SA_RESETHAND`; update `struct sigaction` with anonymous union (`sa_handler` / `sa_sigaction`) and `_Static_assert(sizeof(struct sigaction) == 32)`.
- `kernel/include/uapi/syscall.h`: add `SYS_sigaction = 104`, `SYS_sigqueue = 105`.
- `kernel/include/arch/context.h`: update `OS01_TASK_PF_ENTRY_CR2` from `0x650` to `0xa70`.
- `kernel/include/sched/task.h`:
  - Add `OS01_SIGQUEUE_MAX 32`, `sigqueue_entry_t` (24 B), `spinlock_T sigq_lock`, `uint32_t sigq_seq`, `sigqueue_entry_t sigq[OS01_SIGQUEUE_MAX]`, `bool syscall_restart_pending`, `uint64_t syscall_restart_nr`, `uint64_t syscall_restart_arg0`.
- `kernel/include/sched/signal.h`:
  - Add `SIG_BIT(sig) (1ULL << ((unsigned)((sig) - 1)))`, `signal_info_t`, extended `struct signal_delivery_action` (with `sa_flags`, `si_code`, `si_pid`, `si_uid`, `si_value`, `sigq_slot`, `sigq_seq`), `task_send_signal_info()`, `sched_signal_post_info_locked()`, `syscall_is_restartable()`.

### 1.2 0-Indexed `SIG_BIT` Migration & RT Queue Engine
- `kernel/sched/signal.c`:
  - Migrate all `1ULL << sig` / `signal_deliverable_bits()` / `SIGNAL_STOP_MASK` / `SIG_BIT(SIGKILL)` to 0-indexed `SIG_BIT(sig)`.
  - Implement `signal_drain_and_clear_mask(task, mask)` under `task->sigq_lock`.
  - Implement `sched_signal_post_info_locked()` (RT FIFO enqueue, `-EAGAIN` on `SI_QUEUE` full, standard coalescing, atomic `SIGCONT`/`SIGNAL_STOP_MASK` drain-and-clear under `sigq_lock`) and `task_send_signal_info()`.
  - Update `signal_dequeue_action()` (lowest-number-first via `__builtin_ctzll(deliverable) + 1`, wrap-safe FIFO selection under `sigq_lock`, atomic drain-and-clear on `SIG_IGN`/`SIG_DFL`/fatal/no-restorer).
  - Update `signal_commit_handler()` (release consumed `sigq` slot, clear `SIG_BIT(sig)` only when no queued entries remain for `sig`, apply `SA_NODEFER` and `SA_RESETHAND`).
- Migrate all remaining `task->signal` / `kq_sig_interest` / `sigq_lock` init sites:
  - `kernel/sched/core.c`, `kernel/sched/thread.c`, `kernel/sched/kthread.c`
  - `kernel/arch/x86_64/intr/context_return.c`, `kernel/arch/x86_64/sched/exec.c`, `kernel/arch/aarch64/cpu/user_task.c`
  - `kernel/fs/kqueue.c`, `kernel/time/itimer.c`, `kernel/sync/futex.c`, `kernel/sync/mutex.c`, `kernel/fs/procfs_snap.c`
  - `kernel/selftest/test_aarch64_user_runtime.c`, `kernel/selftest/test_pgrp_signal.c`, `kernel/selftest/test_tty_vintr.c`

### 1.3 Native & Compat Syscalls + `libc`
- `kernel/syscall/sys_native.c`: implement shared `do_sigaction()`, `sys_native_sigaction`, and `sys_native_sigqueue`; keep `sys_native_signal` backward-compatible.
- `kernel/syscall/dispatch.c`: grow `syscall_table` to `SYS_sigqueue + 1`; register `[SYS_sigaction]` and `[SYS_sigqueue]` inside `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE`.
- `kernel/syscall/compat/{table_x86_64.c,internal.h,dispatch.c,proc.c}`: wire `[13]` (`compat_sys_rt_sigaction` → `sys_native_sigaction`) and `[129]` (`compat_sys_rt_sigqueueinfo` → `task_send_signal_info`).
- `libc/include/signal.h`: add `#include <sys/types.h>`, `NSIG 65`, `SIGRTMIN 34`, `SIGRTMAX 64`, `SIGQUEUE_MAX 32`, `union sigval`, `siginfo_t`, `SA_*` flags, `sa_sigaction`, `sigqueue()` prototype.
- `libc/include/sys/syscall.h`: add `SYS_sigaction 104`, `SYS_sigqueue 105`.
- `libc/signal/sigaction.c`: call `SYS_sigaction` with `sizeof(sigset_t)` and unconditionally set `sa_restorer = sigreturn_trampoline` and `sa_flags |= SA_RESTORER`.
- `libc/signal/sigqueue.c` & `libc/Makefile`: implement and compile `sigqueue()`.
- `scripts/audit_libc_api.py`: register `sigqueue` in `API_GROUP_HEADERS["signal.h"]`.

### 1.4 M1 Automated Acceptance
- Update `hosttests/mock/{blocker_runtime.h,procfs_test_runtime.h,switch_complete_test_runtime.h,gfx_test_runtime.h}` and affected `hosttests/cases/*` for `NSIG=65` and 0-indexed `SIG_BIT`.
- Add RT queue + `SA_NODEFER` + `SA_RESETHAND` unit tests in `hosttests/cases/test_arch_signal_delivery.c` (or dedicated signal queue test cases).
- Run and pass:
  - `python3 scripts/audit_libc_api.py --audit`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`

---

## M2: Dual-Arch `SA_SIGINFO` Stack Delivery & `SA_RESTART` Frame Rewind

### 2.1 Restartable Syscall Classification
- Implement `syscall_is_restartable(uint64_t nr, const syscall_ctx_t *ctx)` in `kernel/sched/signal.c` (covering `read`/`write`/`readv`/`writev`/`waitpid`/`wait4`/`accept`/`recvfrom`/`sendto`/`recvmsg`/`sendmsg`/`fcntl`/`ioctl` and untimed `SYS_futex` where `ctx->args[1] == FUTEX_WAIT && ctx->args[3] == 0`; excluding `nanosleep`/`poll`/`ppoll`/`select`/`pselect6`/`kevent`/timed `futex`).

### 2.2 x86_64 Delivery & Restart
- `kernel/arch/x86_64/intr/trap.c`:
  - In `do_system_call()`: save `orig_rax = regs->rax`, arm `current->syscall_restart_pending` / `syscall_restart_nr` when `!suppress_writeback && result == -EINTR && syscall_is_restartable(...)`, call `context_run_return_work(regs, CONTEXT_RETURN_SIGNAL_ONLY)`, then clear `syscall_restart_pending`.
  - In `arch_do_signal_delivery()`:
    - Support `SA_SIGINFO`: allocate heap staging buffer for `8 + sizeof(struct sigframe) + sizeof(siginfo_t)`, populate `siginfo_t` at `new_rsp + 728` (16B aligned), set `regs->rdi = act.sig`, `regs->rsi = new_rsp + 728`, `regs->rdx = 0`.
    - Support `SA_RESTART`: if `syscall_restart_pending && (act.sa_flags & SA_RESTART)`, set `frame->rax = syscall_restart_nr` and `frame->rip = regs->rip - 2`.
    - Support stop/continue restart: if `saw_stop && act.kind == SIGNAL_ACTION_NONE && syscall_restart_pending`, rewind `regs->rax` and `regs->rip -= 2`.

### 2.3 AArch64 Delivery & Restart
- `kernel/arch/aarch64/intr/syscall.c`:
  - In `aarch64_user_syscall()`: save `orig_x0 = regs->x0`, arm `cur->syscall_restart_pending` / `syscall_restart_arg0` when `!ctx.suppress_writeback && ret == -EINTR && syscall_is_restartable(...)`, call `context_run_return_work(regs, CONTEXT_RETURN_SIGNAL_ONLY)`, then clear `syscall_restart_pending`.
- `kernel/arch/aarch64/intr/signal.c`:
  - In `arch_do_signal_delivery()`:
    - Support `SA_SIGINFO`: place `siginfo_t` at `new_sp + 816` (16B aligned), set `regs->x0 = act.sig`, `regs->x1 = new_sp + 816`, `regs->x2 = 0`.
    - Support `SA_RESTART`: if `syscall_restart_pending && (act.sa_flags & SA_RESTART)`, set `frame->regs.x0 = syscall_restart_arg0` and `frame->regs.elr_el1 = regs->elr_el1 - 4`.
    - Support stop/continue restart: if `saw_stop && act.kind == SIGNAL_ACTION_NONE && syscall_restart_pending`, rewind `regs->x0` and `regs->elr_el1 -= 4`.

### 2.4 M2 Automated Acceptance
- Extend `hosttests/cases/test_arch_signal_delivery.c` (`x86_64`) and `hosttests/cases/test_aarch64_signal_delivery.c` (`aarch64`) to test:
  - `SA_SIGINFO` stack placement, 16-byte alignment, `rsi`/`rdx` (`x1`/`x2`), and `siginfo_t` payload (`si_signo`, `si_code`, `si_pid`, `si_value`).
  - `SA_RESTART` frame rewind (`rip -= 2` / `elr_el1 -= 4`, `rax`/`x0` restore), non-restart when `SA_RESTART` is unset, and stop/continue restart.
  - `SA_NODEFER` and `SA_RESETHAND`.
- Run and pass full `test-host` and dual-arch kernel builds (`x86_64-clang` and `aarch64-clang`).

---

## M3: Dual-Arch `systest` E2E, `KERNEL_LOCKDEP=1` / UEFI Matrix & Docs

### 3.1 Userspace E2E Tests (`user/systest/test_proc.c`)
- Add focused `systest` cases:
  1. `test_sigaction_restart`: blocking `read()` on pipe interrupted by `SIGUSR1` with `SA_RESTART` (restarts transparently and reads payload) vs without `SA_RESTART` (returns `-1` / `EINTR`); `nanosleep()` NOT restarted even with `SA_RESTART`.
  2. `test_sigaction_siginfo_sigqueue`: `sigqueue()` sending `sival_int` and `sival_ptr` to `SA_SIGINFO` handler, verifying `si_signo`, `si_code == SI_QUEUE`, `si_pid == sender_pid`, and `si_value`.
  3. `test_rt_signals_fifo_priority`: block `SIGRTMIN` and `SIGRTMIN + 1`, enqueue multiple payloads (`SIGRTMIN+1` first, then `SIGRTMIN` x3, then `SIGRTMIN+1`), unblock, and verify exact delivery order (`SIGRTMIN` FIFO 1,2,3 then `SIGRTMIN+1` FIFO 1,2) plus `SA_NODEFER` and `SA_RESETHAND`.

### 3.2 Documentation Updates
- `docs/roadmap.md`: mark `rt_sigaction` complete (`[x]`) with summary of delivered semantics.
- `docs/signal/signal.md`: document `NSIG=65`, `SIGRTMIN`..`SIGRTMAX`, per-task `sigq`, `SA_RESTART`, `SA_SIGINFO`, `SA_NODEFER`, `SA_RESETHAND`, and `SYS_sigaction`/`SYS_sigqueue`.
- `docs/syscall/syscall.md`: update `SYS_sigaction` (104), `SYS_sigqueue` (105), `compat_sys_rt_sigaction`, `compat_sys_rt_sigqueueinfo`, and clear the 0/3 signal gap entry.

### 3.3 M3 Automated Acceptance & Release Packaging
- `python3 scripts/audit_libc_api.py --audit`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
- Dual-arch build matrix:
  - `x86_64-clang`: `lib`, `kernel.bin` (`KERNEL_LOCKDEP=0` & `KERNEL_LOCKDEP=1`), `validate-uefi`, `OS01_SYSTEST=1` `systest`.
  - `aarch64-clang`: `lib`, `aarch64-uefi-kernel` (`qemu-virt`, `rpi5`, `opi6plus`, `KERNEL_LOCKDEP=1`), `BOOTAA64.EFI`, `OS01_SYSTEST=1` `systest`.
- Headless QEMU E2E on both `x86_64` and `aarch64` running `systest` and confirming all new `rt_sigaction` cases PASS.
- Clean logical commits (`aagu <aaguisme@gmail.com>`) + `git format-patch` tarball and `APPLY.md`.
