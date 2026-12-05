# AArch64 virtio-net MMIO 接入（roadmap P2「aarch64 网络栈接入」1B）设计方案

**状态**：待评审（设计已与用户确认范围，待审阅后进入实施计划）
**日期**：2026-12-05
**适用架构与目标仓库**：AArch64（`/home/aagu/OS01`，OS01 内核）；x86_64 仅承担编译覆盖，不改变运行期行为
**关联文档**：[roadmap 1B](../../roadmap.md#aarch64-网络栈接入) · [arch.md 缺口 1](../../arch.md#缺口-1网络栈接入os01_has_net-01) · [subsys 注册规范](../../subsys/subsys.md)

---

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **在 QEMU `virt` 上通过 virtio-mmio 接入一块 virtio-net 网卡**：识别 `MAGIC/VERSION/DEVICE_ID`，完成 modern（v2）特性协商，读 MAC，建立 RX/TX 两条 split virtqueue，完成 DMA 缓冲与内存屏障，并注册 `struct net_device`。
2. **复用 virtio-blk 已验证的 MMIO 接入基础**：把 `kernel/driver/virtio_blk.c` 里的 virtio-mmio 传输层（寄存器映射、status/feature、环页分配、modern/legacy 队列建立、notify、中断 ack）抽成共享单元，virtio-blk 与 virtio-net 共用；`virtio_blk.c` 行为不变。
3. **驱动保持架构中立**：槽位枚举与早映射继续走 `<arch/virtio_mmio.h>` 门面；GIC SPI 注册经新增的门面 IRQ 钩子，aarch64 在 `kernel/arch/aarch64/driver/virtio_mmio.c` 提供强覆盖。
4. **失败可回收、缺设备可启动**：任一阶段失败释放全部环页与缓冲、复位设备、继续探测下一槽位；无网卡或探测失败不阻断启动。
5. **中断路径就位**：注册 GIC SPI，handler 读 `INTERRUPT_STATUS` → 写 `INTERRUPT_ACK` → `sys_mbox_wake()` 唤醒 tcpip 线程；注册失败退回纯轮询。轮询始终是权威收包路径。
6. **本轮验收以启动日志断言为准**：网卡与 virtio 根盘共存、缺网卡正常启动。报文级双向收发证据按用户决定留到任务 2/3。

### 1.2 非目标（本轮明确不做）

- 不翻 `OS01_HAS_NET`（仍为 0）、不开放 13 项 socket syscall、不调用 `net_lwip_start()`、不建立 lwIP `netif`——属任务 2。
- 不移植网络 E2E（`SUITE=network` 等价验收、DHCP `10.0.2.20`、`hostfwd`、`/bin/nettest`）——属任务 3。
- 不实现 legacy（v1）virtio-mmio 的 **net** 路径：QEMU 侧显式 `virtio-mmio.force-legacy=off`。共享传输层仍保留 v1 队列建立给 virtio-blk。
- 不协商 `VIRTIO_NET_F_MRG_RXBUF` / `CSUM` / `GUEST_CSUM` 等卸载特性，`virtio_net_hdr` 固定 10 字节。
- 不做多队列、链路状态变化通知（`VIRTIO_NET_F_STATUS` 仅用于 `get_link` 读取）、卸载或 TSO。
- 不新增宿主测试与 QEMU MODE（用户选择「仅启动日志断言」）。

### 1.3 设计原则

- **架构中立优先**：驱动放 `kernel/driver/`，硬件差异只经 `<arch/virtio_mmio.h>` 门面；不引入 x86 专属头或 `inl/outl`。
- **共享层零语义扩张**：共享传输层只搬寄存器/环的机械操作，不含 blk/net 语义；`virtio_blk.c` 的日志、容量读取、块设备注册保持原样。
- **失败即回收**：所有分配点成对释放；设备复位（`status = 0`）后再判定失败。
- **日志走 `log_info/log_warn/log_err`**（`docs/log/log.md`），不用 `serial_printk` / `color_printk`。
- **不触碰既有门禁**：`OS01_HAS_NET`、`qemutests/test_boot_facade_headers.py:163` 的静态断言、aarch64 自测变体的「关闭网络」约定全部保持。

---

## 2. 现状与约束（源码核实）

### 2.1 virtio-blk 的 MMIO 接入基础（复用起点）

- 门面 `kernel/include/arch/virtio_mmio.h:16-32`：`struct arch_virtio_mmio_slot { uint64_t base; uint32_t irq; }` 与三个钩子 `arch_virtio_mmio_map_early()` / `_slot_count()` / `_slot_get()`。
- aarch64 强覆盖 `kernel/arch/aarch64/driver/virtio_mmio.c`：`aarch64_virtio_mmio_prepare()`（:33-108）在 SMP 前把每个 DTB 槽位的 `[base, base+0x200)` 以 2 MiB `Device-nGnRnE` 块映射进 TTBR1（并做 RAM 重叠与 handoff 校验）；`arch_virtio_mmio_slot_get()`（:120-131）把 DTB 的 `spi` 填进 `out->irq`。
- DTB 槽位 `kernel/include/arch/aarch64/dtb.h:22-26`：`struct aarch64_virtio_mmio_slot { uint64_t base; uint32_t spi; }`（`spi` 为 GIC SPI INTID = 32 + DTB nr，0 表示未知）；访问器 `dtb_virtio_mmio_count()` / `dtb_virtio_mmio_get()`（:76-78）。
- `kernel/driver/virtio_blk.c` 现有传输层：寄存器映射（:49-73）、status/feature 常量（:75-87）、vring 读写助手（:124-139）、环页分配 `alloc_ring_page()`（:142-151）、modern 队列建立（:282-325）、legacy 队列建立（:327-378）、探测与协商（:380-477）、`virtio_blk_init()` 遍历槽位（:479-507）、子系统注册（:509-521，`SUBSYS_PHASE_STORAGE`，**non-OPTIONAL**）。弱默认 `arch_virtio_mmio_*` 桩也在此文件（:31-47）。
- 传输特征：modern 队列 = 3 个独立 4 KiB 页（desc/avail/used）+ `QUEUE_READY`；legacy 队列 = `alloc_pages(ZONE_NORMAL, 2, 0)` 两页区域 + `QUEUE_ALIGN`/`QUEUE_PFN`；完成靠轮询 `used->idx`（`__atomic_load_n(ACQUIRE)`），提交前 `__atomic_store_n(&avail->idx, RELEASE)`；`virtio_blk_transfer()` 末尾读 `INTERRUPT_STATUS` 并写 `INTERRUPT_ACK`。

### 2.2 既有 x86 virtio-net（形状参照，传输不可复用）

- `kernel/driver/virtio-net.c` 走 **PCI legacy IO-port** 传输（`inl/outl`，:31-38），`virtio_net_setup_hw()`（:93-174）演示了 reset → ACKNOWLEDGE/DRIVER → 特性协商（要求 `VIRTIO_NET_F_MAC`，可选 `VIRTIO_NET_F_STATUS`）→ 建 RX(0)/TX(1) 队列 → 预填 RX 缓冲 → `DRIVER_OK` → 读 MAC → notify 的完整顺序。
- `net_device_ops` 四回调形状（:242-331）：`poll_rx` 从 `used` 环取帧、剥 10 字节头、`pbuf_alloc(PBUF_RAW,…,PBUF_POOL)` + `pbuf_take` 后 `net_receive(dev, p)`，再回收描述符并在 `count > 0` 时 notify RX；`xmit` 在 `tx_lock` 下先回收已用描述符、分配一页、前置 10 字节头、`pbuf_copy_partial` 拷载荷、`arch_wmb()` 后推进 `avail->idx` 并 notify TX；`get_link` / `stop`（`stop` 写 `status=0` 并在复位失败时 `device_quarantine`）。
- 中断（:334-344、:430-447）：handler 只做「读 ISR → `sys_mbox_wake()`」，重活留给 tcpip 线程；注册失败则 `NIC_POLL`。

### 2.3 net_device 契约与 lwIP 适配层

- `kernel/include/net/device.h:24-43`：`net_device_ops` 必须同时提供 `xmit` / `poll_rx` / `get_link` / `stop`；`struct net_device` 含 `name/mac/mtu/link_up/parent/ops/priv/adapter/present/last_error`。
- `kernel/net/device.c:25-106` `net_device_register()`：要求 ops 四回调齐全、MAC 非全零；注册表**惰性**调用 `net_device_init()`（:57-59），按槽位赋名 `eth%d`（:83），`mtu==0` 时补 1500，`dev->link_up = dev->ops->get_link(dev)`（:91），并打 `net: registered %s (MAC …, link %s)`。
- `kernel/net/device.c:162-181` `net_receive()`：`dev->adapter == NULL` 时返回 `-ENETDOWN`。**1B 阶段 `OS01_HAS_NET=0`，`net_lwip_start()` 不会被调用**，因此没有任何 `netif` 绑定到 `adapter`——收包路径可运行但没有消费者，这正是「双向证据留到任务 2/3」的原因。
- `kernel/net/lwip.c:69-96`：适配层 `linkoutput` 调 `ndev->ops->xmit`；`net_lwip_start()`（:176-255）在 `net_device_count() > 0` 时为每个 `net_device` 建 `netif` 并 `dhcp_start()`。

### 2.4 aarch64 中断与日志

- GIC handler 注册：`gic_register_handler(intid, fn, param, name)`（`kernel/include/arch/aarch64/gic.h:132-135`，0 / -1 越界 / -2 已注册）、`gic_unregister_handler()`、`gic_get_handler()`；SPI 使能 `gic_irq_configure(intid, enable, prio, targets)` / `gic_irq_configure_cpu(intid, enable, prio, cpu)`（:144-145）。handler 签名 `void (*)(uint32_t intid, uint64_t param, pt_regs_t *regs)`（:17）。
- 既有 SPI 挂载范例：`kernel/arch/aarch64/platform/console.c:255-278`（PL011 RX）——`gic_register_handler` + `gic_irq_configure_cpu(intid, true, 0x00, 0u)`，失败即降级为轮询并 `log_warn`。
- 唤醒 tcpip 线程的入口是 `sys_mbox_wake()`（`kernel/include/ipc/mbox.h`，实现 `kernel/ipc/mbox.c` → `kernel/net/sys_arch.c`），在 `tcpip_init()` 之前调用是安全 no-op。
- aarch64 内核日志实现仅支持 `%s/%u/%d/%lu/%lx/%lX/%p`（见 PCIe spec §2.1 第 3 条），**格式化 MAC 时不要用 `%02x`**，逐字节手工拼或用 `%x`。

### 2.5 构建接线与门控（1A 之后的现状）

- `kernel/arch/aarch64/make.config:50`：`ARCH_ENABLE_LWIP = $(if $(strip $(KERNEL_SELFTEST)),0,1)`——产品内核启用网络构建，自测变体关闭。
- `kernel/Makefile:229-236`：aarch64 显式源表在 `ifneq ($(ARCH_ENABLE_LWIP),0)` 下纳入 `net/{device,lwip,lwip_sys_arch,net,socket,sys_arch}.c` + `ipc/mbox.c` + `syscall/sys_net.c`。
- `kernel/Makefile:375-376`：`ARCH_C_SOURCES` 经 `ARCH_SOURCE_DIRS` 收集 `arch/aarch64/<dir>/*.c`（含 `driver/`），新增 aarch64 门面文件自动入表。
- `kernel/Makefile:270-303`：x86_64 用 `$(wildcard driver/*.c)`（排除 `driver/fb_test.c`），新增的 `kernel/driver/*.c` 会自动进入 x86 构建。
- 静态审计 `qemutests/driver_model_boundary_audit.py`：禁止 `os01_netif`（仅 `kernel/net/`、`kernel/include/net/`，白名单 `kernel/net/net.c`）、`pci_find_device`（全 `kernel/`）、`port_num`（block 层）、x86 内联/APIC（`kernel/bus/`）、以及 `kernel/net/`+`kernel/device/` 里的 `is_e1000/is_virtio/nic_kind/hw_kind` 硬件类型分派。新驱动落在 `kernel/driver/`，不触发任何规则，但**不得**在 `kernel/net/` 或 `kernel/device/` 里按硬件类型分派。

### 2.6 QEMU 现状

- `mk/components/run.mk:255-265`（`run-aarch64-uefi`）：`-M virt,gic-version=…` + `virtio-blk-device,drive=disk` + `virtio-rng-device` + 显示 + `qemu-xhci` + `usb-kbd`/`usb-mouse`，**当前没有任何 `-netdev` / 网卡设备**。
- DTB 由 QEMU 生成；`virtio-mmio.force-legacy` 是 `-M virt` 的机器属性。

---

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
                                     │ virtio_mmio.c（+ GIC SPI 注册）     │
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
void     virtio_mmio_write_status(struct virtio_mmio_dev *d, uint32_t status);
uint32_t virtio_mmio_read_status(const struct virtio_mmio_dev *d);

/* 探测：填 d->regs/base/version/device_id；MAGIC 不符或 device_id 不符返回 false。 */
bool virtio_mmio_probe(struct virtio_mmio_dev *d, uint64_t base, uint32_t want_device_id);

/* 复位并置 ACKNOWLEDGE|DRIVER；失败返回负 errno。 */
int  virtio_mmio_reset_and_ack(struct virtio_mmio_dev *d);

/* 特性协商：v2 校验 VIRTIO_F_VERSION_1、写 DRIVER_FEATURES、置 FEATURES_OK 并回读；
 * v1 只写低 32 位。want_lo/hi 为期望集合，got_lo/hi 为设备实际提供（供调用方判断必需位）。 */
int  virtio_mmio_negotiate(struct virtio_mmio_dev *d, uint32_t want_lo, uint32_t want_hi,
                           uint32_t *got_lo, uint32_t *got_hi);
void virtio_mmio_set_driver_ok(struct virtio_mmio_dev *d);

/* 队列：want_size 为上限，实际取 min(QUEUE_NUM_MAX, want_size)；<最小值返回 -ENODEV。 */
int  virtio_mmio_queue_setup(struct virtio_mmio_dev *d, uint16_t qidx,
                             struct virtio_mmio_ring *r, uint16_t want_size,
                             uint16_t min_size);
int  virtio_mmio_queue_setup_legacy(struct virtio_mmio_dev *d, uint16_t qidx,
                                    struct virtio_mmio_ring *r, uint16_t want_size,
                                    uint16_t min_size);
void virtio_mmio_ring_free(struct virtio_mmio_ring *r);   /* 释放环页并清零 */
void virtio_mmio_queue_notify(struct virtio_mmio_dev *d, uint16_t qidx);
uint32_t virtio_mmio_irq_status(struct virtio_mmio_dev *d);
void     virtio_mmio_irq_ack(struct virtio_mmio_dev *d, uint32_t status);

/* vring 访问助手（现有 vring_store16 / vring_load32 / vring_load64 提升为公共内联） */
static inline void     vring_store16(volatile void *p, uint16_t v);
static inline uint16_t vring_load16(const volatile void *p);
static inline uint32_t vring_load32(const volatile void *p);
static inline uint64_t vring_load64(const volatile void *p);

/* 弱默认门面桩（从 virtio_blk.c 迁入，避免两处重复定义）：
 * arch_virtio_mmio_map_early/slot_count/slot_get + 新增 irq_request/irq_release。 */
```

**约束**：共享层不改 `virtio_blk.c` 的可观察行为——日志文案、容量读取、`block_device_register` 顺序、超时轮询上限 `VIRTIO_BLK_POLL_LIMIT`、3 描述符链布局全部保持；`virtio_blk.c` 保留自己的 `struct virtio_blk_dev`（含 hdr/status 页与 `legacy_pages`），只把寄存器读写、环分配/释放、队列建立、notify/ack 换成共享调用。

### 3.3 门面 IRQ 钩子 `<arch/virtio_mmio.h>`

```c
/* 架构中立的中断回调：只允许做「读状态 → ack → 唤醒」这类短操作。 */
typedef void (*arch_virtio_mmio_irq_fn)(uint64_t param);

/* 0 成功；-ENOTSUP / -EINVAL / -EBUSY 等表示不可用，调用方退回纯轮询。 */
int  arch_virtio_mmio_irq_request(uint32_t intid, arch_virtio_mmio_irq_fn fn, uint64_t param);
void arch_virtio_mmio_irq_release(uint32_t intid);
```

- 弱默认（定义在 `kernel/driver/virtio_mmio.c`）：`irq_request` 返回 `-ENOTSUP`，`irq_release` 空实现——无 virtio-mmio 的架构零成本。
- aarch64 强覆盖（`kernel/arch/aarch64/driver/virtio_mmio.c`）：静态 trampoline 把 `gic_handler_fn(intid, param, regs)` 适配成 `arch_virtio_mmio_irq_fn(param)`；`gic_register_handler(intid, trampoline, param, "virtio-net-mmio")` + `gic_irq_configure_cpu(intid, true, 0x00, 0u)`；失败路径 `gic_unregister_handler` 回滚并返回负 errno。`intid == 0`（DTB 未给 SPI）直接 `-EINVAL`。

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
    bool                    irq_owned;
    enum nic_irq_mode       irq_mode;         /* NIC_POLL / NIC_INTX */
    spinlock_T              tx_lock;
    uint64_t                rx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint8_t                *rx_buf_va[VIRTIO_NET_MMIO_VQ_SIZE];
    uint64_t                tx_buf_pa[VIRTIO_NET_MMIO_VQ_SIZE];
    uint16_t                tx_head, tx_tail;
    volatile uint32_t       irq_count;        /* 诊断计数 */
    bool                    ready, stopped;
};
```

**常量**（`kernel/include/driver/virtio_net_mmio.h`）

```c
#define VIRTIO_NET_MMIO_VQ_SIZE      64u    /* 队列深度上限 */
#define VIRTIO_NET_MMIO_MIN_QSIZE    4u
#define VIRTIO_NET_MMIO_RX_BUF_SIZE  2048u  /* RX 描述符 len（缓冲实为一页） */
#define VIRTIO_NET_MMIO_HDR_SIZE     10u    /* virtio_net_hdr，无 MRG_RXBUF */
#define VIRTIO_NET_MMIO_MAX_FRAME    1600u  /* 与 x86 驱动同口径的收包上限 */
#define VIRTIO_ID_NET                1u
#define VIRTIO_NET_F_MAC             (1u << 5)    /* word 0 */
#define VIRTIO_NET_F_STATUS          (1u << 16)   /* word 0 */
#define VIRTIO_NET_S_LINK_UP         1u           /* config status bit 0 */
#define VIRTIO_NET_MMIO_MAX_DEVS     4u
```

**探测与协商顺序**（每槽位独立，失败即回收并继续）

1. `virtio_mmio_probe(d, base, 1 /* VIRTIO_ID_NET */)`；`version != 2` 跳过（v1 不支持，`log_warn` 一次）。
2. `virtio_mmio_reset_and_ack()`。
3. `virtio_mmio_negotiate(want_lo = VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS, want_hi = VIRTIO_F_VERSION_1)`；`got_lo` 缺 `VIRTIO_NET_F_MAC` → 失败（无 MAC 无法注册 `net_device`）。
4. `virtio_mmio_queue_setup(d, 0, &rx, 64, 4)`、`virtio_mmio_queue_setup(d, 1, &tx, 64, 4)`。
5. 预填 RX：每槽 `alloc_4k_page()`，`desc[i] = {addr=pa, len=2048, flags=VRING_DESC_F_WRITE}`，`avail->ring[i]=i`，`arch_wmb()` 后 `avail->idx = n`。
6. `virtio_mmio_set_driver_ok()`；从 `VMMIO_CONFIG` 读 `mac[6]`（偏移 `0x100`）与 `status`（`0x106`，`have_status` 时用于 `get_link`）。
7. `notify(0)`（RX 就绪）。
8. `arch_virtio_mmio_irq_request(slot.irq, handler, (uint64_t)inst)`；失败 → `irq_mode = NIC_POLL` + `log_warn`。
9. 构造 `net_device`（`ops` = 四回调、`mac`、`mtu = 1500`、`priv = inst`）→ `net_device_register()`；失败回收。

**收发路径**

- `xmit(dev, pbuf)`：`spin_lock_irqsave(&tx_lock)` → 回收 `used` 环已完成的 TX 描述符并 `free_4k_page` → 环形容量检查（满则 `-ENOMEM`）→ `alloc_4k_page()` → 前 10 字节 `virtio_net_hdr` 清零 → `pbuf_copy_partial(p, buf+10, p->tot_len, 0)` → 填描述符（`flags = 0`，单描述符）→ `arch_wmb()` → `avail->idx++` → `notify(1)` → 解锁。
- `poll_rx(dev, budget)`：`budget` 上限 64；`__atomic_load_n(&used->idx, ACQUIRE)` 与 `last_used_idx` 比较；**`ue->id` 必须先校验 `< rx_qsize`，越界则丢弃该元素、推进 `last_used_idx` 并计数（设备给的 id 不可信）**；每帧剥 10 字节头，`data_len = len - 10`，`0 < data_len < 1600` 时 `pbuf_alloc(PBUF_RAW, data_len, PBUF_POOL)` + `pbuf_take` + `net_receive(dev, p)`（失败则 `pbuf_free`）；随后重置描述符、`arch_wmb()`、推进 `avail->idx`、`last_used_idx++`；`count > 0` 时 `notify(0)`；最后在 `tx_lock` 下再回收一次 TX。
- `get_link`：`have_status` 时读 `status & 1`（`VIRTIO_NET_S_LINK_UP`），否则 `ready && !stopped`。
- `stop`：置 `stopped`、写 `status = 0` 并回读；回读非 0 → 返回 `DEVICE_UNSAFE`（与 x86 驱动一致的隔离语义；1B 不接 `device_quarantine`，仅返回错误码）。

**中断 handler**

```c
static void virtio_net_mmio_irq(uint64_t param)
{
    struct virtio_net_mmio_instance *inst = (void *)(uintptr_t)param;
    uint32_t st = virtio_mmio_irq_status(&inst->dev);
    if (st) {
        virtio_mmio_irq_ack(&inst->dev, st);   /* 先 ack，避免电平重复触发 */
        __atomic_fetch_add(&inst->irq_count, 1, __ATOMIC_RELAXED);
        sys_mbox_wake();                        /* 唤醒 tcpip 线程去轮询 */
    }
}
```

**子系统注册与启动时序**

- `SUBSYS_INITCALL` → `register_subsys("virtio-net-mmio", init, SUBSYS_PHASE_STORAGE, SUBSYS_FLAG_OPTIONAL)`。**OPTIONAL**：无网卡、探测失败、IRQ 不可用都不得阻断启动（对比 virtio-blk 是 non-OPTIONAL）。
- `init`：`arch_virtio_mmio_slot_count() == 0` → 直接返回 0（静默）；`arch_virtio_mmio_map_early()` 失败 → `log_err` 返回错误（OPTIONAL 降级）；遍历槽位探测；`s_dev_count == 0` → `log_warn("virtio-net-mmio: no net device found in %u MMIO slots")`。
- 时序：phase 6 与 `virtio-blk`、`device-boot` 同阶段；`net_device_register()` 内部惰性 `net_device_init()`，因此**不依赖** `device/boot.c` 里被 `OS01_HAS_NET` 门控的那次显式初始化。

### 3.5 构建接线

- aarch64 显式源表新增 `driver/virtio_mmio.c`（常开，virtio-blk 需要）与 `driver/virtio_net_mmio.c`（放进 1A 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块，自测变体不编）。
- x86_64 由 `$(wildcard driver/*.c)` 自动收入两个新文件：`arch_virtio_mmio_slot_count()` 弱桩返回 0 → `init` 静默返回 0。收益是双架构编译覆盖；风险与回退见 §6。
- 不新增头目录：公共头放 `kernel/include/driver/`，与 `kernel/driver/` 对应。

---

## 4. 失败回收与降级矩阵

| 失败点 | 处置 | 启动影响 |
|---|---|---|
| `MAGIC` 不符 / `DEVICE_ID != 1` / `version != 2` | 跳过该槽位（v1 额外 `log_warn`） | 无 |
| `reset_and_ack` 失败 | `log_err`，跳过槽位 | 无 |
| 缺 `VIRTIO_NET_F_MAC` 或 `FEATURES_OK` 被拒 | `log_err`，`status=0` 复位，跳过 | 无 |
| 队列建立失败 / `QUEUE_NUM_MAX` 过小 | 释放已建队列与缓冲，复位，跳过 | 无 |
| RX 预填 `alloc_4k_page()` 失败 | 释放全部 RX/TX 缓冲与环，复位，跳过 | 无 |
| `net_device_register()` 失败（MAC 全零、ops 不全、表满） | 释放实例与 DMA，复位，跳过 | 无 |
| `arch_virtio_mmio_irq_request` 失败或 `intid == 0` | `irq_mode = NIC_POLL` + `log_warn`，继续 | 无（轮询保底） |
| `arch_virtio_mmio_map_early()` 失败 | `log_err`，subsys 返回错误 | OPTIONAL：仅 `[boot-3] WARN` |
| `stop()` 复位回读非 0 | 返回 `DEVICE_UNSAFE` | 由调用方（任务 2 的上线流程）决定隔离 |

不变量：**任何失败路径都不泄漏环页/缓冲**（每个分配点都有配对释放，回收顺序为「缓冲 → 环 → 实例」），且**失败后设备回到 `status = 0`**。

---

## 5. QEMU 接线与验收

### 5.1 `AARCH64_NET` 开关

`mk/components/run.mk` 的 `run-aarch64-uefi`（:255-265）新增 opt-in 开关：

- `AARCH64_NET` 默认 `off`（非法值直接 `$(error)`，与 `SSH=on/off` 同风格）。
- `on` 时：`-M virt,…,virtio-mmio.force-legacy=off` 追加 `-device virtio-net-device,netdev=net0 -netdev user,id=net0`。注意 `force-legacy=off` 会让**同一机器上的 virtio-blk 也走 modern v2**——virtio-blk 两条路径都支持，验收第 5 项（网卡与根盘共存）正是对这一点的实测。
- `off` 时：QEMU 命令**逐字不变**，既有 aarch64 测试与镜像假设零影响。

### 5.2 验收清单

| # | 检查 | 期望 |
|---|---|---|
| 1 | `make PROFILE=aarch64-clang aarch64-uefi` | 编译链接通过；net/lwIP 相关警告 0 |
| 2 | `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 aarch64-uefi` | 仍可构建；产物不含 `virtio_net_mmio.o` 与 lwIP 符号 |
| 3 | `make PROFILE=x86_64-clang kernel.bin` | 回归通过（共享层重构 + 新驱动双架构编译） |
| 4 | `make test-host` / `make test-static` | 全绿（含 `driver_model_boundary_audit`、`header_object_audit`） |
| 5 | `AARCH64_NET=on` 启动产品镜像 | 串口出现 `virtio-net-mmio: eth0 @ <base> MAC <6 字节> irq=<spi> rxq=<n> txq=<n>` 与 `net: registered eth0 (MAC …, link up)`；根盘仍挂载并进入 shell（**网卡与 virtio 根盘共存**） |
| 6 | 默认 `AARCH64_NET=off` 启动 | 与改动前一致（**缺网卡正常启动**） |
| 7 | 槽位存在但无 net 设备（如仅 virtio-blk） | `log_warn` 一条后正常启动 |

第 5–7 项在本轮以人工/脚本抓串口断言，不新增 QEMU MODE 与宿主测试（用户选择）。报文级双向收发（ARP 往返、DHCP、`hostfwd`）留到任务 2/3。

---

## 6. 风险与缓解

| 风险 | 影响 | 缓解 |
|---|---|---|
| 共享层重构触碰已验收的 virtio-blk | 根盘挂载回归 | 保持 blk 的日志/容量/描述符链/超时上限不变；用第 3、5、6 项验收（x86 编译 + aarch64 产品镜像启动 + 根盘挂载）守住 |
| x86 wildcard 收入新驱动，多出一个 phase-6 子系统条目 | 潜在 x86 契约测试漂移 | 已核实 `qemutests/` 无生产子系统表断言、`hosttests/` 用自有夹具；若仍出现漂移，回退为在 x86 分支 `filter-out driver/virtio_net_mmio.c` |
| `net_device` 在 `OS01_HAS_NET=0` 下注册但无 `netif` | `net_receive()` 返回 `-ENETDOWN`，收包被丢弃 | 预期行为；驱动对 `net_receive` 失败只 `pbuf_free`，不记错误、不重试。任务 2 上线后自动接通 |
| GIC SPI 与其他设备冲突 | `gic_register_handler` 返回 -2 | 退回 `NIC_POLL` + `log_warn`，不影响收发 |
| modern-only 与 QEMU 默认 legacy 冲突 | 探测不到网卡 | 开关内显式 `virtio-mmio.force-legacy=off`；v1 槽位只 warn 不失败 |
| aarch64 日志格式化不支持 `%02x` | 编译期/运行期格式问题 | MAC 用逐字节 `%x` 或手工拼串，不用宽度修饰符 |
| RX/TX 缓冲每包一页（4 KiB） | 内存占用 64×2 页/实例 | 首期可接受（x86 驱动同策略）；后续可换池化 |

---

## 7. 变更文件清单

**新增**
- `kernel/include/driver/virtio_mmio.h` — 共享传输层公共头
- `kernel/driver/virtio_mmio.c` — 共享传输层实现 + 弱门面桩（含新 IRQ 钩子弱默认）
- `kernel/include/driver/virtio_net_mmio.h` — net 驱动公共头（实例结构、常量、`virtio_net_mmio_init()`）
- `kernel/driver/virtio_net_mmio.c` — virtio-net over virtio-mmio 驱动

**修改**
- `kernel/driver/virtio_blk.c` — 改用共享传输层，移除本地寄存器/环/弱桩定义（行为不变）
- `kernel/include/arch/virtio_mmio.h` — 新增 `arch_virtio_mmio_irq_request()` / `_release()` 与回调类型
- `kernel/arch/aarch64/driver/virtio_mmio.c` — 新增 GIC SPI 强覆盖
- `kernel/Makefile` — aarch64 源表加入两个新文件（net 驱动受 `ARCH_ENABLE_LWIP` 门控）
- `mk/components/run.mk` — `AARCH64_NET=on|off` 开关
- `docs/arch.md` / `docs/roadmap.md` / `docs/changelog.md` — 1B 状态与证据

**不变（明确不触碰）**
- `kernel/include/arch/features.h`（`OS01_HAS_NET` 仍 0）、`kernel/net/*`、`kernel/device/boot.c`、`kernel/driver/virtio-net.c`（x86 PCI）、`qemutests/test_boot_facade_headers.py`
