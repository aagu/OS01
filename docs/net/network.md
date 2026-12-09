# 网络栈 — lwIP + 驱动 + socket

> 本文档归集网络子系统已完成工作的实施总结。网络调试经验单独收录于 `docs/lwip-debugging-experience.md`。

---

## lwIP 网络栈 + E1000 驱动（已完成，合并于 7416f40）

**状态:** 已合并到主线。具备 lwIP 2.2.1、E1000/virtio-net、DHCP/DNS、TCP/UDP socket、poll/select 网络就绪通知和 HTTP wget。

| 任务 | 工作量 | 借鉴 |
|------|--------|------|
| lwIP 移植到内核 | ✅ | tcpip_thread + OS01 sys_arch |
| E1000/virtio-net 驱动 | ✅ | PCI、MSI-X、IRQ RX 缓冲 |
| socket syscall 层 | ✅ | TCP/UDP、DNS、shutdown、部分读缓存 |
| poll/select 网络集成 | ✅ | `FD_SOCKET` readiness 回调 |
| HTTPS/TLS | ⏳ | mbedTLS 已引入，尚未集成到 BusyBox wget |

**收益:** 网络栈是从"玩具 OS"到"可用 OS"的最大一步。

下一步重点不是继续堆 socket API，而是把 DNS、TCP、UDP、DHCP 和 wget 的成功路径纳入稳定的 QEMU 自动化回归。

---

## 网络正确性加固（已完成）

| 项 | 内容 | 日期 |
|----|------|------|
| 网络正确性加固 | DNS 超时、端口字节序、部分读缓存、shutdown、UDP readiness、响应 hang | 08-12~08-15 |
| E1000 RX ring 所有权串行化 | tcpip 线程独占硬件 ring 消费，IRQ 仅 ack + wake | 08-16 |
| DHCP ACD 关闭 | `LWIP_DHCP_DOES_ACD_CHECK=0`，消除 ~10.6s ACD 竞态导致的偶发不绑定 | 08-16 |
| 网络回归 harness | `make test-network` + `OS01_TCP_ECHO_DELAY_MS` delayed-reply + 20/20 no-delay + 10/10 delay250 cohort | 08-16 |

---

## 网卡驱动面现状（2026-12-09 复核）

OS01 的网卡一律经 `struct net_device` / `net_device_ops`（`kernel/include/net/device.h`、
`kernel/net/device.c`）接入 lwIP——驱动实现 `xmit` / `poll_rx` / `get_link` / `stop`
与可选的 `get_irq_count` 诊断计数，由 `kernel/net/lwip.c` 完成 lwIP `netif` 适配。

| 驱动 | 架构 / 接入 | 位置 | 状态 |
|------|-------------|------|------|
| E1000 | x86_64（架构专属），PCI + MSI-X | `kernel/arch/x86_64/driver/e1000.c` | 已在用，2026-12-08 迁到跨架构 MSI/MSI-X API |
| virtio-net（PCI legacy） | x86_64，PCI | `kernel/arch/x86_64/driver/virtio-net.c` | 已在用，2026-12-08 迁到跨架构 MSI/MSI-X API |
| virtio-net（virtio-mmio） | aarch64，MMIO | `kernel/driver/virtio_net_mmio.c` | 已在用（QEMU `virt` 首期网络栈闭环） |
| **Cadence GEM / MACB** | aarch64 / RPi 5，RP1 PCIe BAR1 | 中立 `kernel/driver/cadence_gem.c` + `kernel/arch/aarch64/driver/rp1_eth.c` | **2026-12-09 落地**，真机 IRQ / DMA 取证待做 |

**Cadence GEM 驱动要点**（详见 [`../driver/driver.md`](../driver/driver.md#rpi5-板载千兆网卡cadence-gem--macb2026-12-09)
与设计 spec [`../superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md`](../superpowers/specs/2026-12-09-rpi5-rp1-macb-nic-design.md)）：

* 协议层（描述符环、MDIO / PHY 状态机、`net_device_ops`）上提为架构中立 `kernel/driver/cadence_gem.c`，
  板级部分（DTB 解析、BAR1 与入站 DMA 窗口校验、`rp1_irq` MSI-X 接入）留在 aarch64 侧。
* 非一致 DMA 用「RX 缓存行批量哨兵 + TX 同缓存行独占提交」协议解决，不改 `MAIR_EL1`。
* 新增运行时链路变更通道 `net_device_set_link()`——此前 lwIP 只在启动时按 `link_up` 调一次
  `netif_set_link_up()`，PHY 掉线 / 恢复无法反映到 lwIP。

**roadmap 归属**：P2「真机联网」项据此收窄为剩余真机取证（Dragon Q8B 侧仍缺网卡驱动），
底账见 [`../roadmap.md`](../roadmap.md#aarch64-网络栈接入)。

## 网络相关依赖链（规划中，见 roadmap P5）

```
P5: socket ✅ → AF_UNIX/socketpair（原 P2#11）
    mbedTLS ✅ → HTTPS/TLS（BusyBox wget，原 P2#10）
```
