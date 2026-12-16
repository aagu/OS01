---
title: OS01 Single-Process Multithreading Implementation Plan
date: 2026-12-16
status: implemented
---

# OS01 Single-Process Multithreading Implementation Plan

## Commit Breakdown

1. **`feat(sync): add del_timer_sync and exact-address futex with timeout`**
   - Implemented `del_timer_sync` and exact-address futex queue hashing with `FUTEX_WAIT_TIMEOUT` (`2`).
   - Added host unit test `test_futex_exact`.
2. **`feat(sched): introduce thread_group_t and multi-thread process lifecycle`**
   - Added `thread_group_t`, `PF_THREAD`, `sched_thread_exit`, `sched_group_exit`, `sched_tgkill`, main-thread `execve` sibling drain, and single-threaded `fork`.
   - Added host unit test `test_thread_group`.
3. **`feat(arch,syscall): wire thread syscalls and dual-arch shared-mm safety`**
   - Wired syscalls 93–97 (`SYS_thread_create`, `SYS_gettid`, `SYS_thread_exit`, `SYS_sched_yield`, `SYS_tgkill`) on `x86_64` and `aarch64`.
   - Added `thread_entry.S` trampolines and AArch64 v1 same-core binding + `mm` VM-edit serialization.
4. **`feat(libc): add TCB, thread-local errno, thread-safe malloc/stdio, and pthread library`**
   - Added `os01_tcb_t`, `__libc_tcb_init_main`, thread-local `errno`, multithread-safe `malloc`/`stdio`, and `libc/pthread/{thread,mutex,cond,once,key}.c`.
   - Updated `scripts/audit_libc_api.py` exclusions for private headers.
5. **`test(systest): add multi-threading suite and adapt test_tls and brk cleanup`**
   - Added `user/systest/test_thread.c` with 10 cases (`thread_basic_join`, `thread_mutex_contention`, `thread_futex_same_page`, `thread_cond_and_timeout`, `thread_once_and_tsd`, `thread_errno_isolation`, `thread_malloc_stdio_stress`, `thread_detach_churn`, `thread_main_exit_group_exit`, `thread_vm_smp_stress`).
   - Adapted `user/systest/test_tls.c` for libc-initialized main-thread TCB and added `brk` cleanup in `test_mem.c` and `test_proc.c`.
6. **`docs(sched,roadmap): add multithreading spec, plan, and follow-up roadmap items`**
   - Recorded implemented design spec, plan, and follow-up items in `docs/roadmap.md`.
