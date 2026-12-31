# 驱动程序系统

本系统实现了多种硬件驱动程序，包括键盘、PS/2 鼠标、串口、定时器和实时时钟等。

## ARCH-9 驱动模型（PCI 总线 + `pci_driver` + `net_device` + 块层解耦）

ARCH-9 引入统一的驱动模型：

* **PCI 总线抽象** — `kernel/bus/pci/` 提供架构无关的 PCI 核心
  （`pci_enumerate` / `pci_bind_all` / `pci_match_id` / `pci_register_driver`）；
  每个驱动通过 `PCI_DRIVER_DECLARE()` 把 `struct pci_driver` 写入
  `.pci_drivers` 链接段，PCI 核心按 `id_table` 匹配并调用 `probe`。
* **网络设备抽象** — `kernel/net/device.c` 暴露 `struct net_device_ops`
  （`xmit` / `poll_rx` / `get_link` / `stop`），e1000 与 virtio-net 注册
  自己的实例，通过 `net_device_register` / `net_device_poll_all`
  / `net_service_ready` 与 lwIP 适配器协作。
* **块层解耦** — `kernel/block/blockdev.c` 通过 `block_device_ops`
  接受注册，AHCI 不再内嵌通用块层。

### 启动顺序（ARCH-9 修复 Task 9）

`kernel/device/boot.c` 是统一的协调器：

```
device_core_init
    └── net_device_init              # 分配 net_device 槽位
        └── pci_enumerate            # 走 .pci_drivers 段，按 id_table 匹配
            └── pci_bind_all
                └── 每个 NIC 的 probe → net_device_register
net_lwip_start                       # 注册 ONLINE 状态，DHCP 启动
```

`smp_boot_aps` 在 `device_core_init` 之后调用，确保 SMP 看到的 net_device
列表与 BSP 一致。

### 公共接口（HEAD）

| 头 | 接口 | 用途 |
|----|------|------|
| `kernel/include/bus/pci/pci.h` | `pci_enumerate`、`pci_bind_all`、`pci_match_id`、`pci_register_driver`、`pci_bar_window`、`pci_iomap_range`、`pci_set_bus_master`、`pci_route_gsi` | 驱动注册与 PCI 总线访问 |
| `kernel/include/bus/pci/driver.h` | `PCI_DRIVER_DECLARE(driver)`、`.pci_drivers` 段 | 驱动声明 |
| `kernel/include/net/device.h` | `net_device_register`、`net_device_poll_all`、`net_service_ready`、`net_default_ipv4` | NIC 与 lwIP 适配器协作 |
| `kernel/include/net/lwip.h` | `net_lwip_start` | lwIP 适配器（统一多网卡） |
| `kernel/include/block/blockdev.h` | `block_device_register`、`block_device_read`、`block_device_write` | 块设备注册与读写 |
| `kernel/include/device/device.h` | `device_quarantine`、设备状态枚举 | 设备生命周期 |

### 错误状态

* `DEV_UNBOUND` — 驱动声明存在但 `id_table` 与枚举到的设备不匹配（`pci_match_id` 返回 `NULL`）。
* `DEV_PROBE_FAILED` — `probe` 返回非 0；驱动状态保留 UNBOUND，PCI 核心继续枚举其它设备。
* `DEV_QUARANTINED` — `device_quarantine` 后状态；资源已回收但保留以避免重复探测。
* `ENETDOWN` — `socket(AF_INET, ...)` 时若默认 netif 仍未 ONLINE，返回 `-ENETDOWN`（非 ONLINE 不创建 socket）。
* `NET_SERVICE_NOT_READY` — `tcpip_init` 之前 lwIP 适配器未就绪；socket 路径通过 `net_service_ready()` 检查。

### POLL 限制

每张 NIC 在每次轮询循环最多消耗 64 个 RX 包；轮询由 `net_device_poll_all`
统一调度，每个实例均摊预算。`net_poll_rx` 在 tcpip 线程上下文调用，由
`sys_arch_mbox_fetch` 的锁-free sweep 触发（50 ms idle wakeup）。
GSI 冲突时 NIC 自动 fallback 到 `NIC_POLL`；该路径是 *真实的已被占槽拒绝*：
`register_irq` 自然失败，驱动不再尝试占用槽位，也不修改第一卡的路由。

### QEMU 静态地址兜底

只有默认 netif（`net_default_ipv4()`）走 `10.0.2.15/24` 的兜底；
非默认 netif 在 DHCP 成功前不创建 socket。QEMU 静态地址兜底**不**作用于
次要 NIC。

### UDM-1 核心对象、资源模型与多总线协调器（2026-12-06）

在 ARCH-9 一期基础上，设备核心升级为架构中立、零堆分配的统一驱动模型底座：

* **统一硬件资源（`kernel/include/device/resource.h`）**：定义 `struct resource`（`RESOURCE_MMIO` / `RESOURCE_PIO` / `RESOURCE_IRQ` / `RESOURCE_DMA` 及 `RESOURCE_F_*` 属性位），每设备内联 `resources[DEVICE_MAX_RESOURCES]`（上限 8），提供 `device_add_resource()` / `device_get_resource()` / `device_get_resource_by_name()` / `device_resource_count()`。
* **核心对象与拓扑（`kernel/include/device/device.h` + `kernel/device/core.c`）**：`struct device` 扩展 `bus`/`driver`/`dev_class`/`driver_data`/`bus_data`、侵入式父子链表（`parent`/`children_head`/`sibling_next`）与原子引用计数（`device_get`/`device_put`/`device_refcount`）；`device_quarantine()` 标记隔离后在引用归零时抑制 `release()` 回调，保留 `retained_owner`；`device_class` 的 `dev_add` 失败自动回滚设备注册与父引用计数。
* **多总线协调器（`kernel/device/boot.c`）**：抽象 `struct bus_type`（`enumerate` / `match` / `probe` / `remove` / 可选 `bind_all` 与 `tally_summary`），`device_boot_init()` 统一遍历所有通过 `bus_register()` 注册的总线（当前内置过渡性 `pci` 适配器，UDM-2 迁入 `kernel/bus/pci/`），聚合跨总线 `device_boot_summary` 并在任意总线返回 `DEVICE_UNSAFE` 时触发 `device_fail_unsafe()`。

### UDM-2 多总线并网（PCI / Platform / USB / VirtIO，2026-12-06）

在 UDM-1 核心底座上，四类主干总线全部统一为 `struct bus_type` 并接入 `device_boot_init()` 协调器，`kernel/device/boot.c` 不再包含任何单总线硬编码：

* **PCI 总线（`kernel/bus/pci/bus.c`）**：接管 `pci_bus_type_get()` / `pci_bus_init()`，实现标准 `match`/`probe`/`remove`/`shutdown` 回调（`.bind_all = NULL`，由 `device/core.c` 的 `bus_bind_all()` 统一按 `exact(2) > class(1)` 优先级绑定）；`pci_register_driver()` / `pci_bind_all()` 作为薄 UDM 委托保留 `.pci_drivers` 段与 `PCI_DRIVER_DECLARE` 兼容，设备以单引用所有权（无额外 `device_get()`）注册至 UDM 并将有效 BAR（PIO / MMIO32 / MMIO64）镜像至 `pci_device->dev.resources[]`。
* **Platform 总线（`kernel/include/bus/platform/platform.h` + `kernel/bus/platform/core.c`）**：支持 DTB `compatible` 表与 ACPI `_HID` 表双匹配、`PLATFORM_DEV_F_FW_CONFIGURED` / `PLATFORM_DEV_F_DMA_COHERENT` 标志与标准 `probe`/`remove` 生命周期。
* **USB 总线（`kernel/include/bus/usb/usb.h` + `kernel/bus/usb/core.c`）**：抽象 `struct usb_interface_device` 与 `struct usb_driver`，支持 VID/PID 精确匹配及 `USB_ID_ANY_*` 通配符下的 Interface Class / SubClass / Protocol 匹配与 `disconnect()` 回调。
* **VirtIO 总线（`kernel/include/bus/virtio/virtio.h` + `kernel/bus/virtio/core.c`）**：通过 `struct virtio_transport_ops`（特性协商、状态读写、复位、配置空间读写、队列通知）彻底解耦 MMIO 与 PCI 传输层，同一 `virtio_driver` 可跨传输层直接复用。

### UDM-3 五大设备类、devfs 自动发布与 Inspect 诊断快照（2026-12-06）

在 UDM-1/2 之上，设备类核心统一接管 `/dev` 节点发布并向用户态导出只读设备树快照：

* **五大标准设备类（`kernel/include/device/class.h` + `kernel/device/class.c`）**：预注册 `tty`、`block`、`net`、`input`、`display` 五个类；驱动通过 `device_class_bind_node()` 声明相对 `/dev` 路径与字符/块设备操作表，在 `devfs` 就绪前自动暂存、就绪后由 `device_class_publish_all()` 幂等发布，就绪后的新注册设备即时发布，注销时自动清理。
* **Inspect 风格只读诊断快照（`kernel/include/device/inspect.h` + `kernel/device/inspect.c` + `/proc/devices`）**：`device_inspect_format()` 以零堆分配、有界缓冲区按层级输出 `Version: 1`、总线/设备状态汇总、`root_diag`（记录根设备发现/挂载阶段、来源、候选数、选中磁盘/分区与最近错误）及完整父子设备树、资源表与已发布 `/dev` 路径；同时通过 `kernel/fs/procfs.c` 暴露只读 `/proc/devices` 节点。

### UDM-4 动态热插拔与设备树电源管理（2026-12-06）

在 UDM-1..3 底座上补齐安全热拔出与 ACPI S3 电源管理调度（`kernel/include/device/pm.h` + `kernel/device/pm.c`）：

* **安全热拔出与 fd 优雅降级**：`device_open_acquire()` / `device_open_release()` 维护原子 `active_users` 并叠加结构引用计数；`device_hot_unplug()` 立即置位 `removing`（后续打开/访问返回 `-ENODEV`）、自底向上递归卸载子设备树并调用 `remove()` 与类清理，设备对象保持存活直至所有已打开句柄关闭才触发 `release()`；被 `device_quarantine()` 隔离的设备继续抑制 `release()`。
* **设备树电源管理（ACPI S3 衔接）**：`device_pm_suspend_tree()` / `device_pm_suspend_all()` 严格自底向上（子先于父）调度 `driver->suspend()`，任意节点失败立即按逆序（自顶向下）自动回滚恢复已挂起节点；`device_pm_resume_tree()` / `device_pm_resume_all()` 严格自顶向下（父先于子）调度 `driver->resume()`；挂起态设备拒绝新打开（`-EAGAIN`），并同步导出至 `/proc/devices`（`pm=`、`opens=`、`removing`）。
* **并发前置条件（生产接入前必读）**：当前 `device/core.c` 全局注册表（`s_devices`/`s_buses`/`s_drivers`/`s_classes`）与 `device/pm.c` 静态回滚日志 `s_pm_log` 均按单线程引导/串行 PM 语境设计（无锁、非重入）；接入运行时 IRQ/任务上下文 USB 热拔出前，须补齐注册表自旋锁并保持驱动 `disconnect()` 后 ops 安全返回 `-ENODEV`。

### UDM 生产接线（2026-12-06）

在 UDM-1..4 底座上完成全链路生产接线：

* **注册表并发与生命周期门禁（`kernel/device/{core,class,pm}.c`）**：`s_registry_lock` 与 `s_class_lock` 使用 IRQ-save 自旋锁保护全局表与类槽位；`device_for_each()` / `device_for_each_child()` 基于 `reg_seq` 安全遍历；`device_find_by_name()` 返回时持有引用（调用方 `device_put()`）；`bus_bind_device()` 支持单设备定向绑定；`device_lifecycle_try_begin()/end()` 与 `removing` 子树传播防止 `remove()` / `suspend()` / `resume()` 并发重入，并带 16 层树深度保护。
* **PCI 设备与 BAR 窗口尺寸探测（`kernel/bus/pci/{bar,core,bus}.c`）**：`pci_probe_bar_size()` 统一 Type 0/1 BAR 尺寸探测（仅当 `can_size_bar` 允许且非 `DEVICE_UNSAFE` 时写全 1 探测并读回恢复），`translate_resource()` 校验完整窗口范围；`pci_bus_type` 将已枚举设备注册入 UDM（上限保留 16 槽位，超出计入 `pci_omitted=%u`）。
* **引导诊断与 `/proc/devices` 256 KiB 快照（`kernel/device/{boot,inspect}.c`、`kernel/fs/{boot,procfs,procfs_snap}.c`）**：`fs_boot_prepare()` / `fs_boot_mounts()` 与 `boot_failure_stop()` 记录并输出 `root_diag`；`device_inspect_format()` 基于原子拷贝的 `struct device_snapshot` 格式化输出（上限 `DEVICE_INSPECT_MAX_TEXT = 256 KiB`，行边界截断并带 `truncated=1`）。
* **VirtIO MMIO 共享适配器与块设备发布（`kernel/driver/{virtio_mmio,virtio_blk}.c`、`kernel/fs/boot.c`）**：`virtio_mmio.c` 持有共享 `virtio_transport_ops` 适配器并通过 `virtio_mmio_scan()` 按 device ID 扫描、注册 `virtio_device`（`0x200` MMIO + 非零 IRQ 资源）及单设备 `bus_bind_device()`；`virtio_blk.c` 仅保留块驱动逻辑与 `virtio_blk0..3` / `hda..hdd` 绑定，注册失败或 `remove()` 时在块锁外先执行有界复位确认再释放 DMA 页，复位超时则 `device_quarantine()` 并返回 `DEVICE_UNSAFE`；`register_block_devices()` 经 `device_class_publish_block_node()` 与 `device_class_publish_all()` 按序发布。
* **Platform xHCI（`kernel/arch/aarch64/driver/{rp1,q8b}_xhci.c`、`kernel/driver/xhci_platform.c`、`kernel/driver/xhci_pci.c`）**：RP1/Q8B prepared 控制器经共用前端附着——`xhci_dwc3_check_host()` 在任何 MMIO 读取前做减法边界检查（声明 aperture 必须覆盖 `globals_offset + 0x44`；RP1 传已准备跨度 + 偏移 `0xC100`，Q8B 同址取两声明窗口并集 + `0xC100`、分址只用自己的 DWC3 窗口），`xhci_platform_prepare()` 分配锁/MMIO/parent/location 并解析 capability，`xhci_platform_start()` 依次执行固件 takeover、reset、alloc DMA、program rings、run、publish、probe ports 并按最新 halt 证据回滚（publish 失败显式 stop；未确认 halt 保留对象并标 poison/DMA retained 后 `device_fail_unsafe()`），`xhci_platform_register_bind()` 以 `platform_device_register()` + `bus_bind_device()` 注册单设备（匹配键 `os01,rp1-xhci` / `os01,q8b-xhci`）并原样传播添加/注册/绑定错误，`ctrl->udm_parent` 关联至对应的 PCI 或 Platform 设备。板级文件保留固件发现、DMA 策略、boot route 与枚举策略（`DEVICE_UNSAFE` 立即停止；RP1 publish `-ENOSPC` 不再探测后继控制器）。
* **USB Boot HID 与任务上下文拔出（`kernel/driver/xhci_hid.c`、`user/usb_hid_probe/main.c`）**：HID 接口（`03/01/01`、`03/01/02`）经 `usb_bus` 绑定 `DEVICE_CLASS_INPUT`（不建私有 `/dev` 节点），同 slot 多接口组准备失败整组回滚；退役时排队至 `xhci_hid_service_once()` 任务上下文在锁外调用 `device_hot_unplug()`（遇 `-EBUSY` 保留待办下轮重试）。
* **串口控制器 UDM 接线（`VER-4`，`kernel/include/driver/serial_udm.h`、`kernel/driver/serial_udm.c`）**：双架构已注册的 `struct uart_port` 通过 `serial_udm_register_port()` 以 `platform` 总线设备形式接入 UDM，按芯片兼容键（`ns16550a`/`ns16550`/`os01,x86-com1`、`arm,pl011`/`arm,primecell`、`qcom,geni-debug-uart`/`qcom,geni-uart`）与 ACPI HID（`PNP0501`、`ARMH0011`、`QCOM0600`）分别绑定 `uart-ns16550` / `uart-pl011` / `uart-geni` 三个 `platform_driver`，在 `probe()` 中经 `device_class_bind_node(…, DEVICE_CLASS_TTY, …)`（`DEV_NODE_CHRDEV`）发布字符设备（`/dev/ttyS0`、`/dev/ttyAMA0`、`/dev/ttyMSM0`）并挂载 per-port `devfs_ops`；同时纳入 `/proc/devices` 拓扑（含 `pm=`/`opens=` 元数据导出），保留 pre-MMU 早期控制台输出与传统 `/dev/serial`、`/dev/tty`、`/dev/tty0` 零回归。
* **真机与 aarch64 状态说明**：x86_64 全套 QEMU 验收（`phase-0`、`driver-model`、`boot-failure`、`usb-boot` 6/6、`usb-hid` 4/4）与 `bochs-virt`（`-device bochs-display`）以及 `rpi5`/`dragon-q8b` UEFI 构建通过；无显示设备的 headless aarch64 QEMU（`ecam-virt`、`ahci-virt`、`usb-devfs`、`no-ecam`、`usb-only`）存在自基准提交 `10e3c32b` 继承的 `[sched] idle-ready` 后卡死基线问题；**Dragon Q8B 真机 `cat /proc/devices` 取证已完成**（2026-12-12，TF 卡与 U 盘两轮启动，见 [`../changelog.md`](../changelog.md#2026-12-12)）；RPi5 真机 UDM `/proc/devices`、`rp1-eth` 与 `setres -l` 取证已于 2026-12-13 完成。

### UDM `devres` 托管资源与宿主机驱动沙箱（OSREF-4，2026-12-24 ~ 12-25）

* **托管资源核心（`kernel/include/device/devres.h` + `kernel/device/devres.c`）**：`struct device` 上的 LIFO 托管资源链表，提供 `devm_kmalloc`/`devm_kzalloc`/`devm_kfree`、`devm_add_action`/`devm_add_action_or_reset`/`devm_remove_action`、`devm_request_irq`/`devm_free_irq`、`devm_mmio_map`/`devm_mmio_unmap`（经双架构 `arch_mmio_map`/`arch_mmio_unmap`）、`devm_quarantine_retain_ptr`/`devm_quarantine_retain_action`（`DEVICE_UNSAFE` 隔离期间保留节点，待 `device_put()` 终结）与 `devres_count()`/`devres_quarantined_count()`；`devres_release_all()` 在 `probe` 失败回滚与 `remove()` 时按 LIFO 幂等释放。
* **PCI 托管接口（`kernel/include/bus/pci/devres.h`）**：`devm_pci_iomap_range` / `devm_pci_map_bar_mmio` 管理 BAR MMIO 映射，`devm_pci_request_irq`（MSI-X → MSI → INTx 回退）/`devm_pci_free_irq` 管理中断获取与释放。
* **驱动覆盖**：`serial_udm`、`xhci_pci`/`xhci_platform`/`rp1_xhci`/`q8b_xhci`、`pvpanic`、`ahci`、`e1000`、`virtio_pci`+`virtio_net_pci`、`virtio_blk`、`rp1_eth`、`q8b_sdhci`、`q8b_fan`、`xhci_hid` 均已迁移至 UDM `devres`（宿主机 mock `hosttests/mock/udm_sandbox.{h,c}` 配合 `HOST_SANITIZE=1` 与 `KERNEL_LOCKDEP=1` 覆盖逆序释放、部分失败回滚、热拔出零泄漏与隔离保留）。设计/计划见 `docs/superpowers/specs/2026-12-24-osref4-*.md` 与 `docs/superpowers/plans/2026-12-25-osref4-platform-nonpci-devres-plan.md`。

### 审计

`qemutests/driver_model_boundary_audit.py` 静态扫描生产源，禁用以下模式：

* `os01_netif`（ARCH-9 之前的单一全局符号）— `kernel/net/net.c`
  的历史注释除外
* `pci_find_device`（ARCH-9 之前直接枚举）— 不在任何生产模块出现
* `kernel/block/` 中的 `port_num`（块层去 AHCI 耦合）
* `kernel/bus/` 中的 x86 inlines（`outb`/`outl`/`inb`/`inl`/`wrmsr`/`rdmsr`）
  / `apic_write` / 固定高半地址
* `kernel/net/`、`kernel/device/` 中按硬件类型分派
  （`is_e1000`/`is_virtio`/`nic_kind`/`hw_kind`）
* `serial_x86_leak`：禁止 `kernel/driver/serial_core.c`、`kernel/driver/serial_udm.c`、`kernel/driver/uart_*`、
  `kernel/include/driver/{serial,serial_udm,uart*}.h`、`kernel/tty/`、`kernel/include/tty/`
  出现 x86 端口/中断原语（`SERIAL_COM1`、`outb`/`inb`/`outl`/`inl`/`io_wait`/
  `wrmsr`/`rdmsr`/`apic_write`、`<arch/io.h>`、`<arch/x86_64/apic.h>`）
* `uart_hw_type_dispatch`：禁止上述串口/TTY 通用层及
  `kernel/arch/aarch64/platform/{pl011,console}.c` 出现按 UART 芯片枚举分派
  （`AARCH64_UART_QCOM_GENI`、`s_uart_type`、`uart_type`、`if ([!]aarch64_uart_is_geni(`）

边界变更（迁移窗口遗留物）由 `qemutests/driver_model_matrix.py` 16 个
测试覆盖；每次新驱动接入都先 RED 后 GREEN。

## 驱动程序架构

系统的驱动程序架构采用分层设计：

1. **硬件访问层**：直接访问硬件寄存器，实现底层硬件操作
2. **驱动核心层**：实现驱动程序的核心逻辑
3. **中断处理层**：处理硬件中断
4. **接口层**：提供给内核其他部分使用的接口

## 核心驱动程序

### 键盘驱动

#### 功能

* 处理键盘中断（PS/2 Scancode Set 1）
* 扫描码 → ASCII 转换（Shift/Ctrl/CapsLock 修饰键）
* **VT100 转义序列映射**：方向键（↑↓←→）、Home、End 在 raw mode 下发 ESC [ A/B/C/D 序列
* 通过 `keyboard_set_tty()` 推送字符到 TTY；raw mode 判断由 `kbd_tty->lflag & TTY_L_ICANON` 控制
* `/dev/keyboard` 可读取原始扫描码

#### 实现

位于 `kernel/driver/keyboard.c` 中，主要组件包括：

* `scancode_tbl[128]` — 基础扫描码→ASCII 映射表
* `ext_scancode_tbl[128]` — 扩展扫描码（E0 前缀）→ASCII 映射表，特殊键码 >0xFF（K_UP=0x100, K_DOWN=0x101, K_LEFT=0x102, K_RIGHT=0x103, K_HOME=0x104, K_END=0x105）
* `translate_and_push` — 扫描码转 ASCII 并推入 TTY；raw mode 展开 VT100 序列，canonical mode 丢弃
* `keyboard_handler` — IRQ1 中断处理
* `keyboard_poll` — task context 轮询（DevFS read 路径）

### i8042 共享控制器层

位于 `kernel/driver/i8042.c`。键盘（0x60/0x64 第一口）与 PS/2 鼠标（aux 口）
共用一个 8042 控制器，所有 `0x64` status 与 `0x60` data 读取必须发生在同一个
`spin_lock_irqsave(&i8042_lock)` 临界区内成对完成，按 status bit5（AUX）判定
字节归属，避免字节被错误的设备消费：

* `i8042_init` — 初始化控制器锁与命令字（keyboard.c/mouse.c 之前调用）
* `i8042_set_kbd_consumer` / `i8042_set_aux_consumer` — 注册两个字节消费者
  （在持锁的回调中执行，不得再访问 i8042 端口或睡眠）
* `i8042_pump` — 排空 output buffer 并按来源分发（IRQ1/IRQ12 handler 与
  task-context poll 共用的唯一入口）；有界排空，卡死的 status line 会放弃
  并交由下次 IRQ 重试
* `i8042_write_controller_cmd` / `i8042_read_command_byte` /
  `i8042_write_command_byte` — 控制器命令字事务（0xD4 前后保持端口访问串行化）
* `i8042_write_aux_byte` — 向 aux 口（鼠标）写命令字节，应答由 mouse 驱动
  通过 `i8042_pump()` 轮询收取

命令事务期间 aux 字节送入鼠标应答状态机，非 aux 字节照常送键盘，因此
键盘输入不会打断鼠标探测，鼠标应答也不会泄漏进 TTY。

### PS/2 鼠标驱动（/dev/mouse）

#### 功能

* 探测 aux 口鼠标并协商滚轮模式（magic knock：`0xF3 200/100/80` + `0xF2` 取 ID；
  第三个必须是 `80`——它才是滚轮模式的魔数，`200`/`100` 只是采样率）
* IRQ12 数据流 → 3/4 字节包解析 → 归一化事件发布
* `/dev/mouse` 暴露固定 8 字节事件流，支持非阻塞读（`EAGAIN`）与 `poll`

#### 实现

* `kernel/driver/mouse.c` — 驱动主体（探测状态机、事件 ring、devfs read/poll）
* `kernel/driver/mouse_proto.c` — 纯 C 包解析器（含 9 位位移边界、Y 取反、
  溢出位、失步重新对齐；对 host 测试开放）
* `kernel/include/uapi/mouse.h` — 用户态事件 ABI（内核与用户程序共用）

#### 探测时序上限（`mouse_init`）

`mouse_init` 在 subsys Phase 6 以 OPTIONAL 注册，失败仅打 SKIP 日志、不注册
`/dev/mouse`。整个探测有硬性时间上限，保证无设备/无响应鼠标不拖慢启动：

| 阶段 | 预算 |
|------|------|
| 主动探测（0xFF 复位 → 0xAA/0x00 → 0xF6 → 滚轮协商 → 0xF4） | 400 ms |
| F5（disable reporting）有界回收尝试 | 最迟 460 ms |
| 回滚控制器写（command byte）与命令字恢复预留 | 各 20 ms |
| **总上限** | **500 ms** |

失败路径回滚顺序：清 command byte bit1（禁 aux IRQ）→ `unregister_irq(12)` →
摘除 aux consumer → 复位包解析状态机；不注册任何 devfs 节点。该路径由
host mock 测试覆盖（可控端口流模拟无响应设备，见
`.superpowers/sdd/2026-09-27-ps2-mouse-driver/task-7-report.md`）。

#### /dev/mouse 事件 ABI

事件固定 8 字节（`mouse_event_t`，`_Static_assert(sizeof == 8)`），一次读
`size < 8` 返回 `EINVAL`；`size ≥ 8` 时只返回整数个完整事件（非 8 倍数按
整事件截断）；无事件时返回 `EAGAIN`：

| 字段 | 类型 | 含义 |
|------|------|------|
| `buttons` | `uint8_t` | bit0=左键 bit1=右键 bit2=中键，其余位为 0 |
| `wheel` | `int8_t` | 滚轮增量（基础鼠标恒为 0） |
| `dx` | `int16_t` | 相对位移，正值向右 |
| `dy` | `int16_t` | 相对位移，正值向下 |
| `reserved` | `uint16_t` | 写 0，用户态忽略 |

内核侧事件 ring 容量 64，满时覆盖最旧事件并累计 `dropped_events` 计数。
`poll(POLLIN)` 空队列时挂入事件锁保护的等待链，发布事件时在锁内摘链唤醒。
用户态测试程序：`user/mousetest.c`（安装为 `/bin/mousetest`）。

### 串口与控制台 TTY 链路

#### 架构分层

串口与控制台链路按「纯芯片驱动 → 架构中立核心 → 薄架构胶水 → TTY/Console 输出汇」四层解耦：

1. **UART 抽象与通用核心（架构中立）**：
   * `kernel/include/driver/uart.h` + `kernel/driver/serial_core.c`：定义 `struct uart_ops`、`struct uart_port`、端口注册表、控制台端口绑定、锁序列化 TX（`serial_core_putc` / `serial_core_write_raw`）、无锁/panic TX（`serial_core_putc_unlocked`）、统一 RX 排空（`serial_core_rx_drain`）与 100 Hz 轮询兜底（`serial_core_poll_tick`，`rx_rearm` 钩子自动覆盖 GENI SE）。
2. **纯芯片驱动（架构中立，无 `<arch/io.h>` / `<arch/x86_64/apic.h>` 依赖）**：
   * `kernel/driver/uart_ns16550.c`：NS16550A（8N1、FIFO 14 B 阈值、IIR 排空与 RX 中断使能），寄存器读写通过 `uart_port.reg_ops` 注入（x86_64 注入 I/O 端口，后续 MMIO 平台可复用）。
   * `kernel/driver/uart_pl011.c`：ARM PL011（含 `UART_F_FW_CONFIGURED` 固件已配置路径、IMSC/ICR 精细清中断）。
   * `kernel/driver/uart_geni.c`：Qualcomm QUPv3 GENI SE（6 寄存器白名单、word-to-byte LSB-first 与 `RX_LAST` 部分字解析、idle-only `UART_START_READ` 重武装）。
3. **薄架构胶水**：
   * `kernel/arch/x86_64/driver/serial.c`：提供 COM1（`0x3F8`）端口 I/O `reg_ops`、IRQ4 注册与传统兼容壳（`init_serial` / `write_serial` / `write_serial_unlocked` / `read_serial`）。
   * `kernel/arch/aarch64/platform/pl011.c`：在 `aarch64_uart_select_from_handoff()`（早期身份映射活跃期）一次性采样并缓存 boot console PA 与 `firmware-configured` 标志至高半 `.bss`，按 DTB/ACPI SPCR 绑定 `uart_pl011_ops` 或 `uart_geni_ops`；运行时 `console_port_refresh()` 只读高半缓存，不访问低地址 `.boot.data`。
   * `kernel/arch/aarch64/platform/console.c`：负责 RP1 MSI-X / 直连 GIC SPI / 100 Hz `serial_core_poll_tick()` 路由，通过 `port->ops` 调度而不再做芯片枚举分派。
4. **TTY 与多汇控制台（双架构共享）**：
   * `kernel/include/tty/tty.h` + `kernel/tty/tty.c`：新增 `tty_driver_ops_t`（`write`/`putc`/`set_termios`/`get_winsize`），`tty_write()` 不再直锁 `serial_lock` 或调用 `write_serial_unlocked`，统一在 LDISC 层处理 `OPOST | ONLCR`（`
` → `
`）后下发给 `tty->ops`。
   * `kernel/include/tty/console.h` + `kernel/tty/console.c`：双架构共享 `console_sink_t` 多汇分发（内置 `serial` 汇直连 `serial_core_write_raw()`，`fb` 汇走 `fb_writer_begin()`/`Pos.lock`），暴露 `console_tty_ops_get()` 供 `kernel/tty/boot.c` 绑定。
5. **UDM 桥接与 `DEVICE_CLASS_TTY` 发布（`VER-4`，架构中立）**：
   * `kernel/include/driver/serial_udm.h` + `kernel/driver/serial_udm.c`：将架构侧早期初始化完成的 `struct uart_port` 注册为 `platform_device`（携带 I/O 或 MMIO + 可选 IRQ 资源）并同步绑定对应芯片 `platform_driver`（`uart-ns16550` / `uart-pl011` / `uart-geni`）；`probe()` 阶段发布 `DEVICE_CLASS_TTY` 字符节点（`ttyS*` / `ttyAMA*` / `ttyMSM*`），per-port `devfs_ops`（read/write/poll）直连 `serial_core`（CRLF 展开跟随 `UART_F_CRLF_ON_LF`）；`shutdown()` 空操作保持关机/panic 串口 TX，`remove()` 撤销仅清 `driver_data`（静态 `uart_port` 保留，ops 失配的设备停在 `DEV_FAILED` 经 `/proc/devices` 暴露）。
   * `kernel/arch/x86_64/driver/serial.c` 以独立 `serial-udm` 子系统（`SUBSYS_PHASE_STORAGE`、可选）调用 `serial_udm_register_port()` 注册 COM1（`0x3F8..0x3FF`、IRQ4 → `ttyS0`）；`kernel/arch/aarch64/platform/pl011.c` 由 `aarch64_uart_select_from_handoff()` 依活跃 UART 后端选定元数据后，在同一类子系统里调用 `serial_udm_register_port()` 注册主控制台 UART（PL011 `0x1000` MMIO → `ttyAMA0`；QUPv3 GENI `0x4000` MMIO → `ttyMSM0`）。

### 定时器驱动（PIT）

#### 功能

* 初始化可编程间隔定时器（PIT）
* 设置定时器频率
* 处理定时器中断
* 维护系统时间

#### 实现

位于 `kernel/arch/x86_64/driver/pit.c` 中，主要组件包括：

* `pit_controller` - PIT 中断控制器
* `pit_handler` - PIT 中断处理函数
* `pit_init` - PIT 初始化函数
* `set_frequency` - 设置 PIT 频率

#### 初始化流程

1. 调用 `pit_init` 函数
2. 注册 PIT 中断（IRQ0）
3. 设置中断处理函数 `pit_handler`
4. 设置 PIT 频率为 100Hz（每秒 100 次中断）

#### 中断处理流程

1. PIT 触发中断
2. 调用 `pit_handler` 函数
3. 增加系统时间计数器 `jiffies`
4. 检查定时器列表，触发到期的定时器
5. 设置定时器软中断

### 实时时钟驱动（RTC）

#### 功能

* 读取实时时钟数据
* 写入实时时钟数据
* 转换 BCD 格式数据

#### 实现

公共契约是 `kernel/include/driver/rtc.h` 的 `rtc_read_datetime` / `rtc_write_datetime`（无中立分发层，各架构直接实现；返回 `false` 表示无墙钟或参数为 NULL）：

* `kernel/arch/x86_64/platform/rtc_cmos.c` - PC-AT CMOS RTC（端口 0x70/0x71）：`cmos_is_updating` 检查状态寄存器 A bit7（UIP），`cmos_read_register` / `cmos_write_register` 读写寄存器，BCD/二进制由状态寄存器 B bit2 决定
* `kernel/arch/aarch64/platform/rtc.c` - 三后端优先级：PL031 MMIO（DTB `arm,pl031`）→ RPi5 PMIC RTC（VideoCore 属性 mailbox）→ UEFI `RT->GetTime()` 快照（BOOT_EXT_A64_BOOT_TIME TLV + CNTPCT 补偿）
* `kernel/arch/x86_64/platform/rtc_pie.c` - RTC PIE 联合校准（TSC + LAPIC 频率，配合 `kernel/arch/x86_64/platform/time.c`）

#### 数据结构

```c
typedef struct datetime {
    uint8_t century;
    uint8_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} datetime_t;
```

#### 使用方法

```c
// 读取 RTC 时间（false = 无墙钟可用）
datetime_t dt;
if (rtc_read_datetime(&dt)) { /* ... */ }

// 写入 RTC 时间
datetime_t new_dt = { .century = 20, .year = 24, .month = 12,
                      .day = 31, .hour = 23, .minute = 59, .second = 59 };
rtc_write_datetime(&new_dt);
```

### AHCI SATA 驱动

位于 `kernel/driver/ahci.c`（架构中立，x86_64 与 aarch64 共用，经 `pci_iomap_range()` 映射 BAR5）：

* `ahci_init` - PCI 扫描 SATA 控制器，启用总线主控和 MMIO
* `ahci_port_init` - 初始化端口（命令列表、FIS、命令表），发送 IDENTIFY
* `ahci_read_sectors` / `ahci_write_sectors` - 扇区级读写

初始化流程：
1. PCI 查找类=0x01（大容量存储）、子类=0x06（SATA）、编程接口=0x01（AHCI）
2. 启用总线主控和 MMIO，读取 ABAR（BAR5）
3. 映射 MMIO 空间，读版本和功能寄存器
4. BIOS/OS 所有权交接（BOH）
5. 初始化每个已实现的端口 → 注册为块设备

### 跨架构 PCI MSI / MSI-X 中断核心（2026-12-08）

架构中立核心 + 双架构（x86_64 / aarch64）后端 + RPi 5 BCM2712 MIP 后端。设计与验收范围见
[`../superpowers/specs/2026-12-08-cross-arch-msi-msix-design.md`](../superpowers/specs/2026-12-08-cross-arch-msi-msix-design.md)，
实施计划见 [`../superpowers/plans/2026_12_08_cross_arch_msi_msix.md`](../superpowers/plans/2026_12_08_cross_arch_msi_msix.md)，
闭环记录见 [`../changelog.md`](../changelog.md#2026-12-08)。

* **中立核心**：`kernel/include/bus/pci/msi.h` + `kernel/bus/pci/msi.c`（835 行）——MSI（Cap `0x05`）与
  MSI-X（Cap `0x11`）能力解析、向量申请 / 释放（`pci_alloc_irq_vectors()` / `pci_free_irq_vectors()`）、
  处理函数绑定 / 解绑（`pci_irq_request()` / `pci_irq_free()`）、单向量 Mask / Unmask。
* **消息语义**：`struct pci_msi_msg { uint64_t address; uint32_t data; }` 取代旧接口仅支持 32 位地址 +
  `uint8_t vector` 的硬编码——aarch64 GICv2m SPI INTID（≥ 32，可达 1019）得以表达。
* **架构抽象**：`struct pci_msi_domain_ops` 把「PCI 配置空间 / MSI-X 表操作」与「各架构中断控制器」
  （门铃地址、向量 / INTID 分配、控制器分发与 EOI）解耦，为 GICv3 ITS、ACPI `IORT` / LPI 预留零侵入扩展点。
* **x86_64 后端**：`kernel/arch/x86_64/intr/msi.c`——基于 `0x42..0x7f` 扩展 IDT 向量池动态分配
  （多向量 MSI 需 2 的幂对齐连续分配）、LAPIC 门铃编程与独立 MSI 派发路径。
* **aarch64 后端**：QEMU `virt` GICv2m SPI 位图分配 + SPI 边沿触发配置（`gic_spi_set_edge()`）+
  `gic_irq_config_cpu()` / `gic_register_handler()` 绑定；RPi 5 的 BCM2712 MIP → `pci_msi_domain_ops`
  实板迁移另以 `kernel/arch/aarch64/intr/bcm2712_mip.c` + `kernel/include/arch/aarch64/bcm2712_mip.h` 落地
  （设计 spec 中列为「不在本期范围」，随后单独完成）。
* **驱动迁移**：e1000 与 virtio-net 改用跨架构 MSI/MSI-X API；`msi_selftest` 去除架构 `#ifdef`。
* **测试**：`kernel/bus/pci/msi_selftest.c`（428 行）+ 宿主单测；`qemutests/pci_msi_e2e.py` 在
  `qemu-system-x86_64` 与 `qemu-system-aarch64` 上用 `qemu-xhci` 真实触发硬件 MSI-X / MSI 中断，
  验证 Mask / Unmask、计数递增与干净拆除。
* **不在本期范围**：真机验证、GICv3 ITS、ACPI `IORT` / LPI（INTID ≥ 8192）、x86_64 x2APIC 与 IOMMU
  DMAR IRTE、跨核中断亲和性热迁移。

### 块设备层

位于 `kernel/block/blockdev.c`：

* `block_device_register` - 注册 AHCI 端口为块设备（hda, hdb, ...）
* `block_device_register_raw` - 无需 AHCI 包装的注册
* `block_device_read` / `block_device_write` - 扇区级读写（含边界检查）

### virtio-blk-mmio 驱动与共享 MMIO UDM 适配器

位于 `kernel/driver/virtio_mmio.c`（共享传输与 UDM 适配，公开头 `kernel/include/driver/virtio_mmio.h`）与 `kernel/driver/virtio_blk.c`（块设备驱动，公开头 `kernel/include/driver/virtio_blk.h`），通过架构门面 `kernel/include/arch/virtio_mmio.h`（aarch64 实现位于 `kernel/arch/aarch64/driver/virtio_mmio.c`）接入：

* **共享 UDM 适配与按 ID 扫描**：`virtio_mmio_scan(device_id, name_prefix, max_bound)` 负责早期映射、按槽位顺序只读探测 `MAGIC`/`VERSION(1|2)`/`DEVICE_ID`，为合格槽位分配适配器对象并发布 `0x200` MMIO 资源与非零 IRQ 资源，经 `virtio_device_register()` + `bus_bind_device()` 绑定；`virtio_mmio_from_device()` 与 `virtio_mmio_slot_from_device()` 向驱动借出底层 MMIO 状态与槽位元数据。
* **块驱动注册与命名**：`virtio_blk_init()` 以 `SUBSYS_PHASE_STORAGE`（依赖 `device-boot`）注册 `virtio-blk` 驱动并调用 `virtio_mmio_scan(VIRTIO_DEV_BLK, "virtio_blk", 4)`；按成功绑定顺序分配 UDM Inspect 名称 `virtio_blk0..virtio_blk3` 与块设备名 `hda..hdd`，经 `block_device_register()` 与 `DEVICE_CLASS_BLOCK` 发布至 devfs 与引导挂载路径。
* **复位隔离与卸载**：`virtio_blk_read/write` 与 `virtio_blk_udm_remove()` 共用块锁保护 `ready` 状态；注册失败或卸载时先撤销 `ready` 并执行有界复位，确认后才释放 DMA 页，复位超时则调用 `device_quarantine()` 保留 DMA 并标记 `DEV_FAILED` / `DEVICE_UNSAFE`。
* **完成通知**：轮询 used 环 + InterruptACK。

### xHCI USB 主机控制器驱动（ARCH-14）

位于 `kernel/driver/xhci.c`（共享核心）、`kernel/driver/xhci_pci.c`（PCI 前端）、`kernel/driver/xhci_dma.c`（DMA 抽象），头文件 `kernel/include/driver/xhci.h`、`kernel/include/driver/xhci_dma.h`；aarch64 RPi5 RP1 接入位于 `kernel/arch/aarch64/driver/rp1_xhci.c` 与 `kernel/arch/aarch64/driver/xhci_dma.c`（验收记录见 [aarch64-usb-boot-qualification.md](aarch64-usb-boot-qualification.md)）：

* **驱动模型接入**：基于 ARCH-9 统一驱动框架，定义 `xhci_pci_driver`（`class = 0x0c0330`，串行总线控制器 / USB / xHCI），通过 `PCI_DRIVER_DECLARE()` 写入 `.pci_drivers` 链接段由 PCI 核心自动探测绑定。
* **MMIO 映射与寄存器解析**：读取 PCI BAR0，映射 MMIO 地址空间；解析 Capability 寄存器（`CAPLENGTH`、`HCIVERSION`、`HCSPARAMS1..3`、`HCCPARAMS1`、`DBOFF`、`RTSOFF`）以及 Operational 寄存器基址。
* **DMA 环与中断器初始化**：
  - 分配 DCBAA（Device Context Base Address Array），设置控制器 `MaxSlotsEn`。
  - 命令环（Command Ring）：分配 256 项 TRB（每项 16 字节），末项配置为 Link TRB 并支持 Toggle Cycle；基址写入 `CRCR` 寄存器。
  - 事件环与中断器 0：配置单段 ERST（Event Ring Segment Table）与 256 项 Event TRB 环；初始化 `IMAN`、`IMOD`、`ERSTSZ`、`ERSTBA` 与 `ERDP`。
  - 启动控制器：写入 `USBCMD.RS` 并握手等待 `USBSTS.HCH` 清零。
* **根集线器探测与设备枚举**：
  - 轮询 8 个根端口的 PORTSC 寄存器检测当前连接状态（CCS）。
  - 对接入设备端口写 PR 发起复位，等待 PRC 置位完成速度协商（Super/High/Full/Low）。
  - 向命令环提交 Enable Slot TRB，轮询事件环获取分配的 `slot_id`。
* **上下文配置与地址分配**：
  - 分配 Input Context 与 Output Device Context（根据 `HCCPARAMS1.CSZ` 适配 32 字节或 64 字节上下文尺寸），挂入 DCBAA 数组。
  - 配置 Slot Context（Route String、Speed、Context Entries、Root Hub Port Num）与 EP0 Context（Control EP、Max Packet Size、Transfer Ring Base、Cycle）。
  - 提交 Address Device TRB，完成 USB 设备地址分配。
* **EP0 控制传输引擎**：
  - 为控制端点分配独立 4KB EP0 Transfer Ring 与专用 4KB DMA 数据缓冲区。
  - 构建标准三段式控制传输 TRB 序列：Setup TRB（8 字节 USB 请求）、Data Stage TRB（方向与缓冲长度）以及 Status TRB（反向空包确认，IOC=1）。
  - 敲响 Doorbell 0x01 发起传输；轮询事件环处理 Transfer Event，获取 18 字节标准设备描述符（Device Descriptor）并缓存至 `slot->desc`。
* **配置解析与动态端点管理**：
  - 两阶段读取完整配置描述符层次树（先读取 9 字节头部获取 `wTotalLength`，再单次读满完整层次树）；递归解析 Configuration / Interface / HID / Endpoint 描述符。
  - 动态端点环：`struct xhci_slot` 中采用 `struct xhci_ep_ring **ep_rings` 动态指针数组（按 `max_dci + 1` 动态分配），彻底废除预分配静态数组；并在 `xhci_free_slot()` 中按端点倒序安全释放。
  - 构建 Input Context 激活工作端点（Interrupt/Bulk 等），入队 Configure Endpoint TRB；提交 `SET_CONFIGURATION` 标准 USB 请求，设备迁移进入 Configured 状态。
* **全局控制器跟踪注册表**：维护全局控制器跟踪表 `s_xhci_controllers`，暴露 `xhci_controller_count()` 与 `xhci_controller_get()` 供上层驱动或子系统调用。

#### Phase 5 扩展：Hub / Scratchpad / PSIC（2026-11-15 闭环）

* **Scratchpad Buffers**：`HCSPARAMS2` 的 `MAXSP` 字段解出上限（`kernel/driver/xhci.c`），由 `xhci_alloc_scratchpads()` 分配、`xhci_free_scratchpads()` 释放，覆盖 DMA 生命周期。
* **PSIC（自定义速度类）**：协议能力端口描述符 `dw2[31:28]` 读出 PSIC 值，逐项解析 PSI 表（PSIV / PSIE / PLT / PSIM），`xhci_speed_class()` 按 PSIC 把端口速度映射到速度类，`xhci_psiv_for_speed_class()` 反查匹配。
* **USB 2.0 Hub 分层枚举**（`kernel/driver/xhci_hub.c`）：`xhci_hub_probe_tree()` 分层下探 Hub；`hub_prepare_ports()` 准备端口、`hub_reset_port()` 复位并协商速度、`hub_set_depth()` 设置深度、`hub_read_info()` 读 Hub 信息、`hub_isolate_usb2()` 隔离 USB2 侧；配置校验 `xhci_hub_validate_config_dci()` 要求 alt0 Hub 接口 + 单个 Interrupt IN 端点；`hub_check_gen1()` 校验 SuperSpeed Gen1×1 速率。
* **共享 TT（Transaction Translator）**：Split 流量共享 TT 出错时先结清再释放，避免半开事务污染后续传输。
* **设备路径表示**：Hub 下游设备用路径（port path）表示，失败的寻址被隔离，不影响同层其他设备。

### USB 大容量存储 (MSC/BOT)

> 2026-11-14 ~ 11-15 闭环。规范 [2026-11-14-usb-boot-design.md](../superpowers/specs/2026-11-14-usb-boot-design.md)，
> 计划 [usb-boot-02-readonly-msc.md](../superpowers/plans/2026-11-14-usb-boot-02-readonly-msc.md) /
> [usb-boot-04-write-and-hardware.md](../superpowers/plans/2026-11-14-usb-boot-04-write-and-hardware.md)。
> 闭环记录见 `docs/changelog.md` 2026-11-14 / 2026-11-15 条目。

**分层**：

| 层 | 文件 | 职责 |
|----|------|------|
| BOT 分帧 | `kernel/driver/usb_msc_bot.c` | CBW 组帧（签名 `0x43425355`、tag、方向位 `cbw[12]`、CDB 长度 `cbw[14]`）、CSW 解析与校验（签名 `0x53425355`、tag 匹配、`csw[12] > 2` 判错）、残量（residue）处理；超时/管道错误走 `bot_reset_recovery()`（Mass Storage Reset + clear_halt）与 `bot_handle_bulk_timeout()` |
| SCSI 命令集 | `kernel/driver/usb_msc.c` | `scsi_test_unit_ready()` / `scsi_inquiry()` / `scsi_read_capacity_10()` / `scsi_read_10()` / `scsi_write_10()` / `usb_msc_flush()`（SYNCHRONIZE CACHE 0x35） |
| xHCI 适配 | `kernel/driver/xhci_msc.c` | `xhci_msc_probe_controller()` 扫描控制器；批量传输回调 `xhci_msc_bulk()` → `xhci_bulk_transfer()`；识别 MSC 接口（`bInterfaceClass == 0x08 && bInterfaceSubClass == 0x06 && bInterfaceProtocol == 0x50`）并取 bulk 端点 |
| 块设备接入 | `kernel/driver/usb_msc.c` | `usb_msc_ops{read,write,flush}` 注册 `block_device_register(&desc, &bdev)`，`kind = BLOCK_DISK`，磁盘名 `usba`..`usbz` |

**读路径带 64 KiB 读窗口缓存**（`msc_refill_window()`），单扇区读在窗口命中时直接返回；
**写路径先失效重叠缓存**（`msc_invalidate_overlap()`）再发 WRITE(10)，写后 SYNCHRONIZE CACHE 保证持久化。

**进入引导路径**：`usb-msc` 是 `SUBSYS_PHASE_STORAGE` 子系统，依赖 `device-boot`，在 `kernel/core/main.c` 的控制器阶段完成注册——**早于** `fs_boot_mounts()`。随后：

- `register_block_devices()`（`kernel/fs/boot.c`）把磁盘发布到 devfs，节点为 `/dev/usba`、`/dev/usba1`、`/dev/usba2`（**不是 `/dev/sd*`**）。
- `mount_disk_by_guid()` 遍历所有 `BLOCK_DISK`（含 USB 盘），按固件通过 `boot_context` v3 下发的 **ESP GUID** 匹配，命中后挂载 ext2 根与 FAT32 `/boot`。
- GPT 只读元数据与分区发布分离（`kernel/fs/gpt.c`），固件启动身份在 UEFI 侧采集（`boot/uefi/boot_device.c`）。

**已知边界（如实记录）**：仅 BOT（无 UAS）；仅 512 字节逻辑块、仅 32 位 LBA（`kernel/driver/usb_msc.c` 越界即 `-EINVAL`）；**热插拔重探测与用户态挂载入口已随 USBHP-3 / USBHP-5 闭环**（`xhci_msc` 动态 `probe`/`disconnect`；`SYS_mount`(101)/`SYS_umount2`(102) 与 `/bin/mount`、`/bin/umount`）。

**QEMU 验收**：`make PROFILE=x86_64-clang test-qemu SUITE=usb-boot`，6 个子用例 `readonly` / `dual` / `ahci` / `persistence` / `superspeed` / `hub` 全 PASS。其中 `persistence` 断言 trace 中 WRITE(10) opcode `0x2A` 之后紧跟 SYNCHRONIZE CACHE opcode `0x35` 且 CSW status=0，并在重启后回读标记文件。物理实机验证**未做**，见 [usb-hid-qualification.md](usb-hid-qualification.md) §1。

### USB HID 引导输入

> 2026-11-15 闭环。规范 [2026-11-15-usb-hid-input-design.md](../superpowers/specs/2026-11-15-usb-hid-input-design.md)，
> 计划 [2026-11-15-usb-hid-input.md](../superpowers/plans/2026-11-15-usb-hid-input.md)。
> 验收记录见 [usb-hid-qualification.md](usb-hid-qualification.md)。

* **报告解码（架构无关）**：`kernel/driver/usb_hid_report.c`
  - `usb_hid_keyboard_update()`：8 字节 Boot 键盘报告 → PS/2 Set-1 帧；含 rollover 处理与「普通键断 / 修饰键断 / 修饰键按 / 普通键按」四组发射序；`s_hid_map` 是 HID usage → Set1 映射表。
  - `usb_hid_mouse_decode()`：`buttons = report[0] & 0x07`，`dx`/`dy` 取有符号 8 位增量。
  - `usb_hid_keyboard_release()`：设备断开时释放所有按住的键，避免「幽灵按键」。
* **xHCI 设备侧**：`kernel/driver/xhci_hid.c`
  - 报告取自 **Interrupt IN 端点**（`xhci_intr_in_take_locked()`，取完重新挂 TD）。
  - `SET_PROTOCOL(0)` 切 Boot Protocol；失败则该 slot 标记不可用。
  - 解码后送入共享路由：`input_route_keyboard_usb_frames()` / `input_route_mouse_usb_event()`。
  - 常驻工作线程轮询取报告；设备分离时释放按键。
* **与 PS/2 并存，不替换**：PS/2 键盘走 `input_route_keyboard_byte()`（`kernel/driver/keyboard.c`），PS/2 鼠标走 `input_route_mouse_event()`（`kernel/driver/mouse.c`），三者共用 `input_route` 的独占租约、物理键态与 Caps 锁存。**无 i8042 时** USB 路径仍能初始化 `/dev/mouse` 与控制台输入。
* **验收**：`make PROFILE=x86_64-clang test-qemu SUITE=usb-hid`（`direct`/`hub` × `SMP=1`/`2` 四组，`i8042=off`）。

### aarch64 USB / HID / 显示接入（2026-11-28）

> 本节是 roadmap P2「能力齐平」与 P4「硬件适配」的**技术底账**。闭环记录见 `docs/changelog.md` 2026-11-28 条目；
> 真机取证见 [aarch64-usb-boot-qualification.md](aarch64-usb-boot-qualification.md) 与 [../archive/aarch64/aarch64-rp1-irq.md](../archive/aarch64/aarch64-rp1-irq.md)。

**xHCI 控制器核心跨架构共用**：控制器核心、PCI 前端与 DMA 抽象均已上移到架构中立目录——
`kernel/driver/xhci.c`（核心）、`kernel/driver/xhci_pci.c`（PCI 前端，统一 `xhci_probe()` 派发）、
`kernel/driver/xhci_dma.c`（DMA 描述符环）；aarch64 侧再补
`kernel/arch/aarch64/driver/rp1_xhci.c`（RP1 DWC3 接管）与 `kernel/arch/aarch64/driver/xhci_dma.c`。

**RPi5 RP1 PCIe RC 接管**：`kernel/arch/aarch64/bus/rp1_pcie.c` 解码 WoR BCM2712 RC 寄存器窗——
`BAR2_CONFIG_LO/HI`（间接配置访问）、`OUT_MEM_WIN0_LO/HI`（**Outbound ATU**）、`EXT_CFG_DATA`、
`UBUS_BAR2_REMAP_LO/HI`，`rp1_cfg_save_select` / `cfg_restore` 做选择子保存恢复；
DTB 侧 `kernel/arch/aarch64/platform/dtb_parse_rp1.c` 匹配 `brcm,bcm2712-pcie`。
真机实测：`bar1=0x1f00000000 dma=[0x0,0xc0000000) ctrls=2`、`rp1-usb0 @ 0x1f00200000`、`rp1-usb1 @ 0x1f00300000`。

**MSI-X 控制台 RX**：发现并映射 RP1 中断资源 → BCM2712 MSI doorbell 路由到 GIC SPI → 可复用 RP1 MSI-X
中断服务 → PL011 console RX 改走 MSI-X。真机 RPi5 实测 `source=25 intid=160 probe=ok`、
`PL011 console RX armed via RP1`，`ash` 交互命令回显正常。

**aarch64 USB 大容量存储引导**（QEMU `virt`）：QEMU 挂 `qemu-xhci` + `usb-storage`，UEFI ESP GUID 交接后
内核按 BOT 发布 `usba` 块设备并挂载 `root=usba2 boot=usba1`。场景 `drivers.usb.aarch64.boot`，
runner `make PROFILE=aarch64-clang test-aarch64-usb-boot`（`usb-only` / `dual` / `wrong-esp-type` 三组，
末者为 GUID 不匹配 `rc=-2` 闭门负例）。真机 RPi5 侧 USB 根盘同样实测通过。

**aarch64 xHCI Boot HID 键盘与鼠标**：`kernel/driver/xhci_hid.c` 由 `kernel/arch/x86_64/driver/` 上移为架构中立
运行时服务，`driver/usb_hid_report.c` 一并进入架构中立源表（`kernel/Makefile:171-172`）；HID 子系统在 aarch64
的依赖为 `{"device-boot", "rp1-xhci"}`（`kernel/driver/xhci_hid.c:813`），无 RP1 配置时 `rp1_xhci_init` 返回 0，
QEMU `virt` 的 `qemu-xhci` 路径可用。**节点面**：`kernel/arch/aarch64/boot/main.c:943-950` 无条件注册
`/dev/keyboard` 与 `/dev/mouse`（x86_64 侧则门控在 `subsys_status("keyboard")` / `xhci_hid_keyboard_bound()`）。
`usb_hid_probe` 用户程序在 aarch64 解禁。 E2E：`make PROFILE=aarch64-clang test-aarch64-usb-hid` 已并入 CI（`.github/workflows/ci.yml`）并实跑通过（2026-12-03）。

**aarch64 显示设备**：`kernel/arch/aarch64/driver/bga.c` 实现 Bochs Display PCIe MMIO
（BAR2 DISPI `+0x500`）模式设置，`bga_filter_modes()` / `bga_apply_mode()` 使 `setres` / `FBIOGET_MODES` /
`FBIOSET_MODE` 生效；BAR0 预映射在 `kernel/arch/aarch64/bus/pci.c` 的 `pcie_prepare_bochs_bar0()` 完成。
`mk/components/run.mk` 的 `AARCH64_QEMU_DISPLAY ?= bochs-display` 成为 aarch64 默认 QEMU 显示后端；`AARCH64_QEMU_DISPLAY=virtio-gpu-pci` 可切换至同一份架构无关 `virtio-gpu-pci` 驱动（DISP-1A）。

**aarch64 侧仍缺（如实记录）**：

- virtio-input MMIO 驱动**全树无实现**（`virtio_input` / `VIRTIO_ID_INPUT` 零命中）。
- PCIe 二期剩余：带非 1:1 `dma-ranges` 窗口的通用 PCIe 端点硬件真机取证（Type 1 桥 `pcie-root-port` INTx swizzle、`dma-ranges` 解析与 `virtio-net-pci` MSI-X/INTx 数据面已在宿主及 QEMU 闭环）。

**aarch64 USB 设备节点面（2026-11-29 已闭环）**：`OS01_HAS_USB` 在 aarch64 翻为 `1`
（`kernel/include/arch/features.h`），`driver/usb_devfs.c` 纳入 aarch64 源表（`kernel/Makefile`），
`usb_devfs` 通过 `SUBSYS_INITCALL` 向 `devfs` 延迟发布注册表注册并在 `fs_boot_prepare()` 中自动刷出——aarch64 与 x86_64 发布同构的
`/dev/usb/<bus>-<port>/<attr>` 属性树，用户态 `/bin/lsusb` 两架构齐平。翻门前 aarch64 的 `lsusb` 只能报
`lsusb: cannot open /dev/usb`（节点面缺失，与 xHCI 控制器本身无关）。证据见 `qemutests/aarch64_pcie_test.py`
的 `usb-devfs` 检查（`make PROFILE=aarch64-clang test-aarch64-pcie`）。

### RPi5 板载千兆网卡（Cadence GEM / MACB，2026-12-09）

设计与验收范围见 [`../superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md`](../superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md)，
实施计划见 [`../superpowers/plans/2026-12-09-rpi5-rp1-macb-nic.md`](../superpowers/plans/2026-12-09-rpi5-rp1-macb-nic.md)，
闭环记录见 [`../changelog.md`](../changelog.md#2026-12-09) 与 [`../changelog.md`](../changelog.md#2026-12-13)。**驱动与 RPi5 真机 IRQ / DMA 取证均已闭环（2026-12-13）**：
实机运行 `irq_mode=msix`，8 MiB 随机数据经 SSH 往返传输 SHA256 一致（下行 `7.79 MiB/s`、上行 `0.36 MiB/s`），`/proc/netstat` 记录 `irq_count=681->10115`、`irq_rx_frames=681->10072`、`timer_rx_frames=0`（零轮询回退）。

* **架构分层**：Cadence GEM 协议层、描述符环、MDIO / PHY 状态机与 `net_device_ops` 收进架构中立
  `kernel/driver/cadence_gem.c`（1379 行，随 `NEUTRAL_KERNEL_C_SOURCES` 的 lwIP 门控块编入，
  `KERNEL_SELFTEST=1` 时自动排除）；RP1 DTB 解析（`kernel/arch/aarch64/platform/dtb_parse_rp1.c`，
  434 行）、PCIe BAR1 / 入站 DMA 窗口校验、早期 MMIO 映射与 `rp1_irq` MSI-X 接入留在
  `kernel/arch/aarch64/driver/rp1_eth.c`（593 行）。
* **硬件拓扑**：DTB 节点 `ethernet@100000`（`compatible` 兼容 `raspberrypi,rp1-gem` 与 `cdns,macb`）、
  `reg = <0xc0 0x40100000 0x0 0x4000>`、`interrupts = <6 4>`（`RP1_INT_ETH`）、
  `phy-mode = "rgmii-id"`，PHY 为板载 Broadcom BCM54213PE。
* **非一致 DMA 对策**：不改 `MAIR_EL1`、不引入 `Normal-NC` 页表分配器，改用「RX 缓存行批量哨兵协议
  + TX 同缓存行独占提交协议」，并以运行时 `CTR_EL0.DminLine <= 64` 作守卫；每个包缓冲区独占 2048 字节，
  杜绝相邻包共享缓存行。
* **基础设施补齐**：新增 `rp1_irq_release()`（已提交槽位的安全释放）与 `net_device_set_link()`
  （lwIP 运行时链路变更通道，宿主 mock 同步补齐 `netif_set_link_down()`）；`lwip.c` 的
  `ndev->adapter` 读写改用 `__ATOMIC_RELEASE` / `__ATOMIC_ACQUIRE`。
* **失败可回收**：非 RPi 5 平台或 DTB 缺失 / 禁用时静默跳过；`rp1_irq` 探测失败自动降级为 `NIC_POLL`；
  停机严格走「停提交 → 屏蔽并验证中断释放 → 停 DMA 并确认静止 → 释放或保留并隔离（`DEVICE_UNSAFE`）」契约，
  任何一步无法确认静止即保留 DMA 页并标记 `retired`。
* **本轮明确不做**（见 spec §1.2）：64 位扩展 DMA 描述符、PTP / 1588 扩展描述符、硬件校验和卸载、多队列、
  Jumbo 帧、EEE、Wake-on-LAN、VLAN 硬件剥离、主动配置 RP1 时钟树 / pinmux。
* **roadmap 归属**：RPi 5（`rp1-eth` MSI-X）与 Dragon Q8B（TC956x/QPS615）两块真机的网卡驱动及 IRQ / DMA 取证均已闭环；UDM `/proc/devices` 亦已在双真机完成取证（RPi 5：`buses=4 devices=4 bound=3 failed=0 unbound=1 quarantined=0`）。

### Dragon Q8B PCIe 网卡（TC956x / QPS615，2026-12-11）

面向 Dragon Q8B（Qualcomm SC8280XP）板载 PCIe 网卡的驱动：Qualcomm QPS615 / Toshiba TC956x 多端口 MAC
芯片（TC956x 家族）+ QCA8081 PHY。设计与验收范围见
[`../superpowers/specs/2026-12-11-dragon-q8b-qps615-nic-design.md`](../superpowers/specs/2026-12-11-dragon-q8b-qps615-nic-design.md)，
实施计划见 [`../superpowers/plans/2026-12-11-dragon-q8b-qps615-nic.md`](../superpowers/plans/2026-12-11-dragon-q8b-qps615-nic.md)。
**驱动已落地；Dragon Q8B 实机取证已于 2026-12-12 完成**（TF 卡启动 + U 盘启动各一轮，串口 `/dev/ttyUSB0` 与 SSH 双通道，
记录见 [`../changelog.md`](../changelog.md#2026-12-12)）：两块 PF 均 `state=bound`、`port 1 link up (100M FD)`、eth1 经 DHCP 取得地址；
8 MiB「主机 → 板 → 主机」往返两次 sha256 完全一致（DMA 收发完整性成立）；两口均为 `irq_mode=poll`、`irq_rx_frames` 恒 0
（本期 MSIGEN 屏蔽、无 GICv3 ITS，属设计内）。实测收方向吞吐约 1 Mbit/s、发方向约 28 Mbit/s，ping 无丢包但 RTT 17.9–35.2 ms——
根因是 `kernel/net/sys_arch.c` 的 `MBOX_IDLE_WAKEUP_JIFFIES 5`（50 ms 空闲唤醒），轮询模式下 RX 每 50 ms 才排空一次。

* **架构分层**：Synopsys DesignWare XGMAC v3.01a 协议层上提为架构中立 `kernel/driver/dwxgmac.c`
  （描述符环、软复位、RXQ_CTRL0/RBSZ/OWRQ 配置、TAMAP DMA 地址翻译、Clause 22/45 MDIO、`net_device_ops` 适配与安全停机静默），芯片层 `kernel/driver/tc956x_net.c` 承担 TC956x 特有的
  PF0/PF1 顺序、芯片级 SFR（全局时钟 `CLKCTRL0/RSTCTRL0`、GPIO 复位、MSIGEN）、XPCS 间接视口与
  QCA8081 PHY 速率切换。
* **平台访问经 ops 注入**：协议层不直接触碰 MMIO，BAR 读写经 `struct dwxgmac_platform_ops` /
  `struct tc956x_bus_ops`（`bar0_read32/bar0_write32/bar4_read32/bar4_write32`）注入，便于宿主单测替换。
* **PCIe BAR 预映射**：BAR0 是 PCIe 桥配置（TAMAP / ATR_AXI4_SLV0，64 GiB 入站翻译窗口），BAR4 是
  SFR / GPIO / MSIGEN / DWMAC / XPCS；UEFI 侧采集 PCI BAR（`boot/uefi/arch/aarch64/boot.c` →
  `shared/include/arch/aarch64/boot_ext.h` 的 TLV 扩展流），内核 `kernel/arch/aarch64/bus/pci.c` 的
  `pcie_prepare_tc956x_bars()` 预映射并做翻译校验（失败置 `DEV_FAILED` 并记 `BARx translate failed`）。
* **走 UDM 路径**：网卡作为 UDM PCI 驱动注册，是首个按「UDM 生产接线」路线接入的新驱动。
* **验证**：宿主单测 `hosttests/cases/test_dwxgmac.c`（XGMAC 软复位、RX 环哨兵轮转、缓存行隔离的
  TX 环、MDIO C22/C45）与 `hosttests/cases/test_tc956x.c`（TAMAP 64 GiB 翻译、PF0/PF1 顺序与反向
  `-ENODEV`、Q8B pre-PMA EMAC_CTL 顺序、GPIO 0/1 PHY 复位、XPCS SGMII/2500BASE-X 序列、QCA8081
  1G/2.5G 切速）均已登记进 `config/test-scenarios.json`（`net.driver.dwxgmac` / `net.driver.tc956x`）。
* **roadmap 归属**：P2「aarch64 网络栈后续」项的两条真机路径均已闭环——Q8B 的 XGMAC 路径 2026-12-12 取证完成（剩余为 RX 轮询节奏与 MSI-X / ITS 升级），RPi 5 的 GEM 路径 2026-12-13 取证完成（`irq_mode=msix`、`timer_rx_frames=0`、8 MiB 往返 SHA256 一致）。

### Orange Pi 6 Plus（CIX P1 CD8160 / Sky1）驱动接入（2026-12-30 ~ 2026-12-31）

面向 Orange Pi 6 Plus（纯 ACPI 无 DTB，`AARCH64_PLATFORM=opi6plus`）的驱动与平台基础设施：

* **Sky1 xHCI**：`kernel/arch/aarch64/driver/sky1_xhci.c` 经 `xhci_platform` 前端暴露 10 个板载 ACPI `PNP0D10` DWC3/xHCI 控制器（`XHC0`–`XHC5`、`USB0`–`USB3`，32 KiB `Memory32Fixed` 位于 `[0x09018000, 0x09300000)`，GICv4 Level/ActiveHigh SPI GSIV `272`–`312`，`_CCA=0`）；使用 `aarch64_xhci_noncoherent_dma_ops()` 显式 D-cache 维护，按 `AC64` 将 DMA 窗口裁剪至 4 GiB，GIC SPI 注册失败时降级 `XHCI_IRQ_MODE_POLL`。`XHCI_MAX_CONTROLLERS` 与 `XHCI_HID_MAX_CONTROLLERS` 提升至 `16`；启动序挂接 `sky1-xhci -> usb-host -> usb-msc`；宿主单测 `test_sky1_xhci`。OPI6P 真机已闭环：10/10 控制器 `running` + `irq=platform`（`poll_fallbacks=0`），GUID 根盘（含枚举顺序反转）、HID 键鼠实际输入与中断增量、USB 3.0 直连与 `05e3:0610` Hub 热插拔、板载 Genesys TF 读卡器（`05e3:0761`）枚举与 MBR 读盘及真断电持久性均已验收。
* **SMMUv3 与多根 PCIe 资源**：`shared/src/acpi_parse.c` 解析全部 IORT Type 4 SMMUv3 节点（`0x0B010000`/`0x0B1B0000`），`kernel/arch/aarch64/driver/smmuv3_check.c` 在 Stage-3 静默中断并核验 bypass 模式（防 `BiosV1.4` 事件风暴，宿主单测 `test_aarch64_smmuv3`）；`kernel/arch/aarch64/platform/dtb.c` 支持多根 `(domain, bus)` `_CRS` 与 Sky1 连续 MMIO32/MMIO64 窗口兜底，`kernel/arch/aarch64/bus/pci.c` 按 `(domain, bus)` 匹配 ECAM 根区间并新增 RTL8126 BAR2/BAR4 预映射与上游桥 MEM+BME 使能。
* **RTL8126 5GbE**：总线无关核心 + PCIe 前端 `kernel/driver/rtl8126.c`（`10ec:8126`、64-bit TX/RX 环、MSI-X/MSI/INTx + 轮询降级、零拷贝 `pbuf` 发送），单向量模式清零 `INT_CFG0_ENABLE_8125`（`0x34` bit 0）以使用 `IntrMask_8125`/`IntrStatus_8125`（`0x38`/`0x3C`），接入 `kernel/net/device.c` 与 lwIP；宿主单测 `test_rtl8126`。OPI6P 真机双口（`eth0`/`eth1`）均运行于纯硬件 MSI-X 中断模式（`timer_rx_frames=0`），DHCP、ICMP（RTT `0.065–0.150 ms`）、`wget`/`curl`、Dropbear SSH 与 `aarch64/opi6plus` 签名 channel 发布（`ospkg-20261231-318`）均已闭环。
* **ACPI 温控与风扇（含 `CIXHA015` `EC0_`）**：`kernel/acpi/acpi_thermal.{h,c}` 枚举 uACPI 命名空间含 `_TMP` 的 `ThermalZone`，将十分之一开尔文换算为 m°C、跨 zone 聚合最大健康读数并隔离连续失败 zone，延迟绑定至 `kernel/arch/aarch64/cpu/thermal.c`（`AARCH64_THERMAL_BACKEND_ACPI_TZ`）并接入 `/proc/thermal` 与 `/bin/monitor`；`kernel/acpi/acpi_fan.{h,c}` 支持标准 `PNP0C0B`/`INTC1044`/`INT3404`（ACPI v4 `_FIF`/`_FPS`/`_FSL`/`_FST` 与 v1 `_ON`/`_OFF`）及 CIX Sky1 `EC0`（`CIXHA015`）`SFMT`/`SFAT`/`SFPF` 三档控制（`ACPI_FAN_MODE_CIX_EC`，`0..33 → SFMT`、`34..66 → SFAT`、`67..100 → SFPF`，带 `last_cix_mode` 缓存），写路径通过 `ACPI_WQ_NOTIFY` 合并到工作队列并桥接 `/dev/fan0`，同时注册 UDM `platform_driver.shutdown` failsafe 钩子；`user/fand` 支持 `--wait-sec N`（`config/inittab.aarch64` 为 `fand:once:/bin/fand --wait-sec 5`）；合成 DSDT 端到端宿主单测 `test_acpi_thermal_fan`（场景 `drivers.acpi.thermal_fan`）。OPI6P 真机已闭环：13/13 ThermalZone 采样正常、`EC0_` 物理风扇三档切换与 30s watchdog failsafe（`WatchdogTripped: 1 → 100%/SFPF`）、GUI Workbench（`wm`/`wm_shell`/`terminal`/`files`/`settings`/`monitor`）与 5 阶段优雅关机 + PSCI SMC `poweroff`/`reboot` 均已验收。详见 [M3 spec](../superpowers/specs/2026-12-30-opi6p-m3-rtl8126-smmuv3-design.md) 与 [M4 spec](../superpowers/specs/2026-12-31-opi6p-m4-thermal-fan-workbench-design.md)。

### USB devfs 驱动（ARCH-14）

位于 `kernel/driver/usb_devfs.c`，头文件 `kernel/include/driver/usb_devfs.h`：

* **devfs 命名空间发布**：通过 `SUBSYS_INITCALL` 向 `devfs` 延迟发布注册表注册 `usb_devfs_register_all()`，在系统引导阶段 `fs_boot_prepare()` 就绪后由 `devfs_publish_deferred()` 自动刷出并遍历所有活跃 USB 设备，挂载 `/dev/usb/<bus>-<port>/<attr>` 目录树。
* **属性集合**：
  - 文本属性：`bus`、`devnum`、`port`、`vendor`、`product`、`class`、`subclass`、`protocol`、`speed`。
  - 二进制属性：`descriptors`（拼接 Device Descriptor 与完整 Configuration 描述符层次树），实现 `usb_attr_read()` 支持任意 `offset` 与 `count` 的切片读取与 EOF 截断。
* **架构解耦**：接入 ARCH-11 多级 devfs 机制，**零新增 syscall、零 UAPI 变更**；配套用户态实用工具 `/bin/lsusb`（`user/lsusb.c`）。

### 帧缓冲驱动

帧缓冲在 `kernel/core/main.c` 中初始化：

* `frame_buffer_early_init` - 从 bootinfo 读取帧缓冲基址和分辨率
* `frame_buffer_init` - 将帧缓冲重映射到 `VIRT_FRAMEBUFFER_OFFSET`
* 在 devfs 中注册为 `/dev/fb`（`devfs_register_chrdev("fb", ...)`）

#### 帧缓冲后端解耦与 RPi5 VideoCore mailbox（2026-12-10）

帧缓冲层此前只有单一后端假设。2026-12-10 起协调器改为**后端可插拔**：

* **后端契约**：`kernel/include/driver/fb_backend.h` 的 `struct fb_backend_ops` 声明模式筛选
  （`filter_modes`）、模式应用（`apply_mode`）、提交后回调（`post_commit`）与能力标志
  （`FB_BACKEND_FLAG_DYNAMIC_REMAP` 标记需要动态重映射的后端，如 RPi 5 的 VideoCore Mailbox）；
  `kernel/driver/fb_state.c` 继续独占写入视图与所有权协调。
* **VideoCore 属性 mailbox 核心**：新增架构中立 `kernel/driver/vc_mbox_fb.c`——能力探测、无锁模式
  过滤、39 字原子模式切换、地址 / 尺寸校验、动态重映射协调与回滚。
* **aarch64 板级附着**：`kernel/arch/aarch64/driver/rpi5_fb.c`（早期启动准备 BCM2712 property
  mailbox 传输，`SUBSYS_PHASE_STORAGE` 的 `rpi5-fb` 子系统探测 VideoCore 帧缓冲，**不直接操作页表**
  以遵守 SMP VMM 门禁）+ `kernel/arch/aarch64/driver/bcm2835_mbox.c`（BCM2712 mailbox 传输）+
  `kernel/include/arch/aarch64/fb_remap.h`（4K ping-pong 重映射）。
* **验证**：宿主单测 `hosttests/cases/test_fb_state.c` 等回归 + 场景 `display.fb.vc_mbox_fb`。
* **roadmap 归属**：P3「aarch64 GUI 栈」项的**真机分辨率约束**据此收窄——真机显示模式不再只能靠
  TF 卡 `config.txt`，内核可经 mailbox 自行设置；实机取证已于 2026-12-13 闭环（`setres -l` 枚举 9 种模式，
  当前 `1920x1080 bpp=32 stride=7680`），仍缺 aarch64 侧 GUI E2E 套件。

#### VirtIO-GPU Modern PCI 2D 显示后端（2026-12-27）

* **驱动**：`kernel/driver/virtio_gpu_pci.c` + `kernel/include/driver/virtio_gpu.h` 实现 Modern
  VirtIO-GPU PCI 2D 显示后端（controlq 命令、DMA 后备缓冲、脏矩形 `flush_rect`、模式切换/回滚与
  隔离保留），接入 `fb_backend_ops` 与 `fb_state` 协调器；`fb_backend_ops` / `fb_state` 增加
  `flush_rect` 路径并接入 `gfx` present。
* **QEMU 默认显示**：`mk/components/run.mk` 在非 headless `DISPLAY` 下为 x86_64 `-M q35` 默认加
  `-vga virtio`（`virtio-gpu-pci` 同时保留 GOP 模式）；aarch64 默认为 `bochs-display`，可通过
  `AARCH64_QEMU_DISPLAY=virtio-gpu-pci` 切换至 `virtio-gpu-pci`，`DISPLAY=none` 时不挂显示设备。
* **验证**：宿主单测 `hosttests/cases/test_virtio_gpu_pci.c` 覆盖 controlq、DMA、脏矩形 flush、
  模式切换/回滚与 quarantine；场景见 `config/test-scenarios.json`。

#### DISP-1A：VirtIO-GPU 2D 呈现链路加速（2026-12-28 ~ 2026-12-29 闭环）

* **驱动能力**：`virtio_gpu_pci.c` 在既有 2D 控制队列上补齐双缓冲翻页（`present_page` / `can_pageflip`）、
  批量脏矩形 `flush_rects`、`cursorq` 硬件光标（`cursor_set_image` / `cursor_move`）与
  `VIRTIO_GPU_EVENT_DISPLAY` 动态分辨率事件轮询（`poll_display_event`）；无 GOP 启动时自举 `fb_state`。
* **协调器与 UAPI**：`fb_backend_ops`/`fb_state` 增加可选钩子与安全封装，`/dev/fb` 与 `/dev/gfx0`
  新增 `FB_CAP_*` 能力查询、批量提交、翻页、光标图像/移动与显示事件轮询 ioctl（`uapi/fb.h`、
  `uapi/gfx.h`）；无钩子后端保持降级兼容（`-ENOTSUP`/逐矩形回退）。
* **用户态**：`libgfx` 暴露 `gfx_get_caps` / 批量 present / 硬件光标 / 显示事件接口；`user/wm`
  在 `FB_CAP_HW_CURSOR` 下鼠标移动零底图重绘、零 `GFX_PRESENT_RECTS`，`bochs-display` / RPi 5
  VideoCore mailbox / x86 UEFI GOP / 无头 `wm-viewer` 自动降级软件光标；GTK 包装器默认
  `show-cursor=on` 避免宿主窗口隐藏指针。
* **验证**：宿主 `test_virtio_gpu_pci` / `test_fb_state` 等回归、双架构构建与 PIE 审计，既有
  GUI-6B/6D 等黄金 PPM 哈希 100% 一致。详见
  [`superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md`](../superpowers/specs/2026-12-28-disp-1a-virtio-gpu-accel-design.md)。

#### 帧缓冲协调器与显示所有权（Display Ownership Coordinator，2026-10-11）

为解决多客户端（如 terminal 终端模拟器与桌面/GUI 应用）并发写入屏幕造成的撕裂与覆盖，帧缓冲层引入了统一的**显示所有权协调器**（`kernel/driver/fb_state.c`，头文件 `kernel/include/driver/fb_state.h`，ioctl UAPI 定义在 `kernel/include/uapi/gfx.h` 并由 `kernel/driver/gfx.c` 分发）：

* **所有权状态机**：
  * 全局维护主所有者 `g_owner` 与回退持有者 `g_fallback`（均为非所有权视图 cookie `const void *cookie`，非 `file_t *`）。
  * 仅当前所有者（或无所有者时的任意 client）允许写入/present。
  * `GFX_ACQUIRE` / `GFX_RELEASE` / `GFX_REGISTER_FALLBACK` / `GFX_REPLACE_FALLBACK` ioctl 驱动状态转移。
  * `g_owner` 异常退出或关闭 fd（最终关闭钩子 `gfx_release_file` 调用 `fb_owner_detach`）时，内核自动将所有权降级并恢复给 `g_fallback`（例如 terminal），避免屏幕被失控应用占据或黑屏。
* **写入路径仲裁**：
  * `fb_gfx_writer_begin`：专供 `gfx0` present 调用，若调用方非当前 `g_owner` 则返回 `-EACCES`。
  * `fb_writer_begin`：传统 writer lease 路径，与 GUI owner 互斥（存在 GUI owner 时返回 `-EBUSY`）。
* **原始 mmap 边界防护（Raw Mmap Boundary Protection）**：
  * 对直接 `mmap("/dev/fb")` 的进程，若系统已存在激活的 GUI owner，禁止可写 mmap（返回 `-EBUSY`）。
  * 现存原始可写 mmap 时，拒绝新的 `GFX_ACQUIRE`（返回 `-EBUSY`）。
  * 只读 mmap 页表项映射为只读 PTE，`do_mprotect` 对 `VMA_IO`（包含 fb 物理页）的写权限变更直接拦截返回 `-EPERM`，杜绝绕过所有权协调器篡改显存。

#### 帧缓冲 cache policy 与映射事务（2026-11-11 闭环）

帧缓冲映射的**内存类型**此前一律为 UC，导致 QEMU Standard VGA RAM 的逐字节拷贝退化为
极慢路径。修复后，cache policy 由 **backend 自证**并与页表映射构成**同一个事务**：

* **policy 由 backend 发布**（`kernel/include/driver/fb_cache.h`，实现 `kernel/driver/fb_state.c`）：
  `fb_cache_policy_t`（`UNCACHEABLE` / `WRITEBACK`）+ `fb_cache_policy_get/set()`。
  **默认 UNCACHEABLE** —— 任何没有"自证是普通 RAM"的 backend（含 generic GOP fallback）
  保持保守选择；只有 QEMU Standard VGA RAM backend 发布 `WRITEBACK`。
  "BAR0 是普通 RAM"这一假设从通用 gfx 层移到 backend 侧（`kernel/arch/x86_64/driver/bga.c`）。
* **policy → 硬件位只有一个翻译点**：`kernel/include/arch/x86_64/pte.h` 的
  `fb_x86_cache_bits()` / `fb_x86_kernel_pmd_flags()` / `fb_x86_user_pte_flags()`。
  kernel 永久映射（`kernel/arch/x86_64/memory/fb_map.c`）、`/dev/fb` 用户别名（只读与可写
  两条路径，`kernel/driver/fb.c`）、early boot 别名（`kernel/arch/x86_64/runtime/printk_fb.c`）
  全部走同一策略 ⇒ 同一物理页不再被两种内存类型访问
  （IA32_PAT 禁止 memory-type aliasing）。
* **映射与 policy 事务化**：`fb_x86_map_checked()` 显式接收候选 policy，**只有在全部叶子
  条目装好并校验通过后才提交全局 policy**；失败时页表回滚且全局 policy 一律不动。
* **early alias 显式撤销**：`fb_x86_revoke_early_alias()` 在永久映射装好后直接清掉 boot
  页表里那几条 PMD（boot 页表就是 kernel 页表，`vmm_init()` 直接采用 boot PGD），
  而不是靠"没人再用"的注释承诺。
* **真设备寄存器不受影响**：`PAGE_KERNEL_PMD_NOCACHE` 的使用者（PCI config / APIC /
  IOAPIC / LAPIC / ACPI / AHCI / e1000 / xHCI）一行未动。

**边界（重要）**：本次只降低像素拷贝时间，**不提供任何无撕裂保证**（仍无 vsync /
page flip / 双缓冲）；且 PTE 位不等于最终有效内存类型 —— PAT / MTRR / CR0.CD-NW /
嵌套分页（NPT/EPT）与宿主 PAT 都参与决定，guest 侧看不到嵌套分页，因此日志明确打印
`effective memory type = NOT EVALUATED`。详见
[changelog](../changelog.md) 2026-11-11 条目与
[fix-report-3](../../.superpowers/sdd/2026-11-11-gfx-uc-wb-probe/fix-report-3.md)。

#### 真机整屏写入 A/B

从仓库根目录构建诊断镜像：

```sh
make PROFILE=x86_64-clang IMAGE_VARIANT=gfx-present-ab \
  KERNEL_EXTRA_CFLAGS=-DOS01_TEST_GFX_PRESENT_AB \
  "$PWD/build/x86_64-clang/image/gfx-present-ab/disk.img"
```

用该镜像启动，在 ash 运行 `/bin/test_gfx --present-ab`。它按 ABBA×2 提交同一帧：
A 走现有拷贝，B 使用 32 位顺序写，两组不改变 framebuffer 映射。每次输出
`total_ns`（ioctl）、`copy_ns`（用户缓冲区到内核 RAM）和 `fb_ns`（写入
framebuffer 的逐行阶段）。像素抽查在计时区间外进行。普通内核不接受诊断 ioctl。
QEMU 可通过 `qemutests/run_test.py --disk <诊断镜像的副本> gfx-present-ab` 验证，
需设置 `OVMF_FIRMWARE` 为配置对应的固件路径。

> **2026-11-15 起**：普通内核的 present 路径**已经**使用宽写（见下节），
> 诊断镜像里的 A 路径显式走逐字节拷贝（`fb_write_row_byte_leased()`），
> 用来保住真机对照的基线；B 路径走宽写（`fb_write_row_wide_leased()`）。
> 两个诊断 writer 与普通 writer 共用同一套 lease / 格式 / 边界检查与
> 同一套地址计算，没有第二套提交循环。

#### 帧缓冲宽写与可见行几何（2026-11-15）

真机是 1024×768、32 bpp、**pitch 4096**（每帧 3 MiB）：字节步幅比
`width*4` 大。历史实现用 `xres * 像素下标` 计算偏移，在这种面板上是错的。

* **分层**：`kernel/include/arch/fb_copy.h` 是**架构中立接口**，
  声明 `fb_copy_rgb32()` 并提供可见行几何帮助函数；实现按架构强链接，
  每个内核只链接自己的一份：`kernel/arch/x86_64/driver/fb_copy.c`
  （32 位顺序写，`kernel/include/arch/x86_64/fb_copy.h`）与
  `kernel/arch/aarch64/driver/fb_copy.c`（逐字节拷贝）。缺实现即链接失败，
  不再有弱默认。
  架构中立的 `kernel/driver/fb.c` 与 `kernel/core/printk.c` **只依赖该接口**，
  不引用任何 `arch/x86_64/` 头。
* **宽写**：x86_64 的 `fb_copy_rgb32()` 在地址与长度都 4 字节对齐时用
  `volatile uint32_t` 顺序写，否则退回字节拷贝；aarch64 保持逐字节拷贝。
  真实硬件上整帧 ~550 ms → ~9 ms。它不是通用 `memcpy` 替代，也不引入内核 SIMD。
* **可见行几何**：`printk_fb_view_t` 描述 `fb / width / height / stride /
  fb_bytes`。所有偏移都从 `stride` 推导；行尾 padding **永不写入**。
  映射范围装不下整行时**整帧拒绝**（不写半个画面）；视图高度会按映射
  实际能覆盖的行数收敛，画面降级而不是变黑。
* **非整像素长度**：`fb_write_row_leased()` 拒绝不是整数像素的字节数
  （`-EINVAL`）。旧实现会把多出来的半像素写进相邻像素。
* **回归**：`hosttests/cases/test_fb_writers.c` 覆盖 8 像素宽 / 48 字节
  pitch 的快照（非零 x/y 写到第 8 个像素、逐像素与前后哨兵校验）、
  越界 / 非整像素长度 / 未持 lease 三类非法请求必须 `-EINVAL` 且显存不变，
  以及滚屏几何（3 扫描行 × 2 可见像素、pitch 12、行尾哨兵；滚动 1 行后
  可见行上移、底行清零、padding 不变；长度差 1 字节时不写）。

### gfx0 设备（`/dev/gfx0`，2026-09-30）

受限 present 设备，提供用户态 2D 图形 API（libgfx）的内核后端。文件位于 `kernel/driver/gfx.c`，ABI 定义在 `kernel/include/uapi/gfx.h`。

**职责**：

- 维护最多 16 项视图表（`g_gfx_table.slot[GFX_MAX_VIEWS=16]`），spinlock 保护分配 / 配置 / 释放
- `GFX_CREATE_VIEW`：校验矩形（减法形式溢出 `x ≤ fb_w && w ≤ fb_w - x`），分配视图槽
- `GFX_GET_INFO`：返回视图的 `width / height / stride / format`
- `GFX_PRESENT`：快照视图矩形 → 校验 `fb_gfx_writer_begin` 所有权 → 释放锁 → 逐行 `syscall_check_user_range` + `copy_from_user_ft` → `fb_write_row_leased`；中途中断返回 `-EFAULT`，前面行可能已更新（spec §4）
- `release_file`：`file_put` 引用为 0 时触发 `gfx_release_file`（调用 `fb_owner_detach`），清槽并释放视图结构
- **不提供 mmap 回调**：用户像素缓冲始终由用户提供，不通过 mmap 映射

**并发模型**：

- 视图表锁只覆盖分配 / 配置 / 释放；**不能跨 `syscall_check_user_range` 或 fault-tolerant copy 持有**（后者可能 longjmp，spinlock 持锁 longjmp 会泄漏）
- `copy_*_ft` 在 fault 时 longjmp 到调用方；调用方确保 spinlock 已释放
- `dup` / `fork` 共享 `file_t` 引用计数，最后 `file_put` 触发 release

**所有权与安全限制**：

- 2026-10-11 起接通帧缓冲所有权协调器：非当前 owner 执行 `GFX_PRESENT` 返回 `-EACCES`
- 能力查询/批量提交/翻页/硬件光标由后端通过 `FB_CAP_*` 暴露：`virtio-gpu-pci` 支持双缓冲翻页与硬件光标（DISP-1A），线性后端仍为单缓冲 + 软件光标降级；非 `virtio-gpu` 后端无 vsync
- 仅 RGB32 host-endian，无 alpha blend
- 视图表固定 16 项（超出需动态扩表）
- 关闭 path 不支持（仅 `file_put` 触发 release）

详见 `docs/gui/gui.md` 第 2 节与第 4 节、`.superpowers/sdd/2026-09-30-2d-graphics-api/`、`.superpowers/sdd/2026-10-07-display-ownership/`。

### TTY 驱动

位于 `kernel/tty/tty.c` + `kernel/tty/console.c`，头文件 `kernel/include/tty/tty.h` + `kernel/include/tty/console.h`：

* `tty_alloc` — 分配 TTY 实例，设置输出/回显回调
* `tty_push_input` — IRQ 上下文中推送字符（来自 keyboard/serial 处理程序）
* `tty_read` — 读取 TTY（规范模式行缓冲或 raw mode 逐字节；阻塞支持）
* `tty_write` — 写入 TTY 输出（路由到 output_char 回调，默认为 `tty_def_output → color_printk + serial`）
* `tty_ioctl` — 处理 TCGETS/TCSETS/TCSETSW/TCSETSF（ICANON/ECHO 映射，ISIG 强制启用）和 FIONREAD（可读字节数）
* `get_dev_tty` / `tty_set_dev_tty` — dev_tty 单例管理（从 devfs.c 迁移至 tty.c 统一管理）

#### 软件终端 (console.c)

新增 VT100 CSI 终端模拟器，位于 TTY write 路径和 framebuffer 之间：

* `console_putchar(char c)` — TTY 输出回调，CSI 状态机解析 VT100 序列并渲染字符
* `console_init()` — 初始化终端光标位置和状态（在用户态启动准备阶段调用）
* `console_blink_tick()` — PIT 100Hz 回调驱动光标下划线闪烁（800ms 周期，IRQ 上下文安全）

**支持的 CSI 序列 (v1):**
| 序列 | 语义 |
|------|------|
| `ESC [ D` / `ESC [ n D` | 光标左移 |
| `ESC [ C` / `ESC [ n C` | 光标右移 |
| `ESC [ K` | 清到行尾 |
| `ESC [ ?25h` / `ESC [ ?25l` | 显示/隐藏光标 |
| `ESC [ n ; m` | SGR 参数分隔（静默忽略） |

### 键盘 devfs 读处理

键盘设备在 `kernel/arch/x86_64/platform/boot.c` 中注册到 devfs：

```c
devfs_register_chrdev("keyboard", NULL, &keyboard_ops);
```

`keyboard_ops` 的 `open` 钩子把每次 `/dev/keyboard` 打开变成一个**输入路由 endpoint**（这样租约能区分同一节点上的两个打开描述），`read` / `poll` 是 NORMAL 路径的兼容桥，`read_file` / `poll_file` 承载租约，`release_file` 是**最终关闭**——它在内核内部撤销租约。

用户空间程序可直接从 `/dev/keyboard` 读取键盘扫描码。

### 鼠标 devfs 注册

鼠标设备同样在 `kernel/arch/x86_64/platform/boot.c` 中注册，但仅在探测成功时：

```c
if (subsys_status("mouse") == 1 &&
    devfs_register_chrdev("mouse", NULL, &mouse_ops) != 0)
    log_err("mouse: failed to register /dev/mouse\n");
```

`mouse_ops` 提供 `read`（8 字节事件流）与 `poll`（事件 ring 非空即 `POLLIN`），以及与键盘同一套 file-aware 钩子（`open` / `read_file` / `poll_file` / `release_file`）。

## 输入路由与独占租约（Input Route，2026-10-22）

> 状态：**已完成**。GUI-2 plan Task 1–4。设计见 [spec](../superpowers/specs/2026-10-20-gui-2-input-focus-design.md)，验证见 [验证报告](../superpowers/reports/2026-10-22-gui-2-validation.md)。

### 位置与职责

`kernel/driver/input_route.c` 插在 **PS/2 驱动** 与 **所有输入字节读者** 之间，是 `/dev/keyboard` 与 `/dev/mouse` 的读路径上唯一的一层。它持有三样东西：

1. **物理键状态**（`kernel/driver/input_ps2.c` 负责成帧）：哪个键真的按住了。**Caps Lock 锁存只在这里翻转一次**——NORMAL 路径的翻译器只*读* route 交给它的修饰键快照，因此 Caps 状态不可能被翻两次。
2. **租约（lease）**：同一时刻至多一个活跃租约，绑定一个 display view。租约存活期间，持有者读 **ACTIVE 队列**，其他文件一律被挡在设备外（读 `EBUSY`、`poll` 报 `POLLERR`），键盘因此不再漏进控制台 TTY。
3. **路由决定**：一个**完整**的扫描序列（绝不半个）被发布到 NORMAL 路径或租约的 ACTIVE 路径之一。

### 两条路径

| 路径 | 谁在读 | 行为 |
|------|--------|------|
| **NORMAL** | 租约之外的普通读者 | 驱动把帧发布到注册的 sink（`input_route_set_normal_sinks()`），行为与 GUI-2 之前一致 |
| **ACTIVE** | 租约持有者的文件 | 队列、授权与错误全部由 route 裁决；每个文件有自己的 endpoint 记录 |

### 锁序

**route → NORMAL queue/poll**。route 从不取 i8042 锁、显示状态锁或显示互斥锁；NORMAL 的 read/poll 在 route 自己的临界区里完成**授权、出队与 waiter 登记**，所以与 publish 的竞态不会丢事件。`input_route_lease_live()` 只取 route 锁，可在显示锁下调用（锁序 `display → route`），保证「有没有租约」的两个答案永不分叉。

### devfs 的 file-aware 钩子

租约要区分「同一个节点上的两个打开描述」，所以 `struct devfs_ops` 追加了两个**可选**的 file-aware 钩子（追加在最后，不改动既有设备 ABI）：

```c
int     (*read_file)(struct file *, uint64_t offset, uint64_t size, void *buffer);
uint32_t (*poll_file)(struct file *, uint32_t requested, struct poll_table *pt);
```

- `read_file` 收到具体的 `file_t`，设备因此能知道**哪一个**读者拥有物理键盘。缓冲区永远是内核内存（`fd_read` 自己弹到内核缓冲再拷到用户态）。
- `poll_file` 为 NULL 时 devfs 回落到旧的节点 poll（`ops->poll`）；**返回 0 是合法的「未就绪」**，绝不会被升级成「永远就绪」。
- `read_file` 返回的错误是**终态**：devfs 不会改走节点 read 重试。
- 没有 file-aware 钩子的设备（例如 tty）行为完全不变。

键盘与鼠标因此注册 `input_route_read` / `input_route_poll`；`input_route_open()` 返回的 `file_t` 的 `dev_private` 指向该设备的 endpoint 状态。

### 租约的授予与撤销

- `input_route_bind(view, kbd, mouse, &generation, &initial_modifiers)`：授予租约。`mouse` 为 NULL 时**只租键盘**，鼠标留在 NORMAL 路径。**活租约会被替换**——旧所有者立刻失去它。`generation` 非零且单调递增。
- `input_route_unbind(view, generation, reason)`：释放。`generation` 必须精确匹配活租约；`reason` 为 0 表示显式清理，非 0 表示被撤销（`EACCES` / `ESTALE` / `EIO`）。**别的 view 或别的代数的清理永远不碰租约**。
- **最终关闭会撤销租约**：绑定文件的 final close（`input_route_release_file()`）在 route 内部撤销租约——先撤销并摘链，**再**放锁，最后才释放 endpoint。因此进程被 SIGKILL 时租约一定回收，不需要内核外部的清扫线程。

### ACTIVE 路径的带外错误

字节流本身**保持原始 Set 1 负载**，错误只经 `errno` / `poll` 带外报告：

| 错误 | 语义 | 粘性 |
|------|------|------|
| `EOVERFLOW` | ACTIVE 流不可信：要么一个序列没能装进 ACTIVE 队列（**数据流有丢失**），要么一个序列跨越 epoch 边界被吞掉（消费者的**键状态**可能已与物理状态分叉） | 整个租约生命周期内粘住：read 与 poll 都持续报告它，直到应用交还租约并重新绑定（新租约从已知一致状态开始） |

### UAPI

`GFX_BIND_INPUT` (0x470A) / `GFX_UNBIND_INPUT` (0x470B) 与 `gfx_bind_input_t`（32 字节，字段偏移由 `_Static_assert` 固定）的完整说明、errno 表见 [docs/gui/gui.md](../gui/gui.md#2-uapi-布局kernelincludeuapigfxh)。`mouse_event_t` 仍是 8 字节的固定 UAPI，键盘仍是 Set 1 原始扫描码负载。

## 中断控制器

x86_64 的中断控制器由 `hw_int_controller_t` 描述。跨架构驱动的注册入口见[中断接口](../arch.md#中断接口)。

```c
typedef struct hw_int_type {
    void (*enable)(uint64_t irq);
    void (*disable)(uint64_t irq);
    uint64_t (*install)(uint64_t irq, void* arg);
    void (*uninstall)(uint64_t irq);
    void (*ack)(uint64_t irq);
} hw_int_controller_t;
```

x86_64 的 `arch_irq_select_controller()` 按 GSI 和平台能力选择 IOAPIC 或 PIC。

## 硬件访问

系统使用以下函数进行硬件访问：

* `inb` - 从 8 位端口读取数据
* `outb` - 向 8 位端口写入数据
* `inw` - 从 16 位端口读取数据
* `outw` - 向 16 位端口写入数据
* `inl` - 从 32 位端口读取数据
* `outl` - 向 32 位端口写入数据

这些端口 I/O 函数定义在 [arch/x86_64/port_io.h](../../kernel/include/arch/x86_64/port_io.h) 中。跨架构的 MMIO 访问使用 [arch/io.h](../../kernel/include/arch/io.h)。

## 驱动程序初始化流程

`kernel_main` 通过架构钩子启动控制器和设备。驱动按[子系统依赖](../subsys/subsys.md)注册，设备节点在 devfs 就绪后发布。[启动顺序](../architecture.md#内核启动顺序)列出控制器、设备、文件系统和用户态之间的依赖。

## 代码结构

### 驱动程序文件

* `kernel/driver/keyboard.c` - 键盘驱动
* `kernel/arch/x86_64/driver/i8042.c` - i8042 共享控制器层（键盘/鼠标字节分流，x86_64）
* `kernel/driver/mouse.c` - PS/2 鼠标驱动
* `kernel/driver/mouse_proto.c` - PS/2 鼠标包解析器
* `kernel/arch/x86_64/driver/serial.c` - 串口驱动（x86_64 COM1）
* `kernel/arch/x86_64/driver/pit.c` - PIT 定时器驱动（x86_64）
* `kernel/arch/x86_64/platform/rtc_cmos.c` - PC-AT CMOS RTC（`rtc_read_datetime`/`rtc_write_datetime` 直连实现）
* `kernel/arch/aarch64/platform/rtc.c` - aarch64 RTC 三后端（PL031 / RPi5 mailbox / UEFI TLV）
* `kernel/driver/ahci.c` - AHCI SATA 驱动（架构中立）
* `kernel/driver/usb_msc.c` - USB 大容量存储 SCSI 命令集与块设备接入
* `kernel/driver/usb_msc_bot.c` - USB 大容量存储 BOT 分帧与恢复
* `kernel/driver/usb_hid_report.c` - USB HID Boot Protocol 报告解码（架构无关）
* `kernel/driver/usb_devfs.c` - USB devfs 属性发布驱动
* `kernel/bus/pci/core.c` - PCI 配置空间访问（架构中立核心）+ `kernel/arch/x86_64/bus/pci.c` / `kernel/arch/aarch64/bus/pci.c` 后端
* `kernel/driver/xhci.c` - xHCI USB 主机控制器驱动（架构中立核心）
* `kernel/driver/xhci_hub.c` - xHCI USB 2.0 Hub 分层枚举
* `kernel/driver/xhci_hid.c` - xHCI HID 中断端点取报告（架构中立）
* `kernel/driver/xhci_msc.c` - xHCI ↔ MSC 批量传输适配（架构中立）

### 驱动程序头文件

* `kernel/include/driver/keyboard.h` - 键盘驱动头文件
* `kernel/include/driver/i8042.h` - i8042 控制器层头文件
* `kernel/include/driver/mouse.h` - PS/2 鼠标驱动头文件
* `kernel/include/driver/mouse_proto.h` - PS/2 包解析器头文件
* `kernel/include/uapi/mouse.h` - `/dev/mouse` 用户态事件 ABI（8 字节）
* `kernel/include/driver/serial.h` - 串口驱动头文件
* `kernel/include/driver/pit.h` - PIT 定时器驱动头文件
* `kernel/include/driver/rtc.h` - RTC 实时时钟驱动头文件
* `kernel/include/driver/ahci.h` - AHCI SATA 驱动头文件
* `kernel/include/driver/xhci.h` - xHCI 驱动头文件
* `kernel/include/driver/usb_devfs.h` - USB devfs 驱动头文件
* `kernel/include/driver/usb_msc.h` - USB 大容量存储 SCSI 层头文件
* `kernel/include/driver/usb_msc_bot.h` - USB 大容量存储 BOT 分帧头文件
* `kernel/include/driver/usb_hid_report.h` - USB HID 报告解码头文件
* `kernel/include/driver/pci.h` - PCI 驱动头文件

### 设备相关头文件

* `kernel/include/arch/x86_64/pic.h` - PIC/IOAPIC 控制器头文件（已从中立 intr/ 下沉）
* `kernel/include/time/timer.h` - 定时器设备头文件
* `kernel/include/block/blockdev.h` - 块设备层头文件

## 多硬件生产者与 SUBSYS_INITCALL 裁决规范

当同一逻辑设备（如 `/dev/keyboard`、`/dev/mouse`、块设备或网卡）存在多种可选硬件后端/总线生产者（如 `USB-HID`、`i8042 PS/2`、`virtio-input`）时，驱动开发与初始化必须遵循以下四条规范：

1. **消费抽象与路由中立化**：逻辑设备节点（`devfs_ops`）、事件队列与路由层留在 `kernel/driver/`，不依赖任何具体总线或控制器（如 `i8042`、`xHCI`、`virtio-mmio`）。
2. **硬件生产者彼此零耦合**：各硬件生产者只负责探测/驱动自身硬件并向统一路由/核心层注入事件；**禁止**在某个硬件驱动内部直接 `#include`、探测或退避另一套硬件驱动（例如 `ps2_kbd.c`/`ps2_mouse.c` 不得引用 `xhci_hid.h` 或反向退避，`xhci_hid.c` 也不得感知 `i8042`）。
3. **集中到 `SUBSYS_INITCALL` 裁决层**：设备探测顺序、优先级与启用裁决由独立的平台裁决单元通过 `SUBSYS_INITCALL` + `register_subsys_deps()` 声明拓扑依赖并在统一相位完成：
   - 高优先级总线/热插拔后端先完成探测（如 `device-boot` → `usb-hid`）；
   - 裁决入口按优先级检查已就绪后端，命中则跳过低优先级硬件探测，未命中再按需调用对应硬件驱动的初始化函数；
   - 例：`kernel/arch/x86_64/driver/input_arbitrate.c` 在 `SUBSYS_PHASE_STORAGE` 依赖 `usb-hid`，优先使用 `xhci_hid_keyboard_bound()` / `xhci_hid_mouse_bound()`，仅在未绑定 USB-HID 时按需调用 `ps2_kbd.c::keyboard_init()` / `ps2_mouse.c::mouse_init()`。
4. **devfs 节点按实际可用性注册**：`arch_boot_device_nodes()` 仅在子系统就绪或至少一个硬件后端已绑定时注册对应 `/dev/*` 节点。

## 扩展驱动程序

### 添加新驱动程序的步骤

1. 确认设备所在总线和匹配方式，按[硬件接入指南](bringup-guide.md)选择驱动框架。
2. 将通用逻辑放在 `kernel/driver/`，公共头放在 `kernel/include/driver/`。平台专用的硬件访问放在架构目录。
3. 在驱动的探测路径申请资源、注册[中断](../interrupt/interrupt.md)并发布设备。处理探测失败和设备移除时的资源释放。
4. 通过 `SUBSYS_INITCALL()` 注册初始化入口，声明所需阶段和依赖。按[测试规范](../testing/testing-policy.md)验证驱动和设备生命周期。

## 注意事项

1. **中断处理函数应尽量简短**：中断处理函数执行时间过长会影响系统响应速度
2. **及时发送 EOI 信号**：处理完中断后应及时发送 EOI 信号，否则会阻止后续中断
3. **硬件访问的安全性**：访问硬件寄存器时应注意安全性，避免误操作
4. **错误处理**：应适当处理硬件错误，提高系统稳定性
5. **资源管理**：应合理管理硬件资源，避免资源泄漏

## 调试技巧

1. **串口调试**：使用串口驱动输出调试信息
2. **中断跟踪**：在中断处理函数中添加调试信息
3. **寄存器检查**：检查硬件寄存器状态
4. **时序分析**：分析硬件操作的时序要求
5. **模拟器调试**：使用 QEMU 等模拟器进行调试

## roadmap P4 硬件适配待办（技术底账）

> roadmap P4 只保留状态指针；剩余项的现状、缺口与完成条件记在此处。
> 缺口口径 = 能力门 + 驱动框架 + 设备注册面 + 验收套件的全量对比。

| 项 | 现状边界 | 剩余工作 | 完成条件 |
|----|----------|----------|----------|
| **真机启动 (USB) —— 物理实机验收** | 代码路径与 QEMU 验收已闭环（x86_64 `SUITE=usb-boot` 6/6 子用例：`readonly` / `dual` / `ahci` / `persistence` / `superspeed` / `hub`；另有 `SUITE=usb-hid` 覆盖 `direct`/`hub` × `SMP=1`/`2`）。**aarch64 侧已先行闭环**（QEMU `test-aarch64-usb-boot` + RPi5 真机 USB 根盘，见 [aarch64-usb-boot-qualification.md](aarch64-usb-boot-qualification.md)） | x86_64 仍需制作实机可引导 USB 盘，验证 UEFI + bootloader + xHCI 实机硬件自举路径 | 采集真实控制器 BDF、固件版本、外设 `VID:PID`、协商速度、物理拓扑与热拔插日志 |
| **USB 大容量存储的协议与介质覆盖** | 仅 **BOT**（协议 0x50，`kernel/driver/xhci.c:2018-2021` 门禁）、**512 字节逻辑块**（`kernel/driver/usb_msc.c:18`，非 512 直接拒绝）、**32 位 LBA**（越界即 `-EINVAL`）；**热插拔重探测与用户态挂载入口已闭环**（`xhci_msc` 动态 `probe`/`disconnect`、`SYS_mount`=101 / `SYS_umount2`=102、`/bin/mount` & `/bin/umount`） | 无 **UAS**、无 **4Kn**（无 `READ_CAPACITY_16`，仅 `SCSI_OP_READ_CAPACITY_10`）、无 **>2 TiB** | Linux usb-storage 对齐的协议与介质覆盖 |
| **NVMe 驱动** | **全树无 nvme 代码**——`kernel/` 下 `nvme` 零命中，仅 `user/lspci.c:45` / `:111` 有类名字符串 | PCIe NVMe 1.4+ 控制器驱动：Admin/IO 队列对与 Doorbell 机制，替代 AHCI 成为高性能块设备 | 块设备层接入 + 读写 E2E |
| **HPET clocksource** | **全树无 hpet 实现**——`kernel/`、`user/`、`libc/` 三棵树零命中 | 真实硬件跨平台高精度定时器源 | 时钟源注册 + 跨平台 E2E |
| **ACPI 电源管理（休眠部分）** | **uACPI 7.0.0 AML 集成已落地**（`kernel/acpi/`、`thirdpart/uacpi`、`OS01_HAS_AML`）：双架构命名空间与 OSL；x86_64 `_PRT` 路由、`_S5` 关机、FADT 重启、`MAX_GSI=64` + `IRQF_SHARED` 共享 SCI、电源键固定事件与 GPE 终态；AArch64 UEFI 透传 `FACP`/`DSDT`/`SSDT` 与 `HW_REDUCED_ACPI` `_PRT`/`_CRS`；实机回归清单见 [`acpi-aml-hw-regression.md`](acpi-aml-hw-regression.md) | **S3 睡眠/唤醒**：SLP_TYP 选择、进入与唤醒路径、真机验证（全树无 `SLP_TYP` / `suspend` / `resume` 实现） | 真机 S3 进入与唤醒恢复 |

---

## USB Boot HID 输入与验收

- **范围**：x86_64 下 USB Boot Protocol 键盘与鼠标（支持直连 xHCI root port 与单层 USB 2.0 Hub），通过 `input_route` 与 PS/2 共用消费租约与 `/dev/keyboard`、`/dev/mouse`、TTY 路由；无 i8042 时仍自动初始化 `/dev/mouse` 与控制台输入。
- **验收套件**：`make PROFILE=x86_64-clang test-qemu SUITE=usb-hid`（覆盖 `direct`/`hub` × `SMP=1`/`2` 四组，`i8042=off`，使用 QMP `input-send-event` 与 `device_del`，并验证共享 Hub 上 USB BOT 存储并发与 detach 后持久化）。
- **回归与实机记录**：见 [docs/driver/usb-hid-qualification.md](usb-hid-qualification.md)（`test-host`、`test-static`、`SUITE=phase-0`、`SUITE=gui`、`SUITE=usb-boot` 6/6 子用例及 `aarch64-clang MODE=smp` 均 exit 0；`test-harness` 因 4 项目录/mock 同步问题 exit 2；物理实机与 HS Hub Split/TT 在纯 QEMU 环境下未验证）。
