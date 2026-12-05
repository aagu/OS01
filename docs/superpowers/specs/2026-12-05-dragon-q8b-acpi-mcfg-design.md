# Dragon Q8B ACPI MCFG (PCIe ECAM 枚举) 设计规格

## 1. 目标与验收范围

在 Radxa Dragon Q8B（Qualcomm SC8280XP，UEFI + ACPI 启动）上打通 ACPI `MCFG` 到 AArch64 PCIe ECAM 的枚举闭环：
- UEFI loader 打包传递固件 ACPI `MCFG` 表；
- 共享 ACPI 解析器解析 `MCFG` 中的 ECAM 分配条目；
- 内核将解析结果写入 `aarch64_pcie_topology`，复用现有的 ECAM 映射、PCI 枚举与 `/dev/pci` 发布路径；
- 用户态 `lspci`（含 `-n`、`-x`、`-v`）在 Q8B 真机上能够列出 PCIe 设备并正常退出，不再报 `lspci: cannot open /dev/pci`。

**不在本期范围内**：
- ACPI `IORT`、DSDT/SSDT AML 解析、`_CRS` 资源窗口提取与 `_PRT` 中断路由；
- PCIe 设备驱动（如 NVMe）或 MSI/MSI-X 中断路由。

---

## 2. 现状与约束

1. **UEFI ACPI handoff 裁剪**：[acpi_early.c](../../../../boot/uefi/arch/aarch64/acpi_early.c) 在构造传递给内核的精简 XSDT 时，仅扫描并拷贝 `SPCR`、`APIC`（MADT）、`GTDT` 三张表，导致原始固件中的 `MCFG` 未进入 handoff buffer。
2. **共享解析器缺失 `MCFG`**：[acpi.h](../../../../shared/include/arch/aarch64/acpi.h) 与 [acpi_parse.c](../../../../shared/src/acpi_parse.c) 仅解析 `SPCR`、`APIC`、`GTDT`。
3. **内核 PCIe 拓扑仅由 DTB 填充**：[pci.c](../../../../kernel/arch/aarch64/bus/pci.c) 的 `aarch64_pcie_prepare()` 从 `aarch64_pcie_topology_get()` 获取根复合体，但 [dtb.c](../../../../kernel/arch/aarch64/platform/dtb.c) 在 ACPI 引导路径下未填充 `s_pcie_topology`，导致 `root_count == 0`、`arch_pci_backend()` 返回 `NULL`、`/dev/pci` 无任何设备节点。
4. **ABI 冻结约束**：`struct boot_context`（216 字节 v6）保持零修改。

---

## 3. 详细设计

### 3.1 UEFI ACPI 打包层（`boot/uefi/arch/aarch64/acpi_early.c`）
- 将 `struct acpi_pack_plan` 中的 `tbls` / `lens` 数组容量从 `3` 扩为 `4`，在扫描 XSDT 时增加匹配 `"MCFG"`（仅记录首个有效 `MCFG` 表）。
- `MCFG` 作为**可选表**处理：若固件 XSDT 中不存在 `MCFG`，`n_tbl` 仍为 3，不影响无 PCIe 的 ACPI 平台。
- `acpi_plan_handoff()` 与 `aarch64_acpi_pack_handoff()` 的空间测算、8 字节对齐与 XSDT/RSDP 校验和修复自动覆盖第 4 张表。

### 3.2 共享 ACPI 解析层（`shared/include/arch/aarch64/acpi.h` & `shared/src/acpi_parse.c`）
- 在 `shared/include/arch/aarch64/acpi.h` 中新增：
  ```c
  #define AARCH64_ACPI_MAX_MCFG_ALLOCS 8u

  struct aarch64_acpi_mcfg_alloc {
      uint64_t base_addr;
      uint16_t segment;
      uint8_t  bus_start;
      uint8_t  bus_end;
  };
  ```
- 在 `struct aarch64_acpi_info` 中新增 `uint32_t mcfg_count;` 与 `struct aarch64_acpi_mcfg_alloc mcfg[AARCH64_ACPI_MAX_MCFG_ALLOCS];`。
- 在 `shared/src/acpi_parse.c` 中新增 `parse_mcfg(const uint8_t *t, uint32_t len, struct aarch64_acpi_info *out)`：
  - 标准 ACPI `MCFG` 表包含 36 字节 SDT 头 + 8 字节保留字段（共 44 字节），其后每条 Allocation Structure 为 16 字节：
    - `+0`（8B）：`base_addr`（ECAM 物理基址）
    - `+8`（2B）：`segment`（PCI Segment Group / domain）
    - `+10`（1B）：`start_bus`
    - `+11`（1B）：`end_bus`
    - `+12`（4B）：`reserved`
  - 若 `len < 44u`（无任何条目或截断表头），直接返回不修改 `mcfg_count`。
  - 逐条校验：跳过 `base_addr == 0`、`(base_addr & 0xFFFULL) != 0`（非 4 KiB 对齐）、`bus_start > bus_end`、或 `active_size = ((uint64_t)(bus_end - bus_start + 1u)) << 20` 与 `base_addr` 相加发生 `uint64_t` 溢出的条目。
  - 若合法条目超过 `AARCH64_ACPI_MAX_MCFG_ALLOCS`，停止追加并忽略多余条目，不返回错误。
- 在 `aarch64_acpi_parse()` 的 XSDT 遍历循环中增加 `acpi_sig_eq(t, "MCFG")` 分支调用 `parse_mcfg()`。

### 3.3 内核 ACPI → PCIe 拓扑对接（`kernel/arch/aarch64/platform/dtb.c`）
- 在 `dtb_early_init()` 的 ACPI 分支中（在 `kfree(acpi)` 之前）：
  - 先将 `s_pcie_topology` 清零；
  - 遍历 `acpi->mcfg[0 .. min(acpi->mcfg_count, AARCH64_PCIE_MAX_ROOTS) - 1]`，为每个条目填充 `s_pcie_topology.roots[idx]`：
    - `valid = true`
    - `kind = AARCH64_PCIE_CTRL_ECAM_GENERIC`
    - `domain = acpi->mcfg[i].segment`
    - `bus_start = acpi->mcfg[i].bus_start`
    - `bus_end = acpi->mcfg[i].bus_end`
    - `reg_cpu_base = acpi->mcfg[i].base_addr`
    - `reg_size = ((uint64_t)(bus_end - bus_start + 1u)) << 20`
    - `range_count = 0`
  - 更新 `s_pcie_topology.root_count`；若 `acpi->mcfg_count > AARCH64_PCIE_MAX_ROOTS`，通过 `kputs` 输出提示并截断，不触发 panic。

### 3.4 ECAM 映射与设备枚举（现有路径复用）
- `aarch64_pcie_prepare()`（[pci.c](../../../../kernel/arch/aarch64/bus/pci.c)）自动消费 `aarch64_pcie_topology_get()`：
  - 通过 `pcie_map_device_window_2m()` 校验 ECAM 窗口不与 UEFI RAM / Boot Block 冲突，并以 2 MiB `Device-nGnRnE` 映射；
  - 任一 root 映射失败仅跳过该 root，不影响其余 root 或系统启动。
- 通用 PCI 扫描（[core.c](../../../../kernel/bus/pci/core.c)）因 `range_count == 0` 在 `translate_resource()` 时将 BAR 标为 `valid = false`，同时保留设备本身（Vendor/Device/Class/Revision/IRQ/Config Space），并由 `pci_devfs_register_all()` 发布到 `/dev/pci/<domain>:<bus>:<slot>.<fn>/`。

---

## 4. 错误处理与安全性
- **不阻断启动**：无 `MCFG`、`MCFG` 长度无效或全部条目非法时，`s_pcie_topology.root_count` 为 `0`，系统沿用既有 ACPI 流程启动，不引发致命错误。
- **不引入未校验 MMIO 访问**：所有 `MCFG` 声明的 ECAM 物理窗口均须通过 `pcie_map_device_window_2m()` 与 UEFI 内存映射冲突检查后才会进入 `s_ready_roots[]`。

---

## 5. 验证计划
1. **宿主测试**：在 [test_aarch64_topology_parse.c](../../../../hosttests/cases/test_aarch64_topology_parse.c) 中新增用例，验证：
   - 含 `MCFG`（单条及多 segment）时的 `aarch64_acpi_pack_handoff()` + `aarch64_acpi_parse()` 往返解析；
   - 无 `MCFG` 时的向后兼容；
   - 短表头、未对齐 `base_addr`、倒置 `bus_start > bus_end`、地址溢出及超过 `AARCH64_ACPI_MAX_MCFG_ALLOCS` 上限时的截断与容错。
   - 运行 `make PROFILE=x86_64-clang test-host` 与 `make test-static`。
2. **构建与 QEMU 回归**：
   - 构建 `make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b aarch64-uefi`；
   - 运行 AArch64 PCIe ECAM QEMU 回归，确认 DTB 平台无回归。
3. **Dragon Q8B 真机实测**：
   - 使用新构建的镜像在 Q8B 冷启动，核查内核日志中的 `pcie: ready ... ECAM root(s)` 与 `pci_devfs: published ...`；
   - 在 `ash` 中运行 `lspci`、`lspci -n`、`lspci -x` 与 `lspci -v`，确认正常输出 PCIe 设备信息且退出码为 `0`。
