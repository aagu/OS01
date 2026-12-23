# 进程系统调用权限单向收紧（`os01_pledge` v1）设计方案

> **日期**：2026-12-22  
> **对应路线图**：`docs/roadmap.md` — 「其他 OS 设计借鉴」P1：让用户程序主动收紧系统调用权限  
> **状态**：已评审通过（`APPROVE`）

---

## 1. 背景与目标

OS01 当前在进程级权限边界上已具备 POSIX UID/GID 与 `RLIMIT_NOFILE`，但尚无类似 OpenBSD `pledge(2)` 的**单向能力收紧机制**。根据 `docs/roadmap.md` 的 P1 定义，v1 的目标是建立一条最小、统一、不可逆的进程权限收紧路径：

1. **单向收紧（Monotonic Narrowing）**：进程启动时拥有完整权限；打开所需输入文件后，可主动调用 `os01_pledge()` 放弃后续按路径打开文件的能力（`SYS_open`、`SYS_openat`），且一旦放弃，无法通过再次调用恢复。
2. **统一策略入口**：原生系统调用与 Linux 兼容入口共享同一策略判定点（`syscall_dispatch()`），不出现绕过路径。
3. **跨生命周期继承**：权限收紧状态跨 `fork()` 与 `exec()` 继承，并在同进程多线程（`thread_group_t`）间共享一致。
4. **首版验证范围**：以 `user/systest` 作为首个调用方完成双架构（`x86_64` 与 `aarch64`）端到端验收；不修改既有业务服务行为。

---

## 2. UAPI 与 libc ABI 设计

### 2.1 系统调用号

- `kernel/include/uapi/syscall.h`：`#define SYS_pledge 100`
- `libc/include/sys/syscall.h`：同步定义 `#define SYS_pledge 100`，并追加 `_Static_assert(SYS_pledge == 100, "SYS_pledge drift vs kernel/include/uapi/syscall.h");`。

### 2.2 权限位掩码（Allow-Mask）

新增 `kernel/include/uapi/pledge.h` 与 `libc/include/sys/pledge.h`（自包含 `#include <stdint.h>`）：

```c
#define OS01_PLEDGE_STDIO     (1ULL << 0)
#define OS01_PLEDGE_PATH_OPEN (1ULL << 1)
#define OS01_PLEDGE_ALL       (OS01_PLEDGE_STDIO | OS01_PLEDGE_PATH_OPEN)
```

- `OS01_PLEDGE_STDIO`：v1 保留的基础能力位（常规 I/O、进程控制、已打开 FD 读写等均受允许）。
- `OS01_PLEDGE_PATH_OPEN`：按路径打开文件能力，控制 `SYS_open` 与 `SYS_openat`。清除该位后，后续 `SYS_open` / `SYS_openat` 无论路径是否存在均在进入文件子系统前直接返回 `-EPERM`。

### 2.3 用户态接口

```c
int os01_pledge(uint64_t allow_mask, uint64_t flags);
```

- 参数语义：
  - `flags != 0` 或 `(allow_mask & ~OS01_PLEDGE_ALL) != 0`：返回 `-1`，`errno = EINVAL`。
  - 尝试恢复已被清除的权限位：返回 `-1`，`errno = EPERM`。
  - 幂等调用（请求掩码等于或更窄于当前剩余权限）：成功返回 `0`。
- `libc/unistd/pledge.c` 调用 `syscall2(SYS_pledge, allow_mask, flags)`，负返回值转 `errno = (int)(-ret)` 并返回 `-1`。
- `scripts/audit_libc_api.py` 在 `API_GROUP_HEADERS` 中注册 `"sys/pledge.h": ["os01_pledge"]`。

---

## 3. 内核状态模型与并发语义

### 3.1 零初始化安全的内部表示：`pledge_deny_mask`

内核内部存储**拒绝掩码** `uint64_t pledge_deny_mask`（而非允许掩码），使得 `memset(0)` 初始化的 `task_t` 与 `thread_group_t` 天然处于「无限制（全部允许）」状态，无需改动所有任务分配路径：

- 某位为 `0`：允许该能力；
- 某位为 `1`：已永久放弃该能力。

单向收紧运算为：
- `drop_mask = OS01_PLEDGE_ALL & ~allow_mask`
- 若 `(allow_mask & cur_deny) != 0`，说明调用方试图重新启用已放弃的位 → 返回 `-EPERM`。
- 否则原子 CAS 更新为 `next_deny = cur_deny | drop_mask`（仅增不减，严格单调）。

### 3.2 单线程与多线程共享语义

- 在 `task_t`（`kernel/include/sched/task.h`）与 `thread_group_t`（`kernel/include/sched/thread.h`）末尾各自新增 `uint64_t pledge_deny_mask;`。
- **单线程进程**（`tsk->tg == NULL`）：读写 `tsk->pledge_deny_mask`。
- **多线程进程**（`tsk->tg != NULL`）：
  - 在 `thread_group_ensure()` 持有 `task_list_lock` 临界区内、发布 `leader->tg` 之前，将 `leader->pledge_deny_mask` 同步复制到 `tg->pledge_deny_mask`，再以 `__ATOMIC_RELEASE` 发布 `leader->tg = tg`；
  - 此后 `task_pledge_get_deny_mask()` 与 `task_pledge_narrow()` 通过 `__atomic_load_n(&tsk->tg, __ATOMIC_ACQUIRE)` 识别线程组并直接原子读写 `tg->pledge_deny_mask`（不解引用 `tg->leader`，避免 leader 先退出时的生命周期风险）。

### 3.3 生命周期继承

- **`fork()`**：`sched_fork_task_prepare()` 调用 `task_pledge_inherit(tsk, ctx->parent)`，将父进程（或其 `tg`）当前的 `pledge_deny_mask` 复制到子进程独立的 `tsk->pledge_deny_mask`，后续父子各自收紧互不影响。
- **`thread_create()`**：`sched_thread_task_prepare()` 调用 `task_pledge_inherit(tsk, parent)`；线程加入 `tg` 后统一读取 `tg->pledge_deny_mask`。
- **`exec()`**：`sched_exec_commit_prepared()` 复用原 `task_t`（及 `tg`）且不清除 `pledge_deny_mask`，因此替换后的新程序（包括 Linux 兼容 ELF）严格继承原限制。

---

## 4. 统一策略拦截点与 Linux 兼容路径

### 4.1 统一拦截点：`syscall_dispatch()`

在 `kernel/syscall/dispatch.c` 中：
1. 将 `syscall_table` 扩展至 `[SYS_pledge + 1]`，并在 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE` 块内注册 `[SYS_pledge] = { sys_proc_dispatch, "pledge" }`。
2. 在 `syscall_dispatch()` 中，先校验 `syscall_has_handler(ctx->nr)`（未实现号仍返回 `-ENOSYS`），随后调用：
   ```c
   if (!syscall_pledge_allowed(ctx->nr))
       return -EPERM;
   ```
   若当前任务（或其 `tg`）的 `pledge_deny_mask` 置位 `OS01_PLEDGE_PATH_OPEN` 且 `ctx->nr` 为 `SYS_open` 或 `SYS_openat`，直接返回 `-EPERM`，不进入 VFS handler。

### 4.2 Linux 兼容入口一致性

`kernel/syscall/compat/dispatch.c` 与 `table_x86_64.c` 将 Linux `open`（nr `2`）映射为 `SYS_open`、Linux `openat`（nr `257`）映射为 `SYS_openat`、Linux `read`（nr `0`）映射为 `SYS_read`，均直接经 `syscall_dispatch(ctx)` 分派；少量自定义 adapter（`rt_sigaction`、`wait4`、`prlimit64`）不涉及路径打开。因此 Linux 兼容程序与原生程序共享完全一致的策略判定点，无需在 compat 层重复实现检查。

### 4.3 Host-Test 安全性

在 `OS01_HOST_TEST` 构建下，`arch_current_task()` 在 `host_test_current == NULL` 时会回退到 `rsp & ~(STACK_SIZE - 1)` 导致解引用无效地址。因此 `kernel/sched/pledge.c` 在 `#ifdef OS01_HOST_TEST` 下通过弱符号 `extern task_t *host_test_current __attribute__((weak));` 读取当前任务：未定义或为 `NULL` 时视作无限制放行，保证所有未挂载 `task_t` 的宿主单测零侵入通过。

---

## 5. 验证策略

1. **API 审计与双架构 libc**：`scripts/audit_libc_api.py --audit`、`x86_64-clang` 与 `aarch64-clang` `make lib`。
2. **Host-Tests**：
   - 新增 `hosttests/cases/test_pledge.c`（全状态机、单调性、非法参数、`fork` 隔离、`thread_group_t` 共享收紧）。
   - 扩展 `test_syscall_dispatch.c`（全表 + AArch64 subset）与 `test_compat_linux.c`（Linux `nr=2`/`nr=257` 返回 `-EPERM`，`nr=0` 放行）。
   - 更新 `test_sched_fork.c`、`test_thread_group.c` 及 `sched_fork_test_runtime.h`。
   - 全量 `test-host` 与 `check-test-catalog`。
3. **双架构 `systest` 与 QEMU E2E**：
   - `user/systest` 新增 `pledge_path_open`（双架构）与 `pledge_linux_abi_compat`（`x86_64`），并登记 `qemutests/aarch64_systest.py`。
   - 双架构内核（`x86_64-clang`、`aarch64-clang` `qemu-virt`/`rpi5`/`dragon-q8b`）、UEFI 与 `OS01_SYSTEST=1` 构建及 headless QEMU 验收。
