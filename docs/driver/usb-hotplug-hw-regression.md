# OS01 USB 热插拔与动态挂载实机回归清单与日志归档（USBHP-5）

本文档用于归档 `USBHP-1`–`USBHP-5` 在真实物理硬件（Raspberry Pi 5 与 x86_64 Ryzen 7845HX）上的 USB 热插拔、供电波动与动态挂载回归测试结果。

## 1. 测试平台矩阵

| 平台 | 主控 / 总线 | 中断模式预期 | 测试日期 | 内核提交 | 结论 |
| --- | --- | --- | --- | --- | --- |
| Raspberry Pi 5 (aarch64) | RP1 xHCI (`rp1_xhci`) | `platform` (RP1 MSI/GIC) | _待填写_ | _待填写_ | ⏳ 待实机执行 |
| x86_64 (Ryzen 7845HX) | PCIe xHCI (`xhci_pci`) | `msix` / `msi` | _待填写_ | _待填写_ | ⏳ 待实机执行 |

## 2. 必测用例清单

### 2.1 中断驱动与空闲零唤醒（USBHP-4）
1. 启动进入 shell，确认 `/proc/devices` 包含 xHCI IRQ 资源。
2. 读取 `/proc/usbstat`，记录初始 `irq_mode`、`irq_count`、`irq_wakes`、`timer_wakes`、`poll_fallbacks`。
3. 静置 10 秒再次读取 `/proc/usbstat`，确认 `timer_wakes` 增量接近 0（无活跃 Hub 时为 0）且 `poll_fallbacks=0`。

### 2.2 HID 键鼠热插拔（USBHP-1 / USBHP-2）
1. 物理插入 USB 键盘/鼠标，检查 `/dev/usb/` 新增拓扑节点，输入按键/移动指针响应正常。
2. 物理拔出再重新插入至少 3 轮，确认无按键卡死（anti-sticking 生效）、无内核错误日志。

### 2.3 多级 USB Hub 级联热插拔（USBHP-2）
1. 插入外置 USB Hub，再向 Hub 下游端口插入键盘 + U 盘。
2. 确认 `/dev/usb/<bus>-<root>.<port>` 拓扑路径正确生成。
3. **直接拔掉上游 Hub**，确认所有下游 `/dev/usb/*` 与 `/dev/usb*` 块设备被递归清理，无悬挂引用或 panic。

### 2.4 U 盘动态挂载、文件读写与意外拔盘降级（USBHP-3 / USBHP-5）
1. 插入多品牌 U 盘（FAT32 / ext2 分区），检查 `/dev/usba`、`/dev/usba1` 自动出现。
2. 执行正常生命周期：
   ```sh
   mkdir -p /mnt/usb
   mount /dev/usba1 /mnt/usb
   cat /proc/mounts
   echo "os01-hw-test" > /mnt/usb/test.txt
   cat /mnt/usb/test.txt
   umount /mnt/usb
   ```
3. 物理拔出后重新插入并再次挂载，确认 `test.txt` 持久化成功。
4. **未卸载直接物理拔盘**：
   - 在已挂载状态下直接拔出 U 盘；
   - 确认系统不 panic，访问 `/mnt/usb/test.txt` 返回 I/O 错误（`-EIO`）；
   - 执行 `umount -f /mnt/usb` 成功清理 `/proc/mounts`；
   - 重新插入 U 盘并再次 `mount /dev/usba1 /mnt/usb` 恢复正常读写。

### 2.5 供电波动 / 接触不良压力
1. 快速半插/重插 U 盘或外置 Hub，检查 `/proc/dmesg` 中去抖（100ms PSC debounce）与错误恢复日志，确认控制器未进入不可恢复状态。

## 3. 实机日志归档区

### 3.1 Raspberry Pi 5 实机日志
> _在此粘贴 `/proc/usbstat`、`/proc/mounts` 与 `/proc/dmesg` 关键摘录。_

### 3.2 x86_64 (Ryzen 7845HX) 实机日志
> _在此粘贴 `/proc/usbstat`、`/proc/mounts` 与 `/proc/dmesg` 关键摘录。_
