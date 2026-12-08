# 跨架构 PCI MSI / MSI-X 核心与 QEMU 验证设计规格

## 1. 目标与验收范围

在 OS01 的架构中立 PCI 子系统（`kernel/bus/pci/`）与双架构中断底座上，建立统一的 **PCI MSI / MSI-X 中断核心机制**，并在 `x86_64` 与 `aarch64` 的 QEMU 虚拟平台上完成端到端中断递送回归验证：

- **统一架构中立 MSI / MSI-X 核心 API**：在 `kernel/include/bus/pci/msi.h` 与 `kernel/bus/pci/msi.c` 提供完整的 PCI **MSI（Cap ID `0x05`）** 与 **MSI-X（Cap ID `0x11`）** 能力解析、向量申请/释放（`pci_alloc_irq_vectors()` / `pci_free_irq_vectors()`）、处理函数绑定/解绑（`pci_irq_request()` / `pci_irq_free()`）、以及单向量 Mask/Unmask 控制；
- **64 位地址与 32 位数据完整语义**：以 `struct pci_msi_msg { uint64_t address; uint32_t data; }` 取代旧接口中仅支持 32 位地址与 `uint8_t vector` 的硬编码限制，天然兼容 `x86_64` LAPIC 向量与 `aarch64` GICv2m SPI INTID（≥ 32，可达 1019）；
- **统一底层架构抽象（`struct pci_msi_domain_ops`）**：解耦 PCI 配置空间/MSI-X 表操作与各架构中断控制器（门铃地址、向量/INTID 分配、控制器分发与 EOI），为后续接入 AArch64 GICv3 ITS / RPi 5 BCM2712 MIP 预留零侵入扩展点；
- **双架构 QEMU 后端实现**：
  - `x86_64`（QEMU `q35`）：基于现有 `0x42..0x7f` 扩展 IDT 向量池（`X86_IRQ_ROUTE_EXT_VEC_FIRST..LAST`）实现动态 MSI/MSI-X 向量分配（含多向量 MSI 所需的 2 的幂对齐连续分配）、LAPIC 门铃编程与独立 MSI 派发路径；
  - `aarch64`（QEMU `virt` GICv2 + GICv2m）：基于现有 `s_v2m_*` 拓扑实现 GICv2m SPI 位图分配（含多向量 MSI 的 2 的幂对齐连续分配）、GIC SPI 边沿触发配置（`gic_spi_set_edge(..., true)`）、`gic_irq_config_cpu()` 与 `gic_register_handler()` 绑定；
- **向后兼容**：保留既有 `x86_fixed_msix_*`（向量 `0x39`）及 `pci_msix_prepare()` / `pci_msix_unmask()` / `pci_msix_enable()` / `pci_interrupts_disable()` 语义，并通过弱符号桩保障未链接 `msi.o` / `x86_64/intr/msi.o` 的既有宿主测试零回归；
- **完整宿主测试与双架构 QEMU E2E 回归**：新增 `hosttests` 单元与反例覆盖，并在 `qemu-system-x86_64` 与 `qemu-system-aarch64` 中通过 `qemu-xhci` 真实触发硬件 MSI-X 与 MSI 中断、验证 Mask/Unmask、计数递增与干净拆除。

**不在本期范围内**：
- 任何 `x86_64` 或 `aarch64` **真机验证**（包括 R9 7845HX / Intel I225-V、Radxa Dragon Q8B、Raspberry Pi 5 实板测试；仅保留 `rpi5`/`dragon-q8b` 的纯编译回归检查以防破坏其他板级构建）；
- AArch64 **GICv3 ITS**、ACPI `IORT` 解析、LPI（INTID ≥ 8192）表管理；
- RPi 5 **BCM2712 MIP** 到 `pci_msi_domain_ops` 的实板迁移；
- `x86_64` x2APIC、IOMMU Interrupt Remapping（DMAR IRTE）、SMP 跨核亲和性热迁移（`set_affinity`）；
- PCIe 业务驱动的大规模重写（本期通过独立编译开关控制的内核自测探针验证真实设备，不改造 `e1000.c` / `xhci_pci.c` 的生产路径）。

## 2. 现状与约束

1. **现有 PCI MSI-X 实现仅支持单向量且耦合 x86 宽度**：
   - [core.c](../../../kernel/bus/pci/core.c)（第 949–1097 行）的 `pci_msix_prepare(pdev, uint8_t vector)` 仅操作 MSI-X Table Entry 0，硬编码 `entry[1] = 0`（丢弃高 32 位地址），并将 `uint8_t vector` 写入 `entry[2]`（无法表达 AArch64 GICv2m 中 ≥ 256 的 SPI INTID）；
   - `pci_msix_find_table()` 仅校验 16 字节窗口，`arch_pci_msix_map(pdev, table_phys, &out_virt)` 未传入映射长度，无法支持多条目 MSI-X Table（`(table_size + 1) * 16` 字节，最大 2048 条目即 32 KiB）；
   - 不支持 PCI **MSI（Cap ID `0x05`）**，启用 MSI-X 时未自动关闭 `PCI_COMMAND.INTX_DISABLE`（bit 10）或互斥关闭 MSI Enable，且 `struct pci_device` 未保存已分配向量状态。
2. **x86_64 向量池、派发路径与宿主测试约束**：
   - [irq.c](../../../kernel/arch/x86_64/intr/irq.c) 已在 IDT 中安装 `0x42..0x7f`（62 个扩展设备向量），由 [irq_route.c](../../../kernel/arch/x86_64/intr/irq_route.c) 的 `s_ext_vector_bitmap` 统一管理；
   - [irq_hooks.c](../../../kernel/arch/x86_64/intr/irq_hooks.c) 的 `x86_handle_device_irq()` 目前仅对 `X86_VECTOR_FIXED_MSIX (0x39)` 走独立派发，其余向量均查 `arch_irq_vector_to_gsi()`，查不到时直接返回而不写 `lapic_eoi()`；
   - [e1000.c](../../../kernel/arch/x86_64/driver/e1000.c)、`test_e1000_instances`、`test_pci_backend_irq`、`test_irq_capacity` 等 20+ 个既有宿主测试分别仅链接 `pci_core_production.o` 或 `irq_hooks.c`（不链接新 `msi.o`），且 `test_irq_capacity` 编译 `irq_route.c` 时不含内核 spinlock mock（不可在 `OS01_HOST_TEST` 下执行 `pushfq; cli`）。
3. **AArch64 GICv2m 现状**：
   - [kernel/arch/aarch64/bus/pci.c](../../../kernel/arch/aarch64/bus/pci.c)（第 749–822 行）已从 DTB 解析并映射 QEMU `virt`（GICv2）的 GICv2m（`s_v2m_base`、`s_v2m_base_spi`、`s_v2m_num_spis`，`GICV2M_MSI_SETSPI_NS = 0x040`，且第 749 行已约束 `s_v2m_base + 0x040 <= 0xFFFFFFFFULL`）；
   - 缺少 SPI 位图分配器、与 `dev->nr_intids` 及静态 SPI 冲突的校验、SPI 边沿触发配置（`gic_spi_set_edge`）及 `gic_register_handler()` 生命周期管理；
   - `aarch64_pci_map_mmio()` 已支持按长度映射预授权 MMIO32 窗口（含 `qemu-xhci` 16 KiB BAR0 及其偏移 `0x3000` 的 MSI-X Table），但 `arch_pci_msix_map()` 硬编码了 `16ULL`。
4. **内核与静态审计约束**：
   - 不改变 `struct boot_context` 与用户态 UAPI；
   - `kernel/include/bus/pci/pci.h` 不得新增对 `<arch/regs.h>` 的传递依赖（使用 `struct pt_regs; typedef struct pt_regs pt_regs_t;` 前置声明以通过 `header-object` 静态审计）；
   - 所有新增函数须通过 `make PROFILE=aarch64-clang test-static` 的 512 B 栈帧审计。

## 3. 详细设计

### 3.1 统一数据模型与架构中立接口（`kernel/include/bus/pci/msi.h`）

#### 3.1.1 核心数据结构

`kernel/include/bus/pci/msi.h` 仅依赖 `<stdint.h>`、`<stdbool.h>`、`<stddef.h>`，并通过前置声明 `struct pci_device; struct pt_regs; typedef struct pt_regs pt_regs_t;` 避免引入 `<arch/regs.h>`：

```c
enum pci_irq_mode {
    PCI_IRQ_MODE_NONE = 0,
    PCI_IRQ_MODE_INTX = 1,
    PCI_IRQ_MODE_MSI  = 2,
    PCI_IRQ_MODE_MSIX = 3,
};

#define PCI_IRQ_FLAG_MSI   (1U << 0)
#define PCI_IRQ_FLAG_MSIX  (1U << 1)
#define PCI_IRQ_FLAG_INTX  (1U << 2) /* 保留给调用方显式回退判断，本模块仅处理 MSI/MSI-X */

#define PCI_MSI_MAX_VECTORS_PER_DEV 32U /* 单设备上限，防止恶意外设耗尽全系统向量池 */

struct pci_msi_msg {
    uint64_t address; /* 物理门铃地址（x86 LAPIC / GICv2m SETSPI_NS / 未来 ITS） */
    uint32_t data;    /* 架构编码数据（x86 vector / GICv2m SPI INTID / 未来 EventID） */
};

typedef void (*pci_irq_handler_fn)(uint32_t irq_id, void *ctx, pt_regs_t *regs);

struct pci_msi_vector {
    uint32_t           arch_irq;   /* 架构侧逻辑中断号（x86 vector / aarch64 INTID） */
    struct pci_msi_msg msg;
    pci_irq_handler_fn handler;
    void              *ctx;
    bool               allocated;
    bool               registered;
    bool               masked;
};

struct pci_msi_state {
    enum pci_irq_mode      mode;
    uint8_t                cap_offset;   /* MSI (0x05) 或 MSI-X (0x11) 配置空间偏移 */
    bool                   is_64bit;     /* MSI 64-bit address capable */
    bool                   has_pvm;      /* MSI Per-Vector Masking capable */
    uint16_t               hw_max_vecs;  /* 硬件声明的最大向量数 */
    uint16_t               nr_vectors;   /* 实际已分配向量数 */
    uint8_t                msix_bir;     /* MSI-X Table BAR 索引 */
    uint32_t               msix_tbl_off; /* MSI-X Table BAR 内偏移 */
    uint64_t               msix_tbl_phys;
    void                  *msix_tbl_virt;
    uint64_t               msix_tbl_bytes;
    struct pci_msi_vector *vectors;      /* kmalloc 分配，长度为 nr_vectors */
};
```

在 `kernel/include/bus/pci/pci.h` 的 `struct pci_device` 中追加 `struct pci_msi_state msi;`（零初始化表示 `PCI_IRQ_MODE_NONE`）。

#### 3.1.2 架构后端抽象（`kernel/include/arch/pci_msi.h`）

```c
struct pci_msi_domain_ops {
    /* 探测该设备是否存在可用且已就绪的 MSI 域 */
    bool (*supported)(const struct pci_device *pdev);

    /* 分配 count 个中断资源并填充 out_vecs[0..count-1] 的 arch_irq 与 msg。
     * 若 contiguous_pow2 == true（用于多向量 MSI），要求 count 为 2 的幂且
     * data[i] == data[0] + i、data[0] 按 count 对齐、所有 address 相同。 */
    int  (*alloc_vectors)(const struct pci_device *pdev,
                          uint16_t count,
                          bool contiguous_pow2,
                          struct pci_msi_vector *out_vecs);

    /* 释放由 alloc_vectors 分配的资源（幂等，自动解绑未解绑的 handler） */
    void (*free_vectors)(const struct pci_device *pdev,
                         struct pci_msi_vector *vecs,
                         uint16_t count);

    /* 将 handler 绑定到已分配的 arch_irq，并完成控制器侧使能与发布屏障 */
    int  (*bind_handler)(const struct pci_device *pdev,
                         struct pci_msi_vector *vec,
                         pci_irq_handler_fn handler,
                         void *ctx,
                         const char *name);

    /* 解绑 handler 并屏蔽控制器侧对应中断线 */
    int  (*unbind_handler)(const struct pci_device *pdev,
                           struct pci_msi_vector *vec);

    /* 映射/解除映射 MSI-X Table（按实际表字节长度映射为 UC / Device-nGnRnE） */
    int  (*map_msix_table)(const struct pci_device *pdev,
                           uint64_t table_phys,
                           uint64_t table_bytes,
                           void **out_virt);
    void (*unmap_msix_table)(const struct pci_device *pdev,
                             void *virt,
                             uint64_t table_bytes);
};

/* 弱默认返回 NULL（定义于 kernel/bus/pci/platform.c）；各架构提供强覆盖，hosttest 可注册 mock 域 */
const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev);
```

#### 3.1.3 面向驱动的公共 API 与寄存器编程规范（`kernel/bus/pci/msi.c`）

配置空间写回通则：
- 读取 `cap + 0` 的 32 位 dword 后，统一以 `uint16_t ctrl = (uint16_t)(dword >> 16);` 解析 `Message Control`，写回时按 `(dword & 0xFFFFU) | ((uint32_t)ctrl << 16)` 组合，避免位宽错位；
- 修改 `PCI_COMMAND (0x04)`（如置位 `MEMORY_SPACE (1U << 1)` 或 `INTX_DISABLE (1U << 10)`）时，统一清除高 16 位 `PCI_STATUS`（写入 `cmd & 0xFFFFU`，参考 `xhci_pci.c:26`），防止误清 Status 的 W1C 错误位；
- Capability 链表遍历统一使用 `uint64_t visited[4] = {0};`（32 字节位图，替代 256 字节 `bool visited[256]`），配合 `cap_ptr < 0x40 || (cap_ptr & 3) != 0 || cap_ptr > 0xFC` 与 `steps <= 48` 防环与越界检查。

公共函数定义：
- `int pci_msi_cap_info(struct pci_device *pdev, uint16_t *out_msi_max, uint16_t *out_msix_max);`
  - 扫描 Capability 链表，查询设备原生支持的 MSI（`1U << mmc`，`mmc > 5` 视为非法记 `0`）与 MSI-X（`(ctrl & 0x7FFU) + 1U`）最大向量数。
- `int pci_alloc_irq_vectors(struct pci_device *pdev, uint16_t min_vecs, uint16_t max_vecs, uint32_t flags);`
  - 参数校验：`pdev != NULL`、`min_vecs >= 1`、`min_vecs <= max_vecs`、`pdev->msi.mode == PCI_IRQ_MODE_NONE`（否则 `-EBUSY`）；`flags` 未包含 `PCI_IRQ_FLAG_MSI | PCI_IRQ_FLAG_MSIX` 返回 `-EINVAL`；`max_vecs` 截断至 `PCI_MSI_MAX_VECTORS_PER_DEV`；若 `domain == NULL || !domain->supported(pdev)` 返回 `-ENOTSUP`。
  - 优先级：**MSI-X → MSI**（仅当对应 `flags` 置位时尝试）：
    1. **尝试 MSI-X（Cap ID `0x11`）**：
       - 校验 `cap_offset + 8 <= config_limit`（覆盖 Message Control、Table Offset/BIR、PBA Offset/BIR）；
       - 解析 `uint16_t ctrl = (uint16_t)(dword >> 16);`，`hw_max = (ctrl & 0x7FFU) + 1U`，确定 `want = min(max_vecs, hw_max)`；若 `want < min_vecs` 则回退尝试 MSI；
       - 解析 `cap + 4` 的 `bir = table_reg & 0x07U`、`tbl_off = table_reg & ~0x07U`；校验 `bir < 6`、BAR 类型为 `PCI_BAR_MMIO32` 或 `PCI_BAR_MMIO64`、`tbl_bytes = (uint64_t)hw_max * 16ULL` 且 `tbl_off + tbl_bytes` 不溢出并经 `pci_bar_window(pdev, bir, pdev->bars[bir].kind, tbl_off, tbl_bytes, &table_phys)` 合法换算；
       - 确保 `PCI_COMMAND.MEMORY_SPACE (1U << 1)` 已置位（否则设备可能忽略对 MSI-X Table BAR 的 MMIO 写入）；
       - 置 `ctrl = (ctrl & ~(1U << 15)) | (1U << 14)`（`MSI-X Enable = 0, Function Mask = 1`），调用 `domain->map_msix_table(pdev, table_phys, tbl_bytes, &table_virt)`，将全部 `hw_max` 条目的 `entry[i * 4 + 3] = 1U`（per-vector masked）；
       - 调用 `domain->alloc_vectors(pdev, want, false, vecs)`，将 `vecs[i].msg` 写入 `entry[i * 4 + 0] = (uint32_t)addr`、`entry[i * 4 + 1] = (uint32_t)(addr >> 32)`、`entry[i * 4 + 2] = data`、`entry[i * 4 + 3] = 1U`；
       - **读回一次** `entry[(want - 1) * 4 + 3]` 以冲刷所有对 MSI-X Table 的 posted write；
       - 若设备同时存在 MSI Capability（`0x05`），先清除其 `MSI Enable`（`ctrl` bit 0）；置位 `PCI_COMMAND.INTX_DISABLE (1U << 10)`；
       - 置位 `MSI-X Enable = 1`（`ctrl` bit 15）并清除 `Function Mask = 0`（`ctrl` bit 14）。此时所有条目仍被 per-vector mask 屏蔽，不会提前触发中断。
    2. **尝试 MSI（Cap ID `0x05`）**：
       - 解析 `uint16_t ctrl = (uint16_t)(dword >> 16);`：`mmc = (ctrl >> 1) & 0x7U`（`mmc > 5` 返回 `-EINVAL`）、`is_64bit = (ctrl & (1U << 7)) != 0`、`has_pvm = (ctrl & (1U << 8)) != 0`；
       - 校验配置空间偏移不越界：32-bit 无 PVM 需 `cap + 0x0C <= config_limit`，32-bit 有 PVM（`Mask Bits` 位于 `cap + 0x0C`、`Pending Bits` 位于 `cap + 0x10`）需 `cap + 0x14 <= config_limit`；64-bit 无 PVM 需 `cap + 0x10 <= config_limit`，64-bit 有 PVM（`Mask Bits` 位于 `cap + 0x10`、`Pending Bits` 位于 `cap + 0x14`）需 `cap + 0x18 <= config_limit`；
       - `want` 向下取整至不超过 `min(max_vecs, 1U << mmc)` 的最大 2 的幂；若 `want < min_vecs` 则失败；
       - 调用 `domain->alloc_vectors(pdev, want, /*contiguous_pow2=*/(want > 1), vecs)`；
       - 校验地址宽度：若 `!is_64bit && vecs[0].msg.address > 0xFFFFFFFFULL`，拒绝并回滚（返回 `-EOVERFLOW`）；
       - 先清除 `MSI Enable`（`ctrl` bit 0）；若 `has_pvm`，向 `Mask Bits`（32-bit 在 `cap + 0x0C`，64-bit 在 `cap + 0x10`）写入 `0xFFFFFFFFU` 全屏蔽；
       - 写入 `Message Address Low`（`cap + 0x04`）；若 `is_64bit` 写 `Message Address High`（`cap + 0x08`）与 `Message Data`（`cap + 0x0C`，低 16 位），否则写 `Message Data`（`cap + 0x08`，低 16 位）；
       - 写入 `MME`（`ctrl` bit `[6:4]` = `log2(want)`）；若设备同时存在 MSI-X Capability，先清除其 `MSI-X Enable`；置位 `PCI_COMMAND.INTX_DISABLE (1U << 10)`；
       - **使能时机**：若 `has_pvm`，此刻置位 `MSI Enable = 1`（各向量仍被 `Mask Bits` 屏蔽，待 `pci_irq_request()` 按位清零）；若 `!has_pvm`，保持 `MSI Enable = 0`，延迟至首个 `pci_irq_request()` 绑定 handler 后再置位 `MSI Enable = 1`。
  - **原子回滚**：上述任意一步失败，立即释放已分配 `vecs`、调用 `domain->free_vectors()`、解除 MSI-X Table 映射、恢复 MSI/MSI-X Enable 为 0，并保持 `pdev->msi.mode == PCI_IRQ_MODE_NONE`。
- `int pci_irq_request(struct pci_device *pdev, uint16_t vec_idx, pci_irq_handler_fn handler, void *ctx, const char *name);`
  - 校验 `vec_idx < pdev->msi.nr_vectors`、`handler != NULL`、未重复注册（`-EBUSY`）；
  - 严格先调用 `domain->bind_handler()` 注册内核处理函数并执行内存屏障，再解除设备侧屏蔽（MSI-X 清 `entry[vec_idx * 4 + 3]` bit 0 并读回一次冲刷；MSI 有 PVM 清 `Mask Bits` 对应位，无 PVM 置位 `MSI Enable = 1`）。
- `int pci_irq_free(struct pci_device *pdev, uint16_t vec_idx);`
  - 严格先在设备侧屏蔽该向量（MSI-X 置 `entry[vec_idx * 4 + 3] = 1U` 并读回冲刷；MSI 有 PVM 置位 `Mask Bits` 对应位，无 PVM 且为最后一个已注册向量时清 `MSI Enable = 0`），再调用 `domain->unbind_handler()`。
- `void pci_free_irq_vectors(struct pci_device *pdev);`
  - 幂等拆除：若存在已注册向量先逐一屏蔽并解绑；关闭设备 MSI/MSI-X Enable（MSI-X 先置 `Function Mask = 1` 再清 `Enable = 0`）；释放架构向量、解除 MSI-X Table 映射、释放 `pdev->msi.vectors` 并清零 `pdev->msi`。
- `int pci_irq_mask(struct pci_device *pdev, uint16_t vec_idx);` / `int pci_irq_unmask(struct pci_device *pdev, uint16_t vec_idx);`
  - MSI-X 操作对应表项 `Vector Control` bit 0 并读回冲刷；MSI 仅 `has_pvm` 支持操作 `Mask Bits`，无 PVM 返回 `-ENOTSUP`。
- `int pci_irq_vector_info(const struct pci_device *pdev, uint16_t vec_idx, uint32_t *out_arch_irq, struct pci_msi_msg *out_msg);`

#### 3.1.4 既有接口与宿主测试链接兼容策略

- `pci_msix_prepare()` / `pci_msix_unmask()` / `pci_msix_enable()` 保留原签名与行为，不破坏 `e1000.c`、`test_e1000_instances` 与 `test_pci_backend_irq`；
- `kernel/bus/pci/platform.c` 提供 `__attribute__((weak)) void pci_free_irq_vectors(struct pci_device *pdev)` 空实现与 `__attribute__((weak)) const struct pci_msi_domain_ops *arch_pci_msi_domain(const struct pci_device *pdev)` 返回 `NULL`；`kernel/bus/pci/msi.c` 提供强定义 `pci_free_irq_vectors()`。由此 `core.c::pci_interrupts_disable()` 在调用 `pci_free_irq_vectors(pdev)` 时，既能在生产内核与 MSI 测试中完整清理状态，又不会破坏未链接 `msi.o` 的 17 个既有宿主测试。

### 3.2 `x86_64` LAPIC MSI 后端设计

- **文件**：`kernel/arch/x86_64/intr/msi.c`、`kernel/arch/x86_64/intr/irq_route.c`、`kernel/arch/x86_64/intr/irq_hooks.c`、`kernel/arch/x86_64/bus/pci.c`。
- **向量池共享与宿主测试锁封装**：
  - 在 `irq_route.c` 新增：
    - `int x86_ext_vector_alloc(uint16_t count, bool align_pow2, uint8_t *out_base_vec);`
    - `void x86_ext_vector_free(uint8_t base_vec, uint16_t count);`
  - 与 `x86_irq_route_prepare()` 共享 `s_ext_vector_bitmap`（`0x42..0x7f` 共 62 个向量），并按 `irq_route.c` 现有模式以 `#ifdef OS01_HOST_TEST` 封装自旋锁（宿主测试下为空操作，内核下为 `spin_lock_irqsave` / `spin_unlock_irqrestore`），防止 `test_irq_capacity` 在用户态执行 `pushfq; cli` 崩溃；
  - `align_pow2 == true`（多向量 MSI）时，搜索满足 `(vec & (count - 1)) == 0` 且连续 `count` 位空闲的区间；`X86_VECTOR_FIXED_MSIX (0x39)` 不在 `0x42..0x7f` 内，与 `x86_fixed_msix_*` 零冲突。
- **门铃编码**：
  - `supported()`：调用 `apic_available()`（定义于 `kernel/include/arch/x86_64/apic.h:196`；hosttest 可通过可注入/弱 seam 控制）；
  - `msg.address = 0xFEE00000ULL | ((uint64_t)bsp_lapic_id << 12)`（32 位，Physical Destination Mode 递送至 BSP）；
  - `msg.data = (uint32_t)vec`（Fixed Delivery Mode，Edge Triggered）。
- **独立派发表与 LAPIC EOI 防死锁合同**：
  - `kernel/arch/x86_64/intr/msi.c` 维护 `s_x86_msi_slots[X86_IRQ_ROUTE_EXT_COUNT]`（按 `vec - 0x42` 索引，记录 `allocated`、`handler`、`ctx`）；
  - `irq_hooks.c` 提供 `__attribute__((weak)) bool x86_msi_dispatch(pt_regs_t *regs, uint64_t hwirq) { return false; }`（`msi.c` 提供强定义），保证仅链接 `irq_hooks.c` 的 3 个既有中断宿主测试不报 undefined symbol；
  - 在 `x86_handle_device_irq()` 中紧随 `X86_VECTOR_FIXED_MSIX` 判断后调用 `if (x86_msi_dispatch(regs, hwirq)) return;`；
  - **EOI 关键不变式**：只要 `hwirq` 落在 `0x42..0x7f` 且对应槽位 `slot->allocated == true`，**无论 `handler` 是否为 `NULL`**（覆盖无 PVM 多向量 MSI 部分注册窗口、以及 `pci_irq_free()` 解绑瞬间的在途边沿 MSI），`x86_msi_dispatch()` 都必须返回 `true`（若 `handler != NULL` 则快照后解锁调用），并在返回前执行 **`lapic_eoi()`**，绝不漏发 EOI 导致 LAPIC ISR 永久卡死。
- **MSI-X Table 映射**：
  - `x86_msi_map_table(pdev, table_phys, table_bytes, out_virt)` 校验 `table_bytes > 0`、`table_phys + table_bytes` 不溢出且落入 `Phy_To_Virt()` 直接映射物理上限内，直接复用 `kernel/arch/x86_64/bus/pci.c` 既有的 `x86_pci_map_mmio()`（已包含多 2 MiB 页映射与单核/多核 `flush_tlb()`）；
  - `x86_msi_unmap_table()` 保持 no-op（因 2 MiB PMD 页可能与同页内其他设备/BAR 共享）。

### 3.3 `aarch64` QEMU GICv2m MSI 后端设计

- **文件**：`kernel/arch/aarch64/intr/gicv2m_msi.c`、`kernel/arch/aarch64/bus/pci.c`。
- **GIC 设备句柄可注入缝隙（Hosttest 友好）**：
  - 后端通过内部辅助函数获取 `struct gic_dev *`（生产默认 `gic_dev_current()`，hosttest 可通过 `gicv2m_msi_set_gic_dev_for_test()` 注入 mock `struct gic_dev`），并统一调用 `gic_driver.c` 5 参底层接口 `gic_irq_config_cpu(dev, spi_intid, true, prio, 0)`、`gic_spi_set_edge(dev, spi_intid, true)`、`gic_spi_disable_sync(dev, spi_intid)`、`gic_clear_pending(dev, spi_intid)`，从而无需在宿主测试中链接依赖 DTB 的 `gic.c`。
- **前提与门铃编码**：
  - `supported(pdev)`：校验 `aarch64_v2m_matches_dev(pdev)` 为 `true`、有效 `struct gic_dev *dev != NULL`、且 `!dev->is_v3`（QEMU `virt` 在 `gic-version=2` 下暴露 GICv2m，且 `aarch64_pcie_prepare()` 第 749 行已保证 `s_v2m_base + GICV2M_MSI_SETSPI_NS <= 0xFFFFFFFFULL`）；
  - `msg.address = s_v2m_base + GICV2M_MSI_SETSPI_NS`（偏移 `0x040`）；
  - `msg.data = spi_intid`。
- **SPI 位图分配器与冲突防护**：
  - 有效 SPI 上界取 `eff_end = min(s_v2m_base_spi + s_v2m_num_spis, min(dev->nr_intids, GIC_HANDLER_MAX))`；若 `s_v2m_base_spi < GIC_INTID_SPI_FIRST` 或 `s_v2m_base_spi >= eff_end`，视为无可用向量；
  - 使用静态 `uint64_t s_v2m_alloc_bitmap[16]`（128 B，覆盖 `0..1019`）与自旋锁（`OS01_HOST_TEST` 下为空操作）跟踪分配；
  - 挑选候选 `spi_intid` 时，除检查位图空闲外，参照 `kernel/arch/aarch64/intr/bcm2712_mip.c:96` 检查 `gic_get_handler(spi_intid, NULL) == NULL`，杜绝与 DTB 静态 SPI 冲突；
  - `contiguous_pow2 == true`（多向量 MSI）时，搜索满足 `(spi_intid & (count - 1)) == 0` 且连续 `count` 个 SPI 均未占用且无既有 handler 的区间。
- **GIC 绑定与逆序拆除**：
  - `bind_handler()` 顺序：
    1. `gic_register_handler(spi_intid, gicv2m_trampoline, (uint64_t)(uintptr_t)slot, name)`；
    2. `arch_publish_handler_table()`（`dsb ishst`）；
    3. `gic_spi_disable_sync(dev, spi_intid)` → `gic_spi_set_edge(dev, spi_intid, true)` → `gic_clear_pending(dev, spi_intid)`；
    4. `gic_irq_config_cpu(dev, spi_intid, true, prio, 0)`。
  - `unbind_handler()` 逆序：`gic_spi_disable_sync(dev, spi_intid)` → `gic_clear_pending(dev, spi_intid)` → `gic_unregister_handler(spi_intid)`。
- **MSI-X Table 映射**：
  - `gicv2m_map_msix_table()` 直接转发 `aarch64_pci_map_mmio(pdev->domain, table_phys, table_bytes, out_virt)`，按完整 `table_bytes` 校验并映射（取代旧版 `arch_pci_msix_map()` 的硬编码 `16ULL`）。

### 3.4 QEMU 端到端验证探针设计（`kernel/bus/pci/msi_selftest.c`）

- **设备选型锁定为 `qemu-xhci`**：
  - `qemu-xhci` 在 `qemu-system-x86_64 -M q35` 与 `qemu-system-aarch64 -M virt,gic-version=2` 中均原生同时支持 **MSI-X 与 MSI**；
  - AArch64 下 `aarch64_pcie_prepare()` 已预映射 `PCI_SPACE_MMIO32` 与 `qemu-xhci` 的 16 KiB BAR0（覆盖偏移 `0x3000` 处的 MSI-X Table），避免 `virtio-net-pci`/`e1000e` 64-bit BAR 未预映射导致的 `-ENOENT`。
- **与 `xhci_pci` 驱动的生命周期互斥协议**：
  - 探针由独立编译开关 `OS01_PCI_MSI_SELFTEST=1` 控制（默认关闭，零影响常规产品构建）；
  - 在 `device_boot_init()` 中于 **`pci_enumerate()` 之后、`pci_bind_all()` 之前**执行 `pci_msi_selftest_run()`，保证在 `xhci_pci_driver` 抢占设备前独占 `qemu-xhci`；
  - **测试流程**：
    1. 查找类码 `0x0c0330` 的 `qemu-xhci` 设备，映射 BAR0，置位 `PCI_COMMAND.MEMORY_SPACE | BUS_MASTER`（清除高 16 位）；执行一次 `Halt + HCRST` 确保干净初始态；
    2. 分配 1 页 DMA 内存构造最小 xHCI 运行结构（DCBAA、64 条目 Command Ring、1 段 ERST、64 条目 Event Ring），配置 `DCBAAP`、`CRCR`、`ERSTSZ=1`、`ERSTBA`、`ERDP`，置位 `IMAN.IE (1U << 1)`、`USBCMD.INTE (1U << 2)` 与 `USBCMD.RS (1U << 0)`；
    3. **阶段 1（MSI-X）**：`pci_alloc_irq_vectors(pdev, 1, 2, PCI_IRQ_FLAG_MSIX)` → `pci_irq_request(pdev, 0, xhci_selftest_isr, ...)` → 写 Command Ring `No-Op Command TRB` 并敲 Doorbell 0 → 等待有界超时内 `irq_count >= 1`（ISR 内清除 `USBSTS.EINT`、RW1C `IMAN.IP (1U << 0)` 并推进 `ERDP | XHCI_ERDP_EHB (1U << 3)`）→ 验证 `pci_irq_mask(pdev, 0)` 后再发 1 条 No-Op Command 期间 `irq_count` 不递增、`pci_irq_unmask(pdev, 0)` 后中断补发且 `irq_count` 递增 → `pci_free_irq_vectors(pdev)`；
    4. **阶段 2（MSI）**：复用同一已运行控制器，调用 `pci_alloc_irq_vectors(pdev, 1, 2, PCI_IRQ_FLAG_MSI)` → `pci_irq_request(pdev, 0, xhci_selftest_isr, ...)` → 发送 `No-Op Command TRB` 并敲 Doorbell 0 → 断言 `irq_count >= 1` → `pci_free_irq_vectors(pdev)`；
    5. **严格归还控制器**：清 `USBCMD.RS = 0` 与 `USBCMD.INTE = 0` → 轮询等待 `USBSTS.HCH == 1` → 置位 `USBCMD.HCRST = 1` → 轮询等待 `HCRST == 0 && CNR == 0` → 清 `PCI_COMMAND.BUS_MASTER` → 释放 DMA 页。确保后续 `pci_bind_all()` 中 `xhci_probe()` 不会触发 `DEVICE_UNSAFE`。
  - 串口输出结构化断言行：`[pci-msi-test] arch=<arch> msix=PASS(irq=<n>,count=<c>) mask=PASS msi=PASS(irq=<n>,count=<c>)`。

## 4. 错误处理、并发与安全性

- **严格使能/拆除次序**：遵循“先绑 handler + 屏障，再解除设备 Mask/Enable”和“先屏蔽设备并读回冲刷 posted write，再解绑 handler 与释放向量”原则；
- **禁止 INTx 与 MSI/MSI-X 并存**：启用任一消息中断前强制关闭另一种消息中断并置位 `PCI_COMMAND.INTX_DISABLE`（且写 `PCI_COMMAND` 时清零高 16 位）；
- **Capability 链与边界校验**：统一使用 `uint64_t visited[4]`（32 B）+ `steps <= 48` + 偏移对齐/上界检查；校验 `hw_max`、`(uint64_t)hw_max * 16ULL`、`tbl_off + tbl_bytes` 与 MSI `Mask Bits` 偏移不溢出；单设备封顶 `PCI_MSI_MAX_VECTORS_PER_DEV (32)`；
- **栈帧控制**：`struct pci_msi_vector` 数组堆分配，Capability `visited` 为 32 B，全链路满足 AArch64 512 B 栈帧审计；
- **锁顺序**：位图与槽位锁仅在分配/释放/注册时短持有（`spin_lock_irqsave`），绝不持锁调用 `kmalloc`、MMIO 映射或回调；中断派发先快照 `{handler, ctx}` 解锁后再调用。

## 5. 验证计划（仅宿主测试 + 双架构 QEMU，不含真机）

1. **宿主单元测试（`hosttests`）**：
   - 新增 `hosttests/cases/test_pci_msi_core.c`（注册至 `config/test-catalog.json` 与 `config/test-scenarios.json`），覆盖 Capability 解析、MSI-X 全表预屏蔽/多向量/回滚/读回冲刷、MSI 32/64-bit 地址宽度校验/`mmc > 5`/有无 PVM/2 的幂对齐、以及 `pci_interrupts_disable()` 联动清理；
   - 扩展 `hosttests/cases/test_irq_capacity.c`（共享位图零冲突、2 的幂对齐、`x86_msi_dispatch()` 在已分配但 `handler == NULL` 时仍执行 `lapic_eoi()`、与 `x86_fixed_msix` 共存）与 `hosttests/cases/test_aarch64_pcie_ecam.c`（GICv2m SPI 位图、与 `dev->nr_intids` 截断、静态 SPI 避让、`gic_spi_set_edge` 顺序）；
   - 执行：
     ```bash
     TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
     TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-static
     ```
2. **双架构编译回归（不含真机运行）**：
   - `x86_64-clang` 构建内核与 `disk.img`；
   - `aarch64-clang` 遍历 `qemu-virt`、`rpi5`、`dragon-q8b` 验证内核与 `BOOTAA64.EFI` 均编译通过（仅构建回归，不做真机测试）；
   - 回归既有 `test_e1000_instances`、`test_pci_backend_irq`、`test_aarch64_pcie_ecam` 与 `test-aarch64-pcie`。
3. **双架构 QEMU 真实中断 E2E 验证**：
   - 新增 `qemutests/pci_msi_e2e.py`（配套 Make 目标 `test-x86-pci-msi` 与 `test-aarch64-pci-msi`），分别驱动：
     - `qemu-system-x86_64 -M q35 -device qemu-xhci`（启用 `OS01_PCI_MSI_SELFTEST=1`）
     - `qemu-system-aarch64 -M virt,gic-version=2 -device qemu-xhci`（启用 `OS01_PCI_MSI_SELFTEST=1`）
   - 断言串口输出 `[pci-msi-test] ... msix=PASS(...) mask=PASS msi=PASS(...)`、随后 `xhci_probe()` 正常挂载无 `DEVICE_UNSAFE`、无 `unmapped vector` / spurious 报错。
