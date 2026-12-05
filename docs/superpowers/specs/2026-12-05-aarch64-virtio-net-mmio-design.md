# AArch64 virtio-net MMIO 接入（roadmap P2「aarch64 网络栈接入」1B）设计方案

**状态**：v3（已按第二轮评审意见修订，待审阅后进入实施计划）
**日期**：2026-12-05
**适用架构与目标仓库**：AArch64（`/home/aagu/OS01`，OS01 内核）；x86_64 仅承担编译覆盖，不改变运行期行为
**关联文档**：[roadmap 1B](../../roadmap.md#aarch64-网络栈接入) · [arch.md 缺口 1](../../arch.md#缺口-1网络栈接入os01_has_net-01) · [subsys 注册规范](../../subsys/subsys.md)

---

## 0. 修订记录（v1 → v2）

| # | 评审意见 | v2 落地位置 | 处置 |
|---|---|---|---|
| P1-1 | `-M virt,virtio-mmio.force-legacy=off` 在本机 QEMU 11.1.4 报 `Property 'virt-11.1-machine.virtio-mmio' not found` | §2.6、§5.1、§6 | 改用独立的 `-global virtio-mmio.force-legacy=off`（已实测可启动） |
| P1-2 | modern 报文头恒为 12 字节（含 `num_buffers`）；v1 §3.4 探测步骤 3 的 `want_hi` 误传位序号 32 | §1.2、§2.2、§3.2、§3.4 | 头结构 / TX 长度 / RX 偏移与长度校验统一 12 字节；`want_hi = VIRTIO_F_VERSION_1_WORD`。TX 的 `num_buffers` 取值见 §0.1 第 2 条（v2 误写为 1，v3 更正为 0） |
| P1-3 | 失败矩阵先释放环/缓冲/实例再复位设备 | §1.3、§3.2、§3.4、§4、§6 | 停止提交 → 屏蔽并同步已持有 IRQ → 写 `status=0` 并限时等读回 0 → 确认后才释放；超时保留设备可能访问的内存、实例退出服务（1B 自行处置） |
| P1-4 | split virtqueue 提交/回收规则缺失 | §3.2、§3.4 | 写 `avail->ring` → 屏障 → 发布 `idx` → notify；RX 回补写当前可用环槽；TX 按 `used_elem.id` 回收；队列尺寸取 2 的幂 |
| P2-1 | GIC handler 的 `param` 只带实例指针，回调存储与所有权不明 | §2.4、§3.3、§3.4 | 门面自建 INTID→通用回调表（含在途同步与所有权位）；仅注销自己取得的 handler；驱动 `irq_owned` + 回滚顺序 |
| P2-2 | 任务 2 翻开 `OS01_HAS_NET` 后 `net_device_init()` 的 `memset` 可能清掉已注册网卡 | §3.4、§3.6、§5.2、§6 | `register_subsys_deps(..., requires={"device-boot"})` + 启动日志顺序断言；「lwIP 启动仍能看到 MMIO 网卡」列为任务 2 阻塞验收项（1B 不翻 `OS01_HAS_NET`，无法自证） |

### 0.1 修订记录（v2 → v3）

| # | 评审意见 | v3 落地位置 | 处置 |
|---|---|---|---|
| P1-1 | `s_irq_lock` 零初始化等于「已加锁」（aarch64 `spinlock_T` 以 1 表示解锁，见 `kernel/include/arch/aarch64/spinlock.h:35-55`），首次 `spin_lock_irqsave()` 会在关中断状态下死等；实例 `tx_lock` 也未显式初始化 | §3.3、§3.4 | `s_irq_lock` 静态初始化为 `{ 1UL }`；探测时在发布实例前显式 `spin_init()` 三个锁（`tx_lock` / `rx_lock` / `op_lock`） |
| P1-2 | modern 头仍为 12 字节，但 TX 的 `num_buffers` 必须写 0（Virtio §5.1.6.2.1） | §0、§2.2、§3.4 | TX 写 `num_buffers = 0`；只有 RX 才校验设备写入的值 `== 1`。v2 引用的是设备侧（tun）证据，方向用反了，此处更正 |
| P1-3 | 启动日志顺序：`net: registered eth0` 在子系统 init 内打印，框架在 init 返回后才打 `... ok`（`kernel/subsys/subsys.c:358-370`） | §3.6、§5.2 | 断言改为 `device-boot ... ok` → `net: registered eth0` → `virtio-net-mmio ... ok` |
| P2-1 | 裸写 `stopped = true` 挡不住已通过检查的在途 `xmit`/`poll_rx`；teardown 返回 `void` 无法把复位超时传给 `stop()`；`poll_rx` 返回 `unsigned`，不能返回 `-ENODEV` | §3.4、§4 | 增加 op 闸门（`stopping` + `active_ops`）与排空；`teardown()` 返回 `int`（0 / `-ETIMEDOUT`），`stop()` 据此返回 `DEVICE_UNSAFE`；`poll_rx` 在闸门关闭时返回 0 帧 |
| P2-2 | `in_flight` 从 trampoline 入口才开始计数；另一 CPU 已从 GIC 表取到旧 `(fn, param)` 但尚未进入 trampoline 时，release 会看到 0 并回收槽位，同一 INTID 随即重注册就可能让旧派发调到新回调 | §2.4、§3.3 | 引入单调递增、**从不复用**的代次（generation）令牌：trampoline 同时校验 `gen`/`intid`/`live`，不匹配直接丢弃；注册、释放与「使能失败回滚」都遵守同一约束 |
| P2-3 | 共享 API 只有 32 位访问；MAC/STATUS 读取与 IRQ ACK 契约不完整 | §3.2、§3.4 | 补 `read8`/`read16`/`config_generation`；MAC 用 8 位读、STATUS 用 2 字节对齐读，并用 `ConfigGeneration` 前后比对重试；handler 只 ack 已定义位（`0x3`），未定义位忽略并限频告警 |

---

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **在 QEMU `virt` 上通过 virtio-mmio 接入一块 virtio-net 网卡**：识别 `MAGIC/VERSION/DEVICE_ID`，完成 modern（v2）特性协商，读 MAC，建立 RX/TX 两条 split virtqueue，完成 DMA 缓冲与内存屏障，并注册 `struct net_device`。
2. **复用 virtio-blk 已验证的 MMIO 接入基础**：把 `kernel/driver/virtio_blk.c` 里的 virtio-mmio 传输层（寄存器映射、status/feature、环页分配、modern/legacy 队列建立、notify、中断 ack）抽成共享单元，virtio-blk 与 virtio-net 共用；`virtio_blk.c` 的可观察行为不变。
3. **驱动保持架构中立**：槽位枚举与早映射继续走 `<arch/virtio_mmio.h>` 门面；GIC SPI 注册经新增的门面 IRQ 钩子，aarch64 在 `kernel/arch/aarch64/driver/virtio_mmio.c` 提供强覆盖。
4. **失败可回收、缺设备可启动**：任一阶段失败都按「停止提交 → 屏蔽并同步 IRQ → 复位并等读回 0 → 释放」的顺序回收，继续探测下一槽位；无网卡或探测失败不阻断启动。
5. **中断路径就位**：注册 GIC SPI，handler 读 `INTERRUPT_STATUS` → 写 `INTERRUPT_ACK` → `sys_mbox_wake()` 唤醒 tcpip 线程；注册失败退回纯轮询。轮询始终是权威收包路径。
6. **本轮验收以启动日志断言为准**：网卡与 virtio 根盘共存、缺网卡正常启动、子系统初始化顺序。报文级双向收发证据按用户决定留到任务 2/3。

### 1.2 非目标（本轮明确不做）

- 不翻 `OS01_HAS_NET`（仍为 0）、不开放 13 项 socket syscall、不调用 `net_lwip_start()`、不建立 lwIP `netif`——属任务 2。
- 不移植网络 E2E（`SUITE=network` 等价验收、DHCP `10.0.2.20`、`hostfwd`、`/bin/nettest`）——属任务 3。
- 不实现 legacy（v1）virtio-mmio 的 **net** 路径：QEMU 侧显式 `virtio-mmio.force-legacy=off`。共享传输层仍保留 v1 队列建立给 virtio-blk。
- 不协商 `VIRTIO_NET_F_MRG_RXBUF` / `CSUM` / `GUEST_CSUM` / `GUEST_TSO4` / `GUEST_UFO` 等卸载特性。但 **modern（`VIRTIO_F_VERSION_1`）下报文头恒为 12 字节**（`struct virtio_net_hdr_mrg_rxbuf`，含 2 字节 `num_buffers`），与是否协商 `MRG_RXBUF` 无关（证据见 §2.2）；因未协商 `GUEST_TSO4`/`GUEST_UFO`，RX 缓冲不需要规范要求的 65562 字节大缓冲。
- 不做多队列、链路状态变化通知（`VIRTIO_NET_F_STATUS` 仅用于 `get_link` 读取）、卸载或 TSO。
- 不新增宿主测试与 QEMU MODE（用户选择「仅启动日志断言」）。

### 1.3 设计原则

- **架构中立优先**：驱动放 `kernel/driver/`，硬件差异只经 `<arch/virtio_mmio.h>` 门面；不引入 x86 专属头或 `inl/outl`。
- **共享层零语义扩张**：共享传输层只搬寄存器/环的机械操作，不含 blk/net 语义；`virtio_blk.c` 的日志、容量读取、块设备注册保持原样。
- **失败即回收，且先复位后释放**：所有分配点成对释放；顺序固定为「停止提交 → 屏蔽并同步已持有的 IRQ → 写 `status = 0` 并**限时等待读回 0** → 确认后才释放环/缓冲/实例」。读回超时说明设备可能仍在 DMA，此时**保留**设备可能访问的内存并让该实例退出服务（1B 自行处置，不推给任务 2）。
- **环操作遵循 split virtqueue 规范**：先写 `avail->ring` 条目，再经屏障发布 `avail->idx`，最后 notify；完成一律按 `used->elem[].id` 回收；队列尺寸为 2 的幂。
- **只注销自己取得的东西**：GIC handler、IRQ 使能、回调表项都带所有权标记，只有成功取得的路径才回滚/注销。
- **日志走 `log_info/log_warn/log_err`**（`docs/log/log.md`），不用 `serial_printk` / `color_printk`。
- **不触碰既有门禁**：`OS01_HAS_NET`、`qemutests/test_boot_facade_headers.py:163` 的静态断言、aarch64 自测变体的「关闭网络」约定全部保持。

---

## 2. 现状与约束（源码核实）

### 2.1 virtio-blk 的 MMIO 接入基础（复用起点）

- 门面 `kernel/include/arch/virtio_mmio.h:16-32`：`struct arch_virtio_mmio_slot { uint64_t base; uint32_t irq; }` 与三个钩子 `arch_virtio_mmio_map_early()` / `_slot_count()` / `_slot_get()`。
- aarch64 强覆盖 `kernel/arch/aarch64/driver/virtio_mmio.c`：`aarch64_virtio_mmio_prepare()`（:33-108）在 SMP 前把每个 DTB 槽位的 `[base, base+0x200)` 以 2 MiB `Device-nGnRnE` 块映射进 TTBR1（并做 RAM 重叠与 handoff 校验）；`arch_virtio_mmio_slot_get()`（:120-131）把 DTB 的 `spi` 填进 `out->irq`。
- DTB 槽位 `kernel/include/arch/aarch64/dtb.h:22-26`：`struct aarch64_virtio_mmio_slot { uint64_t base; uint32_t spi; }`（`spi` 为 GIC SPI INTID = 32 + DTB nr，0 表示未知）；访问器 `dtb_virtio_mmio_count()` / `dtb_virtio_mmio_get()`（:76-78）。
- `kernel/driver/virtio_blk.c` 现有传输层：寄存器映射（:49-73）、status/feature 常量（:75-87）、vring 读写助手（:124-139）、环页分配 `alloc_ring_page()`（:142-151）、modern 队列建立（:282-325）、legacy 队列建立（:327-378）、探测与协商（:380-477）、`virtio_blk_init()` 遍历槽位（:479-507）、子系统注册（:509-521，`SUBSYS_PHASE_STORAGE`，**non-OPTIONAL**）。弱默认 `arch_virtio_mmio_*` 桩也在此文件（:31-47）。
- 传输特征：modern 队列 = 3 个独立 4 KiB 页（desc/avail/used）+ `QUEUE_READY`；legacy 队列 = `alloc_pages(ZONE_NORMAL, 2, 0)` 两页区域 + `QUEUE_ALIGN`/`QUEUE_PFN`；完成靠轮询 `used->idx`（`__atomic_load_n(ACQUIRE)`）。
- **提交范式已是规范顺序**（`virtio_blk_transfer()`，:196-201）：`vring_store16(&avail->ring[aidx % queue_size], d0)` → `__atomic_store_n(&avail->idx, aidx + 1, RELEASE)` → 写 `VMMIO_QUEUE_NOTIFY`。共享层与 net 驱动沿用这一范式。
- blk 的队列尺寸：`VIRTIO_BLK_QUEUE_SIZE 64`（2 的幂），`qsz = min(QUEUE_NUM_MAX, 64)`（:290、:332），`qsz < 3` → `-ENODEV`；描述符链每条 3 个（`chains = qsz / 3`）。
- blk 的既有失败处置（**1B 不改**）：探测失败路径只 `free(d)`、不释放环页、不等 `status` 读回 0；`virtio_blk_init()` 里 `arch_virtio_mmio_map_early()` 失败返回错误。这些是既有行为，共享层重构不得改变它们（见 §6 后续项）。

### 2.2 既有 x86 virtio-net（形状参照，传输不可复用）

- `kernel/driver/virtio-net.c` 走 **PCI legacy IO-port** 传输（`inl/outl`，:31-38），`virtio_net_setup_hw()`（:93-174）演示了 reset → ACKNOWLEDGE/DRIVER → 特性协商（要求 `VIRTIO_NET_F_MAC`，可选 `VIRTIO_NET_F_STATUS`）→ 建 RX(0)/TX(1) 队列 → 预填 RX 缓冲 → `DRIVER_OK` → 读 MAC → notify 的完整顺序。
- `net_device_ops` 四回调形状（:242-331）：`poll_rx` 从 `used` 环取帧、剥报文头、`pbuf_alloc(PBUF_RAW,…,PBUF_POOL)` + `pbuf_take` 后 `net_receive(dev, p)`，再回收描述符并在 `count > 0` 时 notify RX；`xmit` 在 `tx_lock` 下先回收已用描述符、分配一页、前置报文头、`pbuf_copy_partial` 拷载荷、`arch_wmb()` 后推进 `avail->idx` 并 notify TX；`get_link` / `stop`（`stop` 写 `status=0` 并在复位失败时 `device_quarantine`）。
- 中断（:334-344、:430-447）：handler 只做「读 ISR → `sys_mbox_wake()`」，重活留给 tcpip 线程；注册失败则 `NIC_POLL`。
- **头长度口径**：x86 驱动走 legacy PCI，`virtio_net_hdr_t` 为 **10 字节**（`kernel/include/driver/virtio-net.h:104-116`，`VIRTIO_NET_HDR_SIZE 10`）。**modern virtio（`VIRTIO_F_VERSION_1`）恒使用 12 字节 `struct virtio_net_hdr_mrg_rxbuf`（`flags/gso_type/hdr_len/gso_size/csum_start/csum_offset` + `num_buffers`），与是否协商 `MRG_RXBUF` 无关**。**本驱动按 12 字节构造 TX 头、剥离 RX 头**；10 字节是 legacy 专用口径。
- **`num_buffers` 的方向性（v3 更正）**：
  - **TX（驱动写）**：规范 Packet Transmission 要求「`num_buffers` is set to zero. This field is unused on transmitted packets.」，驱动规范性条款为「The driver MUST set `num_buffers` to zero」。**驱动在 TX 头里写 0**。
  - **RX（设备写）**：未协商 `MRG_RXBUF` 时设备「MUST set `num_buffers` to 1」，驱动据此校验 `== 1`，否则丢帧。
  - v2 曾用 Linux `tun_vnet_hdr_from_skb()` 写 1 作为证据——那是**设备侧**（tun 朝 guest 写头，即 guest 的 RX 方向），不适用于驱动 TX，v3 已更正。证据：virtio-spec `device-types/net/description.tex`（Packet Transmission）、passt-dev 2026-03 线程、QEMU 修复 `c17ad4b11`「virtio-net: Fix num_buffers for version 1」。

### 2.3 net_device 契约与 lwIP 适配层

- `kernel/include/net/device.h:24-43`：`net_device_ops` 必须同时提供 `xmit` / `poll_rx` / `get_link` / `stop`；`struct net_device` 含 `name/mac/mtu/link_up/parent/ops/priv/adapter/present/last_error`。
- `kernel/net/device.c:25-106` `net_device_register()`：要求 ops 四回调齐全、MAC 非全零；注册表**惰性**调用 `net_device_init()`（:57-59），按槽位赋名 `eth%d`（:83），`mtu==0` 时补 1500，`dev->link_up = dev->ops->get_link(dev)`（:91），并打 `net: registered %s (MAC …, link %s)`。
- `kernel/net/device.c:18-23` `net_device_init()`：当前实现是 `memset(s_net_devices, 0, …)` + 置 `s_net_devices_initialized`——**不是幂等的清零语义**（重复调用会清掉已注册网卡）。`kernel/device/boot.c:104-106` 在 `OS01_HAS_NET` 下显式调用它（当前 `OS01_HAS_NET=0`，不编译进来）。
- `kernel/net/device.c:162-181` `net_receive()`：`dev->adapter == NULL` 时返回 `-ENETDOWN`。**1B 阶段 `OS01_HAS_NET=0`，`net_lwip_start()` 不会被调用**，因此没有任何 `netif` 绑定到 `adapter`——收包路径可运行但没有消费者，这正是「双向证据留到任务 2/3」的原因。
- `kernel/net/lwip.c:69-96`：适配层 `linkoutput` 调 `ndev->ops->xmit`；`net_lwip_start()`（:176-255）在 `net_device_count() > 0` 时为每个 `net_device` 建 `netif` 并 `dhcp_start()`。

### 2.4 aarch64 中断与日志

- GIC handler 注册：`gic_register_handler(intid, fn, param, name)`（`kernel/include/arch/aarch64/gic.h:132-135`，成功 0 / 越界 -1 / 该 INTID 已被占用 -2）、`gic_unregister_handler()`（成功 0 / 未注册 -3）、`gic_get_handler()`；SPI 使能 `gic_irq_configure(intid, enable, prio, targets)` / `gic_irq_configure_cpu(intid, enable, prio, cpu)`（:144-145，实现 `kernel/arch/aarch64/intr/gic.c:151-164` → `gic_driver.c:551-608`）。handler 签名 `void (*)(uint32_t intid, uint64_t param, pt_regs_t *regs)`（:17）。
- **屏蔽与所有权语义（v2 新增核实）**：`gic_irq_configure(_cpu)(intid, false, …)` 写 `GICD_ICENABLER` 停止递送（v3 SPI 走 `gicv3_spi_config` 的 ICENABLER 分支），**但屏蔽不等于同步**：已 ack 的 handler 可能仍在其它 CPU 上执行。handler 表 `handlers[intid]` 是**全局按 INTID 索引**（`gic_driver.c:820-870`），`param` 只是 64 位标量——门面必须自建 INTID→通用回调表；且**只有 `gic_register_handler` 返回 0 的路径才允许 `gic_unregister_handler`**，否则会卸掉别的设备的处理程序（`gic_unregister_handler` 成功即清 `fn`，不校验调用者身份）。
- **派发窗口（v3 新增核实）**：`gic_dev_dispatch()` 先 `gic_get_handler(intid, &param)` 取 `(fn, param)`，再调用 `fn(intid, param, regs)`（`gic_driver.c:891`）。两者之间存在窗口：另一 CPU 可能已取到旧 `(fn, param)` 但尚未进入 trampoline，此时 `in_flight` 仍为 0，`release` 会误判已排空并回收槽位；若同一 INTID 随即重注册，旧派发就可能调到新回调。§3.3 用永不复用的代次令牌关闭该窗口。
- 既有 SPI 挂载范例：`kernel/arch/aarch64/platform/console.c:255-278`（PL011 RX）——`gic_register_handler` + `gic_irq_configure_cpu(intid, true, 0x00, 0u)`，失败即降级为轮询并 `log_warn`；`gic.c` 里的 `unregister_irq()` 用 `gic_irq_configure(gsi, false, 0x00, 0x00)` 做屏蔽。
- 唤醒 tcpip 线程的入口是 `sys_mbox_wake()`（`kernel/include/ipc/mbox.h`，实现 `kernel/ipc/mbox.c` → `kernel/net/sys_arch.c`），在 `tcpip_init()` 之前调用是安全 no-op。
- aarch64 内核日志实现仅支持 `%s/%u/%d/%lu/%lx/%lX/%p`（见 PCIe spec §2.1 第 3 条），**格式化 MAC 时不要用 `%02x`**，逐字节手工拼或用 `%x`。

### 2.5 构建接线与门控（1A 之后的现状）

- `kernel/arch/aarch64/make.config:50`：`ARCH_ENABLE_LWIP = $(if $(strip $(KERNEL_SELFTEST)),0,1)`——产品内核启用网络构建，自测变体关闭。
- `kernel/Makefile:229-236`：aarch64 显式源表在 `ifneq ($(ARCH_ENABLE_LWIP),0)` 下纳入 `net/{device,lwip,lwip_sys_arch,net,socket,sys_arch}.c` + `ipc/mbox.c` + `syscall/sys_net.c`。
- `kernel/Makefile:375-376`：`ARCH_C_SOURCES` 经 `ARCH_SOURCE_DIRS` 收集 `arch/aarch64/<dir>/*.c`（含 `driver/`），新增 aarch64 门面文件自动入表。
- `kernel/Makefile:270-303`：x86_64 用 `$(wildcard driver/*.c)`（排除 `driver/fb_test.c`）与 `$(filter-out device/test_fault.c,$(wildcard device/*.c))`——新增的 `kernel/driver/*.c` 会自动进入 x86 构建，且 `device/boot.c` 在两个架构都编译（`device-boot` 子系统在两架构都注册，见 §3.6）。
- 静态审计 `qemutests/driver_model_boundary_audit.py`：禁止 `os01_netif`（仅 `kernel/net/`、`kernel/include/net/`，白名单 `kernel/net/net.c`）、`pci_find_device`（全 `kernel/`）、`port_num`（block 层）、x86 内联/APIC（`kernel/bus/`）、以及 `kernel/net/`+`kernel/device/` 里的 `is_e1000/is_virtio/nic_kind/hw_kind` 硬件类型分派。新驱动落在 `kernel/driver/`，不触发任何规则，但**不得**在 `kernel/net/` 或 `kernel/device/` 里按硬件类型分派。

### 2.6 QEMU 现状与 `force-legacy` 参数（v2 修正）

- `mk/components/run.mk:255-265`（`run-aarch64-uefi`）：`-M virt,gic-version=…` + `virtio-blk-device,drive=disk` + `virtio-rng-device` + 显示 + `qemu-xhci` + `usb-kbd`/`usb-mouse`，**当前没有任何 `-netdev` / 网卡设备**。
- DTB 由 QEMU 生成。
- **`force-legacy` 必须用 `-global`（本机 QEMU 11.1.4 实测）**：
  - `qemu-system-aarch64 -M virt,virtio-mmio.force-legacy=off …` → `Property 'virt-11.1-machine.virtio-mmio' not found`（该写法在 QEMU 11.x 的 `virt` 机器上不存在，**不可用**）。
  - `qemu-system-aarch64 -M virt -global virtio-mmio.force-legacy=off …` → 正常启动（可停在 `-S`）。
  - v1 spec 的 `-M virt,virtio-mmio.force-legacy=off` 写法作废，§5.1 改用 `-global`。

## 3. 总体架构与模块边界

### 3.1 分层结构

```
                    ┌──────────────────────────────────────────┐
                    │  kernel/driver/virtio_net_mmio.c  (新)     │
                    │  探测/协商/MAC/RX-TX 环/缓冲/net_device/IRQ │
                    └───────────────┬──────────────────────────┘
                                    │ 共享传输层 API
                    ┌───────────────▼──────────────────────────┐
                    │  kernel/driver/virtio_mmio.c  (新)         │
                    │  寄存器/status/feature/环页/队列/notify/ack │
                    │  + 复位并限时等读回 0 / 队列尺寸取 2 的幂    │
                    └───────┬───────────────────────┬──────────┘
                            │                       │
        ┌───────────────────▼──────┐     ┌──────────▼────────────────────┐
        │ kernel/driver/virtio_blk.c│     │ <arch/virtio_mmio.h> 门面      │
        │ （改造：改用共享层，行为不变）│     │ slot_count/slot_get/map_early │
        └───────────────────────────┘     │ + irq_request/irq_release (新) │
                                          └──────────┬────────────────────┘
                                                     │ 强覆盖
                                     ┌───────────────▼────────────────────┐
                                     │ kernel/arch/aarch64/driver/        │
                                     │ virtio_mmio.c（GIC SPI + INTID→    │
                                     │ 回调表 + 所有权 + 在途同步）        │
                                     └────────────────────────────────────┘
```

### 3.2 共享传输层 `kernel/include/driver/virtio_mmio.h` + `kernel/driver/virtio_mmio.c`

只承载「寄存器 + 环」的机械操作，不含 blk/net 语义。

```c
/* 寄存器偏移（与 virtio_blk.c 现有定义同值） */
#define VMMIO_MAGIC               0x000
#define VMMIO_VERSION             0x004
#define VMMIO_DEVICE_ID           0x008
#define VMMIO_DEVICE_FEATURES     0x010
#define VMMIO_DEVICE_FEATURES_SEL 0x014
#define VMMIO_DRIVER_FEATURES     0x020
#define VMMIO_DRIVER_FEATURES_SEL 0x024
#define VMMIO_QUEUE_SEL           0x030
#define VMMIO_QUEUE_NUM_MAX       0x034
#define VMMIO_QUEUE_NUM           0x038
#define VMMIO_QUEUE_ALIGN         0x03c   /* legacy */
#define VMMIO_QUEUE_PFN           0x040   /* legacy */
#define VMMIO_QUEUE_READY         0x044
#define VMMIO_QUEUE_NOTIFY        0x050
#define VMMIO_INTERRUPT_STATUS    0x060
#define VMMIO_INTERRUPT_ACK       0x064
#define VMMIO_STATUS              0x070
#define VMMIO_QUEUE_DESC_LOW      0x080
#define VMMIO_QUEUE_DESC_HIGH     0x084
#define VMMIO_QUEUE_AVAIL_LOW     0x090
#define VMMIO_QUEUE_AVAIL_HIGH    0x094
#define VMMIO_QUEUE_USED_LOW      0x0a0
#define VMMIO_QUEUE_USED_HIGH     0x0a4
#define VMMIO_CONFIG              0x100
#define VMMIO_CONFIG_GENERATION   0x0fc

#define VIRTIO_S_ACKNOWLEDGE 1u
#define VIRTIO_S_DRIVER      2u
#define VIRTIO_S_DRIVER_OK   4u
#define VIRTIO_S_FEATURES_OK 8u
/* VIRTIO_F_VERSION_1 是**位序号 32**，即 feature word 1 的 bit 0；
 * virtio_mmio_negotiate() 的 want_hi/got_hi 是 word 1 的位图，故用下面的别名。 */
#define VIRTIO_F_VERSION_1      32u
#define VIRTIO_F_VERSION_1_WORD 1u

#define VRING_DESC_F_NEXT  1u
#define VRING_DESC_F_WRITE 2u

struct virtio_mmio_dev {
    volatile uint32_t *regs;      /* Phy_To_Virt(base) */
    uint64_t           base;      /* 槽位 PA（诊断用） */
    uint32_t           version;   /* 1 或 2 */
    uint32_t           device_id;
};

struct virtio_mmio_ring {
    uint16_t       size;
    uint16_t       last_used_idx;
    volatile void *desc, *avail, *used;
    uint64_t       desc_pa, avail_pa, used_pa;
    struct Page   *legacy_pages;  /* legacy v1 两页区域所有者；modern 为 NULL */
};

uint32_t virtio_mmio_read32(const struct virtio_mmio_dev *d, uint32_t off);
void     virtio_mmio_write32(struct virtio_mmio_dev *d, uint32_t off, uint32_t v);

/* 配置空间按字节对齐访问（规范：Config 空间 "is accessed with byte alignment"）：
 * MAC 用 8 位读、status 用 2 字节对齐读；不得用 32 位读覆盖多个字段。 */
uint8_t  virtio_mmio_read8(const struct virtio_mmio_dev *d, uint32_t off);
uint16_t virtio_mmio_read16(const struct virtio_mmio_dev *d, uint32_t off);  /* off 须 2 字节对齐 */
uint32_t virtio_mmio_config_generation(const struct virtio_mmio_dev *d);      /* VMMIO_CONFIG_GENERATION */
void     virtio_mmio_write_status(struct virtio_mmio_dev *d, uint32_t status);
uint32_t virtio_mmio_read_status(const struct virtio_mmio_dev *d);

/* 探测：填 d->regs/base/version/device_id；MAGIC 不符或 device_id 不符返回 false。
 * 只读寄存器，不写 status（未触碰的槽位无需复位）。 */
bool virtio_mmio_probe(struct virtio_mmio_dev *d, uint64_t base, uint32_t want_device_id);

/* 复位：写 status=0 后**限时轮询读回 0**（规范 2.4.1：设备收到复位后才会停止访问
 * 已发布的环/缓冲；读回 0 之前不得重新初始化或释放 DMA 内存）。
 * spin_limit 次仍非 0 → -ETIMEDOUT，调用方**不得**释放该设备的 DMA 内存。 */
int  virtio_mmio_reset(struct virtio_mmio_dev *d, uint32_t spin_limit);

/* reset + 写 ACKNOWLEDGE|DRIVER + 回读校验；reset 超时返回 -ETIMEDOUT。 */
int  virtio_mmio_reset_and_ack(struct virtio_mmio_dev *d, uint32_t spin_limit);

/* 特性协商：v2 校验 word 1 的 VIRTIO_F_VERSION_1、写 DRIVER_FEATURES（want 与 got 的交集）、
 * 置 FEATURES_OK 并回读；v1 只写低 32 位。want_lo/hi 为期望集合，got_lo/hi 为设备实际提供。 */
int  virtio_mmio_negotiate(struct virtio_mmio_dev *d, uint32_t want_lo, uint32_t want_hi,
                           uint32_t *got_lo, uint32_t *got_hi);
void virtio_mmio_set_driver_ok(struct virtio_mmio_dev *d);

/* 队列：qsz = round_down_pow2(min(QUEUE_NUM_MAX, want_size))；QUEUE_NUM_MAX 为 0 或
 * UINT32_MAX → -ENODEV；qsz < min_size → -ENODEV。split virtqueue 的尺寸必须是 2 的幂。 */
int  virtio_mmio_queue_setup(struct virtio_mmio_dev *d, uint16_t qidx,
                             struct virtio_mmio_ring *r, uint16_t want_size,
                             uint16_t min_size);
int  virtio_mmio_queue_setup_legacy(struct virtio_mmio_dev *d, uint16_t qidx,
                                    struct virtio_mmio_ring *r, uint16_t want_size,
                                    uint16_t min_size);
void virtio_mmio_ring_free(struct virtio_mmio_ring *r);   /* 释放环页并清零 */
void virtio_mmio_queue_notify(struct virtio_mmio_dev *d, uint16_t qidx);
/* 中断位：bit 0 = Used Buffer Notification，bit 1 = Configuration Change Notification。
 * 规范（MMIO 驱动规范性条款）要求：驱动 MUST ignore undefined bits in InterruptStatus，
 * 写 InterruptACK 时 MUST NOT set any of the undefined bits。 */
#define VMMIO_ISR_USED_BUFFER   (1u << 0)
#define VMMIO_ISR_CONFIG_CHANGE (1u << 1)
#define VMMIO_ISR_KNOWN_MASK    (VMMIO_ISR_USED_BUFFER | VMMIO_ISR_CONFIG_CHANGE)

uint32_t virtio_mmio_irq_status(struct virtio_mmio_dev *d);
/* 内部先 status &= VMMIO_ISR_KNOWN_MASK，绝不把原始整字写回 InterruptACK。 */
void     virtio_mmio_irq_ack(struct virtio_mmio_dev *d, uint32_t status);

/* vring 访问助手（现有 vring_store16 / vring_load32 / vring_load64 提升为公共内联，
 * 另补 vring_load16 供读 num_buffers / avail->idx / used->idx） */
static inline void     vring_store16(volatile void *p, uint16_t v);
static inline uint16_t vring_load16(const volatile void *p);
static inline uint32_t vring_load32(const volatile void *p);
static inline uint64_t vring_load64(const volatile void *p);

/* 弱默认门面桩（从 virtio_blk.c 迁入，避免两处重复定义）：
 * arch_virtio_mmio_map_early/slot_count/slot_get + 新增 irq_request/irq_release。 */
```

**共享层必须遵守的环规则（P1-4）**

1. **提交顺序**：写 `avail->ring[avail->idx % size] = desc_id` → `arch_wmb()` → `__atomic_store_n(&avail->idx, idx + 1, __ATOMIC_RELEASE)` → 写 `VMMIO_QUEUE_NOTIFY`。**不得**只递增 `idx` 而不写环条目。
2. **回收**：读 `used->idx` 用 `__atomic_load_n(ACQUIRE)`；逐个 `used->elem[last_used_idx % size]` 取 `id`/`len`，`last_used_idx++`。**未协商 `VIRTIO_F_IN_ORDER`，完成 ID 只能来自 `used_elem.id`，不得用提交序（`tx_tail`）推断**；`id` 必须先校验 `< size`。
3. **队列尺寸**：`min(QUEUE_NUM_MAX, want_size)` 之后向下取整到 2 的幂（`while (q & (q - 1)) q &= (q - 1);`），再与 `min_size` 比较。

**约束：blk 行为不变**

- `virtio_blk.c` 保留自己的 `struct virtio_blk_dev`（含 hdr/status 页与 `legacy_pages`）、日志文案、容量读取、`block_device_register` 顺序、超时上限 `VIRTIO_BLK_POLL_LIMIT`、3 描述符链布局与既有失败处置（失败路径只 `free(d)`、不等 `status` 读回 0）——**1B 不改这些既有行为**，只把寄存器读写、环分配/释放、队列建立、notify/ack 换成共享调用。
- blk 的 `want_size = 64`（2 的幂）、`min_size = 3`。QEMU 的 `QUEUE_NUM_MAX` 是 2 的幂，故取 2 的幂后实际队列深度不变；仅当设备报非 2 的幂且 < 4 时，blk 会从「接受 3」变成 `-ENODEV`（QEMU 不出现该情形，记入 §6）。
- blk 是否改用 `virtio_mmio_reset()` 的限时等待（修掉既有「不等读回 0」与失败路径环页泄漏）留作后续项，不在 1B 范围。
- **唯一有意的寄存器写差异**：blk 原来把 `INTERRUPT_STATUS` 整字写回 `INTERRUPT_ACK`，改用共享 `virtio_mmio_irq_ack()` 后只写已定义位（`0x3`）。规范要求设备「Bits which do not represent events which took place MUST be zero」，QEMU 只置 bit 0/1，因此在 QEMU 上写入值不变；这是修掉既有违反规范之处，记入 §6。

### 3.3 门面 IRQ 钩子 `<arch/virtio_mmio.h>`

```c
/* 架构中立的中断回调：只允许做「读状态 → ack → 唤醒」这类短操作。
 * 不得改环、不得释放内存、不得拿驱动自旋锁。 */
typedef void (*arch_virtio_mmio_irq_fn)(uint64_t param);

/* 0 成功；-EINVAL 参数非法（fn 为空 / intid 非 SPI / intid==0）；
 * -EBUSY 该 INTID 已被占用（含被本门面或别的驱动占用）；-ENOSPC 门面表满；
 * -ENODEV GIC 使能失败（已回滚本门面的注册）。失败时调用方退回纯轮询。 */
int  arch_virtio_mmio_irq_request(uint32_t intid, arch_virtio_mmio_irq_fn fn, uint64_t param);

/* 屏蔽 → 清回调 → 等在途回调归零 → 注销（仅当本门面持有所有权）。
 * 只能在进程/探测上下文调用，不得在 handler 内调用（会自旋等待）。 */
void arch_virtio_mmio_irq_release(uint32_t intid);
```

- 弱默认（定义在 `kernel/driver/virtio_mmio.c`）：`irq_request` 返回 `-ENOTSUP`，`irq_release` 空实现——无 virtio-mmio 的架构零成本。
- aarch64 强覆盖（`kernel/arch/aarch64/driver/virtio_mmio.c`）自建 **INTID → 通用回调表**，并记录所有权与在途计数：

```c
#define AARCH64_VIRTIO_MMIO_MAX_IRQS 8u

struct aarch64_virtio_mmio_irq_entry {
    bool                     owned;       /* 已成功 gic_register_handler —— 只有它为真才允许注销 */
    bool                     live;        /* 回调仍可被调用（release 里先清） */
    uint32_t                 intid;
    uint32_t                 gen;         /* 本次注册的代次；0 = 槽位空闲 */
    arch_virtio_mmio_irq_fn  fn;
    uint64_t                 param;
    volatile uint32_t        in_flight;   /* trampoline 正在执行的次数 */
};
static struct aarch64_virtio_mmio_irq_entry s_irq[AARCH64_VIRTIO_MMIO_MAX_IRQS];

/* aarch64 的 spinlock_T 以 1 表示解锁（kernel/include/arch/aarch64/spinlock.h:35-55）：
 * 零初始化的静态变量等于「已加锁」，首次 spin_lock_irqsave() 会在关中断状态下死等，
 * 所以必须静态初始化为 1（或在首次使用前 spin_init()）。 */
static spinlock_T s_irq_lock = { 1UL };

/* 代次计数器：单调递增、从不复用，用于识别「GIC 表已取到旧 (fn, param)、
 * 但尚未进入 trampoline」的陈旧派发（见 §2.4 与本节要点）。 */
static uint32_t s_irq_gen = 1u;

#define AARCH64_VIRTIO_MMIO_IRQ_TOKEN(slot, gen) (((uint64_t)(gen) << 8) | (uint64_t)(slot))

/* gic_handler_fn(intid, param, regs) → arch_virtio_mmio_irq_fn(param)。
 * param 传的是**表槽下标**，trampoline 按下标取回 intid/fn/param 并二次校验。 */
static void aarch64_virtio_mmio_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)
{
    (void)regs;
    uint32_t slot = (uint32_t)(param & 0xffu);
    uint32_t gen  = (uint32_t)(param >> 8);
    if (slot >= AARCH64_VIRTIO_MMIO_MAX_IRQS) return;
    struct aarch64_virtio_mmio_irq_entry *e = &s_irq[slot];

    __atomic_fetch_add(&e->in_flight, 1u, __ATOMIC_SEQ_CST);
    /* 三重校验：代次（识别陈旧派发）+ live + intid。
     * gen 由 request 在填好 fn/param 之后才发布且从不复用，
     * 因此通过 gen 校验即保证读到的 fn/param 属于本次注册。 */
    if (gen != 0u && __atomic_load_n(&e->gen, __ATOMIC_SEQ_CST) == gen &&
        __atomic_load_n(&e->live, __ATOMIC_SEQ_CST) && e->intid == intid && e->fn)
        e->fn(e->param);
    __atomic_fetch_sub(&e->in_flight, 1u, __ATOMIC_SEQ_CST);
}

int arch_virtio_mmio_irq_request(uint32_t intid, arch_virtio_mmio_irq_fn fn, uint64_t param)
{
    if (!fn) return -EINVAL;
    if (intid == 0u || intid < 32u || intid > GIC_INTID_SPI_LAST) return -EINVAL;  /* 只接 SPI */

    uint64_t flags = spin_lock_irqsave(&s_irq_lock);
    for (uint32_t i = 0; i < AARCH64_VIRTIO_MMIO_MAX_IRQS; i++)
        if (s_irq[i].owned && s_irq[i].intid == intid) { spin_unlock_irqrestore(&s_irq_lock, flags); return -EBUSY; }

    int slot = -1;
    for (uint32_t i = 0; i < AARCH64_VIRTIO_MMIO_MAX_IRQS; i++)
        if (!s_irq[i].owned) { slot = (int)i; break; }
    if (slot < 0) { spin_unlock_irqrestore(&s_irq_lock, flags); return -ENOSPC; }

    struct aarch64_virtio_mmio_irq_entry *e = &s_irq[slot];
    uint32_t gen = ++s_irq_gen;            /* 单调递增，永不复用 */
    if (gen == 0u) gen = ++s_irq_gen;      /* 跳过回绕值 0（0 表示槽位空闲） */
    e->intid = intid; e->fn = fn; e->param = param; e->in_flight = 0u;
    __atomic_store_n(&e->gen, gen, __ATOMIC_SEQ_CST);   /* 先发布代次，再让 handler 可见 */
    __atomic_store_n(&e->live, true, __ATOMIC_SEQ_CST);

    int rc = gic_register_handler(intid, aarch64_virtio_mmio_trampoline,
                                  AARCH64_VIRTIO_MMIO_IRQ_TOKEN(slot, gen), "virtio-net-mmio");
    if (rc != 0) {
        /* -1 越界 / -2 该 INTID 已被他人占用：绝不能注销别人的 handler，只清本表项 */
        __atomic_store_n(&e->live, false, __ATOMIC_SEQ_CST);
        __atomic_store_n(&e->gen, 0u, __ATOMIC_SEQ_CST);
        e->fn = NULL; e->param = 0; e->intid = 0;
        spin_unlock_irqrestore(&s_irq_lock, flags);
        return (rc == -2) ? -EBUSY : -EINVAL;
    }
    e->owned = true;                       /* 自此以后才允许注销 */

    rc = gic_irq_configure_cpu(intid, true, 0x00, 0u);
    if (rc != 0) {                         /* 使能失败：回滚我们刚取得的 handler（遵守同一约束） */
        __atomic_store_n(&e->live, false, __ATOMIC_SEQ_CST);
        (void)gic_unregister_handler(intid);
        __atomic_store_n(&e->gen, 0u, __ATOMIC_SEQ_CST);   /* 让任何陈旧派发失效 */
        e->owned = false; e->fn = NULL; e->param = 0; e->intid = 0;
        spin_unlock_irqrestore(&s_irq_lock, flags);
        return -ENODEV;
    }
    spin_unlock_irqrestore(&s_irq_lock, flags);
    return 0;
}

void arch_virtio_mmio_irq_release(uint32_t intid)
{
    uint64_t flags = spin_lock_irqsave(&s_irq_lock);
    struct aarch64_virtio_mmio_irq_entry *e = NULL;
    for (uint32_t i = 0; i < AARCH64_VIRTIO_MMIO_MAX_IRQS; i++)
        if (s_irq[i].owned && s_irq[i].intid == intid) { e = &s_irq[i]; break; }
    if (!e) { spin_unlock_irqrestore(&s_irq_lock, flags); return; }  /* 不是我们的 handler：什么都不做 */

    /* 1) 屏蔽递送（GICD_ICENABLER） */
    (void)gic_irq_configure_cpu(intid, false, 0x00, 0u);
    /* 2) 清 live：此后 trampoline 不再调用 fn */
    __atomic_store_n(&e->live, false, __ATOMIC_SEQ_CST);
    /* 3) 同步：等在途 trampoline 全部退出（可能跑在其它 CPU 上）。
     *    Dekker 式配对：trampoline 先 fetch_add(in_flight) 再读 live；
     *    这里先写 live 再读 in_flight，两侧均 SEQ_CST，必有一侧看到对方的写。 */
    while (__atomic_load_n(&e->in_flight, __ATOMIC_SEQ_CST) != 0u) arch_cpu_pause();
    /* 4) 只有已取得所有权才注销 */
    (void)gic_unregister_handler(intid);
    /* 5) 作废代次：此后任何携带旧令牌的陈旧派发（无论是否已进入 trampoline）都无法通过
     *    gen 校验；即使同一槽位/同一 INTID 立即重注册，旧派发也不会调到新回调。 */
    __atomic_store_n(&e->gen, 0u, __ATOMIC_SEQ_CST);
    e->owned = false; e->fn = NULL; e->param = 0; e->intid = 0;
    spin_unlock_irqrestore(&s_irq_lock, flags);
}
```

要点：
- **所有权**：`owned` 只在 `gic_register_handler` 返回 0 后置位；`gic_register_handler` 返回 -2（他人占用）或 -1 时**只清本表项，绝不调用 `gic_unregister_handler`**。`release` 找不到 `owned` 表项时直接返回，不碰 GIC。
- **回调发布顺序**：先填 `intid/fn/param`、`live = true`，再 `gic_register_handler`，最后使能；handler 一旦可见就能安全取到回调。
- **启用失败回滚**：使能失败时注销本门面刚取得的 handler 并清表项，返回 `-ENODEV`；驱动退回轮询。
- **屏蔽 ≠ 同步**：`ICENABLER` 只阻止新递送，已 ack 的 handler 可能仍在别的 CPU 上跑，所以必须等 `in_flight` 归零后才能让驱动释放实例内存。
- trampoline 不取 `s_irq_lock`，因此 `release` 在持锁状态下自旋等待不会与 handler 死锁。
- **代次令牌（v3 新增）**：`gic_dev_dispatch()` 先 `gic_get_handler(intid, &param)` 再调用 `fn(intid, param, regs)`（`gic_driver.c:891`），存在「已取到旧 `(fn, param)`、尚未进入 trampoline」的窗口，`in_flight` 覆盖不到它。代次令牌关闭该窗口：旧令牌的 `gen` 与当前表项不符即丢弃；`gen` 永不复用，同一槽位/同一 INTID 立即重注册也安全。「使能失败回滚」与 `release` 同样把 `gen` 置 0。
- **锁初始化（v3 新增）**：`s_irq_lock` 静态初始化为 `{ 1UL }`（1 = 解锁）；驱动实例侧的锁在发布实例前显式 `spin_init()`（§3.4）。
- **注册/释放串行化**：`request`/`release` 全程持 `s_irq_lock`；`release` 只在进程/探测上下文调用（会自旋等待在途回调）。

### 3.4 `kernel/driver/virtio_net_mmio.c`（新驱动）

**实例状态**

```c
struct virtio_net_mmio_instance {
    struct virtio_mmio_dev  dev;
    struct virtio_mmio_ring rx, tx;
    uint16_t                rx_qsize, tx_qsize;
    uint8_t                 mac[6];
    bool                    have_status;      /* 协商到 VIRTIO_NET_F_STATUS */
    struct net_device      *ndev;
    uint32_t                intid;
    bool                    irq_owned;        /* 仅 arch_virtio_mmio_irq_request() 返回 0 后置位 */
    enum nic_irq_mode       irq_mode;         /* NIC_POLL / NIC_INTX */
    spinlock_T              tx_lock;          /* TX 环 + tx_buf[] */
    spinlock_T              rx_lock;          /* RX 环 + rx_buf[] + 回补 */
    spinlock_T              op_lock;          /* op 闸门：stopping + active_ops */
    uint32_t                active_ops;       /* 已进入闸门、尚未退出的 xmit/poll_rx 数 */
    bool                    stopping;         /* 闸门已关闭：新的 op 直接返回 */
    /* RX：descriptor i ↔ rx_buf[i] 一一对应；回补时把 used 给的 id 写回当前可用环槽 */
    uint64_t                rx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *rx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    /* TX：descriptor i ↔ tx_buf[i] 一一对应；tx_busy[i] = 已提交未回收 */
    uint64_t                tx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *tx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    bool                    tx_busy[VIRTIO_NET_MMIO_VQ_SIZE];
    uint16_t                tx_inflight;
    uint16_t                rx_last_used, tx_last_used;
    volatile uint32_t       irq_count;        /* 诊断计数 */
    uint32_t                rx_dropped, rx_bad_id, tx_bad_id;
    bool                    warned_bad_id;    /* 越界 id 每实例只 log_warn 一次 */
    bool                    warned_undef_isr; /* 未定义中断位每实例只 log_warn 一次 */
    bool                    ready, retired;   /* 「停止」语义由 stopping 闸门承担 */
};
```

**常量**（`kernel/include/driver/virtio_net_mmio.h`）

```c
#define VIRTIO_NET_MMIO_VQ_SIZE          64u        /* 队列深度上限（2 的幂） */
#define VIRTIO_NET_MMIO_MIN_QSIZE        4u
#define VIRTIO_NET_MMIO_RX_BUF_SIZE      2048u      /* RX 描述符 len（缓冲实为一页） */
#define VIRTIO_NET_MMIO_HDR_SIZE         12u        /* modern virtio_net_hdr_mrg_rxbuf */
#define VIRTIO_NET_MMIO_MAX_FRAME        1600u      /* 与 x86 驱动同口径的收包上限 */
#define VIRTIO_NET_MMIO_RESET_SPIN_LIMIT 1000000u   /* 等 status 读回 0 的上限 */
#define VIRTIO_NET_MMIO_CFG_RETRIES      4u         /* ConfigGeneration 前后比对的重试上限 */
#define VIRTIO_ID_NET                    1u
#define VIRTIO_NET_F_MAC                 (1u << 5)  /* word 0 */
#define VIRTIO_NET_F_STATUS              (1u << 16) /* word 0 */
#define VIRTIO_NET_S_LINK_UP             1u         /* config status bit 0 */
#define VIRTIO_NET_MMIO_MAX_DEVS         4u
```

**探测与协商顺序**（每槽位独立，失败即 teardown 并继续）

1. 分配实例后**立即** `spin_init(&inst->tx_lock)`、`spin_init(&inst->rx_lock)`、`spin_init(&inst->op_lock)`——aarch64 `spinlock_T` 以 1 表示解锁（`kernel/include/arch/aarch64/spinlock.h:35-55`），实例来自 `calloc`，零值等于已加锁，不初始化会在首次加锁时死等；必须在发布实例之前完成。`virtio_mmio_probe(d, base, VIRTIO_ID_NET)`；`version != 2` 跳过（`log_warn` 一次；此时未写过任何寄存器，无需 teardown）。
2. `virtio_mmio_reset_and_ack(d, VIRTIO_NET_MMIO_RESET_SPIN_LIMIT)`（写 `status=0` → 限时等读回 0 → 写 `ACKNOWLEDGE|DRIVER` → 回读校验）。失败 → `log_err`；若失败原因是复位超时，按 §4「复位超时」处置。
3. 读 `DEVICE_FEATURES` 得 `got_lo/got_hi`；`want_lo = (VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS) & got_lo`（**不得请求设备未提供的特性**），`want_hi = VIRTIO_F_VERSION_1_WORD`（**word 1 的位图，不是位序号 32**）；`got_lo` 缺 `VIRTIO_NET_F_MAC` → 失败；`have_status = (want_lo & VIRTIO_NET_F_STATUS) != 0`；`virtio_mmio_negotiate()` 写 `DRIVER_FEATURES`、置 `FEATURES_OK` 并回读校验。
4. `virtio_mmio_queue_setup(d, 0, &rx, 64, 4)`、`virtio_mmio_queue_setup(d, 1, &tx, 64, 4)`。
5. 预填 RX：每槽 `alloc_4k_page()`，`desc[i] = {addr=pa, len=2048, flags=VRING_DESC_F_WRITE, next=0}`；`vring_store16(&avail->ring[i], i)`（`i = 0..rx_qsize-1`）；`arch_wmb()` 后 `__atomic_store_n(&avail->idx, rx_qsize, __ATOMIC_RELEASE)`。任一页失败 → teardown。
6. `virtio_mmio_set_driver_ok()`；读配置快照：`g1 = virtio_mmio_config_generation()` → `mac[i] = virtio_mmio_read8(0x100 + i)`（`i = 0..5`）→ `status = virtio_mmio_read16(0x106)`（2 字节对齐）→ `g2 = virtio_mmio_config_generation()`；`g1 != g2` 则整组重读，最多 `VIRTIO_NET_MMIO_CFG_RETRIES` 次，仍不稳定 → 失败。规范：两次 `ConfigGeneration` 读值不同即表示配置访问非原子，驱动必须重做；`Config` 空间按字节对齐访问，因此 MAC 用 8 位读、status 用对齐的 16 位读。
7. `virtio_mmio_queue_notify(d, 0)`（RX 就绪）。
8. `arch_virtio_mmio_irq_request(slot.irq, handler, (uint64_t)inst)`；返回 0 → `irq_owned = true`、`irq_mode = NIC_INTX`；否则 `irq_owned = false`、`irq_mode = NIC_POLL` + `log_warn`，**继续**（未取得所有权时不得调 `irq_release`）。
9. 构造 `net_device`（`ops` = 四回调、`mac`、`mtu = 1500`、`priv = inst`）→ `net_device_register()`；失败 → `virtio_net_mmio_teardown(inst, free_memory = true)`，其返回值按 §4「复位超时」处置。

**失败回收（P1-3 落地）**

```c
/* 返回 0（已复位并确认）或 -ETIMEDOUT（复位未确认：内存保留、实例退役）。 */
static int virtio_net_mmio_teardown(struct virtio_net_mmio_instance *inst, bool free_memory)
{
    /* 1) 关闭 op 闸门并排空在途收发：此后新的 xmit/poll_rx 直接返回，
     *    已通过闸门的调用必须先跑完，保证复位期间没有 op 再发布描述符或写 notify。 */
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    inst->stopping = true;
    spin_unlock_irqrestore(&inst->op_lock, flags);
    while (__atomic_load_n(&inst->active_ops, __ATOMIC_SEQ_CST) != 0u)
        arch_cpu_pause();

    /* 2) 屏蔽并同步已持有的 IRQ（门面的 release 内部：ICENABLER → 清 live → 等在途归零 → 注销）。
     *    必须在释放实例内存之前完成，因为 handler 的 param 指向 inst。 */
    if (inst->irq_owned) {
        arch_virtio_mmio_irq_release(inst->intid);
        inst->irq_owned = false;
    }

    /* 3) 复位并确认：写 status=0，限时等读回 0 */
    int rc = virtio_mmio_reset(&inst->dev, VIRTIO_NET_MMIO_RESET_SPIN_LIMIT);
    if (rc != 0) {
        /* 4a) 超时：设备可能仍在 DMA 旧环/缓冲 —— 保留全部内存，实例退出服务（有意泄漏） */
        log_err("virtio-net-mmio: %lx reset timeout, retaining %u DMA pages; instance retired\n",
                (unsigned long)inst->dev.base, (unsigned)virtio_net_mmio_owned_pages(inst));
        inst->retired = true;
        return -ETIMEDOUT;          /* 不释放环页/缓冲/实例；不注册、不提供服务 */
    }

    /* 4b) 读回 0 之后才允许释放：缓冲 → 环 → 实例 */
    if (free_memory) {
        virtio_net_mmio_free_bufs(inst);
        virtio_mmio_ring_free(&inst->rx);
        virtio_mmio_ring_free(&inst->tx);
        free(inst);
    }
    return 0;
}

/* op 闸门：进入/退出收发路径。stopping 与 active_ops 都在 op_lock 下变更，
 * 因此 teardown「先关闸门、再读 active_ops」与 op_enter「先读 stopping、再加计数」
 * 不会互相错过。 */
static bool virtio_net_mmio_op_enter(struct virtio_net_mmio_instance *inst)
{
    uint64_t flags = spin_lock_irqsave(&inst->op_lock);
    if (inst->stopping) {
        spin_unlock_irqrestore(&inst->op_lock, flags);
        return false;
    }
    __atomic_fetch_add(&inst->active_ops, 1u, __ATOMIC_SEQ_CST);
    spin_unlock_irqrestore(&inst->op_lock, flags);
    return true;
}

static void virtio_net_mmio_op_exit(struct virtio_net_mmio_instance *inst)
{
    __atomic_fetch_sub(&inst->active_ops, 1u, __ATOMIC_SEQ_CST);
}
```

- `free_memory`：探测期失败 = `true`；`stop()` = `false`（实例仍被 `net_device` 引用，1B 没有卸载路径）。
- 复位超时发生在探测期时：该实例 `retired`，继续探测下一槽位，不阻断启动（OPTIONAL）。
- 复位超时的处置**在 1B 内完成**，不留给任务 2。
- **op 闸门（P2-1）**：`xmit`/`poll_rx` 必须先 `op_enter()`、做完再 `op_exit()`；`teardown`/`stop` 先关闸门再自旋等 `active_ops == 0`，之后才屏蔽 IRQ 与复位。进入闸门的 op 必须有界（不等待设备、不阻塞）。
- **返回值（P2-1）**：`teardown()` 返回 `int`（0 / `-ETIMEDOUT`），`stop()` 据此返回 `0` 或 `DEVICE_UNSAFE`（`kernel/include/device/device.h:9`，值为 1）；`poll_rx` 的返回类型是 `unsigned`，闸门关闭时返回 0 帧而不是负 errno。

**收发路径（P1-2 / P1-4 落地）**

- `xmit(dev, pbuf)`：`op_enter()`（闸门已关 → `-ENODEV`）→ `spin_lock_irqsave(&tx_lock)` → 回收 TX（见下）→ 找空闲槽 `tx_busy[i] == false`，无则 `-ENOMEM`（不阻塞）→ `alloc_4k_page()`（失败 `-ENOMEM`）→ 填 12 字节头：`flags=0, gso_type=0, hdr_len=0, gso_size=0, csum_start=0, csum_offset=0`，**`num_buffers = 0`**（规范 Packet Transmission：发送方向该字段未使用，驱动 MUST 置 0；只有 RX 才期望设备写 1）→ `pbuf_copy_partial(p, va + 12, p->tot_len, 0)`（`tot_len + 12 > PAGE_4K_SIZE` → 释放并 `-EMSGSIZE`）→ `desc[slot] = {addr=pa, len=12 + tot_len, flags=0, next=0}` → `tx_busy[slot] = true; tx_inflight++` → `vring_store16(&avail->ring[avail->idx % tx_qsize], slot)` → `arch_wmb()` → `__atomic_store_n(&avail->idx, idx + 1, RELEASE)` → `notify(1)` → 解锁 → `op_exit()`。
- **TX 回收**：`while (tx_last_used != __atomic_load_n(&used->idx, ACQUIRE))`：`u = tx_last_used % tx_qsize`，`id = vring_load32(&used->elem[u].id)`，`tx_last_used++`；**以 `used_elem.id` 定位槽位**（未协商 `IN_ORDER`，不得用提交序推断）；`id >= tx_qsize` → `tx_bad_id++` + 限频 `log_warn`，跳过；`id < tx_qsize && tx_busy[id]` → `free_4k_page(tx_buf_pa[id])`、`tx_busy[id] = false`、`tx_inflight--`。
- `poll_rx(dev, budget)`（返回类型是 `unsigned`）：`op_enter()`（闸门已关 → **返回 0 帧**，不返回负值）→ `spin_lock_irqsave(&rx_lock)` → `budget` 上限 64 → 循环：`u = rx_last_used % rx_qsize`，`id = used->elem[u].id`，`len = used->elem[u].len`，`rx_last_used++`；
  - `id >= rx_qsize` → `rx_bad_id++` + 限频 `log_warn`，**不回补该元素**（设备给的 id 不可信；队列有效深度减 1，绝不越界写）；
  - `len < 12 || len > VIRTIO_NET_MMIO_RX_BUF_SIZE` → `rx_dropped++`，仍回补；
  - `num_buffers != 1`（`vring_load16(rx_buf_va[id] + 10)`，**设备写入的 RX 头**）→ `rx_dropped++`（未协商 `MRG_RXBUF` 时设备 MUST 写 1），仍回补；
  - `data_len = len - 12`；`data_len == 0 || data_len > VIRTIO_NET_MMIO_MAX_FRAME` → `rx_dropped++`，仍回补；
  - 否则 `pbuf_alloc(PBUF_RAW, data_len, PBUF_POOL)` + `pbuf_take(p, rx_buf_va[id] + 12, data_len)` + `net_receive(dev, p)`（失败则 `pbuf_free`，只计数不重试）；
  - **回补**：把 `id` 写回**当前可用环槽** `vring_store16(&avail->ring[avail->idx % rx_qsize], id)` → `arch_wmb()` → `__atomic_store_n(&avail->idx, idx + 1, RELEASE)`（必须在把帧拷进 pbuf 之后）；
  - 循环结束：解锁 `rx_lock`；`refilled > 0` 时 `notify(0)`；最后在 `tx_lock` 下再回收一次 TX；`op_exit()`。
- `get_link`：`have_status` 时读 `status & VIRTIO_NET_S_LINK_UP`，否则 `ready && !stopping && !retired`。
- `stop`：`rc = virtio_net_mmio_teardown(inst, free_memory = false)`（关 op 闸门并排空在途收发 → 屏蔽并同步 IRQ → 写 `status=0` 并限时等读回 0）；`rc == 0` → 返回 0；`rc == -ETIMEDOUT` → 返回 `DEVICE_UNSAFE` 且**不释放**任何 DMA 内存（与 x86 驱动的隔离语义一致；1B 不接 `device_quarantine`）。

**中断 handler**

```c
static void virtio_net_mmio_irq(uint64_t param)
{
    struct virtio_net_mmio_instance *inst = (void *)(uintptr_t)param;
    uint32_t st    = virtio_mmio_irq_status(&inst->dev);
    uint32_t known = st & VMMIO_ISR_KNOWN_MASK;      /* 未定义位 MUST ignore */
    if (st & ~VMMIO_ISR_KNOWN_MASK) {
        if (!inst->warned_undef_isr) {              /* 限频：每实例只告警一次 */
            inst->warned_undef_isr = true;
            log_warn("virtio-net-mmio: %lx undefined interrupt bits %lx ignored\n",
                     (unsigned long)inst->dev.base,
                     (unsigned long)(st & ~VMMIO_ISR_KNOWN_MASK));
        }
    }
    if (known) {
        virtio_mmio_irq_ack(&inst->dev, known);     /* 只 ack 已定义位；先 ack 避免电平重复触发 */
        __atomic_fetch_add(&inst->irq_count, 1, __ATOMIC_RELAXED);
        sys_mbox_wake();                            /* 唤醒 tcpip 线程去轮询 */
    }
}
```

handler 只做「读状态 → 掩码 → ack → 计数 → 唤醒」，不碰环、不释放内存、不取 `tx_lock`。规范要求驱动 MUST ignore undefined bits in `InterruptStatus`，且写回 `InterruptACK` 的值 MUST NOT 置未定义位——因此绝不把原始整字写回（§3.2 的 `virtio_mmio_irq_ack()` 内部也会再掩一次）。

**子系统注册与启动时序（P2-2 落地）**

```c
#ifndef OS01_HOST_TEST
static const char *const virtio_net_mmio_requires[] = { "device-boot" };

static int virtio_net_mmio_subsys_register(void)
{
    return register_subsys_deps("virtio-net-mmio", virtio_net_mmio_subsys_init,
                                SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL,
                                virtio_net_mmio_requires, 1);
}
SUBSYS_INITCALL(virtio_net_mmio_subsys_register);
#endif
```

- **OPTIONAL**：无网卡、探测失败、IRQ 不可用都不得阻断启动（对比 virtio-blk 是 non-OPTIONAL）。
- **依赖 `device-boot`**（`kernel/subsys/subsys.c` 的 preflight 语义：依赖必须存在、阶段 ≤ 消费者、环检测；同阶段依赖未初始化时本子系统等待）。这保证 MMIO 探测一定在 `device_boot_init()`（含 `OS01_HAS_NET` 下那次 `net_device_init()`）**之后**执行，已注册的 eth0 不会被清掉。
- `device/boot.c` 在 aarch64 与 x86_64 源表中都编译（§2.5），两架构都注册 `device-boot`，preflight 不会因缺依赖硬失败。
- `init`：`arch_virtio_mmio_slot_count() == 0` → 直接返回 0（静默）；`arch_virtio_mmio_map_early()` 失败 → `log_err` 返回错误（OPTIONAL 降级）；遍历槽位探测；`s_dev_count == 0` → `log_warn("virtio-net-mmio: no net device found in %u MMIO slots")`。
- 时序：phase 6，与 `virtio-blk` 同阶段；`net_device_register()` 内部的惰性 `net_device_init()` 保证 `OS01_HAS_NET=0` 时注册表可用。

### 3.5 构建接线

- aarch64 显式源表新增 `driver/virtio_mmio.c`（常开，virtio-blk 需要）与 `driver/virtio_net_mmio.c`（放进 1A 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块，自测变体不编）。
- x86_64 由 `$(wildcard driver/*.c)` 自动收入两个新文件：`arch_virtio_mmio_slot_count()` 弱桩返回 0 → `init` 静默返回 0。收益是双架构编译覆盖；风险与回退见 §6。
- 不新增头目录：公共头放 `kernel/include/driver/`，与 `kernel/driver/` 对应。
- 子系统注册与 `SUBSYS_INITCALL` 一律包在 `#ifndef OS01_HOST_TEST` 内（与 `virtio_blk.c` 一致），宿主测试不链接本驱动。

### 3.6 与任务 2 的接口约束

1B 提供、任务 2 必须遵守的约束：

1. **顺序保证（1B 已实现）**：`virtio-net-mmio` 声明依赖 `device-boot`，因此 `net_device_init()`（`memset` 清表）一定先于 MMIO 网卡注册执行。
2. **任务 2 的可选加固**：把 `net_device_init()` 改成幂等（`s_net_devices_initialized` 已为真时直接返回 0，不再 `memset`），作为顺序依赖之外的第二道保险。1B 不改 `kernel/net/*`。
3. **任务 2 的阻塞验收项**：翻 `OS01_HAS_NET=1` 并调 `net_lwip_start()` 后，串口必须仍能看到 MMIO 注册的 eth0（`net: registered eth0` 之后 lwIP 为其建 `netif` 并 `dhcp_start()`）。
4. **1B 的可执行断言（自证部分）**：启动日志顺序必须是 `subsys: init  device-boot ... ok` → `virtio-net-mmio: eth0 @ …` 与 `net: registered eth0 (… link up)` → `subsys: init  virtio-net-mmio ... ok`。`net: registered eth0` 由 `net_device_register()` 在本子系统 init 内打印，而框架的 `... ok` 在 init 返回之后才打印（`kernel/subsys/subsys.c:358-370`），所以网卡注册日志必然先于本子系统的 ok 行——v2 把这两者顺序写反了，此处更正。
5. **1B 无法自证的部分**：`OS01_HAS_NET=0` 下 `net_lwip_start()` 不被调用，lwIP 可见性只能在任务 2 取证——这是对评审第 6 条「验收 lwIP 启动时仍能看到 MMIO 网卡」的落地方式，需要在任务 2 的验收清单里显式承接（§5.2 末）。

## 4. 失败回收与降级矩阵

所有失败路径统一走 `virtio_net_mmio_teardown()`（§3.4），**顺序固定**：关闭 op 闸门并排空在途收发 → 屏蔽并同步已持有的 IRQ → 写 `status=0` 并限时等读回 0 → 确认后才释放。`teardown()` 返回 `int`（0 / `-ETIMEDOUT`）。

| 失败点 | 处置 | 启动影响 |
|---|---|---|
| `MAGIC` 不符 / `DEVICE_ID != 1` / `version != 2` | 跳过该槽位（此时未写过任何寄存器，无需复位或释放；v1 额外 `log_warn`） | 无 |
| `reset_and_ack` 失败（等读回 0 超时） | `log_err`（含 base 与保留页数），实例 `retired`，**不释放**任何内存，跳过槽位 | 无（OPTIONAL） |
| `reset_and_ack` 失败（其它） | `log_err`，跳过槽位 | 无 |
| 缺 `VIRTIO_NET_F_MAC` 或 `FEATURES_OK` 被拒 | teardown（此时 IRQ 未取得、环未建）→ 复位并等读回 0 → 释放实例 | 无 |
| 队列建立失败 / `QUEUE_NUM_MAX` 过小或取整到 2 的幂后 < `min_size` | teardown（释放已建队列）→ 复位并等读回 0 → 释放 | 无 |
| RX 预填 `alloc_4k_page()` 失败 | teardown（释放已分配缓冲与环）→ 复位并等读回 0 → 释放 | 无 |
| `net_device_register()` 失败（MAC 全零、ops 不全、表满） | teardown(`free_memory = true`)：先 `irq_release`（已持有时）→ 复位并等读回 0 → 释放缓冲/环/实例 | 无 |
| `arch_virtio_mmio_irq_request` 失败（`intid == 0`、非 SPI、已被占用、表满、使能失败） | `irq_owned = false`、`irq_mode = NIC_POLL` + `log_warn`，继续；**不得**对未取得所有权的 INTID 调 `irq_release` | 无（轮询保底） |
| 复位超时（任意步骤之后） | `log_err`（含 base 与保留页数），实例 `retired`，**保留全部 DMA 内存与实例**，不注册、不提供服务，跳过槽位 | 无（有意保留） |
| `arch_virtio_mmio_map_early()` 失败 | `log_err`，subsys 返回错误 | OPTIONAL：仅 `[boot-3] WARN` |
| `stop()` 复位未确认（`teardown()` 返回 `-ETIMEDOUT`） | 返回 `DEVICE_UNSAFE`（`kernel/include/device/device.h:9`），实例 `retired`，**不释放**任何 DMA 内存 | 由调用方（任务 2 的上线流程）决定隔离 |

**不变量**

1. 释放永远发生在「`status` 读回 0」**之后**；复位超时是唯一例外，此时按规范不能释放，改为有意保留并让实例退役。
2. IRQ 一定在释放实例内存之前 `release`（门面的 release 内部保证在途回调已归零）。
3. 失败后设备回到 `status = 0`（复位超时情形除外：设备状态未知，实例退役且不再触碰该槽位）。
4. 除复位超时外，任何失败路径都不泄漏环页/缓冲（每个分配点都有配对释放，回收顺序为「缓冲 → 环 → 实例」）。
5. 复位前不得有在途收发：op 闸门关闭后必须等 `active_ops == 0`；`poll_rx` 在闸门关闭时返回 0 帧（返回类型是 `unsigned`，不得返回负 errno）。
6. 陈旧 IRQ 派发不得进入已复用槽位：代次令牌永不重复，trampoline 校验不通过即丢弃（§3.3）。

---

## 5. QEMU 接线与验收

### 5.1 `AARCH64_NET` 开关

`mk/components/run.mk` 的 `run-aarch64-uefi`（:255-265）新增 opt-in 开关：

- `AARCH64_NET` 默认 `off`（非法值直接 `$(error)`，与 `SSH=on/off` 同风格）。
- `on` 时：`-M virt,gic-version=…` **保持不变**，另加 `-global virtio-mmio.force-legacy=off`（**不是** `-M virt,virtio-mmio.force-legacy=off`，后者在本机 QEMU 11.1.4 报 `Property 'virt-11.1-machine.virtio-mmio' not found`，见 §2.6）以及 `-device virtio-net-device,netdev=net0 -netdev user,id=net0`。
- `force-legacy=off` 是 `-global`，对机器上**所有** virtio-mmio 设备生效 → virtio-blk 也走 modern v2。virtio-blk 两条路径都支持，验收第 5 项（网卡与根盘共存）正是对这一点的实测。
- `off` 时：QEMU 命令**逐字不变**，既有 aarch64 测试与镜像假设零影响。

### 5.2 验收清单

| # | 检查 | 期望 |
|---|---|---|
| 1 | `make PROFILE=aarch64-clang aarch64-uefi` | 编译链接通过；net/lwIP 相关警告 0 |
| 2 | `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 aarch64-uefi` | 仍可构建；产物不含 `virtio_net_mmio.o` 与 lwIP 符号 |
| 3 | `make PROFILE=x86_64-clang kernel.bin` | 回归通过（共享层重构 + 新驱动双架构编译） |
| 4 | `make test-host` / `make test-static` | 全绿（含 `driver_model_boundary_audit`、`header_object_audit`） |
| 5 | `AARCH64_NET=on` 启动产品镜像 | 串口出现 `virtio-net-mmio: eth0 @ <base> MAC <6 字节> irq=<spi> rxq=<n> txq=<n>` 与 `net: registered eth0 (MAC …, link up)`；`rxq`/`txq` 为 2 的幂；根盘仍挂载并进入 shell（**网卡与 virtio 根盘共存**） |
| 6 | 默认 `AARCH64_NET=off` 启动 | 与改动前一致（**缺网卡正常启动**） |
| 7 | 槽位存在但无 net 设备（如仅 virtio-blk） | `log_warn` 一条后正常启动 |
| 8 | 启动日志顺序（`AARCH64_NET=on`） | 依次出现 `subsys: init  device-boot ... ok` → `net: registered eth0 (MAC …, link up)` → `subsys: init  virtio-net-mmio ... ok`（顺序依赖自证，见 §3.6） |

第 5–8 项在本轮以人工/脚本抓串口断言，不新增 QEMU MODE 与宿主测试（用户选择）。报文级双向收发（ARP 往返、DHCP、`hostfwd`）、IRQ 唤醒取证、轮询回退取证留到任务 2/3。

**任务 2 承接的阻塞验收项（1B 记录，本轮不执行）**

- 翻 `OS01_HAS_NET=1` 并调 `net_lwip_start()` 后，lwIP 启动时仍能看到 MMIO 注册的 eth0（`netif` 建立 + `dhcp_start()`），即 `device-boot` 里的 `net_device_init()` 不得清掉已注册网卡（§3.6）。
- 双向收发、IRQ 唤醒与轮询回退取证。

---

## 6. 风险与缓解

| 风险 | 影响 | 缓解 |
|---|---|---|
| 共享层重构触碰已验收的 virtio-blk | 根盘挂载回归 | 保持 blk 的日志/容量/描述符链/超时上限/失败处置不变；用第 3、5、6 项验收（x86 编译 + aarch64 产品镜像启动 + 根盘挂载）守住 |
| 共享层队列尺寸取 2 的幂 | 设备报非 2 的幂 `QUEUE_NUM_MAX` 且 < 4 时，blk 从「接受 3」变成 `-ENODEV` | QEMU 的 `QUEUE_NUM_MAX` 是 2 的幂，不出现该情形；实施时用 blk 启动日志核对实际队列深度；差异仅在 QEMU 之外的设备上成立 |
| x86 wildcard 收入新驱动，多出一个 phase-6 子系统条目 | 潜在 x86 契约测试漂移 | 已核实 `qemutests/` 无生产子系统表断言、`hosttests/` 用自有夹具；若仍出现漂移，回退为在 x86 分支 `filter-out driver/virtio_net_mmio.c` |
| `net_device` 在 `OS01_HAS_NET=0` 下注册但无 `netif` | `net_receive()` 返回 `-ENETDOWN`，收包被丢弃 | 预期行为；驱动对 `net_receive` 失败只 `pbuf_free`，不记错误、不重试。任务 2 上线后自动接通 |
| GIC SPI 与其他设备冲突 / 门面 IRQ 表满 / `intid == 0` | `gic_register_handler` 返回 -2、门面返回 `-EBUSY`/`-ENOSPC` | 退回 `NIC_POLL` + `log_warn`，不影响收发；**绝不对未取得所有权的 INTID 调 `gic_unregister_handler`** |
| 释放早于复位确认 | 设备 DMA 踩已释放页（内存破坏） | 统一走 teardown（IRQ release → `status=0` 等读回 0 → 释放）；`stop()` 不释放内存；超时保留内存 |
| 复位等待超时 | 有意保留 DMA 内存（安全优先），可能掩盖内存不足 | `log_err` 打印 base 与保留页数；实例 `retired` 后不再触碰该槽位；继续探测其它槽位 |
| 误用 10 字节 legacy 头 | 帧偏移两字节，**启动注册日志仍可能通过** | 头常量固定 `VIRTIO_NET_MMIO_HDR_SIZE 12`；TX 长度、RX 偏移与长度校验、`num_buffers` 校验全部按 12 字节；任务 2 的双向收发是最终取证 |
| modern-only 与 QEMU 默认 legacy 冲突 | 探测不到网卡 | 开关内显式 `-global virtio-mmio.force-legacy=off`；v1 槽位只 warn 不失败 |
| 任务 2 未遵守注册顺序约束 | `net_device_init()` 的 `memset` 清掉已注册 eth0 | 1B 已声明依赖 `device-boot`；任务 2 另把 `net_device_init()` 改幂等；lwIP 可见性列为任务 2 阻塞验收项 |
| aarch64 日志格式化不支持 `%02x` | 编译期/运行期格式问题 | MAC 用逐字节 `%x` 或手工拼串，不用宽度修饰符 |
| RX/TX 缓冲每包一页（4 KiB） | 内存占用 64×2 页/实例 | 首期可接受（x86 驱动同策略）；后续可换池化 |
| 静态自旋锁未初始化（v2 伪代码缺陷） | 首次 `spin_lock_irqsave()` 在关中断状态下死等，启动卡死 | `s_irq_lock` 静态初始化 `{ 1UL }`；实例三把锁在发布前 `spin_init()`（§3.3、§3.4） |
| 陈旧 IRQ 派发进入已复用槽位 | 旧派发可能调到新回调 | 代次令牌（单调递增、从不复用）+ trampoline 三重校验；`release` 与使能失败回滚都把 `gen` 置 0（§3.3） |
| `stop`/复位与在途收发竞争 | 复位期间仍有 op 发布描述符或写 notify | op 闸门 + `active_ops` 排空后才屏蔽 IRQ 与复位（§3.4） |
| 配置读取非原子 | MAC/status 快照跨配置变更，读到半新半旧 | `ConfigGeneration` 前后比对 + 重试上限 `VIRTIO_NET_MMIO_CFG_RETRIES`（§3.4） |
| 未定义中断位被整字写回 `InterruptACK` | 违反规范、可能误清事件 | `virtio_mmio_irq_ack()` 内部掩码到 `0x3`；handler 另做限频告警（§3.2、§3.4） |
| blk 的 `InterruptACK` 掩码变化 | 唯一有意的寄存器写差异 | QEMU 只置 bit 0/1，写入值不变；修掉既有违反规范之处（§3.2） |
| TX 头 `num_buffers` 写错（v2 写 1） | 违反 §5.1.6.2.1，设备侧实现可能误判 | TX 写 0、RX 校验设备写 1；方向性依据见 §2.2 |

**1B 明确不修、留作后续的既有项**：`virtio_blk.c` 的失败路径不释放环页、复位后不等 `status` 读回 0（共享层已提供 `virtio_mmio_reset()`，改用需单独评估对根盘回归的影响）。

---

## 7. 变更文件清单

**新增**
- `kernel/include/driver/virtio_mmio.h` — 共享传输层公共头（含 `virtio_mmio_reset()`、队列取 2 的幂、`vring_load16`/`read8`/`read16`/`config_generation`、ISR 掩码常量）
- `kernel/driver/virtio_mmio.c` — 共享传输层实现 + 弱门面桩（含新 IRQ 钩子弱默认）
- `kernel/include/driver/virtio_net_mmio.h` — net 驱动公共头（实例结构、12 字节头常量、`virtio_net_mmio_init()`）
- `kernel/driver/virtio_net_mmio.c` — virtio-net over virtio-mmio 驱动

**修改**
- `kernel/driver/virtio_blk.c` — 改用共享传输层，移除本地寄存器/环/弱桩定义（可观察行为不变）
- `kernel/include/arch/virtio_mmio.h` — 新增 `arch_virtio_mmio_irq_request()` / `_release()` 与回调类型
- `kernel/arch/aarch64/driver/virtio_mmio.c` — 新增 GIC SPI 强覆盖（INTID→回调表、所有权、在途同步）
- `kernel/Makefile` — aarch64 源表加入两个新文件（net 驱动受 `ARCH_ENABLE_LWIP` 门控）
- `mk/components/run.mk` — `AARCH64_NET=on|off` 开关（`on` 时 `-global virtio-mmio.force-legacy=off` + `virtio-net-device`）
- `docs/arch.md` / `docs/roadmap.md` / `docs/changelog.md` — 1B 状态与证据

**不变（明确不触碰）**
- `kernel/include/arch/features.h`（`OS01_HAS_NET` 仍 0）、`kernel/net/*`（含 `net_device_init()` 的幂等改造，属任务 2）、`kernel/device/boot.c`、`kernel/driver/virtio-net.c`（x86 PCI）、`qemutests/test_boot_facade_headers.py`


