# AArch64 GICv3 完整支持（核心控制器加固 + ITS/LPI PCIe MSI/MSI-X）设计规格

[路线图](../../roadmap.md) · [GICv2 Phase 2](2026-11-21-aarch64-gic-phase2-design.md) · [动态 SMP 拓扑](2026-11-29-remove-nr-cpus-dynamic-smp-design.md) · [跨架构 PCI MSI/MSI-X](2026-12-08-cross-arch-msi-msix-design.md)

## 1. 目标与范围

在 OS01 现有的 AArch64 GICv2/GICv3 底座之上，补齐并加固 **ARM GICv3（ARM IHI 0069H）** 完整支持，使 OS01 在 QEMU `virt,gic-version=3`（DTB 与 ACPI 模式）以及基于 GICv3 的真实硬件平台（如 Radxa Dragon Q8B / Qualcomm SC8280XP）上具备与 GICv2 等价甚至更强的中断与 PCIe MSI/MSI-X 能力：

1. **Pillar A — GICv3 核心控制器完整化与硬件契约加固**：
   - 修复现有 GICv3 脚手架中的架构缺陷：64 位 MMIO 寄存器原子访问（`GICD_IROUTER<n>`、`GICR_TYPER`）、24 位 `ICC_IAR1_EL1` INTID 提取（消除 10 位 `0x3ff` 截断）、`ICC_CTLR_EL1`（`EOImode=0`）显式初始化与 `ICC_SRE_EL1`/`ICC_PMR_EL1` 读回校验、`GICD_PIDR2.ArchRev` 硬件版本核验；
   - 修复 SGI/PPI（INTID 0–31）在 `gic_irq_enable()` / `gic_irq_disable()` / `gic_set_pending()` / `gic_clear_pending()` 中误写 `GICD_*` 或硬编码 CPU 0 的问题；
   - 补齐 Distributor 初始化序列（`GICD_CTLR` 保留 `DS`/`ARE_NS` 的 RMW 操作、SPI 全量禁能、Group 1 NS / `IGRPMODR` 清零、默认优先级、区分 `GICD_CTLR.RWP` bit 31 与 `GICR_CTLR.RWP` bit 3 的独立超时传播）与 Redistributor 唤醒超时传播、陈旧 PPI 清理、`GICR_TYPER.VLPIS` 256 KiB 步长自动识别；
   - 补齐 `gic_spi_get_state()` / `gic_spi_restore_state()` 的 GICv3 64 位路由保存与恢复；
   - 补强 SGI/IPI 路径：`ICC_SGI1R_EL1` 写前 `dsb ishst` 屏障、同簇 `(Aff3, Aff2, Aff1)` `TargetList[15:0]` 合并发送、移除 `ipi_send_logical()` 128 核栈掩码上限；
   - 补齐 ACPI MADT Type `0x0B`（无 Type `0x0E` 时每核独立 `GICR Base Address` 发现、排序合并与 `VLPIS` 兼容）及 UEFI `early_mmio` 地址溢出守卫与 `[0, 2 GiB)` ITS 区域纳入。
2. **Pillar B — GICv3 LPI 与 ITS（Interrupt Translation Service）PCIe MSI/MSI-X 后端**：
   - 建立 Redistributor LPI 基础设施（`GICR_PROPBASER`、`GICR_PENDBASER`、`GICR_CTLR.EnableLPIs`、全局 LPI Configuration Table 与每核 LPI Pending Table、缓存一致性探测、非一致降级回写与初始/运行期 PoC 刷写）；
   - 实现 GICv3 ITS 驱动（`kernel/arch/aarch64/intr/gicv3_its.c`）：支持 DTB（`arm,gic-v3-its` + PCIe `msi-map`/`msi-parent`）与 ACPI（MADT Type `0x0F` GIC ITS + `IORT` PCIe Root Complex → ITS Group 映射）发现；支持单级与两级间接 `GITS_BASER` Device Table、Collection Table、`GITS_CBASER` 环形命令队列（`MAPC`/`MAPD`/`MAPTI`/`DISCARD`/`INV`/`INVALL`/`SYNC`）及按需每核 SMP `MAPC`/`INVALL`/`SYNC` 初始化；
   - 实现 `struct pci_msi_domain_ops` 的 GICv3 ITS 后端并接入 `arch_pci_msi_domain()`，在 QEMU `virt,gic-version=3` 上打通 `qemu-xhci` 硬件 MSI 与 MSI-X 端到端中断递送。
3. **Pillar C — 完整宿主测试与 QEMU GICv3 E2E 回归**：
   - 修复 `test_gicv3_mpidr_ipi.c` 自证 oracle 与 mock 缓冲区大小问题，新增 `test_gicv3_core`、`test_gicv3_its` 与 ACPI MADT/IORT 解析单测；
   - 扩展 `qemutests/aarch64_gic_spi.py`、`qemutests/pci_msi_e2e.py`、`qemutests/aarch64_systest.py` 支持 `--gic-version 3`，并在不破坏 `gic-version=2` 既有验收的前提下新增 GICv3 验收入口。

### 不在本期范围内（Non-Goals）

- **GICv4 虚拟中断注入**（vPE / vLPI / vSGI / `GICR_VPROPBASER` / `GICR_VPENDBASER`）：本期仅识别 `GICR_TYPER.VLPIS`（bit 1）以正确跳过 256 KiB Redistributor 步长，保证宿主 EL1 可在 GICv4 硬件上正常启动；
- **GICv3.1 扩展范围**（Extended PPI 1056–1119、Extended SPI 4096–5119）；
- **ACPI IORT 多跳 SMMU 映射**：本期支持 Root Complex（Type 2）直连 ITS Group（Type 0）的 ID 映射；暂不支持 Root Complex（Type 2）→ SMMU（Type 4）→ ITS Group（Type 0）多跳间接映射（遇到非 Type 0 目标安全跳过）；
- **运行时 LPI 亲和性迁移**（`MOVI`/`MOVALL`）与 CPU 热插拔销毁；
- **多 ITS 实例负载均衡**：本期支持解析多个 ITS 节点并按 PCIe `msi-map` / `IORT` 匹配对应 ITS（最多 `AARCH64_GIC_MAX_ITS = 4`），单个 PCIe Root Complex 绑定其映射的目标 ITS；
- **物理真机实测归档**（Radxa Dragon Q8B 实板 IRQ/MSI-X 实测）：本期保持 `AARCH64_PLATFORM=dragon-q8b` 与 `rpi5` 零编译回归，并通过 ACPI/IORT 宿主单测与 QEMU 回归验证逻辑正确性，真机实测留作后续硬件验证任务。

---

## 2. 现状审计与缺口清单

对仓库当前实现的逐文件审计暴露了以下 12 项具体缺口与隐患：

| # | 位置 | 现状与问题 | 风险等级 |
|---|---|---|---|
| G1 | `kernel/arch/aarch64/intr/gic_driver.c:907` | `gic_dev_dispatch()` 使用 `uint32_t intid = iar & 0x3ffu;`（GICv2 10 位掩码）。在 GICv3 下 `ICC_IAR1_EL1[23:0]` 为 24 位 INTID，LPI 8192 会被截断为 `0` 并误派发为 SGI 0。 | 阻断（LPI 不可用） |
| G2 | `kernel/arch/aarch64/intr/gic_driver.c:607,612,858,861` | `gic_irq_disable()`、`gic_set_pending()`、`gic_clear_pending()` 无条件写 `GICD_ICENABLER`/`ISPENDR`/`ICPENDR`（GICv3 `ARE_NS=1` 时 INTID 0–31 位于 `GICR_SGI_BASE`，写 `GICD` 槽位为 RES0）；`gic_irq_enable()` 对 `intid < 32` 硬编码 `cpu = 0u` 而非当前 CPU。 | 高（SGI/PPI 控制失效） |
| G3 | `kernel/arch/aarch64/intr/gic_driver.c:263-264,350-351` | `GICD_IROUTER<n>` 与 `GICR_TYPER` 为架构 64 位寄存器，现以两次 32 位 `w32`/`r32` 访问。ARM IHI 0069H 规定部分实现（如 GIC-600）对 64 位寄存器执行 32 位写属 CONSTRAINED UNPREDICTABLE 或引发撕裂路由。 | 高（真机风险） |
| G4 | `kernel/arch/aarch64/intr/gic_driver.c:229-253` | `gicv3_cpu_enable_rd()` 未初始化 `ICC_CTLR_EL1`（若固件遗留 `EOImode=1`，只写 `ICC_EOIR1_EL1` 而不写 `ICC_DIR_EL1` 会导致所有中断永久卡死在 Active 状态）；未读回校验 `ICC_SRE_EL1.SRE` 和 `ICC_PMR_EL1`；`GICR_WAKER` 轮询超时后仍返回 `0`；未清理固件遗留的 PPI enable/pending/active。 | 高（真机/固件交接风险） |
| G5 | `kernel/arch/aarch64/intr/gic_driver.c:475-514` | `gic_dev_init_v3()` 未核验 `GICD_PIDR2.ArchRev`；`gic_dev_dist_enable()` 未在启用前将全量 SPI 置为 disabled + Group 1 NS + `IGRPMODR=0` + 默认优先级；`gic_dev_dist_disable()` 未等待 `GICD_CTLR.RWP`；`RWP` 超时被静默忽略。 | 中高 |
| G6 | `kernel/arch/aarch64/intr/gic_driver.c:619-737` | `gic_spi_restore_state()` 在 `dev->is_v3` 时直接返回 `-1`，`struct gic_spi_state` 缺少 64 位 `irouter` 字段。 | 中 |
| G7 | `kernel/arch/aarch64/intr/gic_driver.c:169-180,414-451` | `gicv3_emit_sgi1r()` 写 `ICC_SGI1R_EL1` 前缺少 `dsb ishst`（系统寄存器写不隐含普通内存写排序）；`gic_send_sgi_mask()` 逐核发射未做同簇 `TargetList[15:0]` 合并；`gic_irq_config()` 在 GICv3 下把 `uint8_t targets` 当逻辑 CPU ID 易误用。 | 中 |
| G8 | `kernel/arch/aarch64/intr/ipi.c:177-186` | `ipi_send_logical()` 在 GICv3 分支使用 2 字栈掩码硬上限 128 核，低于 `gic_prepare_targets()` 允许的 `GIC_MAX_PREPARED_CPUS (1024)`。 | 中 |
| G9 | `kernel/arch/aarch64/intr/gic_driver.c:338-366` + `kernel/arch/aarch64/platform/dtb.c:315` | `acpi_init_platform()` 硬编码 `gicr_stride = 0x20000u`；`gic_prepare_targets()` 扫描 Redistributor 帧时未按 `GICR_TYPER.VLPIS`（bit 1）自适应 256 KiB 步长。 | 中（GICv4 兼容） |
| G10 | `shared/src/acpi_parse.c:101-108` + `boot/uefi/arch/aarch64/boot.c:1154-1185` | MADT 仅含 Type `0x0B`（无 Type `0x0E`）时仅记录第一个 `gicr_base` 并猜 1 MiB 跨度；`acpi.gicd_base + 0x10000` 缺少上溢检查。 | 中 |
| G11 | `kernel/arch/aarch64/intr/gicv2m_msi.c` + `kernel/arch/aarch64/bus/pci.c` + `boot/uefi/arch/aarch64/acpi_early.c` | 完全缺少 GICv3 ITS 与 LPI 支持：`gicv2m_msi.c` 在 `dev->is_v3` 时返回 `-ENOTSUP`，ACPI 不解析 MADT Type `0x0F` 且 UEFI 不打包 `IORT`，DTB PCIe 不解析 `arm,gic-v3-its` 与 `msi-map` 的 RID 基址/长度。 | 阻断（GICv3 PCIe MSI 不可用） |
| G12 | `hosttests/cases/test_gicv3_mpidr_ipi.c` + `qemutests/` | `test_gicv3_mpidr_ipi.c` 复用生产 `gicv3_sgi1r_encode()` 作为自身 oracle 且 `gicd_mock` 仅 32 KiB（无法容纳偏移 `0xFFE8` 的 `GICD_PIDR2`）；`aarch64_gic_spi.py`、`pci_msi_e2e.py`、`aarch64_systest.py` 均硬编码 `gic-version=2`。 | 中（验证缺口） |

---

## 3. 详细设计

### 3.1 寄存器抽象与 64 位 MMIO 契约

在 `kernel/arch/aarch64/intr/gic_driver.c` 中补充 64 位 MMIO 访问原语 `r64()` / `w64()`，与现有 `r32()` / `w32()` 对称，并支持宿主测试跟踪钩子：

```c
static inline uint64_t r64(volatile uint32_t *m, uint32_t off)
{
#ifdef OS01_HOST_GIC_MMIO_READ_TRACE
    extern uint64_t gic_host_mmio_read64(volatile uint64_t *);
    return gic_host_mmio_read64((volatile uint64_t *)((volatile uint8_t *)m + off));
#else
    return *(volatile uint64_t *)((volatile uint8_t *)m + off);
#endif
}

static inline void w64(volatile uint32_t *m, uint32_t off, uint64_t v)
{
#ifdef OS01_HOST_GIC_MMIO_TRACE
    extern void gic_host_mmio_write64(volatile uint64_t *, uint64_t);
    gic_host_mmio_write64((volatile uint64_t *)((volatile uint8_t *)m + off), v);
#else
    *(volatile uint64_t *)((volatile uint8_t *)m + off) = v;
#endif
}
```

- **对齐约束**：`off` 必须 8 字节对齐（`GICD_IROUTER + intid * 8u`、`GICR_TYPER (0x008)`、`GICR_PROPBASER (0x070)`、`GICR_PENDBASER (0x078)` 均满足 8 字节对齐）。在 AArch64 目标编译下生成单条 `ldr xN, [...]` / `str xN, [...]` 指令，严格符合 ARM IHI 0069H 对 64 位寄存器的单次访问要求。
- **扩展 `struct gic_dev` 能力缓存**（`kernel/include/arch/aarch64/gic.h`）：
  ```c
  struct gic_dev {
      volatile uint32_t *gicd;
      volatile uint32_t *gicc;
      volatile uint32_t *gicr;
      uint32_t nr_intids;          /* SPI/PPI/SGI 上限, cap 1020 */
      uint32_t lpi_id_bits;        /* GICD_TYPER.IDbits + 1 (14..24), 0=不支持 */
      bool     security_extn;      /* GICD_TYPER.SecurityExtn (bit 10) */
      bool     lpis_supported;     /* GICD_TYPER.LPIS (bit 17) */
      bool     rss_supported;      /* GICD_TYPER.RSS (bit 26) */
      bool     is_v3;
      uint8_t  arch_rev;           /* GICD_PIDR2[7:4]: 1/2/3/4 */
      uint8_t  nr_cpu_interfaces;
      volatile uint32_t dbg_last_iar;
  };
  ```
- **版本核验**：`gic_dev_init_v3()` 读取 `GICD_PIDR2`（偏移 `0xFFE8`，bits `[7:4]`）。若 `arch_rev != 3u && arch_rev != 4u`，返回 `-ENODEV`（负值），拒绝将 GICv2 硬件误当 GICv3 初始化。
  - 既有宿主单测 `hosttests/cases/test_gicv3_mpidr_ipi.c` 的 `gicd_mock` 需由 `0x8000u / 4u`（32 KiB）扩容至 `0x10000u / 4u`（64 KiB）并初始化 `gicd_mock[0xFFE8u / 4u] = 0x30u`。
  - `gic_dev_init()`（GICv2）保持现有 `GICD_IIDR != 0` 校验以兼容既有 16 KiB mock 数组（不越界访问 `0xFFE8`）。

### 3.2 Distributor 初始化、RWP 同步与 SPI 生命周期

1. **区分 `GICD_CTLR.RWP`（bit 31）与 `GICR_CTLR.RWP`（bit 3）的独立等待函数**：
   ARM IHI 0069H §12.9.4 / §12.10.4 明确规定 `GICD_CTLR.RWP` 位于 **bit 31**，而 `GICR_CTLR.RWP` 位于 **bit 3**（`GICR_CTLR` 的 bit 31 是 `UWP`，不追踪 `ICENABLER0` 或 `EnableLPIs`）。因此必须显式传入掩码或拆分为两个专用函数：
   ```c
   #define GICD_CTLR_RWP  (1u << 31)
   #define GICD_CTLR_DS   (1u << 6)
   #define GICD_CTLR_ARE_NS (1u << 4)
   #define GICD_CTLR_ENABLE_GRP1_NS (1u << 1)
   #define GICR_CTLR_RWP  (1u << 3)
   #define GICR_CTLR_ENABLE_LPIS (1u << 0)

   static int gicv3_wait_rwp_mask(volatile uint32_t *base, uint32_t ctlr_off,
                                  uint32_t rwp_mask)
   {
       for (uint32_t i = 0; i < 1000000u; ++i) {
           if ((r32(base, ctlr_off) & rwp_mask) == 0u)
               return 0;
       }
       return -ETIMEDOUT;
   }

   static inline int gicd_wait_rwp(volatile uint32_t *gicd)
   {
       return gicv3_wait_rwp_mask(gicd, GICD_CTLR, GICD_CTLR_RWP);
   }

   static inline int gicr_wait_rwp(volatile uint32_t *rd)
   {
       return gicv3_wait_rwp_mask(rd, GICR_CTLR, GICR_CTLR_RWP);
   }
   ```
   - `gic_dev_dist_disable()` 在 GICv3 下对 `GICD_CTLR` 执行读-改-写：保留 `DS`（bit 6）与 `ARE_NS`（bit 4，规范要求写 1 后不可清 0），仅清除 `EnableGrp1NS`（bit 1），随后调用 `gicd_wait_rwp(dev->gicd)`。
   - 新增 `int gic_dev_dist_enable_checked(struct gic_dev *dev)` 返回 `0` 或 `-ETIMEDOUT`；保留 `void gic_dev_dist_enable(struct gic_dev *dev)` 作为兼容包装（内部调用 checked 版本）。

2. **GICv3 Distributor 全量 SPI 清洁初始化**（在 `gic_dev_dist_enable_checked()` 启用 `EnableGrp1NS` 之前执行）：
   - 先对 `GICD_CTLR` 执行 RMW：`ctlr = (r32(gicd, GICD_CTLR) & GICD_CTLR_DS) | GICD_CTLR_ARE_NS`（保留 `DS`，开启 `ARE_NS`，关闭 `EnableGrp1NS`），并等待 `gicd_wait_rwp(dev->gicd)`；
   - 对所有 SPI word `w = 1 .. (nr_intids / 32) - 1`（覆盖 INTID 32..nr_intids-1）：
     - `GICD_ICENABLER[w] = 0xffffffffu`（禁能固件遗留 SPI）；
     - `GICD_ICACTIVER[w] = 0xffffffffu`（清除固件遗留 Active 状态）；
     - `GICD_IGROUPR[w]   = 0xffffffffu`（设为 Non-Secure Group 1）；
     - `GICD_IGRPMODR[w]  = 0x00000000u`（偏移 `0x0D00 + w*4`，确认为 Group 1 NS）；
     - *架构注记*：在 `DS=0` 的 Non-Secure EL1 访问下，`GICD_IGROUPR`/`GICD_IGRPMODR`（以及 `GICR_IGROUPR0`/`GICR_IGRPMODR0`）按 ARM 规范为 RAZ/WI（写忽略），仅在 `DS=1`（单安全态）平台生效，因此无条件写入可同时兼容 `DS=0` 与 `DS=1` 平台。
   - 对所有 SPI `intid = 32 .. nr_intids - 1`：
     - `GICD_IPRIORITYR` 设为默认中性优先级 `0xA0u`；
     - `GICD_ICFGR` 设为 level-sensitive（`0`），随后由驱动按需调用 `gic_spi_set_edge()`；
     - 若已准备 BSP MPIDR（`g_prepared && g_cpu_mpidr`），将 `GICD_IROUTER[intid]` 预置为 BSP 的 `gicv3_gicd_irouter_encode(g_cpu_mpidr[0])`（64 位 `w64`）；
   - 等待 `gicd_wait_rwp(dev->gicd)`；
   - 最后写 `GICD_CTLR = (r32(gicd, GICD_CTLR) & GICD_CTLR_DS) | GICD_CTLR_ARE_NS | GICD_CTLR_ENABLE_GRP1_NS` 并等待 `gicd_wait_rwp(dev->gicd)`。

3. **SGI/PPI（0..31）与 SPI（32..1019）寄存器分流**：
   - `gic_irq_enable(dev, intid)`：当 `dev->is_v3 && intid < 32u` 时，通过 `gicv3_redist_for(gic_current_cpu_id())`（而非硬编码 CPU 0）写 `GICR_ISENABLER0`；`intid >= 32u` 时写 `GICD_ISENABLER`。
   - `gic_irq_disable(dev, intid)`：当 `dev->is_v3 && intid < 32u` 时，通过 `gicv3_redist_for(gic_current_cpu_id())` 写 `GICR_ICENABLER0` 并等待 `gicr_wait_rwp(rd)`；`intid >= 32u` 时写 `GICD_ICENABLER`。
   - `gic_set_pending(dev, intid)` / `gic_clear_pending(dev, intid)`：当 `dev->is_v3 && intid < 32u` 时，通过当前 CPU 的 Redistributor 写 `GICR_ISPENDR0`（`GICR_SGI_OFF + 0x200`）/ `GICR_ICPENDR0`（`GICR_SGI_OFF + 0x280`）；`intid >= 32u` 时写 `GICD_ISPENDR` / `GICD_ICPENDR`。

4. **GICv3 SPI 状态保存与恢复**：
   - 在 `struct gic_spi_state` 中追加 `uint64_t irouter;` 与 `bool has_irouter;`。
   - `gic_spi_get_state()` 在 `dev->is_v3` 时通过 `r64(dev->gicd, GICD_IROUTER + intid * 8u)` 记录完整 64 位路由并置 `has_irouter = true`。
   - `gic_spi_restore_state()` 解除 `if (dev->is_v3) return -1;` 限制：在 GICv3 下首先校验 `if (!saved->has_irouter) return -1;`，随后恢复 `ICFGR`（edge/level）、`IPRIORITYR`、`IROUTER`（`w64` + 读回校验），保持 SPI 处于 disabled 状态等待调用方按需使能。

5. **消除 `gic_irq_config()` 在 GICv3 下的语义歧义**：
   - 保留 `gic_irq_config_cpu()` 作为 GICv2/v3 统一首选接口（显式传 `uint32_t cpu` 逻辑核号）。
   - 审计全树所有 `gic_irq_config()` 调用点，将生产调用统一迁移至 `gic_irq_configure_cpu()` / `gic_irq_config_cpu()`；`gic_irq_config()` 在 GICv3 下对 `enable == false` 直接禁用（无需路由），对 `enable == true` 将 `targets` 按位掩码取最低置位 bit 映射为逻辑核号 `0..7`（`targets == 0` 返回 `-1`），彻底消除与 GICv2 语义分裂。

### 3.3 Redistributor 发现、VLPIS 步长、ACPI Type `0x0B` 与 CPU Interface 初始化

1. **Redistributor 信息结构体与跨模块查询接口**（`kernel/include/arch/aarch64/gic.h`）：
   - 扩展 `struct gic_platform_gicr_region` 以同时携带物理基址与来源标记：
     ```c
     struct gic_platform_gicr_region {
         volatile uint32_t *base;      /* 内核虚拟基址 */
         uint64_t           phys_base; /* 物理基址（供 ITS PTA=1 MAPC/SYNC 使用） */
         uint64_t           size;
         bool               from_gicc; /* true: 源自 ACPI MADT Type 0x0B 未合并单帧 */
     };
     ```
   - `gic_prepare_targets()` 使用 `static struct gic_platform_desc desc;`（入口 `memset(&desc, 0, sizeof(desc))`）替代栈上分配，避免扩大区域数组后触及 `-Wframe-larger-than=512` 栈帧上限。
   - 扫描过程中为每个已绑定 CPU 记录 `struct gicv3_redist_info` 并暴露只读查询函数供 LPI/ITS 驱动使用：
     ```c
     struct gicv3_redist_info {
         volatile uint32_t *virt_base;
         uint64_t           phys_base;
         uint32_t           processor_number; /* GICR_TYPER[23:8] (供 ITS PTA=0 使用) */
         bool               plpis;            /* GICR_TYPER.PLPIS (bit 0) */
         bool               valid;
     };

     int gicv3_get_redist_info(uint32_t cpu, struct gicv3_redist_info *out);
     ```

2. **Redistributor 步长自适应（支持 GICv3 128 KiB 与 GICv4 256 KiB）**：
   - 在 `gic_prepare_targets()` 扫描每个 `gicr_region[r]` 时：
     - 若平台显式给出了 `desc.gicr_stride >= 0x20000u`（如 DTB `redistributor-stride`），使用该固定步长；
     - 若 `desc.gicr_stride == 0u`（DTB 未声明或 ACPI MADT 发现），按 ARM IHI 0069H 规范逐帧动态步进：读取当前帧的 64 位 `GICR_TYPER`（`r64(rd, GICR_TYPER)`），若 `VLPIS`（bit 1）为 `1`，本帧步长为 `0x40000u`（256 KiB = RD + SGI + VLPI + Reserved），否则为 `0x20000u`（128 KiB = RD + SGI）。
     - 边界与 `Last` 位校验：
       - 对常规区间（`!region.from_gicc`）：每次读取前严格校验 `offset + 0x20000u <= region.size` 且步进前校验 `offset + frame_stride <= region.size`；区间结束时必须观察到 `GICR_TYPER.Last == 1`；
       - 对 ACPI Type `0x0B` 未合并单帧区间（`region.from_gicc == true`）：仅扫描该单帧（`offset == 0`），按 `VLPIS` 识别帧跨度，不强制要求该单帧自身置 `Last == 1`；全局仍严格校验 `assigned == candidate_cpus` 且所有 CPU 亲和度唯一无冲突。

3. **ACPI MADT Type `0x0B` 独立 GICR 帧发现**（`shared/include/arch/aarch64/acpi.h` & `shared/src/acpi_parse.c`）：
   - 将 `AARCH64_ACPI_GIC_MAX_REDIST_REGIONS` 从 4 提升至 `16u`（与 `AARCH64_GIC_MAX_REDIST_REGIONS`、`GIC_PLATFORM_MAX_REDIST_REGIONS` 对齐），并在 `struct aarch64_acpi_gicr_region` 中增加 `bool from_gicc;`。
   - 在 `parse_madt()` 中采用两阶段提交，避免 Type `0x0B`（常位于 MADT 前部）污染 Type `0x0E`：
     1. 扫描 MADT 全部子表：遇到 Type `0x0E`（GICR Discovery Range）直接记录至 `out->gicr_region[]`（`from_gicc = false`）；遇到 Type `0x0B`（GICC）且 `gicr_base != 0` 时，先暂存至局部/临时数组（上限 64 个地址，注意避免超 512 B 栈帧：在 `parse_madt()` 中或复用 `out` 之外的紧凑定长表 `uint64_t gicc_gicr[32]`，仅 256 字节）；
     2. MADT 扫描结束后，**仅当 `out->gicr_region_count == 0`（确认无任何 Type `0x0E`）时**，才提交暂存的 `0x0B` 地址：先按地址升序排序并去重；若相邻地址差值为 `0x20000u` 或 `0x40000u` 且等距连续，则合并为连续区间（`size = last - first + step`，`from_gicc = false`）；无法合并的孤立单帧记录为 `size = 0x20000u`、`from_gicc = true`。
   - **UEFI `early_mmio` 溢出守卫与 ITS 纳入**（`boot/uefi/arch/aarch64/boot.c` & `boot/uefi/arch/aarch64/fdt_early.c`）：
     - 计算 `win_end = acpi.gicd_base + 0x10000u`、各 `gicr_region`（`from_gicc` 单帧按 `0x40000u` 保守预留以兼容 `VLPIS=1`）及 `acpi.its[]` 区间前，严格执行 `base > UINT64_MAX - size` 与上对齐溢出检查，对非法/溢出区间 fail-closed 报错；
     - 同步检查 `device_blocks <= 1024u`（2 GiB 上限），详见 §3.6.1 的 `[0, 2 GiB)` ITS 映射规则。

4. **CPU Interface（`gicv3_cpu_enable_rd()`）完整安全初始化序列**：
   严格按 ARM IHI 0069H §4.6 / §12 执行，任意一步失败均返回负错误码，由 `gic_cpu_init_for()` 走 `gic_init_fatal(cpu_id)` fail-closed：
   1. **唤醒 Redistributor**：清 `GICR_WAKER.ProcessorSleep`（bit 1），轮询 `GICR_WAKER.ChildrenAsleep`（bit 2）变为 `0`；若 1,000,000 次迭代超时，返回 `-ETIMEDOUT`（不再静默返回 0）。
   2. **清理并配置 SGI/PPI（`GICR_SGI_BASE = rd + 0x10000`）**：
      - `GICR_ICENABLER0 = 0xffffffffu`（禁能固件遗留 PPI/SGI）；
      - `GICR_ICACTIVER0 = 0xffffffffu`（清除固件遗留 Active 状态）；
      - `GICR_ICPENDR0   = 0xffffffffu`（清除陈旧 Pending 状态）；
      - 等待 `gicr_wait_rwp(rd)`（轮询 `GICR_CTLR.RWP` bit 3，超时返回 `-ETIMEDOUT`）；
      - `GICR_IGROUPR0   = 0xffffffffu`、`GICR_IGRPMODR0 = 0x00000000u`（全部 SGI/PPI 归入 Group 1 NS）；
      - 全部 SGI/PPI 默认优先级 `GICR_IPRIORITYR[0..7] = 0xA0A0A0A0u`；
      - 随后由 `gic_cpu_init_for()` 显式使能 SGI 0–4 与 `cntp_ppi`（优先级 `0x00`）。
   3. **启用并核验 System Register Interface（`ICC_SRE_EL1`）**：
      - 读 `ICC_SRE_EL1`（`S3_0_C12_C12_5`），置位 `SRE`（bit 0），`isb` 后**读回校验** `(sre & 1ULL) != 0`；若仍为 0（固件/EL2 禁用 SRE），返回 `-EIO`。
   4. **显式配置 `ICC_CTLR_EL1`（`S3_0_C12_C12_4`）**：
      - 写 `ICC_CTLR_EL1 = 0`（显式设置 `EOImode = 0` 即写 `ICC_EOIR1_EL1` 同时完成 Priority Drop 与 Deactivate、`CBPR = 0`），避免继承固件可能遗留的 `EOImode = 1` 导致中断卡死。
   5. **配置并读回校验 `ICC_PMR_EL1`（`S3_0_C4_C6_0`）**：
      - 写 `ICC_PMR_EL1 = 0xff`，`isb` 后读回确认 `(pmr & 0xff) != 0`（对齐 GICv2 Phase 2 的 PMR 读回审计契约；若为 0 则返回 `-EIO`）。
   6. **配置 `ICC_BPR1_EL1 = 0`（`S3_0_C12_C12_3`）与使能 `ICC_IGRPEN1_EL1 = 1`（`S3_0_C12_C12_7`）**，随后 `isb`。
   - **宿主测试兼容**：将 `ICC_*` 读写封装为可注入 seam（在 `OS01_HOST_TEST` 下路由至可观察的 mock 寄存器结构体），使宿主测试可直接验证 `ICC_SRE_EL1`、`ICC_CTLR_EL1`、`ICC_PMR_EL1`、`ICC_BPR1_EL1`、`ICC_IGRPEN1_EL1` 的写入值、写入顺序及读回失败路径。

### 3.4 SGI / IPI 内存序、同簇合并与大核数解耦

1. **强制 `dsb ishst` 发布屏障**：
   - 在 `gicv3_emit_sgi1r()` 中，写入 `ICC_SGI1R_EL1`（`S3_0_C12_C11_5`）之前执行 `dsb ishst`，之后执行 `isb`：
     ```c
     __asm__ __volatile__("dsb ishst\n\tmsr S3_0_C12_C11_5, %0\n\tisb"
                          :: "r"(value) : "memory");
     ```
     确保所有普通内存共享数据（如 `need_resched`、TLB shootdown 参数、handler 表）在 IPI 送达目标核前全局可见。
2. **同簇 `(Aff3, Aff2, Aff1)` `TargetList[15:0]` 合并**：
   - `gic_send_sgi_mask()` 在 `GICD_SGIR_FILTER_LIST` 模式下遍历 `targets` 时，将共享相同 `(Aff3, Aff2, Aff1)`（即 `mpidr & ~UINT64_C(0xff)`）的目标核合并到同一个 `target_list |= (1u << aff0)` 中，跨簇变化或遍历结束时仅发射一次 `ICC_SGI1R_EL1`：
     - 例：16 核同簇广播从 16 次 `msr ICC_SGI1R_EL1` 降为 1 次；跨簇 65 核（4×16 + 1）从 65 次降为 5 次。
   - 新增可独立单测的编码辅助函数：
     `uint64_t gicv3_sgi1r_encode_list(uint32_t sgi, uint64_t cluster_mpidr, uint16_t target_list)`，供 `gicv3_sgi1r_encode()` 和 `gic_send_sgi_mask()` 共用。
3. **移除 `ipi_send_logical()` 的 128 核栈掩码上限**：
   - 新增底层单核接口 `void gic_send_sgi_cpu(struct gic_dev *dev, uint32_t sgi, uint32_t cpu)`：在 GICv3 下直接查 `g_cpu_mpidr[cpu]` 并调用 `gicv3_emit_sgi1r(gicv3_sgi1r_encode(sgi, mpidr))`，零栈掩码分配，天然支持至 `GIC_MAX_PREPARED_CPUS (1024)`；`ipi_send_logical()` 在 GICv3 分支直接调用 `gic_send_sgi_cpu()`。

### 3.5 24-bit INTID 派发与 LPI 基础设施

1. **修复 `gic_dev_dispatch()` 的 24-bit INTID 解码与弱符号 LPI 派发 seam**：
   ```c
   uint32_t iar = gic_ack(dev);
   uint32_t intid = dev->is_v3 ? (iar & 0x00ffffffu) : (iar & 0x3ffu);
   if (intid >= 1020u && intid <= 1023u)
       return; /* 1020-1023 特殊/伪中断：绝不查表、绝不写 EOIR */
   ```
   - 当 `intid < 1020u`（SGI/PPI/SPI）：走既有 `handlers[intid]` 表派发；
   - 当 `dev->is_v3 && intid >= GIC_INTID_LPI_FIRST`（`8192u`）：调用 `gicv3_lpi_dispatch(intid, regs)`；
     - 在 `gic.h` 中声明 `__attribute__((weak)) void gicv3_lpi_dispatch(uint32_t intid, pt_regs_t *regs);`；
     - `gic_driver.c` 提供默认弱实现（调用 `dev` / 全局 `unexpected_cb(intid)`），`gicv3_its.c` 提供强实现覆写，保持 `gic_driver.c` 在宿主测试中完全独立可链接；
   - 其他非法保留 INTID（`1024..8191`）：记录 `unexpected_cb(intid)`，按规范执行 `gic_eoi(dev, iar)`（避免非 1020–1023 INTID 永久挂起）。
   - 最后统一写 `gic_eoi(dev, iar)`（GICv3 写 `ICC_EOIR1_EL1`）。

2. **LPI 范围与表内存布局**：
   - 定义 LPI 池范围：`GIC_INTID_LPI_FIRST = 8192u`，`GIC_LPI_POOL_SIZE = 1024u`（覆盖 INTID `8192..9215`，满足 `IDbits >= 14` 即所有支持 LPI 的 GICv3 硬件）。
   - 硬件能力检查：`dev->lpis_supported`（`GICD_TYPER.LPIS` bit 17）且 `dev->lpi_id_bits >= 14u`（`GICD_TYPER.IDbits[23:19] + 1`），且每个已发现的 Redistributor `GICR_TYPER.PLPIS`（bit 0）为 `1`。
   - **LPI Configuration Table（全局共享，1 字节/LPI）**：
     - 按 `id_bits = min(dev->lpi_id_bits, 14u)` 配置 `GICR_PROPBASER.IDbits = id_bits - 1`（`13` → 支持 INTID `8192..16383`，共 8192 个 LPI，表大小 `8 KiB`）。
     - 物理对齐要求：ARM IHI 0069H 要求 `GICR_PROPBASER` 物理基址至少 **4 KiB 对齐**；通过 PMM 2 MiB 页切片分配 8 KiB 清零页，初始字节均为 `0xA0`（Priority `0xA0`，bit 0 `Enable = 0`）。
   - **LPI Pending Table（每 CPU 独立，1 bit/INTID，覆盖 0..2^id_bits - 1）**：
     - `id_bits = 14` 时需 `2^14 / 8 = 2 KiB`，但 ARM IHI 0069H 强制要求 `GICR_PENDBASER` 物理基址 **64 KiB 对齐**（bits `[15:0]` 为属性/保留位）。
     - 为每个逻辑 CPU 分配一个 64 KiB 对齐、64 KiB 跨度、全零初始化的连续物理区域（从 PMM `alloc_pages(ZONE_NORMAL, 1, 0)` 分配的 2 MiB 物理页按 64 KiB 切片分配，每 2 MiB 页可服务 32 核）。
   - **缓存属性位段、非一致降级回写与初始 PoC 刷新（ARM IHI 0069H §12.10.25 / §12.10.27）**：
     - **位段定义**（注意与 `GITS_BASER`/`GITS_CBASER` 的位段差异）：
       - `GICR_PROPBASER` / `GICR_PENDBASER`：`InnerCache` 位于 **bits `[9:7]`**，`Shareability` 位于 **bits `[11:10]`**，`OuterCache` 位于 **bits `[58:56]`**；`GICR_PENDBASER.PTZ` 位于 **bit 62**。
     - **一致性探测与降级回写**：
       1. 首次写入 `InnerCache = RaWaWb (0b111 << 7)` + `Shareability = InnerShareable (0b01 << 10)` + `OuterCache = 0`；
       2. 读回寄存器检查 `Shareability`（bits `[11:10]`）：若硬件将其清零（`0b00`, Non-Shareable），标记 `lpi_non_coherent = true`，并**立即回写降级为 `InnerCache = Non-cacheable (0b001 << 7)`、`OuterCache = 0`、`Shareability = 0b00`**，避免 `Non-Shareable + Cacheable` 属性不匹配；
       3. `GICR_PENDBASER` 置 `PTZ = 1`（bit 62，告知硬件 Pending Table 已全零初始化）。
     - **初始与运行期 PoC 刷新**：
       - 在写 `GICR_CTLR.EnableLPIs = 1` 之前（无论探测结果或至少在 `lpi_non_coherent == true` 时）：
         - 对全局 LPI Configuration Table（8 KiB）执行 `arch_flush_dcache()`（Clean to PoC）；
         - 对本核清零的 LPI Pending Table（64 KiB）执行 **`arch_flush_inval_dcache()`**（Clean & Invalidate to PoC，防止 CPU 脏缓存行后续逐出覆盖硬件写入的 Pending 位）；
       - 运行期每次修改 LPI Configuration Table 字节后：若 `lpi_non_coherent` 则执行 `arch_flush_dcache()`，随后下发 ITS `INV` 命令。
   - **使能顺序与 SMP 弱符号钩子**：
     - **必须在 `GICR_CTLR.EnableLPIs`（bit 0）为 `0` 时**写入 `GICR_PROPBASER` 和 `GICR_PENDBASER`；
     - 随后置位 `GICR_CTLR.EnableLPIs = 1` 并等待 `gicr_wait_rwp(rd)`（`GICR_CTLR.RWP` bit 3）。若固件已将 `EnableLPIs` 置 1，则不得覆写 `PROPBASER`/`PENDBASER`，需 fail-closed 标记 LPI/ITS 不可用并记录警告日志（SPI/PPI/SGI 照常工作）。
     - 在 `gic.h` 中声明 `__attribute__((weak)) int gicv3_lpi_init_cpu(uint32_t cpu_id);` 与 `__attribute__((weak)) int gicv3_its_init_cpu(uint32_t cpu_id);`（`gic_driver.c` 提供返回 `0` 的弱空桩，`gicv3_its.c` 提供强实现）。
     - BSP 在 `gicv3_lpi_init()` 中分配全局 Configuration Table 与所有已发现 CPU 的 Pending Table，并立即对 CPU 0 调用 `gicv3_lpi_init_cpu(0)`；
     - 每个 AP 在 `gic_cpu_init_for(cpu_id)` 完成 `gicv3_cpu_enable_rd()` 后，依次调用 `gicv3_lpi_init_cpu(cpu_id)` 与 `gicv3_its_init_cpu(cpu_id)`。

### 3.6 GICv3 ITS 驱动与 `pci_msi_domain_ops` 集成

#### 3.6.1 固件发现（DTB + ACPI MADT/IORT）与启动/MMIO 映射时序

1. **DTB 发现**：
   - 在 `kernel/arch/aarch64/platform/dtb_parse_pcie.c` 与 `kernel/include/arch/aarch64/pcie.h` 中扩展 `struct aarch64_pcie_topology`：
     ```c
     #define AARCH64_GIC_MAX_ITS 4U

     struct aarch64_its_desc {
         bool     valid;
         uint32_t phandle;       /* DTB phandle (0 for ACPI) */
         uint32_t its_id;        /* ACPI MADT ITS ID (0 for DTB) */
         uint64_t reg_cpu_base;  /* GITS 基址 (Control + Translate 128 KiB) */
         uint64_t reg_size;      /* >= 0x20000 */
     };

     struct aarch64_pcie_msi_map {
         uint32_t rid_base;      /* PCIe RequesterID 起始 */
         uint32_t msi_phandle;   /* 指向 ITS 或 GICv2m 的 phandle / ACPI ITS ID */
         uint32_t out_base;      /* 对应 ITS DeviceID 起始 */
         uint32_t length;        /* DTB: 左闭右开长度 (0=全空间); IORT: 闭区间 id_count */
         bool     is_iort;       /* true: ACPI IORT 语义; false: DTB msi-map 语义 */
         bool     single_map;    /* IORT flags bit 0 (Single Mapping) */
     };
     ```
   - 解析 `compatible = "arm,gic-v3-its"` 节点（含 `msi-controller;`、`reg` 至少 `0x20000` 字节、经过 `pcie_to_cpu_pa()` 翻译、记录 `phandle`）；
   - 解析 PCIe Root Complex 的 `msi-map` 属性（4-cell 元组 `<rid-base msi-controller msi-base length>`，每个 Root 最多存 8 条映射，`is_iort = false`）：
     - 匹配条件：`length == 0` 或 `rid >= rid_base && (rid - rid_base) < length`；
     - 翻译结果：`device_id = (rid - rid_base) + out_base`。
     - 若仅有 `msi-parent` 而无 `msi-map`，则默认 `device_id = rid`。

2. **ACPI 发现（MADT Type `0x0F` + `IORT`）**：
   - `boot/uefi/arch/aarch64/acpi_early.c`：将 `ACPI_PACK_MAX_TABLES` 从 `4u` 增至 `5u`，增加打包 `IORT` 表（签名 `"IORT"`，最小长度 48 字节），确保内核在 `AARCH64_BOOT_MAP_END` 内安全读取；
   - `shared/include/arch/aarch64/acpi.h` & `shared/src/acpi_parse.c`：
     - 解析 MADT Type `0x0F`（GIC ITS Structure，长度 ≥ 20）：提取 `its_id`（offset 4, u32）与 `base_addr`（offset 8, u64），记录至 `out->its[AARCH64_ACPI_MAX_ITS]`（默认 `size = 0x20000u`）；
     - 解析 `IORT` 表（ARM DEN 0049E §3.1.1）：
       - 校验表头长度 ≥ 48、`node_count` 与 `node_offset` 边界；
       - 收集 Type `0`（ITS Group Node）的节点偏移 → `its_id`（取首个 ITS identifier）；
       - 收集 Type `2`（Root Complex Node）的 `pci_segment_number` 及其 `ID Mapping Array`：
         - 严格做 32 位防溢出校验：`id_map_off <= node_len` 且 `id_map_count <= (node_len - id_map_off) / 20u`（每条映射 20 字节）；
         - 仅当 `output_reference` 命中已收集的 Type `0`（ITS Group Node）时，记录 `(segment, input_base, id_count, output_base, its_id, single_map = (flags & 1u) != 0)`（最多 16 条；指向 Type 4 SMMU 等非 Type 0 节点安全忽略）；
       - **IORT RID → DeviceID 匹配语义（区别于 DTB `msi-map`）**：
         - 若 `single_map == true`（`flags & 1u`）：忽略 `id_count`，任意 `rid` 均命中并映射为 `device_id = out_base`；
         - 否则：`id_count` 为 **Number of IDs minus 1**（闭区间），命中条件为 `rid >= rid_base && (rid - rid_base) <= length`，映射为 `device_id = (rid - rid_base) + out_base`。
   - `kernel/arch/aarch64/platform/dtb.c` 的 `acpi_init_platform()` 将 `acpi->its[]` 与 `IORT` 映射导入 `s_pcie_topology`。

3. **锁定的启动时序与 `[0, 2 GiB)` / `>= 2 GiB` ITS MMIO 映射策略**：
   - `kernel/arch/aarch64/boot/main.c` 中 `arch_boot_controllers(bootctx)` 的精确调用顺序锁定为：
     1. `dtb_init(bootctx)`（解析 DTB 或 ACPI MADT/MCFG/IORT，填充平台与 PCIe/ITS 拓扑）
     2. `aarch64_pcie_prepare(bootctx)`（映射 ECAM 与 GICv2m）
     3. `gic_prepare_targets()`（扫描全部 Redistributor，记录 `virt_base`/`phys_base`/`processor_number`/`plpis`）
     4. `gic_init()`（初始化 GICD、BSP Redistributor 与 CPU Interface）
     5. `gicv3_lpi_init()`（分配 LPI Configuration Table 与每核 Pending Table，并初始化 BSP CPU 0 的 LPI）
     6. `gicv3_its_init(bootctx)`（映射 ITS MMIO、初始化 ITS 表与命令队列，仅对 BSP CPU 0 下发 `MAPC(0)`+`INVALL(0)`+`SYNC(0)`）
     - 以上 6 步**全部在 `arch_boot_percpu()` 调用 `smp_starting_enter()` 关闭 VMM Gate 之前**完成，且早于 `arch_boot_devices()` 中的 PCI 枚举与 MSI 分配；即使 `topo->root_count == 0` 也不会被 `aarch64_pcie_prepare()` 提前跳过。
   - **防止 `[0, 2 GiB)` 页表属性冲突（`AARCH64_PT_ECONFLICT`）**：
     - OS01 启动页表在 `[0, 2 GiB)` 内将未纳入 `early_mmio` 的 2 MiB 块映射为 Normal 内存，后续调用 `aarch64_boot_mmio_map()` 会因属性冲突返回 `AARCH64_PT_ECONFLICT`。
     - 因此，在 UEFI `boot/uefi/arch/aarch64/boot.c`（ACPI `acpi.its[]`）与 `boot/uefi/arch/aarch64/fdt_early.c`（DTB `arm,gic-v3-its`）中，凡位于 `[0, 2 GiB)` 且满足 `device_blocks <= 1024u` 约束的 ITS 区域均纳入 `early_mmio`（内核通过 `ARCH_PAGE_OFFSET + pa` 直接复用已映射的 Device-nGnRnE 块）；
     - 位于 `>= 2 GiB` 的 ITS 区域由 `gicv3_its_init(bootctx)` 直接调用 `aarch64_boot_mmio_map(bootctx, pa, size, &va)` 映射为 Device-nGnRnE（此时 VMM Gate 尚未关闭）。

#### 3.6.2 ITS 硬件初始化与单/两级 `GITS_BASER` 表

在 `kernel/arch/aarch64/intr/gicv3_its.c`（独立编译单元，与 `gic_driver.c` 同样保持低依赖、可宿主测试）中实现：

1. **能力探测**：
   - 读取 `GITS_TYPER`（偏移 `0x0008`，64 位）：
     - 校验 `physical = (typer & 1ULL) != 0`（bit 0 == 1，支持物理 LPI；否则跳过该 ITS 实例）；
     - `itt_entry_size = ((typer >> 4) & 0xFu) + 1u`（字节）；
     - `id_bits = ((typer >> 8) & 0x1Fu) + 1u`（最大 EventID 位数）；
     - `dev_bits = ((typer >> 13) & 0x1Fu) + 1u`（最大 DeviceID 位数）；
     - `pta = (typer >> 19) & 1u`（`0` = `MAPC` 使用 `GICR_TYPER.Processor_Number`，`1` = `MAPC` 使用 Redistributor 物理基址 `RDbase >> 16`）；
     - `hcc = (typer >> 24) & 0xFFu`（硬件内置 Collection 数量，供无 `Type == 4` `GITS_BASER` 时校验容量）；
     - `cil = (typer >> 36) & 1u`（Collection ID 位数）。
   - 若 `GITS_CTLR`（`0x0000`）初始 `Enabled == 1`，先写 `0` 并轮询 `GITS_CTLR.Quiescent`（bit 31）为 `1`（超时返回 `-ETIMEDOUT`）。

2. **`GITS_BASER<0..7>`（偏移 `0x0100 + n*8`，64 位）配置**：
   - **缓存属性位段（ARM IHI 0069H §12.14.3 / §12.14.4）**：`GITS_BASER<n>` 与 `GITS_CBASER` 中 `InnerCache` 位于 **bits `[61:59]`**，`OuterCache` 位于 **bits `[55:53]`**，`Shareability` 位于 **bits `[11:10]`**（与 `GICR_PROPBASER`/`PENDBASER` 的 `[9:7]` 不同）。
   - **一致性探测与降级回写**：写 `GITS_BASER` / `GITS_CBASER` 时先置 `InnerCache = RaWaWb (0b111ULL << 59)`、`Shareability = InnerShareable (0b01ULL << 10)`、`OuterCache = 0`；若读回 `Shareability == 0b00`，标记 `its->non_coherent = true`，并立即回写降级为 `InnerCache = Non-cacheable (0b001ULL << 59)`、`OuterCache = 0`、`Shareability = 0b00`。
   - 扫描 8 个 `GITS_BASER` 槽位，按 `Type`（bits `[58:56]`）识别：
     - `Type == 1`（Devices Table）：
       - 读 `EntrySize = ((baser >> 48) & 0x1Fu) + 1u`；
       - 计算扁平全表大小 `flat_bytes = (1ULL << dev_bits) * entry_size`；
       - **单级策略**：若 `flat_bytes <= 65536u`（例如 `dev_bits <= 13`），分配单块 64 KiB 连续清零页，设置 `Indirect = 0`、`PageSize = 64 KiB`（若硬件不支持 64 KiB 则降级试探 16 KiB → 4 KiB，写回读回确认）；
       - **两级间接策略（处理 `dev_bits = 15..24` 的 QEMU/实机场景）**：若 `flat_bytes > 65536u`，探测硬件是否支持 `Indirect`（bit 62）：
         - 写 `Indirect = 1` 并读回确认；
         - 分配 1 个 L1 页（`psz` = 64 KiB，不支持则降级 16 KiB / 4 KiB），记录 `its->l1_entries = psz / 8u` 与 `its->entries_per_l2 = psz / entry_size`；
         - L2 页按需分配（在 `MAPD` 首次映射某个 `device_id` 时，先严格校验 `device_id < (1ULL << its->dev_bits)` 且 `l1_idx = device_id / its->entries_per_l2 < its->l1_entries`，超界返回 `-ERANGE`；再分配 1 个 `psz` 清零页，若 `non_coherent` 则先对 L2 页执行 `arch_flush_dcache()`，写入 L1 表项 `L2_phys | (1ULL << 63)`，若 `non_coherent` 再对 L1 表项执行 `arch_flush_dcache()`）；
         - 若硬件不支持 `Indirect` 且 `flat_bytes > 2 MiB`，fail-closed 返回 `-ENOMEM` 而不耗尽系统内存。
     - `Type == 4`（Interrupt Collections Table）：
       - 分配 1 个 `psz`（64 KiB / 16 KiB / 4 KiB）清零页，`Indirect = 0`，`Valid = 1`，覆盖至 `GIC_MAX_PREPARED_CPUS (1024)` 个 Collection；
       - 若硬件无 `Type == 4` 槽位（使用内部 SRAM Collection），检查 `its->hcc >= 1u`（若 `hcc == 0` 返回 `-ENODEV`；各核 `MAPC` 时校验 `cpu_id < its->hcc`）。
   - **启用前 PoC 刷新**：在 `GITS_CTLR.Enabled = 1` 前，对初始清零的 `GITS_BASER` Device/Collection 表与 `GITS_CBASER` 命令队列执行 `arch_flush_dcache()`（当 `its->non_coherent` 时）。

3. **命令队列（`GITS_CBASER` `0x0080` / `GITS_CWRITER` `0x0088` / `GITS_CREADR` `0x0090`）**：
   - 分配 64 KiB 对齐、64 KiB 大小的连续清零页（`2048` 条 32 字节命令）；
   - 写 `GITS_CBASER = phys | (15u) /* 16*4KiB=64KiB */ | Shareability | InnerCache | (1ULL << 63)`，执行一致性读回探测与必要的非一致降级回写；
   - 写 `GITS_CWRITER = 0`；
   - 置位 `GITS_CTLR = 1u`（`Enabled = 1`）。

4. **命令提交、编码与 SMP 并发控制**：
   - 每个 ITS 实例持有独立自旋锁 `spinlock_T cmd_lock`（在 `OS01_HOST_TEST` 下为空宏，对齐 `gicv2m_msi.c` 模式）；
   - 命令构建（严格按 ARM IHI 0069H §5.13 32 字节小端编码）：
     - `MAPC`（opcode `0x09`）：将 `ICID = cpu` 映射到 `RDbase`（`pta=1` 时为 `redist_info.phys_base >> 16`，`pta=0` 时为 `redist_info.processor_number`），`V = 1`；
     - `MAPD`（opcode `0x08`）：
       - 选定 `event_id_bits`（最小整数满足 `(1ULL << event_id_bits) >= num_events` 且 `1 <= event_id_bits <= its->id_bits`）；
       - DW1 `[4:0]` `Size = event_id_bits - 1`（明确为 **EventID 位数减 1**，而非字节数对数）；
       - 分配 256 字节对齐的清零 ITT 页，字节数 `itt_bytes = max(256ULL, (1ULL << event_id_bits) * its->itt_entry_size)`，物理地址写入 DW2 `[51:8]`（`itt_phys & ~0xFFULL`），DW2 bit 63 `V = 1`（解绑时 `V = 0`）；
       - 非一致 ITS 提交 `MAPD` 前对新建 ITT 页执行 `arch_flush_dcache()`；
     - `MAPTI`（opcode `0x0A`）：将 `(DeviceID, EventID)` 映射到 `(pINTID = lpi, ICID = target_cpu)`；
     - `DISCARD`（opcode `0x0F`）：撤销 `(DeviceID, EventID)` 的待决状态；
     - `INV`（opcode `0x0C`） / `INVALL`（opcode `0x0D`）：刷新 Redistributor 对 LPI Configuration Table 的缓存；
     - `SYNC`（opcode `0x05`）：等待指定 `RDbase` 观察到之前所有命令生效。
   - 每次提交批命令后：若 `its->non_coherent` 则 `arch_flush_dcache()` 刷新写入槽位，执行 `dsb ishst`，更新 `GITS_CWRITER`（偏移量，8 字节写），轮询 `GITS_CREADR == GITS_CWRITER`（检测 bit 0 `Stalled` 与超时返回 `-ETIMEDOUT`）。
   - **SMP 安全初始化时序**：
     - `gicv3_its_init(bootctx)` 仅对已唤醒且已开启 LPI 的 **BSP（CPU 0）** 下发 `MAPC(0)` + `INVALL(0)` + `SYNC(0)`（绝不对仍处于 `ChildrenAsleep=1` 的 AP 发 `SYNC`）；
     - 每个 AP 在 `gic_cpu_init_for(cpu_id)` 完成 `gicv3_cpu_enable_rd()` 与 `gicv3_lpi_init_cpu(cpu_id)` 后，调用 `gicv3_its_init_cpu(cpu_id)`，在 `cmd_lock` 保护下向全部已就绪 ITS 实例下发本核的 `MAPC(cpu_id)` + `INVALL(cpu_id)` + `SYNC(cpu_id)`。

#### 3.6.3 `pci_msi_domain_ops` 后端与路由选择

1. **后端实现（`gicv3_its.c`）**：
   - `supported(pdev)`：检查 `gic_is_v3()`、LPI 已就绪、且 `pdev` 所在 `(domain, bus, dev, func)` 通过 `msi-map` / `IORT` 命中一个已就绪的 ITS 实例。
   - `alloc_vectors(pdev, count, contiguous_pow2, out_vecs)`：
     - 从全局 LPI 位图池（`8192..9215`，1024 位）分配 `count` 个 LPI；
     - 为该 PCI 设备按需创建 `struct its_device`（记录 `device_id`、已分配 ITT 页、`event_id_bits`、`nr_events`、引用计数），校验 `device_id` 未越界并执行 `MAPD`（按 `max(count, 32)` 向上取 2 的幂计算 `event_id_bits`，避免单设备多次分配重映射）；
     - 填充 `out_vecs[i]`：
       - `arch_irq = lpi`（`8192 + idx`）；
       - `msg.address = its->reg_cpu_base + 0x10040ULL`（`GITS_TRANSLATER`，注意：32 位 MSI 设备需校验 `msg.address <= 0xFFFFFFFFULL`，不满足且设备不支持 64-bit MSI 时由核心层或后端拒绝并返回 `-ENOTSUP`）；
       - `msg.data = event_id`（`0..count-1`，天然满足多向量 MSI `contiguous_pow2` 所需的 `data[i] == data[0] + i` 且 `data[0] == 0` 对齐）。
   - `bind_handler(pdev, vec, handler, ctx, name)`：
     - 注册 LPI handler 到 `s_lpi_handlers[lpi - GIC_INTID_LPI_FIRST]`；
     - `arch_publish_handler_table()`；
     - 更新 LPI Configuration Table 字节 `prop[lpi - 8192] = 0xA0u | 0x01u`（Priority `0xA0`, Enable=1），非一致时 `arch_flush_dcache()`；
     - 下发 `MAPTI(dev_id, event_id, lpi, collection=0)` + `INV(dev_id, event_id)` + `SYNC(cpu 0)`。
   - `unbind_handler(pdev, vec)`：
     - 清 `prop[lpi - 8192]` bit 0（禁能 LPI），非一致时 `arch_flush_dcache()`；
     - 下发 `INV(dev_id, event_id)` + `DISCARD(dev_id, event_id)` + `SYNC(cpu 0)`；
     - 清空 LPI handler 槽位并 `arch_publish_handler_table()`。
   - `free_vectors(pdev, vecs, count)`：
     - 释放 LPI 位图槽位；当设备引用计数归零时下发 `MAPD(V=0)` + `SYNC` 并归还 ITT 内存。
   - `map_msix_table` / `unmap_msix_table`：直接复用 `aarch64_pci_map_mmio_dev()`（与 `gicv2m_msi.c` 完全一致）。

2. **`arch_pci_msi_domain()` 选择顺序**（`kernel/arch/aarch64/intr/gicv2m_msi.c`）：
   1. 若 `gicv3_its_msi_domain_ops` 存在且 `supported(pdev)` 为真 → 返回 GICv3 ITS 后端；
   2. 否则若 `gicv2m_msi_supported(pdev)` 为真 → 返回 GICv2m 后端；
   3. 否则若 `bcm2712_mip_msi_domain_ops` 存在且 `supported(pdev)` 为真 → 返回 RPi5 MIP 后端；
   4. 否则返回默认不支持的 ops（返回 `-ENOTSUP`）。

### 3.7 内存映射、512 B 栈帧与兼容性契约

- **512 B 栈帧预算（`-Wframe-larger-than=512`）**：所有新增函数禁止在栈上放置大型描述符或表缓冲（`gic_prepare_targets()` 中的 `desc` 改为 `static`，`acpi_init_platform()` 保持 `kmalloc`）；`parse_madt()` 临时 `0x0B` 地址表控制在 `<= 256 B`；`gicv3_its_init()` 与命令结构体保持栈帧 `< 256 B`。
- **不破坏 `struct boot_context` ABI**：本期不修改 `struct boot_context` 布局与版本（ACPI `IORT` 直接随 `acpi_early.c` 打包进现有 `acpi_rsdp` 缓冲区，DTB `arm,gic-v3-its` 直接由现有 DTB blob 解析）。
- **物理页对齐分配**：LPI Pending Table（64 KiB 对齐）、ITS `CBASER`（64 KiB 对齐）、`GITS_BASER`（64 KiB/4 KiB 对齐）均通过 `alloc_pages(ZONE_NORMAL, 1, 0)`（2 MiB 物理连续且 2 MiB 对齐）配合内部 64 KiB 切片分配器分配，保证物理连续性与对齐，同时不修改通用 PMM 接口。
- **GICv2 零回归**：所有 GICv2 逻辑分支、hosttest mock 与 QEMU `gic-version=2` 行为保持 100% 兼容。

---

## 4. 错误语义与 Fail-Closed 契约

| 故障场景 | 检测点 | 预期行为 |
|---|---|---|
| `GICD_PIDR2.ArchRev` 非 3/4 | `gic_dev_init_v3()` | 返回 `-ENODEV`，`gic_init()` 记录错误并停机 |
| `GICD_CTLR.RWP`（bit 31）或 `GICR_CTLR.RWP`（bit 3）超时 | `gicd_wait_rwp()` / `gicr_wait_rwp()` | 返回 `-ETIMEDOUT`，初始化阶段停机；运行期 `gic_spi_disable_sync()` 返回 `-ETIMEDOUT` |
| `GICR_WAKER.ChildrenAsleep` 超时 | `gicv3_cpu_enable_rd()` | 返回 `-ETIMEDOUT`，触发 `gic_init_fatal(cpu_id)`（AP 在 online/ACK 前停驻） |
| `ICC_SRE_EL1.SRE` 读回为 0 或 `ICC_PMR_EL1` 读回为 0 | `gicv3_cpu_enable_rd()` | 返回 `-EIO`，触发 `gic_init_fatal(cpu_id)` |
| GICv3 `Aff0 >= 16`、重复/缺失 Redistributor、常规区间无 `Last` 位 | `gic_prepare_targets()` | 释放临时内存，返回 `-1`，BSP 在任何 `CPU_ON` 前停机 |
| 固件已将 `GICR_CTLR.EnableLPIs` 置 1 | `gicv3_lpi_init_cpu()` | 不覆写 `PROPBASER`/`PENDBASER`，标记 LPI/ITS 不可用并打印警告（SPI/PPI/SGI 照常工作） |
| 无 ITS 节点 / `GITS_TYPER.Physical == 0` / 无 `IORT` / 无 `msi-map` | `gicv3_its_init()` / `supported()` | 优雅降级：ITS 后端 `supported()` 返回 `false`，PCIe 设备可继续走 INTx 或轮询，不影响系统启动 |
| `MAPD` DeviceID 越界（`>= 2^dev_bits` 或 `l1_idx >= l1_entries`） | `its_map_device()` | 返回 `-ERANGE`，不越界写 L1 表并回滚已分配资源 |
| ITS 命令队列 `Stalled` 或超时 | `its_cmd_flush()` | 返回 `-ETIMEDOUT`，中止当前 `bind_handler`/`alloc_vectors` 并回滚已分配资源 |
| LPI 池耗尽或 32-bit MSI 无法寻址 >4 GiB `GITS_TRANSLATER` | `gicv3_its_msi_alloc_vectors()` | 返回 `-ENOSPC` / `-ENOTSUP`，无位图泄漏 |

---

## 5. 验收标准与测试矩阵

| 层级 | 测试对象与命令 | 必须观察到的验收证据 |
|---|---|---|
| **宿主单测（新增/更新）** | `test_gicv3_mpidr_ipi`（独立期望常量 oracle + 64 KiB `gicd_mock`）、`test_gicv3_core`（新增）、`test_gicv3_its`（新增）、`test_aarch64_topology_parse`（扩展 MADT `0x0B`/`0x0F` + `IORT`）、`test_gic_driver`（GICv2 回归） | 1) 64-bit `IROUTER`/`TYPER` 访问、24-bit `IAR` 解码与 LPI `8192+` 派发、1020–1023 不查表不 EOI；<br>2) `gic_irq_enable`/`disable`/`set_pending`/`clear_pending` 对 0–31 走当前 CPU `GICR_SGI_BASE` 且等待 `GICR_CTLR.RWP` bit 3；<br>3) `ICC_CTLR_EL1=0`、`ICC_SRE_EL1`/`ICC_PMR_EL1` 读回失败 fail-closed、`WAKER` 超时失败、`GICD_CTLR.DS` RMW 保留；<br>4) `VLPIS=1` 256 KiB 步长扫描与 ACPI `0x0B` 排序合并/单帧路径；<br>5) 同簇 SGI1R 合并次数校验与 256+ 核 `ipi_send_logical`；<br>6) `gic_spi_get_state`/`restore_state` GICv3 往返及 `!has_irouter` 拒绝；<br>7) ITS 单级与两级间接 `GITS_BASER`（含 L1 越界拒绝）、非一致降级回写与 PoC 刷写、`MAPC`/`MAPD`（`event_id_bits - 1`）/`MAPTI`/`DISCARD`/`INV`/`SYNC` 命令编码、LPI 分配/绑定/解绑/释放与失败回滚；<br>8) ACPI MADT `0x0B`/`0x0F` + `IORT`（`Single Mapping` + 闭区间 `id_count` + 溢出防卫）。 |
| **静态与构建门禁** | `make PROFILE=x86_64-clang check-test-catalog test-host`<br>`make PROFILE=x86_64-clang lib kernel.bin validate-uefi`<br>`for p in qemu-virt rpi5 dragon-q8b; do make PROFILE=aarch64-clang AARCH64_PLATFORM=$p aarch64-uefi-kernel build/aarch64-clang/uefi/BOOTAA64.EFI; done` | 全部 0 退出、无 `-Wframe-larger-than=512` 告警、UEFI 增量构建无 LLP64 告警。 |
| **QEMU GICv2 零回归** | `make PROFILE=aarch64-clang AARCH64_GIC_VERSION=2 test-aarch64 MODE=smp`<br>`python3 qemutests/aarch64_gic_spi.py --gic-version 2 ...`<br>`python3 qemutests/pci_msi_e2e.py --arch aarch64 --gic-version 2 ...` | 既有 GICv2 / GICv2m 验收全部 PASS。 |
| **QEMU GICv3 E2E** | `make PROFILE=aarch64-clang AARCH64_GIC_VERSION=3 AARCH64_SMP_MATRIX="1 2 4" test-aarch64 MODE=smp`<br>`python3 qemutests/aarch64_gic_spi.py --gic-version 3 ...`<br>`python3 qemutests/pci_msi_e2e.py --arch aarch64 --gic-version 3 ...`<br>`python3 qemutests/aarch64_systest.py --gic-version 3 ...` | 1) `[gic] GICv3 driver: intids=...` + SMP 1/2/4 核 CNTP/SGI/IPI/TLB shootdown 全部 PASS；<br>2) PL011 RX SPI 在 GICv3 下 `handled count=1`；<br>3) `virt,gic-version=3` 上 `qemu-xhci` 经 GICv3 ITS 触发真实硬件 LPI（INTID ≥ 8192）MSI-X 与 MSI 中断、Mask/Unmask 与干净拆除全部 PASS；<br>4) `aarch64_systest.py` 在 GICv3 下完整通过。 |
