# 匿名 AF_UNIX 流式 socketpair 设计

## 目标与交付范围

为 x86_64 和 aarch64 产品内核提供原生 `socketpair(AF_UNIX, SOCK_STREAM, 0, sv)`，让父子进程能用同一个 FD 双向通信。BusyBox 内建 TLS 的 `wget` 是实际调用方，它用 `fork`、`dup2` 和 `shutdown(SHUT_WR)` 驱动 TLS helper。匿名通信依赖 VFS 和调度，在无网卡及 lwIP 未就绪时也能使用。

`socket()` 仍只支持现有 IPv4 域。在调用网络就绪检查或分配 netconn 之前，对所有非 `AF_INET` 域返回 `EAFNOSUPPORT`。合法 `AF_INET` 调用沿用当前语义，含无网卡时的 `ENETDOWN`。面向用户态且启用 VFS、编译时没有 IPv4 后端的配置也开放此参数检查，合法 `AF_INET` 调用返回 `ENETDOWN`。

首版范围限于 OS01 原生 ABI、匿名流式端点、无地址传输。命名和抽象地址、数据报、辅助消息、Linux 兼容表映射、socket 地址查询与选项留给后续任务。现有 `files_t` 尚无 close-on-exec 标志，首版也暂不接收 `SOCK_CLOEXEC`。

## ABI 与文件描述符

- 原生 `SYS_socketpair = 89`，参数依次为 `domain, type, protocol, sv`。libc 用四参数 syscall 封装，成功返回 0，失败返回 -1 并设置 `errno`。保留原有 syscall 编号。面向用户态且启用 VFS 的产品配置即使编译时关闭 lwIP，也提供 `socketpair` 与本地 `sendto/recvfrom/shutdown`。在共享分派选择本地端点后直接走本地路径，先于任何 IPv4 地址解码或网络就绪检查。编译时无 IPv4 后端时，三项操作对未打开的 FD 返回 `EBADF`，对非本地 socket 的打开 FD 返回 `ENOTSOCK`。冻结的无用户态 aarch64 自测 profile 保留现有 52–64 号空表行为，也不开放 89 号。
- `type` 支持 `SOCK_STREAM` 或 `SOCK_STREAM | SOCK_NONBLOCK`（`0x800`）。`O_NONBLOCK` 设在 open file description 上，两个端点可各自独立修改。
- 参数校验顺序为地址族、类型、协议、输出地址。非 `AF_UNIX` 返回 `EAFNOSUPPORT`，未知类型或组合返回 `ESOCKTNOSUPPORT`，非零协议返回 `EPROTONOSUPPORT`，不可写输出返回 `EFAULT`。FD 槽位不足返回 `EMFILE`，内存分配失败返回 `ENOMEM`。
- 每端开放读写，支持 `read/write`、现有 `readv/writev`、`poll/select`、`fcntl(F_GETFL/F_SETFL)`、`dup/dup2/fork/exec` 和 `close`。`fstat` 报告 socket 类型，`/proc/self/fd` 沿用仓库的 socket 显示方式。
- `send/recv` 支持 `flags == 0`，由现有 libc 无地址 `sendto/recvfrom` 路径进入同一字节流。对本地端点，非零消息标志返回 `EOPNOTSUPP`，非空发送目的地址返回 `EISCONN`，要求返回源地址的 `recvfrom` 返回 `EOPNOTSUPP`。IPv4 的分派与参数 ABI 继续使用现有实现。

## 传输与关闭

每对端点包含两条有界字节流。端点 A 的发送流是 B 的接收流，反向同理。每方向维护独立的环形缓冲、读写开放状态和等待队列。端点引用属于 `file_t`，`dup` 和 `fork` 共享同一端点，最后一个文件引用释放时才对该端执行双向关闭。

建立独立的本地 socket FD 类型，复用现有 FD、poll 等待队列、调度与容错 uaccess 基础设施。相比在 lwIP netconn 增加本地分支，这条路径可以直接随 VFS 构建。也考虑过双向包装普通 pipe。现有 pipe 写路径允许在有空间时先写入再检查读端，普通 pipe 的生命周期也没有独立的半关闭，因此本地字节流单独管理开放状态。实现可复用已验证的等待及分阶段复制逻辑，避免改变现有 pipe、PTY 和 IPv4 传输。

- 对每方向，读空且对端仍能写时阻塞，非阻塞返回 `EAGAIN`。发送缓冲区满时遵循相同规则。读写可以短传输，已经提交的字节数优先于后续的中断、故障或关闭错误。零长度成功传输返回 0。
- `SHUT_WR` 关闭本端发送。已提交字节仍可读，耗尽后对端收到 EOF，反向字节流继续工作。本端后续非零长度发送返回 `EPIPE`。
- `SHUT_RD` 关闭本端接收，后续读返回 EOF，逻辑上丢弃尚未被保留读取的数据。对端后续非零长度发送返回 `EPIPE`。`SHUT_RDWR` 应用两种状态转换，重复关闭同一方向成功。无效 `how` 返回 `EINVAL`。最终关闭等效于加上引用释放的 `SHUT_RDWR`。
- 零进度的破管写返回 `EPIPE`，沿用 OS01 普通 pipe 当前只报告该错误的约定。关闭唤醒相关方向的阻塞读写和 poll。可读字节或 EOF 提供 `POLLIN`，发送方向开放且有空间，或本端已关闭发送且写会立即返回 `EPIPE` 时，提供 `POLLOUT | POLLWRNORM`。对端仅停止发送时用 `POLLIN` 表示 EOF。接收和发送两方向均永久关闭时提供 `POLLHUP`，瞬时缓冲空或满不产生 HUP，对端停止接收提供 `POLLERR`，终止事件无须出现在请求掩码中。读端在看到 HUP 后仍可排空缓冲。即使 `events=0`，未就绪的 public poll 也要监听能产生终止事件的两个方向，每个数组项最多占两个注册槽。`select/pselect6` 沿用现有就绪映射：EOF 唤醒读集合，`POLLERR` 可同时映射到读写和异常集合。只监视满发送方向的可写性时，对端仅 `SHUT_WR` 不能提前结束等待。

## 资源、并发与 ABI 边界

- 通过 `files_get_file` 在 FD 表锁内取得文件引用。读写和 `shutdown` 持有引用直至操作返回。poll 注册在摘除并释放方向锁后才丢引用，包含生产者先摘链的情况。注册和状态检测由同一方向锁保护。一次最多持有一个方向锁。
- 每条流至多一笔在途读保留。先取得保留的读可在 `SHUT_RD` 后完成，之后尝试保留的读直接返回 EOF。`SHUT_RD` 在方向锁下更新开放位，保留和关闭均不重置 ring 游标。复制故障释放读保留，完成提交或故障都唤醒可继续的等待方。弃置的缓冲随该对端点回收。
- uaccess 使用现有容错 path。读用户缓冲复制成功后才消费对应字节。写先复制到内核，再持锁检查方向仍开放并提交。代码不能在持有端点锁或 FD 表自旋锁时执行可缺页复制或阻塞分配。
- 创建时固定并持有调用者 FD 表引用，在锁外准备完整的两个 `file_t`。取同一个 `RLIMIT_NOFILE` 快照，在一次表锁临界区预留两个槽位。预留对查找、枚举、fork 复制不可见，普通分配跳过预留，`dup2/dup3` 覆盖已预留的不同目标槽位返回 `EBUSY`。容错写回后在一次表锁临界区发布两个槽位。复制失败撤销预留并释放端点及表引用，保证无公开 FD、无泄漏，故障缓冲内容不作保证。

## 验收

- 原生双架构 guest syscall 套件强制跑本地 IPC 用例。无网卡时测试 `socket(AF_UNIX, …)` 的 `EAFNOSUPPORT`、本地双向数据及 IPv4 的离线语义。正常网络镜像单独验证 `AF_INET` TCP/UDP 回归。构建检查须覆盖关闭 lwIP 的用户态 VFS 配置及被冻结的自测分派。
- 双向字节流覆盖阻塞唤醒、缓冲满后的非阻塞进度、`send/recv`、`poll/select`、`fork/dup2`、最后引用关闭后的 EOF 和 `EPIPE`、半关闭后排空和反向通信，以及 `fcntl` 状态共享。补测 `events=0` 时因对端关闭从 poll 唤醒，以及 select 只等满发送方向时继续等待，直到发送方向实际可写或出错。用例也验证本端 `SHUT_WR` 后只等待可写会立即返回，下一次非零长度写返回 `EPIPE`。
- 边界覆盖非法参数、坏输出指针、只剩一个可分配 FD、复制失败后的无泄漏和重试。对 FD 表预留被覆盖、读保留遇到 `SHUT_RD` 等时序用确定性交错的夹具或白盒测试验证。阻塞并发用例有界退出，且能确认确实进入待唤醒状态。
- 在带 NIC 且配置 BusyBox 内建 TLS 的 x86_64 guest 中，向可控 TLS 地址运行 `wget` 并核对已知响应内容。该用例验证 helper 的 fd 重定向和半关闭；TLS 服务及下载验证使用现有 BusyBox 配置。
