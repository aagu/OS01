# GUI-5a 设计规格：命名 `AF_UNIX` 流式套接字、`SO_PEERCRED` 与非阻塞标志增量扩展

- **状态**：Approved（基于 `master` `c430fb0`，已通过 Subagent Round-2 评审）
- **日期**：2026-12-13
- **归属**：Roadmap P3 `GUI-5a`（承接 P5 `AF_UNIX/socketpair` 的命名地址与 Linux 兼容表余项）
- **基线依赖**：`master` 已落地的匿名 `AF_UNIX` `socketpair`（`b8072b3`、`5d4ab82`、`7fbba93`、`c430fb0`）
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构中立

---

## 1. 背景与增量范围

GUI-5（Window Server + Compositor）拆分为三个可独立验收的阶段：

1. **GUI-5a（本规格）**：基于 `master` 既有匿名 `AF_UNIX` `socketpair` 传输层，增量补齐命名路径连接、`SO_PEERCRED` 进程凭证与消息标志。
2. **GUI-5b**：`/dev/fb` 与 `/dev/gfx0` 旁路权限收紧 + 窗口协议与 `libwm` 客户端库 + `libgui` 窗口后端。
3. **GUI-5c**：Window Server + 合成器（Z-order、SSD、移动/缩放、遮挡裁剪、输入抓取、崩溃回收与 E2E）。

`master`（`c430fb0`）已完成匿名 `AF_UNIX` 的核心基础：
- `kernel/fs/unix_socket.c` 与 `kernel/include/fs/unix_socket.h` 已实现 `FD_UNIX_SOCKET`、`unix_pair_t` + 双方向单锁 `unix_dir_t`、Cat C 单读者 `reading` 预留 + bounce 缓冲、`poll_wait_file()` 零 UAF 订阅、`POLLHUP` 双方向关闭唤醒、`SHUT_RD/WR/RDWR`、`fstat`（`S_IFSOCK`）与 `/proc/self/fd`；
- `kernel/syscall/sys_socket.c` 已独立于 `OS01_HAS_NET`（门控 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE`）；
- `kernel/fs/file.c` 已提供事务性 `files_install_pair()`。

### 1.1 明确目标

1. **命名 `AF_UNIX` 流式套接字全生命周期**：支持 `socket(AF_UNIX, SOCK_STREAM [| SOCK_NONBLOCK | SOCK_CLOEXEC], 0)`、`bind`、`listen`、`accept`、`connect`、`getsockname`、`getpeername`，以及离线/无 lwIP（`ARCH_ENABLE_LWIP=0`）可用性。
2. **复用既有 `unix_pair_t` 传输引擎**：`connect()` 建连时直接分配 `unix_pair_t` 并将客户端与服务端 `unix_sock` 分别绑定到 `side 0` / `side 1`，完全沿用 `master` 既有单方向单锁的 `unix_read`/`unix_write`/`unix_poll`/`unix_socket_shutdown` 数据路径。
3. **客户端凭证 `SO_PEERCRED`**：在 `unix_pair_t` 内快照双方 `struct os01_ucred cred[2]`（`socketpair()` 与 `connect()` 时记录），通过 `getsockopt(fd, SOL_SOCKET, SO_PEERCRED, ...)` 可信提供对端 PID。
4. **消息标志、`SIGPIPE` 策略、小缺陷修复与兼容表补齐**：
   - `sendto`/`recvfrom` 在 `FD_UNIX_SOCKET` 上支持 `MSG_DONTWAIT` 与 `MSG_NOSIGNAL`；`write`/`sendto` 在对端关闭返回 `-EPIPE` 且未传 `MSG_NOSIGNAL` 时，于**锁外**向 `current` 投递 `SIGPIPE`（并同步更新既有 `systest` 与宿主桩）；
   - 修复 `kernel/fs/unix_socket.c:371-381` 中 `unix_file_close()` 释放 `file_t` 时未 `kfree(u)` 导致的 `struct unix_sock` 内存泄漏；
   - `socket()` 与 `socketpair()` 接受 `SOCK_CLOEXEC`（遵循 OS01 `pipe2`/`dup3` 契约：校验合法性并作为 no-op）；
   - `kernel/syscall/compat/table_x86_64.c` 补齐 `[53] = SYS_socketpair`。

### 1.2 非目标（本阶段不做）

- 不实现抽象命名空间（`sun_path[0] == '\0'`）、`SOCK_DGRAM` / `SOCK_SEQPACKET`、`sendmsg`/`recvmsg` 与 `SCM_RIGHTS`。
- 不改动 `ext2`/`tmpfs` 磁盘格式（不新增持久化 `VFS_SOCK` 磁盘 inode）。
- 不为 `files_t` 新增 per-fd `cloexec` 位图。

---

## 2. UAPI 与 `libc` 公共 ABI 增量

1. **`kernel/include/uapi/sockaddr.h`**（内核侧专用，仅依赖 `<stdint.h>`，不与用户态 `<sys/un.h>` 在同一 TU 混用）：
   - `AF_UNIX` 已在 `c430fb0` 加入；本阶段补充：
     ```c
     #define AF_UNSPEC     0
     #define UNIX_PATH_MAX 108

     struct sockaddr_un {
         uint16_t sun_family;
         char     sun_path[UNIX_PATH_MAX];
     };

     struct os01_ucred {
         int32_t  pid;
         uint32_t uid;
         uint32_t gid;
     };

     _Static_assert(sizeof(struct sockaddr_un) == 110, "sockaddr_un size");
     _Static_assert(sizeof(struct os01_ucred) == 12, "os01_ucred size");
     ```
2. **`libc/include/sys/socket.h` 与 `kernel/include/fs/unix_socket.h`**：
   - `SOCK_NONBLOCK (0x800)` 已在 `c430fb0` 定义；补充：
     ```c
     #define SOCK_TYPE_MASK 0x0F
     #define SOCK_CLOEXEC   0x80000  /* 与 O_CLOEXEC (02000000) 一致；当前按 pipe2/dup3 契约校验为 no-op */
     #define MSG_DONTWAIT   0x40
     #define MSG_NOSIGNAL   0x4000
     #define SO_PEERCRED    17
     ```
   - `libc/include/sys/socket.h` 新增 `struct ucred { pid_t pid; uid_t uid; gid_t gid; };`（与 `struct os01_ucred` 12 字节定宽布局一致，由宿主测试 `_Static_assert` 核验）；`libc/include/sys/un.h` 已定义 `UNIX_PATH_MAX (108)` 与 `struct sockaddr_un`，保持不变。
   - `kernel/syscall/compat/table_x86_64.c` 新增 `[53] = SYS_socketpair`。
   - 保持 `test-libc-api-audit` 双架构通过（头文件自包含、双 TU 无重定义与 C++ 兼容）。

---

## 3. 内核架构与核心扩展（基于 `kernel/fs/unix_socket.c`）

### 3.1 `unix_pair_t`、`struct unix_sock` 与状态锁同步契约

复用既有 `unix_dir_t` 与 `unix_pair_t`，仅追加凭证与状态字段：

```c
#define UNIX_RING_SIZE   16384u  /* 从 4096 扩至 16 KiB/方向（test_unix_socket 引用该宏、systest fill_send 上限 64 KiB，零回归） */
#define UNIX_BACKLOG_MAX 32u
#define UNIX_MAX_BOUND   64u

typedef enum {
    UNIX_STATE_UNBOUND = 0,
    UNIX_STATE_BOUND,
    UNIX_STATE_LISTENING,
    UNIX_STATE_CONNECTED,
    UNIX_STATE_CLOSED,
} unix_state_t;

typedef struct unix_pair {
    unix_dir_t        dir[2];    /* dir[i]: endpoint i 写入、endpoint (i^1) 读取 */
    struct os01_ucred cred[2];   /* cred[i]: endpoint i 的建连快照凭证（对端取 cred[side ^ 1]） */
    int               refs;      /* 活跃端点数，初始为 2 */
} unix_pair_t;

struct unix_sock {
    spinlock_T        state_lock;               /* 保护 state/pair/side/bound_path/in_bind_table/accept_q/监听等待队列 */
    uint32_t          refcount;                 /* 原子引用计数：file_t、bind 表、accept_q、临时查找各持引用 */
    unix_state_t      state;

    /* 连接态（在 state_lock 保护下写入一次；state == UNIX_STATE_CONNECTED 后至 close 前不可变） */
    unix_pair_t      *pair;
    int               side;

    /* 绑定与监听态 */
    char              bound_path[VFS_NAME_MAX]; /* 256 字节，与 VFS_NAME_MAX 对齐 */
    bool              in_bind_table;
    struct os01_ucred owner_cred;               /* bind/listen 时记录的监听者凭证 */
    uint32_t          backlog_max;
    struct unix_sock **accept_q;                /* 存放已建连、尚未被 accept 领走的服务端 unix_sock* */
    uint32_t          aq_head;
    uint32_t          aq_tail;
    uint32_t          aq_count;
    wait_queue_t      accept_wait;              /* 阻塞的 accept() */
    list_t            accept_poll;              /* 监听态 POLLIN 订阅（经 poll_wait_file 固定 f） */
};
```

**锁序与状态快照不变量（零死锁、零数据竞争）**：
1. **全局锁序**（仅 2 级，与 `unix_dir_t.lock` 完全正交，永不嵌套）：
   ```
   g_unix_bind_lock → unix_sock.state_lock（同时锁两端时按指针地址升序：min < max；严禁 listener == client 自锁）
   ```
   任何自旋锁内禁止调用 `kmalloc`/`kfree`、`vfs_*`、`copy_*_user_ft`、`wait_queue_sleep`、`task_send_signal` 或 `unix_sock_put`。
2. **连接态强制持锁快照（消除 `dup` 并发 `connect` + `read`/`write` 竞态）**：
   - `unix_read_flags`、`unix_write_flags`、`unix_poll`、`unix_socket_shutdown`、`unix_socket_getsockopt(SO_PEERCRED)` 统一**先持 `u->state_lock` 读取并拷贝 `(state, pair, side)` 到局部变量，立即释放 `u->state_lock`**，然后再按既有单方向单锁路径获取 `unix_dir_t.lock`（`state_lock` 与 `unix_dir_t.lock` 永不同时持有）。
   - **未连接态明确错误码**：当快照 `state != UNIX_STATE_CONNECTED`（即 `UNBOUND` / `BOUND` / `LISTENING` / `CLOSED`）时，`unix_read_flags`、`unix_write_flags` 与 `unix_socket_shutdown` 一律返回 **`-ENOTCONN`**；`unix_file_close()` 按状态分派，仅对 `UNIX_STATE_CONNECTED` 态关闭 `pair` 双向通道，不对监听/未连接态调用 `unix_socket_shutdown()`。
3. **统一 `refcount` 释放**：`unix_sock_put(u)` 在原子递减归零后 `kfree(u)`，彻底修复 `master` 既有 `unix_file_close()` 泄漏 `struct unix_sock` 的缺陷。

### 3.2 路径规范化、绑定表与 `SYS_unlink` 协同

1. **统一路径规范化器 `unix_normalize_path(raw, raw_len, cwd, out[VFS_NAME_MAX])`**：
   - 校验 `addrlen > offsetof(struct sockaddr_un, sun_path)` 且 `addrlen <= sizeof(struct sockaddr_un)`、`sun_family == AF_UNIX`；取 `raw_len = strnlen(sun_path, addrlen - 2)`，`raw_len == 0` 返回 `-EINVAL`。
   - 相对路径基于 `cwd` 拼接并折叠 `.`/`..`/`//`；超 `VFS_NAME_MAX`（256）返回 `-ENAMETOOLONG`；结果为 `"/"` 时 `bind` 返回 `-EADDRINUSE`、`connect` 返回 `-ECONNREFUSED`。
2. **`bind()` 锁外 VFS 校验（严格配对 `vfs_node_put`）+ 锁内注册**：
   - 在**锁外**切分 `parent_dir` 与 `leaf_name`：
     1. 调用 `vfs_lookup_at(AT_FDCWD, parent_dir, LOOKUP_FOLLOW, &pnode)` 校验 `pnode` 存在、为非孤立（`!(pnode->flags & VFS_NODE_ORPHANED)`）的 `VFS_DIR`（否则 `-ENOENT` / `-ENOTDIR`），随即调用 `vfs_node_put(pnode)`；
     2. 调用 `vfs_lookup_at(AT_FDCWD, norm_path, LOOKUP_NOFOLLOW, &tnode)` 校验目标路径在 VFS 中不存在（若成功命中，调用 `vfs_node_put(tnode)` 并返回 `-EADDRINUSE`，防止普通文件遮蔽内存绑定表）。
   - 按锁序 `g_unix_bind_lock → u->state_lock`：复检 `u->state == UNIX_STATE_UNBOUND`（否则 `-EINVAL`）、`norm_path` 未在 `g_unix_bind_table`（否则 `-EADDRINUSE`）、有空槽（满返回 `-ENOMEM`），写入表项并 `unix_sock_get(u)`，置 `u->state = UNIX_STATE_BOUND`、`u->in_bind_table = true`、保存 `u->bound_path` 与 `u->owner_cred = { current->pid, 0, 0 }`。
3. **原子摘表协议（彻底杜绝 `close()` 与 `SYS_unlink` 双减 `refcount` UAF）**：
   - `unix_file_close()` 与 `unix_bind_unlink_path()` 共用同一锁序 `g_unix_bind_lock → u->state_lock`：
     - 仅在同时持有 `g_unix_bind_lock` 与 `u->state_lock` 且复检 `u->in_bind_table == true` 时，才清空对应槽位并置 `u->in_bind_table = false`，记下 `drop_ref = true`；
     - 释放两把锁后，**仅 `drop_ref == true` 的胜出方**执行 `unix_sock_put(u)`。
   - `kernel/syscall/sys_fs.c` 的 `SYS_unlink` 在 `vfs_unlink(path_copy, cwd)` 返回 `-ENOENT` 时回退调用 `unix_bind_unlink_path(path_copy, cwd)`（仅解除路径可见性，不关闭已存活 socket），命中返回 `0`。

### 3.3 `listen` / `connect` / `accept` / 监听者 `close` 时序

- **`listen(f, backlog)`**：
  - 钳位 `backlog` 至 `[1, UNIX_BACKLOG_MAX]`；锁外预分配 `accept_q`。
  - 锁 `u->state_lock`：仅 `UNIX_STATE_BOUND`（或已 `UNIX_STATE_LISTENING` 时更新/幂等返回 `0`）允许（否则 `-EINVAL`）；安装 `accept_q`、`owner_cred` 并迁至 `UNIX_STATE_LISTENING`（失败或幂等分支锁外释放预分配 `accept_q`）。
- **`connect(f, addr, addrlen)`**：
  1. 规范化路径为 `norm_path`；持 `g_unix_bind_lock` 查表得 `listener` 并 `unix_sock_get(listener)`，随即释放 `g_unix_bind_lock`（未找到返回 `-ENOENT`）。
  2. **自连接防护（防单锁重入死锁）**：在加双锁前检查 `if (listener == client)`，直接锁外 `unix_sock_put(listener)` 并返回 `-EINVAL`。
  3. **锁外预分配**：`unix_pair_t *p`（含 `dir[0..1]` 环形缓冲、`refs = 2`）与服务端 `struct unix_sock *srv`（`refcount = 1`、`state = UNIX_STATE_CONNECTED`、`pair = p`、`side = 1`）。
  4. 按地址升序锁定 `(listener->state_lock, client->state_lock)` 并**复检**：
     - `client->state == UNIX_STATE_CONNECTED` → `-EISCONN`；`client->state != UNIX_STATE_UNBOUND && client->state != UNIX_STATE_BOUND` → `-EINVAL`；
     - `listener->state != UNIX_STATE_LISTENING` → `-ECONNREFUSED`；
     - `listener->aq_count >= listener->backlog_max` → `-EAGAIN`；
  5. 快照凭证：`p->cred[0] = { current->pid, 0, 0 }`（客户端），`p->cred[1] = listener->owner_cred`（服务端）；将 `client->pair = p; client->side = 0; client->state = UNIX_STATE_CONNECTED;`；将 `srv` 入队 `listener->accept_q`（转移 1 ref）；唤醒 `listener->accept_wait` 与 `listener->accept_poll`。
  6. 解锁双锁，锁外 `unix_sock_put(listener)`（任何失败路径在锁外释放预分配对象与 `listener` 引用）。
- **`accept(f, addr_user, addrlen_user)`**：
  1. **入口参数预检（避免非法指针白耗队列连接）**：在阻塞/出队前，若 `addr_user != NULL` 则要求 `addrlen_user != NULL`（否则 `-EFAULT`），并先经 `copy_from_user_ft(&ulen, addrlen_user, sizeof(ulen))` 验证 `addrlen_user` 可读、`addr_user` 前 `min(ulen, sizeof(struct sockaddr_un))` 字节可写（失败直接返回 `-EFAULT`，不消费 `accept_q`）。
  2. 持 `u->state_lock` 循环检查：若 `u->state != UNIX_STATE_LISTENING` 返回 `-EINVAL`；若 `aq_count == 0`：非阻塞返回 `-EAGAIN`，阻塞进入 `accept_wait` 并在醒来后**重新检查 `u->state == UNIX_STATE_LISTENING`** 与 `signal_pending_fatal()`（`-EINTR`）。
  3. 出队 `srv` 并解锁；分配 `file_t *nf`（`type = FD_UNIX_SOCKET`、`f_ops = &unix_socket_file_ops`、`unix_sock = srv`）并通过 `fd_alloc_limit()` 安装（遵循 `RLIMIT_NOFILE`）。
  4. 若 `nf` 分配或 `fd_alloc_limit()` 失败，对 `srv` 执行 pair 双向关闭（触发客户端 `POLLHUP`/`EOF`）、递减 `pair->refs`（归零释放）并 `unix_sock_put(srv)`，返回 `-ENOMEM`/`-EMFILE`。
  5. 若调用者提供非空 `addr_user`/`addrlen_user`，写回 `struct sockaddr_un { .sun_family = AF_UNIX }`（完整长度 `offsetof(struct sockaddr_un, sun_path) = 2`，实际拷贝 `min(ulen, 2)`，写回 `*addrlen = 2`）；**若写回 `copy_to_user_ft` 失败，必须调用 `fd_close(current->files, new_fd)` 原子回滚，返回 `-EFAULT`**。
- **监听态与未连接态 `poll`**：
  - `UNIX_STATE_LISTENING`：持 `u->state_lock` 检查 `aq_count > 0` 返回 `POLLIN | POLLRDNORM`，否则经 `poll_wait_file(pt, &u->accept_poll, &u->state_lock, f)` 挂接（由 `poll_wait_file` 固定 `f`，零 UAF）。
  - `UNIX_STATE_UNBOUND` / `UNIX_STATE_BOUND` / `UNIX_STATE_CLOSED`：返回 `POLLHUP | POLLOUT | POLLWRNORM`。
- **监听者与连接态 `unix_file_close(f)`**：
  1. 执行 §3.2 原子摘表协议（按 `g_unix_bind_lock → u->state_lock` 摘除 `g_unix_bind_table` 并在锁外释放 bind 表引用）；
  2. 持 `u->state_lock` 快照 `old_state = u->state`、`old_pair = u->pair`、`old_side = u->side`，置 `u->state = UNIX_STATE_CLOSED`；若 `old_state == UNIX_STATE_LISTENING`，将 `accept_q` 中全部 `srv` 移入栈上局部数组 `pending[UNIX_BACKLOG_MAX]`，清零 `aq_count`，取走 `old_q = u->accept_q; u->accept_q = NULL;`，唤醒 `accept_wait` / `accept_poll`；
  3. 解锁 `u->state_lock`：
     - 若 `old_state == UNIX_STATE_CONNECTED && old_pair`：关闭 `old_pair` 本端双向通道（同既有 `SHUT_RDWR` 唤醒对端），递减 `old_pair->refs`（归零 `unix_pair_free(old_pair)`）；
     - 若 `old_state == UNIX_STATE_LISTENING`：`kfree(old_q)`，并对每个 `pending[i]` 关闭其 `pair` 双向通道（触发客户端 `POLLHUP`/`EOF`/`EPIPE`）、递减 `pair->refs` 并 `unix_sock_put(pending[i])`；
  4. 置 `f->unix_sock = NULL` 并调用 `unix_sock_put(u)`（修复 `master` 原有 `struct unix_sock` 泄漏）。

### 3.4 `SO_PEERCRED`、`getsockname`/`getpeername`、`setsockopt`、`MSG_DONTWAIT`/`MSG_NOSIGNAL` 与 `SIGPIPE`

- **`getsockopt(SOL_SOCKET, SO_PEERCRED)`**：仅 `FD_UNIX_SOCKET` 支持；在 `u->state_lock` 下确认 `state == UNIX_STATE_CONNECTED`（未连接返回 `-ENOTCONN`，其他 level/optname 返回 `-ENOPROTOOPT`，`*optlen < sizeof(struct os01_ucred)` 返回 `-EINVAL`），拷贝 `pair->cred[side ^ 1]` 并设 `*optlen = 12`。
- **`setsockopt`**：对 `FD_UNIX_SOCKET` 明确返回 `-ENOPROTOOPT`。
- **`getsockname` / `getpeername`**：按 POSIX 截断契约，计算完整地址长度 `full_len`（已绑定路径为 `2 + strlen(path) + 1`，受 `sizeof(struct sockaddr_un)` 上限约束；匿名/未绑定为 `2`），实际拷贝 `min(ulen, full_len)` 字节到用户态并始终写回 `*addrlen = full_len`；`getpeername` 对未连接端点返回 `-ENOTCONN`。
- **`MSG_DONTWAIT` / `MSG_NOSIGNAL` 与 `SIGPIPE` 定版策略**：
  - `unix_read_flags(f, buf, size, flags)` 与 `unix_write_flags(f, buf, size, flags)` 接受 `MSG_DONTWAIT | MSG_NOSIGNAL`（其他未知标志返回 `-EOPNOTSUPP`）；`unix_socket_file_ops.{read,write}` 透传 `flags = 0`。
  - `MSG_DONTWAIT` 等效于本次调用临时启用 `O_NONBLOCK`。
  - **明确拍板 `SIGPIPE` 行为**：`write`/`sendto` 遇到对端关闭返回 `-EPIPE` 时，若未置 `MSG_NOSIGNAL`，在**释放 `unix_dir_t.lock` 之后**调用 `task_send_signal(current->pid, SIGPIPE)`；若传入 `MSG_NOSIGNAL` 则仅返回 `-EPIPE` 不投递信号。

---

## 4. `dispatch.c` 与 `sys_socket.c` 路由调整

1. **`kernel/syscall/dispatch.c`**：
   - 将 `SYS_bind`、`SYS_listen`、`SYS_accept`、`SYS_connect`、`SYS_getsockname`、`SYS_getpeername`、`SYS_getsockopt`、`SYS_setsockopt` 从 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_NET` 迁入 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE`，统一指向 `sys_socket_dispatch`（仅 `SYS_getifaddr` 留在 `OS01_HAS_NET` 门控内）。
   - `a64_frozen`（`OS01_HAS_USERSPACE=0, OS01_HAS_NET=0`）冻结子集保持完全不变。
2. **`kernel/syscall/sys_socket.c`**：
   - `SYS_socket`：校验 `flags = type & ~SOCK_TYPE_MASK`（仅允许 `SOCK_NONBLOCK | SOCK_CLOEXEC`，否则 `-ESOCKTNOSUPPORT`）；`domain == AF_UNIX` 路由至 `do_unix_socket()`（仅支持 `SOCK_STREAM`、`protocol == 0`）；`domain == AF_INET` 在 `#if OS01_HAS_NET` 转发 `sys_net_dispatch(ctx)`（否则 `-ENETDOWN`）；其余返回 `-EAFNOSUPPORT`。
   - `SYS_socketpair`：放行 `SOCK_NONBLOCK | SOCK_CLOEXEC`（`SOCK_CLOEXEC` 校验为 no-op，其他未知位返回 `-ESOCKTNOSUPPORT`）。
   - `SYS_bind`/`listen`/`accept`/`connect`/`getsockname`/`getpeername`/`getsockopt`/`setsockopt`：先 `files_get_file(current->files, fd)`（`NULL` 返回 `-EBADF`）；`f->type == FD_UNIX_SOCKET` 路由至 `unix_socket_*()`；其他类型在 `#if OS01_HAS_NET` 转发 `sys_net_dispatch(ctx)`（否则 `-ENOTSOCK`）；返回前统一 `files_put_file(f)`。

---

## 5. 测试、既有回归同步与验收标准

### 5.1 既有测试与宿主桩的必要同步（防打红 CI）

1. **`user/systest/test_net.c`（4 处同步）**：
   - `test_socket_domain()`（`:49-52`）：原断言 `socket(AF_UNIX, SOCK_STREAM, 0) == -1/EAFNOSUPPORT` 改测未知 domain（如 `AF_INET6` / `99`）；
   - `test_unix_socketpair_errors()`（`:198-200`）：原断言 `0x80000`（现为合法 `SOCK_CLOEXEC`）返回 `ESOCKTNOSUPPORT` 改测未定义位 `0x100000`；
   - `test_unix_socketpair_errors()`（`:248-254`）：原断言 `MSG_DONTWAIT (0x40)` 返回 `EOPNOTSUPP` 改测未知标志 `0x1`（并新增正向测试覆盖 `MSG_DONTWAIT`）；
   - `test_unix_socketpair_shutdown()`（`:443-453`）：因本规格正式投递 `SIGPIPE`，在测试 `write() -> EPIPE` 前临时 `signal(SIGPIPE, SIG_IGN)` 并在收尾恢复 `SIG_DFL`，另用 `fork` 子进程专项验证默认 `SIGPIPE` 终止与 `MSG_NOSIGNAL` 免疫。
2. **`hosttests/cases/test_syscall_dispatch.c` 与 `test_compat_linux.c`**：
   - `test_syscall_dispatch.c:139-149` 将迁入 `sys_socket_dispatch` 的 8 个系统调用预期值从 `NET_DISPATCH_MARK` 更新为 `SOCKET_DISPATCH_MARK`（`SYS_getifaddr` 维持 `NET_DISPATCH_MARK`）；
   - `test_compat_linux.c` 增补 `{ 53, SYS_socketpair }` 映射断言。
3. **`hosttests/mock/fd_install_stubs.c`（供 `LINK_GROUP_unix-socket` 链接与观测）**：
   - 补充可观测的 `task_send_signal(int pid, int sig)` 桩（记录最近投递的 `pid`/`sig` 计数，供 `test_unix_socket.c` 精确断言 `SIGPIPE` 投递与 `MSG_NOSIGNAL` 抑制）；
   - 补充可配置的 `vfs_lookup_at()` 与 `vfs_node_put()` 桩（记录引用平衡，覆盖 `-ENOENT`、`-ENOTDIR`、非空 VFS 节点 `-EADDRINUSE` 与 `VFS_NODE_ORPHANED` 场景，无需将整套 `vfs.c` 拖入 `LINK_GROUP_unix-socket`）。

### 5.2 新增测试与验收门禁

- **扩展 `hosttests/cases/test_unix_socket.c`**：保留全部既有匿名 `socketpair` 用例；新增命名 `AF_UNIX`、`bind`/`listen`/`connect`/`accept`、自连接 `-EINVAL`、路径规范化与 `SYS_unlink` 原子摘表、未连接态 `-ENOTCONN`、监听者关闭排空 `accept_q`、`accept` 非法 `addrlen` 预检与写回失败回滚、`SO_PEERCRED`、`setsockopt -> -ENOPROTOOPT`、`MSG_DONTWAIT`/`MSG_NOSIGNAL`/`SIGPIPE`、`unix_sock` 零泄漏断言。
- **双架构无网卡离线 QEMU E2E（`user/test_af_unix.c` + `qemutests/af_unix_e2e.py`）**：在 `x86_64` 与 `aarch64` `-net none` 离线模式下验证命名 `/tmp/test_af_unix.sock` 多客户端连接、`SO_PEERCRED` 校验子进程 PID、`SIGKILL` 强杀触发 `POLLHUP` 与重连、监听者关闭自动释放路径重绑。
- **门禁**：双架构 `make lib test-libc-api-audit`、`check-test-catalog check-scenarios test-host`、`validate-uefi` / `BOOTAA64.EFI`（`qemu-virt`/`rpi5`/`dragon-q8b`）、双架构 `image`、`af_unix_e2e.py` 与双架构 `systest` 全绿。
