# I/O 多路复用 — poll / select / pselect

> 本文档归集 poll/select/pselect 系统调用的实施总结。相关阻塞语义（pipe、tty、devfs）见各自子系统文档。

---

## select/pselect 实施总结

### 架构

```
              libc
              ┌──────────────────────────────┐
              │ select(nfds, r, w, e, tv)     │
              │ pselect(nfds, r, w, e, ts, m) │
              └──────────────────────────────┘
                       │ SYS_select=50 / SYS_pselect6=51
                       ▼
              kernel/fs/select.c
              ┌─────────────────────────────────────────┐
              │ do_select(nfds, r, w, e, tv)            │
              │   → fd_set → pollfd[nfds]               │
              │   → do_poll_core(pollfd, nfds, ms, &pt) │
              │   → revents → fd_set                    │
              │                                         │
              │ do_pselect6(nfds, r, w, e, ts, packed)  │
              │   → 解包 sigmask + swap + restore        │
              │   → 同上                                 │
              └─────────────────────────────────────────┘
                       │
                       ▼
              kernel/fs/poll.c
              ┌─────────────────────────────────────────┐
              │          do_poll_core() (共享)           │
              │ do_poll() = copy + do_poll_core + copy  │
              └─────────────────────────────────────────┘
```

- **poll_table_t 动态化**: `entries[16]` → `*entries + max_entries`，支持 select 的 1024 fd
- **do_poll_core 共享**: poll 和 select/pselect 共享轮询循环，接收内核侧 pollfd[]，不碰用户内存
- **do_select_common 去重**: select/pselect 共享 fd_set↔pollfd 转换 + 反向映射 + 写回逻辑
- **pselect6 sigmask 原子性**: goto-out 模式，所有错误路径恢复 blocked
- **fd_set 128 字节**: `kernel_fd_set { uint64_t __bits[16] }` 匹配 libc `long __fds_bits[16]`

### 文件变更

| 类别 | 文件 | 行数 | 说明 |
|------|------|------|------|
| **修改** | `kernel/include/fs/poll.h` | +24/−8 | poll_table_t 动态化 + do_poll_core 声明 |
| **修改** | `kernel/fs/poll.c` | +60/−25 | 提取 do_poll_core() + 包装器重构 |
| **新增** | `kernel/include/fs/select.h` | 73 | kernel_fd_set、sigset_t、pselect6_sigmask、原型 |
| **新增** | `kernel/fs/select.c` | 423 | do_select、do_pselect6、do_select_common、do_select_nofds |
| **修改** | `kernel/arch/x86_64/intr/trap.c` | +15 | SYS_select + SYS_pselect6 dispatch + 移除 sigset_t |
| **修改** | `kernel/include/uapi/syscall.h` | +1 | SYS_pselect6=51 |
| **新增** | hosttests 镜像 `include/fs/select.h`（P5 随影子头清理已删除） | 73 | 镜像 |
| **修改** | hosttests 镜像 `include/fs/poll.h`（P5 随影子头清理已删除） | 镜像 | 同步动态化 |
| **新增** | `libc/include/sys/select.h` | 59 | FD_ZERO/SET/CLR/ISSET + select/pselect 声明 |
| **新增** | `libc/unistd/select.c` | 52 | libc wrapper + pselect6 打包 |
| **修改** | `libc/include/sys/syscall.h` | +1 | SYS_pselect6 |
| **修改** | `user/systest.c` | +258 | 10 测试组 (20 个断言) |
| **修改** | `qemutests/run_test.py` | +3 | QEMU AHCI 驱动参数 |

**总计: 11 commits, 14 files, +1042 / −33**

### systest 结果: 126/126 passed (poll 8/8 + select 20/20)

---

## 当前语义要点

- **按请求方向注册与唤醒**：`fd_poll()` 用 `poll_requested_read()` / `poll_requested_write()` 分类器，只在「请求方向 ∧ open mode 允许 ∧ 当前不可用」时注册等待；readiness 只由 open mode 决定，不因 requested bits 创造就绪（`docs/decisions.md` #38）。
- **per-poll 超时 registry**：每个在飞 poll 挂一个 `poll_timeout_node_t`（`kernel/include/fs/poll.h`），由 `poll_timeout_tick()` 在节拍里扫描超时，避免 lost-wakeup 与并发 clobber；超时路径 cleanup 后做一次只读 `poll_scan()` 终扫（`docs/decisions.md` #39）。
- **select 只监听被请求的 fd**：`do_select_fds()` 把不在 `readfds` / `writefds` / `exceptfds` 里的描述符标成 `pfds[i].fd = -1`，`poll_scan()` 因此忽略已关闭 / `POLLHUP` 的未监听槽位——否则这些槽位会立刻报 `POLLNVAL` 唤醒 `do_poll_core()`，把调用方拖进 100% 空转；等待容量按实际被监听的 `monitored_fds` 计算。
- **select 的错误与反向映射**：`do_select_common()` 在**被监听**描述符报 `POLLNVAL` 时返回 `-EBADF` 且不改写用户 `fd_sets`；`POLLHUP` / `POLLERR` 的反向映射按请求的 `fd_set` 位门控。
- **poll 的 revents 过滤**：`filtered = (revents & requested) | (revents & (POLLHUP | POLLERR | POLLNVAL))`——`POLLHUP` / `POLLERR` / `POLLNVAL` 始终上报，其余按请求位过滤。
