# OSREF-4 Phase 4：平台与非 PCI UDM 驱动扩展 `devres` 实施计划

- **日期**: 2026-12-25
- **设计方案**: `docs/superpowers/specs/2026-12-25-osref4-platform-nonpci-devres-design.md`
- **目标分支**: `feat/osref4-platform-nonpci-devres`（基于 `origin/master` `2bafd75`）

## 分步提交计划

### Commit 1：`feat(virtio-blk): migrate virtio_blk DMA and quarantine lifecycle to UDM devres`
1. `kernel/driver/virtio_blk.c`:
   - 引入 `<device/devres.h>`。
   - 新增 `virtio_blk_devres_release_dma(void *data)`：调用 `free_blk_dma_pages(d)` 并清空 `d->mmio = NULL` 与 `vdev->dev.driver_data = NULL`。
   - 在 `virtio_blk_udm_probe()` 队列初始化成功后，使用 `devm_add_action(&vdev->dev, virtio_blk_devres_release_dma, vdev)` + `devm_quarantine_retain_action(...)` 注册托管清理；若 `devm_add_action` OOM，先 `bounded_transport_reset(vdev)` 再释放 DMA（超时则隔离并返回 `DEVICE_UNSAFE`）。
   - 精简 `block_device_register()` 失败回滚路径与 `virtio_blk_udm_remove()`：不再手工调用 `free_blk_dma_pages(d)` 或清空 `d->mmio`/`driver_data`，交由 UDM 核心 `devres_release_all()` 自动释放或在 `device_quarantine()` 后保留。
2. `hosttests/cases/test_virtio_blk_udm.c`:
   - 引入 `<device/devres.h>`，在安全注销路径断言 `devres_count == 0 && devres_quarantined_count == 0`，在 reset 超时隔离路径断言 `devres_count == 0 && devres_quarantined_count == 1`，并在测试收尾调用 `devres_reclaim_quarantined_for_test()` 以满足 LSan 零泄漏。
3. 验证：`TMPDIR=/tmp make -C hosttests run-test_virtio_blk_udm` 与 `HOST_SANITIZE=1`。

### Commit 2：`feat(xhci-platform): upgrade platform xHCI and rp1_xhci to devm_kzalloc, quarantine retain, and IRQ devres`
1. `kernel/driver/xhci_platform.c`:
   - `xhci_platform_prepare()` 当 `parent != NULL` 时改用 `devm_kzalloc(parent, sizeof(*ctrl))` + `devm_quarantine_retain_ptr(parent, ctrl)`，并以 `devm_add_action_or_reset` + `devm_quarantine_retain_action` 注册 `xhci_platform_devres_release_dma`（仅释放 DMA）。
   - `xhci_platform_start()` 在 `!ctrl->halted_confirmed || ctrl->dma_retained` 的 `DEVICE_UNSAFE` 路径，若 `ctrl->udm_parent != NULL` 调用 `device_quarantine(ctrl->udm_parent, ctrl)`。
2. `kernel/arch/aarch64/driver/rp1_xhci.c`:
   - 引入 `<device/devres.h>`，为 `udm_parent` 注册幂等 `devm_add_action_or_reset` 清理 `s_rp1_ctrls[index]` 与 `s_rp1_irq_handles[index]`（含 `rp1_irq_release(..., true)`），与 `rp1_xhci_platform_shutdown()` 复用同一幂等逻辑。
3. `kernel/arch/aarch64/driver/q8b_xhci.c`:
   - 引入 `<device/devres.h>`，在 `udm_parent != NULL` 绑定成功后注册幂等 `devm_add_action_or_reset` 清理 `s_q8b_ctrl`。
4. 验证：`test_xhci_suite`、`test_xhci_ext_suite`、`test_q8b_xhci_resources` 及 `HOST_SANITIZE=1`。

### Commit 3：`feat(platform-drivers): extend UDM devres to rp1_eth, q8b_sdhci, q8b_fan, and xhci_hid`
1. `kernel/arch/aarch64/driver/rp1_eth.c`:
   - 引入 `<device/devres.h>`，提取幂等 `rp1_eth_teardown_device(struct platform_device *pdev)`；若 `cadence_gem_remove(gdev) != 0`，调用 `device_quarantine(&pdev->dev, gdev)`。
   - 在 `rp1_eth_platform_probe()` 成功后注册 `devm_add_action_or_reset(&pdev->dev, rp1_eth_devres_cleanup, pdev)`。
   - 更新 `hosttests/cases/test_aarch64_rp1_eth.c` 增加 `devres` 自动解绑与移除失败隔离用例。
2. `kernel/arch/aarch64/driver/q8b_sdhci.c`:
   - 引入 `<device/devres.h>`，在 `q8b_sdhci_platform_probe()` 成功后绑定 `pdev->dev.driver_data = s_q8b_sd_dev` 并注册幂等 `devm_add_action_or_reset(&pdev->dev, q8b_sdhci_devres_cleanup, pdev)`。
3. `kernel/arch/aarch64/driver/q8b_fan.c`:
   - 引入 `<device/devres.h>`，在 `q8b_fan_platform_probe()` 成功后绑定 `pdev->dev.driver_data = s_q8b_fan_dev` 并注册幂等 `devm_add_action_or_reset(&pdev->dev, q8b_fan_devres_cleanup, pdev)`。
4. `kernel/driver/xhci_hid.c`:
   - 引入 `<device/devres.h>`，在 `xhci_hid_usb_probe()` 成功后注册 `devm_add_action_or_reset(&udev->dev, xhci_hid_devres_clear_drvdata, &udev->dev)`，由 `devres_release_all()` 自动清空 `driver_data`。
5. 验证：`test_aarch64_rp1_eth`、`test_sdhci_suite`、`test_fan_suite`、`test_usb_hotplug` 及 `HOST_SANITIZE=1`。

### Commit 4：`docs(osref4): add Phase 4 platform and non-PCI drivers devres spec, plan, and roadmap update`
1. 更新 `docs/roadmap.md` 中 `OSREF-4` 行，记录 Phase 4 平台/非 PCI 驱动全量扩展与验证指标。
2. 提交设计方案、实施计划与 `docs/roadmap.md`。
3. 导出 4 个补丁至 `osref4-phase4-platform-nonpci-devres-patches.tar.gz` 与 `APPLY.md`。
