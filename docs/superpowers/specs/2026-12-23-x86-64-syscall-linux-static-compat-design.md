---
title: OS01 x86_64 SYSCALL/SYSRET 入口与最小静态 Linux 程序兼容设计
created: 2026-12-23
updated: 2026-12-23
type: spec
status: approved
tags: [osdev, x86_64, syscall, linux-abi, compat, smp]
related:
  - docs/superpowers/specs/2026-10-04-arch2-linux-abi-compat-design.md
  - docs/syscall/syscall.md
---

# OS01 x86_64 SYSCALL/SYSRET 入口与最小静态 Linux 程序兼容设计

## 1. 目标与范围

### 1.1 背景
ARCH-2 已将 Linux x86_64 ABI 兼容层抽离至 `kernel/syscall/compat/`，并通过 `PT_NOTE`（`NT_GNU_ABI_TAG`）为外部静态 Linux ELF 标记 `PF_LINUX_ABI`。但截至目前，**没有任何未经修改的真实 Linux x86_64 二进制程序能在 OS01 上运行**，原因包括：
1. `kernel/arch/x86_64/` 仅开放了 `int $0x80` 软中断门，未配置 `IA32_EFER.SCE` 与 `IA32_STAR`/`IA32_LSTAR`/`IA32_FMASK`，真实 Linux x86_64 二进制执行第一条 `syscall` 指令即触发 `#UD`。
2. `kernel/syscall/compat/table_x86_64.c` 存在 6 处历史错位映射（nr `85/86/102/162/164/201`）以及直接把 `clone(56)` 透传为无参 `fork` 的语义缺陷。
3. 内核已实现的若干原生 syscall（`poll`/`select`/`fcntl`/`futex`/`gettid`/`tgkill`/`sched_yield`/`rename`/`ftruncate`/`times`/`pipe2`）尚未接入 Linux 兼容表（且 `futex` 存在 `FUTEX_PRIVATE_FLAG`、`op=2` 编号冲突和 `timespec*` 参数差异），同时缺少 musl/glibc 静态启动必需的 `set_tid_address`、`getuid`/`getgid`/`geteuid`/`getegid` 与 390 字节 Linux `uname` 适配。
4. 缺乏真实 Linux x86_64 静态 ELF 在 QEMU（`SMP=1`/`SMP=2`）上的端到端自动化回归门禁。

### 1.2 核心目标
1. **打通 `x86_64` `SYSCALL` 硬件入口（BSP + AP 全核一致）**：复用现有 `pt_regs_t`、`do_system_call()` 和 `ret_from_intr` 返回路径，保持 `int $0x80` 100% 向后兼容。
2. **确立 `COMPAT_ADAPTER` 哨兵并修正 `table_x86_64.c`**：清零全部错位映射，接入内核已实现的原生调用，补齐静态 Linux（musl 优先、兼容 glibc 启动检查）所需的最小域适配器（含 `compat_sys_futex`）。
3. **端到端 QEMU 实测闭环**：运行由标准 Linux x86_64 工具链编译的真实静态 ELF（覆盖 `write`/`writev`/`brk`/`mmap`/`openat`/`read`/`fstat`/`getpid`/`getuid`/`uname`/`futex`/`clock_gettime`/`getrandom`/`exit_group`），在 `SMP=1` 与 `SMP=2` 下自动验收。

### 1.3 非本项范围与架构红线
- **严禁通过 `PT_INTERP` 激活 `PF_LINUX_ABI`**：严格维持 `x86_exec_interp_abi_ok()` 对动态链接 Linux 二进制返回 `-ENOEXEC` 的门禁（动态 Linux ELF 属于独立里程碑）。
- **不引入全局 `swapgs` 改造**：当前 OS01 在 Ring 0/Ring 3 均保持 `IA32_GS_BASE` 指向 `percpu_t`，且 `arch_sys_arch_prctl()` 仅允许 `ARCH_SET_FS`/`ARCH_GET_FS`（拒绝 `GS` 操作）。本项不改动现有 IDT 入口的 GS 契约。
- **不新增 OS01 原生 syscall 编号**：`kernel/include/uapi/syscall.h` 原生调用总数保持不变，Linux 专属适配完全封装在 `kernel/syscall/compat/` 内。
- **不涉及 AArch64 Linux ABI 兼容层**：但 `percpu_t` 布局变更必须保证 `aarch64-clang`（`qemu-virt`/`rpi5`/`dragon-q8b`）编译与 `_Static_assert` 零回归。
- **不实现完整 Linux `clone` 线程创建与 Linux `ucontext_t` 信号帧**：`clone(56)` 仅放行纯 `fork` 语义（无 `CLONE_VM`/`CLONE_THREAD`），其余返回 `-ENOSYS`。

---

## 2. M1 设计：x86_64 `SYSCALL` 硬件入口与 SMP 一致性

### 2.1 GDT 槽位复用策略（零破坏现有选择子）
64 位模式下 `SYSRET` 硬件规则要求用户态代码段与数据段满足：
- `SS = (STAR[63:48] + 8) | 3`
- `CS = (STAR[63:48] + 16) | 3`

OS01 当前 `GDT_Table`（`kernel/arch/x86_64/head.S:291-301`）布局如下：

| GDT 索引 | 偏移 | 当前定义 | 变更后 |
|---|---|---|---|
| 0 | `0x00` | NULL (`0x0`) | 不变 |
| 1 | `0x08` | KERNEL Code 64-bit (`0x0020980000000000`) | 不变 (`X86_KERNEL_CS = 0x08`) |
| 2 | `0x10` | KERNEL Data 64-bit (`0x0000920000000000`) | 不变 (`X86_KERNEL_DS = 0x10`) |
| 3 | `0x18` | 未使用占位 (`0x0`) | 不变（作为 `STAR[63:48]` 基址） |
| **4** | **`0x20`** | **未使用占位 (`0x0`)** | **64-bit USER Data (`0x0000f20000000000`, 选择子 `0x23`)** |
| 5 | `0x28` | USER Code 64-bit (`0x0020f80000000000`) | 不变 (`X86_USER_CS = 0x2B`) |
| 6 | `0x30` | USER Data 64-bit (`0x0000f20000000000`) | 不变 (`X86_USER_DS = 0x33`，保留兼容) |
| 7 | `0x38` | KERNEL Code 32-bit | 不变 |
| 8–9 | `0x40` | 初始为 KERNEL Data 32-bit，由 `setup_TSS64` 覆写为 16-byte TSS | 不变 |

- **MSR 宏定义（`kernel/include/arch/x86_64/regs.h`）**：
  当前仅定义了 `IA32_EFER`、`IA32_FS_BASE`、`IA32_GS_BASE`、`IA32_KERNEL_GS_BASE`，需补齐：
  ```c
  #define IA32_STAR           0xC0000081
  #define IA32_LSTAR          0xC0000082
  #define IA32_CSTAR          0xC0000083
  #define IA32_FMASK          0xC0000084
  ```
- **MSR 配置**：
  - `IA32_STAR (0xC0000081)`：`((uint64_t)0x0018 << 48) | ((uint64_t)0x0008 << 32)`
    - `SYSCALL` 载入 `CS = 0x08`, `SS = 0x10`。
    - 未来 64-bit `SYSRET` 载入 `SS = (0x18 + 8) | 3 = 0x23`（槽 4），`CS = (0x18 + 16) | 3 = 0x2B`（槽 5）。
  - `IA32_LSTAR (0xC0000082)`：`(uint64_t)syscall_entry`。
  - `IA32_CSTAR (0xC0000083)`：`0`（不支持 32 位 compat mode `SYSCALL`）。
  - `IA32_FMASK (0xC0000084)`：`RFLAGS_IF | RFLAGS_TF | RFLAGS_DF | RFLAGS_AC | RFLAGS_NT`。
    - `IF` 必须清零，防止在切换至内核栈前响应外部中断破坏用户栈；
    - `DF` 必须清零，满足 System V AMD64 C ABI；
    - `TF`/`AC`/`NT` 清零，防止用户态单步/对齐检查/嵌套任务标志泄漏进内核。
  - `IA32_EFER (0xC0000080)`：置位 `EFER_SYSCALL_ENABLE`（bit 0）。
- **AP 继承机制**：`x86_ap_boot_state_build()`（`kernel/include/arch/x86_64/tss.h:146-147`）复制 `GDT_Table` 前 8 项（`0..X86_AP_TSS_INDEX-1`），自动继承槽 4。

### 2.2 Per-CPU 栈切换槽位与跨架构不变量
`SYSCALL` 指令不自动切换 `RSP`，必须在 `percpu_t` 中提供每核内核栈顶与用户 `RSP` 暂存槽：
- 在 `kernel/include/percpu/percpu.h` 的 `percpu_t` 中，**位于 `ipi_ready`/`tlb_ack_gen` 尾部 8 字节之前**（严格遵守 `offsetof(percpu_t, ipi_ready) == sizeof(percpu_t) - 8` 的 `memset` 跳过不变量），新增两个 8 字节字段：
  ```c
  uint64_t syscall_rsp0;      /* 本核当前任务的内核栈顶，与 tss->rsp0 同步 */
  uint64_t syscall_user_rsp;  /* syscall_entry 关中断临界区暂存用户 RSP */
  ```
- 同步更新：
  1. `PERCPU_DATA_SIZE` 从 `216` 增至 `232`（同时更新 `kernel/include/percpu/percpu.h`、`kernel/include/arch/aarch64/boot_offsets.h:43` 后备定义，以及 `hosttests/mock/slab_include/percpu/percpu.h:47`）。
  2. 定义偏移宏 `PERCPU_SYSCALL_RSP0_OFFSET` 与 `PERCPU_SYSCALL_USER_RSP_OFFSET`（供 `entry.S` 使用），并用 `_Static_assert(offsetof(...))` 在编译期锁死。
- **`syscall_rsp0` 维护点（所有更新 `tss->rsp0` 的路径必须同步写 `cpu->syscall_rsp0`）**：
  1. `kernel/arch/x86_64/cpu/switch.c::__switch_to()`：`cpu->syscall_rsp0 = next->thread->rsp0;`（紧邻 `cpu->tss->rsp0 = next->thread->rsp0;`）。
  2. `kernel/arch/x86_64/cpu/task_arch.c::x86_task_init_platform()`：在写入 `init_tss.rsp0 = init_thread.rsp0;` 旁同步写入 `this_cpu()->syscall_rsp0 = init_thread.rsp0;`。
  3. `kernel/arch/x86_64/smp/smp.c::arch_smp_ap_init()`：在 `x86_ap_tss_install(apst, cpu->idle->thread->rsp0)` 旁写入 `cpu->syscall_rsp0 = cpu->idle->thread->rsp0;`。

### 2.3 每核初始化点（BSP + AP）
在 `kernel/arch/x86_64/intr/syscall_frame.c` 实现 `void x86_syscall_init_cpu(void);`（声明于 `kernel/include/arch/x86_64/trap.h` 或 `syscall.h`）：
- **BSP**：`kernel/arch/x86_64/platform/boot.c` 中 `arch_cpu_enable_nx()` 之后调用 `x86_syscall_init_cpu()`（此时 IDT、EFER、内核代码段均已就绪）。
- **AP**：`kernel/arch/x86_64/smp/smp.c::arch_smp_ap_init()` 在 `load_TR(X86_AP_TSS_INDEX)` 之后、发布 `online` 之前调用 `x86_syscall_init_cpu()`。

### 2.4 汇编入口 `syscall_entry` 与统一返回路径
在 `kernel/arch/x86_64/intr/entry.S` 新增 `ENTRY(syscall_entry)`：
```asm
ENTRY(syscall_entry)
    /* CPU entered with IF=0, DF=0 (via IA32_FMASK), RCX=user RIP, R11=user RFLAGS */
    movq    %rsp, %gs:PERCPU_SYSCALL_USER_RSP_OFFSET
    movq    %gs:PERCPU_SYSCALL_RSP0_OFFSET, %rsp

    /* Construct exact pt_regs_t frame on kernel stack (high -> low) */
    pushq   $X86_USER_DS                     /* ss     (0xb8) */
    pushq   %gs:PERCPU_SYSCALL_USER_RSP_OFFSET /* rsp  (0xb0) */
    pushq   %r11                             /* rflags (0xa8) */
    pushq   $X86_USER_CS                     /* cs     (0xa0) */
    pushq   %rcx                             /* rip    (0x98) */
    pushq   $0                               /* errcode(0x90) */
    pushq   %rax                             /* temp slot for func (0x88) */
    leaq    do_system_call(%rip), %rax
    xchgq   %rax, (%rsp)                     /* func=do_system_call, restore rax */

    pushq   %rax                             /* rax    (0x80) */
    movq    $X86_USER_DS, %rax
    pushq   %rax                             /* es     (0x78) */
    pushq   %rax                             /* ds     (0x70) */
    pushq   %rbp                             /* rbp    (0x68) */
    pushq   %rdi                             /* rdi    (0x60) */
    pushq   %rsi                             /* rsi    (0x58) */
    pushq   %rdx                             /* rdx    (0x50) */
    pushq   %rcx                             /* rcx    (0x48) */
    pushq   %rbx                             /* rbx    (0x40) */
    pushq   %r8                              /* r8     (0x38) */
    pushq   %r9                              /* r9     (0x30) */
    pushq   %r10                             /* r10    (0x28) */
    pushq   %r11                             /* r11    (0x20) */
    pushq   %r12                             /* r12    (0x18) */
    pushq   %r13                             /* r13    (0x10) */
    pushq   %r14                             /* r14    (0x08) */
    pushq   %r15                             /* r15    (0x00) */

    movq    $X86_KERNEL_DS, %rax
    movq    %rax, %ds
    movq    %rax, %es

    /* Kernel stack & pt_regs_t are now live; re-enable IRQs to match int $0x80 */
    sti
    movq    %rsp, %rdi                       /* arg1: pt_regs_t *regs */
    xorl    %esi, %esi                       /* arg2: error_code = 0 */
    callq   do_system_call
    jmp     ret_from_intr
```

**关键安全性校验**：
1. 关中断窗口极短：仅覆盖 `mov %rsp -> %gs` 到 `pt_regs_t` 完整压栈，期间无内存访问异常可能；NMI（vector 2）使用 `IST=1`（`trap.c:1076`），即便在切换 `%rsp` 前到达也不会使用用户栈。
2. 栈对齐：`pt_regs_t` 大小为 `24 * 8 = 192` 字节（16 字节对齐），`syscall_rsp0` 为 `STACK_SIZE`（32 KiB）对齐，`callq do_system_call` 满足 System V ABI 调用前 16 字节对齐。
3. **统一 `iretq` 返回（M1 策略）**：`jmp ret_from_intr` 执行完整的 `context_run_return_work(ARCH_CONTEXT_RETURN_FULL)`（含抢占调度与信号投递）并经 `RESTORE_ALL` -> `iretq` 返回用户态。`fork()`、`execve()`、`sigreturn()` 与非规范用户 `RIP` 均 100% 安全，不触发 `sysretq` Ring-0 `#GP` 漏洞。
4. `rax` 写回：`do_system_call` 将返回值写入 `regs->rax`（除 `exec`/`sigreturn` 置 `suppress_writeback=true` 外），`RESTORE_ALL` 弹出 `rax` 并 `iretq` 返回。

---

## 3. M2 设计：`table_x86_64.c` 纠错与最小静态 Linux Syscall 适配

### 3.1 `COMPAT_ADAPTER` 哨兵机制
在 `kernel/include/syscall/compat.h` 新增：
```c
#define COMPAT_UNMAPPED      ((compat_syscall_nr_t) 0)
#define COMPAT_UNSUPPORTED   ((compat_syscall_nr_t)-1)
#define COMPAT_ADAPTER       ((compat_syscall_nr_t)-2)
```
- `compat_linux_has_syscall(nr)`：返回 `os_nr > 0 || os_nr == COMPAT_ADAPTER`。
- `compat_linux_dispatch(ctx)`：
  1. `nr >= LINUX_X86_64_NR_MAX` → `-ENOSYS`；
  2. `os_nr == COMPAT_UNMAPPED || os_nr == COMPAT_UNSUPPORTED` → `-ENOSYS`；
  3. 命中适配器分发（`switch (nr)`）→ 调用对应 `compat_sys_*`；
  4. 其余正值表项（`os_nr > 0`）→ `ctx->nr = (uint64_t)os_nr; return syscall_dispatch(ctx);`；若 `os_nr <= 0` 防御性返回 `-ENOSYS`。
- 所有新域适配器统一声明于 `kernel/syscall/compat/internal.h`：`compat_sys_pipe`、`compat_sys_clone`、`compat_sys_uname`、`compat_sys_getuid`（及 `getgid`/`geteuid`/`getegid`）、`compat_sys_set_tid_address`、`compat_sys_futex`。

### 3.2 修正 `table_x86_64.c` 全部 6 处错位映射

| Linux nr | 原错误映射 | 修正后 | 说明 |
|---|---|---|---|
| `85` | `SYS_unlink` | `COMPAT_UNMAPPED`（移除） | Linux x86_64 85 为 `creat`，非 `unlink` |
| `86` | `SYS_rmdir` | `COMPAT_UNMAPPED`（移除） | Linux x86_64 86 为 `link`，非 `rmdir` |
| `102` | `SYS_getppid` | `COMPAT_ADAPTER` (`compat_sys_getuid`) | Linux x86_64 102 为 `getuid` |
| `162` | `SYS_nanosleep` | `COMPAT_UNMAPPED`（移除） | Linux x86_64 162 为 `sync` |
| `164` | `SYS_getifaddr` | `COMPAT_UNMAPPED`（移除） | Linux x86_64 164 为 `settimeofday` |
| `201` | `SYS_times` | `SYS_time` | Linux x86_64 201 为 `time`，`times` 为 `100` |

### 3.3 新增 1:1 原生映射（内核已完整实现且 ABI 对齐）
- `[7] = SYS_poll`
- `[23] = SYS_select`
- `[24] = SYS_sched_yield`
- `[72] = SYS_fcntl`
- `[77] = SYS_ftruncate`
- `[82] = SYS_rename`
- `[100] = SYS_times`（注：`sys_time.c:111-123` 当前为零填充 `struct tms` 并返回 `0` 的轻量实现，满足 M2 基础查询）
- `[186] = SYS_gettid`
- `[234] = SYS_tgkill`

### 3.4 新增域适配器（`kernel/syscall/compat/proc.c` & `fs.c`）

1. **`compat_sys_pipe`（Linux nr `22`，`fs.c`）**：
   - 将 `ctx->args[1] = 0`（`flags = 0`），设置 `ctx->nr = SYS_pipe2` 并转发 `syscall_dispatch(ctx)`。
2. **`compat_sys_clone`（Linux nr `56`，`proc.c`）**：
   - 表项改为 `[56] = COMPAT_ADAPTER`。
   - 检查 `flags = ctx->args[0]` 与 `child_stack = ctx->args[1]`：仅当 `(flags & ~(uint64_t)0xFF) == 0 && child_stack == 0`（纯 `fork()` 语义，低 8 位为退出信号如 `SIGCHLD = 17`）时转发 `SYS_fork`；其余（如 `CLONE_VM`、`CLONE_THREAD`、`CLONE_VFORK` 或自定义栈）明确返回 `-ENOSYS`。
3. **`compat_sys_uname`（Linux nr `63`，`proc.c`）**：
   - 表项改为 `[63] = COMPAT_ADAPTER`。
   - 定义 390 字节 `struct linux_utsname`（6 × 65 字节，含 `domainname`）：
     - `sysname = "Linux"`、`nodename = "os01"`、`release = "5.15.0"`（满足 glibc ≥ 3.2.0 与 musl 版本探测）、`version = "#1 SMP OS01"`、`machine = "x86_64"`、`domainname = "(none)"`。
   - 校验用户指针 `syscall_check_user_range(uptr, sizeof(struct linux_utsname), true)` 后通过 `copy_to_user_ft` 写回。
4. **`compat_sys_getuid` / `getgid` / `geteuid` / `getegid`（Linux nr `102/104/107/108`，`proc.c`）**：
   - 表项均为 `COMPAT_ADAPTER`，单用户 root 语义统一返回 `0`。
5. **`compat_sys_set_tid_address`（Linux nr `218`，`proc.c`）**：
   - 表项为 `COMPAT_ADAPTER`，v1 单线程静态程序返回 `current ? current->pid : -ESRCH`（与 `sys_native_gettid()` 语义一致）。
6. **`compat_sys_futex`（Linux nr `202`，`proc.c`）**：
   - **背景**：OS01 原生 `SYS_futex`（`sys_mm.c:108-132`）不屏蔽 `FUTEX_PRIVATE_FLAG (0x80)`，且将 op `2` 定义为 `FUTEX_WAIT_TIMEOUT`（而 Linux op `2` 为 `FUTEX_FD`），同时 `FUTEX_WAIT_TIMEOUT` 接收裸 `uint64_t timeout_ns` 而非 Linux 的 `const struct timespec *timeout`。
   - **适配规则**（表项为 `[202] = COMPAT_ADAPTER`）：
     - 提取 `uint32_t raw_op = (uint32_t)ctx->args[1]`；若包含除 `FUTEX_PRIVATE_FLAG (0x80)` 之外的高位修饰符（如 `FUTEX_CLOCK_REALTIME (0x100)`），返回 `-ENOSYS`。
     - 计算 `uint32_t cmd = raw_op & ~0x80u`。
     - **`cmd == 0`（`FUTEX_WAIT`）**：
       - 若 `ctx->args[3] == 0`（无超时）：设 `ctx->args[1] = FUTEX_WAIT`，`ctx->nr = SYS_futex`，转发 `syscall_dispatch(ctx)`。
       - 若 `ctx->args[3] != 0`（用户 `const struct timespec *ts`）：先用 `syscall_check_user_range` + `copy_from_user_ft` 拷入 `struct timespec`；校验 `tv_sec >= 0 && tv_nsec >= 0 && tv_nsec < 1000000000LL`（否则返回 `-EINVAL`）；防溢出换算为 `uint64_t timeout_ns`（若 `tv_sec > UINT64_MAX / 1000000000ULL - 1` 则饱和至 `UINT64_MAX`）；设 `ctx->args[1] = FUTEX_WAIT_TIMEOUT`、`ctx->args[3] = timeout_ns`、`ctx->nr = SYS_futex`，转发 `syscall_dispatch(ctx)`。
     - **`cmd == 1`（`FUTEX_WAKE`）**：设 `ctx->args[1] = FUTEX_WAKE`，`ctx->nr = SYS_futex`，转发 `syscall_dispatch(ctx)`。
     - **其余 op（含 Linux op `2` `FUTEX_FD`、`FUTEX_REQUEUE` 等）**：明确返回 `-ENOSYS`。

> **说明**：`set_robust_list (273)`、`rseq (334)` 保持未映射返回 `-ENOSYS`，musl 和 glibc 均会优雅忽略。`ioctl (16)` 对串口/PTY/普通文件已有完整 `SYS_ioctl` 分发，普通文件/pipe 返回 `-ENOTTY`。

---

## 4. M3 设计：静态 Linux ELF 识别与端到端 QEMU 验收

### 4.1 ELF 识别策略（不碰 `PT_INTERP`）
- 保持 `kernel/arch/x86_64/fs/elf.c::elf_detect_abi()` 的现有边界：仅通过 `PT_NOTE` 中的 `NT_GNU_ABI_TAG`（`"GNU\0"` + `ELF_NOTE_OS_LINUX`）激活 `PF_LINUX_ABI`，严禁检查 `PT_INTERP`。
- 注意 `elf_detect_abi()`（`elf.c:935`）对每个 `PT_NOTE` 段最多读取前 **1024 字节**，测试 fixture 需保证 `.note.ABI-tag` 位于 `PT_NOTE` 段前 1024 字节内。
- 静态测试 fixture 构建路径：
  - **路径 A（标准 `gcc -static` / 带 `.note.ABI-tag` 的独立静态 Linux ELF）**：直接包含标准 `PT_NOTE (NT_GNU_ABI_TAG)`，由 `elf_detect_abi()` 自动识别。
  - **路径 B（musl 静态链接）**：链接时附加 32 字节汇编 `abi_note.S`（`.section .note.ABI-tag,"a"` 声明 `GNU / Linux 5.15.0`），无需修改内核启发式规则。

### 4.2 端到端测试 Fixture 与 QEMU 门禁
1. **原生 `SYSCALL` 指令测试（M1 验收）**：
   - 在 `user/systest`（`#ifdef __x86_64__`）增加 `test_x86_syscall_insn()`：使用内联汇编 `syscall` 指令调用 OS01 原生 `SYS_getpid` 和 `SYS_write`（写 pipe 并读回），验证在 `SMP=1` 和 `SMP=2` 下 callee-saved 寄存器（`rbx`/`rbp`/`r12-r15`）不被破坏。
2. **真实 Linux 静态二进制测试（M3 验收）**：
   - 新增独立测试 fixture（`qemutests/fixtures/linux_smoke/`，用标准 Linux x86_64 `syscall` 指令 + Linux x86_64 调用号 + `.note.ABI-tag` 编译为静态 ELF `linux_smoke.elf`，完全不链接 OS01 `libc`）：
     1. `write(1, ...)` 与 `writev(1, ...)` 输出标记字符串；
     2. `getpid()` > 0、`getuid()` == 0、`getgid()` == 0、`set_tid_address()` == `getpid()`；
     3. `uname(&u)` 校验 390 字节结构中 `sysname == "Linux"`、`release == "5.15.0"`、`machine == "x86_64"`、`domainname == "(none)"`；
     4. `brk(0)` 与 `mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)` 分配、读写校验并 `munmap`；
     5. `pipe()` 读写回环 + `fcntl(F_GETFD)` + `close()`；
     6. `futex(&uaddr, FUTEX_WAIT_PRIVATE, wrong_val, NULL)` 返回 `-EAGAIN`、`futex(&uaddr, FUTEX_WAKE_PRIVATE, 1)` 返回 `0`、`futex(&uaddr, 2 /* FUTEX_FD */, 0)` 返回 `-ENOSYS`；
     7. `clock_gettime(CLOCK_MONOTONIC, ...)` 与 `getrandom()`；
     8. 未支持调用号（`25 mremap`、`85 creat`、`334 rseq`）必须返回 `-ENOSYS`（`-38`）；
     9. `exit_group(0)` 正常退出。
   - 在 `qemutests/` 新增 `linux_compat_e2e.py`，将 `linux_smoke.elf` 注入临时可写磁盘镜像，在 `SMP=1` 与 `SMP=2` 下启动 QEMU 验收全部检查点输出与退出码 `0`。

---

## 5. 风险与回滚面

| 风险点 | 缓解措施 |
|---|---|
| `percpu_t` 扩容破坏 AArch64 `secondary_entry.S` 步长或 `hosttests` mock | 同步更新 `PERCPU_DATA_SIZE`（216→232）、`boot_offsets.h:43`、`hosttests/mock/slab_include/percpu/percpu.h:47`，强制跑双架构构建（`x86_64-clang` + `aarch64-clang` 3 平台）与全量 `test-host` |
| `syscall_rsp0` 在某条任务切换/启动路径漏更新导致 `SYSCALL` 写错内核栈 | 全面同步所有 `tss->rsp0` 写入点（`switch.c:201`、`task_arch.c:101`、`smp.c:207`） |
| `syscall_entry` 压栈顺序与 `pt_regs_t` 差 8 字节导致 `do_system_call` 错读参数 | 逐字段对齐 `entry.S` 常量 `R15 (0x00)..OLDSS (0xb8)`，通过 M1 原生 `syscall` 寄存器保留测试直接验证 |
| M2 修正映射表与新增适配器导致既有 `hosttests/cases/test_compat_linux.c` 失败 | 同步更新 `test_compat_linux.c` 中 `nr 7`（原断言未映射，现为 `SYS_poll`）、`nr 56`/`63`（原断言直接 `SYS_fork`/`SYS_uname`，现为 `COMPAT_ADAPTER`）、`nr 85/86/162/164`（改为断言 `-ENOSYS`）、`nr 102`（改为 `getuid`）、`nr 201`（改为 `SYS_time`），并新增 `pipe`/`clone`/`uname`/`futex`/`set_tid_address` 单测 |
