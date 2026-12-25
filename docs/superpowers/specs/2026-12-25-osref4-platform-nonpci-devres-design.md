# OSREF-4 Phase 4：平台与非 PCI UDM 驱动全量扩展 `devres` 设计方案

- **日期**: 2026-12-25
- **基准提交**: `2bafd75` (`origin/master`)
- **关联路线图**: `docs/roadmap.md` — `OSREF-4`（UDM 设备托管资源 `devres` 与宿主机驱动沙箱）

## 1. 背景与目标

在 `OSREF-4` v1、Phase 2 与 Phase 3 完成后，UDM `devres` 核心（`devm_kzalloc`、`devm_add_action_or_reset`、`devm_request_irq`、`devm_mmio_map`、`devm_quarantine_retain_ptr`/`action`）与全部跨架构 PCI 驱动（`xhci_pci`、`pvpanic`、`ahci`、`e1000`、`virtio_pci` + `virtio_net_pci`）均已纳入托管生命周期。

本阶段（Phase 4）覆盖内核中其余 **全部已注册 UDM 的平台总线、VirtIO 总线与 USB 总线驱动**，实现跨总线 100% UDM 驱动 `devres` 覆盖，同时严格保持既有硬件 bringup 时序、reset-before-free 约束与 `DEVICE_UNSAFE` DMA 隔离语义不变。

## 2. 范围盘点（全量非 PCI UDM 驱动）

| 总线 | 驱动文件 | 现状 | Phase 4 改造内容 |
|---|---|---|---|
| **VirtIO** | `kernel/driver/virtio_blk.c` | 手工在 `probe` 失败回滚与 `remove` 中重复执行 `free_blk_dma_pages()` / `driver_data = NULL` | 队列建立后注册 `devm_add_action` + `devm_quarantine_retain_action` 托管 DMA 页释放与 `driver_data` 清理；`probe` 失败回滚与 `remove` 仅执行 `bounded_transport_reset()`（失败时调 `device_quarantine()`），由 UDM 核心 `devres_release_all()` 自动决定释放或保留 |
| **Platform (xHCI)** | `kernel/driver/xhci_platform.c` | v1 仅用裸 `kmalloc` + 单一 `devm_add_action_or_reset` 释放，未用 Phase 2 的 `devm_kzalloc` + `devm_quarantine_retain_*` 与 `device_quarantine()` | `parent != NULL` 时改用 `devm_kzalloc` + `devm_quarantine_retain_ptr(ctrl)` 与 `devm_add_action_or_reset` + `devm_quarantine_retain_action` 释放 DMA；在 `DEVICE_UNSAFE` 路径显式调用 `device_quarantine(ctrl->udm_parent, ctrl)`；保留 `parent == NULL` 直调兼容路径 |
| **Platform (RPi5 xHCI)** | `kernel/arch/aarch64/driver/rp1_xhci.c` | RP1 平台中断句柄（`s_rp1_irq_handles[i]`）与 `s_rp1_ctrls[i]` 仅在 `shutdown` 手工释放 | 为 `udm_parent` 注册幂等 `devm_add_action_or_reset` 托管 `rp1_irq_release()` 与槽位指针清理，与 `rp1_xhci_platform_shutdown()` 协同幂等 |
| **Platform (Q8B xHCI)** | `kernel/arch/aarch64/driver/q8b_xhci.c` | `s_q8b_ctrl` 仅在 `shutdown` 清理 | 注册幂等 `devm_add_action_or_reset` 在解绑/释放时清理 `s_q8b_ctrl` |
| **Platform (RPi5 Eth)** | `kernel/arch/aarch64/driver/rp1_eth.c` | `cadence_gem_remove()` 与 `driver_data` 仅在手工 `remove` 中清理 | 在 `rp1_eth_platform_probe` 成功后注册幂等 `devm_add_action_or_reset` 托管 `cadence_gem_remove()` 与指针清理；若移除返回非 0（设备不安全/忙）则调用 `device_quarantine(&pdev->dev, gdev)` |
| **Platform (Q8B SDHCI)** | `kernel/arch/aarch64/driver/q8b_sdhci.c` | `sd_card_shutdown()` 与 `sdhci_adma2_fini()` 仅在 `shutdown` 执行，无 `devres` / `remove` 托管 | 增加 `q8b_sdhci_attach_with_parent()`，绑定 `pdev->dev.driver_data` 并注册幂等 `devm_add_action_or_reset` 托管 `sd_card_shutdown()` 与 `sdhci_adma2_fini()` |
| **Platform (Q8B Fan)** | `kernel/arch/aarch64/driver/q8b_fan.c` | `fan_shutdown()` 仅在 `shutdown` 执行，无 `driver_data` 与 `devres` | 绑定 `pdev->dev.driver_data = s_q8b_fan_dev` 并注册幂等 `devm_add_action_or_reset` 托管 `fan_shutdown()` 与状态清理 |
| **USB (HID)** | `kernel/driver/xhci_hid.c` | `xhci_hid_usb_disconnect` 手工清空 `udev->dev.driver_data` | 在 `xhci_hid_usb_probe` 成功后注册 `devm_add_action_or_reset` 自动清空 `udev->dev.driver_data`（与 `serial_udm.c` 保持一致） |

> 注：`kernel/driver/serial_udm.c` 已在 v1 完成 `devm_add_action_or_reset` 迁移，且静态 `uart_port` 刻意在 remove/shutdown 保留以保证 panic 串口输出安全，本阶段无需重复修改。

## 3. 关键不变量与安全约束

1. **Reset-Before-Free（`virtio_blk`）**：`virtio_blk_udm_probe` 在 `block_device_register()` 失败返回错误前、`virtio_blk_udm_remove` 返回前均已完成 `bounded_transport_reset(vdev)`。若 reset 成功，随后 UDM 核心调用的 `devres_release_all(&vdev->dev)` 才执行 `free_blk_dma_pages(d)`；若 reset 超时失败，`device_quarantine(&vdev->dev, d)` 将 `vdev->dev.quarantined` 置 `true`，`devres_release_all()` 将带 `RETAIN_ON_UNSAFE` 标记的 DMA 释放节点移至 `devres_quarantined_head` 而不释放物理页。若注册 `devm_add_action` 本身 OOM，先执行 `bounded_transport_reset(vdev)` 再释放 DMA 页。
2. **Platform xHCI `DEVICE_UNSAFE` 隔离**：`xhci_platform_prepare` 在 `parent != NULL` 时以 `devm_kzalloc` 分配 `ctrl` 并打 `devm_quarantine_retain_ptr`，随后注册带 `devm_quarantine_retain_action` 的 `xhci_platform_devres_release_dma`。`xhci_platform_start` 在固件运行中停机失败、reset 未确认停机、run/stop 失败等 `DEVICE_UNSAFE` 路径若 `!ctrl->halted_confirmed || ctrl->dma_retained`，调用 `device_quarantine(ctrl->udm_parent, ctrl)`，确保 `devres_release_all()` 既不释放 DMA 也不 `kfree(ctrl)`。
3. **非 PCI 平台驱动 `shutdown` / `remove` 幂等性**：`rp1_xhci`、`q8b_xhci`、`rp1_eth`、`q8b_sdhci`、`q8b_fan` 的 `devres` 清理回调与 `shutdown`/`remove` 共享幂等清理函数（置空静态句柄/指针），避免二次释放或关机路径冲突。
4. **Boot-Time MMIO 边界**：`rp1_xhci`、`rp1_eth`、`q8b_xhci`、`q8b_sdhci`、`q8b_fan` 的 MMIO 窗口均由早期 `aarch64_boot_mmio_map()` 映射到直接映射区（`ARCH_PAGE_OFFSET + pa`），本阶段不强行改动早期页表映射路径，仅托管驱动运行期实例、DMA、IRQ 与子系统注册状态。

## 4. 验证策略

- **宿主机单元测试**：`test_virtio_blk_udm`、`test_aarch64_rp1_eth`、`test_xhci_suite`、`test_xhci_ext_suite`、`test_q8b_xhci_resources`、`test_sdhci_suite`、`test_fan_suite`、`test_usb_hotplug`、`test_devres`、`test_udm_suite`、`test_udm_driver_sandbox`、`test_serial_suite`、`test_lockdep`。
- **Sanitizer 回归（`HOST_SANITIZE=1`）**：`test_virtio_blk_udm`、`test_aarch64_rp1_eth`、`test_devres`、`test_udm_driver_sandbox`、`test_xhci_ext_suite`（ASan + UBSan + LSan + Lockdep 零报错、零泄漏）。
- **元数据与一致性门禁**：`check-test-catalog`、`check-scenarios`。
- **双架构构建与 QEMU E2E**：
  - `x86_64-clang`：`build/kernel/kernel.bin` + `test-qemu-usb-boot`
  - `aarch64-clang`：`build/kernel/kernel.elf`（统一多平台内核 + 入口/符号门禁）+ `test-aarch64-usb-hid` + `test-aarch64-pci-msi`
