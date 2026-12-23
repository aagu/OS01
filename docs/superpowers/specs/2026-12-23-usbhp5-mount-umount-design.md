# USBHP-5: M5 动态挂载（`mount`/`umount`）与拔盘降级设计规格

- **日期**：2026-12-23
- **关联里程碑**：`USBHP-5`（依赖 `USBHP-3`、`USBHP-4`）
- **目标架构**：`x86_64` 与 `aarch64`（双架构一致 ABI）

## 1. 背景与目标

`USBHP-1` 至 `USBHP-4` 已完成 xHCI 中断驱动热插拔、多级 Hub 级联与 USB 大容量存储（MSC）块设备 `/dev/usba`、`/dev/usba1` 动态创建/注销。但当前内核尚无面向用户态的 `mount`/`umount` 系统调用、VFS 运行时卸载与繁忙引用检查机制，也缺少 `/bin/mount` 与 `/bin/umount` 命令，用户无法在运行时挂载热插拔 U 盘或在意外拔盘后安全清理残留挂载点。

本设计补齐以下能力：

1. **统一系统调用与 libc ABI**：新增 `SYS_mount = 101` 与 `SYS_umount2 = 102`，提供标准 `<sys/mount.h>`（`mount`、`umount`、`umount2` 及 `MS_RDONLY` / `MNT_FORCE` / `MNT_DETACH` 常量），并同步登记 `scripts/audit_libc_api.py`、`qemutests/syscall_boundary_audit.py` 与 `docs/syscall/syscall.md`。
2. **VFS 繁忙引用检查与安全卸载（`vfs_umount`）**：
   - 禁止卸载根挂载点 `/` 及仍存在子挂载点的挂载项（返回 `-EBUSY`）。
   - 先调用 `dcache_flush_mount(mp)` 释放纯目录项缓存引用，再检查 `mp->active_nodes`、`mp->root->refcount > 1` 及进程 `cwd` 是否位于挂载树内；任一繁忙即返回 `-EBUSY`。
   - 卸载前若底层块设备在线（`dev->present`），调用 `bcache_flush_device(dev)` + `block_device_flush(dev)` 落盘。
3. **强制卸载与意外拔盘降级（`MNT_FORCE` / `MNT_DETACH`）**：
   - 支持用户未 `umount` 即物理拔盘的场景：`block_device_unregister()` 已将 `dev->present = 0` 并丢弃脏缓存；用户随后执行 `umount -f <target>`（或无打开 fd 时直接 `umount <target>`）可立即从 `mount_list` 摘除挂载点并恢复路径可再挂载。
   - 若 `umount -f` 时仍有进程持有该挂载点下的打开文件句柄，VFS 将所有活跃节点及根节点的 `node_flags` 标记为 `VFS_NODE_STALE`，后续 `read`/`write`/`append`/`readdir`/`stat`/`lookup` 立即快速失败返回 `-EIO`；同时延迟到最后一个活跃节点 `vfs_node_put()` 归零后再调用 `fs_type->unmount(mp)` 并释放 `vfs_mount_t`，彻底避免 UAF。
4. **只读挂载（`MS_RDONLY`）**：
   - `vfs_mount_t.mnt_flags` 支持 `VFS_MNT_RDONLY` 标志，对只读挂载点的写/创建/删除/重命名/截断操作统一返回 `-EROFS`，并在 `/proc/mounts` 准确显示 `ro`/`rw`。
5. **用户态基础命令**：新增 `user/mount.c` 与 `user/umount.c`，随 `init` 基础包打入 `/bin/mount` 与 `/bin/umount`。
6. **实机回归归档**：在 `docs/driver/usb-hotplug-hw-regression.md` 建立 RPi5 与 x86_64（Ryzen 7845HX）物理热插拔回归清单与日志归档模板。

## 2. 系统调用与头文件 ABI

### 2.1 系统调用号（`kernel/include/uapi/syscall.h` & `libc/include/sys/syscall.h`）

| 编号 | 名称 | 签名 |
| --- | --- | --- |
| `101` | `SYS_mount` | `int mount(const char *source, const char *target, const char *fstype, unsigned long flags, const void *data)` |
| `102` | `SYS_umount2` | `int umount2(const char *target, int flags)` |

- 两者均归属 `sys_fs_dispatch`，在 `kernel/syscall/dispatch.c` 中位于 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_VFS` 区块，双架构同时开放。
- `os01_pledge`：当 `OS01_PLEDGE_PATH_OPEN` 被剥夺时，`SYS_mount` 与 `SYS_umount2` 一并拒绝（返回 `-EPERM`）。

### 2.2 标志位（`kernel/include/uapi/mount.h` & `libc/include/sys/mount.h`）

```c
#define MS_RDONLY       1UL
#define MS_NOSUID       2UL
#define MS_NODEV        4UL
#define MS_NOEXEC       8UL
#define MS_SYNCHRONOUS  16UL
#define MS_REMOUNT      32UL

#define MNT_FORCE       1
#define MNT_DETACH      2
```

- 不支持的未知标志位返回 `-EINVAL`（`mount` 拒绝 `flags & ~(MS_RDONLY|MS_NOSUID|MS_NODEV|MS_NOEXEC|MS_SYNCHRONOUS)`，`umount2` 拒绝 `flags & ~(MNT_FORCE|MNT_DETACH)`）。

## 3. VFS 生命周期与并发安全

### 3.1 `vfs_mount_t` 状态机

```
VFS_MNT_LIVE (0)
   ├── umount(0) 且空闲 ──▶ 从 mount_list 摘除 ─▶ 刷盘/丢缓存 ─▶ 立即 vfs_destroy_mount(mp)
   ├── umount(MNT_FORCE) ─▶ 从 mount_list 摘除 ─▶ 标记活跃节点 VFS_NODE_STALE ─▶
   │                        若已无活跃节点则立即销毁，否则置 VFS_MNT_FORCED 延迟至最后 vfs_node_put 销毁
   └── umount(MNT_DETACH) ─▶ 从 mount_list 摘除 ─▶ 若已无活跃节点则立即销毁，否则置 VFS_MNT_DETACHED 延迟销毁
```

### 3.2 锁顺序约定（Lockdep 合规）

- 挂载/卸载路径统一持有 `vfs_ns_lock()`（mutex），其内按序获取 `mount_lock`（rwlock 写锁）或 `mp->active_lock`（spinlock），绝不在持有 spinlock 时调用 `bcache_flush_device`、`vfs_node_put` 或 `fs_type->unmount`。
- `vfs_node_put()` 中延迟销毁 `mp` 时，先在 `mp->active_lock` 内使用 CAS/标志位原子认领 `mp->destroying = 1`（防止并发双释放），释放 spinlock 后再执行 `vfs_destroy_mount(mp)`。

### 3.3 块设备解析与 `/dev/<name>` 映射

- `block_device_find_by_name(const char *name)` 在 `g_registry_lock` 保护下查找已注册且 `present != 0` 的块设备。
- `sys_mount` 处理需要块设备（`VFS_FS_REQUIRES_DEV`）的文件系统时：
  1. 校验 `source` 非空；
  2. 先通过 `vfs_lookup_at(AT_FDCWD, source, LOOKUP_FOLLOW, &src_node)` 检查节点类型必须为 `VFS_BLKDEV`；
  3. 从 `source` 去掉 `/dev/` 前缀后调用 `block_device_find_by_name()` 验证设备仍处于在线注册态（若已拔出返回 `-ENODEV`）。

## 4. 验收标准

1. `python3 scripts/audit_libc_api.py --audit` 与 `python3 qemutests/syscall_boundary_audit.py` 全绿。
2. `hosttests` 全绿，新增 `test_vfs_mount` 覆盖：动态挂载/卸载、`-EBUSY`（打开文件/子挂载/根挂载/cwd）、`dcache` 冲刷后正常卸载、`MS_RDONLY` 写保护、带打开句柄的 `MNT_FORCE` 毒化返回 `-EIO` 与延迟销毁、以及块设备拔出后 `umount -f` 清理。
3. 双架构（`x86_64` 与 `aarch64`）QEMU QMP E2E (`qemutests/usb_hotplug_e2e.py`) 验证：
   - 热插 ext2 GPT U 盘 → `/bin/mount` → 文件写入与回读校验 → `/bin/umount` → 拔盘；
   - 再次热插并挂载（验证数据持久化）→ **未卸载直接拔盘** → 内核无 panic → `/bin/umount -f` 清理 → 再次热插并重新挂载恢复。
4. 双平台实机回归清单与日志归档模板落盘至 `docs/driver/usb-hotplug-hw-regression.md`。
