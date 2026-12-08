# 跨架构 PCI MSI / MSI-X 核心与 QEMU 验证 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal** 在 OS01 中落地统一的架构中立 PCI MSI / MSI-X 中断核心（`kernel/bus/pci/msi.c`），补齐 `x86_64`（LAPIC 扩展向量池）与 `aarch64`（QEMU `virt` GICv2m）双架构后端，并在 `hosttests` 与双架构 QEMU（`qemu-xhci`）下完成 MSI-X、Mask/Unmask、MSI 真实硬件中断递送与拆除回归验证（不包含任何 `x86_64` 或 `aarch64` 真机验证）。

**Architecture** 通过 `struct pci_msi_domain_ops`（`kernel/include/arch/pci_msi.h`）隔离 PCI 配置空间/MSI-X 表编程与架构中断控制器；`struct pci_msi_msg { uint64_t address; uint32_t data; }` 统一承载 64 位门铃地址与 32 位向量/INTID 数据；`x86_64` 复用 `irq_route.c` 的 `0x42..0x7f` 位图与 `x86_pci_map_mmio()`，并通过独立 `x86_msi_dispatch()` 保障已分配槽位必发 `lapic_eoi()`；`aarch64` 复用 `aarch64_pcie_prepare()` 映射的 GICv2m，新增 SPI 位图分配器并调用 5 参 `gic_irq_config_cpu()` 与 `gic_spi_set_edge()`；既有 `x86_fixed_msix_*` 与 `pci_msix_*` 保持兼容，跨 TU 弱符号桩保障既有宿主测试零破坏。

**Tech Stack** OS01 PCI 总线核心（`kernel/bus/pci/`）、`x86_64` LAPIC / IDT 向量路由、`aarch64` GICv2 + GICv2m、宿主 C 单元测试（`hosttests`）、静态审计（`x86_64-clang` `test-static` 含 `header-object-audit`、`aarch64-clang` `test-aarch64-audit` 含 512 B 栈帧与中断派发审计）、双架构 QEMU E2E（`qemu-system-x86_64 -M q35` 与 `qemu-system-aarch64 -M virt,gic-version=2`，测试设备 `qemu-xhci`）。

**Spec** [2026-12-08-cross-arch-msi-msix-design.md](../specs/2026-12-08-cross-arch-msi-msix-design.md)

## 全局约束

- **严格限定范围（无真机验证）**：仅覆盖 MSI/MSI-X 核心、`x86_64` LAPIC、`aarch64` GICv2m、宿主单元测试与双架构 QEMU E2E；不包含任何 `x86_64` / `aarch64` 真机测试、GICv3 ITS、ACPI `IORT` 或 RPi 5 BCM2712 MIP 迁移（仅对 `rpi5` / `dragon-q8b` 执行纯编译回归检查）。
- **ABI 与既有接口零回归**：不修改 `struct boot_context` 与用户态 UAPI；保留 `x86_fixed_msix_*`（向量 `0x39`）与 `pci_msix_prepare()` / `pci_msix_unmask()` / `pci_msix_enable()` 原签名与行为，确保 `e1000.c`、`test_e1000_instances`、`test_pci_backend_irq`、`test_irq_capacity`、`test_aarch64_pcie_ecam` 全部通过。
- **头文件纯净度与栈帧红线**：`kernel/include/bus/pci/msi.h` 使用前置声明 `struct pt_regs; typedef struct pt_regs pt_regs_t;`（不引入 `<arch/regs.h>`）；Capability 遍历统一使用 `uint64_t visited[4]`（32 B）；须通过 `make PROFILE=x86_64-clang test-static`（含 `header-object-audit` 与 `driver_model_boundary_audit`，禁止使用 `pci_find_device`）及 `make PROFILE=aarch64-clang test-aarch64-audit`（含 512 B 栈帧审计）。
- **跨 TU 弱符号与宿主锁隔离**：`platform.c` 为 `pci_free_irq_vectors()` / `arch_pci_msi_domain()` 提供 `__attribute__((weak))` 默认桩，`irq_hooks.c` 为 `x86_msi_dispatch()` 提供弱桩；`irq_route.c` 与 `gicv2m_msi.c` 中的自旋锁在 `#ifdef OS01_HOST_TEST` 下封装为空操作，避免宿主测试执行特权指令崩溃。
- **寄存器编程与 EOI 安全性**：`Message Control` 统一以 `uint16_t ctrl = (uint16_t)(dword >> 16)` 解析；写 `PCI_COMMAND (0x04)` 统一清零高 16 位（`cmd & 0xFFFFU`）；MSI-X 表写入后须 MMIO 读回冲刷 posted write；`x86_msi_dispatch()` 对所有 `slot->allocated == true` 向量（无论 `handler` 是否为空）均返回 `true` 并执行 `lapic_eoi()`。
- **子 Make 透传与构建目录隔离**：`OS01_PCI_MSI_SELFTEST` 必须加入 `mk/project.mk` 的 `OS01_SUBMAKE_ALLOWED` 白名单，防止被 `env -i` 丢弃；启用 `OS01_PCI_MSI_SELFTEST=1` 构建测试内核/镜像时使用独立 `BUILD_DIR` / `AARCH64_BUILD_ROOT`（路径不得含 `=` 字符，必要时传 `TMPDIR=/tmp`），不污染默认产品构建产物。

## 重点反例

| 反例 | 可观察结果 | 用例归属 |
| --- | --- | --- |
| Capability 链含环路、未 4B 对齐偏移或超过 48 步 | `pci_msi_cap_info()` / `pci_alloc_irq_vectors()` 返回 `-ELOOP` 或 `-EINVAL`，不死循环、不越界读 | Task 2 |
| 32-bit MSI 设备收到 `> 4 GiB` 门铃地址或 `mmc > 5` 或 `Mask Bits` 越 `config_limit` | 拒绝分配并原子回滚（`-EOVERFLOW` / `-EINVAL`），`pdev->msi.mode` 保持 `PCI_IRQ_MODE_NONE` | Task 2 |
| 无 PVM 多向量 MSI 在未绑定任何 handler 时调用 `pci_alloc_irq_vectors()` | `MSI Enable` 保持 `0`，直至首个 `pci_irq_request()` 后才置位 `1`；最后一个 `pci_irq_free()` 后清回 `0` | Task 2 |
| MSI-X Table BAR 非 MMIO、尺寸不足或 `tbl_off + hw_max * 16` 溢出 | 返回 `-EINVAL`/`-ERANGE`，不调用 `map_msix_table()`，状态保持干净 | Task 2 |
| `pci_alloc_irq_vectors()` 中途失败（如 `alloc_vectors()` 返回 `-ENOSPC`） | 已映射表解除、已分配内存释放、MSI/MSI-X Enable 保持 `0`，支持再次调用 | Task 2 |
| `x86_64` 已分配 MSI 槽位在 `handler == NULL` 时收到边沿中断（解绑瞬间或无 PVM 窗口） | `x86_msi_dispatch()` 返回 `true` 并执行 `lapic_eoi()`，不落入 `unmapped vector` 漏发 EOI | Task 3 |
| `x86_64` IOAPIC `x86_irq_route_prepare()` 与 `x86_ext_vector_alloc()` 交替分配与释放 | 共享 `s_ext_vector_bitmap` 零撞号；多向量 MSI 严格满足 `(vec & (count - 1)) == 0` 连续对齐 | Task 3 |
| `aarch64` GICv2m 范围超过 `dev->nr_intids` 或其中某 SPI 已被 DTB 静态注册 | 上界截断至 `min(base+num, dev->nr_intids, 1020)`，跳过 `gic_get_handler() != NULL` 的 SPI，多向量仍满足 2 的幂对齐 | Task 4 |
| QEMU E2E 探针执行后 `xhci_pci_driver` 接管同一 `qemu-xhci` | 探针严格执行 `RS=0 → HCH=1 → HCRST=1 → HCRST=0 && CNR=0 → 清 BUS_MASTER`，后续 `xhci_probe()` 正常挂载无 `DEVICE_UNSAFE` | Task 5 |

## Task 1 . 定义统一 MSI / MSI-X 头文件、后端抽象与弱符号默认桩

**文件** 新增 `kernel/include/bus/pci/msi.h`、`kernel/include/arch/pci_msi.h`；修改 `kernel/include/bus/pci/pci.h`、`kernel/bus/pci/platform.c`。

**接口**
- `kernel/include/bus/pci/msi.h`：前置声明 `struct pci_device; struct pt_regs; typedef struct pt_regs pt_regs_t;`，定义 `enum pci_irq_mode`、`PCI_IRQ_FLAG_{MSI,MSIX,INTX}`、`PCI_MSI_MAX_VECTORS_PER_DEV (32U)`、`struct pci_msi_msg`、`pci_irq_handler_fn`、`struct pci_msi_vector`、`struct pci_msi_state`，声明全部公共 API（`pci_msi_cap_info`、`pci_alloc_irq_vectors`、`pci_irq_request`、`pci_irq_free`、`pci_free_irq_vectors`、`pci_irq_mask`、`pci_irq_unmask`、`pci_irq_vector_info`）。
- `kernel/include/arch/pci_msi.h`：定义 `struct pci_msi_domain_ops`（`supported`、`alloc_vectors`、`free_vectors`、`bind_handler`、`unbind_handler`、`map_msix_table`、`unmap_msix_table`）及 `arch_pci_msi_domain(const struct pci_device *pdev)`。
- `kernel/include/bus/pci/pci.h`：引入 `<bus/pci/msi.h>`，在 `struct pci_device` 中追加 `struct pci_msi_state msi;`。
- `kernel/bus/pci/platform.c`：新增 `__attribute__((weak)) const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)`（返回 `NULL`）与 `__attribute__((weak)) void pci_free_irq_vectors(struct pci_device *pdev)`（空实现）。

- [ ] **新增头文件与结构体嵌入。** 按 Spec §3.1.1–§3.1.2 编写 `kernel/include/bus/pci/msi.h` 与 `kernel/include/arch/pci_msi.h`，在 `pci.h` 中追加 `struct pci_msi_state msi;`，在 `platform.c` 中添加弱默认桩。
- [ ] **验证头文件纯净度与既有宿主测试零回归。** 运行以下命令确认 `header-object-audit`、AArch64 静态审计与既有 PCI/网卡测试全部通过，随后单独提交基础接口层：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64-audit
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
    HOST_TEST_BINARIES='test_pci_backend_irq test_e1000_instances test_aarch64_pcie_ecam'
  ```

## Task 2 . 实现架构中立 PCI MSI / MSI-X 核心与宿主单元测试

**文件** 新增 `kernel/bus/pci/msi.c`、`hosttests/cases/test_pci_msi_core.c`；修改 `kernel/bus/pci/core.c`、`kernel/Makefile`、`hosttests/mk/drivers.mk`、`config/test-catalog.json`、`config/test-scenarios.json`（及由 `regen-test-catalog` 重新生成的 `mk/generated/test-registry.mk`、`mk/generated/test-link-rules.mk`）。

**接口**
- `kernel/bus/pci/msi.c`：实现 Spec §3.1.3 全部公共 API（提供强定义 `pci_free_irq_vectors()` 覆盖 `platform.c` 弱桩）；
- `kernel/bus/pci/core.c`：在 `pci_interrupts_disable(pdev)` 开头增加 `if (pdev->msi.mode != PCI_IRQ_MODE_NONE) pci_free_irq_vectors(pdev);`；
- `kernel/Makefile`：在共享内核源码列表（按 `.c` 路径登记）中加入 `bus/pci/msi.c`；
- `hosttests/mk/drivers.mk`：新增 `test_pci_msi_core` 构建与链接规则（链接 `pci_core_production.o` 与 `pci_msi_production.o`），并在 `config/test-catalog.json` / `config/test-scenarios.json` 注册。

- [ ] **编写失败的宿主单元测试并更新测试编目。** 新增 `hosttests/cases/test_pci_msi_core.c`，构建纯内存 mock PCI 配置空间、mock MSI-X Table 内存与 mock `struct pci_msi_domain_ops`，覆盖：
  1. `pci_msi_cap_info()`：无 Cap、仅 MSI 32/64-bit、仅 MSI-X、双支持、环路 `-ELOOP`、未对齐/越界 `-EINVAL`、`mmc > 5` 拒绝；
  2. MSI-X 全流程：全表 `hw_max` 条目预屏蔽、写 64-bit addr + 32-bit data、MMIO 读回冲刷后清 `Function Mask`、互斥清旧 MSI Enable 与置位 `INTX_DISABLE`（高 16 位清零）、`pci_irq_request()` 先绑后解屏蔽、`pci_irq_mask/unmask()`、`pci_irq_free()` 先屏蔽后解绑、`pci_free_irq_vectors()` 幂等拆除；
  3. MSI 全流程：32-bit 拒绝 `> 4 GiB` 返回 `-EOVERFLOW`、64-bit 允许高 32 位地址、有 PVM（`+0x0C`/`+0x10`）写全 1 屏蔽并按位开关、无 PVM 延迟至首个 `pci_irq_request()` 置位 `MSI Enable` 并在最后一次 `pci_irq_free()` 清零、`config_limit` 越界拒绝、多向量向下取整为 2 的幂并校验 `contiguous_pow2`；
  4. 错误与回滚：重复分配 `-EBUSY`、BAR 非 MMIO/窗口溢出、中途 `alloc_vectors()` 返回 `-ENOSPC` 时完整回滚；`pci_interrupts_disable()` 自动释放 `pdev->msi`。
  - 在 `config/test-catalog.json`、`config/test-scenarios.json` 与 `hosttests/mk/drivers.mk` 注册新用例后，先执行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 生成最新 `mk/generated/test-registry.mk` 与 `mk/generated/test-link-rules.mk`。
- [ ] **验证红灯。** 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_pci_msi_core'` 确认因尚未实现 `msi.c` 编译或断言失败。
- [ ] **实现 `kernel/bus/pci/msi.c` 并接入 `core.c` 与 `kernel/Makefile`。** 严格遵循 Spec §3.1.3 的 16 位 `ctrl` 解析、32 B `uint64_t visited[4]`、`PCI_COMMAND` 清高 16 位写回及原子回滚契约。
- [ ] **验证绿灯并提交。** 运行以下命令确认全绿且编目审计通过，随后提交核心层变更：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
    HOST_TEST_BINARIES='test_pci_msi_core test_pci_backend_irq test_e1000_instances'
  ```

## Task 3 . 实现 `x86_64` LAPIC MSI 后端与向量池共享测试

**文件** 新增 `kernel/arch/x86_64/intr/msi.c`（由 `kernel/Makefile` 的 `ARCH_SOURCE_DIRS` 自动发现，无需修改架构 Makefile）；修改 `kernel/include/arch/x86_64/irq_route.h`、`kernel/arch/x86_64/intr/irq_route.c`、`kernel/arch/x86_64/intr/irq_hooks.c`、`kernel/arch/x86_64/bus/pci.c`、`hosttests/cases/test_irq_capacity.c`、`hosttests/mk/intr.mk`。

**接口**
- `kernel/include/arch/x86_64/irq_route.h` & `irq_route.c`：新增 `x86_ext_vector_alloc(uint16_t count, bool align_pow2, uint8_t *out_base_vec)` 与 `x86_ext_vector_free(uint8_t base_vec, uint16_t count)`，与 `x86_irq_route_prepare()` 共享 `s_ext_vector_bitmap`（以 `#ifdef OS01_HOST_TEST` 封装自旋锁）；
- `kernel/arch/x86_64/intr/irq_hooks.c`：新增 `__attribute__((weak)) bool x86_msi_dispatch(pt_regs_t *regs, uint64_t hwirq) { return false; }`，在 `x86_handle_device_irq()` 紧随 `X86_VECTOR_FIXED_MSIX` 判断后调用；
- `kernel/arch/x86_64/intr/msi.c`：提供强定义 `x86_msi_dispatch()` 与 `arch_pci_msi_domain()`，调用 `apic_available()` 检测可用性，管理 `s_x86_msi_slots[X86_IRQ_ROUTE_EXT_COUNT]`，复用 `kernel/arch/x86_64/bus/pci.c` 导出的 `x86_pci_map_mmio()` 完成跨 2 MiB 页映射与 `flush_tlb()`，`unmap` 为 no-op；提供 hosttest 复位钩子 `x86_msi_reset_for_test()`。

- [ ] **扩展 `hosttests/cases/test_irq_capacity.c` 编写失败用例。** 覆盖：
  1. `x86_ext_vector_alloc()` 与 `x86_irq_route_prepare()` 交替分配，验证零冲突、耗尽返回 `-ENOSPC`、释放后可复用；
  2. 多向量 `align_pow2 = true`（如 2、4、8 向量）严格返回对齐起始向量；
  3. `x86_msi_dispatch()` 命中已绑定槽位调用 `handler` 并记 `lapic_eoi()`；**命中已分配但 `handler == NULL` 槽位仍返回 `true` 并记 `lapic_eoi()`**；未分配槽位返回 `false` 交给 GSI 路径；
  4. `x86_fixed_msix`（`0x39`）与动态 MSI 槽位并发共存零干扰。
- [ ] **验证红灯。** 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_irq_capacity'` 确认失败。
- [ ] **实现 `x86_64` LAPIC MSI 后端。** 补齐 `irq_route.c`、`irq_hooks.c`、`kernel/arch/x86_64/intr/msi.c`，在 `kernel/arch/x86_64/bus/pci.c` 导出 `x86_pci_map_mmio()` 并加入溢出/直接映射上界检查，更新 `hosttests/mk/intr.mk` 使 `test_irq_capacity` 链接 `x86_64/intr/msi.c`。
- [ ] **验证绿灯并提交。** 运行宿主测试与 `x86_64-clang` 内核构建：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
    HOST_TEST_BINARIES='test_irq_capacity test_e1000_instances test_pci_msi_core'
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin
  ```
  全绿后提交 `x86_64` 后端变更。

## Task 4 . 实现 `aarch64` QEMU GICv2m MSI 后端与宿主单元测试

**文件** 新增 `kernel/arch/aarch64/intr/gicv2m_msi.c`（由 `kernel/Makefile` 的 `ARCH_SOURCE_DIRS` 自动发现，无需修改架构 Makefile）；修改 `kernel/arch/aarch64/bus/pci.c`、`kernel/include/arch/aarch64/pcie.h`、`hosttests/cases/test_aarch64_pcie_ecam.c`、`hosttests/mk/memory.mk`（`LINK_GROUP_aarch64-pcie-ecam` 所在文件）。

**接口**
- `kernel/arch/aarch64/bus/pci.c`：导出只读查询辅助 `bool aarch64_v2m_query(const struct pci_device *pdev, uint64_t *out_doorbell, uint32_t *out_base_spi, uint32_t *out_num_spis)` 与 `int aarch64_pci_map_mmio_dev(const struct pci_device *pdev, uint64_t cpu_phys, uint64_t length, void **out_virt)`；
- `kernel/arch/aarch64/intr/gicv2m_msi.c`：实现强定义 `arch_pci_msi_domain()`，通过可注入 `struct gic_dev *`（默认 `gic_dev_current()`，hosttest 经 `gicv2m_msi_set_gic_dev_for_test()` 注入）调用 5 参 `gic_irq_config_cpu()`、`gic_spi_set_edge()`、`gic_spi_disable_sync()`、`gic_clear_pending()`、`gic_register_handler()`/`gic_unregister_handler()` 与 `arch_publish_handler_table()`；维护 128 B 静态位图 `s_v2m_alloc_bitmap[16]`（`#ifdef OS01_HOST_TEST` 封装锁）。

- [ ] **扩展 `hosttests/cases/test_aarch64_pcie_ecam.c` 编写失败用例。** 注入 mock `struct gic_dev`（`is_v3 = false` 与 `is_v3 = true`），覆盖：
  1. `supported()` 在 `!dev->is_v3 && v2m_ready` 返回 `true`，在 `dev->is_v3 == true` 或 phandle 不匹配时返回 `false`；
  2. SPI 上界截断至 `min(base + num, dev->nr_intids, 1020)`；
  3. 预先注册某个静态 SPI handler，验证分配器自动避让 `gic_get_handler(spi, NULL) != NULL` 的 INTID；
  4. 多向量 `contiguous_pow2 = true` 严格满足 `(spi & (count - 1)) == 0` 且连续可用；
  5. `bind_handler()` 断言配置边沿触发（`ICFGR` 对应位为 `0b10`）并使能路由至 CPU 0；`unbind_handler()` 逆序禁用、清 pending 并注销 handler；
  6. `map_msix_table()` 尊重实际 `table_bytes`（例如 64 B / 4 条目），不再硬编码 16 B。
- [ ] **验证红灯。** 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_pcie_ecam'` 确认失败。
- [ ] **实现 `gicv2m_msi.c` 并更新 `hosttests/mk/memory.mk`。** 更新 `kernel/arch/aarch64/bus/pci.c`、`kernel/arch/aarch64/intr/gicv2m_msi.c` 与 `hosttests/mk/memory.mk`（将 `gicv2m_msi.c` 编入 `LINK_GROUP_aarch64-pcie-ecam`）。
- [ ] **验证绿灯并提交。** 运行宿主测试、AArch64 静态审计与三平台纯编译回归（使用真实 `kernel` 目标，不涉及真机）：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_aarch64_pcie_ecam'
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64-audit
  for p in qemu-virt rpi5 dragon-q8b; do
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p \
      AARCH64_BUILD_ROOT=/tmp/os01-msi-$p kernel
  done
  ```
  全绿后提交 `aarch64` 后端变更。

## Task 5 . 实现 `qemu-xhci` 双架构内核自测探针与 QEMU E2E 脚本

**文件** 新增 `kernel/bus/pci/msi_selftest.c`、`qemutests/pci_msi_e2e.py`；修改 `kernel/bus/pci/bus.c`、`kernel/Makefile`、`mk/project.mk`、`mk/components/test-qemu.mk`、`mk/components/test-aarch64.mk`、`mk/components/run.mk`。

**接口**
- 编译开关 `OS01_PCI_MSI_SELFTEST=1`（默认 `0`，不进入常规产品内核）：
  - 在 `mk/project.mk` 的 `OS01_SUBMAKE_ALLOWED` 白名单中新增 `OS01_PCI_MSI_SELFTEST`，确保 `env -i` 子 Make 透传；
  - 在 `kernel/Makefile` 中当 `OS01_PCI_MSI_SELFTEST=1` 时追加 `-DOS01_PCI_MSI_SELFTEST=1` 并将 `bus/pci/msi_selftest.c` 加入共享源码列表。
- 挂接点：`kernel/bus/pci/bus.c`（`pci_bus_bind_all_cb()` 调用 `pci_bind_all()` 之前），保持 `kernel/device/boot.c` 严格总线无关；探针内使用 `pci_device_count()` / `pci_device_get()` 遍历查找类码 `0x0c0330` 的 `qemu-xhci`（**禁止出现 `pci_find_device`** 以通过 `driver_model_boundary_audit.py`）。
- 双架构中断窗口：已确认 `x86_64` 在 `SUBSYS_PHASE_STORAGE` 前已调用 `x86_boot_irq_runtime_open()`（`sti`），`aarch64` 在 `arch_boot_devices()` 时 `gic_init()` 已就绪但 `DAIF.I = 1`；探针统一调用 `<arch/irq.h>` 的 `uint64_t irq_flags = arch_local_irq_save(); arch_local_irq_enable(); ... arch_local_irq_restore(irq_flags);` 安全收中断并恢复原掩码态。
- DMA 内存与缓存同步：使用 `alloc_4k_page()` + `Phy_To_Virt()` / `free_4k_page()` 分配 1 页 4 KiB 对齐 DMA 缓冲，在 `aarch64` 路径下配合 `dsb sy` 与 D-cache clean/invalidate（参考 `kernel/arch/aarch64/driver/xhci_dma.c`）保证 TRB 与 Event Ring 视图一致。
- 串口结构化输出：`[pci-msi-test] arch=<arch> msix=PASS(irq=<n>,count=<c>) mask=PASS msi=PASS(irq=<n>,count=<c>)`。

- [ ] **实现 `kernel/bus/pci/msi_selftest.c` 并接入 `bus.c`、`kernel/Makefile` 与 `mk/project.mk`。** 按 Spec §3.4 实现：
  1. 遍历查找 `qemu-xhci`（`class_code == 0x0c0330`），映射 BAR0，置位 `MEMORY_SPACE | BUS_MASTER`（清高 16 位），执行 `Halt + HCRST`；
  2. 以 `alloc_4k_page()` 构造 1 页最小 DCBAA + Command Ring + ERST + Event Ring，配置 `IMAN.IE (1U << 1)`、`USBCMD.INTE (1U << 2)`、`USBCMD.RS (1U << 0)`；
  3. **MSI-X 阶段**：`pci_alloc_irq_vectors(..., PCI_IRQ_FLAG_MSIX)` → `pci_irq_request()` → 在 `arch_local_irq_save/enable` 窗口内写 `No-Op Command TRB`、执行 DMA clean + 敲 Doorbell 0 → 有界轮询等待 `irq_count >= 1`（ISR 清 `USBSTS.EINT`、RW1C `IMAN.IP`、推进 `ERDP | XHCI_ERDP_EHB`）→ `pci_irq_mask()` 后再发 1 条 No-Op 确认 `irq_count` 不变 → `pci_irq_unmask()` 确认补发递增 → `pci_free_irq_vectors()`；
  4. **MSI 阶段**：`pci_alloc_irq_vectors(..., PCI_IRQ_FLAG_MSI)` → `pci_irq_request()` → 发送 `No-Op Command TRB` 敲 Doorbell 0 → 确认 `irq_count >= 1` → `pci_free_irq_vectors()`；
  5. **严格归还与恢复**：恢复 `arch_local_irq_restore(irq_flags)`，执行 `RS=0` → 等 `HCH=1` → `HCRST=1` → 等 `HCRST=0 && CNR=0` → 清 `BUS_MASTER` → `free_4k_page()`，打印结构化结果行。
- [ ] **编写 `qemutests/pci_msi_e2e.py` 并注册 Make 目标。**
  - 在 `mk/components/test-qemu.mk` 新增 `test-x86-pci-msi` 目标（以独立 `BUILD_DIR=/tmp/os01-msi-x86-selftest` 与 `OS01_PCI_MSI_SELFTEST=1` 构建并驱动 `qemu-system-x86_64 -M q35 -device qemu-xhci ... -display none -serial stdio`）；
  - 在 `mk/components/test-aarch64.mk` 新增 `test-aarch64-pci-msi` 目标，并同步将其加入 `mk/components/run.mk`（第 107–109 行）的 QEMU `virt`-only 目标守卫白名单（以独立 `AARCH64_BUILD_ROOT=/tmp/os01-msi-qemu-virt-selftest` 与 `OS01_PCI_MSI_SELFTEST=1` 构建并驱动 `qemu-system-aarch64 -M virt,gic-version=2 -device qemu-xhci ... -display none -serial stdio`，复用 `QEMU_EFI.fd` 与 `snapshot=on`）；
  - 断言串口出现 `[pci-msi-test] arch=<arch> msix=PASS(...) mask=PASS msi=PASS(...)`、后续 `xhci_probe()` 正常挂载无 `DEVICE_UNSAFE`、无 `unmapped vector` / `spurious` 报错。
- [ ] **双架构 QEMU E2E 实跑验证并提交。** 分别执行 `test-x86-pci-msi` 与 `test-aarch64-pci-msi` 确认退出码均为 `0`，提交探针与测试脚本。

## Task 6 . 全量宿主测试、双架构静态审计与 QEMU 综合回归

**文件** 无生产代码修改；执行完整质量门禁（不含任何真机测试）。

- [ ] **全量宿主测试与双架构静态审计（含 `header-object-audit`、`driver_model_boundary_audit` 与 AArch64 512 B 栈帧审计）。**
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64-audit
  ```
- [ ] **双架构产品内核与多平台 UEFI 纯编译回归（默认 `OS01_PCI_MSI_SELFTEST=0`，不含真机运行）。**
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
  for p in qemu-virt rpi5 dragon-q8b; do
    TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p \
      AARCH64_BUILD_ROOT=/tmp/os01-msi-$p kernel validate-uefi
  done
  ```
- [ ] **双架构 QEMU MSI/MSI-X E2E 与既有 PCIe 回归。**
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-x86-pci-msi
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt \
    AARCH64_BUILD_ROOT=/tmp/os01-msi-qemu-virt-selftest test-aarch64-pci-msi
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt \
    AARCH64_BUILD_ROOT=/tmp/os01-msi-qemu-virt test-aarch64-pcie
  ```
  确认所有测试均以退出码 `0` 通过，无既有 PCIe/网卡/中断测试回归。
