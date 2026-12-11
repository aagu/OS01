# Radxa Dragon Q8B 板载双 2.5GbE 网卡（QPS615 / TC9564 + XGMAC v3.01a + QCA8081）驱动设计方案

**状态**：已评审通过（APPROVE）
**日期**：2026-12-11
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=dragon-q8b`，OS01 内核）；XGMAC 与 TC956x 驱动核心保持架构中立，x86_64 承担编译覆盖与宿主测试
**关联文档**：[Dragon Q8B ACPI MCFG 设计方案](2026-12-05-dragon-q8b-acpi-mcfg-design.md) · [RPi 5 RP1 Cadence GEM 网卡设计方案](2026-12-09-rpi5-rp1-macb-nic-design.md) · [boot_context v6 TLV 扩展设计方案](2026-12-05-boot-context-ext-tlv-design.md)

## 1. 目标、非目标与设计原则

### 1.1 目标

1. **打通 Dragon Q8B ACPI 平台 PCIe BAR 翻译与早映射闭环**：在不引入完整 ACPI DSDT/SSDT AML `_CRS` 解释器的前提下，通过 UEFI `EFI_PCI_IO_PROTOCOL->GetBarAttributes()` 收集白名单 PCIe 设备的固件 BAR 资源（PCI 地址、CPU 物理地址、长度与空间类型），经 `boot_ext` 可选 TLV（`BOOT_EXT_A64_PCI_BARS`）传给内核，使 `acpi_init_platform()` 填充 `aarch64_pcie_topology` 的 `ranges[]`、`aarch64_pcie_prepare()` 在 VMM gate 关闭前预映射 TC956x BAR0/BAR4 并接入 `aarch64_pci_prepared_bar_size()`，解除当前 Q8B 上非零 BAR 必然触发 `DEV_FAILED` 阻止驱动绑定的阻塞。
2. **实现架构中立的 Synopsys DesignWare XGMAC v3.01a 核心驱动**：新增 `kernel/include/driver/dwxgmac.h` 与 `kernel/driver/dwxgmac.c`，封装 MAC/MTL/DMA 初始化（含 `XGMAC_RXQ_CTRL0` 队列使能、`RBSZ << 1`、XGMAC 3.01a `XGMAC_OWRQ = 3` 勘误）、64 位 DMA 地址翻译钩子、Clause 22 / Clause 45 MDIO（含 `MII_XGMAC_SADDR`）、缓存行安全 RX/TX 描述符环与 `struct net_device_ops` 接线，纳入双架构公共 `NEUTRAL_KERNEL_C_SOURCES`。
3. **实现 Qualcomm QPS615 / Toshiba TC956x PCIe 网卡驱动**：新增 `kernel/include/driver/tc956x_net.h` 与 `kernel/driver/tc956x_net.c`，通过 `PCI_DRIVER_DECLARE(tc956x_pci_driver)` 匹配 PCIe 端点 `VID=0x1179, DID=0x0220`（PF0 = eMAC0，PF1 = eMAC1），完成 BAR0 TAMAP AXI4→PCIe 64 GiB 地址翻译、BAR4 SFR 时钟/复位、内部 GPIO 0/1 PHY 复位、规避 Q8B 1G 链路死锁的 `EMAC_CTL.SP_SEL` 预配置、PMATOP 初始化、XPCS 间接视口（SGMII / 2500BASE-X）配置及 Qualcomm QCA8081（`0x004d.d101`，MDIO `0x1c`）PHY 链路协商与动态速率切换。
4. **以 `NIC_POLL` 模式优先落地并接入 lwIP**：鉴于 Q8B（SC8280XP）当前仅有 GICv3 SPI/PPI 驱动、尚无 GICv3 ITS（LPI）与 ACPI `IORT` 支持，本期将 TC956x `MSIGEN` 保持屏蔽并以 `NIC_POLL` 模式注册 `eth0`/`eth1` 接入 OS01 现有 lwIP IPv4 栈（DHCP / 静态回退 / TCP / UDP / Dropbear SSH / `ospkg`），预留后续 ITS 中断升级点。
5. **非一致 DMA 安全、驱动边界合规、无回归**：不修改 `MAIR_EL1` 或直接映射页表；全程通过架构中立 `<arch/cache.h>` 与 `alloc_4k_page_in_range(0ULL, 1ULL << 36)` 满足非一致 DMA 与 `driver_model_boundary_audit.py` 边界规则；通过 4 描述符（64 B 整缓存行）哨兵轮转批补与 TX 同缓存行独占提交消除缓存行竞争；保持 `qemu-virt`、`rpi5`、`dragon-q8b` 三平台构建及宿主测试全绿。

### 1.2 非目标（本期明确不做）

- 不实现 GICv3 ITS / LPI、ACPI `IORT` 或 DSDT/SSDT AML `_CRS`/`_PRT` 解释器。
- 不修改 AArch64 `MAIR_EL1` 或新增 `Normal-NC` 页表分配器。
- 不实现多队列（仅使用 Queue 0 / Channel 0，Queue 1..7 保持禁用与中断屏蔽）、TSO/LRO、硬件校验和卸载、Jumbo 帧（> 1500 MTU）、AVB/TSN/PTP、IEEE 802.3az EEE 或 Wake-on-LAN。
- 不改动 QPS615 上游 PCIe Switch（`1179:0623`）电源/I2C 配置：依赖 Q8B UEFI BIOS 已完成的 `pcie3a` 链路训练与 QPS615 上电枚举。

### 1.3 设计原则

- **硬件事实驱动**：所有寄存器偏移、位域、时钟分频、PHY 复位时序与勘误均核对 Linux `dwmac-tc956x.c`、`tc956x_pci.c`、`gpio-tc956x.c`、`dwxgmac2.h`/`dwxgmac2_dma.c`、`stmmac_mdio.c`、`pcs-xpcs.c`、`qca808x.c`、`sc8280xp-radxa-dragon-q8b.dts` 及 `armbian/build#10683`。
- **零未校验 MMIO 与严格边界**：UEFI 传入的每条 BAR 记录须通过空间类型、溢出、非零长度校验，以及内核 `aarch64_boot_mmio_map()` 的 PA 上界、Boot Block 与 UEFI RAM 冲突检查。
- **栈帧、LLP64 与驱动模型边界合规**：严格满足 AArch64 `-Wframe-larger-than=512` 栈帧审计、`posix-uefi` LLP64 约束（共享头不使用 `UINT16_C`，地址运算使用 `uint64_t` / `UINT64_C`）与 `driver_model_boundary_audit.py`（`kernel/driver/` 中严禁 `#ifdef __aarch64__` 或直接包含 `arch/aarch64/*`）。
- **安全停机优先**：`stop()` 或探测失败回滚时，确认 DMA TX/RX 均已静止后才释放 DMA 页；若无法确认静止，保留 DMA 页、标记 `retired` 并返回 `DEVICE_UNSAFE`。

## 2. 硬件与源码现状核实

### 2.1 Radxa Dragon Q8B 板载网卡硬件拓扑

1. **PCIe 拓扑**（`sc8280xp-radxa-dragon-q8b.dts`）：
   - 挂载于 SC8280XP `pcie3a`（MMIO32 `0x34300000..0x35ffffff`，MMIO64 `0x480000000..0x4bfffffff`，PCI 与 CPU 恒等映射）。
   - 经 QPS615 / Toshiba TC9563 PCIe Gen3 Switch（`VID=0x1179, DID=0x0623`）内部下游端口接入内部端点（`VID=0x1179, DID=0x0220`）：
     - **Function 0 (`PF0`)**：eMAC0 + 芯片级共享资源（BAR0 TAMAP、BAR4 SFR 时钟/复位、内置 GPIO 控制器）。
     - **Function 1 (`PF1`)**：eMAC1（共享 PF0 管理的 TAMAP/时钟/复位/GPIO，拥有各自独立映射的 BAR4 SFR）。
2. **BAR 布局**（`tc956x_pci.c`）：
   - **BAR0 (`PCI_BAR_BRIDGE_CONFIG`)**：桥接与 TAMAP 寄存器，`ATR_AXI4_SLV0` 位于 `+0x0800`（4 组 × `0x20` 步长）。
   - **BAR4 (`PCI_BAR_SFR`)**：片上 SFR 空间（至少 512 KiB 窗口）：
     - `+0x0000`：`NCID`（芯片与版本 ID，`rev_id = val & 0xFF`）
     - `+0x1004 / +0x100C`：`CLKCTRL0`（MAC0 与芯片级）/ `CLKCTRL1`（MAC1）
     - `+0x1008 / +0x1010`：`RSTCTRL0`（MAC0 与芯片级）/ `RSTCTRL1`（MAC1）
     - `+0x1070 / +0x1074`：`EMAC_CTL`（MAC0 / MAC1）
     - `+0x1200..+0x1214`：内部 GPIO（`IN0=0x1200`, `EN0=0x1208` [0=out,1=in], `OUT0=0x1210`）
     - `+0xF000 / +0xF100`：`MSIGEN`（MAC0 / MAC1，`MSI_OUT_EN=+0x00`）
     - `+0x40000 / +0x48000`：Synopsys XGMAC v3.01a（MAC0 / MAC1，含 `+0x3A00` XPCS 间接视口、`+0x4000` PMATOP）
3. **双 Qualcomm QCA8081 2.5G PHY**（`sc8280xp-radxa-dragon-q8b.dts`、`qca808x.c`）：
   - 两口均接 QCA8081（`PHYID1=0x004d`, `PHYID2=0xd101`），各自挂在所属 eMAC 的 MDIO 总线地址 **`0x1c`**。
   - PHY 复位信号由 QPS615 内部 GPIO 控制：**Port 0 = GPIO 0**、**Port 1 = GPIO 1**，低有效，解复位后须等待 **`70 ms`**（`reset-deassert-us = <70000>`）。
   - QPS615 无 EEPROM 存储固定 MAC 地址，驱动须支持读取已有 MAC 寄存器或生成确定性本地管理单播 MAC。
4. **已知硬件勘误与板级坑点**：
   - **TAMAP 64 GiB DMA 偏置**：eMAC 内部 AXI 总线访问 PCIe 内存须经 BAR0 `ATR_AXI4_SLV0` 翻译（`SRC = 0x10_0000_0000ULL` → `TRSL = 0x0ULL`，`ATR_SIZE = 35` 即 `2^36 = 64 GiB`），因此所有写入 XGMAC 描述符环基址寄存器与描述符 `des0/des1` 的 DMA 地址均须加上 `0x10_0000_0000ULL`。
   - **XGMAC 3.01a RX 环长度勘误**：写 `XGMAC_DMA_CH_RxDESC_RING_LEN(ch)` 时，必须将 `XGMAC_OWRQ`（bits `[25:24]`）设为 `3`（将未完成写请求数从默认 4 降至 3）。
   - **Q8B 1G 链路无法协商坑点（`armbian/build#10683`）**：`EMAC_CTL.SP_SEL` 复位值既非 SGMII 亦非 2500BASE-X；必须在 `tc956x_pma_init()` 和释放 `MAC_RESET_XPCS` **之前**预先写入有效 `SP_SEL`（默认 `SP_SEL_SGMII_1000M = 5`），否则冷启动直连千兆交换机时 SGMII 带内自协商永远无法完成。

### 2.2 OS01 现有基础设施缺口

1. **ACPI 路径 `range_count == 0` 与 `can_size_bar == false`**：`kernel/arch/aarch64/platform/dtb.c:293` 在 `acpi_init_platform()` 中将所有 MCFG root 的 `range_count` 置 `0`，导致 `kernel/bus/pci/core.c` 翻译非零 BAR 返回 `-ENOENT` 并置 `DEV_FAILED` / `enum_error = true`，阻断 `pci_bind_all()`；同时 `aarch64_pci_can_size_bar()` 在 Q8B 上返回 `false`，必须通过 `aarch64_pci_prepared_bar_size()` 提供由 `BOOT_EXT_A64_PCI_BARS` 传入的 BAR 长度，否则 `pdev->bars[0/4].size` 为 `0` 将导致 `pci_bar_window()` 边界检查失效。
2. **AArch64 VMM gate 闭合后无动态 MMIO 映射**：`aarch64_pcie_prepare()`（`kernel/arch/aarch64/bus/pci.c`）在 VMM gate 关闭前仅预映射 `MMIO32` root 窗口、xHCI BAR0 与 bochs-display BAR0；TC956x 的 BAR0/BAR4（尤其是位于 `0x4_8000_0000` 的 MMIO64 窗口）需要显式预映射才能被 `pci_map_bar_mmio()` 安全返回。
3. **跨架构非一致 DMA 与 `arch_pci_device_ready()`**：`arch_pci_device_ready()` 当前仅识别 QEMU xHCI（`0x1b36:0x000d`）；需扩展支持已预映射 BAR0/BAR4 的 TC956x 设备。同时 `kernel/include/arch/cache.h` 已提供架构中立的 `arch_flush_dcache()` / `arch_flush_inval_dcache()` / `arch_inval_dcache()`，仅需为 `x86_64` 补齐 `arch_dcache_line_bytes()` 内联返回 `64U`，供中立驱动直接调用而无需 `#ifdef __aarch64__`。

## 3. 总体架构与模块清单

```
┌──────────────────────────────────────────────────────────────────────┐
│                   lwIP 统一适配层 (kernel/net/)                       │
│   net_device_register / net_receive / net_device_set_link / NIC_POLL │
└─────────────────────────────────┬────────────────────────────────────┘
                                  │ struct net_device_ops
┌─────────────────────────────────▼────────────────────────────────────┐
│  kernel/driver/dwxgmac.c  (新增, 架构中立 Synopsys XGMAC v3.01a 核心) │
│  • MAC/MTL/DMA v3.01a (RXQ_CTRL0、RBSZ<<1、OWRQ=3、64位地址翻译)      │
│  • 4-desc 64B 哨兵轮转整行 RX 批补与 TX 同缓存行独占提交              │
│  • Clause 22 / Clause 45 MDIO (含 SADDR)、安全静止与 DEVICE_UNSAFE    │
└─────────────────────────────────┬────────────────────────────────────┘
                                  │ struct dwxgmac_platform_ops
┌─────────────────────────────────▼────────────────────────────────────┐
│  kernel/driver/tc956x_net.c  (新增, 架构中立 QPS615/TC956x PCI 驱动)  │
│  • PCI_DRIVER_DECLARE 匹配 1179:0220，PF0/PF1 共享芯片态              │
│  • BAR0 TAMAP (0x10_0000_0000 -> 0x0, 64GiB)、CLK/RST、GPIO 0/1 复位  │
│  • EMAC_CTL.SP_SEL 预配置、PMATOP、XPCS 间接视口、QCA8081 PHY 状态机  │
└─────────────────────────────────┬────────────────────────────────────┘
                                  │ pci_map_bar_mmio / <arch/cache.h>
┌─────────────────────────────────▼────────────────────────────────────┐
│  AArch64 UEFI + PCIe 基础设施 (boot_ext.h / boot.c / dtb.c / pci.c)   │
│  • UEFI EFI_PCI_IO_PROTOCOL->GetBarAttributes() -> BOOT_EXT_PCI_BARS │
│  • acpi_init_platform() 合成 root ranges[]                            │
│  • aarch64_pcie_prepare() 预映射 TC956x BAR0/BAR4 + prepared_bar_size│
└──────────────────────────────────────────────────────────────────────┘
```

| 文件 | 操作 | 职责 |
|---|---|---|
| `shared/include/arch/aarch64/boot_ext.h` | 修改 | 新增 `BOOT_EXT_A64_PCI_BARS`（type 4, rev 1）零填充 32 B 结构体、`_Static_assert`、校验与读取内联函数 |
| `boot/uefi/arch/aarch64/boot.c` | 修改 | 扩展 `q8b_efi_pci_io_protocol`（slot 16 `get_bar_attributes`），采集白名单 PCI 设备 MMIO BAR 并写入 `BOOT_EXT_A64_PCI_BARS` |
| `kernel/arch/aarch64/platform/dtb.c` | 修改 | 在 `acpi_init_platform()` 解析 `BOOT_EXT_A64_PCI_BARS`，按 `(domain, space, offset)` 聚合填充 `s_pcie_topology.roots[].ranges[]` |
| `kernel/arch/aarch64/bus/pci.c` | 修改 | 在 `aarch64_pcie_prepare()` 新增 `noinline` `pcie_prepare_tc956x_bars()`，从 `BOOT_EXT_A64_PCI_BARS` 获取 BAR0/BAR4 尺寸并预映射，接线 `aarch64_pci_prepared_bar_size()`、`aarch64_pci_map_mmio()` 与 `arch_pci_device_ready()` |
| `kernel/include/arch/cache.h` | 修改 | 为 `__x86_64__` 补齐 `static inline uintptr_t arch_dcache_line_bytes(void) { return 64U; }`，使中立驱动零 `#ifdef` 调用缓存维护接口 |
| `kernel/include/driver/dwxgmac.h` | 新增 | XGMAC v3.01a 寄存器/描述符常量、`dwxgmac_platform_ops`、`dwxgmac_config`、`dwxgmac_dev` 公共 API |
| `kernel/driver/dwxgmac.c` | 新增 | 架构中立 Synopsys XGMAC v3.01a 核心驱动（DMA/MTL/MAC/MDIO/缓存行哨兵轮转环/停机隔离） |
| `kernel/include/driver/tc956x_net.h` | 新增 | TC956x/QPS615 桥接/SFR/XPCS/PMATOP/QCA8081 常量及测试可注入接口 |
| `kernel/driver/tc956x_net.c` | 新增 | TC956x PCI 驱动（`PCI_DRIVER_DECLARE(tc956x_pci_driver)` 匹配 `1179:0220`）、PF0/PF1 协调、TAMAP、GPIO PHY 复位、PMATOP/XPCS/QCA8081 链路管理 |
| `kernel/Makefile` | 修改 | 在 `NEUTRAL_KERNEL_C_SOURCES` 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 块加入 `driver/dwxgmac.c` 与 `driver/tc956x_net.c` |
| `hosttests/cases/test_boot_ext_tlv.c` | 修改 | 新增 `BOOT_EXT_A64_PCI_BARS` 打包/校验/异常截断单测 |
| `hosttests/cases/test_dwxgmac.c` | 新增 | 宿主测试：XGMAC 复位/`RXQ_CTRL0`/`RBSZ<<1`/`OWRQ=3`/TAMAP 偏置/4-desc 哨兵轮转 RX 批补/TX 提交回收/MDIO `SADDR`/停机 `DEVICE_UNSAFE` |
| `hosttests/cases/test_tc956x.c` | 新增 | 宿主测试：TAMAP 配置、PF0/PF1 顺序与逆序探测、GPIO 复位时序、EMAC_CTL 预配置、XPCS 视口 SGMII/2500BASE-X 切换与 QCA8081 `bits [9:7]` 1G/2.5G 链路状态机 |

（注：`boot/uefi/Makefile` 的 `UEFI_LAYOUT_HEADERS` 与 `mk/components/uefi.mk` 的 `UEFI_BOOT_INPUTS` 已跟踪 `shared/include/arch/aarch64/boot_ext.h`，无需修改 UEFI Makefile。）

## 4. 详细设计

### 4.1 UEFI PCI BAR 资源采集与 `BOOT_EXT_A64_PCI_BARS`

1. **共享 TLV 契约（`shared/include/arch/aarch64/boot_ext.h`）**：
   - 新增 `#define BOOT_EXT_A64_PCI_BARS BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 4u)`、`#define BOOT_PCI_BARS_MAX 64u`。
   - 空间常量：`BOOT_PCI_BAR_SPACE_MMIO32 = 1u`、`BOOT_PCI_BAR_SPACE_MMIO64 = 2u`（与 `PCI_SPACE_MMIO32/64` 显式映射，避免跨层枚举值隐式耦合）。
   - 数据结构（全部定长无指针、零隐式尾部填充，严格遵守 `posix-uefi` LLP64，常量使用 `UINT64_C` 而非 `UINT16_C`）：
     ```c
     struct boot_pci_bar_entry {
         uint64_t pci_addr;
         uint64_t cpu_addr;
         uint64_t size;
         uint16_t domain;
         uint8_t  bus;
         uint8_t  slot;
         uint8_t  fn;
         uint8_t  bar_idx;      /* 0..5 */
         uint8_t  space;        /* BOOT_PCI_BAR_SPACE_MMIO32 / MMIO64 */
         uint8_t  flags;        /* bit 0: prefetchable */
     }; /* 24 + 2 + 6 = 32 bytes exact, zero implicit padding */

     struct boot_pci_bars_info {
         uint32_t count;
         uint32_t reserved;
         struct boot_pci_bar_entry entries[BOOT_PCI_BARS_MAX];
     }; /* 8 + 64 * 32 = 2056 bytes */

     struct boot_ext_pci_bars {
         struct boot_ext_header hdr;
         struct boot_pci_bars_info info;
     }; /* 16 + 2056 = 2072 bytes */
     ```
   - 配套编译期断言：`_Static_assert(sizeof(struct boot_pci_bar_entry) == 32u, ...)`、`_Static_assert(sizeof(struct boot_pci_bars_info) == 2056u, ...)`、`_Static_assert(sizeof(struct boot_ext_pci_bars) == 2072u, ...)`。
   - 校验规则（`aarch64_pci_bars_get()` 及 `aarch64_boot_ext_check_required_at()`）：
     - 允许出现 0 或 1 次；`hdr->rev == 1u`、`hdr->size == sizeof(struct boot_ext_pci_bars)`、`info.count <= BOOT_PCI_BARS_MAX`。
     - 每条记录须满足：`slot < 32 && fn < 8 && bar_idx < 6`、`space` 为 MMIO32/MMIO64、`size != 0`、`pci_addr <= (~UINT64_C(0)) - size`、`cpu_addr <= (~UINT64_C(0)) - size`。
   - 标志位设为可选（`flags = 0`），不破坏旧内核兼容。

2. **UEFI 侧采集（`boot/uefi/arch/aarch64/boot.c`）**：
   - 在 `struct q8b_efi_pci_io_protocol` 补齐函数槽位：
     - slot 14：`get_location`
     - slot 15：`attributes`（占位指针）
     - slot 16：`get_bar_attributes(void *This, uint8_t BarIndex, uint64_t *Supports, void **Resources)`
   - 在 `q8b_collect_pci_allowlist()` 遍历 `EFI_PCI_IO_PROTOCOL` 句柄时，对每个通过 BDF 校验的设备遍历 `bar_idx = 0..5`：
     - 调用 `pci->get_bar_attributes(pci, bar_idx, &supports, &res)`；若失败或 `res == NULL` 跳过；调用后必须 `BS->FreePool(res)`。
     - 解析 ACPI 2.0 QWORD Address Space Descriptor：校验 `b[0] == 0x8A`、`le16(b+1) == 43u`、`b[3] == 0`（Memory Resource）。
     - 按 EDK2 `PciIoGetBarAttributes` 约定提取：`cpu_addr = addr_min = le64(b+14)`、`addr_trans = le64(b+30)`、`addr_len = le64(b+38)`、`pci_addr = addr_min + addr_trans`（Q8B 上 `addr_trans == 0`，恒等映射；校验 `addr_len != 0`、`cpu_addr <= (~UINT64_C(0)) - addr_len`、`pci_addr <= (~UINT64_C(0)) - addr_len`）。
     - `space` 根据 `pci_addr + addr_len <= UINT64_C(0x100000000)` 判定 `MMIO32`，否则 `MMIO64`（若为 64 位 BAR，读配置空间 BAR 低 32 位 bit `[2:1] == 0x2` 时跳过紧随其后的高 32 位槽 `bar_idx + 1`）。
   - 使用 `static struct boot_pci_bars_info` 避免 UEFI 栈膨胀，追加至 `boot_ext` 流（`flush_handoff_caches()` 自动覆盖整段 `ext` 页）。

3. **内核 ACPI 拓扑合成、BAR 预映射与 `prepared_bar_size` 接线（`dtb.c` & `pci.c`）**：
   - 在 `dtb.c:acpi_init_platform()` 中，读取 `BOOT_EXT_A64_PCI_BARS`；对每个属于已入表 root `domain` 的 BAR，按 `(space, translation_delta = cpu_addr - pci_addr)` 归并扩展对应 root 的 `ranges[k]`：仅当与已有同 `(space, delta)` range 相邻或间隔 `<= 16 MiB` 时才合并（避免把 UEFI RAM 或 Boot Block 囊括进宽间隔 range 导致后续 `aarch64_boot_mmio_map()` 冲突），否则单独占一条 range；若超过 `AARCH64_PCIE_MAX_RANGES`（8）则打印告警并保留已收录条目。由此 `aarch64_pci_translate_resource()` 对已采集设备的 BAR 均返回 `0` 与正确 `cpu_addr`。
   - 在 `pci.c:aarch64_pcie_prepare()` 中，新增 `static __attribute__((noinline)) void pcie_prepare_tc956x_bars(...)`（守住 512 B 栈帧上限）：
     - 直接遍历 `s_pci_allowlist[]` 中属于 `ready->domain` 的所有 BDF（**注意**：TC956x 位于 QPS615 Switch 之后的二级总线如 `bus 5`，绝不能像 xHCI 那样只扫 `bus_start`！），读取 `VID/DID` 匹配 `0x1179:0x0220`。
     - 对匹配的 PF0/PF1，针对 `bar_idx = 0`（桥接/TAMAP）与 `bar_idx = 4`（SFR，预期 `>= 0x80000`）：
       1. 从 `BOOT_EXT_A64_PCI_BARS` 查找与 `(domain, bus, slot, fn, bar_idx)` 精确匹配的条目以获取固件 BAR 长度 `size`（因 Q8B 上 `aarch64_pci_can_size_bar()` 返回 `false`，不能调用 `pci_probe_bar_size()`）；
       2. 与配置空间解码出的 BAR 基址交叉校验（一致才接受），调用 `aarch64_pci_translate_resource()` 验证 `cpu_addr`；
       3. 调用 `pcie_map_device_window_2m()` 预映射为 `Device-nGnRnE`（单 BAR 预映射上限 16 MiB），记录 `(domain, bus, slot, fn, bar_idx, cpu_addr, size, vaddr)` 至静态 `s_tc956x_bar_windows[]` 表（最多 16 条，覆盖多颗 QPS615 双端口 × 2 BAR）。
     - 扩展 `aarch64_pci_prepared_bar_size()`：命中 `s_tc956x_bar_windows[]` 时返回对应 `size`，使 `pci_decode_standard_bars()` 填充正确的 `pdev->bars[0/4].size`，保证 `pci_map_bar_mmio()` 中的 `pci_bar_window()` 边界校验生效。
     - 扩展 `aarch64_pci_map_mmio()`：当 `ready->ranges[]` 未命中 `mapped`（例如 MMIO64 BAR）时，查表 `s_tc956x_bar_windows[]` 返回已预映射的内核虚拟地址。
     - 扩展 `arch_pci_device_ready()`：对 `1179:0220` 检查其 BAR0 与 BAR4 均在 `s_tc956x_bar_windows[]` 中已预映射。

### 4.2 Synopsys XGMAC v3.01a 架构中立核心（`dwxgmac.c`）

#### 4.2.1 关键寄存器与描述符模型

| 寄存器 / 字段 | 偏移 | 关键配置 |
|---|---|---|
| `XGMAC_TX_CONFIG` | `0x0000` | `JD`(bit 16), `TE`(bit 0), `SS`(31:29): `2500_GMII=2`, `1000_GMII=3`, `100_MII=4`, `10_MII=7` |
| `XGMAC_RX_CONFIG` | `0x0004` | `GPSL=1522`(29:16), `WD`(bit 7), `GPSLCE`(bit 6), `CST`(bit 2), `ACS`(bit 1), `RE`(bit 0) |
| `XGMAC_PACKET_FILTER` | `0x0008` | 写 `0`（接收单播 MAC0 + 广播，关闭混杂 `PR` 与全部组播 `PM`） |
| `XGMAC_RXQ_CTRL0` | `0x00A0` | **`RXQ0EN = 0x2`（bits `[1:0]`，DCB/Generic 使能）**，否则 MAC 复位后丢弃所有 RX 帧 |
| `XGMAC_VERSION` | `0x0110` | `SNPSVER = val & 0xFF`（XGMAC 3.01a 为 `0x31`） |
| `XGMAC_MDIO_ADDR` / `DATA` / `C22P` | `0x0200`/`0x0204`/`0x0220` | `C22P = 1U << phyaddr`（C22）或清零该位（C45）；`DATA` 含 `BUSY(22)`, `CR(21:19)=0`（div 62 @ 125 MHz）, **`SADDR(18)=1`**（单命令模式必设）, `CMD(17:16)`（`1=WR, 3=RD`） |
| `XGMAC_ADDR0_HIGH` / `LOW` | `0x0300`/`0x0304` | `HIGH = (1U << 31) \| (mac[5] << 8) \| mac[4]`，`LOW = mac[0..3]` 小端 |
| `XGMAC_MTL_OPMODE` | `0x1000` | 写 `0`（单队列默认严格优先级） |
| `XGMAC_MTL_RXQ_DMA_MAP0` | `0x1030` | 写 `0`（RX Queue 0 映射至 DMA Channel 0） |
| `XGMAC_MTL_TXQ_OPMODE(0)` | `0x1100` | `TQS=31`(25:16, 8 KiB), `TXQEN=2`(3:2, enable), `TSF=1`(bit 1, store-and-forward) |
| `XGMAC_MTL_RXQ_OPMODE(0)` | `0x1140` | `RQS=31`(25:16, 8 KiB), `RSF=1`(bit 5, store-and-forward) |
| `XGMAC_DMA_MODE` | `0x3000` | `SWR`(bit 0) 软复位，超时 10 ms 轮询清零 |
| `XGMAC_DMA_SYSBUS_MODE` | `0x3004` | `WR_OSR_LMT=31`(29:24), `RD_OSR_LMT=31`(21:16), `EAME=1`(bit 11, 64位扩展地址), `BLEN4..256` |
| `XGMAC_DMA_CH_CONTROL(0)` | `0x3100` | `PBLx8=1`(bit 16) |
| `XGMAC_DMA_CH_TX_CONTROL(0)` | `0x3104` | `TxPBL=32`(21:16), `OSP=1`(bit 4), `TXST`(bit 0) |
| `XGMAC_DMA_CH_RX_CONTROL(0)` | `0x3108` | `RxPBL=32`(21:16), **`RBSZ = (2048U << 1)`（bits `[14:1]`，即 `0x1000`，`XGMAC_RBSZ_SHIFT = 1`）**, `RXST`(bit 0) |
| `XGMAC_DMA_CH_Tx/RxDESC_HADDR/LADDR(0)` | `0x3110..0x311C` | 经 `dma_addr_xlat(pa)` 翻译后的 64 位环基址 |
| `XGMAC_DMA_CH_Tx/RxDESC_TAIL_LPTR(0)` | `0x3124`/`0x312C` | 翻译后尾指针低 32 位（环为 4 KiB 对齐 1 KiB 大小，永不跨 4 GiB 边界） |
| `XGMAC_DMA_CH_TxDESC_RING_LEN(0)` | `0x3130` | `RING_SIZE - 1`（`63`） |
| `XGMAC_DMA_CH_RxDESC_RING_LEN(0)` | `0x3134` | **`(RING_SIZE - 1) \| (3U << 24)`**（XGMAC 3.01a `XGMAC_OWRQ=3` 勘误） |
| `XGMAC_DMA_CH_INT_EN(0)` | `0x3138` | `0`（`NIC_POLL` 模式屏蔽所有 DMA 中断） |

#### 4.2.2 缓存行安全 RX/TX 描述符协议（64 字节缓存行哨兵轮转）

- 描述符尺寸：16 字节（`des0..des3`），`RING_SIZE = 64`（1024 B = 16 条 64 B 缓存行，每条缓存行恰含 **4 个描述符**）。运行前校验 `dcache_line_size > 0 && dcache_line_size <= 64 && (64 % dcache_line_size) == 0`。
- 每个 RX/TX 数据缓冲区独占 2048 字节（32 条缓存行），杜绝相邻包缓冲区共享缓存行。
- **RX 4 描述符哨兵轮转协议（保持 1 条 64 B 哨兵行不变式）**：
  - 初始状态：`0..59`（15 条缓存行）由 DMA 拥有（`RDES3 = OWN | IOC`），`60..63`（1 条完整 64 B 缓存行）为 CPU 独占哨兵（`OWN = 0`）；`rx_head = 0`，`rx_tail = 60`（哨兵行首索引），`RxDESC_TAIL_LPTR = &desc[60]`（指向哨兵行首，DMA 遇到 `tail` 即停止，绝不触碰 `60..63`）。
  - `poll_rx()` 回收时，仅对 `rx_head` 所在 4 描述符缓存行执行 `dma_sync(..., FROM_DEVICE_DONE)` 读取 `RDES3`；若 `OWN == 0`，校验 `LD == 1 && ES == 0 && CTXT == 0`、长度 `14..1522`，对接收缓冲区执行 `FROM_DEVICE_DONE` 并拷入 `pbuf` 递交 `net_receive()`，推进 `rx_head = (rx_head + 1) % 64`、`reclaimed_in_line++`。
  - 当 `reclaimed_in_line == 4`（表示刚回收完一整条 64 B 缓存行，例如 `0..3` 均已 `OWN == 0`）时：
    1. 刚回收的 4 个槽位（`0..3`）自然成为**新的 CPU 独占哨兵行**（保持 `OWN = 0`）；
    2. CPU 回填**原来的哨兵行**（`rx_tail..rx_tail+3`，初始为 `60..63`）：对该 4 槽对应的 RX 缓冲区执行 `FROM_DEVICE_PREP`，写入 `des0/des1`（经 `dma_addr_xlat`）与 `RDES3 = OWN | IOC`，对 `desc[rx_tail..rx_tail+3]` 整条 64 B 缓存行执行 `TO_DEVICE`（内含 `arch_dma_mb()`）；
    3. 推进 `rx_tail = (rx_tail + 4) % 64`（初始 `60 → 0`，恰好指向新哨兵行 `0..3`），写入 `RxDESC_TAIL_LPTR = dma_addr_xlat(rx_ring_pa) + rx_tail * 16`。
  - 由此在任意时刻：DMA 仅持有 60 个描述符（15 条整行），`rx_tail..rx_tail+3` 始终为 `OWN = 0` 的 1 条 CPU 独占哨兵行，DMA 永不越过未填充槽位触发 RBU 死锁，CPU 与 DMA 永不并发触碰同一 64 B 缓存行。
- **TX 同缓存行独占提交协议**：
  - 按 4 描述符缓存行（16 条行）追踪每行正在传输的计数 `tx_line_pending[line]`。
  - `xmit()` 前先回收已完成描述符（对含 pending 的行执行 `FROM_DEVICE_DONE` 检查 `TDES3.OWN == 0`）。
  - 仅当目标槽位所在缓存行 `tx_line_pending[line] == 0` 时，才向该行写入新描述符，执行缓冲区 `TO_DEVICE` 与描述符行 `TO_DEVICE`，并推进 `TxDESC_TAIL_LPTR`。这保证硬件回写 `TDES3` 清除 `OWN` 时，CPU 绝不写入同缓存行的其他描述符，且 16 条独立缓存行足以提供 16 帧在途吞吐。

### 4.3 TC956x / QPS615 桥接、XPCS/PMA 与 QCA8081 PHY（`tc956x_net.c`）

1. **PF0 / PF1 共享芯片态与 PCI 注册**：
   - 使用 OS01 标准 `PCI_DRIVER_DECLARE(tc956x_pci_driver)`（`<bus/pci/driver.h>`）匹配 `VID=0x1179, DID=0x0220`。
   - 维护静态表 `s_tc956x_chips[4]` 按 `(domain, bus, slot)` 索引。
   - **PF0 (`fn == 0`)**：映射 BAR0（桥接/TAMAP）与 BAR4（SFR），读取 `NCID` 记录 `rev_id`，初始化 `chip_init_state()`（停用未使用 MCU/INTC/UART/MSIGEN），配置 `ATR_AXI4_SLV0` Entry 0（`SRC=0x10_0000_0000ULL`, `TRSL=0x0`, `ATR_SIZE=35`, `ATR_IMPL=1`, `TRSL_ID=0`）并清零 Entry 1..3，随后探测 eMAC0。
   - **PF1 (`fn == 1`)**：查找同 `(domain, bus, slot)` 的 `chip`（生产环境下 `insert_device_sorted()` 严格按 `fn = 0..7` 升序绑定，PF0 必先于 PF1；若宿主测试逆序触发则安全返回 `-ENODEV`），映射自身 BAR4（SFR），共享 PF0 的 `chip` 时钟/复位/GPIO 基址，探测 eMAC1。
2. **每口硬件使能与 Q8B 1G 勘误规避**：
   - 保持 `MSIGEN`（`+0xF000 / +0xF100`）的 `MSI_OUT_EN = 0`。
   - 先使能 MAC 时钟（`CLKCTRL0/1` 的 `TX(7)`, `RX(14)`, `ALL(31)`，MAC1 额外使能 `RMII(15)`）。
   - **在 `pma_init()` 之前**配置 `EMAC_CTL`（`+0x1070 / +0x1074`）：置 `LPIHWCLKEN(8)=1`、清 `INV_SGM_SIG_DET(6)=0`、`PHY_INF_SEL(5:4)=1 (PCS_CLK_PHY)`、`SP_SEL(3:0)=5 (SP_SEL_SGMII_1000M)`。
   - 解复位 `MAC_RESET_MAC(7)`。
   - 执行 `tc956x_pma_init()`：拉起 `MAC_RESET_PMA(30)` → 写 `PMATOP + 0x01B8 = 0` → 循环 `i = 0..4` 写 `HWT_REFCK_R_EN(0x1080 + 0x14*i) = 0`、`HWT_REFCK_TERM_EN(0x1090 + 0x14*i) = 0`、`COMM_CFG_0_1(0x1888 + 0x8*i) = (0xf7U << 9) | (1U << 8) | 0x04U` → 释放 `MAC_RESET_PMA(30)` → 轮询 `EMAC_CTL & BIT(21) (EMAC_INIT_DONE)`（超时 1000 ms）。
   - 释放 `MAC_RESET_XPCS(31)`，并按当前默认模式（SGMII）执行一次 XPCS 初始化。
3. **XPCS 间接视口（`EMAC + 0x3A00`）精确寄存器编程序列**（核对 Linux `pcs-xpcs.c`）：
   - 间接寻址规则（`dev = MDIO_MMD_VEND2 = 0x1f`）：
     - `csr = ((uint32_t)dev << 16) | (reg & 0xFFFFU)`
     - 写页寄存器：`writel((csr >> 8) & 0x1FFFU, xpcs_base + (0xFFU << 2))`
     - 读写 16 位值：`readl/writel(..., xpcs_base + ((csr & 0xFFU) << 2))`
   - **SGMII 模式（10 / 100 / 1000 Mbps，MAC 侧 SGMII + Clause 37 带内 AN）**：
     1. 读 `VEND2:0x0000`（`MII_BMCR`）；若 `BMCR_ANENABLE`（`BIT(12)`）为 1，先清零。
     2. 修改 `VEND2:0x8001`（`DW_VR_MII_AN_CTRL`）：`PCS_MODE`（bits `[2:1]`）`= 2`（`C37_SGMII`），`TX_CONFIG`（bit `3`）`= 0`（`MAC_SIDE_SGMII`）。
     3. 修改 `VEND2:0x8000`（`DW_VR_MII_DIG_CTRL1`）：清 `2G5_EN`（bit `2`），置 `MAC_AUTO_SW`（bit `9`）。
     4. 写 `VEND2:0x8002`（`DW_VR_MII_AN_INTR_STS`）`= 0` 清中断状态。
     5. 写 `VEND2:0x0000`（`MII_BMCR`）`= mdio_ctrl | BMCR_ANENABLE(BIT(12)) | BMCR_ANRESTART(BIT(9))`。
   - **2500BASE-X 模式（2500 Mbps）**：
     1. 修改 `VEND2:0x8000`（`DW_VR_MII_DIG_CTRL1`）：置 `2G5_EN`（bit `2`），清 `MAC_AUTO_SW`（bit `9`）。
     2. 修改 `VEND2:0x0000`（`MII_BMCR`）：清 `BMCR_ANENABLE(BIT(12)) | BMCR_SPEED100(BIT(13))`，置 `BMCR_SPEED1000(BIT(6))`。
4. **内部 GPIO PHY 复位与 QCA8081 链路状态机**：
   - 通过 PF0 SFR GPIO 寄存器（`+0x1208` `EN0`、`+0x1210` `OUT0`）对 `gpio = mac_id`（Port 0 → GPIO 0，Port 1 → GPIO 1）执行低有效复位：先设输出低电平保持 15 ms，再拉高等待 70 ms。
   - 通过 XGMAC Clause 22 MDIO 访问地址 `0x1c`（若读回 `0xFFFF` 则回退扫描 `0..31`），核对 `PHYID1=0x004d`, `(PHYID2 & 0xFFF0)=0xd100`（QCA8081）。
   - 清除 `BMCR_PDOWN` / `BMCR_ISOLATE`，保持自协商使能。
   - 链路轮询（在 `poll_rx()` 中每 500 ms 节流执行一次，不阻塞数据面）：
     - 读 QCA8081 Clause 22 `MII_BMSR`（`0x01`，双读清锁存）判定链路 up/down；
     - 链路 up 时，读 QCA8081 Specific Status 寄存器（`AT803X_SPECIFIC_STATUS = 0x11`）：
       - 先校验 `bit 10`（Real-time Link）与 `bit 11`（`AT803X_SS_SPEED_DUPLEX_RESOLVED`）均为 1；
       - 双工取 `bit 13`（`AT803X_SS_DUPLEX`）；
       - 速率取 **`bits [9:7]`（`QCA808X_SS_SPEED_MASK`）**：`0 = 10M`、`1 = 100M`、`2 = 1000M`、`4 = 2500M`；
       - 接口模式：10/100/1000 Mbps → `SGMII`，2500 Mbps → `2500BASE-X`。
     - 若速率或接口模式变化：
       1. 更新 `EMAC_CTL.SP_SEL`（`2500=4, 1000=5, 100=6, 10=7`）并重新执行 `tc956x_pma_init()`；
       2. 按第 3 点 XPCS 序列切换 SGMII / 2500BASE-X 模式；
       3. 更新 `XGMAC_TX_CONFIG` 速率位（`SS_2500_GMII / SS_1000_GMII / SS_100_MII / SS_10_MII`）；
       4. 调用 `net_device_set_link(ndev, true)` 通知 lwIP。
5. **MAC 地址确定**：
   - 先读 `XGMAC_ADDR0_HIGH`/`LOW`；若为合法单播非全零非全 `0xFF` 则沿用；否则生成确定性本地管理单播 MAC：`{0x02, 0x51, 0x38, 0x42, (uint8_t)chip->rev_id, (uint8_t)(0x10U + mac_id)}` 并打印 `log_info`。

### 4.4 架构中立非一致 DMA 与构建接线

- **严格遵守 `driver_model_boundary_audit.py`**：`kernel/driver/dwxgmac.c` 与 `kernel/driver/tc956x_net.c` 不包含任何 `#ifdef __aarch64__` 或 `arch/aarch64/*` 头文件：
  - DMA 物理页分配使用 `alloc_4k_page_in_range(0ULL, 1ULL << 36)`（`kernel/memory/pmm.c:667` 已导出），保证所有描述符环与包缓冲区物理地址天然落入 TAMAP 64 GiB 窗口，通过 `Phy_To_Virt(pa)` 获取内核虚拟地址。
  - DMA 缓存维护通过 `<arch/cache.h>` 的 `arch_flush_dcache()`（`TO_DEVICE`）、`arch_flush_inval_dcache()`（`FROM_DEVICE_PREP`）、`arch_inval_dcache()`（`FROM_DEVICE_DONE`）以及 `arch_dcache_line_bytes()` 完成；在 `kernel/include/arch/cache.h` 的 `#ifdef __x86_64__` 分支补齐 `arch_dcache_line_bytes()` 返回 `64U`，宿主测试通过 `dwxgmac_platform_ops` 注入 mock 回调即可完全覆盖。
- `kernel/Makefile`：将 `driver/dwxgmac.c` 与 `driver/tc956x_net.c` 加入公共 `NEUTRAL_KERNEL_C_SOURCES` 的 `ifneq ($(ARCH_ENABLE_LWIP),0)` 门控块。

## 5. 安全性、错误处理与回滚

1. **UEFI BAR 注入防御**：内核绝不信任原始 TLV 字节，必须逐条校验 `bar_idx`、空间类型、非零长度、64 位加溢出；`aarch64_boot_mmio_map()` 强制检查 PA 上界、不与 Boot Block 及 UEFI RAM 描述符重叠，任一越界直接丢弃并告警。
2. **探测失败回滚**：
   - PF0 在 BAR0/BAR4 映射或 TAMAP 配置失败时不注册芯片态，PF1 自动返回 `-ENODEV`；
   - `dwxgmac_init()` 任一步失败时调用 `dwxgmac_stop()` 静止 DMA/MAC 后释放已分配 DMA 页；若停机超时则保留页、置 `retired` 并返回 `DEVICE_UNSAFE`。
3. **非 Q8B 平台零影响**：QEMU `virt` 与 RPi 5 不含 `BOOT_EXT_A64_PCI_BARS` 且不存在 `1179:0220` 设备，全路径静默跳过。

## 6. 验证计划

1. **宿主测试**：
   - `test_boot_ext_tlv`：覆盖 `BOOT_EXT_A64_PCI_BARS` 合法往返、32/2056/2072 字节布局断言、超上限、溢出、非法 `bar_idx`/空间与重复 TLV 拒绝。
   - `test_dwxgmac`：覆盖 XGMAC 软复位、`RXQ_CTRL0` 使能、`RBSZ << 1`、`OWRQ=3` 勘误、TAMAP `+0x10_0000_0000ULL` 描述符地址翻译、4 描述符哨兵轮转 RX 批补（含跨越 64 槽绕回 > 128 包测试）、TX 同行独占提交与回收、Clause 22/45 MDIO（含 `SADDR`）、停机静止与超时 `DEVICE_UNSAFE`。
   - `test_tc956x`：覆盖 BAR0 TAMAP 4 条目编程、PF0/PF1 共享芯片态与逆序 `-ENODEV`、GPIO 0/1 复位序列、`EMAC_CTL.SP_SEL` 在 `pma_init()` 之前写入、PMATOP 5 组寄存器与 `EMAC_INIT_DONE` 轮询、XPCS 间接视口 SGMII / 2500BASE-X 精确写入序列与 QCA8081 `bits [9:7]` 1G/2.5G 链路切换。
   - 运行 `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` 与双架构 `test-static`。
2. **双架构编译、UEFI 构建与 QEMU 回归**：
   - `x86_64-clang`：`lib kernel.bin validate-uefi`。
   - `aarch64-clang`：遍历 `qemu-virt`、`rpi5`、`dragon-q8b` 构建 `aarch64-uefi-kernel` 与 `BOOTAA64.EFI`，检查 512 B 栈帧审计与 `driver_model_boundary_audit.py`。
   - QEMU `aarch64`：`test-aarch64-pcie` 与 `test-aarch64-network` 零回归。
3. **Dragon Q8B 真机实测清单（交付文档附带）**：
   - 验证 UEFI 日志输出 `PCI bars=...`，内核日志 `BAR0/BAR4` 翻译成功（不再报 `DEV_FAILED`）、`tc956x` 探测 PF0/PF1、`EMAC_INIT_DONE`、QCA8081 `0x004dd101` 识别、1G 与 2.5G 交换机冷启动均能 link up、DHCP 获取 IP 与 `ping`/SSH 通信。
