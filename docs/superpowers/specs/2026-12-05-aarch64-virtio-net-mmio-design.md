# AArch64 virtio-net MMIO 接入（roadmap P2「aarch64 网络栈接入」1B）设计方案

**状态**：v5.1（供实施计划使用；与 codex 评审修订后的实施计划对齐：MMIO 特性/设备常量加 `MMIO` 前缀以避开 PCI 头同名 64 位掩码、`virtio_mmio_read_status()` 返回 `uint32_t`、`FEATURES_OK` 拒绝返回 `-EPROTO`、`get_link()` 单次 2 字节对齐读、门面 IRQ 拒绝非 QEMU `virt` 槽位）
**日期**：2026-12-05
**适用架构与目标仓库**：AArch64（`/home/aagu/OS01`，OS01 内核）；x86_64 仅承担编译覆盖，不改变运行期行为
**关联文档**：[roadmap 1B](../../roadmap.md#aarch64-网络栈接入) · [arch.md 缺口 1](../../arch.md#缺口-1网络栈接入os01_has_net-01) · [subsys 注册规范](../../subsys/subsys.md)

---

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **在 QEMU `virt` 上通过 virtio-mmio 接入一块 virtio-net 网卡**：识别 `MAGIC/VERSION/DEVICE_ID`，完成 modern（v2）特性协商，读 MAC，建立 RX/TX 两条 split virtqueue，完成 DMA 缓冲与内存屏障，并注册 `struct net_device`。
2. **复用 virtio-blk 已验证的 MMIO 接入基础**：把 `kernel/driver/virtio_blk.c` 里的 virtio-mmio 传输层（寄存器映射、status/feature、环页分配、modern/legacy 队列建立、notify、中断 ack）抽成共享单元，virtio-blk 与 virtio-net 共用；`virtio_blk.c` 的可观察行为不变。
3. **驱动保持架构中立**：槽位枚举与早映射继续走 `<arch/virtio_mmio.h>` 门面；GIC SPI 注册经新增的门面 IRQ 钩子，aarch64 在 `kernel/arch/aarch64/driver/virtio_mmio_irq.c` 提供强覆盖。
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
- **环操作遵循 split virtqueue 规范**：先写 `avail->ring` 条目，再经 DMA 写屏障发布 `avail->idx`，发布后经写屏障再访问 notify 寄存器。用设备给出的 `used->elem[].id` 回收，网卡队列尺寸为 2 的幂。
- **只注销自己取得的东西**：GIC handler、IRQ 使能、回调表项都带所有权标记，只有成功取得的路径才回滚/注销。
- **日志走 `log_info/log_warn/log_err`**（`docs/log/log.md`），不用 `serial_printk` / `color_printk`。
- **不触碰既有门禁**：`OS01_HAS_NET`、`qemutests/test_boot_facade_headers.py:163` 的静态断言、aarch64 自测变体的「关闭网络」约定全部保持。

---

## 2. 现状与约束（源码核实）

### 2.1 virtio-blk 的 MMIO 接入基础（复用起点）

- 门面 `kernel/include/arch/virtio_mmio.h:16-32`：`struct arch_virtio_mmio_slot { uint64_t base; uint32_t irq; }` 与三个钩子 `arch_virtio_mmio_map_early()` / `_slot_count()` / `_slot_get()`。
- aarch64 强覆盖 `kernel/arch/aarch64/driver/virtio_mmio.c`：`aarch64_virtio_mmio_prepare()`（:33-108）在 SMP 前把每个 DTB 槽位的 `[base, base+0x200)` 以 2 MiB `Device-nGnRnE` 块映射进 TTBR1（并做 RAM 重叠与 handoff 校验）；`arch_virtio_mmio_slot_get()`（:120-131）把 DTB 的 `spi` 填进 `out->irq`。
- DTB 槽位 `kernel/include/arch/aarch64/dtb.h:22-26`：`struct aarch64_virtio_mmio_slot { uint64_t base; uint32_t spi; }`（`spi` 为 GIC SPI INTID = 32 + DTB nr，0 表示未知）；访问器 `dtb_virtio_mmio_count()` / `dtb_virtio_mmio_get()`（:76-78）。
- 当前 DTB 解析只接受 level-high（flags 4）。QEMU 11.1.4 的 `virt` 在 GICv2/v3 下均为 virtio-mmio 生成 `interrupts = <0 spi 1>`（上升沿）和 `dma-coherent`。接入时保留 DTB 的触发类型和一致性信息，详见 §3.3。QEMU 源码见 [hw/arm/virt.c](https://github.com/qemu/qemu/blob/master/hw/arm/virt.c) 与 [hw/virtio/virtio-mmio.c](https://github.com/qemu/qemu/blob/master/hw/virtio/virtio-mmio.c)。
- `kernel/driver/virtio_blk.c` 现有传输层：寄存器映射（:49-73）、status/feature 常量（:75-87）、vring 读写助手（:124-139）、环页分配 `alloc_ring_page()`（:142-151）、modern 队列建立（:282-325）、legacy 队列建立（:327-378）、探测与协商（:380-477）、`virtio_blk_init()` 遍历槽位（:479-507）、子系统注册（:509-521，`SUBSYS_PHASE_STORAGE`，**non-OPTIONAL**）。弱默认 `arch_virtio_mmio_*` 桩也在此文件（:31-47）。
- 传输特征：modern 队列 = 3 个独立 4 KiB 页（desc/avail/used）+ `QUEUE_READY`；legacy 队列 = `alloc_pages(ZONE_NORMAL, 2, 0)` 两页区域 + `QUEUE_ALIGN`/`QUEUE_PFN`；完成靠轮询 `used->idx`（`__atomic_load_n(ACQUIRE)`）。
- **现有提交顺序**（`virtio_blk_transfer()`，:196-201）：`vring_store16(&avail->ring[aidx % queue_size], d0)` → `__atomic_store_n(&avail->idx, aidx + 1, RELEASE)` → 写 `VMMIO_QUEUE_NOTIFY`。沿用现有环布局，网卡补足 RAM 与 MMIO 的排序契约（§3.2）。
- blk 的队列尺寸：`VIRTIO_BLK_QUEUE_SIZE 64`（2 的幂），`qsz = min(QUEUE_NUM_MAX, 64)`（:290、:332），`qsz < 3` → `-ENODEV`；描述符链每条 3 个（`chains = qsz / 3`）。
- blk 的既有失败处置（**1B 不改**）：探测失败路径只 `free(d)`、不释放环页、不等 `status` 读回 0；`virtio_blk_init()` 里 `arch_virtio_mmio_map_early()` 失败返回错误。这些是既有行为，共享层重构不得改变它们（见 §6 后续项）。

### 2.2 既有 x86 virtio-net（形状参照，传输不可复用）

- `kernel/driver/virtio-net.c` 走 **PCI legacy IO-port** 传输（`inl/outl`，:31-38），`virtio_net_setup_hw()`（:93-174）演示了 reset → ACKNOWLEDGE/DRIVER → 特性协商（要求 `VIRTIO_NET_F_MAC`，可选 `VIRTIO_NET_F_STATUS`）→ 建 RX(0)/TX(1) 队列 → 预填 RX 缓冲 → `DRIVER_OK` → 读 MAC → notify 的完整顺序。
- `net_device_ops` 四回调形状（:242-331）：`poll_rx` 从 `used` 环取帧、剥报文头、`pbuf_alloc(PBUF_RAW,…,PBUF_POOL)` + `pbuf_take` 后 `net_receive(dev, p)`，再回收描述符并在 `count > 0` 时 notify RX；`xmit` 在 `tx_lock` 下先回收已用描述符、分配一页、前置报文头、`pbuf_copy_partial` 拷载荷、`arch_wmb()` 后推进 `avail->idx` 并 notify TX；`get_link` / `stop`（`stop` 写 `status=0` 并在复位失败时 `device_quarantine`）。
- 中断（:334-344、:430-447）：handler 只做「读 ISR → `sys_mbox_wake()`」，重活留给 tcpip 线程；注册失败则 `NIC_POLL`。
- **头长度口径**：x86 驱动走 legacy PCI，`virtio_net_hdr_t` 为 **10 字节**（`kernel/include/driver/virtio-net.h:104-116`，`VIRTIO_NET_HDR_SIZE 10`）。**modern virtio（`VIRTIO_F_VERSION_1`）恒使用 12 字节 `struct virtio_net_hdr_mrg_rxbuf`（`flags/gso_type/hdr_len/gso_size/csum_start/csum_offset` + `num_buffers`），与是否协商 `MRG_RXBUF` 无关**。**本驱动按 12 字节构造 TX 头、剥离 RX 头**；10 字节是 legacy 专用口径。
- **`num_buffers` 的方向性**：
  - **TX（驱动写）**：规范 Packet Transmission 要求「`num_buffers` 在发送方向未使用，驱动必须置零」。**驱动在 TX 头里写 0**。
  - **RX（设备写）**：未协商 `MRG_RXBUF` 时设备「MUST set `num_buffers` to 1」，驱动据此校验 `== 1`，否则丢帧。

### 2.3 net_device 契约与 lwIP 适配层

- `kernel/include/net/device.h:24-43`：`net_device_ops` 必须同时提供 `xmit` / `poll_rx` / `get_link` / `stop`；`struct net_device` 含 `name/mac/mtu/link_up/parent/ops/priv/adapter/present/last_error`。
- `kernel/net/device.c:25-106` `net_device_register()`：要求 ops 四回调齐全、MAC 非全零；注册表**惰性**调用 `net_device_init()`（:57-59），按槽位赋名 `eth%d`（:83），`mtu==0` 时补 1500，`dev->link_up = dev->ops->get_link(dev)`（:91），并打 `net: registered %s (MAC …, link %s)`。
- `kernel/net/device.c:18-23` `net_device_init()`：当前实现是 `memset(s_net_devices, 0, …)` + 置 `s_net_devices_initialized`——**不是幂等的清零语义**（重复调用会清掉已注册网卡）。`kernel/device/boot.c:104-106` 在 `OS01_HAS_NET` 下显式调用它（当前 `OS01_HAS_NET=0`，不编译进来）。
- `kernel/net/device.c:162-181` `net_receive()`：`dev->adapter == NULL` 时返回 `-ENETDOWN`。**1B 阶段 `OS01_HAS_NET=0`，`net_lwip_start()` 不会被调用**，因此没有任何 `netif` 绑定到 `adapter`——收包路径可运行但没有消费者，这正是「双向证据留到任务 2/3」的原因。
- `kernel/net/lwip.c:69-96`：适配层 `linkoutput` 调 `ndev->ops->xmit`；`net_lwip_start()`（:176-255）在 `net_device_count() > 0` 时为每个 `net_device` 建 `netif` 并 `dhcp_start()`。

### 2.4 aarch64 中断与日志

- GIC handler 注册：`gic_register_handler(intid, fn, param, name)`（`kernel/include/arch/aarch64/gic.h:132-135`，成功 0 / 越界 -1 / 该 INTID 已被占用 -2）、`gic_unregister_handler()`（成功 0 / 未注册 -3）、`gic_get_handler()`；SPI 使能 `gic_irq_configure(intid, enable, prio, targets)` / `gic_irq_configure_cpu(intid, enable, prio, cpu)`（:144-145，实现 `kernel/arch/aarch64/intr/gic.c:151-164` → `gic_driver.c:551-608`）。handler 签名 `void (*)(uint32_t intid, uint64_t param, pt_regs_t *regs)`（:17）。
- GIC handler 表按 INTID 索引，派发分别读出函数指针和参数后再调用。1B 只接收 QEMU `virt` 上路由到 BSP 的 virtio-mmio SPI。§3.3 约束 handler 表的安装和拆除都在 BSP 屏蔽本地 IRQ 的区间执行，使同一个 SPI 的表项读写与调用串行。
- 既有 SPI 挂载范例：`kernel/arch/aarch64/platform/console.c:255-278`（PL011 RX）——`gic_register_handler` + `gic_irq_configure_cpu(intid, true, 0x00, 0u)`，失败即降级为轮询并 `log_warn`；`gic.c` 里的 `unregister_irq()` 用 `gic_irq_configure(gsi, false, 0x00, 0x00)` 做屏蔽。
- 唤醒 tcpip 线程的入口是 `sys_mbox_wake()`（`kernel/include/ipc/mbox.h`，实现 `kernel/ipc/mbox.c` → `kernel/net/sys_arch.c`），在 `tcpip_init()` 之前调用是安全 no-op。
- aarch64 日志格式化支持 `%02x`（`kernel/arch/aarch64/runtime/log_impl.c:61-95`），MAC 沿用六组两位十六进制格式。

### 2.5 构建接线与门控（1A 之后的现状）

- `kernel/arch/aarch64/make.config:50`：`ARCH_ENABLE_LWIP = $(if $(strip $(KERNEL_SELFTEST)),0,1)`——产品内核启用网络构建，自测变体关闭。
- `kernel/Makefile:229-236`：aarch64 显式源表在 `ifneq ($(ARCH_ENABLE_LWIP),0)` 下纳入 `net/{device,lwip,lwip_sys_arch,net,socket,sys_arch}.c` + `ipc/mbox.c` + `syscall/sys_net.c`。
- `kernel/Makefile:375-376`：`ARCH_C_SOURCES` 经 `ARCH_SOURCE_DIRS` 收集 `arch/aarch64/<dir>/*.c`（含 `driver/`），新增 aarch64 门面文件自动入表。
- `kernel/Makefile:270-303`：x86_64 用 `$(wildcard driver/*.c)`（排除 `driver/fb_test.c`）与 `$(filter-out device/test_fault.c,$(wildcard device/*.c))`——新增的 `kernel/driver/*.c` 会自动进入 x86 构建，且 `device/boot.c` 在两个架构都编译（`device-boot` 子系统在两架构都注册，见 §3.6）。
- 静态审计 `qemutests/driver_model_boundary_audit.py`：禁止 `os01_netif`（仅 `kernel/net/`、`kernel/include/net/`，白名单 `kernel/net/net.c`）、`pci_find_device`（全 `kernel/`）、`port_num`（block 层）、x86 内联/APIC（`kernel/bus/`）、以及 `kernel/net/`+`kernel/device/` 里的 `is_e1000/is_virtio/nic_kind/hw_kind` 硬件类型分派。新驱动落在 `kernel/driver/`，不触发任何规则，但**不得**在 `kernel/net/` 或 `kernel/device/` 里按硬件类型分派。

### 2.6 QEMU 现状与 `force-legacy` 参数

- `mk/components/run.mk:255-265`（`run-aarch64-uefi`）：`-M virt,gic-version=…` + `virtio-blk-device,drive=disk` + `virtio-rng-device` + 显示 + `qemu-xhci` + `usb-kbd`/`usb-mouse`，**当前没有任何 `-netdev` / 网卡设备**。
- DTB 由 QEMU 生成。
- **`force-legacy` 必须用 `-global`（本机 QEMU 11.1.4 实测）**：
  - `qemu-system-aarch64 -M virt,virtio-mmio.force-legacy=off …` → `Property 'virt-11.1-machine.virtio-mmio' not found`（该写法在 QEMU 11.x 的 `virt` 机器上不存在，**不可用**）。
  - `qemu-system-aarch64 -M virt -global virtio-mmio.force-legacy=off …` → 正常启动（可停在 `-S`）。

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
                                     │ virtio_mmio_irq.c（GIC SPI + INTID→    │
                                     │ 回调表 + BSP 串行）        │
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
 * virtio_mmio_negotiate() 的 want_hi/got_hi 是 word 1 的位图，故只导出高字掩码。
 * 命名加 VMMIO_ 前缀，避开 <driver/virtio-net.h> 里同名的 64 位 PCI 掩码。 */
#define VMMIO_F_VERSION_1_WORD 1u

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
u/* 无符号返回：status 的 bit 7（FAILED）在 int32_t 下会变负，调用方按位判定即可。 */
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

/* 特性协商：v2 校验 word 1 的 VMMIO_F_VERSION_1_WORD、写 DRIVER_FEATURES（want 与 got 的交集）、
 * 置 FEATURES_OK 并回读（未置位返回 -EPROTO）；v1 只写低 32 位。
 * want_lo/hi 为期望集合，got_lo/hi 为设备实际提供。 */
int  virtio_mmio_negotiate(struct virtio_mmio_dev *d, uint32_t want_lo, uint32_t want_hi,
                           uint32_t *got_lo, uint32_t *got_hi);
void virtio_mmio_set_driver_ok(struct virtio_mmio_dev *d);

/* 查询设备允许的上限，0 或 UINT32_MAX 表示不可用。每次访问先选择 qidx。 */
int virtio_mmio_queue_limit(struct virtio_mmio_dev *d, uint16_t qidx, uint32_t *out);
/* 分配/清零 ring 页；分配失败只释放本次已分配页，不配置硬件队列。 */
int virtio_mmio_ring_alloc(struct virtio_mmio_ring *r, uint16_t size, bool legacy);
void virtio_mmio_ring_free(struct virtio_mmio_ring *r);
/* 由调用方确定队列大小与发布点。modern 先确认 QueueReady=0，再写地址并置 Ready。
 * legacy 最后写 QueuePFN。ring_free 不撤销已发布队列。 */
int virtio_mmio_queue_program(struct virtio_mmio_dev *d, uint16_t qidx,
                               struct virtio_mmio_ring *r);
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

**网卡队列与 DMA 顺序**

1. 网卡使用 DTB 标明 `dma-coherent` 的 QEMU `virt` 槽位，环和包缓冲用普通可缓存 RAM，由 PA 交给设备。未确认此契约的槽位不绑定网卡。CPU 访问环索引和字段采用定宽小端访问。
2. 装填 descriptor、缓冲和 `avail->ring` → `arch_wmb()` → 发布 `avail->idx` → `arch_wmb()` → 写 `QueueNotify`。初始 RX 预填同样先发布 `idx`，再用写屏障排序到 `DRIVER_OK`。
3. 用 acquire 读取本轮 `used->idx` 快照。确认有未消费条目，再经 `arch_rmb()` 读取 used element 及 RX 缓冲。每轮按快照处理有限数量的条目，按 `used_elem.id` 回收；没有协商 `IN_ORDER`，完成顺序不能由提交顺序推断。见 [Virtio 1.2 §2.7 与 §4.2](https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html)。
4. 网卡深度为 `min(QUEUE_NUM_MAX, 64)` 向下取整到 2 的幂，小于 4 跳过设备。通用层按显式传入的深度分配和编程，设备类型的上下限由调用者决定。

**virtio-blk 的兼容约束**

- 保留 blk 现有的队列尺寸选择、日志、容量读取、注册顺序、超时上限、三描述符链与探测返回值。共享层拆开环内存分配和写设备队列寄存器。
- modern 保持先分配 desc/avail/used，再分配块设备私有 hdr/status 页。五个分配均成功才写队列地址和 `QUEUE_READY`；任一页失败时释放所有成功分配的页，队列地址与 ready 保持原状。
- legacy 保持先分配连续环区域并写 `QUEUE_PFN`，再分配 hdr/status 页。后两页失败时释放已分配的私有页，清 `QUEUE_PFN` 后归还连续环区域。原有 blk 探测及注册失败路径的其它行为在此次抽取中保持兼容。
- blk 使用共享 `virtio_mmio_irq_ack()`，仅回写已定义中断位。QEMU 只置 bit 0/1。

### 3.3 门面 IRQ 钩子 `<arch/virtio_mmio.h>`

```c
typedef void (*arch_virtio_mmio_irq_fn)(uint64_t param);

int arch_virtio_mmio_irq_request(const struct arch_virtio_mmio_slot *slot,
                                 arch_virtio_mmio_irq_fn fn, uint64_t param);
int arch_virtio_mmio_irq_release(uint32_t intid);
```

- 请求成功返回 0。若槽位不是 QEMU `virt`（`qemu_virt` 为假）、无有效 SPI、平台不支持、INTID 已被占用或无法安全配置，返回负 errno，调用方采用轮询。弱默认 request 返回 `-ENOTSUP`，release 返回 `-ENOTSUP`，驱动只在 request 成功后调用 release。
- **执行域**：aarch64 request/release 只接受非中断上下文的 BSP（逻辑 CPU 0）。进入时用 `arch_local_irq_save()` 屏蔽本地 IRQ，在屏蔽区内核对当前 CPU，直到表项和控制器操作结束才恢复 IRQ。调用方不得从 handler 内调用。运行期控制调用方必须保证该任务在 BSP 执行且按实例串行调用 stop（§3.4）。门面遇到非 BSP 调用返回 `-EPERM`，不修改状态。
- **DTB 契约**：槽位记录有效 SPI INTID、触发类型与 DMA 一致性标志。aarch64 解析接受 SPI 的上升沿（1）和高电平（4），并核验 GIC 中断描述与 INTID 范围。其余 IRQ 形态记为不可用，网卡仍可在 DMA 一致的槽位以轮询方式工作。保留 blk 的识别与原有 level slot 支持。
- **开始接管**：在控制器中确认目标 SPI 被屏蔽且未 active，GIC 表中无已有 handler。按 DTB 设置触发类型，主目标的 QEMU virtio-mmio SPI 是上升沿。设备已复位且尚未置 `DRIVER_OK` 时才清陈旧 pending，然后初始化门面表项并安装 trampoline，以 BSP 为唯一目标配置并使能 SPI。GICv2 用目标字节，GICv3 用 BSP affinity。现有 SPI 状态和触发模式帮手仅覆盖 GICv2，GICv3 的等价操作在 GIC 层补齐。
- **失败与释放**：安装失败只撤销本门面的临时表项。使能操作在使能写入前完成可失败的校验和路由配置，避免返回失败后留下可递送的 handler。release 只处理本门面拥有的 INTID，先屏蔽 SPI 并确认屏蔽生效（GICv3 等待 distributor 写入完成，GICv2 确认 enable 位已清），再注销 GIC handler、清表项并恢复本地 IRQ。屏蔽确认须有上限。若无法确认，保留 handler、引用的实例和 IRQ 所有权，返回错误，由 §3.4 保留 DMA 内存并退役该实例。清 pending 只允许在开始接管的静默阶段，不在设备已能产生新事件之后执行。
- **同步依据**：接管前 SPI 是禁用且非 active 的，接管后仅路由到 BSP，BSP 在 handler 返回且完成 EOI 前不能执行普通控制调用。释放屏蔽本地 IRQ 后，BSP 也不会开始新派发。因此无其它 CPU 可能持有该 SPI 的旧派发，表项可以在确认屏蔽后复用，无需在途计数、代次令牌或修改通用 GIC 表的并发协议。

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
    uint32_t                active_ops;       /* 尚未退出的 xmit/poll_rx/get_link */
    bool                    stopping;         /* 闸门已关闭：新的 op 直接返回 */
    /* RX：descriptor i ↔ rx_buf[i] 一一对应；回补时把 used 给的 id 写回当前可用环槽 */
    uint64_t                rx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *rx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    /* TX：descriptor i ↔ tx_buf[i] 一一对应；tx_busy[i] = 已提交未回收 */
    uint64_t                tx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *tx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    bool                    tx_busy[VIRTIO_NET_MMIO_VQ_SIZE];
    uint16_t                tx_inflight;
    bool                    rx_fault, tx_fault; /* 各自在环锁下置位，直到 stop */
    uint16_t                rx_last_used, tx_last_used;   /* 实施时由 virtio_mmio_ring.last_used_idx 承载 */
    volatile uint32_t       irq_count;        /* 诊断计数 */
    uint32_t                rx_dropped, rx_bad_id, tx_bad_id;
    bool                    warned_bad_id;    /* 越界 id 每实例只 log_warn 一次（实施时按 RX/TX 拆成两个标志） */
    bool                    warned_undef_isr; /* 未定义中断位每实例只 log_warn 一次 */
    bool                    ready, retired;   /* 发布前置 ready，控制路径串行维护 retired */
    bool                    reset_confirmed;  /* stop 成功后保持，重复调用直接返回 */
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
#define VIRTIO_NET_MMIO_DEVICE_ID                    1u
#define VIRTIO_NET_MMIO_F_MAC                 (1u << 5)  /* word 0 */
#define VIRTIO_NET_MMIO_F_STATUS              (1u << 16) /* word 0 */
#define VIRTIO_NET_MMIO_LINK_UP             1u         /* config status bit 0 */
/* 上述四个名字加 MMIO 前缀，避开 <driver/virtio-net.h> 的 PCI 同名宏。 */
#define VIRTIO_NET_MMIO_MAX_DEVS         4u
```

**探测与协商顺序**（每槽位独立，失败即 teardown 并继续）

1. 只读探测槽位，核验设备 ID、modern version 和一致 DMA。QEMU `virt` 由根 DTB 的 `linux,dummy-virt` compatible 识别，匹配的槽位还须带 `dma-coherent`。空槽和其他设备跳过；legacy net 或未确认一致 DMA 的 net 跳过并记录原因。匹配后分配实例，初始化 TX、RX 和操作三把锁。
2. 写零复位并限时读回 0，成功后标记 `ACKNOWLEDGE`，再标记 `DRIVER`。复位超时按 §4 处置。
3. 要求 MAC 和 feature word 1 的 bit 0（VERSION_1）；有 STATUS 才协商 STATUS。只写期望与设备提供位的交集，设置并读回 `FEATURES_OK`。
4. 分配并编程 RX(0)/TX(1) 两条 modern 队列。按 `ConfigGeneration` 前后比对读取 MAC，最多尝试 `VIRTIO_NET_MMIO_CFG_RETRIES` 次。MAC 用六次 8 位读；只有协商到 STATUS 才在同一快照中读取对齐的 16 位 status。
5. 预填 RX，按 §3.2 发布 `avail->idx`。在设备仍处于 `DRIVER_OK=0` 时请求 SPI（§3.3）。成功则记录实际 INTID 与 `irq_mode=irq`；失败则设置两条队列的 `VRING_AVAIL_F_NO_INTERRUPT`，记 `irq_mode=poll` 并继续。轮询模式不依赖该 SPI 递送，配置变更不受 avail flag 控制。
6. 用 DMA 写屏障将环初始化及中断标志排在 `DRIVER_OK` 之前，再置 `DRIVER_OK`，用 MMIO 屏障保证状态写入先于首次 RX notify。置 `ready = true` 后构造并注册 `net_device`。任一已修改设备的失败路径按 §4 回收。

**操作准入、停止与失败回收**

- `op_enter()` 在 `op_lock` 下检查 `ready && !stopping`，通过后增加 `active_ops`。`op_exit()` 在同一把锁下递减。持锁区只更新状态和计数，且释放 `op_lock` 后才允许进入 TX/RX 锁或访问 MMIO。设备中断回调的生命周期由 §3.3 单独管理。
- 运行期 `stop()` 仅由按实例串行的控制路径在 BSP 非中断上下文调用。先在 `op_lock` 下永久关闭准入。如果 `active_ops != 0`，返回 `-EAGAIN`，此时不屏蔽 IRQ、不复位，也不释放。调用方须让已有操作运行完后重试，不能在回调内或持有收发所需的锁时循环重试。探测期实例尚未发布，计数为零，可直接回收。
- 准入关闭且计数归零后，若持有 IRQ，调用 `arch_virtio_mmio_irq_release()`。屏蔽确认失败时保留 handler、实例和 DMA 内存，标记 `retired`，返回 `DEVICE_UNSAFE`，不得继续复位。非 BSP 的控制调用无权改变已持有 IRQ 的实例。
- 随后写 `status=0` 并限时读回。超时则标记 `retired`，保留环、缓冲、实例并记录槽位地址和保留页数，返回 `DEVICE_UNSAFE`。确认复位后可释放 DMA 缓冲和环；探测失败还释放未发布的 `net_device` 和实例，运行期保留两者供已有引用使用。成功的 stop 记为 `reset_confirmed`，后续 stop 直接返回 0；已退役实例返回 `DEVICE_UNSAFE`，不重新操作硬件。
- `get_link()`、`poll_rx()`、`xmit()` 必须成对调用准入和退出函数；拒绝准入分别返回 false、0 帧和 `-ENODEV`。

**收发路径**

- `xmit(dev, pbuf)`：在分配或复制前检查 `pbuf` 与长度，`tot_len + 12 > PAGE_4K_SIZE` 返回 `-EMSGSIZE`。通过 `op_enter()` 后取得 `tx_lock`，已有 `tx_fault` 时返回 `-EIO`，否则先回收完成项，再取空闲槽及一页 DMA 缓冲。若回收发现结构性故障，本次也返回 `-EIO`。队列满或分配失败返回 `-ENOMEM`。填充 12 字节头（含 **`num_buffers = 0`**），将载荷复制完整后记录该槽位的 DMA 地址和所有权，再填写 descriptor、写 `avail->ring`、发布 `idx` 并 notify TX。部分复制失败时归还尚未发布的页。任何已通过准入的返回路径统一在取得 TX 锁后解锁，并调用一次 `op_exit()`。
- **TX 回收**：读取本轮 used index 快照。若未消费条目数超过当前已提交数量，将队列置为故障，不按可疑完成项释放 DMA。否则在 DMA 读屏障后处理快照，以 `used_elem.id` 定位在途槽位，验证 ID、槽位所有权，然后归还页、清空 PA/VA 及 busy 位并减少在途数。无效或重复完成在 TX 锁下置 `tx_fault`，跳过后续 TX 回收和提交，未确认完成的 DMA 页保留到 BSP 控制路径确认复位。
- `poll_rx(dev, budget)`：通过准入后取得 `rx_lock`，先获取 used index 快照。已有 `rx_fault` 或无新条目时跳过 RX 循环，仍释放 RX 锁、检查 TX 完成并归还操作计数。若索引差超过队列容量则在 RX 锁下置 `rx_fault`。经 DMA 读屏障后，最多消费 `min(新条目数, budget, 64)` 个 used element。丢弃的条目同样消耗 budget，返回值只计递交的帧。逐条读 ID 和长度再推进 `rx_last_used`。
  - ID 越界或同一快照内重复则在 RX 锁下置 `rx_fault`，不按该条目回补。后续轮询跳过该队列，DMA 页保留到 BSP 控制路径确认复位。收发回调只记录故障并退出准入，自动恢复属于后续运行期工作。
  - `len < 12 || len > VIRTIO_NET_MMIO_RX_BUF_SIZE` → `rx_dropped++`，仍回补；
  - `num_buffers != 1`（`vring_load16(rx_buf_va[id] + 10)`，**设备写入的 RX 头**）→ `rx_dropped++`（未协商 `MRG_RXBUF` 时设备 MUST 写 1），仍回补；
  - `data_len = len - 12`；`data_len == 0 || data_len > VIRTIO_NET_MMIO_MAX_FRAME` → `rx_dropped++`，仍回补；
  - 否则分配 pbuf 并完整复制载荷，复制失败释放 pbuf 并计丢弃。复制成功的帧先留在有限的本地批次，退出 RX 锁后再按顺序调用 `net_receive`，仅在它拒绝接收时由调用者释放 pbuf。
  - **回补**：把 `id` 写回**当前可用环槽** `vring_store16(&avail->ring[avail->idx % rx_qsize], id)` → `arch_wmb()` → `__atomic_store_n(&avail->idx, idx + 1, RELEASE)`（必须在把帧拷进 pbuf 之后）；
  - 回补后若队列未故障且有新发布条目，执行 DMA 写屏障并 notify。退出 `rx_lock` 后才递交已复制的帧，最后在 `tx_lock` 下执行一次 TX 回收并退出准入。
- `get_link()`：准入关闭时返回 false。在一次已准入的操作中，协商到 STATUS 才以 2 字节对齐读取 `status & VIRTIO_NET_MMIO_LINK_UP`，否则按可用链路报告 true。status 是单个 16 位字段，MMIO 配置空间按字段宽度访问本身即原子，无需再做 `ConfigGeneration` 前后比对（该比对只用于探测期的 MAC+status 组合快照）。退出时归还操作计数，保证 stop 在复位前也排空此项。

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

**子系统注册与启动时序**

```c
#ifndef OS01_HOST_TEST
static const char *const virtio_net_mmio_requires[] = { "device-boot" };

static int virtio_net_mmio_subsys_register(void)
{
    if (arch_virtio_mmio_slot_count() == 0)
        return 0;
    return register_subsys_deps("virtio-net-mmio", virtio_net_mmio_init,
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
- x86_64 由 `$(wildcard driver/*.c)` 自动编译两个公共源文件。槽位计数弱桩返回 0，initcall 跳过子系统注册，运行日志和启动依赖表维持原状。
- 不新增头目录：公共头放 `kernel/include/driver/`，与 `kernel/driver/` 对应。
- 子系统注册与 `SUBSYS_INITCALL` 一律包在 `#ifndef OS01_HOST_TEST` 内（与 `virtio_blk.c` 一致），宿主测试不链接本驱动。现有 `test_aarch64_virtio_mmio_map` 直接链接映射对象且无 GIC 依赖；IRQ 强实现独立成新的架构源文件，由内核源表收集。

### 3.6 与任务 2 的接口约束

1B 提供、任务 2 必须遵守的约束：

1. **顺序保证（1B 已实现）**：`virtio-net-mmio` 声明依赖 `device-boot`，因此 `net_device_init()`（`memset` 清表）一定先于 MMIO 网卡注册执行。
2. **任务 2 的可选加固**：把 `net_device_init()` 改成幂等（`s_net_devices_initialized` 已为真时直接返回 0，不再 `memset`），作为顺序依赖之外的第二道保险。1B 不改 `kernel/net/*`。
3. **任务 2 的阻塞验收项**：翻 `OS01_HAS_NET=1` 并调 `net_lwip_start()` 后，串口必须仍能看到 MMIO 注册的 eth0（`net: registered eth0` 之后 lwIP 为其建 `netif` 并 `dhcp_start()`）。
4. **1B 的可执行断言**：`subsys: init  device-boot ... ok` → `net: registered eth0` → `subsys: init  virtio-net-mmio ... ok`。注册日志在子系统 init 内打印，框架在 init 返回后才打印成功行。
5. **1B 无法自证的部分**：`OS01_HAS_NET=0` 下 `net_lwip_start()` 不被调用，lwIP 可见性只能在任务 2 取证——任务 2 的验收清单承接此项（§5.2）。

## 4. 失败回收与降级矩阵

探测失败和运行期停止共用 §3.4 的回收顺序。探测时实例尚未发布，运行期先关闭操作准入，再处理在途操作和硬件。

| 失败点 | 处置 | 启动影响 |
|---|---|---|
| `MAGIC` 不符 / `DEVICE_ID != 1` / `version != 2` | 跳过该槽位（此时未写过任何寄存器，无需复位或释放；v1 额外 `log_warn`） | 无 |
| `reset_and_ack` 失败（等读回 0 超时） | `log_err`（含 base 与保留页数），实例 `retired`，**不释放**任何内存，跳过槽位 | 无（OPTIONAL） |
| 写 ACK 或 DRIVER 后校验失败 | 记录错误，重新写零、确认复位后释放未发布实例 | 无 |
| 缺 `VIRTIO_NET_F_MAC` 或 `FEATURES_OK` 被拒 | teardown（此时 IRQ 未取得、环未建）→ 复位并等读回 0 → 释放实例 | 无 |
| 队列建立失败 / `QUEUE_NUM_MAX` 过小或取整到 2 的幂后 < `min_size` | 确认复位后释放已建队列 | 无 |
| RX 预填 `alloc_4k_page()` 失败 | 确认复位后释放已分配缓冲与环 | 无 |
| `net_device_register()` 失败（MAC 全零、ops 不全、表满） | 先释放已持有的 IRQ，确认复位后释放缓冲、环和未发布对象 | 无 |
| `arch_virtio_mmio_irq_request` 失败（`intid == 0`、非 SPI、已被占用、表满、使能失败） | `irq_owned = false`、`irq_mode = NIC_POLL` + `log_warn`，继续；**不得**对未取得所有权的 INTID 调 `irq_release` | 无（轮询保底） |
| 复位超时（任意步骤之后） | `log_err`（含 base 与保留页数），实例 `retired`，**保留全部 DMA 内存与实例**，不注册、不提供服务，跳过槽位 | 无（有意保留） |
| `arch_virtio_mmio_map_early()` 失败 | `log_err`，subsys 返回错误 | OPTIONAL：仅 `[boot-3] WARN` |
| IRQ 屏蔽或设备复位未确认 | 实例退役，保留所有可能被访问的对象。运行期返回 `DEVICE_UNSAFE`，探测期记录后继续其它槽位 | 无（有意保留） |
| `stop()` 尚有已准入操作 | 关闭准入并返回 `-EAGAIN`，等待调用方重试 | 不适用于探测期 |

**不变量**

1. IRQ 的安装、派发与释放都由 BSP 串行处理。未取得所有权的 INTID 保持原状。
2. 释放 DMA 内存前必须确认 IRQ 已屏蔽（若持有）且 `status` 已读回 0。无法确认时保留硬件可能访问的对象，实例退出服务。
3. 停止后 `xmit`、`poll_rx` 和 `get_link` 都无法进入。所有已准入操作退出后才可复位。

---

## 5. QEMU 接线与验收

### 5.1 `AARCH64_NET` 开关

`mk/components/run.mk` 的 `run-aarch64-uefi`（:255-265）新增 opt-in 开关：

- `AARCH64_NET` 默认 `off`（非法值直接 `$(error)`，与 `SSH=on/off` 同风格）。
- `on` 时：保留 `-M virt,gic-version=…`，另加 `-global virtio-mmio.force-legacy=off`（见 §2.6）以及 `-device virtio-net-device,netdev=net0 -netdev user,id=net0`。
- `force-legacy=off` 是 `-global`，对机器上**所有** virtio-mmio 设备生效 → virtio-blk 也走 modern v2。virtio-blk 两条路径都支持，验收第 5 项（网卡与根盘共存）正是对这一点的实测。
- `off` 时：QEMU 命令**逐字不变**，既有 aarch64 测试与镜像假设零影响。

### 5.2 验收清单

| # | 检查 | 期望 |
|---|---|---|
| 1 | `make PROFILE=aarch64-clang aarch64-uefi` | 编译链接通过；net/lwIP 相关警告 0 |
| 2 | `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 aarch64-uefi` | 仍可构建；产物不含 `virtio_net_mmio.o` 与 lwIP 符号 |
| 3 | `make PROFILE=x86_64-clang kernel.bin` | 回归通过（共享层重构 + 新驱动双架构编译） |
| 4 | `make test-host` / `make test-static` | 全绿（含 `driver_model_boundary_audit`、`header_object_audit`） |
| 5 | `AARCH64_NET=on` 启动产品镜像 | 串口出现 `virtio-net-mmio: eth0 @ <base> MAC <6 字节> irq=<spi> trigger=edge irq_mode=irq rxq=<n> txq=<n>`，SPI 非零且匹配选中的 DTB slot 与 `net: registered eth0 (MAC …, link up)`；`rxq`/`txq` 为 2 的幂；根盘仍挂载并进入 shell（**网卡与 virtio 根盘共存**） |
| 6 | 默认 `AARCH64_NET=off` 启动 | virtio 根盘正常挂载并进入 shell，允许网卡子系统记录一次未发现设备，禁止出现网卡注册行 |
| 7 | 使用另一个 GIC 版本启动同一产品镜像 | 使用 `AARCH64_GIC_VERSION=3` 重复第 5 项，默认 GICv2 也须通过 |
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
| `net_device` 在 `OS01_HAS_NET=0` 下注册但无 `netif` | `net_receive()` 返回 `-ENETDOWN`，收包被丢弃 | 预期行为；驱动对 `net_receive` 失败只 `pbuf_free`，不记错误、不重试。任务 2 上线后自动接通 |
| GIC SPI 与其他设备冲突 / 门面 IRQ 表满 / `intid == 0` | `gic_register_handler` 返回 -2、门面返回 `-EBUSY`/`-ENOSPC` | 退回 `NIC_POLL` + `log_warn`，不影响收发；**绝不对未取得所有权的 INTID 调 `gic_unregister_handler`** |
| 释放早于复位确认 | 设备 DMA 踩已释放页（内存破坏） | 统一走 teardown（IRQ release → `status=0` 等读回 0 → 释放 DMA）；`stop()` 保留已发布的实例对象；超时保留 DMA 内存 |
| 复位等待超时 | 有意保留 DMA 内存（安全优先），可能掩盖内存不足 | `log_err` 打印 base 与保留页数；实例 `retired` 后不再触碰该槽位；继续探测其它槽位 |
| 误用 10 字节 legacy 头 | 帧偏移两字节，**启动注册日志仍可能通过** | 头常量固定 `VIRTIO_NET_MMIO_HDR_SIZE 12`；TX 长度、RX 偏移与长度校验、`num_buffers` 校验全部按 12 字节；任务 2 的双向收发是最终取证 |
| modern-only 与 QEMU 默认 legacy 冲突 | 探测不到网卡 | 开关内显式 `-global virtio-mmio.force-legacy=off`；v1 槽位只 warn 不失败 |
| 任务 2 未遵守注册顺序约束 | `net_device_init()` 的 `memset` 清掉已注册 eth0 | 1B 已声明依赖 `device-boot`；任务 2 另把 `net_device_init()` 改幂等；lwIP 可见性列为任务 2 阻塞验收项 |
| RX/TX 缓冲每包一页（4 KiB） | 内存占用 64×2 页/实例 | 首期可接受（x86 驱动同策略）；后续可换池化 |
| 实例自旋锁未初始化 | 首次加锁时无法继续 | 在发布前 `spin_init()` 初始化 TX、RX 和操作锁（§3.4） |
| IRQ 表项被并发派发和拆除 | 回调可能引用已释放的实例 | SPI 只路由到 BSP，BSP 屏蔽本地 IRQ 后安装和释放（§3.3） |
| `stop`/复位与在途收发竞争 | 复位期间仍有 op 发布描述符或写 notify | 关闭准入并等现有操作退出后才屏蔽 IRQ 与复位（§3.4） |
| 配置读取非原子 | MAC/status 快照跨配置变更，读到半新半旧 | `ConfigGeneration` 前后比对 + 重试上限 `VIRTIO_NET_MMIO_CFG_RETRIES`（§3.4） |
| 未定义中断位被整字写回 `InterruptACK` | 违反规范、可能误清事件 | `virtio_mmio_irq_ack()` 内部掩码到 `0x3`；handler 另做限频告警（§3.2、§3.4） |
| blk 的诊断和队列访问变化 | QEMU 的 blk SPI 可能由 0 变为实际 INTID；共享层检查 QueueReady 并仅回写已定义 ACK 位 | blk 继续轮询，保持根盘两种传输版本的布局、队列发布顺序及分配失败回滚路径（§3.2） |
| TX 头 `num_buffers` 写错（v2 写 1） | 违反 §5.1.6.2.1，设备侧实现可能误判 | TX 写 0、RX 校验设备写 1；方向性依据见 §2.2 |

**1B 明确不修、留作后续的既有项**：`virtio_blk.c` 的失败路径不释放环页、复位后不等 `status` 读回 0（共享层已提供 `virtio_mmio_reset()`，改用需单独评估对根盘回归的影响）。

---

## 7. 变更文件清单

**新增**
- `kernel/include/driver/virtio_mmio.h` — 共享传输层公共头（含 `virtio_mmio_reset()`、环分配与队列编程、`vring_load16`/`read8`/`read16`/`config_generation`、ISR 掩码常量）
- `kernel/driver/virtio_mmio.c` — 共享传输层实现 + 弱门面桩（含新 IRQ 钩子弱默认）
- `kernel/include/driver/virtio_net_mmio.h` — net 驱动公共头（实例结构、12 字节头常量、`virtio_net_mmio_init()`）
- `kernel/driver/virtio_net_mmio.c` — virtio-net over virtio-mmio 驱动
- `kernel/arch/aarch64/driver/virtio_mmio_irq.c` — BSP 上的 GIC SPI 安装、释放与回调适配，独立于 host map 夹具链接的映射对象

**修改**
- `kernel/driver/virtio_blk.c` — 改用共享传输层，移除本地寄存器/环/弱桩定义（可观察行为不变）
- `kernel/include/arch/virtio_mmio.h` — 新增 `arch_virtio_mmio_irq_request()` / `_release()` 与回调类型
- `kernel/arch/aarch64/driver/virtio_mmio.c` — 槽位门面转发触发类型和 DMA 一致性属性
- `kernel/arch/aarch64/platform/dtb_parse.c` / `kernel/include/arch/aarch64/dtb.h` — 将 SPI 触发类型与 DMA 一致性传到 virtio-mmio 门面
- `kernel/arch/aarch64/intr/gic_driver.c` / `kernel/include/arch/aarch64/gic.h` — GICv3 SPI 状态、触发模式与屏蔽确认支持
- `kernel/Makefile` — aarch64 源表加入两个新文件（net 驱动受 `ARCH_ENABLE_LWIP` 门控）
- `mk/components/run.mk` — `AARCH64_NET=on|off` 开关（`on` 时 `-global virtio-mmio.force-legacy=off` + `virtio-net-device`）
- `docs/arch.md` / `docs/roadmap.md` / `docs/changelog.md` — 1B 状态与证据

**不变（明确不触碰）**
- `kernel/include/arch/features.h`（`OS01_HAS_NET` 仍 0）、`kernel/net/*`（含 `net_device_init()` 的幂等改造，属任务 2）、`kernel/device/boot.c`、`kernel/driver/virtio-net.c`（x86 PCI）、`qemutests/test_boot_facade_headers.py`
