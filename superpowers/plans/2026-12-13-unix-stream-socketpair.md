# 匿名 AF_UNIX 流式 socketpair 实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**目标**　提供原生匿名流式 `socketpair`，并让 `socket()` 拒绝非 IPv4 域。

**架构**　用独立本地 FD 类型和双向 ring 实现字节流，接入已有 `file_ops_t`、FD 表和 poll 等待机制。共享 syscall 入口先路由本地端点，IPv4 请求继续走现有 lwIP 后端。

**技术栈**　OS01 C 内核和 libc、宿主白盒测试、双架构 QEMU guest syscall 套件、BusyBox 内建 TLS。

**Spec**　[匿名 AF_UNIX 流式 socketpair 设计](../specs/2026-12-13-unix-stream-socketpair-design.md)

## 全局约束

- 原生 `SYS_socketpair = 89`。保留已有编号、冻结的 aarch64 无用户态分派和 Linux 兼容表。
- 支持 `SOCK_STREAM` 或 `SOCK_STREAM | SOCK_NONBLOCK`（`0x800`），协议为 `0`。`SOCK_CLOEXEC`、路径/抽象地址、数据报和辅助消息留给后续任务。
- 用户态 VFS 产品配置可在无 lwIP 时使用本地 IPC。双架构共用实现，IPv4 现有地址解码及传输路径继续使用 lwIP。
- 遵守 spec 的错误优先顺序、引用和锁约定。持自旋锁时禁止用户复制和会阻塞的分配。
- syscall E2E 从顶层运行 `make OS01_SYSTEST=1 test-syscall`，不混用 `KERNEL_SELFTEST=1`。新宿主用例写 `@os01-test` 元数据、配置链接及场景后，运行 `make regen-test-catalog`。
- 仅更新 `docs/` 下现行内容与路线图，`docs/superpowers/` 和 `docs/archive/` 保持只读。

## 评审重点

- pair 的第二个槽位不足，或已预留后 copyout 失败，原 FD 表与引用完整恢复，随后重试可分配。
- `dup2/dup3` 争用被预留的目标、普通分配搜索、fork 复制期间，两个未发布端点均不可用。
- `SHUT_RD` 穿插在读取保留与用户复制之间，在途读取可提交，后续读取 EOF。一次用户复制失败不消耗已保留数据。
- poll 等待项寿命覆盖生产者先摘链、最后文件引用、空事件掩码，以及本端写关闭后的立即写就绪。
- 只有对端写向关闭时，write-only select 仍等实际写空间。全双工/半关闭行为经真实 BusyBox helper 验收。

## 任务一：校验 IPv4 的创建域

**文件**　`kernel/net/socket.c`、`kernel/include/uapi/sockaddr.h`、`hosttests/cases/test_nofile_limits.c`、`hosttests/mock/{fd_install_stubs.c,fd_install_test_runtime.h}`、`user/systest/{test_net.c,systest.h,systest.c}`、`config/test-scenarios.json`。

**接口**　继续使用 `int64_t do_socket(int domain, int type, int protocol)`。

- [ ] 先在 `kernel/include/uapi/sockaddr.h` 定义 `AF_UNIX = 1` 供宿主夹具使用。令现有宿主 FD/IPv4 夹具的 `net_service_ready()` 可配置，重置时恢复 true。分别设为 true 和 false 后调用 `do_socket(AF_UNIX, SOCK_STREAM, 0)` 和 `do_socket(10, SOCK_DGRAM, 0)`，两种 net-ready 状态均断言 `-EAFNOSUPPORT` 且 netconn 分配计数不变。保留合法 AF_INET 的原有分配和资源限额断言。guest 注册必跑 `socket_domain`，无 NIC 断言 `socket(AF_UNIX, SOCK_STREAM, 0) == -1 && errno == EAFNOSUPPORT`，以及 `socket(AF_INET, SOCK_DGRAM, 0) == -1 && errno == ENETDOWN`。
- [ ] 先运行 `make test-host-case HOST_TEST_BINARIES=test_nofile_limits` 和 `make OS01_SYSTEST=1 test-syscall CASE=socket_domain`，确认错误域断言失败。
- [ ] 在 `do_socket` 的 net-ready Guard 前拒绝 `domain != AF_INET`。`socket_alloc` 的内部 IPv4 分配保持单一职责。
- [ ] 重跑两条命令，确认用例 PASS。登记 guest 场景并核对 `make check-scenarios`，按任务单独提交。

## 任务二：在 FD 表中事务式发布一对文件

**文件**　`kernel/include/fs/file.h`、`kernel/fs/file.c`、现有 `hosttests/cases/test_nofile_limits.c` 和其 FD 安装测试夹具。

**接口**　新增 `int files_install_pair(files_t *fs, file_t *first, file_t *second, int *user_fds, uint32_t exclusive_limit)`。成功接管两个 file 引用，失败由调用者保有。函数进入时调用者持有 live `files_t` ref，函数完成前 pin 持续有效。

- [ ] 用现有模拟 `copy_to_user_ft` 夹具重入 FD API，在两个槽位处于预留状态时断言 `files_get_file` 均为 NULL，`files_dup` 不继承槽位，`fd_alloc_limit` 与 `fd_dupfd` 跳过预留，`fd_dup2` 占用预留目标返回 `-EBUSY`。令注入的 copyout 故障返回生产 uaccess 的 `-EFAULT`。用仅余一个槽位和失败 copyout 分别断言 `-EMFILE` / `-EFAULT`，随后相同槽位可用，已有文件与两待发布文件的引用计数符合所有权约定。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES=test_nofile_limits`，确认新接口缺失导致红灯。
- [ ] 为 `files_t` 增加按 `NOFILE` 定容的预留位，普通分配和 dup 搜索使用同一空槽判断。`fd_dup2` 在验证合法源、目标范围之后拒绝覆盖预留目标，已有 `dup3` 路径复用。保留 `fd[]` 的 NULL 直至复制成功，单次锁内发布两个 slot 或清理预留。`copy_to_user_ft` 在解锁后执行，使用同一个已夹紧的 `exclusive_limit`，失败不调用 `fd_close`。
- [ ] 重跑 `make test-host-case HOST_TEST_BINARIES=test_nofile_limits`，确认原有及新增 FD 边界通过，按任务单独提交。

## 任务三：本地流、文件操作与原生 syscall

**文件**　新增 `kernel/fs/unix_socket.c`、`kernel/include/fs/unix_socket.h`、`kernel/syscall/sys_socket.c`。修改 `kernel/{Makefile,include/arch/features.h,include/uapi/syscall.h,include/fs/file.h,fs/file.c,fs/procfs.c,fs/poll.c,include/fs/poll.h,syscall/dispatch.c,syscall/sys_fs.c}`，`libc/include/sys/{socket.h,syscall.h}`、`libc/unistd/net_stubs.c`，实际链接 dispatcher 的宿主 fixture 与 guest `user/systest/{test_net.c,systest.h,systest.c}`。新增宿主 `hosttests/cases/test_unix_socket.c`，更新 `hosttests/mk/fs.mk`、`config/test-scenarios.json` 和重生成的测试目录产物。

**接口**　`int64_t do_unix_socketpair(int domain, int type, int protocol, int *user_fds)`、`int64_t unix_socket_shutdown(file_t *f, int how)`、`int64_t sys_socket_dispatch(syscall_ctx_t *ctx)`。用 `enum file_type` 的 `FD_UNIX_SOCKET` 和 `file_t` 指向不透明端点的 `unix_sock` 成员。文件操作经 `file_ops_t` 交给本地流。为 owner 引用新增 `void poll_wait_file(poll_table_t *pt, list_t *list, spinlock_T *lock, file_t *owner)`，现有无 owner 的 `poll_wait` 调用继续有效。

- [ ] 添加必跑 guest case `unix_socketpair` 和 `unix_socketpair_errors`。覆盖双向已知 payload，`send/recv` flags 0，scatter/gather，同一端 dup 后 `F_SETFL` 共享且另端状态独立，`fstat` 的 `S_ISSOCK` 和 `/proc/self/fd` 的 `socket:[?]`。使用 `fork`、`dup2` 和 guest 已有 exec probe 传输数据，验证关闭一个别名不会发送 EOF。覆盖打开端点上的 `read/write/send/recv` 使用 `NULL, 0` 时返回 0，以及本端 `SHUT_WR` 后零长度写仍返回 0。错误用例断言域、类型、协议、消息标志、地址和 `how` 各得 spec 对应 errno，交叉传入错误域、类型、协议和空输出指针后逐项修正，固定 spec 的 errno 优先序。`sv == NULL`、只写得进首元素的跨页区域均为 `EFAULT`。设置 nofile 软限只剩一槽并验证 `EMFILE`，再恢复并重试。基础测试使用小消息并安排有界读写。
- [ ] 添加必跑 guest case `unix_socketpair_shutdown`。填充非阻塞发送缓冲直至明确 `EAGAIN`，验证 `poll` 不报写就绪，安排 fork 后双方用控制 pipe 同步。验证阻塞写在读走字节后恢复，阻塞读在对端写/关端后恢复。测试 `SHUT_WR` 后已发字节、EOF 和反向 payload，EPIPE 的写就绪、`SHUT_RD` 的 EOF 与对端 `EPIPE`、幂等 `SHUT_RDWR`，以及 `events=0` 的终止唤醒。单独验证满发送方向上的 write-only select 等到对端实际读取，反向 `SHUT_WR` 不提前结束。guest 的调度时限和子任务回收沿用既有阻塞用例模式。
- [ ] 宿主 case `test_unix_socket` 用可控的等待与 uaccess 夹具在读 peek 后、用户复制前触发 `SHUT_RD`，验证保留读可提交且第二读返回 0。用拷贝失败与随后重试验证数据未消费，也验证失败释放保留。驱动真实 poll 注册与清理，确认侦听 `events=0` 必需的方向、生产者先摘节点仍保有 owner 引用，直到 cleanup 后才可释放。用确定性夹具证明读、写及 poll 至少各一次已入队再触发唤醒。沿用 `test_poll_waitqueue_handshake.c` 的调度回调模式，在本地等待已入队时重入到对端。
- [ ] 先运行 `make OS01_SYSTEST=1 test-syscall CASE=unix_socketpair`，预期 `socketpair` 因 libc `ENOSYS` 失败。先配置 `link: unix-socket` 和场景，运行 `make regen-test-catalog`，再运行 `make test-host-case HOST_TEST_BINARIES=test_unix_socket` 和 `make test-host-case HOST_TEST_BINARIES='test_syscall_dispatch test_syscall_dispatch_subset test_itimer_dispatch_a64 test_itimer_dispatch_frozen'`，记录预期缺失的新接口或 handler。将 `89` 加入完整及 aarch64 产品分派测试，冻结配置确认无 handler、无 trace name，既有 52–64 矩阵继续通过。已有宿主分派替身（如 `test_compat_linux.c`、`test_nofile_limits.c`、`itimer_dispatch_stubs.c`）随入口同步。
- [ ] 实现本地 pair。每对两个 ring 和两个端点，pair 在最后一个 `file_t` 释放后回收。每方向锁保护 `send_open`、`recv_open`、head/tail、唯一读保留及等待注册。读在锁内取保留并 peek，解锁复制，成功后提交；关闭只改开放位并唤醒，避免挪动读游标。按 `fd_copy_from_user` 现有模式在锁外预触页。写在锁外按有界块复制，再锁内核验双端开放并提交。阻塞等待在锁保护下入队再 `schedule()`；EAGAIN 仅用于零进度的非阻塞请求，进行中的传输返回已提交字节数。只在申请到完整 pair 和两个文件后调用任务二的 `files_install_pair`，用 `task_nofile_soft_current()` 获取单一软限快照。
- [ ] 通过 `file_ops_t` 安装本地 read/write/close/poll，复用非阻塞标志和 pipe 风格的唤醒。`fd_read/fd_write` 在通用空缓冲 guard 前处理有效本地 FD 的零长度成功，`send/recv` 本地入口先校验消息参数再采用同一零长度行为。`SYS_read/write/readv/writev` 用 `files_get_file/files_put_file` 覆盖实际操作，`fstat` 综合 `S_IFSOCK | 0600`，procfs 使用已有 socket 格式。为 poll 扫描取得临时文件引用，成功注册的本地 wait entry 额外持有 owner，清理锁外释放。在无立即可报告事件时为能产生就绪或终止的两个方向注册，各方向最多一个节点。EOF 同时报 `POLLIN | POLLRDNORM`，其他 mask 依 spec，复用现有 select 回填。
- [ ] 实现 `sys_socket_dispatch` 对产品 `SYS_socket/socketpair/sendto/recvfrom/shutdown` 的路由。`socketpair` 先校验域、type、协议及输出范围，再走 pair 创建。`socket` 先限 AF_INET，有 lwIP 则调用既有 `sys_net_dispatch`，否则 `ENETDOWN`。其余三个 syscall 先 pin FD 并检查本地类型。本地分支处理无地址和 flags 0，校验 `shutdown` 参数，最终释放引用；非本地分支按 `OS01_HAS_NET` 选择旧分派或 `EBADF/ENOTSOCK`。其余 IPv4 syscall 保留原门控，冻结 aarch64 分派保持现状。syscall 表上界增至 89，libc 在已有 stub 文件实现 `syscall4` 和 errno 转换，同时加 SOCK_NONBLOCK 常量。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES='test_nofile_limits test_unix_socket test_syscall_dispatch test_syscall_dispatch_subset test_itimer_dispatch_a64 test_itimer_dispatch_frozen'`、`make OS01_SYSTEST=1 test-syscall` 和 `make PROFILE=aarch64-clang test-aarch64 MODE=systest QEMU_SMP_MATRIX='1 2 4'`。检查两个架构新用例均实际 PASS，且必跑用例没有 SKIP。单独构建 `make PROFILE=aarch64-clang ARCH_ENABLE_LWIP=0 AARCH64_BUILD_ROOT="$PWD/build/aarch64-local-socket-no-lwip" kernel`，检查隔离目录 `artifacts/kernel.elf` 的 `llvm-nm` 输出含 `sys_socket_dispatch`、`do_unix_socketpair`，且无 `sys_net_dispatch`。用 `make regen-test-catalog` 校验宿主新用例元数据及场景，运行 `make test-host test-static`，通过后按任务单独提交。

## 任务四：BusyBox HTTPS 与现行文档

**文件**　`qemutests/net_services.py`、`qemutests/run_test.py`、`qemutests/test_run_test_harness.py`、`user/nettest.c`、`config/test-scenarios.json`，`docs/{roadmap.md,syscall/syscall.md,net/network.md,libc/libc.md}`。

**接口**　为 `NetworkServices` 加 `enable_https=False` 参数。启用时在 `127.0.0.1:18443` 提供 `/payload`，期望字节为 `OS01 HTTPS test\n`，供 x86_64 网络 suite 使用。

- [ ] 在 `NetworkSuiteTests` 增加总数均为 `12 passed, 0 failed` 的同源断言。具备当前 DHCP 至 RESULT 区间内 `wget_https: PASS` 且 host 收到本轮请求的正例必须通过。仅缺标记、仅缺 host 请求的两条变体均须拒绝。让 `_NetworkStub` 接受 `enable_https` 并提供 host 请求事件。添加 `user/nettest.c` 的 `test_wget_https()`，执行 `/bin/wget --no-check-certificate -q -O /home/nettest_https.out https://10.0.2.2:18443/payload`，用有界 wait 检查退出状态和下载内容。aarch64 runner 使用同一 `nettest` 二进制但保持现有用例矩阵，使用既有构建架构宏仅在 x86_64 打开 HTTPS 用例。
- [ ] 先运行 `python3 -m unittest qemutests.test_run_test_harness`，确认旧 harness 因固定总数而误拒绝证据齐全的 `12 passed, 0 failed` 正例。
- [ ] 在 host fixture 启用时，用临时 RSA 2048 位测试证书和 Python `ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)` 封装 loopback server，将最小和最大版本都设为 TLS 1.2，选 `ECDHE-RSA-AES128-GCM-SHA256`。继续使用 `NetworkServices` 既有关闭路径和 `10.0.2.2`，并让 host 记录本轮 HTTPS 请求。x86_64 harness 增加必需标记与 host 请求验证，成功数更新为 12。用 unit fixture 钉住正确内容、缺标记和缺 host 请求三条分支。
- [ ] 运行 `python3 -m unittest qemutests.test_run_test_harness`、`make test-qemu SUITE=network` 和 `make PROFILE=aarch64-clang test-aarch64-network`。检查 x86_64 的 `wget_https: PASS` 和下载内容验收，以及双架构现有 TCP/UDP 用例。登记场景，更新现行文档的匿名首版能力和仍待实现的命名 socket 范围，通过 `make check-scenarios` 和 `git diff --check` 后按任务单独提交。
