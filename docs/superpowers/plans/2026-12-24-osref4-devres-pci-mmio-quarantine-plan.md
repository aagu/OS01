# OSREF-4 Phase 2 实施计划：UDM `devres` 扩展（`devm_pci_request_irq`、`devm_mmio_map` 与 `DEVICE_UNSAFE` 隔离语义）

- **对应设计方案**：`docs/superpowers/specs/2026-12-24-osref4-devres-pci-mmio-quarantine-design.md`
- **基线提交**：`c8d09ce` (`master`)
- **分支**：`feat/osref4-devres-pci-mmio-quarantine`
- **提交作者**：`aagu <aaguisme@gmail.com>`

---

## 阶段划分与提交边界

### Phase 1：`devres` 核心隔离保留语义与总线无关 `devm_mmio_map`
**目标提交**：`feat(udm): add devres quarantine-retain semantics and devm_mmio_map`

1. **`kernel/include/device/device.h`**：
   - 在 `struct device` 中新增 `struct devres_node *devres_quarantined_head;`。
2. **`kernel/device/core.c`**：
   - `device_init()` 中将 `dev->devres_quarantined_head = NULL;`。
   - `device_quarantine()` 中以 `__atomic_store_n(&dev->quarantined, true, __ATOMIC_RELEASE)` 发布隔离标志。
   - `device_put()` 中以 `__atomic_load_n(&dev->quarantined, __ATOMIC_ACQUIRE)` 读取隔离标志。
3. **`kernel/include/device/devres.h`**：
   - 声明 `devm_quarantine_retain_ptr()`、`devm_quarantine_retain_action()`、`devres_quarantined_count()`，以及 `#ifdef OS01_HOST_TEST` 下的 `devres_reclaim_quarantined_for_test()`。
   - 声明 `arch_mmio_map()`、`arch_mmio_unmap()`、`devm_mmio_map()`、`devm_mmio_unmap()`。
4. **`kernel/device/devres.c`**：
   - 将 `struct devres_node::reserved` 改为 `uint32_t flags;` 并定义 `DEVRES_F_QUARANTINE_RETAIN (1U << 0)`。
   - 新增 `DEVRES_KIND_MMIO = 4` 与 `struct devres_mmio_payload { uint64_t phys; uint64_t length; void *virt; }`。
   - 在 `OS01_HOST_TEST` 下提供 `__attribute__((weak))` 默认 `arch_mmio_map()`（返回 `-ENOSYS`）与 `arch_mmio_unmap()`（no-op）。
   - 实现 `devm_quarantine_retain_ptr()`、`devm_quarantine_retain_action()`、`devres_quarantined_count()`（`!dev->devres_lock_init` 时绝不调用 `devres_ensure_lock()`）及 `devres_reclaim_quarantined_for_test()`（同锁契约）。
   - 更新 `devres_release_all()`：每次弹出节点后原子读取 `dev->quarantined`；若为真且节点含 `DEVRES_F_QUARANTINE_RETAIN`，跳过释放与 `kfree` 并压入 `dev->devres_quarantined_head`。
   - 实现 `devm_mmio_map()`、`devm_mmio_unmap()` 与 `devres_mmio_release()`。
5. **双架构 `arch_mmio_map` / `arch_mmio_unmap` 实现**：
   - `kernel/arch/x86_64/bus/pci.c`：实现 `arch_mmio_map()`（调用 `x86_pci_map_mmio(0, phys, length, out_virt)`）与 `arch_mmio_unmap()`（no-op）。
   - `kernel/arch/aarch64/boot/main.c`：在 `arch_boot_controllers(bootctx)` 中无条件调用 `aarch64_boot_mmio_ctx_init(bootctx, &s_runtime_mmio_ctx)` 缓存 `s_runtime_mmio_ctx` 与 `s_runtime_mmio_ready`；实现 `arch_mmio_map()`（未就绪返回 `-ENODEV`，就绪则调用 `aarch64_boot_mmio_map()` 并返回 `ARCH_PAGE_OFFSET + phys`）与 `arch_mmio_unmap()`（no-op）。

### Phase 2：PCI 托管原语（`devm_pci_request_irq`、`devm_pci_iomap_range`、`devm_pci_map_bar_mmio`）与 `xhci_pci` 示范重构
**目标提交**：`feat(pci): add devm_pci_request_irq and devm_pci_iomap helpers and migrate xhci_pci`

1. **`kernel/include/arch/pci.h`**：
   - 在 `struct pci_backend` 末尾追加可选钩子 `void (*unmap_mmio)(uint16_t domain, void *virt, uint64_t length);`。
2. **`kernel/include/bus/pci/devres.h` & `kernel/bus/pci/devres.c`**：
   - 定义 `struct devm_pci_irq_info { enum pci_irq_mode mode; uint32_t irq_id; void *handle; };`。
   - 实现 `devm_pci_iomap_range()` 与 `devm_pci_map_bar_mmio()`：先 `devm_kzalloc()` 预分配状态块，再调用 `pci_iomap_range()` / `pci_map_bar_mmio()`，随后 `devm_add_action_or_reset()` 绑定释放动作（若 `backend->unmap_mmio` 非空则调用）。
   - 实现 `devm_pci_request_irq()` 与 `devm_pci_free_irq()`：
     - 使用 `#if !defined(OS01_HOST_TEST) || defined(OS01_UDM_SANDBOX_IRQ)` 门控 MSI/GSI 调用（未定义时返回 `-ENOSYS` / no-op），保证非 IRQ 宿主机测试目标（`test_xhci_suite`、`test_usb_devfs`、`test_usb_hotplug`、`test_xhci_ext_suite`）链接零未定义符号；
     - 支持 `PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI` → `PCI_IRQ_FLAG_INTX` 两级降级；
     - INTx 路径中若 `pci_set_intx(pdev, true)` 失败，显式调用 `arch_irq_unregister_gsi(gsi)` 回滚；
     - `devm_add_action_or_reset()` 失败时不二次调用 `devm_pci_irq_release()`，仅 `devm_kfree()` 返回错误；
     - MSI/MSI-X 与 INTx 均在 `pdev->dev.registered` 时注册 `RESOURCE_IRQ`；
     - `devm_pci_free_irq(pdev, handle)` 校验 `devm_remove_action(&pdev->dev, devm_pci_irq_release, handle) == 0` 后再释放中断与状态块。
   - **构建与链接接入**：
     - `kernel/Makefile`：在 `NEUTRAL_KERNEL_C_SOURCES` 中加入 `bus/pci/devres.c`；
     - `hosttests/mk/drivers.mk`：新增 `$(TEST_BLD)/pci_devres_production.o` 与 `$(TEST_BLD)/udm_ld_pci_devres.o`，并将 `$(TEST_BLD)/pci_devres_production.o` 加入全部 4 个非沙箱 xHCI 链接组（`LINK_GROUP_xhci-suite`、`LINK_GROUP_usb-devfs`、`LINK_GROUP_usb-hotplug`、`LINK_GROUP_xhci-ext-suite`），将 `$(TEST_BLD)/udm_ld_pci_devres.o` 加入 `LINK_GROUP_udm-driver-sandbox`。
3. **`kernel/driver/xhci_pci.c`**：
   - 改用 `devm_pci_map_bar_mmio()` 映射 BAR0；
   - 改用 `devm_pci_request_irq()` 与 `devm_pci_free_irq()` 替换手工 MSI-X/MSI/INTx 样板，确保硬件 `xhci_irq_disable` 动作在 `devm_pci_request_irq()` 成功**之后**注册以保证 LIFO 先停硬件中断再卸 ISR；
   - 使用 `devm_quarantine_retain_ptr()` / `devm_quarantine_retain_action()` 替换手工 `dctx->ctrl_quarantined` 补丁逻辑。

### Phase 3：宿主机沙箱扩展、单元测试与双架构 E2E 验证
**目标提交**：`test(udm): cover devm_pci_request_irq, devm_mmio_map, and quarantine devres in sandbox`

1. **`hosttests/mock/udm_sandbox.{h,c}`**：
   - 新增 `active_mmio_maps` / `total_mmio_maps` / `total_mmio_unmaps` 统计；
   - 实现 `arch_mmio_map()` / `arch_mmio_unmap()` 与 `s_sandbox_pci_backend.unmap_mmio`；
   - 完善 `pci_alloc_irq_vectors()` / `pci_irq_request()` / `pci_irq_free()` / `pci_free_irq_vectors()` / `pci_irq_vector_info()` 桩，支持 MSI-X / MSI / INTx 降级与 OOM 注入。
2. **`hosttests/cases/test_devres.c`**：
   - 新增 `test_devres_quarantine_retain_ptr_and_action`（覆盖正常释放、静态隔离、LIFO 中途动态隔离、`device_put()` 销毁锁后 `devres_quarantined_count()` 与 `devres_reclaim_quarantined_for_test()`）；
   - 新增 `test_devres_mmio_map_lifo_and_early_unmap`（覆盖 LIFO 自动解映、早释放、OOM 与参数校验）。
3. **`hosttests/cases/test_udm_driver_sandbox.c`**：
   - 新增 `test_sandbox_devm_pci_irq_tiers`（MSI-X 成功、MSI 降级、INTx 降级、全失败 `-ENODEV`、显式 `devm_pci_free_irq` 与 OOM 回滚）；
   - 新增 `test_sandbox_devm_pci_iomap_and_quarantine`（`devm_pci_map_bar_mmio` + `devm_pci_request_irq` + `devm_quarantine_retain_ptr` 联合验证 `DEVICE_UNSAFE` 隔离后 IRQ/MMIO 全释放、控制器内存安全保留且 ASan/LSan/Lockdep 全绿）。
4. **`docs/roadmap.md` & 文档提交**：
   - 更新 `OSREF-4` 条目记录 Phase 2 扩展与实测结果，提交 Spec/Plan/Roadmap 文档。

---

## 验证清单

1. `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog check-scenarios`
2. `TMPDIR=/tmp make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_devres test_udm_driver_sandbox test_lockdep test_udm_suite test_serial_suite test_xhci_suite test_xhci_ext_suite test_usb_devfs test_usb_hotplug test_pci_driver_model test_q8b_xhci_resources"`
3. `TMPDIR=/tmp make PROFILE=x86_64-clang HOST_SANITIZE=1 test-host-case HOST_TEST_BINARIES="test_devres test_udm_driver_sandbox"`
4. 初始化 `.gitmodules` 子模块（`thirdpart/lwip`、`thirdpart/posix-uefi`）并运行双架构完整构建与 QEMU E2E：
   - `TMPDIR=/tmp make PROFILE=x86_64-clang -j4 test-qemu-usb-boot`
   - `TMPDIR=/tmp make PROFILE=aarch64-clang -j4 test-aarch64-usb-hid`
5. 导出 `git format-patch` 归档与 `APPLY.md`。
