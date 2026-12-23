# USBHP-1 设计方案：xHCI 热插拔核心引擎与 `/dev/usb` 安全生命周期

> **日期**：2026-12-23
> **对应路线图**：`docs/roadmap.md` — 「USB 热插拔完整支持」`USBHP-1`（M1，P0）
> **工作分支**：`feat/usbhp1-core-engine`（基线 `afd9688`）
> **状态**：已评审通过（APPROVE）

---

## 1. 背景与目标

OS01 已具备 UDM-4 `device_hot_unplug()`、USB 接口总线契约（`kernel/bus/usb/core.c`）、xHCI 控制器枚举与 `xhci_free_slot()` 原语，以及 `xhci_hid.c` 中的单向拔出退役路径。当前存在四个核心缺口阻塞运行期 USB 热插拔：

1. **无独立于 HID 的热插拔后台线程**：现有 `arch_usb_hid_start_worker()` 仅在存在已绑定 HID 设备时启动，无 HID 外设时事件环无人消费。
2. **PSC 事件被丢弃且 Port ID 解析有误**：`xhci.c` 在 `xhci_poll_event_internal()` 与 `xhci_intr_in_pump_locked()` 中直接丢弃 `XHCI_TRB_TYPE_PORT_STATUS_EVT`，且误用 `(evt.control >> 24)` 读取 Port ID（xHCI 规范 §6.4.2.3 定义 Port ID 位于 DW0 bits 31:24，即 `(evt.parameter >> 24) & 0xFF`）。
3. **`devfs` 缺少运行期注销能力**：`devfs.c` 只有注册没有注销，且未保护在途 I/O 与节点私有数据释放的并发竞态。
4. **`usb_devfs` 为一次性快照且持有裸 `xhci_slot *`**：`s_usb_devfs_registered` 阻止运行期增删，且 `usb_attr_ctx_t` 直接解引用 `struct xhci_slot *`，Slot 释放后必然触发 UAF。

**USBHP-1 目标（M1 垂直切片）**：
1. 抽离独立于 HID 的控制器级热插拔 kthread（无 HID 时也启动并消费事件环）。
2. 在 `xhci.c` 中实现有界 PSC 事件队列（去抖、合并、溢出全扫回退）与根端口热拔插 Slot/EP 回收复用。
3. 在 `devfs.c` 中实现 `devfs_unregister()` / `devfs_unregister_path()`，保证已打开句柄安全返回 `-ENODEV`、并发在途 I/O 零 UAF、空父目录自动剪枝。
4. 重构 `usb_devfs.c`，移除一次性发布门禁与裸 `xhci_slot *`，改为引用计数快照对象与动态增删 `/dev/usb/<bus>-<port>/*`。

**非目标（留待 M2–M5）**：多级 Hub 运行期级联拔插与 HID 重绑定（`USBHP-2`）、MSC 块设备运行期注销与 `bcache` 清理（`USBHP-3`）、xHCI 中断驱动化（`USBHP-4`）、`mount`/`umount` 系统调用（`USBHP-5`）。

---

## 2. 跨层锁序与 `mini-lockdep` 契约

严格定义以下无环锁序（DAG），全路径禁止反向加锁或持自旋锁睡眠：

```
Layer 1 (mutex):    s_hid_service_lock (xhci_hid.c)
Layer 2 (mutex):    ctrl->io_lock      (per-controller xhci_controller)
Layer 3 (spinlock): ctrl->psc_queue.lock (leaf spinlock_irqsave, 仅保护 PSC 队列)
Layer 4 (spinlock): devfs_lock         (leaf spinlock_irqsave, 仅保护 devfs 树)
```

关键约束：
- `ctrl->psc_queue.lock` 为纯叶锁：持有期间不调用分配器、不睡眠、不获取 `io_lock` 或 `devfs_lock`。允许在持有 `ctrl->io_lock` 时（事件环消费路径）或无锁时（worker 出队路径）获取 `ctrl->psc_queue.lock`。
- `devfs_lock` 为纯叶锁：绝不在持有 `ctrl->io_lock` 时调用 `devfs_register_*` / `devfs_unregister_*`；`devfs` 内部调用 `ops->release_node()` 前必须先释放 `devfs_lock`。
- `usb_devfs` 的 `usb_devfs_slot_t` 引用计数使用原子操作（`__atomic_add_fetch` / `__atomic_sub_fetch`），不引入额外互斥锁。

---

## 3. 详细设计

### 3.1 xHCI 控制器级 PSC 有界队列（`xhci.h`, `xhci.c`, `xhci_pci.c`, `xhci_platform.c`）

#### 数据结构
在 `struct xhci_controller` 内嵌固定容量队列（零运行期分配）：

```c
#define XHCI_PSC_QUEUE_CAP      32U
#define XHCI_PSC_DEBOUNCE_NS    (50ULL * 1000000ULL) /* 50 ms 默认去抖窗口 */

struct xhci_psc_event {
    uint8_t  port_id;       /* 1-based root port ID */
    uint64_t timestamp_ns;  /* 最近一次 PSC 事件时间戳 */
};

struct xhci_psc_queue {
    spinlock_T            lock;
    bool                  lock_init;
    struct xhci_psc_event entries[XHCI_PSC_QUEUE_CAP];
    uint8_t               head;
    uint8_t               count;
    bool                  overflow;
    uint32_t              overflow_count;
};
```

#### 核心语义
1. **初始化路径**：在 `kernel/driver/xhci_pci.c`（紧随 `mutex_init(&ctrl->io_lock)`）与 `kernel/driver/xhci_platform.c`（紧随 `mutex_init(&ctrl->io_lock)`）中显式调用 `xhci_psc_queue_init(ctrl)`；同时在 `xhci_psc_enqueue()` / `xhci_psc_dequeue_ready()` 保留 `lock_init` 防御性惰性初始化，兼容宿主测试中直接零初始化的 `struct xhci_controller`。
2. **Port ID 提取修正**：统一通过 `xhci_trb_psc_port_id(const struct xhci_trb *evt)` 返回 `(uint8_t)((evt->parameter >> 24) & 0xFF)`；若 `port_id == 0` 或（在 `max_ports > 0` 时）`port_id > ctrl->max_ports`，记警告并忽略。
3. **入队与同端口去抖合并（`xhci_psc_enqueue(ctrl, port_id, now_ns)`）**：
   - 持 `psc_queue.lock`：
   - 若队列中已存在相同 `port_id`，直接更新该条目的 `timestamp_ns = now_ns`（刷新去抖窗口，不占新槽位）。
   - 若未存在且 `count < XHCI_PSC_QUEUE_CAP`，追加到队尾 `(head + count) % XHCI_PSC_QUEUE_CAP`。
   - 若队列已满，置 `overflow = true` 并递增 `overflow_count`（绝不静默丢弃）。
4. **出队与去抖判断（`xhci_psc_dequeue_ready(ctrl, now_ns, debounce_ns, &out_port, &out_rescan)`）**：
   - 持 `psc_queue.lock`：
   - 若 `overflow == true`：清零 `overflow`、`head`、`count`，置 `*out_rescan = true` 返回 `true`（触发对该控制器全部根端口状态复扫）。
   - 否则按 FIFO 扫描队列：找到首个满足 `now_ns >= entry.timestamp_ns` 且 `now_ns - entry.timestamp_ns >= debounce_ns` 的条目，取出并紧凑前移后续元素，置 `*out_port = entry.port_id`、`*out_rescan = false` 返回 `true`。
   - 无就绪条目则返回 `false`。
5. **事件环采集点**：`xhci_poll_event_internal()` 与 `xhci_intr_in_pump_locked()` 遇到 `XHCI_TRB_TYPE_PORT_STATUS_EVT` 时，调用 `xhci_psc_enqueue(ctrl, xhci_trb_psc_port_id(&evt), xhci_now_ns())`。

### 3.2 根端口热拔插 Slot/EP 回收与重枚举（`xhci.c`, `xhci_hub.c`）

1. **`xhci_free_slot` 锁语义拆分**：
   - 新增 `void xhci_free_slot_locked(struct xhci_controller *ctrl, uint8_t slot_id)`（要求调用方已持 `ctrl->io_lock`，供 `xhci_reclaim_root_port_slots_locked()` 与锁内错误路径调用）。
   - 现有公共 `void xhci_free_slot(struct xhci_controller *ctrl, uint8_t slot_id)` 改为在内部通过 `xhci_lock(ctrl)` / `xhci_unlock(ctrl)` 包裹调用 `xhci_free_slot_locked()`，从而保障 `hub_probe_location()` 内所有 17 处无锁错误回滚路径在运行期热插拔时均线程安全，不与并发命令/事件环竞争。
2. **提取单根端口枚举函数**：在 `xhci_hub.c` 导出 `int xhci_hub_probe_root_port(struct xhci_controller *ctrl, uint8_t port_num, uint8_t *out_slot_id)`，复用 `xhci_hub_probe_tree()` 的 Tier-0 根端口逻辑（`xhci_port_reset` → `hub_probe_location`），消除重复代码。
3. **根端口 Slot 回收（`xhci_reclaim_root_port_slots_locked`）**：
   - 查找 `ctrl->slots[1..XHCI_MAX_MANAGED_SLOTS]` 中满足 `slot->loc.root_port == port_num` 且 `slot->loc.depth == 0` 的槽位（M1 仅限直连根端口设备；M2 扩展至 Hub 下游子树）。
   - 对槽位上所有活跃中断端点（`dci = 2..slot->max_dci`）调用 `xhci_intr_in_retire_locked(ctrl, slot_id, dci)`。
   - 调用 `xhci_free_slot_locked(ctrl, slot_id)`，执行 `Disable Slot`、清 `DCBAA[slot_id]`、释放端点环与 DMA、置 `ctrl->slots[slot_id] = NULL`，使 `slot_id` 可被 xHC 立即复用。
4. **PORTSC 变更位清理**：读取 `PORTSC` 判断 `CCS`（bit 0）与 `CSC`（bit 17），清除 W1C 状态位（`CSC | PEC | WRC | OCC | PRC | PLC | CEC`）时遵循 xHCI §5.4.8：保留 `PP`（bit 9），清零 `PED`（bit 1，避免误禁端口）与 `PR`（bit 4）。
5. **单端口事件处理流程（`xhci_hotplug_handle_port(ctrl, bus_id, port_num)`）**：
   - **步骤 1（探测现状，持 `io_lock`）**：读取 `PORTSC`，记录 `connected = (portsc & XHCI_PORTSC_CCS) != 0`、`csc = (portsc & XHCI_PORTSC_CSC) != 0`；清 W1C 变更位；检查该根端口是否已有活跃 `slot_id`。
   - **步骤 2（必要时先拆旧设备）**：若 `!connected` 且存在旧槽位，或 `connected && csc` 且存在旧槽位（快速拔插替换）：
     - 释放 `io_lock` → 调用 `usb_devfs_unregister_slot(bus_id, port_num)`（先撤走 `/dev/usb` 入口，再释放内核槽位）。
     - 重新获取 `io_lock` → 调用 `xhci_reclaim_root_port_slots_locked(ctrl, port_num)`。
   - **步骤 3（连接时枚举新设备）**：若 `connected` 且当前该端口无活跃槽位：
     - 释放 `io_lock` → 调用 `xhci_hub_probe_root_port(ctrl, port_num, &new_slot_id)`。
     - 若成功，在 `io_lock` 下校验 `ctrl->slots[new_slot_id]` 有效并通过 `usb_devfs_snapshot_create(bus_id, slot)` 创建快照（注意：仅拷贝内存，不调用 `devfs`），随后**释放 `io_lock`** 再调用 `usb_devfs_register_snapshot(snap)`（内部调用 `devfs_register_path()`），严格遵守 `io_lock` 与 `devfs_lock` 永不嵌套的锁序。

### 3.3 统一热插拔后台线程（`xhci_hotplug.c`, `xhci_hotplug.h`, `xhci_hid.c`, `services.c`）

- 新增 `kernel/driver/xhci_hotplug.c` 与 `kernel/include/driver/xhci_hotplug.h`（仅使用中立头文件 `<arch/clocksource.h>`、`<sched/task.h>`，不含架构 `#ifdef`）：
  - `int arch_usb_hotplug_start_worker(void)`：只要 `xhci_controller_count() > 0`（即使无任何 HID 设备）即在 BSP 启动热插拔 kthread，周期 10ms，并置 `s_hotplug_worker_started = true`。
  - `bool xhci_hotplug_worker_started(void)`：导出运行态查询接口供 `xhci_hid.c` 的 `xhci_hid_can_lock()` 与 `xhci_hid_detach_controller()` 复用，确保将 worker 启动迁移到统一热插拔线程后 `xhci_hid` 的加锁门禁与 `sync_drain` 判定始终生效。
  - `void xhci_hotplug_service_once(uint64_t now_ns)`：
    1. 遍历已发布的 `xhci_controller`（`bus_id = ci + 1`）：若控制器 `running && !poisoned`，使用 `mutex_trylock(&ctrl->io_lock)`（与 `xhci_hid.c` 一致，避免某控制器的慢速批量传输阻塞其他控制器的热插拔轮询）成功后再调用 `xhci_intr_in_pump_locked(ctrl, 64)` 排空事件环并解锁 `io_lock`。
    2. 循环调用 `xhci_psc_dequeue_ready(ctrl, now_ns, debounce_ns, &port_id, &rescan)`：若 `rescan` 则遍历 `1..ctrl->max_ports` 调用 `xhci_hotplug_handle_port`；否则处理单个 `port_id`。
    3. 调用 `xhci_hid_service_once(now_ns)`（弱符号回退为空操作），由单一 USB 后台线程统一驱动事件环与 HID，避免双线程争抢事件环。
- `kernel/init/services.c`：调用 `arch_usb_hotplug_start_worker()`；`arch_usb_hid_start_worker()` 委托给 `arch_usb_hotplug_start_worker()`（保持源码兼容且不重复起线程）。

### 3.4 `devfs` 安全注销（`devfs.h`, `devfs.c`）

#### 新增接口
- `struct devfs_ops` 末尾追加可选回调：
  ```c
  void (*release_node)(void *private_data);
  ```
- 新增公共注销接口（与 `devfs_register_chrdev` / `devfs_register_path` 对称）：
  ```c
  int devfs_unregister(const char *name);
  int devfs_unregister_path(const char *path);
  ```

#### 节点生命周期与并发安全
在 `devfs_node_t` 中新增：
```c
bool               removed;           /* 已从树中摘除，禁止新操作 */
bool               deferred_release;  /* 等待 active_ops 归零后释放 private_data */
uint32_t           active_ops;        /* 当前在途 I/O 引用计数（devfs_lock 保护） */
struct devfs_node *retired_next;      /* 已注销节点单链表（devfs_lock 保护） */
```

> **退役记录保留权衡说明**：与既有 `ARCH-10 §7.3`「已发布节点永不释放」（见 `hosttests/cases/test_vfs_devfs_suite.c:283-286`）相比，本方案允许节点从可见目录树摘除并释放其 `private_data`（通过 `release_node`），但保留 `devfs_node_t` 记录壳在 `devfs_retired_head` 单链表中不 `kfree`。这样 `devfs_acquire_node()` 无需解引用未知 `vfs_node->fs_data` 指针即可在 `devfs_lock` 下安全区分「已注销的 devfs 节点（返回 `-ENODEV`）」与「非 devfs 节点」。

1. **操作入口加引用（`devfs_acquire_node` / `devfs_release_node`）与无重复加引用辅助函数**：
   - `devfs_read`、`devfs_read_file`、`devfs_write`、`devfs_mmap`、`devfs_poll`、`devfs_poll_file`、`devfs_ioctl_node`、`devfs_ioctl_file`、`devfs_open_node`、`devfs_release_file` 统一通过 `devfs_acquire_node(vfs_node, &is_removed)` 获取设备记录：
     - 持 `devfs_lock` 检查 `candidate` 是否在活跃树中：若在树中且 `!candidate->removed`，执行 `candidate->active_ops++` 后解锁返回 `candidate`。
     - 若不在树中，扫描 `devfs_retired_head` 链表：若命中则置 `*is_removed = true` 返回 `NULL`；否则置 `*is_removed = false` 返回 `NULL`。
   - 为避免回退路径二次获取引用，`devfs_read_file()` 与 `devfs_poll_file()` 内部抽取 `devfs_read_acquired(dev, node, ...)` 与 `devfs_poll_acquired(dev, ...)`，确保每次调用仅增减一次 `active_ops`。
   - 调用完驱动回调后执行 `devfs_release_node(dev)`：
     - 持 `devfs_lock` 递减 `dev->active_ops--`。
     - 若 `dev->active_ops == 0 && dev->deferred_release`：取出 `release_fn = dev->ops ? dev->ops->release_node : NULL` 与 `priv = dev->private_data`，清空 `dev->private_data = NULL` 与 `dev->deferred_release = false`，解锁后调用 `release_fn(priv)`。
2. **`devfs_get_private()` 与 `devfs_get_file_ops()` 在途读安全**：
   - 在 `devfs_lock` 下：若 `candidate` 在活跃树中，返回 `candidate->private_data` / `candidate->ops`。
   - 若 `candidate` 位于 `devfs_retired_head` 链表中且 **`candidate->active_ops > 0`**（说明当前线程正处于已持引用的在途 `ops->read`/`write`/`ioctl` 回调内部，`private_data` 尚未被延迟释放），同样返回 `candidate->private_data` / `candidate->ops`，避免并发注销时在途 `usb_attr_read()` 误得 `NULL`；当 `active_ops == 0` 时返回 `NULL`。
3. **已打开句柄错误码**：
   - 当 `is_removed == true`：
     - `devfs_read` / `devfs_read_file` / `devfs_write` / `devfs_ioctl_node` / `devfs_ioctl_file` / `devfs_mmap` / `devfs_open_node` 返回 **`-ENODEV`**。
     - `devfs_poll` / `devfs_poll_file` 返回 **`POLLNVAL`**。
     - `devfs_release_file` 安全返回（不解引用已释放 `private_data`）。
   - 当 `node` 非 devfs 节点（`is_removed == false` 且返回 `NULL`）：保持现有返回值不变（零回归）。
4. **注销与空目录剪枝（`devfs_unregister_node`）**：
   - 校验并拆分路径 `devfs_split_path()`。
   - 持 `devfs_lock` 查找目标节点：不存在返回 `-ENOENT`，目录返回 `-EISDIR`。
   - 从父目录双链表摘除叶节点，置 `leaf->removed = true` 并头插至 `devfs_retired_head`；向上检查父目录（不含 `devfs_root`），若 `first_child == NULL` 则一并摘除、置 `removed = true` 并挂入 `devfs_retired_head`。
   - 若 `leaf->active_ops == 0`：立即取出 `release_fn` 与 `priv` 并清空 `leaf->private_data = NULL`，解锁后调用 `release_fn(priv)`；否则置 `leaf->deferred_release = true` 交由最后一个在途操作释放。
5. **重新注册同名路径**：旧节点已从父目录摘除，后续热插同一端口时 `devfs_register_path()` 会分配全新 `devfs_node_t`（新单调 `id`）挂入树中，与仍持有旧 fd 的句柄完全隔离。

### 3.5 引用计数动态 `usb_devfs`（`usb_devfs.h`, `usb_devfs.c`）

1. **移除一次性门禁与裸 `xhci_slot *`**：
   - 删除 `s_usb_devfs_registered` / `s_usb_devfs_published` 静态锁死逻辑；`usb_devfs_register_all()` 改为扫描当前全部已配置槽位并调用 `usb_devfs_register_slot()`（幂等）。
   - 引入引用计数快照对象 `usb_devfs_slot_t`：
     - 保存 `refcount`（原子）、`bus_id`、`slot_id`、`port_num`、`speed`、`struct usb_device_descriptor desc`、以及深拷贝的 `raw_descriptors` / `raw_descriptors_len`。
     - `usb_devfs_slot_get()` / `usb_devfs_slot_put()` 管理生命周期，引用归零时释放 `raw_descriptors` 与 `usb_devfs_slot_t`。
   - `usb_attr_ctx_t` 持有 `usb_devfs_slot_t *slot_ref`（不再持有 `struct xhci_slot *`）。
2. **注册与注销 API**：
   - `usb_devfs_slot_t *usb_devfs_snapshot_create(uint8_t bus_id, const struct xhci_slot *slot)`：从 `slot` 深拷贝元数据构造快照对象（可在 `io_lock` 内安全调用而不触碰 `devfs_lock`）。
   - `int usb_devfs_register_snapshot(usb_devfs_slot_t *snap)`：若目标路径已有旧条目则先注销，再为 10 个属性分别分配 `usb_attr_ctx_t` 并 `devfs_register_path()` 注册（`.read = usb_attr_read, .release_node = usb_attr_release_node`），在 `io_lock` 外调用。
   - `int usb_devfs_register_slot(uint8_t bus_id, const struct xhci_slot *slot)`：便捷封装（`snapshot_create` + `register_snapshot` + `slot_put`）。
   - `int usb_devfs_unregister_slot(uint8_t bus_id, uint8_t port_num)`：遍历 10 个属性路径调用 `devfs_unregister_path()`，触发 `usb_attr_release_node()` 归还引用并释放 `ctx` 与 `usb_devfs_slot_t`，空目录 `/dev/usb/<bus>-<port>` 自动剪枝。
   - `usb_devfs_format_attr()` 保留现有签名以兼容现有单测调用，内部复用公共格式化辅助函数。

---

## 4. 验证与测试策略

1. **新增宿主单元测试 `hosttests/cases/test_usb_hotplug.c`**（注册到 `config/test-scenarios.json` 并 `regen-test-catalog`）：
   - **PSC 队列契约**：Port ID 从 `evt.parameter >> 24` 正确解析；同端口去抖合并与时间戳刷新；未满去抖窗口不出队、满窗口按序出队；队列溢出置位 `overflow` 并触发全端口复扫；非法 `port_id=0` 丢弃。
   - **Slot 回收与复用**：`xhci_reclaim_root_port_slots_locked` 正确调用 `Disable Slot`、清 DCBAA、释放 rings/`raw_descriptors`、置空 `ctrl->slots[slot_id]`，并可被后续热插复用。
   - **`devfs` 安全注销与并发在途读零 UAF**：
     - 注册 → 打开获得 `vfs_node_t` → 注销 → 旧句柄 `read`/`write`/`ioctl` 返回 `-ENODEV`，新 `lookup`/`readdir` 不可见，空父目录已剪枝。
     - 模拟在途读（`active_ops > 0`）期间调用 `devfs_unregister_path()`：验证在途读内 `devfs_get_private(node)` 仍成功返回有效指针且 `release_node` 延迟至在途读退出后才执行，零 UAF。
     - 同路径重新注册：旧句柄仍返回 `-ENODEV`，新句柄读到新数据。
   - **`usb_devfs` 动态生命周期**：注册槽位 → 立即释放 `struct xhci_slot`（验证无裸指针依赖）→ 仍可通过快照读属性 → `usb_devfs_unregister_slot()` 注销 → 旧句柄读返回 `-ENODEV` 且 `usb_devfs_slot_t` 引用归零释放 → 热插同端口新设备可重新注册并读取新 `VID:PID`。
   - **`mini-lockdep` 校验**：启用 `KERNEL_LOCKDEP=1` 验证热插拔全路径零锁序违规。
2. **更新现有宿主测试**：`test_usb_devfs`（补充 `devfs_unregister_path` mock）、`test_vfs_devfs_suite`、`test_xhci_suite`、`test_xhci_ext_suite` 全绿。
3. **静态审计与多平台构建**：
   - `check-test-catalog`、`check-scenarios`、`test-syscall-boundary`、`test-driver-model-boundary`、`test-assertion-policy`、`test-boot-boundary`、`test-header-object-audit`、`test-stack-frame-audit` 全绿。
   - `x86_64-clang`、`aarch64-clang`（`qemu-virt` / `rpi5` / `dragon-q8b`）内核与 UEFI 构建全绿。
4. **双架构 QEMU QMP 热插拔 E2E**：新增 `qemutests/usb_hotplug_e2e.py`（使用 QMP `device_add` / `device_del` 动态插拔 USB 设备并验证 `lsusb` 与 `/dev/usb` 动态增删），供本地与 CI 环境运行验收。
