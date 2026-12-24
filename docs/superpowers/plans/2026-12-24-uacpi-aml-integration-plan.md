# OS01 uACPI 7.0.0 分阶段（AML-1 至 AML-4）实施计划

- **文档状态**：Approved (v2 已通过独立技术评审)
- **关联规格书**：`docs/superpowers/specs/2026-12-24-uacpi-aml-integration-design.md`（Approved v2）
- **目标仓库与基线**：`https://github.com/aagu/OS01.git`（`origin/master` @ `86b005ab`）
- **上游锁定提交**：`uACPI/uACPI` @ `f685f42`（基于 `7.0.0` + 校验和表锁泄漏修复）
- **里程碑结构原则**：垂直切片（Vertical Slice）——每个里程碑独立覆盖设计细化、代码实现、宿主机/双架构构建与 QEMU 自动化验收，可独立合入 `master` 且绝不破坏双架构构建
- **Git 提交作者约定**：`user.name = aagu`，`user.email = aaguisme@gmail.com`；每里程碑按逻辑拆分提交，无未提交临时文件或密钥
- **建议落盘路径**：`docs/superpowers/plans/2026-12-24-uacpi-aml-integration-plan.md`

## 总体里程碑路线图

| 里程碑 | 垂直交付目标 | 核心新增/修改范围 | 自动化验收门禁 |
| :--- | :--- | :--- | :--- |
| **AML-1** | Submodule 引入 + 双架构 `UACPI_BAREBONES_MODE` 静态表闭环 + 宿主机测试框架 | `.gitmodules`, `thirdpart/uacpi.manifest`, `mk/components/uacpi.mk`, `config/uacpi/`, `kernel/acpi/` (4 回调), `hosttests/` | 双架构 `OS01_HAS_AML={0,1}` 编译 + UEFI + `test_uacpi_barebones` |
| **AML-2** | 完整 OSL（`ksem_t`/`ksleep_ms`/`acpi_wq` + `irq_inflight`/单宿主 IRQ/PCI RMW）+ `x86_64` 命名空间、`_PRT` 与 `_S5`/FADT Reset（AArch64 保持 Barebones） | `kernel/sync/semaphore.c`, `kernel/time/sleep.c`, `kernel/acpi/{uacpi_osal,acpi_wq,acpi_core,acpi_prt,acpi_power}.c`, `kernel/arch/x86_64/{acpi,bus/pci,intr/syscall_frame}.c` | `KERNEL_LOCKDEP=1` `kernel.bin`/`disk.img`/`test-host` + `test_uacpi_osal_sync` + `test_uacpi_aml_eval` + QEMU `x86_64` `q35` SMP=2 E2E |
| **AML-3** | AArch64 UEFI 原地升级透传 `FACP`/`DSDT`/`SSDT` + `HW_REDUCED_ACPI` 命名空间、`_PRT` 与 `_CRS` | `boot/uefi/arch/aarch64/acpi_early.c`, `kernel/arch/aarch64/{acpi/acpi_arch.c,bus/pci.c,platform/dtb.c}`, `kernel/acpi/acpi_crs.c`, `hosttests/cases/test_aarch64_acpi_handoff.c` | `PROFILE=x86_64-clang test-host` + `BOOTAA64.EFI` 3 平台构建（含 `OS01_HAS_AML=0`）与增量重建 + QEMU `aarch64` `-M virt,acpi=on` E2E |
| **AML-4** | `x86_64` `MAX_GSI=64` 扩容与 `IRQF_SHARED` + SCI / 电源键固定事件 / GPE 终态 + 物理机回归清单 | `kernel/include/intr/interrupt.h`, `kernel/intr/irq.c`, `kernel/acpi/acpi_events.c`, `hosttests/cases/test_irq_capacity.c`, `docs/driver/acpi-aml-hw-regression.md` | `KERNEL_LOCKDEP=1` `kernel.bin`/`disk.img`/`test-host` + `test_irq_capacity` + QEMU `q35` QMP `system_powerdown` E2E + Ryzen 9 7845HX 实机检查单 |

---

## AML-1：子模块引入 + 双架构 `UACPI_BAREBONES_MODE` 静态表接入与 `hosttests` 闭环

### 1.1 目标与边界
建立零补丁的 `thirdpart/uacpi` 集成骨架、按架构独立的 `OS01_UACPI_BAREBONES` 开关、双架构降级开关 `OS01_HAS_AML`（含 `0` 降级路径）与 `UACPI_BAREBONES_MODE` 最小 4 回调 OSL，在宿主机与双架构内核中完成静态表读取闭环，**暂不引入调度器/信号量/AML 解释器执行**。

### 1.2 文件级实施任务

1. **Submodule 与 Manifest 锁定**
   - 修改 `.gitmodules`：添加 `thirdpart/uacpi`（`url = https://github.com/uACPI/uACPI.git`，`shallow = true`）。
   - 新增 `thirdpart/uacpi.manifest`：严格遵循 `thirdpart/posix-uefi.manifest` 的 Make 可解析格式，定义 `UACPI_SOURCE := thirdpart/uacpi` 与 `UACPI_REVISION := <full-40-char-sha-of-f685f42>`。
   - 新增 `mk/components/uacpi.mk`（并在 `Makefile` / `kernel/Makefile` 引入）：
     - 构建前校验 `thirdpart/uacpi/source/uacpi.c` 存在、`HEAD == UACPI_REVISION` 且 `git status --porcelain` 为空。
     - 仅收录 `thirdpart/uacpi/source/*.c`（排除 `tests/` 与构建脚本）。
     - 暴露 `OS01_HAS_AML ?= 1` 与**按架构派生的 `OS01_UACPI_BAREBONES`**（AML-1 阶段双架构默认 `1`；AML-2 切为 `$(if $(filter aarch64%,$(TARGET_TRIPLE)),1,0)`；AML-3 切为双架构 `0`）。
     - 对 `kernel/acpi/*.c` 与 `kernel/arch/*/acpi/*.c` 保持 `-Wframe-larger-than=512`；对 `thirdpart/uacpi/source/*.c` 实测 `-Wframe-larger-than=512`，仅对超限翻译单元按 `.o` 局部放宽至 `-Wframe-larger-than=2048`。
2. **配置头与降级 Stub**
   - 新增 `config/uacpi/uacpi_config.h`：配置 `UACPI_DEFAULT_LOG_LEVEL`、`UACPI_STATIC_TABLE_ARRAY_LEN`（`16`），在 `OS01_UACPI_BAREBONES=1` 时定义 `UACPI_BAREBONES_MODE`；默认不启用 `UACPI_NATIVE_MMIO` 和 `UACPI_SIZED_FREES`。
   - 新增 `kernel/include/acpi/acpi_core.h`：声明 `acpi_aml_init_early()` / `acpi_aml_init_full()` / `acpi_aml_available()`，并在 `!OS01_HAS_AML` 时提供静态内联 no-op / `-ENOTSUP` stub。
3. **最小 4 回调 OSL 与早/晚期统一独立 VA 映射器**
   - 新增 `kernel/acpi/uacpi_osal.c`：实现 `uacpi_kernel_get_rsdp`、`uacpi_kernel_map`、`uacpi_kernel_unmap`、`uacpi_kernel_log`；其余 39 个回调预留并包裹在 `#ifndef UACPI_BAREBONES_MODE` 内。
   - 新增 `kernel/arch/x86_64/acpi/acpi_arch.c` 与 `kernel/arch/aarch64/acpi/acpi_arch.c`：
     - 保留独立于 HHDM 的动态 4 KiB 映射窗口 `ACPI_IOVA_BASE..ACPI_IOVA_END`（64 MiB），采用**静态 `.bss` 位图与槽位元数据**（零动态堆分配，使 `map`/`unmap` 在早期 pre-slab/pre-scheduler 与 post-init 阶段均可无差异安全运行）。
     - `acpi_va_lock` 明确定义为 **IRQ-save `spinlock_T`**（通过 `spin_init` 注册 `LOCKDEP_KIND_SPIN`，绝不使用 `ksem_t`/mutex），确保不依赖调度器且严禁在映射路径睡眠。
     - `acpi_os_map()` 严格执行非对齐地址向下取整（`off = phys & (PAGE_SIZE - 1)`）、长度加偏移向上取整与 `SIZE_MAX` 溢出校验，失败返回 `UACPI_MAP_FAILED` (`(void*)-1`)，绝不拆分或修改 HHDM 2 MiB 大页 PTE。
     - `acpi_os_unmap()` 对 `NULL` / `UACPI_MAP_FAILED` / `len == 0` 立即 no-op，使用相同对齐校验解除独立 VA 槽位映射并失效 TLB，绝不触碰 HHDM 或其他并发调用者的独立槽位。
4. **宿主机测试 (`hosttests/`)**
   - 新增 `hosttests/cases/test_uacpi_barebones.c` 并注册到 `hosttests/mk/drivers.mk` 与测试目录检查清单：
     - 使用内存模拟表镜像（合成 RSDP + XSDT + MADT + FADT）验证 `uacpi_setup_early_table_access()`、`uacpi_table_find_by_signature()`、异常校验和拒绝与 `unmap(NULL | UACPI_MAP_FAILED)` 边界行为。

### 1.3 自动化验收门禁
```bash
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_HAS_AML=1 lib kernel.bin validate-uefi
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_HAS_AML=0 kernel.bin
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p OS01_HAS_AML=1 aarch64-uefi-kernel build/aarch64-clang/uefi/BOOTAA64.EFI
done
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=rpi5 OS01_HAS_AML=0 aarch64-uefi-kernel
```
- 验收标准：全部命令退出码 `0`；`test_uacpi_barebones` 通过；`kernel/acpi/*.c` 零 `-Wframe-larger-than=512` 警告。

### 1.4 推荐提交拆分
1. `build(uacpi): add thirdpart/uacpi submodule, manifest, and per-arch OS01_HAS_AML wiring`
2. `kernel(acpi): add barebones uACPI 7.0.0 OSL, static-metadata VA mapper, and hosttests`

---

## AML-2：完整 OSL（同步/工作队列/`irq_inflight`/PCI RMW）+ `x86_64` 命名空间、`_PRT` 与 `_S5`/FADT Reset

### 2.1 目标与边界
在 `mk/components/uacpi.mk` 将 `OS01_UACPI_BAREBONES` 设为按架构默认（`x86_64` 为 `0`，`aarch64` 保持 `1` 直至 AML-3），补齐 OS01 通用同步/睡眠/延迟工作与 PCI 8/16-bit 原语，在 `x86_64` 运行完整 uACPI 7.0.0 命名空间、`_PRT` 路由与 `_S5`/FADT 重启，并通过 `KERNEL_LOCKDEP=1` 内核构建及 QEMU `q35` SMP=2 E2E 验收。

### 2.2 文件级实施任务

1. **通用内核原语补齐**
   - 新增 `kernel/include/sync/semaphore.h` & `kernel/sync/semaphore.c`：
     - 实现 `ksem_t`（`spinlock_T lock`、`uint64_t count`、`wait_queue_t wq`），通过 `spin_init` / `wait_queue_init` 注册共享 `LOCKDEP_KIND_SPIN` 锁类。
     - `ksem_up()` 使用 `spin_lock_irqsave` + 饱和自增 + `wait_queue_wake_one()`（绝对不睡眠、IRQ-safe）。
     - `ksem_down_timeout(sem, timeout_ms)` 实现 `timeout_ms == 0` 原子快路径、`1..0xFFFE` 毫秒定时器等待、`0xFFFF` 无限等待；**在调用 `schedule()` 前必须释放 `sem->lock`**，唤醒后调用 `wait_queue_disarm_wq()` 再复检。
   - 新增 `kernel/include/time/sleep.h` & `kernel/time/sleep.c`：实现基于定时器唤醒的通用 `ksleep_ms(uint64_t ms)`（调度器启动前退化为 `mdelay()`）。
   - 新增 `kernel/bus/pci/pci_cfg_rw.c`：基于 `pci_config_read32`/`write32` 封装 8/16-bit RMW 读写，严格执行按宽度边界与对齐校验（`x86_64` 传统端口 `segment==0`：`<=255` / `<=254 && (off&1)==0` / `<=252 && (off&3)==0`；越界或 `segment!=0` 返回 `UACPI_STATUS_UNIMPLEMENTED`）。
2. **ACPI 延迟工作队列、`irq_inflight` 包装与完整 43 回调 OSL**
   - 新增 `kernel/acpi/acpi_wq.c`：
     - 基于 `kernel_thread_on_cpu()` 启动 `gpe_worker`（绑定 CPU0）与 `notify_worker`（任意 CPU）。
     - 预分配 `acpi_work_item_t`；`schedule_work` 零分配且在锁内递增 `work_outstanding` 后入队；工作线程在锁内复制 `fn`/`ctx` 并置 `queued=false` 后解锁调用，**仅在 `fn(ctx)` 返回后递减 `work_outstanding`**。
     - `wait_for_work_completion()` 严格遵守两阶段排空 + 防丢唤醒顺序（`wait_queue_arm` 后复检原子计数）：先等 `irq_inflight == 0`，再等 `work_outstanding == 0`。
   - 补全 `kernel/acpi/uacpi_osal.c` 全部 43 个回调（位于 `#ifndef UACPI_BAREBONES_MODE`）：
     - **`install_interrupt_handler` / `uninstall_interrupt_handler` 提前在本阶段接入 `irq_inflight` 原子计数**：为 OSAL ISR 包装入口递增、出口递减并唤醒 `irq_drain_wq`；AML-2 阶段先按单宿主（single-owner）注册并在 GSI 冲突时返回错误、卸载时校验精确 `irq_handle`（AML-4 原地升级为 `IRQF_SHARED` 动作链），确保 AML-2 的 `wait_for_work_completion()` 100% 满足 uACPI 7.0.0 两阶段排空契约。
     - `disable_interrupts`/`restore_interrupts` 直接走 `arch_local_irq_save`/`restore`（不耦合 `preempt_disable`）。
     - `free(NULL)`、`free_work_item(NULL)`、`free_semaphore(NULL)`、`free_spinlock(NULL)` 全部为 no-op。
     - 遵守 `acpi_va_lock` 锁序约束：绝不在持有 `acpi_wq->lock` 或 uACPI spinlock 时调用 `uacpi_kernel_map`/`unmap`。
3. **`x86_64` 初始化、`_PRT` 路由与 `_S5`/FADT Reset**
   - 新增 `kernel/acpi/acpi_core.c`：Phase 1 入口断言 `current != NULL` 且 `clocksource_active`，顺序执行 `acpi_wq_init()` → `uacpi_initialize(0)` → `uacpi_namespace_load()` → `uacpi_namespace_initialize()` → `uacpi_set_interrupt_model(UACPI_INTERRUPT_MODEL_IOAPIC)`；失败时记录 `uacpi_status_to_string()` 到 `klog_ring` 并安全降级。
   - 新增 `kernel/acpi/acpi_prt.c` 并接入 `kernel/arch/x86_64/bus/pci.c`：通过 `uacpi_get_pci_routing_table()` 解析 PCI INTx GSI（含静态 GSI 与 PCI Link Device `_CRS`），失败时回退既有 Q35 公式。
   - 新增 `kernel/acpi/acpi_power.c` 并接入 `kernel/arch/x86_64/intr/syscall_frame.c`：关机优先调用 `uacpi_enter_sleep_state_simple(UACPI_SLEEP_STATE_S5)`，重启优先调用 `uacpi_reboot()`，失败时保留 `PM1a`/`0x64` 兜底。
4. **宿主机测试与 QEMU `x86_64` E2E**
   - 新增 `hosttests/cases/test_uacpi_osal_sync.c`（覆测 `ksem_t` 无界计数、超时、`LOCKDEP`、`acpi_wq` 重入释放及 `irq_inflight` → `work_outstanding` 链式排空）与 `hosttests/cases/test_uacpi_aml_eval.c`（内嵌 QEMU `q35` 导出的精简 DSDT 样本，断言 `_S5` 与 `_PRT` 解析正确）。
   - 新增 `qemutests/x86_64_acpi_e2e.py`（包含 `@os01-test` 元数据并注册至 `config/test-scenarios.json`）：以 `-M q35 -smp 2 -display none -serial stdio` 启动 OS01，验证串口日志包含 uACPI 命名空间初始化完成与 `_PRT` 命中，触发软关机断言 QEMU 以退出码 `0` 干净退出，并验证重启路径。

### 2.3 自动化验收门禁
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 lib kernel.bin validate-uefi disk.img
python3 qemutests/x86_64_acpi_e2e.py --image build/x86_64-clang/image/disk.img
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
done
```
- 验收标准：全部 `test-host` 与 `KERNEL_LOCKDEP=1` 内核编译/运行零锁序告警；QEMU `q35` SMP=2 E2E 关机/重启/路由全绿；`aarch64-clang` 3 平台（保持 Barebones）构建零回归。

### 2.4 推荐提交拆分
1. `kernel(sync,time): add IRQ-safe counting semaphore ksem_t and ksleep_ms with lockdep`
2. `kernel(acpi): complete uACPI 7.0.0 OSL, CPU0-pinned acpi_wq with irq_inflight drain, and PCI 8/16-bit RMW`
3. `arch(x86_64): wire uACPI namespace init, _PRT routing, _S5 poweroff, and FADT reset`
4. `test(acpi): add hosttests for OSL/AML eval and QEMU x86_64 q35 E2E gate`

---

## AML-3：AArch64 UEFI 原地升级透传 `FACP`/`DSDT`/`SSDT` + `HW_REDUCED_ACPI` 接入

### 3.1 目标与边界
原地升级 `boot/uefi/arch/aarch64/acpi_early.c` 打通完整 ACPI 表交接链路，将 `aarch64-clang` 的 `OS01_UACPI_BAREBONES` 切为 `0` 并启用 `-DUACPI_REDUCED_HARDWARE`，在 AArch64 上加载命名空间、解析 PCIe `_PRT` 与 `_CRS` Extended IRQ/MMIO，同时保持 `rpi5`（DTB 模式）、`dragon-q8b` 与 `OS01_HAS_AML=0` 零回归。

### 3.2 文件级实施任务

1. **AArch64 UEFI `acpi_early.c` 原地升级与宿主机可测解耦**
   - 原地升级现有 `boot/uefi/arch/aarch64/acpi_early.c`：保留原有 5 张表（`SPCR`/`APIC`/`GTDT`/`MCFG`/`IORT`），将 `ACPI_PACK_MAX_TABLES` 从 `5u` 提升至 `32u`，新增收集 `FACP` 及全部 `SSDT`/`PSDT`（超过 32 张时打印明确 UEFI 警告并确定性保留核心表）。
   - 将 `total_bytes`、`cursor` 及全部地址/偏移计算从 `uint32_t` / `(__UINTPTR_TYPE__)` 升级为 **`uint64_t`**，杜绝 `posix-uefi` LLP64（32 位 `uintptr_t`）截断风险。
   - 对 `FACP` 执行逐字段 `facp_len` 边界校验（`>=40`, `>=44`, `>=116`, `>=140`, `>=148`），提取 `X_DSDT`/`DSDT` 打包到缓冲区末尾（8 字节对齐，不加入 `XSDT`）；若 `HW_REDUCED_ACPI` 置位则清零 `FIRMWARE_CTRL`/`X_FIRMWARE_CTRL`，若未置位则打印诊断警告并标记不启用 AML。
   - 重写 `FACP.X_DSDT`（及适当时 `FACP.DSDT`），依次重算 **`FACP`、`New XSDT`、`RSDP`（v1+v2）三级校验和**。
   - **宿主机测试解耦**：将纯表规划/重定位/校验和核心逻辑保持无 `cache_handoff.h` 依赖（D-cache Clean to PoC 保留在 `boot/uefi/arch/aarch64/boot.c` 调用点或 `#ifndef OS01_HOST_TEST` 封装内），并在 `hosttests/Makefile` 编译 `test_aarch64_acpi_handoff.c` 时仿照现有 `test_aarch64_uefi_rp1_pci.c` 传入 `-DAARCH64_BOOT_BLOCK_BASE=0x40000000`，解决 `loader.h` `_Static_assert` 依赖。
   - 确认 `mk/components/uefi.mk` 的 `UEFI_BOOT_INPUTS` 覆盖所有触及的共享头。
2. **AArch64 内核 `HW_REDUCED_ACPI` 与 `_PRT`/`_CRS` 接入**
   - 在 `mk/components/uacpi.mk` 中将 `aarch64-clang` 的 `OS01_UACPI_BAREBONES` 切为 `0`，并启用 `-DUACPI_REDUCED_HARDWARE`（裁剪 legacy PM1/GPE 代码）。
   - 完善 `kernel/arch/aarch64/acpi/acpi_arch.c`：端口 I/O 回调返回 `UACPI_STATUS_UNIMPLEMENTED`；`acpi_os_map` 使用 Device-nGnRnE 映射 MMIO 区间、Normal WB 映射只读表；PCI 读写对接现有 ECAM。
   - 在 `kernel/acpi/acpi_core.c` 的 AArch64 分支：仅当 `BOOT_CONTEXT_HAS_ACPI && !BOOT_CONTEXT_HAS_DTB` 且 `uacpi_is_platform_reduced_hardware()` 为真时，调用 `uacpi_initialize(UACPI_FLAG_NO_OSI)` → `uacpi_namespace_load()` → `uacpi_namespace_initialize()`（**绝不调用 `_PIC`**）；保留 PSCI 关机与重启路径。
   - 接入 `kernel/arch/aarch64/bus/pci.c`：当 `!r->has_int_map` 时调用通用 `acpi_prt_route_gsi()` 解析 `_PRT`（替换现有 `-ENOTSUP`）。
   - 新增 `kernel/acpi/acpi_crs.c`：解析 `_HID`/`_CID`/`_CRS` 中的 `UACPI_RESOURCE_TYPE_EXTENDED_IRQ` 与 MMIO 资源，提供查询接口供后续 UDM 驱动消费。
3. **宿主机测试与 QEMU `aarch64` E2E**
   - 新增 `hosttests/cases/test_aarch64_acpi_handoff.c`（在 `PROFILE=x86_64-clang test-host` 下编译运行，遵循 `mk/components/test-host.mk` 的 `x86-qemu` 能力约束）：验证 `acpi_early.c` 打包 `FACP`+`DSDT`+多 `SSDT`、非法 `facp_len` 拒绝、`!HW_REDUCED_ACPI` 降级、三级校验和与 32 表溢出警告。
   - 扩展 `test_uacpi_aml_eval.c`：加入 QEMU `aarch64` `-M virt,acpi=on` 导出的 DSDT 样本，验证 `_PRT` 与 `_CRS` Extended IRQ 解析。
   - 新增 `qemutests/aarch64_acpi_e2e.py`（含 `@os01-test` 元数据并注册至 `config/test-scenarios.json`）：显式传 `-M virt,acpi=on,gic-version=3`（覆盖 `aarch64_systest.py` 的 `acpi=off`）、离线 64 MiB `QEMU_EFI.fd`、`-global virtio-mmio.force-legacy=false`、`snapshot=on` 与 `-smp 2`，验证 `BOOTAA64.EFI` 透传成功、内核识别 `HW_REDUCED_ACPI`、命名空间加载与 `_PRT`/`_CRS` 日志正常、无同步异常。

### 3.3 自动化验收门禁
```bash
# 宿主机测试统一在 x86_64-clang profile 下执行（test-host 依赖 x86-qemu capability）
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p OS01_HAS_AML=1 aarch64-uefi-kernel build/aarch64-clang/uefi/BOOTAA64.EFI
done
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt OS01_HAS_AML=0 aarch64-uefi-kernel
# 验证增量构建敏感度
touch boot/uefi/arch/aarch64/acpi_early.c
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt build/aarch64-clang/uefi/BOOTAA64.EFI
# QEMU AArch64 ACPI E2E + 既有 systest 回归
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 aarch64-uefi
python3 qemutests/aarch64_acpi_e2e.py --image build/aarch64-clang/image/aarch64-uefi.img --firmware build/aarch64-clang/firmware/QEMU_EFI.fd
python3 qemutests/aarch64_systest.py --image build/aarch64-clang/image/aarch64-uefi.img --firmware build/aarch64-clang/firmware/QEMU_EFI.fd
```
- 验收标准：3 平台内核与 `BOOTAA64.EFI`（含 `OS01_HAS_AML=0`）全绿；`touch acpi_early.c` 触发重编；`test_aarch64_acpi_handoff`、QEMU `aarch64` ACPI E2E 与既有 `aarch64_systest.py` 全通过。

### 3.4 推荐提交拆分
1. `boot(aarch64-uefi): upgrade acpi_early.c to relocate FACP, DSDT, and SSDTs with LLP64-safe checks`
2. `arch(aarch64): enable uACPI HW_REDUCED_ACPI, _PRT PCIe routing, and _CRS Extended IRQ parsing`
3. `test(aarch64-acpi): add handoff hosttests and QEMU virt ACPI E2E gate`

---

## AML-4：`x86_64` `MAX_GSI=64` 与共享 SCI / GPE / 电源键事件及实机回归清单

### 4.1 目标与边界
解除 `x86_64` `MAX_GSI = 24` 与单宿主中断限制，升级 AML-2 的单宿主 `install_interrupt_handler` 为 `IRQF_SHARED` 动作链 + MADT ISO 极性/触发模式，打通固定电源键事件与 GPE 最终使能，预留 EC OpRegion 扩展钩子，并交付面向 AMD Ryzen 9 7845HX 实机的可重复回归检查单。

### 4.2 文件级实施任务

1. **`x86_64` GSI 扩容与 `IRQF_SHARED` 动作链**
   - 修改 `kernel/include/intr/interrupt.h`、`kernel/intr/irq.c` 及 `kernel/arch/x86_64/intr/`：
     - 将 `MAX_GSI` 从 `24` 扩容至 `64`（同步检查 `NR_IQRS` 与 `irq_table[NR_IQRS]`，按 MADT IOAPIC GSI 范围初始化），消除物理机 GSI ≥ 24 截断。
     - 为 `irq_desc_t` 引入轻量 `irq_action_t` 链表支持 `IRQF_SHARED` 电平触发共享分发；`unregister_irq_action(gsi, irq_handle)` 按精确 `(irq, handler, ctx)` 句柄卸载，不误删同线共享中断。
   - 更新 `hosttests/cases/test_irq_capacity.c`（适配 `MAX_GSI = 64` 并补充 `IRQF_SHARED` 精确摘除用例）。
   - 在 `uacpi_osal.c` 的 `install_interrupt_handler` 中结合 MADT ISO 覆盖极性与触发模式，升级为 `IRQF_SHARED | IRQF_TRIGGER_LEVEL` 注册 SCI（复用 AML-2 的 `irq_inflight` 原子计数）。
2. **固定电源键事件、GPE 终态与 EC 扩展点**
   - 新增 `kernel/acpi/acpi_events.c`：
     - 安装 `UACPI_FIXED_EVENT_POWER_BUTTON` 回调，触发后通过 `acpi_wq` 延迟投递至优雅关机流程（**绝不在硬中断回调内直接执行 `_S5` AML**）。
     - 调用 `uacpi_finalize_gpe_initialization()` 使能所有具备 AML 处理函数的非唤醒 GPE。
     - 预留 `acpi_ec_register_hook()` 扩展点及 `_OSI` 策略配置（`x86_64` 默认保留 uACPI 内置 Windows `_OSI` 兼容链以适配 Ryzen 9 7845HX 固件）。
3. **自动化测试与实机回归文档**
   - 扩展 `qemutests/x86_64_acpi_e2e.py`：通过 QMP 发送 `system_powerdown` 模拟按电源键，断言 SCI 中断计数递增、电源键回调在 `acpi_wq` 线程中触发并完成 `_S5` 软关机使 QEMU 干净退出。
   - 新增 `docs/driver/acpi-aml-hw-regression.md`：记录 AMD Ryzen 9 7845HX 物理机回归步骤（通过 `scp`/`ospkg` 热更新内核、检查 `/proc/dmesg` 中 uACPI 命名空间加载耗时与 `_PRT` 映射、验证 SCI 共享中断无风暴、`poweroff` 与 `reboot` 实机行为、采集 `user/bugreport` 日志）。

### 4.3 自动化验收门禁
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang KERNEL_LOCKDEP=1 lib kernel.bin validate-uefi disk.img
python3 qemutests/x86_64_acpi_e2e.py --image build/x86_64-clang/image/disk.img --test-power-button
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
done
```
- 验收标准：`test_irq_capacity` 与全量 `test-host` 通过；`KERNEL_LOCKDEP=1` 内核运行 QMP `system_powerdown` 触发 SCI → `acpi_wq` → `_S5` 退出码 `0` 且零锁序告警；双架构构建全绿。

### 4.4 推荐提交拆分
1. `arch(x86_64): expand MAX_GSI to 64 and add IRQF_SHARED action list with capacity hosttests`
2. `kernel(acpi): wire shared SCI handler, power button fixed event, and GPE finalization`
3. `test(acpi): add QMP power-button E2E and Ryzen 7845HX hardware regression checklist`

## 跨里程碑风险与回滚保障

- **第三方栈帧超限**：若 `thirdpart/uacpi/source/*.c` 中个别文件触发 `-Wframe-larger-than=512`，仅在 `mk/components/uacpi.mk` 对对应 `.o` 局部放宽，保持 OS01 自研代码严格门禁。
- **单开关快速回滚**：任何里程碑出现实机兼容异常，均可通过 `OS01_HAS_AML=0` 编译退回既有静态表路径，或在运行时触发 uACPI 失败降级逻辑，不阻断主线开发与日常物理机调试。
- **物理机扩展项**：若 Ryzen 9 7845HX 的 AML 在 `AML-2`/`AML-4` 实机验证中访问 `offset >= 0x100` 的 PCIe 扩展配置空间，后续可单独追加 `AML-5` 补齐 `x86_64` `MCFG` ECAM 与 `PNP0C09` EC 驱动，不影响前四个里程碑闭环。
