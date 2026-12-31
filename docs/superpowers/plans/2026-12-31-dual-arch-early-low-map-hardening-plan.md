# 双架构早期低地址映射收口与空指针/推测访问防护实施计划

> 对应设计规范：`docs/superpowers/specs/2026-12-31-dual-arch-early-low-map-hardening-design.md`  
> 日期：2026-12-31  
> 拆分原则：4 个垂直切片里程碑（`LMAP-M1`–`LMAP-M4`），按 `M1 → M2/M3 → M4` 演进，每个里程碑均可独立编译并通过自动化验收。

## 里程碑总览

| 里程碑 | 范围 | 核心交付物 | 独立验收门禁 |
|---|---|---|---|
| **LMAP-M1** | 双架构前置 + AArch64 通用 `[0, 0x200000)` 去映射 | 高半区 `bootctx` 规范化及幂等单测、移除 `OPI6PLUS` 特判、收紧 handoff 下界与自检/单测 | `test-host` + 4 平台 AArch64 构建 + 双架构 QEMU smoke |
| **LMAP-M2** | AArch64 M1 撤销 `TTBR0_EL1` | 修复 `memory.entries`/`ext.phys` 低 PA 指针、新增 `aarch64_install_ttbr0()`、AP `sp` 升至高半区并切空 `TTBR0_EL1`、`clean_to_poc`、`user_task_vm` 复用空根表 | `test-host` + AArch64 QEMU SMP `boot-contract` + NULL fault 检查 |
| **LMAP-M3** | x86_64 Post-SMP 撤销 `kernel_map[0]` | `x86_vmm_unmap_low_identity()`、stage 8.2 挂载、宿主单测与多核 SMP 回归 | `test-host` + x86_64 QEMU `phase-0`（`SMP=2`）+ `kernel_map[0]==0` |
| **LMAP-M4** | AArch64 M0 两阶段白名单 + Sky1 实机验收 | `aarch64_build_boot_page_tables()` 签名演进与白名单映射 + `aarch64_early_mmu_map_arena()` + OPI6P 实机复验 | `test-host` + QEMU AArch64 + Orange Pi 6 Plus 12 核真机验收 |

## Milestone 1（`LMAP-M1`）：高半区 `bootctx` 规范化与 AArch64 通用 `[0, 0x200000)` 去映射

### 改动清单
1. **高半区 `bootctx` 规范化**：
   - `kernel/core/main.c`：保持 `arch_early_init(bootctx)` 接收原始 PA（不破坏 AArch64 `observed_context` 布局校验），在其返回后统一执行 `bootctx = arch_boot_context_virt(bootctx);`。
   - `kernel/arch/aarch64/boot/main.c`：
     - `aarch64_hi_bootctx()`（L701–717）：低地址 `ctx` 与 `ext.phys` 均通过 `Phy_To_Virt()` 读取，不依赖 `TTBR0` 恒等映射；
     - `arch_early_init()` 内调用 `ktest_config_init_early()`（L542）时显式传入 `arch_boot_context_virt(bootctx)`。
   - `kernel/arch/x86_64/platform/boot.c`（L68–71）：将 `arch_boot_context_virt()` 从空操作改为幂等高半区提升（`< ARCH_PAGE_OFFSET` 时返回 `Phy_To_Virt(bootctx)`，否则原样返回，兼容 `OS01_KASAN`）。
2. **AArch64 全平台无条件去映射 `PA [0, 0x200000)`**：
   - `kernel/arch/aarch64/boot/early_mmu.c`：
     - `aarch64_build_boot_page_tables()`（L137–141）：移除 `#if AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_OPI6PLUS`，无条件执行 `tables[2][0] = 0;`；
     - `aarch64_boot_handoff_span_valid()`（L11）：将下界 `pa == 0u` 收紧为 `pa < (uint64_t)AARCH64_L2_BLOCK_SIZE`。
   - `kernel/arch/aarch64/boot/main.c`（`boot_map_walk_pmd_table()`，L219–251）：在 `PMD_low0` 槽位 `0` 显式断言描述符为 `0`（Invalid）。
3. **宿主单测同步**：
   - `hosttests/cases/test_aarch64_boot_layout.c`：
     - 断言 `tables[2][0] == 0` 对所有布局成立；
     - 将 L387–390、L413、L423、L448 以及 `test_handoff_validate_at_pre_mmu_bounds()` 的 **L484、L488、L490、L499、L500** 中原使用 `0x10000` / `0x00100000` / `0x00100100` 的合法用例迁移至 `>= 0x200000`，并补充 `pa < 0x200000` 返回 `false` 的负向用例。
   - 新增 `x86_64` `arch_boot_context_virt()` 宿主单测：覆盖低地址提升、高地址原样返回与 `NULL` 幂等性。

### 验收命令
- `make test-host`
- `make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract`
- `make test-qemu SUITE=phase-0`
- 4 平台 AArch64（`qemu-virt`、`rpi5`、`dragon-q8b`、`opi6plus`）`kernel.elf` 编译通过。

## Milestone 2（`LMAP-M2`）：AArch64 M1 立即撤销 BSP 与 AP 的 `TTBR0_EL1`

### 改动清单
1. **清理 M1 后残余低 PA 解引用**：
   - `kernel/arch/aarch64/memory/boot_mmio.c:51`：`out->mmap_ptr = (const void *)Phy_To_Virt(boot->memory.entries);`（若 `< ARCH_PAGE_OFFSET`）。
   - `kernel/arch/aarch64/driver/virtio_mmio.c:81`：`mmap_ptr = (const void *)Phy_To_Virt(ctx->memory.entries);`（若 `< ARCH_PAGE_OFFSET`）。
   - `kernel/arch/aarch64/boot/main.c:1132–1146`（`arch_boot_ext_check_required()` 与 `arch_boot_disk_profile_id()`）：显式对 `bootctx->ext.phys` 做高半区守护（`< ARCH_PAGE_OFFSET` 时经 `Phy_To_Virt()` 转换，否则直接强转高半区 `s_hi_boot_ext`）。
2. **新增 `aarch64_install_ttbr0()` 与共享只读空根表**：
   - `kernel/arch/aarch64/memory/boot_direct_map_hw.c` & `kernel/include/arch/aarch64/boot_direct_map.h`：新增并声明 `void aarch64_install_ttbr0(uint64_t root_pa)`，执行 `dsb ishst; msr ttbr0_el1, root_pa; isb; tlbi vmalle1; dsb nsh; isb`（与 `aarch64_install_ttbr1()` 保持本地 TLBI 一致）。
   - `kernel/arch/aarch64/memory/boot_direct_map.c`：
     - 定义 4 KiB 对齐只读全零静态页 `aarch64_empty_ttbr0_root[512]`，暴露 `uint64_t aarch64_empty_ttbr0_pa(void)`；
     - 在 `arch_boot_direct_map_init()` 保留原有 `aarch64_pt_root_publish(tree.root_pa)` → `aarch64_install_ttbr1(tree.root_pa)` 顺序不变（满足 `hosttests/cases/test_page_table_install_suite.c:179–271` 源码扫描断言），紧随其后调用 `aarch64_install_ttbr0(aarch64_empty_ttbr0_pa())`；
     - 保持 `boot_page_tables` 内容只读不变，供后续 AP 启动跳板使用。
3. **AP 高半区切栈、`clean_to_poc` 与立即切换 `TTBR0_EL1`**：
   - `kernel/arch/aarch64/smp/smp.c`（`aarch64_smp_publish_boot()`，L202–217）：在发送 `CPU_ON` 前对 `aarch64_empty_ttbr0_root` 执行 `clean_to_poc()`，确保关 cache 启动的 AP 在 MMU 查表时看到已落盘的全零页；并将 `aarch64_empty_ttbr0_pa()` 写入 SMP 启动描述符或通过全局符号读取。
   - `kernel/arch/aarch64/boot/secondary_entry.S`（L88–146）：
     - 在开启 MMU、跳入高半区虚拟地址后、`blr x20` 之前，**先将 `sp` 从低物理地址抬升至高半区 VA**（同 `head.S:310–311`：`movz x0, #0xffff, lsl #48; add sp, sp, x0`）；
     - 紧接着将本核 `TTBR0_EL1` 切换为 `aarch64_empty_ttbr0_pa()`，并执行本地 `tlbi vmalle1; dsb nsh; isb`，再执行 `blr x20` 进入 C 入口。
4. **与 `boot-5`（`user_task_vm.c`）无缝衔接**：
   - `kernel/arch/aarch64/cpu/user_task_vm.c`：初始化 `g_kernel_root_pa` 时直接复用 `aarch64_empty_ttbr0_pa()`，保证 `percpu_data[cpu].user_live_ttbr0` 与硬件 `TTBR0_EL1` 一致。

### 验收命令
- `make test-host`（含 `test_page_table_install_suite` 源码扫描与 `test_smp_boot_*`）
- `make PROFILE=aarch64-clang SMP=4 test-aarch64 MODE=boot-contract`
- 验证日志与断言：M1 完成后 BSP 与全部 AP 的 `TTBR0_EL1 == aarch64_empty_ttbr0_pa()`、`sp >= ARCH_PAGE_OFFSET`；`arch_boot_controllers()` 无 Data Abort；用户态切换与 `fork`/`exec` 回归正常。

## Milestone 3（`LMAP-M3`）：x86_64 Post-SMP 撤销 `kernel_map[0]` 与空指针防护

### 改动清单
1. **实现 `x86_vmm_unmap_low_identity()`**：
   - `kernel/arch/x86_64/memory/vmm.c` & `kernel/include/arch/x86_64/vmm.h`：
     - 校验 `kernel_map != NULL` 且当前 `RSP >= ARCH_PAGE_OFFSET`；
     - 仅原子清零顶层 `kernel_map[0] = 0`（严禁触碰 `__PDPTE` 与 `__PDE[0]`，确保 `kernel_map[256]` 下的 `[0x100000, 0x200000)` 内核镜像完整有效）；
     - 调用 `tlb_shootdown()` 同步刷新 BSP 与全部在线 AP 的 TLB。
2. **挂载到 stage 8.2 `arch_boot_runtime()`**：
   - `kernel/arch/x86_64/smp/boot.c:212`（`arch_boot_runtime()`，位于 stage 8 `arch_boot_aps()` 之后、stage 9 用户态之前）：调用 `x86_vmm_unmap_low_identity()`，失败则 `boot_failure_stop()`，成功则记录 `[vmm] low identity map cleared`。
3. **宿主单测**：
   - 新增/扩展 `x86_64` 宿主测试：模拟 `kernel_map[0] == kernel_map[256]` 共享 `__PDPTE`/`__PDE` 场景，调用 `x86_vmm_unmap_low_identity()` 后断言 `kernel_map[0] == 0` 且 `kernel_map[256]` 路径下 `[0x100000, 0x200000)` 仍保持 Present + RW。

### 验收命令
- `make test-host`
- `make test-qemu SUITE=phase-0`（含多核 `SMP=2` 验收，确认 AP 上线后清零 `kernel_map[0]` 不影响调度、ACPI、PCI、用户态 `fork`/`exec`）。

## Milestone 4（`LMAP-M4`）：AArch64 M0 两阶段白名单化与 Sky1 实机验收

### 改动清单
1. **M0 阶段 1 签名演进与白名单映射（开 MMU 前）**：
   - `kernel/include/arch/aarch64/early_mmu.h` & `kernel/arch/aarch64/boot/early_mmu.c`：
     - 将 `aarch64_build_boot_page_tables()` 演进为 5 参签名（新增 `const struct boot_context *ctx_pa` 第 5 参数，由 `x4` 传入；`ctx_pa == NULL` 时退化为仅映射 `B ∪ D`，便于宿主单测与最小启动场景）；
     - `tables[2..]` 默认全部清零，仅按白名单映射：
       1. 内核启动块 `B = [boot_base, boot_base + AARCH64_BOOT_BLOCK_SIZE)`（`Normal WBWA | IS | UXN`，`PXN=0`）；
       2. 早期设备窗口 `D = [device_base, device_end)`（`Device-nGnRnE | PXN | UXN`）；
       3. 若 `ctx_pa != NULL`，将其本身、`ext.phys`（若 `BOOT_CONTEXT_HAS_EXT`）及 `memory.entries`（UEFI `memmap` 数组）覆盖的 2 MiB 块（均要求 `>= 0x200000` 且不与 `D` 重叠）映射为 `Normal WBWA | IS | PXN | UXN`。
   - `kernel/arch/aarch64/head.S`（L271–283）：调用 `aarch64_build_boot_page_tables` 前将原始 `boot_context` PA（`x19`）装入 `x4` 传入。
2. **M0 阶段 2 `early_arena` 补映（`pmm_init()` 之前）**：
   - `kernel/arch/aarch64/boot/early_mmu.c`：新增 `aarch64_early_mmu_map_arena(uint64_t base_pa, uint64_t end_pa)`，经 `boot_page_tables` 高半区别名仅将 `early_arena` 覆盖的 2 MiB 块写入 `Normal WBWA | IS | PXN | UXN`，并执行 `dsb ishst; tlbi vmalle1is; dsb ish; isb`。
   - `kernel/arch/aarch64/boot/main.c`：在 `aarch64_early_arena_preflight()` 成功后、`pmm_init()` 之前调用 `aarch64_early_mmu_map_arena()`。
3. **自检、宿主单测与路线图更新**：
   - 更新 `kernel/arch/aarch64/boot/main.c`（`boot_map_walk_pmd_table()`）与 `hosttests/cases/test_aarch64_boot_layout.c`（含 L325、L361 调用点适配 5 参签名），断言白名单外所有槽位（含 Sky1 `0x00000000–0x824FFFFF` 空洞/MMIO/BL31 区间）均为 `0`；
   - 更新 `docs/roadmap.md`，关闭「Orange Pi 6 Plus（Sky1）低地址与高半区同时取消 `[0, 0x200000)` 映射根因深挖」跟踪项并链接本规范与实机报告。

### 验收命令与实机门禁
- `make test-host`
- 4 平台 AArch64 构建 + `make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract`
- **Orange Pi 6 Plus（CIX P1 / Sky1）实机冷启动与重启**：验证 12/12 核 SMP、`spinlock`（12288）、`runtime` 检查点、USB 引导与 BusyBox `ash` `#` 提示符全部通过。

## 交付与 Git 规范
- 每个里程碑按逻辑独立提交，作者统一设为 `aagu <aaguisme@gmail.com>`；
- 若需离线合入，导出 `git format-patch` 补丁包并附带 `git am` 合入步骤。
