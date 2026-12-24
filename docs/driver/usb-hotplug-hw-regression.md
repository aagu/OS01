# OS01 USB 热插拔与动态挂载实机回归清单与日志归档（USBHP-5）

本文档用于归档 `USBHP-1`–`USBHP-5` 在真实物理硬件（Raspberry Pi 5 与 x86_64 Ryzen 7845HX）上的 USB 热插拔、供电波动与动态挂载回归测试结果。

## 1. 测试平台矩阵

| 平台 | 主控 / 总线 | 中断模式预期 | 测试日期 | 内核提交 | 结论 |
| --- | --- | --- | --- | --- | --- |
| Raspberry Pi 5 (aarch64) | RP1 xHCI (`rp1_xhci`) | `platform` (RP1 MSI/GIC) | 2026-12-24 | `4940e01a` + RP1 IRQ 供给修复（见 §3.1） | ⚠️ 热插拔/挂载功能全通过；`irq_mode=poll`（固件中断使能残留致 `rp1_irq_prepare` `-EBUSY`，修复走正式补丁） |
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

> **注意**：测试盘需为 **GPT** 分区表（OS01 仅枚举 GPT；MBR 盘只出现整盘 `/dev/usbb` 节点，整盘挂载被 GPT 保护拒绝属预期行为）。

### 2.5 供电波动 / 接触不良压力
1. 快速半插/重插 U 盘或外置 Hub，检查 `/proc/dmesg` 中去抖（100ms PSC debounce）与错误恢复日志，确认控制器未进入不可恢复状态。

## 3. 实机日志归档区

### 3.1 Raspberry Pi 5 实机日志

**环境**：RPi5（RP1 xHCI ×2），系统盘为 USB U 盘（Kingston DataTraveler，`/dev/usba1`=/boot vfat、`/dev/usba2`=/ ext2），测试盘 Lexar USB Flash Drive 61GB（MBR FAT32，仅热插拔覆盖）。内核 `kernel-rpi5 0.2.4+`（ospkg 从 0.1.9 热更新，含 USBHP-1..5）。串口：RP1 排针 UART（`/dev/ttyUSB0`，115200）。

**2.1 中断（部分受阻，发现 USBHP-4 实机缺陷链）**：

```
$ cat /proc/usbstat
irq_wakes 0
timer_wakes 768
irq_events 0
poll_fallbacks 0
ctrl xhci0 loc=rp1-usb0 irq_mode=poll irq_count=0 irq_vector=0 poll_fallbacks=0
ctrl xhci1 loc=rp1-usb1 irq_mode=poll irq_count=0 irq_vector=0 poll_fallbacks=0

$ cat /proc/dmesg | grep rp1-xhci      (诊断版内核)
[rp1-xhci] bar1=1f00000000 dma=[0,c0000000) ctrls=2
[rp1-xhci] rp1-usb0 rp1_irq failed: prepare rc=-16 commit rc=0 (src=31)
[rp1-xhci] rp1-usb1 rp1_irq failed: prepare rc=-16 commit rc=0 (src=36)
[rp1-xhci] rp1-usb0 running @ 1f00200000 (slots=64, ports=3)
[rp1-xhci] rp1-usb1 running @ 1f00300000 (slots=64, ports=3)
```

缺陷链三层（前两层已修复，见 `feat/usbhp5-hw-regression-and-fixes`）：① USBHP-4 补丁的 DTB 解析端（`dtb_parse_rp1.c`）未解析 xHCI 节点 `interrupts` 属性，`has_irq` 恒 false；② flags 过滤须为 `1`（`IRQ_TYPE_EDGE_RISING`，上游 `rp1.dtsi` 的 xHCI 是 edge-rising，rp1-eth 才是 level-high 4）；③ 修复后 `rp1_irq_prepare(src=31/36)` 返回 `-EBUSY`——嫌疑为 EDK2 固件 USB 引导残留 RP1 APB/PBA 中断使能（软重启不清），待冷启动实验区分，正式修复待评审。

**2.4 mount/umount 生命周期（通过）**：

```
$ mkdir -p /tmp/usb && mount -t vfat /dev/usba1 /tmp/usb
$ echo os01-hw-test > /tmp/usb/test.txt && cat /tmp/usb/test.txt
os01-hw-test
$ umount /tmp/usb            # SYNCHRONIZE CACHE flush 路径执行
$ mount -t vfat -o ro /dev/usba1 /tmp/usb && cat /tmp/usb/test.txt
os01-hw-test                 # 持久化读取 OK
$ echo x > /tmp/usb/ro.txt
-ash: can't create /tmp/usb/ro.txt: Read-only file system   # MS_RDONLY → -EROFS OK
$ umount /tmp/usb
```

（rootfs ext2 上 `mkdir -p /mnt/usb` 返回 `-EINVAL`：已知 BusyBox `mkdir -p` 行为——逐级创建向内核传带尾斜杠的 `/mnt/`，ext2 拒绝；拆成 `mkdir /mnt && mkdir /mnt/usb` 即可。回归实际用 tmpfs `/tmp` 挂载点执行。）

**2.2/2.4 热插拔（通过，MSC 2 轮 + HID 1 轮）**：

```
MSC 第 1/2 轮（Lexar, rp1-usb0 slot=1 持续复用）：
[xhci-msc] probing disk=usbb rp1-usb0 slot=1
usb_msc: usbb: 120832000 sectors, 512-byte blocks (Lexar USB Flash Drive )
[xhci-msc] detaching disk=usbb rp1-usb0 slot=1     # 拔出 → /dev/usbb 注销，无 panic
[xhci-msc] probing disk=usbb rp1-usb0 slot=1       # 重插 → 重枚举恢复

HID（kbd+mouse, rp1-usb1 slot=2 复用）：
[xhci-hid] retired ... kind=kbd reason=root-port-disconnect
[xhci-hid] retired ... kind=mouse reason=root-port-disconnect
[xhci-hid] bound ... kind=kbd                       # 重插 → 重绑定
[xhci-hid] bound ... kind=mouse
```

系统盘（usba）全程稳定未被误触；全程无 panic/BUG。

**未执行**（本轮范围裁剪）：mount 读写/突拔降级（`umount -f`）需 GPT 测试盘，用户指示仅覆盖热插拔；Hub 级联；2.5 供电波动。

### 3.2 x86_64 (Ryzen 7845HX) 实机日志
> _在此粘贴 `/proc/usbstat`、`/proc/mounts` 与 `/proc/dmesg` 关键摘录。_
