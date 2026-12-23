---
title: OS01 x86_64 SYSCALL/SYSRET 入口与最小静态 Linux 程序兼容实施计划
created: 2026-12-23
updated: 2026-12-23
type: plan
status: approved
tags: [osdev, x86_64, syscall, linux-abi, compat, smp]
related:
  - docs/superpowers/specs/2026-12-23-x86-64-syscall-linux-static-compat-design.md
---

# OS01 x86_64 SYSCALL/SYSRET 入口与最小静态 Linux 程序兼容实施计划

本计划落地设计文档 `docs/superpowers/specs/2026-12-23-x86-64-syscall-linux-static-compat-design.md`，按 **M1 → M2 → M3** 三个垂直里程碑分阶段提交，每个里程碑独立覆盖代码修改、宿主单测、双架构编译与 QEMU 实测门禁。

---

## M1：x86_64 `SYSCALL` 硬件入口与 SMP 一致性

### Task 1.1：GDT 槽 4 复用与 MSR 宏定义
- **文件**：
  - `kernel/arch/x86_64/head.S`
  - `kernel/include/arch/x86_64/regs.h`
- **改动**：
  1. 在 `head.S` 的 `GDT_Table` 中，将索引 4（偏移 `0x20`，原 `0x0000000000000000`）改为 `0x0000f20000000000`（64 位 User Data 段，选择子 `0x23`）。索引 5（`X86_USER_CS = 0x2B`）与索引 6（`X86_USER_DS = 0x33`）保持不变。
  2. 在 `regs.h` 的 MSR 常量区补齐：
     ```c
     #define IA32_STAR           0xC0000081
     #define IA32_LSTAR          0xC0000082
     #define IA32_CSTAR          0xC0000083
     #define IA32_FMASK          0xC0000084
     ```
     同时保留 `STAR[63:48] = 0x0018`（对应槽 4 `0x23` 与槽 5 `0x2B`）注释说明。

### Task 1.2：`percpu_t` 栈切换槽位与跨架构尺寸同步
- **文件**：
  - `kernel/include/percpu/percpu.h`
  - `kernel/include/arch/aarch64/boot_offsets.h`
  - `hosttests/mock/slab_include/percpu/percpu.h`
  - `kernel/arch/x86_64/cpu/switch.c`
  - `kernel/arch/x86_64/cpu/task_arch.c`
  - `kernel/arch/x86_64/smp/smp.c`
- **改动**：
  1. 在 `kernel/include/percpu/percpu.h` 中：
     - 将 `PERCPU_DATA_SIZE` 从 `216` 更新为 `232`；
     - 在 `user_live_root_is_user` 之后、`ipi_ready` 之前（当前 `ipi_ready` 位于精确偏移 `208`，严格保持 `ipi_ready`/`tlb_ack_gen` 位于最后 8 字节 `224`/`228`）新增：
       ```c
       uint64_t syscall_rsp0;      // offset 208: x86_64 SYSCALL ring-0 stack top
       uint64_t syscall_user_rsp;  // offset 216: x86_64 SYSCALL scratch user RSP while IF=0
       ```
     - 定义汇编偏移常量 `PERCPU_SYSCALL_RSP0_OFFSET 208` 和 `PERCPU_SYSCALL_USER_RSP_OFFSET 216`，并用 `_Static_assert(offsetof(percpu_t, ...))` 编译期校验。
  2. 同步更新两处跨架构/mock 尺寸定义：
     - `kernel/include/arch/aarch64/boot_offsets.h:43` 后备 `#define PERCPU_DATA_SIZE 232`；
     - `hosttests/mock/slab_include/percpu/percpu.h:46-47` 将硬编码数组长度 `char _pad[216 - ...]` 及其注释中的 `216` 更新为 `232`。
  3. 在 3 处维护 `syscall_rsp0`（BSP 初始化顺序已核实：`percpu_alloc_table()` 先于 `x86_task_init_platform()` 运行，不会被清零）：
     - `switch.c::__switch_to()`：紧邻 `cpu->tss->rsp0 = next->thread->rsp0;` 添加 `cpu->syscall_rsp0 = next->thread->rsp0;`；
     - `task_arch.c::x86_task_init_platform()`：在 `init_tss.rsp0 = init_thread.rsp0;` 后添加 `this_cpu()->syscall_rsp0 = init_thread.rsp0;`；
     - `smp.c::arch_smp_ap_init()`：在 `x86_ap_tss_install(apst, cpu->idle->thread->rsp0);` 后添加 `cpu->syscall_rsp0 = cpu->idle->thread->rsp0;`。

### Task 1.3：每核 MSR 初始化（BSP + AP）与 `syscall_entry` 汇编入口
- **文件**：
  - `kernel/arch/x86_64/intr/entry.S`
  - `kernel/arch/x86_64/intr/syscall_frame.c`
  - `kernel/include/arch/x86_64/trap.h`
  - `kernel/arch/x86_64/platform/boot.c`
  - `kernel/arch/x86_64/smp/smp.c`
- **改动**：
  1. `kernel/include/arch/x86_64/trap.h` 声明 `extern void syscall_entry(void);` 与 `void x86_syscall_init_cpu(void);`。
  2. `kernel/arch/x86_64/intr/entry.S` 新增 `#include <arch/x86_64/regs.h>`（已由 `#ifndef __ASSEMBLER__` 保护），新增 `ENTRY(syscall_entry)`：
     - 用 `%gs:PERCPU_SYSCALL_USER_RSP_OFFSET` 保存用户 `RSP`，切换 `%rsp` 至 `%gs:PERCPU_SYSCALL_RSP0_OFFSET`；
     - 严格按 `OLDSS (0xb8)` → `R15 (0x00)` 顺序压入完整 192 字节 `pt_regs_t`；
     - 装载内核 `ds`/`es`（`X86_KERNEL_DS = 0x10`），执行 `sti`；
     - `movq %rsp, %rdi; xorl %esi, %esi; callq do_system_call; jmp ret_from_intr`。
  3. `kernel/arch/x86_64/intr/syscall_frame.c` 补齐头文件 `#include <arch/x86_64/msr.h>`、`#include <arch/x86_64/regs.h>`、`#include <arch/x86_64/trap.h>`，实现 `void x86_syscall_init_cpu(void)`：
     - 读 `IA32_EFER` 置位 `EFER_SYSCALL_ENABLE` 并写回；
     - 写 `IA32_STAR = ((uint64_t)0x0018 << 48) | ((uint64_t)0x0008 << 32)`；
     - 写 `IA32_LSTAR = (uint64_t)(uintptr_t)syscall_entry`；
     - 写 `IA32_CSTAR = 0`；
     - 写 `IA32_FMASK = RFLAGS_IF | RFLAGS_TF | RFLAGS_DF | RFLAGS_AC | RFLAGS_NT`。
  4. 在 BSP（`boot.c` `arch_cpu_enable_nx()` 之后）和 AP（`smp.c::arch_smp_ap_init()` `load_TR(X86_AP_TSS_INDEX)` 之后）均调用 `x86_syscall_init_cpu()`。

### Task 1.4：M1 原生 `SYSCALL` 指令回归测试与验收
- **文件**：
  - `user/systest/test_proc.c`（`#ifdef __x86_64__`）
  - `user/systest/systest.h`（声明 `void test_x86_syscall_insn(void);`）
  - `user/systest/systest.c`（在 `#if defined(__x86_64__)` 内注册调用，仿照 `test_aslr_pie`）
- **改动**：实现 `test_x86_syscall_insn()`，通过内联汇编 `syscall` 指令调用 OS01 原生 `SYS_getpid`（比对 `getpid()`）和 `SYS_write`（向 pipe 写入并读回校验），并断言 `rbx`/`rbp`/`r12-r15` 不被破坏。
- **验收命令**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang clean kernel.bin`
  - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt clean aarch64-uefi-kernel`
  - QEMU `x86_64` `SMP=1` 与 `SMP=2` 运行 `systest` 确认 `test_x86_syscall_insn` 通过。

---

## M2：`table_x86_64.c` 纠错与最小静态 Linux Syscall 适配

### Task 2.1：引入 `COMPAT_ADAPTER` 哨兵并清理 `table_x86_64.c`
- **文件**：
  - `kernel/include/syscall/compat.h`
  - `kernel/syscall/compat/internal.h`
  - `kernel/syscall/compat/table_x86_64.c`
  - `kernel/syscall/compat/dispatch.c`
- **改动**：
  1. `compat.h` 新增 `#define COMPAT_ADAPTER ((compat_syscall_nr_t)-2)`。
  2. `dispatch.c`：
     - `compat_linux_has_syscall()` 返回 `os_nr > 0 || os_nr == COMPAT_ADAPTER`；
     - `compat_linux_dispatch()` 将适配器路由整理为 `switch (nr)`，覆盖 `13` (`rt_sigaction`)、`22` (`pipe`)、`56` (`clone`)、`61` (`wait4`)、`63` (`uname`)、`102`/`104`/`107`/`108` (`getuid`/`getgid`/`geteuid`/`getegid`)、`202` (`futex`)、`218` (`set_tid_address`)、`302` (`prlimit64`)；
     - 1:1 转发前防御性校验 `if (os_nr <= 0) return -ENOSYS;`。
  3. `internal.h` 声明所有新适配器函数原型。
  4. `table_x86_64.c`：
     - 移除错误项：`85`、`86`、`162`、`164`；
     - 修正错误项：`[102] = COMPAT_ADAPTER`（`getuid`）、`[201] = SYS_time`；
     - 改为适配器项：`[22] = COMPAT_ADAPTER`、`[56] = COMPAT_ADAPTER`、`[63] = COMPAT_ADAPTER`、`[104] = COMPAT_ADAPTER`、`[107] = COMPAT_ADAPTER`、`[108] = COMPAT_ADAPTER`、`[202] = COMPAT_ADAPTER`、`[218] = COMPAT_ADAPTER`；
     - 新增 1:1 原生项：`[7] = SYS_poll`、`[23] = SYS_select`、`[24] = SYS_sched_yield`、`[72] = SYS_fcntl`、`[77] = SYS_ftruncate`、`[82] = SYS_rename`、`[100] = SYS_times`、`[186] = SYS_gettid`、`[234] = SYS_tgkill`。

### Task 2.2：实现域适配器（`compat/proc.c` & `compat/fs.c`）
- **文件**：
  - `kernel/syscall/compat/fs.c`（已在 `hosttests/mk/sched.mk:131-138` 接入 `LINK_GROUP_compat-linux`）
  - `kernel/syscall/compat/proc.c`（新增 `#include <uapi/futex.h>` 与 `#include <string.h>`）
- **改动**：
  1. `fs.c` 实现 `compat_sys_pipe(ctx)`：设置 `ctx->args[1] = 0; ctx->nr = SYS_pipe2; return syscall_dispatch(ctx);`。
  2. `proc.c` 实现：
     - `compat_sys_clone(ctx)`：检查 `(ctx->args[0] & ~(uint64_t)0xFF) == 0 && ctx->args[1] == 0`，满足则 `ctx->nr = SYS_fork; return syscall_dispatch(ctx);`，否则返回 `-ENOSYS`。
     - `compat_sys_uname(ctx)`：先显式判空 `if (!uptr) return -EFAULT;`，再 `syscall_check_user_range` + `copy_to_user_ft` 写回 390 字节 `struct linux_utsname`（`sysname="Linux"`, `nodename="os01"`, `release="5.15.0"`, `version="#1 SMP OS01"`, `machine="x86_64"`, `domainname="(none)"`）。
     - `compat_sys_getuid(ctx)`（及 `getgid`/`geteuid`/`getegid`）：返回 `0`。
     - `compat_sys_set_tid_address(ctx)`：返回 `current ? current->pid : -ESRCH`。
     - `compat_sys_futex(ctx)`：
       - 定义有符号私有结构体 `struct linux_timespec { int64_t tv_sec; int64_t tv_nsec; };`（避开 OS01 `<uapi/time.h>` 中 `uint64_t` 无符号 `struct timespec` 导致负数校验失效和 `-Wtype-limits` 告警）；
       - 严格过滤 op：仅允许 `raw_op` 为 `0`/`1`/`0x80`/`0x81`（即 `if ((raw_op & ~0x81u) != 0) return -ENOSYS;`），明确拒绝 `FUTEX_FD (2)`、`FUTEX_CLOCK_REALTIME (0x100)` 等未支持操作；
       - `cmd = raw_op & 1u`：
         - `cmd == 0`（`FUTEX_WAIT`）：若 `ctx->args[3] == 0`，设 `ctx->args[1] = FUTEX_WAIT`、`ctx->nr = SYS_futex` 转发；若 `ctx->args[3] != 0`，校验用户指针并用 `copy_from_user_ft` 拷入 `struct linux_timespec`，检查 `ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000LL`（非法返回 `-EINVAL`），防溢出换算为 `uint64_t timeout_ns`（饱和上限 `UINT64_MAX`），设 `ctx->args[1] = FUTEX_WAIT_TIMEOUT`、`ctx->args[3] = timeout_ns`、`ctx->nr = SYS_futex` 转发；
         - `cmd == 1`（`FUTEX_WAKE`）：设 `ctx->args[1] = FUTEX_WAKE`、`ctx->nr = SYS_futex` 转发。

### Task 2.3：更新宿主单测 `hosttests/cases/test_compat_linux.c` 与验收
- **文件**：`hosttests/cases/test_compat_linux.c`
- **改动**：
  1. 更新 `syscall_check_user_range` / `copy_to_user_ft_res` stub：当 `dst == NULL` 或 `src == NULL` 时返回 `-EFAULT`，支持空指针边界单测。
  2. 更新既有断言：`nr 7` 改为验证 `SYS_poll`（另选 `nr 334` `rseq` 验证未映射返回 `-ENOSYS`）；`nr 56`/`63` 改为验证 `COMPAT_ADAPTER`；显式断言 `85`/`86`/`162`/`164` 返回 `-ENOSYS`、`102` 为 `COMPAT_ADAPTER`、`201` 为 `SYS_time`。
  3. 新增单元测试覆盖 `pipe(22)`、`clone(56)`（`SIGCHLD` 放行 vs `CLONE_VM` / 非零栈拒绝）、`uname(63)`（390 字节内容校验与 `NULL -> -EFAULT`）、`getuid/getgid/geteuid/getegid`、`set_tid_address(218)`、`futex(202)`（`FUTEX_WAIT_PRIVATE` 无超时/合法 `timespec`/负 `tv_sec` 或负 `tv_nsec` 返回 `-EINVAL`/`FUTEX_WAKE_PRIVATE`/`FUTEX_FD (2)` 返回 `-ENOSYS`/`FUTEX_CLOCK_REALTIME (0x100)` 返回 `-ENOSYS`）。
- **验收命令**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case CASE=test_compat_linux`
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
  - `python3 qemutests/syscall_boundary_audit.py`

---

## M3：静态 Linux ELF Fixture 集成与 QEMU 端到端实测

> 注：本计划将静态 Linux smoke fixture 放置在 `user/systest/fixtures/` 并接入 `user/systest`（仿照仓库既有的 `aslr_b_exec` 惯例），从而直接复用现有 `OS01_SYSTEST=1` 与 `SMP=1`/`SMP=2` QEMU 门禁，无需维护独立的临时 runner。

### Task 3.1：构建独立静态 Linux x86_64 Fixture（`user/systest/fixtures/linux_smoke.{S,c,ld}`）
- **文件**：
  - `user/systest/fixtures/linux_smoke.S`（含 `.note.ABI-tag` `NT_GNU_ABI_TAG` 段，位于 `PT_NOTE` 前 1024 字节内，以及 `_start` 入口）
  - `user/systest/fixtures/linux_smoke.c`（纯 freestanding Linux x86_64 内联 `syscall` 封装，不链接 OS01 `libc`）
  - `user/systest/fixtures/linux_smoke.ld`（显式将 `.note.ABI-tag` 映射到 `PT_NOTE` 段）
  - `user/Makefile`（仿照 `aslr_b_exec` 第 160–173、524 行，编译链接 `linux_smoke.elf`）
  - `mk/components/user.mk`（仿照 `USER_ASLR_B_EXEC_FIXTURE`，仅在 `OS01_SYSTEST=1` 且 `x86_64-unknown-none` 时定义并复制 `USER_LINUX_SMOKE_FIXTURE`）
  - `config/rootfs.mk`（在 `OS01_SYSTEST=1` x86_64 条件块中将 `/bin/linux_smoke.elf` 加入 `ROOTFS_FILES`）
  - `mk/components/image.mk`（在 `ROOTFS_MANIFEST_DEPS` 中加入 `$(USER_LINUX_SMOKE_FIXTURE)`）
- **测试覆盖点（`linux_smoke.c` 逐项校验，任一失败即以对应非零码 `exit_group`）**：
  1. `write(1, ...)` 与 `writev(1, ...)` 输出标记行；
  2. `getpid() > 0`、`getuid() == 0`、`getgid() == 0`、`set_tid_address(&tid) == getpid()`；
  3. `uname(&u)` 校验 390 字节结构（`sysname="Linux"`, `release="5.15.0"`, `machine="x86_64"`, `domainname="(none)"`）；
  4. `brk(0)` 与 `mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)` 读写并 `munmap`；
  5. `pipe(fds)` 写读回环 + `fcntl(fds[0], F_GETFD, 0)` + `close()`；
  6. `futex(&uaddr, FUTEX_WAIT_PRIVATE, wrong_val, NULL)` 返回 `-EAGAIN`、`futex(&uaddr, FUTEX_WAKE_PRIVATE, 1)` 返回 `0`、`futex(&uaddr, 2, 0)` 返回 `-ENOSYS`；
  7. `clock_gettime(CLOCK_MONOTONIC, &ts)` 与 `getrandom(&rnd, 8, 0)`；
  8. `mremap(25)`、`creat(85)`、`rseq(334)` 均返回 `-ENOSYS`（`-38`）；
  9. `exit_group(0)` 正常退出。

### Task 3.2：接入 `user/systest` 并执行 QEMU `SMP=1` / `SMP=2` 端到端验证
- **文件**：
  - `user/systest/test_proc.c`（`#ifdef __x86_64__`）
  - `user/systest/systest.h`（声明 `void test_linux_compat_static_elf(void);`）
  - `user/systest/systest.c`（在 `#if defined(__x86_64__)` 内注册调用）
- **改动**：实现 `test_linux_compat_static_elf()`：
  - 创建 pipe 重定向子进程 stdout，`fork()` + `execve("/bin/linux_smoke.elf", ...)`；
  - 父进程 `waitpid()` 断言正常退出且 `WEXITSTATUS(status) == 0`，并校验 pipe 读回的标记输出完整。
- **验收命令**：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_SYSTEST=1 disk.img`
  - QEMU `x86_64` 无头运行 `systest`（`SMP=1` 与 `SMP=2` 各一遍），确认 `test_x86_syscall_insn` 与 `test_linux_compat_static_elf` 全绿；
  - 双架构构建回归（`x86_64-clang` + `aarch64-clang` `qemu-virt`/`rpi5`/`dragon-q8b`）与全量 `test-host` 全绿。

---

## 提交拆分规划（每里程碑独立提交）

1. `docs: add x86_64 SYSCALL/SYSRET and minimal static Linux compat spec and plan`
2. `feat(x86_64): add SYSCALL hardware entry with GDT slot 4 and per-CPU stack slots (M1)`
3. `feat(compat): fix table_x86_64 mappings and add minimal static Linux adapters (M2)`
4. `test(x86_64): add static Linux ELF smoke fixture and systest E2E gate (M3)`
