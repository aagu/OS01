# 消除 `NR_CPUS` 宏与动态多核支持设计（2026-11-29，v6）

> 目标：彻底消除编译期容量宏 `NR_CPUS`（当前硬编码为 `8`），将全内核从编译期静态数组重构为**启动期按固件拓扑动态分配 + `cpumask_t` 位图抽象**，支持 **64 核以上（含 65+ 核）** 的调度、IPI、TLB shootdown 与 `/proc/stat` 观测。
> 范围：覆盖通用层（`percpu`、`sched`、`intr/ipi`、`memory/tlb`、`fs/procfs`）、x86_64 与 aarch64 架构引导/SMP/中断控制器路径、`qemutests/arch10_capacity_audit.py` 静态审计、以及 `hosttests` / `kernel/selftest` / QEMU 测试适配。
> 非目标：暂不包含运行期 CPU 热插拔（逻辑 CPU 总数在 BSP 拓扑发现后即固定）、x86_64 x2APIC 模式驱动实现（当前 xAPIC 8-bit ID 可支持至 255 核，x2APIC 作为后续独立特性扩展）以及 NUMA 感知调度域拆分。

---

## 1. 现状与瓶颈分析

当前 `NR_CPUS` 定义在 `kernel/include/config/limits.h`（单一数据源），全树约有 60 余个文件直接或间接依赖该宏。限制核数扩展的瓶颈可分为五类：

### 1.1 编译期静态数组
- **通用子系统**：
  - `kernel/percpu/percpu.c`：`percpu_t percpu_data[NR_CPUS]`。
  - `kernel/include/sched/task.h`：`extern task_t *init_task[NR_CPUS]`。
  - `kernel/include/fs/procfs_fmt.h` & `kernel/fs/procfs_snap.c`：`struct procfs_stat_snap` 内嵌 `cpu[NR_CPUS]`，且文本输出缓冲 `PROCFS_STAT_CAP` 固定为 1024 字节，超过 ~16 核即会 `-EOVERFLOW`。
  - 局部 per-CPU 静态数组：`kernel/memory/slab.c`（`slab_lock_depth[NR_CPUS]`）、`kernel/memory/tlb.c`（`target_gen[NR_CPUS]`）、`kernel/sched/accounting.c`、`kernel/arch/thermal.c`、`kernel/net/sys_arch.c`。
- **x86_64 架构**：
  - `kernel/include/intr/apic.h`：`#define MAX_LAPICS NR_CPUS`。
  - `kernel/include/arch/x86_64/tss.h`：`extern struct tss_struct init_tss[NR_CPUS]`。
  - `kernel/arch/x86_64/head.S`：`GDT_Table` 后以 `.fill 100,8,0` 预留全局共享的 TSS 描述符槽位（每个 64-bit TSS 描述符占 16 字节，上限约 50 核）。
- **aarch64 架构**：
  - `kernel/include/arch/aarch64/dtb.h`：`AARCH64_BOOT_MAX_CPUS` 别名至 `NR_CPUS`。
  - `kernel/include/arch/aarch64/boot_offsets.h`：`AARCH64_BOOT_CAPACITY` 别名至 `NR_CPUS`。
  - `kernel/include/arch/aarch_percpu.h`：`aarch64_boot_percpu[NR_CPUS]`、`aarch64_boot_stacks[NR_CPUS][AARCH64_BOOT_STACK_SIZE]`、`benchmark_done[NR_CPUS]`。
  - `kernel/include/arch/aarch64/ap_work.h`：`ap_work[NR_CPUS]`。
  - `kernel/include/arch/aarch64/vmm_gate.h`：`AARCH64_PT_MAX_PUBLISHED_ROOTS (2 * NR_CPUS + 8)`（且 `arch_boot_direct_map_init()` 在 DTB 解析与 `num_cpus` 发布之前就会调用 `aarch64_pt_root_publish()`）。
  - 局部静态数组：`kernel/arch/aarch64/cpu/sched_tick.c`、`kernel/arch/aarch64/cpu/user_task.c`、`kernel/arch/aarch64/intr/unwind.c`。

### 1.2 64 位与 32 位 CPU 位掩码假设
- `task_struct.allowed_cpus`（`kernel/include/sched/task.h`）、`sched_pick_cpu_mask(uint64_t)`（`kernel/sched/balance.c`）、`ipi_broadcast(uint32_t vector, uint64_t target_mask)`（`kernel/include/intr/ipi.h`）、`tlb_shootdown()`（`kernel/memory/tlb.c`）以及 `arch_smp_boot_status.online_mask`（`kernel/include/arch/smp.h`）均使用 `uint64_t`。
- `kernel/arch/aarch64/smp/smp_boot_core.c` 使用 `UINT32_C(1) << id` 记录 PSCI ACK，CPU 32 起即溢出。
- 多处 `(1ULL << num_cpus) - 1` 在 `num_cpus == 64` 时触发 C 语言未定义行为。

### 1.3 AArch64 IPI 控制器 8 核限制
- 当前 QEMU 默认机型使用 `virt,gic-version=2`（`qemutests/aarch64_uefi_smp.py:980`），GICv2 `GICD_SGIR` 目标列表仅 8 位。
- 即便切换到 GICv3，`kernel/arch/aarch64/intr/ipi.c:87-88` 仍按 `1u << (cpu_id & 7u)` 分配 `gic_target_claimed_mask`，CPU 8 会与 CPU 0 冲突并进入 `ipi_fatal_itargets()`；`gic_send_sgi()`（`gic_driver.c:437`）也只接受 `uint8_t targets` 且循环上界为 `8u`。

### 1.4 早期启动地址与 MMU 契约约束
- AArch64 `head.S` 在 PMM 初始化前即使用 `aarch64_boot_stacks` 启动 BSP。
- AArch64 AP 入口 `secondary_entry.S` 在 **MMU 关闭**状态下读取 `aarch64_dtb_mpidr_table`、`aarch64_boot_percpu` 并切到 `sp`；普通内核高半区堆虚拟地址在 MMU 开启前不可解引用，且 `sp` 必须平稳跨越 `TTBR1` / `SCTLR_EL1` 开启的瞬间。

### 1.5 静态审计与测试约束
- `qemutests/arch10_capacity_audit.py` 硬编码校验 `limits.h` 必须包含 `#define NR_CPUS 8`。
- `hosttests/mock/` 与 `kernel/selftest/` 多处使用 `NR_CPUS` 作为循环上界或越界哨兵。

---

## 2. 总体架构决策

1. **启动期按固件拓扑动态定长（Boot-time Dynamic Sizing）**：
   - BSP 在固件发现阶段获取有效逻辑 CPU 总数 `num_cpus` 后，一次性完成 `percpu_data` 与各子系统 per-CPU 表的动态分配。
2. **全链路 `cpumask_t` 位图抽象（贯通调度、SMP 启动、IPI、TLB shootdown）**：
   - 将所有 CPU 集合生产者与消费者统一迁移至 `cpumask_t`，彻底消除 32 位与 64 位位宽限制。
3. **AArch64 >8 核迁移至 GICv3 MPIDR 定向投递**：
   - 明确选择：**本期实现 GICv3 基于 `cpumask_t` + `MPIDR_EL1`（`ICC_SGI1R_EL1`）的定向 IPI 投递**，覆盖 `IPI_VECTOR_RESCHED` 与 `IPI_VECTOR_TLB`。GICv2 硬件受限于 8 个 CPU 接口，保留 8 核以下支持并在 `num_cpus > 8` 时 fail-closed 拒绝。
4. **严格的阶段性启用门禁**：
   - 在通用检查、双架构引导硬限制、IPI 控制器与消费者全部迁移完成（P4）之前，通用层保留安全核数上限检查，避免中间阶段出现半成品高核数崩溃。

---

## 3. 详细设计

### 3.1 `cpumask_t` 位图抽象与 `allowed_cpus` 生命周期（通用层）

新增架构中立头文件 `kernel/include/lib/cpumask.h`（及实现 `kernel/lib/cpumask.c`）：

#### 3.1.1 存储结构与核心 API
- 定义 `typedef struct cpumask { uint64_t *bits; } cpumask_t;`。
- 位图字数：`cpumask_word_count()` 在 `num_cpus` 发布后固定为 `((size_t)num_cpus + 63u) / 64u`。启动分配使用 `cpumask_alloc_n(mask, ncpus)` 及按 `ncpus` 计算字数的 helper，使用 `size_t` 并检查溢出。运行期 `cpumask_alloc()` 使用已发布的 `num_cpus`。静态 BSP 单字掩码在发布全宽前换成全宽存储。
- 提供核心操作：
  - `int cpumask_alloc(cpumask_t *m)` / `void cpumask_free(cpumask_t *m)`（早期单核阶段不可用堆时返回 `-ENOMEM` 或由调用方使用静态单字存储）。
  - `void cpumask_zero(cpumask_t *m)`、`void cpumask_set_all(cpumask_t *m)`（仅置位 `0 .. num_cpus - 1`，消除 `(1ULL << num_cpus) - 1` 的移位 UB）、`void cpumask_copy(cpumask_t *dst, const cpumask_t *src)`。
  - `void cpumask_set(uint32_t cpu, cpumask_t *m)`、`void cpumask_clear(uint32_t cpu, cpumask_t *m)`、`bool cpumask_test(uint32_t cpu, const cpumask_t *m)`。
  - `uint32_t cpumask_first(const cpumask_t *m)`、`uint32_t cpumask_next(uint32_t cpu, const cpumask_t *m)`（无匹配时返回 `num_cpus`）、`bool cpumask_empty(const cpumask_t *m)`。
  - `for_each_cpu(cpu, mask)` 遍历宏。

#### 3.1.2 `task_struct.allowed_cpus` 的所有权与布局契约
为避免修改 `sizeof(task_t)` 破坏 `INIT_TASK` 静态联合体及 AArch64 `task_arch.c` 中的内核栈下界计算（`base + sizeof(task_t) + 256`），选定**独立指针所有权模型**：
- `task_struct` 中保留定长成员 `cpumask_t allowed_cpus;`（即单个指针 `uint64_t *bits`）。
- **BSP idle（`init_task_union.task`）**：
  - 编译期/早期指向静态单字后备数组 `static uint64_t bsp_idle_cpumask_word = 1ULL;`（仅允许 CPU 0）。
  - 在候选核数获准且内核堆就绪后（发布 `num_cpus` 前），由 `sched_init_bsp_cpumask(ncpus)` 以该候选核数分配全宽存储，仅设置第一字的 CPU 0 位，然后替换早期静态掩码（idle 任务固定绑定在对应核）。
- **任务创建（`fork` / `kthread_create` / AP idle 创建）**：
  - 在任务对调度器可见（加入 `task_list` 或 `run_queue`）**之前**调用 `cpumask_alloc(&new_task->allowed_cpus)` 分配，并按各创建路径已有策略填入默认集合、继承集合或单核绑定。
  - 若 `cpumask_alloc()` 失败，沿原失败路径回滚已经取得的栈、上下文和其他任务资源，并返回 `-ENOMEM`，绝不向调度器暴露 `bits == NULL` 的任务。
- **任务发布**。发布前填完所有位。发布后的指针和内容为只读直至最终回收。本期保留现有各任务创建路径的 affinity 策略及用户态 affinity 接口行为。
- **任务回收**。在现有最终回收点 `sched_free_reaped_task()` 中、释放 task union 前释放掩码，使用既有的脱队及 off-CPU 生命周期。未发布构造失败时从各自的回滚路径释放。BSP/AP idle 的掩码由内核持有到关机。

#### 3.1.3 贯通生产者与消费者（启动、IPI、TLB shootdown）
1. **AArch64 PSCI 启动结果（`kernel/arch/aarch64/smp/smp_boot_core.c`）**：
   - 将 `struct smp_boot_result` 中的 `uint32_t online_mask` 改为 `cpumask_t online_mask`（由调用方预分配），`psci_rc` 与 `failure` 改为按 `topology->cpu_count` 分配的指针。
   - `smp_boot_run()` 中成功收到 ACK 时调用 `cpumask_set(id, &result->online_mask)`，彻底消除 `UINT32_C(1) << id` 在 CPU 32 处的溢出。
2. **通用 SMP 状态快照（`kernel/include/arch/smp.h`）**：
   - `struct arch_smp_boot_status` 中的 `online_mask` 迁移为 `cpumask_t`（由静态预分配或启动期按 `num_cpus` 分配的缓冲支撑）。
   - PSCI 工作结果、通用状态快照和冻结 accepted 集合各有启动期预分配的存储，按内容复制。错误快照保留已确认核。成功后 BSP 以 release 发布全宽、只读的 accepted 集合，AP 和调度侧以 acquire 读取。迁移 `aarch64_smp_accepted_mask()` 及 prepare、release、AP gate 的所有读者。独立的 scheduler release gate 继续发布 idle 栈与上下文就绪。
   - 一并迁移 AArch64 用户任务 CPU 选择、引导创建门禁、默认和单核 affinity、远程唤醒及诊断和自测记录中的 CPU 集合。需输出集合的路径使用全宽格式，runner 同步解析。
3. **通用 IPI 接口（`kernel/include/intr/ipi.h`）**：
   - 将 `void ipi_broadcast(uint32_t vector, uint64_t target_mask);` 改为 `void ipi_broadcast(uint32_t vector, const cpumask_t *target_mask);`。
   - x86_64 侧遍历 `for_each_cpu(cpu, target_mask)`，取 `percpu_data[cpu].arch_processor_id` 调用 `ipi_send()`。
   - P1–P3 将 AArch64 新接口接到既有按控制器版本分派的 `gic_send_sgi()`。GICv2 保留 banked target byte，已有的小核数 GICv3 平台（包括 Dragon Q8B）保留至多 8 位的逻辑目标到 MPIDR 翻译。P4 引入 §3.4.3 的 `gic_send_sgi_mask()` 和全宽 GICv3 定向投递，保留 GICv2 翻译。
   - 单目标通知使用按逻辑 CPU 寻址的接口，保留通知前的写入屏障和 `ipi_ready` 检查。中断与唤醒路径无需分配临时位图。
4. **TLB shootdown（`kernel/memory/tlb.c`）**：
   - 动态缓冲就绪前只执行本地失效并递增 BSP 的 ACK 代数，覆盖 x86 KASAN shadow 安装和早期 framebuffer 重映射。此阶段禁止发布远端 `ipi_ready`。
   - 两个架构在现有 per-CPU 注册阶段、候选计数获准后且 `num_cpus` 首次发布前，调用启动存储初始化。P1 继续复用原有拓扑和 per-CPU 静态表，由当前架构入口提供候选计数，此时完成 BSP affinity、SMP/PSCI 位图和 `tlb_shootdown_init(ncpus)`。随后才允许首次 `ipi_ready` 发布。分配失败沿启动错误路径停止。TLB 预分配以下存储
     - 全局 `static cpumask_t tlb_sd_target_mask;`
     - 全局 `static uint32_t *tlb_sd_target_gen;`（长度 `num_cpus`）
   - 上述缓冲受全局串行锁 `tlb_sd_lock` 保护，运行期 `tlb_shootdown()` **零动态分配、永不因内存不足失败**。
   - `build_target_mask_excl_self(&tlb_sd_target_mask)` 构造目标快照，随后 `tlb_ack_gen` 快照、`ipi_broadcast(IPI_VECTOR_TLB, &tlb_sd_target_mask)` 与 ACK 等待循环**全程使用同一份 `tlb_sd_target_mask` 与 `tlb_sd_target_gen[]`**。

---

### 3.2 拓扑发现、x86 MADT 规则与 `percpu_data` 动态化

#### 3.2.1 x86_64 MADT 两遍解析与 BSP 编号契约
修改 `kernel/arch/x86_64/intr/apic/acpi.c` 与 `kernel/arch/x86_64/smp/boot.c`：
1. **统一启动资格谓词**：
   - 定义共享 helper `bool madt_lapic_bootable(uint32_t flags)`：在当前 OS01 无运行期热插拔的前提下，**仅当 `Enabled` 位（bit 0 == 1）置位时视为可启动 CPU**。对于仅 `Online Capable`（bit 0 == 0 && bit 1 == 1）的条目，第一遍与第二遍均**统一跳过**并记录 `debug_irq` 日志，避免分配永远不会响应 SIPI 的僵尸槽位。
2. **可寻址性与重复 ID 校验**：
   - 两遍都在访问字段前校验 MADT 子表的整个记录范围和各类型所需长度。CPU 枚举同时检查 `MADT_TYPE_LAPIC` 与 `MADT_TYPE_X2APIC`：
     - 在当前仅支持 xAPIC（ICR 目标编码 `ap_id << 24`）时，若可启动条目遇到 `apic_id >= 0xFF`（255 为 xAPIC 广播地址，且 >255 超出 8-bit 编码），拒绝该拓扑并报告 ID。
     - 校验 `apic_id` 唯一性：若发现重复有效 `apic_id`，报告重复 ID 并停止启动。
3. **两遍分配与 BSP 固定为逻辑 CPU 0**：
   - 第一遍统计满足 `madt_lapic_bootable(flags)` 且可寻址的条目总数 `lapic_count`，动态分配 `apic_info.lapics`。
   - 同次计数和填表为 local APIC NMI 路由分配独立容量，去掉 `MAX_LAPIC_NMIS` 对 CPU 容量宏的依赖。保留 wildcard 与按 ACPI UID 匹配的语义，使用完整 UID 区分全局项与处理器项。接纳有效的 LAPIC 和可寻址 x2APIC CPU 描述时，同时保留对应的本地 NMI 路由记录。
   - 第二遍按固件顺序填充。BSP 在任何 LAPIC MMIO 访问前检查 `IA32_APIC_BASE` 的 x2APIC 模式位。模式已启用时返回明确的控制器错误并停止启动，AP 亦在本地 MMIO 前验证模式。`lapic_init()` 建立 LAPIC MMIO 映射后，由 `x86_64_boot_percpu()` 读取当前 BSP 硬件 LAPIC ID，再遍历 `apic_info.lapics`：
     - 将匹配 `bsp_apic_id` 的条目**强制分配为逻辑 CPU `0`**（不再把第一条 MADT 记录盲目当成 BSP）；
     - 若 `bsp_apic_id` 未出现在有效条目中，立即 fail-closed 报错；
     - 其余可启动条目依次分配逻辑 CPU `1 .. num_cpus - 1`。

#### 3.2.2 AArch64 DTB 与 UEFI ACPI 拓扑

- DTB 在 `dtb_parse.c` 对 `/cpus` 做计数和填表两遍扫描。两遍使用相同的启用条件，去掉固定的节点状态表，分配全量 MPIDR 表，校验归一化亲和性唯一并确保 BSP 位于索引 0。
- UEFI ACPI 保留无 DTB 时的入口。共享解析器 `acpi_parse.c` 将 GIC/MMIO 元数据发现与 CPU 枚举分开。UEFI 只需计数及设备窗口元数据，内核按启用的 GICC 条目计数并填入调用方分配的 MPIDR 表。UEFI 打包先校验并计算完整 RSDP、XSDT 和保留表的对齐尺寸，再在早期可达 RAM 内分配足量页，改写受保留 XSDT 引用和校验和。按实际页数检查 MMIO 重叠、记录 PMM 预留及交接缓存清理范围，并在错误路径释放，移除单页上限。移除 `AARCH64_ACPI_MAX_CPUS` 和平台适配层的二次截断，沿用 DTB 的唯一性、BSP 排序和控制器准入。继续使用现有 ACPI 指针启动 ABI。
- 两条路径均保留控制器类型和有界映射所需的 GICD、GICC 或 GICR 区域描述。无效区域或计数失败时报告来源并结束启动。验收使用 65 项 GICC 的宿主夹具覆盖超单页打包及内核重新解析。另用 Dragon Q8B 启动，或用宿主夹具通过实际无 DTB 的 ACPI 平台入口，验证拓扑、PSCI 与 GIC 发现。65 核 GICv3 端到端矩阵继续使用 QEMU virt 的 DTB。

#### 3.2.3 `percpu_data` 生命周期（BSP 引导槽 → 动态表）
1. **BSP 早期阶段**。`percpu_data` 指针以静态 BSP 槽为初值，有效下标仅为 0。初始化 `self` 和 `cpu_id` 并在最早的架构入口安装基址，包括 AArch64 `head.S` 进入 C 前、x86 KASAN bootstrap 进入插桩代码前。普通启动同样在内存阶段前安装基址。
2. **动态表分配**。早期页分配器就绪、拓扑通过阶段门禁后，按页或缓存行对齐分配正式表。迁移需延续的早期字段，包括 TLB ACK 代数，并重建地址相关状态，包括 `self` 和运行队列。基址切换在 AP 启动前、运行期中断消费者获准前完成。正式表、全宽 BSP affinity 及相关存储就绪后统一发布 `num_cpus`。异常入口通过本核基址访问与该入口配套的槽位。
3. `PERCPU_DATA_SIZE` 与 `PERCPU_CPU_ID_OFFSET` 继续由 `_Static_assert` 保护；x86_64 `entry.S` 的 `GS:0`/`GS:8` 寻址无需改动。

---

### 3.3 通用子系统、AArch64 页表根注册表与 `/proc/stat`

#### 3.3.1 零散静态数组收口
- **并入 `percpu_t`**：`init_task[]` 统一收口到 `percpu_t.idle`；`slab_lock_depth[]`（`slab.c`）、`sched_tick.c` 与 `user_task.c` 的 per-CPU 状态、双架构 `unwind.c` 栈基址槽并入 `percpu_t`（维持 `ipi_ready` 与 `tlb_ack_gen` 在最后 8 字节，并同步更新 `PERCPU_DATA_SIZE`）。
- **按 `num_cpus` 动态分配**：`ap_work`（`ap_work.h`）、`accounting.c`、`tlb.c`、`thermal.c`、`sys_arch.c`。
- **容量检查**。P1 保留当前拓扑发现和 8 核上限。P2–P3 在完整候选拓扑进入运行期前拒绝超过 8 核。P4 同步迁移双架构 `arch_boot_validate()`、`arch_boot_aps()`、架构 SMP 后端和发布 helper 的限制，统一核对获准核数、实际存储容量和架构控制器能力。
- **高位运行期消费者**。P3 迁移 AArch64 `uaccess.c`、`user_vm.c`、`user_task.c` 及用户 CPU 选择，恢复 CPU 64 上完整的用户访问、地址空间切换与内存修改路径。P3 迁移 `sched_balance()` 的候选缓冲，按运行 CPU 预分配并对同核重入进行保护，调度路径零堆分配、栈占用与核数无关。保持候选负载顺序、同分时的 CPU ID 顺序及依次尝试候选的语义。
- **启动和自测消费者**。P4 高核数放行前，迁移 boot spinlock 的完成集合、`benchmark_done`、`ipi_test.c`、`shootdown_probe.c` 和该矩阵会执行的其余自测容量与掩码。Boot spinlock 保留小核数现有迭代和超时契约，超过 8 核使用每核 1024 次的基线预算，BSP 和 AP 读取同一已发布迭代数。仍要求每个参与 CPU 完成并核对总计数，runner 按实际发布的核数和迭代数判断。P5 只清理已无行为依赖的引用和审计。
- **AArch64 AP 调度存储**。在 AP 启动前按获准核数预分配 idle 栈、上下文、affinity 和状态。各栈独立满足 `STACK_SIZE` 对齐及从 SP 定位 current 的约定。采用单核分配或页分配，避免把整组栈交给一次 slab 请求。ACK 到齐后准备已获准 CPU，初始化完整后才开放 scheduler release gate。

#### 3.3.2 AArch64 页表根注册表（早期内联槽 → 动态表平滑迁移）
解决 `arch_boot_direct_map_init()`（内存阶段）早于 DTB 解析与 `num_cpus` 发布（控制器/per-CPU 阶段）的时序问题：
1. 在 `kernel/arch/aarch64/memory/vmm_gate.c` 中保留固定小容量静态早期数组 `static uint64_t early_published_roots[AARCH64_PT_EARLY_ROOTS];`（`AARCH64_PT_EARLY_ROOTS = 16`），初始时 `published_roots = early_published_roots; published_roots_cap = AARCH64_PT_EARLY_ROOTS;`。
2. `arch_boot_direct_map_init()` 切换 `TTBR1` 前调用 `aarch64_pt_root_publish(tree.root_pa)`，M1 内核根写入 `early_published_roots`。
3. 在 `num_cpus` 发布且内核堆就绪后、启动 AP 之前，调用 `aarch64_pt_registry_init(num_cpus)`：
   - 计算新容量 `new_cap = 2u * num_cpus + 8u`（若 `new_cap <= published_roots_cap` 则直接复用）；
   - 分配 `uint64_t *new_table = kzalloc(new_cap * sizeof(uint64_t))`；
   - 持 `published_roots_lock` 将 `early_published_roots` 中所有非零根逐一复制到 `new_table`，原子/锁保护下更新 `published_roots = new_table; published_roots_cap = new_cap;`。
   - 确保 M1 根等早期根在扩容后始终可被 `aarch64_pt_root_is_published()` 查到。

#### 3.3.3 `/proc/stat` 动态快照与输出缓冲
修改 `kernel/include/fs/procfs_fmt.h`、`kernel/fs/procfs_snap.c` 与 `kernel/fs/procfs_fmt.c`：
1. 将 `struct procfs_stat_snap` 中的 `struct procfs_stat_cpu cpu[NR_CPUS];` 改为柔性数组成员 `struct procfs_stat_cpu cpu[];`。
2. `build_stat()` 按 `num_cpus` 动态分配 `struct procfs_stat_snap`（大小 `sizeof(struct procfs_stat_snap) + num_cpus * sizeof(struct procfs_stat_cpu)`）。
3. **动态文本输出缓冲**：淘汰固定的 `PROCFS_STAT_CAP = 1024`。按头部上界 `PROCFS_STAT_HDR_CAP`（128 字节）+ 每核格式化行最大宽度 `PROCFS_STAT_LINE_CAP`（128 字节，足以容纳 `cpu<u32>:\tonline=1 valid=1 epoch=<u64> busy=<u64> idle=<u64>\n`）计算总缓冲 `buf_cap = PROCFS_STAT_HDR_CAP + num_cpus * PROCFS_STAT_LINE_CAP` 并分配 `struct procfs_snapshot`。确保 65+ 核场景下可一次性完整读出所有 CPU 记录（直至最后一个 `cpu<num_cpus-1>:`），不返回 `-EOVERFLOW`。

---

### 3.4 双架构引导与 IPI 硬限制消除

#### 3.4.1 x86_64：Per-CPU GDT + 动态 TSS
- **BSP**：保持现有契约不变，继续使用 `head.S` 中的静态 `GDT_Table` 与 `TSS64_Table`。
- **AP**：
  - 将 `init_tss[NR_CPUS]` 改为按 `num_cpus` 动态分配（或内嵌在每核动态页中）。
  - 为每个 AP 动态分配独立 GDT（含标准内核/用户代码数据段 + 1 个 16 字节 TSS 描述符，约 144 字节）及对应的 GDTR。
  - AP 进入长模式后加载各自的独立 GDT 并执行 `ltr`（使用固定 TSS 选择子），同时将 `percpu_data[cpu].tss_hw` 指向该 AP 的动态 TSS。解除共享 `GDT_Table` 的槽位限制。
  - 每个 AP 为 IDT 实际使用的各个 IST 项准备独立栈，保留 BSP 静态栈。为 AP 构建描述符和 TSS 时填入该 AP 的栈顶，避免复用 BSP 的 IST 地址。AP 在加载 TR、应用固件 NMI 路由及开放中断前确认描述符、IDT 和栈均就绪。

#### 3.4.2 AArch64：独立 BSP 栈 + MMU 前后物理/虚拟地址契约
1. **保留独立静态 BSP 引导栈**：
   - 在 `.boot.bss` 中保留单核 `aarch64_bsp_boot_stack[AARCH64_BOOT_STACK_SIZE]`，`head.S` 固定使用该栈启动 BSP，与 AP 动态栈完全解耦。
2. **低地址恒等映射启动描述符（MMU 关闭前可读）**：
   - 在 `.boot.data`（位于内核低端恒等映射覆盖的物理页中）定义静态结构 `aarch64_ap_boot_desc`：
     - `uint32_t cpu_count`
     - `uint32_t reserved`
     - `uint64_t mpidr_table_pa`（物理地址，指向 `num_cpus * sizeof(uint64_t)` 的 MPIDR 表）
     - `uint64_t boot_percpu_pa`（物理地址，指向 `num_cpus * sizeof(aarch64_boot_percpu_t)`）
     - `uint64_t boot_stacks_pa`（物理地址，指向 `num_cpus * AARCH64_BOOT_STACK_SIZE` 的连续物理页，或每个 `boot_percpu` 槽内直接存 `stack_pa`）
     - `uint64_t percpu_data_va`（内核高半区虚拟地址，即 `percpu_data` 指针值）
     - `uint64_t runtime_ttbr1_pa`（M1 运行时内核页表根物理地址）
   - `aarch64_boot_percpu_t` 槽内字段明确约定物理地址：`self_pa`（本槽物理地址）、`stack_pa`（本核引导栈顶物理地址）、`entry_va`（`smp_ap_common_entry` 虚拟地址）。
   - BSP 分配上述物理页（**必须位于 `TTBR0` 恒等映射覆盖的物理 RAM 范围内**），填充描述符与槽位后，对 `aarch64_ap_boot_desc`、`mpidr_table_pa`、`boot_percpu_pa` 及各栈页执行 `clean_to_poc`，延续对启动页表和共享缓存范围的清理，完成 `dsb sy` 后才发起 PSCI `CPU_ON`。
3. **`secondary_entry.S` 跨越 MMU 开启的执行流**：
   - **MMU 关闭阶段**：`secondary_entry.S` 通过 `adrp`/`add` 获取 `.boot.data` 中 `aarch64_ap_boot_desc` 的物理地址，解引用 `mpidr_table_pa` 与 `boot_percpu_pa` 先校验完整 context ID 非零且小于描述符计数，再索引引导槽。核对完整 MPIDR、槽内逻辑 CPU ID、`self_pa`、栈顶对齐及独立归属，拒绝空入口。
   - **栈设置与 MMU 开启**：加载 `sp = stack_pa`（物理地址）；计算 `tpidr_val = percpu_data_va + x19 * PERCPU_DATA_SIZE`（内核高半区虚拟地址）并写入 `TPIDR_EL1`（此时不解引用）。随后调用 `aarch64_boot_install_translation`安装启动翻译，再安装描述符的 `runtime_ttbr1_pa`，沿用 AP 本地 TLBI 和屏障后开启 MMU（`SCTLR_EL1`）。**因为 `TTBR0` 保持物理恒等映射，`sp = stack_pa` 在开启 MMU 的瞬间及随后 C 入口初期均保持有效**。
   - **进入高半区 C 入口**：`blr x20`（跳转到高半区 `smp_ap_common_entry(cpu_id, tpidr_el1)`）。在 C 入口完成早期握手并切换至该 AP 的 `idle` 任务高半区内核栈后，安全脱离低地址恒等栈。

#### 3.4.3 AArch64 GIC 发现、CPU 初始化与 IPI 寻址

1. **发现和 BSP 时序**。DTB 解析识别 `arm,gic-v3`，验证 `reg`、`#redistributor-regions` 和 stride 属性。ACPI 使用 MADT GICR 区域或 GICC 的 redistributor 描述。UEFI 的 `fdt_early.c` 和 ACPI 窗口计算纳入完整 GICD、GICR 范围。保留现有单一早期 Device 窗口 ABI，仅接纳全部所需区间可安全装入该窗口的拓扑。若越过窗口边界或与 RAM 冲突，启动时明确拒绝。GIC 驱动使用运行期可用的高半区 Device 映射。拓扑和控制器获准后、BSP `gic_init()` 前按候选核数准备目标元数据，BSP 目标注册使用该容量。`num_cpus` 仍由 per-CPU 阶段发布。
2. **GICv3 redistributor**。在获准的区域内枚举完整 frame，以区域边界、`GICR_TYPER.Last` 和适用步长约束扫描。按完整 affinity 建立每个逻辑 CPU 的唯一 redistributor 映射，移除 64 frame 上限。缺失、重复或无法安全遍历的区域在启动 AP 前报错。CPU enable 与 SGI/PPI 配置复用每核映射。在附加 AP 的 `percpu_t` 尚未初始化时，将入口已校验的逻辑 CPU ID 显式传给 GIC CPU enable、SGI/PPI 配置及目标注册，BSP 显式传 0。只有对应 per-CPU 槽就绪后，运行时路径才从本核基址取得逻辑 ID。
3. **GICv3 IPI**。定向发送按 `cpumask_t` 遍历目标，由完整 MPIDR 生成 `ICC_SGI1R_EL1` 目标。支持 Aff0 0–15 并保留 Aff1–3 的全部位，发现更高 Aff0 时在拓扑准入阶段报错，避免低四位别名。逻辑 CPU 编号独立于 Aff0。单目标和多目标接口均覆盖 resched 与 TLB IPI，保留 SELF 和 OTHERS 语义。现有 IPI 自测的定向回包使用同一逻辑 CPU 投递接口。
4. **GICv3 设备中断**。开启 affinity routing 后，对启用的 SPI 在使能前通过 `GICD_IROUTER` 按完整 MPIDR 配置目标，默认沿用设备绑定到 BSP 的策略。将 PL011、SPI probe 和其他通用 SPI 注册路径改为使用逻辑 CPU 目标，使 GICv3 可完成 IRQ 注册并避免走 legacy target byte 检查后的轮询回退。GICv2 继续由控制器层翻译 target byte，保留平台专属 GICv2 路径和 SGI/PPI 每核初始化。GICv3 验收额外验证串口或存储的实际 SPI 送达。
5. **GICv2 IPI**。启动 AP 前按控制器报告的可用接口数（最多 8）验证拓扑。保留 banked target byte 探测及重复位检查，由逻辑 CPU 集合映射到 `GICD_SGIR` 目标字节。超出容量时报告并停止启动。

---

### 3.5 静态审计与测试框架适配

1. **移除 `NR_CPUS` 宏**：从 `kernel/include/config/limits.h` 中删除 `NR_CPUS` 定义。
2. **反转 `qemutests/arch10_capacity_audit.py`**：改为禁止生产代码（`kernel/`、`boot/`）出现 `#define NR_CPUS`，并移除对 `AARCH64_BOOT_MAX_CPUS` / `AARCH64_BOOT_CAPACITY` 的检查。
3. **测试适配**：
   - `hosttests/mock/`：提供 `mock_set_num_cpus(uint32_t n)`，动态分配 mock `percpu_data` 与 `cpumask`，新增 65 核与 128 核的 `cpumask`、调度选核、IPI 目标遍历与 TLB shootdown 单元测试。
   - `kernel/selftest/`：循环边界替换为 `num_cpus`，无效 CPU ID 哨兵替换为 `num_cpus` 或 `UINT32_MAX`。

---

## 4. 实施顺序与阶段性核数门禁

为避免中间阶段因架构/消费者未就绪而崩溃，各阶段严格遵循如下启用门禁与验收矩阵：

| 阶段 | 变更内容 | 允许发布的 `num_cpus` 上限 | 阶段验收命令 |
|---|---|---|---|
| **P1** | `cpumask_t`、`allowed_cpus`、`smp_boot_result`、`ipi_broadcast`、`tlb_shootdown` 全链路迁移 | 维持 `NR_CPUS` (8) | `make test-host`（含新增 65/128 核位图与 `num_cpus==64` 边界单测） |
| **P2** | x86 MADT / AArch64 DTB 与 ACPI 两遍解析、UEFI ACPI 多页交接、BSP 槽与 `percpu_data` 动态化 | 维持 `NR_CPUS` (8) | `make test-host`；x86_64 `make test-qemu SUITE=phase-0`；AArch64 `make PROFILE=aarch64-clang test-aarch64 MODE=smp` |
| **P3** | 通用子系统数组收口、AArch64 `vmm_gate` 早期槽迁移、`/proc/stat` 动态缓冲 | 维持 `NR_CPUS` (8) | `make test-host`；`make OS01_SYSTEST=1 test-syscall`；`make KERNEL_SELFTEST=1 test-kernel-selftest` |
| **P4** | x86_64 AP 独立 GDT/TSS + AArch64 `secondary_entry.S` 低地址契约 + GICv3 发现、CPU 初始化、IPI 与 SPI 路由、剩余高核数消费者和验收入口。**全部就绪后放开高核数上限** | 解除 `NR_CPUS` 门禁（x86_64 xAPIC 可用 ID 0–254；AArch64 GICv3 以获准拓扑为准，GICv2 8） | x86_64 `make test-qemu SUITE=phase-0` + 多核（16/65 核）启动；AArch64 `make PROFILE=aarch64-clang test-aarch64 MODE=smp`（见 §4.1 的 GIC 与核数矩阵） |
| **P5** | 删除 `limits.h` 中 `NR_CPUS`，反转 `arch10_capacity_audit.py`，清理全部测试 `NR_CPUS` | 无 `NR_CPUS` | `make test-static` + `make test-host` + 双架构全量 QEMU 回归 |

### 4.1 端到端命令与判据

P4 交付以下验收入口，同步更新测试目录、Make 矩阵白名单、runner、诊断 DTB 生成及证据解析，包括现有 GICv2 专用日志判据。AArch64 实际机型和诊断 DTB 生成使用同一 GIC 版本、CPU 数及拓扑。GICv2 保留含发送者字段的 IAR 证据及 banked 寄存器 save/restore 验收，GICv3 使用 ICC_IAR1 的 INTID 和接收 CPU handler 证据，并使用等价的 ICC_SGI1R 自发保存恢复探针。启动自测按控制器分派，GICv3 不调用直接写 GICD_SGIR 的旧探针。runner 仍拒绝探针超时或失败。保留现有低核数默认矩阵。

```sh
make test-qemu SUITE=phase-0 QEMU_SMP_MATRIX="1 2 16 65"
make test-qemu SUITE=dynamic-smp QEMU_SMP_MATRIX="16 65"
make PROFILE=aarch64-clang test-aarch64 MODE=smp AARCH64_GIC_VERSION=2 AARCH64_SMP_MATRIX="1 2 4 8"
make PROFILE=aarch64-clang test-aarch64 MODE=smp AARCH64_GIC_VERSION=3 AARCH64_SMP_MATRIX="16 65"
```

`dynamic-smp` 是 P4 需注册的 x86 自测镜像与矩阵入口，AArch64 GICv3 矩阵运行同一组行为验收。两边的 65 核场景分别采集以下来宾证据。

1. CPU 0..64 完成 SMP 握手，状态总数为 65、全宽位图包含 CPU 64，并等待 CPU 64 发布调度就绪。
2. 从另一 CPU 唤醒绑定 CPU 64 的任务，记录 CPU 64 的 resched IPI handler 确实执行，并由任务报告实际运行 CPU。
3. 从另一 CPU 触发 TLB shootdown，记录发起者选中 CPU 64、该 CPU 的 ACK 代数递增、发起者等待确认后返回。
4. 从实际文件接口读 `/proc/stat` 到 EOF，校验 65 条 CPU 记录完整且最后一条为 `cpu64:`。
5. 在 CPU 64 上执行用户任务并验证至少一次用户内存访问和地址空间修改，覆盖高位 CPU 的用户态路径。

验收保留双架构低核数启动、x86 KASAN 的早期本地 TLB 路径、带高位 CPU 专属 NMI 项及固件模式不符的 MADT/控制器验证、AArch64 ACPI 回退和 PSCI no-ACK 失败路径。宿主夹具覆盖第 9、33、65 个目标、重复或缺失 redistributor、GICv2 超容量拒绝、affinity 位图边界和未就绪目标的 TLB 排除。静态审计与 runner 的 Python 测试随阶段更新。
