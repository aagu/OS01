# AArch64 PCIe 总线二期（Type 1 桥 INTx Swizzle、`dma-ranges` 翻译与跨架构 `virtio-pci`）设计方案

**状态**：已批准（R2，subagent 评审 APPROVE）
**日期**：2026-12-12
**适用架构与目标仓库**：AArch64 + 架构中立层（`https://github.com/aagu/OS01`，Craton / OS01 内核）
**关联文档**：[PCIe 一期设计方案](2026-11-27-aarch64-pcie-bus-design.md) · [`docs/arch.md`](../../arch.md#缺口-1pcie-总线二期与设备生态) · [`docs/roadmap.md`](../../roadmap.md#能力齐平对标-x86_64-的剩余缺口)

---

## 1. 目标、非目标与设计原则

### 1.1 二期闭环目标
对照 `docs/roadmap.md` 与 `docs/arch.md` 中「PCIe 总线二期」记录的三项剩余缺口，本方案一次性收敛并闭环以下三大支柱：

1. **支柱一：Type 1 PCI-to-PCI 桥（`pcie-root-port` / 多级桥）父子拓扑、INTx Swizzle 路由与跨架构 GSI 注册**
   - 在架构中立 `struct pci_device` 与 `kernel/bus/pci/core.c` 中建立完整的上游桥父子指针（`parent_bridge`、`header_type`、`secondary_bus`、`subordinate_bus`），同步挂接 UDM `dev.parent` 使 `/proc/devices` 正确反映 PCIe 桥层级；
   - 提供架构中立的 PCI 标准 INTx Swizzle 辅助 `pci_swizzle_intx_pin(pin, slot)`，并在 `kernel/arch/aarch64/bus/pci.c::aarch64_pci_route_gsi()` 中沿 `parent_bridge` 逐级向上 Swizzle 至 Root Bus 后再查 DTB `interrupt-map`；
   - 在 `pci_set_bus_master(pdev, true)` 中自动确保上游 Type 1 桥链的 Bus Master Enable（Command bit 2）处于开启状态（严格保留 16 位 Command 掩码，不误写 RW1C Status 高 16 位），防止桥后设备 DMA 被上游根端口静默丢弃；
   - 在 `kernel/include/arch/irq.h` 定义架构中立的 level-triggered GSI 注册/注销契约 `arch_irq_register_gsi()` / `arch_irq_unregister_gsi()`，并在 x86_64 与 AArch64 分别提供强实现，使跨架构 PCI 驱动可统一使用 `pci_route_gsi()` 的 INTx 回退路径。

2. **支柱二：DTB `dma-ranges` 解析与跨架构 PCI DMA 地址翻译**
   - 扩展 `kernel/arch/aarch64/platform/dtb_parse_pcie.c`（复用 `shared/include/arch/aarch64/fdt_address.h`）解析 PCI Host Bridge 节点及其祖先总线（如 RPi5 `/axi`）的 `dma-ranges` 属性，构建 `struct aarch64_pcie_dma_range` 窗口表存入静态 `.bss` 拓扑 `s_pcie_topology`；
   - 扩展 `struct pci_backend`（末尾追加零默认兼容字段 `translate_dma` 与 `translate_dma_to_cpu`）与架构中立接口 `pci_dma_translate()` / `pci_dma_to_phys()`：
     - 当 `backend->translate_dma == NULL`（如 `x86_64` 或既有 mock）或 AArch64 根桥未声明非空 `dma-ranges`（如 QEMU `virt`）时保持 1:1 恒等映射；
     - 当根桥声明了非空 `dma-ranges`（如 RPi5 `PCI 0x10_00000000 <-> CPU 0x0`）时严格按窗口翻译，越界返回 `-ERANGE`（fail-closed，绝不静默回退恒等地址）。

3. **支柱三：架构中立 Modern VirtIO 1.0+ PCI 传输层与跨架构 `virtio-net-pci` 驱动**
   - 在 `kernel/bus/virtio/` 新增纯 MMIO、零架构 `#ifdef` 的 Modern VirtIO 1.0+ PCI 传输库（`virtio_pci.c` + `kernel/include/bus/virtio/virtio_pci.h`），支持 PCI Capability `0x09` 解析（`COMMON_CFG` / `NOTIFY_CFG` / `ISR_CFG` / `DEVICE_CFG`）、64 位特性协商（强制 `VIRTIO_F_VERSION_1`）、队列 DMA 地址翻译及 doorbell 通知；
   - 在 `kernel/include/driver/virtio_net_core.h` / `kernel/driver/virtio_net_core.c` 的 `struct virtio_net_transport_ops` 中增加可选 `dma_map` 回调（零默认保持既有 `virtio-net` 与 `virtio-net-mmio` 行为不变）；
   - 新增架构中立驱动 `kernel/driver/virtio_net_pci.c`，匹配 Modern VirtIO-net PCI 设备（`0x1af4:0x1041`，与 x86_64 既有 Legacy `0x1af4:0x1000` 驱动零冲突），复用 `virtio_net_core`，优先使用跨架构 `pci_alloc_irq_vectors()`（`PCI_IRQ_FLAG_MSIX`），次选 `pci_route_gsi()` + `arch_irq_register_gsi()`（INTx，覆盖桥后 Swizzle 路径），末选轮询回退；
   - 扩展 AArch64 Stage-3 `aarch64_pcie_prepare()`：新增迭代式有界 Type 1 桥遍历 `pcie_prepare_virtio_pci_bars()`，在 VMM Gate 关闸前为 Root Bus 与桥后 VirtIO 1.0+ PCI 设备预映射其 VirtIO Capability 与 MSI-X Table 引用的 MMIO64 BAR（如 BAR4），补齐 QEMU `virt` 上现代 VirtIO-PCI 设备的 MMIO64 访问通路。

### 1.2 明确非目标
- **不替换 x86_64 既有 Legacy `virtio-net`（`0x1af4:0x1000`）**：x86_64 既有 I/O 端口驱动及其宿主/QEMU 套件保持 100% 原样；Modern `virtio-net-pci`（`0x1af4:0x1041`）在双架构共同编译并独立匹配。
- **不实现 ACPI `_CRS` 窗口解析或内核态 BAR 动态重分配**：沿用固件/EDK2 已编程的 BAR 与桥窗口；Dragon Q8B ACPI `MCFG` 路径保持既有兼容。
- **不实现 SMMU / IOMMU 页表管理与非一致性 DMA 缓存维护**：`dma-ranges` 仅处理总线固定静态偏移与范围校验；QEMU `virt` 与 x86_64 为 DMA 缓存一致平台，针对非一致真机硬件的 `<arch/cache.h>` clean/invalidate 维护留待后续真机阶段按设备 `dma-coherent` 属性接入。
- **不在此期接入 `virtio-blk-pci` / `virtio-rng-pci` 协议驱动**：`virtio_pci.c` 提供可复用传输层，二期以 `virtio-net-pci` 作为跨架构端到端样板驱动验收（同时 `virtio-rng-pci` 挂在 `pcie-root-port` 下验证桥后枚举与 INTx Swizzle）。
- **无物理 RPi5 / Q8B 真机硬件时不做真机声称**：RPi5 `dma-ranges` 实机验证在验收矩阵中明确标注“宿主单测 + 合成 DTB 验证通过，真机待测”。

---

## 2. 仓库基线核实与硬性架构约束

### 2.1 现有实现关键事实（源码核实）
1. **PCI 核心、IRQ 与 UDM 边界**：
   - `kernel/bus/pci/core.c:419-468` 已支持 Type 1 桥 `secondary..subordinate` 递归扫描，但 `scan_bus()` 未传递父桥指针，`struct pci_device`（`kernel/include/bus/pci/pci.h:64-81`）无 `parent_bridge`、`header_type`、`secondary_bus`、`subordinate_bus` 字段。
   - `kernel/bus/pci/bus.c:88-110` 的 `pci_bus_register_discovered_devices()` 按 `s_pci_devices_head` 顺序（按 `(domain, bus, slot, fn)` 升序，因此上游桥必先于下游设备）调用 `device_register(&pdev->dev)`。
   - `kernel/device/core.c:381-398` 的 `device_unregister()` 依赖 `dev->parent` 完成父子链表解绑与引用计数释放，因此测试清理必须先 `device_unregister()` 全部节点，再逐个 `kfree()`，绝不可在注销前清空 `dev->parent`。
   - `kernel/arch/aarch64/bus/pci.c:266-306` 的 `aarch64_pci_route_gsi()` 直接拿 `pdev->bus/slot/fn` 拼 `phys_hi` 查 `r->int_map`，在设备位于 `pcie-root-port` 后方（`bus > r->bus_start`）时必然查不到 Root Bus 映射表而返回 `-ENOENT`。
   - `kernel/intr/irq.c:187-300` 的 `register_irq()`/`unregister_irq()` 仅在 x86_64 编译（`kernel/Makefile:282`），返回 `1` 成功 / `0` 失败；AArch64 在 `kernel/arch/aarch64/intr/gic.c` 中通过 `gic_register_handler()` / `gic_spi_set_edge()` / `gic_irq_configure_cpu()` / `gic_unregister_handler()` 管理 SPI。因此需要架构中立的 `arch_irq_register_gsi()` / `arch_irq_unregister_gsi()` 契约。
   - `kernel/arch/aarch64/bus/pci.c:1154-1170` 在 Stage 3 仅预映射 `<= 1 GiB` 的 `MMIO32` 窗口以及 Root Bus 上的 xHCI/Bochs/TC956x BAR；对于 QEMU `virt` 上位于 `0x80_0000_0000+`（512 GiB `MMIO64` 窗）的 Modern VirtIO-PCI BAR4，尚未预映射。
2. **DTB 解析与栈帧约束**：
   - `kernel/arch/aarch64/platform/dtb_parse_pcie.c:16-55` 的 `pcie_fdt_node` 与 `pcie_bus_frame` 尚未记录 `dma-ranges`，且 `aarch64_dtb_parse_pcie()` 当前将 `stack[8]` 与 `current` 放在局部变量上。
   - `qemutests/stack_frame_audit.py:32-37` 强制限制 `dtb_init <= 512 B`，且 AArch64 编译启用 `-Wframe-larger-than=512`。因此 `struct aarch64_pcie_root_desc` 绝不能出现在任何栈变量上，`dtb_parse_pcie.c` 的解析临时状态应迁移至文件作用域 `static` `.bss` scratch（与 `dtb_parse.c:70-71` 保持一致），Stage-3 BAR 扫描采用迭代队列而非递归栈帧。
3. **中立层审计与链接闭合约束**：
   - `qemutests/driver_model_boundary_audit.py:107-254` 严禁在 `kernel/bus/`、`kernel/driver/`、`kernel/include/bus/`、`kernel/include/driver/` 出现 `__x86_64__`、`__aarch64__`、`#include <arch/x86_64/*>`、`#include <arch/aarch64/*>` 或端口 I/O 宏。
   - `qemutests/header_object_audit.py` 要求 `kernel/include/` 下所有头文件可独立 freestanding 编译且 `DBCRT == 0`。
   - `kernel/Makefile` 通过 `NEUTRAL_KERNEL_C_SOURCES`（行 219 附近，`bus/virtio/core.c`）组织中立总线代码，并通过 `ifneq ($(ARCH_ENABLE_LWIP),0)`（行 231 附近，`driver/virtio_net_core.c`）条件编译中立网络驱动。
   - `hosttests/mk/fs.mk` 中 `test_pci_devfs.elf` 编译 `kernel/bus/pci/core.c` 但不链接 `platform.c`；`struct pci_backend` 新增成员必须满足零默认兼容。
4. **VirtIO-Net 核心与 MSI-X 现状**：
   - `DUP-5`（2026-12-12）已将 VirtIO-net 协议层收敛为架构中立 `kernel/include/driver/virtio_net_core.h` 与 `kernel/driver/virtio_net_core.c`。
   - 跨架构 PCI MSI / MSI-X 核心（`kernel/include/bus/pci/msi.h`、`kernel/bus/pci/msi.c`）已就位，标志宏为 `PCI_IRQ_FLAG_MSI` / `PCI_IRQ_FLAG_MSIX` / `PCI_IRQ_FLAG_INTX`。

---

## 3. 支柱一：Type 1 桥父子拓扑、INTx Swizzle 路由与跨架构 GSI 注册

### 3.1 `struct pci_device` 扩展（`kernel/include/bus/pci/pci.h`）
在 `struct pci_device` 中新增以下只读拓扑字段（均为零默认，不影响既有初始化）：

```c
struct pci_device {
    /* ... 既有字段保持不变 ... */
    struct pci_device *parent_bridge; /* 上游 Type 1 桥；位于 Root Bus 时为 NULL */
    uint8_t header_type;              /* Header Type 低 7 位（0=Type 0, 1=Type 1） */
    uint8_t secondary_bus;            /* 仅 Type 1 桥有效 */
    uint8_t subordinate_bus;          /* 仅 Type 1 桥有效 */
    /* ... */
};
```

同时导出标准 Swizzle 与桥辅助声明：
```c
#define PCI_MAX_BRIDGE_DEPTH 32U

/* PCI-to-PCI Bridge Arch Spec Table 9-1:
 * pin in 1..4 (INTA..INTD), slot in 0..31 -> swizzled pin in 1..4;
 * invalid pin (0 or >4) returns 0. */
uint8_t pci_swizzle_intx_pin(uint8_t pin, uint8_t slot);
```

### 3.2 `kernel/bus/pci/core.c` 递归扫描、BME 联动与测试清理
1. 将内部函数签名更新为：
   - `static int scan_bus(const struct pci_backend *backend, uint16_t domain, uint8_t bus, struct pci_device *parent_bridge);`
   - `static int pci_scan_function(const struct pci_backend *backend, uint16_t domain, uint8_t bus, uint8_t slot, uint8_t fn, struct pci_device *parent_bridge, bool *out_present);`
2. 根总线调用 `scan_bus(backend, domain, bus, NULL)`。
3. 每个成功创建的 `pdev`（含 `DEV_FAILED` 错误记录）均设置：
   - `pdev->parent_bridge = parent_bridge;`
   - `pdev->dev.parent = parent_bridge ? &parent_bridge->dev : NULL;`
   - `pdev->header_type = hdr_layout;`
4. 对于合法 Type 1 桥（`hdr_layout == 1 && !bad_bridge`）：
   - 记录 `pdev->secondary_bus = secondary; pdev->subordinate_bus = subordinate;`
   - 在 `for (uint16_t b = secondary; b <= subordinate; b++)` 循环中调用 `scan_bus(backend, domain, (uint8_t)b, pdev)`：
     - 先扫 `b = secondary` 时，若发现下游子桥（如 `01:00.0`, `sec=2, sub=2`），子桥立即将 `bus 2` 标为 visited 并以 `parent_bridge = 01:00.0` 扫描 `bus 2`；
     - 回到外层循环 `b = 2` 时，因 `bus_is_visited(domain, 2)` 为真而跳过，不会覆盖子桥的 `parent_bridge`；
     - 若存在孤立总线，外层循环兜底以 `parent_bridge = pdev` 扫描，完全保留既有容错行为。
5. **上游桥 Bus Master Enable 联动（`pci_set_bus_master`）**：
   - Offset `0x04` 为 32 位组合寄存器：低 16 位为 Command，高 16 位为 RW1C Status。写回时**必须屏蔽高 16 位**（仅操作 `cmd = reg & 0xFFFFU`，写回 `cmd | (1U << 2)` 或 `cmd & ~(1U << 2)`，与 `msi.c:66-69`、`bar.c:122-125` 一致），绝不可把原 Status 置位位写 1 清除。
   - 当 `enable == true` 时，在置位 `pdev` 自身 Command bit 2 之前，沿 `anc = pdev->parent_bridge` 向上遍历：
     - 步数计数 `steps` 超过 `PCI_MAX_BRIDGE_DEPTH` 时立即中止并返回 `-ELOOP`（不置位子设备 BME）；
     - 任一祖先桥 `pci_config_read32(..., 0x04, &anc_reg)` 或 `pci_config_write32(..., 0x04, (anc_reg & 0xFFFFU) | (1U << 2))` 失败时，立即中止并返回对应错误码（不置位子设备 BME）；
     - 若祖先桥 `(anc_reg & (1U << 2)) != 0` 则跳过写操作，减少冗余配置写；
   - 当 `enable == false` 时，**仅清除 `pdev` 自身** Command bit 2（`(reg & 0xFFFFU) & ~(1U << 2)`），绝不关闭上游桥（因为同桥下可能挂载其他活跃设备）。
6. **`pci_core_reset_for_test()` 两阶段安全清理**：
   - **Pass 1**：遍历 `s_pci_devices_head`，对每个节点调用 `device_unregister(&p->dev)`（保留 `dev.parent` 完整，使 `kernel/device/core.c:381-398` 正常完成父子链表解绑与引用释放）；
   - **Pass 2**：再次遍历 `s_pci_devices_head`，逐个 `kfree(p)` 并清空 `s_pci_devices_head = NULL`、`s_pci_device_count = 0`。

### 3.3 `aarch64_pci_route_gsi()` 逐级 Swizzle 与 `interrupt-map` 查找
在 `kernel/arch/aarch64/bus/pci.c` 中升级 `aarch64_pci_route_gsi(const struct pci_device *pdev, uint32_t *out)`：

```text
输入: pdev (domain, bus, slot, fn, parent_bridge)
1. 校验 pdev != NULL && out != NULL；查找 ready root r（无则 -ENODEV）；
   若 !r->has_int_map || r->int_map_count == 0 -> 返回 -ENOTSUP。
2. 读 pdev 配置空间 0x3C，取 int_pin = (reg >> 8) & 0xFF；
   若 int_pin == 0 || int_pin > 4 -> 返回 -ENOTSUP。
3. 沿桥链向上 Swizzle：
   cur = pdev;
   pin = int_pin;
   steps = 0;
   while (cur->bus != r->bus_start) {
       if (!cur->parent_bridge) {
           break; /* 无父桥（如非标准 DTB 直接映射非零总线或合成孤立设备），尝试直接查表 */
       }
       if (++steps > PCI_MAX_BRIDGE_DEPTH) {
           return -ELOOP;
       }
       pin = pci_swizzle_intx_pin(pin, cur->slot);
       if (pin == 0U) {
           return -EINVAL;
       }
       cur = cur->parent_bridge;
   }
4. 以最终 (cur->bus, cur->slot, cur->fn, pin) 构造：
   phys_hi = (cur->bus << 16) | (cur->slot << 11) | (cur->fn << 8);
   masked_hi  = phys_hi & r->int_map_mask[0];
   masked_pin = (uint32_t)pin & r->int_map_mask[3];
5. 遍历 r->int_map[0..r->int_map_count-1]，命中则 *out = e->gic_intid 返回 0，否则返回 -ENOENT。
```

**边界与正确性核验**：
- **Root Bus 直连设备**（`pdev->bus == r->bus_start`）：循环 0 次，行为与一期逐字节一致（`00:01.0` INTA# 仍为 QEMU `virt` SPI 4 = INTID 36）。
- **单级 `pcie-root-port`**（如 `00:02.0` 下的 `01:00.0` INTA#）：跨越 `00:02.0` 后 `pin = ((1 - 1 + 0) % 4) + 1 = 1`，`cur = 00:02.0`，以 `(bus=0, slot=2, fn=0, pin=1)` 查 QEMU `virt` `interrupt-map` → 命中 SPI 5 → INTID `37`。
- **多级桥链**（如 `00:03.0` → `01:02.0` → `02:01.0` INTA#）：跨 `01:02.0` 得 `pin = 2`（INTB#），跨 `00:03.0` 得 `pin = 4`（INTD#），以 `(bus=0, slot=3, fn=0, pin=4)` 查 `interrupt-map`。
- **x86_64 侧**：`x86_pci_route_gsi` 保持不变，现有 `test_pci_backend_irq` 零回归。

### 3.4 架构中立 GSI 注册/注销契约（`kernel/include/arch/irq.h`）
为让架构中立 PCI 驱动（如 `virtio_net_pci.c`）在 MSI-X 不可用时无缝回退到 `pci_route_gsi()` 提供的 INTx，在 `kernel/include/arch/irq.h` 新增统一接口：

```c
/* 与 pci_irq_handler_fn 同形，便于 PCI 驱动复用同一 ISR */
typedef void (*arch_gsi_handler_fn)(uint32_t gsi, void *ctx, pt_regs_t *regs);

/* 注册/注销 level-triggered GSI（如 PCI INTx）中断处理函数。
 * 成功返回 0；失败返回负 errno（-EINVAL / -EBUSY / -ENOSPC / -ENOTSUP / -EIO）。 */
int arch_irq_register_gsi(uint32_t gsi, arch_gsi_handler_fn handler,
                          void *ctx, const char *name);
int arch_irq_unregister_gsi(uint32_t gsi);
```

各平台实现契约：
1. **弱默认桩**（`kernel/intr/arch_irq_hooks.c`）：`__attribute__((weak))` 返回 `-ENOTSUP`，保证仅链接部分子系统的测试不产生未定义符号。
2. **x86_64 强实现**（`kernel/arch/x86_64/intr/irq_hooks.c`）：
   - 维护固定静态槽表（容量 32，存放 `in_use / gsi / handler / ctx`）与静态 trampoline `x86_gsi_trampoline(uint64_t nr, uint64_t parameter, pt_regs_t *regs)`，在关中断临界区内分配槽位（若该 `gsi` 已注册返回 `-EBUSY`）；
   - 调用既有 `register_irq(gsi, NULL, x86_gsi_trampoline, (uint64_t)(uintptr_t)slot, IRQF_TRIGGER_LEVEL, name)`：若返回 `0`（失败），回滚释放槽位并返回 `-EIO`；成功返回 `0`；
   - `arch_irq_unregister_gsi(gsi)`：查找匹配槽位（未找到返回 `-ENOENT`），先调用 `unregister_irq(gsi)` 再清槽位并返回 `0`。
3. **AArch64 强实现**（`kernel/arch/aarch64/intr/gic.c`）：
   - 维护同类 32 槽静态表与 trampoline `aarch64_gsi_trampoline(uint32_t intid, uint64_t param, pt_regs_t *regs)`；
   - 校验 `gic_dev_current()` 已初始化且 `gsi` 属于有效 SPI（`GIC_INTID_SPI_FIRST .. GIC_INTID_SPI_LAST`）；
   - 调用 `gic_register_handler(gsi, aarch64_gsi_trampoline, (uint64_t)(uintptr_t)slot, name)`（失败映射为 `-EBUSY` / `-EINVAL`）；
   - 调用 `gic_spi_set_edge(gic_dev_current(), gsi, false)`（显式配置为 PCI INTx 所需的 level-triggered）与 `gic_irq_configure_cpu(gsi, true, 0x00, 0u)`（兼容 GICv2 与 GICv3，路由至 BSP）；任一步失败均回滚 `gic_unregister_handler(gsi)` 并释放槽位；
   - `arch_irq_unregister_gsi(gsi)`：查找槽位，调用 `gic_irq_configure_cpu(gsi, false, 0x00, 0u)` 与 `gic_unregister_handler(gsi)`，清槽位返回 `0`。

---

## 4. 支柱二：DTB `dma-ranges` 解析与跨架构 PCI DMA 地址翻译

### 4.1 数据结构与栈帧控制（`<arch/aarch64/pcie.h>`）
在 `kernel/include/arch/aarch64/pcie.h` 中新增：

```c
#define AARCH64_PCIE_MAX_DMA_RANGES 8U

struct aarch64_pcie_dma_range {
    uint64_t pci_base;   /* PCIe 总线侧 DMA 地址基址 */
    uint64_t cpu_base;   /* 经祖先 dma-ranges 翻译后的 CPU 物理地址基址 */
    uint64_t size;       /* 窗口字节长度 (> 0) */
};
```

在 `struct aarch64_pcie_root_desc` 末尾追加：
```c
    bool has_dma_ranges;
    uint8_t dma_range_count;
    struct aarch64_pcie_dma_range dma_ranges[AARCH64_PCIE_MAX_DMA_RANGES];
```

**栈帧预算控制（硬约束：`dtb_init <= 512 B` 且单函数 `< 512 B`）**：
- `s_pcie_topology` 位于 `dtb.c` 静态 `.bss`，`aarch64_pcie_prepare()` 中的 `ready` 由 `kmalloc()` 分配，扩大 `struct aarch64_pcie_root_desc` 对 `dtb_init()` 与 `aarch64_pcie_prepare()` 栈帧增量为 **0 B**。
- 在 `kernel/arch/aarch64/platform/dtb_parse_pcie.c` 中，将 `aarch64_dtb_parse_pcie()` 内原先位于栈上的 `stack[8]` 与 `current` 迁移至文件作用域 `static` `.bss` scratch（`s_pcie_parse_stack[PCIE_FDT_MAX_DEPTH]` 与 `s_pcie_parse_node`，与 `dtb_parse.c:70-71` 完全一致，DTB 解析仅在 BSP 早期单线程执行），并将 `dma-ranges` 解码抽离为 `static __attribute__((noinline)) bool pcie_decode_dma_ranges(...)`。

### 4.2 DTB `dma-ranges` 解析契约（`dtb_parse_pcie.c`）
复用 `shared/include/arch/aarch64/fdt_address.h` 中的 `aarch64_fdt_decode_cells()` 与 `aarch64_fdt_translate_reg_step()`：

1. **属性采集**：在 `pcie_prop_record()` 中记录 `"dma-ranges"` 至 `n->dma_ranges`；并在下潜子节点前将父节点的 `dma_ranges_off` / `dma_ranges_len` / `has_dma_ranges` 压入 `s_pcie_parse_stack[depth - 1U]`。
2. **祖先总线 `dma-ranges` 向上翻译（`pcie_dma_to_cpu_pa`）**：
   - 与 outbound `ranges`（`pcie_to_cpu_pa`）严格分离：inbound DMA 沿 `d = depth - 1U .. 2U` 查询每层祖先总线的 `dma-ranges`（而非 `ranges`）。
   - 按 Devicetree Spec §2.3.9：若某层祖先总线未定义 `dma-ranges`（`!bus->has_dma_ranges`）或定义了空属性（`bus->dma_ranges_len == 0`），则该层为 1:1 恒等传递；若定义了非空 `dma-ranges`，则调用 `aarch64_fdt_translate_reg_step()` 完成 `(parent_addr, size) -> cpu_addr` 翻译，失败则返回 `false`。
3. **PCI Host Bridge 节点 `dma-ranges` 解码（`pcie_decode_dma_ranges`）**：
   - 无 `dma-ranges` 或 `dma_ranges.len == 0`：`desc->has_dma_ranges = false; desc->dma_range_count = 0; return true;`（恒等映射，对应 QEMU `virt`）。
   - 非空 `dma-ranges`：
     - 强制校验本节点 `#address-cells == 3` 且 `#size-cells == 2`（否则 `log_warn` 并返回 `false` 跳过该坏 root，fail-closed）；
     - 元组步长 `tuple_bytes = (3U + pac + 2U) * 4U`，要求 `dma_ranges.len % tuple_bytes == 0U`；
     - 逐条解码：
       - `phys_hi = pcie_be32(e)`，`space_code = (phys_hi >> 24) & 0x03U`：仅接受内存空间 `space_code == 2U`（32-bit MEM）或 `3U`（64-bit MEM）；忽略 `0`（Config）与 `1`（I/O）；
       - `pci_base = aarch64_fdt_decode_cells(e + 4U, 2U)`；
       - `cpu_base = aarch64_fdt_decode_cells(e + 12U, pac)`；
       - `dsize = aarch64_fdt_decode_cells(e + 12U + pac * 4U, 2U)`；
       - `dsize == 0ULL` 跳过；
       - 溢出校验：`pci_base <= UINT64_MAX - dsize` 且 `cpu_base <= UINT64_MAX - dsize`；
       - 祖先翻译：`pcie_dma_to_cpu_pa(b, stack, depth, dsize, &cpu_base)` 且翻译后 `cpu_base <= UINT64_MAX - dsize`；
       - 容量校验：`desc->dma_range_count < AARCH64_PCIE_MAX_DMA_RANGES`（超限则 `log_warn` 并返回 `false` 拒绝该 root，避免静默丢弃窗口造成错误 DMA）；
       - 写入 `desc->dma_ranges[desc->dma_range_count++]`。
     - 若解码完非空 `dma-ranges` 后有效内存窗口数为 0（例如全为 `size == 0` 或仅含非法 I/O 项），记录 `log_warn` 并返回 `false`（fail-closed，防止错误回退为恒等映射）；否则置 `desc->has_dma_ranges = true; return true;`。

### 4.3 跨架构 PCI Backend 与 Core DMA 翻译接口
1. **`kernel/include/arch/pci.h`**（在 `struct pci_backend` 末尾追加两个零默认回调）：
   ```c
   int (*translate_dma)(uint16_t domain, uint64_t cpu_phys, uint64_t size,
                        uint64_t *out_dma_addr);
   int (*translate_dma_to_cpu)(uint16_t domain, uint64_t dma_addr, uint64_t size,
                               uint64_t *out_cpu_phys);
   ```
2. **`kernel/include/bus/pci/pci.h` 与 `kernel/bus/pci/core.c`**：
   ```c
   int pci_dma_translate(const struct pci_device *pdev, uint64_t cpu_phys,
                         uint64_t size, uint64_t *out_dma_addr);
   int pci_dma_to_phys(const struct pci_device *pdev, uint64_t dma_addr,
                       uint64_t size, uint64_t *out_cpu_phys);
   ```
   语义契约：
   - 参数校验：`!pdev || !out || size == 0ULL` → `-EINVAL`；`addr > UINT64_MAX - size` → `-EOVERFLOW`；
   - 后端查询：`!backend` → `BUS_UNAVAILABLE`（`-ENODEV`）；
   - 零默认恒等：若 `backend->translate_dma == NULL`（x86_64 与既有 mock），直接 `*out_dma_addr = cpu_phys; return 0;`（`pci_dma_to_phys` 同理）；
   - 否则转发 `backend->translate_dma(pdev->domain, cpu_phys, size, out_dma_addr)`。
3. **`kernel/arch/aarch64/bus/pci.c`**：
   - 实现 `aarch64_pci_translate_dma()` 与 `aarch64_pci_translate_dma_to_cpu()` 并挂入 `s_aarch64_pci_backend`：
     - 查找 `r = find_ready_root(domain)`（无则 `-ENODEV`）；
     - `size == 0ULL` → `-EINVAL`；`addr > UINT64_MAX - size` → `-EOVERFLOW`；
     - 若 `!r->has_dma_ranges`：恒等映射 `*out = addr; return 0;`；
     - 若 `r->has_dma_ranges`：遍历 `r->dma_ranges[0..r->dma_range_count-1]`：
       - 正向（CPU → PCI）：用 `pcie_range_contains(dr->cpu_base, dr->size, cpu_phys, size, &off)`，命中后校验 `dr->pci_base <= UINT64_MAX - off` 且 `size <= UINT64_MAX - (dr->pci_base + off)`（溢出返回 `-EOVERFLOW`），输出 `dr->pci_base + off`；
       - 反向（PCI → CPU）：用 `pcie_range_contains(dr->pci_base, dr->size, dma_addr, size, &off)`，命中后校验 `dr->cpu_base <= UINT64_MAX - off` 且 `size <= UINT64_MAX - (dr->cpu_base + off)`（溢出返回 `-EOVERFLOW`），输出 `dr->cpu_base + off`；
       - 均未命中返回 `-ERANGE`（fail-closed）。

---

## 5. 支柱三：Modern VirtIO 1.0+ PCI 传输层与跨架构 `virtio-net-pci` 驱动

### 5.1 AArch64 Stage-3 桥后与 VirtIO-PCI MMIO64 BAR 预映射
在 QEMU `virt` 上，Modern VirtIO-PCI 设备（`-device virtio-net-pci,disable-legacy=on` 或挂在 `-device pcie-root-port` 下的 `virtio-net-pci`）的 BAR4（16 KiB，64-bit prefetchable）以及可能的 MSI-X Table BAR 会被 EDK2 分配在 `MMIO64` 窗（`0x80_0000_0000+`）。因为整个 512 GiB `MMIO64` 窗不可全量预映射，而 Stage 4 之后 `vmm_gate` 关闸禁止运行期建表，必须在 Stage 3 `aarch64_pcie_prepare()` 中对 VirtIO-PCI 所需 BAR 做按需预映射：

1. 在 `kernel/arch/aarch64/bus/pci.c` 新增静态表：
   - `#define AARCH64_PCIE_MAX_VIRTIO_BARS 16U`
   - `#define AARCH64_VIRTIO_BAR_MAX_MAP (16ULL * 1024ULL * 1024ULL)`
   - `static struct aarch64_pci_bar_window s_virtio_pci_bar_windows[AARCH64_PCIE_MAX_VIRTIO_BARS];`
   - `static uint32_t s_virtio_pci_bar_count = 0U;`
2. **迭代式有界 Stage-3 遍历器**（严禁递归，确保单函数栈帧 `< 512 B`）：
   - `static __attribute__((noinline)) int pcie_prepare_virtio_pci_bars(const struct aarch64_pcie_ready_root *ready, struct aarch64_pcie_mmio_ctx *mmio_ctx)`：
     - 使用小型栈队列 `uint8_t bus_queue[32]` + 32 字节位图 `uint8_t visited[32]` 从 `ready->bus_start` 启动 BFS 迭代扫描；
     - 扫描当前 `bus` 的 `slot 0..31`、`fn 0..7`（先读 `fn 0` 的 `0x00` 与 `0x0C`，若 `fn 0` 不存在则跳过该 slot；仅当 `fn 0` 为多功能设备时再扫 `fn 1..7`，尊重 `s_pci_allowlist_active`）；
     - 若为 Type 1 桥（`hdr_layout == 1`）：读取 `0x18` 的 `secondary`/`subordinate`，校验 `secondary > bus && secondary >= ready->bus_start && subordinate <= ready->bus_end` 后，将 `[secondary, subordinate]` 中未访问的总线压入 `bus_queue`；
     - 若为 Type 0 且 `vendor == 0x1af4U` 且 `(device >= 0x1040U && device <= 0x107FU)`：调用独立 `static __attribute__((noinline)) int pcie_prepare_virtio_pci_dev(...)`。
   - `pcie_prepare_virtio_pci_dev()` 流程（严格遵循 `pcie_prepare_bochs_bar0()` 顺序与契约）：
     - 若 `!can_size_bar()`（即 `s_pci_allowlist_active` 为真或 `!dtb_is_qemu_virt()`），直接返回 `0`（Stage-3 BAR 尺寸探测仅面向 QEMU `virt` 非 allowlist 场景；allowlist 模式下沿用 `boot_pci_bars_info` 与已预映射 MMIO32 窗）；
     - 确认 Status bit 4（Capabilities List）置位后，从 `0x34` 遍历 PCI Capability 链表（最多 48 步 + `uint64_t cap_visited[4]` 32 字节位图防环，与 `msi.c:95` 一致）：
       - 对 `cap_id == 0x09` 且 `cfg_type` 为 `1..4`（`COMMON`/`NOTIFY`/`ISR`/`DEVICE`），将 `bar < 6` 置入 `bar_mask`；
       - 对 `cap_id == 0x11`（MSI-X Capability），读取 `cap_ptr + 0x04` 的 `bir = table_offset & 0x07U`，若 `bir < 6` 同样置入 `bar_mask`（确保位于 MMIO64 的 MSI-X Table BAR 在关闸前预映射）；
     - 对 `bar_mask` 中的每个 BAR：
       1. 读取 `0x10 + bar * 4`（跳过 I/O BAR 或 `pci_addr == 0`；64-bit BAR 需 `bar < 5` 并组合高 32 位）；
       2. **先探测尺寸**：调用 `pci_probe_bar_size()` 获取 `bar_size`（若返回 `DEVICE_UNSAFE` 直接向上传播；若 `bar_size == 0` 或 `bar_size > AARCH64_VIRTIO_BAR_MAX_MAP` 则跳过）；
       3. **再翻译地址**：调用 `aarch64_pci_translate_resource(ready, res_type, pci_addr, bar_size, &cpu_pa)`（含 `< 4 GiB` MMIO64→MMIO32 回退）；
       4. **已映射 MMIO32 去重**：若 `[cpu_pa, cpu_pa + bar_size)` 已完全落在 `ready->ranges[]` 中某条 `rng->mapped == true` 的 MMIO32 窗口内，跳过重复建表；
       5. **按需预映射并登记**：调用 `pcie_map_device_window_2m(ready->domain, "VirtIO-BAR", cpu_pa, bar_size, mmio_ctx)` 并在 `#ifdef AARCH64_PCIE_HOST_TEST` 模式下调用 `msync()`（与 `pci.c:523-528, 630-635` 一致），将窗口登记入 `s_virtio_pci_bar_windows[]`。
3. **Stage-3 `DEVICE_UNSAFE` 回滚**：在 `aarch64_pcie_prepare()` 中调用 `pcie_prepare_virtio_pci_bars(ready, &mmio_ctx)`（放在 `MMIO32` 窗口映射循环之后）；若返回 `DEVICE_UNSAFE`，按 `pci.c:1145-1149` 模式执行 `s_ready_root_count--; kfree(ready); return DEVICE_UNSAFE;`。
4. **Stage-5 查表分离**：
   - `aarch64_pci_map_mmio(domain, cpu_phys, length, out_va)`：无 BDF/bar_idx 上下文，按现有 `s_xhci_bar_windows` / `s_bochs_bar_windows` 模式遍历 `s_virtio_pci_bar_windows[]`，以 `win->valid && win->domain == domain && pcie_range_contains(win->cpu_pa, win->map_size, cpu_phys, length, NULL)` 命中返回；
   - `aarch64_pci_prepared_bar_size(...)`：遍历 `s_virtio_pci_bar_windows[]` 并调用 `pci_bar_window_match()` 返回预探测的 `bar_size`。

### 5.2 Modern VirtIO 1.0+ PCI 传输层（`kernel/include/bus/virtio/virtio_pci.h` + `kernel/bus/virtio/virtio_pci.c`）
完全架构中立、零 `#ifdef __x86_64__` / `#ifdef __aarch64__`、零端口 I/O、纯 MMIO + `pci_iomap_range()` + `pci_dma_translate()`：

1. **常量与寄存器偏移**（符合 VirtIO 1.2 Spec §4.1.4）：
   - `VIRTIO_PCI_VENDOR_ID = 0x1AF4U`
   - `VIRTIO_PCI_DEVICE_MODERN_BASE = 0x1040U`（`virtio-net` = `0x1041U`，`virtio-blk` = `0x1042U`，`virtio-rng` = `0x1044U`）
   - `VIRTIO_PCI_CAP_COMMON_CFG = 1`, `NOTIFY_CFG = 2`, `ISR_CFG = 3`, `DEVICE_CFG = 4`
   - `VIRTIO_MSI_NO_VECTOR = 0xFFFFU`
   - `VIRTIO_F_VERSION_1 = (1ULL << 32)`
   - Common Config 偏移（`0x00..0x38`）：`device_feature_select (0x00)`, `device_feature (0x04)`, `driver_feature_select (0x08)`, `driver_feature (0x0C)`, `config_msix_vector (0x10)`, `num_queues (0x12)`, `device_status (0x14)`, `config_generation (0x15)`, `queue_select (0x16)`, `queue_size (0x18)`, `queue_msix_vector (0x1A)`, `queue_enable (0x1C)`, `queue_notify_off (0x1E)`, `queue_desc (0x20)`, `queue_driver (0x28)`, `queue_device (0x30)`。
2. **数据结构**：
   ```c
   struct virtio_pci_cap_region {
       bool     present;
       uint8_t  bar;
       uint32_t offset;
       uint32_t length;
       void    *va;
   };

   struct virtio_pci_modern {
       struct pci_device           *pdev;
       struct virtio_pci_cap_region common;
       struct virtio_pci_cap_region notify;
       struct virtio_pci_cap_region isr;
       struct virtio_pci_cap_region device;
       uint32_t                     notify_off_multiplier;
   };
   ```
3. **核心 API**：
   - `int virtio_pci_modern_init(struct virtio_pci_modern *vp, struct pci_device *pdev)`：
     - 扫描 PCI Capability 链表（`cap_id == 0x09`，最多 48 步 + `uint64_t cap_visited[4]` 32 字节位图防环），读取 4 个 DWORD（`cap_len >= 16`，`NOTIFY_CFG` 需 `cap_len >= 20` 读取 `notify_off_multiplier`）；
     - 强制要求 `common`、`notify`、`isr` 均存在且 `common.length >= 0x38`、`isr.length >= 1`、`notify.length >= 2`；
     - 依次调用 `pci_iomap_range(pdev, reg->bar, reg->offset, reg->length, &reg->va)` 映射区域（`device` 可选，存在时映射）；
     - 调用 `pci_set_decode(pdev, false, true)` 与 `pci_set_bus_master(pdev, true)`（同时触发上游桥 BME 联动）。
   - `int virtio_pci_modern_reset(struct virtio_pci_modern *vp)`：写 `device_status = 0`，有界轮询读回为 `0`（最多 10000 次，否则返回 `DEVICE_UNSAFE`）。
   - `uint8_t virtio_pci_modern_get_status(...)` / `void virtio_pci_modern_set_status(...)`。
   - `uint64_t virtio_pci_modern_read_features(...)` / `int virtio_pci_modern_finalize_features(struct virtio_pci_modern *vp, uint64_t driver_features)`：强制包含 `VIRTIO_F_VERSION_1`，写回后置 `FEATURES_OK` 并读回确认 `FEATURES_OK` 未被设备清除。
   - `uint16_t virtio_pci_modern_queue_max_size(...)` / `int virtio_pci_modern_set_config_msix(struct virtio_pci_modern *vp, uint16_t vec)`。
   - `int virtio_pci_modern_queue_enable(struct virtio_pci_modern *vp, uint16_t qidx, uint16_t qsize, uint64_t desc_pa, uint64_t avail_pa, uint64_t used_pa, uint16_t msix_vec, uint16_t *out_notify_off)`：
     - 通过 `pci_dma_translate(vp->pdev, pa, span, &dma_addr)` 将 `desc`/`avail`/`used` 三个物理地址全部翻译为 PCI DMA 地址（任一翻译失败直接返回错误，绝不写设备寄存器）；
     - 写入 `queue_select`、`queue_size`、`queue_desc`（lo/hi）、`queue_driver`（lo/hi）、`queue_device`（lo/hi）；
     - 若 `msix_vec != VIRTIO_MSI_NO_VECTOR`，写 `queue_msix_vector` 并读回确认相等（不相等返回 `-EIO`）；
     - 写 `queue_enable = 1`，读回 `queue_notify_off` 并校验 `(uint64_t)notify_off * notify_off_multiplier + 2ULL <= notify.length`。
   - `void virtio_pci_modern_queue_notify(struct virtio_pci_modern *vp, uint16_t qidx, uint16_t notify_off)`：`arch_wmb()` 后向 `notify.va + notify_off * notify_off_multiplier` 执行 16 位 MMIO 写 `qidx`。
   - `uint8_t virtio_pci_modern_read_isr(...)` / `uint8_t virtio_pci_modern_config_gen(...)` / `uint8_t virtio_pci_modern_dev_read8(...)` / `uint16_t virtio_pci_modern_dev_read16(...)`。

### 5.3 `virtio_net_core` 可选 DMA 映射回调扩展
在 `kernel/include/driver/virtio_net_core.h` 的 `struct virtio_net_transport_ops` 末尾新增：
```c
    /* Optional CPU PA -> device DMA bus address translation.
     * NULL preserves 1:1 identity mapping. */
    int (*dma_map)(void *ctx, uint64_t cpu_pa, uint64_t size, uint64_t *out_dma_addr);
```
并在 `struct virtio_net_core` 中新增缓存数组 `uint64_t rx_buf_dma[VIRTIO_NET_CORE_MAX_QUEUE]`。

在 `kernel/driver/virtio_net_core.c` 中新增 `core_dma_map(core, pa, size, &dma_addr)` 并严格保证无状态泄露：
- **`core_xmit()`**：在修改 `tx_buf_pa[id]`、`tx_busy[id]` 和 `tx_inflight++` **之前**调用 `core_dma_map(core, pa, total_len, &dma_addr)`；若失败，立即 `pmm_free_page(pa)` 并直接返回 `-EIO`（绝不留下 `tx_busy` / `tx_inflight` 脏状态）；
- **`virtio_net_core_prefill_rx()`**：对每个新分配页调用 `core_dma_map(core, pa, PAGE_SIZE, &dma_addr)`，失败则释放页并终止填充返回错误；成功则将 `dma_addr` 存入 `core->rx_buf_dma[i]` 并写入 `desc[i].addr = dma_addr`；
- **`core_poll_rx()`**：重投 RX 槽位时直接复用已缓存的 `core->rx_buf_dma[id]` 写入 `desc[id].addr`，无需在中断/轮询热路径重复翻译。
- 对 `virtio_net_mmio.c` 与 x86 `virtio-net.c`（`dma_map == NULL`）保持 100% 恒等行为，零回归。

### 5.4 跨架构 `virtio-net-pci` 驱动（`kernel/driver/virtio_net_pci.c`）
1. **PCI 驱动注册与构建接线**：
   - `name = "virtio-net-pci"`
   - `id_table = { { .vendor = 0x1af4, .device = 0x1041, .subvendor = PCI_ID_ANY, .subdevice = PCI_ID_ANY, .class_value = 0, .class_mask = 0 } }`
   - 通过 `PCI_DRIVER_DECLARE(virtio_net_modern_pci_driver);` 注册。
   - **构建接线（`kernel/Makefile`）**：
     - `bus/virtio/virtio_pci.c` 加入 `NEUTRAL_KERNEL_C_SOURCES`（与 `bus/virtio/core.c` 并列，行 219 附近）；
     - `driver/virtio_net_pci.c` 加入 `ifneq ($(ARCH_ENABLE_LWIP),0)` 条件块（与 `driver/virtio_net_core.c`、`driver/virtio_net_mmio.c` 并列，行 231 附近）。
2. **协议 Profile**：
   - `header_size = 12`（VirtIO 1.0 Modern `virtio_net_hdr_v1`）、`rx_payload_max = 1600`、`poll_limit = 16`、`tx_reserved = 0`、`rx_num_buffers = true`、`poll_returns_delivered = true`、`poll_after_xmit = false`、`report_irq_count = true`。
3. **队列分配**：
   - 为 RX/TX 各分配 3 个独立 4 KiB 页（`desc`、`avail`、`used`，队列深度 `min(qmax, 64)`，需 `>= 8` 且为 2 的幂），无需连续多页分配且天然满足 VirtIO 1.0 对齐要求（desc 16 B、avail 2 B、used 4 B）；
   - 通过 `virtio_pci_modern_queue_enable()` 翻译并写入 64 位 DMA 地址；
   - 提供 `vnp_dma_map()` 回调调用 `pci_dma_translate(inst->pdev, cpu_pa, size, out_dma_addr)`。
4. **中断三级降级策略（MSI-X → INTx → Poll）**：
   - **优先 MSI-X**：调用 `pci_alloc_irq_vectors(pdev, 1, 1, PCI_IRQ_FLAG_MSIX)`；若成功，置 `config_msix_vector = VIRTIO_MSI_NO_VECTOR`，RX/TX 队列均绑定 vector 0，调用 `pci_irq_request(pdev, 0, vnp_irq_handler, inst, "virtio-net-pci")`；
   - **次选 INTx**：若 MSI-X 不可用（或 `pci_alloc_irq_vectors` 失败），调用 `pci_route_gsi(pdev, &gsi)`（自动走通支柱一 Type 1 桥 Swizzle）；若成功，调用 `arch_irq_register_gsi(gsi, vnp_irq_handler, inst, "virtio-net-pci")` 并 `pci_set_intx(pdev, true)`；
   - **末选 Poll**：若两者均不可用，以 `NIC_POLL` 模式注册并抑制队列中断（`virtio_net_core_suppress_queue_irqs()`），记录 `log_info`（绝不记 `ERROR`/`FATAL`）。
5. **优雅停机与卸载**：
   - `quiesce` 回调：先撤除中断（`pci_free_irq_vectors()` / `arch_irq_unregister_gsi()` + `pci_set_intx(false)`），再执行 `virtio_pci_modern_reset()` 确认设备静默；
   - `remove` / `shutdown` 遵循与 `virtio_net_mmio.c` 一致的 `virtio_net_core_stop()` + `device_quarantine()` 隔离契约。

---

## 6. 分层测试矩阵与验收标准

| 测试层级 | 目标文件 / 执行命令 | 核心验证断言与验收门禁 |
|---|---|---|
| **Host Unit 1 — 桥父子/Swizzle/DMA 核心** | `hosttests/cases/test_pci_phase2_bridge_dma.c`（`@os01-test`, 场景 `drivers.pci.phase2_bridge_dma`）<br>`make PROFILE=x86_64-clang test-arch9-host CASE=pci-phase2` | 1. 单级与两级 Type 1 桥枚举建立精确 `parent_bridge` 与 `dev.parent`；<br>2. `pci_swizzle_intx_pin()` 全 16 组合 `(slot%4, pin 1..4)` 与非法 pin 0/5 校验；<br>3. `pci_set_bus_master(child, true)` 自动置位祖先桥 BME 且保留高 16 位 RW1C Status，`false` 不关闭祖先桥，环路返回 `-ELOOP`；<br>4. `pci_dma_translate` / `pci_dma_to_phys`：恒等默认、偏移窗、多窗、越界 `-ERANGE`、溢出 `-EOVERFLOW`、`size == 0` `-EINVAL`。 |
| **Host Unit 2 — DTB `dma-ranges` 解析** | 扩展 `hosttests/cases/test_aarch64_dtb_pcie.c`<br>`make PROFILE=x86_64-clang test-aarch64-pcie-host CASE=dtb-pcie` | 1. 无 `dma-ranges` / 空 `dma-ranges` → `has_dma_ranges == false`；<br>2. RPi5 风格 `PCI 0x10_00000000 <-> CPU 0x0` 正确解码；<br>3. `simple-bus` 祖先含 `dma-ranges` 正确向上叠加平移（与 outbound `ranges` 互不串扰）；<br>4. 畸形 `dma-ranges`（非整数倍、溢出、超限、缺少 3/2 cells、全 0 size）fail-closed 跳过坏 root 并保留其他合法 root。 |
| **Host Unit 3 — AArch64 ECAM 桥后 Swizzle + DMA + Stage-3 VirtIO BAR** | 扩展 `hosttests/cases/test_aarch64_pcie_ecam.c`<br>`make PROFILE=x86_64-clang test-aarch64-pcie-host CASE=ecam` | 1. 1 级与 2 级 Type 1 桥后设备 `aarch64_pci_route_gsi()` 经 Swizzle 命中正确 GIC SPI，环路返回 `-ELOOP`；<br>2. `aarch64_pci_translate_dma` / `translate_dma_to_cpu` 恒等 vs 非恒等窗口、终点溢出 `-EOVERFLOW` 与 `-ERANGE` fail-closed；<br>3. Stage-3 迭代发现桥后 `0x1af4:0x1041` 的 MMIO64 BAR4 与 MSI-X Table BAR 并预映射，Stage-5 `aarch64_pci_map_mmio` 返回有效 VA，`DEVICE_UNSAFE` 正确回滚。 |
| **Host Unit 4 — Modern VirtIO-PCI 与 `virtio-net-pci`** | `hosttests/cases/test_virtio_pci_net.c`（`@os01-test`, 场景 `net.virtio.pci_modern`）<br>`make PROFILE=x86_64-clang test-virtio-pci-net` | 1. PCI Cap `0x09` 完整解析、缺失必填 cap 拒绝、链表环检测、越界 offset 拒绝；<br>2. `VIRTIO_F_VERSION_1` 强制协商与 `FEATURES_OK` 校验；<br>3. 非恒等 `dma-ranges` 下 ring 与 RX/TX 缓冲区描述符全部写入翻译后的 PCI DMA 地址（含 `core_xmit()` 翻译失败不泄露 `tx_busy`/`tx_inflight`）；<br>4. MSI-X（`PCI_IRQ_FLAG_MSIX`）→ INTx（`arch_irq_register_gsi`）→ Poll 三级降级及 `remove`/`shutdown` 静默回退。 |
| **静态与双架构构建门禁** | `make PROFILE=x86_64-clang check-test-catalog test-header-object-audit test-driver-model-boundary`<br>`make PROFILE=x86_64-clang kernel.bin`<br>`for p in qemu-virt rpi5 dragon-q8b; do make PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel; done`<br>`python3 qemutests/stack_frame_audit.py ...` | 零新增审计违例、`DBCRT == 0`、中立目录零架构 `#ifdef`、双架构三平台内核编译链接全绿、`dtb_init <= 512 B` 与全部新增函数 `<= 512 B`。 |
| **QEMU AArch64 E2E** | 扩展 `qemutests/aarch64_pcie_test.py`（`--check root-port` / `--check virtio-net-pci` + `--self-test`） | 1. `root-port`：`-device pcie-root-port,id=rp0,slot=1,chassis=1 -device virtio-rng-pci,bus=rp0,rng=rng0`，验证 bus 1 设备被枚举、`lspci -v` 输出 Swizzle 后的真实 GIC INTID（非 `none`）、`/proc/devices` 呈现父子关系；<br>2. `virtio-net-pci`：`-device pcie-root-port,id=rp0,slot=1,chassis=1 -netdev user,id=net0 -device virtio-net-pci,bus=rp0,netdev=net0,disable-legacy=on`，验证 Stage-3 BAR4 预映射、`virtio-net-pci` 绑定成功、`/dev/pci` 显示 `driver: virtio-net-pci` 且系统无 `FATAL`/`PANIC`。<br>（注：若沙箱 Clang 14 受限于 `user/tetris/tetris.c` C23 语法无法重编整盘 rootfs，则用内核 + hosttests + `--self-test` 全量验证并在交付说明中标注 Clang 16+ 整盘 QEMU 复验命令；若可复用/构建内核镜像则直跑 QEMU 验证。） |
| **RPi5 / Q8B 真机状态** | 无物理板卡环境 | 明确标注「RPi5 `dma-ranges` 与真机硬件回归待实机验证」。 |
