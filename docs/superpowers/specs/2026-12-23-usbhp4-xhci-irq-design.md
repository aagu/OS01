# USBHP-4: xHCI 中断驱动化设计与验收规格

- **日期**: 2026-12-23
- **里程碑**: `USBHP-4` (M4 — xHCI 中断驱动化)
- **基线**: `origin/master` (`649a0dd`, 已含 `USBHP-1`/`USBHP-2`/`USBHP-3`)
- **适用架构**: `x86_64` (PCIe MSI-X/MSI + INTx + Poll), `aarch64` (`qemu-virt` PCIe MSI-X/MSI/INTx, RPi5 RP1 平台中断, Q8B 平台钩子与轮询兜底)

## 1. 背景与目标

`USBHP-1`~`USBHP-3` 已经打通了 xHCI 统一热插拔线程 (`xhci_hotplug.c`)、根口/Hub 级联动态拓扑、HID 热插拔重绑与 MSC/GPT 动态块设备生命周期，但当前控制器仍运行在纯轮询模式：

1. `xhci_run()` 显式清零 `USBCMD.INTE`，`xhci_setup_interrupter0()` 清零 `IMAN.IE`。
2. `xhci_hotplug_worker_fn()` 固定每 10ms 唤醒一次轮询 Event Ring，即便系统完全空闲也会持续产生 100 次/秒定时器唤醒。
3. 同步命令/传输等待 (`xhci_poll_event_internal()`) 采用短睡眠/忙等轮询。

`USBHP-4` 的目标是将 xHCI 升级为**中断驱动优先、异常自动降级轮询**架构：

- **三级 PCI 中断接入**: `MSI-X / MSI -> INTx (GSI) -> Poll`，与 `virtio_net_pci.c` 保持架构一致，并在 UDM 设备上注册 `RESOURCE_IRQ`（使 `/proc/devices` 可见）。
- **平台中断接入**: RPi5 (`rp1_xhci.c`) 支持通过 `rp1_irq_prepare`/`rp1_irq_commit` (`RP1_IRQ_EDGE_RISING`) 绑定平台中断，缺少中断描述符或注册失败时平滑回退轮询；Q8B (`q8b_xhci.c`) 保持安全轮询兜底。
- **事件驱动热插拔线程**: 所有在线控制器均为中断模式、且无待处理 PSC 防抖与活跃 Hub 轮询时，`xhci_hotplug` 线程无限期阻塞在 `wait_queue_t` 上，**空闲期间定时器唤醒增量为 0**；中断到达后 ISR 直接唤醒工作线程与命令/传输等待者。
- **自动降级轮询门禁**: 当控制器处于中断模式但连续出现 `XHCI_IRQ_SILENT_FALLBACK_THRESHOLD` (2) 次“事件环已有完成事件但未收到中断”时，自动关闭 `USBCMD.INTE`/`IMAN.IE` 并降级至 `XHCI_IRQ_MODE_POLL`，记录 `poll_fallback_count`。
- **可观测性**: 新增 `/proc/usbstat`（参照 `/proc/netstat` 风格），暴露 `irq_wakes`、`timer_wakes`、`irq_events`、`poll_fallbacks` 及逐控制器 `irq_mode`/`irq_count`/`irq_vector`/`poll_fallbacks`。

## 2. 核心设计

### 2.1 控制器中断状态与寄存器操作 (`xhci.h`, `xhci.c`)

在 `struct xhci_controller` 中新增：

- `enum xhci_irq_mode`: `XHCI_IRQ_MODE_POLL = 0`, `XHCI_IRQ_MODE_INTX`, `XHCI_IRQ_MODE_MSI`, `XHCI_IRQ_MODE_MSIX`, `XHCI_IRQ_MODE_PLATFORM`。
- `uint32_t irq_vector`（记录 MSI/MSI-X vector、INTx GSI 或平台 IRQ source）。
- `volatile uint64_t irq_count`（ISR 触发次数，原子递增）。
- `volatile uint32_t irq_pending`（ISR 置 1，等待者消费后清零，避免丢失唤醒）。
- `uint32_t irq_silent_misses`、`uint32_t poll_fallback_count`。
- `wait_queue_t event_wq`、`bool event_wq_init`（用于 `xhci_poll_event_internal()` 同步事件等待）。
- `bool irq_enabled`（硬件 `INTE`/`IMAN.IE` 是否已打开）。

寄存器定义补充：

- `XHCI_STS_EINT = (1U << 3)`（`USBSTS` Event Interrupt，W1C）。
- `XHCI_IMOD_DEFAULT = 160U`（约 40 µs 中断节流间隔，250ns 单位，避免高频中断风暴同时保持亚毫秒延迟）。

关键硬件操作：

1. `xhci_irq_enable(ctrl)`:
   - 仅当 `ctrl->irq_mode != XHCI_IRQ_MODE_POLL` 且控制器处于运行态时生效。
   - 先 W1C 清除历史 `USBSTS.EINT` 与 `IMAN.IP`，写入 `IMOD = XHCI_IMOD_DEFAULT`，写入 `IMAN = XHCI_IMAN_IP | XHCI_IMAN_IE`，置位 `USBCMD.INTE`（保留 `USBCMD.RS` 等位），设置 `ctrl->irq_enabled = true`。
2. `xhci_irq_disable(ctrl)`:
   - 清除 `USBCMD.INTE`，清除 `IMAN.IE`（并 W1C `IMAN.IP`），设置 `ctrl->irq_enabled = false`。
3. `xhci_irq_handle(ctrl)` (ISR 入口，严格无锁/无睡眠):
   - 读取 `USBSTS` 与 `IMAN`。
   - 对共享 `INTX` 模式，若 `(usbsts & XHCI_STS_EINT) == 0 && (iman & XHCI_IMAN_IP) == 0`，判定为非本设备中断并直接返回 `false`。
   - 若 `usbsts & XHCI_STS_EINT`，写 `XHCI_STS_EINT`（仅清 EINT W1C 位）。
   - 若 `ctrl->irq_enabled`，写 `XHCI_IMAN_IP | XHCI_IMAN_IE` 至 `IMAN`（W1C 清 IP 同时保持 IE=1）。
   - 原子递增 `ctrl->irq_count`，`__ATOMIC_RELEASE` 置 `ctrl->irq_pending = 1`。
   - 唤醒 `ctrl->event_wq` (`wait_queue_wake_all`) 并调用 `xhci_hotplug_notify_irq(ctrl)`。
4. `xhci_irq_fallback_to_poll(ctrl, reason)`:
   - 关闭硬件中断 (`xhci_irq_disable(ctrl)`)，切换 `ctrl->irq_mode = XHCI_IRQ_MODE_POLL`，递增 `ctrl->poll_fallback_count`，唤醒 `ctrl->event_wq` 与 `xhci_hotplug_notify_irq(ctrl)` 让工作线程立刻切回 10ms 周期调度。

### 2.2 PCI 与平台中断接线 (`xhci_pci.c`, `rp1_xhci.c`, `q8b_xhci.c`)

- **`xhci_pci.c`**:
  - 在 `xhci_probe()` 完成 `xhci_probe_ports(ctrl)` 后（早期同步枚举结束后）调用 `xhci_pci_setup_irq(pdev, ctrl)`：
    1. 尝试 `pci_alloc_irq_vectors(pdev, 1U, 1U, PCI_IRQ_FLAG_MSIX | PCI_IRQ_FLAG_MSI)` + `pci_irq_request(pdev, 0U, xhci_pci_irq_cb, ctrl, "xhci")`。成功则依据 `pdev->msix_enabled` 设置 `XHCI_IRQ_MODE_MSIX` 或 `XHCI_IRQ_MODE_MSI`，向 `&pdev->dev` 注册 `RESOURCE_IRQ`。
    2. 失败则回退 `pci_route_gsi(pdev, &gsi)` + `arch_irq_register_gsi(gsi, xhci_pci_irq_cb, ctrl, "xhci")` + `pci_set_intx(pdev, true)`，设置 `XHCI_IRQ_MODE_INTX`，注册 `RESOURCE_IRQ`。
    3. 均失败则保持 `XHCI_IRQ_MODE_POLL`。
    4. 若成功进入中断模式，调用 `xhci_irq_enable(ctrl)`。
  - 在 `xhci_remove()` 和 `xhci_shutdown()` 中，先 `xhci_unpublish_controller(ctrl)`（内部先关中断再 halt 控制器），再调用 `xhci_pci_teardown_irq(pdev, ctrl)` 释放 MSI-X/MSI 或反注册 INTx GSI。
- **`rp1_xhci.c`**:
  - `struct aarch64_rp1_xhci_slot` 增加可选 `bool has_irq; uint32_t irq_source;`。当 DTB/平台槽位提供了有效 `RP1_USBHOST_SRC_MIN..RP1_USBHOST_SRC_MAX` 中断源时，通过 `rp1_irq_prepare(..., RP1_IRQ_EDGE_RISING, ...)` + `rp1_irq_commit()` 挂载 `XHCI_IRQ_MODE_PLATFORM`，向平台 `struct device` 添加 `RESOURCE_IRQ` 并启用 `xhci_irq_enable(ctrl)`；若无中断源或失败则保持 `XHCI_IRQ_MODE_POLL`。shutdown 时释放 `rp1_irq_release`。
- **`q8b_xhci.c`**:
  - 保留显式 `XHCI_IRQ_MODE_POLL` 兜底路径（等待后续平台 GIC SPI 描述符接入）。

### 2.3 事件驱动热插拔线程 (`xhci_hotplug.c`)

`xhci_hotplug_next_wait_ns(now_ns)` 计算下一次睡眠时长：

1. 若 `s_hotplug_irq_pending != 0` 或 `xhci_hid_has_pending_unplug()`，返回 `0`（立即继续服务）。
2. 遍历在线控制器：
   - 任一控制器为 `XHCI_IRQ_MODE_POLL` -> 上限 `10ms` (`XHCI_HOTPLUG_WORKER_PERIOD_NS`)。
   - 任一控制器有未到期 PSC 防抖条目 -> 上限该条目剩余时间（至少 1ms）。
   - 任一控制器有活跃 Hub 槽位 -> 上限距下次 Hub 轮询 (`200ms`) 的剩余时间。
3. 若以上均不满足，返回 `UINT64_MAX`（无限期睡眠）。

等待实现（无丢失唤醒）：

- **无限期睡眠** (`wait_ns == UINT64_MAX`): `wait_queue_arm(&s_hotplug_wq)` -> 复查 `s_hotplug_irq_pending` -> 为 0 则 `schedule(); arch_local_irq_enable();` -> `wait_queue_disarm_wq(&s_hotplug_wq)`。不创建任何内核定时器，保证空闲期 `timer_wakes` 增量为 0。
- **限时睡眠** (`0 < wait_ns < UINT64_MAX`): 使用 `create_timer(xhci_hotplug_timer_cb, NULL, jiffies)` + `add_timer()`，再 `wait_queue_arm` -> 复查 `s_hotplug_irq_pending == 0 && s_hotplug_timer_pending == 0` -> `schedule()` -> `wait_queue_disarm_wq` -> `destroy_timer()`。按实际触发源分别计入 `irq_wakes` 或 `timer_wakes`。

### 2.4 命令/传输同步等待与静默中断降级门禁 (`xhci.c`)

在 `xhci_poll_event_internal()` 中：

- 每次先非阻塞尝试 `xhci_event_pop_locked()`。
- 当环为空、处于中断模式且调度器已就绪 (`vfs_sched_ready() && current && current->pid != 0`) 时：
  - 使用短超时窗口（最大 50ms，不超过剩余总超时）在 `ctrl->event_wq` 上执行 `arm -> recheck ctrl->irq_pending -> schedule -> disarm`。
  - 若由中断唤醒，清零 `ctrl->irq_silent_misses`。
  - 若由超时唤醒且 `ctrl->irq_pending == 0`，立即再次检查 `xhci_event_pop_locked()`：如果此时读到了硬件完成事件，说明中断未送达（silent IRQ），递增 `ctrl->irq_silent_misses`；达到 `XHCI_IRQ_SILENT_FALLBACK_THRESHOLD` (2) 后调用 `xhci_irq_fallback_to_poll(ctrl, "silent-irq")`。

### 2.5 `/proc/usbstat` 与 `/proc/devices`

- `/proc/devices`: 由 UDM `device_add_resource(&pdev->dev, RESOURCE_IRQ, ...)` 自动展示 `res irq <N> flags=0x... name=xhci-msix/msi/intx`。
- `/proc/usbstat`: 新增 procfs 文件（参照 `/proc/netstat`）：
  ```
  irq_wakes <u64>
  timer_wakes <u64>
  irq_events <u64>
  poll_fallbacks <u64>
  ctrl xhci0 irq_mode=<msix|msi|intx|platform|poll> irq_count=<u64> irq_vector=<u32> poll_fallbacks=<u32>
  ```

## 3. 验收标准

1. **宿主单测 (`hosttests`)**: 覆盖 ISR `USBSTS.EINT`/`IMAN.IP` W1C 应答与共享 INTx 过滤、IRQ/Poll 模式切换、`xhci_hotplug_next_wait_ns()` 空闲无限期睡眠 vs PSC 防抖/Hub/Poll 限时策略、无丢失唤醒统计、以及静默中断自动降级轮询门禁；全量 `test`、`scan_tests --check-drift`、`scenario_catalog --check` 通过。
2. **多架构与 Lockdep 编译**: `x86_64-clang`（含 `KERNEL_LOCKDEP=1`）、`aarch64-clang` (`qemu-virt`, `rpi5`, `dragon-q8b`) 全部构建通过。
3. **双架构 QEMU QMP E2E (`qemutests/usb_hotplug_e2e.py`)**:
   - `/proc/devices` 包含 xHCI 的 `res irq` 记录。
   - `/proc/usbstat` 显示 xHCI 运行在中断模式 (`irq_mode=msix` / `msi` / `intx`)，热插拔与传输期间 `irq_count` 与 `irq_wakes` 显著增长，且空闲窗口内 `timer_wakes` 增量为 0。
   - 原有 Phase 1（直连 HID）、Phase 2（Hub 级联）、Phase 3（MSC GPT U 盘挂载与校验）在中断模式下全部通过。
