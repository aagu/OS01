---
title: OS01 Single-Process Multithreading Design
date: 2026-12-16
status: implemented
---

# OS01 Single-Process Multithreading Design

## 1. Scope and Thread Model

OS01 implements 1:1 kernel threads (`PF_THREAD`) within a single user process. Threads in the same process share:

- Virtual address space (`mm_t`), reference-counted across threads.
- Open file descriptor table (`files_t`), reference-counted across threads.
- Thread group state (`thread_group_t`), tracking `tgid`, `leader`, `live_threads`, group exit state (`exiting`, `exit_status`), `execing` drain flag, and pending group-exit synchronization.

PID (`tgid`) and TID (`pid`) are separated: `getpid()` returns `tgid`, `gettid()` returns the thread's unique `pid`, and `pthread_self()` returns the user-space TCB pointer. When the main thread exits via `SYS_thread_exit` while worker threads remain alive, the leader transitions to `TASK_ZOMBIE` without notifying its parent until `tg->live_threads == 0`. Calling `SYS_exit` from any thread initiates group exit (`sched_group_exit`), terminating sibling threads and waking the parent once the group drains.

## 2. Native Syscall ABI (Syscalls 93–97 & Futex Timeout)

- `SYS_thread_create` (93): creates a `PF_THREAD` sharing `mm` and `files` from `struct os01_thread_create_args` (`entry`, `arg`, `stack_top`, `tls_base`, `clear_tid_addr`, `flags`).
- `SYS_gettid` (94): returns the calling thread's TID.
- `SYS_thread_exit` (95): exits only the calling thread, clears `*clear_tid_addr = 0` and wakes 1 futex waiter on `clear_tid_addr` if set, and triggers parent notification only when `live_threads` reaches 0.
- `SYS_sched_yield` (96): voluntarily yields the CPU.
- `SYS_tgkill` (97): delivers a signal to a specific `(tgid, tid)` thread.
- `SYS_futex` (47) `FUTEX_WAIT_TIMEOUT` (2): exact-address futex queue hashing (`mm` + virtual address, avoiding same-page collisions) with timer-backed timeout and `del_timer_sync` teardown.

## 3. Dual-Arch Shared-`mm` Safety

- **x86_64**: shared `mm_t` across SMP CPUs with TLB shootdown, per-thread `fs_base` restored on context switch, and `thread_entry.S` trampoline for new threads.
- **AArch64 (v1)**: new threads are pinned via `allowed_cpus` to the creator CPU and `mm->maps_edit_active` serializes `aarch64_vm_edit_begin`/`end`, preserving the single-core `aarch64_user_mm_quiesce()` invariant without changing user-space ABI. Cross-core IPI remote `mm`/TLB quiesce is tracked as a follow-up in `docs/roadmap.md`.

## 4. Multi-Threaded `execve` and `fork` (v1)

- `execve`: returns `-EINVAL` if called from a non-main `PF_THREAD`. From the main thread, sets `tg->execing = true`, sends `SIGKILL` to sibling workers, waits in `TASK_UNINTERRUPTIBLE` until `tg->live_threads == 1`, clears `tg->execing`, and commits the new ELF image.
- `fork`: clones only the calling thread into a fresh single-threaded child `thread_group_t`.

## 5. User-Space `libc` and `pthread` (v1)

- Per-thread `os01_tcb_t` initialized for the main thread in `csu` (`__libc_tcb_init_main`) and for worker threads in `pthread_create`.
- Thread-local `errno` (`__errno_location`) backed by TCB.
- Thread-safe `malloc` and `stdio` locking gated by `__libc_multithreaded`.
- `pthread` v1 API: `pthread_create`, `pthread_join`, `pthread_detach`, `pthread_exit`, `pthread_self`, `pthread_equal`, `pthread_attr_*`, `pthread_mutex_*` (including `NORMAL`, `RECURSIVE`, `ERRORCHECK`), `pthread_cond_*` (including `timedwait`), `pthread_once`, and `pthread_key_*` (TSD).
- Deferred to `docs/roadmap.md`: `pthread_rwlock_*`, `pthread_barrier_*`, `pthread_atfork`.
