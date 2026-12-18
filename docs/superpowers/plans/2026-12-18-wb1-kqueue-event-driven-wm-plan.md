# WB-1 实现计划：`kqueue`/`kevent` 持久事件队列与事件驱动 `user/wm`

**日期**：2026-12-18

**修订版**：v2（已通过评审 `APPROVE`）

**对应设计规范**：`docs/superpowers/specs/2026-12-18-wb1-kqueue-event-driven-wm-design.md`（v2，已 `APPROVE`）

**分支**：`feat/wb1-kqueue-event-driven-wm`

**提交作者**：`aagu <aaguisme@gmail.com>`

## 阶段总览与提交切分

| Phase | 建议提交 | 核心产物 | 阶段门禁 | 
| ----- | ----- | ----- | ----- | 
| **Phase 1** | `feat(uapi,libc): add kqueue/kevent UAPI, syscall numbers, and libc wrappers` | `uapi/event.h`、`uapi/syscall.h`、`libc/include/sys/{event,syscall}.h`、`libc/unistd/kqueue.c`、`scripts/audit_libc_api.py` | `audit_libc_api.py --audit` + 双架构 `make lib` | 
| **Phase 2** | `feat(kernel): wire FD_KQUEUE lifecycle hooks, poll timeout exports, and keyboard poll lock` | `file.{h,c}`、`poll.{h,c}`、`hosttests/include/fs/poll.h`、`task.h`、`sched/core.c`、`hosttests/mock/blocker_runtime.h`、`sys_socket.c`、`sys_fs.c`、`procfs.c`、`keyboard.c` | `make test-host` + 双架构内核编译 | 
| **Phase 3** | `feat(fs): implement BSD kqueue/kevent core and hosttests` | `kernel/include/fs/kqueue.h`、`kernel/fs/kqueue.c`、`kernel/Makefile`、`dispatch.c`、`sys_fs.c`、`hosttests/mock/poll_test_runtime.h`、`hosttests/mk/fs.mk`、`hosttests/cases/{test_kqueue.c,test_syscall_dispatch.c}`、`config/test-catalog.json`、`mk/generated/test-*.mk` | `regen-test-catalog` + `check-test-catalog` + 全量 `test-host` + 双架构内核/UEFI 校验 | 
| **Phase 4** | `feat(wm): migrate compositor loop to kqueue/kevent and add systest/E2E gates` | `user/wm/{wm_server.h,wm_main.c}`、`user/systest/{systest.h,systest.c,test_time_poll.c}`、`qemutests/{aarch64_systest.py,wm_e2e_test.py}` | 双架构 `systest` + `SUITE=wm` / `SUITE=terminal-wm`（SMP=1/2） | 
| **Phase 5** | `docs(roadmap): mark WB-1, kqueue P5, and VER-1 completed` | `docs/roadmap.md`、`docs/changelog.md`、`docs/fs/io-multiplexing.md` | `git diff --check` + `git status` 洁净 | 

## Phase 1：UAPI、系统调用号与 `libc` 封装

### 修改清单

1. **新增 `kernel/include/uapi/event.h`**：

   * 定义 `EVFILT_READ (-1)`、`EVFILT_WRITE (-2)`、`EVFILT_SIGNAL (-6)`、`EVFILT_TIMER (-7)`、`EVFILT_USER (-10)`；

   * 定义 `EV_ADD`、`EV_DELETE`、`EV_ENABLE`、`EV_DISABLE`、`EV_ONESHOT`、`EV_CLEAR`、`EV_RECEIPT`、`EV_ERROR`、`EV_EOF`；

   * 定义 `NOTE_SECONDS`、`NOTE_USECONDS`、`NOTE_NSECONDS`、`NOTE_TRIGGER`；

   * 定义 LP64 `struct kevent`（32 字节，无显式 `_pad`）及 `_Static_assert` 布局断言。

2. **修改 `kernel/include/uapi/syscall.h` 与 `libc/include/sys/syscall.h`**：

   * 新增 `#define SYS_kqueue 98`、`#define SYS_kevent 99`；

   * 在 `libc/include/sys/syscall.h` 添加对应 `_Static_assert`。

3. **新增 `libc/include/sys/event.h`**：

   * 镜像 `struct kevent`、全部常量、`EV_SET(...)` 宏及 `int kqueue(void);` / `int kevent(...)` 声明。

4. **新增 `libc/unistd/kqueue.c`**（由 `libc/Makefile` `$(wildcard unistd/*.c)` 自动纳入编译）：

   * `kqueue()` 调用 3 参数封装 `syscall(SYS_kqueue, 0, 0, 0)`；

   * `kevent()` 调用 6 参数封装 `syscall6(SYS_kevent, (uint64_t)kq, (uint64_t)(uintptr_t)changelist, (uint64_t)nchanges, (uint64_t)(uintptr_t)eventlist, (uint64_t)nevents, (uint64_t)(uintptr_t)timeout)`；

   * 负返回值按 OS01 `libc` 约定转为 `errno = (int)(-ret); return -1;`。

5. **修改 `scripts/audit_libc_api.py`**：

   * 在头文件符号表中注册 `"sys/event.h": ["kqueue", "kevent"]`。

### 验证命令

```
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang lib

```

## Phase 2：内核基础设施接线与附带修复

### 修改清单

1. **`kernel/include/fs/file.h` & `kernel/fs/file.c`**：

   * `enum file_type` 新增 `FD_KQUEUE`；`struct file` 新增 `struct kqueue *kqueue;`（在 `file_free()` 末尾置 `NULL` 毒化）。

   * `struct files_struct` 新增 `spinlock_T kqueue_lock; list_t kqueue_list; uint32_t kqueue_count;`，在 `files_alloc()` 与 `files_dup()` 中初始化。

   * `files_dup()` 复制 `fs->fd[i]` 时跳过 `fs->fd[i]->type == FD_KQUEUE`。

   * `files_free()` 改为两遍关闭：第一遍先关闭所有 `FD_KQUEUE` 槽位，第二遍关闭其余槽位。

   * 在 `kernel/fs/file.c` **无条件**（不加 `#ifdef OS01_HOST_TEST` 守卫）定义弱符号空实现 `__attribute__((weak)) void kqueue_notify_fd_close(files_t *fs, int fd, file_t *f) { (void)fs; (void)fd; (void)f; }`，确保 Phase 2 在 `kqueue.c` 尚未加入前双架构内核与全部宿主测试均可干净链接；Phase 3 `kernel/fs/kqueue.c` 中的强符号定义将自动覆盖。

   * 在 `fd_close()` 与 `fd_dup2()`（当 `old_target != NULL` 时）紧邻 `flock_release_file()` 之后、`file_put()` 之前调用 `kqueue_notify_fd_close()`。

2. **`kernel/include/fs/poll.h`、`kernel/fs/poll.c`、`hosttests/include/fs/poll.h`**：

   * 将 `poll_tmo_register()` 与 `poll_tmo_unregister()` 从 `static` 改为外部符号并在两处 `poll.h` 声明（`kqueue.c` 通过 `fd_poll()` 间接使用底层 `poll_wait`/`poll_wait_file`，不直接调用 `poll_wait_file()`）。

3. **`kernel/include/sched/task.h`、`kernel/sched/core.c`、`hosttests/mock/blocker_runtime.h`**：

   * `task_t` 新增 `uint64_t kq_sig_interest;`（在 `task` 初始化/fork 拷贝路径清零）。

   * 同步在 `hosttests/mock/blocker_runtime.h` 的 mock `task_t` 中添加 `uint64_t kq_sig_interest;`，确保 `hosttests/mk/sched.mk` 编译 `blocker_core_production.o` 通过。

   * 在 `sched_notify_wait_parent_locked()`（`kernel/sched/core.c:384-391`）中，把 `(__atomic_load_n(&parent->kq_sig_interest, __ATOMIC_ACQUIRE) & (1ULL << SIGCHLD)) != 0` 唤醒判定放在 `!(parent->blocked & (1ULL << (SIGCHLD - 1)))` 外侧。

4. **`kernel/syscall/sys_socket.c:301`**：

   * 在 `sys_sendmsg()` 校验 `SCM_RIGHTS` 目标类型处，将 `rf->type == FD_UNIX_SOCKET` 扩展为 `rf->type == FD_UNIX_SOCKET || rf->type == FD_KQUEUE`，返回 `-EOPNOTSUPP`。

5. **`kernel/syscall/sys_fs.c` & `kernel/fs/procfs.c`**：

   * `fstat()`（约 747 行）为 `FD_KQUEUE` 填充 `st_mode = S_IFCHR | 0600`、`st_nlink = 1`、`st_size = 0`。

   * `procfs.c`（约 72 行）为 `FD_KQUEUE` 输出 `"anon_inode:[kqueue]"`。

6. **`kernel/driver/keyboard.c`**：

   * 修复 `keyboard_poll_dev()`（380–391 行）：在 `spin_lock_irqsave(&kbd_poll_lock)` 临界区内检查 `ring_empty()` 并调用 `poll_wait(pt, &kbd_poll, &kbd_poll_lock)`。

### 验证命令

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt aarch64-uefi-kernel

```

## Phase 3：内核 `kqueue`/`kevent` 核心与宿主单元测试

### 修改清单

1. **新增 `kernel/include/fs/kqueue.h`**：

   * 导出 `KQUEUE_MAX_KNOTES`、`KEVENT_MAX_BATCH`、`int64_t do_kqueue(void);`、`int64_t do_kevent_core(...)`（供 hosttest 直接调用，无用户指针拷贝）、`int64_t do_kevent(...)`、`void kqueue_notify_fd_close(files_t *fs, int fd, file_t *f);`。

2. **新增 `kernel/fs/kqueue.c`**：

   * 严格实现 spec v2 §3.1–§3.5：

     * `kqueue_file_close()` 严格遵循 `fs->kqueue_lock → kq->lock` 锁序，解锁后释放所有 `file_put()`/`kfree()`；

     * `EV_ADD` 锁外 `files_get_file()` + 锁内插入 + **锁外二次 `files_get_file()` 后验回滚**；

     * `EVFILT_READ`/`EVFILT_WRITE`（`POLLHUP | POLLERR` → `EV_EOF`、`EV_CLEAR` 复位写回 `kn->last_ready = false` 时**不自增 `kq->generation`**，防止 Step 4.4 误触发重试）；

     * `EVFILT_TIMER`（`sat_add_u64` 防回绕、周期保底 1ms、`EV_ONESHOT`）；

     * `EVFILT_SIGNAL`（拒绝 `SIGKILL`/`SIGSTOP`、`kq_sig_interest`、`signal_abort_mask(current) & ~kq_sig_mask`）；

     * `EVFILT_USER`（支持 `EV_ADD` 触发与独立 `flags == 0, NOTE_TRIGGER`）；

     * `do_kevent_core()` 值快照（绝不跨锁持有 `knote_t *`）+ 动态扩容 `poll_table_t` + 检查 `pt.error` + **先 `wait_queue_arm(&pt.wq)` 再锁内校验 `kq->generation == snap_gen` 挂入 `kq->waiters`** + Scan 2 + 统一清理 `poll_table_destroy(&pt)`。

   * `do_kevent()` 使用 `copy_from_user_ft` / `copy_to_user_ft`（Cat B 逐项安全拷贝）处理 `changelist`、`eventlist` 与 `timeout`。

3. **修改 `kernel/Makefile`、`kernel/syscall/dispatch.c`、`kernel/syscall/sys_fs.c`**：

   * `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES` 新增 `fs/kqueue.c`；

   * `dispatch.c` 扩展 `syscall_table[SYS_kevent + 1]` 并注册 `[SYS_kqueue]`、`[SYS_kevent]`；

   * `sys_fs.c` 在 `sys_fs_dispatch()` 中分发 `SYS_kqueue` 与 `SYS_kevent`。

4. **宿主测试接线与新增用例**：

   * 在 `hosttests/mock/poll_test_runtime.h` 的 mock `task_t` 中添加 `uint64_t kq_sig_interest;`；

   * 在 `hosttests/mk/fs.mk` 新增 `$(TEST_BLD)/kqueue_production.o` 编译规则与 `kqueue` 链接组（`LINK_CFLAGS_kqueue` / `LINK_LDFLAGS_kqueue` / `LINK_GROUP_kqueue`）；

   * 新增 `hosttests/cases/test_kqueue.c`（包含规范 `@os01-test` 元数据块，指定 `link: kqueue`），覆盖全部过滤器、错误/回执、`EV_CLEAR` 跨睡眠复位、FD 关闭复用防污染、`fd_dup2` 覆写清理、`files_dup` 不继承、`EVFILT_TIMER` 单位/溢出/饱和、`EVFILT_SIGNAL`、`EVFILT_USER`、嵌套 `FD_KQUEUE` 拒绝与上限 `ENOMEM`；

   * 在 `hosttests/cases/test_syscall_dispatch.c` 的 `calls[]` 数组补充 `SYS_kqueue` 与 `SYS_kevent`；

   * 执行 `make PROFILE=x86_64-clang regen-test-catalog` 更新 `config/test-catalog.json`、`mk/generated/test-registry.mk` 与 `mk/generated/test-link-rules.mk`。

### 验证命令

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang regen-test-catalog
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang kernel.bin validate-uefi
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel
done

```

## Phase 4：`user/wm` 事件驱动改造与 `systest` / E2E 门禁

### 修改清单

1. **`user/wm/wm_server.h`**：

   * 在 `wm_client_conn_t` 中新增 `bool kq_registered;` 与 `bool kq_write_armed;`（`wm_server.c:308` 与 `wm_server.c:336` 的 `memset(c, 0, sizeof(*c))` 自动清零）。

2. **`user/wm/wm_main.c`**：

   * 启动阶段在 `fork()` 前用 `sigprocmask(SIG_BLOCK, ...)` 阻塞 `SIGINT`/`SIGTERM`/`SIGCHLD`；在 `--exec` 的 `pid == 0` 分支内恢复 `sigprocmask(SIG_SETMASK, &empty_set, NULL)` 与 `signal(SIGPIPE, SIG_DFL)`。

   * 创建 `kq = kqueue()`，注册 `srv.listen_fd`、`kbd_fd`、`mouse_fd`（若 `>= 0`）与 `SIGINT`/`SIGTERM`/`SIGCHLD`。

   * 新增 `wm_kq_sync_clients()` 管理客户端 `EVFILT_READ` 与按需 `EVFILT_WRITE`。

   * 新增 `frame_timer_armed` / `ps2_timer_armed` 管理 `WM_TIMER_FRAME`（触发时置 `immediate_present = true`）与 `WM_TIMER_PS2`（`EV_ONESHOT`）；彻底删除 `poll_timeout = 20` 与 `poll()` 循环，改为 `kevent(kq, changes, nchanges, events, MAX_EVENTS, NULL)`。

   * 客户端事件派发前校验 `if (!c->in_use || c->fd != (int)ev->ident) continue;`；`EV_EOF` 时调用 `wm_server_drop_client()`。

   * 在 `write_probe_state()` 输出 `loop_wakes=%llu\n`（不参与 `last_hash`）。

3. **`user/systest/test_time_poll.c`、`user/systest/systest.h`、`user/systest/systest.c`、`qemutests/aarch64_systest.py`**：

   * 在 `user/systest/test_time_poll.c` 实现 `void test_kqueue_basic(void)`（内部 `CHECK3` 用例 ID 统一使用 `"kqueue"`，覆盖先写后订阅、先订阅后写、周期/单次 `EVFILT_TIMER`、`EV_DELETE`、关闭管道复用 FD 编号防污染、`EVFILT_SIGNAL`、`EVFILT_USER`）；

   * 在 `user/systest/systest.h` 声明 `void test_kqueue_basic(void);`，并在 `user/systest/systest.c` 静态分发表中注册 `{"kqueue", "kqueue/kevent syscall", test_kqueue_basic, 1, 0}`；

   * 在 `qemutests/aarch64_systest.py` 的 `REQUIRED_CASES` 中加入 `"kqueue"`，确保双架构强制验收。

4. **`qemutests/wm_e2e_test.py`**：

   * 新增空闲零唤醒检查：建立客户端并映射窗口 → 记录初始 `loop_wakes` → 空闲等待 300ms → 移动指针或变更窗口几何/断开客户端触发 `write_probe_state()` 刷新 → 读取最新 `loop_wakes` 并断言差值 `<= 3`（显著低于原 20ms 轮询的 `>= 15`）。

### 验证命令

```
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_SYSTEST=1 user
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 user
# x86_64 QEMU E2E
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang OS01_SYSTEST=1 test-qemu SUITE=systest
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-qemu SUITE=wm
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-qemu SUITE=terminal-wm
# aarch64 QEMU systest（SMP=1 与 SMP=2）
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=systest
# 或手工执行带指定镜像的验证：
# TMPDIR=/tmp make -j4 PROFILE=aarch64-clang OS01_SYSTEST=1 image
# python3 qemutests/aarch64_systest.py --image build/aarch64-clang/image/systest/disk.img --firmware build/aarch64-clang/firmware/QEMU_EFI.fd --cpus 1 2

```

*(注：若当前沙盒 Clang 14 在无关文件 `user/tetris/tetris.c` 的 C23 语法上阻断完整磁盘镜像构建，将按 OS01 移植规范如实记录并在 `APPLY.md` 提供 Clang 16+ 完整镜像验证命令，绝不修改无关文件。)*

## Phase 5：文档同步与交付

### 修改清单

1. **`docs/roadmap.md`**：

   * 将主线 B 的 `WB-1` 与「其他 OS 设计借鉴」P5 移入近期闭环索引；

   * 同步补标已于 `4fef084..1b93a97` 落地的主线 A `VER-1`（更新待办总览计数与阶段一推进状态）。

2. **`docs/changelog.md`** 与 **`docs/fs/io-multiplexing.md`**：

   * 记录 `kqueue`/`kevent` 架构契约、锁序与 `user/wm` 零空转验证数据。

3. **补丁导出（如未直接推送 GitHub）**：

   * 按 5 个原子提交整理历史（`user.name = aagu`, `user.email = aaguisme@gmail.com`），导出 `git format-patch` 归档与 `APPLY.md`。