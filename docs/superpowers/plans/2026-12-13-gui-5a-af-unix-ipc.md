# GUI-5a 实施计划：命名 `AF_UNIX` 流式套接字、`SO_PEERCRED` 与非阻塞标志增量扩展

- **状态**：Approved（基于 `master` `c430fb0`，已通过 Subagent Round-2 评审）
- **日期**：2026-12-13
- **对应设计规格**：[`docs/superpowers/specs/2026-12-13-gui-5a-af-unix-ipc-design.md`](../specs/2026-12-13-gui-5a-af-unix-ipc-design.md)（已 `APPROVE`）
- **目标分支**：`feat/gui-5a-af-unix-ipc`（基于 `master` `c430fb0`）
- **目标架构**：`x86_64-clang` 与 `aarch64-clang` 双架构

---

## 1. 实施策略与提交切分总览

由于 `master`（`c430fb0`）已落地匿名 `AF_UNIX` `socketpair`、`FD_UNIX_SOCKET`、`unix_pair_t`、`files_install_pair()` 与 `sys_socket.c` 骨架，GUI-5a 收敛为 **5 个精简、每步均可独立编译验证的增量提交**：

| Commit | 主题 | 主要改动范围 | 本步验证门禁 |
|---|---|---|---|
| **Commit 1** | 路线图拆分与设计/计划文档入库 | `docs/roadmap.md`、`docs/superpowers/specs/2026-12-13-gui-5a-af-unix-ipc-design.md`、`docs/superpowers/plans/2026-12-13-gui-5a-af-unix-ipc.md` | 文档链接与格式检查 |
| **Commit 2** | UAPI / `libc` 常量与 `struct ucred` / `sockaddr_un` 增量 | `kernel/include/uapi/sockaddr.h`、`kernel/include/fs/unix_socket.h`、`libc/include/sys/socket.h`、`kernel/syscall/compat/table_x86_64.c`、`hosttests/cases/test_compat_linux.c` | 双架构 `make lib test-libc-api-audit` + `test-host-case HOST_TEST_BINARIES='test_compat_linux'` |
| **Commit 3** | 扩展 `kernel/fs/unix_socket.c`：命名绑定/监听/连接/接受、`SO_PEERCRED`、`MSG_*`/`SIGPIPE` 与零泄漏修复 | `kernel/fs/unix_socket.c`、`kernel/include/fs/unix_socket.h`、`kernel/syscall/sys_fs.c`（`SYS_unlink` 回退）、`hosttests/mock/fd_install_stubs.c` | 双架构 `kernel` + `test-host-case HOST_TEST_BINARIES='test_unix_socket'` |
| **Commit 4** | 系统调用路由迁移（`dispatch.c` + `sys_socket.c`）与既有分发/宿主测试同步 | `kernel/syscall/dispatch.c`、`kernel/syscall/sys_socket.c`、`hosttests/cases/test_syscall_dispatch.c`、`hosttests/cases/test_unix_socket.c` | 双架构 `kernel` + `validate-uefi`+ 全量 `check-test-catalog check-scenarios test-host` |
| **Commit 5** | 既有 `systest` 同步与双架构无网卡离线 QEMU E2E | `user/systest/test_net.c`（4 处同步 + `SIGPIPE` 子进程用例）、`user/test_af_unix.c`、`qemutests/af_unix_e2e.py` | 双架构 `image`、`audit_user_pie.py`、双架构 `-net none` `af_unix_e2e.py` 与双架构 `systest` 全绿 |

---

## 2. 分步详细任务清单

### Commit 1：路线图拆分与设计/计划文档入库

- **文件**：
  - `docs/roadmap.md`（P3 计数 `9`、`GUI-5` 拆为 `GUI-5a`/`GUI-5b`/`GUI-5c`、P5 `AF_UNIX/socketpair` 交叉引用）
  - `docs/superpowers/specs/2026-12-13-gui-5a-af-unix-ipc-design.md`
  - `docs/superpowers/plans/2026-12-13-gui-5a-af-unix-ipc.md`

---

### Commit 2：UAPI / `libc` 常量与 `struct ucred` / `sockaddr_un` 增量

1. **`kernel/include/uapi/sockaddr.h`**（内核侧专用，仅依赖 `<stdint.h>`）：
   - 补充 `AF_UNSPEC (0)`、`UNIX_PATH_MAX (108)`、`struct sockaddr_un`（`_Static_assert(sizeof == 110)`）、`struct os01_ucred { int32_t pid; uint32_t uid; uint32_t gid; }`（`_Static_assert(sizeof == 12)`）。
2. **`kernel/include/fs/unix_socket.h` 与 `libc/include/sys/socket.h`**：
   - 同步补充 `SOCK_TYPE_MASK (0x0F)`、`SOCK_CLOEXEC (0x80000)`、`MSG_DONTWAIT (0x40)`、`MSG_NOSIGNAL (0x4000)`、`SO_PEERCRED (17)`；
   - `libc/include/sys/socket.h` 新增 `struct ucred { pid_t pid; uid_t uid; gid_t gid; };`（`libc/include/sys/un.h` 已定义 `UNIX_PATH_MAX` 与 `struct sockaddr_un`，不动）；
   - `kernel/include/fs/unix_socket.h` 将 `UNIX_RING_SIZE` 从 `4096` 扩至 `16384`（供后续 Commit 3 生效）。
3. **Linux 兼容表**：
   - `kernel/syscall/compat/table_x86_64.c` 新增 `[53] = SYS_socketpair`；
   - `hosttests/cases/test_compat_linux.c` 增补 `{ 53, SYS_socketpair }` 映射断言。
4. **验收命令**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_compat_linux'
   ```

---

### Commit 3：扩展 `kernel/fs/unix_socket.c` 核心能力、`SYS_unlink` 回退与宿主桩

1. **`kernel/include/fs/unix_socket.h` 声明新增内部接口**：
   - `int64_t do_unix_socket(int type, int protocol);`
   - `int64_t unix_socket_bind(file_t *f, const struct sockaddr_un *addr, uint32_t addrlen);`
   - `int64_t unix_socket_listen(file_t *f, int backlog);`
   - `int64_t unix_socket_accept(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len);`
   - `int64_t unix_socket_connect(file_t *f, const struct sockaddr_un *addr, uint32_t addrlen);`
   - `int64_t unix_socket_getsockname(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len);`
   - `int64_t unix_socket_getpeername(file_t *f, struct sockaddr_un *out_addr, uint32_t *out_len);`
   - `int64_t unix_socket_getsockopt(file_t *f, int level, int optname, void *optval, uint32_t *optlen);`
   - `int64_t unix_socket_setsockopt(file_t *f, int level, int optname, const void *optval, uint64_t optlen);`
   - `int64_t unix_read_flags(file_t *f, void *buf, uint64_t size, int flags);`
   - `int64_t unix_write_flags(file_t *f, const void *buf, uint64_t size, int flags);`
   - `int unix_bind_unlink_path(const char *raw_path, const char *cwd);`
   - `#ifdef OS01_HOST_TEST` 暴露活跃 `unix_sock` 计数与 `unix_bind_table_reset_for_test()`。
2. **`kernel/fs/unix_socket.c` 实现要点**（严格按 Approved 规格 §3）：
   - `unix_pair_t` 增加 `struct os01_ucred cred[2]`，`do_unix_socketpair()` 快照 `current->pid` 到 `cred[0..1]` 并将两个 `unix_sock` 初始化为 `UNIX_STATE_CONNECTED`、`refcount = 1`、`spin_init(&state_lock)`；
   - `unix_read_flags`/`unix_write_flags`/`unix_poll`/`unix_socket_shutdown`/`unix_socket_getsockopt` 统一在 `u->state_lock` 下快照 `(state, pair, side)` 后立即解锁再走单方向 `unix_dir_t.lock`；非 `CONNECTED` 态返回 `-ENOTCONN`；
   - `unix_write_flags` 对端关闭返回 `-EPIPE` 且 `!(flags & MSG_NOSIGNAL)` 时，在释放 `unix_dir_t.lock` 后调用 `task_send_signal(current->pid, SIGPIPE)`；`MSG_DONTWAIT` 等效于本次非阻塞；
   - 实现 `unix_normalize_path()`、`g_unix_bind_table[UNIX_MAX_BOUND]`（键长 `VFS_NAME_MAX`）、`bind()` 锁外 `vfs_lookup_at` + 配对 `vfs_node_put` 检查、按 `g_unix_bind_lock → u->state_lock` 的原子摘表协议；
   - 实现 `listen`、`connect`（含 `if (listener == client)` 早退 `-EINVAL` 防自锁 + 锁外预分配 `unix_pair_t` 与 `srv` + 双锁复检）、`accept`（含阻塞醒来复检 `UNIX_STATE_LISTENING` 与 `fd_alloc_limit` 失败断链）、监听态 `poll`（经 `poll_wait_file(pt, &u->accept_poll, &u->state_lock, f)`）；
   - 重写 `unix_file_close()`：原子摘表 → 按状态分派（连接态关闭 `pair`；监听态排空 `accept_q` 逐一关闭 `pending[i]` 的 `pair` 并唤醒客户端 `POLLHUP`）→ `f->unix_sock = NULL` → `unix_sock_put(u)`（修复既有 `struct unix_sock` 泄漏）；
   - 实现 `getsockname`/`getpeername`（POSIX 完整长度写回 + `min(ulen, full_len)` 截断）、`getsockopt(SOL_SOCKET, SO_PEERCRED)` 与 `setsockopt -> -ENOPROTOOPT`。
3. **`kernel/syscall/sys_fs.c`**：
   - `SYS_unlink` 在 `vfs_unlink(path_copy, cwd)` 返回 `-ENOENT` 时回退调用 `unix_bind_unlink_path(path_copy, cwd)`。
4. **`hosttests/mock/fd_install_stubs.c`**：
   - 补充可观测的 `task_send_signal(int pid, int sig)` 桩（记录 `pid`/`sig`/次数）与可配置 `vfs_lookup_at()`/`vfs_node_put()` 桩（记录引用计数平衡，覆盖 `-ENOENT`/`-ENOTDIR`/`VFS_NODE_ORPHANED`/同名节点 `-EADDRINUSE`），保证 `LINK_GROUP_unix-socket` 链接通过。
5. **验收命令**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_unix_socket'
   ```

---

### Commit 4：系统调用路由迁移与宿主单元测试扩展

1. **`kernel/syscall/dispatch.c`**：
   - 将 `SYS_bind`、`SYS_listen`、`SYS_accept`、`SYS_connect`、`SYS_getsockname`、`SYS_getpeername`、`SYS_getsockopt`、`SYS_setsockopt` 从 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_NET` 迁入 `#if !defined(OS01_SYSCALL_A64_SUBSET) || OS01_HAS_USERSPACE`，全部指向 `sys_socket_dispatch`（仅 `SYS_getifaddr` 留 `OS01_HAS_NET`）。
2. **`kernel/syscall/sys_socket.c`**：
   - `SYS_socket`：放行 `AF_UNIX`（校验 `SOCK_STREAM`、`SOCK_NONBLOCK | SOCK_CLOEXEC`、`protocol == 0`），`AF_INET` 维持原转发逻辑；
   - `SYS_socketpair`：放行 `SOCK_NONBLOCK | SOCK_CLOEXEC`（`SOCK_CLOEXEC` 校验为 no-op）；
   - `SYS_sendto`/`SYS_recvfrom`：在 `FD_UNIX_SOCKET` 上允许 `MSG_DONTWAIT | MSG_NOSIGNAL` 并调用 `unix_write_flags`/`unix_read_flags`（未知标志返回 `-EOPNOTSUPP`）；
   - `SYS_bind`/`listen`/`accept`/`connect`/`getsockname`/`getpeername`/`getsockopt`/`setsockopt`：先 `files_get_file`（`NULL -> -EBADF`），`FD_UNIX_SOCKET` 拷贝 `struct sockaddr_un` / `SO_PEERCRED` 路由至 `unix_socket_*()`（其中 `SYS_accept` 入口预检非空 `addr`/`addrlen` 且写回 `copy_to_user_ft` 失败调用 `fd_close` 原子回滚），其余类型在 `#if OS01_HAS_NET` 转发 `sys_net_dispatch`（否则 `-ENOTSOCK`），返回前统一 `files_put_file(f)`。
3. **同步 `hosttests/cases/test_syscall_dispatch.c`**：
   - 将上述 8 项在 `expected_return()` 与 `net_rows[]` 中的预期值从 `NET_DISPATCH_MARK` 更新为 `SOCKET_DISPATCH_MARK`（`SYS_getifaddr` 维持 `NET_DISPATCH_MARK`）。
4. **扩展 `hosttests/cases/test_unix_socket.c`**：
   - 保留既有匿名 `socketpair` 用例；新增命名 `AF_UNIX` 全覆盖测试：
     - `do_unix_socket` + `bind`/`listen`/`connect`/`accept` 完整收发；
     - 自连接 `-EINVAL`、路径规范化（相对路径/`..`/长 `cwd`/拒绝 `"/"`）、VFS 父目录不存在 `-ENOENT` / 非目录 `-ENOTDIR` / 同名文件 `-EADDRINUSE`、`SYS_unlink` 原子摘表与重绑；
     - 未连接态 `read`/`write`/`shutdown` 返回 `-ENOTCONN`、`setsockopt` 返回 `-ENOPROTOOPT`；
     - 监听者 `close()` 排空 `accept_q` 唤醒未 accept 客户端 `POLLHUP`；
     - `SO_PEERCRED`（`sizeof(struct ucred) == sizeof(struct os01_ucred) == 12` 静态断言 + 匿名/命名双路径 PID 校验）；
     - `MSG_DONTWAIT`、`MSG_NOSIGNAL` 抑制 `SIGPIPE` vs 默认投递 `SIGPIPE` 断言、`unix_sock` 与 `vfs_node` 引用零泄漏断言。
5. **验收命令**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel validate-uefi
   for p in qemu-virt rpi5 dragon-q8b; do
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel validate-uefi
   done
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES='test_unix_socket test_syscall_dispatch test_syscall_dispatch_subset test_itimer_dispatch_frozen test_compat_linux test_socket_net_readiness test_nofile_limits'
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4
   ```

---

### Commit 5：既有 `systest` 同步与双架构无网卡离线 QEMU E2E

1. **同步 `user/systest/test_net.c`（4 处，防打红 `MODE=systest`）**：
   - `test_socket_domain()`（`:49-52`）：改测未知 domain（`AF_INET6` / `99`）返回 `EAFNOSUPPORT`；
   - `test_unix_socketpair_errors()`（`:198-200`）：`0x80000`（现为合法 `SOCK_CLOEXEC`）改测未知位 `0x100000` 返回 `ESOCKTNOSUPPORT`，并补 `SOCK_CLOEXEC` 正向通过检查；
   - `test_unix_socketpair_errors()`（`:248-254`）：`0x40`（现为合法 `MSG_DONTWAIT`）改测未知标志 `0x1` 返回 `EOPNOTSUPP`，并补 `MSG_DONTWAIT` 正向检查；
   - `test_unix_socketpair_shutdown()`（`:443-453`）：临时 `signal(SIGPIPE, SIG_IGN)`（收尾恢复 `SIG_DFL`）以验证 `write() -> EPIPE`，并增补 `fork` 子进程验证未屏蔽 `SIGPIPE` 触发信号终止而 `send(..., MSG_NOSIGNAL)` 不终止且返回 `EPIPE`。
2. **新增双架构用户态探针 `user/test_af_unix.c`**（平铺于 `user/`，由 `user/apps.mk` + `config/rootfs.mk` + `mk/components/image.mk` 自动编入双架构 `/bin/test_af_unix`，按需在 `user/apps.mk` 做 `OS01_SYSTEST` 过滤）：
   - 单行输出 `test_af_unix: PASS`（退出 0）或 `test_af_unix: FAIL <stage>`（非零）：
     - 验证命名 `/tmp/test_af_unix.sock` `unlink` + `bind` + `listen` + `poll` 事件循环；
     - 验证 `fork` 子进程 A `connect` + 双向流校验 + `SO_PEERCRED` 核对父子 PID + `kill(pid_a, SIGKILL)` 强杀后服务端 `poll` 立即收到 `POLLHUP` 且 `send(..., MSG_NOSIGNAL)` 返回 `-1/EPIPE`；
     - 验证子进程 B 重连同一路径正常通信；
     - 验证监听 fd 关闭后路径自动释放并可立即重绑。
3. **新增双架构无网卡离线 E2E 跑手 `qemutests/af_unix_e2e.py`**（不带 `test_` 前缀，避免与 `unittest` harness 模块混淆）：
   - 支持 `--arch x86_64` 与 `--arch aarch64`，以 `-display none -serial stdio -net none` 无网卡离线启动镜像，在 shell 中执行 `/bin/test_af_unix`，按 `(\r?\n|$)` 校验独立行 `test_af_unix: PASS` 且无 `FAIL` 行（`aarch64` 传入 `-global virtio-mmio.force-legacy=false` 与 `snapshot=on`）。
4. **最终全量验收命令**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib test-libc-api-audit
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_SYSTEST=1 user image
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 user image
   python3 tools/tests/audit_user_pie.py --machine aarch64 build/aarch64-clang/artifacts/user/systest/test_af_unix.elf
   # OS01_SYSTEST=1 变体镜像无网卡离线 E2E
   python3 qemutests/af_unix_e2e.py --arch x86_64 --image build/x86_64-clang/image/systest/disk.img
   python3 qemutests/af_unix_e2e.py --arch aarch64 --image build/aarch64-clang/image/systest/disk.img \
     --firmware build/aarch64-clang/firmware/QEMU_EFI.fd
   # 既有双架构 systest 回归
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_SYSTEST=1 test-qemu SUITE=systest
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=systest
   ```
