# 架构抽象层

[架构总览](architecture.md)介绍运行流程，[引导流程](boot/boot.md)说明 UEFI 交接。本文描述 x86_64 和 AArch64 共享的接口与平台实现。

下表中头文件路径相对于 `kernel/include/`，实现路径相对于 `kernel/`。公共接口位于 `kernel/include/arch/`。有弱默认实现的接口由链接器选择架构专用的强定义。启动、CPU 特性等强契约要求每种架构提供实现。纯硬件接口直接放在对应架构的目录中，例如 x86_64 的 `port_io.h`。

## 架构接口与实现

| Facade 头（arch-neutral） | 弱默认实现 | x86_64 强覆盖 | aarch64 强覆盖 | 用途 |
|---|---|---|---|---|
| `arch/regs.h` | — | `arch/x86_64/regs.h` | `arch/aarch64/regs.h` | `pt_regs_t` 跨 arch 定义；`arch_cpu_pause()` 共享 helper |
| `arch/irq.h` | `intr/arch_irq_hooks.c`（路由、转换和 GSI 注册） | `arch/x86_64/intr/{irq_entry,irq_hooks}.c` | `arch/aarch64/intr/gic.c` | 设备中断注册与分派，见[中断接口](#中断接口) |
| `arch/subsys.h` | — | `arch/x86_64/linker.ld` | `arch/aarch64/linker.ld` | 收集 `.subsys_init` 段 |
| `arch/sched.h` | — | `arch/x86_64/cpu/thread_entry.S` | `arch/aarch64/cpu/thread_entry.S` | 内核线程入口分别为 `arch_kernel_thread_entry` 与 `arch_aarch64_kthread_entry` |
| `memory/pmm.h` `pmm_init(boot_context*)` | —（无弱默认：三项 `pmm_arch_*` 策略 hook 每架构强定义，缺失即链接失败） | `arch/x86_64/memory/{pmm_arch.c,pmm_reserve.c}`（E820 normalize/4 GiB zone split + 遗留前缀 reservation `[0, ceil2M(metadata_end_pa))`） | `arch/aarch64/memory/{pmm_arch.c,early_arena.c}`（读 `aarch64_ram_map_get()`；zone split 显式 `UINT64_MAX`；reservation 返回已发布 arena，未准备报 `-EINVAL`） | 物理内存 arch-neutral 入口；`MEMORY_RANGE[]` 中介；RAM-relative indexing（`pages_struct + ((start - lowest_ram) >> 21)`） |
| `arch/boot_memory.h` `arch_boot_direct_map_init/ready/ranges` | 无默认实现；每架构提供同名后端 | `arch/x86_64/memory/boot_direct_map.c`，checked `vmm_init()` + zone cutoff | `arch/aarch64/memory/boot_direct_map.c`，arena + strict TTBR1 + AP 验证 | 启动期共同契约；coverage 是映射 RAM，包含已占用页；动态 VMM 不在 M1 范围内 |
| `log/log.h` `_log_*_impl` 宏 | `log/log.c`（双架构唯一实现：`vsnprintf` 经 `-lk` 提供 + `log_lock`/`serial_lock` 行级互斥；DUP-10 后无 per-arch 覆盖） | — | — | 跨 arch 日志；early console 例外走 `boot_log.h` 的 `kputs` 静态内联 |
| `arch/smp.h` `arch_smp_boot_aps(cpu_count, entry, per_cpu_data)` + `arch_smp_last_status()` + AP 钩子（`arch_smp_ap_cpu_init/post_online/publish_ipi_ready/enter_idle`）+ `arch_smp_post_boot_hook` + 快照 helper（`arch_smp_status_fail()` / `arch_smp_status_consistent()` / `arch_smp_popcount64()`） | `kernel/core/smp.c`（公共编排 `arch_boot_aps()`：前置不变量 + 结果核验 + Fail-Closed `boot_failure_stop`；AP 状态机 `smp_ap_common_entry()`：cpu_init→online=1(RELEASE)→post_online→irq_enable→mb→ipi_ready→idle；`arch_smp_post_boot_hook` weak no-op） | `arch/x86_64/smp/smp.c`（trampoline 传 `(cpu_id, gs_base)`；INIT-SIPI-SIPI + online/scheduler_ok 有界等待 + TSC 握手） | `arch/aarch64/smp/smp.c`（PSCI CPU_ON + 启动槽 `entry`（offset 40 复用）+ `secondary_entry.S` 经 callee-saved `x20` 调用共享入口；Fail-Closed，DEGRADED 路径已删） | 统一 SMP AP 启动语义与失败策略（2026-11-19 闭环，spec/plan 见 `docs/superpowers/`）；**失败路径快照补全**（2026-11-29 闭环）：`requested`/`online`/`online_mask` 在成功与失败路径都填真实进度，失败三元组由两架构共用的 `arch_smp_status_fail()` 写入且**绝不触碰进度字段**——底账见 [`smp/smp.md`](smp/smp.md#统一-smp-启动状态快照契约) |
| `arch/boot.h` 启动编排与阶段校验钩子（`arch_early_init` / `arch_boot_memory` / `arch_pre_subsys_selftest` / `arch_boot_controllers` / `arch_boot_percpu` / `arch_boot_devices` / `arch_boot_device_nodes` / `arch_boot_smp_prepare` / `arch_boot_aps` / `arch_boot_runtime` / `arch_boot_validate` / `arch_post_smp_selftest` / `arch_early_panic` + 无用户态专用 `arch_start_kernel_idle`） | `core/boot_contract.c` 中立实现 `arch_boot_validate()`（percpu / subsys / timer 共性不变量 + 阶段推进），架构专属断言经 `arch_boot_contract_check_base()` / `arch_boot_contract_check_stage()` 回调下沉；其余钩子无弱默认 —— 缺实现即链接失败 | `arch/x86_64/{platform/boot.c,memory/boot.c,smp/boot.c,platform/boot_contract.c}`（转调 `x86_64_boot_early/memory/controllers/devices/device_nodes/percpu/aps` 及能力核验；`platform/boot_contract.c` 实现上述两个回调） | `arch/aarch64/{boot/main.c,platform/boot_contract.c}`（原 `aarch64_main()` 改写为同名 facade 实现及能力核验；`platform/boot_contract.c` 实现上述两个回调） | 双架构共用单一 `kernel_main` 入口（2026-11-07 闭环，BOOT-4 统一阶段契约与三检查点能力核验）；配合 `arch/features.h` 的 `OS01_HAS_VFS` / `OS01_HAS_USERSPACE` 编译期特性门裁剪缺省阶段 |
| `arch/cpu_features.h` `arch_cpu_features()` + `arch_cpu_has_{fpu,virt,cache_coherency}()` | —（无弱默认，每架构强定义） | `arch/x86_64/cpu/features.c`（CPUID leaf 1 EDX.FPU / ECX.VMX + 0x80000001 ECX.SVM + x86 架构缓存一致性；原子缓存） | `arch/aarch64/cpu/features.c`（`ID_AA64PFR0_EL1` FP/EL2 + ARMv8-A 架构缓存一致性；原子缓存） | 统一硬件 CPU 特性位图（`ARCH_CPU_FEAT_FPU` / `VIRT` / `CACHE_COHERENCY`） |
| `arch/context.h` 用户态首入、返回工作与原生恢复门面（`arch_task_prepare_user_entry` / `context_run_return_work` / `arch_context_run_deferred_work` / `arch_context_reschedule_return` / `arch_context_deliver_return_signals` / 汇编 `ARCH_CONTEXT_RESTORE_FRAME`） | `sched/context_return.c` 提供 `context_run_return_work()` 共享编排（FULL：deferred → reschedule → false 立即返回 / true 交付信号；SIGNAL_ONLY：仅信号）及 `arch_context_run_deferred_work` 已由弱默认改为强链接契约（ABS-D8）；其余钩子无弱默认 | `arch/x86_64/cpu/task_arch.c`（首入准备）；`arch/x86_64/intr/context_return.c`（强 `T` softirq/GS `need_resched`/signal 循环、CPL3 判定与 `arch_context_run_deferred_work`）；`arch/x86_64/intr/entry.S`（`ret_from_intr` 16B 对齐 ABI 适配器 + `arch_context_restore_frame` 同址别名） | `arch/aarch64/cpu/user_task.c`（首入准备 + 强 `T` `arch_context_reschedule_return` 帧/VM/CPU 就绪与二次校验）；`arch/aarch64/intr/trap.c`（强 `T` 信号钩子 + `arch_context_run_deferred_work` + `aarch64_el0_irq` FULL）；`arch/aarch64/intr/entry.S`（`arch_context_restore_frame` 同址别名） | 统一双架构用户态首入、返回阶段顺序与原生恢复入口（2026-11-20 闭环）；`arch_context_run_deferred_work` 的弱默认已去除（ABS-D8，2026-12-13，双架构均强 `T`）；原生特殊栈（x86_64 IST/NMI/spurious/exception restore-only、aarch64 EL1h IRQ/sync 与 legacy probe false）保留原局部路径 |

## 页表层级

公共代码使用 PGD、PUD、PMD、PTE 四级命名。页表位布局由各架构定义，AArch64 的实现见 `kernel/arch/aarch64/memory/page_table.c`。

## bootinfo ABI

- `shared/include/core/bootinfo.h` — arch-neutral 部分：`struct boot_context` **v6**（216 字节；magic/version/size/flags + 内存图 + 帧缓冲 + RSDP/FDT 指针 + `boot_entropy[32]` + `boot_device_info` + `BOOT_EARLY_MMIO` + `boot_ext_region`），`boot_context_valid()` 仍接受 v3（200 字节）旧 handoff
- `shared/include/core/boot_ext.h` — **v6 TLV 扩展流**：`boot_ext_region` / `boot_ext_header`（16 字节：`type = ns<<16 | id`、`size`、`rev`、`flags` bit0 = `BOOT_EXT_FLAG_REQUIRED`、`reserved`），命名空间 `COMMON` / `X86_64` / `AARCH64`，上限 64 条记录 / 64 KiB；`boot_ext_validate_stream()` 为 always-inline，pre-MMU 可用。aarch64 记录见 `shared/include/arch/aarch64/boot_ext.h`（`RP1_PCI` / `Q8B_USB` / `PCI_ALLOWLIST`）
- `shared/include/arch/x86_64/bootinfo_x86.h` — `struct E820_ENTRY` + `BOOT_MEMORY_FORMAT_E820=1u`。`pmm.c` 强覆盖已校验 `n==0`，不再有 arch-neutral `entry_size` 分支
- `shared/src/acpi_parse.c` + `shared/include/arch/aarch64/acpi.h` — 引导器与内核共用的 aarch64 ACPI 解析（SPCR / MADT / GTDT / 可选 `MCFG`）；`boot/` 不得引用 `kernel/` 头或源（`make test-static` 的 `test-boot-boundary` 门禁）
- aarch64 编译视图纯净（看不到 E820 符号）

## 驱动注册

驱动通过 `SUBSYS_INITCALL()` 注册，链接脚本收集 `.subsys_init` 段。初始化次序见[子系统注册](subsys/subsys.md)。

## 中断接口

跨架构驱动通过 [arch/irq.h](../kernel/include/arch/irq.h) 的 `arch_irq_register_gsi()` 和 `arch_irq_unregister_gsi()` 管理设备中断。x86_64 由 `irq_hooks.c` 连接控制器，AArch64 由 `gic.c` 注册 GIC 处理函数。

```c
hw_int_controller_t *arch_irq_select_controller(uint32_t gsi);
uint64_t arch_irq_gsi_to_vector(uint32_t gsi);
uint32_t arch_irq_vector_to_gsi(uint64_t vector);
void arch_irq_dispatch(pt_regs_t *regs, uint64_t hwirq);
```

- x86_64 的 `arch_irq_select_controller()` 和 `arch_irq_dispatch()` 由架构后端提供，缺少实现会导致链接失败。原生入口经 `arch_intr_dispatch()` 进入向量分派。
- AArch64 由 `intr/trap.c` 解码事件，通过 `arch_intr_dispatch()` 进入 `intr/dispatch.c`，再调用 `gic_dev_dispatch()`。
- `kernel/intr/arch_irq_hooks.c` 提供 GSI、向量和 ISA 映射及路由准备的弱默认实现。缺少 GSI 注册后端时，弱默认返回 `-ENOTSUP`。

## RTC 直连契约

- `kernel/include/driver/rtc.h` — 公共契约：`datetime_t` + `rtc_read/write_datetime`（返回 `false` = 无墙钟或参数 NULL）
- x86_64 `kernel/arch/x86_64/platform/rtc_cmos.c` 直接实现契约（CMOS port I/O + BCD + UIP regA bit7 + BIN regB bit2 全本地化）+ `kernel/arch/x86_64/platform/rtc_pie.c`（PIE/LAPIC/TSC 校准）
- aarch64 `kernel/arch/aarch64/platform/rtc.c` 直接实现契约（PL031 MMIO → RPi5 PMIC mailbox → UEFI boot-time TLV 三后端）
- 唯一内核调用方是 `kernel/time/timekeeping.c` 的启动对时（读失败回落单调 uptime）

---

## AArch64 用户态

生产镜像通过 `/bin/init` 按 `/etc/inittab` 启动服务。EL0 通过 SVC 进入[共享系统调用表](syscall/syscall.md#跨架构共享-syscall-表)，具体表项受编译期能力门控制。

- **产品用户态**：`OS01_HAS_VFS=1`、`OS01_HAS_USERSPACE=1`，支持 `MAP_FIXED`、文件映射、`MAP_SHARED`（跨进程 inode 级共享对象，独立进程经 `(挂载实例, inode)` 会合，见 `kernel/memory/shared_backing.c`）与 `/dev/mem` 设备映射。
- **EL0 IRQ 返回与抢占**：`aarch64_el0_irq()` 计入 per-CPU IRQ 深度，在设备分派与 EOI 后由正式分支调用 `aarch64_user_irq_return()`（检查拥有帧与 `need_resched` 后调 `schedule()`，并在返回 EL0 前投递挂起信号）。VM 授权/edit 状态按任务持有（`aarch64_vm_task_editing()`），copy window 按 CPU 持有，`switch_to()` 原子完成保存 prev TLS → 切换用户根 → 恢复 next TLS。旧 `aarch64_el0_preempt` 探针仍限单核（`kernel/selftest/test_aarch64_el0.c:414-416`）。
- **8-bit ASID 与失效边界**：`user_asid.c` 维护 1..255 非零标签池（0 为退化回退），`TCR_EL1.A1=0, AS=0`，ASID 编码于 `TTBR0[55:48]`（CnP=0），用户叶带 `nG` 位。BSP 与 AP 在接入调度前均安装共享空 TTBR0 根（内核与设备地址走 TTBR1）；活跃低 VA 使用 `tlbi vaae1is`，标签回收先完成 `tlbi aside1is` 再归还池位。
- **SMP 用户调度与运行期跨核任务迁移**：PID 1 固定 BSP（boot-5 特例），运行期 VFS spawn/fork 通过 `aarch64_user_pick_cpu(&allowed_cpus)` 设置多核 `allowed_cpus` 掩码并在就绪 CPU 上轮转放核（`sched_alloc_and_publish_task`）。`pull_aarch64_user_task(dst, src)` 仅迁移已从 `arch_context_reschedule_return` 离核（`on_cpu==0 && irq_return_migratable && !aarch64_vm_task_editing(p)`）的 `PF_PROCESS` 任务，配合每核 8-tick 空闲平衡节奏（`aarch64_sched_tick_take_idle_balance()`）与 `aarch64_vm_edit_begin()` 的 `aarch64_user_mm_quiesce(mm)` 校验确保 `TTBR0`/ASID/per-task VM 状态一致。配套完成两阶段孤儿退出交接（`task_finish_switch` / `task_publish_process_exit`）、COW 末引用释放顺序、原子信号 pending、共享 `FD_VFS` `file_t` pos 锁与 `ic ialluis` 跨核同步；已通过 1/2/4/8 核启动、2 核串口交互与双核迁移验收（`MODE=user-runtime USER_RUNTIME_CASE=irq|asid|smp|migration|product`）。
- **EL0 FP/SIMD**：EL0 浮点指令在 FPEN=0b11 下不陷入；signal 帧 v2（816 B：regs/blocked/reserved/fp[528]@288）在交付时保存存活 FP 状态、sigreturn 两段复制后恢复，FP-using handler 不再毁掉被打断上下文（fixture `aarch64_user_signal` 含 d8/d15/fpsr/fpcr 往返断言）；`USER_RUNTIME_CASE=fp` 在产品镜像 1/2/4/8 核实跑 `/bin/test_fp` 为运行时证据。x86_64 signal 帧亦已补齐 FPU 区（720 B，`fp[512]@208`），双架构 FPU 保存/恢复闭环。
- **架构边界**：用户态进入/返回已纳入 `arch/context.h` 门面（首入准备、共享返回工作编排与同址 `arch_context_restore_frame`，底层仍保留 x86 `iretq` / aarch64 `eret` 及原生 IST/EL1h 特殊恢复边界）；`arch_cpu_features()` 已于 2026-11-21 落地；`arch_smp_boot_aps()` 已于 2026-11-19 随统一 SMP 启动闭环落地。
**跨进程 inode 级 `MAP_SHARED`**：架构中立共享对象注册表（`kernel/memory/shared_backing.c`）按 `(挂载实例, inode)` 键会合独立进程的文件共享映射，匿名共享对象由 fork 继承、晚触页会合；VMA 持对象引用并记录 `VMA_SHARED_MAYWRITE` 最大写权限（mprotect 整段原子校验），resident 记录以 `USER_VM_PAGE_BACKING` 借用对象 PA（不经 PMM COW）；CPU 缺页与 uaccess 统一走 `instantiate_absent`。fd I/O 一致性、truncate 撤页、磁盘回写与 x86_64 VM 接入为后续范围。产品验收：`make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=map-shared`。
COW/VM 细节见
[cow-mmap.md](memory/cow-mmap.md#aarch64-cow--匿名-vma2026-11-11--2026-11-13-闭环)。

## aarch64 能力齐平：剩余缺口（roadmap P2 的技术底账）

> 本节是 roadmap P2「能力齐平」剩余任务的**技术底账**——现状、缺口与完成条件。
> roadmap 只保留状态指针。范围 = 能力门（`kernel/include/arch/features.h`）+ 共享 syscall 表
> （`kernel/syscall/dispatch.c`）+ 驱动/设备注册面 + userland 应用与 E2E 套件的全量对比。
> 差距呈「外设与生态 > syscall > 执行体细节」梯度：执行体核心（fork/exec/信号/SMP 用户调度）已收口。
> 网络栈与输入设备已齐平（RPi 5 `rp1-eth` MSI-X 与 Dragon Q8B `tc956x` 均已完成真机 IRQ / DMA 取证），
> 剩余集中在非 1:1 `dma-ranges` 硬件端点实测与 E2E 套件。

### 能力门现状（2026-12-11 复核）

| 门 | x86_64 | aarch64 | 说明 |
|----|--------|---------|------|
| `OS01_HAS_VFS` | 1 | 1 | 两种架构共用 VFS |
| `OS01_HAS_USERSPACE` | 1 | 1 | 产品内核支持用户态 |
| `OS01_HAS_PCI` | 1 | 1 | 2026-11-27 PCIe 一期闭环；**2026-11-28 xHCI / Bochs Display 走 PCIe 接入** |
| `OS01_HAS_NET` | 1 | 产品 1，精简自测 0 | AArch64 的 `ARCH_ENABLE_LWIP` 控制网络栈。套接字分派依赖用户态能力，AF_UNIX 可独立使用。 |
| `OS01_HAS_USB` | 1 | 1 | 仅门控 `usb_devfs` 的延迟发布器 initcall（`kernel/driver/usb_devfs.c`，在 `fs_boot_prepare()` 中由 `devfs_publish_deferred()` 自动刷出）；aarch64 起把 `driver/usb_devfs.c` 纳入源表（`kernel/Makefile`），`/dev/usb` 节点面与用户态 `/bin/lsusb` 两架构齐平 |
| `OS01_HAS_INTR_FAULT_PROBE` | 1 | 0 | 破坏性 x86 中断派发探针（`kernel/arch/x86_64/intr/fault_probe.c`，仅 `KERNEL_SELFTEST=1` 的 x86_64 构建链接）。`kernel/core/main.c` 以此门包裹 `x86.intr_fault.*` failpoint 调用点，不在架构中立代码里直接判断 `__x86_64__`；aarch64 自测变体不编译这些调用点，注入 `x86.intr_fault.*` 在其上无效 |

### 缺口 1：PCIe 总线二期与设备生态

一期（QEMU `virt` ECAM + `interrupt-map` INTx + `GICv2m` MSI-X + `pci_iomap_range()` + `ahci`，2026-11-27）、RPi5 `brcm,bcm2712-pcie` RC 间接配置访问与 Outbound ATU（`kernel/arch/aarch64/bus/rp1_pcie.c`，真机实测通过）、Dragon Q8B ACPI `MCFG` → ECAM（2026-12-05：UEFI 可选打包首个合法 `MCFG` + `shared/src/acpi_parse.c` 的 `parse_mcfg()` + `kernel/arch/aarch64/platform/dtb.c` 写 `s_pcie_topology` + UEFI PCI BDF 白名单，真机 `lspci` 验收通过）均已接入。**剩余**：

| # | 项 | 状态 |
|---|---|------|
| ① | Type 1 PCIe 桥（`pcie-root-port`）下游设备 INTx swizzle 路由与祖先 BME | **已闭环（2026-12-13）**——PCI 核心新增 `parent_bridge` / `dev.parent` 父子拓扑、`pci_swizzle_intx_pin()` 多级 swizzle、`pci_set_bus_master()` 祖先 BME 传播（保护高 16 位 RW1C Status）与架构中立 `arch_irq_register_gsi()` / `arch_irq_unregister_gsi()`；aarch64 `aarch64_pci_route_gsi()` 沿桥链 swizzle 至根总线查 `interrupt-map`。已通过宿主单测、双架构编译、`qemutests/aarch64_pcie_test.py`（`root-port`）及 QEMU `virtio-net-pci` `vectors=0` 强制 INTx 数据面 E2E |
| ② | `DMA` / `dma-ranges` 翻译与跨架构 Modern `virtio-pci` / `virtio-net-pci` | **软件与 QEMU E2E 已闭环（2026-12-13）**——`dtb_parse_pcie.c` 新增 `.bss` 静态 scratch `dma-ranges` 解析与祖先向上平移（fail-closed，`dtb_init` 栈帧 `<= 512 B`）；PCI 核心提供 `pci_dma_translate()` / `pci_dma_to_phys()`；新增架构中立 Modern VirtIO 1.0+ PCI 传输层（`kernel/bus/virtio/virtio_pci.c`）与跨架构 `virtio-net-pci` 驱动（`0x1af4:0x1041`，MSI-X → INTx → Poll 降级，aarch64 Stage-3 预映射 VirtIO/MSI-X MMIO64 BAR，x86_64 Legacy `virtio-net` 零回归）。QEMU `virtio-net-pci` 在 MSI-X 与 INTx 双模式下均已跑通 DHCP + HTTP/TCP `wget`；**仅余**带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证 |

Q8B 已知接受项：ACPI `_CRS` Extended IRQ/MMIO 资源解析已随 uACPI AML-3 落地（`kernel/acpi/acpi_crs.c`）；非零 BAR 翻译失败仍会记 `BARx translate failed` 告警并把设备置 `DEV_FAILED`（不阻断启动，`/dev/pci` 仍发布全部属性节点）。

### 缺口 2：E2E 套件 aarch64 化

`test-qemu` 的 **19 个 x86-only E2E 套件**仍为 x86-only；aarch64 侧有 `make test-aarch64 MODE=<...>` + `test-aarch64-pcie`（`ecam-virt` / `ahci-virt` / `no-ecam`）+ `SUITE=aarch64-*` **10 项**（含 `aarch64-wm`、`aarch64-terminal-wm`、`aarch64-systest`、`aarch64-job-control-e2e`）+ `test-contract`（`PROFILE=aarch64-clang`）。

- `systest` 已于 2026-11-27 接入 aarch64，harness 已改为**动态解析** `total/failed`（旧的 `total=122 passed=121` 固定口径已失效）。**2026-12-05 补齐 T1/T2/T3/T3B 动态链接夹具**（`user/systest/fixtures/{interp_probe.c,t2_main.c,dyn_hole.c}` + `interp_entry.S`）并跑通 aarch64 QEMU E2E——aarch64 侧 `ld.so` + `libc.so` 随镜像发布，动态链接能力与 x86_64 齐平；**2026-12-26 补齐 `DYNLINK-M1`–`M4` 双架构夹具**（`exec_dyn_m1`–`exec_dyn_m4`），共享库搜索/`DT_GNU_HASH`/`dlopen`/共享库 TLS 与 x86_64 齐平（余解释器 ABI 裁决，见 [`syscall/syscall.md`](syscall/syscall.md#动态链接器t1t2t3t4-已闭环双架构)）。
- **2026-12-10 已闭环 `poll` SMP 阻塞唤醒审计与 `MODE=systest` CI 门禁**：`kernel/sync/wait.c` 新增 `wait_queue_disarm_wq()` 在 `wq->lock` + 关中断下串行摘链，`kernel/fs/poll.c` 调整 `poll_core_release()` 先摘除各 fd 订阅表再 disarm 等待队列并在 `do_poll_core()` `schedule()` 返回后显式 `arch_local_irq_enable()`；`qemutests/aarch64_systest.py` 支持 `QEMU_SMP_MATRIX` 多核矩阵、`RunArchive`/`RunReport` 归档及 `poll`/`select_*` 显式门禁，并在 `aarch64-checks`（单核）与 `full-matrix-aarch64`（`1 2 4` 核）纳入自动门禁（由 `tools/tests/check_ci_schedule.py` 强制校验）。两个作业的**整包超时预算**显式钉为 `SYSTEST_TIMEOUT=300`（每个 CPU 档位用一个预算跑完整个 149 用例套件；实测单档位约 89 s，负载 runner 上约 147 s），同样由 `tools/tests/check_ci_schedule.py` 强制校验。
- 其余套件（`terminal-present` 等）随 syscall / 驱动组解禁逐套件跟进——`terminal-present` 当前仍是 `x86_64-clang`。

### 平台能力上限（非阻断，选型需知）

PA 上限 40-bit / 1 TiB（`kernel/arch/aarch64/head.S:334-351` TCR IPS=0b010、`kernel/arch/aarch64/memory/page_table.c:51-53` `AARCH64_PT_PA_LIMIT`，未实现 `ID_AA64MMFR0_EL1.PARange` 动态探测）；早期页表采用白名单模型：AArch64 M0 只映射启动块 B、设备窗口 D 与 handoff（`early_arena` 选定后补映），`PA [0, 2 MiB)` 始终不映射，M1 完成后 BSP/AP 的 `TTBR0_EL1` 切至共享空根；`x86_64` 在 Post-SMP `arch_boot_runtime()` 清零 `kernel_map[0]` 并执行 TLB shootdown。`AARCH64_BOOT_MAP_END` 仍按启动块基址取 `0x80000000` / `0xC0000000`（`shared/include/arch/aarch64/boot_layout.h:53-58`）。

### 平台边界（非待修）：非 BSP CPU 的 `enable-method=psci` 要求

**有意不支持**，不是待修 bug，也不计入 roadmap 待办：DTB 解析对 CPU 节点的 `enable-method` 做
fail-closed 门禁——多于一个非 `psci` CPU，或唯一非 `psci` CPU 不是 BSP 时，`dtb_parse_internal()`
直接返回 `-3`（FATAL，拓扑清零，见 `kernel/arch/aarch64/platform/dtb_parse.c:699-703`）；多 CPU
且 DTB 未提供 PSCI 节点同样 `-3`（`:704`）。全树**无 spin-table 实现**（`kernel/` / `boot/` /
`shared/` 零命中），要支持需另写 AP 启动路径。RPi 5 与 Dragon Q8B 均不受影响——两板的 DTB 声明
`psci` 启动方法（Q8B 真机 8 核 PSCI SMP 已跑通），不触发该门。

---

## AArch64 平台布局

AArch64 的启动布局由平台和启动块基址决定。

### 启动块平台配置化（加载地址层）

一次构建只指定一个启动块基址。内核入口由基址加 `0x80000` 得到。

| 项 | 位置 | 说明 |
|---|---|---|
| 唯一可配置输入 | `AARCH64_BOOT_BLOCK_BASE`（`mk/profiles/aarch64-clang.mk:22-28`） | QEMU virt 与 RPi5 默认 `0x40000000`，Dragon Q8B 默认 `0xA0000000`；显式置空是错误 |
| 构建期校验 | `mk/profiles/aarch64-clang.mk:39-42` | 十进制/`0x` 十六进制整数、2 MiB 对齐、QEMU virt 与 RPi5 的 M0 范围 `[0,0x80000000)`，Dragon Q8B 为 `[0x80000000,0xC0000000)`、与设备窗口 D 不相交、留得下 ≥20 MiB 早期 arena；非法即**构建期报错**，不掩码纠正、不回落默认 |
| 单一常量源 | `shared/include/arch/aarch64/boot_layout.h` | 裸预处理常量（无 C 类型/无 `ULL`），内核 C、预处理汇编、预处理链接脚本三处展开一致；其余区间全部由 BASE 派生 |
| 链接脚本 | `kernel/arch/aarch64/linker.ld:27,45,51,157-158` → `linker.generated.ld`（`kernel/Makefile:670-689`） | 带 cfg stamp，避免「默认→改址→默认」增量构建漏重编 |
| 消费方（四处联动） | UEFI loader `boot/uefi/arch/aarch64/{elf.c,boot.c}`；M0 建表 `kernel/arch/aarch64/boot/early_mmu.c`；M1 建表 `kernel/arch/aarch64/memory/runtime_tree.c:93-96`；RAM 保留 `kernel/arch/aarch64/memory/ram_core.c:442-443` | 同一布局驱动四处 |

AArch64 `head.S` 负责 BSP 从固件交接到 `kernel_main`：建立 EL1、栈和早期向量，清零
`.boot.bss`，调用低地址、无外部调用的 M0 构造器，再安装并启用 MMU。PSCI 次核入口、
早期向量与诊断、高半区到低物理符号的地址桥分别在 `boot/secondary_entry.S`、
`boot/early_vectors.S` 和 `boot/boot_symbols.S`。

**EL3 分支仅 QEMU 支持**：`head.S` 的 EL3→EL1 降级分支（`CurrentEL==3`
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

### 早期 MMIO 与固件交接

AArch64 引导器通过 `alloc_handoff_pages()` 为交接数据申请页面。分配范围在 `AARCH64_BOOT_MAP_END` 以内，避开内核启动块。固件提供的 FDT 按实际大小分配页面并复制。

`BOOT_CONTEXT_HAS_EARLY_MMIO` 表示 `early_mmio` 有效。引导器提供控制台基址、设备窗口基址和块数。内核早期映射使用这些信息访问设备：M0 页表只按白名单映射启动块 B、设备窗口 D 与 handoff/early_arena 所需的 2 MiB 块，`PA [0, 2 MiB)` 与其余空洞/保留区保持 Invalid；M1 完成后 BSP/AP 的 `TTBR0_EL1` 停放于共享空根（零页），EL1 不再访问低半区 VA。早期映射范围上限 QEMU virt 与 RPi5 为 2 GiB，Dragon Q8B 为 3 GiB（由 `AARCH64_BOOT_MAP_END` 约束）。`x86_64` 对应在 Post-SMP `arch_boot_runtime()` 撤销 `kernel_map[0]` 低恒等映射。

### DTB 设备地址

- PL011 基址来自 `dtb_pl011_base()`，波特率由 DTB 时钟属性推导。缺少时钟信息时使用 16 MHz。
- GIC 控制器基址由 DTB 解析器提供。GICv2 和 GICv3 的平台配置见[硬件接入指南](driver/bringup-guide.md)。
- Dragon Q8B 使用 ACPI 表描述平台资源，串口基址来自 SPCR。

## AArch64 SError 与 GICv2 Phase 2（2026-11-21）

- **SError 入口与停驻**：正式 EL1 VBAR `+0x180`（EL1t）、`+0x380`（EL1h）、`+0x580`（EL0）分支到 `el1t_serror_entry` / `el1_serror_entry`（`kernel/arch/aarch64/intr/entry.S`）。EL1t 在首个栈访问前 `msr spsel, #1`，三条路径屏蔽 DAIF、保存 272 字节 `pt_regs` 后读取 `ESR_EL1`，经 `aarch64_serror_fatal()`（`kernel/arch/aarch64/intr/trap.c`）与 EL1h sync 共用 `first_fault` 原子首错仲裁和无锁早期 UART，输出 `[aarch64-serror] FATAL origin=<el1t|el1h|el0t> mpidr=0x... ec=0x... esr=0x... elr=0x... spsr=0x... far=n/a` 后进入 `aarch64_serror_park`（全屏蔽 `wfi` 循环，永不 `eret`）。
- **启用点与 EL0 PSTATE**：BSP 在 `arch_boot_controllers()` 的运行时 `pl011_init()` 之后、AP 在 `arch_smp_ap_cpu_init()` 开头执行 `msr daifclr, #4; isb`。正式 EL0 初始帧（含 `exec` 与 `sigreturn` 校验）统一使用 `AARCH64_USER_TASK_PSTATE = 0x240`（`A=0, I=0, D=1, F=1`）。
- **GICv2 Non-secure 交接与路由**：`gic_dev_init()` 缓存 `GICD_TYPER.SecurityExtn`（bit 10）与 `nr_cpu_interfaces`（`CPUNumber[7:5]+1`）。`SecurityExtn=1` 时视为 Non-secure EL1：跳过 `IGROUPR` 读写，保留 `GICD_CTLR=1` / `GICC_CTLR=1`（`EOImodeNS=0`）、`SGIR NSATT=0`，并在 `gic_dev_cpu_enable()` 写 `GICC_PMR=0xff` 后读回低 8 位校验（全零则失败，`gic_cpu_init()` 记录 `MPIDR_EL1` 并全屏蔽停驻）。`gic_dev_dispatch()` 在 `intid >= 1020`（1020–1023）时立即返回，不查表也不写 `EOIR`；合法 INTID 覆盖到 `min((ITLinesNumber+1)*32, 1020)`。`gic_cpu_target_mask()` 从 `gicd+0x800` 折叠 8 个 32 位 banked `ITARGETSR` 字（忽略 0、拒绝非 one-hot 或不一致值；仅在 DT 单核且 TYPER 单接口且全零时回退为 `1`），`ipi.c` 原子 claim 到全局位图并在 BSP `gic_init()` 与 AP `arch_smp_ap_cpu_init()` 发布，PL011 console / SPI test / unexpected probe / IPI reply 统一消费 `gic_target_bit_get(0)`。
- **软件验收与真机取证**：软件侧已由宿主测试、`aarch64_smp_test.py` ELF 审计及 QEMU `MODE=serror` / `gic-spi` / `smp` / `sched-tick` / `user-runtime`（`product` 1/2/4/8 核）验证。**RPi5 真机取证闭环（2026-12-27）**：板型 RPi5 Model B Rev 1.0（`boardrev c04170`，4 GiB）、VideoCore + WoR `RPI_EFI.fd` v0.3（EDK2 UEFI，**不走 TF-A**）、DTB `bcm2712-rpi-5-b.dtb`（76038 B）；`GICD_TYPER=0xfc69`（`SecurityExtn=1`、`CPUNumber=3`→4 interfaces、`ITLinesNumber=9`→320 INTIDs）、`GICD_PIDR2=0x2b`（ArchRev=2，GIC-400）；NS EL1 写 `GICC_PMR=0xff` 每核读回 `0xf0`（低 8 位非零、低 4 位 RAZ/WI）、`GICD_CTLR=0x1`/`GICC_CTLR=0x1`，每核 target `0x1/0x2/0x4/0x8`（`ITARGETSR0` 原始值 `0x01010101/…/0x08080808`），NS 视图 `GICD_IGROUPR0/5` 读回 0（RAZ/WI，不作为交接证明）。实机 IRQ 覆盖：4 核 `requested=4 online=4 status=PASS` 且有 `SHOOTDOWN-PROBE: OK`；每核 CNTP PPI30 在 100 BSP ticks（1 s）窗口增量 `100/103/103/104`；BSP↔AP1/2/3 双向定向 SGI4 每方向 `handler_hits=1 dispatch=1 eoi_count=1`，完整 `IAR`/`EOIR` 一致（BSP→AP `0x4`，AP1/2/3→BSP `0x404/0x804/0xc04`）；PL011 RX 经 RP1 MSI-X SPI intid=161 两次独立串口输入均被 TTY/ash 消费（`SPI-RX-COPY-1/2`），`dynamic_smp_probe` `result=PASS`；原始日志与诊断补丁见 `test-results/rpi5-gicv2/`（`boot-diag.log`、`postboot-shell.log`、`gic-board-diag.patch`、`REPORT.md`）。真机固件须满足：为 OS-owned SPI 及各核 banked SGI/PPI 配好 Group 1、初始化 Non-secure 可写的 `GICC_PMR`、将物理 SError 路由到 EL1，且满足首次早期 PL011 C 初始化前提与既有 DTB/PSCI 约束（非 `psci` 多核 / 3-cell 以外的 PL011 interrupts 仍不支持）。**物理 SError 递送真机取证仍待补采**：RPi5 / Dragon Q8B 均无文档化 SError 注入通路且现场无调试注入器，内核 SError EL1t/EL1h/EL0t 入口仅由 QEMU `MODE=serror` 合成入口验收；待具备文档化注入能力的平台或调试接口后，按模板记录异常路由、来源、fatal 行与停驻 PC，并用匹配 ELF 执行 `llvm-addr2line -f -e <kernel.elf> <ELR>` 定位接收点。（Dragon Q8B 为 GICv3，不适用 GICv2 交接；其 CNTP 每核 / 跨核 shootdown / `dynamic_smp_probe` 另有 2026-12-12 真机证据。）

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

EL1 的 tick handler 只做记账和调度请求。返回 EL0 时由用户态返回路径检查 `need_resched` 并按需调度。EL1 协作式路径中，tick handler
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

上述 `sched-tick` 夹具验证 EL1 协作调度。用户态迁移与 IRQ 返回抢占见 [AArch64 用户态](#aarch64-用户态)。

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
