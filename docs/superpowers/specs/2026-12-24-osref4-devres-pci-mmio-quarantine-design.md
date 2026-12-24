# OSREF-4 Phase 2: UDM `devres` 扩展设计方案（`devm_pci_request_irq`、`devm_mmio_map` 与 `DEVICE_UNSAFE` 隔离语义）

- **日期**：2026-12-24
- **基线提交**：`c8d09ce` (`master`)
- **所属主线**：`OSREF-4`（UDM 设备托管资源 `devres` 与宿主机驱动沙箱）
- **范围**：补齐面向 PCI、Platform 与 DMA 驱动批量迁移所需的 3 项核心 `devres` 原语，并以 `xhci_pci` 作为首个生产级参考迁移点完成端到端闭环验证。

---

## 1. 背景与动机

`OSREF-4` 首版已合入 `master`，落地了最小 LIFO `devres` 核心（`devm_kmalloc`/`devm_kzalloc`/`devm_kfree`、`devm_add_action`/`devm_add_action_or_reset`/`devm_remove_action`、`devm_request_irq`/`devm_free_irq`）与宿主机 Mock 驱动沙箱。但在向更多 PCI/Platform 驱动（如 `ahci`、`virtio_net_pci`、`e1000`、`tc956x_net`、`rp1_xhci`）推广前，现有接口存在三个明显缺口：

1. **PCI 中断申请样板重复**：`xhci_pci.c`、`virtio_net_pci.c`、`virtio-net.c`、`ahci.c` 均需手写「MSI-X → MSI → INTx (GSI) → 轮询降级」三层申请与反向释放逻辑，极易在错误回滚时遗漏 `pci_free_irq_vectors()`、`pci_irq_free()` 或 `pci_set_intx(false)`。
2. **缺少托管 MMIO 映射原语**：通用物理 MMIO 映射与 PCI BAR 映射（`pci_iomap_range` / `pci_map_bar_mmio`）尚未纳入 `devres` 生命周期管理；未来引入动态 VA 映射或宿主机沙箱 MMIO 泄漏检测时缺乏统一的 `unmap` 契约。
3. **`DEVICE_UNSAFE` 硬件隔离与 LIFO 自动释放冲突**：OS01 中具备活跃 DMA 的驱动（`xhci_pci`、`virtio_net_pci`、`ahci`）在硬件停机失败时必须返回 `DEVICE_UNSAFE` 并调用 `device_quarantine(dev, owner)`，故意保留控制器上下文与 DMA 内存永不归还 slab/PMM。现有 `devres_release_all()` 无条件释放全部节点，迫使 `xhci_pci.c` 通过手工 `dctx->ctrl_quarantined` 标志规避 LIFO UAF。

---

## 2. 设计目标与非目标

### 目标
1. **严格分层、零反向耦合**：`kernel/device/devres.c` 保持总线无关（不 `#include <bus/pci/...>`），确保所有非 PCI `hosttests` 零改动编译；PCI 专属托管原语独立置于 `kernel/include/bus/pci/devres.h` + `kernel/bus/pci/devres.c`（接入 `kernel/Makefile` 与 `hosttests/mk/drivers.mk`）。
2. **叶锁不变量不变**：`dev->devres_lock` 仍为严格叶自旋锁，绝不在持锁期间调用 `kmalloc`/`kfree`/`arch_mmio_*`/`pci_*`/任何 release 回调，保证真实 `CONFIG_KERNEL_LOCKDEP=1` 下零锁序冲突。
3. **动态 `DEVICE_UNSAFE` 隔离保留语义**：支持按节点标记 `DEVRES_F_QUARANTINE_RETAIN`，`devres_release_all()` 在每次弹出节点时动态检测 `dev->quarantined`；正常路径全量释放零泄漏，隔离路径精确跳过被标记节点并移入 `dev->devres_quarantined_head`，同时继续释放 IRQ/PCI 命令恢复等非 DMA 资源。
4. **双架构与宿主机沙箱完整覆盖**：`x86_64` 与 `aarch64` 均实现 `arch_mmio_map`/`arch_mmio_unmap`；`pci_backend` 增加可选 `unmap_mmio` 钩子（直映后端为 `NULL`/no-op，沙箱后端实测泄漏计数）；`xhci_pci.c` 率先重构消费全部 3 项新原语。

### 非目标
- 不在本阶段批量迁移 `ahci` / `virtio_net_pci` / `e1000` / `rp1_xhci`（仅完成基础设施、`xhci_pci` 示范重构与完整沙箱回归，为下一阶段批量迁移铺路）。
- 不修改 x86_64/AArch64 现有 2 MiB 直映 MMIO 页表策略（不引入动态页表回收，避免误取消共享 2 MiB 块内相邻 BAR 的映射）。

---

## 3. 详细设计

### 3.1 `DEVICE_UNSAFE` 隔离保留语义（`kernel/include/device/device.h`, `devres.h`, `devres.c`, `core.c`）

#### 数据结构变更
- `struct device`（`kernel/include/device/device.h`）：在 `devres_head` 旁新增：
  ```c
  struct devres_node *devres_quarantined_head;
  ```
  在 `device_init()` 中初始化为 `NULL`。
- `struct devres_node`（`kernel/device/devres.c`）：将现有 `uint32_t reserved;` 重命名为 `uint32_t flags;`（结构体大小与 16 字节对齐保持不变），定义：
  ```c
  #define DEVRES_F_QUARANTINE_RETAIN  (1U << 0)
  ```
- `device_quarantine()` 与 `device_put()`（`kernel/device/core.c`）：
  - `device_quarantine()` 在持 `s_registry_lock` 写入 `dev->retained_owner = retained_owner;` 之后，使用 `__atomic_store_n(&dev->quarantined, true, __ATOMIC_RELEASE);` 发布隔离状态。
  - `device_put()` 在锁外检查 `quarantined` 时配对使用 `__atomic_load_n(&dev->quarantined, __ATOMIC_ACQUIRE)`。

#### 新增公共 API（`kernel/include/device/devres.h`）
```c
/* Mark a managed allocation or action to be retained (neither released nor freed)
 * if dev->quarantined is true when devres_release_all() runs. */
int    devm_quarantine_retain_ptr(struct device *dev, void *ptr);
int    devm_quarantine_retain_action(struct device *dev,
                                     devres_action_fn_t action, void *data);

/* Diagnostic / test inspection */
size_t devres_quarantined_count(struct device *dev);

#ifdef OS01_HOST_TEST
/* Test-only teardown helper: frees retained devres_node wrappers WITHOUT
 * invoking release callbacks so LSan verifies zero unintended leaks after
 * quarantine assertions pass. Never compiled into production kernels. */
void   devres_reclaim_quarantined_for_test(struct device *dev);
#endif
```

#### `devres_release_all()` 与锁生命周期契约
在 `devres_release_all()` 循环的每次迭代中：
1. 持有 `dev->devres_lock` 从 `dev->devres_head` 弹出栈顶节点 `node`，随即释放 `dev->devres_lock`。
2. 原子读取 `bool quarantined = __atomic_load_n(&dev->quarantined, __ATOMIC_ACQUIRE);`。
3. 若 `quarantined && (node->flags & DEVRES_F_QUARANTINE_RETAIN)`：
   - **不调用** `node->release()`，**不调用** `kfree(node)`；
   - 持有 `dev->devres_lock` 将 `node` 压入 `dev->devres_quarantined_head` 后解锁，继续处理下一个节点。
4. 否则：在锁外调用 `node->release(dev, node->data)`（若非空）并 `kfree(node)`。

**与 `device_put()` + `CONFIG_KERNEL_LOCKDEP=1` 的协同契约**：
- 当 `device_put()` 将 `refcount` 降至 0 时，先调用 `devres_release_all(dev)`，再调用 `lockdep_destroy_lock(&dev->devres_lock)` 并置 `dev->devres_lock_init = false`。
- `devres_quarantined_count(dev)` 检查 `dev->devres_quarantined_head`：若 `!dev->devres_lock_init`（包括 `device_put()` 销毁锁之后），**不调用** `devres_ensure_lock()`，直接无锁遍历 `dev->devres_quarantined_head`（若锁已初始化则正常持锁遍历），避免在 `CONFIG_KERNEL_LOCKDEP=1` 下重新初始化已销毁的锁。
- 同理，`devres_reclaim_quarantined_for_test(dev)` 仅在 `dev->devres_lock_init` 为 `true` 时加锁摘除 `dev->devres_quarantined_head`，若 `dev->devres_lock_init` 为 `false`（测试在 `device_put()` 后收尾）则直接摘除并 `kfree(node)`，绝不重新调用 `spin_init()`。
- **动态 LIFO 隔离保证**：若较后注册的硬件停机动作在 `devres_release_all()` 执行期间调用 `device_quarantine(dev, ctrl)`，随后弹出的较早注册 `DEVRES_F_QUARANTINE_RETAIN` 节点会立即观测到 `dev->quarantined == true` 并转入 `devres_quarantined_head`，杜绝 UAF 与 DMA 写野内存；若 `!dev->quarantined`，所有节点按正常 LIFO 释放并 `kfree`。

---

### 3.2 托管 MMIO 映射：`devm_mmio_map` 与 `devm_pci_iomap*`

#### 总线无关层（`kernel/include/device/devres.h` + `kernel/device/devres.c`）
定义架构钩子与托管 API：
```c
/* Architecture-provided physical MMIO mapping hooks */
int  arch_mmio_map(uint64_t phys, uint64_t length, void **out_virt);
void arch_mmio_unmap(void *virt, uint64_t length);

/* Managed physical MMIO mapping (LIFO unmap on probe failure / unbind) */
int  devm_mmio_map(struct device *dev, uint64_t phys, uint64_t length, void **out_virt);
void devm_mmio_unmap(struct device *dev, void *virt);
```
- **实现细节**：
  - `DEVRES_KIND_MMIO = 4`，payload 存储 `{ uint64_t phys; uint64_t length; void *virt; }`。
  - `devm_mmio_map()` 校验参数（`!dev || !out_virt || length == 0 || phys > UINT64_MAX - length` → `-EINVAL`）→ 先置 `*out_virt = NULL` → 预分配 `devres_node` → 调用 `arch_mmio_map(phys, length, &va)` → 失败则 `kfree(node)` 返回错误码 → 成功则入栈并写入 `*out_virt = va`。
  - `devm_mmio_unmap(dev, virt)`：按 `virt` 摘除匹配节点，锁外调用 `arch_mmio_unmap(p->virt, p->length)` 并 `kfree(node)`。
  - `devres_mmio_release()`：锁外调用 `arch_mmio_unmap(p->virt, p->length)`。
- **双架构实现**：
  - `x86_64`（`kernel/arch/x86_64/bus/pci.c`）：`arch_mmio_map(phys, length, out_virt)` 复用 `x86_pci_map_mmio(0, phys, length, out_virt)`（2 MiB nocache 直映）；`arch_mmio_unmap()` 为安全 no-op。
  - `aarch64`（`kernel/arch/aarch64/boot/main.c` + `kernel/arch/aarch64/memory/boot_mmio.c`）：在 `arch_boot_controllers(bootctx)` 中（无论传入的 `bootctx` 是低地址还是高半区地址）无条件通过 `aarch64_boot_mmio_ctx_init(bootctx, &s_runtime_mmio_ctx)` 初始化并缓存全局 `s_runtime_mmio_ctx`（及其有效标志 `s_runtime_mmio_ready`）；`arch_mmio_map(phys, length, out_virt)` 在 `s_runtime_mmio_ready` 为真时调用 `aarch64_boot_mmio_map(&s_runtime_mmio_ctx, phys, length)` 并返回 `(void *)(uintptr_t)(ARCH_PAGE_OFFSET + phys)`（此时 `boot->memory.entries` 位于 `AARCH64_BOOT_MAP_END` 低区恒等/高半区映射内，驱动 probe 期间持续有效；若未就绪返回 `-ENODEV`）；`arch_mmio_unmap()` 为安全 no-op。
  - `OS01_HOST_TEST`：`devres.c` 提供 `__attribute__((weak))` 默认桩（`arch_mmio_map` 返回 `-ENOSYS`，`arch_mmio_unmap` 为 no-op），由 `hosttests/mock/udm_sandbox.c` 覆写为带 ASan 边界保护与活跃映射计数的真实模拟实现。

#### PCI 层（`kernel/include/arch/pci.h`, `kernel/include/bus/pci/devres.h`, `kernel/bus/pci/devres.c`）
- 在 `struct pci_backend`（`kernel/include/arch/pci.h`）末尾追加可选字段：
  ```c
  void (*unmap_mmio)(uint16_t domain, void *virt, uint64_t length);
  ```
  `NULL` 表示直映后端无需解除映射，保持零破坏性向后兼容。
- 在 `kernel/include/bus/pci/devres.h` 提供 PCI BAR 托管映射封装：
  ```c
  int devm_pci_iomap_range(struct pci_device *pdev, unsigned int bar_index,
                           uint64_t offset, uint64_t length, void **out_virt);
  int devm_pci_map_bar_mmio(struct pci_device *pdev, unsigned int bar_index,
                            uint64_t min_size, uint64_t *phys_out,
                            void **virt_out, uint64_t *len_out);
  ```
  **OOM 安全顺序**：先调用 `devm_kzalloc(&pdev->dev, sizeof(struct devm_pci_mmio_state))` 预分配状态块，再调用 `pci_iomap_range()` / `pci_map_bar_mmio()`；若映射失败则 `devm_kfree` 返回错误；若映射成功则记录 `{ domain, virt, length }` 并调用 `devm_add_action_or_reset(&pdev->dev, devm_pci_mmio_release, st)`（若 action 节点 OOM，`devm_add_action_or_reset` 会自动执行 `devm_pci_mmio_release` 调用 `backend->unmap_mmio()`，随后 `devm_kfree` 释放 `st` 并返回 `-ENOMEM`）。

---

### 3.3 统一 PCI 托管中断：`devm_pci_request_irq` / `devm_pci_free_irq`

置于 `kernel/include/bus/pci/devres.h` 与 `kernel/bus/pci/devres.c`：

```c
struct devm_pci_irq_info {
    enum pci_irq_mode mode;      /* PCI_IRQ_MODE_MSIX / MSI / INTX / NONE */
    uint32_t          irq_id;    /* arch IRQ vector (MSI/MSI-X) or GSI (INTx) */
    void             *handle;    /* opaque handle for optional devm_pci_free_irq() */
};

int  devm_pci_request_irq(struct pci_device *pdev, uint32_t flags,
                          pci_irq_handler_fn handler, void *ctx,
                          const char *name, struct devm_pci_irq_info *out_info);
void devm_pci_free_irq(struct pci_device *pdev, void *handle);
```

#### 语义与降级策略
1. **参数校验**：`!pdev || !handler` → `-EINVAL`。若 `flags == 0`，默认等价于 `PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_INTX`。若 `out_info` 非空，先清零为 `{ PCI_IRQ_MODE_NONE, 0, NULL }`。
2. **上下文分配**：使用 `devm_kzalloc(&pdev->dev, sizeof(struct devm_pci_irq_state))` 分配状态块，记录 `pdev`、`mode`、`irq_id`、`ctx`、`msi_allocated`、`msi_requested`、`intx_enabled`、`gsi_registered`。
3. **Tier 1：MSI-X / MSI**（当 `flags & (PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI)` 非零）：
   - 调用 `pci_alloc_irq_vectors(pdev, 1U, 1U, flags & (PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI))`。
   - 成功分配后调用 `pci_irq_request(pdev, 0U, handler, ctx, name)`。
   - 若两者均成功，通过 `devm_add_action_or_reset(&pdev->dev, devm_pci_irq_release, state)` 注册统一释放动作；若失败（`-ENOMEM`），`devm_add_action_or_reset` **已自动调用** `devm_pci_irq_release(state)` 完成向量与 ISR 回滚，因此只需 `devm_kfree(&pdev->dev, state)` 并直接返回错误码（不二次调用 release）。
   - 成功后通过 `pci_irq_vector_info(pdev, 0U, &arch_irq, NULL)` 填充 `state->irq_id` 与 `state->mode`（`pdev->msi.mode`），当 `pdev->dev.registered` 时向 `pdev->dev` 注册 `RESOURCE_IRQ`（`flags = is_msix ? 0x2U : 0x1U`），并填充 `out_info`（含 `handle = state`）。
   - 若向量分配或 `pci_irq_request` 失败，清理已分配向量后落入 Tier 2。
4. **Tier 2：INTx via GSI**（当 `flags & PCI_IRQ_FLAG_INTX` 非零）：
   - 调用 `pci_route_gsi(pdev, &gsi)`；
   - 调用 `arch_irq_register_gsi(gsi, (arch_gsi_handler_fn)handler, ctx, name)`（两者函数指针签名完全一致）；
   - 调用 `pci_set_intx(pdev, true)`；
   - 通过 `devm_add_action_or_reset(&pdev->dev, devm_pci_irq_release, state)` 注册统一释放动作；若失败（`-ENOMEM`），`devm_add_action_or_reset` 已执行 `devm_pci_irq_release(state)` 完成 `pci_set_intx(false)` 与 `arch_irq_unregister_gsi(gsi)` 回滚，只需 `devm_kfree(&pdev->dev, state)` 返回错误。
   - 成功后填充 `state->mode = PCI_IRQ_MODE_INTX`、`state->irq_id = gsi`，当 `pdev->dev.registered` 时向 `pdev->dev` 注册 `RESOURCE_IRQ`（`flags = 0x0U`），并填充 `out_info`（含 `handle = state`）。
5. **全部不可用**：调用 `devm_kfree(&pdev->dev, state)` 并返回 `-ENODEV`（调用方如 `xhci_pci` 可据此平滑降级至轮询模式）。
6. **释放回调 `devm_pci_irq_release()`**：
   - MSI/MSI-X 模式：先 `pci_irq_free(pdev, 0U)`，再 `pci_free_irq_vectors(pdev)`；
   - INTx 模式：先 `pci_set_intx(pdev, false)`，再 `arch_irq_unregister_gsi(gsi)`；
   - 所有状态标志清零，保证幂等。
7. **显式提前释放 `devm_pci_free_irq(pdev, handle)`**：
   - 校验 `!pdev || !handle` 后，调用 `devm_remove_action(&pdev->dev, devm_pci_irq_release, handle)`；若返回 `0`（确实属于该设备的活跃托管中断），再调用 `devm_pci_irq_release(handle)` 与 `devm_kfree(&pdev->dev, handle)`，确保幂等且无全局静态表。

---

### 3.4 `xhci_pci.c` 示范重构

利用上述三项原语简化 `kernel/driver/xhci_pci.c`：
1. **BAR0 映射**：`pci_map_bar_mmio(...)` → `devm_pci_map_bar_mmio(...)`。
2. **中断申请与释放**：删除 `xhci_pci_irq_devres`、`xhci_pci_devres_free_msi_vecs`、`xhci_pci_devres_free_msi_irq`、`xhci_pci_devres_disable_intx` 等近 90 行手工 MSI/INTx 样板代码，改用 `devm_pci_request_irq()` 与 `devm_pci_free_irq()`。
   - **严格 LIFO 顺序约束**：硬件级 `xhci_irq_disable` 清理动作必须在 `devm_pci_request_irq()` **成功之后**通过 `devm_add_action_or_reset()` 注册，确保 LIFO 卸载时严格先执行 `xhci_irq_disable(ctrl)` 静音硬件中断，再由 `devm_pci_irq_release()` 释放 PCI ISR / 向量 / INTx。
3. **隔离语义**：在 `xhci_probe()` 中将 `dctx->ctrl` 或相关托管资源标记 `devm_quarantine_retain_*()`，移除 `dctx->ctrl_quarantined` 手工标志，由 `devres_release_all()` 动态感知 `dev->quarantined` 完成安全保留。

---

## 4. 宿主机沙箱与测试设计

1. **`hosttests/mock/udm_sandbox.{h,c}`**：
   - 新增 `active_mmio_maps`、`total_mmio_maps`、`total_mmio_unmaps` 统计字段；
   - 实现 `arch_mmio_map` / `arch_mmio_unmap` 与 `pci_backend.unmap_mmio`，追踪每一次 MMIO 映射与解除映射，确保释放后 `active_mmio_maps == 0`；
   - 增加 `pci_alloc_irq_vectors` / `pci_irq_request` / `pci_irq_free` / `pci_free_irq_vectors` / `pci_irq_vector_info` 对 `devm_pci_request_irq` 的全模式支持（MSI-X 成功、MSI 降级、INTx 降级、全失败返回 `-ENODEV`、OOM 注入回滚）。
2. **`hosttests/cases/test_devres.c`**：
   - `test_devres_quarantine_retain_ptr_and_action`：验证正常路径全量释放（`quarantined_count == 0`）；隔离路径保留标记内存/动作（`quarantined_count == 2`）同时释放未标记的 IRQ 与普通 action；验证动态隔离（在 LIFO 释放中途由上层 action 调用 `device_quarantine()`，下层标记节点自动保留且无 UAF）；验证 `device_put()` 销毁锁后调用 `devres_quarantined_count()` 与 `devres_reclaim_quarantined_for_test()` 在 `CONFIG_KERNEL_LOCKDEP=1` + LSan 下全绿。
   - `test_devres_mmio_map_lifo_and_early_unmap`：验证 `devm_mmio_map` 正常 LIFO 解除、早释放 `devm_mmio_unmap`、OOM 回滚与无效参数校验。
3. **`hosttests/cases/test_udm_driver_sandbox.c`**：
   - `test_sandbox_devm_pci_irq_tiers`：覆盖 `devm_pci_request_irq` 的 MSI-X → INTx 降级、显式 `devm_pci_free_irq`、probe 失败自动回滚与 `HOST_SANITIZE=1` + `CONFIG_KERNEL_LOCKDEP=1` 校验。
   - `test_sandbox_devm_pci_iomap_and_quarantine`：结合 `devm_pci_map_bar_mmio` + `devm_pci_request_irq` + `devm_quarantine_retain_ptr` 验证驱动 `DEVICE_UNSAFE` 隔离后：IRQ 与 BAR MMIO 均已归零释放，控制器内存被安全保留且 ASan/LSan/Lockdep 全绿。

---

## 5. 验收标准

1. `make PROFILE=x86_64-clang check-test-catalog check-scenarios` 全绿。
2. 宿主机测试（含 `test_devres`、`test_udm_driver_sandbox`、`test_lockdep`、`test_udm_suite`、`test_serial_suite`、`test_xhci_suite`、`test_xhci_ext_suite`、`test_pci_driver_model`、`test_q8b_xhci_resources`）全绿。
3. `HOST_SANITIZE=1`（ASan + UBSan + LSan + 真实 `CONFIG_KERNEL_LOCKDEP=1`）下 `test_devres` 与 `test_udm_driver_sandbox` 全绿、零泄漏。
4. 双架构完整内核与镜像编译通过（`x86_64-clang` 与 `aarch64-clang`），并完成双架构 QEMU E2E 回归（`test-qemu-usb-boot`、`test-aarch64-usb-hid`）。
