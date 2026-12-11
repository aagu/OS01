# Radxa Dragon Q8B 板载双 2.5GbE 网卡（QPS615 / TC9564）驱动实施计划

**对应设计方案**：[2026-12-11-dragon-q8b-qps615-nic-design.md](../specs/2026-12-11-dragon-q8b-qps615-nic-design.md)（已 `APPROVE`）
**分支**：`feat/dragon-q8b-qps615-nic`
**Git 提交作者**：`aagu <aaguisme@gmail.com>`

---

## 阶段划分与提交规划

整个实现按 4 个独立自洽、每步可编译可验证的逻辑提交推进：

1. **Commit 1 (`docs`)**：提交经评审通过的设计规格与实施计划。
2. **Commit 2 (`aarch64/uefi+pci`)**：`BOOT_EXT_A64_PCI_BARS` TLV + UEFI `GetBarAttributes` 采集 + `dtb.c` ACPI `ranges[]` 合成 + `pci.c` TC956x BAR0/BAR4 预映射与 `prepared_bar_size` 接线 + `test_boot_ext_tlv` 单测。
3. **Commit 3 (`driver/dwxgmac`)**：`kernel/include/arch/cache.h` `x86_64` `arch_dcache_line_bytes()` 补齐 + Synopsys XGMAC v3.01a 架构中立核心（`dwxgmac.h` / `dwxgmac.c`）+ `kernel/Makefile` 接入 `driver/dwxgmac.c` + `hosttests/mock/arch9/dwxgmac_runtime.h`、`hosttests/mk/net.mk`（`LINK_CFLAGS_dwxgmac` / `LINK_GROUP_dwxgmac`）、`hosttests/cases/test_dwxgmac.c`、`config/test-scenarios.json`（`net.driver.dwxgmac`）与 `make regen-test-catalog`。
4. **Commit 4 (`driver/tc956x`)**：TC956x / QPS615 PCIe + XPCS/PMA + QCA8081 PHY 驱动（`tc956x_net.h` / `tc956x_net.c`）+ `kernel/Makefile` 接入 `driver/tc956x_net.c` + `hosttests/mk/net.mk`（`LINK_CFLAGS_tc956x` / `LINK_GROUP_tc956x`，复用 `dwxgmac_runtime.h`）、`hosttests/cases/test_tc956x.c`、`config/test-scenarios.json`（`net.driver.tc956x`）与 `make regen-test-catalog`。

---

## Phase 1：UEFI PCI BAR 采集与 AArch64 ACPI PCIe 预映射（Commit 2）

### Task 1.1：`shared/include/arch/aarch64/boot_ext.h`
- 新增常量：
  - `BOOT_EXT_A64_PCI_BARS BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 4u)`
  - `BOOT_PCI_BARS_MAX 64u`
  - `BOOT_PCI_BAR_SPACE_MMIO32 1u`、`BOOT_PCI_BAR_SPACE_MMIO64 2u`
  - `BOOT_PCI_BAR_FLAG_PREFETCH 1u`
- 定义零填充 32 B `struct boot_pci_bar_entry`（`pci_addr`, `cpu_addr`, `size`, `domain`, `bus`, `slot`, `fn`, `bar_idx`, `space`, `flags`）、`struct boot_pci_bars_info`（2056 B）、`struct boot_ext_pci_bars`（2072 B），附 3 条 `_Static_assert`。
- 实现 `aarch64_pci_bars_get(ctx, ext_base, out)`：校验 stream、count `<= 1`、`rev == 1`、`size == sizeof(struct boot_ext_pci_bars)`、`info.count <= 64`，逐条校验 `slot < 32`, `fn < 8`, `bar_idx < 6`, `space ∈ {1,2}`, `size != 0`, `pci_addr <= (~UINT64_C(0)) - size`, `cpu_addr <= (~UINT64_C(0)) - size`（禁用 `UINT16_C`）。
- 在 `aarch64_boot_ext_check_required_at()` 中增加 `BOOT_EXT_A64_PCI_BARS` 的可选唯一性及合法性检查。

### Task 1.2：`boot/uefi/arch/aarch64/boot.c`
- 在 `struct q8b_efi_pci_io_protocol` 补齐 slot 15 (`attributes`) 与 slot 16 (`get_bar_attributes`)。
- 在 `q8b_collect_pci_allowlist()` 遍历每个白名单设备的 `bar_idx = 0..5`：
  - 调用 `get_bar_attributes(pci, bar_idx, &supports, &res)`，解析 43 字节 ACPI QWORD Address Space Descriptor（`b[0] == 0x8A`, `le16(b+1) == 43u`, `b[3] == 0`），并在所有退出路径 `BS->FreePool(res)`。
  - 按 EDK2 约定计算：`cpu_addr = le64(b+14)`, `addr_trans = le64(b+30)`, `size = le64(b+38)`, `pci_addr = cpu_addr + addr_trans`。
  - 校验非零长度与 64 位无溢出，判定 `MMIO32`（`pci_addr + size <= UINT64_C(0x100000000)`）或 `MMIO64`（若配置空间 BAR 为 64 位则跳过 `bar_idx + 1`）。
  - 存入 `static struct boot_pci_bars_info`，若 `count > 0` 则以 `flags = 0, rev = 1` 写入 `boot_ext` 流并打印汇总日志。

### Task 1.3：`kernel/arch/aarch64/platform/dtb.c` & `kernel/arch/aarch64/bus/pci.c`
- `dtb.c:acpi_init_platform()`：
  - 调用 `aarch64_pci_bars_get()` 获取 `bars`；对每条记录查找匹配的 `s_pcie_topology.roots[r]`（按 `domain`）。
  - 按 `(space, delta = cpu_addr - pci_addr)` 归并：若与已有 range 相邻或间隔 `<= 16 MiB`（`0x1000000ULL`）则合并扩展起止地址；否则新增一条 range（上限 `AARCH64_PCIE_MAX_RANGES = 8`，满时通过 `kputs("[acpi] warn: ...")` 告警）。
- `pci.c`：
  - 新增静态表 `s_tc956x_bar_windows[16]` 记录 `{domain, bus, slot, fn, bar_idx, cpu_addr, size, vaddr}`。
  - 新增 `static __attribute__((noinline)) void pcie_prepare_tc956x_bars(const struct aarch64_pcie_root_desc *ready, const struct boot_pci_bars_info *bars, const struct aarch64_boot_mmio_ctx *mmio_ctx)`：
    - 遍历 `s_pci_allowlist[]` 中属于 `ready->domain` 的所有 BDF，读取 `VID/DID` 匹配 `0x1179:0x0220`。
    - 对 `bar_idx ∈ {0, 4}`：从 `bars` 查表获取固件 `size`，解码配置空间 BAR 基址交叉校验，经 `aarch64_pci_translate_resource()` 获取 `cpu_addr`，调用 `pcie_map_device_window_2m()` 预映射（上限 16 MiB）并写入 `s_tc956x_bar_windows[]`。
  - 在 `aarch64_pcie_prepare()` 中调用 `pcie_prepare_tc956x_bars()`。
  - 扩展 `aarch64_pci_prepared_bar_size()`、`aarch64_pci_map_mmio()` 与 `arch_pci_device_ready()` 命中 `s_tc956x_bar_windows[]`。

### Task 1.4：`hosttests/cases/test_boot_ext_tlv.c` 与 Phase 1 验证门控
- 新增用例覆盖 `BOOT_EXT_A64_PCI_BARS`：合法打包/读取、32/2056/2072 字节断言、重复 TLV 拒绝、非法 `rev`/`size`/`count > 64`/非法 `bar_idx`/`space`/零长度/64 位加溢出拒绝。
- 验证命令：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test_boot_ext_tlv`
  - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b kernel validate-uefi`

---

## Phase 2：Synopsys XGMAC v3.01a 架构中立核心（Commit 3）

### Task 2.1：`kernel/include/arch/cache.h`
- 在 `#ifdef __x86_64__` 分支新增 `static inline uintptr_t arch_dcache_line_bytes(void) { return 64U; }`。

### Task 2.2：`kernel/include/driver/dwxgmac.h` & `kernel/driver/dwxgmac.c`
- 定义完整 XGMAC v3.01a 寄存器偏移、位域、16 B 描述符结构 `struct dwxgmac_desc` 与 `struct dwxgmac_platform_ops`（`reg_read32`, `reg_write32`, `dma_alloc_page`, `dma_free_page`, `dma_sync`, `dma_addr_xlat`, `udelay`, `now_ms`, `link_poll`）。
- 实现核心初始化与数据面：
  - `dwxgmac_init()`：校验 `dcache_line_size`、DMA 软复位（`XGMAC_DMA_MODE.SWR`，超时 10 ms）、配置 `SYSBUS_MODE`（`EAME=1`）、分配 RX/TX 描述符环与 2048 B 缓冲页（经 `dma_addr_xlat`）、配置 `MTL`（8 KiB TSF/RSF）、`XGMAC_RXQ_CTRL0`（`RXQ0EN=2`）、`RBSZ = (2048U << 1)`、`RxDESC_RING_LEN = 63 | (3U << 24)`（`OWRQ=3` 勘误）、`MAC_ADDR0`、`TX/RX_CONFIG`、屏蔽所有 DMA 中断。
  - **RX 4 描述符哨兵轮转**：初始 `0..59` 提交 DMA、`60..63` 为哨兵、`rx_tail = 60`、`RxDESC_TAIL_LPTR = desc[60]`；每回收满 4 槽（构成新哨兵行）即回填旧哨兵行 `rx_tail..rx_tail+3`、刷 64 B 行并推进 `rx_tail = (rx_tail + 4) % 64` 更新 `RxDESC_TAIL_LPTR`。
  - **TX 同缓存行独占提交**：每 4 槽一组追踪 `tx_line_pending[16]`，先回收已完成槽位，仅向 `tx_line_pending[line] == 0` 的行写入并推尾指针。
  - **MDIO**：Clause 22（`XGMAC_MDIO_C22P |= 1U << phy`）与 Clause 45（清零该位），写 `XGMAC_MDIO_DATA` 始终包含 `MII_XGMAC_SADDR (BIT(18)) | BUSY | CMD | CR=0`。
  - **安全停机**：`dwxgmac_stop()` 关 MAC TX/RX、停 DMA TX/RX、轮询状态静止；静止成功才释放 DMA 页，超时保留页、置 `retired` 并返回标准 `DEVICE_UNSAFE`（`<device/device.h>`）。
  - **lwIP `struct net_device_ops` 适配**（`<net/device.h>`）：实现 `xmit`、`poll_rx`（`NIC_POLL` 模式，500 ms 节流调用 `link_poll`）、`get_link`、`stop`（返回 `0` 或 `DEVICE_UNSAFE`）。
- 在 `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES`（`ifneq ($(ARCH_ENABLE_LWIP),0)` 块）立即加入 `driver/dwxgmac.c`。

### Task 2.3：`hosttests/cases/test_dwxgmac.c` 与 Phase 2 验证门控
- 创建 `hosttests/mock/arch9/dwxgmac_runtime.h`（仿照 `cadence_gem_runtime.h`），在 `hosttests/mk/net.mk` 注册 `dwxgmac_production.o`、`LINK_CFLAGS_dwxgmac`、`LINK_GROUP_dwxgmac` 与 `test-dwxgmac` 目标。
- 编写 `@os01-test` 用例覆盖：软复位、`RXQ_CTRL0`、`RBSZ<<1`、`OWRQ=3`、TAMAP `+0x10_0000_0000ULL` 翻译、连续接收 > 128 包跨环绕回的 4 描述符哨兵轮转验证、TX 同行独占与回收、Clause 22/45 MDIO（含 `SADDR`）、停机静止与超时 `DEVICE_UNSAFE`。
- 在 `config/test-scenarios.json` 注册 `net.driver.dwxgmac`，运行 `TMPDIR=/tmp make regen-test-catalog`。
- 验证命令：
  - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host-case HOST_TEST_BINARIES=test_dwxgmac`
  - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b kernel`

---

## Phase 3：TC956x / QPS615 PCIe 驱动与 QCA8081 PHY（Commit 4）

### Task 3.1：`kernel/include/driver/tc956x_net.h` & `kernel/driver/tc956x_net.c`
- 定义 BAR0 TAMAP（`0x0800`）、BAR4 SFR（`NCID`, `CLKCTRL0/1`, `RSTCTRL0/1`, `EMAC_CTL`, `GPIO 0x1200..0x1214`, `MSIGEN 0xF000/0xF100`, `DWMAC 0x40000/0x48000`, `XPCS +0x3A00`, `PMATOP +0x4000`）与 QCA8081（`0x004d.d101` @ `0x1c`, `AT803X_SPECIFIC_STATUS=0x11`, `bits [9:7]`）常量。
- 实现可注入 ops 的核心函数与正式 PCI 驱动绑定：
  - `PCI_DRIVER_DECLARE(tc956x_pci_driver)` 匹配 `0x1179:0x0220`。
  - PF0/PF1 共享芯片态 `s_tc956x_chips[4]`；PF0 配置 BAR0 TAMAP（Entry 0 `0x10_0000_0000 -> 0x0, size=35, IMPL=1`，Entry 1..3 清零）与芯片级 SFR 复位；PF1 逆序返回 `-ENODEV`。
  - 每口按 Q8B 勘误顺序初始化：屏蔽 `MSIGEN` → 开 MAC 时钟 → 先配 `EMAC_CTL`（`SP_SEL=5 (1000M)`、`PHY_INF_SEL=1`、`LPIHWCLKEN=1`）→ 解复位 MAC → `tc956x_pma_init()`（5 组 PMATOP + 轮询 `EMAC_INIT_DONE`）→ 解复位 XPCS → XPCS 默认 SGMII 初始化 → GPIO 0/1 低有效复位（15 ms 低 + 70 ms 等待）→ QCA8081 MDIO 探测（`0x1c` 优先，失败扫 `0..31`）。
  - 链路轮询回调：双读 `BMSR` → 读 `0x11` 校验 `bit 10 & bit 11`、解码 `bits [9:7]`（`0=10M, 1=100M, 2=1000M, 4=2500M`）与 `bit 13` → 速率变化时依次更新 `EMAC_CTL.SP_SEL` → `tc956x_pma_init()` → XPCS 精确序列（SGMII / 2500BASE-X）→ `dwxgmac_set_speed()` → `net_device_set_link()`。
  - DMA 分配使用 `alloc_4k_page_in_range(0ULL, 1ULL << 36)` + `Phy_To_Virt(pa)`，DMA 同步直接调用 `<arch/cache.h>`（零 `#ifdef __aarch64__`）。
- 在 `kernel/Makefile` 加入 `driver/tc956x_net.c`。

### Task 3.2：`hosttests/cases/test_tc956x.c` 与 Phase 3 验证门控
- 在 `hosttests/mk/net.mk` 注册 `tc956x_net_production.o`、`LINK_CFLAGS_tc956x`（复用 `dwxgmac_runtime.h`）、`LINK_GROUP_tc956x`（含 `tc956x_net_production.o` + `dwxgmac_production.o` + `net_device_production.o` + `$(LIBC_OBJS)`）与 `test-tc956x` 目标。
- 编写 `@os01-test` 用例覆盖 TAMAP、PF0/PF1 顺序与逆序 `-ENODEV`、GPIO 复位、`EMAC_CTL` 早于 `pma_init`、XPCS SGMII/2500BASE-X 精确写入、QCA8081 1G/2.5G 切换。
- 在 `config/test-scenarios.json` 注册 `net.driver.tc956x`，运行 `TMPDIR=/tmp make regen-test-catalog`。
- 验证命令：`TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host-case HOST_TEST_BINARIES=test_tc956x`。

---

## Phase 4：全量验证、提交与交付打包

1. `python3 scripts/audit_libc_api.py --audit`
2. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios test-host HOST_TEST_JOBS=4`
3. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static`（含 `driver_model_boundary_audit.py`）
4. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi`
5. 遍历 `for p in qemu-virt rpi5 dragon-q8b`：
   - `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel validate-uefi test-aarch64-audit`（覆盖三平台 `kernel.elf`、`BOOTAA64.EFI`、512 B 栈帧审计与中断分发审计）
6. QEMU `aarch64` 回归验证（`test-aarch64-pcie`、`test-aarch64-network` 如环境支持）
7. 按 4 个逻辑提交落盘，导出 `git format-patch` 归档与 `APPLY.md`（含 Dragon Q8B 真机实测清单）并通过 `google:show_file` 交付。
