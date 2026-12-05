# Dragon Q8B ACPI MCFG (PCIe ECAM 枚举) 设计规格

## 1. 目标与验收范围

在 Radxa Dragon Q8B（Qualcomm SC8280XP，UEFI + ACPI 启动）上打通 ACPI `MCFG` 到 AArch64 PCIe ECAM 的枚举闭环：
- UEFI loader 打包传递固件 ACPI `MCFG` 表，并修复 AArch64 UEFI 增量构建对 ACPI 源文件与头文件的依赖追踪；
- 共享 ACPI 解析器解析 `MCFG` 中的 ECAM 分配条目（含 `bus_start > 0` 语义、重复 `segment` 去重与边界校验）；
- 内核将解析结果写入 `aarch64_pcie_topology`，复用现有的 ECAM 映射、PCI 枚举与 `/dev/pci` 发布路径；
- 用户态 `lspci`（含 `-n`、`-x`、`-v`）在 Q8B 真机上能够列出 PCIe 设备并正常退出（退出码 `0`），不再报 `lspci: cannot open /dev/pci`。

**不在本期范围内**：
- ACPI `IORT`、DSDT/SSDT AML 解析、`_CRS` 资源窗口提取与 `_PRT` 中断路由；
- PCIe 设备驱动（如 NVMe）或 MSI/MSI-X 中断路由；
- 同一 PCI Segment 内拆分多段不连续 bus range 的多 root 匹配支持（本期按每 domain 单条连续 bus range 处理）。

## 2. 现状与约束

1. **UEFI ACPI handoff 裁剪**：[acpi_early.c](../../../boot/uefi/arch/aarch64/acpi_early.c) 在构造传递给内核的精简 XSDT 时，仅扫描并拷贝 `SPCR`、`APIC`（MADT）、`GTDT` 三张表（循环上限硬编码为 `3`），导致原始固件中的 `MCFG` 未进入 handoff buffer。
2. **UEFI 增量构建依赖缺口**：[boot/uefi/Makefile](../../../boot/uefi/Makefile) 的 `UEFI_LAYOUT_HEADERS` 未包含 `shared/include/arch/aarch64/acpi.h`；[mk/components/uefi.mk](../../../mk/components/uefi.mk) 的 AArch64 `UEFI_BOOT_SRCS` 未包含 `boot/uefi/arch/aarch64/acpi_early.c` 与 `shared/src/acpi_parse.c`，`UEFI_BOOT_INPUTS` 未包含 `shared/include/arch/aarch64/acpi.h`。
3. **共享解析器缺失 `MCFG`**：[acpi.h](../../../shared/include/arch/aarch64/acpi.h) 与 [acpi_parse.c](../../../shared/src/acpi_parse.c) 仅解析 `SPCR`、`APIC`、`GTDT`。
4. **内核 PCIe 拓扑仅由 DTB 填充**：[pci.c](../../../kernel/arch/aarch64/bus/pci.c) 的 `aarch64_pcie_prepare()` 从 `aarch64_pcie_topology_get()` 获取根复合体，但 [dtb.c](../../../kernel/arch/aarch64/platform/dtb.c) 在 `dtb_init()` → `acpi_init_platform()` 路径下未填充 `s_pcie_topology`，导致 `root_count == 0`、`arch_pci_backend()` 返回 `NULL`、`/dev/pci` 无任何设备节点。
5. **ABI 冻结约束**：`struct boot_context`（当前 248 字节 v5，`BOOT_CONTEXT_V5_SIZE`，兼容 v3/200B 与 v4/240B，定义于 [bootinfo.h](../../../shared/include/core/bootinfo.h)）保持零修改。

## 3. 详细设计

### 3.1 UEFI ACPI 打包层（`boot/uefi/arch/aarch64/acpi_early.c`）
- 新增宏 `#define ACPI_PACK_MAX_TABLES 4u`，将 `struct acpi_pack_plan` 中的 `tbls` / `lens` 数组容量从硬编码 `3` 改为 `ACPI_PACK_MAX_TABLES`。
- 在 `acpi_plan_handoff()` 扫描 XSDT 时增加匹配 `"MCFG"`：
  - 仅记录首个满足 `tl >= 44u`（包含 36B SDT 头 + 8B 保留字段）的 `MCFG` 表；小于 44 字节的截断表视为无效并忽略；
  - `MCFG` 作为**可选表**处理：若固件 XSDT 中不存在合法 `MCFG`，`n_tbl` 保持原值（最多 3），不影响无 PCIe 的 ACPI 平台。
- 将 `plan->tbls[3] = mcfg; plan->lens[3] = mcfg_len;`，更新 `plan->n_tbl` 计入 `mcfg`，并将 `acpi_plan_handoff()`（空间测算循环）与 `aarch64_acpi_pack_handoff()`（拷贝与 XSDT 回填循环）两处硬编码的 `i < 3` 统一改为 `i < ACPI_PACK_MAX_TABLES`。
- 在 `aarch64_acpi_measure_handoff()` 计算 `*pages_out = (plan.total_bytes + 4095u) / 4096u;` 前增加溢出保护：若 `plan.total_bytes > UINT32_MAX - 4095u`，返回 `-1`。
- 缓存一致性复用既有链路：`boot/uefi/arch/aarch64/boot.c` 的 `flush_handoff_caches()` 按 `aarch64_acpi_phys` 与 `aarch64_acpi_pages` 对整段 handoff 页执行 `dc civac` 至 PoC，打包后的 `MCFG` 自动覆盖在内。

### 3.2 共享 ACPI 解析层（`shared/include/arch/aarch64/acpi.h` & `shared/src/acpi_parse.c`）
- 在 `shared/include/arch/aarch64/acpi.h` 中新增（遵守 `posix-uefi` LLP64 约束，不使用 `UINT16_C` 宏，地址运算统一使用 `uint64_t`）：
  ```c
  #define AARCH64_ACPI_MAX_MCFG_ALLOCS 8u

  struct aarch64_acpi_mcfg_alloc {
      uint64_t base_addr; /* Raw MCFG Bus-0 ECAM physical base address (PCI Firmware Spec §4.1.2) */
      uint16_t segment;
      uint8_t  bus_start;
      uint8_t  bus_end;
  };
  ```
- 在 `struct aarch64_acpi_info` 中新增 `uint32_t mcfg_count;` 与 `struct aarch64_acpi_mcfg_alloc mcfg[AARCH64_ACPI_MAX_MCFG_ALLOCS];`。
  - **栈帧预算评估**：`struct aarch64_acpi_info` 增长约 136 字节（总计约 280 字节）。内核侧 `dtb.c` 使用 `kmalloc(sizeof(*acpi))`、`pl011.c` 使用 `static struct aarch64_acpi_info`，均不在内核栈上分配，不触及 512 B 栈帧审计红线（`qemutests/stack_frame_audit.py`）；UEFI 侧 `boot.c` 在 UEFI 栈上分配，不受内核栈帧限制。
- 在 `shared/src/acpi_parse.c` 中新增小端 16 位读取辅助函数 `acpi_rd16(const uint8_t *p)` 及 `parse_mcfg(const uint8_t *t, uint32_t len, struct aarch64_acpi_info *out)`：
  - 标准 ACPI `MCFG` 表包含 36 字节 SDT 头 + 8 字节保留字段（共 44 字节），其后每条 Allocation Structure 为 16 字节：
    - `+0`（8B）：`base_addr`（**PCI Bus 0 对应的 ECAM 基准物理地址**，依据 PCI Firmware Specification Rev 3.0+ §4.1.2 Table 4-3）
    - `+8`（2B）：`segment`（PCI Segment Group / domain，经 `acpi_rd16` 读取）
    - `+10`（1B）：`start_bus`
    - `+11`（1B）：`end_bus`
    - `+12`（4B）：`reserved`
  - 若 `len < 44u`，直接返回不修改 `mcfg_count`。
  - 以 `for (uint32_t off = 44u; off + 16u <= len; off += 16u)` 遍历条目，尾部不足 16 字节的残留数据自动忽略，不发生越界读。
  - 逐条校验（按 PCI Firmware Spec 真实有效窗口 `[eff_base, eff_base + active_size)` 校验，其中 `bus_start_off = (uint64_t)bus_start << 20`，`active_size = ((uint64_t)(bus_end - bus_start) + 1ULL) << 20`）：
    1. `base_addr == 0u` 或 `(base_addr & 0xFFFULL) != 0ULL`（非 4 KiB 对齐）→ 跳过；
    2. `bus_start > bus_end` → 跳过；
    3. `base_addr > UINT64_MAX - bus_start_off` → 跳过；
    4. 令 `eff_base = base_addr + bus_start_off`，若 `eff_base > UINT64_MAX - active_size` → 跳过；
    5. **重复 `segment` 去重**：若 `segment` 已存在于 `out->mcfg[0 .. out->mcfg_count - 1]`，跳过后续重复条目（保留该 segment 首个合法条目），与当前 `pci.c` 中 `find_ready_root(domain)` 按 domain 单条连续 bus range 匹配的模型保持一致，防止重复 domain 在枚举期产生幽灵 `DEV_FAILED` 设备或错读 ECAM 基址；
    6. 若 `out->mcfg_count >= AARCH64_ACPI_MAX_MCFG_ALLOCS`，停止追加并忽略多余条目，不返回错误。
- 在 `aarch64_acpi_parse()` 的 XSDT 遍历循环中维护 `bool seen_mcfg = false;`，仅对**首个**满足 `acpi_sig_eq(t, "MCFG") && tl >= 44u` 的表调用 `parse_mcfg(t, tl, out)` 并置 `seen_mcfg = true`，与 `acpi_early.c` 仅打包首个合法 `MCFG` 的语义严格一致。

### 3.3 内核 ACPI → PCIe 拓扑对接（`kernel/arch/aarch64/platform/dtb.c`）
- 在 `dtb_init()` 调用的 `acpi_init_platform(const struct boot_context *handoff)` 中（在 `kfree(acpi)` 之前）：
  - 沿用 `dtb.c` 既有 `volatile` 惯用法将整个 `s_pcie_topology` 清零（同步确保 `v2m.valid == false` 与其余字段归零，避免死存储消除）：
    ```c
    for (uint32_t i = 0; i < sizeof(s_pcie_topology); ++i)
        ((volatile uint8_t *)&s_pcie_topology)[i] = 0;
    ```
  - 遍历 `acpi->mcfg[0 .. limit - 1]`（其中 `limit = min(acpi->mcfg_count, AARCH64_PCIE_MAX_ROOTS)`），为每个条目填充 `s_pcie_topology.roots[idx]`：
    - `valid = true`
    - `kind = AARCH64_PCIE_CTRL_ECAM_GENERIC`
    - `domain = acpi->mcfg[i].segment`
    - `bus_start = acpi->mcfg[i].bus_start`
    - `bus_end = acpi->mcfg[i].bus_end`
    - `reg_cpu_base = acpi->mcfg[i].base_addr + ((uint64_t)acpi->mcfg[i].bus_start << 20)`（将 ACPI MCFG 的 Bus-0 基址换算为 `pci.c` 约定的 `bus_start` 起始物理基址，与 `pci.c` 中 `ecam_off = ((uint64_t)(bus - r->bus_start) << 20) | ...` 精确对齐）
    - `reg_size = ((uint64_t)(acpi->mcfg[i].bus_end - acpi->mcfg[i].bus_start) + 1ULL) << 20`
    - `range_count = 0`
  - 更新 `s_pcie_topology.root_count = limit`。
  - **容量说明**：SC8280XP（Dragon Q8B）最多提供 4 个 PCIe 控制器（≤ 4 个 Segment），因此保持 `AARCH64_PCIE_MAX_ROOTS = 4U`（不额外增大内核静态拓扑与后端表内存占用）；共享解析器保留 `AARCH64_ACPI_MAX_MCFG_ALLOCS = 8u` 作为解析缓冲上限。若 `acpi->mcfg_count > AARCH64_PCIE_MAX_ROOTS`，通过 `kputs` 输出截断提示并截断至 `AARCH64_PCIE_MAX_ROOTS`，不触发 panic。

3. **UEFI PCI BDF 白名单机制（`boot/uefi/arch/aarch64/boot.c` & `shared/include/arch/aarch64/boot_ext.h`）**：
   - Qualcomm SC8280XP（Q8B）固件 `MCFG` 声明了 7 个 Segment（`0..6`），但部分控制器未上电或仅挂载虚拟平台句柄（如 `0000:ff:82.0`），直接对未上电 Segment 或空槽读 ECAM 会触发硬件/TZ 保护关机；
   - UEFI 阶段在 `ExitBootServices()` 前通过 `EFI_PCI_IO_PROTOCOL` 收集所有合法 PCIe 设备 BDF（过滤 `dev >= 32` 虚拟句柄），通过可选 `BOOT_EXT_A64_PCI_ALLOWLIST` TLV 传给内核；
   - `acpi_init_platform()` 仅将白名单中出现过的 `segment`（Q8B 上为 `seg 4` 与 `seg 6`）填入 `s_pcie_topology`，`aarch64_pci_read32()`/`write32()` 对不在白名单内的 BDF 直接返回 `0xFFFFFFFFU`/忽略写入，不触碰 ECAM MMIO；无该 TLV 的平台（如 QEMU virt / DTB）沿用原全量行为。

### 3.4 ECAM 映射与设备枚举（现有路径复用与预期行为）
- `aarch64_pcie_prepare()`（[pci.c](../../../kernel/arch/aarch64/bus/pci.c)）自动消费 `aarch64_pcie_topology_get()`：
  - 通过 `pcie_map_device_window_2m()` → `aarch64_boot_mmio_map()`（[boot_mmio.h](../../../kernel/include/arch/aarch64/boot_mmio.h)）按 2 MiB 块粒度（`PAGE_2M_SIZE`）将 `[r->reg_cpu_base, r->reg_cpu_base + active_size)` 向上/向下对齐后的完整 2 MiB 包络映射到 TTBR1 为 `Device-nGnRnE`，同时校验 `map_end <= AARCH64_PT_PA_LIMIT`、不与 Boot Block 冲突、且不与任何 UEFI RAM 描述符重叠；
  - 任一 root 映射或校验失败仅打印告警并跳过该 root（包括当窗口小于 2 MiB 或非 2 MiB 对齐且其所属 2 MiB 块邻接 UEFI RAM 的情形），不影响其余 root 或系统启动。
- 通用 PCI 扫描（[core.c](../../../kernel/bus/pci/core.c)）与 devfs 发布（[pci_devfs.c](../../../kernel/bus/pci/pci_devfs.c)）的**实际行为**：
  - 因本期未解析 ACPI `_CRS` 资源窗口（`range_count == 0`），`aarch64_pci_translate_resource()` 对所有非零 BAR 返回 `-ENOENT`；
  - 在 `core.c` 扫描 Type 0 设备时，首个非零 BAR 会触发 `log_warn("pci: ... BAR%u translate failed (addr=... rc=-2)")`、中止该设备后续 BAR 解析（`bad_bar = true; break;`），并将该设备置为 `pdev->dev.state = DEV_FAILED`、`pdev->dev.last_error = -EINVAL`、`pdev->enum_error = true`；
  - **安全性与验收口径**：`DEV_FAILED` / `enum_error = true` 会在 `pci_bind_all()` 中安全阻止 PCI 驱动对未翻译 BAR 执行绑定；同时 `core.c` 仍将设备加入总线列表，`pci_devfs_register_all()` 仍发布全部 7 个属性节点（`vendor`、`device`、`class`、`config`、`resource`、`irq`、`driver`），其中 `resource` 为空、`irq` 为 `"none\n"`（因无 `int_map`，`route_gsi()` 返回 `-ENOTSUP`）、`driver` 为 `"none\n"`，`lspci` 从 256 字节 `config`（偏移 `0x08`）正常读取 revision 及配置空间。**本期明确接受启动日志中的 `BARx translate failed` 告警以及 `device_boot` 汇总中 `failed_devices > 0`**（待后续引入 ACPI `_CRS` 窗口后自然清零）。

### 3.5 UEFI 增量构建依赖修复（`boot/uefi/Makefile` & `mk/components/uefi.mk`）
- `boot/uefi/Makefile`：在 AArch64 分支的 `UEFI_LAYOUT_HEADERS` 中追加 `$(ROOT)/shared/include/arch/aarch64/acpi.h`，确保修改 `struct aarch64_acpi_info` 时 `.aarch64_layout_cfg` 缓存键失效并清理旧 `.o` 重编，防止 `boot.o` 与 `acpi_early.o`/`acpi_parse.o` 结构体布局错配。
- `mk/components/uefi.mk`：
  - 在 AArch64 分支的 `UEFI_BOOT_SRCS` 中补齐 `boot/uefi/arch/aarch64/acpi_early.c` 与 `shared/src/acpi_parse.c`（与 `boot/uefi/Makefile` 的实际编译列表对齐）；
  - 在 AArch64 分支的 `UEFI_BOOT_INPUTS` 中补齐 `shared/include/arch/aarch64/acpi.h`，确保仅修改上述文件时 `$(UEFI_RUNTIME_STAMP)` 与 `$(UEFI_EFI_ARTIFACT)` 均正确触发重编。

## 4. 错误处理与安全性
- **不阻断启动**：无 `MCFG`、`MCFG` 长度小于 44 字节或全部条目非法时，`s_pcie_topology.root_count` 为 `0`，系统沿用既有 ACPI 流程启动，不引发致命错误。
- **不引入未校验 MMIO 访问**：所有 `MCFG` 声明的 ECAM 物理窗口均须先通过 `parse_mcfg()` 的对齐与溢出校验，再通过 `aarch64_boot_mmio_map()` 的 2 MiB 包络 PA 上界、Boot Block 与 UEFI RAM 冲突检查后，才会进入 `s_ready_roots[]` 并被执行配置空间读取。
- **栈帧与缓存安全**：内核 `acpi_init_platform()` 维持堆分配 `struct aarch64_acpi_info`（满足 512 B 栈帧审计）；UEFI handoff 复用 `flush_handoff_caches()` 对完整 `aarch64_acpi_pages` 执行 D-cache clean 至 PoC。
- **无未翻译 BAR 误绑定**：在缺少 ACPI `_CRS` 窗口的本期设计中，`core.c` 对非零 BAR 置 `DEV_FAILED` 保证不会有驱动基于未翻译/未映射 BAR 发起 MMIO 访问。

## 5. 验证计划

1. **宿主测试**：在 [test_aarch64_topology_parse.c](../../../hosttests/cases/test_aarch64_topology_parse.c) 中新增用例，覆盖：
   - 含 `MCFG`（单条及多 segment）时的 `aarch64_acpi_measure_handoff()` + `aarch64_acpi_pack_handoff()` + `aarch64_acpi_parse()` 往返解析；
   - `dtb_init(&ctx)` → `aarch64_pcie_topology_get()` 端到端对接断言（核对 `root_count`、`domain`、`bus_start`、`bus_end`、`reg_cpu_base`、`reg_size`、`range_count == 0`、`v2m.valid == false`）；
   - `bus_start > 0` 场景：验证 `parse_mcfg()` 按 `base_addr + (bus_start << 20)` 校验溢出，且 `dtb_init()` 产出的 `reg_cpu_base == base_addr + ((uint64_t)bus_start << 20)`、`reg_size == ((uint64_t)(bus_end - bus_start) + 1ULL) << 20`；
   - 重复 `segment` 条目去重（保留首个合法条目，跳过后续同 segment 条目）；
   - 多张 `MCFG` 表仅消费首个合法表（`tl >= 44u`）；
   - 无 `MCFG` 时的向后兼容，且若先前 `s_pcie_topology` 非空，`dtb_init()` 会将其清零（`root_count == 0`）；
   - 异常与边界容错：短表头（`len < 44u`）、非 16 字节对齐的尾部截断（如 `len = 44 + 16 + 8`）、`base_addr == 0`、非 4 KiB 对齐 `base_addr`、倒置 `bus_start > bus_end`、`base_addr + (bus_start << 20)` 或 `eff_base + active_size` 溢出、超过 `AARCH64_ACPI_MAX_MCFG_ALLOCS`（8）上限时的截断、以及 `mcfg_count > AARCH64_PCIE_MAX_ROOTS`（4）时 `dtb_init()` 截断至 4 且不 panic。
   - 执行命令：
     ```bash
     make PROFILE=x86_64-clang test-host
     make PROFILE=x86_64-clang test-static
     make PROFILE=aarch64-clang test-static
     ```
     （确认涵盖 `test_aarch64_topology_parse`、`test_aarch64_pcie_ecam` 及 AArch64 512 B 栈帧审计。）

2. **多平台 UEFI/内核构建、增量依赖验证与 QEMU 回归**：
   - 遍历 `qemu-virt`、`rpi5`、`dragon-q8b` 三平台构建 UEFI loader 与内核（使用独立 `AARCH64_BUILD_ROOT`）：
     ```bash
     for p in qemu-virt rpi5 dragon-q8b; do
       make PROFILE=aarch64-clang AARCH64_PLATFORM=$p AARCH64_BUILD_ROOT=/tmp/os01-mcfg-$p aarch64-uefi-kernel
       make PROFILE=aarch64-clang AARCH64_PLATFORM=$p AARCH64_BUILD_ROOT=/tmp/os01-mcfg-$p /tmp/os01-mcfg-$p/artifacts/uefi/BOOTAA64.EFI
     done
     make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b AARCH64_BUILD_ROOT=/tmp/os01-mcfg-dragon-q8b aarch64-uefi
     ```
   - 增量构建验证：分别对 `shared/include/arch/aarch64/acpi.h` 与 `boot/uefi/arch/aarch64/acpi_early.c` 做临时注释变动（改变内容 `sha256sum`），确认再次执行 UEFI 构建时 `.aarch64_layout_cfg` / `$(UEFI_RUNTIME_STAMP)` 触发 `BOOTAA64.EFI` 重新编译，随后还原；
   - QEMU PCIe 回归：
     ```bash
     make PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt AARCH64_BUILD_ROOT=/tmp/os01-mcfg-qemu-virt test-aarch64-pcie
     ```
     确认 DTB 平台（`ecam-virt`、`ahci-virt`、`no-ecam`）零回归。

3. **Dragon Q8B 真机实测**：
   - 使用新构建的镜像在 Q8B 冷启动，核查内核日志中的 `pcie: ready <N> ECAM root(s)` 与 `pci_devfs: published ...`（以及预期的 `BARx translate failed` 告警，不阻断启动）；
   - 在 `ash` 中运行 `lspci`、`lspci -n`、`lspci -x` 与 `lspci -v`，确认正常输出 PCIe 设备信息且退出码均为 `0`。
