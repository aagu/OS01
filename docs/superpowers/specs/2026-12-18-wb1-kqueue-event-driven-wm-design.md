# WB-1 设计规范：BSD `kqueue`/`kevent` 持久事件队列与事件驱动 `user/wm` 合成器

**日期**：2026-12-18  
**修订版**：v2（已通过架构与代码级评审 `APPROVE`）  
**分支**：`feat/wb1-kqueue-event-driven-wm`  
**适用架构**：`x86_64-clang` 与 `aarch64-clang`（双架构一致）  
**关联路线图**：`WB-1`（事件驱动合成器与唤醒原语，消除 `user/wm` 20ms 轮询）+「其他 OS 设计借鉴」P5（BSD 风格持久事件队列）  
**关联模块**：`kernel/Makefile`、`kernel/fs/{kqueue.c,file.c,poll.c,procfs.c}`、`kernel/driver/keyboard.c`、`kernel/sched/core.c`、`kernel/syscall/{dispatch.c,sys_fs.c,sys_socket.c}`、`kernel/include/{uapi/syscall.h,uapi/event.h,fs/file.h,fs/poll.h,fs/kqueue.h,sched/task.h}`、`hosttests/include/fs/poll.h`、`libc/{include/sys/event.h,include/sys/syscall.h,unistd/kqueue.c}`、`scripts/audit_libc_api.py`、`user/wm/{wm_main.c,wm_server.h,wm_server.c}`、`hosttests/`、`user/systest/`、`qemutests/{wm_e2e_test.py,terminal_wm_e2e.py}`

---

## 1. 背景与目标

### 1.1 现状问题

1. **`user/wm` 存在固定 50Hz 空转轮询**：`user/wm/wm_main.c:349` 在每次主循环构造 `struct pollfd[]` 并以硬编码 `poll_timeout = 20`（20ms）调用 `poll()`。即使桌面完全静止、无任何输入或客户端提交，`user/wm` 仍每秒被唤醒 50 次，既浪费 CPU 与实机（RPi 5 / Dragon Q8B）功耗，又掩盖了潜在的信号与定时器唤醒缺失。
2. **缺少无竞态的信号与多源定时唤醒原语**：
   - `wm_main.c` 依赖异步 `SIGINT`/`SIGTERM` handler 置位 `g_stop`，若信号在检查 `while (!g_stop)` 之后、进入 `poll(..., -1)` 之前到达并执行完毕，`poll(..., -1)` 会永久阻塞（经典 signal-before-poll 竞态）。
   - `wm_main.c` 在循环末尾调用 `waitpid(-1, NULL, WNOHANG)` 回收 `--exec` 子进程；因 `SIGCHLD` 默认忽略，`poll(..., -1)` 不会被 `SIGCHLD` 唤醒，子进程会持续滞留为僵尸直至下一次键鼠事件。
   - `wm_main.c` 需要两类条件定时器（16ms 帧节流 `render_pending` 与 PS/2 `E0`/`E1` 前缀超时 `gui_ps2_expire`），但空闲时两者均未激活，不应产生周期性唤醒。
3. **缺少持久事件订阅机制**：路线图「其他 OS 设计借鉴」P5 规划在现有 `poll` 就绪判定底座上引入 BSD 风格 `kqueue`/`kevent`，统一处理 FD 就绪与单调时钟定时器，并保证关闭 FD 后复用同一编号不会收到旧订阅通知。

### 1.2 设计目标

- **目标 A（内核持久事件队列）**：实现双架构一致的 `SYS_kqueue`（98）与 `SYS_kevent`（99）系统调用及 `FD_KQUEUE` 内核对象，复用现有 `fd_poll()` / `poll_wait_file()` / `poll_timeout_tick()` SMP 安全底座，首版支持 5 类过滤器：
  - `EVFILT_READ` / `EVFILT_WRITE`（覆盖所有可 `poll` FD：管道、`AF_UNIX`、`/dev/keyboard`、`/dev/mouse`、PTY、TTY、网络 socket）
  - `EVFILT_TIMER`（基于 `arch_clocksource_read_ns()` 的单调时钟，支持周期与 `EV_ONESHOT`）
  - `EVFILT_SIGNAL`（基于任务 pending 信号位图，配合 `sigprocmask(SIG_BLOCK, ...)` 无竞态接收 `SIGINT`/`SIGTERM`/`SIGCHLD`）
  - `EVFILT_USER`（`NOTE_TRIGGER` 跨线程/进程内零额外 FD 唤醒原语）
- **目标 B（FD 生命周期强保证）**：在 `fd_close()` / `fd_dup2()` 覆写路径引入原子快速路径守卫的 `kqueue_notify_fd_close()`，确保关闭 FD 并复用同一编号后，新 FD 绝不会收到旧订阅通知；`fork()` 不继承 `FD_KQUEUE`；`SCM_RIGHTS` 在 `kernel/syscall/sys_socket.c:301` 拒绝传递 `FD_KQUEUE`（`-EOPNOTSUPP`）。
- **目标 C（事件驱动 `user/wm`）**：将 `user/wm/wm_main.c` 主循环迁移到 `kqueue`/`kevent`，彻底移除硬编码 `poll_timeout = 20`；空闲时以 `timeout = NULL` 无限阻塞，实现空闲零唤醒；同时修复 `kernel/driver/keyboard.c::keyboard_poll_dev()` 缺少 `kbd_poll_lock` 的潜在竞态。
- **目标 D（可量化验证）**：
  - 新增 `hosttests` 单元测试覆盖 `kqueue` 增删改、FD 关闭防复用污染、定时/用户/信号过滤器与并发边界；
  - 新增双架构 `systest` 用例（覆盖先写后订阅、先订阅后写、定时器到期、删除订阅、关闭管道复用 FD 编号、`EVFILT_SIGNAL`、`EVFILT_USER`）；
  - `SUITE=wm` 与 `SUITE=terminal-wm`（双架构 SMP=1/2）全绿，并在 `wm` E2E 中量化验证空闲窗口期零空转。

### 1.3 非目标（明确边界）

- 本期不实现 Linux `epoll` / `eventfd` / `signalfd` / `timerfd` 系统调用（`kqueue` 已以更小 ABI 面覆盖 FD + 定时 + 信号 + 用户唤醒全部需求）。
- 本期不实现 `EVFILT_VNODE` / `EVFILT_PROC` / `EVFILT_AIO` 与 `kqueue` 嵌套监听另一个 `kqueue`（试图将 `FD_KQUEUE` 注册为 `EVFILT_READ`/`EVFILT_WRITE` 目标返回 `-EOPNOTSUPP`，避免锁环与引用环）。
- 本期不改变 `poll()` / `select()` / `ppoll()` / `pselect6()` 现有 ABI 与行为。

---

## 2. 系统调用与 UAPI 契约

### 2.1 系统调用号与分发守卫

| 系统调用 | 原生号 (`kernel/include/uapi/syscall.h` & `libc/include/sys/syscall.h`) | Linux x86_64 兼容号 | 分发函数 | `dispatch.c` 守卫条件 |
| :--- | :--- | :--- | :--- | :--- |
| `SYS_kqueue` | `98` | 无（BSD/OS01 原生） | `sys_fs_dispatch` | `!defined(OS01_SYSCALL_A64_SUBSET) \|\| OS01_HAS_VFS` |
| `SYS_kevent` | `99` | 无（BSD/OS01 原生） | `sys_fs_dispatch` | `!defined(OS01_SYSCALL_A64_SUBSET) \|\| OS01_HAS_VFS` |

- `kernel/syscall/dispatch.c` 中 `syscall_table` 大小扩展为 `SYS_kevent + 1`（`100`）。
- `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES`（约 217 行）在 `fs/poll.c fs/select.c fs/unix_socket.c` 旁加入 `fs/kqueue.c`，确保 `aarch64-clang` 同步编译链接。
- `libc/include/sys/syscall.h` 同步添加 `SYS_kqueue`（98）、`SYS_kevent`（99）及其 `_Static_assert`。
- 原生调用签名：
  - `int kqueue(void);` → `syscall(SYS_kqueue, 0, 0, 0)`
  - `int kevent(int kq, const struct kevent *changelist, int nchanges, struct kevent *eventlist, int nevents, const struct timespec *timeout);` → 6 参数系统调用 `syscall6(SYS_kevent, ...)`，双架构寄存器映射与现有 `mmap`/`pselect6` 一致（x86_64: `rdi,rsi,rdx,r10,r8,r9`；aarch64: `x0..x5`）。

### 2.2 UAPI 结构体与常量（`kernel/include/uapi/event.h` 与 `libc/include/sys/event.h`）

内核与 `libc` 保持二进制完全一致的 LP64 布局（不引入显式 `_pad` 成员）：

```c
#define EVFILT_READ     (-1)
#define EVFILT_WRITE    (-2)
#define EVFILT_SIGNAL   (-6)
#define EVFILT_TIMER    (-7)
#define EVFILT_USER     (-10)

/* kevent.flags */
#define EV_ADD          0x0001u
#define EV_DELETE       0x0002u
#define EV_ENABLE       0x0004u
#define EV_DISABLE      0x0008u
#define EV_ONESHOT      0x0010u
#define EV_CLEAR        0x0020u
#define EV_RECEIPT      0x0040u
#define EV_ERROR        0x4000u
#define EV_EOF          0x8000u

/* EVFILT_TIMER fflags */
#define NOTE_SECONDS    0x00000001u
#define NOTE_USECONDS   0x00000002u
#define NOTE_NSECONDS   0x00000004u

/* EVFILT_USER fflags */
#define NOTE_TRIGGER    0x01000000u

struct kevent {
    uintptr_t ident;
    int16_t   filter;
    uint16_t  flags;
    uint32_t  fflags;
    int64_t   data;
    void     *udata;
};

#define EV_SET(kevp, a, b, c, d, e, f) do { \
    struct kevent *__kevp = (kevp);         \
    __kevp->ident  = (a);                   \
    __kevp->filter = (b);                   \
    __kevp->flags  = (c);                   \
    __kevp->fflags = (d);                   \
    __kevp->data   = (e);                   \
    __kevp->udata  = (f);                   \
} while (0)
```

- 编译期静态断言（双架构 LP64）：
  - `_Static_assert(sizeof(struct kevent) == 32, "struct kevent size must be 32");`
  - `_Static_assert(offsetof(struct kevent, filter) == 8, ...);`
  - `_Static_assert(offsetof(struct kevent, flags) == 10, ...);`
  - `_Static_assert(offsetof(struct kevent, fflags) == 12, ...);`
  - `_Static_assert(offsetof(struct kevent, data) == 16, ...);`
  - `_Static_assert(offsetof(struct kevent, udata) == 24, ...);`
- `libc/include/sys/event.h` 包含 `<stddef.h>`、`<stdint.h>`、`<time.h>`，声明 `kqueue()` 与 `kevent()`，并在 `scripts/audit_libc_api.py` 注册 `"sys/event.h": ["kqueue", "kevent"]`。

---

## 3. 内核架构设计

### 3.1 数据结构与文件类型

1. **`kernel/include/fs/file.h`**：
   - `enum file_type` 新增 `FD_KQUEUE`。
   - `struct file` 新增 `struct kqueue *kqueue;`（在 `file_free()` 末尾清零毒化）。
   - `struct files_struct` 新增：
     ```c
     spinlock_T   kqueue_lock;    // 保护 kqueue_list
     list_t       kqueue_list;    // 属于本 files_t 的活跃 kqueue_t 链表
     uint32_t     kqueue_count;   // 原子计数：无 kqueue 时 fd_close 零锁开销
     ```
     在 `files_alloc()` 与 `files_dup()` 中初始化 `spin_init(&fs->kqueue_lock); list_init(&fs->kqueue_list); fs->kqueue_count = 0;`。
2. **`kernel/include/fs/poll.h` 与 `hosttests/include/fs/poll.h`**：
   - 将 `kernel/fs/poll.c` 中原本 `static` 的 `poll_tmo_register(poll_table_t *pt, uint64_t deadline)` 与 `poll_tmo_unregister(poll_table_t *pt)` 导出为非 `static` 函数，并在 `kernel/include/fs/poll.h`（及 `hosttests/include/fs/poll.h`）声明，供 `kernel/fs/kqueue.c` 复用现有 per-poll 超时注册表与 `poll_timeout_tick()`。
3. **`kernel/include/sched/task.h`**：
   - `task_t` 新增 `uint64_t kq_sig_interest;`（原子读写的信号位图，表示当前任务正在 `kevent()` 睡眠中订阅的 `EVFILT_SIGNAL` 集合；`fork`/初始化时清零）。
4. **`kernel/include/fs/kqueue.h` 与 `kernel/fs/kqueue.c`**：
   - 上限常量：`KQUEUE_MAX_KNOTES = 256`（单 `kqueue` 最大注册数，超限返回 `ENOMEM`）；`KEVENT_MAX_BATCH = 256`（`nchanges < 0 || nevents < 0 || nchanges > KEVENT_MAX_BATCH` 返回 `-EINVAL`；`nevents > KEVENT_MAX_BATCH` 截断为 `KEVENT_MAX_BATCH`）。
   - `struct knote`：
     ```c
     typedef struct knote {
         list_t    node;          // 挂在 kqueue_t.knotes
         uintptr_t ident;         // fd / timer_id / signum / user_id
         int16_t   filter;        // EVFILT_*
         uint16_t  flags;         // 持久标志位：EV_ONESHOT / EV_CLEAR
         uint32_t  fflags;        // NOTE_*
         int64_t   data;          // 原始配置值（定时器周期等）
         void     *udata;
         bool      enabled;       // true=启用, false=EV_DISABLE
         /* EVFILT_READ / EVFILT_WRITE 专用 */
         file_t   *file;          // 持有 1 个引用计数，绑定注册时的底层 file_t 身份
         /* EVFILT_TIMER 专用 */
         uint64_t  period_ns;     // 单调周期（ns）
         uint64_t  deadline_ns;   // 下次到期的 arch_clocksource_read_ns() 绝对时间戳（饱和到 UINT64_MAX）
         /* EVFILT_USER 专用 */
         bool      user_triggered;
         /* EV_CLEAR 边沿检测（对 FD 过滤器） */
         bool      last_ready;
     } knote_t;
     ```
   - `struct kqueue`：
     ```c
     typedef struct kqueue_waiter {
         list_t        node;
         wait_queue_t *wq;        // 指向正在睡眠的 kevent() 栈上 pt.wq
     } kqueue_waiter_t;

     typedef struct kqueue {
         spinlock_T lock;
         files_t   *owner_files;  // 所属进程文件表（files_free 两遍释放保证存活）
         list_t     owner_node;   // 挂在 owner_files->kqueue_list
         list_t     knotes;       // knote_t 链表
         uint32_t   knote_count;
         uint64_t   generation;   // 每次结构/状态变更（增删改、trigger、fd_close）单调自增
         list_t     waiters;      // kqueue_waiter_t 链表
         bool       closing;      // 正在关闭，阻止新挂入
     } kqueue_t;
     ```
   - `file_ops_t kqueue_fops`：
     - `read` / `write` 返回 `-EINVAL`，`ioctl` 返回 `-ENOTTY`
     - `poll` 返回 `POLLNVAL`（v1 不支持 `poll(kq)` 或嵌套 `kqueue`）
     - `close` 绑定 `kqueue_file_close()`。
   - **辅助 FD 路径适配**：
     - `kernel/syscall/sys_fs.c` `fstat()`（约 747 行）：为 `FD_KQUEUE` 填充 `st_mode = S_IFCHR | 0600`、`st_nlink = 1`、`st_size = 0`，避免返回 `-ENOENT`。
     - `kernel/fs/procfs.c`（约 72 行）：为 `FD_KQUEUE` 输出 `"anon_inode:[kqueue]"`。

### 3.2 锁序契约（严格无环，遵循 ARCH6）

所有路径严格遵守以下锁序：
```
files_t.kqueue_lock  →  kqueue_t.lock  →  wait_queue_t.lock
```
**铁律**：
1. 持有 `files_t.kqueue_lock` 或 `kqueue_t.lock` 时，**严禁**获取 `files_t.lock`、调用 `file_put()`、调用 `fd_poll()`、调用阻塞分配或调用 `schedule()`。
2. 所有需要释放的 `file_t *` 与 `knote_t *` 先在锁内摘除并移入局部 `detach_list`，**在释放全部自旋锁之后**统一执行 `file_put()` 与 `kfree()`。
3. `files_get_file(fs, fd)`（内部获取 `fs->lock`）必须在获取 `kq->lock` **之前**或**释放 `kq->lock` 之后**调用。
4. `sched_notify_wait_parent_locked()`（持有 `task_list_lock`）只对 `parent->kq_sig_interest` 做无锁 `__atomic_load_n(..., __ATOMIC_ACQUIRE)`，绝不获取任何 `kqueue` 或 `files` 锁。

### 3.3 生命周期与 FD 复用防污染

1. **创建（`SYS_kqueue`）**：
   - 分配 `kqueue_t` 与 `file_t`（`type = FD_KQUEUE`, `f_ops = &kqueue_fops`, `flags = O_RDWR | O_CLOEXEC`）。
   - 使用 `fd_alloc_limit()` 安装到 `current->files`，默认设置 `FD_CLOEXEC`。
   - 成功后在 `fs->kqueue_lock` 下把 `kq->owner_node` 链入 `fs->kqueue_list`，并 `__atomic_fetch_add(&fs->kqueue_count, 1, __ATOMIC_RELEASE)`。
2. **关闭 `kqueue`（`kqueue_file_close()` 锁序）**：
   - 按严格锁序执行：取 `fs = kq->owner_files` → 持 `fs->kqueue_lock` 从 `fs->kqueue_list` 摘除 `kq->owner_node` 并 `__atomic_fetch_sub(&fs->kqueue_count, 1, __ATOMIC_RELEASE)` → 持 `kq->lock` 置 `kq->closing = true`、自增 `kq->generation`、唤醒全部 `kq->waiters`、将全部 `knote` 移入局部 `detach_list` → 先释放 `kq->lock` 再释放 `fs->kqueue_lock` → 锁外逐个 `file_put(kn->file)` + `kfree(kn)` → `kfree(kq)`。
   - 因 `kqueue_file_close()` 仅在 `file_t.refcount` 归零后触发（所有正在执行的 `kevent()` 均持有 `kq` 的 `file_t` 引用），且摘除 `owner_node` 在 `fs->kqueue_lock` 下与 `kqueue_notify_fd_close()` 互斥，完全杜绝并发 UAF。
3. **FD 关闭 / `dup2` 覆写（`kqueue_notify_fd_close(files_t *fs, int fd, file_t *f)`）**：
   - 在 `kernel/fs/file.c::fd_close()` 与 `fd_dup2()`（当 `old_target != NULL` 时），紧邻 `flock_release_file(fs, f)` 之后、`file_put(f)` 之前调用 `kqueue_notify_fd_close(fs, fd, f)`。
   - 快速路径：`if (__atomic_load_n(&fs->kqueue_count, __ATOMIC_ACQUIRE) == 0) return;`（无 `kqueue` 进程零锁开销）。
   - 慢速路径：持 `fs->kqueue_lock` 遍历 `fs->kqueue_list`，对每个 `kq` 持 `kq->lock` 摘除所有满足 `(kn->filter == EVFILT_READ || kn->filter == EVFILT_WRITE) && kn->ident == (uintptr_t)fd && kn->file == f` 的 `knote` 并移入局部 `detach_list`；若有摘除则自增 `kq->generation` 并唤醒 `kq->waiters`；释放全部锁后统一 `file_put(kn->file)` + `kfree(kn)`。
   - **关闭 `EV_ADD` 与并发 `fd_close()` 的 TOCTOU 窗口（强制后验回滚）**：
     1. 锁外调用 `f = files_get_file(fs, fd)`（不存在则报 `EBADF`，`f->type == FD_KQUEUE` 报 `EOPNOTSUPP`）。
     2. 持 `kq->lock` 插入/更新 knote（持有 `f` 的引用），自增 `kq->generation` 并唤醒 `kq->waiters`，释放 `kq->lock`。
     3. **锁外立即后验**：`file_t *cur = files_get_file(fs, fd); files_put_file(cur);`（不持 `kq->lock`，严格遵守锁序）。若 `cur != f`（说明在步骤 1–2 期间 `fd` 已被并发关闭或覆写），则重新获取 `kq->lock`，若该 `(fd, f)` knote 仍在链表中则摘除并自增 `kq->generation`，解锁后 `file_put(f)` + `kfree(kn)`，并向本次 `changelist` 项回报 `EBADF`。
4. **`fork()`（`files_dup()`）**：
   - `files_dup()` 复制 `fs->fd[i]` 时跳过 `fs->fd[i]->type == FD_KQUEUE`，子进程不继承父进程的 `kqueue` fd（遵循 BSD `kqueue(2)`）。
5. **进程退出（`files_free()`）**：
   - `files_free(fs)` 改为两遍释放：第一遍先释放所有 `fs->fd[i]->type == FD_KQUEUE` 的槽位（保证每个 `kq` 在 `fs` 释放前安全从 `fs->kqueue_list` 摘除并释放 `knote->file`），第二遍释放其余槽位。
6. **`SCM_RIGHTS`**：
   - 在 `kernel/syscall/sys_socket.c:301`（`sys_sendmsg` 校验 `rf->type == FD_UNIX_SOCKET` 处）同步拒绝 `rf->type == FD_KQUEUE`（返回 `-EOPNOTSUPP`）。

### 3.4 过滤器语义细则

#### A. `changelist` 处理与错误回报（BSD 语义）
- 按顺序处理 `changelist[0..nchanges-1]`：
  - 若同时设置 `EV_ADD | EV_DELETE`，报 `EINVAL`。
  - 若 `nevents > 0` 且当前修改项出错（如 `EV_DELETE` 不存在报 `ENOENT`、`EV_ADD` 无效 fd 报 `EBADF`、非法 filter 报 `EINVAL`、`FD_KQUEUE` 嵌套报 `EOPNOTSUPP`、达到 `KQUEUE_MAX_KNOTES` 报 `ENOMEM`）：
    - 若输出数组仍有空位（`n_out < nevents`），写入 `{ ident, filter, flags = EV_ERROR, data = err_errno, udata }`（正数 errno）并继续处理后续 `changelist` 项；
    - 若输出数组已满（`n_out == nevents`），停止处理后续项并返回已收集的 `n_out`（若 `nevents == 0`，则直接返回 `-err_errno`）。
  - 若带 `EV_RECEIPT` 且修改成功且 `n_out < nevents`，写入 `{ ident, filter, flags = EV_ERROR, data = 0, udata }`。
- `EV_ADD` 幂等更新：若 `(ident, filter)` 已存在，原地更新 `flags`（`EV_ONESHOT`/`EV_CLEAR`）、`fflags`、`data`、`udata` 与 `enabled`（默认启用，除非显式带 `EV_DISABLE`）；对 `EVFILT_TIMER` 重置 `period_ns` 与 `deadline_ns`；对 `EVFILT_READ`/`EVFILT_WRITE` 若 `file` 变更则替换并锁外释放旧 `file`。
- 无 `EV_ADD` 也无 `EV_DELETE` 时，支持对已有 knote 执行 `EV_ENABLE` / `EV_DISABLE` 或 `EVFILT_USER` 的 `flags == 0, fflags & NOTE_TRIGGER`（若目标 knote 不存在则返回 `ENOENT`）。

#### B. `EVFILT_READ` / `EVFILT_WRITE`
- `EVFILT_READ` 映射 `requested = POLLIN | POLLRDNORM`；`EVFILT_WRITE` 映射 `requested = POLLOUT | POLLWRNORM`。
- 就绪判定：调用 `fd_poll(f, requested, pt)`：
  - `EVFILT_READ` 就绪条件：`(revents & (POLLIN | POLLRDNORM | POLLHUP | POLLERR)) != 0`；
  - `EVFILT_WRITE` 就绪条件：`(revents & (POLLOUT | POLLWRNORM | POLLHUP | POLLERR)) != 0`；
  - 当 `(revents & (POLLHUP | POLLERR)) != 0` 时，在输出 `kevent.flags` 置 `EV_EOF`（兼容 `unix_poll()` 仅返回 `POLLERR` 而无 `POLLHUP` 的场景）。
- 触发模式：
  - 默认水平触发；
  - `EV_CLEAR`（边沿触发）：仅当 `!last_ready && ready` 时回报，且**仅在真正写入 `eventlist` 时**将 `kn->last_ready` 置 `true`；当 Scan 1 观测到 `ready == false` 时，在进入睡眠（或返回）前于 `kq->lock` 下将 `kn->last_ready = false` 写回（不自增 `kq->generation`），确保下次由非就绪转为就绪的上升沿不会被吞掉；
  - `EV_ONESHOT`：真正写入 `eventlist` 后自动删除该 knote。

#### C. `EVFILT_TIMER`
- 单位换算：
  - `fflags == 0`：毫秒（`scale = 1,000,000ULL`）
  - `NOTE_SECONDS`：`scale = 1,000,000,000ULL`
  - `NOTE_USECONDS`：`scale = 1,000ULL`
  - `NOTE_NSECONDS`：`scale = 1ULL`
  - 若 `data < 0`、存在未知/多个互斥单位位、或 `(uint64_t)data > UINT64_MAX / scale`，报 `EINVAL`。
- 饱和截止时间：定义 `sat_add_u64(uint64_t a, uint64_t b)`，若 `b > UINT64_MAX - a` 则饱和为 `UINT64_MAX`，防止 `now_ns + period_ns` 无符号回绕导致伪立即到期。
- 到期判定：`now_ns = arch_clocksource_read_ns()`，若 `now_ns >= kn->deadline_ns`：
  - `EV_ONESHOT`：输出 `data = 1`，提交时删除 knote；
  - 周期模式：`period = (kn->period_ns < 1000000ULL) ? 1000000ULL : kn->period_ns`（保底 1ms 防 `data = 0` 活锁），`expirations = 1 + (now_ns - kn->deadline_ns) / period`，推进 `kn->deadline_ns = sat_add_u64(kn->deadline_ns, expirations * period)`，输出 `data = (int64_t)expirations`。
- 唤醒机制：仅当存在已启用 `EVFILT_TIMER` 或有限用户 `timeout` 时，取两者最小值作为 `effective_deadline` 注册 `poll_tmo_register(&pt, effective_deadline)`。**无活跃定时器且 `timeout == NULL` 时不注册任何超时节点，实现绝对零节拍唤醒。**

#### D. `EVFILT_SIGNAL`
- 合法性校验：`ident == 0 || ident >= NSIG || ident == SIGKILL || ident == SIGSTOP` 返回 `EINVAL`。
- **阻塞前置要求**：因内核在中断返回路径会调用 `signal_clear_ignored()`（`kernel/arch/x86_64/intr/trap.c:929`、`kernel/arch/aarch64/intr/signal.c:35`）静默清除未阻塞的默认忽略信号（如 `SIGCHLD`）或 `SIG_IGN` 信号，调用方**必须**先通过 `sigprocmask(SIG_BLOCK, ...)` 阻塞目标信号再由 `EVFILT_SIGNAL` 消费，才能保证 `SIGCHLD` 等信号不丢失。
- 就绪与消费：检查 `(__atomic_load_n(&current->signal, __ATOMIC_ACQUIRE) & (1ULL << sig)) != 0`；写入 `eventlist` 时以 `__atomic_fetch_and(&current->signal, ~(1ULL << sig), __ATOMIC_ACQ_REL)` 消费该位并输出 `data = 1`（若 `EV_ONESHOT` 同步删除 knote）。
- 唤醒与 `-EINTR` 协作：
  - 睡眠前将已启用 `EVFILT_SIGNAL` 位图 `kq_sig_mask` 原子写入 `current->kq_sig_interest`，醒来后清零。
  - `kernel/sched/core.c::sched_notify_wait_parent_locked()`（384–390 行）中，将 `kq_sig_interest` 唤醒判定放在 `!(parent->blocked & (1ULL << (SIGCHLD - 1)))` **外侧**。
  - `kevent()` 的外部信号中断判定使用 `(__atomic_load_n(&current->signal, __ATOMIC_ACQUIRE) & (signal_abort_mask(current) & ~kq_sig_mask)) != 0`，绝不把已由 `EVFILT_SIGNAL` 接管的信号误判为 `-EINTR`（若同时存在就绪事件，仍遵循 POSIX data-wins 优先返回事件）。

#### E. `EVFILT_USER`
- `EV_ADD` 注册用户自定义事件（`ident` 为任意 `uintptr_t`）；支持在 `EV_ADD` 同次调用或后续 `flags == 0` 调用中传入 `fflags & NOTE_TRIGGER`，在 `kq->lock` 下置 `kn->user_triggered = true`、自增 `kq->generation` 并唤醒 `kq->waiters`。
- 写入 `eventlist` 时若带 `EV_CLEAR` 或 `EV_ONESHOT`，清除 `user_triggered`（`EV_ONESHOT` 同时删除 knote）。

### 3.5 `kevent()` 等待握手（零丢唤醒、零快照 UAF）

1. 应用 `changelist` 并收集 `EV_ERROR`/`EV_RECEIPT`；若 `n_out > 0` 且 `nevents > 0` 直接拷贝返回；若 `nevents == 0` 直接返回 `0`。
2. 校验用户 `timeout`（`NULL` → 无限；`tv_sec < 0 || tv_nsec < 0 || tv_nsec >= 1000000000L` → `-EINVAL`；`{0,0}` → 非阻塞；正数 → `user_deadline_ns = sat_add_u64(now_ns, timeout_ns)`）。
3. 进入等待循环：
   - **Step 1 — 值快照（无原始 `knote_t *` 指针）**：持 `kq->lock` 读取 `snap_gen = kq->generation`，将所有已启用 knote 的值字段拷贝到临时数组 `snap[]`（对 FD knote 执行 `file_get(kn->file)`），统计 `fd_count`、`earliest_timer_ns` 与 `kq_sig_mask`，释放 `kq->lock`。
   - **Step 2 — 准备 `poll_table_t`**：按 `need_slots = POLL_WAIT_SLOTS_PER_FD * max(1, fd_count)` 分配/扩容 `poll_table_t`（失败则释放快照返回 `-ENOMEM`），调用 `poll_table_init(&pt)`。
   - **Step 3 — Scan 1**：扫描 `snap[]`，FD knote 调用 `fd_poll(snap[i].file, req, &pt)`；任意条目就绪即置 `pt.triggered = true`；检查 `pt.error != 0`；写回 `EV_CLEAR` 的 `last_ready = false`（**不自增 `kq->generation`**）；若就绪或非阻塞则按 `(ident, filter)` 重查找提交变更、释放 `pt` 与快照 `file_put` 并返回。
   - **Step 4 — ARM（严格先 arm 再查 generation 挂 waiters）**：
     1. `__atomic_store_n(&current->kq_sig_interest, kq_sig_mask, __ATOMIC_RELEASE);`
     2. 仅在存在有限 `effective_deadline` 时调用 `poll_tmo_register(&pt, effective_deadline)`。
     3. **`wait_queue_arm(&pt.wq);`**（必须在挂入 `kq->waiters` 之前，关闭空队列丢唤醒窗口）。
     4. 持 `kq->lock` 检查 `kq->closing || kq->generation != snap_gen`：若已变更则立即清理并回到 Step 1 重新快照（若 `kq->closing` 返回 `0`）；否则将局部 `kqueue_waiter_t` 链入 `kq->waiters` 并解锁。
   - **Step 5 — Scan 2（`pt = NULL` 只读复查）**：复查 FD 就绪、定时器、信号、外部中断信号与 `user_deadline_ns`；任一触发即 disarm 并返回。
   - **Step 6 — Sleep & Disarm**：`schedule(); arch_local_irq_enable();` → 摘除 `kqueue_waiter_t`、清 `kq_sig_interest`、`poll_tmo_unregister`、`poll_table_cleanup`、`wait_queue_disarm_wq`、释放快照 `file_put` → 回到 Step 1。
4. 所有退出路径统一保证 `poll_table_destroy(&pt)` 与快照 `file_put` 无泄漏。

### 3.6 附带修复：`keyboard_poll_dev` 锁保护

`kernel/driver/keyboard.c::keyboard_poll_dev()`（380–391 行）修正为在 `spin_lock_irqsave(&kbd_poll_lock)` 保护下检查 `ring_empty()` 并注册 `poll_wait()`。

---

## 4. `user/wm` 事件驱动改造设计

### 4.1 彻底消除 20ms 轮询

改造 `user/wm/wm_main.c` 与 `user/wm/wm_server.h`：
1. **信号接管与 `--exec` 子进程掩码还原**：启动阶段在 `fork()` 前调用 `sigprocmask(SIG_BLOCK, ...)` 阻塞 `SIGINT`、`SIGTERM`、`SIGCHLD`；在 `--exec` 的 `if (pid == 0)` 分支中于 `execl()` 前显式还原 `sigprocmask(SIG_SETMASK, &empty_set, NULL)` 与 `signal(SIGPIPE, SIG_DFL)`。
2. **创建并注册持久化 `kqueue`**：固定注册 `srv.listen_fd`、`kbd_fd`、`mouse_fd`（若 `>= 0`）与 `SIGINT`/`SIGTERM`/`SIGCHLD`；在 `wm_client_conn_t` 内新增 `bool kq_registered;` 与 `bool kq_write_armed;`（accept/drop 时由 `memset` 自动清零），封装 `wm_kq_sync_clients()` 管理客户端读写订阅。
3. **按需单次定时器（空闲零唤醒）**：维护 `frame_timer_armed` / `ps2_timer_armed` 管理 `WM_TIMER_FRAME`（触发时置 `immediate_present = true`）与 `WM_TIMER_PS2`（`EV_ONESHOT`）；调用 `kevent(kq, changes, nchanges, events, MAX_EVENTS, NULL)`，`timeout` 恒为 `NULL`。
4. **事件分发安全防护**：客户端事件派发前校验 `if (!c->in_use || c->fd != (int)ev->ident) continue;`；收到 `EV_EOF` 时调用 `wm_server_drop_client(&srv, ci)` 并 `immediate_present = true`。

### 4.2 空闲零唤醒可观测性（Probe 增强）

在 `wm_main.c` 中新增 `uint64_t loop_wakes = 0;` 并在 `write_probe_state()` 输出 `loop_wakes=%llu\n`（不参与 `last_hash` 计算）。E2E 中客户端建连并映射窗口后保持静止 300ms，再通过指针移动/窗口几何变更/断开连接触发 probe 刷新，断言前后 `loop_wakes` 差值 `<= 3`（对比旧 20ms 轮询 `>= 15`）。

---

## 5. 双架构与测试验收门禁

1. `python3 scripts/audit_libc_api.py --audit` → `[audit] OK`
2. `make PROFILE=x86_64-clang regen-test-catalog check-test-catalog test-host`（含新增 `hosttests/cases/test_kqueue.c` 与 `test_syscall_dispatch.c`）全绿
3. 双架构 `lib`、`kernel.bin`、`validate-uefi`、`aarch64-uefi-kernel`（`qemu-virt`/`rpi5`/`dragon-q8b`）、`OS01_SYSTEST=1 user` 全绿
4. 双架构 QEMU `systest`（含 `"kqueue"` 用例）、`SUITE=wm`（含 300ms 空闲 `loop_wakes` 断言）与 `SUITE=terminal-wm`（SMP=1/2）全绿
5. 同步更新 `docs/roadmap.md`（闭环 `WB-1`、P5 事件队列，并补标已落地的 `VER-1`）
