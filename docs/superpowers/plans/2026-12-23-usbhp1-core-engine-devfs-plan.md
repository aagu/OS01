# USBHP-1 实施计划：xHCI 热插拔核心引擎与 `/dev/usb` 安全生命周期

> **日期**：2026-12-23
> **对应设计方案**：[`docs/superpowers/specs/2026-12-23-usbhp1-core-engine-devfs-design.md`](../specs/2026-12-23-usbhp1-core-engine-devfs-design.md)
> **工作分支**：`feat/usbhp1-core-engine`（基线 `afd9688`）
> **状态**：已评审通过（APPROVE）

---

## 阶段划分与提交规划

按 5 个逻辑提交分阶段推进，每阶段完成后立即运行对应宿主测试与构建门禁：

### Phase 0：设计方案与实施计划（Commit 1）
- 文件：
  - `docs/superpowers/specs/2026-12-23-usbhp1-core-engine-devfs-design.md`
  - `docs/superpowers/plans/2026-12-23-usbhp1-core-engine-devfs-plan.md`
- 评审通过（`APPROVE`）后提交：`docs(usbhp1): add M1 hotplug core engine and devfs lifecycle spec and plan`。

### Phase 1：`devfs` 安全注销与引用计数 `usb_devfs`（Commit 2）
- 修改：
  - `kernel/include/fs/devfs.h`：`struct devfs_ops` 末尾追加 `void (*release_node)(void *private_data)`；声明 `devfs_unregister()`、`devfs_unregister_path()`。
  - `kernel/fs/devfs.c`：
    - `devfs_node_t` 增加 `removed`、`deferred_release`、`active_ops` 及退役链表指针 `retired_next`。
    - 新增 `devfs_acquire_node()` / `devfs_release_node()` 与内部无重复加引用辅助函数 `devfs_read_acquired()` / `devfs_poll_acquired()`，改造 `devfs_read`、`devfs_read_file`、`devfs_write`、`devfs_mmap`、`devfs_poll`、`devfs_poll_file`、`devfs_ioctl_node`、`devfs_ioctl_file`、`devfs_open_node`、`devfs_release_file`，已注销节点返回 `-ENODEV`（`poll` 返回 `POLLNVAL`）。
    - 同步更新 `devfs_get_private()` 与 `devfs_get_file_ops()`，支持在 `active_ops > 0` 的在途回调期间安全解析已退役节点，避免并发注销导致在途读返回 `NULL`。
    - 实现 `devfs_unregister_node()`（摘除叶节点、挂入退役表、空父目录剪枝、延迟释放 `private_data`）。
    - 导出 `devfs_unregister()` / `devfs_unregister_path()`。
  - `kernel/include/driver/usb_devfs.h` & `kernel/driver/usb_devfs.c`：
    - 引入 `usb_devfs_slot_t` 原子引用计数快照，移除裸 `struct xhci_slot *` 与一次性 `s_usb_devfs_registered` 限制。
    - 实现 `usb_devfs_snapshot_create()`、`usb_devfs_register_snapshot()`、`usb_devfs_register_slot()` 与 `usb_devfs_unregister_slot(uint8_t bus_id, uint8_t port_num)`。
- 验证：
  - `test_vfs_devfs_suite`、`test_usb_devfs`、`test_pci_devfs` 全绿。
- 提交：`feat(devfs,usb): add safe devfs_unregister and refcounted dynamic usb_devfs`。

### Phase 2：xHCI PSC 有界队列、根端口回收/重枚举与统一热插拔线程（Commit 3）
- 修改：
  - `kernel/include/driver/xhci.h`：
    - 定义 `XHCI_PSC_QUEUE_CAP`、`XHCI_PSC_DEBOUNCE_NS`、`struct xhci_psc_event`、`struct xhci_psc_queue`，嵌入 `struct xhci_controller`。
    - 声明 `xhci_trb_psc_port_id()`、`xhci_psc_queue_init()`、`xhci_psc_enqueue()`、`xhci_psc_dequeue_ready()`、`xhci_free_slot_locked()`、`xhci_reclaim_root_port_slots_locked()`、`xhci_hub_probe_root_port()`。
  - `kernel/driver/xhci_pci.c` & `kernel/driver/xhci_platform.c`：
    - 在控制器初始化路径中（紧随 `mutex_init(&ctrl->io_lock)`）显式调用 `xhci_psc_queue_init(ctrl)`。
  - `kernel/driver/xhci.c`：
    - 实现 `xhci_psc_queue_init()` / `xhci_psc_enqueue()` / `xhci_psc_dequeue_ready()`（带 `lock_init` 惰性防御初始化）。
    - 修正 `xhci_poll_event_internal()` 与 `xhci_intr_in_pump_locked()` 中的 `XHCI_TRB_TYPE_PORT_STATUS_EVT` 解析为 `xhci_trb_psc_port_id(&evt)` 并入队 `xhci_psc_enqueue()`。
    - 拆分 `xhci_free_slot_locked()` 与加锁包装的 `xhci_free_slot()`，并实现 `xhci_reclaim_root_port_slots_locked()`（`xhci_intr_in_retire_locked` + `xhci_free_slot_locked`）。
  - `kernel/driver/xhci_hub.c`：
    - 从 `xhci_hub_probe_tree()` 提取 `xhci_hub_probe_root_port(ctrl, port_num, &out_slot_id)` 供启动枚举与运行期热插共用。
  - `kernel/include/driver/xhci_hotplug.h` & `kernel/driver/xhci_hotplug.c`（新增）：
    - 实现 `xhci_hotplug_handle_port()`、`xhci_hotplug_service_once()`（使用 `mutex_trylock(&ctrl->io_lock)`）、`arch_usb_hotplug_start_worker()` 与 `xhci_hotplug_worker_started()`。
    - 无 HID 设备时只要存在 xHCI 控制器即启动 worker；每周期驱动事件环泵、处理去抖就绪的 PSC/溢出复扫，并委托 `xhci_hid_service_once()`。
  - `kernel/driver/xhci_hid.c` & `kernel/include/driver/xhci_hid.h`：
    - 导出 `xhci_hid_service_once()` 供统一热插拔线程调用；更新 `xhci_hid_can_lock()` 与 `xhci_hid_detach_controller()` 检查 `s_worker_started || xhci_hotplug_worker_started()`；`arch_usb_hid_start_worker()` 委托给 `arch_usb_hotplug_start_worker()`。
  - `kernel/init/services.c`：声明并调用 `arch_usb_hotplug_start_worker()`。
  - `kernel/Makefile`：将 `driver/xhci_hotplug.c` 加入 USB 驱动源列表（双架构）。
- 验证：
  - `test_xhci_suite`、`test_xhci_ext_suite`、`test_usb_hid_report`、`test_usb_msc` 全绿。
  - `x86_64-clang`、`aarch64-clang`（`qemu-virt` / `rpi5` / `dragon-q8b`）`validate-kernel` & `validate-uefi` 全绿。
- 提交：`feat(xhci): add bounded PSC queue, slot reclaim, and unified hotplug worker`。

### Phase 3：宿主单测、`KERNEL_LOCKDEP=1` 验证、测试目录与 QMP E2E 脚本（Commit 4）
- 新增/修改：
  - `hosttests/cases/test_usb_hotplug.c`：覆盖 PSC 队列（Port ID/去抖/合并/溢出）、Slot 回收复用、`devfs_unregister_path` 已打开句柄 `-ENODEV` + 空目录剪枝 + 并发在途读（含 `devfs_get_private`）零 UAF、`usb_devfs` 动态增删与释放后零 UAF，以及 `mini-lockdep` 锁序验证。
  - `hosttests/cases/test_usb_devfs.c`：适配 `devfs_unregister_path` mock 并扩展动态注销用例。
  - `hosttests/mk/drivers.mk`（或对应 mk 文件）：配置 `usb-hotplug` 链接规则。
  - `config/test-scenarios.json`：注册 `usb_hotplug` 场景；运行 `regen-test-catalog` 与 `check-test-catalog`、`check-scenarios`。
  - `qemutests/usb_hotplug_e2e.py`：新增基于 QMP `device_add`/`device_del` 的双架构最小热插拔 E2E 探针脚本。
- 验证：
  - `test_usb_hotplug`、`test_usb_devfs`、`test_vfs_devfs_suite`、`test_xhci_suite`、`test_xhci_ext_suite`、`test_pci_devfs`、`test_usb_hid_report`、`test_usb_msc` 全绿。
  - `KERNEL_LOCKDEP=1` 宿主测试全绿。
  - 所有静态审计脚本（`syscall_boundary_audit.py`、`driver_model_boundary_audit.py`、`assertion_policy_audit.py`、`boot_boundary_audit.py`、`header_object_audit.py`、`stack_frame_audit.py`、`check-test-catalog`、`check-scenarios`）全绿。
- 提交：`test(usb,devfs): add USBHP-1 hosttests, lockdep checks, and QMP E2E probe`。

### Phase 4：路线图状态更新与补丁导出（Commit 5）
- 更新 `docs/roadmap.md` 中 `USBHP-1` 状态与完成说明。
- 提交：`docs(roadmap): mark USBHP-1 core engine and devfs lifecycle implemented`。
- 导出 `os01-usbhp1-patches.tar.gz` 与 `APPLY.md`。
