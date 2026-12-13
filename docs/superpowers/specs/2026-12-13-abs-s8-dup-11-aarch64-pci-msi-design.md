# ABS-S8 + DUP-11 AArch64 PCI MSI 分发与 SPI 后端复用设计

## 目标与边界

落实[路线图 ABS-S8 与 DUP-11](../../../docs/roadmap.md#p2-子系统与跨架构治理代码去重与抽象校准)。把 PCI MSI 域选择从 GICv2m 后端移到 AArch64 独立模块，提取 GICv2m 与 BCM2712 MIP 共用的 GICv2 SPI 生命周期，以及三个后端共用的 MSI-X 表空解绑。QEMU virt GICv2m、QEMU virt GICv3 ITS、RPi 5 RP1 MIP 与 x86_64 的原有行为均需保持。

本批次涵盖 AArch64 架构实现及其宿主链接和回归用例。沿用 PCI MSI 域接口、向量和映射的所有权、固件拓扑发现、控制器初始化及中断发布 API。ABS-S10、ITS 的 LPI 生命周期、RP1 legacy IRQ、PCI 核心和 x86_64 实现继续按现有路径工作。

## 模块与取舍

| 模块 | 职责 |
|---|---|
| `kernel/arch/aarch64/intr/pci_msi.c` | AArch64 唯一强定义 `arch_pci_msi_domain()`，通过有序的强引用 getter 表分发。 |
| `kernel/arch/aarch64/intr/gic_spi_msi.c` | SPI bind、unbind、共享 trampoline 与发布屏障。 |
| `kernel/arch/aarch64/intr/pci_msi_table.c` | 三个后端共用 `aarch64_msi_unmap_table_noop()`，独立于分发和 SPI 生命周期。 |
| `kernel/include/arch/aarch64/pci_msi.h`、`gic_spi_msi.h` | 前者声明 GICv2m getter 与空解绑，后者声明 SPI helper。ITS 和 MIP getter 沿用各自现有头文件。 |

采用固定表，因为当前 AArch64 构建经架构 `intr/` 源文件发现机制包含三个后端，优先级也已经确定。运行时注册表会给启动阶段增加状态与注册顺序依赖；编译期按 profile 组装表则需要先引入明确的后端裁剪配置。当前链接缺失任一后端即报错，未来真正支持裁剪时再显式调整构建与表。

SPI helper 接收 GIC 设备、向量与目标位掩码，目标和分配策略由后端提供。把分配也提入共用层，会混合 GICv2m 的 SPI 位图和 MIP 的硬件槽位、入站窗口及 RP1 资源恢复。把空解绑单列为对象，允许独立验证后端映射，无需引入分发器或 SPI 生命周期。

## 域选择契约

1. 每次用当前 `pdev` 顺序检测 GICv3 ITS → GICv2m → BCM2712 MIP，命中首个 `supported(pdev)` 成功的域即返回。每个 getter 返回其静态 ops，后端继续使用各自现有支持条件。分发表使用正常声明和链接，不通过弱符号检测可用性。
2. 全部不支持时仍返回 GICv2m ops，`arch_pci_msi_domain(NULL)` 也返回该 ops。`pci_alloc_irq_vectors()` 在参数有效且所有后端不支持时，通过 ops 的 `supported` 检查返回 `-ENOTSUP`。传入 NULL 的 PCI 分配请求在路由前返回 `-EINVAL`。PCI 核心在请求、释放和回收时重新询问域，沿用当前启动后拓扑稳定假设与调用路径。
3. `gicv2m_msi.c` 导出 `gicv2m_msi_domain_ops()`，保留自身支持、分配、释放和映射逻辑。更新 ITS getter 声明处对原弱引用的注释。PCI 平台通用弱默认与 x86_64 的强定义保持既有职责。

## GICv2 SPI 生命周期

- 后端 ops wrapper 将现有 GIC 设备传给共享 helper。GICv2m 沿用 `v2m_gic_dev()`（含宿主 fixture），使用目标位 `0x01`，与现有 `gic_irq_config_cpu(..., 0U)` 在 GICv2 的转换一致。MIP 使用 `gic_dev_current()` 与 `gic_target_bit_get(0U)`，BSP 目标位允许为非 `0x01`，零目标位的 bind 返回 `-ENOTSUP`。缺省名称分别为 `pci-msi` 和 `bcm2712-mip-msi`；显式名称原样传入。
- `gic_spi_msi_bind_handler()` 按现有优先级校验。在没有向量或回调时返回 `-EINVAL`；无 GIC 设备、GICv3 或零目标位返回 `-ENOTSUP`；SPI 必须满足 `GIC_INTID_SPI_FIRST <= spi < GIC_HANDLER_MAX` 且 `spi < dev->nr_intids`，越界返回 `-EINVAL`。填入 `handler/ctx`，通过 `gic_register_handler()` 注册共享 trampoline 并传递向量地址。trampoline 仅在向量和回调有效时转发 INTID、上下文与寄存器。注册失败清除向量的 `handler/ctx`，原始返回 `-2` 转为 `-EBUSY`，其余注册错误转为 `-EINVAL`。
- 注册成功后按顺序发布处理器表、设置边沿、清 pending，以优先级 `0xA0` 和传入的目标位配置并打开 SPI。生产继续调用 `arch_publish_handler_table()`，宿主继续使用 `__atomic_thread_fence(__ATOMIC_SEQ_CST)`。设置边沿或配置失败时依次尝试同步禁用、注销、发布、清除 `handler/ctx`，返回最初的失败码。
- `gic_spi_msi_unbind_handler()` 维持空向量、无 GIC/GICv3、SPI 范围的校验顺序，无需目标位。有效向量按同步禁用、清 pending、注销、发布的顺序处理，并沿用对禁用和注销返回值的既有处理。向量 `registered`、`handler`、`ctx` 的成功解绑后清理由 PCI 核心或 MIP 释放路径负责。MIP `free_vectors` 在槽位释放前继续清理仍注册向量，保留锁、活动计数和最后一个向量释放时的窗口恢复顺序。

## MSI-X 表映射

三套 ops 的 `unmap_msix_table` 指向 `aarch64_msi_unmap_table_noop()`。窗口由 PCI/RP1 平台预映射，单次 MSI-X 表释放无需撤销该映射。

| 后端 | 保留的 map 语义 |
|---|---|
| GICv2m | 先用 `aarch64_v2m_query()` 验证设备，拒绝时清空可用的输出指针并返回 `-ENOTSUP`，支持时直接交给现有 `aarch64_pci_map_mmio_dev()`。 |
| BCM2712 MIP | 保留参数校验、输出初始化及 RP1 已准备表窗的完整范围检查；表窗以外直接使用同一个 PCI MMIO mapper。生产提供该 mapper，MIP 宿主 fixture 已有普通定义。移除 MIP 的弱声明和存在性分支。 |
| GICv3 ITS | 保留其设备解析检查和失败行为，生产直接用同一个 PCI MMIO mapper，宿主仍将成功解析后的物理地址视为 fixture 指针。 |

三个 map 入口保留各自必需的前置逻辑，共用现有 PCI MMIO API，无需另建同签名的转发函数。

## 验收

- x86_64 与 AArch64 的 `validate-kernel` 通过，x86_64 运行完整 `test-static`。架构符号检查确认 AArch64 分发由 `pci_msi.c` 提供，三个 getter 都为强引用，两个 SPI 后端使用共享 helper，三套 ops 使用同一空解绑函数。
- 重用三个已有宿主用例。ECAM 用例通过 GICv2m getter 单测真实的 ECAM/域实现；MIP 用例链接真实分发器、GICv2m 和 MIP，以强定义的 ITS 测试 getter 验证优先级和全失配回退；ITS 用例独立验证真实 ITS 的 LPI、域与 MSI-X 映射行为。保留原有数据面和失败路径断言。补齐对 CPU 目标位差异、非法输入、占用冲突、设置边沿失败回滚、解绑后的字段所有权及 MSI-X 特有映射路径的回归覆盖。公共空解绑和 SPI helper 仅链接到需要它们的宿主目标。
- 在 QEMU virt 分别用 `AARCH64_GIC_VERSION=2` 和 `3` 运行 `test-aarch64-pci-msi`。两次 runner 均须成功退出，并在串口日志中依次确认 `MSIX_DELIVERY PASS`、`MSIX_MASK PASS`、`MSI_DELIVERY PASS`、`ALL PASS`。GICv3 还须出现 `[gicv3-its] ready:`。保留各自串口证据，用同一工具链和拓扑与基线对照。RPi 5 MIP 板级路径以现有宿主 fixture 的槽位、窗口、旧 IRQ 共存和回滚用例为本批必测门禁。
