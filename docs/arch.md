# 架构抽象层（multi-arch）

OS01 同时支持 **x86_64** 和 **aarch64**（后者仅 UEFI 启动路径）。本系统最重要的统一模式是：

> **weak-default + strong-override**：每个 arch-neutral 头文件位于 `kernel/include/arch/<topic>.h`，作为派发 facade。弱默认实现在 `kernel/<subsys>/arch_*.c`（FATAL-halt / panic-on-call / silent no-op / identity），强覆盖实现在 `kernel/arch/<arch>/<topic>.c`（per-arch 真实现）。链接器按强覆盖优先解析。`SUBSYS_INITCALL()` + `.subsys_init` section 用于 driver 自注册。

下面列出本模式涉及的所有 facade-override 对（截至 v25 arch-cleanup 系列完成，2026-11-07 新增「启动编排 facade」一行）。

---

## Facade / override 矩阵

| Facade 头（arch-neutral） | 弱默认实现 | x86_64 强覆盖 | aarch64 强覆盖 | 用途 |
|---|---|---|---|---|
| `arch/include/regs.h` | — | `arch/x86_64/regs.h` | `arch/aarch64/regs.h` | `pt_regs_t` 跨 arch 定义；`arch_cpu_pause()` 共享 helper（替换 rwlock 本地 `#if` switch） |
| `arch/include/irq.h` | `intr/arch_irq_hooks.c`（FATAL/identity/no-op） | `arch/x86_64/intr/irq_entry.c`（原生入口适配）+ `irq_hooks.c`（controller / 业务） | — | 中断 controller selection / gsi↔vector / dispatch 三段 hook；do_IRQ 从 `intr/pic/8259A.c` 移出 |
| `arch/include/rtc.h` | `driver/rtc.c` core（走 `arch_rtc_read/write` hook） | `arch/x86_64/platform/rtc_cmos.c` + `rtc_pie.c`（CMOS port I/O + BCD + UIP regA bit7 + BIN regB bit2；PIE/LAPIC/TSC 校准） | — | 实时时钟 + PIE |
| `arch/include/fb_write.h` `arch_fb_write_begin/end` | `driver/arch_fb_write.c`（弱默认：直绘 `Pos.FB_addr`，无 coordinator） | `arch/x86_64/platform/fb_write.c`（强覆盖：display coordinator writer lease，lease 内嵌于调用方持有的 `fb_write_view`） | —（用弱默认） | 独占 framebuffer 写入视图；`fb_write_view` 自持 arch 私有存储，`snap` 指针在 begin→end 之间有效 |
| `arch/include/subsys.h` | — | `arch/x86_64/linker.ld` 收集 `.subsys_init` | — | 10 driver 自注册（apic/pic/pit/lapic-timer/timer/serial/keyboard/ahci/pci/net）；`arch_register_subsys()` 缩到 7 行 loop |
| `arch/sched/...` `kernel_thread_entry` | `sched/arch_kernel_thread_entry.c`（panic-on-call） | `arch/x86_64/cpu/thread_entry.S` | — | arch-neutral 调度器线程入口；`task.c` 不再 include per-arch 头 |
| `memory/pmm.h` `pmm_init(boot_context*)` | —（无弱默认：三项 `pmm_arch_*` 策略 hook 每架构强定义，缺失即链接失败） | `arch/x86_64/memory/{pmm_arch.c,pmm_reserve.c}`（E820 normalize/4 GiB zone split + 遗留前缀 reservation `[0, ceil2M(metadata_end_pa))`） | `arch/aarch64/memory/{pmm_arch.c,early_arena.c}`（读 `aarch64_ram_map_get()`；zone split 显式 `UINT64_MAX`；reservation 返回已发布 arena，未准备报 `-EINVAL`） | 物理内存 arch-neutral 入口；`MEMORY_RANGE[]` 中介；RAM-relative indexing（`pages_struct + ((start - lowest_ram) >> 21)`） |
| `arch/boot_memory.h` `arch_boot_direct_map_init/ready/ranges` | 无默认实现；每架构提供同名后端 | `arch/x86_64/memory/boot_direct_map.c`，checked `vmm_init()` + zone cutoff | `arch/aarch64/memory/boot_direct_map.c`，arena + strict TTBR1 + AP 验证 | 启动期共同契约；coverage 是映射 RAM，包含已占用页；动态 VMM 不在 M1 范围内 |
| `log/log.h` `_log_*_impl` 宏 | `log/log.c` core（gate-wrapped） | `core/log.c` 走 `_log_writev` + vsnprintf + serial | `arch/aarch64/runtime/log_impl.c` 走 `kputs(fmt)` 忽略 variadic | 跨 arch 日志；aarch64 `-nostdlib` 无 vsnprintf |
| `arch/smp.h` `arch_smp_boot_aps(cpu_count, entry, per_cpu_data)` + `arch_smp_last_status()` + AP 钩子（`arch_smp_ap_cpu_init/post_online/publish_ipi_ready/enter_idle`）+ `arch_smp_post_boot_hook` + 快照 helper（`arch_smp_status_fail()` / `arch_smp_status_consistent()` / `arch_smp_popcount64()`） | `kernel/core/smp.c`（公共编排 `arch_boot_aps()`：前置不变量 + 结果核验 + Fail-Closed `boot_failure_stop`；AP 状态机 `smp_ap_common_entry()`：cpu_init→online=1(RELEASE)→post_online→irq_enable→mb→ipi_ready→idle；`arch_smp_post_boot_hook` weak no-op） | `arch/x86_64/smp/smp.c`（trampoline 传 `(cpu_id, gs_base)`；INIT-SIPI-SIPI + online/scheduler_ok 有界等待 + TSC 握手） | `arch/aarch64/smp/smp.c`（PSCI CPU_ON + 启动槽 `entry`（offset 40 复用）+ `secondary_entry.S` 经 callee-saved `x20` 调用共享入口；Fail-Closed，DEGRADED 路径已删） | 统一 SMP AP 启动语义与失败策略（2026-11-19 闭环，spec/plan 见 `docs/superpowers/`）；**失败路径快照补全**（2026-11-29 闭环）：`requested`/`online`/`online_mask` 在成功与失败路径都填真实进度，失败三元组由两架构共用的 `arch_smp_status_fail()` 写入且**绝不触碰进度字段**——底账见 [`smp/smp.md`](smp/smp.md#统一-smp-启动状态快照契约) |
| `arch/boot.h` 启动编排与阶段校验钩子（`arch_early_init` / `arch_boot_memory` / `arch_pre_subsys_selftest` / `arch_boot_controllers` / `arch_boot_percpu` / `arch_boot_devices` / `arch_boot_device_nodes` / `arch_boot_smp_prepare` / `arch_boot_aps` / `arch_boot_runtime` / `arch_boot_validate` / `arch_post_smp_selftest` / `arch_early_panic` + 无用户态专用 `arch_start_kernel_idle`） | 无弱默认 —— 缺实现即链接失败 | `arch/x86_64/{platform/boot.c,memory/boot.c,smp/boot.c,platform/boot_contract.c}`（转调 `x86_64_boot_early/memory/controllers/devices/device_nodes/percpu/aps` 及能力核验） | `arch/aarch64/{boot/main.c,platform/boot_contract.c}`（原 `aarch64_main()` 改写为同名 facade 实现及能力核验） | 双架构共用单一 `kernel_main` 入口（2026-11-07 闭环，BOOT-4 统一阶段契约与三检查点能力核验）；配合 `arch/features.h` 的 `OS01_HAS_VFS` / `OS01_HAS_USERSPACE` 编译期特性门裁剪缺省阶段 |
| `arch/cpu_features.h` `arch_cpu_features()` + `arch_cpu_has_{fpu,virt,cache_coherency}()` | —（无弱默认，每架构强定义） | `arch/x86_64/cpu/features.c`（CPUID leaf 1 EDX.FPU / ECX.VMX + 0x80000001 ECX.SVM + x86 架构缓存一致性；原子缓存） | `arch/aarch64/cpu/features.c`（`ID_AA64PFR0_EL1` FP/EL2 + ARMv8-A 架构缓存一致性；原子缓存） | 统一硬件 CPU 特性位图（`ARCH_CPU_FEAT_FPU` / `VIRT` / `CACHE_COHERENCY`） |
| `arch/context.h` 用户态首入、返回工作与原生恢复门面（`arch_task_prepare_user_entry` / `context_run_return_work` / `arch_context_run_deferred_work` / `arch_context_reschedule_return` / `arch_context_deliver_return_signals` / 汇编 `ARCH_CONTEXT_RESTORE_FRAME`） | `sched/context_return.c` 提供 `context_run_return_work()` 共享编排（FULL：deferred → reschedule → false 立即返回 / true 交付信号；SIGNAL_ONLY：仅信号）及 `arch_context_run_deferred_work` 弱默认（`W`，no-op）；其余钩子无弱默认 | `arch/x86_64/cpu/task_arch.c`（首入准备）；`arch/x86_64/intr/context_return.c`（强 `T` softirq/GS `need_resched`/signal 循环与 CPL3 判定）；`arch/x86_64/intr/entry.S`（`ret_from_intr` 16B 对齐 ABI 适配器 + `arch_context_restore_frame` 同址别名） | `arch/aarch64/cpu/user_task.c`（首入准备 + 强 `T` `arch_context_reschedule_return` 帧/VM/CPU 就绪与二次校验）；`arch/aarch64/intr/trap.c`（强 `T` 信号钩子 + `aarch64_el0_irq` FULL）；`arch/aarch64/intr/entry.S`（`arch_context_restore_frame` 同址别名）；`arch_context_run_deferred_work` 沿用弱默认 `W` | 统一双架构用户态首入、返回阶段顺序与原生恢复入口（2026-11-20 闭环）；原生特殊栈（x86_64 IST/NMI/spurious/exception restore-only、aarch64 EL1h IRQ/sync 与 legacy probe false）保留原局部路径 |

**共同模式**：多数 facade 满足「weak default 提供无操作/panic/FATAL/identity 默认行为，strong override 提供真实现，per-arch 通过头文件位于 `kernel/include/arch/<arch>/` 镜像」。链接器强覆盖优先解析同名符号。**没有运行时分派**：编译期决定。

---

## 页表层级（arch-neutral 命名）

**v25 统一**：x86_64 PML4/PDPT/PDE 三层命名 → Linux/ARM 标准 **PGD/PUD/PMD/PTE** 四层。Bit-constant 同步 rename：

| 旧名（x86_64） | 新名（arch-neutral） |
|---|---|
| `mm->pml4` | `mm->pgdir` |
| `vmm_walk_pml4` 等 | `vmm_pt_walk` |
| `PAGE_GDT_SHIFT` | `PAGE_PGD_SHIFT` |
| `PAGE_USER_GDT/Dir/Page` | `PAGE_USER_PGD/PUD/PMD` |
| `PAGE_KERNEL_GDT/...` | `PAGE_KERNEL_PGD/PUD/PMD` |
| `PAGE_USER_4K/4K_RO` | `PAGE_USER_PTE/PTE_RO` |
| `PAGE_KERNEL_4K` | `PAGE_KERNEL_PTE` |
| `PAGE_KERNEL_MMIO` | `PAGE_KERNEL_PMD_NOCACHE` |
| `PAGE_Present` | `PAGE_VALID` |
| `PAGE_U_S` | `PAGE_USER` |
| `PAGE_R_W` | `PAGE_WRITE` |
| `PAGE_PS` | `PAGE_HUGE` |
| `PAGE_XD` | `PAGE_NO_EXEC` |
| `PAGE_Global` | `PAGE_GLOBAL` |
| `PAGE_PCD` | `PAGE_CACHE_DISABLE` |
| `PAGE_PWT` | `PAGE_WRITE_THROUGH` |

~150 站点 rename（vmm.c / sched COW fork / elf loader / vma/uaccess/fb/futex / `test_uaccess.c`）。保留 x86_64 `head.S` 的 `__PML4E`/`__PDPTE` 硬件 label（asm 段不可改）+ `kernel/include/memory/vmm.h` 的 PTE bit-position 常量（标为 x86_64 PTE 格式专属）。

**Bit-position 仍 per-arch**（PGD/PUD/PMD 是层级名，PTE bit 字段 ISA-specific）。aarch64 PTE bit 与 x86_64 不同，由 `kernel/arch/aarch64/memory/page_table.c` 自管。

---

## bootinfo ABI

- `kernel/include/core/bootinfo.h` — arch-neutral 部分：`struct boot_context` v2 ABI（magic/version/size/flags + 内存图 + 帧缓冲 + RSDP/FDT 指针）
- `kernel/arch/x86_64/bootinfo_x86.h` — **v25 拆出**：`struct E820_ENTRY` + `BOOT_MEMORY_FORMAT_E820=1u`。`pmm.c` 强覆盖已校验 `n==0`，不再有 arch-neutral `entry_size` 分支。
- aarch64 编译视图纯净（看不到 E820 符号）

---

## 调度器 arch-neutral 入口

- `arch_kernel_thread_entry` 在 `sched/arch_kernel_thread_entry.c`（弱默认 panic-on-call）
- x86_64 强覆盖在 `arch/x86_64/cpu/thread_entry.S`
- `task.c` 不再 include per-arch 头
- v25 同批把 `kernel/.stage1` + `kernel/.stage2` 加进 `.gitignore`（避免每 make 重生成的中间产物污染 git status）

---

## Driver 自注册

10 driver 自注册：ahci/keyboard/pci/pit/serial/lapic/lapic_timer/pic/net/clocksource/timer。每 `.c` 加 init wrapper + `SUBSYS_INITCALL()` 行。`arch_register_subsys()` 缩到 7 行 loop。

OS01 libc-free 无 `.init_array` runtime support，故采用 Linux initcall 同款 trick（不用 `__attribute__((constructor))`，否则指针落在没人迭代的 section）。

详见 `docs/subsys/subsys.md`。

---

## 中断 hook 三段式

```c
// kernel/include/arch/irq.h
void arch_irq_select_controller(uint32_t gsi);          // 选 controller
uint8_t arch_irq_gsi_to_vector(uint32_t gsi);            // gsi → vector
uint32_t arch_irq_vector_to_gsi(uint8_t vector);         // vector → gsi
void arch_irq_dispatch(pt_regs_t *regs, uint64_t vector); // x86 原生 vector 入口
```

弱默认：`kernel/intr/arch_irq_hooks.c`（select FATAL-halt；vector↔gsi identity；dispatch silent no-op）
x86_64 原生适配在 `kernel/arch/x86_64/intr/irq_entry.c`，先校验 frame/vector，再经 decoder → `arch_intr_dispatch()` → x86 后端；controller 选择、GSI 翻译与设备 IRQ 业务保留在 `irq_hooks.c`。共同 `kernel/intr/vector_dispatch.c::intr_dispatch_registered_vector()` 只负责中立的注册表查找，不含 x86 路由白名单、ACK 或返回工作。

`unregister_irq(uint64_t nr)` → `unregister_irq(uint32_t gsi)`，跟 `register_irq` 对齐（消除 `2026-08-17-timer-clocksource-clockevent.md:20` 文档的 off-by-vector footgun）。

---

## RTC 三层拆分

- `kernel/include/driver/rtc.h` — 只剩 `datetime_t` + `rtc_read/write_datetime`
- `kernel/driver/rtc.c` — 走 `arch_rtc_read/write` hook 的 core（KERNEL_C_SOURCES 跨 arch 编译）
- x86_64 强覆盖 `kernel/arch/x86_64/platform/rtc_cmos.c`（CMOS port I/O + BCD + UIP regA bit7 + BIN regB bit2 全本地化）+ `kernel/arch/x86_64/platform/rtc_pie.c`（PIE/LAPIC/TSC 校准 verbatim move）

---

## 距离单一 kernel_main 还差多远（v25 后）

> **2026-11-07 更新：Spec C（统一 kernel_main）已闭环**，双架构共用单一 `kernel/core/main.c::kernel_main()` 入口，`aarch64_main` 已删除。剩余差距集中在用户态与抢占语义（M4 用户地址空间、EL0/SVC 异常、IRQ 返回抢占、统一 SMP），粗估仍为 4–8 周（一个人全职）。设计与实施记录见 [spec](superpowers/specs/2026-11-07-unified-kernel-main-design.md) / [plan](superpowers/plans/2026-11-07-unified-kernel-main.md)，闭环摘要见 `docs/changelog.md` 2026-11-07 条目。
>
> **2026-11-13 更新：M4 用户态五块已闭环**（单核 BSP 上跑通正式 EL0 用户任务，见下文 §aarch64 用户态现状），
> 剩余差距收窄为**产品接入 + 抢占/多核语义**（产品 `/bin/init` 链路与 VFS 门、waitpid/信号/文件映射、
> IRQ 返回抢占、统一 SMP 启动与多核上下文切换、ASID），粗估 **3–5 周**（一个人全职）。
>
> **2026-11-20 更新：中断/异常 dispatch 剩余项、正式 EL0 IRQ 返回抢占、8-bit ASID 与固定单核亲和 SMP 用户调度已闭环**（`OS01_HAS_USERSPACE=1` 与统一 SMP 启动已于 2026-11-19 闭环；详见 `docs/changelog.md` 2026-11-19 / 2026-11-20 条目与下文 §aarch64 用户态现状）。

~4–8 周（一个人全职），3 个独立 spec/plan 增量推进：

1. **Spec A — 中断/异常 dispatch 收尾 + 上下文切换 arch 抽象**：`arch_irq_dispatch` 已落地；第一期已在 `kernel/intr/dispatch.c` 落地 arch-neutral 无状态事件分派，aarch64 EL1h sync/IRQ 与 x86 #DE/#UD/#GP/#PF 六条入口已接入（证据见 [验证报告](superpowers/reports/2026-10-24-intr-dispatch-phase1-validation.md)）。第二期已将当前安装的全部 48 条 x86 入口接入：异常 `0..14,16..20` 与 IRQ `0x20..0x37,0x38,0x40,0x41,0xff`；syscall `0x80` 及未安装 ISA 异常不在范围。gate 类型/DPL/IST 与返回语义保留，设备 ACK 和 timer/IPI EOI 仍归原业务，`0xff` 不 EOI 且不执行 `ret_from_intr` 工作。MADT type-4 按 processor UID/LINT/flags 配置 NMI，AP 在 GDT/IDT/TSS/TR 就绪后才启用路由。第二期证据见 [验证报告](superpowers/reports/2026-10-25-intr-dispatch-phase2-x86-validation.md)。**2026-11-20 闭环**：EL0/SVC、uaccess、用户页表/8-bit ASID/COW、正式 EL0 IRQ 返回抢占、固定单核亲和 SMP 用户调度以及 **`arch/context.h` 用户态进入/返回门面**（首入准备 `arch_task_prepare_user_entry`、共享返回编排 `context_run_return_work` 与原生恢复 `arch_context_restore_frame`）均已落地；**2026-11-21 闭环**：运行期跨核任务迁移（多核 `allowed_cpus` 掩码、`pull_aarch64_user_task` 拉取式负载均衡、8-tick 空闲平衡与 `aarch64_vm_edit_begin` 静默校验）已落地；**剩余**：EL0 FP/SIMD。
2. **Spec B — 统一 SMP 启动 + 定时器 + CPU 特性**：`arch_smp_boot_aps`（2026-11-19）与 `arch_cpu_features()`（2026-11-21）已闭环（见上文 Facade 矩阵与 `docs/changelog.md`）；**剩余**：`clockevent` 双 arch 注册。
3. **Spec C — 统一 kernel_main（✅ 2026-11-07 闭环）**：在 A、B 之上定义 `arch_early_init`/`arch_late_init`，单 `kernel_main` 按固定 init 顺序调（pmm_init → arch_early_init → scheduler → arch_late_init → ...）。设计 init 顺序契约。**实际落地为 `kernel/include/arch/boot.h` 的 9 个强覆盖启动钩子 + `kernel/include/arch/features.h` 的 `OS01_HAS_VFS` / `OS01_HAS_USERSPACE` 编译期特性门**；x86_64 拆为 `x86_64_boot_early/memory/subsystems/device_nodes/percpu/aps`，aarch64 由原 `aarch64_main()` 改写为同名 facade 实现；入口唯一性由 `test-aarch64-audit` 的 readelf 符号审计门禁强制。

**永远无法统一的（ISA/HW 差异）**：`head.S`/`entry.S` 指令集差异；MMU 页表格式（PTE bit-position）；中断控制器驱动；SoC 外设（UART/timer/GPIO 等）。这些靠 arch 抽象层封装，统一接口、不统一实现。

**v25 已统一**：页表层级名（PGD/PUD/PMD/PTE，bit-position 仍 per-arch）、bootinfo ABI（解析层仍 per-arch，但输出 v2 已 arch-neutral）、intr dispatch hook 化、driver 自注册 initcall、kernel_thread_entry arch-neutral、RTC 拆分（核心 arch-neutral + per-arch CMOS/PIE）。

**2026-11-07 已统一**：启动入口 —— 单一 `kernel/core/main.c::kernel_main()` + `arch/boot.h` 强覆盖启动钩子 + `arch/features.h` 编译期特性门；`aarch64_main` 符号删除，入口唯一性由 readelf 符号审计门禁强制。

---

## aarch64 用户态现状（M4，2026-11-11 ~ 2026-11-18 闭环）

M4 把 aarch64 从「只有 EL1 内核」推进到「单核 BSP 上跑得起来的正式 EL0 用户任务」。
八块按顺序交付，编号口径与 [build.md](build/build.md) 一致：

| 块 | 交付 | 验收用例 |
|----|------|---------|
| M4.1~M4.7 | 隔离 EL0 探针：私有 TTBR0、SVC 跨页复制与 `-EFAULT`、静态 ELF 装载、真实 CNTP IRQ 返回 EL0、双上下文协作/中断切换、内核线程代跑 | `aarch64_el0` / `aarch64_el0_irq` / `aarch64_el0_switch` / `aarch64_el0_preempt` / `aarch64_el0_task` |
| 第 1 块 | 用户页表与 `mm` 生命周期：运行期私有用户根、M3 4 KiB 入口、销毁回收 | `aarch64_user_mm` |
| 第 2 块 | 正式 EL0 用户任务：`PF_PROCESS`、私有 `mm`、专有内核栈、EL0 帧住在栈顶、调度器装 `TTBR0` | `aarch64_user_task_lifecycle` |
| 第 3 块 | 正式 SVC 与 uaccess：共享 syscall 表、低 EL 同步事件接入公共分派、用户复制 abort 恢复为 `-EFAULT` | `aarch64_user_svc_uaccess` |
| 第 4 块 | 匿名 VMA 与按需缺页：`mmap`/`brk`/`mprotect`/`munmap`、stash、逻辑权限与硬件权限分离 | `aarch64_user_vm` |
| 第 5 块 | 原生 `SYS_fork` 与写时复制：clone 事务、驻留记录所有权、COW 写故障、父子回收 | `aarch64_user_fork_cow` |
| 第 6 块 | 原生 `SYS_waitpid` 与父子退出 / ZOMBIE 回收：共享 `do_waitpid`、孤儿僵尸无锁回收 | `aarch64_user_waitpid` |
| 第 7 块 | 原生 `SYS_exec` 与 SysV 用户栈参数传递：argv/envp 拷贝、`-E2BIG` 合并计数上限、AAPCS 帧与寄存器初始化 | `aarch64_user_exec` |
| 第 8 块 | 原生信号与 `sigreturn`：`kill`/`signal`/`sigprocmask`/`sigreturn`，sigframe 压栈、伪造帧防护 | `aarch64_user_signal` |
| VFS 门（2026-11-18） | arch-neutral fs 栈接入 aarch64 产品内核：devfs / tmpfs / FAT32 / ext2 + virtio-blk-mmio 块设备 + fs syscall 组；`OS01_HAS_VFS` 翻 1 | `aarch64_vfs`（plain selftest 15/15、m4-1 28/28） |

**跨架构 syscall 表**：AArch64 不维护第二张分派表，而是用 `OS01_SYSCALL_A64_SUBSET=1`
编译 `kernel/syscall/dispatch.c` 的**同一张** `syscall_table`，只隐藏未编入的表项。
**2026-11-28 复核**：x86_64 侧表项 **88 项**；`SYS_getpeername` 已随 dropbear SSH 落地实现，**实际可达 88 项**；
aarch64 产品态服务 **74 项**——15 项共享 native（`exit` / `getpid` / `getppid` / `clock_gettime`
+ 4 项 VM `brk` / `mmap` / `mprotect` / `munmap` + 7 项进程/信号 `fork` / `waitpid` /
`exec` / `kill` / `signal` / `sigprocmask` / `sigreturn`）+ 6 项 misc/msync（`putchar` /
`getrandom` / `sync` / `reboot` / `uname` / `msync`）+ 7 项 time（`time` / `gettimeofday` /
`nanosleep` / `times` / `alarm` / `setitimer` / `getitimer`）+ 2 项 rlimit（`getrlimit` / `setrlimit`）+ 5 项 proc（`umask` /
`setpgid` / `getpgid` / `setsid` / `getsid`）+ `futex` + **38 项 fs 组**
（`write` / `read` / `open` / `close` / `dup` / `dup2` / `pipe` / `chdir` / `getcwd` /
`stat` / `fstat` / `lseek` / `fcntl` / `ioctl` / `getdents64` / `access` / `unlink` /
`mkdir` / `rmdir` / `rename` / `truncate` / `ftruncate` / `chmod` / `fchmod` / `poll` /
`ppoll` / `select` / `pselect6` / `symlink` / `readlink` / `lstat` / `fstatat` / `fsync` /
`readv` / `writev` / `openat` / `dup3` / `pipe2`，随 `OS01_HAS_VFS` 一起编入）。
**缺口 14 项** = 网络 13 项 + `arch_prctl` 1 项；net / resource / time / misc 之外的隐藏表项见
`kernel/syscall/dispatch.c:36-154`。详见
[syscall.md](syscall/syscall.md#跨架构共享-syscall-表2026-11-12)。

**当前边界（2026-11-20 更新，如实记录）**：

- **产品用户态已接入（2026-11-19）**：`OS01_HAS_VFS=1`、`OS01_HAS_USERSPACE=1`，aarch64 产品镜像经 boot-5 编排装载 `/bin/init` → `/bin/sh`，支持 `MAP_FIXED`、文件映射、`MAP_SHARED`（2026-11-22 起为跨进程 inode 级共享对象，独立进程经 `(挂载实例, inode)` 会合，见 `kernel/memory/shared_backing.c`）与 `/dev/mem` 设备映射。
- **正式 EL0 IRQ 返回与抢占（2026-11-20）**：`aarch64_el0_irq()` 计入 per-CPU IRQ 深度，在设备分派与 EOI 后由正式分支调用 `aarch64_user_irq_return()`（检查拥有帧与 `need_resched` 后调 `schedule()`，并在返回 EL0 前投递挂起信号）。VM 授权/edit 状态按任务持有（`aarch64_vm_task_editing()`），copy window 按 CPU 持有，`switch_to()` 原子完成保存 prev TLS → 切换用户根 → 恢复 next TLS。旧 `aarch64_el0_preempt` 探针仍限单核（`kernel/selftest/test_aarch64_el0.c:414-416`）。
- **8-bit ASID 与失效边界（2026-11-20）**：`user_asid.c` 维护 1..255 非零标签池（0 为退化回退），`TCR_EL1.A1=0, AS=0`，ASID 编码于 `TTBR0[55:48]`（CnP=0），用户叶带 `nG` 位。BSP 与 AP 在接入调度前均安装共享空 TTBR0 根（内核与设备地址走 TTBR1）；活跃低 VA 使用 `tlbi vaae1is`，标签回收先完成 `tlbi aside1is` 再归还池位。
- **SMP 用户调度与运行期跨核任务迁移（2026-11-20 ~ 2026-11-21）**：PID 1 固定 BSP（boot-5 特例），运行期 VFS spawn/fork 通过 `aarch64_user_pick_cpu(&allowed_cpus)` 设置多核 `allowed_cpus` 掩码并在就绪 CPU 上轮转放核（`sched_alloc_and_publish_task`）。`pull_aarch64_user_task(dst, src)` 仅迁移已从 `arch_context_reschedule_return` 离核（`on_cpu==0 && irq_return_migratable && !aarch64_vm_task_editing(p)`）的 `PF_PROCESS` 任务，配合每核 8-tick 空闲平衡节奏（`aarch64_sched_tick_take_idle_balance()`）与 `aarch64_vm_edit_begin()` 的 `aarch64_user_mm_quiesce(mm)` 校验确保 `TTBR0`/ASID/per-task VM 状态一致。配套完成两阶段孤儿退出交接（`task_finish_switch` / `task_publish_process_exit`）、COW 末引用释放顺序、原子信号 pending、共享 `FD_VFS` `file_t` pos 锁与 `ic ialluis` 跨核同步；已通过 1/2/4/8 核启动、2 核串口交互与双核迁移验收（`MODE=user-runtime USER_RUNTIME_CASE=irq|asid|smp|migration|product`）。
- **EL0 FP/SIMD 闭环（2026-11-21）**：EL0 浮点指令在 FPEN=0b11 下不陷入（先前「F 位掩码导致陷入」的表述系误记——PSTATE.F 是 FIQ 掩码，FP 访问陷入类为 EC 0x07；EL0 来源的该陷入现以 fatal 停机兜底于 `aarch64_user_task_sync`）；signal 帧 v2（816 B：regs/blocked/reserved/fp[528]@288）在交付时保存存活 FP 状态、sigreturn 两段复制后恢复，FP-using handler 不再毁掉被打断上下文（fixture `aarch64_user_signal` 含 d8/d15/fpsr/fpcr 往返断言）；`USER_RUNTIME_CASE=fp` 在产品镜像 1/2/4/8 核实跑 `/bin/test_fp` 为运行时证据。x86_64 signal 帧仍无 FPU 区（后续任务，见 roadmap）。
- **仍保留的边界**：用户态进入/返回已纳入 `arch/context.h` 门面（首入准备、共享返回工作编排与同址 `arch_context_restore_frame`，底层仍保留 x86 `iretq` / aarch64 `eret` 及原生 IST/EL1h 特殊恢复边界）；`arch_cpu_features()` 已于 2026-11-21 落地；`arch_smp_boot_aps()` 已于 2026-11-19 随统一 SMP 启动闭环落地。

**跨进程 inode 级 `MAP_SHARED` 已闭环（2026-11-22）**：架构中立共享对象注册表（`kernel/memory/shared_backing.c`）按 `(挂载实例, inode)` 键会合独立进程的文件共享映射，匿名共享对象由 fork 继承、晚触页会合；VMA 持对象引用并记录 `VMA_SHARED_MAYWRITE` 最大写权限（mprotect 整段原子校验），resident 记录以 `USER_VM_PAGE_BACKING` 借用对象 PA（不经 PMM COW）；CPU 缺页与 uaccess 统一走 `instantiate_absent`。fd I/O 一致性、truncate 撤页、磁盘回写与 x86_64 VM 接入为后续范围。产品验收：`make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=map-shared`。
闭环记录见 `docs/changelog.md` 2026-11-11 ~ 2026-11-21 各条目；COW/VM 细节见
[cow-mmap.md](memory/cow-mmap.md#aarch64-cow--匿名-vma2026-11-11--2026-11-13-闭环)。

---

## aarch64 能力齐平：剩余缺口（roadmap P2 的技术底账）

> 本节是 roadmap P2「能力齐平」四项任务的**技术底账**——现状、缺口与完成条件。
> roadmap 只保留状态指针。范围 = 能力门（`kernel/include/arch/features.h`）+ 共享 syscall 表
> （`kernel/syscall/dispatch.c`）+ 驱动/设备注册面 + userland 应用与 E2E 套件的全量对比。
> 差距呈「外设与生态 > syscall > 执行体细节」梯度：执行体核心（fork/exec/信号/SMP 用户调度）已收口。

### 能力门现状（2026-11-29 复核，2026-12-05 更新 `OS01_HAS_NET` 行：产品 1 / 自测 0）

| 门 | x86_64 | aarch64 | 说明 |
|----|--------|---------|------|
| `OS01_HAS_VFS` | 1 | 1 | 2026-11-18 起架构中立 fs 栈接入 aarch64 产品内核 |
| `OS01_HAS_USERSPACE` | 1 | 1 | 2026-11-19 起 aarch64 产品用户态 |
| `OS01_HAS_PCI` | 1 | 1 | 2026-11-27 PCIe 一期闭环；**2026-11-28 xHCI / Bochs Display 走 PCIe 接入** |
| `OS01_HAS_NET` | 1 | **1（产品）/ 0（自测）** | **1A 已闭环（2026-12-05）**：aarch64 **产品内核**已纳入 lwIP 构建（`kernel/arch/aarch64/make.config:50` `ARCH_ENABLE_LWIP = $(if $(strip $(KERNEL_SELFTEST)),0,1)` + `kernel/Makefile:229-236` 网络源表），自测变体仍不编译 lwIP。**1B 已闭环（2026-12-05）**：产品内核含 MMIO 网卡驱动并已在 QEMU `virt` 上注册 `eth0`（需 `AARCH64_NET=on`，默认 off）。**任务 2 已闭环（2026-12-05）**：产品内核 `ALL_CFLAGS` 加 `-DOS01_HAS_NET=$(ARCH_ENABLE_LWIP)`，13 项 native socket syscall（号 52–64）随门开放；精简自测变体仍为 0，52–64 无 handler、真实 SVC 返回 `-ENOSYS` |
| `OS01_HAS_USB` | 1 | 1 | **2026-11-29 翻门**：仅门控 `usb_devfs_register_all()`（`kernel/core/main.c:131-133`）；aarch64 起把 `driver/usb_devfs.c` 纳入源表（`kernel/Makefile`），`/dev/usb` 节点面与用户态 `/bin/lsusb` 两架构齐平 |

### 缺口 1：网络栈接入（`OS01_HAS_NET` 0→1）

三段：

1. **lwIP 纳入 aarch64 profile 构建——✅ 1A 已闭环（2026-12-05）**：产品内核纳入 `kernel/net/{device,lwip,lwip_sys_arch,net,socket,sys_arch}.c`、`ipc/mbox.c`、`syscall/sys_net.c` 与 45 个 lwIP 对象（`kernel/arch/aarch64/make.config:50` + `kernel/Makefile:229-236`）；`KERNEL_SELFTEST=1` 变体仍关闭网络（`ARCH_ENABLE_LWIP=0`，无 `net/` 对象、无 lwIP 符号）。端口头 `kernel/include/net/arch/cc.h:96-98` 的 `SSIZE_MAX` 改为 `#ifndef` 守卫 + `__PTRDIFF_MAX__`，消除与 `libc/include/limits.h:35` 的宏重定义（两架构 LP64 下值同为 `0x7FFFFFFFFFFFFFFF`）。网卡驱动不在此列，见下条。
2. **virtio-net 传输层——✅ 1B 已闭环（2026-12-05）**：x86 驱动仍是 PCI legacy IO-port 传输（`kernel/arch/x86_64/driver/virtio-net.c:1-4`，内联 `inl/outl`）；aarch64 走独立的 modern virtio-mmio 驱动 `kernel/driver/virtio_net_mmio.c`（+ `kernel/include/driver/virtio_net_mmio.h`），共享传输层 `kernel/driver/virtio_mmio.c` / `kernel/include/driver/virtio_mmio.h` 由 virtio-blk 与网卡共用，virtio-blk 的可观察行为不变。当前能力：产品构建含驱动与 lwIP；QEMU `virt` 用 `make PROFILE=aarch64-clang AARCH64_NET=on run-aarch64-uefi` 选择 modern MMIO 网卡（`-global virtio-mmio.force-legacy=off` + `virtio-net-device`），默认 `off` 时 QEMU argv 逐字不变；网卡发布 `net_device`（`eth0`）后，运行期协议栈与 socket 已随任务 2 启用（见下条）。RX 判定不要求 virtio-net 头部 `num_buffers == 1`——未协商 `VIRTIO_NET_F_MRG_RXBUF` 时 QEMU 把该字段留 0，只拒绝 `> 1` 的合并缓冲。GIC SPI 归属经 `<arch/virtio_mmio.h>` 的 `arch_virtio_mmio_irq_request/_release` 门面，aarch64 强实现为 `kernel/arch/aarch64/driver/virtio_mmio_irq.c`（BSP 屏蔽区内串行安装/释放）。
3. **翻门解锁——✅ 任务 2 已闭环（2026-12-05）**：产品内核 `OS01_HAS_NET=1`（`kernel/Makefile` aarch64 `ALL_CFLAGS` 分支 `-DOS01_HAS_NET=$(ARCH_ENABLE_LWIP)`），`kernel/fs/file.c` 的 4 处 FD_SOCKET 块（`:31-44` / `:182-183` / `:946-947` / `:1294-1295`）随之打开；`kernel/syscall/dispatch.c` 的 13 项网络表项改用 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_NET`（x86-only misc 块留在原门内），号 52–64 与 UAPI / libc 一致。`kernel/fs/poll.c:328-350` 的 FD_SOCKET 分支**无编译门**，随 syscall 开放即可达。`net_lwip_start()` 在 `netif_set_up` 后记录 `net: %s netif up`，并按 `dhcp_start()` 的实际返回值记录 `net: %s dhcp_start rc=%d`（非 0 用 `log_warn`）；DHCP 失败时保留已发布 adapter 与静态地址 `10.0.2.15`。无网卡产品对合法 socket 请求返回 `ENETDOWN`、`getifaddr` 返回 0；精简自测变体 52–64 无 handler，真实 SVC 为 `-ENOSYS`。

**完成条件——✅ 任务 3 已闭环（2026-12-05）**：新增 `qemutests/aarch64_network_e2e.py`（Make 目标 `make PROFILE=aarch64-clang test-aarch64-network`，单测 `qemutests/test_aarch64_network_e2e.py`）并复用共享宿主服务 `qemutests/net_services.py`，在私有可写隔离镜像副本上覆盖三场景：`up-irq`（cpus=1，正常 DTB `irq_mode=irq`）、`up-poll`（cpus=1，`dtc` 剥离 `virtio_mmio@` `interrupts` 触发 `-22` 轮询回退 `irq_mode=poll`）与 `smp-irq`（cpus=2，二次核上线 + 阻塞 `poll`/`accept`/信号打断）。内核 `kernel/net/sys_arch.c` 将 `tcpip_thread` 唤醒拆分为 `MBOX_WAKE_IRQ` 与 `MBOX_WAKE_TIMER` 并分别统计 `irq_wakes`/`timer_wakes`/`irq_rx_frames`/`timer_rx_frames`，经 `/proc/netstat`（`kernel/fs/procfs.c`）连同每设备 `irq_mode`/`irq_count` 暴露，实现 IRQ 唤醒与定时轮询回退的独立归因；同时修复 `kernel/arch/aarch64/intr/entry.S` 中 `restore_pt_regs` 未屏蔽 IRQ/FIQ 导致异常返回前被嵌套中断覆盖 `ELR_EL1` 的竞态（入口增 `msr daifset, #3`）。

### 缺口 2：输入设备（键盘/鼠标）——**2026-12-03 闭环**

**已闭环**：

- xHCI Boot HID 运行时服务升为架构中立（`kernel/arch/x86_64/driver/xhci_hid.c` → `kernel/driver/xhci_hid.c`，提交 `fb585dfb`），`driver/usb_hid_report.c` 一并进入架构中立源表（`kernel/Makefile:171-172`）。
- aarch64 PCI 前端 `kernel/driver/xhci_pci.c`（`xhci_pci_probe_aarch64()`）、aarch64 DWC3 接入 `kernel/arch/aarch64/driver/rp1_xhci.c`、aarch64 DMA 层 `kernel/arch/aarch64/driver/xhci_dma.c`。
- HID 子系统依赖：aarch64 为 `{"device-boot", "rp1-xhci"}`（`kernel/driver/xhci_hid.c:813`）；无 RP1 配置时 `rp1_xhci_init` 返回 0，QEMU `virt` 的 `qemu-xhci` 路径可用。
- **节点面**：`kernel/arch/aarch64/boot/main.c:996-1001` 无条件注册 `/dev/keyboard` 与 `/dev/mouse`（x86_64 侧则门控在 `subsys_status("keyboard")` / `xhci_hid_keyboard_bound()`，`kernel/arch/x86_64/platform/boot.c:205-219`）。`usb_hid_probe` 用户程序在 aarch64 解禁。
- 物理输入的独占租约与唯一权威仍在架构中立的 `kernel/driver/input_route.c`（物理键态、Caps 锁存、NORMAL/ACTIVE 双路路由）；消费端 `kernel/driver/keyboard.c` / `mouse.c` 只读 route 快照，x86 的 i8042 demux 与 PS/2 生产者已下沉到 `kernel/arch/x86_64/driver/{i8042.c,ps2_kbd.c,ps2_mouse.c}`。
- **USB 设备节点面（`/dev/usb`，2026-11-29 闭环）**：`OS01_HAS_USB` 在 aarch64 翻为 `1`（`kernel/include/arch/features.h`），`usb_devfs_register_all()` 随 `kernel/core/main.c:131-133` 的 `#if OS01_HAS_USB` 分支进入 aarch64 产品内核；`driver/usb_devfs.c` 纳入 aarch64 源表（`kernel/Makefile` 的 aarch64 显式列表，x86_64 侧本就由 `$(wildcard driver/*.c)` 收入）。此前只翻门会在链接期报 `undefined symbol: usb_devfs_register_all`。结果：aarch64 发布与 x86_64 同构的 `/dev/usb/<bus>-<port>/<attr>` 属性树，用户态 `/bin/lsusb`（`user/lsusb.c`，aarch64 产品 rootfs 早已随 29 项程序清单上盘）两架构齐平。证据：`make PROFILE=aarch64-clang test-aarch64-pcie` 的 `usb-devfs` 检查（`qemutests/aarch64_pcie_test.py`）断言 `[usb_devfs] registered N USB device(s)`、`ls -d /dev/usb` rc=0、`lsusb` / `lsusb -v` / `lsusb -s 1:1` 均 rc=0 且输出 `Bus 001 Device NNN: ID 0627:0001` 与描述符树；契约测试 `qemutests/test_boot_facade_headers.py` 钉住 `OS01_HAS_USB == 1`。

**闭环取证（2026-12-03）**：

- **aarch64 HID E2E 已进 CI**：`test-aarch64-usb-hid`（`mk/components/run.mk:685-696`，`qemutests/usb_hid.py --arch aarch64`，`usb_input=direct|hub`）已并入 CI `full-matrix` 并实跑通过（`case=direct smp=1 result=PASS errors=0`，提交 `1a39f4b2`）。HID 运行时绑定自此有端到端证据，aarch64 输入设备能力与 x86_64 齐平。
- **备注（非缺口）**：virtio-input MMIO 驱动**全树无实现**（`virtio_input` / `VIRTIO_ID_INPUT` 零命中）。xHCI Boot HID 路线已闭环且无 virtio-input 代码，因此该路线仅作为「若将来改选总线才触发」的备注保留，不再作为待办跟踪。

### 缺口 3：PCIe 总线二期与设备生态

一期（QEMU `virt` ECAM + `interrupt-map` INTx + `GICv2m` MSI-X + `pci_iomap_range()` + `ahci`）已于 2026-11-27 闭环。**剩余**：

| # | 剩余项 | 状态 |
|---|--------|------|
| ① | Type 1 PCIe 桥（`pcie-root-port`）下游设备 INTx swizzle 路由 | **仍开放**——`kernel/arch/aarch64/` 下无 root-port / Type-1 处理，架构中立核心只有通用 bus-range 校验（`kernel/bus/pci/core.c:365-376`） |
| ② | RPi5 `brcm,bcm2712-pcie` RC 间接配置访问与 Outbound ATU（接管 RP1） | **已闭环**——`kernel/arch/aarch64/bus/rp1_pcie.c` 解码 `BAR2_CONFIG_LO/HI`（间接配置）、`OUT_MEM_WIN0_LO/HI`（出站 ATU）、`EXT_CFG_DATA`、`UBUS_BAR2_REMAP`，`rp1_cfg_save_select` / `cfg_restore` 做选择子保存恢复；真机 RPi5 实测通过 |
| ③ | Dragon Q8B ACPI `MCFG` 发现与 ECAM 接入 | **仍开放**——全树 `MCFG` 零命中；ACPI 早期 handoff 只覆盖 `RSDP` / `XSDT` / `SPCR` / `MADT` / `GTDT` |
| ④ | 更多 PCIe 设备驱动跨架构接入与 `DMA` / `dma-ranges` 翻译 | **部分**——`xhci` 已跨架构，`virtio-pci` 未接（aarch64 用 `kernel/arch/aarch64/driver/virtio_mmio.c`，MMIO 非 PCI）；**`dma-ranges` 翻译仍缺失**（全树零命中，`dtb_parse_pcie.c` 只解析 `ranges` 与祖先平移） |

### 缺口 4：E2E 套件 aarch64 化

`test-qemu` 的 **27 个 x86-only E2E 套件**（systest / network / gfx / terminal-present / gui / usb-boot 等；`qemutests/suites.py` 的 suite 表共 43 项，其余 16 项为 `aarch64-*`）全部 x86-only；aarch64 侧有 `make test-aarch64 MODE=<...>`（**共 21 种 MODE**）+ `test-aarch64-pcie`（`ecam-virt` / `ahci-virt` / `no-ecam`）+ `SUITE=aarch64-*` 16 项 + `test-contract`（`PROFILE=aarch64-clang`）。

- `systest` 已于 2026-11-27 接入 aarch64，harness 已改为**动态解析** `total/failed`（旧的 `total=122 passed=121` 固定口径已失效）。**2026-12-05 补齐 T1/T2/T3/T3B 动态链接夹具**（`user/systest/fixtures/{interp_probe.c,t2_main.c,dyn_hole.c}` + `interp_entry.S`）并跑通 aarch64 QEMU E2E——aarch64 侧 `ld.so` + `libc.so` 随镜像发布，动态链接能力与 x86_64 齐平。
- SMP `--cpus 2` 下 `poll` 阻塞唤醒偶发挂起**待后续排查**；且 **`MODE=systest` 尚未进入任何 CI job**（CI 只跑 `smp` / `gic-spi` / `sync-fault` / `m3-probe` / `sched` / `no-ack` / `sched-ap` / `sched-wake` / `sched-tick` / `m1-*` / `boot-contract`），该挂起目前无自动门禁可捕获。
- 其余套件（`terminal-present` 等）随 syscall / 驱动组解禁逐套件跟进——`terminal-present` 当前仍是 `x86_64-clang`。

### 平台能力上限（非阻断，选型需知）

PA 上限 40-bit / 1 TiB（`kernel/arch/aarch64/head.S:334-351` TCR IPS=0b010、`kernel/arch/aarch64/memory/page_table.c:51-53` `AARCH64_PT_PA_LIMIT`，未实现 `ID_AA64MMFR0_EL1.PARange` 动态探测）；早期 identity map 默认 [0x0, 0x80000000)，`AARCH64_BOOT_BLOCK_BASE >= 0x80000000` 时扩展为 [0x0, 0xC0000000)（`kernel/include/arch/aarch64/boot_layout.h:53-58`）。

---

## aarch64 平台值解绑（2026-11-18 ~ 2026-11-19）

真机适配审计（路线图 P2 §真机适配审计）把 aarch64 的 QEMU virt 固化分三层。
**2026-11-18 落地了加载地址层与 DTB 地址层，2026-11-19 落地了早期 MMIO Device 窗口与控制台 handoff 运行时化**。

### 启动块平台配置化（加载地址层）

原先 `0x40000000` / `0x40080000` 固化在 6 个文件里互为同值耦合。现在收敛为
**一次构建、一处配置**：

| 项 | 位置 | 说明 |
|---|---|---|
| 唯一可配置输入 | `AARCH64_BOOT_BLOCK_BASE`（`mk/profiles/aarch64-clang.mk:22-28`） | 不设置即 QEMU virt 默认 `0x40000000`；显式置空是错误 |
| 构建期校验 | `mk/profiles/aarch64-clang.mk:39-42` | 十进制/`0x` 十六进制整数、2 MiB 对齐、M0 范围 `[0,0x80000000)`、与设备窗口 D 不相交、留得下 ≥20 MiB 早期 arena；非法即**构建期报错**，不掩码纠正、不回落默认 |
| 单一常量源 | `kernel/include/arch/aarch64/boot_layout.h:25-44` | 裸预处理常量（无 C 类型/无 `ULL`），内核 C、预处理汇编、预处理链接脚本三处展开一致；其余区间全部由 BASE 派生 |
| 链接脚本 | `kernel/arch/aarch64/linker.ld:27,45,51,157-158` → `linker.generated.ld`（`kernel/Makefile:670-689`） | 带 cfg stamp，避免「默认→改址→默认」增量构建漏重编 |
| 消费方（四处联动） | UEFI loader `boot/uefi/arch/aarch64/{elf.c,boot.c}`；M0 建表 `kernel/arch/aarch64/boot/early_mmu.c`；M1 建表 `kernel/arch/aarch64/memory/runtime_tree.c:93-96`；RAM 保留 `kernel/arch/aarch64/memory/ram_core.c:442-443` | 同一布局驱动四处 |

AArch64 `head.S` 负责 BSP 从固件交接到 `kernel_main`：建立 EL1、栈和早期向量，清零
`.boot.bss`，调用低地址、无外部调用的 M0 构造器，再安装并启用 MMU。PSCI 次核入口、
早期向量与诊断、高半区到低物理符号的地址桥分别在 `boot/secondary_entry.S`、
`boot/early_vectors.S` 和 `boot/boot_symbols.S`。

**EL3 分支仅 QEMU 支持（2026-11-20 标注）**：`head.S` 的 EL3→EL1 降级分支（`CurrentEL==3`
→ 盲写 `SCR_EL3`/`SPSR_EL3`/`ELR_EL3` 后 `eret`）**仅服务 QEMU `-M virt,secure=on` 裸 ELF
`-kernel` 启动**——该场景复位落入 Secure EL3 且 secure world 无其他使用方，盲写安全。真机
固件（TF-A / UEFI）从不在 EL3 交接内核（先降到 EL2/EL1 再进入），盲写反而会踩掉 secure
world 依赖位；真机主路径是紧随其后的 EL2/EL1 降级分支（2a），PSCI 次核入口
`secondary_entry.S` 亦只支持 EL1/EL2，均不受影响。roadmap 真机审计条件阻断项就此以标注
方式闭环。

**fail-closed 契约**：loader 在分配任何内核段之前校验 ELF——`e_entry` 必须等于配置入口，
否则以可区分的诊断 `UEFI-A64: kernel entry mismatch` 拒绝（`elf.c:100-101`、`boot.c:305-306`）；
内核侧同样 fail-closed 取证 `UEFI-A64: layout entry=… context=…`
（`kernel/arch/aarch64/boot/main.c:394-415`）。trampoline 地址改由寄存器传入
（`handoff.S:4-9` 的 `br x2`），并用 `_Static_assert` 保证与布局常量一致（`loader.h:20-22`）。

**验收**：`make PROFILE=aarch64-clang test-aarch64 MODE=lma-layout`——默认布局 → 改址布局
→ 再回默认的配对启动，外加「默认 loader 搭替代 ELF」的混搭拒绝。

**已知边界**：**真机启动未验证**（只验证改址构建与 QEMU virt）；handoff 窗口仍是固定 128 KiB 固定址申请
（`boot.c:246-248,460-461`），真机大 DTB 仍有 `EFI_BUFFER_TOO_SMALL` 风险。

### 早期 MMIO Device 窗口与控制台 handoff（2026-11-19）

- **handoff ABI**：`boot_context` 追加 flag 门控 `struct BOOT_EARLY_MMIO`（`console_base`/`device_base`/`device_blocks`，v3 追加不 bump version）。UEFI loader `fdt_early.c` 从固件 FDT 推导 PL011 + GICv2 全部 `reg` 对并转为 2 MiB 块覆盖（上限 1024 块）。
- **内核侧消费**：`head.S` 停靠 handoff 并 fail-closed（窗口出 `[0, 2 GiB)` 或撞启动块 → `W!`）；`head.S`/`boot_vectors.S` 的早期打印改读停靠槽（`early_mmio.console_base`，flag 缺失回退 `0x09000000`）；`boot/early_mmu.c` 按窗口参数填 Device 块；`device_window.c` 提供运行时窗口供 `early_arena.c` preflight、`runtime_tree.c` 与 PT/M0 selftest 消费（`boot_layout.h` 常量仅作 flag 缺失时的回退）。
- **已知边界**：早期 identity map `[0, 2 GiB)` 上限不变，窗口/控制台超过 2 GiB 仍需早期映射扩展；单窗口表示不适配远距设备对（loader 不置 flag）。

### DTB 地址层解绑

DTB 解析器此前实为「QEMU virt 形状校验器」——解析出的基址先和 QEMU 常量对账、相等才通过。
现在改成解析出就用：

- **PL011 MMIO 基址（4/4 已清零）**：运行期消费 `dtb_pl011_base()`
  （`kernel/arch/aarch64/platform/pl011.c:30-36`，DTB 尚不可用时回退
  `PL011_EARLY_FALLBACK_PA`）；解析器接受任意基址（`dtb_parse.c:144-158`）；
  **UEFI loader 侧已完全不含 PL011 硬编码**，改优先走 EFI Serial IO Protocol
  （`boot/uefi/arch/aarch64/boot.c:52-69,93-118`）；`head.S`/`boot_vectors.S`
  的 MMU 前 fault 打印已于 2026-11-19 改读 `early_mmio.console_base` 停靠槽。
- **PL011 波特率**：改由 DTB `clock-frequency` / `clocks` 推导
  （`pl011_calc_divisors()` `pl011.c:63-77`，调用点 `pl011.c:93`，DTB 侧
  `dtb_parse.c:111-119,159-171`）。**DTB 无时钟时回退 16 MHz**；残留的 IBRD=8/FBRD=44
  仅作除数越界兜底。
- **GIC 基址**：不再要求 GICD/GICC 必须等于 0x08000000/0x08010000（只拒 `base==0`），
  compatible 白名单补 `arm,gic-400`（`dtb_parse.c:133-143`）；运行期 `gic_init` 消费
  `dtb_gicd_base()` / `dtb_gicc_base()`。

**已知边界**：PL011 interrupts 形状校验仍要求恰 3 cell + LEVEL_HIGH
（`dtb_parse.c:152-155`）；**GICv3（`arm,gic-v3`）仍完全不支持**。

### 顺带更正

2026-11-17 审计稿把「无 RNDR 接线」写进了路线图的平台能力上限段——**该说法是错的**：
RNDR/RNDRRS 早在 2026-09-25 已接线（`kernel/arch/aarch64/cpu/random.c:30-60,110-122`，
经 `ID_AA64ISAR0_EL1.RNDR` 探测，输出 STRONG/WEAK/NONE）。路线图已更正；
`boot/uefi/arch/aarch64/boot.c:467-471` 的同款陈旧注释仍留在代码里。

闭环记录见 `docs/changelog.md` 2026-11-18 各条目；设计依据见
[spec](superpowers/specs/2026-11-17-aarch64-kernel-lma-design.md) 与
[plan](superpowers/plans/2026-11-17-aarch64-kernel-lma.md)；剩余项见
[roadmap.md](roadmap.md) P2 §真机适配审计。

## AArch64 SError 与 GICv2 Phase 2（2026-11-21）

- **SError 入口与停驻**：正式 EL1 VBAR `+0x180`（EL1t）、`+0x380`（EL1h）、`+0x580`（EL0）分支到 `el1t_serror_entry` / `el1_serror_entry`（`kernel/arch/aarch64/intr/entry.S`）。EL1t 在首个栈访问前 `msr spsel, #1`，三条路径屏蔽 DAIF、保存 272 字节 `pt_regs` 后读取 `ESR_EL1`，经 `aarch64_serror_fatal()`（`kernel/arch/aarch64/intr/trap.c`）与 EL1h sync 共用 `first_fault` 原子首错仲裁和无锁早期 UART，输出 `[aarch64-serror] FATAL origin=<el1t|el1h|el0t> mpidr=0x... ec=0x... esr=0x... elr=0x... spsr=0x... far=n/a` 后进入 `aarch64_serror_park`（全屏蔽 `wfi` 循环，永不 `eret`）。
- **启用点与 EL0 PSTATE**：BSP 在 `arch_boot_controllers()` 的运行时 `pl011_init()` 之后、AP 在 `arch_smp_ap_cpu_init()` 开头执行 `msr daifclr, #4; isb`。正式 EL0 初始帧（含 `exec` 与 `sigreturn` 校验）统一使用 `AARCH64_USER_TASK_PSTATE = 0x240`（`A=0, I=0, D=1, F=1`）。
- **GICv2 Non-secure 交接与路由**：`gic_dev_init()` 缓存 `GICD_TYPER.SecurityExtn`（bit 10）与 `nr_cpu_interfaces`（`CPUNumber[7:5]+1`）。`SecurityExtn=1` 时视为 Non-secure EL1：跳过 `IGROUPR` 读写，保留 `GICD_CTLR=1` / `GICC_CTLR=1`（`EOImodeNS=0`）、`SGIR NSATT=0`，并在 `gic_dev_cpu_enable()` 写 `GICC_PMR=0xff` 后读回低 8 位校验（全零则失败，`gic_cpu_init()` 记录 `MPIDR_EL1` 并全屏蔽停驻）。`gic_dev_dispatch()` 在 `intid >= 1020`（1020–1023）时立即返回，不查表也不写 `EOIR`；合法 INTID 覆盖到 `min((ITLinesNumber+1)*32, 1020)`。`gic_cpu_target_mask()` 从 `gicd+0x800` 折叠 8 个 32 位 banked `ITARGETSR` 字（忽略 0、拒绝非 one-hot 或不一致值；仅在 DT 单核且 TYPER 单接口且全零时回退为 `1`），`ipi.c` 原子 claim 到全局位图并在 BSP `gic_init()` 与 AP `arch_smp_ap_cpu_init()` 发布，PL011 console / SPI test / unexpected probe / IPI reply 统一消费 `gic_target_bit_get(0)`。
- **软件验收与真机取证模板**：软件侧已由宿主测试、`aarch64_smp_test.py` ELF 审计及 QEMU `MODE=serror` / `gic-spi` / `smp` / `sched-tick` / `user-runtime`（`product` 1/2/4/8 核）验证；**真机 IRQ 覆盖与真实物理 SError 递送仍待目标硬件就位后补采**。真机固件须满足：为 OS-owned SPI 及各核 banked SGI/PPI 配好 Group 1、初始化 Non-secure 可写的 `GICC_PMR`、将物理 SError 路由到 EL1，且满足首次早期 PL011 C 初始化前提与既有 DTB/PSCI 约束（仍不支持 GICv3 / 非 `psci` 多核 / 3-cell 以外的 PL011 interrupts）。板级证据模板应记录：板型、固件版本/安全配置、DTB、生产镜像（`make PROFILE=aarch64-clang aarch64-uefi`）与 `kernel.elf` SHA-256、CPU 数与每核 `gic_target_bit`；在生产镜像用调试器或独立板级诊断镜像观察各核 `cntp_tick_handler` 命中、通过 `ipi_broadcast(IPI_VECTOR_RESCHED, 1ULL << dst)` 在已接纳核间双向定向触发并记录目的核 handler 与完整 `IAR`/`EOIR`、输入两次独立串口数据确认 PL011 RX 清源/EOI 及两次 TTY 消费（禁用 QEMU 固定 SPI40 注入与 `FILTER_OTHERS` 广播探针）；若板卡支持文档化 SError 注入，记录异常路由、来源、fatal 行与停驻 PC，并用匹配 ELF 执行 `llvm-addr2line -f -e <kernel.elf> <ELR>` 定位接收点。

---

## 启动阶段契约（BOOT-4，2026-11-08 闭环）

BOOT-4 把「同一启动阶段内的子系统先后顺序」从链接顺序的副作用变成**可核验的显式契约**，
并在 x86_64 与 aarch64 之间共用同一套阶段定义：

- **命名阶段常量**：`SUBSYS_PHASE_CONTROLLERS=3` / `SUBSYS_PHASE_TIME=4` /
  `SUBSYS_PHASE_DEVICE_IRQ=5` / `SUBSYS_PHASE_STORAGE=6`（`kernel/include/subsys/subsys.h`）。
  裸数字 phase 字面量已弃用。
- **依赖声明与拓扑预检**：`register_subsys_deps()` 最多声明 8 项依赖；首次阶段调度前
  执行全局预检 —— 缺失依赖 `-ENOENT`、循环依赖 `-ELOOP`（上报首个成环组件）；同阶段内
  按拓扑序稳定调度，无依赖项保持注册序。
- **per-CPU 执行位置**：`subsys_prepare_cpus` **仅在 BSP 执行**（`executor=BSP`），只做
  通用软件数据结构分配，**不做本核硬件初始化**；原先注册但从未执行的
  `_lapic_timer_start_percpu` 与 `kernel/arch/x86_64/smp/subsys_percpu.c` 已删除。
- **对称强覆盖钩子**：粗粒度的 `arch_boot_subsystems` 被拆成
  `arch_boot_controllers` / `arch_boot_device_nodes` / `arch_boot_percpu` 三个对称钩子，
  配三个公共能力检查点，由编排层统一核验。

两架构各 14 组隔离编排矩阵全 PASS。详见
[验证报告](superpowers/reports/2026-11-08-boot-4-validation.md) 与
[subsys.md](subsys/subsys.md)。

---

## 设计依据

- 详细 spec：`docs/superpowers/specs/2026-09-09-pmm-arch-neutral-design.md`（13 轮 subagent review 通过）
- 实施 plan：`docs/superpowers/plans/2026-09-09-pmm-arch-neutral.md`（3 轮 subagent review + 16 task + final fix）
- v25 arch-cleanup 系列 10 commits `67132e2..3ab4ef1`：roadmap v24 doc；bootinfo(arch) E820 → `bootinfo_x86.h`；arch(neutral) `arch/regs.h` pt_regs_t facade + `rwlock_relax()` 走 `arch_cpu_pause()`；intr(arch) `arch_irq` hooks 拆分；rtc(arch) core + per-arch impl 拆分；mm(arch) PGD/PUD/PMD/PTE 层级统一 + bit-constant rename；arch(subsys) `SUBSYS_INITCALL()` + `.subsys_init` section；arch(sched) `arch_kernel_thread_entry`；build(uefi) digest + staged copy 排除 `*.o/*.a/*.lib`；merge
- x86_64 启动细节：见 `docs/architecture.md` + `docs/boot/boot.md`
## aarch64 AP 协作调度 P2

AP沿用已录用CPU的单向task-stack交接。`arch_sched_notify_remote()`在
need_resched发表后通过GICv2 SGI4通知远端；SGI3仍归TLB shootdown。
SGI handler只设置标志，公共GIC dispatch写回完整raw IAR作一次EOI。
`task_wake()`在rq锁内捕获目标，解锁后通知；blocker元数据由task-list锁
保护，state快照另外取得rq锁，callback不持rq锁，清理blocker后才发表唤醒。

idle在IRQ开启时消费ap_work，屏蔽IRQ并检查rq/READY；无工作时释放锁，
保持IRQ屏蔽执行`dsb sy; wfi`，返回后才开启IRQ并重检。ap_work的READY发表后
无条件kick，只依赖ipi_ready，避免scheduler_ok交接时省略通知。BSP仍独占
全局时间基准（jiffies/poll timeout/timer list/blocker scan）；AP不推进全局
时间基准，但已录用AP拥有私有的100 Hz CNTP周期中断（见下节）。默认线程留BSP，
显式pinned线程可在AP运行；尚无IRQ返回抢占、迁移、EL0或用户MM。

## aarch64 每核调度 tick 记账

每个已录用CPU（含BSP）拥有私有的CNTP周期中断，**名义频率100 Hz**。该中断只
做三件事：取本核记账样本、把本核运行任务的vruntime推进1格、在BSP上请求一次
协作式reschedule。它**不是**全局时间基准：jiffies、poll timeout、timer list
（TIMER_SIRQ）与blocker scan仍由BSP独占。

采样语义是**一计真实递送的CNTP中断 = 一个样本**，不做墙钟补算；丢掉的tick
不会被事后补上。因此100 Hz是名义值，实际样本数以真实递送的中断数为准。

记账入口是arch-neutral的`sched_account_tick()`：中断时若当前任务是该核的
idle任务则计idle样本，否则计busy样本并给该任务累加一个runtime tick。
`update_curr()`在aarch64上改由本核tick驱动（每tick +1 vruntime），公共
`schedule()`不再重复计费——否则同一tick会被计两次，且vruntime会依赖yield
频率而不是经过时间。

CNTP配置在启动期**冻结**并由BSP一次性发表（`aarch64_timer_publish_config()`
注册handler并发表配置，AP用acquire读并校验），AP随后只arm自己的计数器
（`aarch64_timer_start_local()`）。契约：频率必须≥100 Hz，period=freq/100
且落在`1..INT32_MAX`，PPI落在16..31，AP频率与BSP不一致必须失败；arm失败后
清CTL的ENABLE位。

中断路径保持EL1协作式：tick handler与IRQ返回路径都**不得**调用`schedule()`，
只发布记账并（仅BSP）置`need_resched`。BSP每个有效tick（含idle tick）
release-store `need_resched=1`，以便空runqueue也经由普通协作入口走到blocker
扫描；AP的idle tick不无条件请求调度，只有本核繁忙任务越过deadline时才置位。

锁序：usage lock（`sched_account_tick()`内部取用并释放）与rq lock**从不嵌套**，
tick不取`task_list_lock`。

验收面：`MODE=sched-tick`（`AARCH64_SCHED_TICK_TEST=1` → variant `sched-tick`）
在每个已录用CPU上发布七个冻结case（tick-ready/tick-idle/tick-busy/
tick-yield/tick-deadline/tick-global/tick-remote），runner
`qemutests/aarch64_sched_tick.py` 按冻结字段与跨字段关系严格解析，1/2/4/8核
各两次。证据在被描述的CPU上采集：idle窗口在目标自己的idle上下文测量，busy/
yield/deadline/global窗口在目标核的pinned worker上测量，remote窗口让每个CPU
都成为一次真实SGI4的目标。详见
[验证报告](superpowers/reports/2026-11-06-aarch64-percpu-tick-accounting-validation.md)。

仍为EL1协作式：**没有IRQ返回抢占**，没有迁移，没有EL0或用户MM。

## 启动失败与诊断日志契约 (BOOT-3)

通用启动错误与致命退出逻辑位于 `kernel/core/boot_failure.c`。
- **AArch64 mini-formatter 兼容约束**：AArch64 early console/logger mini-formatter 仅保证稳定支持 `%s`，不保证通用整数说明符。因此 `boot_failure_stop` 与 `boot_failure_warn` 在栈上使用无堆分配的专用十进制格式化（带负号与 `INT64_MIN` 正确处理），生成固定栈缓冲区后统一通过 `%s` 传入 `log_err` / `log_warn`。
- **HALT 边界**：致命退出直接调用 `arch_boot_fatal_halt()`（x86_64: cli + hlt 循环；aarch64: wfi 循环），不依赖已初始化的调度器，不在致命路径产生二次锁竞争或内存分配。

## 双架构统一异常诊断与单段栈回溯（2026-11-21）

x86_64 与 aarch64 共用一套无锁致命异常栈回溯与符号解析框架，保证在早期启动、中断上下文及异常修复路径下安全输出诊断信息，不依赖堆分配、调度器锁或常规控制台锁：

- **统一符号表与代码段边界**：`kernel/core/kallsyms.c` 从 `llvm-nm -n` 生成按地址排序的符号表（半开区间 `[addr_i, addr_{i+1})`）；`kernel/core/trace_symbols.c::trace_lookup_symbol()` 通过链接器脚本边界 `__trace_text_start..__trace_text_end`（以及 x86_64 `.ltext` 的 `__trace_ltext_start..__trace_ltext_end`）校验 PC 归属，防止末条符号越界匹配非代码地址，同时过滤本地 `.L*` 标签、链接器标记与映射符号。
- **受保护帧读取与单段回溯**：`kernel/core/trace.c::trace_exception()` 经 `arch_early_puts()` / `arch_early_putc()` 直接向早期串口输出。`TRACE_FULL` 模式在当前活跃栈边界内最多展开 4 帧（`frame[i] pc=... -> sym+0x...`，最终以 `End Kernel Stack Backtrace` 收尾），每一步均校验栈边界、16 字节对齐及单调递增，并通过 `arch_unwind_read_frame()` 执行两字受保护读取；若读取缺页，页故障入口在读取故障地址后优先调用架构修复例程，安全跳过坏帧并终止回溯。`TRACE_PC_ONLY` 模式仅解析异常 PC 符号并输出结束标记。
- **架构接入**：x86_64 在 `kernel/arch/x86_64/intr/unwind_read.S` 与 `unwind.c` 中实现修复表与 `IA32_GS_BASE` / `TSS64_Table` / `init_tss` 栈边界解析，接入 `x86_fatal_exception()` 与 `x86_fatal_page_fault()`；aarch64 在 `kernel/arch/aarch64/intr/unwind_read.S` 与 `unwind.c` 中实现修复表与 `aarch64_unwind_publish_task_stack()` 任务栈边界发布，接入 `aarch64_el1_sync_fatal()`（`TRACE_FULL`）与 `aarch64_serror_fatal()`（`TRACE_PC_ONLY`）。
- **已知限制**：回溯严格限定为**单段**内核栈（不跨 IRQ/IST 栈切换回溯被中断的任务栈，也不展开用户态栈帧）；最多输出 4 帧；内核编译统一启用 `-fno-omit-frame-pointer -mno-omit-leaf-frame-pointer`，但手写汇编或异常破坏 FP 时会在首个坏帧安全截断；AArch64 SError 入口统一使用 `TRACE_PC_ONLY`。


