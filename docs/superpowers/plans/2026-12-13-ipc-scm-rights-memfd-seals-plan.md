# OS01 IPC `sendmsg`/`recvmsg` (`SCM_RIGHTS`) 与 `memfd_create` + 文件密封 实施计划

> **状态**：Draft v2（已根据首轮子代理评审的 9 项意见全量修订，待二审确认）
> **关联设计方案**：`docs/superpowers/specs/2026-12-13-ipc-scm-rights-memfd-seals-design.md`（已通过 2 轮评审 `APPROVE`）
> **分支**：`feat/ipc-scm-rights-memfd-seals`（基于 `master` `99f5a6e`）
> **目标架构**：`x86_64-clang` + `aarch64-clang` 双架构全覆盖

---

## 0. 实施原则与里程碑拆分

为降低跨子系统回归风险、保证每个阶段都可独立编译与单测验证，本次实施拆分为 **5 个渐进阶段（Phase 1 – Phase 5）**：

| 阶段 | 范围 | 核心交付物 | 阶段门禁 |
|---|---|---|---|
| **Phase 1** | UAPI / Syscall / Compat / `libc` | `SYS_sendmsg`(90)/`SYS_recvmsg`(91)/`SYS_memfd_create`(92) 定义、`linux_x86_64_table` 映射、`libc` 头文件与封装、`fcntl.c` 密封分支、`audit_libc_api.py` 清单更新、`test_syscall_dispatch` & `test_compat_linux` 同步 | 双架构 `libc`+`libk` + `audit_libc_api.py` + `test_syscall_dispatch` & `test_compat_linux` 全过 |
| **Phase 2** | Item 1 内核实现：`AF_UNIX` `SCM_RIGHTS` | `unix_socket.h`/`unix_socket.c` 序列号对齐 fd 队列 + `poll()` 门控 + `sys_socket.c` 拷贝/安装/回滚 + `test_unix_socket.c` 扩展 | `test_unix_socket` + `test_syscall_dispatch` + `test_compat_linux` 全过 |
| **Phase 3** | Item 2 内核实现：`memfd_create` + 文件密封 + 双架构 `write_refs` + hosttest 弱桩 | `tmpfs.c` 匿名 memfd 与密封、`file.c`/`sys_fs.c` 写/截断/fcntl 拦截、`shared_backing.c` `write_refs`、`user_vm_fault.c`/`user_vm_range.c`/x86_64 `mmap.c`/`vma.c`/aarch64 `user_vm_policy.c`、全量 hosttest mock 弱桩 + `test_memfd_seals.c` + `regen-test-catalog` | `test_memfd_seals` + VFS/VM/backing 相关 hosttests + `check-test-catalog check-scenarios` + 双架构 `kernel` 编译全过 |
| **Phase 4** | Item 3 `libwm` 与 `user/wm` `WM_CAP_SHM_FD` 集成 | `wm_proto.h`（`WM_CAP_SHM_FD = (1u<<0)`、`WM_REQ_ATTACH_SHM_FD = 0x000Bu` 复用 `wm_req_attach_shm_t`）、`wm_internal.h`/`wm_client.c`/`wm_surface.c`、`wm_server.h`/`wm_server.c` + `test_wm_*` 扩展 | `test_wm_proto` + `test_wm_client` + `test_wm_compositor` 全过 |
| **Phase 5** | 双架构全量构建、用户态 E2E、回归审计与补丁导出 | `user/test_af_unix.c` 扩充 `SCM_RIGHTS` + `memfd` 用例、双架构内核/UEFI/lib 构建、`test-host` 全集、QEMU E2E、`git format-patch` + `APPLY.md` | 所有可运行门禁退出码 0，无残留脏文件 |

---

## 1. Phase 1：Syscall ABI、Compat 映射与 `libc` 封装

### 1.1 修改文件清单

1. **`kernel/include/uapi/syscall.h`**
   - 在 `SYS_socketpair = 89` 后新增：
     - `SYS_sendmsg = 90`
     - `SYS_recvmsg = 91`
     - `SYS_memfd_create = 92`
2. **`libc/include/sys/syscall.h`**
   - 同步定义 `SYS_sendmsg 90`、`SYS_recvmsg 91`、`SYS_memfd_create 92`，并追加 3 条 `_Static_assert` 防止与内核漂移。
3. **`kernel/syscall/dispatch.c`**
   - 扩容 `syscall_table[SYS_memfd_create + 1]`。
   - 在 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_VFS` 块内注册 `[SYS_memfd_create] = sys_fs_dispatch`。
   - 在 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE` 块内注册 `[SYS_sendmsg] = sys_socket_dispatch`、`[SYS_recvmsg] = sys_socket_dispatch`。
4. **`kernel/syscall/compat/table_x86_64.c`**
   - 在 `linux_x86_64_table[LINUX_X86_64_NR_MAX]`（`LINUX_X86_64_NR_MAX = 384`）补充：
     - `[46] = SYS_sendmsg`
     - `[47] = SYS_recvmsg`
     - `[319] = SYS_memfd_create`
5. **`libc/include/sys/socket.h`**
   - 新增 `MSG_CTRUNC 0x08`、`MSG_DONTWAIT 0x40`、`MSG_NOSIGNAL 0x4000`、`MSG_CMSG_CLOEXEC 0x40000000`、`SCM_RIGHTS 1`。
   - 包含 `<sys/uio.h>`（或前向声明 `struct iovec`）后定义 `struct msghdr`（严格 7 个 POSIX 标准字段，**不添加** `_pad0`/`_pad1`，附 `_Static_assert(sizeof(struct msghdr) == 56)` 及 `offsetof` 校验）与 `struct cmsghdr`（`sizeof == 16`）。
   - 定义 `CMSG_ALIGN`、`CMSG_SPACE`、`CMSG_LEN`、`CMSG_DATA`、`CMSG_FIRSTHDR`、`CMSG_NXTHDR` 宏。
   - 声明 `ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags);`、`ssize_t recvmsg(int sockfd, struct msghdr *msg, int flags);`。
6. **`libc/include/fcntl.h`**
   - 新增 `F_ADD_SEALS 1033`、`F_GET_SEALS 1034`、`F_SEAL_SEAL 0x0001u`、`F_SEAL_SHRINK 0x0002u`、`F_SEAL_GROW 0x0004u`、`F_SEAL_WRITE 0x0008u`、`F_SEAL_FUTURE_WRITE 0x0010u`。
7. **`libc/include/sys/mman.h`**
   - 新增 `MFD_CLOEXEC 0x0001u`、`MFD_ALLOW_SEALING 0x0002u` 及 `int memfd_create(const char *name, unsigned int flags);` 声明（`extern "C"` 保护）。
8. **`libc/unistd/fcntl.c`**
   - 在 `switch (cmd)` 中：
     - `case F_GET_SEALS:` 加入无第三参数分支（与 `F_GETFL`/`F_GETFD` 并列）。
     - `case F_ADD_SEALS:` 加入 `int` 第三参数分支（与 `F_SETFL`/`F_SETFD`/`F_DUPFD`/`F_DUPFD_CLOEXEC` 并列）。
9. **新增 `libc/unistd/sendmsg.c`、`libc/unistd/recvmsg.c`、`libc/unistd/memfd_create.c`**
   - 使用 `syscall3` / `syscall2` 透传内核返回值并按 POSIX 转换负值 `-errno` 到 `errno` + `-1`（`libc/Makefile` 自动通配 `unistd/*.c` 收录至 `libc.a`，不进入 `libk.a`）。
10. **`scripts/audit_libc_api.py`**
    - 将 `"sendmsg"`、`"recvmsg"` 加入 `"sys/socket.h"` 清单（约行 502–515）。
    - 将 `"memfd_create"` 加入 `"sys/mman.h"` 清单（约行 479–486）。
11. **`hosttests/cases/test_syscall_dispatch.c` 与 `hosttests/cases/test_compat_linux.c`**
    - 在 `test_syscall_dispatch.c` 的 `expected_return()` 与 `calls[]` 同步覆盖 `SYS_sendmsg`、`SYS_recvmsg`、`SYS_memfd_create`。
    - 在 `test_compat_linux.c` 验证 Linux x86_64 槽位 `46`/`47`/`319` 分别映射到 `SYS_sendmsg`/`SYS_recvmsg`/`SYS_memfd_create`。

### 1.2 Phase 1 验收命令

```bash
make PROFILE=x86_64-clang lib
make PROFILE=aarch64-clang lib
python3 scripts/audit_libc_api.py --audit \
    --include-dir libc/include \
    --libc-archive build/x86_64-clang/libc/lib/libc.a \
    --libk-archive build/x86_64-clang/libc/lib/libk.a
python3 scripts/audit_libc_api.py --audit \
    --include-dir libc/include \
    --libc-archive build/aarch64-clang/libc/lib/libc.a \
    --libk-archive build/aarch64-clang/libc/lib/libk.a
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_syscall_dispatch test_compat_linux"
```

---

## 2. Phase 2：Item 1 内核 `AF_UNIX` `SCM_RIGHTS`

### 2.1 修改文件清单

1. **`kernel/include/fs/unix_socket.h`**
   - 定义与 Spec §3.1 对齐的常量：`UNIX_SCM_MAX_FDS 16`、`UNIX_SCM_MAX_QUEUE 16`、`UNIX_MSG_MAX_IOV 64` 及 `unix_rights_entry_t`（`uint64_t byte_seq; uint32_t count; file_t *files[UNIX_SCM_MAX_FDS];`）。
   - 在 `unix_dir_t` 增加 `read_seq`、`write_seq`、`rights_q[UNIX_SCM_MAX_QUEUE]`、`rights_head`、`rights_tail`、`rights_count`。
   - 声明 `unix_socket_sendmsg(file_t *file, const void *buf, size_t len, file_t *const *in_files, uint32_t in_nfds, int flags)` 与 `unix_socket_recvmsg(file_t *file, void *buf, size_t len, file_t **out_files, uint32_t max_fds, uint32_t *out_nfds, int flags, int *out_msg_flags)`。
2. **`kernel/fs/unix_socket.c`**
   - `unix_pair_alloc()`：初始化 `read_seq = write_seq = 0`，`rights_head = rights_tail = rights_count = 0`。
   - `unix_pair_free()`：排空两个方向 `rights_q` 中残留的所有 `file_t *` 并在锁外调用 `file_put()`。
   - `unix_poll()`：`POLLOUT | POLLWRNORM` 改为 `(!wd->send_open || !wd->recv_open || (wd->count < wd->size && wd->rights_count < UNIX_SCM_MAX_QUEUE))`。
   - `unix_socket_sendmsg()`：
     - 校验 `in_nfds > 0 && len == 0` → `-EINVAL`；通过 `unix_snapshot_conn()` 检查 `UNIX_STATE_CONNECTED`（否则 `-ENOTCONN`）；支持 `MSG_DONTWAIT` 与 `MSG_NOSIGNAL`（未知 flags 返回 `-EOPNOTSUPP`）。
     - 当 `in_nfds > 0` 且 `wd->rights_count >= UNIX_SCM_MAX_QUEUE` 时，非阻塞返回 `-EAGAIN`，阻塞等待 `wd->write_wait`（被信号打断返回 `-EINTR`）。
     - 仅在首次真正写入 `>= 1` 字节时，将 `in_files`（调用方已持 `file_get` 引用）挂载至 `byte_seq = wd->write_seq` 并 `rights_pending = false`，避免部分写重复入队；写入后唤醒 `wd->read_wait`。
     - 失败时在释放 `wd->lock` 后释放未入队的 `file_t *` 引用。
   - `unix_socket_recvmsg()`：
     - 校验未知 `flags` → `-EOPNOTSUPP`（允许 `MSG_DONTWAIT | MSG_CMSG_CLOEXEC`）。
     - 在 `rd->lock` 内检查 `rd->rights_q[rd->rights_head]`：
       - 若首条 `byte_seq > rd->read_seq`，截断本次最大读取量为 `min(len, byte_seq - rd->read_seq)`（不跨 fd 边界合并）。
       - 若首条 `byte_seq == rd->read_seq`，出队该条目的 `file_t *` 到调用方临时数组（超出 `max_fds` 时标记 `*out_msg_flags |= MSG_CTRUNC`，多出的 `file_t *` 移至待释放数组在锁外 `file_put()`），且若存在下一条 `rights_q` 条目，同时截断本次读取不越过下一条 `byte_seq`。
     - 数据拷贝与 `read_seq` 推进严格遵循现有 `EFAULT` 不消费约定；释放 `rd->lock` 后通过 `unix_wake_writers_locked()` 唤醒 `rd->write_wait`，并 `file_put()` 任何被截断的 `file_t *`。
   - 保持现有 `unix_socket_read()`/`unix_socket_write()` 行为兼容：通过 `unix_socket_read()` 读过带 fd 的字节时，自动丢弃并在锁外 `file_put()` 已越过 `read_seq` 的 `rights_q` 条目，防止泄漏。
3. **`kernel/syscall/sys_socket.c`**
   - 定义与 LP64 ABI 一致的内核侧 `k_msghdr_t`、`k_cmsghdr_t`、`k_iovec_t`（带 `_Static_assert` 验证大小与偏移）。
   - `sys_socket_dispatch()`：对 `SYS_sendmsg` / `SYS_recvmsg` 显式路由：`FD_UNIX_SOCKET` → unix handler，`FD_SOCKET` → `-EOPNOTSUPP`，其余 fd 类型 → `-ENOTSOCK`。
   - `unix_do_sendmsg_syscall()`：
     - 校验未知 `flags` 位 → `-EOPNOTSUPP`。
     - `copy_from_user_ft` 读取 `k_msghdr_t`；若 `msg_name != NULL && msg_namelen > 0` 返回 `-EISCONN`；校验 `msg_iovlen <= UNIX_MSG_MAX_IOV`（超限返回 `-EMSGSIZE`）并读取 `iov[]`、累加 `total_len`。
     - 若 `msg_controllen > 0`：校验 `<= 512`，拷贝控制缓冲，遍历 `cmsghdr` 解析 `SOL_SOCKET`/`SCM_RIGHTS`，校验 `nfds <= UNIX_SCM_MAX_FDS`，逐一 `files_get_file()` 取 `file_t *` 引用；**硬性拒绝任意 `FD_UNIX_SOCKET`（防环路，返回 `-EOPNOTSUPP`）**；任一无效 fd 返回 `-EBADF` 并回滚已取引用。
     - 拷贝 `iov` 数据到 bounce 缓冲并调用 `unix_socket_sendmsg()`；失败时统一 `file_put()` 释放所有权。
   - `unix_do_recvmsg_syscall()`：
     - 校验未知 `flags` 位 → `-EOPNOTSUPP`。
     - `copy_from_user_ft` 读取 `k_msghdr_t` 与 `iov[]`（`msg_iovlen <= UNIX_MSG_MAX_IOV`，否则 `-EMSGSIZE`）；在出队之前使用 `syscall_check_user_range(..., true)` 预校验 `umsg`、`iov` 可写区间及 `msg_control`（若 `orig_ctrl_len > 0`）。
     - 计算 `cap_fds = (orig_ctrl_len >= CMSG_LEN(sizeof(int))) ? min((orig_ctrl_len - CMSG_LEN(0)) / sizeof(int), UNIX_SCM_MAX_FDS) : 0`。
     - 调用 `unix_socket_recvmsg()` 拿到数据、`out_files[0..out_nfds-1]` 与 `msg_flags`。
     - 使用 `files_pin()` / `files_unpin()` 包裹 `fd_alloc()` 为每个 `file_t *` 分配接收端 fd（支持 `MSG_CMSG_CLOEXEC` 设置 `FD_CLOEXEC`）；若中途 `EMFILE`，关闭已分配的新 fd、释放剩余 `file_t *`、标记 `MSG_CTRUNC` 并交付已读字节。
     - 写回 `msg_control` 时将拷贝长度与返回 `kmsg.msg_controllen` 严格钳制为 `min(CMSG_SPACE(installed * sizeof(int)), orig_ctrl_len)`；回写 `kmsg.msg_flags` 与 `umsg`。**若任一回写触发 `-EFAULT`，在 `files_pin`/`files_unpin` 保护下遍历调用 `fd_close(current->files, installed_fds[i])` 回收已安装 fd 后返回 `-EFAULT`**。
4. **`hosttests/cases/test_unix_socket.c`**
   - 新增白盒用例：
     - 单 fd / 多 fd（16 个）`SCM_RIGHTS` 往返与引用计数守恒
     - 流边界截断（先普通字节、再带 fd 字节、再带 fd 字节，验证 `recvmsg` 不跨界合并）
     - `rights_q` 满（16 条）时 `unix_poll()` 不报 `POLLOUT`、非阻塞返回 `-EAGAIN`，读取后恢复 `POLLOUT`
     - `MSG_CTRUNC` 控制缓冲不足时的长度钳制与剩余 `file_t *` 无泄漏
     - `FD_UNIX_SOCKET` 传递被 `-EOPNOTSUPP` 拒绝、`msg_name != NULL` 返回 `-EISCONN`
     - `EFAULT` 预校验不消费队列、对端未读关闭时 `unix_pair_free()` 回收所有 `file_t *`
     - `unix_socket_read()` 越过带 fd 字节时不泄漏 `file_t *`

### 2.2 Phase 2 验收命令

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_unix_socket test_syscall_dispatch test_compat_linux"
```

---

## 3. Phase 3：Item 2 内核 `memfd_create` + 文件密封 + 双架构 `write_refs`

### 3.1 内核源码修改清单

1. **`kernel/include/fs/tmpfs.h`**（现有头文件确认或 `kernel/include/fs/vfs.h`）
   - 声明 `tmpfs_memfd_create(const char *name, unsigned int flags, vfs_node_t **out_node)`、`tmpfs_memfd_get_seals(vfs_node_t *node, uint32_t *out_seals)`、`tmpfs_memfd_add_seals(vfs_node_t *node, uint32_t seals)`、`tmpfs_node_check_write_seals(vfs_node_t *node, uint64_t offset, size_t size, bool is_append)`。
2. **`kernel/fs/tmpfs.c`**
   - 在 `tmpfs_node_t` 增加 `bool is_memfd; uint32_t seals;`。
   - 定义独立静态 `g_memfd_mount` 与 `g_memfd_ctx`，在 `tmpfs_init()` 及懒加载 `tmpfs_memfd_ensure_init()` 中显式设置：
     - `g_memfd_mount.fs_type = &tmpfs_fs_type`
     - `g_memfd_mount.fs_data = &g_memfd_ctx`
     - `spin_init(&g_memfd_mount.active_lock)`
     - `mutex_init(&g_memfd_ctx.lock)`
   - 修复 `tmpfs_write_locked()`（约行 298）与 `tmpfs_vfs_truncate()`（约行 691）调用 `vfs_active_nodes_sync_size_locked()` 时使用 `tn->ino ? tn->ino : (uint64_t)(uintptr_t)tn`。
   - 实现 `tmpfs_memfd_create()`：校验 `flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING)` → `-EINVAL`；`name` 非空且长度 `<= 249`；分配 `tmpfs_node_t`（`is_memfd = true`，`seals = (flags & MFD_ALLOW_SEALING) ? 0 : F_SEAL_SEAL`，单调递增 `ino`）并包装为 `vfs_node_t`（`mount = &g_memfd_mount`）。
   - 实现 `tmpfs_memfd_get_seals()`：加 `g_memfd_ctx.lock` 校验 `is_memfd` 并返回 `tn->seals`（消除与 `F_ADD_SEALS` 的 Dekker 竞态；非 memfd 返回 `-EINVAL`）。
   - 实现 `tmpfs_memfd_add_seals()`：校验未知密封位 → `-EINVAL`；加 `g_memfd_ctx.lock`：若 `tn->seals & F_SEAL_SEAL` 返回 `-EPERM`；若请求含 `F_SEAL_WRITE` 且 `shared_backing_writable_count(node) > 0` 返回 `-EBUSY`；合并 `tn->seals |= seals`。
   - 密封执行点（**绝不在 `tmpfs_vfs_write()` 中拒绝写密封，保持 `shared_backing` 回写畅通**）：
     - `tmpfs_vfs_truncate()`：在 `ctx->lock` 下校验 `F_SEAL_WRITE | F_SEAL_FUTURE_WRITE` → `-EPERM`；`new_size < tn->size && (seals & F_SEAL_SHRINK)` → `-EPERM`；`new_size > tn->size && (seals & F_SEAL_GROW)` → `-EPERM`；同时将原 `-1` 错误码规范为 `-EINVAL`。
     - `tmpfs_vfs_append()`：在 `ctx->lock` 下校验 `F_SEAL_WRITE | F_SEAL_FUTURE_WRITE` → `-EPERM`；`size > 0 && (seals & F_SEAL_GROW)` → `-EPERM`。
     - `tmpfs_node_check_write_seals()`：供 `fd_write()` 在 `f->pos_lock` 之后、进入 `UACCESS_BOUNCE_SIZE` 分片循环之前原子校验 `F_SEAL_WRITE | F_SEAL_FUTURE_WRITE` 以及 `offset + size > tn->size` 时的 `F_SEAL_GROW`（锁序固定为 `f->pos_lock → ctx->lock`），保证超长写入原子失败不产生半截写。
3. **`kernel/fs/file.c`**
   - 在 `fd_write()`（`mutex_lock(&f->pos_lock)` 之后、分片循环之前）调用 `tmpfs_node_check_write_seals(f->node, f->offset, size, (f->flags & O_APPEND) != 0)`，失败直接解锁返回 `-EPERM`。
4. **`kernel/syscall/sys_fs.c`**
   - `SYS_memfd_create`：拷贝并校验 `name`、调用 `tmpfs_memfd_create()`，以 `O_RDWR`（及按 `MFD_CLOEXEC` 设置 `FD_CLOEXEC`）分配 fd；出错释放 `vfs_node_t`。
   - `SYS_fcntl`：新增 `F_GET_SEALS` / `F_ADD_SEALS` 分支，使用 `files_get_file()` / `files_put_file()` 保护 `file_t` 生命周期；`F_ADD_SEALS` 校验 fd 具有写权限（`O_WRONLY` / `O_RDWR`），否则 `-EPERM`；非 memfd 返回 `-EINVAL`。
   - `SYS_ftruncate`：校验 `(int64_t)length < 0` → `-EINVAL` 及 fd 写权限 → `-EINVAL`，直接透传 `vfs_truncate()` 的负值错误码（`-EPERM`/`-EINVAL`）。
5. **`kernel/include/memory/shared_backing.h` 与 `kernel/memory/shared_backing.c`**
   - 在 `shared_backing_t` 增加 `uint32_t write_refs`（在 `REGISTRY_LOCK()` 下维护，与 `refs` 保持一致）。
   - 新增 `shared_backing_write_get(shared_backing_t *b)`、`shared_backing_write_put(shared_backing_t *b)`、`shared_backing_writable_count(vfs_node_t *node)`（在 `REGISTRY_LOCK()` 下按 `(mount, node_id)` 查找，无 backing 返回 `0`）。
6. **`kernel/memory/user_vm_fault.c`、`kernel/memory/user_vm_range.c`、双架构 VMA/mmap 路径**
   - `kernel/memory/user_vm_fault.c`：`user_vm_open_backing()` 对 `MAP_SHARED` 且打开可写（`file_can_write`）的映射：
     - 先调用 `shared_backing_write_get(backing)`，再调用加锁的 `tmpfs_memfd_get_seals(node, &seals)` 检查 `F_SEAL_WRITE | F_SEAL_FUTURE_WRITE`。
     - 若命中写密封：
       - 若请求含 `VMA_PROT_WRITE`：调用 `shared_backing_write_put(backing)` + `shared_backing_put(backing)` 并返回 `-EPERM`。
       - 若仅请求只读（不含 `VMA_PROT_WRITE`，如 `O_RDWR` fd 做 `mmap(PROT_READ, MAP_SHARED)`）：调用 `shared_backing_write_put(backing)`、**清除 `VMA_SHARED_MAYWRITE`**（不置该标志）并**允许只读映射成功**。
   - `kernel/memory/user_vm_range.c`：`split_vma_with_spare()`（行 39）拆分含 `VMA_SHARED_MAYWRITE` 的共享 VMA 时增 `write_refs`；`user_vm_retired_put()`（行 310）释放含 `VMA_SHARED_MAYWRITE` 的共享 VMA 时减 `write_refs`。
   - `kernel/arch/x86_64/memory/mmap.c`：所有 `user_vm_open_backing()` 之后的失败回滚路径（行 748/764/772/784 等）在 `shared_backing_put()` 前同步检查 `VMA_SHARED_MAYWRITE` 并调用 `shared_backing_write_put()`；`mprotect()` 在提升至 `PROT_WRITE` 时，除校验 `VMA_SHARED_MAYWRITE` 外，再调用加锁的 `tmpfs_memfd_get_seals()` 检查 `F_SEAL_WRITE | F_SEAL_FUTURE_WRITE`，命中返回 `-EACCES`。
   - `kernel/arch/x86_64/memory/vma.c`：`x86_vma_destroy_node()`（行 40）对含 `VMA_SHARED_MAYWRITE` 的 VMA 减 `write_refs`；`fork_vma_copy()`（行 147）增 `write_refs`。
   - `kernel/arch/aarch64/memory/user_vm_policy.c`：`mmap_release_transient()`（行 811–818）增加 `bool maywrite` 参数并在所有调用点同步释放 `write_refs`；`aarch64_user_vm_vma_get_refs()`/`put_refs()`（行 124/134，fork 路径自动复用）同步增减 `write_refs`；`mprotect()` 同样调用加锁的 `tmpfs_memfd_get_seals()` 拦截对写密封映射提升 `PROT_WRITE`（统一返回 `-EACCES`）。

### 3.2 既有 Hosttests 弱桩与测试夹具同步清单

为确保所有不链接 `tmpfs.c` 或 `shared_backing.c` 的既有 hosttests 保持零链接回归，同步补充 `__attribute__((weak))` 桩：

1. **`hosttests/mock/vfs_append_link_stub.c`**（供链接 `file.c` 但不链接 `tmpfs.c`/`shared_backing.c` 的测试）：
   - 新增弱桩 `tmpfs_node_check_write_seals()`（返回 `0`）与 `shared_backing_writable_count()`（返回 `0`）。
2. **`hosttests/mock/serial_sink_stub.c`** 与 **`hosttests/mock/nofile_soft_stub.c`**（供链接 `tmpfs_production.o` 但不链接 `shared_backing.c` 的 VFS/devfs 测试）：
   - 参照既有 `shared_backing_truncate` 弱桩，新增 `shared_backing_writable_count()` 弱桩（返回 `0`）。
3. **内存/调度测试桩**（不链接 `shared_backing.c` 或 `tmpfs.c`）：
   - `hosttests/mock/pranges/pranges_stubs.c`、`hosttests/mock/lifecycle/lifecycle_stubs.c`、`hosttests/mock/fork_user_map/fork_user_map_stubs.c`、`hosttests/mock/uwrite_cow/uwrite_cow_stubs.c`、`hosttests/mock/brk/brk_stubs.c`：补充 `shared_backing_write_get`/`shared_backing_write_put` 与 `tmpfs_memfd_get_seals`（返回 `-EINVAL`）弱桩。
   - `hosttests/mock/user_vm_runtime.c` 与 `hosttests/cases/test_x86_backing_residency.c`：补充 `tmpfs_memfd_get_seals` 弱桩（返回 `-EINVAL`）。
4. **`hosttests/cases/test_user_vm_range.c`**（行 131–150）：
   - 在 `add_vma()` 中若构造带 `VMA_SHARED_MAYWRITE` 的共享 VMA，同步调用 `shared_backing_write_get(sb)`，确保 `user_vm_retired_put()` 回收时 `write_refs` 严格守恒。

### 3.3 新增 Hosttest 与目录登记

1. **新增 `hosttests/cases/test_memfd_seals.c`**（含标准 `@os01-test` 头部元数据，绑定 `config/test-scenarios.json` 中的有效 scenario）：
   - 覆盖：`memfd_create` 创建/读写/独立 `ino`、`F_SEAL_SHRINK`/`F_SEAL_GROW`/`F_SEAL_WRITE`/`F_SEAL_FUTURE_WRITE`/`F_SEAL_SEAL` 全部语义、超长 `fd_write()` 原子失败、`shared_backing` `write_refs` 与 `F_SEAL_WRITE` 互斥（`EBUSY` → `munmap` 后成功）、`F_SEAL_FUTURE_WRITE` 下既有映射回写仍成功但新可写映射与 `mprotect(PROT_WRITE)` 被拒、只读 `mmap(PROT_READ)` 在写密封下仍可成功（清除 `VMA_SHARED_MAYWRITE`）、`MFD_ALLOW_SEALING` 未置位时自动带 `F_SEAL_SEAL`。
2. **`hosttests/mk/fs.mk`** 注册 `test_memfd_seals.elf` 构建规则（链接 `tmpfs_production.o` + `shared_backing.o` 等依赖），并运行 `make regen-test-catalog` 更新生成文件。

### 3.4 Phase 3 验收命令

```bash
make regen-test-catalog
make check-test-catalog check-scenarios
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_memfd_seals test_vfs_append test_user_vm test_user_vm_range test_x86_backing_residency test_aarch64_backing_invalidation"
make PROFILE=x86_64-clang kernel
make PROFILE=aarch64-clang kernel
```

---

## 4. Phase 4：Item 3 `libwm` 与 `user/wm` `WM_CAP_SHM_FD` 集成

### 4.1 修改文件清单

1. **`libwm/include/wm/wm_proto.h`**
   - 新增 `#define WM_CAP_SHM_FD (1u << 0)`（与 Spec §5.1 一致，无能力位冲突）。
   - 新增 `WM_REQ_ATTACH_SHM_FD = 0x000Bu`（避开既有 `WM_REQ_ACK_CONFIGURE = 0x0008u`），直接复用 `wm_req_attach_shm_t`（保留 `buffer_id`/`buffer_gen`/`width`/`height`/`stride`/`format`/`size` 双缓冲槽位协议，要求 `shm_name[0] == '\0'`，`surface_id` 位于 `wm_msg_hdr_t.object_id`）。
2. **`libwm/internal/wm_internal.h` 与 `libwm/src/wm_client.c`**
   - 在 `struct wm_client` 中增加 `uint32_t server_caps`。
   - 在 `wm_client_handshake()` 中向服务端发送的 `WM_REQ_HELLO` 置位 `hello.capabilities |= WM_CAP_SHM_FD`，并从服务端返回的 **`WM_EVT_WELCOME`** 中保存 `client->server_caps = welcome.capabilities`。
   - 新增内部接口 `int wm_client_send_msg_fd(wm_client_t *client, uint16_t type, uint32_t object_id, const void *payload, uint32_t payload_len, int fd)`：
     - 先在循环中排空 `client->tx_buf`（`wm_client_flush()` + `poll(POLLOUT | POLLERR | POLLHUP)`，带合理超时，遇 `POLLERR | POLLHUP` 立即失败），直到 `tx_len == 0`。
     - 构造完整帧与 `SCM_RIGHTS` 辅助数据，循环调用 `sendmsg(client->fd, &msg, MSG_NOSIGNAL)`（遇 `EAGAIN` 则 `poll(POLLOUT | POLLERR | POLLHUP)` 重试，直至提交至少 1 字节锚定 fd）。
     - 若 `n < frame_len`，将剩余 `frame_len - n` 字节追加入 `client->tx_buf` 并调用 `wm_client_flush()`。
3. **`libwm/src/wm_surface.c`**
   - `wm_surface_create()` / resize 路径：
     - 若 `client->server_caps & WM_CAP_SHM_FD`：尝试 `memfd_create("wm-surface", MFD_CLOEXEC | MFD_ALLOW_SEALING)` → `ftruncate()` → `fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)` → `mmap(MAP_SHARED)` → 构造 `wm_req_attach_shm_t`（`shm_name[0] = '\0'`）并调用 `wm_client_send_msg_fd(client, WM_REQ_ATTACH_SHM_FD, surface->id, &req, sizeof(req), fd)`，发送后即可 `close(fd)`。
     - 若服务端未宣告 `WM_CAP_SHM_FD` 或 `memfd_create` 返回 `ENOSYS`：透明回退至既有 `shm_open` + `WM_REQ_ATTACH_SHM` 路径，零回归。
4. **`user/wm/wm_server.h` 与 `user/wm/wm_server.c`**
   - 在服务端发送 **`WM_EVT_WELCOME`** 时广播 `welcome.capabilities |= WM_CAP_SHM_FD`。
   - 在 `wm_client_conn_t` 中增加带字节偏移的接收 fd 队列：`struct { int fd; size_t rx_offset; } rx_fds[WM_SERVER_MAX_RX_FDS]; size_t rx_fd_count;`。
   - `wm_server_handle_client_read()`：改用 `recvmsg(..., MSG_CMSG_CLOEXEC)`，记录追加前的 `c->rx_len` 作为 `rx_offset` 入队；收到 `MSG_CTRUNC` 时立即关闭所有收到的 fd 并返回 `WM_ERR_PROTOCOL`。
   - 在 `while (offset < c->rx_len)` 解码循环中：
     - `WM_REQ_ATTACH_SHM_FD`：严格要求 `req.shm_name[0] == '\0'` 且队头 fd 满足 `rx_offset == frame_start`，取出 fd 后校验 `F_GET_SEALS` 至少包含 `F_SEAL_SHRINK`、`fstat().st_size >= req.size`、`size >= stride * height` 且无溢出，使用 `mmap(PROT_READ, MAP_SHARED)` 映射后关闭 fd；校验失败返回 `WM_ERR_SHM_FAILED` / `WM_ERR_PERMISSION` / `WM_ERR_PROTOCOL` 并关闭 fd。
     - 非 `WM_REQ_ATTACH_SHM_FD` 帧：若存在 `rx_offset < frame_end` 的意外 fd，拒绝并关闭该 fd（`WM_ERR_PROTOCOL`）。
   - `memmove` 压缩 `c->rx_buf` 时同步对剩余 `rx_fds[i].rx_offset -= offset`。
   - `wm_server_drop_client()`：遍历关闭所有尚未消费的 `rx_fds[i].fd`。
5. **扩展 `hosttests/cases/test_wm_proto.c`、`test_wm_client.c`、`test_wm_compositor.c`**
   - 覆盖：`WM_CAP_SHM_FD` / `WM_REQ_ATTACH_SHM_FD` 协议常量与帧头编解码、正常 memfd + `F_SEAL_SHRINK` 挂载与合成渲染、缺失 `F_SEAL_SHRINK` 拒绝、流水线粘包（`CREATE_SURFACE` + `ATTACH_SHM_FD` + `COMMIT`）、分片帧与 stray fd / `MSG_CTRUNC` 清理、客户端回退 `WM_REQ_ATTACH_SHM` 兼容路径。

### 4.2 Phase 4 验收命令

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_wm_proto test_wm_client test_wm_compositor"
```

---

## 5. Phase 5：双架构全量验证、QEMU E2E、提交与补丁交付

### 5.1 用户态集成测试扩展

1. **`user/test_af_unix.c`**：
   - 追加 `SCM_RIGHTS` 跨进程（`fork` + `socketpair`）传递管道与 memfd 用例。
   - 追加 `memfd_create` + `F_ADD_SEALS`（`F_SEAL_SHRINK`/`F_SEAL_GROW`/`F_SEAL_WRITE`/`F_SEAL_FUTURE_WRITE`/`F_SEAL_SEAL`）与 `mmap(MAP_SHARED)` 跨进程共享读写用例。
   - 保持独立退出行 `test_af_unix: PASS` 兼容 `qemutests/af_unix_e2e.py`。

### 5.2 全量门禁清单

1. **双架构编译**：
   - `make PROFILE=x86_64-clang kernel uefi lib`
   - `make PROFILE=aarch64-clang kernel uefi lib`
   - 针对 `user/test_af_unix`、`user/wm` 及 `libwm` 确认双架构编译通过（注：若宿主 Clang 14.0.6 在全量 `user` 镜像构建中触发既有无关文件 `user/tetris/tetris.c` 的 C23 语法限制，遵循不修改无关文件原则，单独记录并采用定向构建验证）。
2. **契约与静态审计**：
   - `python3 scripts/audit_libc_api.py --audit ...`（x86_64 & aarch64）
   - `make check-test-catalog check-scenarios`
3. **Hosttests 全量回归**：
   - `make PROFILE=x86_64-clang test-host` 验证全部宿主单测零回归。
4. **Headless QEMU E2E**（若磁盘镜像成功构建）：
   - `python3 qemutests/af_unix_e2e.py --arch x86_64 --image <x86_image>`
   - `python3 qemutests/af_unix_e2e.py --arch aarch64 --image <a64_image>`
   - `python3 qemutests/wm_e2e_test.py`（验证 `user/wm` 的 `WM_CAP_SHM_FD` 端到端合成）
5. **Git 提交与补丁导出**：
   - 以 `aagu <aaguisme@gmail.com>` 身份按清晰逻辑提交（设计文档、实施计划、Phase 1–5 代码与测试）。
   - 使用 `git format-patch master..HEAD` 导出补丁包与 `APPLY.md` 交付给用户。
