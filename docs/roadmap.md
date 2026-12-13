# OS01 优化路线图

> **基准**：`8cd79e6`（master，2026-12-13）　**日期**：2026-12-13

本文件**只列未完成 / 进行中**的规划项，且只保留**状态与指针**——每个缺口的现状、证据、文件行号与剩余范围记在专题文档里。已完成工作见 [`changelog.md`](changelog.md)，近期闭环条目另见本文件末尾的「近期闭环索引」，文档全景见 [`README.md`](README.md)。

**专题底账**（改代码前先读对应文档）：[`arch.md`](arch.md)（aarch64 能力齐平）· [`syscall/syscall.md`](syscall/syscall.md)（P5）· [`gui/gui.md`](gui/gui.md)（P3）· [`driver/driver.md`](driver/driver.md)（P4 + aarch64 USB/显示/网卡）· [`net/network.md`](net/network.md)（lwIP + 网卡驱动）· [`build/build.md`](build/build.md)（P1 插桩）· [`libc/libc.md`](libc/libc.md) · [`signal/signal.md`](signal/signal.md) · [`fs/filesystem.md`](fs/filesystem.md) · [`testing/testing-policy.md`](testing/testing-policy.md)

## 待办总览

| 优先级 | 主题 | 未完成项 | 备注 |
|-------|------|---------|------|
| **P0** | 工程与测试基础设施 | 0 | — |
| **P1** | 安全加固 | 1 | UBSan/KASan 后续 3 项（栈插桩 / 全局插桩 / aarch64 接入） |
| **P2** | aarch64 适配 | 4 | 能力齐平 3（[网络栈后续](#aarch64-网络栈接入) / PCIe 二期 / E2E 套件）· 真机阻断 1（GICv2 Group 1 交接取证——仅余 RPi5 侧；Q8B 实为 GICv3，不适用本项） |
| **P2** | 架构治理 / 扩展性 | 9 | [子系统与跨架构治理](#p2-子系统与跨架构治理代码去重与抽象校准)（前三轮 28 项已全部闭环；第四轮基于 `8cd79e6` 聚焦进程与调度系统新增 **9 项**：代码去重 `DUP-13..15`、抽象过浅 `ABS-S11..14`、抽象过深 `ABS-D7..8`） |
| **P3** | GUI | 8 | GUI-4/5/6 + 优化验证 4 + aarch64 GUI 栈 1（真机显示后端已由 VideoCore mailbox 接管，余 E2E 套件 aarch64 化） |
| **P4** | 硬件适配 | 6 | USB 2 · NVMe · HPET · ACPI S3 · ACPI `_PIC(1)` / `_PRT` |
| **P5** | ABI 扩展 / 兼容性 | 9 | syscall 与 libc 缺口，底账见 [`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账)；`ospkg` 原生包管理客户端已闭环（2026-12-10），但不覆盖本表的 musl / TLS / 线程等 ABI 缺口 |
| **横跨 P0–P5** | [其他 OS 设计借鉴](#其他-os-设计借鉴) | 2 | 权限收紧与事件队列（根设备诊断快照已随 UDM-3 闭环） |

推进顺序：**P0 → P1 → P2 → P3 / P4 → P5**；P3 与 P4 可并行。

---

## P1 安全加固

| 项 | 剩余范围 | 底账 |
|----|----------|------|
| UBSan + KASan 后续项 | ① 栈插桩（需 Linux 式早期文件排除清单——当前去插桩 TU 是 `kernel/Makefile` 里逐文件硬编码规则：运行时 4 条 + `KERNEL_KASAN=1` 下 `uaccess.c` / `pmm_arch.c` 2 条，尚非可维护的排除清单机制）② 全局插桩 / 全局红 zone（需 `.init_array.1` 扫描；当前 `-mllvm -asan-globals=0` 直接关闭）③ aarch64 接入（UBSan 运行时架构中立，但两个 knob 门禁在 x86_64 profile） | [`build/build.md`](build/build.md#插桩剩余项roadmap-p1-待办) |

## P2 aarch64 适配

底账：[`arch.md`](arch.md#aarch64-能力齐平剩余缺口roadmap-p2-的技术底账) · [`driver/driver.md`](driver/driver.md#aarch64-usb--hid--显示接入2026-11-28)

### 能力齐平：对标 x86_64 的剩余缺口

| 任务 | 剩余范围 | 前置 |
|------|----------|------|
| [aarch64 网络栈后续](#aarch64-网络栈接入) | 首期 QEMU `virt` 与双真机（RPi5 `rp1-eth` MSI-X、Dragon Q8B `tc956x` Poll）IRQ/DMA 取证均已闭环。**剩余**：QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的 aarch64 自动化 SSH 登录验收（实机 Dropbear SSH 已在 RPi5 与 Q8B 验证通过） | 复用现有 VFS、用户态、定时器、GIC 和 virtio-mmio |
| PCIe 总线二期 | **软件实现、宿主/双架构编译与 QEMU `root-port`/`virtio-net-pci`（MSI-X + INTx 双模式 DHCP/TCP 数据面）E2E 实跑均已闭环（2026-12-13）**。**剩余**：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Q8B 仅 TC956x、RPi5 仅板载 RP1）。底账见 [`arch.md`](arch.md#缺口-1pcie-总线二期与设备生态) | PCIe 一期 ✅ |
| E2E 套件 aarch64 化 | `test-qemu` 的 **27 个 x86-only 套件**仍待按需逐套件解禁；aarch64 侧已有 `test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie` + `SUITE=aarch64-*` **17 项**（含 `aarch64-systest`）+ `test-contract`；`poll` SMP 竞态修复与 `MODE=systest` CI 门禁已于 2026-12-10 闭环（`aarch64-checks` PR `1 2` 核 + `full-matrix-aarch64` nightly `1 2 4` 核，整包预算 `SYSTEST_TIMEOUT=300`）。**剩余**：按需迁移其余 x86-only E2E 套件（如 `terminal-present` 等） | 无硬前置 |

### aarch64 网络栈接入

首期（QEMU `virt` 上开放 `OS01_HAS_NET` 并跑通 `SUITE=network` 等价验收）已于 2026-12-05 闭环：产品内核开放网络栈与 `/proc/netstat` 唤醒归因，`make PROFILE=aarch64-clang test-aarch64-network`（`qemutests/aarch64_network_e2e.py`）覆盖单核 IRQ、单核轮询回退与双核 SMP 全链路；首期通过 virtio-mmio 接入，独立于 PCIe 二期。闭环记录见 [`changelog.md`](changelog.md#2026-12-05)。

| 后续项 | 剩余范围与验收 |
|--------|----------------|
| aarch64 SSH 登录验证 | Dropbear 已随两架构镜像装盘（`config/rootfs.mk` 的 `/bin/dropbear`）并由 `config/inittab.aarch64` 的 `sshd:once` 自启，`mk/components/dropbear.mk` 支持 aarch64；实机 Dropbear SSH 已在 RPi5 与 Dragon Q8B 验证通过；**剩余**为 QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的自动化登录验收 |

### 真机阻断：树莓派 5 & Radxa Dragon Q8B

两块真机的早期内核路径与 USB 根盘启动均已打通（RPi5 与 Dragon Q8B 均已引导至 `init` → BusyBox ash；Q8B 另已通过 ACPI `MCFG` → PCIe ECAM 的 `lspci` 验收）。

| 问题 | 类别 | 状态 / 剩余解法 | 底账 |
|------|------|-----------------|------|
| **GICv2 Group 0 / NS Group 1 交接取证** | 条件阻断 | ✅ 软件侧已就绪（PMR 写后读回审计已在代码中）；**仍待** TF-A Group 1 实测 + 实机 IRQ 覆盖（CNTP 每核 / 定向 SGI / **物理 SError 注入**）——**仅余 RPi5 侧**（PL011 RX→TTY 已由 RPi5 取得真机证据，2026-11-28，MSI-X 路径，**不属** TF-A Group 1 交接）；**Q8B 实为 GICv3（`intids=992`）不适用本项**，其 CNTP 每核 / 跨核 shootdown / `dynamic_smp_probe` 已于 2026-12-12 取得真机证据 | [`arch.md`](arch.md#aarch64-serror-与-gicv2-phase-22026-11-21) · [RP1 IRQ](testing/aarch64-rp1-irq.md) |

**平台能力上限（非阻断）**：PA 上限 40-bit / 1 TiB（未实现 `PARange` 动态探测——全树无 `ID_AA64MMFR0` 读取，IPS 为编译期硬编码）；identity map 默认 [0x0, 0x80000000)，启动块 ≥ 0x80000000 时扩到 [0x0, 0xC0000000)。详见 [`arch.md`](arch.md#平台能力上限非阻断选型需知)。

## P2 子系统与跨架构治理（代码去重与抽象校准）

前三轮（`1de664c8` / `77c1948` / `9e6fd29`）识别的 28 项治理任务（`DUP-1..12`、`ABS-S1..10`、`ABS-D1..6`）已全部闭环，详情见 [`changelog.md`](changelog.md) 与文末「近期闭环索引」。第四轮基于 `8cd79e6`（2026-12-13）**重点扫描进程管理与调度系统**（`kernel/sched/`、`kernel/arch/{x86_64,aarch64}/{sched,cpu,intr}/` 及相关架构门面头），新增 **9 项**可独立验收原子任务。所有任务均默认保持双架构零行为回归，且不阻塞主线功能开发。

### 一、进程与调度冗余 / 重复代码收敛（DUP-13 ~ DUP-15）

| 任务 | 冗余对象与现状证据 | 重构范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **DUP-13：双架构信号出队与默认动作分发状态机上提至中立 `kernel/sched/signal.c`** | `kernel/arch/x86_64/intr/trap.c:923-1035`（`arch_do_signal_delivery`）与 `kernel/arch/aarch64/cpu/user_task.c:1073-1125`（`aarch64_do_signal_delivery`）各自重复实现整套 POSIX 信号出队状态机（`pending & ~blocked` 过滤、`SIGKILL`/`SIGSTOP` 不可屏蔽、`SIG_IGN` 清除、`SIG_DFL` 默认忽略 / PID 1 免疫 / 致命退出、`sa_restorer == NULL` 终止），并出现语义漂移（x86_64 按 `1..NSIG-1` 顺序扫描、aarch64 优先 `SIGKILL` + `ctzll`；x86_64 另含 `regs == NULL` 清理分支） | 在 `kernel/sched/signal.c` 抽提中立信号出队与动作决策器（`signal_dequeue_action()`，覆盖默认动作、PID 1 免疫与 `NULL` 帧清理），架构层仅保留用户态 `sigframe` 构造、FP 保存/恢复与寄存器帧改写 | 双架构信号出队优先级、PID 1 免疫与 `SIG_DFL`/`SIG_IGN` 行为完全一致；双架构 `signal` hosttest 与 `systest` 信号用例全绿 | 可与 `ABS-S11` 同批 |
| **DUP-14：收敛全局进程链表 PID 线性查找重复循环与 `exec` 信号重置漂移** | ① 8 个文件（`kernel/sched/{core.c,diag.c,signal.c,task_mm.c,wait.c}`、`kernel/syscall/{sys_native.c,sys_proc.c}`、`kernel/fs/{procfs.c,procfs_snap.c}`）存在 19 处手写 `init_task_union.task.list` 遍历，其中 9 处为重复的按 PID 查找循环（`core.c:245,884`、`signal.c:54`、`task_mm.c:10`、`sys_proc.c:49,104`、`procfs.c:34`、`procfs_snap.c:91`），且混用 `pos->next` 与 `task_list_next(pos)` ② `arch_exec_commit()` 在 `x86_64/sched/exec.c:792` 与 `aarch64/cpu/user_task.c:971` 各自重置 `tsk->sighand` 且语义分叉（x86 仅改 `sa_handler` 遗留旧 `sa_mask`/`sa_restorer`，aarch64 整表 `memset(0)`，两者均未按 POSIX `execve` 保留 `SIG_IGN`） | ① 在 `kernel/sched/core.c` 与 `sched/internal.h` 抽提统一的 `task_find_by_pid_locked(pid_t)` 与 `for_each_task_locked()`，收敛 9 处 PID 查找（同步归并 24 行的 `kernel/sched/task_mm.c`）② 将 `exec` 信号重置上提至 `kernel/sched/exec.c:sched_exec_commit_prepared()` 的 `task_list_lock` 临界区统一处理（保留 `SIG_IGN`，其余归位 `SIG_DFL` 并清空辅助字段） | 消除分散手写 PID 查找循环；`arch_exec_commit()` 不再直接操作 `tsk->sighand`；双架构 `exec`/`signal`/`procfs` 测试全绿 | 无 |
| **DUP-15：统一双架构 FPU 保存区分配与 `idle` 停机主循环** | ① `kernel/arch/x86_64/sched/exec.c:52-61` 与 `kernel/arch/aarch64/cpu/task_arch.c:404-412` 各自实现相同逻辑的 16 字节对齐 `fpu_area_alloc()`（分配 `size + 16`、对齐清零，且 x86 用 `malloc`、aarch64 用 `kmalloc`）② `kernel/sched/core.c:848-857`（`idle_task_resume`）与 `kernel/arch/x86_64/cpu/sched_boot.c:29-37`（`arch_sched_boot_idle`）重复相同的 `arch_cpu_halt()` + `need_resched` + `schedule()` + `arch_local_irq_enable()` 循环 | 提供中立 `fpu_area_alloc()`（按 `ARCH_FPU_STATE_SIZE` 统一走 `kmalloc` 并调用 `arch_fpu_init_state(void *aligned)` 初始化架构控制字）；抽提中立 `sched_idle_loop()` 供 `idle_task_resume()` 与 `x86_64/cpu/sched_boot.c` 复用 | 全树仅一份 `fpu_area_alloc()` 与一份通用 `sched_idle_loop()`；双架构 FP/FPU、SMP idle 与 `systest` 全绿 | 无 |

### 二、硬件架构中立抽象过浅治理（ABS-S11 ~ ABS-S14）

| 任务 | 架构边界泄漏与现状证据 | 重构范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **ABS-S11：修复 `arch/thread.h` 在 aarch64 上将 `arch_signal_pending_fatal()` 静默桩死为 0 并上提至中立信号层** | `kernel/include/arch/thread.h:22-29` 保留历史 `#ifdef __aarch64__` 静态内联空桩，使 `arch_signal_pending_fatal()` 与 `arch_do_signal_delivery()` 在 aarch64 上恒返回 `0`；但中立层 `kernel/fs/file.c:740,1146,1295,1332`、`kernel/net/socket.c:174,176,204,239`、`kernel/net/sys_arch.c:460` 与 `kernel/tty/tty.c:305,327,329` 共 12 处调用它们检测阻塞 I/O 的 `-EINTR` 中断，导致 aarch64 阻塞管道/socket/TTY 无法被致命信号打断；该函数仅读取 `current->{signal,blocked,sighand,pid}`，完全架构中立（`kernel/sched/signal.c:36` 已有等价的 `signal_wait_should_abort()`） | 将致命信号检测收敛为中立 `signal_pending_fatal()`（位于 `kernel/sched/signal.c`）替换 12 处 `arch_signal_pending_fatal()` 调用；移除 `arch/thread.h` 的 `#ifdef __aarch64__` 空桩，并将 aarch64 信号投递入口对齐为统一的 `arch_do_signal_delivery()` 强契约 | 全树零 `arch_signal_pending_fatal` 空桩；双架构下阻塞管道/socket/TTY 读均可被致命信号按 `-EINTR` 唤醒，双架构 `systest` 全绿 | 可与 `DUP-13`、`ABS-D7` 协同 |
| **ABS-S12：消除中立负载均衡器 `kernel/sched/balance.c` 对 `aarch64_vm_task_editing()` 的直接架构耦合** | `kernel/sched/balance.c:18-20,248` 在中立跨核迁移热路径直接前向声明并调用 `aarch64_vm_task_editing(t)`（受 `OS01_HAS_SCHED_USER_MIGRATION` 宏门控），破坏调度核心与架构 VM 层的边界，且阻碍 x86_64 复用用户态跨核迁移路径 | 在 `kernel/include/arch/sched.h` 新增中立谓词 `bool arch_task_migratable(const task_t *t)`（x86_64 返回 `true`，aarch64 返回 `!aarch64_vm_task_editing(t)`），清除 `balance.c` 中的 `aarch64_*` 符号引用 | `kernel/sched/balance.c` 零 `aarch64_*` 符号；双架构编译、负载均衡 hosttest 与 aarch64 migration E2E 全绿 | 无 |
| **ABS-S13：将中立调度层 13 处 `#ifdef AARCH64_*` 自测钩子收口至 `sched_selftest_hooks.h`** | 第一轮 `ABS-S2` 已建立中立 `kernel/include/selftest/sched_selftest_hooks.h`，但后续 aarch64 SMP/迁移自测在 `kernel/sched/core.c:21,101,123,128,490,505,671,699,741`（9 处）、`kernel/sched/balance.c:12,249,262`（3 处）与 `kernel/sched/wait.c:181`（1 处，含内联 `extern` 声明）重新引入 13 处 `#ifdef AARCH64_*` 条件编译并直接 `#include <selftest/aarch64_user_runtime.h>` | 将上述观测与迁移否决点统一收口为 `sched_selftest_hooks.h` 中的架构中立内联钩子（如 `sched_hook_before_finish()`、`sched_hook_migration_veto()`、`sched_hook_wait_reaped()`），非自测构建编译为零开销空宏 | `grep -rn AARCH64_ kernel/sched/` 为 0 命中；aarch64 `ap-wake`、`user-runtime`（含 `migration`）与双架构 `hosttest`/QEMU 门禁全绿 | 无 |
| **ABS-S14：拆分 1540 行巨石文件 `arch/aarch64/cpu/user_task.c`，对齐双架构 `arch/<arch>/sched/` 结构** | `x86_64` 已按职责拆分为 `arch/x86_64/sched/{fork.c,exec.c,exit.c}` 与 `intr/trap.c`，而 `kernel/arch/aarch64/cpu/user_task.c`（1540 行）混装了 EL0 运行时/MM/TLS 切换、`arch_exec_*`（170 行，`arch/aarch64/sched/exec.c` 仅剩 1 个 ELF 读取函数）、`arch_exit_*`、`arch_fork_*`、`aarch64_do_signal_delivery`/`sigreturn`（150 行）、EL0 同步异常路由与自测统计桩 | 将 `arch_fork_*` 拆至 `arch/aarch64/sched/fork.c`、`arch_exec_*` 归并至 `arch/aarch64/sched/exec.c`、`arch_exit_*` 拆至 `arch/aarch64/sched/exit.c`、信号帧与 `sigreturn` 拆至 `arch/aarch64/intr/signal.c`，令 `user_task.c` 聚焦 EL0 运行时与地址空间切换 | `user_task.c` 缩减为纯 EL0 运行时/切换职责（< 600 行），双架构 `arch/<arch>/sched/{fork,exec,exit}.c` 对称；aarch64 全部 EL0/fork/exec/signal/systest 门禁全绿 | 建议在 `DUP-13` / `ABS-S11` 后或协同执行 |

### 三、硬件架构中立抽象过深治理（ABS-D7 ~ ABS-D8）

| 任务 | 过深抽象表现与现状证据 | 简化范围与目标 | 独立验收标准 | 依赖 |
|---|---|---|---|---|
| **ABS-D7：下沉 `include/arch/thread.h` 中仅 x86_64 使用的三项 TSS 启动钩子并移除伪中立门面** | `kernel/include/arch/thread.h:25-27,35-43` 将 `arch_task_init_early()`、`arch_task_boot_state()`、`arch_task_init_platform()` 包装为跨架构门面并为 aarch64 提供静态内联空桩，但全树审计显示中立层与 aarch64 零调用——三者仅在 `kernel/arch/x86_64/{platform/boot.c:108,smp/boot.c:136,cpu/sched_boot.c:26}` 内部调用（本质为 x86 TSS 专属初始化） | 将三项函数下沉为 `x86_task_init_early()` / `x86_task_boot_state()` / `x86_task_init_platform()` 并迁至 `kernel/include/arch/x86_64/task_arch.h`；配合 `ABS-S11` 移除冗余的 `kernel/include/arch/thread.h` 门面头 | `kernel/include/arch/thread.h` 已移除（不再包含 x86 TSS 钩子与 `#ifdef __aarch64__` 空桩）；双架构编译与宿主/QEMU 回归全绿 | 依赖 `ABS-S11` |
| **ABS-D8：消除 `core.c` 弱符号 `arch_context_run_deferred_work()` 并收敛微型进程生命周期头文件** | ① `kernel/sched/core.c:864` 为 `arch_context_run_deferred_work()` 保留 `__attribute__((weak))` 空默认，但双架构均已提供强实现（`x86_64/intr/context_return.c:8` 与 `aarch64/intr/trap.c:63`），且逻辑仅差 `cpu_id() == 0` 门控 ② `kernel/include/sched/` 与 `kernel/include/arch/` 存在多份 10–20 行单函数碎片头（`sched/fork.h` 10 行、`sched/boot_stdio.h` 14 行、`sched/exec.h` 15 行、`arch/exec.h` 17 行、`arch/exit.h` 17 行、`sched/diag.h` 20 行） | ① 去除 `arch_context_run_deferred_work()` 弱默认，收敛为强链接契约（或在 `context_run_return_work()` 内经 `arch_sched_run_softirq()` 谓词直接调 `do_softirq()`）② 将 `sched/{fork,exec}.h` 收拢至 `sched/process.h`，`arch/{fork,exec,exit}.h` 收拢至 `arch/process.h`，减少微型碎片头 | `kernel/sched/core.c` 零 `weak` 符号；进程生命周期头文件收敛清晰，双架构构建与 `hosttest`/QEMU 门禁全绿 | 无 |

**推荐推进批次**（全部可按单任务开独立 PR 验收）：
1. **缺陷修复与高收益快赢（消除 aarch64 `-EINTR` 静默缺陷与伪中立空桩）**：`ABS-S11` → `ABS-D7` → `DUP-13`
2. **中立调度核心净化（去 `aarch64_*` 泄漏与弱符号）**：`ABS-S12` → `ABS-S13` → `ABS-D8`
3. **进程生命周期与运行时收敛（去重与结构对称）**：`DUP-14` → `DUP-15` → `ABS-S14`

## P3 GUI

底账：[`gui/gui.md`](gui/gui.md#p3-gui-后续规划中)

| 项 | 剩余范围 | 依赖 |
|----|----------|------|
| GUI-4 原生 `libgui` 与字体资源 ✅ | 已完成去 LVGL 化并切换至原生 C11 引擎；内嵌 5 档 A8 ASCII 字体与 16×16 A8 图标；支持 `.gfont` v1 按需加载（LRU 缓存 + 引用计数）与回退字体链；正式纳入 `GUI_WIDGET_SLIDER` 与单行 `GUI_WIDGET_TEXTINPUT` | GUI-1/2/2b/3 ✅ |
| GUI-5 Window Server + compositor | surface、IPC、缓冲共享、损伤区域、Z-order、移动/缩放、遮挡、焦点/输入抓取、进程退出回收；收紧 `/dev/fb` 与重叠 gfx view 的旁路访问。设备层的损伤矩形与批量提交已就绪，但合成层仍缺 | GUI-1/2/2b ✅ |
| GUI-6 terminal 窗口化 | 渲染输出接入窗口 surface；键盘只投递到焦点终端；缩放时更新 PTY winsize 并接通 SIGWINCH（SIGWINCH ✅ 已闭环）。当前 terminal 仍直接构造单个全屏 gfx view | GUI-5 |
| 帧耗时与呈现能力 | **仍缺跨分辨率帧耗时分布统计与统一帧时序子系统**——现有计时均为诊断级（内核 present 统计、`GFX_TEST_PRESENT_AB`、terminal `[term-present]`、Tetris `elapsed_ns`），全树无 frame-timing 符号 | — |
| 内存池与资源生命周期 | 4 MiB TLSF 池实体是**每进程静态 BSS 数组**；**资源生命周期管理完全缺失**（无字体/图片加载器、无 layer/surface 对象、无引用计数；LVGL 全部图片解码器关闭）；反复创建/销毁、低内存、池耗尽测试均未做 | — |
| libc / 可选 LVGL 能力 | ① `lseek` 归位到 `libc/include/unistd.h`（声明仍在 `libc/include/sys/stat.h`）② pthread 后端（现仅非递归 mutex）③ FreeType/ThorVG/图片解码库逐项审计（源码已 vendor 但配置全关，且无审计文档） | — |
| 构建与版本维护 | **「归档成员 == 当前对象清单」无断言目标**；`libk.a` 直接 `ar rcs` 不删包——删源码后旧成员残留（`libc.a` / `libm.a` 已修） | — |
| aarch64 GUI 栈 | 显示驱动（Bochs Display PCIe + RPi5 VideoCore mailbox，`setres -l` 真机已取证）已就绪；**仍缺**：`gfx`/`gui`/`gui-desktop` E2E 套件仍是 x86-only | 显示驱动 ✅ |

顺序：**GUI-4** → **GUI-5** → **GUI-6**；GUI-5/6 是独立系统工程，不与首版单进程桌面捆绑。

## P4 硬件适配

底账：[`driver/driver.md`](driver/driver.md#roadmap-p4-硬件适配待办技术底账)

| 项 | 剩余范围 | 借鉴 |
|----|----------|------|
| 真机启动 (USB) | x86_64 侧仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机自举路径，并采集控制器 BDF、固件版本、外设 `VID:PID`、协商速度、拓扑与热拔插日志。代码路径与 QEMU 验收已闭环（`SUITE=usb-boot` 6/6 + `SUITE=usb-hid`）；**aarch64 侧已先行闭环**（RPi5 真机 USB 根盘） | Tilck |
| USB 大容量存储覆盖 | 现仅 **BOT**（协议 0x50）、**512 字节逻辑块**、**32 位 LBA**；**无 UAS**、**无 4Kn**、**无 >2 TiB**、**无热插拔重探测**（`xhci_msc_probe_controller()` 仅 init 调用一次），**无用户态挂载入口**（无 `mount` syscall） | Linux usb-storage |
| NVMe 驱动 | PCIe NVMe 1.4+ 控制器，Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备（`kernel/` 下无任何 nvme 代码） | Linux nvme / HelenOS |
| HPET clocksource | 真实硬件跨平台高精度定时器源（全树无 hpet 实现） | — |
| ACPI 电源管理（休眠） | **FADT 仅取 offset 64 的 PM1a 块**、**MADT entry 全量解析**，**DSDT/AML 未解析**；**S5 关机已闭环**。**剩余 S3 睡眠/唤醒**（SLP_TYP 选择、进入与唤醒路径、真机验证） | — |
| ACPI `_PIC(1)` 与 DSDT `_PRT` 中断路由 | 当前无 AML 解释器，x86_64 `x86_pci_route_gsi()` 优先信任固件写入 `0x3C` 的 `int_line`，未分配时回退 Q35 公式（`16 + ((slot + pin - 1) & 3)`），未切换 `\_PIC(1)` APIC 模式且 `arch_irq_register_gsi()` 不支持共享 GSI。**剩余**：接入轻量 AML 解释器（如 uACPI / LAI）→ 切 ACPI 模式并执行 `\_PIC(1)` → 按桥拓扑求值 `_PRT` / `LNKx._CRS` → 同步 IOAPIC 触发极性与共享 GSI 链，以覆盖真机 UEFI 与多级 PCIe 桥 | Linux ACPI PCI IRQ / uACPI |

## P5 ABI 扩展/兼容性

底账：[`syscall/syscall.md`](syscall/syscall.md#roadmap-p5-abi-扩展--兼容性缺口技术底账) · [`libc/libc.md`](libc/libc.md#5-已知限制) · [`signal/signal.md`](signal/signal.md#信号侧缺口汇总roadmap-p5) · [`fs/filesystem.md`](fs/filesystem.md#procfs-缺口roadmap-p5)

依赖链：`ELF loader ✅ → 动态链接器 T1/T2/T3/T4 ✅（双架构）→ Alpine apk/musl`；`futex ✅ → clone → pthread`；`socket ✅ → AF_UNIX`；`mbedTLS ✅（仅入库为 `libmbedtls.a`；`ospkg` 已直接使用其 SHA-256 做包校验，但未接入 BusyBox）→ HTTPS`；`ospkg ✅（原生包管理客户端，2026-12-10）→ 自有包生态`。

| 项 | 剩余范围 |
|----|----------|
| 动态链接器 | T1/T2/T3（x86_64，2026-11-28）与 T4 aarch64 对齐（2026-12-05）已闭环（`PT_INTERP` 装载 + `ld.so` / `libc.so` 随镜像发布，`MODE=systest` 夹具跑通 QEMU E2E）。**剩余**：① dlopen/dlsym ② GNU hash（库侧严格拒绝）③ `.so` 内 TLS ④ lazy PLT（当前 eager）⑤ 解释器 ABI 裁决——GNU-note 主镜像 + PT_INTERP 维持 exec 两入口 `-ENOEXEC`，打开前须先裁决「解释器任务级 ABI 分流」 |
| rt_sigaction | 现代信号语义（SA_RESTART / si_value / 实时信号）——**载体已有**（`sys_native_signal` 存取 `sa_flags`/`sa_mask`/`sa_restorer`，trap 侧合入 `sa_mask`，libc `sigaction()` 是真实入口），**但三项语义 0/3**：内核仍无原生 `SYS_sigaction`，兼容层只转发到 `SYS_signal`，`SA_RESTART` 全树零消费、无 `si_value`、无实时信号（`NSIG 32`） |
| clone/pthread | x86_64 线程上下文前置已闭环（2026-11-24）。**剩余**：内核无 `SYS_clone`（Linux nr 56 直接映射到 `SYS_fork`）；libc 只声明 mutex 一族，无 `pthread_create` / 线程 / 条件变量 / 信号量 / 递归 mutex |
| FIFO 命名管道 | `S_IFIFO` 语义 + mkfifo（当前仅有 pipe 的合成 stat，无 mkfifo） |
| 作业控制（剩余） | **只剩 stop/continue 状态机 + SIGCONT 恢复 + shell 的 bg/fg/jobs**——`TASK_STOPPED` 有定义但内核无任何置位点，TTY 明确丢弃 VSUSP 字符。**控制终端与前台进程组语义已具备**（`fg_pgrp`、`tcsetpgrp`、`SYS_setpgid` 自动同步、`tcsetpgrp` 的 guest 侧覆盖），无需重做 |
| /proc 完善 | `/proc/<pid>/stat` 不存在；`status` 仍缺 signal mask 与 utime/stime（`task_t` 用户/内核 tick 记账前置已随 itimer 闭环）；`cmdline` 完全缺失。**相邻但不属本项**：per-open 的 `/proc/<pid>/maps` 快照、`/proc/platform` 与 `/proc/boot_id`（随 `ospkg` 落地，2026-12-10）——后两者是平台/启动标识而非 per-pid 内容 |
| HTTPS/TLS | **首版已闭环（2026-12-13）**：冻结 BusyBox 内建 TLS 路线，x86_64 网络套件新增 `wget_https`——guest 经 `10.0.2.2:18443` 下载已知 payload，host fixture 记录本轮 TLS 请求；`make test-qemu SUITE=network` 以 `12 passed` 为门禁。**剩余**：aarch64 网络套件不启用 HTTPS 用例（矩阵维持 11 项）；`libmbedtls.a` 仍未链接，`ospkg` 只复用其 SHA-256（不含握手） |
| AF_UNIX/socketpair | **匿名流式首版已闭环（2026-12-13）**：`SYS_socketpair = 89` + `FD_UNIX_SOCKET` 双向有界环，支持双向字节流、`send/recv` flags 0、`readv/writev`、poll/select（含 `events=0` 终止唤醒）、`dup/fork/exec`、`fstat`/`/proc/self/fd`、`SHUT_RD/WR/RDWR` 与 `EPIPE`；`socket()` 现在对非 `AF_INET` 在就绪检查前返回 `EAFNOSUPPORT`。**剩余**：命名/抽象地址、`SOCK_CLOEXEC`、数据报、辅助消息、Linux 兼容表映射 |
| Alpine apk/musl | musl 二进制包兼容路线——前置裁决见「动态链接器」行的解释器 ABI 裁决。**相邻但不覆盖本项**：OS01 原生包管理路线 `ospkg`（static-PIE 客户端，2026-12-10）已闭环，但走自有索引与包格式，**不等价于** apk 仓库兼容 |

## 其他 OS 设计借鉴

| 建议优先级 | 新任务与首版范围 | 完成条件 | 设计来源 |
|---|---|---|---|
| P1 | **让用户程序主动收紧系统调用权限**。借鉴单向收紧原则，首版允许程序在打开输入后放弃后续路径打开权限；原生和兼容入口共用策略，限制随 fork/exec 继承。 | 两架构 systest 证明：已打开的 FD 仍可读，`open` 和 `openat` 均被拒绝，子进程和替换后的程序维持限制，再次调用也无法恢复权限。兼容入口在支持它的 profile 上覆盖。 | OpenBSD 允许进程逐步放弃一组操作。[pledge(2)](https://man.openbsd.org/pledge.2) |
| P5 | **为用户态事件循环提供持久订阅**。在现有 poll 就绪判定上试做 BSD 风格的事件队列，首版只接管道可读和单调时钟定时器，供终端或桌面循环一次等待两类事件。 | systest 覆盖先写后订阅、先订阅后写、定时器到期和删除订阅；关闭管道再复用同一 FD 编号时，新管道不得收到旧订阅的通知。**前置**：`poll` SMP 竞态修复与 `MODE=systest` PR/nightly CI 门禁已于 2026-12-10 闭环。 | BSD kqueue 的注册、就绪检查与批量取回机制。[kqueue(2)](https://man.openbsd.org/kqueue.2) |

权限收紧和事件队列涉及新用户态 ABI，各自先用一个调用方验证语义，再扩大覆盖范围。

---

## Parked（未闭环 follow-on，随时可拾起）

当前仍挂起项（均不阻塞主线）：

- **`test_aarch64_geni_console` 宿主用例红灯——master 既有问题，与 DUP-5 无关（2026-12-12 复核，未修）**：
  - `make PROFILE=x86_64-clang test-host`（332 个二进制）中唯一失败项：`child exited with status 1` + `printed summary reports 57 failure(s)` + `7 case(s) reported FAIL`，套件行为 `total=8 passed=1 failed=7 skipped=0`（只有 `test_pl011_type_avoids_geni_mmio` PASS）。
  - 症状：`aarch64_uart_is_geni()` 在 fixture 中返回假（`hosttests/cases/test_aarch64_geni_console.c:253`），GENI SE 寄存器读全 0（`:371` / `:381` / `:410` / `:423` / `:424` 期望 `START_READ_CMD` / `S_RX_FIFO_LAST_EN`），控制台 RX 通道始终不投递字节（`test_console_rx_pending()` 为假、`test_console_rx_getc()` 返 0）。
  - **不是 DUP-5 引入**：在合并前的干净 master `cfcb8dfa` 上单独跑同一用例，失败签名逐字一致（57 failures / 7 cases FAIL）；DUP-5 分支未触碰任何 geni / serial 文件。该用例最近三次改动来自 master 的 serial 重构链（`84939033` 架构中立 `uart_ops` + `serial_core`、`b4e4f64d` RX drain/poll 统一、`2fbae369` master CI 红灯修复）——具体根因待定位。
  - 复现：`make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_geni_console'`（合并前后均可复现）；完整 `test-host` 日志见 SDD 归档 `.superpowers/sdd/2026-12-12-dup-5-virtio-net-core/task-4-rebase/04-test-host.log`（工作区产物，未入库）。

- **aarch64 RP1 MSI-X / 控制台 RX 中断评审 deferred minors（2026-11-28）**：
  - RPi5 实机 `rp1_irq_probe` A/B 诊断计数对比（可选）：标准镜像已完成 RPi5 实机冷启动 `PL011 console RX armed via RP1 source=25 intid=160` 与 `ash` 交互验证；如需留存 `irq` vs `poll` 字节计数对比，可再重编诊断镜像执行 `tools/tests/aarch64_rp1_irq_board.py`（详见 `testing/aarch64-rp1-irq.md`）。

- **GUI QEMU suite 中 guest 侧 `test_lvgl` 的用户态 SIGSEGV（2026-10-22 偶发）**：
  - 第二轮修复期间观察到一次（SMP 1 `smoke` 报 `rc=139`，`0x49884D` memset），后续运行与最终干净门禁均未复现。未修、未声称已修。后续需在能复现时抓寄存器/栈再定位。详见 [GUI-2 验证报告](superpowers/reports/2026-10-22-gui-2-validation.md) §7.5。

- **测试配置 QEMU 中 ash 用户态 SIGSEGV（2026-10-24 偶发）**：
  - 验证 terminal ARM 时观察到一次，后续放慢命令发送后通过。尚未定位，详见 [terminal ARM 调查](debug/2026-10-24-fbtest-terminal-arm-validation.md)。

- **消除 NR_CPUS / 动态 SMP 评审 deferred minors（2026-11-29，均 Minor，不阻塞主线）**：
  - **验证/框架**：`kernel/selftest/test_aarch64_user_migration.c` 只由既有已坏的 `MODE=user-runtime USER_RUNTIME_CASE=migration` 变体编译，需手工确认链接后再修该变体。
  - **高核数覆盖**：spec §3.5.3 的 128 核 sched 选核 / IPI 目标遍历 / TLB shootdown 单测未单独存在（65 核已覆盖多字路径，`cpumask` 有 128 核用例）。x86 `dynamic-smp` 无 bit64 握手行（靠 online/ipi_ready/scheduler_ok + 末核证据覆盖）。AArch64 GICv3 16/65 未进 CI，建议加 nightly job。
  - **测试夹具**：host mock 用固定 128 槽 arena 而非 spec 的动态分配（fail-closed，65/128 已覆盖）。
  - **KASAN/构建**：KASAN leg 会在共享 `build/x86_64-clang` 留下 ASAN 对象，其后非 KASAN 套件链接失败，需 `make clean` 或隔离 build root；全用户态 KASAN `sched_unblock_blocked` #GP 的既有债已于 2026-11-30 根因闭环并修复——根因不是链表写坏，而是 KASan 构建把栈保护 guard 切成 linux-gnu 三元组的 TLS guard（`%fs:0x28`），内核态无 FS base，修复为 `-mstack-protector-guard=global`（见 [`build/build.md`](build/build.md) 的 `san-ubsan` / `san-kasan` 段与定位报告）。
  - **代码 minor**：`gic_send_sgi_mask` GICv2 分支合成 `1u<<cpu` 而非 banked target byte；`gic_irq_config` v3 把 legacy `uint8_t targets` 当逻辑 CPU。
  - **其它**：`user/monitor/collect.h` 保留 `MONITOR_MAX_CPU=8` 与 1024 字节 `/proc/stat` 读取上限，65 核下 monitor 读不全；`test_aarch64_sched_tick` / `test_aarch64_user_migration` 的 256 槽诊断 arena 对 >256 核拓扑无界。

- **Craton 改名暂缓（2026-11-17 用户决定）**：
  - README + boot logo 已改（`13c379be`）并验收；**GitHub repo 名与其余 OS01 字符串（2026-11-17 实测 5159 处 / 926 文件：docs 317、kernel 207、hosttests 154、qemutests 99、user 42、libc 23）明确暂缓**，含 `OS01_*` 构建标识符族（`OS01_PROFILE_FILE` / `OS01_SYSTEST` / `OS01_SELFTEST` 等）、include 路径 `<os01/compiler_rt.h>`、LICENSE/README/AGENTS.md 标题行。机械但广面的替换，宜与 repo 重命名同批做。
  - aarch64 boot logo 字标区缝隙透出灰色 (152,152,152) 底层小字（2026-11-08 起既有，疑为固件/早期控制台文字残留，logo 不做整带清除）：可作日后清理项（画字标前清带）。


## 近期闭环索引（2026-12-10 ~ 2026-12-13）

完整「做了什么 / 关键结论 / 验证」见 [`changelog.md`](changelog.md)；此处只列条目名。

| 闭环项 | 日期 | 详情 |
|--------|------|------|
| **子系统与跨架构治理 DUP-9：双架构 CPU 特性缓存 / 熵降级状态机与 `file.c`/`poll.c` FD 分发收敛**（新增中立 `kernel/arch/cpu_features.c` 与 `kernel/arch/random.c` 收敛原子缓存与 STRONG×4/WEAK×4/NONE 降级状态机；`file.h` 引入 `struct file_ops` 消除 `file.c`/`poll.c` 集中式 `switch (f->type)` 扇出；双架构 `systest`、`test-host` 全绿） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S10：devfs 延迟发布注册表与 `main.c` 解耦**（`devfs_register_publisher()` / `devfs_publish_deferred()` 在 `fs_boot_prepare()` 自动刷出 `pci_devfs` / `usb_devfs` / `fan`，`kernel/core/main.c` 零硬编码 `*_devfs_register_all()` 调用；`test-aarch64-pcie` 与双架构 `systest` 全绿） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S8 + DUP-11：AArch64 PCI MSI 独立域分发与 GICv2 SPI 生命周期 / MSI-X 表空解绑共享**（新增 `pci_msi.c` 以强 getter 有序表（`gicv3_its` → `gicv2m` → `bcm2712_mip`）唯一实现 `arch_pci_msi_domain()`，失配/NULL 回退 GICv2m，`gicv2m_msi.c` 退回纯后端；`gic_spi_msi.c` 收敛 GICv2m 与 BCM2712 MIP 逐行重复的 SPI bind/unbind（v2m 钉目标位 `0x01`，MIP 传 BSP 目标位）；`pci_msi_table.c` 三后端共用 `aarch64_msi_unmap_table_noop()`，MIP 删弱 mapper 声明改直调） | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S9：净化 `arch/thermal.h` 的 x86 MSR 泄漏并上提 `timekeeping_epoch_to_datetime()`** | 12-13 | [changelog](changelog.md#2026-12-13) |
| **子系统与跨架构治理 ABS-S7：`e1000.c` 迁至中立 `kernel/driver/` 并复用 `pci_map_bar_mmio()` / `arch_irq_register_gsi()`** | 12-13 | [changelog](changelog.md#2026-12-13) · [net](net/network.md) |
| **RPi5 真机取证（`rp1-eth` MSI-X + 8 MiB DMA SHA256 / UDM `/proc/devices` / VideoCore `setres -l` / `ospkg` 热更新）** | 12-13 | [changelog](changelog.md#2026-12-13) · [driver](driver/driver.md#rpi5-板载千兆网卡cadence-gem--macb2026-12-09) |
| **PCIe 总线二期（Type 1 桥 INTx swizzle / 祖先 BME / `dma-ranges` / Modern `virtio-pci` & `virtio-net-pci` + QEMU MSI-X & INTx 数据面 E2E）** | 12-13 | [changelog](changelog.md#2026-12-13) · [arch](arch.md#缺口-1pcie-总线二期与设备生态) |
| **子系统与跨架构治理 DUP-10：aarch64 日志格式化并回中立 `log/log.c`**（删除 `arch/aarch64/runtime/{log_impl,memcpy,strcmp}.c` 历史副本（与 `-lk` 冗余），`kernel/log/log.c` 迁入 `NEUTRAL_KERNEL_C_SOURCES`；统一 `%lx`/SMP 行级锁/`g_log_level`；修复 `Pos.lock` BSS 零值=已锁导致 aarch64 FB 路径首调挂死的潜伏缺陷；Q8B 取证的 `%04u` 原样打印异常随之消除） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 ABS-D6：拍平 RTC 双层透传封装**（删除 `kernel/driver/rtc.c` 弱默认 + 判空转发与空壳 `<arch/rtc.h>`，双架构 `rtc_cmos.c` / `platform/rtc.c` 直接实现 `<driver/rtc.h>` 的 `rtc_read/write_datetime` 强契约；头文件四层收敛两层；x86 补 NULL 守卫） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 ABS-D5：删除 PCI 旧 MSI-X 双轨抽象层**（删除 `pci/core.c` 150 行零调用者的 `pci_msix_{find_table,prepare,unmask,enable}` 与双架构 `arch_pci_msix_{map,unmap}` / `arch_pci_msi_address` 弱/强钩子（含中立层硬编码 LAPIC 地址的弱默认），全树收敛至唯一 `arch_pci_msi_domain()` 抽象；宿主 mock 并入 `pci_msi_domain_ops`，GICv2m 宿主用例改 `aarch64_v2m_query()`） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 DUP-12：清理 `e1000.c` 零调用者的旧单实例 lwIP/启动双轨代码**（删除 7 个零外部调用者的旧过渡 API 与全局单例及仅服务旧路径的实例字段，仅保留单一 `net_device` + `pci_driver` 路径；为 `ABS-S7` 中立化迁移解障） | 12-12 | [changelog](changelog.md#2026-12-12) |
| **子系统与跨架构治理 DUP-5：VirtIO-net 协议层与传输层解耦**（架构中立核心 `kernel/driver/virtio_net_core.c` + `kernel/include/driver/virtio_net_core.h` + `kernel/include/bus/virtio/vring.h`；PCI Legacy `kernel/arch/x86_64/driver/virtio-net.c` 与 virtio-mmio `kernel/driver/virtio_net_mmio.c` 只留传输附着，差异经 `struct virtio_net_profile` 表达；新增宿主用例 `test_virtio_net_mmio` 与场景 `net.virtio.mmio_core`） | 12-12 | [changelog](changelog.md#2026-12-12) · [net](net/network.md#网卡驱动面现状2026-12-11-复核) |
| **Dragon Q8B 真机取证（UDM `/proc/devices` + TC956x 网卡 DMA + xHCI / USB 根盘 / HID）**（TF 卡与 U 盘两轮启动；8 MiB 往返 sha256 一致；`irq_mode=poll` 属设计内；收方向 50 ms 轮询节奏限制已定位） | 12-12 | [changelog](changelog.md#2026-12-12) · [driver](driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11) |
| **子系统与跨架构治理 ABS-D2：收敛中断分发过度分层与危险 weak 弱桩**（`kernel/intr/vector_dispatch.c` 下沉 x86_64；`arch_irq_select_controller` / `arch_irq_dispatch` 去掉 weak 桩改强链接契约；`arch_irq_hooks.c` 只留 4 个恒等映射弱默认；新增链接期契约验证用例） | 12-10 | [changelog](changelog.md#2026-12-10) · [arch](arch.md#中断-hook-三段式) |
| **Dragon Q8B PCIe 网卡 TC956x / QPS615 + 中立 dwxgmac XGMAC 核心**（Synopsys XGMAC v3.01a 协议层上提为架构中立 `kernel/driver/dwxgmac.c`；`kernel/driver/tc956x_net.c` 覆盖 QPS615 / TC9564 与 QCA8081 PHY；UEFI 侧采集 PCI BAR 并预映射 BAR0/BAR4） | 12-11 | [changelog](changelog.md#2026-12-11) · [driver](driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11) |
| **`poll` SMP 阻塞唤醒竞态修复 + aarch64 `MODE=systest` CI 门禁**（`wait_queue_disarm_wq()` 持 `wq->lock` 串行摘链；`poll_core_release()` 先清订阅再摘链；`do_poll_core()` 在 `schedule()` 返回后显式开中断；`MODE=systest` 进入 PR 与 nightly 矩阵并由 `check_ci_schedule.py` 强制校验；整包超时预算钉为 `SYSTEST_TIMEOUT=300`） | 12-10 ~ 12-11 | [changelog](changelog.md#2026-12-10) · [arch](arch.md#缺口-2e2e-套件-aarch64-化) |
| **RPi5 真机 HDMI 显示后端（VideoCore 属性 mailbox）**（架构中立 `kernel/driver/vc_mbox_fb.c` 帧缓冲核心 + `fb_backend_ops` 后端解耦 + BCM2712 mailbox 传输 + `rpi5_fb.c` 板级附着，4K ping-pong 重映射与 fb writer lease） | 12-10 | [changelog](changelog.md#2026-12-10) · [driver](driver/driver.md#帧缓冲驱动) |
| **`ospkg` 原生包管理客户端 + 其前置契约**（static-PIE 用户态客户端，mbedTLS SHA-256 校验包完整性，事务化安装/升级/回滚；前置补齐 FAT32 同目录原子 `rename()`、`/proc/platform`、`/proc/boot_id` 与 BusyBox `gunzip`） | 12-10 | [changelog](changelog.md#2026-12-10) · [ospkg](ospkg/design-spec.md) |
| **5 阶段优雅关机（init / net / UDM 联动）** | 12-10 | [changelog](changelog.md#2026-12-10) |
| **ABS-D4：收敛 UDM `pci_bus_type` 与旧 `pci_core` 双轨注册桥接层**（删除 `pci/core.c` 的 `s_pci_drivers_head` 与重复绑定循环，由 `device/core.c` `bus_bind_all()` 统一按匹配优先级绑定；`pci_bus_type` 消除 `device_get()` 双所有权；保留 `.pci_drivers` 段与 `PCI_DRIVER_DECLARE` 兼容） | 12-11 | [changelog](changelog.md#2026-12-11) · [driver](driver/driver.md#udm-2-多总线并网pci--platform--usb--virtio2026-12-06) |
| **ABS-D3：帧缓冲写入视图归位 + thermal 共享缓存归位**（删除 `arch_fb_write` 弱门面，视图 API 进 `kernel/driver/fb_state.c`，双架构强 `fb_copy_rgb32`；共享 thermal 缓存 TU 迁至 `kernel/driver/thermal.c`；`aarch64_boot_logo.py` 补 virtio-rng 并改标记驱动截图） | 12-11 | [changelog](changelog.md#2026-12-11) |