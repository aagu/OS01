# 双架构早期低地址映射收口与空指针/推测访问防护设计规范

> 日期：2026-12-31  
> 范围：`aarch64`（M0/M1/AP 过渡期页表与 `TTBR0_EL1` 生命周期）与 `x86_64`（`kernel_map[0]` 低地址恒等映射生命周期与内核空指针防护）  
> 目标：根治 Orange Pi 6 Plus（CIX P1 / Sky1）暴露的 `[0, 0x200000)` 早期映射隐患，并将双架构低地址映射契约收敛为与主流内核一致的安全模型。

## 1. 问题陈述与背景

### 1.1 AArch64 侧隐患（已触发真机故障）
1. **M0 早期页表盲铺与 `PA [0, 0x200000)` 暴露**：
   `kernel/arch/aarch64/boot/early_mmu.c` 的 `aarch64_build_boot_page_tables()` 将 `[0, AARCH64_BOOT_MAP_END)`（`opi6plus` 上为 `0`–`3 GiB`）中除 `[device_base, device_end)` 外的全部 2 MiB 块默认映射为 `Normal WBWA | Inner Shareable`，且 `TTBR0_EL1` 与 `TTBR1_EL1` 共用同一份 `boot_page_tables`。
   - 在 Sky1 上，DRAM 从 `0x80000000` 开始，`PA [0, 0x10000)` 为非 RAM 空洞/安全区，`PA [0x10000, 0x810000)` 为 UEFI Runtime MMIO（`EFI_MEMORY_UC | EFI_MEMORY_RUNTIME`）。
   - `VA 0`（NULL 指针）映射为有效 Normal 内存后，Cortex-A720 经过 `boot_ext_next()` 等 NULL 终止循环时的推测读取会穿透 MMU 打向 `PA 0`，导致随后的 `PSCI_VERSION`（`smc #0`）静默卡死。
   - 当前 `b312e77` 仅通过 `#if AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_OPI6PLUS` 将 `tables[2][0]` 清零，尚未收敛为通用 AArch64 契约。
2. **`TTBR0_EL1` 撤销过晚**：
   M1 阶段 `arch_boot_direct_map_init()` 虽已构建只映射 $R \cup B \cup D$ 的干净 `runtime_tree`，但仅通过 `aarch64_install_ttbr1()` 替换了 `TTBR1_EL1`；BSP 与 AP 的 `TTBR0_EL1` 一直挂着 M0 `boot_page_tables` 直到 `boot-5` 阶段（`user_task_vm.c` 安装空根表）。
3. **M0 仍存在大片非 RAM/安全区 Normal 映射**：
   除 `tables[2][0]` 外，M0 阶段 `[0x200000, AARCH64_BOOT_MAP_END)` 中仍包含大量外设 MMIO、未实现空洞与固件 `Reserved`（例如 Sky1 的 BL31 `0x80000000–0x824FFFFF`），存在硬件预取或越界推测访问暗雷。
4. **低 VA 物理地址指针残留**：
   - `kernel/core/main.c` 在 `0.5` 阶段调用 `arch_boot_context_virt(bootctx)` 做校验后未保存高半区指针，导致下游 `ktest_config_init_early(bootctx)` 仍解引用低 VA；
   - `kernel/arch/aarch64/memory/boot_mmio.c:51` 与 `kernel/arch/aarch64/driver/virtio_mmio.c:81` 直接把 `boot->memory.entries`（低物理地址）强转为 `mmap_ptr` 解引用，依赖 `TTBR0` 恒等映射。

### 1.2 x86_64 侧隐患（静默空指针解引用）
1. **`kernel_map[0]` 永久残留**：
   `kernel/arch/x86_64/head.S` 中 `__PML4E[0]` 与 `__PML4E[256]` 共用 `__PDPTE`（`0x102003`）与 `__PDE`（`0x103003`），其中 `__PDE[0] = 0x000083` 映射 `PA [0, 0x200000)`。`vmm_init()` 直接沿用 `0x101000` 作为 `kernel_map`，从未清零 `kernel_map[0]`。
2. **`arch_boot_context_virt()` 当前为空操作**：
   `kernel/arch/x86_64/platform/boot.c:68–71` 目前直接 `return bootctx;`（非 KASan 构建下 `head.S` 传入的是低恒等映射地址），必须在清零 `kernel_map[0]` 前将 `bootctx` 提升为高半区地址。
3. **后果与约束**：
   - 因 x86_64 低端存在真实 RAM 且有硬件 MTRR 兜底，不会触发 Sky1 式的推测读卡死；但在内核态使用 `kernel_map`（`init_mm.pgdir`）时，**对 `NULL`（`VA 0x0`）的真实读写不会触发 `#PF`**，而是静默读写物理地址 `0x0`。
   - **关键约束**：绝不能清零共享的 `__PDE[0]`（`0x101000` 页表与内核镜像自身位于 `PA [0x100000, 0x200000)`）；且 AP 启动跳板在 `arch_boot_aps()`（stage 8）期间仍依赖 `kernel_map[0]`。

## 2. 设计目标与非目标

### 目标
1. **双架构统一不变量（Kernel-Mode NULL Guard）**：
   - **AArch64**：开启 MMU 起，`VA [0, 0x200000)` 在所有 AArch64 平台均不可映射；进入 M1 后，BSP 与所有 AP 的 `TTBR0_EL1` 立即切至全零空根表，不再保留低半区恒等映射。
   - **x86_64**：在 stage 8 `arch_boot_aps()` 确认全部 AP 上线并进入高半区运行后，于 stage 8.2 `arch_boot_runtime()` 清零 `kernel_map[0]` 并执行全局 TLB shootdown，使内核态 `VA [0, 512 GiB)`（含 `NULL`）全部触发 `#PF`，同时保持高半区 `kernel_map[256]` 对 `[0x100000, 0x200000)` 内核镜像的映射完整无损。
2. **AArch64 M0 白名单化（消除非 RAM/安全区 Normal 映射）**：
   - 将 M0 早期页表从“全段 `[0, AARCH64_BOOT_MAP_END)` 盲映 Normal”收窄为两阶段白名单映射：初始阶段仅映射内核启动块 `B`、早期设备窗口 `D`（含 console 块）与 handoff/ext/mmap 块；在 `aarch64_early_arena_prepare()` 选定 `early_arena` 物理区间后、进入 `pmm_init()` 之前，再把 `early_arena` 所在 2 MiB 块补映为 Normal，其余非 RAM/空洞/安全保留区始终为 `0`（Invalid）。
3. **高半区 `bootctx` 与低物理指针清理**：
   - 在不破坏 AArch64 `arch_early_init()` 物理地址布局校验的前提下，全链路清理 `bootctx`、`ext.phys`、`memory.entries` 对低 VA 恒等映射的隐式依赖。

### 非目标
- 不修改用户态 `TTBR0_EL1` / `CR3` 的进程地址空间管理逻辑（`user_vm*`、`fork`、`exec`）。
- 不改动 UEFI Loader（`BOOTAA64.EFI` / `BOOTX64.EFI`）的 ABI 版本号或 `boot_context` 线格式。
- 不引入 Linux 式的动态 Early Fixmap 分配器（白名单 2 MiB 块映射即可零动态分配完成）。

## 3. 架构设计方案

### 3.1 通用前置：高半区 `bootctx` 规范化与物理地址指针清理

1. **`kernel/core/main.c`（保持 AArch64 布局校验不回归）**：
   - `0.5 Handoff sanity` 保持先校验 `arch_boot_context_virt(bootctx)`，**不在 `arch_early_init(bootctx)` 之前覆盖 `bootctx`**，因为 `kernel/arch/aarch64/boot/main.c:490–510` 需用原始物理地址 `observed_context = (uint64_t)(uintptr_t)bootctx` 校验 `ctx_end <= AARCH64_BOOT_MAP_END`。
   - 在 `arch_early_init(bootctx)` 返回之后（stage 1 结束、调用 `arch_boot_ext_check_required()` 和 `ktest_config_init_early()` 之前），统一执行：
     ```c
     bootctx = arch_boot_context_virt(bootctx);
     ```
   - `arch_early_init()` 内部调用 `ktest_config_init_early(bootctx)` 时（`kernel/arch/aarch64/boot/main.c:542`）显式传入 `arch_boot_context_virt(bootctx)`，避免低 VA 解引用 `ext.phys`。
2. **`kernel/arch/aarch64/boot/main.c` (`aarch64_hi_bootctx`)**：
   - 传入低地址 `ctx`（`< ARCH_PAGE_OFFSET`）时通过 `Phy_To_Virt((uint64_t)(uintptr_t)ctx)` 拷贝至 `s_hi_bootctx`；
   - 拷贝 `ext.phys` 到 `s_hi_boot_ext` 时同样通过 `Phy_To_Virt(s_hi_bootctx.ext.phys)` 读取，彻底脱离对 `TTBR0` 的依赖。
3. **AArch64 低物理地址 `memory.entries` 清理**：
   - `kernel/arch/aarch64/memory/boot_mmio.c:51`：`out->mmap_ptr = (const void *)Phy_To_Virt(boot->memory.entries);`（若 `boot->memory.entries` 尚未加 `ARCH_PAGE_OFFSET`）；
   - `kernel/arch/aarch64/driver/virtio_mmio.c:81`：`mmap_ptr = (const void *)Phy_To_Virt(ctx->memory.entries);`。
   - 同步核查 `main.c:1132–1146` 等其余 `bootctx->ext.phys` 读取点，确保收到 `s_hi_bootctx` 后均访问高半区 `s_hi_boot_ext`。
4. **`kernel/arch/x86_64/platform/boot.c` (`arch_boot_context_virt`)**：
   - 将当前空实现 `return bootctx;` 改为幂等的高半区提升实现：
     ```c
     const struct boot_context *arch_boot_context_virt(const struct boot_context *bootctx)
     {
         if (!bootctx)
             return NULL;
         if ((uintptr_t)bootctx >= ARCH_PAGE_OFFSET)
             return bootctx;
         return (const struct boot_context *)Phy_To_Virt((uint64_t)(uintptr_t)bootctx);
     }
     ```
   - 与 `OS01_KASAN`（`kasan_boot_entry` 已拷贝到内核高半区镜像，`(uintptr_t)bootctx >= ARCH_PAGE_OFFSET`）完全幂等，不会二次加偏移。

### 3.2 AArch64 分层收口设计

#### A. 通用 M0 `PA [0, 0x200000)` 去映射（硬契约）
- **`kernel/arch/aarch64/boot/early_mmu.c`**：
  - 移除 `#if AARCH64_PLATFORM_ID == AARCH64_PLATFORM_ID_OPI6PLUS`，无条件执行 `tables[2][0] = 0;`。
  - 将 `aarch64_boot_handoff_span_valid()` 下界从 `pa == 0u` 收紧为 `pa < (uint64_t)AARCH64_L2_BLOCK_SIZE`（拒绝落入未映射区 `[0, 0x200000)` 的 handoff/`ext`）。
- **测试与自检同步**：
  - `kernel/arch/aarch64/boot/main.c` 中的 `boot_map_walk_pmd_table()`（L219–251）：在 `PMD_low0` 索引 `0`（`PA 0`）上显式断言描述符为 `0`（Invalid）。
  - `hosttests/cases/test_aarch64_boot_layout.c`：
    - 更新 `tables[2][0]` 断言为 `0`；
    - 将 L387–390、L413、L423、L448 等原使用 `0x10000` / `0x100000` 作为合法 handoff PA 的用例迁移至 `>= 0x200000`（如 `0x200000` / `0x200100`），并新增显式负向用例断言 `pa < 0x200000` 返回 `false`。

#### B. M1 切换时立即撤销 BSP 与 AP 的 `TTBR0_EL1`
- **共享空根表**：
  - 定义 4 KiB 对齐、只读全零静态页 `aarch64_empty_ttbr0_root[512]`，暴露 `uint64_t aarch64_empty_ttbr0_pa(void)`（位于 `kernel/arch/aarch64/memory/boot_direct_map.c` 或独立符号文件）。
- **BSP 路径**（`kernel/arch/aarch64/memory/boot_direct_map.c`）：
  - `aarch64_boot_map_selftest()` 在 `arch_boot_direct_map_init()` 之前已校验完 M0 `boot_page_tables`；
  - 在 `arch_boot_direct_map_init()` 完成 `aarch64_install_ttbr1(tree.root_pa)` 后，立即执行：
    ```c
    aarch64_install_ttbr0(aarch64_empty_ttbr0_pa());
    ```
    内部执行 `dsb ishst; msr ttbr0_el1, x0; isb; tlbi vmalle1is; dsb ish; isb`。
  - **严格禁止修改或清零 `boot_page_tables` 内容**：后续 `psci CPU_ON` 拉起的 AP 仍需使用 `boot_page_tables` 完成开 MMU → 跳高半区跳板。
- **AP 路径**（`kernel/arch/aarch64/boot/secondary_entry.S`）：
  - AP 在 `secondary_entry.S:115–129` 使用 `boot_page_tables` 开 MMU、将 `TTBR1_EL1` 切到 `x22`（`runtime_ttbr1_pa`）并跳入高半区（`br x...`）与切至高半区栈后，立即将本核 `TTBR0_EL1` 切换为 `aarch64_empty_ttbr0_pa()`，并执行本地 `tlbi vmalle1; dsb nsh; isb`。
- **与 `boot-5`（`user_task_vm.c`）衔接**：
  - `aarch64_user_runtime_init()` 直接复用 `aarch64_empty_ttbr0_pa()` 初始化 `g_kernel_root_pa` 与 `percpu_data[cpu].user_live_ttbr0`，保证 `page_table.c` 的 `is_active_root()` 与 `user_task_vm.c` 状态完全一致。

#### C. M0 两阶段白名单化（彻底消除非 RAM / 安全区 Normal 映射）
- **阶段 1（`head.S` 开 MMU 前，`aarch64_build_boot_page_tables()`）**：
  - `tables[2..]` 默认全部为 `0`（Invalid）；
  - 仅按白名单映射以下 2 MiB 块：
    1. 内核启动块 `B = [boot_base, boot_base + AARCH64_BOOT_BLOCK_SIZE)`：`Normal WBWA | IS | UXN`（`PXN=0`）；
    2. 早期设备窗口 `D = [device_base, device_end)` 及 `aarch64_build_boot_window()` 追加的 console 块：`Device-nGnRnE | PXN | UXN`；
    3. `boot_context`、`ext` 与 `memory.entries`（UEFI `memmap` 数组）各自覆盖的 2 MiB 块（要求 `>= 0x200000` 且不与 `D` 冲突）：`Normal WBWA | IS | PXN | UXN`。
- **阶段 2（`aarch64_early_arena_prepare()` 选定 arena 后、`pmm_init()` 之前）**：
  - 由于 `early_arena`（存放 PMM `bits_map`/`pages_struct`/`zones_struct`、slab 元数据与 M1 页表池 `[table_base_pa, table_end_pa)`）是在 `aarch64_ram_init()` 解析完真实 RAM 区间后才由 `aarch64_early_arena_plan()` 在 `[AARCH64_BOOT_BLOCK_END, AARCH64_BOOT_MAP_END)` 内动态选定的，因此在 `aarch64_early_arena_prepare()` 成功后、调用 `pmm_init()` 之前，新增辅助函数 `aarch64_early_mmu_map_arena(base_pa, end_pa)`：
    - 仅将 `[base_pa, end_pa)` 对应的 2 MiB 块写入 M0 `boot_page_tables`（属性 `Normal WBWA | IS | PXN | UXN`），执行 `dsb ishst; isb`；
    - 随后 `pmm_init()` 与 `arch_boot_direct_map_init()` 即可通过 M0 高半区别名安全读写 `early_arena`，而 Sky1 的 `PA [0, 0x80000000)`、BL31 保留区 `0x80000000–0x824FFFFF` 及其他非 RAM 空洞在 M0 全程始终为 Invalid。
- 同步更新 `boot_map_walk_pmd_table()` 与 `test_aarch64_boot_layout.c` 以匹配白名单预期集合（$B \cup D \cup \{\text{handoff/ext/mmap}\} \cup \text{arena}$）。

### 3.3 x86_64 低地址恒等映射撤销与空指针防护设计

- **精确撤销时机**：
  置于 **stage 8.2 `arch_boot_runtime()`**（`kernel/arch/x86_64/smp/boot.c:212`）中——此时 stage 8 `arch_boot_aps()`（`kernel/arch/x86_64/smp/smp.c:320`）已确认全部 AP 上线、切至独立 GDT/TSS/高半区栈并发布 `ipi_ready`，不再需要低地址 `TRAMPOLINE_BASE` 恒等映射，且早于 stage 8.5 selftest 与 stage 9 用户态 `init`。
- **撤销动作（新增 `int x86_vmm_unmap_low_identity(void)` 于 `kernel/arch/x86_64/memory/vmm.c`）**：
  1. 校验 `kernel_map != NULL` 且当前 BSP 处于高半区（`RSP >= ARCH_PAGE_OFFSET`）；
  2. 仅原子清零顶层 `kernel_map[0] = 0`（**严禁修改 `__PDPTE` 或 `__PDE[0]`**，确保 `kernel_map[256]` 映射的高半区内核 `[0x100000, 0x200000)` 与 `0x101000` 页表完好无损）；
  3. 调用 `tlb_shootdown()`（BSP 本地重刷 `CR3` + 向所有在线 AP 发送 TLB shootdown IPI）。
- **兼容性核查**：
  - `fork.c:329`、`exec.c:348,657` 仅拷贝 `&kernel_pgd[256]`（高半区），不依赖 `kernel_map[0]`；
  - `acpi_rsdp` 已在 stage 3 `platform/boot.c:154` 缓存；
  - `exit.c` 与空闲线程切回 `init_mm.pgdir`（即 `kernel_map`）后，任何内核态空指针读写立即触发 `#PF`。

## 4. 风险与边界核查

| 风险点 | 影响架构 | 缓解措施 |
|---|---|---|
| 在 `arch_early_init()` 前覆盖 `bootctx` 破坏低 PA 布局校验 | AArch64 | 保持 `arch_early_init(bootctx)` 接收原始 PA，仅在其返回后写回 `bootctx = arch_boot_context_virt(bootctx)` |
| 撤销 `TTBR0_EL1` 后 `boot_mmio.c`/`virtio_mmio.c` 解引用低 PA `memory.entries` | AArch64 | 在 M1 撤销 `TTBR0_EL1` 的同一里程碑内先改用 `Phy_To_Virt()`，并用 QEMU 4-platform 回归验证 |
| M0 白名单漏映 `early_arena` 导致 `pmm_init()` Data Abort | AArch64 | 采用两阶段 M0 白名单：在 `aarch64_early_arena_prepare()` 后补映 arena 2 MiB 块，并在宿主/QEMU 测试验证 |
| 过早清零 `kernel_map[0]` 导致 AP 启动三重故障 | x86_64 | 严格置于 stage 8.2 `arch_boot_runtime()`（`arch_boot_aps()` 之后），并用多核 QEMU `SMP=2/4` 验证 |
| 误清 `__PDE[0]` 导致内核镜像被取消映射 | x86_64 | 仅清零顶层 `kernel_map[0]`，宿主单测显式断言 `kernel_map[256]` 下 `[0x100000, 0x200000)` 保持有效 |

## 5. 验收标准

1. **宿主单测**：
   - `test_aarch64_boot_layout`：验证全平台 `tables[2][0] == 0`、`pa < 0x200000` 被拒、以及 M0 两阶段白名单精确覆盖。
   - 新增 `x86_64` 宿主单测：验证 `x86_vmm_unmap_low_identity()` 清零 `kernel_map[0]` 后高半区 `kernel_map[256]` 映射完好，且 `arch_boot_context_virt()` 幂等提升低地址。
2. **双架构 QEMU E2E**：
   - `x86_64`：`make test-qemu SUITE=phase-0`（含多核 SMP）通过，验证 `arch_boot_runtime()` 后 `kernel_map[0] == 0`，且内核态解引用 `NULL` 触发预期 `#PF`。
   - `aarch64`：`make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract` 与多核 SMP 验收通过，验证 BSP 与 AP 在 M1 后 `TTBR0_EL1 == aarch64_empty_ttbr0_pa()`，且内核解引用 `NULL` 触发预期 EL1 Translation Fault。
3. **Orange Pi 6 Plus（Sky1）实机验收**：
   - 移除 `OPI6PLUS` 条件编译特判后的干净镜像通过 12 核 SMP、`spinlock`、`runtime`、USB 引导与 BusyBox `ash` `#` 冷/热启动验收。
