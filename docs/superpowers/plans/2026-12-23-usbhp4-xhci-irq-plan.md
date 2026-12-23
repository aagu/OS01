# USBHP-4: xHCI 中断驱动化实施计划

- **分支**: `feat/usbhp4-xhci-irq` (基于 `origin/master` `649a0dd`)
- **对应规格**: `docs/superpowers/specs/2026-12-23-usbhp4-xhci-irq-design.md`

## 分步提交计划

### Commit 1: 设计规格与实施计划
- 新增 `docs/superpowers/specs/2026-12-23-usbhp4-xhci-irq-design.md`
- 新增 `docs/superpowers/plans/2026-12-23-usbhp4-xhci-irq-plan.md`

### Commit 2: 核心 xHCI 中断基础设施与 PCI/平台接入
- `kernel/include/driver/xhci.h`: 新增 `enum xhci_irq_mode`、`XHCI_STS_EINT`、`XHCI_IMOD_DEFAULT`、`XHCI_IRQ_SILENT_FALLBACK_THRESHOLD`，扩展 `struct xhci_controller` 中断字段与 API (`xhci_irq_enable`, `xhci_irq_disable`, `xhci_irq_handle`, `xhci_irq_fallback_to_poll`, `xhci_irq_mode_name`, `xhci_psc_next_deadline_ns`, `xhci_ctrl_has_active_hub`)。
- `kernel/driver/xhci.c`:
  - 初始化 `ctrl->event_wq`。
  - 实现 `xhci_irq_enable()` / `xhci_irq_disable()` / `xhci_irq_handle()` / `xhci_irq_fallback_to_poll()`。
  - 在 `xhci_unpublish_controller()` 中先关闭硬件中断再停止控制器。
  - 在 `xhci_poll_event_internal()` 中接入中断驱动等待与静默中断自动降级门禁。
  - 实现 `xhci_psc_next_deadline_ns()` 与 `xhci_ctrl_has_active_hub()` 供热插拔工作线程决策睡眠时长。
- `kernel/driver/xhci_pci.c`:
  - 实现三级 PCI 中断接入 (`MSI-X/MSI -> INTx -> Poll`)，向 UDM `&pdev->dev` 添加 `RESOURCE_IRQ`，在 `xhci_remove()` / `xhci_shutdown()` 中完整释放。
  - 通过 `#ifdef OS01_HOST_TEST` 兼容现有宿主测试链接隔离。
- `kernel/include/arch/aarch64/rp1_xhci.h` & `kernel/arch/aarch64/driver/rp1_xhci.c`:
  - 增加可选平台中断源绑定 (`rp1_irq_prepare`/`rp1_irq_commit` `RP1_IRQ_EDGE_RISING`) 与 `RESOURCE_IRQ` 注册，缺省安全回退轮询。

### Commit 3: 事件驱动热插拔线程与 `/proc/usbstat`
- `kernel/driver/xhci_hotplug.c` & `kernel/include/driver/xhci.h`:
  - 实现 `xhci_hotplug_notify_irq()`、`xhci_hotplug_next_wait_ns()` 与 `xhci_hotplug_stats_get()`。
  - 改造 `xhci_hotplug_worker_fn()`：空闲全中断模式无限期阻塞在 `s_hotplug_wq`（零定时器唤醒），PSC 防抖/Hub 轮询/轮询模式控制器使用无丢失唤醒的限时等待。
- `kernel/fs/procfs.c`:
  - 新增 `/proc/usbstat` (`PROCFS_TYPE_USBSTAT`)，输出 `irq_wakes`/`timer_wakes`/`irq_events`/`poll_fallbacks` 及各控制器中断状态。

### Commit 4: 宿主单元测试与双架构 QEMU QMP E2E
- `hosttests/cases/test_usb_hotplug.c`: 新增 `USBHP-4` 单元测试（ISR 应答与共享 INTx 过滤、空闲无限期睡眠与 PSC/Hub/Poll 限时策略、无丢失唤醒、静默中断自动降级轮询）。
- `qemutests/usb_hotplug_e2e.py`: 增加 Phase 0/4 验证 `/proc/devices` xHCI `res irq`、`/proc/usbstat` 中断模式与空闲零定时器唤醒、以及热插拔前后 `irq_count`/`irq_wakes` 递增。
- 运行全量宿主测试、catalog/scenario 检查、`KERNEL_LOCKDEP=1` 构建、多架构内核构建与双架构 QEMU QMP E2E。

### Commit 5: 更新 Roadmap 并导出补丁
- 更新 `docs/roadmap.md` 中 `USBHP-4` 状态为已完成。
- 导出 `git format-patch 649a0dd..HEAD` 压缩包并在临时 worktree 中验证 `git am`。
