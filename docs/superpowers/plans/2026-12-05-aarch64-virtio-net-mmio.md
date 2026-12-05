# AArch64 virtio-net MMIO 接入（P2 网络栈 1B）实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Track steps with the checkboxes below.

**Goal** 在 QEMU `virt` 上以 modern virtio-mmio 接入网卡。完成 GIC SPI 配置、RX/TX split virtqueue、DMA 与回收，并以启动日志验证网卡注册与 virtio 根盘共存。

**Architecture** 从 virtio-blk 抽取共享 MMIO 与环内存原语。aarch64 门面提供 DTB 槽位和 BSP 上的 SPI 生命周期。共享网卡驱动绑定 `net_device`，由 roadmap 任务 2 接入 lwIP 运行期。

**Tech Stack** freestanding C、Virtio 1.2、GICv2/v3、GNU Make、Clang、QEMU `virt`。

**Spec** [v5 设计](../specs/2026-12-05-aarch64-virtio-net-mmio-design.md)，工作区内容的 blob 为 `286bfa1f2fa49ef933227501fa9259e01bbbed5c`。源码定位基线为 `20b9cd27`。下列构建、审计及启动命令供实施者执行。

## Global Constraints

- 仅实现 roadmap 1B。保持 aarch64 `OS01_HAS_NET=0`、socket ABI、`kernel/net/*`、`kernel/device/boot.c`、x86 PCI virtio-net 与 `qemutests/test_boot_facade_headers.py` 原状。实际收发、IRQ 唤醒及轮询回退取证由 roadmap 任务 2/3 承接。
- 网卡仅绑定 QEMU `virt` 的 DMA 一致槽位，要求 modern v2、VERSION_1 和 MAC，可协商 STATUS。使用单队列对和 12 字节小端头，TX `num_buffers=0`，RX 检查为 1。关闭合并缓冲、卸载和链路状态变化通知。
- 新公共头放 `kernel/include/driver/`，公共驱动只经架构门面接触平台。运行日志用 `log_info` / `log_warn` / `log_err`。复用现有宿主测试及链接夹具，保持测试目录、注册表及 QEMU MODE 原状。
- IRQ 安装、派发和释放在 BSP 串行。关闭准入并排空已有操作后，须先确认已持有的 IRQ 已屏蔽，再确认设备已复位，才可释放 DMA。确认失败时退役实例并保留硬件可能访问的对象。
- 评审本计划只改本文。实施时按下表限定改动范围。本计划不含暂存或提交步骤。

## 文件结构

| Task | 文件 | 用途 |
|---|---|---|
| 1 | `kernel/include/arch/aarch64/dtb.h`、`kernel/arch/aarch64/platform/dtb_parse.c`、`kernel/arch/aarch64/platform/dtb.c`、`kernel/include/arch/virtio_mmio.h`、`kernel/arch/aarch64/driver/virtio_mmio.c`、`hosttests/cases/test_aarch64_virtio_mmio_map.c` | 解析及传递 DTB 属性，补既有映射夹具 |
| 2 | 新增 `kernel/include/driver/virtio_mmio.h`、`kernel/driver/virtio_mmio.c`；修改 `kernel/driver/virtio_blk.c`、`kernel/Makefile` | 共享传输层及 blk 迁移 |
| 3 | `mk/components/run.mk` | QEMU 启动开关 |
| 4 | 新增 `kernel/arch/aarch64/driver/virtio_mmio_irq.c`；修改 `kernel/include/arch/virtio_mmio.h`、`kernel/driver/virtio_mmio.c`、`kernel/arch/aarch64/intr/gic_driver.c`、`kernel/include/arch/aarch64/gic.h` | BSP IRQ 门面及弱默认 |
| 5 | 新增 `kernel/driver/virtio_net_mmio.c`、`kernel/include/driver/virtio_net_mmio.h`；修改 `kernel/Makefile` | 网卡驱动、依赖注册及构建门控 |
| 6 | 复用 `mk/components/run.mk`、`qemutests/aarch64_user_runtime.py`、`qemutests/stack_frame_audit.py`；日志和临时脚本放 `$evidence_dir` | §5.2 八项验收 |
| 7 | `docs/arch.md`、`docs/roadmap.md`、`docs/changelog.md` | 可用范围、后续阻塞项及实测记录 |

## Review Focus

1. Task 1 走查 DTB 的非 GIC 父节点、错误 cell 数、溢出 SPI 和 level 兼容。
2. Task 2 走查 modern 私有页分配失败及 legacy PFN 撤销。
3. Task 4 走查已占用 SPI、非 BSP、使能失败及屏蔽超时的所有权。
4. Task 5 对照失败矩阵走查初次复位超时、ACK/DRIVER 校验失败、注册失败及操作在途。
5. Task 5 走查空环、损坏完成项、TX 满或分配失败，以及锁、pbuf、DMA 与准入计数的对称性。

## 任务顺序

Task 1/2 提供 DTB 与共享传输层。Task 3 可独立完成。Task 4 依赖 Task 1/2，Task 5 依赖三层接口，Task 6 验收完成后才进入 Task 7。

从仓库根目录在同一 Bash 会话执行 `a64_dir=$(mktemp -d /tmp/os01-vio-a64.XXXXXX)` 和 `evidence_dir=$(mktemp -d /tmp/os01-vio-evidence.XXXXXX)`。aarch64 统一传 `AARCH64_BUILD_ROOT="$a64_dir"`，产品与自测各有独立内核目录。宿主测试和完整静态审计用 `x86_64-clang`。命令先保存完整输出和返回码，再摘录证据。

### Task 1 — 传递 DTB 槽位属性

**Files**

- `kernel/include/arch/aarch64/dtb.h:23`、`kernel/arch/aarch64/platform/dtb_parse.c:155`、`kernel/arch/aarch64/platform/dtb.c:63`
- `kernel/include/arch/virtio_mmio.h:16`、`kernel/arch/aarch64/driver/virtio_mmio.c:120`
- `hosttests/cases/test_aarch64_virtio_mmio_map.c:76`（既有访问器夹具）

**Interfaces**

- 在 `struct aarch64_virtio_mmio_slot` 的 `base/spi` 后增加 `uint32_t trigger`、`bool dma_coherent`；在 `struct aarch64_platform_info` 增加 `bool qemu_virt`。声明并实现 `bool dtb_is_qemu_virt(void) { return platform.qemu_virt; }`。
- `<arch/virtio_mmio.h>` 增加 `<stdbool.h>`，在 `struct arch_virtio_mmio_slot` 的 `base/irq` 后增加 `uint32_t trigger`、`bool dma_coherent`、`bool qemu_virt`。触发值定义为 `ARCH_VIRTIO_MMIO_TRIGGER_EDGE = 1`、`ARCH_VIRTIO_MMIO_TRIGGER_LEVEL = 4`；0 表示未知。保留三个槽位钩子的签名。

- [x] 扩展 `dtb_parse.c` 的单当前节点与紧凑祖先栈。用 `struct property` 记录 `interrupt-parent`、`#interrupt-cells`、`interrupt-controller`、`interrupts-extended` 和 `dma-coherent`，沿用 `property()` 的 blob 偏移及边界校验。`finish_node` 在 count-only 提前返回之后，`depth == 1` 时以现有 `contains(b, n->compatible, "linux,dummy-virt")` 设置 `qemu_virt`。只有存在且长度为零的 `dma-coherent` 才设置槽位一致性。
- [x] 为 `struct bus` 增加一个 `uint32_t irq_parent`，在保存父节点信息时初始化。在 `finish_node` 和保存祖先时用同一有效父节点规则：节点显式 `interrupt-parent` 必须是单 cell 的有效 phandle，非法值解析为 0 并阻断继承；否则取祖先记录，根默认 0。若直接祖先以自身 `#interrupt-cells` 定义中断域且无显式重定向，保存该节点自身的有效 phandle；缺 phandle 记 0。有效 phandle 排除 0 和 `UINT32_MAX`。在现有两个 `s->gic = true` 位置记录所选 GIC 的 phandle，要求同时有零长度 `interrupt-controller` 和 `#interrupt-cells = <3>`，否则将所选 GIC 的 IRQ phandle 记为 0，已有 GIC 寄存器发现仍有效。
- [x] 替换 `finish_node` 既有 virtio 分支中的 `slot->spi` 表达式。按原有 `reg` 校验与地址翻译收集启用槽位。仅在 `interrupts-extended` 缺失、有效父节点非零、`interrupts.len == 12`、第一 cell 为 0、第二 cell `raw <= 987`、第三 cell 等于 1 或 4 时，暂存 `slot->spi = irq_parent` 与 `slot->trigger = (raw << 3) | flags`。在 `dtb_parse_internal` 的完整解析成功返回前遍历 `virtio_mmio_count`，仅当暂存父节点非零且等于所选 GIC phandle 时转成 `spi = 32u + (trigger >> 3)`、`trigger &= 7u`，否则两字段清零。该暂存复用输出数组，GIC 与网卡节点顺序任意，错误 IRQ 仍保留槽及 DMA 属性。Task 4 再按 `gic_dev.nr_intids` 校验实际控制器上限。保持 count-only、PL011、reg、早映射和现有解析失败清零路径。
- [x] 在 `arch_virtio_mmio_slot_get` 成功路径复制新增三字段，保留 NULL 输出返回 `-EINVAL`、索引越界返回 `-ENOENT`。在映射夹具增加 `bool dtb_is_qemu_virt(void) { return true; }`；该测试通过 `hosttests/mk/memory.mk` 的 `aarch64-virtio-mmio-map` 组链接 `aarch64_virtio_mmio_production.o`、页表及 VMM gate 夹具，不链接 `dtb.c`、共享传输层或 GIC。拓扑夹具走 `hosttests/mk/drivers.mk` 的 `aarch64-topology-parse` 组，链接真实 `dtb_parse.c` / `dtb.c` 与现有 ACPI 对象。两项 ID 已登记在 `mk/generated/test-registry.mk`。blk 继续使用 `base/irq`，原本为 0 的诊断 IRQ 可变为真实 INTID。
- [x] 运行下列命令。三条均通过后进入 Task 2；任一失败保留日志，修正本任务的解析、夹具或栈帧后重跑。栈帧超限时保持无每槽栈数组的设计，将两个 GIC 识别分支的寄存器解析移入单独的 `static __attribute__((noinline))` helper 并重跑现有审计。

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_topology_parse test_aarch64_virtio_mmio_map"
make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" aarch64-uefi-kernel
python3 qemutests/stack_frame_audit.py --elf "$a64_dir/kernel/kernel.elf" --llvm-objdump llvm-objdump --limit 512
```

### Task 2 — 抽取共享传输层并保持 virtio-blk 生命周期

**Files**

- 新增 `kernel/include/driver/virtio_mmio.h`、`kernel/driver/virtio_mmio.c`
- 修改 `kernel/driver/virtio_blk.c`（弱桩 :31、布局 :96、队列 :282/:327、探测 :380、init :479）、`kernel/Makefile`（aarch64 常开源表 :167、x86 驱动 wildcard :292）

**Interfaces**

- 公共头包含 `<stdint.h>`、`<stddef.h>`、`<stdbool.h>`，前置声明 `struct Page;`，使用独立的 include guard。以下为 §3.2 在仓库里的命名与完整接口。PCI 头 `kernel/include/driver/virtio-net.h:46` 已定义 64 位 `VIRTIO_F_VERSION_1` 掩码，MMIO 只导出高字掩码 `VMMIO_F_VERSION_1_WORD`。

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
#define VMMIO_F_VERSION_1_WORD 1u /* feature word 1, bit 0 */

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

/* reset 后分写 ACKNOWLEDGE 和 ACKNOWLEDGE|DRIVER，各次读回校验。 */
int  virtio_mmio_reset_and_ack(struct virtio_mmio_dev *d, uint32_t spin_limit);

/* 特性协商：v2 校验 word 1 的 VMMIO_F_VERSION_1_WORD、写 DRIVER_FEATURES（want 与 got 的交集）、
 * 置 FEATURES_OK 并回读；v1 只写低 32 位。want_lo/hi 为期望集合，got_lo/hi 为设备实际提供。 */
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

#define VRING_AVAIL_F_NO_INTERRUPT 1u

struct vmmio_vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

struct vmmio_vring_avail {
    uint16_t flags, idx;
    uint16_t ring[];
};

struct vmmio_vring_used_elem {
    uint32_t id, len;
};

struct vmmio_vring_used {
    uint16_t flags, idx;
    struct vmmio_vring_used_elem elem[];
};

_Static_assert(sizeof(struct vmmio_vring_desc) == 16, "descriptor size");
_Static_assert(sizeof(struct vmmio_vring_used_elem) == 8, "used element size");
_Static_assert(offsetof(struct vmmio_vring_avail, ring) == 4, "avail ring offset");
_Static_assert(offsetof(struct vmmio_vring_used, elem) == 4, "used ring offset");

static inline void vring_store16(volatile void *p, uint16_t v)
{
    __builtin_memcpy((void *)p, &v, sizeof(v));
}

static inline uint16_t vring_load16(const volatile void *p)
{
    uint16_t v;
    __builtin_memcpy(&v, (const void *)p, sizeof(v));
    return v;
}

static inline uint32_t vring_load32(const volatile void *p)
{
    uint32_t v;
    __builtin_memcpy(&v, (const void *)p, sizeof(v));
    return v;
}

static inline uint64_t vring_load64(const volatile void *p)
{
    uint64_t v;
    __builtin_memcpy(&v, (const void *)p, sizeof(v));
    return v;
}
```

- [x] 在共享实现包含 `<arch/virtio_mmio.h>`、`<arch/cpu.h>`、`<memory/pmm.h>`、`<memory/memory.h>`、`<errno.h>`、`<string.h>` 与新公共头。搬移三个弱桩，返回值保持 `0` / `0` / `-ENOENT`。删除 blk 的同名桩、搬走的寄存器/状态/环常量及 `vring_*` 定义。两个目标均为小端，环 helper 沿用定宽 memcpy，环索引用对齐的原子 16 位访问。公共布局使用自然对齐，独立于 PCI 头的 `virtq_*`。队列发布前的 RAM/MMIO 排序由网卡调用方负责。
- [x] 实现 `read32/write32` 为 `d->regs[off / 4u]`；`read8/read16` 按字节偏移再转为 `const volatile uint8_t *` / `const volatile uint16_t *`。`config_generation`、status、notify 和 IRQ 状态封装对应寄存器。`irq_ack` 先 `status &= VMMIO_ISR_KNOWN_MASK`，非零时才写 ACK。`probe` 以 `Phy_To_Virt((void *)(uintptr_t)base)` 建立寄存器 VA，填 PA/version/ID，只读 MAGIC `0x74726976u`、VERSION、DEVICE_ID，返回 magic 和 ID 是否匹配；版本由调用方判定。
- [x] `reset` 写零后最多 `spin_limit` 次读回，每次未成功可 `arch_cpu_pause()`，失败返回 `-ETIMEDOUT`。`reset_and_ack` 原样传递 reset 错误，依次写 `VIRTIO_S_ACKNOWLEDGE`、`VIRTIO_S_ACKNOWLEDGE | VIRTIO_S_DRIVER`，每次读回要求所写位全在、状态无 FAILED/DEVICE_NEEDS_RESET（bit 7/6），否则返回 `-EIO`。`negotiate` 的非 NULL `got_lo/hi` 写设备**提供**的位图（v1 高字为零）；v2 若缺高字 bit 0 返回 `-ENOTSUP`，v2 调用方显式在 `want_hi` 请求该位。v2 选择并读低/高两字，再各写 `want & got`，以读改写置 `FEATURES_OK`，读回该位未置返回 `-EPROTO`；v1 只选择并读写低字，不置 `FEATURES_OK`。版本不为 1/2 返回 `-ENOTSUP`。`set_driver_ok` 读改写保留已有位。
- [x] `queue_limit` 每次先写 `QUEUE_SEL`，把读得的 `QUEUE_NUM_MAX` 赋给 `*out`，0 或 `UINT32_MAX` 返回 `-ENODEV`。`ring_alloc` 明确接受非零深度，包括 blk 的非 2 次幂值；检查 desc/avail/used 各自字节数（`16*size`、`4+2*size`、`4+8*size`）及 legacy 合并区前页容纳情况。初始化空 ring，modern 分开用 `alloc_4k_page()` 分配三个 PA，经 `Phy_To_Virt` 清整页；任何失败用 `free_4k_page(pa)` 归还成功页并清 ring。legacy 用 `struct Page *pg = alloc_pages(ZONE_NORMAL_INDEX, 2, 0)`，PA 取 `pg[0].phy_address`；沿用原零地址 VA/页对齐检查和 `2 * PAGE_4K_SIZE` 清零，desc 偏移 0、avail 偏移 `size * 16`、used 偏移 `PAGE_4K_SIZE`，失败及释放时用 `free_pages(pg, 2)`。`ring_free` 按 `legacy_pages` 区分所有者，归还页后清对象，前置条件是环未发布或调用方已撤销设备访问。
- [x] `queue_program` 先选队列，modern 先读 `QUEUE_READY`，非零返回 `-EBUSY` 且不写队列大小或地址。成功时按 `NUM → DESC_LOW/HIGH → AVAIL_LOW/HIGH → USED_LOW/HIGH → READY=1` 发布；legacy 按 `NUM → ALIGN=PAGE_4K_SIZE → PFN=(uint32_t)(desc_pa >> 12)` 发布。notify 只写指定索引。
- [x] 在 blk 用 `struct virtio_mmio_dev` 和 `struct virtio_mmio_ring` 替代重复字段，保留私有 hdr/status 页和原锁。逐一替换 `r32/w32` 为共享寄存器访问，原 MAGIC/version/ID 判断与日志顺序保留。保留原 `status=0` 后立即写 `ACKNOWLEDGE|DRIVER`、原特性选择/读写顺序及返回值，使用共享常量和 `set_driver_ok`，不接入网卡用的等待复位或校验路径。沿用 `min(num_max, 64)` 与 `qsz < 3 → -ENODEV`。modern 三个环页与两个私有页全部取得才调用 `queue_program`；此前失败或 Ready 已置时归还本次取得的页。legacy 先发布 PFN 再取两个私有页，后者失败时释放私有页、选回 queue 0 并写 PFN=0 后释放连续环。沿用既有容量读取、三描述符链、页布局、轮询上限、注册顺序、日志及其它探测失败处置。完成后调用共享 `virtio_mmio_irq_ack`，blk 继续轮询。
- [x] 将 `driver/virtio_mmio.c` 加到 `kernel/Makefile` aarch64 常开表的 `driver/virtio_blk.c` 旁；x86 的 `$(wildcard driver/*.c)` 收入该文件。执行 Task 6 的三个构建命令与 off/GICv2 启动命令，此时只检查块盘、shell 与编译，网卡符号检查在 Task 5 完成后执行。检查五个 modern 分配点、legacy PFN 先撤销后归还区域、两个早退路径仍符合 §3.2。

### Task 3 — QEMU 网络开关

**Files** `mk/components/run.mk:213–267`（`run-aarch64-uefi` 及两条 QEMU 调用）。

**Interfaces** `AARCH64_NET=on|off`，默认 `off`。`on` 将同一参数列表加入诊断 DTB 生成与实际运行；保留原 `-M virt,gic-version=…` 和原诊断启动的 `acpi=off` 分支。

- [x] 在实现前保存下列基线。以下检查以 `set -e` 运行，并记录每个非法值的日志。`-o aarch64-uefi` 跳过镜像先决目标；显式启用诊断 DTB，便于同时观察两条 QEMU 命令。

```bash
set -e
run_dry=(make -n -o aarch64-uefi PROFILE=aarch64-clang
    "AARCH64_BUILD_ROOT=$a64_dir" AARCH64_PLATFORM=qemu-virt
    AARCH64_UEFI_SMP_DIAGNOSTIC_DTB=1 SMP=1 DISPLAY=none run-aarch64-uefi)
env -u AARCH64_NET "${run_dry[@]}" > "$evidence_dir/run-before"
```

- [x] 在 `AARCH64_QEMU_DISPLAY` 定义附近加入下列 Make 条件。两处使用 `$(AARCH64_NET_ARGS)`，在 QEMU 命令中于最后一个已有实参之后按原行尾接入；空值展开后 QEMU 的 argv 保持原样。`-global` 对机器上的所有 virtio-mmio transport 生效，blk on 路径也使用 modern v2。

```makefile
AARCH64_NET ?= off
ifeq ("$(AARCH64_NET)","on")
AARCH64_NET_ARGS := -global virtio-mmio.force-legacy=off -device virtio-net-device,netdev=net0 -netdev user,id=net0
else ifeq ("$(AARCH64_NET)","off")
AARCH64_NET_ARGS :=
else
$(error AARCH64_NET must be on or off, got '$(AARCH64_NET)')
endif
```

- [x] 用下列命令核对两条命令的新增实参和非法值。`sed` 只消除 optional 展开引入的行尾空白；实际 off 命令不得增删任何 argv。`dumpdtb` 输出描述 transport 槽位，设备类型由内核读寄存器识别。

```bash
env -u AARCH64_NET "${run_dry[@]}" > "$evidence_dir/run-default"
"${run_dry[@]}" AARCH64_NET=off > "$evidence_dir/run-off"
"${run_dry[@]}" AARCH64_NET=on > "$evidence_dir/run-on"
cmp "$evidence_dir/run-before" "$evidence_dir/run-default"
cmp "$evidence_dir/run-before" "$evidence_dir/run-off"
python3 - "$evidence_dir" <<'PY'
from pathlib import Path
import sys

root = Path(sys.argv[1])
args = " -global virtio-mmio.force-legacy=off -device virtio-net-device,netdev=net0 -netdev user,id=net0"
enabled = (root / "run-on").read_text()
lines = [line for line in enabled.splitlines() if args in line]
assert len(lines) == 2 and all(line.count(args) == 1 for line in lines)
assert enabled.replace(args, "") == (root / "run-before").read_text()
PY
invalid_values=(maybe '' 'on off')
for i in "${!invalid_values[@]}"; do
    if "${run_dry[@]}" "AARCH64_NET=${invalid_values[i]}" > "$evidence_dir/run-invalid-$i.log" 2>&1; then
        exit 1
    fi
    grep -F 'AARCH64_NET must be on or off' "$evidence_dir/run-invalid-$i.log"
done
```

### Task 4 — BSP 上的 GIC SPI 门面

**Files**

- `kernel/include/arch/virtio_mmio.h`、`kernel/driver/virtio_mmio.c`
- 新增 `kernel/arch/aarch64/driver/virtio_mmio_irq.c`
- `kernel/arch/aarch64/intr/gic_driver.c`（SPI 配置 :528、状态/触发 :617、handler :844）、`kernel/include/arch/aarch64/gic.h`

**Interfaces**

```c
typedef void (*arch_virtio_mmio_irq_fn)(uint64_t param);
int arch_virtio_mmio_irq_request(const struct arch_virtio_mmio_slot *slot,
                                arch_virtio_mmio_irq_fn fn, uint64_t param);
int arch_virtio_mmio_irq_release(uint32_t intid);
int gic_spi_disable_sync(struct gic_dev *dev, uint32_t intid);
```

- [x] 在公共 TU 新增 request/release 弱默认，忽略形参、返回 `-ENOTSUP`。独立架构 TU 包含 `<arch/virtio_mmio.h>`、`<arch/aarch64/gic.h>`、`<arch/irq.h>`、`<percpu/percpu.h>` 和 `<errno.h>`；aarch64 `ARCH_SOURCE_DIRS` 已有 `driver`（`kernel/Makefile:342/376`），映射 hosttest 无新链接依赖。执行域是具备已初始化 percpu 的 BSP 普通控制上下文。调用者保证不从 handler 进入；`arch_local_irq_save()` 的 DAIF 返回值用于恢复，不能用于判断是否处于 handler。每次 request/release 先保存本地 IRQ，屏蔽区内用 `this_cpu()` 和 `cpu_id() == 0` 校验执行者，失败返回 `-EPERM`；所有出口恢复原状态。
- [x] 在 `gic_driver.c` 加 `<errno.h>`，在 GIC 层扩展 `gic_spi_get_state` 和 `gic_spi_set_edge`。沿用对 `dev/gicd`、`gic_irq_type(intid) == GIC_IRQ_SPI` 与 `intid < dev->nr_intids` 的检查；v3 的 enabled、active、pending 和 edge 从同一组 distributor 位读取。v3 的 `target=0`、`group_writable=false`，无 ITARGETSR 访问，`priority/group` 保留寄存器读值。`gic_spi_restore_state` 仍仅适用于 v2。`set_edge` 只在 disabled 时修改 ICFGR 二位字段的 bit 1，读回确认；v3 复用现有 `gicv3_route_spi` 的 IROUTER 路由。将 `gicv3_spi_config` 中 enable 分支的路由校验/写入移到 group/priority 写入之前，确保失败时没有 enable 或 group/priority 写入。v2 使用 `gic.c:154` 的 `gic_irq_configure_cpu`，它通过 `gic_target_bit_get(0u)` 取 BSP 目标字节；勿用低层 v2 `gic_irq_config_cpu` 的 `1u << cpu` 当作平台映射。
- [x] 在架构 TU 定义 `static` 四项表，每项保存 INTID、回调和参数，以空回调表示空闲。request 拒绝 NULL slot/fn、非 QEMU 槽、未知触发或非法 SPI（`-EINVAL`）、占用（`-EBUSY`）和无空项（`-ENOSPC`）。用 `gic_dev_current()` 与 `gic_spi_get_state` 要求 SPI disabled、非 active，用 `gic_get_handler(intid, NULL)` 和表检查无旧所有者。此时设备由调用方保持复位后的静默状态且 `DRIVER_OK=0`。设置触发，按 `gic_clear_pending(dev, intid)` 清陈旧 pending，填临时表项，安装 `void trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)`（`gic_register_handler(intid, trampoline, 0, "virtio-mmio")`），再 `gic_irq_configure_cpu(intid, true, 0x00, 0u)`。trampoline 以 INTID 找到表项后调用 `fn(saved_param)`，忽略未使用的 `param/regs`。登记冲突返回 `-EBUSY`、其它登记或配置失败返回 `-EIO`。失败只清本次临时表项，只有登记成功才注销 trampoline；需要撤回触发时按快照恢复自身修改。最后一次可能失败的配置发生在 enable 之前，成功 enable 后直接返回 0。
- [x] `gic_spi_disable_sync` 校验 SPI 与 distributor 后按 `off = (intid / 32u) * 4u`、`mask = 1u << (intid % 32u)` 写 `GICD_ICENABLER + off`。最多读回 `100000u` 次；v3 每轮先确认 `GICD_CTLR` bit 31（RWP）清零，两版本均以 `GICD_ISENABLER + off` 目标位清零为成功，超时返回 `-ETIMEDOUT`。release 无归属返回 `-ENOENT`；有归属先确认 GIC 表仍是本 trampoline，再同步屏蔽、注销自己的 handler；注销成功后清表项。任何屏蔽确认或所有权校验失败保留表项与引用，返回负 errno。释放阶段不清 pending。`gic_dev_dispatch` 在回调返回后完成 EOI，且接管只将 SPI 路由到 BSP，因此 BSP 屏蔽区之外没有跨核旧回调需要排空。
- [x] 核对 Review Focus 3 各分支，尤其不能根据失败的 request 对相同 INTID 调 release。现有 GICv2 夹具链接 `gic_driver_mmio_trace.o`，GICv3 通过 `aarch64-gicv3-ipi` 链接 `gic_driver_production.o`、`aarch64_ipi_production.o` 及 cpumask 对象；两项 ID 都在 `mk/generated/test-registry.mk`。保持既有 RP1 的 v2 快照/恢复，再执行下列回归及 Task 6 的 off/GICv2 与 off/GICv3 启动路径。off/GICv3 是本任务回归，§5.2 的第二个控制器网卡验收在 Task 6 单独执行。

```bash
make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_gic_driver test_gicv3_mpidr_ipi test_aarch64_virtio_mmio_map test_aarch64_rp1_irq"
```

### Task 5 — 实现并注册完整网卡驱动

**Files** 新增 `kernel/driver/virtio_net_mmio.c`、`kernel/include/driver/virtio_net_mmio.h`；修改 `kernel/Makefile:232` 的 aarch64 网络门控源表。

**Interfaces**

- 公共头包含 `<driver/virtio_mmio.h>`、`<net/device.h>`、`<arch/spinlock.h>`，加独立 include guard。按下列布局与常量实现。MMIO feature 命名避开 `<driver/virtio-net.h>` 的 64 位 PCI 掩码。12 字节头在 TX 缓冲开头直接清零，RX 用字节偏移 10 读 `num_buffers`，沿用独立布局。
- C 文件额外包含 `<arch/virtio_mmio.h>`、`<arch/barrier.h>`、`<percpu/percpu.h>`、`<device/device.h>`（`DEVICE_UNSAFE`）、`<memory/memory.h>`、`<memory/pmm.h>`、`<ipc/mbox.h>`、`<lwip/pbuf.h>`、`<lwip/err.h>`、`<subsys/subsys.h>`、`<log/log.h>`、`<stdlib.h>`、`<string.h>`、`<errno.h>`。`pbuf.h` 来自 `thirdpart/lwip/src/include/lwip/pbuf.h`。C 文件用以下签名绑定 `kernel/include/net/device.h:24` 的四个函数指针。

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
#define VIRTIO_NET_MMIO_MAX_DEVS         4u

struct virtio_net_mmio_instance {
    struct virtio_mmio_dev  dev;
    struct virtio_mmio_ring rx, tx;
    uint16_t                rx_qsize, tx_qsize;
    uint8_t                 mac[6];
    bool                    have_status;      /* negotiated VIRTIO_NET_MMIO_F_STATUS */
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
    volatile uint32_t       irq_count;        /* 诊断计数 */
    uint32_t                rx_dropped, rx_bad_id, tx_bad_id;
    bool                    warned_rx_bad_id, warned_tx_bad_id;
    uint16_t                rx_snapshot_end;
    bool                    rx_snapshot_valid;
    bool                    warned_undef_isr; /* 未定义中断位每实例只 log_warn 一次 */
    bool                    ready, retired;   /* 发布前置 ready，控制路径串行维护 retired */
    bool                    reset_confirmed;  /* stop 成功后保持，重复调用直接返回 */
};

int virtio_net_mmio_init(void);
```

C 文件的回调声明与操作表。

```c

static int virtio_net_mmio_xmit(struct net_device *dev, struct pbuf *p);
static unsigned virtio_net_mmio_poll_rx(struct net_device *dev, unsigned budget);
static bool virtio_net_mmio_get_link(struct net_device *dev);
static int virtio_net_mmio_stop(struct net_device *dev);

static const struct net_device_ops virtio_net_mmio_ops = {
    .xmit = virtio_net_mmio_xmit,
    .poll_rx = virtio_net_mmio_poll_rx,
    .get_link = virtio_net_mmio_get_link,
    .stop = virtio_net_mmio_stop,
};
```

- [x] **探测与所有权。** 在驱动内用 `static struct virtio_net_mmio_instance *s_instances[VIRTIO_NET_MMIO_MAX_DEVS]` 保存正在探测、已注册和退役实例，已注册数另用 `s_dev_count`。逐槽 `arch_virtio_mmio_slot_get(i, &slot)`，检查 base 未被跟踪且有空实例项。栈上 `struct virtio_mmio_dev dev` 只读 probe `VIRTIO_NET_MMIO_DEVICE_ID`；空槽、MAGIC 不符、其它设备静默跳过。v1 网卡或缺 `qemu_virt/dma_coherent` 告警，未知版本跳过。符合条件后 `calloc(1, sizeof(*inst))` 并复制 `dev`，记录 `slot.irq`、默认 `NIC_POLL`，用 `spin_init` 初始化 TX、RX、操作三把锁；在第一笔 status 写入前存入 `s_instances`。初次 reset 超时直接退役。
- [x] **协商与配置。** 调用 `virtio_mmio_reset_and_ack(&inst->dev, VIRTIO_NET_MMIO_RESET_SPIN_LIMIT)`。查设备低字的 MAC 位（先写 `VMMIO_DEVICE_FEATURES_SEL=0` 再读低字），缺位直接清理。协商低字 `VIRTIO_NET_MMIO_F_MAC | VIRTIO_NET_MMIO_F_STATUS`、高字 `VMMIO_F_VERSION_1_WORD`；复核 `got_lo` 的 MAC，并由 `got_lo` 的 STATUS 设置 `have_status`。RX=0、TX=1 分别调用 `queue_limit`，从 64 右移，直到 `size <= num_max`，若小于 4 失败。对 RX/TX 各调用 `ring_alloc`（`legacy=false`）后 `queue_program`，保存成功分配的 ring 供回收。队列编程后读取配置：每轮读 `virtio_mmio_config_generation`，从 `VMMIO_CONFIG + 0..5` 读六个字节，若有 STATUS 再从 `VMMIO_CONFIG + 6u` 对齐读 16 位（可 `(void)` 丢弃初始值），最后复读 generation。相等才采用本轮 MAC；四轮不稳定返回 `-EIO`。链路实时值由 `get_link` 读取。
- [x] **RX 预填与启动。** 对 `i < rx_qsize` 按 `alloc_4k_page()` 取 PA，经 `Phy_To_Virt((void *)(uintptr_t)pa)` 取 VA，记录 `rx_buf_pa/va[i]`。每个 RX descriptor 为 `{ .addr = pa, .len = 2048, .flags = VRING_DESC_F_WRITE, .next = 0 }`，向对应 avail 条目写 `i`。初始填完 `arch_wmb()` 后以 `__atomic_store_n(&avail->idx, rx_qsize, __ATOMIC_RELEASE)` 发布。两环保持静默且设备未置 DRIVER_OK 时，调用 `arch_virtio_mmio_irq_request(&slot, virtio_net_mmio_irq, (uint64_t)(uintptr_t)inst)`。成功置 `irq_owned=true`、`NIC_INTX`（日志为 `irq`）。失败 `log_warn` 记录 PA、INTID 及返回码，保持 `NIC_POLL`，两环 `avail->flags` 设置 `VRING_AVAIL_F_NO_INTERRUPT`；该标志只抑制 used buffer 通知，配置通知仍可能产生。之后 `arch_wmb() → virtio_mmio_set_driver_ok → arch_mb() → virtio_mmio_queue_notify(&inst->dev, 0)`。
- [x] **发布与子系统。** 在 `op_lock` 下设置 `ready=true`；然后 `calloc(1, sizeof(*inst->ndev))`，填 `mac`、`mtu=1500`、`ops=&virtio_net_mmio_ops`、`priv=inst`，`parent/adapter` 初值为空。`net_device_register(inst->ndev)` 会同步回调 `get_link`，成功后才增加 `s_dev_count`。成功使用实际 `ndev->name` 输出以下日志，base 转为 `unsigned long`，MAC 与深度参数转为 `unsigned`，trigger 取 `edge/level/unknown`，IRQ 模式取 `irq/poll`。`virtio_net_mmio_init` 计数为 0 静默返回；有槽则调用 `arch_virtio_mmio_map_early()`，失败 `log_err` 并返回该错误；成功逐槽探测并继续处理单槽失败。结束若 `s_dev_count == 0`，打印一次 `virtio-net-mmio: no net device found in %u MMIO slots`，返回 0。

```c
const char *trigger_name = slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_EDGE ? "edge" :
                           slot.trigger == ARCH_VIRTIO_MMIO_TRIGGER_LEVEL ? "level" : "unknown";
log_info("virtio-net-mmio: %s @ %lx MAC %02x:%02x:%02x:%02x:%02x:%02x "
         "irq=%u trigger=%s irq_mode=%s rxq=%u txq=%u\n",
         inst->ndev->name, (unsigned long)inst->dev.base,
         (unsigned)inst->mac[0], (unsigned)inst->mac[1], (unsigned)inst->mac[2],
         (unsigned)inst->mac[3], (unsigned)inst->mac[4], (unsigned)inst->mac[5],
         inst->intid, trigger_name, inst->irq_owned ? "irq" : "poll",
         (unsigned)inst->rx_qsize, (unsigned)inst->tx_qsize);
```

- [x] **启动依赖。** 在 `#ifndef OS01_HOST_TEST` 下加入以下注册代码。`device-boot` 已在 phase 6 注册，子系统 preflight 要求依赖存在且阶段不晚于消费者，同阶段依赖未完成则等待。因此未来 `net_device_init` 在 `device_boot_init` 内运行时也先于网卡发布。本阶段靠注册表的惰性初始化。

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

- [x] **操作闸门。** 在 `op_enter` 内持 `op_lock` 检查 `ready && !stopping`，通过则 `++active_ops`；`op_exit` 用同锁 `--active_ops`。闸门持锁区仅做状态和计数操作，解锁后才取环锁、访问设备或调用协议栈。`xmit/poll_rx/get_link` 拒绝时分别返回 `-ENODEV/0/false`，通过后的每条路径恰好退出一次。`get_link` 通过准入后计算 `!have_status || (virtio_mmio_read16(&inst->dev, VMMIO_CONFIG + 6u) & VIRTIO_NET_MMIO_LINK_UP) != 0`，执行 `op_exit` 后返回计算结果。
- [x] **停止及回收。** BSP 普通控制调用方按实例串行化 `stop`，并保证控制任务留在 BSP。`stop` 入口用 `this_cpu()` / `cpu_id()` 拒绝非 BSP（`-EPERM`，任何状态均不改变）。先检查 `retired → DEVICE_UNSAFE`、`reset_confirmed → 0`；其它实例在 `op_lock` 下设置 `stopping=true`，取 `active_ops` 快照后解锁。非零返回 `-EAGAIN`，调用方让已准入操作退出后重试，回调内或持收发所需锁的路径禁止重试。零时若 `irq_owned` 先请求 release；只有成功才清所有权，失败退役且不执行 reset。其次调用 `virtio_mmio_reset` 并等待读回 0；未确认则退役，保留全部环、缓冲、net_device 和实例，记录 base 和保留页数（非零 RX/TX buffer PA 与每个非零的 modern 环 PA 各计一页），返回 `DEVICE_UNSAFE`。初次复位超时走同一退役出口，不再 reset。退役时闸门保持关闭，`s_instances` 表项阻止重新探测该 base；残留 handler 仍可引用其对象清源。确认 reset 后逐一释放非零缓冲 PA 并清 PA/VA/busy，再 `ring_free` 两环，置 `reset_confirmed`。运行期保留已发布 `ndev/inst`；探测期无在途操作，用同一回收顺序，确认安全后从 `s_instances` 移除并 `free(ndev)` / `free(inst)`。探测失败记录具体阶段和 errno，继续下一槽。
- [x] **TX 回收。** `tx_lock` 内已有 `tx_fault` 则直接返回故障。用 `__atomic_load_n(&used->idx, __ATOMIC_ACQUIRE)` 取快照，`uint16_t pending = (uint16_t)(snapshot - inst->tx.last_used_idx)`，为 0 即成功。大于 `tx_inflight` 置故障并记录一次告警，不释放该批 DMA。否则 `arch_rmb()` 后读取每个 `used->elem[inst->tx.last_used_idx % inst->tx_qsize].id`，先校验 `id < tx_qsize` 且 `tx_busy[id]` 且非零 PA，再 `++inst->tx.last_used_idx`、归还 `free_4k_page(tx_buf_pa[id])`、清 PA/VA/busy、`--tx_inflight`。无效或重复 ID 增 `tx_bad_id`，首次告警并置 `tx_fault`，未确认完成的页留给确认复位后的回收。此 helper 在 TX 提交前和 RX poll 收尾都调用，两路径均持 `tx_lock`。
- [x] **TX 提交。** 分配或复制前，NULL pbuf 或零长度返回 `-EINVAL`，`(size_t)p->tot_len + VIRTIO_NET_MMIO_HDR_SIZE > PAGE_4K_SIZE` 返回 `-EMSGSIZE`。准入后取 `tx_lock`，先回收，故障返回 `-EIO`。从槽 0 起找第一个未 busy 项，队列满或 DMA 页分配失败返回 `-ENOMEM`。清零页开头 12 字节（包含 TX `num_buffers=0`），用 `pbuf_copy_partial(p, va + VIRTIO_NET_MMIO_HDR_SIZE, p->tot_len, 0)` 拷数据，返回值短于 `tot_len` 时归还尚未发布的页并返回 `-EIO`。成功才记 PA/VA/busy、增加 `tx_inflight`，填写单 descriptor（`addr=pa, len=12+tot_len, flags=0, next=0`）。读取当前 avail idx，用 `vring_store16(&avail->ring[idx % tx_qsize], id)` 写槽，`arch_wmb()` 后 release store 新 idx，再 `arch_wmb()` 后调用 `virtio_mmio_queue_notify(&inst->dev, 1)`，返回 0。已取锁所有出口统一解锁并 `op_exit`。
- [x] **RX 快照与预算。** 准入后取 `rx_lock`，`rx_fault` 已置时直接走收尾。为控制栈帧，一次 poll 的本地批次用 `struct pbuf *batch[16]`，每次最多消费 `min(快照剩余数, budget, 16)`，符合 v5 的 64 条上限。首次或上次快照耗尽时 acquire 读 `used->idx`，用回绕的 `uint16_t` 差值计算未消费条目数。空环跳过；差值超过 `rx_qsize` 则锁内置 `rx_fault` 并记录一次告警。非空且在容量内则 `arch_rmb()`，先用 `uint64_t seen = 0` 扫描本快照的 ID，越界、无缓冲或位图已出现的 ID 都先计 `rx_bad_id`、限频告警并锁内置故障，不回补该批（先校验范围才执行 `UINT64_C(1) << id`）。验证成功保存 `rx_snapshot_end` 和有效标志。预算切分时保留快照终点，只处理已验证的剩余项；直到 `rx.last_used_idx` 到达终点再清标志并允许下一次 poll 取新快照。续读快照时在读 used 元素及缓冲前同样执行 `arch_rmb()`。快照内重复跨预算仍会在回补前被发现。
- [x] **RX 取包与回补。** 逐条用 `vring_load32` 读 ID、长度，再推进 `rx.last_used_idx`，每条消耗一个预算。逐条复核 ID 在范围内且有 RX 缓冲，异常则计数、置故障并结束本轮；有效条目按顺序检查 `len < 12 || len > 2048`、`vring_load16(rx_buf_va[id] + 10) != 1`、`data_len = len - 12` 为 0 或大于 1600。上述异常均 `++rx_dropped` 且回补。有效帧 `pbuf_alloc(PBUF_RAW, (u16_t)data_len, PBUF_POOL)`，再 `pbuf_take(p, rx_buf_va[id] + 12, (u16_t)data_len)`；仅 `ERR_OK` 视为复制成功，分配或复制失败计丢弃，已分配 pbuf 用 `pbuf_free` 归还。完整拷贝后存到 `batch`。对每个已消费的有效 ID，写 `vring_store16(&avail->ring[idx % rx_qsize], id)`、`arch_wmb()`、release store `(uint16_t)(idx + 1u)`。有回补且无环故障时再 `arch_wmb()` 后调用 `virtio_mmio_queue_notify(&inst->dev, 0)`。退出 `rx_lock` 后按批次顺序调 `net_receive(dev, p)`，返回 0 即由协议栈接管并计为递交；其它返回值由驱动 `pbuf_free`。1B 的 `adapter == NULL` 返回 `-ENETDOWN`，不额外记录该正常降级。空环、零预算或 RX 故障同样走 RX 解锁 → TX 锁内回收 → `op_exit`。返回递交成功数，既有故障只记录并等待控制面停止。
- [x] **IRQ 回调。** 使用以下代码。`sys_mbox_wake` 由 `<ipc/mbox.h>` 声明，实际邮箱未建立时下游直接返回。回调在 BSP 上执行，不取环锁、不做环操作或内存回收。未知位只限频记录一次，共享 helper 再掩码一次。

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

- [x] **失败矩阵走查。** 逐行检查对应退路，并确认正常完成与所有失败出口的锁、计数和页所有权。

| 失败点 | 处置 |
|---|---|
| MAGIC/ID 不符、版本非 v2 或不符合 DMA 契约 | 只读后跳过；v1 或 DMA 契约未确认时告警 |
| 未能分配实例 | 记录 `-ENOMEM`，无寄存器写入，继续下一槽 |
| 初次 reset 读回超时 | 直接退役并保留已分配对象，日志含 base 和保留页数 |
| ACK/DRIVER 未接受、缺 VERSION_1/MAC、FEATURES_OK 拒绝 | 记录阶段，确认复位，再释放未发布实例 |
| 队列不可用或小于 4、分配或编程失败、配置重试耗尽、RX 预填分配失败 | 确认复位再释放所有已记录环及缓冲 |
| IRQ 无效、冲突、表满、配置失败 | 保持无 IRQ 所有权，两环抑制 used IRQ 后按 poll 启动 |
| net_device 分配失败或注册失败（MAC 全零、缺 ops、重复、故障注入或表满） | 先同步释放已持有 IRQ，确认复位后释放 DMA 和未发布对象 |
| early map 失败 | 子系统返回错误，框架记录 `[boot-3] WARN` 及 OPTIONAL `SKIP`，继续启动 |
| IRQ 屏蔽未确认 | 退役、保留 IRQ/handler/实例/DMA，不进入 reset |
| teardown reset 未确认 | 退役，保留 DMA 与实例，日志含 base 与保留页数 |
| 非 BSP 调用 stop 或 stop 存在已准入操作 | 分别返回 `-EPERM` 或关闭闸门并返 `-EAGAIN`；两者都不改硬件 |
| RX/TX 损坏完成项 | 各锁保护的故障位置位，停止该队列的进一步回收/提交，DMA 等确认复位 |

- [x] **构建接线。** 将 `driver/virtio_net_mmio.c` 加入 `kernel/Makefile` 的 aarch64 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块；`kernel/arch/aarch64/make.config:50` 产品启用、自测关闭。更新该块附近仍描述 1B 缺失的注释。x86 wildcard 编译该 TU，弱 `slot_count` 为 0，initcall 跳过注册。现有宿主链接组不含网卡 TU。完成 Review Focus 4/5 后执行 Task 6。

### Task 6 — 运行 v5 §5.2 验收

**Files** 复用 `mk/components/run.mk`、`qemutests/stack_frame_audit.py`、`qemutests/aarch64_user_runtime.py`；临时工具与证据写入 `$evidence_dir`。

**Interfaces**

- aarch64 顶层目标 `aarch64-uefi` 构建镜像，并在 QEMU profile 下依赖固件目标。`aarch64-uefi-kernel` 构建内核 artifact（`mk/components/run.mk:139/144`）。内核原件由 `mk/targets/aarch64.mk:29` 的 `AARCH64_KERNEL_ELF` 指向 `$(KERNEL_BUILD_DIR)/kernel.elf`。`mk/profiles/aarch64-clang.mk:356/362` 把自测放入 `kernel/selftest/`，`kernel/Makefile:944` 保留 C 源相对目录生成对象。
- x86 `kernel.bin` 为顶层兼容目标。`test-host` 走宿主运行器；`test-static` 含 `test-driver-model-boundary` 与 `test-header-object-audit`，对应脚本 ID 为 `driver_model_boundary_audit` / `header_object_audit`（`mk/components/run.mk:1780–1840`）。
- `parse_product_boot_evidence(text, check_shell_io=False, test_fp_pass=False)` 返回 `(ok, errors)`（`qemutests/aarch64_user_runtime.py:564`），默认检查 fatal、PID 1、SYSINIT/inittab、ash banner 和 `# ` 提示符。栈审计 `--elf / --llvm-objdump / --limit` 参数见 `qemutests/stack_frame_audit.py:185`。

- [x] **实施环境核实。** 先运行 `command -v qemu-system-aarch64 dtc fdtget llvm-nm llvm-objdump timeout python3`。齐全继续，缺项先将工具所在目录加入 PATH 或补齐后重查，`dtc` 与 `fdtget` 由 Device Tree Compiler 工具集提供。记录 `qemu-system-aarch64 --version`。实际 QEMU 是否支持诊断启动参数与 v5 预期的 DTB/IRQ 属性由本任务下面的 on 两组核实。命令接受且证据匹配则验收。若 QEMU 拒绝选项或 DTB 契约不同，保留原始 stderr 与 DTB（已生成时），检查所用 QEMU 构建并改用支持 v5 契约的版本重跑。on 验收必须符合 v5 的 IRQ 及 DMA 契约。
- [x] **验收 1–4，构建与静态检查。** 最终验收新建 aarch64 构建根，确保产品/自测从头构建并记录全部网络编译诊断。按下面顺序运行。任一命令失败读取对应日志、修正责任任务后重跑。产品符号作为正控制；自测必须有 `kernel_main`、无网卡对象及 lwIP 符号。检查产品构建日志的 warning，按诊断主位置核对 `driver/virtio_net_mmio.c`、共享层、`kernel/net/` 及 `thirdpart/lwip/`，网络相关 warning 数必须为 0。对 AArch64 产品再单独运行 512 B 栈帧审计，失败按诊断拆分帧过大的函数后重跑；RX 缩减本地批量时保持快照边界与故障语义。

```bash
set -e
a64_dir=$(mktemp -d /tmp/os01-vio-a64-accept.XXXXXX)
run_logged() {
    local name=$1 status
    shift
    if "$@" > "$evidence_dir/$name.log" 2>&1; then
        status=0
    else
        status=$?
    fi
    printf '%s\n' "$status" > "$evidence_dir/$name.exit"
    return "$status"
}

run_logged a64-product make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" KERNEL_SELFTEST= aarch64-uefi
run_logged a64-selftest make PROFILE=aarch64-clang AARCH64_BUILD_ROOT="$a64_dir" KERNEL_SELFTEST=1 aarch64-uefi
run_logged x86-kernel make PROFILE=x86_64-clang kernel.bin
test -s "$a64_dir/kernel/kernel.elf"
test -s "$a64_dir/kernel/selftest/kernel.elf"
test -s "$a64_dir/kernel/driver/virtio_net_mmio.o"
test ! -e "$a64_dir/kernel/selftest/driver/virtio_net_mmio.o"
llvm-nm --defined-only "$a64_dir/kernel/kernel.elf" > "$evidence_dir/product.symbols"
llvm-nm --defined-only "$a64_dir/kernel/selftest/kernel.elf" > "$evidence_dir/selftest.symbols"
grep -Eq '[[:space:]]virtio_net_mmio_init$' "$evidence_dir/product.symbols"
grep -Eq '[[:space:]]tcpip_init$' "$evidence_dir/product.symbols"
grep -Eq '[[:space:]]kernel_main$' "$evidence_dir/selftest.symbols"
if grep -Eq '[[:space:]](virtio_net_mmio|lwip_|tcpip_|pbuf_|net_lwip_|net_device_register)' "$evidence_dir/selftest.symbols"; then
    exit 1
fi
run_logged host make PROFILE=x86_64-clang test-host
run_logged static make PROFILE=x86_64-clang test-static
run_logged a64-stack python3 qemutests/stack_frame_audit.py \
    --elf "$a64_dir/kernel/kernel.elf" --llvm-objdump llvm-objdump --limit 512
```

- [x] **验收 5–8，准备串口与镜像。** 两组 on 和默认 off 使用同一产品内核/磁盘镜像，SMP=1。保留 Task 3 dry-run 作为完整命令证据。`DISPLAY=none` 保留访客显卡，产品 ash 证据采用现有 `qemu_command` 的串口配置（该 helper 不实例化 bochs-display）。用下列临时 wrapper 仅从验收的最终 QEMU argv 去掉默认 `-device bochs-display`；诊断 `dumpdtb` 命令原样转发，内核、块盘、网络和 GIC 参数均走正式 `run-aarch64-uefi` 目标。实施时记录同一镜像的哈希并在三次启动后核对。Task 3 单独覆盖默认参数，这里统一用串口断言。

```bash
export OS01_VIO_REAL_QEMU
OS01_VIO_REAL_QEMU=$(command -v qemu-system-aarch64)
cat > "$evidence_dir/qemu-serial" <<'SH'
#!/usr/bin/env bash
set -e
args=()
while (($#)); do
    if [[ $1 == -machine && $2 == dumpdtb=* ]]; then
        exec "$OS01_VIO_REAL_QEMU" "${args[@]}" "$@"
    fi
    if [[ $1 == -device && $2 == bochs-display ]]; then
        shift 2
    else
        args+=("$1")
        shift
    fi
done
exec "$OS01_VIO_REAL_QEMU" "${args[@]}"
SH
chmod +x "$evidence_dir/qemu-serial"

boot_virtio() {
    local mode=$1 gic=$2 status label=$1-gic$2
    local -a net=()
    if [[ $mode == on ]]; then
        net=(AARCH64_NET=on)
    fi
    rm -f "$a64_dir/logs/aarch64-uefi-dtb/qemu-virt.dtb"
    if timeout --kill-after=5s 120s env -u AARCH64_NET \
        make -o aarch64-uefi PROFILE=aarch64-clang "AARCH64_BUILD_ROOT=$a64_dir" \
        KERNEL_SELFTEST= AARCH64_PLATFORM=qemu-virt "AARCH64_GIC_VERSION=$gic" \
        AARCH64_UEFI_SMP_DIAGNOSTIC_DTB=1 AARCH64_QEMU_DISPLAY=bochs-display \
        "AARCH64_QEMU=$evidence_dir/qemu-serial" SMP=1 DISPLAY=none \
        "${net[@]}" run-aarch64-uefi </dev/null > "$evidence_dir/$label.serial" 2>&1; then
        status=0
    else
        status=$?
    fi
    printf '%s\n' "$status" > "$evidence_dir/$label.exit"
    case "$status" in
        0|124) ;;
        *) return "$status" ;;
    esac
    cp "$a64_dir/logs/aarch64-uefi-dtb/qemu-virt.dtb" "$evidence_dir/$label.dtb"
}

sha256sum "$a64_dir/image/aarch64-uefi.img" > "$evidence_dir/image.sha256"
boot_virtio off 2
boot_virtio on 2
boot_virtio on 3
sha256sum -c "$evidence_dir/image.sha256"
```

- [x] **验收 5–8，断言。** 可在 Task 2/4 将下列脚本的三组标签参数替换为 `off-gic2` 或 `off-gic2 off-gic3` 来单独检查已启动的 off 回归。检查任一断言失败均为该组失败，并保留完整 serial、DTB 和退出码。状态 124 仅在本组的串口与 DTB 断言通过后作为 shell 等待中的超时退出接受；不使用管道最后一个命令的状态代替 QEMU 执行结果。spec 验收 5 对应 `on-gic2`（包含 modern virtio 根盘共存）；验收 6 对应默认 `off-gic2`；验收 7 对应 `on-gic3`；验收 8 在两个 on 启动中均验日志顺序。

```bash
PYTHONDONTWRITEBYTECODE=1 python3 - "$evidence_dir" off-gic2 on-gic2 on-gic3 <<'PY'
from pathlib import Path
import re
import subprocess
import sys

from qemutests.aarch64_user_runtime import parse_product_boot_evidence

root = Path(sys.argv[1])
mac = r"(?:[0-9a-f]{2}:){5}[0-9a-f]{2}"
driver = re.compile(
    rf"virtio-net-mmio: eth0 @ 0x?([0-9a-f]+) MAC ({mac}) "
    r"irq=([0-9]+) trigger=edge irq_mode=irq rxq=([0-9]+) txq=([0-9]+)$",
    re.MULTILINE,
)
registry = re.compile(rf"net: registered eth0 \(MAC ({mac}), link up\)")

def fdt(*args):
    return subprocess.check_output(["fdtget", *map(str, args)], text=True).split()

def cells(dtb, node, prop):
    return [int(cell, 16) for cell in fdt("-t", "x", dtb, node, prop)]

for label in sys.argv[2:]:
    log = (root / f"{label}.serial").read_text(errors="replace")
    dtb = root / f"{label}.dtb"
    assert (root / f"{label}.exit").read_text().strip() in {"0", "124"}, label
    assert dtb.is_file() and dtb.stat().st_size > 0, label
    ok, errors = parse_product_boot_evidence(log)
    assert ok, (label, errors)
    assert not re.search(r"(?im)^(qemu-system-aarch64:|.*\bpanic\b)", log), label
    assert re.search(r"virtio-blk: hda @ 0x?[0-9a-f]+ sectors=[1-9][0-9]* irq=[0-9]+", log), label
    assert "fs: boot disk selected by GUID (hda), root=" in log, label

    if label.startswith("off-"):
        assert "net: registered eth" not in log, label
        assert not re.search(r"virtio-net-mmio: eth[0-9]+ @", log), label
        assert log.count("virtio-net-mmio: no net device found") <= 1, label
        continue

    matches = list(driver.finditer(log))
    reg = list(registry.finditer(log))
    assert len(matches) == len(reg) == 1, label
    m = matches[0]
    assert m[2] == reg[0][1] and m[2] != "00:00:00:00:00:00", label
    assert {int(m[4]), int(m[5])} <= {4, 8, 16, 32, 64}, label
    dev_boot = log.index("subsys: init  device-boot ... ok")
    net_boot = log.index("subsys: init  virtio-net-mmio ... ok")
    assert dev_boot < reg[0].start() < m.start() < net_boot, label

    assert "linux,dummy-virt" in fdt("-t", "s", dtb, "/", "compatible"), label
    [address_cells] = cells(dtb, "/", "#address-cells")
    [size_cells] = cells(dtb, "/", "#size-cells")
    nodes = ["/" + name for name in fdt("-l", dtb, "/")]
    slots = []
    for node in nodes:
        if "compatible" not in fdt("-p", dtb, node):
            continue
        if "virtio,mmio" not in fdt("-t", "s", dtb, node, "compatible"):
            continue
        reg_cells = cells(dtb, node, "reg")
        if len(reg_cells) != address_cells + size_cells:
            continue
        base = 0
        for cell in reg_cells[:address_cells]:
            base = (base << 32) | cell
        if base == int(m[1], 16):
            slots.append(node)
    assert len(slots) == 1, (label, slots)
    slot = slots[0]
    assert "dma-coherent" in fdt("-p", dtb, slot), label
    assert not cells(dtb, slot, "dma-coherent"), label
    irq_type, raw_spi, trigger = cells(dtb, slot, "interrupts")
    assert irq_type == 0 and 0 <= raw_spi <= 987 and trigger == 1, label
    assert int(m[3]) == raw_spi + 32, label
    parent = slot if "interrupt-parent" in fdt("-p", dtb, slot) else "/"
    [phandle] = cells(dtb, parent, "interrupt-parent")
    expected = {"arm,gic-v3"} if label.endswith("gic3") else {"arm,cortex-a15-gic", "arm,gic-400"}
    controllers = []
    for node in nodes:
        props = fdt("-p", dtb, node)
        if not {"interrupt-controller", "#interrupt-cells", "compatible"} <= set(props):
            continue
        if not expected.intersection(fdt("-t", "s", dtb, node, "compatible")):
            continue
        for prop in ("phandle", "linux,phandle"):
            if prop in props:
                if cells(dtb, node, prop) == [phandle]:
                    controllers.append(node)
                break
    assert len(controllers) == 1 and cells(dtb, controllers[0], "#interrupt-cells") == [3], label
    print(f"{label}: {slot}, INTID={m[3]}, MAC={m[2]}, rxq={m[4]}, txq={m[5]}")
PY
```

### Task 7 — 更新文档并记录实测证据

**Files** `docs/arch.md`、`docs/roadmap.md`、`docs/changelog.md`。

**Interfaces** Task 6 的产品/自测/x86 构建、宿主与静态审计日志、两种 GIC 的串口与对应 DTB、同镜像哈希。

- [x] 在 `docs/arch.md` 的 aarch64 网络缺口条目记录当前能力：产品构建包含驱动及 lwIP，QEMU `virt` 用 `make PROFILE=aarch64-clang AARCH64_NET=on run-aarch64-uefi` 选择 modern MMIO 网卡，默认 off，`OS01_HAS_NET=0`，已发布 `net_device`，运行期协议栈及 socket 仍未启用。当前能力条目记录实施验收后的状态。
- [x] 在 `docs/roadmap.md` 的「aarch64 网络栈接入」标记 1B 已完成，删除 1B 行内「先用轮询验证双向收发，再接 GIC SPI」这一旧顺序。给 roadmap 任务 2 增加阻塞项：`OS01_HAS_NET=1` 并调用 `net_lwip_start()` 后必须看到 MMIO eth0 的 `netif` 建立及 `dhcp_start()`，已有 `device-boot` 依赖保障注册顺序，注册表幂等化作为可选加固。将双向报文、IRQ 唤醒与轮询回退取证保留给任务 2/3。
- [x] 在 `docs/changelog.md` 记录完成日期、实际命令及退出码、零网络警告、自测符号/对象检查、两种 on 启动的 net/base/MAC/IRQ/队列与根盘证据、默认 off 的根盘与 shell 证据、init 日志顺序，以及 blk 槽诊断可能从 0 变为实际 SPI。Task 6 未通过时不标记实施完成。

## 自查记录

- 对照 v5 §3.2、§3.3、§3.4、§4 和 §5.2，将共享接口、执行域、探测与收发顺序、失败矩阵和八项验收逐一落实到对应 Task。
- 静态核对指定基线的接口、头文件、现有目标、链接夹具、QEMU recipe、静态审计脚本及日志格式。新实现的编译链接、栈帧结果、QEMU 实际参数支持与 DTB/串口证据由 Task 1、3、4、6 中的命令分别核实，失败分支要求保留证据及复跑。
- 本次评审只修改本文。执行复选框留给实施者。
- 实施修正（2026-12-05）：aarch64 日志把槽位基址打印为 `0x…`，Task 6 断言里的 `[0-9a-f]+` 匹配不到 `x`，已改为 `0x?[0-9a-f]+`（驱动行与 virtio-blk 行各一处）。其余断言按原文执行并全部通过。
