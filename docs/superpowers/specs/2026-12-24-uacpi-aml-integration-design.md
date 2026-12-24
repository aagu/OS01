# OS01 uACPI 7.0.0 AML 解析器集成设计规格书

- **文档状态**：Approved (v2 已通过独立技术评审)
- **目标仓库**：`https://github.com/aagu/OS01.git`（基线 `origin/master` @ `86b005ab`）
- **上游依赖**：`uACPI/uACPI` 严格锁定提交 **`f685f42`**（基于 `7.0.0` / 2026-10-16，包含 2026-12 校验和失败路径表互斥锁泄漏修复），MIT 许可证
- **适用架构**：`x86_64-clang`（完整 ACPI）与 `aarch64-clang`（`HW_REDUCED_ACPI`，覆盖 `qemu-virt`、`rpi5`、`dragon-q8b` 及后续 ARM64 UEFI+ACPI 平台）
- **建议落盘路径**：`docs/superpowers/specs/2026-12-24-uacpi-aml-integration-design.md`

## 1. 背景与目标

### 1.1 现状痛点

OS01 当前仅具备最小化静态 ACPI 表解析能力，无任何 `DSDT`/`SSDT` 与 AML 解释器支持：

1. **x86_64 关机、重启与 PCI INTx 路由硬编码**：
   - `kernel/arch/x86_64/intr/apic/acpi.c` 仅解析 `MADT`（`APIC`）和 `FADT`（`FACP`）偏移 `64` 处的 `PM1a_CNT_BLK`。
   - `kernel/arch/x86_64/intr/syscall_frame.c` 关机时硬编码向 `apic_info.pm1a_port` 写入 `0x2000`（假设 `SLP_TYPa == 0`，仅在 QEMU `q35` 巧合成立），重启回退到 `0x64` 键盘控制器脉冲 `0xFE`，无法可靠适配物理机（如 AMD Ryzen 9 7845HX）。
   - `kernel/arch/x86_64/bus/pci.c` 的 PCI INTx 路由硬编码为 Q35/ICH9 公式 `16 + ((slot + int_pin - 1) & 3)`，未解析 `_PRT`。
2. **AArch64 纯 ACPI 平台表透传不全且无 `_PRT`/`_CRS`**：
   - `boot/uefi/arch/aarch64/acpi_early.c` 中的 `aarch64_acpi_pack_handoff()` 仅重打包 5 张静态表（`SPCR`/`APIC`/`GTDT`/`MCFG`/`IORT`，`ACPI_PACK_MAX_TABLES = 5u`），**`FACP`、`DSDT` 与 `SSDT` 在 UEFI 交接阶段被直接丢弃**。
   - `kernel/arch/aarch64/bus/pci.c` 在无 DTB `interrupt-map` 的纯 ACPI 平台上，`pci_route_gsi()` 直接返回 `-ENOTSUP`。
   - `shared/src/acpi_parse.c` 仅支持静态表，无法枚举 ACPI 命名空间设备（`_HID`/`_CID`/`_CRS`）接入 UDM。

### 1.2 设计目标与非目标

**目标**：
- 以非侵入式 Git Submodule（`thirdpart/uacpi` + `thirdpart/uacpi.manifest`）将 **uACPI `7.0.0` (`f685f42`)** 集成至 OS01 双架构内核构建体系，保持上游源码零补丁。
- 补齐 OS01 缺失的通用内核原语（IRQ-safe 无界计数信号量 `ksem_t`、通用调度器睡眠 `ksleep_ms`、CPU0 亲和延迟工作线程 `acpi_wq`、独立动态 VA 窗口映射 `acpi_os_map`/`unmap`、PCI 配置空间 8/16-bit RMW 封装），并严格满足 `CONFIG_KERNEL_LOCKDEP` 锁序检查与 `-Wframe-larger-than=512` 栈帧约束。
- 扩展 AArch64 UEFI 交接层，将 `FACP`、`DSDT` 与多张 `SSDT`/`PSDT` 安全重打包、重算全部校验和并完成 D-cache PoC 清理后交接给内核。
- 在 `x86_64` 落地完整 ACPI 初始化、`_PRT` 路由、`_S5` 软关机、FADT 重启与 SCI/电源键事件；在 `aarch64` 落地 `HW_REDUCED_ACPI` 命名空间加载、`_PRT` 路由与 `_CRS` 资源解析（保留 PSCI 关机/重启）。
- 建立宿主机 `hosttests/`（基于真实 QEMU `q35`/`virt` DSDT 样本）与双架构 QEMU E2E 自动化验收门禁。

**非目标（本期明确不做）**：
- 不实现 S3 休眠/唤醒（Suspend-to-RAM）与热插拔 CPU/内存重配置。
- 不在本期引入完整 Embedded Controller（`PNP0C09`）电池/背光/温控驱动（仅在 `AML-4` 预留 EC OpRegion 扩展点）。
- 不强制用 uACPI 替代早期 pre-MMU 阶段依赖的 `shared/src/acpi_parse.c` 静态表解析；早期引导继续保持轻量静态解析，uACPI 在堆、时钟源与调度器就绪后分阶段接管。

## 2. 技术选型与版本锁定

选择 **uACPI `7.0.0` (`f685f42`)**（MIT 许可，18 个 `.c` 文件 ~775 KB，46 个 `.h` 文件 ~345 KB），而非 ACPICA（164+ `.c` 文件、62 个 `AcpiOs*` 回调、递归 `Load`）、LAI（已停更，上游推荐迁移 uACPI）或 OpenBSD `dsdt.c`（无独立 OSL）。

**直接锁定 `7.0.0` (`f685f42`) 而不退回旧版的原因**：
1. `7.0.0` 将旧版独立的 mutex（4 个回调，且要求 OS01 缺失的带超时 `acquire_mutex`）与 event（5 个回调）合并为单一计数信号量（4 个回调），OSL 更精简。
2. `7.0.0` 将 `uacpi_kernel_schedule_work` 改为**预分配 `work_item` + `void` 返回值**，消除硬中断上下文调用 `kmalloc` 触发 `slab_lock` 锁反转或 OOM 导致 GPE 永久卡死的风险。
3. `4.0.0`–`6.1.1` 及 `f685f42` 累积修复了关机时关中断抓取睡眠锁（会直接触发 OS01 `LOCKDEP` `SLEEP_IN_ATOMIC`）、`HW_REDUCED_ACPI` 事件误报、`UACPI_NATIVE_MMIO`、缺失 PCI 设备 `NOT_FOUND` 容错、SMP 下 `IndexField`/`BankField` 竞态及校验和失败时的表互斥锁泄漏。

## 3. 总体架构与目录布局

### 3.1 分层架构

```text
+-----------------------------------------------------------------------+
|  上层内核消费者                                                         |
|  - PCI 子系统 (_PRT INTx 路由)    - 电源管理 (_S5 关机 / FADT Reset)     |
|  - UDM 总线桥 (_HID/_CID/_CRS)    - 电源键 / SCI 事件处理 (x86_64)      |
+-----------------------------------------------------------------------+
|  OS01 ACPI 核心层 (kernel/acpi/)                                        |
|  - acpi_core.c      : 分阶段生命周期状态机 (Early -> Init -> NS -> GPE)   |
|  - acpi_prt.c       : 通用 _PRT 解析与 PCI GSI 映射                      |
|  - acpi_power.c     : 跨架构关机/重启策略 (x86_64 _S5/Reset vs A64 PSCI) |
|  - uacpi_osal.c     : uACPI 7.0.0 跨架构 OSL 实现                        |
|  - acpi_wq.c        : 预分配 work_item 延迟执行线程 (GPE 绑定 CPU0)      |
+-----------------------------------------------------------------------+
|  架构薄适配层 (kernel/arch/{x86_64,aarch64}/acpi/)                      |
|  - x86_64/acpi_arch.c  : RSDP, 独立 VA 映射, 端口 I/O, IOAPIC SCI IRQ   |
|  - aarch64/acpi_arch.c : RSDP, 独立 VA 映射, 端口 I/O Stub, GICv3       |
+-----------------------------------------------------------------------+
|  第三方引擎 (thirdpart/uacpi/ + config/uacpi/uacpi_config.h)             |
+-----------------------------------------------------------------------+
```

### 3.2 源码与构建系统集成规范

遵循 OS01 `thirdpart/` 与 `mk/components/` 契约：

- **Submodule 与 Manifest**：
  - `.gitmodules` 新增 `thirdpart/uacpi`（`url = https://github.com/uACPI/uACPI.git`，`shallow = true`）。
  - 新增 `thirdpart/uacpi.manifest`，记录 `UACPI_SOURCE := thirdpart/uacpi`、`UACPI_REVISION := f685f42`（完整 40 位 SHA 在 `AML-1` 接入子模块时固化），并在构建规则中仅收录 `thirdpart/uacpi/source/*.c`（排除 `tests/`、CMake/Meson 及辅助工具），构建前校验 `HEAD == UACPI_REVISION` 且 worktree 干净。
- **静态配置与降级 Stub**：
  - `config/uacpi/uacpi_config.h`：通过 `-DUACPI_OVERRIDE_CONFIG` 注入。
  - `kernel/include/acpi/acpi_core.h`：在 `OS01_HAS_AML=0` 时提供全部上层 API 的静态内联 no-op / `-ENOTSUP` stub，确保 `rpi5` 等无 ACPI 平台和纯静态表降级构建零未定义符号。
- **编译开关与标志**：
  - 新增 `OS01_HAS_AML`（`AML-1` 起默认 `1`，支持 `OS01_HAS_AML=0` 降级编译）。
  - `AML-1` 以 `-DUACPI_BAREBONES_MODE` 编译静态表路径；`uacpi_osal.c` 中除 `get_rsdp`/`map`/`unmap`/`log` 外的其余 39 个回调严格包裹在 `#ifndef UACPI_BAREBONES_MODE` 内，避免未解析的 `ksem_t`/`acpi_wq` 符号。
  - `AML-2` 起 `x86_64` 切换为完整模式；`AML-3` 起 `aarch64` 启用 `-DUACPI_REDUCED_HARDWARE`（裁剪全部 legacy PM1/GPE/Global Lock 代码）。
  - **`UACPI_NATIVE_MMIO` 策略**：默认**不启用** `UACPI_NATIVE_MMIO`（使用 uACPI 内置 volatile 访存，配合映射层 Device-nGnRnE 页属性）；仅当后续在 AArch64 实机上需要显式 `dsb sy` 屏障或定宽汇编访存时，在 `aarch64/acpi_arch.c` 补齐全部 8 个 `uacpi_kernel_mmio_{read,write}{8,16,32,64}` 后再开启该宏。
  - **栈帧警告隔离**：对 `kernel/acpi/*.c` 与 `kernel/arch/*/acpi/*.c` 严格保持 `-Wframe-larger-than=512`；仅对 `thirdpart/uacpi/source/*.c` 中实测超限的文件局部放宽至 `-Wframe-larger-than=2048`。

## 4. 内核原语补齐与 uACPI 7.0.0 OSL 契约

### 4.1 需新增的通用内核原语

#### 1. IRQ-safe 无界计数信号量 (`ksem_t`)
- **落盘位置**：`kernel/include/sync/semaphore.h`、`kernel/sync/semaphore.c`。
- **数据结构**：`spinlock_T lock`、`uint64_t count`（满足 uACPI 7.0.0 将 `initial_units=0` 信号量用作无界计数事件的契约，避免 `uint32_t` 溢出）、`wait_queue_t wq`。初始化函数 `ksem_init(sem, initial_units)` 必须调用 `spin_init(&sem->lock)` 与 `wait_queue_init(&sem->wq)` 完成 `LOCKDEP_KIND_SPIN` 锁类注册。
- **`ksem_up(sem)`**：使用 `spin_lock_irqsave(&sem->lock, flags)` → 若 `count < UINT64_MAX` 则 `count++` → `wait_queue_wake_one(&sem->wq)` → `spin_unlock_irqrestore(&sem->lock, flags)`。**绝对不睡眠，可安全在硬中断上下文、关中断或持有其他 spinlock 时调用**（对所有信号量实例均成立，包括 `initial_units=1` 用作互斥锁的实例）。
- **`ksem_down_timeout(sem, timeout_ms)`**：
  - `timeout_ms == 0x0000`（快路径）：获取 `spin_lock_irqsave(&sem->lock)`，若 `count > 0` 则 `count--` 并返回 `0`；否则立即释放锁并返回 `-ETIMEDOUT`（**不触碰 `wait_queue`，不调用 `schedule()`**）。
  - `timeout_ms == 0xFFFF`（无限等待）与 `0x0001..0xFFFE`（至少等待 `timeout_ms` 毫秒，基于 `clocksource_read_ns()` 计算 deadline 并挂载定时器唤醒）：
    1. 持有 `sem->lock` 检查 `count > 0`；若满足则 `count--`、释放锁并返回 `0`。
    2. 在释放 `sem->lock` **前**调用 `wait_queue_arm(&sem->wq)` 将当前任务入队并置 `TASK_INTERRUPTIBLE`（防止 arm 与 `ksem_up` 之间丢唤醒）。
    3. **先调用 `spin_unlock_irqrestore(&sem->lock, flags)` 释放自旋锁，再调用 `schedule()`**（严禁持自旋锁进入调度器，确保满足 `CONFIG_KERNEL_LOCKDEP` `SLEEP_IN_ATOMIC` 约束）。
    4. 醒来后调用 `wait_queue_disarm_wq(&sem->wq)`，重新获取 `sem->lock` 复查 `count` 与超时 deadline。

#### 2. 通用调度器睡眠 (`ksleep_ms`)
- **落盘位置**：`kernel/include/time/sleep.h`、`kernel/time/sleep.c`。
- **契约**：为 `uacpi_kernel_sleep(msec)` 与带超时 `ksem_down_timeout` 提供统一的定时器唤醒睡眠机制；仅在调度器未启动前（单核早期）退化为 `mdelay()`，调度器启动后严禁忙等。

#### 3. ACPI 延迟工作队列 (`acpi_wq`) 与严格排空语义
- **落盘位置**：`kernel/acpi/acpi_wq.c`。
- **双通道工作线程**：通过 `kernel_thread_on_cpu()` 创建 `gpe_worker`（**强制绑定 CPU0**，规避 x86 实机 SMI 固件仅响应 BSP 的缺陷）与 `notify_worker`（任意 CPU）。
- **预分配 `work_item` 生命周期**：
  - `acpi_work_item_t` 由 `uacpi_kernel_create_work_item()` 在非中断上下文预分配，含 `list_t node`、`uacpi_work_handler fn`、`uacpi_handle ctx`、`bool queued`。`uacpi_kernel_free_work_item(NULL)` 为 no-op。
  - `uacpi_kernel_schedule_work(type, item, handler, ctx)`：**零内存分配**；在 `spin_lock_irqsave(&wq->lock)` 内先原子递增 `work_outstanding`（`atomic_fetch_add`），填入 `fn`/`ctx`、置 `queued = true`、挂入链表并 `wait_queue_wake_one(&wq->waitq)`。
  - 工作线程取项时，在 `wq->lock` 内将 `item` 脱链、**复制 `fn`/`ctx` 到局部变量并置 `queued = false`**，随后释放 `wq->lock` 再调用 `fn(ctx)`（满足 uACPI 7.0.0 允许回调内部复用或释放 `work_item` 的契约）。**仅在 `fn(ctx)` 返回之后**原子递减 `work_outstanding` 并在归零时唤醒 `drain_wq`。
- **SMP 严格排空 (`uacpi_kernel_wait_for_work_completion`)**：
  1. **第一阶段（先排空在途硬中断）**：`uacpi_osal.c` 为所有通过 `uacpi_kernel_install_interrupt_handler()` 注册的 ISR 包装原子计数 `irq_inflight`（入口递增、出口递减并唤醒 `irq_drain_wq`）。`wait_for_work_completion()` 首先循环等待 `irq_inflight == 0`，消除 SMP 下另一核心正在执行 SCI ISR 并即将调度新 work 的竞态。
  2. **第二阶段（再排空全部工作项含链式调度）**：循环等待 `work_outstanding == 0`。因为 `work_outstanding` 在 `schedule_work` 入队前递增、在 `fn(ctx)` 返回后递减，即使正在执行的 work item 链式调度了新 work，`work_outstanding` 也不会提前归零。

#### 4. 独立动态 VA 窗口映射 (`acpi_os_map` / `unmap`)
- **落盘位置**：`kernel/arch/{x86_64,aarch64}/acpi/acpi_arch.c`。
- **明确禁止修改 HHDM 2 MiB 大页属性**：所有 `uacpi_kernel_map()` 映射统一从 **HHDM 之外的专用动态 VA 窗口**（例如在内核虚拟地址空间保留独立 64 MiB `ACPI_IOVA_BASE..ACPI_IOVA_END` 区间，按 4 KiB 页粒度位图/区间分配器管理）分配全新虚拟页，彻底杜绝拆分 HHDM 2 MiB 大页、破坏相邻普通内存缓存属性或 SMP TLB shootdown 异常。
- **对齐、溢出与引用计数契约**：
  - `map(phys, len)`：若 `len == 0` 返回 `UACPI_MAP_FAILED`；计算 `off = phys & (PAGE_SIZE - 1)`，`base = phys - off`，显式检查 `len > SIZE_MAX - off` 与 `ALIGN_UP(len + off, PAGE_SIZE)` 溢出；从专用 VA 窗口分配独立槽位并映射（`x86_64` 使用 `PAGE_KERNEL_NOCACHE` 映射 MMIO/OpRegion、普通可缓存页映射只读表；`aarch64` 对 MMIO 使用 Device-nGnRnE、只读表使用 Normal WB），返回 `(uint8_t*)va_base + off`，失败返回 `UACPI_MAP_FAILED`（`(void*)-1`）。
  - `unmap(addr, len)`：若 `addr == NULL || addr == UACPI_MAP_FAILED || len == 0` 立即作为 no-op 返回；使用完全相同的对齐与溢出校验计算 `va_base` 与 `map_len`，仅解除该独立 VA 槽位映射并执行本核/SMP TLB 失效与槽位归还，绝不影响其他并发调用者对同一物理页的独立 VA 映射，且绝不触碰 HHDM 区间。

#### 5. PCI 配置空间 8/16-bit RMW 与宽边界校验
- **落盘位置**：`kernel/bus/pci/pci_cfg_rw.c`。
- **按宽度边界与对齐校验**：
  - `x86_64` 传统 `0xCF8`/`0xCFC` 路径（`segment == 0`）：8-bit 允许 `offset <= 255`；16-bit 要求 `offset <= 254 && (offset & 1) == 0`；32-bit 要求 `offset <= 252 && (offset & 3) == 0`。基于 `pci_config_read32`/`write32` 在 `s_pci_lock` 内执行 RMW。对 `offset >= 0x100` 或 `segment != 0` 的请求，在 `x86_64` 补齐 `MCFG` ECAM 前显式返回 `UACPI_STATUS_UNIMPLEMENTED`（后续补齐 ECAM 后自动接管）。
  - `aarch64` 路径：通过 `MCFG` ECAM MMIO 执行 8/16/32-bit 对齐读写（`offset <= 4095` 按宽度校验）。
- **`pci_device_open`**：读取 `(segment, bus, dev, fn)` 偏移 `0` 的 16-bit Vendor ID，若为 `0xFFFF`（设备不存在）返回 `UACPI_STATUS_NOT_FOUND`（uACPI 7.0.0 将按规范对读返回 `0xFF`、忽略写，并在热插拔/唤醒后自动重试）。

### 4.2 uACPI 7.0.0 全部 43 个必需 OSL 回调映射总览

| 类别 | 数量 | uACPI 7.0.0 回调 | OS01 映射与关键约束 |
| :--- | :--- | :--- | :--- |
| **早起/日志** | 4 | `get_rsdp`, `map`, `unmap`, `log` | `UACPI_BAREBONES_MODE` 仅需此 4 项；`map` 失败返回 `UACPI_MAP_FAILED`；`unmap(NULL \| UACPI_MAP_FAILED)` 为 no-op |
| **堆分配** | 2 | `alloc`, `free`（可选 `alloc_zeroed`） | `kmalloc`/`kfree`（开启 `UACPI_NATIVE_ALLOC_ZEROED` 接 `kzalloc`）；`free(NULL)` 为 no-op；不开启 `UACPI_SIZED_FREES` |
| **PCI** | 8 | `pci_device_{open,close}`, `pci_{read,write}{8,16,32}` | 按宽度边界校验；设备不存在返回 `UACPI_STATUS_NOT_FOUND`；`x86_64` 传统端口 + 后续 ECAM，`aarch64` ECAM |
| **端口 I/O** | 8 | `io_{map,unmap}`, `io_{read,write}{8,16,32}` | `x86_64` 严格等宽 `arch_in{b,w,d}`/`arch_out{b,w,d}`（禁拆字节）；`aarch64` 返回 `UACPI_STATUS_UNIMPLEMENTED`（`io_unmap` no-op） |
| **时间** | 3 | `get_nanoseconds_since_boot`, `stall`, `sleep` | `clocksource_read_ns()`, `udelay()`, `ksleep_ms()`；Phase 1 前断言 `clocksource_active` 确保跨核严格单调 |
| **信号量** | 4 | `{create,free,wait_for,signal}_semaphore` | `ksem_t`（`uint64_t count` + `timeout==0` 快路径 + IRQ-safe `ksem_up`）；`free(NULL)` 为 no-op |
| **自旋锁与关中断** | 6 | `{create,free,lock,unlock}_spinlock`, `{disable,restore}_interrupts` | `spin_lock_irqsave`/`unlock_irqrestore`（返回 `uacpi_cpu_flags`）；`disable/restore_interrupts` 仅操作当前 CPU 本地中断标志（`arch_local_irq_save`/`restore`，返回 64-bit RFLAGS/DAIF，**严禁耦合 `preempt_disable`**） |
| **线程 ID** | 1 | `get_thread_id` | `(uacpi_thread_id)(uintptr_t)current`；Phase 1 入口显式断言 `current != NULL`，禁止运行中途由占位值切换为真实任务指针导致锁所有权错乱 |
| **中断** | 2 | `{install,uninstall}_interrupt_handler` | 包装 `irq_inflight` 原子计数；`x86_64` 对接 `register_irq`（遵循 MADT ISO + `AML-4` `IRQF_SHARED` 按 `irq_handle` 精确卸载）；`aarch64` 对接 `gic_register_handler` |
| **延迟工作** | 4 | `{create,free}_work_item`, `schedule_work`, `wait_for_work_completion` | `acpi_wq`（GPE 绑 CPU0，Notify 任意 CPU；先等 `irq_inflight==0` 再等 `work_outstanding==0`） |
| **固件请求** | 1 | `handle_firmware_request` | 记录 `Breakpoint`/`Fatal` 诊断日志到 `klog_ring` |

### 4.3 `CONFIG_KERNEL_LOCKDEP` 完整无环锁序

OS01 的 `mini-lockdep`（最大深度 16、256 锁类）强制检测 `ABBA`、`SELF_DEADLOCK`、`SLEEP_IN_ATOMIC`、`SCHEDULE_IN_ATOMIC` 与 `IRQ_INVERSION`。动态分配的 `ksem_t` 与 `uacpi_kernel_create_spinlock()` 均通过 `spin_init` / `wait_queue_init` 注册统一的 `LOCKDEP_KIND_SPIN` 锁类（避免每实例消耗独立锁类打满 256 上限）。

完整无环锁序如下：

```text
Level 0 (睡眠层)     : uACPI 内部命名空间/解释器信号量 (ksem_t)
Level 1 (IRQ-safe)  : ksem->lock / acpi_wq->lock / uacpi_spinlock / acpi_va_lock (均 spin_lock_irqsave)
Level 2 (IRQ-safe)  : wait_queue_t.lock (由 wait_queue_wake_one/arm 内部获取)
Level 3 (IRQ-safe)  : 调度器 rq_lock / s_pci_lock / slab_lock (叶锁，绝不回调上层)
```

**三条硬禁令**：
1. **禁止在硬中断上下文执行任何 AML**：SCI ISR 仅运行 uACPI 中断回调（仅触碰 Level 1–3 锁与 `schedule_work`），全部 `_Lxx`/`_Exx`/`_Qxx` 与 `Notify` 在 `acpi_wq` 线程中运行。
2. **禁止持任意 Level 1–3 锁时睡眠或调度**：`ksem_down_timeout` 必须先释放 `ksem->lock` 再调用 `schedule()`。
3. **禁止在 ISR 或 `acpi_wq` 回调中调用 `uacpi_state_reset()` 或 `uacpi_kernel_wait_for_work_completion()`**。

## 5. AArch64 UEFI ACPI 交接扩展设计 (`boot/uefi/arch/aarch64/acpi_early.c`)

当前 `acpi_early.c` 仅打包 5 张静态表（`ACPI_PACK_MAX_TABLES = 5u`）。扩展设计严格遵守 `posix-uefi` LLP64（`*-pc-win32-coff` 下 `unsigned long` / `uintptr_t` 为 32 位）约束：

1. **全链路 64 位算术与显式边界校验**：
   - 所有物理地址、偏移与大小计算均使用 `uint64_t`，完成溢出校验后再窄化写入 32 位表长字段。
   - 提升 `ACPI_PACK_MAX_TABLES` 至 `32u`：从固件 `XSDT` 收集 `SPCR`、`APIC`（MADT）、`GTDT`、`MCFG`、`IORT`、`FACP`（FADT）以及所有 `SSDT`/`PSDT`。若表数超出 `32u`，打印明确 UEFI 警告并按确定顺序保留关键表（绝不越界写或静默截断）。
2. **`FACP` 字段边界校验与 `DSDT` 重定位**：
   - 读取 `FACP` 各字段前强制检查 `facp_len`：读 `DSDT`（偏移 40）需 `>= 44`；读 `flags`（偏移 112）需 `>= 116`；改写 `FIRMWARE_CTRL`（偏移 36）需 `>= 40`；改写 `X_FIRMWARE_CTRL`（偏移 132）需 `>= 140`；读写 `X_DSDT`（偏移 140）需 `>= 148`。
   - 优先从 `X_DSDT`（非零时）提取 `DSDT` 物理地址，否则回退 32-bit `DSDT`；校验 `dsdt_len >= 36` 后将 `DSDT` 作为独立段 `plan->dsdt` 打包在缓冲区末尾（**不加入 `XSDT` 指针列表**）。
   - 缓冲区 8 字节对齐布局：`[RSDP (64B)] [New XSDT (align8)] [XSDT 各表依次 8B 对齐] [DSDT (align8)]`。
   - 对非精简硬件固件（`!(flags & (1u << 20))`）：在 AArch64 上记录明确诊断警告并拒绝启用 AML（退化为静态表模式），避免遗留指向已回收 UEFI 内存的 `FACS` 悬空指针；对 `HW_REDUCED_ACPI` 固件，按 `facp_len` 边界将 `FIRMWARE_CTRL`/`X_FIRMWARE_CTRL` 清零。
3. **三级校验和重算与 D-cache 清理**：
   - 更新 `FACP` 内 `X_DSDT`（及 `dsdt_dst_phys <= UINT32_MAX` 时的 `DSDT`，否则清零）后，依次调用 `acpi_fix_checksum()` 重算 **`FACP` 校验和**（偏移 9）、**`New XSDT` 校验和**（偏移 9）以及 **`RSDP` 校验和**（v1 偏移 8 与 v2 扩展校验和偏移 32）。
   - 调用 `boot/uefi/arch/aarch64/cache_handoff.h` 对整段 `[dst_buf, dst_buf + align_up(total_bytes, cache_line))` 与 `boot_context` 执行 D-cache Clean to PoC。
   - `boot/uefi/arch/aarch64/acpi_early.c` 与 `shared/include/arch/aarch64/acpi.h` 已列入 `mk/components/uefi.mk` 的 `UEFI_BOOT_INPUTS`（任何新增共享头同步追加），`shared/src/acpi_parse.c` 保持忽略 `FACP`/`SSDT`/`PSDT` 的向后兼容行为。

## 6. 双架构分阶段初始化与降级策略

### 6.1 初始化状态机

| 阶段 | 前置断言与时机 | x86_64 行为 | AArch64 行为 |
| :--- | :--- | :--- | :--- |
| **Phase 0: 早期静态表** | pre-heap / pre-sched | 保留 `acpi_parse()` 解析 `MADT`/`FADT` 启动 SMP/IOAPIC；可选 `uacpi_setup_early_table_access()` | 保留 `aarch64_acpi_parse()` 解析 `SPCR`/`MADT`/`GTDT`/`MCFG`/`IORT`（仅 `BOOT_CONTEXT_HAS_ACPI && !BOOT_CONTEXT_HAS_DTB`） |
| **Phase 1: 核心与表加载** | 断言 `slab` 就绪、`clocksource_active`、`current != NULL`、`kthread` 可用 | `acpi_wq_init()` → `uacpi_initialize(0)`（进入 ACPI 模式，注册默认 OpRegion） | 检查 `acpi_rsdp != 0` 且 `uacpi_is_platform_reduced_hardware()` → `acpi_wq_init()` → `uacpi_initialize(UACPI_FLAG_NO_OSI)`（若特定 ARM64 固件依赖 `_OSI`，后续通过 `uacpi_install_interface()` 显式白名单开启） |
| **Phase 2: 命名空间加载与初始化** | PCI 根访问就绪后 | `uacpi_namespace_load()` → `uacpi_namespace_initialize()` → `uacpi_set_interrupt_model(UACPI_INTERRUPT_MODEL_IOAPIC)` | `uacpi_namespace_load()` → `uacpi_namespace_initialize()`（**禁止调用 `_PIC`**） |
| **Phase 3: 路由、电源与事件** | 中断与 UDM 就绪后 | `_PRT` 替换硬编码 PCI INTx；`_S5`/FADT Reset 接管关机重启；安装电源键固定事件并调用 `uacpi_finalize_gpe_initialization()`（`AML-4` 扩展 `MAX_GSI` 与 `IRQF_SHARED`） | `_PRT` 补全 ACPI PCIe INTx 路由；枚举 `_HID`/`_CID`/`_CRS`（`UACPI_RESOURCE_TYPE_EXTENDED_IRQ`）；关机/重启继续走 PSCI |

### 6.2 `x86_64` `MAX_GSI` 与共享 SCI 扩展

`kernel/include/intr/interrupt.h` 当前 `MAX_GSI = 24` 且 `IRQF_SHARED` 尚未实现。在 `AML-4` 中：
- 将 `MAX_GSI` 扩展至支持多 IOAPIC 实机规模（如 `64` 或动态按 MADT IOAPIC GSI 范围初始化），避免 Ryzen 9 7845HX 等物理机 GSI ≥ 24 被截断。
- 为 `irq_desc_t` 引入轻量动作链（`irq_action_t`），支持 `IRQF_SHARED` 电平触发共享中断分发，且 `unregister_irq_action(gsi, irq_handle)` 按精确 `(irq, handler, ctx)` 句柄摘除，绝不误删同线 PCI 设备中断处理程序。

### 6.3 失败降级策略

任何阶段若 uACPI 返回错误（uACPI 7.0.0 自动执行 `uacpi_state_reset()`）：
- 通过 `uacpi_status_to_string(st)` 将完整诊断写入 `klog_ring`（`/proc/dmesg` 与 `user/bugreport` 可采集）。
- `x86_64` 回退至既有 Q35 INTx 公式与 `PM1a`/`0x64` 关机重启路径；`aarch64` 回退至静态表 + PSCI 路径，保证系统可正常启动与排障。

## 7. 测试与验收策略

1. **宿主机单元测试 (`hosttests/`)**：
   - `test_uacpi_barebones.c`：验证 `UACPI_BAREBONES_MODE` 静态表枚举与校验。
   - `test_uacpi_osal_sync.c`：验证 `ksem_t` 无界计数、`timeout==0/N/0xFFFF`、IRQ-safe `ksem_up`、`acpi_wq` 预分配重入释放及 `irq_inflight` → `work_outstanding` 两阶段排空，开启 `KERNEL_LOCKDEP=1` 零告警。
   - `test_uacpi_aml_eval.c`：加载 QEMU `q35` 与 `virt` 导出的真实 `DSDT` 二进制样本，断言 `_S5`、`_PRT`、`_CRS` Extended IRQ 解析结果。
   - `test_aarch64_acpi_handoff.c`：验证 `acpi_early.c` 打包 `FACP`+`DSDT`+多 `SSDT` 的 64 位偏移重定位、`facp_len` 越界拒绝、三级校验和重算与 32 表溢出处理。
2. **双架构编译与 UEFI 门禁**：
   - `PROFILE=x86_64-clang`：`lib`、`kernel.bin`、`validate-uefi`、`check-test-catalog`、`test-host`（含 `OS01_HAS_AML=0` 降级构建）。
   - `PROFILE=aarch64-clang`：`AARCH64_PLATFORM` ∈ `{qemu-virt, rpi5, dragon-q8b}` 全部通过 `aarch64-uefi-kernel` 与 `BOOTAA64.EFI` 构建及增量重建检查。
3. **双架构 QEMU E2E (`qemutests/`) 与物理机清单**：
   - `x86_64`（`-M q35 -smp 2`）：验证命名空间加载、`_PRT` 路由、`_S5` 软关机干净退出、`uacpi_reboot()` 重启及 QMP `system_powerdown` 触发电源键事件。
   - `aarch64`（`-M virt,acpi=on` + `QEMU_EFI.fd`）：验证 `BOOTAA64.EFI` 透传 `FACP`/`DSDT`/`SSDT`、内核识别 `HW_REDUCED_ACPI`、命名空间加载与 `_PRT`/`_CRS` 解析无异常。
   - 物理机回归清单（非 CI 阻塞）：AMD Ryzen 9 7845HX 实机验证 `_OSI("Windows 2020")`、`_S5` 关机、FADT 重启与共享 SCI。
