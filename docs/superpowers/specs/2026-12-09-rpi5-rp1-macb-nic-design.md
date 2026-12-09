# Raspberry Pi 5 板载有线网卡（RP1 Cadence GEM / MACB）驱动设计方案

**状态**：已批准（v2.1；第 2 轮评审 `APPROVE`，并合入实现提示 m-r2-1、m-r2-2）
**日期**：2026-12-09
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=rpi5`，OS01 内核）；驱动核心保持架构中立，x86_64 承担编译覆盖与宿主测试
**关联文档**：[aarch64 virtio-net MMIO 设计方案](2026-12-05-aarch64-virtio-net-mmio-design.md) · [RP1 IRQ 设计方案](2026-11-28-aarch64-rp1-irq-design.md) · [subsys 注册规范](../../subsys/subsys.md) · [测试规范](../../testing/testing-policy.md)

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **在 Raspberry Pi 5 物理硬件上驱动板载千兆有线网卡**：通过 RP1 PCIe BAR1 映射的 Cadence GEM（MACB）控制器与板载 Broadcom BCM54213PE（及标准 IEEE 802.3 Clause 22 兼容）千兆 PHY，实现完整的链路协商、收发包、中断唤醒与 `struct net_device` 注册，使 RPi 5 接入 OS01 现有 lwIP IPv4 网络栈（DHCP / 静态回退 / TCP / UDP / Dropbear SSH）。
2. **严格分层、架构中立**：将 Cadence GEM 协议层、描述符环、MDIO/PHY 状态机与 `net_device_ops` 抽为架构中立驱动 `kernel/driver/cadence_gem.c`；将 RP1 DTB 解析、PCIe BAR1 / 入站 DMA 窗口校验、早期 MMIO 映射、非一致 D-cache 维护与 `rp1_irq` MSI-X 接入收拢在 `kernel/arch/aarch64/driver/rp1_eth.c` 与 `kernel/arch/aarch64/platform/dtb_parse_rp1.c`。
3. **在非一致 DMA 与现有 `MAIR_EL1` 约束下彻底消除描述符缓存行竞争**：RPi 5（BCM2712 -> RP1）的入站 PCIe DMA 对 Cortex-A76 L1/L2/L3 缓存非一致，且 OS01 当前 `MAIR_EL1` 仅定义 `Device-nGnRnE` 与 `Normal WBWA`。本驱动不改动 `MAIR_EL1` 或直接映射页表，而是通过**RX 缓存行批量哨兵协议**与**TX 同缓存行独占提交协议**（并辅以运行时 `CTR_EL0.DminLine <= 64` 守卫），从结构上保证 CPU 与 GEM DMA 永不同时修改同一个 64 字节缓存行内的描述符。
4. **复用并补齐既有 RP1 基础设施**：复用 `aarch64_rp1_pcie_prepare()`、BCM2712 RC 入站 BAR2/UBUS DMA 窗口校验（修复 BAR0 64 位宽度下的 BAR1 偏移计算）、`aarch64_boot_mmio_map()` 与 `rp1_irq_prepare/commit/abort`，补充已提交中断的安全释放原语 `rp1_irq_release()` 与网络层链路变更通知 `net_device_set_link()`。
5. **失败可回收、无设备可启动、中断可降级**：非 RPi 5 平台（如 QEMU `virt`、Dragon Q8B）或 DTB 缺失/禁用网卡时静默跳过；`rp1_irq` 探测失败时自动降级为 `NIC_POLL`；初始化或停机失败时严格遵循「停提交 → 屏蔽并验证中断释放 → 停 DMA 并确认静止 → 释放或保留并隔离（`DEVICE_UNSAFE`）」契约。

### 1.2 非目标（本轮明确不做）

- 不修改 AArch64 `MAIR_EL1`、直接映射 2 MiB 块切分策略或引入 `Normal-NC` 页表分配器（保留为后续性能优化项）。
- 不实现 64 位扩展 DMA 描述符模式（`GEM_DMACFG.ADDR64=1`）与 PTP/1588 扩展描述符（`RXEXT/TXEXT`）：RP1 入站 DMA 窗口上限为 `AARCH64_RP1_DMA_HARD_LIMIT`（`0xC0000000`，< 3 GiB），32 位描述符即可完整寻址。
- 不实现硬件校验和卸载（`RXCOEN`/`TXCOEN`）、多队列（Queue 1..N 仅在初始化静止阶段屏蔽其中断）、Jumbo 帧（> 1500 MTU）、IEEE 802.3az EEE、Wake-on-LAN 或 VLAN 硬件剥离。
- 不主动配置 RP1 时钟树（`rp1-clocks`）、pinmux 或强制拉低 `phy-reset-gpios`：依赖 RPi 5 VPU 固件与 UEFI 已完成的 RP1 时钟（`clk_eth` 固定 125 MHz）、RGMII 引脚复用及 PHY 解复位状态。
- 不在 `kernel/net/` 或 `kernel/device/` 中引入硬件类型判断，不破坏 `qemutests/driver_model_boundary_audit.py` 静态审计边界。

### 1.3 设计原则

- **零伪造状态与显式硬件校验**：所有 MMIO 基址、DMA 窗口边界、MAC 地址、PHY 链路与 GEM 复位/停机状态均通过实际寄存器读回确认；绝不伪造 MAC 或假设寄存器位已清零。
- **确定性缓存一致性与栈帧约束**：所有 DMA 缓冲区与描述符环均在 `[dma_min_pa, dma_limit_pa)` 内分配，按运行时 `CTR_EL0.DminLine`（校验 `<= 64` 字节）对齐维护；数据包缓冲区每槽独立占用 2048 字节，杜绝相邻包缓冲区共享缓存行；严格遵守 AArch64 内核 `-Wframe-larger-than=512` 栈帧上限。
- **安全停机优先于内存回收**：`stop()` 或探测失败回滚时，只有在确认中断已屏蔽且 GIC `Active == 0`、`Pending == 0`、GEM TX/RX DMA 均已停止后才释放 DMA 页；任何一步无法确认静止，则保留全部可能被硬件访问的 DMA 页、标记实例 `retired` 并返回 `DEVICE_UNSAFE`。
- **日志合规**：所有运行日志统一使用 `log_info` / `log_warn` / `log_err`，不使用 `serial_printk` / `color_printk`。

## 2. 现状与约束（源码与硬件核实）

### 2.1 OS01 既有 RP1 与 AArch64 网络基础设施

1. **RP1 PCIe 与 BAR 映射**（`kernel/arch/aarch64/bus/rp1_pcie.c`、`rp1_pcie_hw.c`）：
   - `aarch64_rp1_pcie_prepare(bootctx)` 在 `arch_boot_controllers()`（`kernel/arch/aarch64/boot/main.c:704`）阶段运行，完成 BCM2712 RC 映射、RP1 端点（`VID=0x1de4, DID=0x0001`）BAR0/BAR1 校验、MIP / MSI-X Table / PBA / RP1 APB IRQ 块（`BAR1 + 0x108000`）的早期 2 MiB `Device-nGnRnE` 映射。
   - `aarch64_rp1_pcie_resources()`（`rp1_pcie.c:26-133`）已实现 BCM2712 RC 出站窗口与入站 BAR2 / UBUS 恒等 DMA 窗口解码（`[0, dma_limit_pa)`，`dma_limit_pa <= AARCH64_RP1_DMA_HARD_LIMIT = 0xC0000000ULL`），但存在两项需在抽取共享助手时一并修正的问题：① 参数绑定在 `struct aarch64_rp1_xhci_desc`；② 硬编码以 `0x14U/0x18U` 读 BAR1，未像同文件 `aarch64_rp1_pcie_endpoint()`（`:180-185`）那样根据 BAR0 类型 `b0t = (bar0_lo >> 1) & 0x3U` 定位 `bar1_off = (b0t == 2U) ? 0x18U : 0x14U`。
2. **RP1 MSI-X 中断服务**（`kernel/arch/aarch64/intr/rp1_irq.c`、`bcm2712_mip.c`、`kernel/include/arch/aarch64/rp1_irq.h`）：
   - 已提供 `rp1_irq_prepare()` / `rp1_irq_commit()` / `rp1_irq_abort()` / `rp1_irq_intid()`，并在 RPi 5 真机验证了 BCM2712 MIP -> GIC-400 的 MSI-X 投递与 `RP1_IRQ_LEVEL_HIGH` 的 `RP1_APB_BIT_IACK` 重武装逻辑（`rp1_irq.c:181-186`）。
   - **已识别缺口与竞态**：
     1. 缺少对 `RP1_SLOT_COMMITTED` 已提交槽位的释放接口 `rp1_irq_release()`。
     2. `abort_internal()`（`:333, :358`）无条件执行 `s_uncommitted = NULL`，若用于释放已提交槽位可能误清另一驱动正在进行的 `RP1_SLOT_PREPARING`。
     3. `rp1_irq.c` 缺少对 `s_slots[]` 状态转换与 `rp1_irq_trampoline()` 的并发保护，且 `bcm2712_mip_clear_probe()`（`bcm2712_mip.c:217`）仅检查 `st.pending` 未检查 `st.active`，释放运行期中断时可能与正在执行的 ISR 产生 UAF。
     4. `rp1_irq_prepare()` 轮询 GIC `ISPENDR` 完成 10 ms 探针，必须在关本地中断（`irq_save/irq_restore`）区间调用，避免被抢占清掉 pending 位（参考 `console.c:162`）。
3. **非一致 DMA 原语**（`kernel/arch/aarch64/driver/xhci_dma.c`）：
   - OS01 PMM 提供 `alloc_4k_page_in_range(min_pa, limit_pa)` 与 `alloc_pages_in_range(ZONE_NORMAL, count, PG_Kernel, min_pa, limit_pa)`，物理页经 `Phy_To_Virt(pa)` 访问。
   - AArch64 非一致 D-cache 维护模式已在 `xhci_dma.c:73-102` 验证：`dc cvac` / `dc civac` / `dc ivac` + `dsb sy`，行宽从 `CTR_EL0.DminLine` 动态读取。
4. **网络设备与 lwIP 适配层**（`kernel/net/device.c`、`kernel/net/lwip.c`、`kernel/driver/virtio_net_mmio.c`、`hosttests/mock/arch9/net_runtime.h`）：
   - `net_device_ops` 要求提供 `xmit`、`poll_rx`、`get_link`、`stop` 与可选诊断计数 `get_irq_count`。
   - `virtio_net_mmio.c` 在 `SUBSYS_PHASE_STORAGE`、依赖 `"device-boot"`、`SUBSYS_FLAG_OPTIONAL` 注册，保证 `net_device_init()` 先于驱动注册、`net_lwip_init()` 晚于驱动注册。
   - **已识别缺口**：
     1. `lwip.c:242-244` 仅在启动时按初始 `ndev->link_up` 调用一次 `netif_set_link_up(nif)`，缺少运行时更新通道；需新增 `net_device_set_link(dev, up)`（并在 `device.c` 包含 `"lwip/netif.h"`）。
     2. `lwip.c:195` 先启动 `tcpip_thread`，主线程随后在第 260 行写 `ndev->adapter = nif`；在 AArch64 弱内存序下，`lwip.c` 写 `ndev->adapter` 与 `device.c`（`net_receive` / `net_device_set_link`）读 `dev->adapter` 需使用 `__ATOMIC_RELEASE` / `__ATOMIC_ACQUIRE`。
     3. `hosttests/mock/arch9/net_runtime.h` 当前仅有 `netif_set_link_up()` 缺少 `netif_set_link_down()`，需补齐以支持宿主测试完整验证双向链路切换。
5. **构建门控**（`kernel/Makefile:136-233`、`kernel/arch/aarch64/make.config:18, 52`）：
   - `x86_64` 与 `aarch64` 共用 `NEUTRAL_KERNEL_C_SOURCES` 及其 `ifneq ($(ARCH_ENABLE_LWIP),0)` 门控块（`kernel/Makefile:221-227`）。将 `driver/cadence_gem.c` 加入该公共门控块，即可同时被双架构产品内核编入，并在 `KERNEL_SELFTEST=1`（`ARCH_ENABLE_LWIP=0`）时自动排除。
   - `kernel/arch/aarch64/driver/rp1_eth.c` 由 `ARCH_SOURCE_DIRS` 自动收集；当 `OS01_HAS_NET == 0` 时，该文件不得引用网络/lwIP 头或注册子系统，仅保留 `aarch64_rp1_eth_prepare()` 空桩（返回 `0`）供 `boot/main.c` 无条件调用。
   - AArch64 内核开启 `-Wframe-larger-than=512`，所有栈局部变量必须严控尺寸。

### 2.2 Raspberry Pi 5 RP1 Ethernet 硬件事实核实

1. **设备树拓扑**（Linux `arch/arm64/boot/dts/broadcom/rp1.dtsi` 与 `bcm2712-rpi-5-b.dts`）：
   - 节点路径位于 `brcm,bcm2712-pcie` → `rp1` 之下：`rp1_eth: ethernet@100000`。
   - `compatible`：新版本 DTB 为 `"raspberrypi,rp1-gem", "cdns,macb"`，早期 RPi 5 DTB 仅为 `"cdns,macb"`。解析器同时兼容两者。
   - `reg = <0xc0 0x40100000 0x0 0x4000>`：相对 `rp1_child_base`（`0xc040000000`）偏移 `0x100000`，长度 `0x4000`（16 KiB）。
   - `interrupts = <6 4>`（`RP1_INT_ETH = 6`，`IRQ_TYPE_LEVEL_HIGH = 4`），`interrupt-parent` 指向 `rp1`。
   - `phy-mode = "rgmii-id"`；`local-mac-address` 由 VPU 固件从 OTP 序列号回填 6 字节单播 MAC。
   - PHY 节点：`phy1: ethernet-phy@1 { reg = <0x1>; }`（父节点 `#address-cells = <1>`, `#size-cells = <0>`，可能直接挂在 `rp1_eth` 下或包裹在 `mdio` 子节点下），通过 `phy-handle` 关联。对应板载 **Broadcom BCM54213PE** 千兆 PHY（`PHYID1 = 0x600d`, `PHYID2 & 0xfff0 = 0x84a0`，具体 `0x600d84a2`）。
2. **Cadence GEM（MACB）寄存器与行为要点**：
   - **控制器识别**：`GEM_MID`（`0x00FC`）高 16 位 `IDNUM = (mid >> 16) & 0xFFF`；GEM 控制器 `IDNUM >= 0x2`。
   - **MAC 地址寄存器偏移**：GEM Specific Address 1 位于 `GEM_SA1B = 0x0088`、`GEM_SA1T = 0x008C`（非旧版 MACB 的 `0x0098`/`0x009C`）。
   - **RGMII 模式寄存器（`GEM_USRIO = 0x000C`）**：在 Cadence GEM（含 Linux `macb_default_usrio` 与 `raspberrypi_rp1_config`）中，bit 0 = **`GEM_USRIO_RGMII`（`1` = RGMII，`0` = MII/GMII）**，bit 1 = **`GEM_USRIO_CLKEN`（`1` = 使能参考时钟）**。RGMII 模式必须写入 `GEM_USRIO_RGMII | GEM_USRIO_CLKEN`（`0x3U`）。
   - **DMA 数据总线宽度映射（`GEM_DCFG1.DBWDEF` → `GEM_NCFGR.DBW`）**：`GEM_DCFG1`（`0x0280`）bits `[27:25]`（3 位）为硬件默认总线宽度编码：`1` = 32-bit、`2` = 64-bit、`4` = 128-bit；而 `GEM_NCFGR`（`0x0004`）bits `[22:21]`（2 位）编码为：`0` = 32-bit、`1` = 64-bit、`2` = 128-bit。必须显式查表转换，严禁直接移位。
   - **中断清零语义（`GEM_DCFG1.IRQCOR`）**：`GEM_DCFG1` bit 23 为 `IRQCOR`（1=读清 `GEM_ISR`，0=向 `GEM_ISR` 写 1 清除 W1C）。驱动探测时动态读取并分支处理。
   - **多队列寄存器（`GEM_DCFG6 = 0x0294`）**：`GEM_DCFG6` bits `[7:0]` 为硬件队列掩码（bit 0 = Queue 0，bits `[7:1]` = Queue 1..7）；若存在非零高位队列，静止阶段须屏蔽对应 `GEM_IDR_Q(q)`（`0x0620 + 4*(q-1)`）。
   - **DMA 宽度与扩展描述符**：`GEM_DMACFG`（`0x0010`）显式清零 `ADDR64`（bit 30）、`RXEXT`（bit 28）、`TXEXT`（bit 29），并将 `GEM_TBQPH`（`0x04C8`）与 `GEM_RBQPH`（`0x04D4`）写 0，固定使用 8 字节标准 32 位描述符。
   - **速率与 MDIO 时钟**：RP1 `clk_eth` 固定 125 MHz，MAC 速率经 `GEM_NCFGR` 的 `GBE`（bit 10）、`SPD`（bit 0）、`FD`（bit 1）切换；RP1 `pclk = 200 MHz`，`GEM_NCFGR.CLK`（bits `[20:18]`）取 `6`（div 128，MDC ≈ 1.56 MHz ≤ 2.5 MHz 规范上限）。

## 3. 总体架构与模块边界

### 3.1 分层结构

```
                  ┌──────────────────────────────────────────────┐
                  │         lwIP 统一适配层 (kernel/net/)         │
                  │  net_device_register / net_receive /          │
                  │  net_device_set_link (新增)                   │
                  └──────────────────────┬───────────────────────┘
                                         │ struct net_device_ops
                  ┌──────────────────────▼───────────────────────┐
                  │  kernel/driver/cadence_gem.c  (新增, 架构中立) │
                  │  • GEM 寄存器/复位/MAC/DMA 配置                │
                  │  • 缓存行安全 RX/TX 描述符环与缓冲管理         │
                  │  • Clause 22 MDIO + BCM54213PE RGMII-ID       │
                  │  • 中断处理、TX/RX 错误恢复、安全停机与隔离    │
                  └──────────────────────┬───────────────────────┘
                                         │ struct cadence_gem_ops (MMIO/DMA/IRQ/Time)
                  ┌──────────────────────▼───────────────────────┐
                  │  kernel/arch/aarch64/driver/rp1_eth.c (新增)   │
                  │  • aarch64_rp1_eth_prepare() 早映射            │
                  │  • UDM platform_driver ("os01,rp1-eth")       │
                  │  • RP1 非一致 DMA ops (DC CVAC/CIVAC/IVAC)     │
                  │  • rp1_irq_prepare/commit/abort/release 接线   │
                  └────────┬─────────────────────────┬───────────┘
                           │                         │
        ┌──────────────────▼──────────┐   ┌──────────▼────────────────────┐
        │ dtb_parse_rp1.c (扩展)       │   │ rp1_pcie.c & rp1_irq.c (扩展)  │
        │ aarch64_dtb_parse_rp1_eth() │   │ aarch64_rp1_pcie_decode_bar1_ │
        │ 提取 reg/irq/mac/phy/mode   │   │ dma() & rp1_irq_release()     │
        └─────────────────────────────┘   └───────────────────────────────┘
```

### 3.2 模块清单与职责边界

| 文件 | 属性 | 职责 |
|---|---|---|
| `kernel/include/driver/cadence_gem.h` | 新增（架构中立） | GEM 寄存器常量、描述符结构、`cadence_gem_config`、`cadence_gem_platform_ops`、`cadence_gem_dev` 与公共 API |
| `kernel/driver/cadence_gem.c` | 新增（架构中立） | GEM 核心驱动、MDIO/PHY、缓存行安全 RX/TX 环、`net_device_ops`、ISR、错误恢复、停机与隔离逻辑 |
| `kernel/include/arch/aarch64/rp1_eth.h` | 新增（AArch64） | `struct aarch64_rp1_eth_desc`、`aarch64_dtb_parse_rp1_eth()`、`aarch64_rp1_eth_desc_get()`、`aarch64_rp1_eth_prepare()` |
| `kernel/arch/aarch64/driver/rp1_eth.c` | 新增（AArch64） | 早期 MMIO 映射、RP1 非一致 DMA ops、UDM 平台设备/驱动绑定、`rp1_irq` 桥接、`SUBSYS_INITCALL`（`OS01_HAS_NET==0` 时提供空桩） |
| `kernel/arch/aarch64/platform/dtb_parse_rp1.c` & `dtb.c` | 修改 | 新增有界 FDT 解析器 `aarch64_dtb_parse_rp1_eth()`（静态 scratch 防超栈），在 `dtb_init()` 中保存解析结果 |
| `kernel/arch/aarch64/bus/rp1_pcie.c` & `kernel/include/arch/aarch64/rp1_pcie.h` | 修改 | 抽取共享 `aarch64_rp1_pcie_decode_bar1_dma()`（修复 BAR0 64 位宽下的 BAR1 偏移），供 `rp1_xhci` 与 `rp1_eth` 共用 |
| `kernel/arch/aarch64/intr/rp1_irq.c`、`bcm2712_mip.c` & 头文件 | 修改 | 修复 `abort_internal` 条件清理 `s_uncommitted`；新增 `RP1_SLOT_RELEASING`、GIC `active` 静止校验与 `rp1_irq_release()` |
| `kernel/net/device.c`、`lwip.c` & `kernel/include/net/device.h` | 修改 | 新增 `net_device_set_link()`；`ndev->adapter` 发布/读取升级为 `RELEASE`/`ACQUIRE`；`device.c` 引入 `"lwip/netif.h"` |
| `hosttests/mock/arch9/net_runtime.h` | 修改 | 补齐 `netif_set_link_down()` mock 以便宿主测试覆盖 `net_device_set_link()` |
| `kernel/arch/aarch64/boot/main.c` | 修改 | 在 `arch_boot_controllers()` 中紧随 `aarch64_rp1_pcie_prepare(bootctx)` 调用 `(void)aarch64_rp1_eth_prepare(bootctx)` |
| `kernel/Makefile` | 修改 | 在公共 `NEUTRAL_KERNEL_C_SOURCES` 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块加入 `driver/cadence_gem.c` |

## 4. 详细设计

### 4.1 DTB 解析（`aarch64_dtb_parse_rp1_eth`）

在 `kernel/arch/aarch64/platform/dtb_parse_rp1.c` 中新增独立有界 FDT v17 解析函数，效仿 `s_irq_parse_scratch` 将解析栈（`MAX_DEPTH = 8`）与 PHY 候选表置于文件静态区，避免触碰 `-Wframe-larger-than=512`：

```c
enum aarch64_rp1_phy_mode {
    RP1_PHY_MODE_UNKNOWN = 0,
    RP1_PHY_MODE_RGMII,
    RP1_PHY_MODE_RGMII_ID,
    RP1_PHY_MODE_RGMII_RXID,
    RP1_PHY_MODE_RGMII_TXID,
};

struct aarch64_rp1_eth_desc {
    bool valid;
    uint64_t rc_reg_base;
    uint64_t rc_reg_size;
    uint64_t rp1_child_base;
    uint64_t eth_offset;       /* 相对 rp1 BAR1 偏移，通常 0x100000 */
    uint64_t eth_size;         /* 通常 0x4000，要求 >= 0x1000 */
    bool irq_valid;
    uint32_t irq_source;       /* RP1 中断源号，通常 6 (RP1_INT_ETH) */
    uint32_t irq_trigger;      /* 要求为 4 (IRQ_TYPE_LEVEL_HIGH) */
    bool has_mac;
    uint8_t mac[6];
    bool has_phy_addr;
    uint8_t phy_addr;          /* 0..31 */
    enum aarch64_rp1_phy_mode phy_mode;
};
```

**解析规则与边界校验**：
1. 根节点 `compatible` 须包含 `"raspberrypi,5-model-b"`，否则返回 `-ENODEV`。
2. 仅接受位于 `brcm,bcm2712-pcie` → `rp1` 下的启用节点（无 `status` 或 `status = "okay"/"ok"`），且 `compatible` 包含 `"raspberrypi,rp1-gem"` 或 `"cdns,macb"`。多个启用节点返回 `-EINVAL`。
3. `reg` 相对 `rp1` 的 `ranges` 子基址减法得 `eth_offset`；校验 `eth_size >= 0x1000` 且 `eth_offset + eth_size <= 0x400000`。
4. `interrupts` 长度须为 8 字节（`<source trigger>`），且 `eff_intr_parent == rp1.phandle`、`source < AARCH64_RP1_NUM_IRQS`、`trigger == 4` 时置 `irq_valid = true`；缺失或格式不符不阻断解析，保留 `irq_valid = false`（运行期自动降级 `NIC_POLL`）。
5. MAC 优先读 `local-mac-address`（6 字节），缺失或全零再读 `mac-address`（6 字节）；校验非全零、单播（`(mac[0] & 1) == 0`）、非全 `0xFF` 后置 `has_mac = true`。
6. **PHY 地址解析（兼容 `#size-cells = <0>` 与可选 `mdio` 子节点）**：
   - 在 `rp1_eth` 子树内（任意子深度，兼容直接子节点 `ethernet-phy@1` 或 `mdio/ethernet-phy@1`），当某启用节点的父节点满足 `addr_cells == 1 && size_cells == 0` 且自身 `reg` 长度为 4 字节时，直接读取 `be32(reg)`（不要求 `size > 0`），若值 `<= 31` 则记入候选表 `(phandle, reg_val)`（最多 4 项）。
   - 离开 `rp1_eth` 节点时：若 `rp1_eth` 存在 `phy-handle`，按 phandle 精确匹配候选表；否则若候选表恰有 1 项则回退采用；否则 `has_phy_addr = false`（由驱动扫描 MDIO 0..31）。
7. `phy-mode`：映射 `"rgmii"` / `"rgmii-id"` / `"rgmii-rxid"` / `"rgmii-txid"`，缺省置 `RP1_PHY_MODE_RGMII_ID`。

### 4.2 早期 MMIO 与 RP1 PCIe/DMA 窗口准备

1. **抽取共享 BAR1/DMA 解码（修复 BAR0 宽度探测）**：
   在 `rp1_pcie.c` 中抽取：
   ```c
   int aarch64_rp1_pcie_decode_bar1_dma(const struct aarch64_rp1_pcie_io *io,
                                        struct aarch64_rp1_pcie_resources *out);
   ```
   内部按 `aarch64_rp1_pcie_endpoint()` 的 BAR0 探测逻辑先读 `0x10U` 判定 `b0t = (bar0_lo >> 1) & 0x3U`，据此确定 `bar1_off = (b0t == 2U) ? 0x18U : 0x14U`（拒绝 `b0t != 0U && b0t != 2U`），再解码 BAR1 32/64 位 PCI 地址、校验出站窗口与入站 BAR2/UBUS 恒等 DMA 窗口（`[0, dma_limit_pa)`，`dma_limit_pa <= AARCH64_RP1_DMA_HARD_LIMIT`）。`aarch64_rp1_pcie_resources()` 改为其薄包装。
2. **`aarch64_rp1_eth_prepare(const struct boot_context *ctx)`**：
   - 在 `arch_boot_controllers()` 中紧随 `aarch64_rp1_pcie_prepare(bootctx)` 调用。
   - 若 `aarch64_rp1_eth_desc_get()` 无效，直接返回 0。
   - 初始化 `aarch64_boot_mmio_ctx`，映射 `desc->rc_reg_base`（幂等），调用 `aarch64_rp1_pcie_decode_bar1_dma()` 获取 `bar1_cpu_base` 与 `[dma_min_pa, dma_limit_pa)`。
   - 校验 `bar1_cpu_base + desc->eth_offset` 无溢出，调用 `aarch64_boot_mmio_map(&mmio_ctx, eth_cpu_pa, desc->eth_size)` 映射 GEM MMIO 窗口并缓存准备态。任一步失败打印 `log_warn` 并返回 0，绝不阻断启动。

### 4.3 Cadence GEM 寄存器模型与初始化序列

#### 4.3.1 关键寄存器偏移（32 位小端 MMIO）

| 寄存器 | 偏移 | 用途与关键位 |
|---|---|---|
| `GEM_NCR` | `0x0000` | 网络控制：`RE`(bit 2), `TE`(bit 3), `MPE`(bit 4, MDIO 使能), `CLRSTAT`(bit 5), `TSTART`(bit 9), `THALT`(bit 10) |
| `GEM_NCFGR` | `0x0004` | 网络配置：`SPD`(bit 0), `FD`(bit 1), `CAF`(bit 4), `NBC`(bit 5), `MTI`(bit 6), `UNI`(bit 7), `BIG`(bit 8), `GBE`(bit 10), `PAE`(bit 13), `RBOF`(15:14), `RLCE`(bit 16), `DRFCS`(bit 17), `CLK`(20:18 = 6, div 128), `DBW`(22:21: `0=32b, 1=64b, 2=128b`) |
| `GEM_NSR` | `0x0008` | 网络状态：`IDLE`(bit 2, MDIO 空闲) |
| `GEM_USRIO` | `0x000C` | 用户 IO：`RGMII`(bit 0 = 1), `CLKEN`(bit 1 = 1) → RGMII 写 `0x3U` |
| `GEM_DMACFG` | `0x0010` | DMA 配置：`FBLDO`(4:0 = `0x10` INCR16), `RXBMS`(9:8 = `0x3` 满缓冲), `TXPBMS`(bit 10 = 1), `DRBS`(23:16 = `0x20` → 2048 B), `DDRP`(bit 24 = 1), `RXEXT`(28 = 0), `TXEXT`(29 = 0), `ADDR64`(30 = 0) |
| `GEM_TSR` | `0x0014` | TX 状态（W1C）：`UBR`(0), `COL`(1), `RLE`(2), `TGO`(3, RO), `BEX`(4), `COMP`(5), `UND`(6), `HRESP`(8) |
| `GEM_RBQP` / `TBQP` | `0x0018` / `0x001C` | RX / TX 描述符环基址低 32 位 |
| `GEM_RSR` | `0x0020` | RX 状态（W1C）：`BNA`(0), `REC`(1), `OVR`(2), `HNO`(3) |
| `GEM_ISR` / `IER` / `IDR` / `IMR` | `0x0024`..`0x0030` | Queue 0 中断状态/使能/屏蔽/掩码：`RCOMP`(1), `RXUBR`(2), `TXUBR`(3), `TUND`(4), `RLE`(5), `TXERR`(6), `TCOMP`(7), `ROVR`(10), `HRESP`(11) |
| `GEM_MAN` | `0x0034` | Clause 22 MDIO：`SOF=1`(31:30), `RW`(29:28, 1=写 2=读), `PHYA`(27:23), `REGA`(22:18), `CODE=2`(17:16), `DATA`(15:0) |
| `GEM_HRB` / `HRT` | `0x0080` / `0x0084` | 64 位组播哈希表（清零） |
| `GEM_SA1B` / `SA1T` | `0x0088` / `0x008C` | Specific Address 1（主 MAC，小端：`SA1B = mac[0..3]`, `SA1T = mac[4..5]`） |
| `GEM_SA2B..4T` | `0x0090`..`0x00A4` | 其余 3 组过滤槽（清零禁用） |
| `GEM_MID` | `0x00FC` | 模块 ID：`IDNUM = (mid >> 16) & 0xFFF` 须 `>= 2` |
| `GEM_DCFG1` | `0x0280` | 设计配置 1：`IRQCOR`(bit 23, 1=读清 0=W1C), `DBWDEF`(bits 27:25: `1=32b, 2=64b, 4=128b`) |
| `GEM_DCFG6` | `0x0294` | 设计配置 6：`QUEUE_MASK`(bits 7:0), `DAW64`(bit 23) |
| `GEM_TBQPH` / `RBQPH` | `0x04C8` / `0x04D4` | TX/RX 环基址高 32 位（显式写 0） |
| `GEM_IDR_Q(q)` | `0x0620 + 4*(q-1)` | 非 Queue 0（`q = 1..7`）中断屏蔽寄存器（静止阶段写全 1） |

#### 4.3.2 探测与初始化严格顺序

1. **平台缓存行守卫与硬件识别**：
   - 查询平台 `dcache_line_size`（来自 `CTR_EL0.DminLine`）：若 `dcache_line_size == 0 || dcache_line_size > 64 || (64 % dcache_line_size) != 0`，记录 `log_err` 并返回 `-ENOTSUP`，拒绝在更大缓存行核心上冒险运行。
   - 读 `GEM_MID`，校验 `mid != 0xFFFFFFFFU` 且 `((mid >> 16) & 0xFFFU) >= 2U`。
   - 读 `GEM_DCFG1` 记录 `irq_clear_on_read = ((dcfg1 >> 23) & 1U) != 0U`，并显式转换总线宽度：
     ```c
     uint32_t dbwdef = (dcfg1 >> 25) & 0x7U;
     uint32_t ncfgr_dbw = (dbwdef == 4U) ? 2U : ((dbwdef == 2U) ? 1U : 0U);
     ```
   - 读 `GEM_DCFG6` 记录 `queue_mask = dcfg6 & 0xFFU`。
2. **静止既有硬件状态**（防止 UEFI/固件遗留活动 DMA 或中断）：
   - 写 `GEM_IDR = 0xFFFFFFFFU`；若 `queue_mask & 0xFEU` 非零，遍历 `q = 1..7`，对置位队列写 `GEM_IDR_Q(q) = 0xFFFFFFFFU`。
   - 写 `GEM_NCR = GEM_NCR_THALT`（停 TX/RX，清 `TE`/`RE`）。
   - 有界等待 `GEM_TSR & GEM_TSR_TGO` 清零（超时 10 ms，每次 `udelay(10)`）。超时未清零则直接失败，拒绝继续。
   - 读 `GEM_ISR`（若 `!irq_clear_on_read` 则写回读出值 W1C），向 `GEM_TSR` 与 `GEM_RSR` 写全 1 清状态位，写 `GEM_NCR = GEM_NCR_CLRSTAT`。
3. **MAC 地址确定**：
   - 优先使用 DTB `has_mac`；否则读硬件 `GEM_SA1B`/`GEM_SA1T` 还原 6 字节 MAC 并校验非全零、单播（`(mac[0] & 1) == 0`）、非全 `0xFF`。均无效则返回 `-EINVAL`。
4. **基础 MAC 与 DMA 寄存器配置**：
   - 写 `GEM_USRIO = GEM_USRIO_RGMII | GEM_USRIO_CLKEN`（`0x3U`）。
   - 写 `GEM_NCFGR = GEM_NCFGR_CLK_DIV128 | (ncfgr_dbw << 21) | GEM_NCFGR_DRFCS | GEM_NCFGR_RLCE | GEM_NCFGR_FD | GEM_NCFGR_GBE`。
   - 清零 `GEM_HRB`/`GEM_HRT`/`GEM_SA2B..SA4T`；先写 `GEM_SA1B` 再写 `GEM_SA1T` 原子激活主 MAC 过滤。
   - 写 `GEM_DMACFG`：`FBLDO=16 (0x10)`、`RXBMS=3`、`TXPBMS=1`、`DRBS=32 (0x20, 2048 B)`、`DDRP=1`，显式清零 `ADDR64` / `RXEXT` / `TXEXT` / `TXCOEN`。
   - 写 `GEM_TBQPH = 0`、`GEM_RBQPH = 0`。
5. **MDIO 使能与 PHY 初始化**：
   - 置位 `GEM_NCR |= GEM_NCR_MPE`。
   - 定位 PHY 地址（优先 DTB `phy_addr`，失败时扫描 0..31）。
   - 若识别为 Broadcom BCM54213PE（`PHYID1 == 0x600d && (PHYID2 & 0xfff0) == 0x84a0`），按 `phy_mode` 配置 RGMII 内部 RX/TX 时钟延时（§4.5）。
   - 若 PHY 处于 `BMCR_PDOWN` 或 `BMCR_ISOLATE` 则清除之并开启自协商；读取链路与速率/双工并同步至 `GEM_NCFGR`（未 up 时最多有界等待 200 ms，超时仍继续注册，由 `poll_rx` 周期刷新）。
6. **DMA 环与缓冲区分配**：
   - 通过平台 `dma_ops->alloc()` 从 `[dma_min_pa, dma_limit_pa)` 分配，校验 PA `< 0x100000000ULL` 且 64 字节对齐：
     - RX 描述符环：1 页（4 KiB，64 × 8 B = 512 B = 8 条缓存行）
     - TX 描述符环：1 页（4 KiB，64 × 8 B = 512 B = 8 条缓存行）
     - 预分配 RX 缓冲：32 页（64 槽 × 2048 B）
     - 预分配 TX 缓冲：32 页（64 槽 × 2048 B）
   - 初始化 RX 环（56 项 `USED=0` + 8 项哨兵 `USED=1`，slot 63 `WRAP=1`）并 `dc cvac` 全环；初始化 TX 环（64 项 `TX_USED=1`，slot 63 `TX_WRAP=1`）并 `dc cvac` 全环；对 56 个初始 RX 缓冲执行 `dc civac` + `dsb sy`。
   - 写 `GEM_RBQP = (uint32_t)rx_ring_pa`、`GEM_TBQP = (uint32_t)tx_ring_pa`。
7. **中断准备与启动**：
   - 此时 GEM 中断全屏蔽且 `GEM_ISR == 0`。平台 `irq_prepare` 内部在关本地中断区间调用 `rp1_irq_prepare()` 执行 10 ms 硬件投递探针。
   - **使能中断掩码**：`GEM_INT_ENABLED_MASK = GEM_INT_RCOMP | GEM_INT_RXUBR | GEM_INT_ROVR`（**不使能 `GEM_INT_TCOMP`**，避免每次发包触发无效 MSI-X 中断与 `tcpip_thread` 唤醒；TX 回收在 `xmit()` 及 `poll_rx()` 顺带完成，TX 错误在 `xmit()` 路径检测恢复）。
   - 若 `irq_prepare` 成功：置位 `GEM_NCR |= GEM_NCR_RE | GEM_NCR_TE`，写 `GEM_IER = GEM_INT_ENABLED_MASK`，调用 `irq_commit()`，设 `irq_mode = NIC_MSIX`。若 `irq_commit` 失败，写 `GEM_IDR = 0xFFFFFFFFU` 并按 `GEM_INT_ENABLED_MASK` 校验 `GEM_IMR` 后调用 `irq_abort`，无论 `irq_abort` 返回 `0` 还是隔离错误均立即清空 `inst->irq = NULL`（防止后续 `stop()` 重复释放），再降级为 `NIC_POLL`。
   - 若 `irq_prepare` 失败或无 IRQ：保持 `GEM_IDR = 0xFFFFFFFFU`，置位 `GEM_NCR |= GEM_NCR_RE | GEM_NCR_TE`，设 `irq_mode = NIC_POLL` 并打 `log_warn`。
8. **注册 `struct net_device`**：
   - 置 `inst->ready = true`，注册 `net_device`；失败时执行完整回滚停机（§4.7）。

### 4.4 非一致 DMA 与 64 字节缓存行隔离协议

在 Cortex-A76（`DminLine == 64`，探测期已强制校验 `dcache_line_size <= 64`）上，64 字节对齐分组固定包含 **8 个 8 字节 GEM 描述符**（`DESCS_PER_LINE = 8`，`RING_SIZE = 64 = 8 cachelines`）。

```c
struct gem_desc {
    uint32_t addr;
    uint32_t ctrl;
};
_Static_assert(sizeof(struct gem_desc) == 8, "32-bit GEM descriptor must be 8 bytes");
```

#### 4.4.1 RX 缓存行批量哨兵协议

- **不变量**：RX 环中恒有 1 条完整 64 字节缓存行（`rx_sentinel_line`，8 个连续描述符）完全归 CPU 所有（8 项均 `RXADDR_USED = 1`），其余 7 条缓存行（56 个描述符）完全归 GEM 硬件所有（`RXADDR_USED = 0`）。
- **收包（`poll_rx`，分批上限 `GEM_POLL_BATCH = 16`）**：
  1. 栈上仅声明 `struct pbuf *batch[GEM_POLL_BATCH]`（`16 * 8 = 128 B`，远低于 `-Wframe-larger-than=512` 限制，且与 `PBUF_POOL_SIZE = 16` 匹配）；外层循环按 `min(budget - delivered, GEM_POLL_BATCH)` 分批消费并递交。
  2. 在 `rx_lock` 内：对 `rx_head` 所在 64 字节行 `L = rx_head / 8` 执行 `dma_sync(line_va, 64, FROM_DEVICE_COMPLETE)`（`dc ivac` + `dsb sy`）。消费阶段 CPU **绝不向缓存行 `L` 写入任何字节**。
  3. 检查 `desc[rx_head].addr & RXADDR_USED`；为 0 则退出本轮。
  4. 校验 `SOF && EOF` 且 `14 <= len <= 1518`；对 `[buf_va, buf_va + len)` 执行 `dc ivac` + `dsb sy`，拷贝至 `pbuf_alloc(PBUF_RAW, len, PBUF_POOL)` 加入 `batch[]`。
  5. 推进 `rx_head = (rx_head + 1) & 63`。每当 `(rx_head & 7) == 0`（消费完缓存行 `L` 的全部 8 项）：
     - 回收并重武装上一个哨兵行 `S = rx_sentinel_line`：对 8 个 2048 B RX 缓冲执行 `dc civac` + `dsb sy` → 写 `desc[8S..8S+7]`（`USED = 0`，slot 63 置 `WRAP`）→ 对行 `S` 执行 64 字节 `dc cvac` + `dsb sy`。
     - 更新 `rx_sentinel_line = L`。
  6. 若 `GEM_RSR & (BNA | OVR)` 置位，在完成消费/补齐后向 `GEM_RSR` 写 1 清除 `BNA | OVR` 以恢复 RX 引擎。
  7. 释放 `rx_lock` 后，将 `batch[]` 逐一递交 `net_receive(dev, p)`。

#### 4.4.2 TX 同缓存行独占提交协议

- **不变量**：在 CPU 写入 `desc[tx_head]` 之前，`tx_head` 所在 64 字节缓存行（`line = tx_head & ~7u`）内不得存在任何尚未完成（`TXCTRL_USED == 0`）的 TX 描述符。由于 GEM 严格按序消费 TX 描述符，全环在途帧数**至多为 2 帧**（仅在 `tx_head` 刚跨入下一条全新 64 字节缓存行、而上一行末槽尚未写回 `USED=1` 的瞬间同时存在 2 个在途帧）。
- **回收（`tx_reclaim_locked`）**：
  - 当 `tx_inflight > 0` 时，对 `tx_tail` 所在 64 字节缓存行执行 `dc ivac` + `dsb sy`；若 `desc[tx_tail].ctrl & TXCTRL_USED` 为 1，则推进 `tx_tail = (tx_tail + 1) & 63`、`tx_inflight--`，循环至遇未完成项或 `tx_inflight == 0`。
- **发送（`xmit`）**：
  1. 校验 `p && p->tot_len > 0`；超 `1518` 返回 `-EMSGSIZE`；短帧零填充至 `60` 字节。
  2. `op_enter(inst)` 后加 `tx_lock`（`spin_lock_irqsave`）：
     - 若 `inst->tx_fault` 为真，立即解锁并 `op_leave` 返回 `-EIO`（避免重复触发 2 ms 恢复超时）。
     - 检查 `GEM_TSR` 是否置位致命错误 `TUND | RLE | BEX | HRESP`；若是，执行完整 TX 环重置恢复（§4.6 第 3 步）。
     - 调用 `tx_reclaim_locked()`。
  3. **同缓存行独占检查**：当 `tx_inflight > 0` 且存在未回收项与 `tx_head` 处于同一缓存行（即 `((tx_head & 7U) != 0U)`，或 `((tx_tail & ~7U) == (tx_head & ~7U))`）时：
     - 做**极短有界轮询**（上限 `100 µs`，覆盖 1 Gbps 满帧 ~12 µs 及 FIFO 吸收延迟，避免关中断长时间自旋阻塞系统滴答与中断），反复调用 `tx_reclaim_locked()`。
     - 若 `100 µs` 内仍未释放（例如 10 Mbps 链路繁忙或对端暂停），**直接返回 `-EBUSY`**（不破坏环状态，不写脏正在被硬件读取的缓存行，由上层 lwIP / TCP 稍后重试）。
  4. 拷贝帧至预分配 `tx_buf_va[tx_head]`（< 60 B 补零至 60 B），对缓冲执行 `dc cvac` + `dsb sy`。
  5. 写 `desc[tx_head].addr = tx_buf_pa[tx_head]`、`desc[tx_head].ctrl = (tx_len & 0x3FFFU) | TXCTRL_LAST | (tx_head == 63 ? TXCTRL_WRAP : 0)`（`TXCTRL_USED = 0`）。
  6. 对 `tx_head` 所在 64 字节缓存行执行 `dc cvac` + `dsb sy`。
  7. 推进 `tx_head = (tx_head + 1) & 63`、`tx_inflight++`，写 `GEM_NCR |= GEM_NCR_TSTART`。

### 4.5 MDIO 与 PHY 管理

1. **Clause 22 MDIO 读写**（`mdio_lock` 保护）：
   - 写 `GEM_MAN` 前后各有界等待 `GEM_NSR & GEM_NSR_IDLE`（超时 5 ms），超时返回 `-ETIMEDOUT`。
2. **BCM54213PE RGMII-ID 时钟延时配置**（精确 Shadow Selector 写回）：
   - 仅当 `PHYID1 == 0x600d && (PHYID2 & 0xfff0) == 0x84a0` 时执行：
     - **RX 时钟延时**（`AUXCTL` reg `0x18`，shadow `0x07` MISC）：
       1. 写 `reg 0x18 = (0x07U << 12) | 0x07U` 选择读 shadow `0x07`。
       2. 读 `val = mdio_read(0x18)`。
       3. 按 `phy_mode` 更新 bit 8（`RGMII_ID`/`RGMII_RXID` 置 `0x0100U`，否则清 `0x0100U`）。
       4. 写回 `reg 0x18 = (val & ~0x0007U) | 0x8000U | 0x0007U`（显式保留 bit 15 写使能与低 3 位 selector `0x07`）。
     - **TX 时钟延时**（Shadow reg `0x1C`，selector `0x03` `CLK_CTL`）：
       1. 写 `reg 0x1C = (0x03U << 10)` 选择读 shadow `0x03`。
       2. 读 `val = mdio_read(0x1C)`。
       3. 取低 10 位数据 `data = val & 0x03FFU`，按 `phy_mode` 更新 bit 9（`RGMII_ID`/`RGMII_TXID` 置 `0x0200U`，否则清 `0x0200U`）。
       4. 写回 `reg 0x1C = 0x8000U | (0x03U << 10) | data`（显式强制 bit 15 写使能与 bits `[14:10]` selector `0x03`）。
   - 非 BCM54213PE PHY 保留固件默认 RGMII 延时，仅走标准 Clause 22。
3. **链路状态解析与 lwIP 联动**：
   - `BMSR`（`0x01`）双读判断 `LSTATUS`；up 时依次解析 `GBCR`/`GBSR`（1000M）与 `ANAR & ANLPAR`（100M/10M），状态变化时更新 `GEM_NCFGR`（`GBE`/`SPD`/`FD`）并打 `log_info`。
   - `poll_rx()` 在释放 `rx_lock` 后顺带执行：① 节流 1000 ms 链路刷新并调用 `net_device_set_link(dev, up)`；② 若 `tx_inflight > 0` 则在 `tx_lock` 下做一次轻量 `tx_reclaim_locked()`，加速释放已完成的 TX 槽位。
   - **跨线程内存序与宿主测试**：
     - `kernel/net/lwip.c` 发布 `ndev->adapter` 时改用 `__atomic_store_n(&ndev->adapter, nif, __ATOMIC_RELEASE)`。
     - `kernel/net/device.c` 的 `net_receive()` 与新增 `net_device_set_link(dev, up)` 均以 `__atomic_load_n(&dev->adapter, __ATOMIC_ACQUIRE)` 读取；`device.c` 引入 `"lwip/netif.h"`，并在 `net_device_set_link()` 中调用 `netif_set_link_up(nif)` / `netif_set_link_down(nif)`（`hosttests/mock/arch9/net_runtime.h` 同步补齐 `netif_set_link_down()`，使宿主测试同样执行真实调用路径）。

### 4.6 中断路径、`rp1_irq_release` 并发安全与错误恢复

1. **GEM ISR（`cadence_gem_irq`）**：
   - 读 `uint32_t isr = mmio_read32(GEM_ISR)`；若 `!inst->irq_clear_on_read && isr != 0U`，立即 `mmio_write32(GEM_ISR, isr)`（满足 `RP1_IRQ_LEVEL_HIGH` 电平中断先清源要求）。
   - 若 `(isr & GEM_INT_ENABLED_MASK) != 0U`：原子递增 `inst->irq_count`，调用 `sys_mbox_wake()`。
2. **加固 `rp1_irq.c` 与新增 `rp1_irq_release()`**：
   - **状态机扩展**：新增 `RP1_SLOT_RELEASING = 4`；`s_slots[src].state` 的发布与读取使用原子操作（`__ATOMIC_RELEASE` / `__ATOMIC_ACQUIRE`），`rp1_irq_trampoline()` 仅当 `state == RP1_SLOT_COMMITTED` 时调用 `slot->fn(slot->arg)`。
   - **修复 `abort_internal()`**：仅当 `s_uncommitted == slot` 时置 `s_uncommitted = NULL`，绝不误清其他驱动的 `RP1_SLOT_PREPARING`；且当 `s_fn_state == RP1_FN_OWNED`（已提交运行期）时，释放单个槽位**绝不**还原整卡 MSI-X 或 `s_msi_win`。
   - **GIC Active 静止校验**：在 `bcm2712_mip.c` 补齐 `bcm2712_mip_active()`（或扩展 `bcm2712_mip_clear_probe()` 检查 `st.pending == 0 && st.active == 0`）。`rp1_irq_release(struct rp1_irq *irq, bool device_mask_verified)` 在本地关中断（`irq_save`）下：
     1. 校验 `irq->state == RP1_SLOT_COMMITTED`，原子置 `irq->state = RP1_SLOT_RELEASING`。
     2. 走 `abort_internal()` 屏蔽 APB `ENABLE|TEST`、置 MSI-X vector `MASK`、禁能 MIP/GIC 路由并 `aarch64_rp1_irq_flush()`。
     3. 仅当 `gic_disabled && rp1_masked && device_mask_verified && !pba_pend && !mip_pending && !gic_active` 全部成立时，恢复保存的 APB/Table 项并释放 MIP 路由、清零槽位回归 `RP1_SLOT_FREE`；否则转入 `RP1_SLOT_QUARANTINED` 并返回 `-EIO`。
   - **探针关中断保护**：`rp1_eth.c` 调用 `rp1_irq_prepare()` 至 `commit/abort` 期间显式以 `irq_save/irq_restore` 包裹，确保 10 ms 探针不受本地 IRQ 抢占干扰。
3. **RX / TX 异常恢复**：
   - **RX 恢复**：`poll_rx()` 消费并补齐哨兵行后，若 `GEM_RSR & (BNA | OVR)` 置位则 W1C 清除。
   - **TX 致命错误完整恢复**：当 `GEM_TSR & (TUND | RLE | BEX | HRESP)` 置位时（在 `tx_lock` 内）：
     1. 写 `GEM_NCR |= GEM_NCR_THALT`，有界等待 `GEM_TSR & GEM_TSR_TGO == 0`（上限 2 ms）。
     2. 清 `GEM_NCR &= ~GEM_NCR_TE`。
     3. 将 TX 环全部 64 项重新初始化为 `TXCTRL_USED = 1`（slot 63 保留 `TXCTRL_WRAP`）并 `dc cvac` 全环，复位 `tx_head = tx_tail = tx_inflight = 0`。
     4. 重写 `GEM_TBQP = (uint32_t)tx_ring_pa`、`GEM_TBQPH = 0`，向 `GEM_TSR` 写全 1 清所有状态位。
     5. 重新置位 `GEM_NCR |= GEM_NCR_TE`，记录限频 `log_warn`。若步骤 1 超时，标记 `inst->tx_fault = true` 并返回 `-EIO` 停止后续提交。

### 4.7 并发模型、安全停机与隔离

1. **锁层级**（严格单向，禁止反向嵌套）：`op_lock`（仅保护门控计数，不持锁做 MMIO/网络调用）→ `rx_lock` / `tx_lock` / `mdio_lock` 三者互不嵌套。`poll_rx()` 释放 `rx_lock` 后再调用 `net_receive()`、周期链路刷新（`mdio_lock`）及可选轻量 TX 回收（`tx_lock`）。
2. **安全停机（`cadence_gem_stop`）**：
   - 仅允许 BSP 控制路径调用（非 BSP 返回 `-EPERM`）；`retired` 返回 `DEVICE_UNSAFE`；`reset_confirmed` 幂等返回 `0`。
   - `op_lock` 下置 `stopping = true`；若 `active_ops != 0` 返回 `-EAGAIN`。
   - 固定回滚顺序：
     1. 写 `GEM_IDR = 0xFFFFFFFFU`，校验 `device_mask_verified = ((mmio_read32(GEM_IMR) & GEM_INT_ENABLED_MASK) == GEM_INT_ENABLED_MASK)`（不依赖保留位读回为 1）。
     2. 若持有中断，调用 `irq_release(irq, device_mask_verified)`（或未提交时 `irq_abort`）；失败则置 `inst->retired = true`，**保留全部 DMA 页不释放**，返回 `DEVICE_UNSAFE`。
     3. 写 `GEM_NCR = GEM_NCR_THALT`，有界等待 `GEM_TSR & GEM_TSR_TGO == 0`（10 ms）且回读确认 `GEM_NCR & (RE | TE) == 0`；失败则置 `inst->retired = true`，**保留全部 DMA 页不释放**，返回 `DEVICE_UNSAFE`。
     4. 确认静止后释放全部 66 页 DMA 内存（2 页环 + 64 页缓冲），置 `reset_confirmed = true`，返回 `0`。

### 4.8 子系统注册与构建接线

- `rp1_eth.c` 在 `OS01_HAS_NET` 为真时使用 UDM `platform_driver`（`"os01,rp1-eth"`），经 `SUBSYS_INITCALL` 注册为 `"rp1-eth"`（`SUBSYS_PHASE_STORAGE`、依赖 `{"device-boot"}`、`SUBSYS_FLAG_OPTIONAL`）；`OS01_HAS_NET == 0` 时仅编译 `aarch64_rp1_eth_prepare()` 空桩（返回 `0`），零网络符号依赖。
- `kernel/Makefile` 在公共 `NEUTRAL_KERNEL_C_SOURCES` 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块中加入 `driver/cadence_gem.c`，双架构产品内核同时编译、`KERNEL_SELFTEST=1` 自动排除。

## 5. 测试与验收策略

### 5.1 宿主测试（`hosttests/`）

按 `docs/testing/testing-policy.md` 登记 `@os01-test` 与 `config/test-scenarios.json`：

1. **`test_aarch64_rp1_eth_dtb.c`**：
   - `raspberrypi,rp1-gem` 与旧版 `cdns,macb` 解析、`local-mac-address` / `mac-address` / 畸形 MAC、`#size-cells = 0` 下直接子 PHY 与 `mdio/ethernet-phy@1` 解析、`phy-mode`、非 RPi 5 返回 `-ENODEV`、多启用节点返回 `-EINVAL`、越界 `reg`、缺失 `interrupts` 退回 `irq_valid = false`。
   - 共享 `aarch64_rp1_pcie_decode_bar1_dma()` 的 32 位与 64 位 BAR0 偏移分支、越界 BAR1、非恒等映射及 DMA 上限截断校验。
2. **`test_cadence_gem.c`**（Mock MMIO + Mock DMA + Mock PHY + Mock IRQ）：
   - 探测校验：`GEM_USRIO == 0x3`、`DCFG1.DBWDEF`（1/2/4）→ `NCFGR.DBW`（0/1/2）映射、`IRQCOR=1` 与 `IRQCOR=0` 两种中断清零模式、多队列 `IDR_Q(1..7)` 屏蔽、`DminLine > 64` 拒绝探测（`-ENOTSUP`）。
   - **RX 缓存行批量哨兵不变量**：注入 1..200 帧（跨 8 槽边界与 64 槽回绕），验证消费期零写硬件缓存行、每 8 帧 `dc cvac` 哨兵行、`GEM_POLL_BATCH=16` 分批递交、短帧/超长帧/非 `SOF|EOF` 丢弃、`BNA`/`OVR` 恢复。
   - **TX 同缓存行独占与错误恢复**：同缓存行未完成时短轮询后快失败返回 `-EBUSY`（不脏写缓存行）、跨缓存行 2 帧并发、短帧补零至 60 B、`TUND`/`HRESP` 触发完整 TX 环重置并恢复正常发包。
   - **MDIO / PHY 与 `net_device_set_link()`**：BCM54213PE `0x18`（含低 3 位 `0x07` selector）与 `0x1C`（含 `0x03<<10` selector）写回校验、1000M/100M/10M 切换与 `netif_set_link_up` / `netif_set_link_down` 双向验证。
   - **安全停机与隔离**：`GEM_IMR` 保留位为 `0` 时 `stop()` 正常释放全部 66 页；`irq_release` 失败或 `TGO` 超时返回 `DEVICE_UNSAFE` 且保留全部 66 页。
3. **`test_aarch64_rp1_irq.c`**（扩展）：
   - `rp1_irq_release()` 正常释放 `RP1_SLOT_COMMITTED`、与另一 `RP1_SLOT_PREPARING` 共存不破坏 `s_uncommitted`、不影响已提交的其他槽位与 `s_fn_state`/`s_msi_win`、GIC `st.active == 1` 时拒绝释放并隔离为 `RP1_SLOT_QUARANTINED`。

### 5.2 构建、静态审计与 QEMU 回归

- `make regen-test-catalog && make check-scenarios`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi`
- `for p in qemu-virt rpi5 dragon-q8b; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel build/aarch64-clang/uefi/BOOTAA64.EFI; done`
- `make test-static`、`qemutests/aarch64_network_e2e.py`、`qemutests/aarch64_systest.py`。

### 5.3 RPi 5 真机验收标准

1. 串口日志确认：`[rp1-eth]` 识别 RP1 BAR1 + `eth_cpu_pa = 0x1f00100000`、OTP `local-mac-address`、BCM54213PE PHY（addr=1）、`rp1-irq-msix` 源 `6` 探针 `probe=ok`、`net: registered eth0`、`link up speed=1000 duplex=full`。
2. lwIP DHCP 获取局域网 IPv4，双向 ICMP ping 零丢包，`/proc/netstat` 显示 `irq_count` 随收包递增。
3. 持续大流量传输（≥ 10 MiB TCP/SSH 数据流）无缓存行损坏、无 `BNA`/`OVR`/`TXERR` 永久卡死。
4. 拔插网线后日志记录 `link down` → `link up` 并自动恢复连通。

## 6. 风险与后续演进

1. **RPi 5 硬件修订版 PHY 差异**：若单板采用非 BCM54213PE PHY（如 rev 1.7 MxL86110），标准 Clause 22 完成协商，RGMII-ID 延时沿用固件配置；后续可按 PHYID 增量补充。
2. **TX 高并发小包吞吐**：当前无 `MAIR_EL1` 改动下全环最大在途 TX 为 2 帧；若裸机压测小包吞吐成为瓶颈，可在 `MAIR_EL1` 增设 `Normal-NC` 并将 2 页描述符环映射为非缓存，无需改动协议层接口。
3. **无 UEFI 固件时钟/复位路径**：未来脱离 UEFI 引导时，另立最小 RP1 clock/GPIO 复位模块补齐 `RP1_CLK_ETH`（125 MHz）与 GPIO32 PHY 解复位。
