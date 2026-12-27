# 网络栈 — lwIP + 驱动 + socket

> 本文档归集网络子系统已完成工作的实施总结。网络调试经验单独收录于 `docs/lwip-debugging-experience.md`。

---

## lwIP 网络栈 + E1000 驱动（已完成，合并于 7416f40）

**状态:** 已合并到主线。具备 lwIP 2.2.1、E1000/virtio-net、DHCP/DNS、TCP/UDP socket、IPv4 非阻塞 TCP connect + `SO_ERROR`、poll/select 网络就绪通知、HTTP wget、匿名与命名 `AF_UNIX` 流式 socket + `SCM_RIGHTS`/`memfd_create`，以及 x86_64 上经 BusyBox 内建 TLS 的 HTTPS wget 端到端验收；os01-packages 的 curl 配方已启用 mbedTLS HTTPS 后端并合入 `ca-certificates`，兼容/常规镜像已纳入 `/bin/curl` 与默认 CA bundle，双架构受控 HTTPS/TLS QEMU 验收已闭环（CURL-5/CURL-6，2026-12-27）。

| 任务 | 工作量 | 借鉴 |
|------|--------|------|
| lwIP 移植到内核 | ✅ | tcpip_thread + OS01 sys_arch |
| E1000/virtio-net 驱动 | ✅ | PCI、MSI-X、IRQ RX 缓冲 |
| socket syscall 层 | ✅ | TCP/UDP、DNS、shutdown、非阻塞 connect/`SO_ERROR`、部分读缓存 |
| poll/select 网络集成 | ✅ | `FD_SOCKET` readiness 回调 |
| HTTPS/TLS | ✅（x86_64 BusyBox；curl 双架构） | BusyBox 内建 TLS；`wget_https` 从 host TLS fixture（TLS 1.2 + AES128-GCM）下载已知 payload；curl 8.24.0 + mbedTLS 3.6.2 在双架构 QEMU 验证默认 CA/`--cacert` 成功及未知 CA/主机名不匹配/过期证书失败（CURL-5/6） |
| `AF_UNIX` 流式 socket | ✅（流式） | 匿名 `socketpair` + 命名 `AF_UNIX` + `SCM_RIGHTS`/`memfd_create`；抽象地址与 `SOCK_DGRAM` 待后续 |

**收益:** 网络栈是从"玩具 OS"到"可用 OS"的最大一步。

网络栈在双架构上均已纳入 QEMU 自动化回归（`SUITE=network` / `test-aarch64-network`），覆盖 DHCP、DNS、TCP/UDP、非阻塞 connect、shutdown 与 wget 成功/停滞路径。

---

## 匿名 AF_UNIX 流式 socketpair（2026-12-13 首版）

`SYS_socketpair = 89` 返回一对 `FD_UNIX_SOCKET`，每对持有两条有界环
（`UNIX_RING_SIZE = 4096`）、独立的半关闭位与等待队列。它只依赖 VFS 与调度：
产品配置即使 `ARCH_ENABLE_LWIP=0` 也提供 `socketpair` 与本地
`sendto/recvfrom/shutdown`；`socket()` 只接受 `AF_INET`，其它域在就绪检查前返回
`EAFNOSUPPORT`，无 IPv4 后端时合法 `AF_INET` 返回 `ENETDOWN`。

- 支持 `SOCK_STREAM` 与 `SOCK_STREAM | SOCK_NONBLOCK`，protocol 0；非阻塞标志落在
  open file description 上，`dup` 共享、两端独立（`fcntl` 验证）。
- 每端 `read/write`、`readv/writev`、`send/recv`（flags 0）、`poll/select`、
  `dup/dup2/fork/exec`、`close`；`fstat` 报 `S_IFSOCK | 0600`，`/proc/self/fd`
  显示 `socket:[?]`。
- `SHUT_WR` 后排空已发字节再给 EOF；`SHUT_RD` 让本地读 EOF、对端写 `EPIPE`；
  `SHUT_RDWR` 幂等；两方向都永久关闭时 poll 报 `POLLHUP`，对端停止接收报
  `POLLERR`。
- 事务式建对：两个槽位先预留（对查找/分配/dup/fork 不可见，`dup2` 覆盖预留目标得
  `EBUSY`），copyout 成功后在单次锁内发布；失败撤销预留且不取文件引用。

**首版范围外**：命名与抽象地址、数据报、辅助消息、`SOCK_CLOEXEC`、Linux 兼容表映射、
`getsockname/getpeername/setsockopt` 的本地语义。aarch64 冻结自测表继续隐藏
52–64 与 89。

---

## 网络正确性加固（已完成）

| 项 | 内容 | 日期 |
|----|------|------|
| 网络正确性加固 | DNS 超时、端口字节序、部分读缓存、shutdown、UDP readiness、响应 hang | 08-12~08-15 |
| E1000 RX ring 所有权串行化 | tcpip 线程独占硬件 ring 消费，IRQ 仅 ack + wake | 08-16 |
| DHCP ACD 关闭 | `LWIP_DHCP_DOES_ACD_CHECK=0`，消除 ~10.6s ACD 竞态导致的偶发不绑定 | 08-16 |
| 网络回归 harness | `make test-network` + `OS01_TCP_ECHO_DELAY_MS` delayed-reply + 20/20 no-delay + 10/10 delay250 cohort | 08-16 |
| IPv4 非阻塞 TCP connect 与 `SO_ERROR`（CURL-1） | `connect()` 返回 `EINPROGRESS`；`NETCONN_EVT_ERROR` 映射 `ECONNREFUSED`，`getsockopt(SOL_SOCKET, SO_ERROR)` 一次性读取并清零；双架构 `tcp_nonblock` 探针覆盖成功/拒绝/超时 | 12-23 |
| 双架构同步 IPv4 DNS 验收（CURL-2） | 隔离 QEMU 以太网 DHCP/ARP/DNS 夹具 + `test-curl-dns`；libc `getaddrinfo()` 覆盖 IPv4 字面量、A 记录、NXDOMAIN 与无应答超时（5005 ms）；双架构 `testd` schema-v2 PASS | 12-25 |
| 双架构 HTTP/1.1 CLI 验收（CURL-3） | os01-packages curl 8.24.0 static PIE HTTP-only 配方；`test-curl-http` 验证 `curl --version`、IP/域名下载、`-L` 重定向、拒绝连接与连接超时；双架构 schema-v2 PASS | 12-25 |

---

## 网卡驱动面现状（2026-12-11 复核）

OS01 的网卡一律经 `struct net_device` / `net_device_ops`（`kernel/include/net/device.h`、
`kernel/net/device.c`）接入 lwIP——驱动实现 `xmit` / `poll_rx` / `get_link` / `stop`
与可选的 `get_irq_count` 诊断计数，由 `kernel/net/lwip.c` 完成 lwIP `netif` 适配。

| 驱动 | 架构 / 接入 | 位置 | 状态 |
|------|-------------|------|------|
| E1000 | 双架构（架构中立），PCI + MSI-X/INTx | `kernel/driver/e1000.c` | 已在用，2026-12-13 ABS-S7 迁入中立目录并接入 `pci_map_bar_mmio()` / `arch_irq_register_gsi()` |
| virtio-net（PCI legacy） | x86_64，PCI | 附着 `kernel/arch/x86_64/driver/virtio-net.c`，协议在 `kernel/driver/virtio_net_core.c` | 已在用，2026-12-08 迁到跨架构 MSI/MSI-X API；2026-12-12 改走共用核心 |
| virtio-net（virtio-mmio） | aarch64，MMIO | 附着 `kernel/driver/virtio_net_mmio.c`，协议在 `kernel/driver/virtio_net_core.c` | 已在用（QEMU `virt` 首期网络栈闭环）；2026-12-12 改走共用核心 |
| **Cadence GEM / MACB** | aarch64 / RPi 5，RP1 PCIe BAR1 | 中立 `kernel/driver/cadence_gem.c` + `kernel/arch/aarch64/driver/rp1_eth.c` | **2026-12-13 RPi5 真机取证闭环**（`irq_mode=msix`、`timer_rx_frames=0`、8 MiB 往返 SHA256 一致） |
| **TC956x / QPS615** | aarch64 / Dragon Q8B，PCIe BAR0（桥配置 / TAMAP）+ BAR4（SFR / GPIO） | 中立 `kernel/driver/dwxgmac.c`（Synopsys XGMAC v3.01a）+ `kernel/driver/tc956x_net.c` + QCA8081 PHY | **2026-12-12 Dragon Q8B 真机取证闭环**（`irq_mode=poll` 属设计内轮询、8 MiB 往返 SHA256 一致；余 RX 轮询节奏与 MSI-X / ITS 升级） |

**Cadence GEM 驱动要点**（详见 [`../driver/driver.md`](../driver/driver.md#rpi5-板载千兆网卡cadence-gem--macb2026-12-09)
与设计 spec [`../superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md`](../superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md)）：

* 协议层（描述符环、MDIO / PHY 状态机、`net_device_ops`）上提为架构中立 `kernel/driver/cadence_gem.c`，
  板级部分（DTB 解析、BAR1 与入站 DMA 窗口校验、`rp1_irq` MSI-X 接入）留在 aarch64 侧。
* 非一致 DMA 用「RX 缓存行批量哨兵 + TX 同缓存行独占提交」协议解决，不改 `MAIR_EL1`。
* 新增运行时链路变更通道 `net_device_set_link()`——此前 lwIP 只在启动时按 `link_up` 调一次
  `netif_set_link_up()`，PHY 掉线 / 恢复无法反映到 lwIP。

**TC956x / QPS615 驱动要点**（详见 [`../driver/driver.md`](../driver/driver.md#dragon-q8b-pcie-网卡tc956x--qps6152026-12-11)
与设计 spec [`../superpowers/specs/2026-12-11-dragon-q8b-qps615-nic-design.md`](../superpowers/specs/2026-12-11-dragon-q8b-qps615-nic-design.md)）：

* Synopsys XGMAC v3.01a 协议层（描述符环、TAMAP 翻译、MDIO）上提为架构中立 `kernel/driver/dwxgmac.c`，
  芯片层 `kernel/driver/tc956x_net.c` 只处理 TC956x 特有寄存器（PF0/PF1 顺序、芯片级 SFR、XPCS、PHY 复位）。
* 平台 MMIO 访问经 ops 注入（`bar0_*` / `bar4_*`），内核侧由 `kernel/arch/aarch64/bus/pci.c` 的
  `pcie_prepare_tc956x_bars()` 预映射 BAR0/BAR4——UEFI 侧负责采集 PCI BAR。
* 走 UDM PCI 驱动注册路径（首个按 UDM 生产接线路线接入的新驱动）。


**virtio-net 共用协议核心（2026-12-12，DUP-5）**

* 协议层（vring 描述符/avail/used、RX 快照与 pbuf 交付、TX 页所有权与 used-id 回收、
  `net_device_ops`、stop 状态机与在途引用）上提为架构中立 `kernel/driver/virtio_net_core.c`
  （接口 `kernel/include/driver/virtio_net_core.h`，环类型与屏障 helper 在 `kernel/include/bus/virtio/vring.h`）。
  核心不含任何 PCI/MMIO 寄存器偏移、I/O 端口操作或按架构的条件编译。
* 两个附着文件只保留传输差异：PCI legacy 在 `kernel/arch/x86_64/driver/virtio-net.c`（BDF 探测、
  MSI-X/MSI/INTx 降级、冲突观测），virtio-mmio 在 `kernel/driver/virtio_net_mmio.c`（槽位发现、
  reset/feature 握手、环分配与发布、经 `arch/virtio_mmio_*` facade 的中断归属、拆解顺序）。
* 传输差异一律经 `struct virtio_net_profile` 表达：PCI 为 10 字节头 / RX 载荷 1599 / poll 上限 64 /
  保留一个 TX 槽 / poll 返回已消费数 / 不上报 IRQ 计数；MMIO 为 12 字节头 / RX 载荷 1600 /
  poll 上限 16 / TX 用满全部槽 / poll 返回已交付数 / 上报 IRQ 计数。
* 目前实际支持的传输即上述两条：x86_64 PCI legacy 与 aarch64 virtio-mmio；两者共用同一份协议实现。
* 验收入口：宿主用例 `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES='test_virtio_net_instances test_virtio_net_mmio'`
  （场景 `net.virtio.net_instances` 与 `net.virtio.mmio_core`），x86 拓扑回归 `make PROFILE=x86_64-clang test-qemu SUITE=driver-model`，
  x86 网络回归 `make PROFILE=x86_64-clang test-qemu SUITE=network`，aarch64 常规回归 `make PROFILE=aarch64-clang test-aarch64-network` 默认跑单核中断模式 `up-irq`。
  修改 virtio-mmio、中断回退或多核收发时，按需指定 `AARCH64_NET_E2E_CASE=up-poll` 或 `AARCH64_NET_E2E_CASE=smp-irq`，用 `AARCH64_NET_E2E_CASE=all` 跑全部三种模式。
  设计 spec 见 [`../superpowers/specs/2026-12-12-dup-5-virtio-net-core-design.md`](../superpowers/specs/2026-12-12-dup-5-virtio-net-core-design.md)。

**roadmap 归属**：P2「aarch64 网络栈后续 / aarch64 SSH 登录验证」已于 2026-12-27 闭环：
两块真机网卡驱动与 IRQ / DMA 取证（RPi 5 `rp1-eth` MSI-X 2026-12-13、Dragon Q8B `tc956x` Poll 2026-12-12）
及 QEMU 端口转发（默认 `127.0.0.1:2222 -> :22`）下的 aarch64 自动化 SSH 登录（`make PROFILE=aarch64-clang test-aarch64-ssh`）
均已验证通过，验收记录见 [`../superpowers/reports/2026-12-27-aarch64-ssh-login.md`](../superpowers/reports/2026-12-27-aarch64-ssh-login.md)。

## 网络相关依赖链（规划中，见 roadmap P5）

```
P5: socket ✅ → AF_UNIX 流式 socketpair ✅（2026-12-13）+ 命名 AF_UNIX ✅ + SCM_RIGHTS/memfd_create ✅（余抽象地址、SOCK_DGRAM）
    CURL-1 ✅ IPv4 非阻塞 TCP connect + SO_ERROR（2026-12-23）→ CURL-2 ✅ 双架构同步 IPv4 DNS 验收（2026-12-25）→ CURL-3 ✅ 配方与双架构 HTTP/1.1 验收（2026-12-25）→ CURL-4 ✅ 目标依赖锁定与缓存键
    CURL-5 ✅ / CURL-6 ✅：os01-packages mbedTLS HTTPS 后端 + ca-certificates 与镜像 `/bin/curl`/CA bundle；双架构 QEMU 受控 HTTPS/CA 与最小 mbedTLS 探针验收（`test-curl-tls`，2026-12-27）
    BusyBox 内建 TLS ✅ → HTTPS wget E2E ✅（x86_64，2026-12-13；aarch64 BusyBox wget HTTPS 按需验证）
```
