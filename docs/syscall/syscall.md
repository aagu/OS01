# Syscall interface

The native ABI defines 106 syscall numbers (0–105). The table below uses x86_64 register names. AArch64 passes the same arguments in order.

| Architecture | Instruction | Number | Arguments | Result |
| --- | --- | --- | --- | --- |
| x86_64 | `int $0x80` | `rax` | `rdi, rsi, rdx, r10, r8, r9` | `rax` |
| AArch64 | `svc #0` | `x8` | `x0–x5` | `x0` |

## Syscall table

| NR | Name | Args | Description |
|----|------|------|-------------|
| 0 | `SYS_putchar` | rdi=char | Write one char to framebuffer |
| 1 | `SYS_write` | rdi=fd, rsi=buf, rdx=len | Write to fd |
| 2 | `SYS_exit` | rdi=code | Terminate process |
| 3 | `SYS_brk` | rdi=addr | Get/set program break |
| 4 | `SYS_getpid` | — | Return PID |
| 5 | `SYS_exec` | rdi=path, rsi=argv, rdx=envp | Replace process image (shared native: x86_64 + AArch64) |
| 6 | `SYS_read` | rdi=fd, rsi=buf, rdx=size | Read from fd |
| 7 | `SYS_open` | rdi=path, rsi=flags, rdx=mode | Open file |
| 8 | `SYS_close` | rdi=fd | Close fd |
| 9 | `SYS_dup` | rdi=fd | Duplicate fd |
| 10 | `SYS_dup2` | rdi=oldfd, rsi=newfd | Duplicate to specific fd |
| 11 | `SYS_fork` | — | Fork current process |
| 12 | `SYS_waitpid` | rdi=pid, rsi=status, rdx=options, r10=rusage (optional, wait4) | Wait for child (shared native: x86_64 + AArch64) |
| 13 | `SYS_pipe` | rdi=pipefd[2] | Create pipe |
| 14 | `SYS_chdir` | rdi=path | Change directory |
| 15 | `SYS_getcwd` | rdi=buf, rsi=size | Get cwd |
| 16 | `SYS_stat` | rdi=path, rsi=buf | File status |
| 17 | `SYS_fstat` | rdi=fd, rsi=buf | FD status |
| 18 | `SYS_lseek` | rdi=fd, rsi=offset, rdx=whence | Seek |
| 19 | `SYS_fcntl` | rdi=fd, rsi=cmd, rdx=arg | FD control |
| 20 | `SYS_ioctl` | rdi=fd, rsi=request, rdx=arg | Device control (TIOCGWINSZ, TCGETS/TCSETS, FIONREAD, TIOCGPGRP/SPGRP, TIOCNOTTY) |
| 21 | `SYS_getdents64` | rdi=fd, rsi=buf, rdx=count | Directory entries |
| 22 | `SYS_access` | rdi=path, rsi=mode | Check access |
| 23 | `SYS_unlink` | rdi=path | Remove file |
| 24 | `SYS_mkdir` | rdi=path, rsi=mode | Create dir |
| 25 | `SYS_rmdir` | rdi=path | Remove dir |
| 26 | `SYS_rename` | rdi=old, rsi=new | Rename |
| 27 | `SYS_truncate` | rdi=path, rsi=length | Truncate file |
| 28 | `SYS_ftruncate` | rdi=fd, rsi=length | Truncate fd |
| 29 | `SYS_time` | rdi=tloc | Get time |
| 30 | `SYS_gettimeofday` | rdi=tv, rsi=tz | Get time of day |
| 31 | `SYS_nanosleep` | rdi=req, rsi=rem | Sleep |
| 32 | `SYS_chmod` | rdi=path, rsi=mode | Change mode |
| 33 | `SYS_fchmod` | rdi=fd, rsi=mode | Change mode fd |
| 34 | `SYS_times` | rdi=buf | Process times |
| 35 | `SYS_uname` | rdi=buf | System info |
| 36 | `SYS_getppid` | — | Get parent PID |
| 37 | `SYS_umask` | rdi=mask | Set file creation mask |
| 38 | `SYS_kill` | rdi=pid, rsi=sig | Send signal |
| 39 | `SYS_signal` | rdi=sig, rsi=handler | Set signal handler |
| 40 | `SYS_sync` | — | Sync filesystems |
| 41 | `SYS_reboot` | rdi=cmd | Reboot/poweroff |
| 42 | `SYS_sigprocmask` | rdi=how, rsi=set, rdx=oldset | Signal mask |
| 43 | `SYS_sigreturn` | — | Return from signal handler |
| 44 | `SYS_mmap` | rdi=addr, rsi=len, rdx=prot, r10=flags, r8=fd, r9=offset | Map memory |
| 45 | `SYS_mprotect` | rdi=addr, rsi=len, rdx=prot | Change protection |
| 46 | `SYS_munmap` | rdi=addr, rsi=len | Unmap memory |
| 47 | `SYS_futex` | rdi=uaddr, rsi=futex_op, rdx=val, r10=timeout | Fast userspace mutex |
| 48 | `SYS_poll` | rdi=fds, rsi=nfds, rdx=timeout | Poll file descriptors |
| 49 | `SYS_ppoll` | rdi=fds, rsi=nfds, rdx=tsp, r10=sigmask | Poll with signal mask |
| 50 | `SYS_select` | rdi=nfds, rsi=readfds, rdx=writefds, r10=exceptfds, r8=timeout | Synchronous I/O multiplexing |
| 51 | `SYS_pselect6` | rdi=nfds, rsi=readfds, rdx=writefds, r10=exceptfds, r8=tsp, r9=sigmask | Select with signal mask |
| 52 | `SYS_socket` | rdi=domain, rsi=type, rdx=protocol | Create an AF_INET stream or datagram socket, or an AF_UNIX stream socket |
| 53 | `SYS_bind` | rdi=fd, rsi=sockaddr, rdx=addrlen | Bind socket (addrlen ≥ sizeof(sockaddr_in)) |
| 54 | `SYS_connect` | rdi=fd, rsi=sockaddr, rdx=addrlen | Connect socket (sin_port network byte order → host byte order) |
| 55 | `SYS_listen` | rdi=fd, rsi=backlog | Listen for connections |
| 56 | `SYS_accept` | rdi=fd, rsi=sockaddr, rdx=addrlen(ptr) | Accept connection; when both out-pointers are non-null, copies min(`*addrlen`, `sizeof(sockaddr_in)`) bytes of the client address and writes `sizeof(sockaddr_in)` to `*addrlen`; `-EFAULT` for bad user pointers |
| 57 | `SYS_sendto` | rdi=fd, rsi=buf, rdx=len, r10=flags, r8=addr, r9=addrlen | Send UDP data (addr may be null for a connected socket) |
| 58 | `SYS_recvfrom` | rdi=fd, rsi=buf, rdx=len, r10=flags, r8=addr, r9=addrlen | Receive UDP data (copies source address and addrlen out) |
| 59 | `SYS_setsockopt` | rdi=fd, rsi=level, rdx=optname, r10=optval, r8=optlen | Set socket option |
| 60 | `SYS_getsockopt` | rdi=fd, rsi=level, rdx=optname, r10=optval, r8=optlen(ptr) | Get socket option |
| 61 | `SYS_getsockname` | rdi=fd, rsi=sockaddr, rdx=addrlen(ptr) | Get bound address |
| 62 | `SYS_getpeername` | rdi=fd, rsi=sockaddr, rdx=addrlen(ptr) | Get the connected peer address (AF_INET); writes a full `sockaddr_in` and sets `*addrlen` to it. `-EBADF` for a bad fd, `-ENOTCONN` for an unconnected socket or when lwIP cannot report the peer, `-EFAULT` for bad user pointers |
| 63 | `SYS_getifaddr` | — | OS01 extension: return the local interface address (lwIP netif IP) |
| 64 | `SYS_shutdown` | rdi=fd, rsi=how | Shutdown socket |
| 65 | `SYS_clock_gettime` | rdi=clk_id, rsi=timespec | Nanosecond time; supports CLOCK_REALTIME/MONOTONIC with the same value (no RTC wall clock; gettimeofday returns 0) |
| 66 | `SYS_getrandom` | rdi=buf, rsi=len, rdx=flags | Kernel ChaCha20 pool; GRND_NONBLOCK/GRND_RANDOM are semantic no-ops; len>33554431 is truncated; unmapped/read-only buffer returns -EFAULT |
| 67 | `SYS_setpgid` | rdi=pid, rsi=pgid | Set process group; pid=0 means current, pgid=0 means pid; caller must be target or in same session; PID 1 cannot change; successful calls synchronize the controlling TTY foreground group |
| 68 | `SYS_getpgid` | rdi=pid | Get process group; pid=0 means current; missing PID returns -ESRCH |
| 69 | `SYS_setsid` | — | Create a session and process group; an existing process-group leader gets -EBUSY; return new sid (= caller pid) |
| 70 | `SYS_getsid` | rdi=pid | Return session ID (currently the pid argument is ignored) |
| 71 | `SYS_symlink` | rdi=target, rsi=linkpath | Create symbolic link |
| 72 | `SYS_readlink` | rdi=path, rsi=buf, rdx=bufsz | Read symbolic link contents |
| 73 | `SYS_lstat` | rdi=path, rsi=buf | File status without following final symlink |
| 74 | `SYS_fstatat` | rdi=dirfd, rsi=path, rdx=buf, r10=flags | File status relative to directory fd |
| 75 | `SYS_getrlimit` | rdi=resource, rsi=rlim | Get resource limits; supports `RLIMIT_NOFILE` (7). `rlim_cur` and `rlim_max` initialized to `OS01_NOFILE_CAPACITY` (default 64) |
| 76 | `SYS_setrlimit` | rdi=resource, rsi=rlim | Set resource limits; `rlim_cur <= rlim_max <= OS01_NOFILE_CAPACITY`. Soft limit gates descriptor allocation (EMFILE) and poll nfds limit (EINVAL) |
| 77 | `SYS_msync` | rdi=addr, rsi=length, rdx=flags | Synchronize a `MAP_SHARED` file mapping with its backing file (`MS_SYNC`/`MS_ASYNC`/`MS_INVALIDATE`) |
| 78 | `SYS_fsync` | rdi=fd | Flush dirty shared-backing pages for `fd` to its backing file |
| 79 | `SYS_arch_prctl` | rdi=op, rsi=arg | Raw x86_64 FS base control: `ARCH_SET_FS` (0x1002) accepts an inclusive low-half address and installs a null FS selector plus the `IA32_FS_BASE` MSR (invalid values return `-EPERM`); `ARCH_GET_FS` (0x1003) writes the 8-byte live base to `arg` through uaccess (`-EFAULT`/`-ENOMEM`); any other opcode returns `-EINVAL`. Linux nr 158 maps here. |
| 80 | `SYS_readv` | rdi=fd, rsi=iov, rdx=iovcnt | Scatter-gather read into `iovcnt` `struct iovec` buffers (`UIO_MAXIOV=1024`); Linux nr 19 maps here. |
| 81 | `SYS_writev` | rdi=fd, rsi=iov, rdx=iovcnt | Scatter-gather write from `iovcnt` `struct iovec` buffers (`UIO_MAXIOV=1024`); Linux nr 20 maps here. |
| 82 | `SYS_openat` | rdi=dirfd, rsi=path, rdx=flags, r10=mode | Open file relative to `dirfd` (`AT_FDCWD` or open directory fd); Linux nr 257 maps here. |
| 83 | `SYS_dup3` | rdi=oldfd, rsi=newfd, rdx=flags | Duplicate `oldfd` to `newfd` (`oldfd == newfd` -> `-EINVAL`, only `O_CLOEXEC` accepted); Linux nr 292 maps here. |
| 84 | `SYS_pipe2` | rdi=fds, rsi=flags | Create pipe with flags (`O_CLOEXEC \| O_NONBLOCK`, unknown bits -> `-EINVAL`); Linux nr 293 maps here. |
| 85 | `SYS_alarm` | rdi=seconds | Schedule `SIGALRM` after `seconds` (0 cancels); returns remaining whole seconds (rounded from `ITIMER_REAL`), never fails |
| 86 | `SYS_setitimer` | rdi=which, rsi=new_value, rdx=old_value | Arm or disarm `ITIMER_REAL` (0), `ITIMER_VIRTUAL` (1), or `ITIMER_PROF` (2); optionally writes previous `struct itimerval` to `old_value`; bad `which` or invalid `timeval` returns `-EINVAL`, bad user pointer returns `-EFAULT` |
| 87 | `SYS_getitimer` | rdi=which, rsi=curr_value | Read remaining time and interval of `which` into `curr_value`; bad `which` returns `-EINVAL`, bad user pointer returns `-EFAULT` |
| 88 | `SYS_wait4` | rdi=pid, rsi=status, rdx=options, r10=rusage | Wait for child process and optionally copy `struct rusage` (`ru_utime`/`ru_stime`); `SYS_waitpid` (12) remains a 3-arg ABI without `rusage` |
| 89 | `SYS_socketpair` | rdi=domain, rsi=type, rdx=protocol, r10=sv | Create an anonymous `AF_UNIX` stream pair (`SOCK_STREAM` or `SOCK_STREAM \| SOCK_NONBLOCK`, protocol 0); errors decidable in order: domain (`-EAFNOSUPPORT`), type (`-ESOCKTNOSUPPORT`), protocol (`-EPROTONOSUPPORT`), output (`-EFAULT`), slots (`-EMFILE`), memory (`-ENOMEM`) |
| 90 | `SYS_sendmsg` | rdi=sockfd, rsi=msg, rdx=flags | Send message and optional `SCM_RIGHTS` file descriptors over an `AF_UNIX` stream socket |
| 91 | `SYS_recvmsg` | rdi=sockfd, rsi=msg, rdx=flags | Receive message and optional `SCM_RIGHTS` file descriptors from an `AF_UNIX` stream socket (supports `MSG_CMSG_CLOEXEC`) |
| 92 | `SYS_memfd_create` | rdi=name, rsi=flags | Create an anonymous tmpfs-backed memory file (`MFD_CLOEXEC`, `MFD_ALLOW_SEALING`) with `fcntl` seal support |
| 93 | `SYS_thread_create` | rdi=args | Create a new user thread sharing `mm` and `files` via `struct os01_thread_create_args`; returns new TID on success |
| 94 | `SYS_gettid` | (none) | Return the caller's thread ID (`current->pid`), whereas `SYS_getpid` returns the thread-group ID (`tgid`) |
| 95 | `SYS_thread_exit` | rdi=status | Exit only the calling thread (clearing `clear_child_tid` and waking 1 futex waiter if set); last thread triggers process exit |
| 96 | `SYS_sched_yield` | (none) | Voluntarily yield the CPU to another runnable task |
| 97 | `SYS_tgkill` | rdi=tgid, rsi=tid, rdx=sig | Send signal `sig` to thread `tid` within thread group `tgid` (`-ESRCH` if not found or group mismatch) |
| 98 | `SYS_kqueue` | (none) | Create a BSD `kqueue` event queue descriptor (`O_CLOEXEC`, not inherited across `fork`) |
| 99 | `SYS_kevent` | rdi=kq, rsi=changelist, rdx=nchanges, r10=eventlist, r8=nevents, r9=timeout | Apply changelist (`EVFILT_{READ,WRITE,SIGNAL,TIMER,USER}`) and/or wait for ready events |
| 100 | `SYS_pledge` | rdi=allow_mask, rsi=flags | Monotonically narrow allowed syscall categories (`OS01_PLEDGE_STDIO`, `OS01_PLEDGE_PATH_OPEN`, `OS01_PLEDGE_ALL`); shared across threads and inherited across `fork`/`exec` |
| 101 | `SYS_mount` | rdi=source, rsi=target, rdx=fstype, r10=mountflags, r8=data | Mount a filesystem (`ext2`, `fat32`, `tmpfs`, `procfs`, `devfs`) at `target`; supports `MS_RDONLY` and validates user pointers via uaccess |
| 102 | `SYS_umount2` | rdi=target, rsi=flags | Unmount a mounted filesystem at `target`; rejects busy mounts with `-EBUSY` unless `MNT_FORCE` (poisons active nodes with `-EIO` and defers teardown) or `MNT_DETACH` is passed |
| 103 | `SYS_clock_settime` | rdi=clk_id, rsi=tp | Set `CLOCK_REALTIME` wall-clock time (returns `-EINVAL` for other clocks or out-of-range values; best-effort RTC writeback; denied when pledged) |
| 104 | `SYS_sigaction` | rdi=sig, rsi=act, rdx=oldact, r10=sigsetsize | Install/query POSIX signal action (`SA_RESTART`, `SA_SIGINFO`, `SA_NODEFER`, `SA_RESETHAND`, `SA_RESTORER`; signals 1..64; requires `sigsetsize == 8`) |
| 105 | `SYS_sigqueue` | rdi=pid, rsi=sig, rdx=info | Queue a signal with 128-byte `siginfo_t` / `si_value` payload (`SI_QUEUE`); FIFO queueing for RT signals 34..64 (`-EAGAIN` when per-task 32-slot queue is full) |

## Definitions

Syscall numbers are duplicated in two locations — both must stay in sync:
- `kernel/include/uapi/syscall.h` (kernel)
- `libc/include/sys/syscall.h` (user)

## User-space invocation

The wrappers in [sys/syscall.h](../../libc/include/sys/syscall.h) use the architecture-specific implementations in [libc_arch](../../libc/include/libc_arch/). Use `syscall6()` for calls such as `mmap` that need six arguments.

## Kernel-side dispatch

`kernel/arch/x86_64/intr/trap.c::do_system_call()` is the x86_64 entry adapter. It preserves the Linux x86_64 number translation for `PF_LINUX_ABI` processes, decodes `rax` plus `rdi/rsi/rdx/r10/r8/r9` into `syscall_ctx_t`, and calls the number-indexed table in `kernel/syscall/dispatch.c`. Each table entry keeps its handler and strace name together. `kernel/syscall/*.c` handlers consume the decoded context and stay independent of per-architecture register layouts.

The adapter writes the handler result to `rax` unless `sigreturn` successfully restored a saved frame and set `suppress_writeback`. After the syscall, it delivers pending signals only when the saved frame has user CPL=3. Return goes through `ret_from_exception` → `RESTORE_ALL` → `iretq`.

## 跨架构共享 syscall 表

[dispatch.c](../../kernel/syscall/dispatch.c) 维护唯一的 `syscall_table`。两种架构都将寄存器解码为 `syscall_ctx_t`，再由 `syscall_dispatch()` 检查表项和 `pledge` 限制。被限制的调用返回 `-EPERM`。

- x86_64 原生入口使用完整表。无处理函数的编号返回 `-EINVAL`。Linux 兼容进程使用独立的编号转换。
- AArch64 的 [aarch64_user_syscall](../../kernel/arch/aarch64/intr/syscall.c) 使用 `OS01_SYSCALL_A64_SUBSET` 编译同一张表。没有处理函数的编号返回 `-ENOSYS`。
- AArch64 精简自测配置保留 15 个基础表项。产品配置按 `OS01_HAS_USERSPACE`、`OS01_HAS_VFS` 和 `OS01_HAS_NET` 启用进程、文件系统和网络调用。套接字组依赖用户态能力，`getifaddr` 依赖网络能力。`arch_prctl` 仅适用于 x86_64。

验证分派表可运行宿主用例 `test_syscall_dispatch`。端到端测试分别使用 `make OS01_SYSTEST=1 test-syscall` 和 `make PROFILE=aarch64-clang test-aarch64 MODE=systest`。

## User-pointer boundary semantics

Every syscall that takes a user-space pointer MUST go through the `uaccess` primitives (`kernel/include/memory/uaccess.h`). Kernel-side dereferences of a user pointer without going through these primitives can result in a kernel `#PF` that has no recovery path — historically the OS01 kernel has not rebooted cleanly from such faults, so a hostile syscall with bad pointers could DoS the whole kernel. The 2026-08-23 syscall-boundary audit (commits `ad4c28a`..`80eab1a`) introduced the fault-tolerant primitives and routed every handler through them.

### Primitives

```c
// kernel/include/memory/uaccess.h — fault-tolerant user memory access.

ssize_t copy_to_user_ft(void *dst, const void *src, size_t n);
ssize_t copy_from_user_ft(void *dst, const void *src, size_t n);
// _res variants take on_fault callback for resource release on fault.

int     strnlen_user(const void *user_addr, size_t max);
// Returns strlen(user_addr) bounded by max, or -EFAULT on fault.

bool syscall_check_user_range(uint64_t addr, uint64_t len, bool writable);
// Fast-reject gate: checks addr != 0, addr >= X86_USER_MIN_ADDR, plus pml4
// walk for full user-range accessibility with effective permissions.
// Returns true iff the range is safe to dereference; _ft is still the
// authority (the walker is a snapshot — munmap can race the gap).

bool arch_user_range_accessible(void *pml4, uint64_t addr, uint64_t len,
                                bool writable);
// Cross-level user-range walker; uses the calling task's pml4 to walk
// pml4→pml3→pml2→pml1 and check PT_USER + PT_WRITABLE bits per level.
```

### -EFAULT boundary semantics

| Case | Kernel returns to user |
|------|------------------------|
| NULL pointer (`addr == 0`) | `-EFAULT` |
| Below `X86_USER_MIN_ADDR` (0x400000) | `-EFAULT` |
| Out of range vs `addr_limit` | `-EFAULT` |
| Range wraps the address space (`addr + len < addr`) | `-EFAULT` |
| Page not present / wrong effective permissions | `-EFAULT` (not -EACCES) |
| Fault during mid-copy (page boundary) | `-EFAULT` — primitives never short-count |
| Forked child crashes on bad argv/envp element | `-EFAULT` or `-E2BIG` |
| Pipe/socket/tty read or write hits a mid-copy fault | `-EFAULT`; pipe rollback releases the read-side `read_busy` reservation (Task 8) |

The fault-tolerant primitives **never return short counts** — either they copy all `n` bytes and return `n`, or they return `-EFAULT`. This matches Linux `copy_{to,from}_user` semantics and removes the entire class of "kernel derefs bad user pointer" crashes.

### Kernel-mode fault recovery

`kernel/arch/x86_64/intr/trap.c` `do_page_fault` — when a kernel-mode #PF occurs (`!(regs->cs & 3)`) at a user-range address (`cr2 < current->addr_limit`) and `current->fault_jmp` is armed (by a `copy_*_ft` in flight), the handler `__builtin_longjmp`s to the primitive instead of printing `PF-KRN` and panicking. Task 0 verified `current == task_from_tss()` (eq=1 on kernel-mode #PF because the IST 0 stack matches the task's kernel stack).

This recover path only fires for **kernel-mode #PF** at a user-range address. **User-mode #PF** (e.g. `nl`'s libc NULL deref at `RIP=0x41CE98`) goes to the existing `kill_current_user_task` path — the audit does NOT touch user-mode fault handling, so user-mode libc bugs are still killed by the kernel. See `docs/applet-verification.md` §💥 for the applet user-fault review.

### Where the audit touched

| Cat | Sites | Commit |
|-----|-------|--------|
| **A** path strings | `SYS_exec` path, `SYS_open` path, `SYS_chdir` path, `SYS_stat`/`SYS_lstat` path, `SYS_access`/`unlink`/`mkdir`/`rmdir`/`rename`/`truncate` paths — `strnlen_user` + bounded deep-copy, stale-pointer fixes, kfree ordering | `6b04532` |
| **A'** argv/envp | `SYS_exec` argv/envp bounded deep-copy: `MAX_ARGV=128`, `MAX_ARG_STRLEN=4096`, `MAX_ARG_TOTAL=65536`; argv+envp combined cap; syscall returns `-E2BIG` if any cap is exceeded | `63674a0` |
| **B** fixed-struct / out-buffer | `waitpid`, `pipe`, `signal`, `sigprocmask`, `kill`, `getcwd`, `gettimeofday`, `times`, `uname`, `getppid`, `nanosleep`, `setsockopt`/`getsockopt`/`getsockname`, `getdents64`, `ioctl`, `poll`/`ppoll`, `select`/`pselect6`, `futex`, `socket`, `connect`, `accept`, `bind`, `recvfrom`, `sendto`, `recvmsg`/`sendmsg`, `signalfd` — bounce or in-place read | `01f1f47` `abb61b1` `f4046e3` |
| **C** VFS bounce | `fd_read`/`fd_write` chunked into 64 KiB bounce buffers for VFS, DEV, pipe, socket, tty; FS callbacks never touch the user pointer; pipe three-phase (compute → reserve → copy) + `read_busy` reservation; socket rx success-only commit; tty post-block `_ft` | `e73c47c` `80eab1a` |
| **signal** | `do_signal_delivery` writes the user trampoline frame via `copy_to_user_ft`; `SYS_sigreturn` reads the saved frame via `copy_from_user_ft`; both cross-page safe (pml4 walked per page); keep pending if fault | `e73c47c` |
| **kernel selftest** | `kernel/selftest/test_uaccess.c` (17 cases): synthetic pml4 walker, cross-page non-adjacent pages, longjmp path, no-short-count, `_ft_res` cleanup double | `f8e056c` `115594b` |

The audit self-test (`KERNEL_SELFTEST=1`) runs all 17 cases during boot; the user-space systest (199 cases) remains the primary regression.

## Linux ABI compatibility layer (`kernel/syscall/compat/`)

OS01 provides an isolated compatibility layer for executing Linux x86_64 binaries (marked with `PF_LINUX_ABI` in `current->flags`).

- **Single standard**: OS01 native syscall ABI (`kernel/include/uapi/syscall.h`) is the sole authoritative standard. Linux syscalls are dynamically remapped into OS01 syscalls.
- **Safety**: Mapping table uses `int16_t` (`compat_syscall_nr_t`) with `_Static_assert` compile-time overflow protection.
- **Unmapped / Unsupported**: Any out-of-range, unmapped or unsupported Linux syscall number strictly returns `-ENOSYS` (-38) rather than falling through to native handlers.
- **ABI activation**: Triggered by `elf_detect_abi()` in `kernel/arch/x86_64/fs/elf.c` inspecting `PT_NOTE` (`NT_GNU_ABI_TAG`, OS=0). Strictly avoids inspecting `PT_INTERP` so that native dynamic linking is decoupled from Linux ABI compatibility.
- **File structure**:
  - `kernel/include/syscall/compat.h`: Public facade header.
  - `kernel/syscall/compat/dispatch.c`: Dispatch router & `-ENOSYS` sentinels.
  - `kernel/syscall/compat/table_x86_64.c`: 16-bit mapping table.
  - `kernel/syscall/compat/proc.c`: Process & signal domain adapters (`rt_sigaction` → `SYS_sigaction`, `rt_sigqueueinfo` → `SYS_sigqueue`, `wait4`; `wait4`'s `rusage` argument is forwarded and filled from the reaped child's tick counters).
  - `kernel/syscall/compat/fs.c`: Filesystem domain adapters.

---

## roadmap P5 ABI 扩展 / 兼容性缺口（技术底账）

> roadmap P5 只保留状态指针；各缺口的现状、证据与剩余范围记在此处。
> 缺口口径 = syscall 表 + libc 接口面 + 兼容层三处的全量对比（2026-11-28 复核）。

### 动态链接器（T1/T2/T3/T4 已闭环，双架构）

依赖链：`ELF loader ✅ → 动态链接器 T1 ✅（exec PT_INTERP）→ T2 ✅（符号重定位 / DT_NEEDED 装载）→ T3 ✅（共享 libc + MAP_PRIVATE file-backed 装库）→ T4 ✅（aarch64 对齐，2026-12-05）→ DYNLINK-M1–M4 ✅（2026-12-26）→ Alpine apk/musl`；旁支：`ospkg ✅（2026-12-10，static-PIE 原生包管理客户端，走自有索引 / 包格式，**不等价于** apk 仓库兼容）`。

**已闭环（T1–T4）**：T1/T2/T3（2026-11-28，x86_64）与 **T4 aarch64 对齐（2026-12-05）**——aarch64 侧 `kernel/arch/aarch64/fs/user_elf.c:144` 接受 `PT_INTERP` 段并做路径与尺寸校验（此前 aarch64 全静态、遇 `PT_INTERP` 直接拒绝），`kernel/arch/aarch64/memory/user_image.c:350` 的解析入口放行动态映像、demand-fill 支持 `PROT_READ|PROT_EXEC`；`libc.so` / `ld.so` 随**每个 aarch64 镜像**发布（`config/rootfs.mk` 的 `ROOTFS_INTERP_FILES` 与 `mk/components/user.mk` 的 `USER_INTERP_RUNTIME` 同时覆盖 `aarch64-none-elf`，此前只对 x86_64 生效）；systest 侧 T1/T2/T3/T3B 动态链接夹具（`user/systest/fixtures/{interp_probe.c,t2_main.c,dyn_hole.c}` + `interp_entry.S`）在 aarch64 启用并跑通 QEMU E2E。用户程序侧标准 flat 程序与目录程序改链 `libc.so`（`user/Makefile` 的 `USER_DYNAMIC_LDFLAGS`），另新增共享 `libm.so` / `libgfx.so` / `libwm.so` / `libui.so`。

动态主程序的 `RELATIVE` 由内核应用，`GLOB_DAT`、`JUMP_SLOT` 和零加数的绝对地址重定位由 `ld.so` 解析。SQLite3 和 TinyCC 用后者初始化函数指针表，x86_64 使用 `R_X86_64_64`，aarch64 使用 `R_AARCH64_ABS64`。这两种绝对地址记录限于带 `PT_INTERP` 的主程序，要求非零符号索引和可写、不可执行的目标槽。加载器向标准错误输出诊断和调试标记。

**已闭环（DYNLINK-M1–M4，2026-12-26）**（spec/plan 见 `docs/superpowers/specs/2026-12-25-dynlink-*` 与 `docs/superpowers/plans/2026-12-25-dynlink-*`）：

- **M1 搜索路径与容量**：内核 ELF 与 `ld.so` 支持 `DT_GNU_HASH` 与 SYSV `DT_HASH`；相对 `DT_NEEDED` 按 `DT_RPATH`（无 `DT_RUNPATH` 时）→ `LD_LIBRARY_PATH`（`AT_SECURE != 0` 时忽略）→ `DT_RUNPATH` → `/lib:/usr/lib` 搜索并展开 `$ORIGIN`，以 `(st_dev, st_ino)` + `DT_SONAME` 去重；DSO 表按页 `mmap` 动态扩容（封顶 256 DSO、单镜像 64 `DT_NEEDED`）。
- **M2 重定位与生命周期**：共享库 `ABS64` 非零 addend、`COPY`、弱未定义符号、`IRELATIVE`、`PT_GNU_RELRO`；`DT_INIT`/`DT_FINI`/`DT_INIT_ARRAY`/`DT_FINI_ARRAY`/`DT_PREINIT_ARRAY` 与版本表标签宽容；`os01_rtld_ops` 常驻契约配合 `libc` `__cxa_atexit`/`__cxa_finalize` 实现拓扑序构造与逆序析构。
- **M3 运行时加载**：`<dlfcn.h>` 的 `dlopen`/`dlsym`/`dlclose`/`dlerror`/`dladdr` 合入 `libc.so`（sysroot 提供空 `libdl.a` 桩），`RTLD_LAZY` 按 Eager 策略立即绑定（同 `RTLD_NOW`），支持 `RTLD_LOCAL`/`RTLD_GLOBAL`/`RTLD_DEFAULT`/`RTLD_NEXT`/`RTLD_NOLOAD`/`RTLD_NODELETE`、非致命失败回滚、引用计数卸载与 `ld.so` futex 递归锁。
- **M4 共享库 TLS**：统一 `os01_tcb_t` 与双架构 TLS ABI（x86_64 Variant II / AArch64 Variant I），带 `PT_INTERP` 的动态程序由 `ld.so` 负责全部 `PT_TLS`、每线程 DTV 与 `DTPMOD`/`DTPOFF`/`TPOFF`/AArch64 `R_AARCH64_TLSDESC` 重定位，`__tls_get_addr` 与 `pthread_create`/退出回收联调。

验收：宿主 `test_ldso_units` / `test_elf_load_4k` 与双架构 QEMU `systest` `exec_dyn_m1`–`exec_dyn_m4` 全绿。

**剩余范围**（两架构同缺）：

- **解释器 ABI 裁决**（T3 落档）：GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`
  （`kernel/arch/x86_64/sched/exec.c` 的 spawn/exec 路径均经 `x86_exec_interp_abi_ok()`
  `kernel/include/arch/x86_64/elf_image.h` 校验）。打开 GNU-note 动态二进制前
  须先裁决「解释器任务级 ABI 分流」——int80 按任务级 `PF_LINUX_ABI` 分流会把 ld.so 原生 syscall 路由进 compat 表。
- **lazy PLT**：未做；`RTLD_LAZY` 按已拍板的 Eager 策略立即绑定（属设计取舍而非缺口）。

设计 spec / plan 与完整闭环记录见 `docs/superpowers/specs/2026-11-2{7,8}-*`、`docs/superpowers/specs/2026-12-25-dynlink-*` 与 `docs/changelog.md` 2026-11-27 / 2026-11-28 / 2026-12-26 条目。

### 信号语义缺口

| 项 | 现状与证据 | 剩余范围 |
|----|------------|----------|
| `rt_sigaction` | **已闭环（2027-01-02）**：原生 `SYS_sigaction`(104) 与 `SYS_sigqueue`(105) 落地，Linux 兼容层 `rt_sigaction`(13) 与 `rt_sigqueueinfo`(129) 分别直连原生实现；统一 0-indexed `SIG_BIT` 覆盖 1..64（`NSIG=65`、`SIGRTMIN=34`..`SIGRTMAX=64`，每任务 `sigq[32]` FIFO + `-EAGAIN`）；双架构实现 `SA_RESTART` 自动重启（`x86_64` `rip -= 2`/`orig_rax` 与 `aarch64` `elr_el1 -= 4`/`orig_x0`，定时等待类 syscall 不重启）、`SA_SIGINFO` 128B `siginfo_t`（`si_value`）、`SA_NODEFER`/`SA_RESETHAND`，通过双架构 QEMU `systest`、`KERNEL_LOCKDEP=1` 与 260 项 `hosttests` 验收，见 [`../superpowers/specs/2027-01-02-rt-sigaction-design.md`](../superpowers/specs/2027-01-02-rt-sigaction-design.md) | — |
| **作业控制** | **已闭环（2026-12-27）**：内核 `TASK_STOPPED` 停滞/恢复状态机、`waitpid` 原生 `WUNTRACED=4`/`WCONTINUED=8` 与 Linux 兼容层 `compat_sys_wait4` `WUNTRACED(2)->OS01(4)` 映射、孤儿进程组 `SIGHUP+SIGCONT`、PTY 控制终端 `VSUSP` 与后台 `SIGTTIN`/`SIGTTOU`（含 `TOSTOP` 与 `tcsetattr` 参数设置类调用）、`/bin/os01-sh` `jobs`/`fg`/`bg`/`&`，以及双架构 `test-job-control-e2e` / `test-aarch64-job-control-e2e`（含 `KERNEL_LOCKDEP=1`）均已通过，见 [`../superpowers/reports/2026-12-27-job-control-report.md`](../superpowers/reports/2026-12-27-job-control-report.md) | — |

**已具备**：setpgid/setsid/getpgid/getsid ✅、tcgetpgrp/tcsetpgrp ✅、tty ISIG + VINTR/VQUIT ✅、kill pid=0/-pid/-1 ✅、SIGWINCH 派发 ✅（PTY master `TIOCSWINSZ` 尺寸变化时 `signal_pgrp(pgrp, SIGWINCH)` 派发到前台进程组，`kernel/tty/pty.c:149`）、双架构 signal 帧 FPU 保存/恢复 ✅（aarch64 816 B 帧 + x86_64 720 B 帧 `fp[512]@208`）。
注意**未收到 SIGWINCH 时默认动作仍是忽略**（`SIG_DFL` ignore，见 [../signal/signal.md](../signal/signal.md)）。

### 进程与线程模型缺口

| 项 | 现状与证据 | 剩余范围 |
|----|------------|----------|
| **clone / pthread** | ✅ 已闭环：原生 1:1 线程（`SYS_thread_create`(93) / `SYS_gettid`(94) / `SYS_thread_exit`(95) / `SYS_sched_yield`(96) / `SYS_tgkill`(97) + `FUTEX_WAIT_TIMEOUT`）；Linux 兼容 `SYS_clone`(nr 56) 同时支持 fork 等价模式与线程模式（`CLONE_VM\|CLONE_FILES\|CLONE_SIGHAND\|CLONE_THREAD` 及 `CLONE_FS`/`CLONE_SYSVSEM`/`CLONE_SETTLS`/`CLONE_PARENT_SETTID`/`CLONE_CHILD_SETTID`/`CLONE_CHILD_CLEARTID`/`CLONE_DETACHED`，经 `sched_clone_thread()` 复制父帧并切到 `child_stack`）；用户态补齐 `pthread_rwlock_*`、`pthread_barrier_*`、`pthread_atfork`（经 `libc/unistd/fork.c` 调度）与无名 POSIX 信号量（`<semaphore.h>` / `sem_*`） | —（命名信号量与非线程 `CLONE_*` 组合按需扩展） |
| **FIFO 命名管道** | 仅有 pipe 的**合成 stat** `S_IFIFO`（`kernel/syscall/sys_fs.c:670`，PTY 分支 `:668`）；**无 mkfifo**（`kernel/`、`libc/`、`user/` 零命中） | `S_IFIFO` 真实语义 + `mkfifo` syscall |

### 文件系统接口缺口

| 项 | 现状与证据 | 剩余范围 |
|----|------------|----------|
| **`/proc` 完善** | ✅ 已闭环：新增 `/proc/<pid>/stat`（Linux 风格 1..24 字段单行摘要：`pid`/`(comm)`/`state`/`ppid`/`pgrp`/`sid`/`utime`/`stime`/`priority`/`starttime`/`rss`）与 `/proc/<pid>/cmdline`（`exec` 时由 `task_cmdline_apply_exec()` 按 NUL 分隔序列化、`fork` 继承）；`/proc/<pid>/status` 补齐 `UTimeTicks`/`STimeTicks` 与 `SigPnd`/`SigBlk`/`SigIgn`/`SigCgt`（16 位十六进制掩码）；per-open `/proc/<pid>/maps`、全局 `/proc/stat`、`/proc/platform` 与 `/proc/boot_id` 维持现有契约 | — |
| **`/proc/platform` / `/proc/boot_id`** | ✅ 已就绪（2026-12-10 随 `ospkg` 落地）：`/proc/platform` 返回架构-板卡元组（`kernel/fs/procfs.c:617-618` 的 `arch_platform_name()`，缺省 `unknown`），`/proc/boot_id` 是单次启动唯一标识（`kernel/fs/procfs.c:347-372`，启动期生成、不依赖 RTC / NTP 校时） | —（平台标识，不属 per-pid 内容） |
| **用户态挂载入口** | ✅ 已闭环（USBHP-5）：`SYS_mount`=101 支持 `ext2`/`fat32`/`tmpfs`/`procfs`/`devfs` 与 `MS_RDONLY`，`SYS_umount2`=102 支持 `-EBUSY` 检查、`MNT_FORCE` 与 `MNT_DETACH`；配套 libc 封装与 `/bin/mount`、`/bin/umount` | — |

### 网络与 TLS 缺口

| 项 | 现状与证据 | 剩余范围 |
|----|------------|----------|
| **AF_UNIX / socketpair** | **流式 AF_UNIX + `SCM_RIGHTS` + `memfd_create` 已闭环**：匿名首版（`SYS_socketpair = 89`）与 GUI-5a 命名 `AF_UNIX` `SOCK_STREAM`（`kernel/fs/unix_socket.c`）均已落地；`SYS_sendmsg`(90)/`SYS_recvmsg`(91) 支持 `SCM_RIGHTS` 文件描述符传递，`SYS_memfd_create`(92) + 文件封存（`F_SEAL_SHRINK`/`GROW`/`WRITE`/`SEAL`）已落地并接入 `user/wm`/`libwm`。**剩余**：抽象地址、数据报（`SOCK_DGRAM`） | —（流式与 FD 传递已落地） |
| **HTTPS / TLS** | **首版已闭环（2026-12-13）**：路线裁决冻结为 BusyBox 1.36 内建 TLS（`CONFIG_TLS=y` / `CONFIG_FEATURE_WGET_HTTPS=y`），`libmbedtls.a` 仍只入库不链接（`ospkg` 仅复用其 SHA-256）。x86_64 网络套件新增 `wget_https`：guest 从 `10.0.2.2:18443` 下载 `OS01 HTTPS test\n`，host fixture 记录本轮 TLS 请求，`make test-qemu SUITE=network` 以 `13 passed` 为门禁。os01-packages 已为 curl 启用 mbedTLS 客户端配置（PSA Crypto、`FS_IO`、OS01 `getrandom`）与 HTTPS 后端并合入 `ca-certificates`，镜像已纳入 `/bin/curl` 与默认 CA bundle；CURL-5/CURL-6 的双架构 QEMU 受控 HTTPS/CA 验收（可信证书、默认 CA/`--cacert`、未知 CA/过期证书/主机名不匹配失败与最小 mbedTLS 探针）已闭环（`test-curl-tls`）。aarch64 网络套件覆盖 12 项，BusyBox wget HTTPS 按需验证 | —（首版已落地） |

### libc 侧相关缺口

POSIX 正则引擎未实现（`libc/include/regex.h` 为桩头，`regcomp`/`regexec` 全空转）、`glob` 为返回
`GLOB_NOMATCH` 的桩（`libc/stdlib/glob.c:5-12`）、`fnmatch` 仅消费 `FNM_NOESCAPE`
（`libc/string/fnmatch.c:12` 的 `(void)flags;`，消费点 `:55`）。详见 [../libc/libc.md](../libc/libc.md)。
