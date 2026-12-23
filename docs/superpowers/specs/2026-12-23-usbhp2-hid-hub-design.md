# USBHP-2 设计方案：M2 HID 键鼠重连与多级 Hub 级联拓扑

- **日期**：2026-12-23
- **里程碑**：`USBHP-2`（M2 HID 键鼠重连与多级 Hub 级联拓扑）
- **前置**：`USBHP-1`（M1 核心热插拔引擎与 `/dev/usb` 安全生命周期，已合入 `master`）
- **目标范围**：
  1. `xhci.c` / `xhci_hub.c`：支持多级 Hub（`depth 1..5`）运行期下游端口状态监控、单端口增量探测（含嵌套 Hub BFS）及任意节点拔出时的子树自底向上递归销毁。
  2. `usb_devfs.c`：支持多级拓扑路径（`<bus>-<root_port>.<p1>.<p2>...`），消除 Hub 与下游子设备的 `/dev/usb` 路径冲突。
  3. `xhci_hid.c` / `xhci_hotplug.c`：将 HID 键鼠接入 `USBHP-1` 统一热插拔事件流，解除 `depth <= 1` 限制（支持 `depth 0..5` 多级 Hub 祖先链监控），在拔出退役并完成 UDM 注销后释放 `s_kind_bound[k]`，支持反复拔插动态重枚举与重绑定，同时保留拔出补发按键抬起/鼠标松键防粘连契约。

---

## 1. 现状缺口分析

基于 `USBHP-1`（`1ccbeba`）的审计结果，存在 4 处结构性缺口：

1. **缺少任意子树回收原语**：`xhci_reclaim_root_port_slots_locked()` 只能按 Root Port 整体回收；当 Hub 下游某个端口或中间级 Hub（`depth >= 1`）拔出时，必须仅回收该节点及其后代子树（严格自底向上：最深叶子先于父 Hub 销毁），而不影响同 Root Port 下的祖先或兄弟节点。
2. **缺少 Hub 运行期端口监控与增量探测**：`xhci_hub.c` 目前仅在启动（`xhci_hub_probe_tree`）或 Root Port 插入（`xhci_hub_probe_root_port`）时做一次 BFS，无法感知运行期插入到已有 Hub（含空 Hub 或嵌套 Hub）下游端口的新设备或拔出事件。
3. **`usb_devfs` 路径在 Hub 下游冲突**：当前路径格式为 `/dev/usb/<bus>-<port_num>/<attr>`，而所有 Hub 下游设备的 `slot->port_num == loc.root_port`，导致 Hub 与其子设备路径重叠（`-EEXIST`）。
4. **`xhci_hid.c` 单向退役且限于 `depth <= 1`**：
   - `s_kind_bound[k]` 在首次绑定后永不清零，拔出后无法再次绑定；
   - `xhci_hid_bind_slot()` 拒绝 `slot->loc.depth > 1U` 与 `hub->hub_ss`，仅维护最多 2 个 depth-1 Hub 监控器；
   - 缺少供 `xhci_hotplug.c` 调用的 `xhci_hid_detach_slot()` 与 `xhci_hid_attach_slot()` 动态生命周期接口。

---

## 2. 架构设计

### 2.1 多级拓扑子树遍历与自底向上回收（`xhci.c` / `xhci.h`）

在 `xhci.c` 中新增基于 `slot->loc.parent_slot` 与 `slot->loc.depth` 的纯拓扑辅助函数（均在持有 `ctrl->io_lock` 时调用，循环上限 6 跳防环）：

- `xhci_slot_is_descendant_of(ctrl, slot_id, ancestor_slot_id)`：判断 `slot_id` 是否等于 `ancestor_slot_id` 或其后代。
- `xhci_find_child_slot_locked(ctrl, parent_slot, parent_port)`：定位挂接在 `(parent_slot, parent_port)` 的直接子 slot。
- `xhci_collect_subtree_slots_locked(ctrl, root_slot_id, out_slots, cap)` 与 `xhci_collect_root_port_slots_locked(ctrl, root_port, out_slots, cap)`：按 `depth = 5` 递减至 `0` 收集待销毁 slot 列表（不释放 slot），便于热插拔引擎先卸载 HID 绑定并记录 `usb_devfs` 拓扑路径。
- `xhci_reclaim_subtree_locked(ctrl, root_slot_id, out_reclaimed, out_count, cap)`：按 `depth = 5` 递减至 `0` 调用 `xhci_free_slot_locked()`，确保叶子设备与下级 Hub 严格先于上级 Hub 完成 `Disable Slot` 和 DMA 释放。

### 2.2 拓扑感知的 `/dev/usb` 路径（`usb_devfs.c` / `usb_devfs.h`）

遵循 Linux sysfs 拓扑命名约定：
- `depth == 0`：`/dev/usb/<bus>-<root_port>/<attr>`（例如 `1-2`，与 `USBHP-1` 及现有单测 100% 兼容）。
- `depth > 0`：`/dev/usb/<bus>-<root_port>.<p1>.<p2>.../<attr>`（例如 `1-2.1`、`1-2.1.3`），逐级解码 `loc.route` 的 4-bit nibble。

在 `usb_devfs_slot_t` 中保存不可变快照字段 `depth` 与 `route`，新增 `usb_devfs_unregister_location(bus_id, root_port, depth, route)`；原有 `usb_devfs_unregister_slot(bus_id, port_num)` 作为 `(depth=0, route=0)` 的兼容包装保留。

### 2.3 运行期 Hub 下游端口监控与单端口探测（`xhci_hub.c` / `xhci_hotplug.c`）

1. **单端口探测 API**：`xhci_hub_probe_port(ctrl, hub_slot_id, port, out_new_slots, out_count, cap)` 对指定 Hub 的下游端口执行 `xhci_hub_reset_port()` → `xhci_child_location()` → `hub_probe_location()`，若新接入设备本身是 Hub 则继续 `xhci_hub_probe_bfs()`，一次发现整棵新接入子树（直至 `depth 5`）。
2. **端口状态读取与变更清除**：导出 `xhci_hub_poll_port_status(ctrl, hub_slot_id, port, &status, &change, deadline_ns)` 与 `xhci_hub_clear_port_changes(ctrl, hub_slot_id, port, ss, change, deadline_ns)`。
3. **运行期 Hub 轮询策略（`xhci_hotplug.c`）**：
   - 统一热插拔线程按 `XHCI_HUB_POLL_INTERVAL_NS`（200ms）周期、严格 **自顶向下（`depth = 0..4`）** 扫描所有在线活跃 Hub。自顶向下顺序确保上级 Hub 端口断开时立即级联销毁整个下级子树，不对已断链的下级 Hub 发起无效控制传输。
   - 对每个下游端口 `1..hub_nports`：
     - 读取 `status` 与 `change` 并清除变更位；
     - 若存在 `existing_child` 且（`change & C_CONNECTION` 或 `!(status & CONNECTION)` 或 `!(status & ENABLE)`）：按「收集子树 → HID 卸载 → 自底向上回收 slot → 锁外注销 `usb_devfs`」流程销毁 `existing_child` 子树，并清除 `hub->hub_port_probed_mask` 对应位；
     - 若 `(status & CONNECTION)` 且当前无子 slot 且对应端口未标记 `probed`（或刚发生 `C_CONNECTION`）：标记 `probed` 并调用 `xhci_hub_probe_port()`，随后为全部新增 slot 锁外发布 `usb_devfs` 并调用 `xhci_hid_attach_slot()`。

### 2.4 `xhci_hid.c` 多级 Hub 监控与动态重绑定

1. **多级祖先链监控**：
   - 将 `XHCI_HID_MAX_HUB_MONITORS` 扩展为 10（2 类 HID × 最多 5 级祖先 Hub）。
   - `xhci_hid_bind_slot()` 放开 `depth <= 5U`（允许 USB2 与 USB3 SuperSpeed Hub），逐级校验从直接父 Hub 到 Root Port Hub 的整条祖先链，为链上每个 Hub 复用或准备 `xhci_hid_hub_mon`，并在 `xhci_hid_dev` 中记录 `chain_len`、`chain_hub_slot[5]`、`chain_hub_port[5]`。
   - 保持现有 fail-closed 契约：祖先链缺失/无效或监控端点 MPS 不足时直接拒绝绑定，不发 `SET_PROTOCOL`；`xhci_hid_service_once()` 仍在投递 HID 报表前优先检查所有祖先 Hub 监控位图，任一祖先 Hub 报对应下游端口变更或 Hub 状态变更即刻退役并补发按键抬起/鼠标松键。
2. **动态注销与重绑定生命周期**：
   - 当 `xhci_hid_retire_dev_locked()` 退役无 UDM 设备的实例时立即清零 `s_kind_bound[kind]`；对已注册 UDM 的实例，在 `xhci_hid_drain_pending_unplugs()` 确认 `device_hot_unplug()` 非 `-EBUSY` 完成后再清零 `s_kind_bound[kind]`，杜绝复写仍在注销中的静态 `s_usb_ifaces[kind]`。
   - 新增 `xhci_hid_detach_slot(ctrl, slot_id, reason)`：在 `s_hid_service_lock -> ctrl->io_lock` 下退役该 slot 对应的 HID 设备与 Hub 监控器，解锁后立即执行防粘连抬起事件投递与 UDM `device_hot_unplug()` 排空。
   - 新增 `xhci_hid_attach_slot(ctrl, slot_id)`：先锁外排空挂起的 UDM unplug，再检查未绑定候选并调用 `xhci_hid_bind_slot()` 完成动态重绑定。

---

## 3. 锁序 DAG 不变量（`KERNEL_LOCKDEP=1`）

严格维持 `USBHP-1` 建立的无环锁序：

```
s_hid_service_lock  ──▶  ctrl->io_lock  ──▶  ctrl->psc_queue.lock (leaf)
devfs_lock (leaf)          [永不在 ctrl->io_lock 或 s_hid_service_lock 内获取]
UDM s_registry_lock / s_class_lock  [永不在 ctrl->io_lock 或 s_hid_service_lock 内获取]
```

- `xhci_hotplug.c` 卸载路径：获取 `io_lock` 收集受害者列表并释放 → 调用 `xhci_hid_detach_slot()`（内部 `s_hid_service_lock -> io_lock`，锁外发抬起与 `device_hot_unplug`）→ 获取 `io_lock` 执行 `xhci_reclaim_*_locked()` 并释放 → 锁外注销 `usb_devfs`。
- `xhci_hotplug.c` 挂载路径：`xhci_hub_probe_*()` → `io_lock` 下创建 `usb_devfs` 快照并释放 → 锁外注册 `usb_devfs` → 调用 `xhci_hid_attach_slot()`（锁外排空 unplug 与 UDM 注册，仅在 `xhci_intr_in_prepare_locked` 与 commit 阶段短暂持锁）。

---

## 4. 验收计划

1. **主机单元测试（`hosttests`）**：
   - 多级 Hub（depth 0 → 1 → 2）级联拔出顺序测试（叶子 → 中间 Hub → 根 Hub），且不影响兄弟分支；
   - `usb_devfs` 多级拓扑路径（`1-2`、`1-2.1`、`1-2.1.3`）注册、读取与按拓扑注销测试；
   - HID 键鼠多轮「按住键/鼠标按键 → 拔出补发释放防粘连 → 排空 UDM → 动态重绑定 → 恢复输入」循环测试（覆盖直连与多级 Hub 下游）；
   - 运行期 Hub 下游端口状态变化触发自动拔出回收与重连绑定测试；
   - `test_xhci_ext_suite`、`test_usb_hotplug`、`test_usb_devfs`、`test_vfs_devfs_suite`、`test_lockdep` 及 `KERNEL_LOCKDEP=1` 编译全绿。
2. **双架构编译与 QEMU QMP E2E**：
   - `x86_64-clang` 与 `aarch64-clang`（`qemu-virt` / `rpi5` / `dragon-q8b`）内核构建全绿；
   - 双架构 headless QEMU QMP E2E 验证：直连 `usb-kbd`/`usb-mouse` 多轮热插拔重绑定、以及 `usb-hub` + 下游 `usb-kbd`/`usb-mouse` 拔插与 Hub 级联拔出恢复，零卡键、零页错/panic。
