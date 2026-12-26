# VFS 与内存管理源码导读

对照[文件系统](../fs/filesystem.md)、[内存管理](memory.md)和[写时复制](cow-mmap.md)，从路径查找跟到文件映射。

## 路径解析和文件描述符

1. 在 [vfs.c](../../kernel/fs/vfs.c) 中读 `vfs_mount()` 和 `vfs_lookup_at()`。观察绝对路径、相对路径与目录描述符的处理。
2. 跟踪 `resolve_at()`、`vfs_lookup_resolved()` 和 `__vfs_lookup_raw()`。遇到符号链接时，检查 `splice_symlink_path()` 如何拼接目标和剩余路径。
3. 在 [file.c](../../kernel/fs/file.c) 中查找文件对象和引用计数，再看 [ext2.c](../../kernel/fs/ext2.c) 如何读写 inode 和数据块。

## 从文件映射到缺页

- 先读 [sys_mm.c](../../kernel/syscall/sys_mm.c) 的系统调用入口，再读各架构的用户地址空间实现。区分 VMA 的逻辑权限和页表中的硬件权限。
- 在 [shared_backing.c](../../kernel/memory/shared_backing.c) 中查看 `MAP_SHARED` 如何按挂载实例和 inode 查找后备对象。对照[用户页驻留记录](../../kernel/memory/user_resident.c)理解页面生命周期。
- 从 [user_vm_fault.c](../../kernel/memory/user_vm_fault.c) 跟踪缺页，比较共享文件映射与私有写时复制。[user_vm_cow.c](../../kernel/memory/user_vm_cow.c) 处理写入时的页面所有权。

## 自测问题

1. devfs/procfs/tmpfs 没有块设备，vfs_mount 传的 dev 参数是什么？读目录时数据从哪来？
2. 两个进程以私有可写方式映射同一文件时，首次写入如何改变页面归属？
3. `getdents64` 的目录项有哪些布局约束？BusyBox 的哪些命令依赖它？
