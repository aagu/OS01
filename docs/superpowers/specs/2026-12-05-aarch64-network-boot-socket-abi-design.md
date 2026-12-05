# aarch64 网络启动与 socket ABI 设计

## 目标与边界

交付[路线图任务 2](../../roadmap.md#aarch64-网络栈接入)。在 QEMU `virt` 的 aarch64 产品内核中启动 lwIP，通过任务 1B 发布的 modern virtio-mmio 网卡完成一次真实的 TCP 往返。在 EL0 验收网络 syscall 分派和 VFS socket fd 行为。产品配置仍可在无网卡时运行 `/bin/init` 和串口 shell。

本任务以单核 QEMU 为运行验收范围。记录网卡 IRQ 模式和成功收发的证据。任务 3 负责分别证明 IRQ 唤醒与定时轮询回退、移植完整 11 项网络 E2E、入站 hostfwd 及双核阻塞和信号用例。PCI 网卡扩展、SSH 和真机联网沿用路线图各自范围。

## 构建与 ABI

aarch64 产品内核的 `OS01_HAS_NET=1` 与现有 `ARCH_ENABLE_LWIP` 源表使用同一个构建条件。精简自测内核为 `OS01_HAS_NET=0`，保持现有镜像、启动和 syscall 契约，继续剔除 lwIP、网络 syscall 实现和 virtio-net MMIO 驱动。架构头文件的 aarch64 裸编译默认仍为 0，产品内核的 Kbuild 参数显式开启。镜像运行参数 `AARCH64_NET=on|off` 只控制 QEMU 设备，默认仍为 `off`。同一产品 ELF 在两种参数下运行。

共享 native syscall 表将以下 13 项映射到现有 `sys_net_dispatch`，aarch64 以 `OS01_HAS_NET` 门控，x86_64 保留当前表。aarch64 SVC 继续从 x8 取号、x0–x5 传参、x0 返回；共用 UAPI 编号和 libc 包装。

| 编号 | syscall | 编号 | syscall |
| --- | --- | --- | --- |
| 52 | socket | 59 | setsockopt |
| 53 | bind | 60 | getsockopt |
| 54 | connect | 61 | getsockname |
| 55 | listen | 62 | getpeername |
| 56 | accept | 63 | getifaddr |
| 57 | sendto | 64 | shutdown |
| 58 | recvfrom | | |

所有网络项在 aarch64 精简自测的 SVC 层返回 `-ENOSYS`。产品无网卡时，网络表项仍存在，合法的 `socket(AF_INET, SOCK_STREAM, 0)` 返回 `-ENETDOWN`，libc 对应 `-1/ENETDOWN`。服务在 `NET_STARTING` 时也允许该返回值。产品和自测都保留 `SYS_arch_prctl` 的 aarch64 缺项。复用现有 socket 用户拷贝、错误映射和 fd 操作。

## 启动与状态

1. `device-boot` 先初始化 `net_device` 注册表，`virtio-net-mmio` 通过现有 STORAGE 阶段依赖后注册。通过包含 `virtio-net-mmio: eth0 @` 和 `irq_mode=` 的驱动日志确认设备来源与模式。注册表初始化沿用子系统顺序保证。
2. `kernel_start_userspace()` 先创建并注册 PID 1，再从 boot creation window 内调用 `boot_services_prepare()` → `net_lwip_init()` → `net_lwip_start()`。保留 lwIP 的 per-CPU protection 初始化，沿用现有调度器接手流程。PID 1 可以先于 tcpip ready 执行，启动不等待 DHCP 租约。
3. lwIP 从注册表取得同一个 `eth0`，用现有适配层建立并启用 `netif`，调用 `dhcp_start()`。串口需有包含实际网卡名的成功建接口记录与 DHCP 调用结果，来自实际完成的操作。DHCP 非 `ERR_OK` 记告警并维持原有静态地址回退。tcpip 线程已运行且有成功建立的 adapter 时方可报告 `NET_ONLINE`；该状态独立于 DHCP 结果。
4. 没有注册网卡时现有启动入口走无设备分支，状态为 `NET_OFF`，正常挂载根盘并启动用户态。保留现有 RX mailbox/定时器、IRQ handler 和 `net_device_ops` 边界。共享启动、lwIP、VFS 修改保持架构中立。

## 验收

- **构建和分派。** 构建 aarch64 产品及精简自测 ELF。从真实构建参数和符号验证开关与实现同时出现或消失。宿主测试逐项验证产品组 13 项的名称、分派目标及完整参数传递，精简组 13 项缺席，x86_64 表和 aarch64 非网络组保持既有契约。运行 aarch64 M4 EL0 自测验证真实 SVC 的网络缺项与自测启动。
- **有网卡启动。** 用产品 ELF、独立可写磁盘、`SMP=1` 和 modern virtio-net MMIO 起 QEMU。串口有 MMIO `eth0` 注册、PID 1 创建、同一 `eth0` 的 `netif` 建立、该接口的 `dhcp_start()` 返回 `ERR_OK` 以及 stack online。由 online 的既有双条件证明 tcpip 线程已运行与 netif 已发布。所有证据来自同一次启动，`eth0` 注册早于 netif 建立，PID 1 创建早于 lwIP 启动。
- **EL0 socket fd。** 在同次启动执行一个 aarch64 产品态探针。使用 `SYS_getifaddr` 在有界时间内确认取得 QEMU DHCP 租约，地址显式配置为区别于静态回退的 `10.0.2.20`。连接 `10.0.2.2` 上的临时本地 TCP 服务，分别验证常规 fd `write`、`read` 与精确应答字节。服务收到完整请求后才发送应用数据。探针使用 `fcntl(F_SETFL, flags | O_NONBLOCK)` 和 `F_GETFL`，在发送请求前验证空读返回 `-1` 且 `errno == EAGAIN`，零超时 `poll(POLLIN)` 返回 0。连接后同时覆盖 `POLLOUT`，发出请求后由有界 `poll(POLLIN)` 观察可读。请求和应答结合 `poll` 在同一个绝对截止时间内处理短写、短读和 `EAGAIN`。完成后 `close` 并立即校验同一 fd 的读取返回 `EBADF`，`poll` 报告 `POLLNVAL`。宿主记录收到的请求与发出的应答，串口记录探针断言和最终结果。
- **无网卡降级。** 同一产品 ELF 在 `AARCH64_NET=off` 下使用独立镜像进入 PID 1 和串口 shell。同一探针以无网卡模式校验 `socket` 的 `ENETDOWN`；串口出现无设备跳过协议栈的证据。
- **回归。** 宿主测试、静态审计、aarch64 栈帧审计及 x86_64 网络 E2E 作为共享路径回归。测试产物独立于普通产品镜像，保留完整串口、宿主 TCP 服务日志和实际启动参数。超时、QEMU 提前退出或内核 fatal 均为失败。
- **文档。** 实际验收通过后同步 `docs/arch.md` 的当前能力（产品网络门为 1、自测为 0、QEMU 网卡显式开启），在 `docs/roadmap.md` 记录任务 2 的完成状态和任务 3 的剩余验收。
