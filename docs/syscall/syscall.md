# Syscall interface

System calls use `int $0x80` with syscall number in `rax` and arguments in `rdi`, `rsi`, `rdx`, `r10`, `r8`, `r9`. Up to 6 arguments via the `syscall6()` wrapper. Return value in `rax`. 77 syscalls total (0..76).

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
| 52 | `SYS_socket` | rdi=domain, rsi=type, rdx=protocol | Create socket (AF_INET; SOCK_STREAM/SOCK_DGRAM) |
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

## Definitions

Syscall numbers are duplicated in two locations — both must stay in sync:
- `kernel/include/uapi/syscall.h` (kernel)
- `libc/include/sys/syscall.h` (user)

## User-space invocation

The libc `syscall()` inline function in `<sys/syscall.h>` wraps the `int $0x80` invocation:

```c
static inline int64_t syscall(uint64_t nr, uint64_t arg1, uint64_t arg2, uint64_t arg3) {
    int64_t ret;
    __asm__ __volatile__(
        "int $0x80"
        : "=a"(ret)
        : "a"(nr), "D"(arg1), "S"(arg2), "d"(arg3)
        : "memory"
    );
    return ret;
}
```

A `syscall6()` variant passes args 4–6 via `r10`, `r8`, `r9` for syscalls needing more than 3 arguments (e.g. `SYS_mmap`).

Higher-level libc functions (`read()`, `exec()`, etc.) call these wrappers.

## Kernel-side dispatch

`kernel/arch/x86_64/intr/trap.c::do_system_call()` is the x86_64 entry adapter. It preserves the Linux x86_64 number translation for `PF_LINUX_ABI` processes, decodes `rax` plus `rdi/rsi/rdx/r10/r8/r9` into `syscall_ctx_t`, and calls the number-indexed table in `kernel/syscall/dispatch.c`. Each table entry keeps its handler and strace name together. `kernel/syscall/*.c` handlers consume the decoded context and stay independent of per-architecture register layouts.

The adapter writes the handler result to `rax` unless `sigreturn` successfully restored a saved frame and set `suppress_writeback`. After the syscall, it delivers pending signals only when the saved frame has user CPL=3. Return goes through `ret_from_exception` → `RESTORE_ALL` → `iretq`.

Out-of-range numbers return `-EINVAL`; every number the UAPI defines now has a handler. The UAPI table covers 0..92; all 93 numbers have handlers. Changing the Linux ABI translation table, its signed 8-bit representation, or unknown-number conventions is deferred to ARCH-2.

## 跨架构共享 syscall 表（2026-11-12）

`kernel/syscall/dispatch.c` 只有**一张** `syscall_table`。AArch64 不维护第二张分派表，
而是用 `OS01_SYSCALL_A64_SUBSET=1` 编译**同一张表**，只隐藏未编入的表项：

```c
static const syscall_entry_t syscall_table[SYS_setrlimit + 1] = {
    /* 共享区（两个架构都服务） */
    [SYS_exit]         = { sys_native_exit,         "exit" },
    [SYS_getpid]       = { sys_native_getpid,       "getpid" },
    [SYS_getppid]      = { sys_native_getppid,      "getppid" },
    [SYS_clock_gettime]= { sys_native_clock_gettime,"clock_gettime" },
    [SYS_brk]          = { sys_mm_dispatch,         "brk" },
    [SYS_mmap]         = { sys_mm_dispatch,         "mmap" },
    [SYS_mprotect]     = { sys_mm_dispatch,         "mprotect" },
    [SYS_munmap]       = { sys_mm_dispatch,         "munmap" },
    [SYS_fork]         = { sys_native_fork,         "fork" },
    [SYS_waitpid]      = { sys_native_waitpid,      "waitpid" },
    [SYS_exec]         = { sys_native_exec,         "exec" },
    [SYS_kill]         = { sys_native_kill,         "kill" },
    [SYS_signal]       = { sys_native_signal,       "signal" },
    [SYS_sigprocmask]  = { sys_native_sigprocmask,  "sigprocmask" },
    [SYS_sigreturn]    = { sys_native_sigreturn,    "sigreturn" },
#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_VFS
    /* fs 组（arch-neutral sys_fs.c）：x86 无条件服务，aarch64 随 VFS 门服务 */
    [SYS_write]        = { sys_fs_dispatch,         "write" },
    [SYS_read]         = { sys_fs_dispatch,         "read" },
    [SYS_open]         = { sys_fs_dispatch,         "open" },
    /* … 共 32 项，见 kernel/syscall/dispatch.c:64-97 */
#endif
#ifndef OS01_SYSCALL_A64_SUBSET
    /* x86_64 独有 */
    ...
#endif
};
```

- **当前 aarch64 服务 47 项**：
  - **4 项 native**：`exit` / `getpid` / `getppid` / `clock_gettime`
  - **4 项 VM**：`brk` / `mmap` / `mprotect` / `munmap`
  - **7 项进程/信号**：`fork` / `waitpid` / `exec` / `kill` / `signal` / `sigprocmask` / `sigreturn`
  - **6 项 misc/msync**（`OS01_HAS_USERSPACE` 下编入）：`putchar` / `getrandom` / `sync` / `reboot` / `uname` / `msync`
  - **4 项 time**：`time` / `gettimeofday` / `nanosleep` / `times`
  - **2 项 rlimit**：`getrlimit` / `setrlimit`
  - **5 项 proc**：`umask` / `setpgid` / `getpgid` / `setsid` / `getsid`
  - **`futex`** 1 项
  - **38 项 fs 组**（随 `OS01_HAS_VFS` 一起编入，2026-11-18 起）：`write` / `read` /
    `open` / `close` / `dup` / `dup2` / `pipe` / `chdir` / `getcwd` / `stat` / `fstat` /
    `lseek` / `fcntl` / `ioctl` / `getdents64` / `access` / `unlink` / `mkdir` / `rmdir` /
    `rename` / `truncate` / `ftruncate` / `chmod` / `fchmod` / `poll` / `ppoll` /
    `select` / `pselect6` / `symlink` / `readlink` / `lstat` / `fstatat` / `fsync` /
    `readv` / `writev` / `openat` / `dup3` / `pipe2`
  - **合计 71 项**（2026-11-28 复核）。net 组 13 项与 `arch_prctl` 1 项仍隐藏
    （`kernel/syscall/dispatch.c:132-153`）。
- **x86_64 全表 93 项**（`kernel/include/uapi/syscall.h` 定义 `SYS_*` 0..92 无空洞），
  全部表项都有 handler，**实际可达 93 项**；
  与 aarch64 的缺口恒为 **14 项** = 网络 13 + `arch_prctl` 1。
- **arch-neutral 的 native handler**：`exit` / `getpid` / `getppid` / `clock_gettime`
  抽到 `kernel/syscall/sys_native.c`，它们不访问寄存器帧（参数由 `syscall_ctx_t` 携带），
  因此两个架构可共用。`clock_gettime` 复用既有的 clock-id 检查与 `copy_to_user_ft()` 语义。
- **`SYS_fork`** 由 `sys_native.c` 提供，COW 写路径与 clone 事务跨架构共享。
- **退出走架构门面**：`kernel/include/arch/syscall.h` 声明 `arch_syscall_exit(status)`；
  x86_64 实现写 `current->exit_code` 后调用 `do_exit()`，若 `do_exit()` 意外返回则屏蔽 IRQ
  并停机，绝不返回用户态。aarch64 的实现随 SVC 接线落地。
- **VM 四项**：`sys_mm_dispatch` 的 x86 分支保留既有 `do_*` / `mm_set_brk` 路径，
  aarch64 分支委派给 `arch_syscall_user_vm()`；`SYS_futex` 留在 x86 独有区。

宿主用例 `test_syscall_dispatch` 从**同一份源码**同时证明 x86 全表与 AArch64 子集两种配置。
闭环记录见 `docs/changelog.md` 2026-11-12 条目；aarch64 用户态整体现状见
[arch.md](../arch.md#aarch64-用户态现状m42026-11-11--2026-11-18-闭环)。

## Known bug

`SYS_putchar` → `color_printk` shares a static 4KB buffer with `serial_printk`. Repeated spawn of programs using framebuffer I/O (like `/init.elf` with `printf`) can corrupt the buffer during concurrent use, causing crashes on the 3rd–4th spawn. See [[spawn-ud-crash-syscall-prefault]].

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
  - `kernel/syscall/compat/proc.c`: Process & signal domain adapters (`rt_sigaction`, `wait4`; `wait4`'s `rusage` argument is forwarded and filled from the reaped child's tick counters).
  - `kernel/syscall/compat/fs.c`: Filesystem domain adapters.

---

## roadmap P5 ABI 扩展 / 兼容性缺口（技术底账）

> roadmap P5 只保留状态指针；各缺口的现状、证据与剩余范围记在此处。
> 缺口口径 = syscall 表 + libc 接口面 + 兼容层三处的全量对比（2026-11-28 复核）。

### 动态链接器（T1/T2/T3/T4 已闭环，双架构）

依赖链：`ELF loader ✅ → 动态链接器 T1 ✅（exec `PT_INTERP`）→ T2 ✅（符号重定位 / DT_NEEDED 装载）→ T3 ✅（共享 libc + MAP_PRIVATE file-backed 装库）→ T4 ✅（aarch64 对齐，2026-12-05）→ Alpine apk/musl`；旁支：`ospkg ✅（2026-12-10，static-PIE 原生包管理客户端，走自有索引 / 包格式，**不等价于** apk 仓库兼容）`。

**已闭环**：T1/T2/T3（2026-11-28，x86_64）与 **T4 aarch64 对齐（2026-12-05）**——aarch64 侧 `kernel/arch/aarch64/fs/user_elf.c:144` 接受 `PT_INTERP` 段并做路径与尺寸校验（此前 aarch64 全静态、遇 `PT_INTERP` 直接拒绝），`kernel/arch/aarch64/memory/user_image.c:350` 的解析入口放行动态映像、demand-fill 支持 `PROT_READ|PROT_EXEC`；`libc.so` / `ld.so` 随**每个 aarch64 镜像**发布（`config/rootfs.mk` 的 `ROOTFS_INTERP_FILES` 与 `mk/components/user.mk` 的 `USER_INTERP_RUNTIME` 同时覆盖 `aarch64-none-elf`，此前只对 x86_64 生效）；systest 侧 T1/T2/T3/T3B 动态链接夹具（`user/systest/fixtures/{interp_probe.c,t2_main.c,dyn_hole.c}` + `interp_entry.S`）在 aarch64 启用并跑通 QEMU E2E。用户程序侧标准 flat 程序与目录程序改链 `libc.so`（`user/Makefile` 的 `USER_DYNAMIC_LDFLAGS`），另新增共享 `libm.so` / `libgfx.so` / `libgui.so`。

动态主程序的 `RELATIVE` 由内核应用，`GLOB_DAT`、`JUMP_SLOT` 和零加数的绝对地址重定位由 `ld.so` 解析。SQLite3 和 TinyCC 用后者初始化函数指针表，x86_64 使用 `R_X86_64_64`，aarch64 使用 `R_AARCH64_ABS64`。这两种绝对地址记录限于带 `PT_INTERP` 的主程序，要求非零符号索引和可写、不可执行的目标槽。加载器向标准错误输出诊断和调试标记。

**剩余范围**（两架构同缺）：

- **dlopen / dlsym**：未实现。
- **GNU hash**：库侧严格拒绝（只支持 SYSV `DT_HASH`），主镜像侧容忍 T1 默认风格产物。
- **`.so` 内 TLS**：未实现。
- **lazy PLT**：未做（当前 eager 绑定）。
- **解释器 ABI 裁决**（T3 落档）：GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`
  （`kernel/arch/x86_64/sched/exec.c:548-556` spawn 路径、`:786-790` exec 路径，判定函数
  `x86_exec_interp_abi_ok()` `kernel/include/arch/x86_64/elf_image.h:51-54`）。打开 GNU-note 动态二进制前
  须先裁决「解释器任务级 ABI 分流」——int80 按任务级 `PF_LINUX_ABI` 分流会把 ld.so 原生 syscall 路由进 compat 表。

设计 spec / plan 与完整闭环记录见 `docs/superpowers/specs/2026-11-2{7,8}-*` 与 `docs/changelog.md` 2026-11-27 / 2026-11-28 条目。

### 信号语义缺口

| 项 | 现状与证据 | 剩余范围 |
|----|------------|----------|
| `rt_sigaction` | Linux 兼容层的 `rt_sigaction` 只是转发到旧 `SYS_signal` 的 ABI shim（`kernel/syscall/compat/proc.c:11-19`：校验 `args[3]!=8` → `-EINVAL`，再改写 `ctx->nr = SYS_signal`）；内核无原生 `SYS_sigaction`（`kernel/syscall/dispatch.c:57` 只有 `SYS_signal`）。**载体已有**：`kernel/syscall/sys_native.c:344-385` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，`kernel/arch/x86_64/intr/trap.c:1052-1053` 合入 `sa_mask`，`libc/signal/sigaction.c` 是真实 `sigaction()` 入口（强制 `sa_restorer = sigreturn_trampoline`）——但**三项语义 0/3** | `SA_RESTART` 语义（内核全树零消费）、`si_value`（字段不存在）、实时信号（`NSIG 32`，`kernel/include/uapi/time.h:87`，无 `SIGRTMIN`/`SIGRTMAX`） |
| **作业控制（剩余部分）** | `TASK_STOPPED` 定义于 `kernel/include/sched/task.h:72`，但**内核无任何置位点**（全仓仅 3 处出现：`task.h:72` 定义、`kernel/fs/procfs_snap.c:82` 读、`kernel/sched/diag.c:54` 读/分支）；`kernel/tty/tty.c:167-171` 明确 `// SIGTSTP not implemented: just drop the char.`。**控制终端与前台进程组语义已具备**：`kernel/include/tty/tty.h:52-53` 的 `fg_pgrp`、`kernel/fs/devfs.c:696-698` 打开 `/dev/tty*` 时默认 `fg_pgrp = current->pgrp`、`kernel/tty/tty.c:440-442` 的 `tcsetpgrp`、`kernel/syscall/sys_proc.c:82-92` 的 `SYS_setpgid` 自动同步；对前台进程组派发 SIGINT/SIGQUIT 已就位（`kernel/tty/tty.c:153-165`），guest 侧有 `user/systest/test_proc.c:710-731` 与 `test_time_poll.c:609-619` 覆盖 | **只剩 stop/continue 状态机 + SIGCONT 恢复语义 + shell 的 bg/fg/jobs**（控制终端与前台进程组无需重做） |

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
| **HTTPS / TLS** | **首版已闭环（2026-12-13）**：路线裁决冻结为 BusyBox 1.36 内建 TLS（`CONFIG_TLS=y` / `CONFIG_FEATURE_WGET_HTTPS=y`），`libmbedtls.a` 仍只入库不链接（`ospkg` 仅复用其 SHA-256）。x86_64 网络套件新增 `wget_https`：guest 从 `10.0.2.2:18443` 下载 `OS01 HTTPS test\n`，host fixture 记录本轮 TLS 请求，`make test-qemu SUITE=network` 以 `12 passed` 为门禁。**剩余**：aarch64 网络套件维持 11 项、不启用 HTTPS；mbedTLS 接入路线保持冻结 | —（首版已落地） |

### libc 侧相关缺口

POSIX 正则引擎未实现（`libc/include/regex.h` 为桩头，`regcomp`/`regexec` 全空转）、`glob` 为返回
`GLOB_NOMATCH` 的桩（`libc/stdlib/glob.c:5-12`）、`fnmatch` 仅消费 `FNM_NOESCAPE`
（`libc/string/fnmatch.c:12` 的 `(void)flags;`，消费点 `:55`）。详见 [../libc/libc.md](../libc/libc.md)。

