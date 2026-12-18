# I/O 多路复用 — poll / select / pselect / kqueue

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

---

## kqueue / kevent 实施总结（WB-1）

### 架构与系统调用

- **UAPI 与 `libc`**：`kernel/include/uapi/event.h` 与 `libc/include/sys/event.h` 定义 `struct kevent`（48 字节固定 ABI：`ident` / `filter` / `flags` / `fflags` / `data` / `udata`）、`EV_ADD`/`EV_DELETE`/`EV_ENABLE`/`EV_DISABLE`/`EV_ONESHOT`/`EV_CLEAR`/`EV_RECEIPT`/`EV_EOF`/`EV_ERROR` 及 `EV_SET()` 宏；双架构统一分配 `SYS_kqueue=98`、`SYS_kevent=99`。
- **支持过滤器**：
  - `EVFILT_READ` / `EVFILT_WRITE`：复用现有 `fd_poll()` 就绪语义与 `poll_table_t` 等待队列订阅，每个 knote 绑定目标 `file_desc_t *` 与 `(ident, filter)` 键，避免 `fd` 复用串扰。
  - `EVFILT_TIMER`：支持 `NOTE_SECONDS` / `NOTE_MSECONDS`（默认）/ `NOTE_USECONDS` / `NOTE_NSECONDS`（溢出/过大值饱和处理），基于 `poll_timeout_register()` / `poll_timeout_unregister()` 实现单次（`EV_ONESHOT`）与周期定时器。
  - `EVFILT_SIGNAL`：通过 `task_struct.kq_sig_interest` 记录订阅掩码；信号被进程屏蔽时投递仍可唤醒阻塞在 `kevent()` 的线程，但不会误触发 `EINTR`。
  - `EVFILT_USER`：支持 `NOTE_TRIGGER` 与 `NOTE_FFNOP`/`NOTE_FFAND`/`NOTE_FFOR`/`NOTE_FFCOPY` 用户态显式触发。

### 锁序与生命周期约束

- **锁序**：`kq->lock -> sched_lock`；`poll_timeout_lock` 仅在持锁外注册/反注册，不与 `kq->lock` 嵌套，避免与时钟中断路径形成 AB-BA 反转；`keyboard_poll()` 内部统一持 `kbd_lock` 保护环形队列状态。
- **FD 生命周期**：`FD_KQUEUE` 创建时强制设置 `FD_CLOEXEC`，`files_dup()`（`fork`）不继承 `FD_KQUEUE` 槽位；`fd_close()` 与 `fd_dup2()` 覆盖关闭时调用 `kqueue_on_fd_close()` 清除指向该槽位的所有 knote，杜绝同号 FD 复用收到旧订阅事件；禁止将 `FD_KQUEUE` 嵌套注册到另一个 `kqueue`（返回 `EINVAL`）。
- **容量与错误处理**：单队列上限 `KQUEUE_MAX_KNOTES = 256`（超限返回 `ENOMEM`）；支持 `EV_RECEIPT` 在 `eventlist` 中逐条回报变更状态。

### 首个生产消费者：`user/wm`

- `user/wm/wm_main.c` 将主循环从固定 20ms `poll()` 迁移为无界阻塞 `kevent(kq, ..., NULL)`，集中监听键盘、鼠标、监听 socket、客户端连接读写以及通过 `sigprocmask(SIG_BLOCK, ...)` 接管的 `SIGINT`/`SIGTERM`/`SIGCHLD`。
- 仅在合成器存在脏区（`WM_TIMER_FRAME`）或 PS/2 扩展前缀待超时（`WM_TIMER_PS2`）时按需挂载 `EV_ONESHOT` 定时器，实现空闲零唤醒；`wm_probe` 输出 `loop_wakes` 计数供 `qemutests/wm_e2e_test.py` 校验 `wm_idle_zero_spin`。
