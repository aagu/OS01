# USBHP-3 设计方案：M3 MSC U 盘运行期安全热插拔

**日期**：2026-12-23  
**基线**：`master`（`USBHP-1` 与 `USBHP-2` 已合入）  
**状态**：待实施

---

## 1. 目标与边界

本里程碑完成 **USB Mass Storage（MSC）U 盘运行期安全热插拔** 的内核闭环：

1. **块设备运行期注销与在途 I/O 安全收敛**（`kernel/block/blockdev.c`、`kernel/block/bcache.c`、`kernel/fs/gpt.c`、`kernel/fs/devfs.c`）：
   - 新增运行期 `block_device_unregister(block_device_t *dev)`：级联下线全部挂载在该磁盘下的 `BLOCK_PARTITION` 分区子设备，自动注销对应的 `/dev/<name>` 节点，调用 `bcache_drop_device(dev)` 静默丢弃脏块防止污染或误写回，并在全部在途 I/O 排空后通过可选 `ops->release(dev)` 回调安全释放驱动私有状态与分区上下文。
   - 保持启动期回滚接口 `block_device_unregister_boot()` 的既有契约不变（含子分区返回 `-EBUSY`、退役后读写返回 `-EINVAL`），以零回归兼容既有 `ARCH-10` 单元测试。
   - 运行期注销的设备标记 `unplugged = 1`：新进入的 `block_device_read/write/flush` 立即返回 `-EIO`，在途 I/O 在底层传输返回错误后安全退出且不触发 UAF 或死锁。
2. **`bcache` 并发丢弃与热拔出抗污染**（`kernel/block/bcache.c`）：
   - `bcache_drop_device(dev)` 支持在途 `BC_BUSY` / `refcnt > 0` 缓冲区：空闲条目立即归还空闲栈；在途条目清除 `BC_DIRTY | BC_VALID` 并打上 `BC_DROPPED` 标记，待最后一个持有者清除 `BC_BUSY` 且 `refcnt == 0` 时自动摘链回收，同时唤醒 `g_bcache_wq`。
   - LRU 脏页驱逐路径（`bcache_alloc_for_key`）若选中已 `unplugged` 设备的脏块，直接丢弃脏标记并复用槽位，绝不向已拔出设备写回或拖垮其他健康磁盘的分配。
3. **USB MSC 与 xHCI 热插拔引擎动态接线**（`kernel/driver/usb_msc.c`、`kernel/driver/xhci_msc.c`、`kernel/driver/xhci_hotplug.c`）：
   - `usb_msc_probe()` / `usb_msc_disconnect()` 支持动态挂载与安全断连：断连时原子置位 `m->detached` 与 `m->bot.dead`，调用 `block_device_unregister(bdev)`，并在 `usb_msc_ops.release` 回调中释放 `cache_buf`/`scratch_buf`/`usb_msc_dev` 并通知传输层释放 `xhci_msc_ctx` 槽位。
   - `xhci_msc.c` 去除单调递增的 `next_disk` 不可复用限制，改为由短临界区自旋锁保护的动态槽位池 + `block_alloc_disk_name("usb", ...)`，热插时自动发布 `/dev/usbX` 并调用 `gpt_scan()` 扫描发布分区 `/dev/usbX1..N`；热拔时先断连 MSC 再由 `xhci_hotplug.c` 回收 xHCI Slot。
   - 同时覆盖**开机已插入的 U 盘在运行期拔出**与**运行期插入 → 拔出 → 重插**（直连或经过 Hub）两类场景。
4. **非目标**（留待后续里程碑）：
   - xHCI 中断驱动化（`USBHP-4`）。
   - `mount`/`umount` 系统调用与挂载点繁忙引用强制卸载（`USBHP-5`）。

---

## 2. 跨层锁序（严格 DAG）

本设计严格维护既有 `mini-lockdep` 锁序，不引入任何新环路：

- **热插拔卸载路径**：
  - `xhci_hotplug` 在 **不持有 `ctrl->io_lock`** 时调用 `xhci_msc_detach_slot(ctrl, slot_id)`。
  - `xhci_msc_detach_slot` 仅在短临界区内获取 `s_msc_lock`（叶锁）摘除 `(ctrl, slot_id)` 并置 `ctx->detached = true`，释放后调用 `usb_msc_disconnect(bdev)`。
  - `usb_msc_disconnect` 原子置 `m->detached = true` 与 `m->bot.dead = true`（不获取 `m->lock`，避免与在途 `m->lock -> ctrl->io_lock` 死锁），再调用 `block_device_unregister(bdev)`。
  - `block_device_unregister` 短暂持有 `g_registry_lock`（叶锁）级联下线父盘与全部分区；释放 `g_registry_lock` 后依次调用 `devfs_unregister()`（叶锁 `devfs_lock`）、`bcache_drop_device()`（叶锁 `g_bcache_lock`）及已排空设备的 `ops->release()`。
- **在途块 I/O 路径**：
  - `block_device_read/write/flush` 短暂持有 `g_registry_lock` 检查 `unplugged`/`present` 并递增 `dev->active_io`；释放后执行 `bcache_*` 或 `dev->ops->*`（`usb_msc`: `m->lock -> ctrl->io_lock`）；返回后再次短持 `g_registry_lock` 递减 `dev->active_io`，若 `dev->unplugged && dev->active_io == 0` 则由最后一个退出的 I/O 线程在锁外收尾 `bcache_drop_device()` 与 `ops->release()`。

锁层次关系保持单向无环：
- `m->lock -> ctrl->io_lock -> ctrl->psc_queue.lock`
- 叶锁互不嵌套：`g_registry_lock`、`g_bcache_lock`、`devfs_lock`、`s_msc_lock` 均不在持有彼此或持有 `ctrl->io_lock` / `m->lock` 时互相获取。

---

## 3. 详细接口设计

### 3.1 `kernel/include/block/blockdev.h` 与 `kernel/block/blockdev.c`

- `struct block_device_ops` 末尾新增可选释放回调（既有静态表零初始化保持兼容）：
  ```c
  void (*release)(block_device_t *dev);
  ```
- `struct block_device` 新增运行期生命周期字段：
  ```c
  int      unplugged;   /* 1 if retired via runtime block_device_unregister() */
  uint32_t active_io;   /* in-flight read/write/flush count (under g_registry_lock) */
  int      released;    /* 1 once ops->release has been claimed */
  ```
- 新增运行期注销 API：
  ```c
  int block_device_unregister(block_device_t *dev);
  ```
  语义：
  1. 指针身份校验：非 `g_registry` 成员返回 `-EINVAL` 且绝不解引用。
  2. 级联下线：自动收集并下线所有 `child->dev.parent == dev` 的分区子设备，再下线 `dev` 本身，全部移入 `g_retired`，置 `present = 0`、`unplugged = 1`、`last_error = -EIO`。
  3. 注销 `/dev/<name>`：在 `g_registry_lock` 之外调用弱符号 `devfs_unregister(name)`（先子分区后父盘）。
  4. 丢弃缓存：对父盘调用 `bcache_drop_device(dev)`（静默丢弃脏块，不写回）。
  5. 安全释放：若 `active_io == 0` 立即清空 `ops` 并调用 `ops->release(d)`；否则保留 `ops` 供在途调用安全返回，由将 `active_io` 递减至 `0` 的最后一次 I/O 调用触发 `bcache_drop_device()`（仅父盘）与 `ops->release(d)`。
- `block_device_read/write/flush`：
  - `dev->unplugged` 为真时返回 `-EIO`；`!dev->present`（启动期回滚）维持返回 `-EINVAL`。

### 3.2 `kernel/block/bcache.c`

- 新增标志 `BC_DROPPED = 1u << 4`。
- 新增内部辅助 `bcache_maybe_reclaim_dropped_locked(bcache_buf_t *b)`：当 `(b->flags & BC_DROPPED) && b->refcnt == 0 && !(b->flags & BC_BUSY)` 时，摘除 hash/LRU 并归还空闲栈。
- `bcache_drop_device(dev)`：遍历所有桶，匹配 `b->dev == dev` 的槽位清除 `BC_DIRTY | BC_VALID`；若空闲则立即摘链归还，若在途（`refcnt > 0 || (flags & BC_BUSY)`）则摘除 LRU 并置 `BC_DROPPED`；锁外调用 `wait_queue_wake_all(&g_bcache_wq)`。
- `bcache_alloc_for_key()` 驱逐脏块前检查 `vdev->unplugged || !vdev->present || !vdev->ops || !vdev->ops->write`：若已拔出则跳过后端写回直接丢弃脏标记并复用槽位。
- `bcache_read_sector/sectors`、`bcache_write_sector/sectors`、`bcache_flush_device` 入口若检测到 `dev->unplugged` 立即返回 `-EIO`。

### 3.3 `kernel/fs/gpt.c` 与 `kernel/fs/devfs.c`

- `gpt.c`：`partition_ops` 增加 `.release = partition_release`（释放 `partition_ctx_t` 并清零 `private_data`），与 `block_device_unregister_boot`（不触发 `release`，由 `gpt_rollback_published` 手动 `kfree`）互不冲突。
- `devfs.c`：`DEVFS_KIND_BLK` 的读写路径将 `block_device_read/write` 的负错误码原样向上传播（例如 `-EIO`），不再统一吞为 `-1`。

### 3.4 `usb_msc` / `xhci_msc` / `xhci_hotplug`

- `struct usb_msc_transport` 新增可选回调 `void (*release)(void *ctx);`。
- 新增 `void usb_msc_disconnect(block_device_t *bdev);`。
- 新增 `kernel/include/driver/xhci_msc.h`，声明：
  - `int xhci_msc_attach_slot(struct xhci_controller *ctrl, uint8_t slot_id, bool publish_runtime);`
  - `void xhci_msc_detach_slot(struct xhci_controller *ctrl, uint8_t slot_id);`
  - `int xhci_msc_probe_controller(struct xhci_controller *ctrl, uint8_t *next_disk);`（保留既有启动/测试兼容签名）。
- `xhci_hotplug.c`：
  - 拔出路径（`xhci_hotplug_detach_subtree`、`xhci_hotplug_handle_port`）在 `xhci_hid_detach_slot` 之后、Slot 回收之前调用 `xhci_msc_detach_slot(ctrl, victims[i])`。
  - 插入路径（`xhci_hotplug_publish_new_slots`）在 `xhci_hid_attach_slot` 之后调用 `xhci_msc_attach_slot(ctrl, sid, true)`。

---

## 4. 验收标准

1. **Host 单元测试**（`test_block_device_ops`、`test_bcache`、`test_usb_msc`、`test_usb_hotplug`、`test_xhci_suite`、`test_xhci_ext_suite`、`test_lockdep` 等）：
   - 覆盖运行期 `block_device_unregister` 级联下线分区、释放回调、在途 I/O 并发拔出返回 `-EIO` 且零 UAF/死锁、脏 `bcache` 丢弃且不污染后续磁盘、`usb_msc_disconnect` 槽位复用与重插恢复读写。
   - `check-test-catalog` 与 `check-scenarios` 0 漂移。
2. **双架构内核编译**：`x86_64-clang KERNEL_LOCKDEP=1` 与 `aarch64-clang`（`qemu-virt` / `rpi5` / `dragon-q8b`）全绿。
3. **双架构 QEMU QMP E2E**（`qemutests/usb_hotplug_e2e.py`）：
   - 在既有直连 HID + Hub 级联用例基础上，新增运行期热插拔 `usb-storage`（含 GPT 分区镜像）用例：验证 `/dev/usba` 与 `/dev/usba1` 动态创建、扇区读取校验、热拔出后 `/dev/usba*` 消失且对已拔设备读写返回错误不崩溃、再次热插恢复 `/dev/usba` 与 `/dev/usba1` 读写正常。
