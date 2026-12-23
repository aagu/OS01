# USBHP-3 实施计划：M3 MSC U 盘运行期安全热插拔

**对应设计**：`docs/superpowers/specs/2026-12-23-usbhp3-msc-hotplug-design.md`

---

## 提交拆分

### Commit 1：`docs(usbhp3): add M3 MSC runtime hotplug spec and plan`
- 新增 `docs/superpowers/specs/2026-12-23-usbhp3-msc-hotplug-design.md`
- 新增 `docs/superpowers/plans/2026-12-23-usbhp3-msc-hotplug-plan.md`

### Commit 2：`feat(block,bcache,gpt,devfs): add runtime block_device_unregister and safe bcache drop`
- `kernel/include/block/blockdev.h` & `kernel/block/blockdev.c`：
  - 新增 `ops->release` 回调、`unplugged`/`active_io`/`released` 状态与 `block_device_unregister()`（级联下线分区、注销 devfs、调用 `bcache_drop_device`、按 `active_io` 排空后触发释放）。
  - `block_device_read/write/flush` 增加 `active_io` 计数与 `unplugged -> -EIO` 判断。
- `kernel/block/bcache.c`：
  - 新增 `BC_DROPPED` 标志与在途缓冲区安全延迟回收，`bcache_drop_device()` 唤醒等待队列，LRU 驱逐自动丢弃已拔出设备脏块，入口检查 `dev->unplugged -> -EIO`。
- `kernel/fs/gpt.c`：`partition_ops.release` 释放 `partition_ctx_t`。
- `kernel/fs/devfs.c`：`DEVFS_KIND_BLK` 读写透传底层负错误码。

### Commit 3：`feat(usb-msc,xhci-hotplug): wire dynamic MSC attach/detach and slot reuse`
- `kernel/include/driver/usb_msc.h` & `kernel/driver/usb_msc.c`：
  - 新增 `transport.release` 回调、`usb_msc_disconnect()` 与 `usb_msc_ops.release` 延迟清理。
- `kernel/include/driver/xhci_msc.h` & `kernel/driver/xhci_msc.c`：
  - 重构 `s_msc_ctxs[]` 为动态可复用槽位池，接入 `block_alloc_disk_name("usb", ...)`、`devfs_register_blkdev`、`gpt_scan`（热插路径），实现 `xhci_msc_attach_slot()` / `xhci_msc_detach_slot()`。
- `kernel/driver/xhci_hotplug.c` & `hosttests/mk/drivers.mk`：
  - 热插拔引擎接线 `xhci_msc_attach_slot` / `xhci_msc_detach_slot`；同步 `q8bx_xhci_msc_production.o` 符号重命名宏。

### Commit 4：`test(block,usb): add MSC hotplug hosttests and dual-arch QMP E2E`
- `hosttests/cases/test_block_device_ops.c`：新增运行期注销、分区级联下线、在途 I/O 并发拔出 `-EIO` 与延迟释放测试。
- `hosttests/cases/test_bcache.c`：新增 `bcache_drop_device()` 丢弃脏块与在途 `BC_BUSY`/`pinned` 延迟回收、LRU 驱逐忽略已拔出脏块测试。
- `hosttests/cases/test_usb_msc.c`：新增 `usb_msc_disconnect()` 断连返回 `-EIO` 与释放回调测试。
- `config/test-catalog.json`：通过 `scan_tests.py` 同步目录。
- `qemutests/usb_hotplug_e2e.py`：新增 `usb-storage`（带 GPT 分区镜像）热插 → 读 `/dev/usba` 与 `/dev/usba1` → 热拔 → 验证移除与 `-EIO`/`-ENODEV` → 重插恢复读写 E2E。

### Commit 5：`docs(roadmap): mark USBHP-3 complete with dual-arch QMP E2E verification`
- 更新 `docs/roadmap.md` 中 `USBHP-3` 状态。

---

## 验证矩阵

1. `TMPDIR=/tmp make PROFILE=x86_64-clang OFFLINE=1 test-host-case HOST_TEST_BINARIES="test_block_device_ops test_bcache test_usb_msc test_usb_hotplug test_usb_devfs test_xhci_suite test_xhci_ext_suite test_vfs_devfs_suite test_lockdep test_poll_suite"`
2. `TMPDIR=/tmp make PROFILE=x86_64-clang OFFLINE=1 check-test-catalog check-scenarios`
3. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OFFLINE=1 KERNEL_LOCKDEP=1 kernel`
4. `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OFFLINE=1 AARCH64_PLATFORM={qemu-virt,rpi5,dragon-q8b} aarch64-uefi-kernel`
5. 重建 `x86_64-clang` 与 `aarch64-clang` 磁盘镜像，双架构实跑 `qemutests/usb_hotplug_e2e.py`（含 MSC U 盘 + 分区热插拔用例）。
