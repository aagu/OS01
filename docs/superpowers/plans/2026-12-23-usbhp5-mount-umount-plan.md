# USBHP-5 实现计划

- **基准提交**：`54d5548`（`origin/master`）
- **开发分支**：`feat/usbhp5-mount-umount`

## 阶段拆解

### Commit 1：设计文档与实机回归模板
- `docs/superpowers/specs/2026-12-23-usbhp5-mount-umount-design.md`
- `docs/superpowers/plans/2026-12-23-usbhp5-mount-umount-plan.md`
- `docs/driver/usb-hotplug-hw-regression.md`

### Commit 2：VFS 卸载、只读挂载与强制降级内核核心
- `kernel/include/uapi/mount.h`：定义 `MS_*` 与 `MNT_*` 常量。
- `kernel/include/block/blockdev.h`、`kernel/block/blockdev.c`：新增 `block_device_find_by_name()`。
- `kernel/include/fs/vfs.h`、`kernel/fs/vfs.c`：
  - 新增 `VFS_MNT_RDONLY`、`vfs_mount_state_t`（`VFS_MNT_LIVE` / `VFS_MNT_DETACHED` / `VFS_MNT_FORCED`）与 `destroying` 原子位。
  - 新增 `vfs_mount_fs_flags(type_name, path, dev, mnt_flags, data)` 与 `vfs_umount(path, flags)`。
  - 在 `vfs_read`/`vfs_write`/`vfs_append`/`vfs_readdir`/`vfs_stat`/`vfs_lookup_from` 入口检查 `VFS_NODE_STALE` 与 `VFS_MNT_FORCED` 快速返回 `-EIO`。
  - 在写/修改入口检查 `VFS_MNT_RDONLY` 返回 `-EROFS`。
  - 在 `vfs_node_put()` 中支持已分离挂载点的最后引用延迟销毁。
  - 更新 `vfs_snapshot_procfs_mounts()` 仅在 `VFS_MNT_RDONLY` 置位时输出 `ro`。

### Commit 3：系统调用、libc、用户态命令与静态审计门禁
- `kernel/include/uapi/syscall.h`、`libc/include/sys/syscall.h`：新增 `SYS_mount = 101`、`SYS_umount2 = 102` 及静态断言。
- `kernel/syscall/dispatch.c`、`kernel/syscall/sys_fs.c`、`kernel/sched/pledge.c`：注册并实现 `sys_mount`、`sys_umount2` 及 pledge 拦截。
- `libc/include/sys/mount.h`、`libc/unistd/mount.c`：实现 `mount()`、`umount()`、`umount2()`。
- `user/mount.c`、`user/umount.c`、`user/Makefile`、`config/packages/init/recipe.json`：提供 `/bin/mount` 与 `/bin/umount` 并随 `init` 包打入基础镜像。
- `docs/syscall/syscall.md`、`qemutests/syscall_boundary_audit.py`、`scripts/audit_libc_api.py`：同步系统调用表与 libc API 审计登记。

### Commit 4：单元测试与双架构 QEMU QMP E2E
- `hosttests/cases/test_vfs_mount.c`、`hosttests/Makefile`（及 `scan_tests.py` 目录同步）：覆盖正常挂载/卸载、繁忙拒绝、只读保护、带打开 fd 的 `MNT_FORCE` 毒化与延迟销毁、块设备热拔后 `umount -f` 清理。
- `qemutests/usb_hotplug_e2e.py`：新增 Phase 5（ext2 GPT U 盘热插 → `mount` → 文件读写 → `umount` → 拔盘；以及未卸载拔盘 → `umount -f` → 再插再挂载恢复）。

### Commit 5：路线图状态更新与补丁归档
- 更新 `docs/roadmap.md` 中 `USBHP-5` 状态（注明内核/libc/CLI/双架构 QMP E2E 已通过，实机回归待在 RPi5 与 Ryzen 7845HX 上执行归档）。
- 验证全量 `hosttests`、`audit_libc_api`、`syscall_boundary_audit`、`KERNEL_LOCKDEP=1`、多板型 AArch64 编译及双架构 QEMU QMP E2E，导出补丁包并通过临时 worktree `git am` 验净。
