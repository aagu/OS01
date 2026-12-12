# Radxa Dragon Q8B TF 卡（SDCC2 / SDHCI-MSM v5）驱动与启动实施计划

**对应设计方案**：[2026-12-11-dragon-q8b-sdhci-tf-boot-design.md](../specs/2026-12-11-dragon-q8b-sdhci-tf-boot-design.md)（已 `APPROVE`，v4 精简版）  
**状态**：已评审通过（APPROVE，v3 精简版）
**分支**：`feat/dragon-q8b-sdhci-tf-boot`  
**Git 提交作者**：`aagu <aaguisme@gmail.com>`

---

## 1. 阶段划分与逻辑提交规划

本实施计划严格限定于支持 Radxa Dragon Q8B 从 TF 卡启动（与既有 U 盘启动完全独立、互不感知、互不互斥，由 UEFI 启动项决定启动源），按 **Phase 0（真机定标）→ Phase 1（PIO 主线与 TF 卡启动）→ Phase 2（ADMA2 + Apps SMMU 加速）→ Phase 3（全量验证与 TF 卡上板）** 拆分为 **6 个独立自洽、每步可编译可验证的逻辑提交**：

1. **Commit 1 (`docs`)**：提交经评审通过的设计规格与实施计划。
2. **Commit 2 (`aarch64/uefi+abi`)**：在 `q8b_usb_profile.h` 定义共享 `struct q8b_smbios_id`，新增 `q8b_sdhci_profile.h`，在 `boot_ext.h` 新增 `BOOT_EXT_A64_Q8B_SDHCI = 6u`（8 B `struct boot_q8b_sdhci_info { uint32_t profile_id; uint32_t reserved; }` / 24 B `struct boot_ext_q8b_sdhci`）与 `aarch64_q8b_sdhci_handoff_valid()`（**保持 `boot_q8b_usb_info` 原样不变**），更新 `boot/uefi/boot_device.{h,c}`（`os01_bounded_devpath_size()`、`q8b_sdhci_match_devpath()`）、`boot/uefi/arch/aarch64/boot.c`（`q8b_smbios_id` 重构、独立 SDHCI 启动判定、`OS01_Q8B_SDHCI_DIAG=1` 诊断钩子）、`mk/project.mk`（`OS01_SUBMAKE_ALLOWED`）、`boot/uefi/Makefile`、`mk/components/uefi.mk`，补充 `test_boot_ext_tlv` 与 `test_boot_devpath` 单测。
3. **Commit 3 (`driver/sdhci+sd_card`)**：实现架构中立 `sdhci.{h,c}` 与 `sd_card.{h,c}`（含 `vendor_ops`、交错复位、R1b 忙等、`CAPABILITIES[15:8]==0` 返回 `-ENOTSUP`、非对齐 PIO `memcpy` 32-bit 打包解包、3.3V/1.8V 温和接管、正确移位 CSD v1/v2、`vfs_sched_ready()` 锁守卫、`retired` 停机），接入 `kernel/Makefile`，新增 `hosttests/cases/test_sdhci.c`、`hosttests/cases/test_sd_card.c`，更新 `hosttests/mk/drivers.mk`、`config/test-scenarios.json` 并运行 `make regen-test-catalog`。
4. **Commit 4 (`aarch64/q8b-platform-res`)**：将 `q8b_precheck_and_map_window()`、`struct q8b_smmu_io`、`Q8B_SMMU_*` 常量与 `q8b_smmu_validate_stream()`（完整保留 `BYPASS` 与 `TRANS && CB.SCTLR.M == 0` 两条直通分支）从 `q8b_xhci_resources.c` 抽离至共享 `q8b_platform_res.{h,c}`，同步更新 `q8b_xhci_resources.c` 及 `hosttests/mk/drivers.mk`（`LINK_GROUP_q8b-xhci-resources` 与 `LINK_GROUP_q8b-xhci-attach`），**不改动 `q8b_xhci.c`**，确保既有 xHCI 单测与镜像零回归。
5. **Commit 5 (`aarch64/q8b-sdhci-pio`)**：实现 `q8b_sdhci.{h,c}` 与 `q8b_sdhci_resources.c`（`sdhci-msm-v5` 偏移、`CORE_PWRCTL` 幂等握手、1.8V 接管清 `UHS_MODE`/关 DLL、`SDHCI_QUIRK_BROKEN_CARD_DETECTION`、Phase 1 强制 PIO），接入 `kernel/arch/aarch64/boot/main.c`，新增 `hosttests/cases/test_q8b_sdhci.c`，更新 `hosttests/mk/drivers.mk`、`config/test-scenarios.json` 并运行 `make regen-test-catalog`。
6. **Commit 6 (`aarch64/q8b-sdhci-adma2`)**：在 `q8b_sdhci_resources.c` 为合格 Profile 预映射 Apps SMMU（`0x15000000`, `0x100000`），在 `sdhci.c` 与 `q8b_sdhci.c` 启用 Phase 2 SDHCI v3.0 12 字节 64-bit ADMA2（16×4 KiB 分页缓冲、仅用 `<arch/cache.h>` 与 `<arch/barrier.h>` 同步、经 `q8b_smmu_validate_stream()` 门控并在异常或 SMMU 未映射/不满足时自动回退 PIO），更新 `q8b_sdhci_profile.h` 的 Phase 0 真机定标字段与 ADMA2/回退单测。

> 注：`kernel/Makefile:354` 自动扫描 `$(wildcard $(ARCHDIR)/driver/*.c)`，因此 Commit 4/5 新增的 `kernel/arch/aarch64/driver/q8b_*.c` **无需**也不应手动写入 `kernel/arch/aarch64/make.config`。

---

## 2. Phase 0：UEFI 诊断构建与真机硬件定标（依赖 Commit 2 / Commit 5）

在落盘最终 `q8b_sdhci_profile.h` 真机常量前，分两步采集一次性定标快照：**UEFI EBS 前采集**（通过 Commit 2 的 `OS01_Q8B_SDHCI_DIAG=1` 诊断版 `BOOTAA64.EFI`）与 **内核 EBS 后探针日志**（通过 Commit 5 的 `q8b_sdhci.c` 启动日志）。

### Task 0.1：构建并部署诊断版 UEFI 引导器
- 命令：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b \
      OS01_Q8B_SDHCI_DIAG=1 validate-uefi
  ```
- 将生成的 `BOOTAA64.EFI` 部署到测试介质的 `/boot/EFI/BOOT/BOOTAA64.EFI`（备份原文件须使用 8.3 短文件名 `BOOTAA64.BAK`，不可用 `BOOTAA64.EFI.bak` 以免 OS01 FAT32 8.3 截断覆盖原文件），插上待测 TF 卡开机采集串口输出。

### Task 0.2：真机定标采集清单（严格区分 EBS 前与 EBS 后）
1. **UEFI EBS 前（`OS01_Q8B_SDHCI_DIAG=1`，`ConOut` 可用阶段）**：
   - **Device Path**：打印 Loaded Image 及 `EFI_BLOCK_IO_PROTOCOL` 中 `MediaPresent && !LogicalPartition` 句柄的完整 `DevicePath` 字节串，确认 `MSG_SD_DP (Type=0x03, SubType=0x1A, Length=5)` 的精确父节点前缀 `uefi_prefix[]` 与 `sd_slot` 值。
   - **门控 MMIO 读（仅当检测到有效 SDCC2 `BlockIo` 句柄时才读 `0x08804000`，避免时钟门控总线挂死/SError）**：记录 `HOST_VERSION (0xFE)`、`CAPABILITIES (0x40/0x44)`（确认 `CAPABILITIES[15:8]` 是否为 0）、`PRESENT_STATE (0x24)`（验证 `CARD_INSERTED` 是否恒为 0）、`HOST_CONTROL (0x28)`、`POWER_CONTROL (0x29)`、`CLOCK_CONTROL (0x2C)`、`HOST_CONTROL2 (0x3E)`、`CORE_MCI_VERSION (0x318)`、`CORE_VENDOR_SPEC (0x20C)`、`CORE_DLL_CONFIG (0x200)`、`CORE_PWRCTL_STATUS (0x240)`、`CORE_PWRCTL_MASK (0x244)`。
   - **Apps SMMU 流表扫描（为 Phase 2 准备）**：扫描 Apps SMMU（`0x15000000`, `0..161`），打印所有 `VALID=1` 的 `SMR`、`S2CR` 与对应 `CB.SCTLR.M`，定位 SDCC2 对应 `smrg_index`、`sid`/`sid_mask` 与 `BYPASS` / `TRANS(M==0)` 状态。
2. **内核 EBS 后（Commit 5 `q8b_sdhci.c` probe 日志）**：
   - 在 `HOST_VERSION`/`CORE_MCI_VERSION` 存活校验后打印 EBS 后 `HOST_CONTROL2`（确认 `1.8V_SIGNALING_EN` 与 `UHS_MODE`）、`CLOCK_CONTROL` 与 `CORE_VENDOR_SPEC` 快照；
   - 验证 `SDHCI_CLOCK_CONTROL (0x2C)` 内部分频在 SC8280XP SDCC2 上是否有效；若分频无效且 UEFI 处于 SDR104 高频，则确定启用最小 `GCC_SDCC2_APPS_*` 降频或原地接管路径。

### Task 0.3：回填 `q8b_sdhci_profile.h`
- 将验证后的 `uefi_prefix`、`sd_slot`、`mmio_base`、`smmu_sid`、`smmu_sid_mask` 等常量回填至 `shared/include/arch/aarch64/q8b_sdhci_profile.h`，并将 `profile_status` 从 `UNQUALIFIED` 切为 `QUALIFIED`（Phase 2 SMMU 验证通过后再标记 `dma_qualified`）。
- 确认 `boot/uefi/Makefile` 的 `UEFI_LAYOUT_HEADERS` 与 `mk/components/uefi.mk` 的 `UEFI_BOOT_INPUTS` 触发增量重编，无需 `make clean`。

---

## 3. Phase 1：ABI、UEFI 路径判定与架构中立 SDHCI/SD 驱动

### Task 1.1：共享 Profile 与 `boot_ext` ABI（Commit 2）
- **更新 `shared/include/arch/aarch64/q8b_usb_profile.h`**：
  - 定义共享 `struct q8b_smbios_id`（承载 Dragon Q8B SMBIOS 精确匹配字符串），供 `q8b_usb_profile` 与 `q8b_sdhci_profile` 复用，既有 USB Profile 1 保持不变。
- **新增 `shared/include/arch/aarch64/q8b_sdhci_profile.h`**（包含 `q8b_usb_profile.h`）：
  - 定义 `Q8B_SDHCI_PROFILE_ID_DRAGON_Q8B = 1u`、`Q8B_SDHCI_BOOT_SOURCE_BASE = 0x100u`、`Q8B_SDHCI_BOOT_SOURCE_DRAGON_Q8B = 0x101u`。
  - 定义 `struct q8b_sdhci_profile`（`profile_id`, `smbios`, `mmio_base`, `mmio_size`, `sd_slot`, `uefi_prefix[]`, `uefi_prefix_len`, `smmu_base`, `smmu_size`, `smmu_max_smrg`, `smmu_sid`, `smmu_sid_mask`, `default_clock_hz`, `dma_qualified`, `flags`）。
- **更新 `shared/include/arch/aarch64/boot_ext.h`**（与 `BOOT_EXT_A64_Q8B_USB` 完全对称且独立）：
  - 新增 `BOOT_EXT_A64_Q8B_SDHCI = BOOT_EXT_TYPE(BOOT_EXT_NS_AARCH64, 6u)`。
  - 定义 **8 B** `struct boot_q8b_sdhci_info { uint32_t profile_id; uint32_t reserved; }` 与 **24 B** `struct boot_ext_q8b_sdhci { struct boot_ext_header hdr; struct boot_q8b_sdhci_info info; }`（附 `_Static_assert` 校验 8 B / 24 B 大小与 8 B 对齐，严禁 `UINT16_C`；**不修改 `struct boot_q8b_usb_info`**）。
  - 实现 `aarch64_q8b_sdhci_handoff_valid()`（与 `aarch64_q8b_usb_handoff_valid()` 同构：校验恰出现 1 次、`BOOT_EXT_FLAG_REQUIRED`、`rev == 1u`、`size == 24u`、`profile_id ∈ [1, 255]`、`reserved == 0u`，以及 `BOOT_CONTEXT_HAS_ACPI | BOOT_CONTEXT_HAS_BOOT_DEVICE` 与合法非零 GPT GUID）。
  - 扩展 `aarch64_boot_ext_check_required_at()` 独立校验 `BOOT_EXT_A64_Q8B_SDHCI`，扩展 `aarch64_boot_disk_profile_id_from_ctx()`：存在 `BOOT_EXT_A64_Q8B_SDHCI` 返回 `0x100u + info->profile_id`（`0x101u`），否则存在 `BOOT_EXT_A64_Q8B_USB` 返回 `usb->profile_id`（`1u`），否则返回 `0u`（不设跨 TLV 互斥）。

### Task 1.2：UEFI 设备路径解析与构建缓存键（Commit 2）
- **`boot/uefi/boot_device.h` / `boot/uefi/boot_device.c` / `boot/uefi/main.c`**：
  - 将 `boot/uefi/main.c:218` 的 `bounded_devpath_size()` 抽离为共享函数 `os01_bounded_devpath_size()`（声明于 `boot_device.h`）。
  - 新增 `q8b_sdhci_match_devpath(const struct q8b_sdhci_profile *profile, const struct uefi_boot_devpath_view *view, struct boot_device_info *hd_out)`：校验 `uefi_prefix` + `MSG_SD_DP (Type=0x03, SubType=0x1A, Length=5, SlotNumber == profile->sd_slot)` + GPT HD 节点，返回值与 `q8b_usb_match_devpath()` 一致：`0`（匹配并提取成功）、`-19 (-ENODEV)`（非 SDCC2 路径）、`-22 (-EINVAL)`（命中 SDCC2 路径但缺少合法 GPT HD 节点）。
- **`boot/uefi/arch/aarch64/boot.c`**：
  - 将 `q8b_match_smbios()` 重构为接收 `const struct q8b_smbios_id *`。
  - 仅检查当前 `LoadedImage->DeviceHandle` 的 `DevicePath`：
    - 调用 `q8b_sdhci_match_devpath(sd_prof, devpath, &hd_info)`：返回 `-22` 立即返回 `EFI_LOAD_ERROR`（fail-closed）；返回 `0` 则写入 `BOOT_EXT_A64_Q8B_SDHCI`（`BOOT_EXT_FLAG_REQUIRED`, `profile_id = 1u`, `reserved = 0u`）、更新 `ctx->boot_device = hd_info` 并输出 `UEFI-Q8B: qualified SDHCI boot profile=1`。
    - 既有 `q8b_usb_match_devpath()` 保持原样独立运行，不做任何跨介质辅助探测。
  - 当编译宏 `OS01_Q8B_SDHCI_DIAG=1` 时，在 EBS 前输出 Task 0.2 #1 所需的 Device Path、BlockIo 门控后的 SDCC2 寄存器快照与 Apps SMMU（`0x15000000`, `0..161`）`SMR/S2CR/CB.SCTLR` 扫描表。
- **构建缓存键与参数透传（`mk/project.mk`、`boot/uefi/Makefile`、`mk/components/uefi.mk`）**：
  - 在 `mk/project.mk:322` 的 `OS01_SUBMAKE_ALLOWED` 中加入 `OS01_Q8B_SDHCI_DIAG`。
  - 在 `mk/components/uefi.mk` 中将 `$(if $(filter 1,$(OS01_Q8B_SDHCI_DIAG)),-DOS01_Q8B_SDHCI_DIAG=1)` 并入 `UEFI_RUNTIME_CFLAGS`，并将 `q8b_sdhci_profile.h` 与 `q8b_usb_profile.h` 加入 `UEFI_BOOT_INPUTS`。
  - 在 `boot/uefi/Makefile` 的 `UEFI_LAYOUT_HEADERS` 加入 `q8b_sdhci_profile.h` 与 `q8b_usb_profile.h`，并在 `.aarch64_layout_cfg` 记录 `diag=$(OS01_Q8B_SDHCI_DIAG)`。
  - 在 `hosttests/mk/drivers.mk:567-569` 为 `$(TEST_BLD)/uefi_boot_device.o` 补齐 `q8b_usb_profile.h` 与 `q8b_sdhci_profile.h` 依赖。
- **Commit 2 门控验证**：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
      HOST_TEST_BINARIES="test_boot_ext_tlv test_boot_devpath test_gpt_bootdev test_q8b_xhci_resources"
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b validate-uefi
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b \
      OS01_Q8B_SDHCI_DIAG=1 validate-uefi
  ```

### Task 1.3：架构中立 SDHCI 核心与 SD 块设备（Commit 3）
- **`kernel/include/driver/sdhci.h` & `kernel/driver/sdhci.c`**：
  - 零架构耦合（严禁 `#ifdef __aarch64__`、内联汇编或引用 `arch/aarch64/*`，确保通过 `qemutests/driver_model_boundary_audit.py`）。
  - 定义标准 SDHCI 寄存器偏移、`SDHCI_QUIRK_BROKEN_CARD_DETECTION`、命令/数据标志、`struct sdhci_vendor_ops`（`reset`, `set_power`, `set_clock`, `prepare_1v8_takeover`）与 `struct sdhci_host_ops`（MMIO 读写、`udelay`、`now_ms`、可选 DMA 回调）。
  - 实现：
    - `sdhci_reset(host, mask)`：若存在 `vendor_ops->reset`，委托其交错轮询 `SOFTWARE_RESET` 与厂商电源握手；否则执行标准复位轮询（超时 100 ms）。
    - `sdhci_set_clock(host, freq_hz)`：优先走 `vendor_ops->set_clock`；标准路径若 `CAPABILITIES[15:8] == 0` 则 fail-closed 返回 `-ENOTSUP`。
    - `sdhci_send_cmd()`：轮询 `PRESENT_STATE` 禁止位，写 `ARGUMENT`/`TRANSFER_MODE`/`COMMAND`；R1b 命令除等待 `CMD_COMPLETE` 外，额外等待 `TRANSFER_COMPLETE` 且 `PRESENT_STATE.DAT0_LINE_LEVEL == 1`；任意超时/CRC/Index/End-Bit 错误后自动 `reset(RESET_CMD) + reset(RESET_DATA)`。
    - PIO 读写路径（`BUFFER_DATA_PORT 0x20`，每块 128×`uint32_t`，清 `TRANSFER_MODE.DMA_EN`），使用 `memcpy` 做 32-bit 打包/解包以安全支持任意非 4 字节对齐调用缓冲，并预留 Phase 2 ADMA2 入口。
- **`kernel/include/driver/sd_card.h` & `kernel/driver/sd_card.c`**：
  - `sd_card_attach()` 在堆上分配 `struct sd_card_dev`（严禁栈上放 `sd_card_dev` 或 64 B `CMD6` 缓冲，满足 `-Wframe-larger-than=512`）。
  - 实现 3.3V 冷初始化与 1.8V 温和接管（按 SD Spec §4.2.4：`RESET_CMD|RESET_DATA` → 400 kHz → `CMD0` → `CMD8` → `ACMD41(HCS=1, S18R=1)`，跳过 `CMD11`）。
  - 实现移位后 R2 CSD 解码：
    - `csd_structure = (resp[3] >> 22) & 0x3U`
    - CSD v2.0：`c_size = (resp[1] >> 8) & 0x3FFFFFU`，`sector_count = ((uint64_t)c_size + 1ULL) * 1024ULL`
    - CSD v1.0：`read_bl_len = (resp[2] >> 8) & 0xFU`、`c_size = ((resp[2] & 0x3U) << 10) | ((resp[1] >> 22) & 0x3FFU)`、`c_size_mult = (resp[1] >> 7) & 0x7U`
  - 实现 `CMD7`(R1b) → `CMD16(512)`(SDSC) → `ACMD51`(SCR) → `ACMD6(2)`(4-bit) → 25 MHz 工作时钟。
  - 实现 `block_device_ops`（`read`, `write`, `flush`）：
    - 仿照 `kernel/driver/usb_msc.c:13-16,270`，用 `#ifndef OS01_HOST_TEST` + `if (vfs_sched_ready())` 守卫 `mutex_lock/unlock(&dev->io_lock)`；
    - 校验 `dev->retired`、无溢出范围 `lba >= sector_count || (uint64_t)count > sector_count - lba`、SDHC `lba <= UINT32_MAX` / SDSC `lba <= UINT32_MAX / 512U`；
    - 分片上限 `SDHCI_MAX_BLOCKS_PER_XFER = 128`（64 KiB），写后轮询 `CMD13` 至 `READY_FOR_DATA && TRAN`；
    - 单调有界计数器命名 `mmca..mmcz`（上限 26），注册 `sector_size = 512`、`kind = BLOCK_DISK`、`boot_source_id = cfg->boot_source_id`。
  - `sd_card_shutdown()`：在锁下置 `dev->retired = true`（不调用 `block_device_unregister_boot()`），`CMD13` 确认静止后关闭中断使能。
- **构建与测试接入**：
  - 在 `kernel/Makefile` 的 `NEUTRAL_KERNEL_C_SOURCES` 加入 `driver/sdhci.c` 与 `driver/sd_card.c`。
  - 新增 `hosttests/cases/test_sdhci.c` 与 `hosttests/cases/test_sd_card.c`，在 `hosttests/mk/drivers.mk` 注册 `sdhci_production.o`、`sd_card_production.o`、`LINK_GROUP_sdhci`、`LINK_GROUP_sd-card`；在 `config/test-scenarios.json` 注册 `driver.storage.sdhci` 与 `driver.storage.sd_card`，运行 `TMPDIR=/tmp make regen-test-catalog`。
- **Commit 3 门控验证**：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios \
      test-host-case HOST_TEST_BINARIES="test_sdhci test_sd_card"
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
  ```

### Task 1.4：抽离共享 Q8B 平台资源辅助（Commit 4）
- **新增 `kernel/include/arch/aarch64/q8b_platform_res.h` 与 `kernel/arch/aarch64/driver/q8b_platform_res.c`**：
  - 从 `kernel/arch/aarch64/driver/q8b_xhci_resources.c` 迁出 `q8b_precheck_and_map_window()`（外部链接）、`struct q8b_smmu_io`、`Q8B_SMMU_*` 寄存器常量与 `q8b_smmu_validate_stream()`：
    ```c
    int q8b_smmu_validate_stream(const struct q8b_smmu_io *io,
                                 uint64_t smmu_size,
                                 uint16_t max_readable_smrg,
                                 uint16_t sid,
                                 uint16_t sid_mask);
    ```
  - 完整保留 `q8b_xhci_resources.c:155-226` 的双直通分支：`S2CR.TYPE == BYPASS (1)` **以及** `S2CR.TYPE == TRANS (0) && CB.SCTLR.M == 0`。
- **重构 `kernel/arch/aarch64/driver/q8b_xhci_resources.c`**：
  - 改为调用 `q8b_platform_res.h`，不改变既有 USB 启动与 SMMU 行为（**不改动 `q8b_xhci.c`**）。
- **更新 `hosttests/mk/drivers.mk`**：
  - 新增 `$(TEST_BLD)/q8b_platform_res_production.o`，将其加入 `LINK_GROUP_q8b-xhci-resources` 与 `LINK_GROUP_q8b-xhci-attach`，并更新 `q8b_xhci_resources_production.o` 头文件依赖。
- **Commit 4 门控验证**：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
      HOST_TEST_BINARIES="test_q8b_xhci_resources test_q8b_xhci_attach"
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b kernel
  ```

### Task 1.5：Dragon Q8B SDCC2 板级驱动（Phase 1 PIO，Commit 5）
- **新增 `kernel/include/arch/aarch64/q8b_sdhci.h`、`kernel/arch/aarch64/driver/q8b_sdhci_resources.c`、`kernel/arch/aarch64/driver/q8b_sdhci.c`**：
  - `aarch64_q8b_sdhci_prepare()`（纯软件/页表准备，**不在本函数内读任何控制器 MMIO**）：解析 `BOOT_EXT_A64_Q8B_SDHCI`，调用 `q8b_precheck_and_map_window()` 映射 `[0x08800000, 0x08A00000)` 2 MiB 窗口，记录准备态 Profile 与 `boot_source_id = Q8B_SDHCI_BOOT_SOURCE_BASE + profile->profile_id`（`0x101u`）。
  - 在 `kernel/arch/aarch64/boot/main.c` 的早期启动准备阶段（紧邻 `aarch64_q8b_xhci_prepare()`）调用 `aarch64_q8b_sdhci_prepare()`。
  - `q8b_sdhci.c` 实现 `sdhci-msm-v5` 板级驱动：
    - 精确使用 `sdhci_msm_v5_offset`（`CORE_DLL_CONFIG=0x200`、`CORE_VENDOR_SPEC=0x20C`、`CORE_PWRCTL_STATUS=0x240`、`CORE_PWRCTL_MASK=0x244`、`CORE_PWRCTL_CLEAR=0x248`、`CORE_PWRCTL_CTL=0x24C`、`CORE_MCI_VERSION=0x318`）。
    - `probe()` 中先做 `HOST_VERSION` / `CORE_MCI_VERSION` 存活校验（拒全 `0` / 全 `0xFFFFFFFF`），再读取 `HOST_CONTROL2` 快照判定 `takeover_1v8`（并输出 Phase 0 EBS 后诊断日志）。
    - `q8b_sdhci_service_pwrctl()`：无挂起位（`status == 0`）直接返回 0（幂等）；有挂起位时写 `CLEAR = status` → 轮询 `STATUS == 0` → 写组合 `CTL = BUS_SUCCESS | IO_SUCCESS`（按实际请求位组合）。
    - `q8b_sdhci_reset()`：写 `SOFTWARE_RESET` 后在轮询循环内交错调用 `q8b_sdhci_service_pwrctl()`，彻底杜绝 `RESET_ALL` 死锁。
    - `q8b_sdhci_prepare_1v8_takeover()`：保留 `HOST_CONTROL2.1_8V=1` 与 `CORE_VENDOR_SPEC.IO_PAD_PWR_SWITCH=1`，清 `HOST_CONTROL2[2:0]` 为 `SDR12`，清 `CORE_VENDOR_SPEC.HC_SELECT_IN_EN` 并关闭 DLL。
    - 设 `SDHCI_QUIRK_BROKEN_CARD_DETECTION`，Phase 1 固定启用 PIO 模式。
    - 通过 `SUBSYS_PHASE_STORAGE` 阶段注册 `platform_driver`（确保在 `fs_boot_mounts()` 前完成 `mmca` 注册），实现 `.shutdown` 调用 `sd_card_shutdown()`。
- **单测与目录注册**：
  - 新增 `hosttests/cases/test_q8b_sdhci.c`（覆盖 `boot_source_id = 0x101u`、`HOST_VERSION` 存活校验与 `HOST_CONTROL2` 1.8V 快照、`CORE_PWRCTL` 交错复位与幂等无操作、1.8V 接管寄存器序列、MMIO 窗口失败 fail-closed）。
  - 更新 `hosttests/mk/drivers.mk` 与 `config/test-scenarios.json`（`driver.aarch64.q8b_sdhci`），运行 `TMPDIR=/tmp make regen-test-catalog`。
- **Commit 5 门控验证**：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios \
      test-host-case HOST_TEST_BINARIES="test_q8b_sdhci test_sdhci test_sd_card"
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b kernel validate-uefi
  ```

---

## 4. Phase 2：SDHCI v3.0 12 字节 64-bit ADMA2 与 Apps SMMU 门控（Commit 6）

### Task 2.1：ADMA2 描述符构建与缓存一致性（`kernel/driver/sdhci.c`）
- 确认 `HOST_CONTROL2.HOST_VER4_ENABLE == 0`，采用 **12 字节** 64-bit ADMA2 描述符（4 B `attr|len` + 8 B `addr`，支持 16-bit 长度 `0 == 65536` 或单页 4096 B 链式描述）。
- 预分配 16 × 4 KiB 暂存页（总计 64 KiB，与 `SDHCI_MAX_BLOCKS_PER_XFER = 128` 对齐）与 1 × 4 KiB 描述符表页（通过 `host_ops` 分配回调）。
- 传输前（严禁在 `sdhci.c` 中写任何架构内联汇编，全部通过 `<arch/cache.h>` 与 `<arch/barrier.h>` 完成）：
  - 置 `HOST_CONTROL[4:3] = 0b11`（64-bit ADMA2）与 `TRANSFER_MODE.DMA_EN = 1`；
  - 写操作先拷贝至暂存页并调用 `arch_flush_dcache()`；读操作先 `arch_flush_inval_dcache()`；描述符表调用 `arch_flush_dcache()`（其内部已含 `arch_dma_mb()`，必要时辅以 `arch_io_wmb()`）；
  - 写 `ADMA_SYS_ADDR_LO (0x58)` / `ADMA_SYS_ADDR_HI (0x5C)`。
- 传输后：读操作完成 `TRANSFER_COMPLETE` 后调用 `arch_inval_dcache()` 再拷贝回调用方缓冲。
- **自动回退 PIO**：若中断状态出现 `ADMA_ERROR (BIT(25))`，先执行 `RESET_CMD | RESET_DATA` 确认控制器静止（静止前绝不释放 DMA 页），记录告警并置 `host->use_adma2 = false` 自动回退至 PIO 重试当前请求。

### Task 2.2：Apps SMMU 预映射与门控接入（`q8b_sdhci_resources.c` & `q8b_sdhci.c`）
- 在 `aarch64_q8b_sdhci_prepare()` 中，当 `profile->dma_qualified` 为真时，调用 `q8b_precheck_and_map_window()` 预映射 `profile->smmu_base`（`0x15000000`, `0x100000`）并记录 `smmu_mapped` 状态（映射失败不阻断启动，仅降级为 `smmu_mapped = false`）。
- 在 `q8b_sdhci.c` `probe()` 中，仅当 `profile->dma_qualified && smmu_mapped` 且 `q8b_smmu_validate_stream(&smmu_io, profile->smmu_size, profile->smmu_max_smrg, profile->smmu_sid, profile->smmu_sid_mask) == 0` 时，才置 `host->use_adma2 = true`；否则保持 PIO 并打印明确日志。
- 在 `test_sdhci.c` 与 `test_q8b_sdhci.c` 补充 ADMA2 12 B 描述符布局、缓存同步顺序、`ADMA_ERROR` 静止后回退 PIO、SMMU 未映射或校验失败保持 PIO 的单测。

---

## 5. Phase 3：全量构建与静态审计门控

所有提交完成后，依次运行以下全量门控（全部必须通过）：

1. **Libc API 审计**：
   ```bash
   python3 scripts/audit_libc_api.py --audit
   ```
2. **Host 单元测试与场景目录校验**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog check-scenarios \
       test-host HOST_TEST_JOBS=4
   ```
3. **静态边界与架构解耦审计**（含 `qemutests/driver_model_boundary_audit.py`）：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-static
   ```
4. **x86_64 主线回归**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
   ```
5. **AArch64 三平台内核、UEFI 与栈帧/中断审计**：
   ```bash
   for p in qemu-virt rpi5 dragon-q8b; do
       TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p \
           kernel validate-uefi test-aarch64-audit
   done
   ```

---

## 6. TF 卡镜像烧录与真机启动验证

1. **开发机构建并写入 TF 卡镜像**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=dragon-q8b aarch64-uefi
   ```
   确认镜像内分区 1（FAT32 ESP）包含 `/EFI/BOOT/BOOTAA64.EFI`、`/kernel.elf`、`/config.txt`，分区 2（ext2）包含根文件系统；将镜像写入 TF 卡。
2. **UEFI 选择 TF 卡启动**：
   - 插入 TF 卡后开机，在 Dragon Q8B UEFI Boot Manager 选择 TF 卡启动项（或将其设为默认启动项）。
   - 验证串口依次输出 `UEFI-Q8B: qualified SDHCI boot profile=1`、`[q8b-sdhci]` 探测与 `mmca` 注册、`mmca1`（`/boot`）与 `mmca2`（`/`）挂载成功；确认 `lsblk`、有线网卡、`ospkg` 热更新以及 `sync` + `reboot`/`poweroff` 后数据持久化均正常。
