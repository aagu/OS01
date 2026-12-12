# Radxa Dragon Q8B TF 卡（SDCC2 / SDHCI-MSM v5）驱动与启动设计方案

**状态**：已评审通过（APPROVE，v4 精简版）
**日期**：2026-12-11
**适用架构与目标仓库**：AArch64（`AARCH64_PLATFORM=dragon-q8b`，OS01 内核）；SDHCI 控制器核心与 SD 存储卡协议栈保持架构中立，`x86_64` 承担编译覆盖与宿主测试
**关联文档**：[Dragon Q8B 真机 USB 根盘启动设计](2026-12-05-dragon-q8b-usb-boot-design.md) · [Dragon Q8B 板载双 2.5GbE 网卡设计](2026-12-11-dragon-q8b-qps615-nic-design.md) · [boot_context v6 TLV 扩展设计](2026-12-05-boot-context-ext-tlv-design.md) · [ospkg 设计规范](../../ospkg/design-spec.md)

---

## 1. 背景、目标与非目标

### 1.1 背景

Radxa Dragon Q8B（Qualcomm SC8280XP，UEFI + ACPI 启动）当前已完成有线网卡（QPS615 / TC9564）与 `ospkg` 热更新闭环。为支持直接从板载 microSD（TF）卡插槽（SC8280XP SDCC2）冷启动 OS01 并挂载 `/` 与 `/boot`，需要新增架构中立的 SDHCI / SD 卡驱动与 Dragon Q8B SDCC2 板级接管链路。

TF 卡启动与既有 U 盘启动**完全独立、互不感知、互不互斥**，启动源完全由 Dragon Q8B UEFI 启动项选择决定；本文方案范围严格限定为支持从 TF 卡启动。

### 1.2 目标

1. **架构中立的 SDHCI v3.0/v4.x 核心与 SD 存储卡块驱动**：
   - 新增 `kernel/include/driver/sdhci.h` 与 `kernel/driver/sdhci.c`，封装标准 SDHCI 寄存器操作、时钟配置（支持厂商完整接管 `set_clock` 及 `CAPABILITIES[15:8] == 0` 返回 `-ENOTSUP`）、命令/R1b 忙等/数据状态机、32 位 PIO FIFO 读写、可选 SDHCI v3.0 12 字节 64 位 ADMA2 引擎，以及轮询交错式软件复位与厂商扩展回调（`struct sdhci_vendor_ops`）。
   - 新增 `kernel/include/driver/sd_card.h` 与 `kernel/driver/sd_card.c`，实现 SD v2.0+（SDSC / SDHC / SDXC）卡识别、3.3V 冷初始化与 1.8V UHS-I 安全接管、4-bit 总线切换、单块/多块读写（`CMD17/18/24/25/12/13`）、写后 `TRAN` 状态确认（`flush`）及 `block_device_register()` 注册（设备名 `mmca..mmcz`，GPT 分区 `mmca1`/`mmca2`）。
   - 两模块纳入公共 `NEUTRAL_KERNEL_C_SOURCES`，严格通过 `qemutests/driver_model_boundary_audit.py`（零 `#ifdef __aarch64__`、零内联汇编、零 `arch/aarch64/*` 直接包含）。
2. **Dragon Q8B SDCC2（`qcom,sdhci-msm-v5`）板级驱动与固件接管**：
   - 新增 `kernel/include/arch/aarch64/q8b_sdhci.h`、`kernel/arch/aarch64/driver/q8b_sdhci_resources.c` 与 `kernel/arch/aarch64/driver/q8b_sdhci.c`，并抽离共享的 `kernel/include/arch/aarch64/q8b_platform_res.h` / `kernel/arch/aarch64/driver/q8b_platform_res.c`（复用 MMIO 2 MiB 包络预检与 Apps SMMUv2 只读流校验）。
   - 沿用硬件取证门控 + 固件接管模式：在 M1 页表期完成 MMIO 窗口校验与 2 MiB 预映射；在 `SUBSYS_PHASE_STORAGE` 以 UDM `platform_driver`（`"q8b-sdhci"`，可选子系统，依赖 `"device-boot"`）绑定；实现 Qualcomm SDCC5 必需的 **`CORE_PWRCTL` 交错握手**、`BROKEN_CARD_DETECTION` 标记与 **1.8V UHS-I / 3.3V 信号电平安全接管**。
   - **双传输模式分层落地**：Phase 1 默认使用 **PIO 轮询模式**（零 SMMU 流表依赖、零 DMA 一致性风险、零中断接管风险），优先打通稳定冷启动与读写；Phase 2 在通过共享 Apps SMMU 验证器确认 SDCC2 Stream ID 直通/bypass 后开启 **64 位 ADMA2 非一致 DMA 加速**，若运行时 SMMU 未映射或校验不通过则安全降级回 PIO 而非阻断启动。
3. **独立的 `BOOT_EXT_A64_Q8B_SDHCI` 契约与 `boot_source_id` 空间**：
   - 新增 `shared/include/arch/aarch64/q8b_sdhci_profile.h` 与 `BOOT_EXT_A64_Q8B_SDHCI`（`BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 6u)`），结构与 `BOOT_EXT_A64_Q8B_USB` 完全对称（8 B `{ uint32_t profile_id; uint32_t reserved; }`），**不修改既有 `BOOT_EXT_A64_Q8B_USB` 与 `q8b_xhci.c`**。
   - 分配独立 `boot_source_id` 区间（`Q8B_SDHCI_BOOT_SOURCE_BASE = 0x100u`，Profile 1 为 `0x101u`）；UEFI 仅检查当前 `LoadedImage->DeviceHandle` 的 `DevicePath`，匹配 TF 槽则发 `BOOT_EXT_A64_Q8B_SDHCI`，由内核按 UEFI 传入的 ESP GUID 挂载 `mmca1`（`/boot`）与 `mmca2`（`/`）。
4. **`ospkg` 无缝衔接与优雅停机**：
   - 复用现有 GPT 双分区镜像格式（分区 1 FAT32 ESP → `/boot`，分区 2 ext2 → `/`）与 `AARCH64_PLATFORM=dragon-q8b` 构建产物；`/proc/platform` 保持 `dragon-q8b`，`ospkg` 无需改包格式即可原地热更新。
   - 为 `q8b-sdhci` 实现 UDM `shutdown()` 回调：在 `device_shutdown_all()` 阶段在 `io_lock` 下标记 `dev->retired = true`（不调用 `block_device_unregister_boot()` 以免因分区子设备返回 `-EBUSY`）、等待卡返回 `TRAN` 状态并屏蔽控制器中断，确保 `reboot`/`poweroff` 下 TF 卡元数据不损坏。

### 1.3 非目标（本期明确不做）

- 不实现 TF 卡与 U 盘之间的相互感知、跨介质辅助探测或互斥仲裁；既有 U 盘启动链路保持原样不动，由 UEFI 启动项直接选择本次启动介质。
- 不实现 Qualcomm RPMh PMIC 稳压器（`vmmc`/`vqmmc`）、TLMM pinctrl 或 NoC interconnect 带宽投票驱动：依赖 Q8B 原厂 UEFI 固件已完成 SDCC2 供电、引脚复用与时钟使能（仅当 Phase 0 实机取证证明 UEFI 交接于高频 SDR104 且 `SDHCI_CLOCK_CONTROL` 内部无法分频时，才在独立补丁中引入最小 `GCC_SDCC2_APPS_RCGR` 降频支持）。
- 不实现 SDCC2 GICv3 SPI 中断驱动（`hc_irq`/`pwr_irq`）：本期全程保持 `SIGNAL_ENABLE = 0` 与 `CORE_PWRCTL_MASK = 0`，使用有界轮询（bounded polling）。
- 不实现 UHS-I SDR104/DDR50 的 DLL 相位调谐（CMD19 tuning）、SDIO 设备、eMMC（SDC1/HS400）、UFS、Command Queue（CQHCI）或运行时 TF 卡热拔插。

---

## 2. 硬件与 OS01 现状核实

### 2.1 Radxa Dragon Q8B（SC8280XP）SDCC2 硬件事实

| 项目 | 规格 / 参考值 | 说明与取证约束 |
|---|---|---|
| SoC / 控制器 | Qualcomm SC8280XP SDCC2 (`sdc2` / `sdhc_2`) | 兼容 `qcom,sc8280xp-sdhci`, `qcom,sdhci-msm-v5`（无独立 MCI 空间，`mci_removed = true`） |
| MMIO 基址与大小 | `0x08804000`，长度 `0x1000`（4 KiB） | 2 MiB 对齐映射包络 `[0x08800000, 0x08A00000)`，须通过共享 `q8b_precheck_and_map_window()` 与 UEFI Memory Map 交叉校验 |
| 物理形态 | 板载 microSD (TF) 卡槽，4-bit 数据线，TLMM GPIO 卡检测 | UEFI 固件支持从此卡槽冷启动 EFI 镜像；因 CD 走 TLMM GPIO 而非控制器内部引脚，驱动必须启用 `SDHCI_QUIRK_BROKEN_CARD_DETECTION` |
| 厂商扩展寄存器（v5 偏移） | `CORE_DLL_CONFIG=0x200`, `CORE_DLL_STATUS=0x208`, `CORE_VENDOR_SPEC=0x20C`, `CORE_VENDOR_SPEC_FUNC2=0x210`, `CORE_VENDOR_SPEC_ADMA_ERR_ADDR0/1=0x214/0x218`, `CORE_VENDOR_SPEC_CAPABILITIES0=0x21C`, **`CORE_PWRCTL_STATUS=0x240`, `CORE_PWRCTL_MASK=0x244`, `CORE_PWRCTL_CLEAR=0x248`, `CORE_PWRCTL_CTL=0x24C`**, `CORE_MCI_VERSION=0x318`, `CORE_GENERICS=0x320`, `CORE_MCI_STATUS=0x324`, `CORE_SDCC_DEBUG_REG=0x358` | 核对 Linux `drivers/mmc/host/sdhci-msm.c` `sdhci_msm_v5_offset` |
| 时钟控制约束 | Qualcomm `sdhci-msm-v5` 的 SD 总线频率由 `GCC_SDCC2_APPS_CLK_RCG` 主导，`CAPABILITIES[15:8]` 可能读回 `0` 或 GCC 上限（如 200 MHz），而非当前真实输入频率 | `sdhci_vendor_ops` 提供完整 `set_clock(host, freq_hz)` 覆盖；Phase 0 实机核实 `SDHCI_CLOCK_CONTROL` 内部二分频能力与 UEFI 交接频率 |
| Apps SMMU（Phase 2 ADMA2） | Apps SMMU 基址 `0x15000000`（size `0x100000`，`max_readable_smrg = 162`）；SDCC2 候选 SID 须在 Phase 0 实机取证固化（同代 SM8250 为 `0x4a0`，SC8280XP 以实机 SMR 读回与 ACPI/DTS 为准） | Phase 1 PIO 模式不依赖 SMMU；Phase 2 开启 ADMA2 前须以实机取证 SID 复用只读 SMR/S2CR/CB 校验 |
| UEFI DevicePath | 遵循 UEFI 2.11 规范：控制器前缀（ACPI/Vendor 节点，Phase 0 实机采集精确字节） + Messaging `SD` 节点（`Type=0x03`, `SubType=0x1A`, `Length=5`, `SlotNumber`） + Media `Hard Drive` GPT 节点（`Type=0x04`, `SubType=0x01`, `Length=42`, `MBRType=0x02`, `SigType=0x02`） + `End Entire`（`0x7F/0xFF/0x04/0x00`） | 与 `q8b_usb_profile` 同构，生产资格前须用实机 UEFI 日志固化 `uefi_prefix` 与 `sd_slot` |

#### 关键硬件坑点（必须内建防御）

1. **Qualcomm SDCC5 `CORE_PWRCTL` 交错握手与幂等性**：
   - 在 `qcom,sdhci-msm-v5` 上，向 `SDHCI_SOFTWARE_RESET` 写入 `SDHCI_RESET_ALL`（`0x01`），或改变 `SDHCI_POWER_CONTROL`（`0x29`）的 `BUS_POWER` 位，或改变 `SDHCI_HOST_CONTROL2`（`0x3E`）的 `1.8V Signaling Enable` 位时，控制器会置起 `CORE_PWRCTL_STATUS`（`0x240`）对应请求位（`REQ_BUS_OFF=BIT(0)`, `REQ_BUS_ON=BIT(1)`, `REQ_IO_LOW=BIT(2)`, `REQ_IO_HIGH=BIT(3)`），并**暂停硬件状态机**（`SOFTWARE_RESET.RESET_ALL` 永远不会自行清零），直至软件完成应答。
   - **避免死锁**：`sdhci.c` 绝不能先死等 `SOFTWARE_RESET == 0` 再调用厂商回调；必须通过 `vendor_ops->reset(host, mask)`（或轮询循环内交错调用 `vendor_ops->service_pwrctl(host)`）在等待复位清零期间持续响应 `CORE_PWRCTL`。
   - **幂等与合并应答**：`CORE_PWRCTL_STATUS` 仅在真实状态跃迁（如 OFF→ON）时置位；若目标状态未发生变化，`CORE_PWRCTL_STATUS` 读回 `0` 属于正常无操作，不得判为超时失败。当 `REQ_BUS_*` 与 `REQ_IO_*` 同时置位时，必须按精确序列应答：
     1. 读 `st = read32(CORE_PWRCTL_STATUS) & 0xFU`；若 `st == 0` 返回；
     2. 写 `CORE_PWRCTL_CLEAR (0x248) = st`，内存屏障后有界轮询直至 `read32(CORE_PWRCTL_STATUS) & st == 0`（超时 20 ms 才报错）；
     3. 合并计算 `ack = ((st & (REQ_BUS_OFF | REQ_BUS_ON)) ? CORE_PWRCTL_BUS_SUCCESS : 0U) | ((st & (REQ_IO_LOW | REQ_IO_HIGH)) ? CORE_PWRCTL_IO_SUCCESS : 0U)`，单次写入 `CORE_PWRCTL_CTL (0x24C) = ack`。
2. **UHS-I 1.8V 信号电平不可逆陷阱（严格遵守 SD Spec §4.2.4）**：
   - 按 SD Physical Layer Spec §4.2.4，卡一旦在 UEFI 阶段经 `CMD11` 切换至 1.8V 信号电平（`HOST_CONTROL2 & BIT(3)`），在不对 `VDD`（`vmmc`）完整断电 ≥ 1 ms 重上的前提下，`CMD0` 不会将卡复位回 3.3V；在 1.8V 下发送 `ACMD41(S18R=0)` 违反规范且会导致部分 UHS-I 卡拒绝响应。此外，若 UEFI 将 `HOST_CONTROL2[2:0]`（`UHS_MODE`）留在 `SDR104`/`DDR50` 并启用了 Qualcomm DLL（`CORE_DLL_CONFIG` / `CORE_VENDOR_SPEC.HC_SELECT_IN_EN`），直接降频而不切回 `SDR12/SDR25` 并关闭 DLL 采样会导致 CRC/超时失败。
   - **规范化双路径接管策略**：接管前先快照 `HOST_CONTROL2`、`CLOCK_CONTROL`、`POWER_CONTROL` 与 `CORE_VENDOR_SPEC`：
     - **路径 A（3.3V 冷初始化，`HOST_CONTROL2.1_8V == 0`）**：执行 `RESET_ALL`（含交错 `PWRCTL` 握手）→ 3.3V 上电 → 400 kHz 1-bit → `CMD0 → CMD8(0x1AA) → ACMD41(HCS=1, S18R=0)`（不申请切 1.8V）→ `CMD2 → CMD3 → CMD9 → CMD7 → ACMD51 → ACMD6(4-bit)` → 工作时钟（25 MHz Default Speed，可选 50 MHz High Speed）。
     - **路径 B（1.8V UHS-I 温和接管，`HOST_CONTROL2.1_8V == 1`）**：
       1. **严禁断电或清除 `IO_PAD_PWR_SWITCH`**；保持 `HOST_CONTROL2.1_8V_SIGNALING_EN (BIT(3)) = 1`、`CORE_VENDOR_SPEC.IO_PAD_PWR_SWITCH_EN (BIT(15)) = 1` 与 `CORE_VENDOR_SPEC.IO_PAD_PWR_SWITCH (BIT(16)) = 1`；
       2. 将 `HOST_CONTROL2[2:0]`（`UHS_MODE`）设为 `SDR12 (0x0)`（或 `SDR25 (0x1)`），清除 `CORE_VENDOR_SPEC.CORE_HC_SELECT_IN_EN (BIT(18))` 与 `CORE_DLL_CONFIG.CORE_DLL_EN (BIT(16)) | CORE_CDR_EN (BIT(17))`，消除对 SDR104 DLL 调谐的依赖；
       3. 仅执行 `RESET_CMD | RESET_DATA`（不执行会清空 `POWER_CONTROL` 与 `1.8V` 位的 `RESET_ALL`），切至低频/安全频率（≤ 25 MHz）1-bit；
       4. 发起 **`CMD0 → CMD8(0x1AA) → ACMD41(HCS=1, S18R=1)`**：按 SD Spec §4.2.4，已处于 1.8V 的卡会以 `BUSY=1, S18A=0` 正常就绪，驱动**跳过 `CMD11`** 直接继续 `CMD2 → CMD3 → CMD9 → CMD7 → ACMD51 → ACMD6(4-bit)`。
       5. 若 Phase 0 实机取证发现特定卡/固件在 1.8V 下 `CMD0` 后仍不响应 `ACMD41`，则在 Phase 0 记录实测寄存器状态并采用“保留 UEFI 既有 `RCA`/选卡态的原地 `CMD13`/`CMD9` 接管”或“经 GCC 降频至 400 kHz”作为修订分支。
3. **EBS 后固件时钟门控风险**：
   - 当系统并非从 TF 卡启动时，若 `GCC_SDCC2_AHB_CLK` 处于门控状态，盲读 `0x08804000` 可能触发总线挂死或异步 SError。
   - 因此，**严禁无条件盲读 `0x08804000`**：仅当本次由 UEFI 从 TF 卡启动并写入 `BOOT_EXT_A64_Q8B_SDHCI` TLV 时，内核才映射并探测 SDCC2（Phase 0 诊断构建 `OS01_Q8B_SDHCI_DIAG=1` 在 UEFI EBS 前也仅在发现活动 SDCC2 `BlockIo` 句柄后才读取寄存器）。

### 2.2 OS01 现有基础设施对接点核实

1. **UEFI 启动设备捕获与构建缓存键（`boot/uefi/main.c`、`boot/uefi/boot_device.c`、`boot/uefi/arch/aarch64/boot.c`、`boot/uefi/Makefile`、`mk/components/uefi.mk`、`mk/project.mk`）**：
   - `main.c:495` 在 `arch_fill_firmware()` 之前调用 `capture_boot_device()`，将 `LIP->DeviceHandle` 的 `DevicePath` 视图存入 `dp_view` 并在存在 GPT HD 节点时置位 `BOOT_CONTEXT_HAS_BOOT_DEVICE`。
   - `boot/uefi/arch/aarch64/boot.c:700` 的 `q8b_match_smbios()` 当前入参为 `const struct q8b_usb_profile *`，抽离公共 `struct q8b_smbios_id` 供 SDHCI 与 USB 复用。
   - `boot/uefi/Makefile:54-64`（`UEFI_LAYOUT_HEADERS` → `.aarch64_layout_cfg`）、`mk/components/uefi.mk:104`（`UEFI_BOOT_INPUTS`）与 `mk/project.mk:322`（`OS01_SUBMAKE_ALLOWED`）决定 `BOOTAA64.EFI` 增量重建与参数透传；须将 `q8b_sdhci_profile.h`（及 `q8b_usb_profile.h`）加入两处清单，并将 `OS01_Q8B_SDHCI_DIAG` 接入 `OS01_SUBMAKE_ALLOWED`、`UEFI_RUNTIME_CFLAGS` 与 `.aarch64_layout_cfg`。
2. **启动扩展与选盘身份（`shared/include/arch/aarch64/boot_ext.h`、`kernel/arch/aarch64/boot/main.c`、`kernel/fs/boot.c`）**：
   - `boot_ext.h` 当前已分配 `BOOT_EXT_A64_RP1_PCI(1)` 至 `BOOT_EXT_A64_BOOT_TIME(5)`；新增 `BOOT_EXT_A64_Q8B_SDHCI(6)` 无编号冲突。
   - `kernel/fs/boot.c:423` 调用 `arch_boot_disk_profile_id(bootctx, &boot_profile_id)`，若非零则调用 `mount_disk_by_guid(bootctx, boot_profile_id, "profile-guid")`，仅扫描 `dev->boot_source_id == required_source_id` 的 `BLOCK_DISK`。
   - 现有 `kernel/fs/gpt.c:84` 自动将分区命名为 `<parent->name><part_idx>`，因此 TF 卡磁盘命名为 `mmca` 时，分区自然为 `mmca1`（FAT32 ESP → `/boot`）与 `mmca2`（ext2 → `/`），无需修改 `gpt.c` 与 `lsblk`/`/proc/block`。
3. **存储子系统与内核构建（`kernel/Makefile:354`、`kernel/arch/aarch64/boot/main.c`、`kernel/driver/usb_msc.c`）**：
   - `kernel/Makefile:354` 自动发现 `$(wildcard $(ARCHDIR)/driver/*.c)`，因此 `kernel/arch/aarch64/driver/q8b_sdhci*.c` 与 `q8b_platform_res.c` 无需写入 `make.config`；而架构中立的 `kernel/driver/sdhci.c` 与 `kernel/driver/sd_card.c` 须加入 `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES`。
   - `fs_boot_mounts()` 在调度器就绪前执行（`kernel/core/main.c:160`），`mutex_acquire()` 会解引用 `current->pid`，因此 `sd_card.c` 必须仿照 `kernel/driver/usb_msc.c:13-16,270` 用 `vfs_sched_ready()` 守卫 `io_lock`。

---

## 3. 总体架构与模块清单

```text
┌──────────────────────────────────────────────────────────┐
│      Dragon Q8B UEFI Boot Manager (选择 TF 卡启动项)      │
│  LoadedImage->DeviceHandle 命中 SDCC2 + MSG_SD_DP + GPT  │
└─────────────────────────────┬────────────────────────────┘
                              │ BOOT_EXT_A64_Q8B_SDHCI (profile_id=1)
                              │ ctx->boot_device = TF ESP GPT GUID
┌─────────────────────────────▼────────────────────────────┐
│         VFS & Root Mount (kernel/fs/boot.c + gpt.c)      │
│  arch_boot_disk_profile_id() -> 0x101                    │
│  mount_disk_by_guid(): /dev/mmca2 -> /, /dev/mmca1 -> /boot
└─────────────────────────────┬────────────────────────────┘
                              │ block_device_ops
┌─────────────────────────────▼────────────────────────────┐
│  kernel/driver/sd_card.c  (新增，架构中立)                │
│  • SD v2.0+ (3.3V 冷启 & 1.8V 温和接管)                  │
│  • CMD17/18/24/25/12/13 + vfs_sched_ready 锁             │
│  • 注册 /dev/mmca (boot_source_id = 0x101)               │
└─────────────────────────────┬────────────────────────────┘
                              │ struct sdhci_host
┌─────────────────────────────▼────────────────────────────┐
│  kernel/driver/sdhci.c    (新增，架构中立)                │
│  • SDHCI v3.0/v4.x 寄存器/R1b/CMD/DAT 引擎               │
│  • Phase 1: 32-bit PIO FIFO 轮询                         │
│  • Phase 2: v3.0 12B 64-bit ADMA2 + <arch/cache.h>       │
│  • sdhci_vendor_ops (reset/set_power/set_clock)          │
└─────────────────────────────┬────────────────────────────┘
                              │ platform_driver ("q8b-sdhci")
┌─────────────────────────────▼────────────────────────────┐
│  kernel/arch/aarch64/driver/q8b_sdhci*.c (新增)           │
│  • 复用 q8b_platform_res.c (2MiB 映射 & Apps SMMU 校验)  │
│  • Qualcomm SDCC5 CORE_PWRCTL 交错握手 + 1.8V 接管       │
│  • Phase 2: SMMU 校验通过开 ADMA2，失败降级 PIO          │
│  • UDM shutdown() 安全停机 (retired 标记)                │
└──────────────────────────────────────────────────────────┘
```

### 文件清单

| 文件 | 操作 | 职责 |
|---|---|---|
| `shared/include/arch/aarch64/q8b_usb_profile.h` | 修改 | 抽离共享 `struct q8b_smbios_id` 供 SDHCI 与 USB 资格表共用，保持既有 USB Profile 1 不变 |
| `shared/include/arch/aarch64/q8b_sdhci_profile.h` | 新增 | Q8B SDCC2 资格表（`q8b_smbios_id`、UEFI 前缀、`sd_slot`、MMIO `0x08804000/0x1000`、`boot_source_id = 0x101u`、SMMU 参数）及 `q8b_sdhci_match_devpath()` 声明 |
| `shared/include/arch/aarch64/boot_ext.h` | 修改 | 新增 `BOOT_EXT_A64_Q8B_SDHCI`（type 6, rev 1）与 `struct boot_q8b_sdhci_info`（8 B，`{ profile_id, reserved }`）；新增 `aarch64_q8b_sdhci_handoff_valid()` 并扩展 `aarch64_boot_disk_profile_id_from_ctx()` 与 `aarch64_boot_ext_check_required_at()`；**不修改 `boot_q8b_usb_info`** |
| `boot/uefi/boot_device.h` / `boot/uefi/boot_device.c` / `boot/uefi/main.c` | 修改 | 导出共享 `os01_bounded_devpath_size()`；实现 `q8b_sdhci_match_devpath()`（控制器前缀 + `MSG_SD_DP(0x03/0x1A)` + GPT HD 节点） |
| `boot/uefi/arch/aarch64/boot.c` | 修改 | 重构 `q8b_match_smbios(const struct q8b_smbios_id *)`；对 `LoadedImage->DeviceHandle` 独立检查 `q8b_sdhci_match_devpath()`（命中发 `BOOT_EXT_A64_Q8B_SDHCI`，`-22` 返回 `EFI_LOAD_ERROR`）；保持既有 USB 逻辑不变；增加编译期隔离的 `OS01_Q8B_SDHCI_DIAG=1` 诊断打印 |
| `mk/project.mk`、`boot/uefi/Makefile`、`mk/components/uefi.mk` | 修改 | 将 `q8b_sdhci_profile.h` 与 `q8b_usb_profile.h` 加入 `UEFI_LAYOUT_HEADERS` 与 `UEFI_BOOT_INPUTS`；将 `OS01_Q8B_SDHCI_DIAG` 接入 `OS01_SUBMAKE_ALLOWED`、`UEFI_RUNTIME_CFLAGS` 与 `.aarch64_layout_cfg` |
| `kernel/include/arch/aarch64/q8b_platform_res.h` & `kernel/arch/aarch64/driver/q8b_platform_res.c` | 新增 | 从 `q8b_xhci_resources.c` 抽离共享的 `q8b_precheck_and_map_window()`、`struct q8b_smmu_io` 与 Apps SMMUv2 只读流校验 `q8b_smmu_validate_stream()`（保留 `BYPASS` 与 `TRANS && CB.SCTLR.M == 0` 两条直通分支） |
| `kernel/arch/aarch64/driver/q8b_xhci_resources.c` | 修改 | 改调共享 `q8b_platform_res` 接口，既有 USB 启动与 SMMU 校验语义零变更 |
| `kernel/include/driver/sdhci.h` & `kernel/driver/sdhci.c` | 新增 | 架构中立 SDHCI v3.0/v4.x 核心（`sdhci_io_ops`、`sdhci_vendor_ops`、`sdhci_dma_ops`、R1b 忙等、32-bit PIO、Phase 2 v3.0 12 B 64-bit ADMA2、`BROKEN_CARD_DETECTION`、错误恢复） |
| `kernel/include/driver/sd_card.h` & `kernel/driver/sd_card.c` | 新增 | 架构中立 SD v2.0+ 卡协议栈（3.3V 冷启 & 1.8V 温和接管、CSD v1/v2 容量计算、4-bit 切换、单/多块读写、`vfs_sched_ready()` 锁守卫、`mmca..mmcz` 注册、`sd_card_shutdown()`） |
| `kernel/include/arch/aarch64/q8b_sdhci.h`、`q8b_sdhci_resources.c`、`q8b_sdhci.c` | 新增 | Q8B SDCC2 M1 预映射、UDM `platform_driver("q8b-sdhci")`、Qualcomm SDCC5 `CORE_PWRCTL` 交错握手、1.8V 保护、Phase 2 ADMA2/PIO 降级与 `shutdown()` |
| `kernel/arch/aarch64/boot/main.c` | 修改 | 在 `arch_boot_controllers()` 调用 `aarch64_q8b_sdhci_prepare(bootctx)` |
| `kernel/Makefile` | 修改 | 将 `driver/sdhci.c`、`driver/sd_card.c` 加入公共 `NEUTRAL_KERNEL_C_SOURCES`（`kernel/arch/aarch64/driver/*.c` 由 `kernel/Makefile:354` 自动发现） |
| `hosttests/mk/drivers.mk`、`config/test-scenarios.json`、`mk/generated/test-{registry,link-rules}.mk` | 修改 | 注册 `q8b_platform_res`、`sdhci`、`sd_card`、`q8b_sdhci` 生产目标对象、宿主测试目标与场景目录，并执行 `make regen-test-catalog` |
| `hosttests/cases/test_boot_ext_tlv.c`、`test_boot_devpath.c`、`test_sdhci.c`、`test_sd_card.c`、`test_q8b_sdhci.c` | 修改/新增 | 全套宿主测试：SDHCI TLV 合法性、UEFI `MSG_SD_DP` 匹配、SDHCI PIO/ADMA2/R1b/复位恢复、SD 协议/CSD/LBA 越界、`CORE_PWRCTL` 交错握手与 1.8V 接管、SMMU 降级 PIO |

---

## 4. 详细设计

### 4.1 独立 `BOOT_EXT_A64_Q8B_SDHCI` TLV 与 `boot_source_id` 空间划分

1. **`boot_source_id` 命名空间**：
   - `0u`：非限定来源（沿用现有通用 GUID 匹配或首盘策略）。
   - `1u..0xFFu`：既有 `q8b_usb_profile`（Profile 1 = `1u`，零变更）。
   - `0x101u..0x1FFu`：分配给 `q8b_sdhci_profile`（`Q8B_SDHCI_BOOT_SOURCE_BASE = 0x100u`，Profile 1 对应 `boot_source_id = 0x101u`）。
2. **`BOOT_EXT_A64_Q8B_SDHCI` 定义（`shared/include/arch/aarch64/boot_ext.h`）**：
   - 与 `BOOT_EXT_A64_Q8B_USB` 完全对称且彼此独立；严禁使用 `UINT16_C`（满足 `posix-uefi` LLP64 约束）：
     ```c
     #define BOOT_EXT_A64_Q8B_SDHCI       BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 6u)

     struct boot_q8b_sdhci_info {
         uint32_t profile_id;   /* 1..255, boot_source_id = 0x100u + profile_id */
         uint32_t reserved;     /* must be 0 */
     };

     struct boot_ext_q8b_sdhci {
         struct boot_ext_header hdr;
         struct boot_q8b_sdhci_info info;
     };
     _Static_assert(sizeof(struct boot_q8b_sdhci_info) == 8u, "boot_q8b_sdhci_info size");
     _Static_assert(sizeof(struct boot_ext_q8b_sdhci) == 24u, "boot_ext_q8b_sdhci size");
     ```
3. **独立校验与分派规则（不设 USB/TF 跨 TLV 互斥）**：
   - `aarch64_q8b_sdhci_handoff_valid(ctx, ext_base, out)`：与 `aarch64_q8b_usb_handoff_valid()` 完全同构——校验 `BOOT_EXT_A64_Q8B_SDHCI` 恰出现 1 次、带 `BOOT_EXT_FLAG_REQUIRED`、`hdr->rev == 1u`、`hdr->size == 24u`、`info.profile_id ∈ [1, 255]`、`info.reserved == 0u`，且 `ctx` 含 `BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_BOOT_DEVICE` 与合法非零 GPT GUID。
   - `aarch64_boot_ext_check_required_at()`：独立校验 `BOOT_EXT_A64_Q8B_SDHCI`（存在时必须通过 `aarch64_q8b_sdhci_handoff_valid()`），保持现有 `BOOT_EXT_A64_Q8B_USB` 校验不变。
   - `aarch64_boot_disk_profile_id_from_ctx()`：
     - 若存在 `BOOT_EXT_A64_Q8B_SDHCI` → 校验通过后返回 `Q8B_SDHCI_BOOT_SOURCE_BASE + info->profile_id`（`0x101u`）；
     - 否则若存在 `BOOT_EXT_A64_Q8B_USB` → 校验通过后返回 `usb->profile_id`（`1u`）；
     - 否则返回 `0u`。

### 4.2 UEFI TF 卡启动路径判定

1. **共享 DevicePath 匹配（`boot/uefi/boot_device.c`、`boot/uefi/main.c`）**：
   - 将 `main.c:218` 的 `bounded_devpath_size()` 提升为公共函数 `os01_bounded_devpath_size()`（声明于 `boot/uefi/boot_device.h`）。
   - `q8b_sdhci_match_devpath(profile, view, hd_out)`：有界单实例校验 `view` 头部字节匹配 `profile->uefi_prefix`、紧随节点为 `MSG_SD_DP`（`type == 0x03`, `subtype == 0x1A`, `node_len == 5`, `node[4] == profile->sd_slot`）、调用 `os01_bootdev_from_devpath()` 提取 GPT HD 节点并合法终止于 `End Entire`。返回值与 `q8b_usb_match_devpath()` 完全一致：`0`（匹配并提取成功）、`-19 (-ENODEV)`（非该控制器路径）、`-22 (-EINVAL)`（路径命中 SDCC2 但缺少合法 GPT HD 节点）。
2. **UEFI 启动判定（`boot/uefi/arch/aarch64/boot.c`）**：
   - 重构 `q8b_match_smbios(const struct q8b_smbios_id *id)` 供 SDHCI 与 USB Profile 共用。
   - 仅检查当前 `LoadedImage->DeviceHandle` 的 `DevicePath`：
     - 调用 `q8b_sdhci_match_devpath(sd_prof, devpath, &hd_info)`：
       - 返回 `-22`：打印 `UEFI-Q8B: SDHCI route matched without valid GPT HD`，**立即返回 `EFI_LOAD_ERROR`**（fail-closed）；
       - 返回 `0`：写入 `BOOT_EXT_A64_Q8B_SDHCI`（`BOOT_EXT_FLAG_REQUIRED`, `profile_id = 1u`, `reserved = 0u`），设置 `ctx->boot_device = hd_info` 与 `BOOT_CONTEXT_HAS_BOOT_DEVICE`，输出 `UEFI-Q8B: qualified SDHCI boot profile=1`。
     - 既有 `q8b_usb_match_devpath()` 逻辑保持独立不变；两者互不探测、互不约束，完全由 UEFI 启动项决定本次进入哪条路径。
   - **Phase 0 诊断开关 `OS01_Q8B_SDHCI_DIAG=1`（默认关闭）**：
     - 仅在显式开启诊断宏编译时，在 EBS 前打印 Loaded Image 的完整十六进制 `DevicePath`、活动 `BlockIo`（`LogicalPartition == FALSE`）句柄路径、BlockIo 门控后的 SDCC2 寄存器快照与 Apps SMMU（`0x15000000`, `0..161`）流表，供一次性固化 `uefi_prefix`、`sd_slot` 与 `smmu_sid`；生产构建零额外探测代码。

### 4.3 架构中立 SDHCI 核心（`kernel/driver/sdhci.c`）

1. **寄存器抽象与厂商钩子**：
   - `struct sdhci_io_ops`：`read8/16/32`, `write8/16/32`, `udelay`, `now_ms`。
   - `struct sdhci_vendor_ops`：
     - `int (*reset)(struct sdhci_host *host, uint8_t mask)`：完整接管软件复位（默认实现写 `SOFTWARE_RESET = mask` 并轮询清零；Qualcomm SDCC5 在轮询循环中交错响应 `CORE_PWRCTL`，杜绝死锁）；
     - `int (*set_power)(struct sdhci_host *host, uint8_t vdd_bits, bool on)`：电源控制回调（Qualcomm SDCC5 在此执行幂等 `CORE_PWRCTL` 握手）；
     - `int (*set_clock)(struct sdhci_host *host, uint32_t freq_hz)`：完整时钟控制覆盖（解决 Qualcomm `sdhci-msm-v5` 由 GCC 主导时钟及 `CAPABILITIES[15:8] == 0` 问题；若为 `NULL` 则走标准 SDHCI 分频器，且当 `CAPABILITIES[15:8] == 0` 时直接返回 `-ENOTSUP` 绝不除零）。
   - `quirks` 标志位：支持 `SDHCI_QUIRK_BROKEN_CARD_DETECTION`（跳过 `PRESENT_STATE.CARD_INSERTED` 门控）。
2. **命令、R1b 忙等与 PIO / ADMA2 数据引擎**：
   - 保持 `INT_ENABLE` 开启状态位采集，**`SIGNAL_ENABLE = 0`**（纯轮询，不触发 IRQ）。
   - 发命令前有界轮询 `PRESENT_STATE` 的 `CMD_INHIBIT`（以及带数据或 R1b 命令的 `DAT_INHIBIT`，超时 500 ms），W1C 清 `INT_STATUS`。
   - **R1b 忙等（`CMD7`、`CMD12`、`CMD6`）**：收到 `CMD_COMPLETE` 后，必须继续有界轮询直至 `INT_STATUS & DATA_COMPLETE` 置位（且确认 `PRESENT_STATE.DAT0_LINE_LEVEL (BIT(20)) == 1`，超时 500 ms），随后 W1C 清 `DATA_COMPLETE`。
   - **Phase 1 PIO 数据面**：
     - `TRANSFER_MODE` 明确清零 `DMA_EN (BIT(0))`；`BLOCK_SIZE = 512`（无需 SDMA 边界位）。
     - 读/写每块轮询 `BUF_READ_RDY` / `BUF_WRITE_RDY`，W1C 清位，经 `BUFFER_DATA_PORT (+0x20)` 连续读写 128 个 `uint32_t`（用 `memcpy` 组装/拆分以兼容非 4 字节对齐缓冲），最后等待 `DATA_COMPLETE`。
   - **Phase 2 64 位 ADMA2 数据面（SDHCI v3.0 12 字节描述符格式）**：
     - 仅当 `host->dma_ops != NULL` 且 `CAPABILITIES` 支持 ADMA2（bit 19）与 64-bit System Address（bit 28）时启用；否则自动使用 PIO。
     - 显式采用 **SDHCI v3.0 12 字节 64 位 ADMA2 描述符**（`uint16_t attr; uint16_t len; uint32_t addr_lo; uint32_t addr_hi;`，`HOST_CONTROL2.HOST_VER4_ENABLE = 0`，`HOST_CONTROL[4:3] = 0b11` 即 `DMA_SELECT_ADMA2_64`，`TRANSFER_MODE.DMA_EN = 1`），兼容 v3.0 与 v4.0 控制器。
     - 预分配 1 页（4 KiB）描述符表（可容纳 341 条 12 B 描述符）与 16 页（16 × 4 KiB = 64 KiB，对齐 `SDHCI_MAX_BLOCKS_PER_XFER = 128`）bounce/staging 页（全部经 `alloc_4k_page_in_range()` 落入已验证 DMA aperture），链为最多 16 条 4 KiB ADMA2 段（末项置 `END` 位）。
     - 非一致缓存同步严格遵循 `<arch/cache.h>` 与 `<arch/barrier.h>`（零 `#ifdef __aarch64__`、零内联汇编）：
       - 描述符表写入后执行 `arch_flush_dcache()`（含 `arch_dma_mb()`）；
       - DMA 写前对 staging 页执行 `arch_flush_dcache()`；
       - DMA 读前对 staging 页执行 `arch_flush_inval_dcache()`，DMA 读完成后执行 `arch_inval_dcache()` 再拷回调用方缓冲。
     - 若发生 `ADMA_ERROR`（bit 25），执行 `RESET_CMD | RESET_DATA` 确认静止后自动降级回退至 PIO（且未确认静止前绝不释放 DMA 页）。
   - **错误恢复**：任意命令/数据超时或 CRC/End-Bit/Index 错误时，必须依次执行 `reset(RESET_CMD)` + `reset(RESET_DATA)` 清除硬件挂起状态。

### 4.4 架构中立 SD 存储卡协议与块设备（`kernel/driver/sd_card.c`）

1. **卡初始化序列（3.3V 冷初始化 & 1.8V 温和接管）**：
   - 依据 `cfg->takeover_1v8`（由板级驱动根据 EBS 后 `HOST_CONTROL2.1_8V` 快照传入）：
     - **3.3V 模式**：`reset(RESET_ALL)` → `set_power(3.3V, true)` → `set_clock(400 kHz)` → `udelay(2000)` → `CMD0` → `CMD8(0x1AA)` → 轮询 `CMD55 + ACMD41(0x40FF8000: HCS=1, S18R=0)` 直至 `OCR.BUSY == 1`（超时 1500 ms）。
     - **1.8V 温和接管模式**：不执行 `RESET_ALL`、不掉电、保持 `1.8V` 信号电平（板级驱动已先清 `UHS_MODE` 为 `SDR12` 并关 DLL）→ `reset(RESET_CMD | RESET_DATA)` → `set_clock(400 kHz)` → `CMD0` → `CMD8(0x1AA)` → 轮询 `CMD55 + ACMD41(0x41FF8000: HCS=1, S18R=1)` 直至 `OCR.BUSY == 1`（按 SD Spec §4.2.4，卡已处于 1.8V 时回复 `S18A=0`，**跳过 `CMD11`**）。
   - `CMD2`（ALL_SEND_CID）→ `CMD3`（SEND_RELATIVE_ADDR，提取 `rca = resp0 >> 16`）。
   - `CMD9`（SEND_CSD，R2 响应在 SDHCI 中已剥离 CRC7 并右移 8 位，位 127..8 位于 `resp[3..0]` 的位 119..0）：
     - `csd_structure = (resp[3] >> 22) & 0x3U`；
     - **CSD v2.0（`csd_structure == 1`，SDHC/SDXC）**：
       `c_size = (resp[1] >> 8) & 0x3FFFFFU`（原始 CSD v2.0 `[69:48]` 经右移 8 位后完整落在 `resp[1][29:8]`），`sector_count = ((uint64_t)c_size + 1ULL) * 1024ULL`；
     - **CSD v1.0（`csd_structure == 0`，SDSC）**：
       `read_bl_len = (resp[2] >> 8) & 0xFU`、`c_size = ((resp[2] & 0x3U) << 10) | ((resp[1] >> 22) & 0x3FFU)`、`c_size_mult = (resp[1] >> 7) & 0x7U`，计算总字节数后右移 9 位得 `sector_count`。
     - 校验 `sector_count > 0`，否则拒绝注册。
   - `CMD7(rca)`（R1b，含忙等）→ SDSC 发送 `CMD16(512)`。
   - 读 SCR（`CMD55 + ACMD51`，8 B 数据）确认支持 4-bit 总线 → `CMD55 + ACMD6(2)` → 置 `HOST_CONTROL.DATA_WIDTH_4BIT`。
   - 切至工作时钟（默认 25 MHz；可选通过堆/对象内 64 B 缓冲发 `CMD6` 切换 50 MHz High-Speed，绝不把 64 B 缓冲或 `sd_card_dev` 放栈上以严守 512 B 栈帧限制）。
2. **块设备并发、边界校验与停机**：
   - `struct sd_card_dev` 分配于堆上（`kmalloc`），持有 `mutex_t io_lock` 与 `bool retired`。
   - **早期启动锁守卫**：在 `read`、`write`、`flush` 与 `sd_card_shutdown()` 中，严格仿照 `kernel/driver/usb_msc.c:13-16,270` 使用 `if (vfs_sched_ready()) mutex_lock(&dev->io_lock)`（`#ifndef OS01_HOST_TEST`），避免 `fs_boot_mounts()` 阶段因 `current == NULL` 崩溃。
   - **溢出与范围校验**：每次 `read`/`write` 首先检查 `dev->retired`（返回 `-ENODEV`）、`lba >= dev->sector_count || (uint64_t)count > dev->sector_count - lba`（返回 `-EINVAL`）；SDHC/SDXC 校验 `lba <= UINT32_MAX`；SDSC 校验 `lba <= (UINT32_MAX / 512U)`。
   - 分片上限 `SDHCI_MAX_BLOCKS_PER_XFER = 128`（64 KiB），`count == 1` 用 `CMD17/CMD24`，`count > 1` 用 `CMD18/CMD25 + AUTO_CMD12`（异常时显式补发 R1b `CMD12`）。每次写完轮询 `CMD13(rca)` 至 `READY_FOR_DATA && CURRENT_STATE == TRAN`（超时 1000 ms）；`flush()` 在锁下执行 `CMD13` 确认。
   - **命名与注册**：使用有界单调计数器分配 `mmca..mmcz`（上限 26，越界告警并返回 `-ENOSPC`），以 `sector_size = 512`、`kind = BLOCK_DISK`、`boot_source_id = cfg->boot_source_id` 调用 `block_device_register()`。
   - **安全停机（`sd_card_shutdown()`）**：在 `io_lock` 下置 `dev->retired = true`（不调用 `block_device_unregister_boot()`，因其会因已挂载分区返回 `-EBUSY`），执行一次 `CMD13` 确认卡处于 `TRAN` 状态，随后关闭控制器 `INT_ENABLE`/`SIGNAL_ENABLE`。

### 4.5 Dragon Q8B 板级资源、共享 SMMU 辅助与 SDCC5 接管

1. **共享 Q8B 平台资源模块（`q8b_platform_res.h/.c`）**：
   - 从 `q8b_xhci_resources.c` 抽离 `q8b_precheck_and_map_window()`、`struct q8b_smmu_io` 与 `q8b_smmu_validate_stream()`（完整保留 `S2CR.TYPE == BYPASS (1)` 与 `S2CR.TYPE == TRANS (0) && CB.SCTLR.M == 0` 两条直通分支），供 `q8b_xhci_resources.c` 与 `q8b_sdhci_resources.c` 共同调用。
2. **M1 阶段早映射（`q8b_sdhci_resources.c:aarch64_q8b_sdhci_prepare()`）**：
   - 在 `arch_boot_controllers()` 中紧随 `aarch64_q8b_xhci_prepare(bootctx)` 调用，仅做纯软件/页表准备（不访问控制器 MMIO）。
   - 解析 `BOOT_EXT_A64_Q8B_SDHCI`：无此 TLV 则静默返回 `0`（非 Q8B 平台或非 TF 启动时零开销、零 MMIO 访问）。
   - 查表 `q8b_sdhci_profile_lookup(info->profile_id)`，调用 `q8b_precheck_and_map_window()` 校验并预映射 `0x08804000`（`0x1000`，2 MiB 包络 `[0x08800000, 0x08A00000)`）；Phase 2 当 `profile->dma_qualified` 为真时同步预映射 Apps SMMU `0x15000000`（`0x100000`）并记录 `smmu_mapped`（失败时降级 PIO 而非阻断启动）。
3. **Qualcomm SDCC5 探测与 `CORE_PWRCTL` 交错握手（`q8b_sdhci.c`）**：
   - 注册 `platform_driver("q8b-sdhci")`（`SUBSYS_PHASE_STORAGE`, `SUBSYS_FLAG_OPTIONAL`, 依赖 `"device-boot"`）。
   - 读回并日志记录 `HOST_VERSION (+0xFE)`、`CORE_MCI_VERSION (+0x318)`、`CAPABILITIES (+0x40)`、`CLOCK_CONTROL (+0x2C)`、`POWER_CONTROL (+0x29)`、`HOST_CONTROL2 (+0x3E)`、`CORE_VENDOR_SPEC (+0x20C)`：
     - 若 `HOST_VERSION == 0x0000` / `0xFFFF` 或 `CORE_MCI_VERSION == 0`，判定控制器时钟未开/未就绪，立即返回 `-ENODEV`。
   - 屏蔽 `CORE_PWRCTL_MASK (0x244) = 0`，清除 `CORE_VENDOR_SPEC.CORE_CLK_PWRSAVE (BIT(1))`，设置 `SDHCI_QUIRK_BROKEN_CARD_DETECTION`。
   - 注册 `q8b_sdhci_vendor_ops`：
     - `reset`：写 `SOFTWARE_RESET = mask` 后在轮询循环内交错调用 `q8b_sdhci_service_pwrctl()` 直至 `SOFTWARE_RESET & mask == 0`（超时 100 ms）；
     - `set_power`：写 `POWER_CONTROL` 后调用幂等 `q8b_sdhci_service_pwrctl()`；
     - `set_clock`：若 `CAPABILITIES[15:8] > 0` 且 Phase 0 证实内部二分频有效，按标准分频编程 `CLOCK_CONTROL` 并等待 `INT_CLK_STABLE`；若 `CAPABILITIES[15:8] == 0` 或仅需维持固件时钟，则保留固件时钟源并确保 `INT_CLK_EN | SD_CLK_EN` 稳定（Phase 0 若证实需 GCC 分频则按 §1.3 补充最小 RCGR 驱动）。
   - 若快照显示 `HOST_CONTROL2 & BIT(3)`（1.8V 模式），在移交 `sd_card_attach()` 前先清 `HOST_CONTROL2[2:0]` 为 `SDR12` 并清除 `CORE_VENDOR_SPEC.CORE_HC_SELECT_IN_EN` 与 `CORE_DLL_CONFIG.CORE_DLL_EN | CORE_CDR_EN`，传入 `takeover_1v8 = true`。
   - Phase 2 ADMA2 门控：仅当 `profile->dma_qualified && smmu_mapped` 且 `q8b_smmu_validate_stream()` 校验 SDCC2 SID 通过时启用 12 B 64-bit ADMA2；否则 `log_warn` 并安全降级至 PIO。
   - 调用 `sd_card_attach()`，传入 `boot_source_id = Q8B_SDHCI_BOOT_SOURCE_BASE + profile->profile_id`（`0x101u`）。
   - `q8b_sdhci_platform_shutdown()`：调用 `sd_card_shutdown()` 并屏蔽 `CORE_PWRCTL_MASK = 0`。

### 4.6 TF 卡镜像构建与 UEFI 启动

- 在开发机通过 `make PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b aarch64-uefi` 构建标准 GPT 双分区镜像（分区 1 FAT32 ESP `/EFI/BOOT/BOOTAA64.EFI`、`/kernel.elf`、`/config.txt` → `/boot`；分区 2 ext2 → `/`），写入 TF 卡。
- 插入 Dragon Q8B 后在 UEFI Boot Manager 选择 TF 卡启动项（或设为默认启动项），即可由 `mmca1`/`mmca2` 挂载 `/boot` 与 `/` 并支持 `ospkg` 原地热更新。

---

## 5. 安全性、错误处理与边界合规

1. **无盲扫、无 SError 依赖**：严格按 `BOOT_EXT_A64_Q8B_SDHCI` 门控访问 `0x08804000`，且每次映射前检查 2 MiB 包络与 UEFI Memory Map；非 Q8B 平台（`qemu-virt`、`rpi5`、`x86_64`）或非 TF 启动时对 SDCC2 零触碰。
2. **畸形路径与 TLV Fail-Closed**：匹配 TF 路径但无合法 GPT HD 节点在 UEFI 阶段直接返回 `EFI_LOAD_ERROR` 阻断 EBS；`BOOT_EXT_A64_Q8B_SDHCI` 校验缺失 `BOOT_EXT_FLAG_REQUIRED`、非法 `profile_id` 或非零 `reserved` 时由 `aarch64_boot_ext_check_required_at()` 拒绝启动。
3. **栈帧、LLP64 与驱动边界**：
   - 所有新增函数遵守 AArch64 `-Wframe-larger-than=512`（`sdhci_host`、`sd_card_dev` 与 `CMD6` 64 B 缓冲均不放栈上）；
   - `shared/include/arch/aarch64/boot_ext.h` 与 `q8b_sdhci_profile.h` 严格兼容 `posix-uefi` LLP64（禁用 `UINT16_C`，地址与位运算使用 `uint64_t` / `UINT64_C` / 显式强转），并完整接入 `UEFI_LAYOUT_HEADERS`、`UEFI_BOOT_INPUTS` 与 `OS01_SUBMAKE_ALLOWED`；
   - `kernel/driver/sdhci.c` 与 `kernel/driver/sd_card.c` 严禁 `#ifdef __aarch64__`、内联汇编或包含 `arch/aarch64/*`，通过 `qemutests/driver_model_boundary_audit.py`。
4. **SMMU / DMA 安全降级**：Phase 2 ADMA2 若 SMMU 未映射、校验失败或运行时出现 `ADMA_ERROR`，安全降级到 PIO；未证明 DMA 静止前绝不释放 DMA 描述符/staging 页。

---

## 6. 分阶段验证与真机取证计划

### 6.1 Phase 0：Dragon Q8B 真机硬件取证（进入生产资格前）

使用 `OS01_Q8B_SDHCI_DIAG=1` 构建隔离诊断 `BOOTAA64.EFI`（配合 Commit 5 的内核探针日志），一次性采集并固化以下实机证据：
1. **UEFI EBS 前（`OS01_Q8B_SDHCI_DIAG=1`）**：
   - 采集 TF 卡 `BlockIo`（`LogicalPartition == FALSE`）句柄的完整 `DevicePath` 字节流，固化 `uefi_prefix` 与 `MSG_SD_DP` 的 `SlotNumber`；
   - 在检测到活动 SDCC2 `BlockIo` 句柄的前提下读取 `0x08804000` 寄存器快照与 Apps SMMU（`0x15000000`, `0..161`）有效 `SMR/S2CR/CB.SCTLR` 表项，确定 SDCC2 的 `smmu_sid`/`smmu_sid_mask`。
2. **内核 EBS 后（`q8b_sdhci.c` 探针日志）**：
   - 确认 EBS 后 `HOST_VERSION`、`CORE_MCI_VERSION`、`CAPABILITIES[15:8]`、`HOST_CONTROL2`（`1.8V` 与 `UHS_MODE`）、`CLOCK_CONTROL` 分频能力与 `CORE_VENDOR_SPEC`。

### 6.2 宿主测试与静态门控

- `test_boot_ext_tlv`：`BOOT_EXT_A64_Q8B_SDHCI` 24 B 布局断言、合法/非法 `profile_id` 与 `reserved` 校验、缺失 `REQUIRED` 拒绝、`aarch64_boot_disk_profile_id_from_ctx()` 返回 `0x101u`（SDHCI）或 `1u`（USB）。
- `test_boot_devpath`：`q8b_sdhci_match_devpath()` 正常匹配（`0`）、非 SDHCI 路径（`-19`）、命中前缀但缺合法 GPT HD（`-22`）。
- `test_sdhci`：`CAPABILITIES[15:8] == 0` 返回 `-ENOTSUP` 与 `vendor_ops->set_clock` 覆盖、R1b `DATA_COMPLETE`/`DAT0` 忙等、命令超时与 `RESET_CMD|RESET_DATA` 恢复、32-bit PIO 对齐与非对齐缓冲读写、`BROKEN_CARD_DETECTION`、Phase 2 v3.0 12 B ADMA2 描述符构建与 `ADMA_ERROR` 降级 PIO。
- `test_sd_card`：3.3V 冷启与 1.8V 温和接管（`S18R=1` 跳过 `CMD11`）、SDHC CSD v2.0 与 SDSC CSD v1.0 右移 8 位精确容量计算、4-bit 切换、LBA 越界与 `UINT32_MAX` 校验、单/多块读写、`CMD13` `TRAN` 轮询、`mmca` 注册与 `boot_source_id = 0x101u` 透传、`sd_card_shutdown()` `retired` 隔离。
- `test_q8b_sdhci`：M1 2 MiB 包络冲突拒绝、`CORE_PWRCTL` 交错复位握手、无跃迁幂等返回、合并 `BUS|IO` ACK、1.8V 接管清 `UHS_MODE`/关 DLL 而不误清 `IO_PAD_PWR_SWITCH`、SMMU 未映射或校验失败降级 PIO。
- 回归门控：`python3 scripts/audit_libc_api.py --audit`、`check-test-catalog`、`check-scenarios`、`test-host`、`test-static`（含 `qemutests/driver_model_boundary_audit.py`）、`x86_64` 与 `aarch64`（`qemu-virt`, `rpi5`, `dragon-q8b`）三平台 `kernel` + `validate-uefi` + `test-aarch64-audit`。

### 6.3 Dragon Q8B 真机验收清单

1. **TF 卡正向冷启动**：在 UEFI 选择 TF 卡启动项，两次断电冷启动，验证串口依次输出 `UEFI-Q8B: qualified SDHCI boot profile=1`、`[q8b-sdhci]` 探测与 `mmca` 注册、`fs: boot disk selected by GUID (mmca), root=mmca2 boot=mmca1`、进入用户态、`lsblk` 与 `/proc/mounts` 正确显示 `mmca1`/`mmca2`，以及 `ospkg` 在线更新并重启验证。
2. **持久化与优雅停机**：在 TF 卡 `/` 与 `/boot` 写入校验文件 → 执行 `sync` 与 `reboot` / `poweroff` → 冷重启后校验文件内容与 SHA-256 一致、文件系统无损。
3. **既有启动零回归**：确认原有 U 盘启动项在 UEFI 选择后仍正常启动，不受本方案影响。
