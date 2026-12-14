# OS01 IPC 增强设计规范：`sendmsg`/`recvmsg` (`SCM_RIGHTS`) 与 `memfd_create` + 文件密封

**日期**：2026-12-13  
**修订版**：v2（已吸收首轮架构与代码级评审全部 12 项意见）  
**分支**：`feat/ipc-scm-rights-memfd-seals`  
**适用架构**：`x86_64-clang` 与 `aarch64-clang`（双架构一致）  
**关联模块**：`kernel/fs/{unix_socket,tmpfs,file,vfs}.c`、`kernel/memory/{user_vm_fault,shared_backing,user_vm_range}.c`、`kernel/arch/x86_64/memory/{mmap,vma}.c`、`kernel/arch/aarch64/memory/{user_vm_policy,user_vm_fork}.c`、`kernel/syscall/{dispatch,sys_socket,sys_fs,compat/table_x86_64}.c`、`libc/`、`libwm/`、`user/wm/`

---

## 1. 背景与目标

OS01 当前（GUI-5a/5b/5c 完成后）的窗口合成器 `user/wm` 与客户端 `libwm` 通过命名 `AF_UNIX` `SOCK_STREAM` + 命名 POSIX 共享内存（`shm_open("/wm_<pid>_...")`）传递窗口像素缓冲。该方案存在两个结构性缺陷：

1. **无 fd 传递能力（缺 `SCM_RIGHTS`）**：客户端必须在 `tmpfs` 中创建带路径名的共享内存文件并把字符串名发送给 `wm`。如果客户端在 `shm_open()` 之后、`wm` 执行 `shm_unlink()` 之前异常退出，`/tmp` 中会永久残留孤儿文件；同时也阻塞了匿名共享资源（音频缓冲、剪贴板管道、句柄移交等）的传递。
2. **无匿名内存文件与文件密封（缺 `memfd_create` / `F_ADD_SEALS`）**：`wm_server.c` 虽然在 `mmap()` 前用 `fstat()` 校验了 `st_size >= req.byte_size`，但无法阻止客户端在映射后通过 `ftruncate()` 缩小共享内存对象。一旦客户端截断，`wm` 在合成访问被截断页面时会触发缺页异常/`SIGBUS`，导致整个桌面崩溃。

### 设计目标

- **目标 A（Item 1）**：实现 `SYS_sendmsg` / `SYS_recvmsg` 系统调用及 `AF_UNIX` `SOCK_STREAM` 的 `SCM_RIGHTS` 文件描述符传递，支持 `iovec` 散聚读写、`MSG_DONTWAIT`、`MSG_NOSIGNAL`、`MSG_CMSG_CLOEXEC` 与 `MSG_CTRUNC`。
- **目标 B（Item 2）**：实现 `SYS_memfd_create` 匿名内存文件及 `fcntl(F_ADD_SEALS / F_GET_SEALS)` 文件密封机制（`F_SEAL_SEAL`、`F_SEAL_SHRINK`、`F_SEAL_GROW`、`F_SEAL_WRITE`、`F_SEAL_FUTURE_WRITE`），在用户态写/截断路径与 `MAP_SHARED` 映射路径强制执行，同时不破坏 `shared_backing` 内部脏页回写。
- **目标 C（端到端闭环）**：在 `libwm` 与 `user/wm` 中通过能力位（`WM_CAP_SHM_FD`）升级共享内存附着路径，优先使用 `memfd_create(MFD_ALLOW_SEALING)` + `F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL` + `SCM_RIGHTS`，同时保持对 v1 命名 SHM 协议的向后兼容。

### 非目标（明确边界）

- 本期不实现 `AF_UNIX` `SOCK_DGRAM` / `SOCK_SEQPACKET`、`MSG_PEEK`、`SCM_CREDENTIALS`（`SO_PEERCRED` 已满足对端身份验证）。
- 本期不实现 `FD_UNIX_SOCKET` 递归传递与内核环路 GC：试图通过 `SCM_RIGHTS` 传递 `FD_UNIX_SOCKET` 直接返回 `-EOPNOTSUPP`，从结构上彻底杜绝引用环路泄漏。
- 本期不修改 `FD_CLOEXEC` 在 `exec()` 时的现有语义（`MFD_CLOEXEC` / `MSG_CMSG_CLOEXEC` 遵循 OS01 当前 `O_CLOEXEC` / `SOCK_CLOEXEC` 的无害接受约定，不破坏现有测试）。

---

## 2. 系统调用与 UAPI 契约

### 2.1 新增系统调用号与编译期分发守卫

| 系统调用 | 原生号 (`kernel/include/uapi/syscall.h` & `libc/include/sys/syscall.h`) | Linux x86_64 兼容号 (`compat/table_x86_64.c`) | 分发函数 | `dispatch.c` 守卫条件 |
| :--- | :--- | :--- | :--- | :--- |
| `SYS_sendmsg` | `90` | `46` | `sys_socket_dispatch` | `OS01_HAS_USERSPACE` |
| `SYS_recvmsg` | `91` | `47` | `sys_socket_dispatch` | `OS01_HAS_USERSPACE` |
| `SYS_memfd_create` | `92` | `319` | `sys_fs_dispatch` | `!defined(OS01_SYSCALL_A64_SUBSET) \|\| OS01_HAS_VFS` |

- `kernel/syscall/dispatch.c` 中 `syscall_table` 大小扩展为 `SYS_memfd_create + 1`（`93`）。
- `libc/include/sys/syscall.h` 同步镜像 `SYS_sendmsg`（90）、`SYS_recvmsg`（91）、`SYS_memfd_create`（92）及其 `_Static_assert`。
- `aarch64` 与 `x86_64` 共用同一份 `kernel/include/uapi/syscall.h` 和 `dispatch.c`，无架构专属 syscall 号差异。

### 2.2 `sendmsg` / `recvmsg` 与辅助控制消息 UAPI

在 `libc/include/sys/socket.h` 与内核 `kernel/include/uapi/sockaddr.h`（或共享 `kernel/include/uapi/msg.h`）中定义完全符合 POSIX / LP64 ABI 的结构体与常量（**不添加任何显式 `_pad` 成员**，以保证与 glibc/Linux 宿主机上的位置聚合初始化语法完全兼容）：

```c
#define MSG_CTRUNC       0x00000008
#define MSG_DONTWAIT     0x00000040
#define MSG_NOSIGNAL     0x00004000
#define MSG_CMSG_CLOEXEC 0x40000000

#define SCM_RIGHTS       1

struct msghdr {
    void         *msg_name;
    socklen_t     msg_namelen;
    struct iovec *msg_iov;
    size_t        msg_iovlen;
    void         *msg_control;
    size_t        msg_controllen;
    int           msg_flags;
};

struct cmsghdr {
    size_t cmsg_len;
    int    cmsg_level;
    int    cmsg_type;
};
```

- 静态断言保证双架构 LP64 布局一致：
  - `_Static_assert(sizeof(struct msghdr) == 56, ...)`
  - `_Static_assert(offsetof(struct msghdr, msg_iov) == 16, ...)`
  - `_Static_assert(offsetof(struct msghdr, msg_control) == 32, ...)`
  - `_Static_assert(offsetof(struct msghdr, msg_flags) == 48, ...)`
  - `_Static_assert(sizeof(struct cmsghdr) == 16, ...)`
- `CMSG_ALIGN(len)` 按 `sizeof(size_t)`（8 字节）向上对齐；提供标准 `CMSG_SPACE`、`CMSG_LEN`、`CMSG_DATA`、`CMSG_FIRSTHDR`、`CMSG_NXTHDR` 宏。
- 在 `libc/include/sys/socket.h` 中引入 `<sys/uio.h>` 并声明：
  - `ssize_t sendmsg(int sockfd, const struct msghdr *msg, int flags);`
  - `ssize_t recvmsg(int sockfd, struct msghdr *msg, int flags);`

### 2.3 `memfd_create` 与 `fcntl` 密封 UAPI

- `libc/include/sys/mman.h` 与内核 `kernel/include/uapi/memfd.h`：
  ```c
  #define MFD_CLOEXEC       0x0001u
  #define MFD_ALLOW_SEALING 0x0002u

  int memfd_create(const char *name, unsigned int flags);
  ```
- `libc/include/fcntl.h`、`libc/include/sys/stat.h` 与内核 `kernel/include/fs/file.h`：
  ```c
  #define F_ADD_SEALS         1033
  #define F_GET_SEALS         1034

  #define F_SEAL_SEAL         0x0001u
  #define F_SEAL_SHRINK       0x0002u
  #define F_SEAL_GROW         0x0004u
  #define F_SEAL_WRITE        0x0008u
  #define F_SEAL_FUTURE_WRITE 0x0010u
  ```
- `libc/unistd/fcntl.c` 扩展 `switch (cmd)`：`F_GET_SEALS` 无第三参数（直接传 0），`F_ADD_SEALS` 取 `va_arg(ap, int)` 作为第三参数。
- 所有新增公开符号（`sendmsg`、`recvmsg`、`memfd_create`）与宏均同步登记到 `scripts/audit_libc_api.py`。

---

## 3. Item 1 详细设计：`sendmsg`/`recvmsg` 与 `SCM_RIGHTS`

### 3.1 内核常量与边界限制

- `UNIX_SCM_MAX_FDS = 16`：单条控制消息最多携带 16 个文件描述符（超过返回 `-EINVAL`）。
- `UNIX_SCM_MAX_QUEUE = 16`：单向通道（`unix_dir_t`）最多排队 16 条未消费的 `SCM_RIGHTS` 批次（队列满时与字节环满一致：阻塞等待或 `O_NONBLOCK`/`MSG_DONTWAIT` 返回 `-EAGAIN`）。
- `UNIX_MSG_MAX_IOV = 64`：`msg_iovlen` 上限（超过返回 `-EMSGSIZE`），单次 `sendmsg` 控制缓冲区上限 `UNIX_SCM_MAX_CTRL = 512` 字节。
- **流边界要求**：在 `AF_UNIX` `SOCK_STREAM` 上携带 `SCM_RIGHTS` 时，要求有效数据字节数 `total_iov_len >= 1`（否则返回 `-EINVAL`），保证每批 rights 精确锚定在至少 1 个可读数据字节上，与 `EOF` 语义完全正交。

### 3.2 `unix_dir_t` 数据结构扩展与 `POLLOUT` 门控

在 `kernel/fs/unix_socket.c` 的 `unix_dir_t` 中增加单调字节序号与定长环形 rights 队列：

```c
typedef struct unix_rights_entry {
    uint64_t  seq;                      /* 锚定的流写入字节序号（首字节） */
    uint32_t  count;                    /* 1..UNIX_SCM_MAX_FDS */
    file_t   *files[UNIX_SCM_MAX_FDS];  /* 持有 file_t 引用计数 */
} unix_rights_entry_t;
```

`unix_dir_t` 新增字段（全部受 `d->lock` 保护）：
- `uint64_t write_seq;`（每次向 `d->buf` 写入 `n` 字节后 `write_seq += n`）
- `uint64_t read_seq;`（每次从 `d->buf` 提交消费 `n` 字节后 `read_seq += n`）
- `unix_rights_entry_t rights_q[UNIX_SCM_MAX_QUEUE];`
- `uint32_t rights_head;`、`uint32_t rights_count;`

**`unix_poll()` 修正**：
- 在 `unix_poll()` 中，`POLLOUT | POLLWRNORM` 的就绪条件改为：
  `!wd->send_open || !wd->recv_open || (wd->count < wd->size && wd->rights_count < UNIX_SCM_MAX_QUEUE)`。
- 避免 `rights_q` 已满但字节环未满时 `poll(POLLOUT)` 虚假唤醒导致 `sendmsg(SCM_RIGHTS)` 陷入 100% CPU 空转。

### 3.3 `sendmsg` 执行流程与锁顺序

1. **参数与用户态拷贝（无锁）**：
   - 检查 `flags`：仅允许 `MSG_DONTWAIT | MSG_NOSIGNAL`，其他位返回 `-EOPNOTSUPP`。
   - 校验并拷贝 `struct msghdr`；`AF_UNIX` `SOCK_STREAM` 若 `msg_name != NULL && msg_namelen > 0` 返回 `-EISCONN`。
   - 校验 `msg_iovlen <= UNIX_MSG_MAX_IOV`，拷贝 `iov[]` 数组并做无溢出总长度求和 `total_len`（校验每个非空 `iov_base` 用户地址范围）。
   - 解析 `msg_control`（若 `msg_controllen > 0`）：校验 `msg_controllen <= UNIX_SCM_MAX_CTRL` 且 `msg_control != NULL`，遍历 `cmsghdr`（严查 `cmsg_len >= sizeof(struct cmsghdr)`、`(cmsg_len - sizeof(struct cmsghdr)) % sizeof(int) == 0` 及剩余长度不越界，防整数溢出），仅接受 `cmsg_level == SOL_SOCKET && cmsg_type == SCM_RIGHTS`（未知 level/type 返回 `-EINVAL`），累计 fd 数不超过 `UNIX_SCM_MAX_FDS`。
   - 固定当前进程 fd 表 `files_pin(current->files)`，逐个调用 `files_get_file(current->files, src_fd)` 获取 `file_t *` 引用，随后 `files_unpin(current->files)`：
     - 任一 `src_fd` 无效 → 释放前面已获取的 `file_put()`，返回 `-EBADF`。
     - 任一 `f->type == FD_UNIX_SOCKET` → 释放所有已获取的 `file_put()`，返回 `-EOPNOTSUPP`（防环路）。
   - 若 `rights_n > 0 && total_len == 0` → 释放所有 `file_put()`，返回 `-EINVAL`。
2. **发送数据并原子锚定 rights（持 `d->lock`）**：
   - 对非 `SCM_RIGHTS` 且 `total_len == 0` 的空发送直接返回 `0`。
   - 逐块将 `iov[]` 数据通过用户态 `copy_from_user_ft` 拷贝到内核 `bounce` 缓冲，再加 `d->lock` 写入 `d->buf`：
     - **首次写入且 `rights_pending == true`**：必须同时满足 `space > 0` 且 `d->rights_count < UNIX_SCM_MAX_QUEUE`。若任一不满足，则按非阻塞返回 `-EAGAIN` 或阻塞在 `d->write_wait`（复用现有 `__ATOMIC_SEQ_CST` 防丢唤醒机制）。
     - 一旦满足，在同一次 `d->lock` 临界区内：写入数据、`rights_q[tail] = { .seq = d->write_seq, .count = rights_n, .files = ... }`、`d->rights_count++`、`d->write_seq += n`、`rights_pending = false`，并唤醒 `read_wait`/`read_poll`。
     - 后续剩余数据块按普通流写入继续完成（如果中途出错/非阻塞返回部分字节数，rights 已经随首批字节提交，不再回滚）。
   - 若退出循环时 `rights_pending == true`（0 字节写入即失败，如 `EPIPE`/`EAGAIN`/`EINTR`/`EFAULT`），在**释放 `d->lock` 之后**对 `files[0..rights_n-1]` 逐个 `file_put()`。

### 3.4 `recvmsg`（及普通 `read`/`recvfrom`）边界语义、控制缓冲截断与回滚

1. **前置用户指针校验（无锁，出队前）**：
   - 检查 `flags`：仅允许 `MSG_DONTWAIT | MSG_NOSIGNAL | MSG_CMSG_CLOEXEC`，其他位返回 `-EOPNOTSUPP`。
   - 在出队任何字节或 rights 之前，用 `syscall_check_user_range()` 预校验 `umsg`（可写）、`kmsg.msg_iov`（可读）、各非空 `iov[i]`（可写），以及当 `kmsg.msg_controllen > 0` 时预校验 `kmsg.msg_control`（可写）。若预校验失败直接返回 `-EFAULT`，不消费任何数据或 rights。
   - 若 `kmsg.msg_name != NULL && kmsg.msg_namelen > 0`，对已连接的 `AF_UNIX` `SOCK_STREAM` 设置 `kmsg.msg_namelen = 0`（匹配 Linux 流式套接字 `recvmsg` 行为）。
2. **流边界截断规则（持 `d->lock`）**：
   - 在决定本次可读字节数 `n` 之前，检查 `d->rights_count > 0`：
     - 设队头为 `head_entry = &d->rights_q[d->rights_head]`。
     - 若 `head_entry->seq > d->read_seq`：将 `n` 截断为 `min(n, head_entry->seq - d->read_seq)`，确保下一次 `recvmsg` 恰好从 `head_entry->seq` 起步并接收该批 fd。
     - 若 `head_entry->seq == d->read_seq`：本次读取命中该批 rights；若队列中还有第二批 `next_entry`（`d->rights_count >= 2`），将 `n` 截断为 `min(n, next_entry->seq - d->read_seq)`，保证单次 `recvmsg` 最多消费 1 批 rights。
3. **拷贝数据与提交（解锁拷贝 → 重新加锁提交）**：
   - 使用 `d->reading = 1` 串行化单读者，解锁后通过 `copy_to_user_ft` 将 `n` 字节依次写入用户的 `iov[]`。
   - 若 `copy_to_user_ft` 失败（`-EFAULT`）：重新加 `d->lock`，清除 `d->reading = 0`，**不推进 `d->read_seq` 也不出队 `rights_q`**，直接返回 `-EFAULT`。
   - 若拷贝成功：重新加 `d->lock`，推进 `d->tail`/`d->count`/`d->read_seq += n`；若命中 `head_entry`（`head_entry->seq == old_read_seq`），将其 `files[]` 移出到栈上局部数组并出队 `d->rights_head` / `d->rights_count--`，唤醒 `write_wait`/`write_poll`，然后**释放 `d->lock`**。
4. **无锁安装 fd、`MSG_CTRUNC` 精确截断与 `EFAULT` 回滚**：
   - 若调用者是普通 `read()` / `recvfrom()`（无 control buffer）：直接对栈上移出的 `files[]` 逐个 `file_put()`，静默丢弃。
   - 若调用者是 `recvmsg()`：
     - 记 `orig_ctrl_len = kmsg.msg_controllen`。计算可容纳的最大 fd 数量：若 `kmsg.msg_control == NULL` 或 `orig_ctrl_len < CMSG_LEN(sizeof(int))`，则 `cap_fds = 0`；否则 `cap_fds = (orig_ctrl_len - CMSG_LEN(0)) / sizeof(int)`。
     - 通过 `files_pin(current->files)` 固定当前进程 fd 表，在不持有 `d->lock` 的情况下，对前 `install_try = min(entry_count, cap_fds)` 个 `file_t *` 逐个调用 `fd_alloc(current->files, f)`（遵循 `RLIMIT_NOFILE` 软限制）：
       - 若某个 `fd_alloc` 返回 `-EMFILE`，停止继续安装，置 `out_flags |= MSG_CTRUNC`。
     - 若实际安装数 `installed < entry_count`，置 `out_flags |= MSG_CTRUNC`，并对未安装的 `files[installed..entry_count-1]` 调用 `file_put()`。
     - 若 `installed > 0`：构造内核控制缓冲 `cmsg_buf`，设置 `cmsg_len = CMSG_LEN(installed * sizeof(int))`、`cmsg_level = SOL_SOCKET`、`cmsg_type = SCM_RIGHTS` 并写入 `fds[0..installed-1]`；**实际写回字节数与返回的 `kmsg.msg_controllen` 严格钳制为 `min(CMSG_SPACE(installed * sizeof(int)), orig_ctrl_len)`**（防止 20–23 字节缓冲越界，完全对齐 Linux `put_cmsg()` 语义）。若 `installed == 0`，`kmsg.msg_controllen = 0`。
     - 写回 `msg_control`（若有）和 `umsg`（含 `msg_controllen` 与 `msg_flags = out_flags`）。若写回发生 `-EFAULT`，立刻对所有已安装的 `fds[0..installed-1]` 调用 `fd_close(current->files, fds[i])`，释放 `files_unpin(current->files)` 后返回 `-EFAULT`，绝不泄漏孤儿 fd。
     - 正常结束前调用 `files_unpin(current->files)`。

### 3.5 连接关闭、零泄漏与非 `AF_UNIX` 路由

- `unix_pair_free()` 在释放 `p->dir[0..1]` 之前（此时 `p->refs == 0` 且**不持有任何 spinlock**），遍历 `dir[i].rights_q` 中所有残留未读条目，对每个 `file_t *` 调用 `file_put()`。
- 在 `kernel/syscall/sys_socket.c` 的 `sys_socket_dispatch()` 中，为 `SYS_sendmsg` / `SYS_recvmsg` 显式路由：
  - `f->type == FD_UNIX_SOCKET` → 本地 unix `sendmsg`/`recvmsg` 处理；
  - `f->type == FD_SOCKET` → 直接返回 `-EOPNOTSUPP`（不落入 `sys_net_dispatch()` 返回 `-EINVAL`，且在 `OS01_HAS_NET=0` 下语义一致）；
  - 其他 fd 类型 → 返回 `-ENOTSOCK`。

---

## 4. Item 2 详细设计：`memfd_create` 与文件密封

### 4.1 匿名 `memfd` 的 VFS 与 `tmpfs` 集成方案

为复用 OS01 现有的 `vfs_read`/`vfs_write`/`vfs_truncate`/`fstat` 以及双架构 `shared_backing`（`MAP_SHARED`）基础设施：

1. **显式初始化的内部私有 `memfd` 挂载实例**：
   - 在 `kernel/fs/tmpfs.c` 中定义静态 `g_memfd_mount` 与 `g_memfd_ctx`（不加入全局 VFS 挂载树，任何路径查找都不可达），在 `tmpfs_init()`（及 `tmpfs_memfd_ensure_init()` 幂等守卫，供 hosttest 调用）中**显式初始化**：
     - `g_memfd_mount.fs_type = &tmpfs_fs_type;`（满足 `shared_admission()` 中 `node->mount->fs_type->name == "tmpfs"` 准入条件）
     - `spin_init(&g_memfd_mount.active_lock);`（**必须显式初始化为 `.lock = 1`**，避免 OS01 自旋锁零值死锁）
     - `g_memfd_mount.fs_data = &g_memfd_ctx;` 并调用 `mutex_init(&g_memfd_ctx.lock)`（与普通 tmpfs 挂载使用同一套锁初始化函数）
2. **单调唯一 `ino` 与 `vfs_active_nodes_sync_size_locked` 对齐**：
   - `tmpfs_node_t` 新增 `uint64_t ino;`、`bool is_memfd;`、`uint32_t seals;`。
   - 普通 tmpfs 节点保持 `tn->ino = (uint64_t)(uintptr_t)tn`；`memfd` 节点使用原子递增的全局序号 `__sync_add_and_fetch(&g_memfd_next_ino, 1)`（从 1 开始，永不复用），`vn->ino = tn->ino`，避免 slab 指针复用导致 `shared_backing` 哈希键碰撞。
   - **关键修正**：将 `tmpfs_write_locked()`（`tmpfs.c:298`）和 `tmpfs_vfs_truncate()`（`tmpfs.c:691`）中传给 `vfs_active_nodes_sync_size_locked()` 的 `ino` 参数统一改为 `tn->ino ? tn->ino : (uint64_t)(uintptr_t)tn`，确保 memfd 多打开/多 `vfs_node` 尺寸同步完全准确。
3. **生命周期与自动回收**：
   - `memfd_create(name, flags)` 校验：
     - `name != NULL`，用 `copy_from_user_ft` 安全拷贝以 `\0` 结尾的字符串（长度上限 249 字节，不含 `'\0'`；超长返回 `-EINVAL`，坏指针返回 `-EFAULT`），节点名记为 `"memfd:<name>"`；
     - `flags` 仅允许 `MFD_CLOEXEC | MFD_ALLOW_SEALING`（其他位返回 `-EINVAL`）。
   - 分配 `tmpfs_node_t`（`type = VFS_FILE`、`nlink = 0`、`refcount = 1`、`mode = 0600`、`is_memfd = true`），若未设置 `MFD_ALLOW_SEALING` 则初始 `seals = F_SEAL_SEAL`，否则初始 `seals = 0`。
   - 构造 `vfs_node_t`（`mount = &g_memfd_mount`、`ino = tn->ino`、`i_ops = &tmpfs_iops`、`f_ops = &tmpfs_fops`、`refcount = 1`），注册到 `g_memfd_mount` 活跃节点表，包装为 `file_t`（`type = FD_VFS`、`flags = O_RDWR`），通过 `fd_alloc(current->files, f)` 返回新 fd。
   - 当最后一个 `file_t` 与最后一个 `shared_backing`（`MAP_SHARED` VMA）释放其 `vfs_node` 引用时，`vfs_node_put()` 触发 `tmpfs_iop_evict_node()`，将 `tn->refcount` 减至 0 并调用 `tmpfs_destroy_node_unlocked(tn)` 释放全部 4KB 页面。

### 4.2 文件密封状态与强制检查点（不破坏脏页回写）

#### 1. `fcntl(fd, F_GET_SEALS)` / `fcntl(fd, F_ADD_SEALS, arg)`
- 在 `kernel/syscall/sys_fs.c` 的 `SYS_fcntl` 中，对 `F_GET_SEALS` / `F_ADD_SEALS` **必须通过 `files_get_file(current->files, fd)` 固定 `file_t` 并在结束时 `files_put_file(f)`**（避免直接索引 `current->files->fd[fd]` 与并发 `close` 竞态）。
- 仅允许 `f->type == FD_VFS && f->node` 且 `tmpfs_node_is_memfd(f->node)`；否则返回 `-EINVAL`。
- `F_GET_SEALS`：通过 `tmpfs_memfd_get_seals(f->node)` 在 `ctx->lock` 保护下读取 `tn->seals` 返回。
- `F_ADD_SEALS`：
  - 必须以可写方式打开（`(f->flags & 3) == O_WRONLY || (f->flags & 3) == O_RDWR`），否则返回 `-EPERM`。
  - 校验 `arg` 仅包含 `F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_FUTURE_WRITE`，否则返回 `-EINVAL`。
  - 在 `ctx->lock` 保护下：
    - 若 `tn->seals & F_SEAL_SEAL` 已置位 → 返回 `-EPERM`。
    - 若 `(arg & F_SEAL_WRITE) && !(tn->seals & F_SEAL_WRITE)`：检查 `shared_backing_writable_count(f->node) > 0` → 若存在活跃可写共享映射，返回 `-EBUSY`。
    - 原子更新 `tn->seals |= (uint32_t)arg`，返回 `0`。

#### 2. 各操作路径的强制检查矩阵（区分用户写入与内核页回写！）

**核心不变量**：`shared_backing_writeback_range()` 与 `backing_destroy()` 通过 `vfs_write()` 将 `MAP_SHARED` 脏页回写到后端文件。若在 `tmpfs_vfs_write()` 内部拦截 `F_SEAL_WRITE` / `F_SEAL_FUTURE_WRITE`，会导致 `F_SEAL_FUTURE_WRITE` 下既有可写映射回写失败（`-EIO`/丢数据），以及 `F_SEAL_WRITE` 加封后由只读映射最后卸载触发的回写失败。

因此，**用户态写密封检查必须放在用户态写入口（`fd_write()` 与 `tmpfs_vfs_append()`），而不拦截 `shared_backing` 内部对 `vfs_write()` 的脏页回写**：

| 操作路径 | 检查点位置 | 触发条件 | 返回错误码 |
| :--- | :--- | :--- | :--- |
| `SYS_ftruncate` 前置校验 | `kernel/syscall/sys_fs.c` | `(int64_t)length < 0` 或 fd 以 `O_RDONLY` 打开 | `-EINVAL` |
| `ftruncate` / `truncate` / `O_TRUNC` | `tmpfs_vfs_truncate()`（持 `ctx->lock`） | `new_size < tn->size` 且有 `F_SEAL_SHRINK` | `-EPERM` |
| `ftruncate` / `truncate` | `tmpfs_vfs_truncate()`（持 `ctx->lock`） | `new_size > tn->size` 且有 `F_SEAL_GROW` | `-EPERM` |
| 用户态 `write` / `writev`（非 `O_APPEND`） | `fd_write()`（`kernel/fs/file.c`，调用 `vfs_write` 前） | 节点有 `F_SEAL_WRITE \| F_SEAL_FUTURE_WRITE`；或 `offset + size > node->size` 且有 `F_SEAL_GROW`（均在 `ctx->lock` 下校验） | `-EPERM` |
| 用户态 `write` / `writev`（`O_APPEND`） | `tmpfs_vfs_append()`（持 `ctx->lock`） | 节点有 `F_SEAL_WRITE \| F_SEAL_FUTURE_WRITE`；或 `size > 0` 且有 `F_SEAL_GROW` | `-EPERM` |
| `mmap(..., PROT_WRITE, MAP_SHARED)` | `user_vm_open_backing()` | 节点有 `F_SEAL_WRITE \| F_SEAL_FUTURE_WRITE` | `-EPERM` |
| `mmap(..., PROT_READ, MAP_SHARED)` 后再 `mprotect(..., PROT_WRITE)` | `user_vm_open_backing()` | 节点有 `F_SEAL_WRITE \| F_SEAL_FUTURE_WRITE` 时**不设置 `VMA_SHARED_MAYWRITE`** | `mprotect` 返回 `-EACCES` |

- 同时将 `tmpfs_vfs_truncate()` 原来的 `-1` 返回值修正为精确负 errno（`-EINVAL` / `-EPERM`），`vfs_truncate()` 与 `sys_fs.c` 原样透传。

### 4.3 `shared_backing` 可写映射计数与双架构全路径维护

在 `struct shared_backing`（`kernel/memory/shared_backing.c`）中增加 `uint32_t write_refs;`（受 `REGISTRY_LOCK()` 保护），暴露 3 个架构无关函数：
- `void shared_backing_write_get(struct shared_backing *backing);`
- `void shared_backing_write_put(struct shared_backing *backing);`
- `uint32_t shared_backing_writable_count(struct vfs_node *node);`

**全生命周期对称维护清单（双架构精确位置）**：
1. **首次打开（`user_vm_open_backing()` in `kernel/memory/user_vm_fault.c`）**：
   - 当 `file != NULL` 且 `mode == O_RDWR` 时，**先**调用 `shared_backing_write_get(sb)`，**再**调用 `tmpfs_memfd_get_seals(file)`（内部获取 `ctx->lock` 形成全序，彻底消除 x86_64 与 AArch64 弱内存序下与 `F_ADD_SEALS(F_SEAL_WRITE)` 的 Dekker 竞态）：
     - 若检测到 `F_SEAL_WRITE | F_SEAL_FUTURE_WRITE`：立刻 `shared_backing_write_put(sb)`；如果调用方请求了 `VMA_PROT_WRITE`，同时 `shared_backing_put(sb)` 并返回 `-EPERM`；如果调用方仅请求 `PROT_READ`，则不设置 `VMA_SHARED_MAYWRITE` 并允许只读映射继续。
     - 若未检测到写密封：保留 `write_refs` 并设置 `*vma_flags |= VMA_SHARED_MAYWRITE`。
   - 匿名 `MAP_SHARED`（`file == NULL`）不涉及文件密封，无需维护 `write_refs`。
2. **错误回滚路径（`user_vm_open_backing()` 返回成功但后续 VMA 插入失败）**：
   - x86_64 `kernel/arch/x86_64/memory/mmap.c`（748/764/772/784 行等全部失败出口）：若 `vma_flags & VMA_SHARED_MAYWRITE` 且 `file != NULL`，同步调用 `shared_backing_write_put(backing)`。
   - aarch64 `kernel/arch/aarch64/memory/user_vm_policy.c` 的 `mmap_release_transient()`（811–818 行，被 979/995/1017/1026/1056/1062/1079 行调用）：增加 `bool release_write_ref` 参数，释放时同步调用 `shared_backing_write_put(backing)`。
3. **VMA 复制（`fork`）与拆分（`split`）**：
   - 架构无关 `kernel/memory/user_vm_range.c` 的 `split_vma_with_spare()`（39 行）：若原 VMA 含 `VMA_SHARED_MAYWRITE && vm_file != NULL`，新分出的 VMA 同步调用 `shared_backing_write_get()`。
   - x86_64 `kernel/arch/x86_64/memory/vma.c` 的 `fork_vma_copy()`（147 行）：同条件调用 `shared_backing_write_get()`。
   - aarch64 `kernel/arch/aarch64/memory/user_vm_policy.c` 的 `aarch64_user_vm_vma_get_refs()`（124 行，被 `user_vm_fork.c:297` 调用）：同条件调用 `shared_backing_write_get()`。
4. **VMA 销毁 / `munmap` / `MAP_FIXED` 覆盖回收**：
   - 架构无关 `kernel/memory/user_vm_range.c` 的 `user_vm_retired_put()`（310 行）：若退出的 VMA 含 `VMA_SHARED_MAYWRITE && vm_file != NULL`，调用 `shared_backing_write_put()`。
   - x86_64 `kernel/arch/x86_64/memory/vma.c` 的 `x86_vma_destroy_node()`（40 行）与 `mmap.c` 退还路径：同条件调用 `shared_backing_write_put()`。
   - aarch64 `kernel/arch/aarch64/memory/user_vm_policy.c` 的 `aarch64_user_vm_vma_put_refs()`（134 行）：同条件调用 `shared_backing_write_put()`。

---

## 5. Item 3 端到端集成：`libwm` 与 `user/wm`

### 5.1 协议能力协商（向后兼容 v1）

在 `libwm/include/wm/wm_proto.h` 中扩展（不破坏任何既有消息结构体大小与 `_Static_assert`）：
- 新增能力位：`#define WM_CAP_SHM_FD (1u << 0)`
- 新增消息类型：`WM_REQ_ATTACH_SHM_FD = 0x000Bu`（复用 `wm_req_attach_shm_t` 载荷，其中 `shm_name[0] == '\0'`，像素缓冲 fd 通过同一条 `sendmsg` 的 `SCM_RIGHTS` 随帧附带）。
- 握手流程：
  - `libwm` 在 `WM_REQ_HELLO` 中置位 `capabilities |= WM_CAP_SHM_FD`。
  - `user/wm` 在 `WM_EVT_WELCOME` 中回传 `capabilities |= WM_CAP_SHM_FD`。
  - 若服务端回传 `WM_CAP_SHM_FD`，`libwm` 走 `memfd_create + F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL + sendmsg(SCM_RIGHTS)`；否则自动回退到既有 `shm_open + WM_REQ_ATTACH_SHM`。

### 5.2 客户端有序发送（解决 `SOCK_NONBLOCK` + `tx_buf` 乱序问题）

`wm_client_connect()` 以 `SOCK_NONBLOCK` 打开套接字，且 `wm_surface_create()` 先用 `wm_client_send_msg()` 发送 `WM_REQ_CREATE_SURFACE` 再发送 `WM_REQ_ATTACH_SHM_FD`。为保证流顺序绝对不被破坏：

1. `wm_client_send_msg_fd(client, type, object_id, payload, payload_len, fd)` 必须：
   - **先彻底排空 `client->tx_buf`**：循环调用 `wm_client_flush()`，遇 `EAGAIN` 时用 `poll(POLLOUT)` 等待直至 `client->tx_len == 0`（或发生错误返回 `-1`）。
   - **编码完整帧后调用 `sendmsg(..., MSG_NOSIGNAL)` 附带 `SCM_RIGHTS`**：若返回 `EAGAIN`/`EINTR`，用 `poll(POLLOUT)` 重试直至至少提交 1 字节（确保 `SCM_RIGHTS` 锚定在该帧首字节）。
   - **处理部分写入**：若 `sendmsg` 实际发送 `n < frame_len`，将剩余 `frame_len - n` 字节追加进 `client->tx_buf` 并调用 `wm_client_flush()`。
2. 客户端在 `wm_surface_alloc_pair()` 中：
   - `int fd = memfd_create("wm-buf", MFD_CLOEXEC | MFD_ALLOW_SEALING);`
   - `ftruncate(fd, (off_t)byte_size);`
   - `fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);`（**不加 `F_SEAL_WRITE`**，客户端后续每帧仍需写入像素）
   - `mmap(NULL, byte_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);`
   - 调用 `wm_client_send_msg_fd(...)` 发送后立刻 `close(fd)`。

### 5.3 服务端精确字节偏移配对与防泄漏

在 `user/wm/wm_server.h` 的 `wm_client_conn_t` 中增加带偏移的接收 fd 队列：
```c
typedef struct wm_rx_fd {
    int    fd;
    size_t rx_offset; /* 该 fd 到达时对应 c->rx_buf 的字节偏移 */
} wm_rx_fd_t;
```
在 `user/wm/wm_server.c` 中：
1. `wm_server_handle_client_read()` 改用 `recvmsg()`（`MSG_DONTWAIT | MSG_CMSG_CLOEXEC`），记录本次读入前的 `base_off = c->rx_len`：
   - 若收到 `MSG_CTRUNC` 或单次收到超过 1 个 fd 或队列满：立刻关闭全部刚收到的 fd，发送 `WM_ERR_PROTOCOL` 并断开或丢弃。
   - 若收到 1 个有效 fd：压入 `c->rx_fds[] = { .fd = fd, .rx_offset = base_off }`。
2. 在帧解码循环 `while (offset < c->rx_len)` 中，设当前完整帧区间为 `[frame_start, frame_end)`：
   - 收集所有满足 `rx_offset >= frame_start && rx_offset < frame_end` 的待配对 fd：
     - 若帧类型为 `WM_REQ_ATTACH_SHM_FD`：要求恰好存在 1 个 fd 且其 `rx_offset == frame_start`；否则关闭区间内所有 fd 并回复 `WM_ERR_SHM_FAILED`。
     - 若帧类型为其他消息：区间内不允许存在任何 fd；若存在则立刻 `close()` 并回复 `WM_ERR_PROTOCOL`。
3. 在 `memmove(c->rx_buf, c->rx_buf + offset, ...)` 压缩接收缓冲时，同步将队列中所有剩余条目的 `rx_offset -= offset`。
4. 在 `wm_server_drop_client()` 断开连接清理时，遍历 `c->rx_fds[]` 全部 `close()`，杜绝客户端半途断连导致服务端 fd 泄漏。
5. `WM_REQ_ATTACH_SHM_FD` 校验流程：
   - `int seals = fcntl(fd, F_GET_SEALS);` 必须 `seals >= 0 && (seals & F_SEAL_SHRINK) != 0`（否则 `close(fd)` 并回复 `WM_ERR_PERMISSION`）；
   - `fstat(fd, &st)` 确认 `S_ISREG(st.st_mode)` 且 `st.st_size >= req.byte_size`；
   - `mmap(NULL, req.byte_size, PROT_READ, MAP_SHARED, fd, 0)` 后立刻 `close(fd)`。

---

## 6. 验收标准

1. `python3 scripts/audit_libc_api.py --audit` 通过（`[audit] OK`）。
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` 全绿（含 `test_unix_socket` 的 `SCM_RIGHTS` 全量单测、新增 `test_memfd_seals` 密封与回写单测、`test_wm_*` 回归）。
3. `x86_64-clang` 与 `aarch64-clang`（`qemu-virt`、`rpi5`、`dragon-q8b`）内核、UEFI、`libc` 与用户态构建全部通过。
4. Headless QEMU E2E（`x86_64` 与 `aarch64`）：
   - `af_unix_e2e.py` 扩展验证 `sendmsg`/`recvmsg` `SCM_RIGHTS`（传递 `memfd`、多 fd、20 字节控制缓冲截断 `MSG_CTRUNC`、`EMFILE` 截断、未读关闭防泄漏、拒绝传递 `AF_UNIX` fd）与 `memfd_create` + 全部密封标志（含 `F_SEAL_WRITE` 有活跃可写映射返回 `EBUSY`、`F_SEAL_FUTURE_WRITE` 允许既有映射回写但拒绝新可写映射与 `write`）；
   - `wm_e2e_test.py` 在 `WM_CAP_SHM_FD` 路径下通过，并验证 `/tmp` 无遗留 `wm_*` 共享内存文件。
