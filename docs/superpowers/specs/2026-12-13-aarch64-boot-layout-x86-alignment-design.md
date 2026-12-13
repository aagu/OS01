# AArch64 启动内存布局与 UEFI Trampoline 机制对齐 x86_64 设计规范

- **日期**：2026-12-13
- **基线提交**：`cbdbb45`（`master`）
- **状态**：Approved（经 2 轮独立评审通过）
- **影响范围**：`shared/include/arch/aarch64/`、`boot/uefi/arch/aarch64/`、`kernel/arch/aarch64/`、`mk/profiles/aarch64-clang.mk`、`hosttests/`、`qemutests/`

---

## 1. 背景与问题陈述

在基线 `cbdbb45` 上，使用 Clang 14.0.6（`lld 14`）以默认 Release 优化级别 `-O2` 构建 `PROFILE=aarch64-clang` 产品内核（`ARCH_ENABLE_LWIP=1`）时，Stage 2（注入 `kallsyms.o` 后）在链接阶段失败：

```text
ld.lld: error: kernel overlaps UEFI trampoline
```

根因是四层因素叠加：

1. **硬编码的 2 MiB 启动块与 1,532 KiB LMA 预算**：`shared/include/arch/aarch64/boot_layout.h` 将 `AARCH64_BOOT_BLOCK_SIZE` 固定为 `0x200000`（2 MiB），入口位于 `base + 0x80000`（偏移 512 KiB），UEFI handoff trampoline 固定占据末尾 1 页 `base + 0x1ff000`（`AARCH64_TRAMPOLINE_BASE`）。内核全部 LMA（含 `NOLOAD` `.bss`）可用空间仅 `0x17f000`（1,532 KiB）。
2. **`-O2` 代码膨胀**：Clang 14 `-O2` 下 `.text` 达 `0xd82fc`（864.75 KiB），比 `-Os` 多约 82 KiB。
3. **Stage 2 `kallsyms.o` 与 `.data.init_task` 32 KiB 对齐悬崖**：`kallsyms.o` 向 `.rodata` 注入 `0x193bf`（100.94 KiB），将 `_rodata_end` 推至 `0x401919b0`，触发 `kernel/arch/aarch64/linker.ld` 的 `. = ALIGN(32768)`，向上舍入至 `0x40198000`（额外产生 `0x6650` / 25.58 KiB 空洞）。
4. **静态 `.bss` 叠加**：`.data.init_task` + `.data` + `.bss`（`0x5df88` / 375.88 KiB）将 `_kernel_lma_end` 推至 `0x40200f88`，超出 `0x401ff000` 共 `0x1f88`（7.88 KiB）。

相比之下，`x86_64` 架构不会遇到该问题，因为其满足三条结构性原则：
- **原则 A**：trampoline / handoff 绝不挡在内核镜像上方（x86_64 位于 `0x8000` / `0x60000`，均在 `0x100000` 下方）。
- **原则 B**：UEFI loader 按实际镜像体积动态分配内核页。
- **原则 C**：早期页表映射覆盖足够宽裕的连续物理窗口（x86_64 为 16 × 2 MiB = 32 MiB），内核可随驱动与子系统自然增长。

本设计的目标是在保留 AArch64 可重定位物理启动块 `AARCH64_BOOT_BLOCK_BASE`（兼容 `qemu-virt`、`rpi5`、`dragon-q8b`）的前提下，将 AArch64 启动内存模型与 UEFI trampoline 机制对齐到上述三条原则，彻底消除 1.5 MiB 内核天花板，使 `PROFILE=aarch64-clang` 在 `-O2` 下拥有 >10 倍的体积余量。

---

## 2. 非目标（Non-Goals）

- 不修改 `x86_64` 的加载地址、handoff 布局或 `kernel/arch/x86_64/linker.ld`。
- 不引入内核 `-Os` 降级或 `--gc-sections` 绕过（保持 Release 默认 `-O2` 语义）。
- 不暴露 `AARCH64_BOOT_BLOCK_SIZE` 为用户可配置的 Make 变量（避免引入额外的子 Make 透传与组合爆炸；生产构建统一固定 16 MiB，仅在头文件保留 `#ifndef` 供宿主测试 `-D` 覆写）。
- 不改变 `AARCH64_KERNEL_ENTRY = AARCH64_BOOT_BLOCK_BASE + 0x80000` 入口偏移与 `boot_context` ABI 版本（v6 TLV 布局不变）。
- 不改变 `AARCH64_BOOT_BLOCK_BASE` 的默认值（`qemu-virt`/`rpi5` 为 `0x40000000`，`dragon-q8b` 为 `0xA0000000`）。
- 不修改 `.data.init_task` 的 32 KiB 对齐契约（`STACK_SIZE = 32768`）。

---

## 3. 核心架构设计

### 3.1 解耦 L2 页表粒度与启动块大小（`shared/include/arch/aarch64/boot_layout.h`）

当前代码在 `early_mmu.c` 等处把 `AARCH64_BOOT_BLOCK_SIZE` 当作 AArch64 4 KiB 粒度 L2 块描述符的 2 MiB 步长使用。两者语义不同，必须拆分：

- 新增 `AARCH64_L2_BLOCK_SIZE`：固定为 `0x200000`（2 MiB，AArch64 架构级 L2 块大小，不可覆盖）。
- 扩容 `AARCH64_BOOT_BLOCK_SIZE`：默认值从 `0x200000`（2 MiB）扩大为 **`0x1000000`（16 MiB = 8 个 L2 块）**，仅保留 `#ifndef AARCH64_BOOT_BLOCK_SIZE` 供宿主测试 `-D` 覆写（不作为 Make 构建变量对外暴露）。
  - 约束：`AARCH64_BOOT_BLOCK_SIZE` 必须为 `AARCH64_L2_BLOCK_SIZE`（2 MiB）的正整数倍，且 `AARCH64_KERNEL_ENTRY < AARCH64_BOOT_BLOCK_END`（在 `boot/uefi/arch/aarch64/loader.h` 中用 `_Static_assert` 锁定）。
  - 启动块区间 `B = [AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)`，其中 `AARCH64_BOOT_BLOCK_END = AARCH64_BOOT_BLOCK_BASE + AARCH64_BOOT_BLOCK_SIZE`。
  - 默认 `AARCH64_KERNEL_ENTRY = AARCH64_BOOT_BLOCK_BASE + 0x80000` 不变，内核可用 LMA 上限由 `0x17f000`（1,532 KiB）提升至 **`0xf80000`（15,872 KiB = 15.5 MiB）**。
- **移除 `AARCH64_TRAMPOLINE_BASE` 固定宏**：trampoline 不再绑定在 `B` 末尾，彻底消除与内核上界的耦合（详见 §3.2）。

**各目标平台 M0 空间与早期 arena 余量核验**：

| 平台 | `AARCH64_BOOT_BLOCK_BASE` | `B` 区间（16 MiB） | `AARCH64_BOOT_MAP_END` | `B.end` 后剩余 M0 空间 | 20 MiB arena 要求 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `qemu-virt` | `0x40000000` | `[0x40000000, 0x41000000)` | `0x80000000` | 1,008 MiB | 满足（`>> 20 MiB`） |
| `rpi5` | `0x40000000` | `[0x40000000, 0x41000000)` | `0x80000000` | 1,008 MiB | 满足 |
| `dragon-q8b` | `0xA0000000` | `[0xA0000000, 0xA1000000)` | `0xC0000000` | 496 MiB | 满足（`>> 20 MiB`） |
| 静态重定位测试 (`B=0`) | `0x00000000` | `[0x00000000, 0x01000000)` | `0x80000000` | 与 `D=[0x08000000,0x0a000000)` 不交 | 满足 |
| 重定位测试 (`0x02000000`) | `0x02000000` | `[0x02000000, 0x03000000)` | `0x80000000` | 距 `D` 仍有 80 MiB | 满足 |

### 3.2 UEFI Trampoline 动态分配（对齐 `boot_context`/FDT/ACPI/mmap 模式）

此前 `boot_context`、FDT、ACPI、UEFI 内存图已全部从固定 `AARCH64_HANDOFF_BASE` 迁移为通过 `alloc_handoff_pages()` 动态申请。trampoline 是最后一个残留在 `B` 尾部的固定物理页，且**内核本身完全不读取 `AARCH64_TRAMPOLINE_BASE`**——`handoff.S` 的 `aarch64_enter_kernel(entry=x0, context_phys=x1, trampoline_phys=x2)` 与 `cache_handoff.h` 的 `regions.trampoline_base` 均已接收运行期物理地址。

具体改动（`boot/uefi/arch/aarch64/boot.c`、`loader.h`、`elf.c`）：

1. **泛化 handoff 页分配器（使用 `posix-uefi` 原生类型）**：
   - 将 `alloc_handoff_pages(uintn_t pages, efi_physical_address_t *addr_out)` 重构为：
     ```c
     static EFI_STATUS alloc_handoff_pages_typed(uintn_t pages,
                                                 efi_memory_type_t mem_type,
                                                 efi_physical_address_t *addr_out);
     ```
     （注意：`posix-uefi` 的 `uefi/uefi.h` 定义的原生枚举类型为 `efi_memory_type_t`，绝不可使用未定义的 `EFI_MEMORY_TYPE`。）
   - 保留 `alloc_handoff_pages(pages, addr_out)` 作为转发至 `EfiLoaderData` 的便捷包装。
   - **分配回退与 `B = 0` 边界契约**：保留既有的两步尝试策略——第一步以 `AllocateMaxAddress` 在 `AARCH64_BOOT_MAP_END - 1` 下分配，要求非零且与 `B = [AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)` 不相交；若落入 `B` 或为 `0`，先释放该块，仅在 `AARCH64_BOOT_BLOCK_BASE >= bytes + AARCH64_PAGE_SIZE` 时才回退到 `AARCH64_BOOT_BLOCK_BASE - 1` 进行第二次 `AllocateMaxAddress`（在 `B = 0` 时该守卫直接阻止 `B - 1` 无符号下溢并 fail-closed 返回 `EFI_OUT_OF_RESOURCES`）。两次尝试均失败时调用方走 `arch_release()` 幂等清理。
2. **动态申请 1 页 `EfiLoaderCode` 作为 trampoline**：
   - 将静态状态 `static int aarch64_trampoline_reserved;` 替换为 `static efi_physical_address_t aarch64_trampoline_phys;`（`0` 表示未分配）。
   - `arch_init_handoff()` 调用 `alloc_handoff_pages_typed(1, EfiLoaderCode, &aarch64_trampoline_phys)`，在 `(0, AARCH64_BOOT_MAP_END)` 内避开 `B` 申请 1 页可执行代码页。
   - **安全与硬件前提**：
     - UEFI 固件对 `EfiLoaderCode` 页保持恒等映射（identity-mapped）且可执行，保证 `ExitBootServices()` 后 `br x2` 跳转及 `msr sctlr_el1` 关闭 MMU 瞬间的取指无缝衔接。
     - `prepare_trampoline()` 必须先校验 `aarch64_trampoline_phys != 0`（fail-closed 返回 `EFI_UNSUPPORTED`），再将 `aarch64_handoff_stub_start..end` 拷贝至 `aarch64_trampoline_phys`，校验 `memcmp` 并执行 `synchronize_code_range()`。
     - `arch_build_memory()`（`boot/uefi/arch/aarch64/boot.c:1524`）必须先校验 `aarch64_trampoline_phys != 0`，再校验 `range_overlaps_mmio((uint64_t)aarch64_trampoline_phys, (uint64_t)AARCH64_PAGE_SIZE, ctx)`；失败返回 `EFI_SECURITY_VIOLATION`。
     - `arch_release()` 在 `aarch64_trampoline_phys != 0` 时释放该页并将 `aarch64_trampoline_phys` 清零（保持幂等性）。
     - `arch_enter_kernel()` 将 `(uint64_t)aarch64_trampoline_phys` 传入 `flush_handoff_caches()` 与 `aarch64_enter_kernel(entry, context_phys, (uint64_t)aarch64_trampoline_phys)`。
     - **PMM 内存语义**：跳转进入内核 `_start` 后，该页不再执行。因 `kernel/arch/aarch64/memory/ram_core.c:262`（`walk_type7_descriptors()`）仅收集 `AARCH64_EFI_CONVENTIONAL_MEMORY`（type 7），`EfiLoaderCode`（type 1）不会被 PMM 纳入可用 RAM 池——与 `boot_context`/FDT/ACPI/mmap 的 `EfiLoaderData`（type 2）保持完全一致的安全隔离语义（仅占 4 KiB，不会产生 UAF 或覆盖风险）。
3. **更新编译期不变量断言**：
   - 删除 `boot/uefi/arch/aarch64/loader.h` 中的 `_Static_assert(AARCH64_TRAMPOLINE_BASE == ...)`，替换为：
     ```c
     _Static_assert(AARCH64_BOOT_BLOCK_SIZE > 0 &&
                    (AARCH64_BOOT_BLOCK_SIZE % AARCH64_L2_BLOCK_SIZE) == 0,
                    "AARCH64_BOOT_BLOCK_SIZE must be a positive multiple of 2 MiB");
     _Static_assert(AARCH64_KERNEL_ENTRY >= AARCH64_BOOT_BLOCK_BASE &&
                    AARCH64_KERNEL_ENTRY < AARCH64_BOOT_BLOCK_END,
                    "AARCH64_KERNEL_ENTRY must lie within the boot block");
     ```

### 3.3 ELF 加载范围校验与 Post-EBS 零分配精准 D-Cache 清理

1. **`boot/uefi/arch/aarch64/elf.c`**：
   - `aarch64_page_interval()` 的合法上界从 `AARCH64_TRAMPOLINE_BASE` 改为 `AARCH64_BOOT_BLOCK_END`，即所有非空 `PT_LOAD` 段的字节区间与向上页对齐后的分配区间均须落在 `[AARCH64_KERNEL_ENTRY, AARCH64_BOOT_BLOCK_END)` 内。
   - 保持 `arch_load_kernel()` 既有的按 `PT_LOAD` 合并区间（coalesced page intervals，按 `p_memsz` 覆盖 `.bss`）调用 `AllocateAddress` 的事务语义不变。
2. **Post-EBS 零分配精准 D-Cache Clean（`boot/uefi/arch/aarch64/cache_handoff.h` 与 `boot.c`）**：
   - **关键约束 1（不盲扫未分配页）**：当 `AARCH64_BOOT_BLOCK_SIZE` 扩大至 16 MiB 后，`flush_handoff_caches()` **绝不能**继续盲扫整个 16 MiB `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)`——未通过 `AllocateAddress` 分配的区间（如 `[B.base, B.base + 0x80000)` 和 `[kernel_end, B.end)`）可能未映射或属于固件保留区，且盲扫 16 MiB 会带来约 10 倍无谓的 `dc civac` 开销。
   - **关键约束 2（Post-EBS 严禁 `malloc` 与栈 VLA）**：`arch_enter_kernel()` 在 `BS->ExitBootServices()` **之后**才调用 `flush_handoff_caches()`（`boot/uefi/main.c:551-557`），此时 Boot Services 与基于 `AllocatePool` 的 `malloc()` 已失效，且 UEFI 栈空间受限不能使用栈上 VLA。
   - **落地结构**：
     - 在 `boot/uefi/arch/aarch64/cache_handoff.h` 中定义：
       ```c
       struct aarch64_cache_span {
           uint64_t base;
           uint64_t size;
       };
       ```
       在 `struct aarch64_handoff_cache_regions` 中新增：
       ```c
       const struct aarch64_cache_span *kernel_spans;
       uint32_t kernel_span_count;
       ```
     - `aarch64_flush_handoff_caches()` 行为约定：
       - 若 `r->kernel_span_count > 0u`：当 `r->kernel_spans != NULL` 时逐项对 `r->kernel_spans[i].base`、`r->kernel_spans[i].size` 执行 `aarch64_clean_invalidate_dcache_range()`（若 `r->kernel_spans == NULL` 则安全跳过，绝不空指针解引用）。
       - 若 `r->kernel_span_count == 0u` 且 `r->boot_block_size != 0u`：兼容旧调用方（如既有宿主测试），回退清理 `boot_block_base/boot_block_size`。
       - 若 `r->trampoline_base != 0u && r->page_size != 0u`：清理 trampoline 1 页（新增 `trampoline_base != 0u` 守卫，避免对 PA 0 执行 `dc civac`）。
     - 在 `boot/uefi/arch/aarch64/boot.c` 中（EBS 之前）：
       - 维护与 `kernel_allocations` 并行的静态指针 `static struct aarch64_cache_span *kernel_cache_spans;`（或在 `arch_load_kernel()` 中一次性 `malloc((size_t)ehdr->e_phnum * sizeof(*kernel_cache_spans))`），每当一次 `AllocateAddress` 成功记入 `kernel_allocations[kernel_allocation_count]` 时，同步写入 `kernel_cache_spans[kernel_allocation_count] = { (uint64_t)allocation, component_pages * (uint64_t)AARCH64_PAGE_SIZE }`；在 `release_kernel_allocations()` 中统一 `free` 并清零。
       - `flush_handoff_caches()`（post-EBS）零分配、零 VLA，直接将 `kernel_cache_spans` 只读指针、`kernel_allocation_count` 与 `(uint64_t)aarch64_trampoline_phys` 填入 `regions` 后调用 `aarch64_flush_handoff_caches()`。

### 3.4 内核链接脚本、启动自检与多块 `B` 页表支持

1. **`kernel/arch/aarch64/linker.ld`**：
   - 第 171 行断言更新为：
     ```ld
     ASSERT(_kernel_lma_end <= AARCH64_BOOT_BLOCK_END, "kernel exceeds AArch64 boot block")
     ```
   - 保留 `ASSERT(_start == AARCH64_KERNEL_ENTRY, ...)` 与 `.data.init_task` 的 32 KiB 对齐及大小断言不变。

2. **`kernel/arch/aarch64/boot/early_mmu.c`**：
   - `aarch64_build_boot_page_tables()`：
     - 循环步长从 `pa += AARCH64_BOOT_BLOCK_SIZE` 改为 `pa += AARCH64_L2_BLOCK_SIZE`（2 MiB）。
     - 可执行位判定从单块相等（`pa == boot_base`）改为半开区间判断：
       ```c
       uint64_t pxn = (pa >= boot_base &&
                       pa < boot_base + (uint64_t)AARCH64_BOOT_BLOCK_SIZE)
           ? 0 : AARCH64_PT_DESC_PXN;
       ```
       确保 `B` 内全部 8 个 2 MiB L2 块均映射为 Normal-WB + Inner-Shareable + `UXN=1, PXN=0`（内核可执行），`B` 之外的所有 RAM 仍保持 `PXN=1`。
   - `aarch64_build_boot_window()`：
     - 局部常量 `block` 从 `(uint64_t)AARCH64_BOOT_BLOCK_SIZE` 改为 `(uint64_t)AARCH64_L2_BLOCK_SIZE`。

3. **`kernel/arch/aarch64/boot/main.c`（修复单块 `B` 启动页表自检）**：
   - 当前 `aarch64_boot_map_selftest()`（lines 309–333）与 `boot_map_walk_pmd_table()`（lines 207–246）仅计算单个 `b_table = b >> 30` 和 `b_slot = (b >> 21) & 511`，并在第 237 行写死 `else if (table_index == b_table && i == b_slot)` 才允许 `PXN=0`。
   - 修改方案：移除 `boot_map_walk_pmd_table()` 的 `table_index`/`b_table`/`b_slot` 单块参数，直接根据每个表项的实际物理地址 `pa` 做半开区间判断：
     ```c
     else if (pa >= (uint64_t)AARCH64_BOOT_BLOCK_BASE &&
              pa < (uint64_t)AARCH64_BOOT_BLOCK_END)
         want = BOOT_EXPECTED_KERNEL; /* UXN=1, PXN=0 */
     ```
     既支持 16 MiB 多块 `B`，也天然兼容 `B` 跨越 1 GiB L1 槽边界的场景。

4. **`kernel/arch/aarch64/head.S`**：
   - 第 237 行固件 console 独立 2 MiB 块（`x23`）与 `B` 的冲突检查从单块相等改为半开区间范围检查（保留末尾 `b 3f` 以跳过标签 `5:`）：
     ```asm
     ldr     x0, =AARCH64_BOOT_BLOCK_BASE
     cmp     x23, x0
     b.lo    3f
     ldr     x0, =AARCH64_BOOT_BLOCK_END
     cmp     x23, x0
     b.lo    .Ldev_window_bad
     b       3f
     ```

5. **`kernel/arch/aarch64/memory/runtime_tree.c`**：
   - 构建路径（line 282）已使用循环 `for (pa = RT_B_BASE; pa < RT_B_END; pa += RT_PAGE_2M)` 覆盖多块 `B`。
   - **修复校验迭代器 `rt_exp_iter`（lines 808–875）**：在结构体中新增 `uint64_t b_pa;` 字段：
     - `rt_exp_iter_init()` 初始化 `it->b_pa = RT_B_BASE; it->b_done = (RT_B_BASE >= RT_B_END);`。
     - `rt_exp_iter_advance()` 比较 `it->b_pa < best_pa`，选中 `source == 1` 后执行：
       ```c
       it->b_pa += RT_PAGE_2M;
       if (it->b_pa >= RT_B_END)
           it->b_done = 1;
       ```
   - **已核验无需改逻辑的其他内核消费者**（均已按 `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)` 半开区间工作）：
     - `kernel/arch/aarch64/memory/ram_core.c`（`aarch64_ram_normalize_boot`）
     - `kernel/arch/aarch64/memory/early_arena.c`（`AARCH64_M1_ARENA_LOW = AARCH64_BOOT_BLOCK_END`）
     - `kernel/arch/aarch64/memory/page_table_selftest.c`（`prune_pa_reserved`）
     - `kernel/arch/aarch64/memory/ram.c`、`kernel/arch/aarch64/platform/dtb.c`、`kernel/arch/aarch64/memory/boot_mmio.c`、`kernel/include/arch/aarch64/device_window.h`、`kernel/arch/aarch64/driver/{q8b_platform_res.c,q8b_sdhci_resources.c,virtio_mmio.c}`。

### 3.5 构建系统与过时注释清理

1. **`mk/profiles/aarch64-clang.mk`**：
   - 更新 `AARCH64_BOOT_BLOCK_BASE_CHECK`（lines 53、55）中的启动块大小常量为 `0x1000000`（16 MiB），同时保留 `% 0x200000 != 0` 的 2 MiB 对齐检查：
     - `dragon-q8b`：`n >= 0x80000000`、`n % 0x200000 == 0`、`n + 0x1000000 <= 0xC0000000`、`0xC0000000 - n - 0x1000000 >= 0x01400000`。
     - 默认 / QEMU / RPi5：`n >= 0`、`n % 0x200000 == 0`、`!(n < 0x0a000000 && n + 0x1000000 > 0x08000000)`、`n + 0x1000000 <= 0x80000000`、`0x80000000 - n - 0x1000000 >= 0x01400000`。
   - `mk/components/uefi.mk:105, 155` 已将 `shared/include/arch/aarch64/boot_layout.h` 纳入 UEFI 构建摘要输入，因此修改 `boot_layout.h` 会自动触发 `BOOTAA64.EFI` 增量重编。
2. **同步清理过时注释与废弃常量**：
   - `shared/include/arch/aarch64/boot_layout.h:16`（旧 `[0x40000000, 0x40200000)` 注释）
   - `shared/include/arch/aarch64/handoff_layout.h:8-10`（旧固定 trampoline 页注释）
   - `boot/uefi/arch/aarch64/boot.c:8-9`（旧 `trampoline sits at AARCH64_TRAMPOLINE_BASE` 注释）
   - `boot/uefi/arch/aarch64/handoff.S:5`（旧“由共享布局头派生 trampoline PA”注释，改为“由 UEFI 动态分配传入”）
   - `kernel/Makefile:1070`（旧 UEFI trampoline 注释）
   - `qemutests/aarch64_lma_layout.py:56-57`（旧 `BLOCK_SIZE = 0x200000` 与废弃的 `HANDOFF_OFFSET = 0x1e0000`）。

---

## 4. 受影响测试迁移清单

当默认 `B` 从 `[0x40000000, 0x40200000)` 扩至 `[0x40000000, 0x41000000)` 后，所有在夹具中硬编码 `0x40200000`（或重定位 `0x02200000`）作为 `B.end` / RAM 起点 / arena 起点的测试都必须同步迁移，否则 `early_arena.c` 与 `runtime_tree.c` 会因 RAM 与 `B` 重叠返回 `-EINVAL`：

### 4.1 宿主测试（`hosttests/cases/`）
1. **ELF 与缓存契约**：
   - `test_aarch64_boot_elf.c`：上界从 `base + 0x1ff000` 更新为 `base + 0x1000000`，验证贴近 16 MiB 上界的段通过、越界 1 字节拒绝。
   - `test_aarch64_handoff_cache.c`：新增 `kernel_spans[]` 精准清理测试（多段不连续区间只清理已分配页，不触碰中间空洞）、`kernel_spans == NULL` 防御测试与 `trampoline_base == 0` 守卫测试，保留旧字段回退兼容测试。
2. **多块 `B` 与重定位布局**：
   - `test_aarch64_boot_layout.c`：更新 `FIX_B_END = 0x03000000`、`FIX_ARENA_BASE = 0x03000000`、`prod_b_end = 0x41000000`、夹具 RAM 区间（`r[1]` 起点 `0x03000000`），并断言 M0（`early_mmu.c`）与 M1（`runtime_tree.c`）中 `B` 内全部 8 个 2 MiB 块均映射为 Normal + `UXN=1, PXN=0`，`B` 外全为 `PXN=1`。
3. **早期 arena 与 M1 页表夹具（将旧 `0x40200000` 迁移至 `0x41000000`）**：
   - `test_early_arena.c`
   - `test_early_arena_exhaust.c`
   - `test_arena_2gib_boundary.c`
   - `test_arena_candidate_slab_bytes.c`
   - `test_arena_layout_chain.c`
   - `test_arena_table_base_shift.c`（`T_ARENA_BASE`）
   - `test_page_table_tree.c`（`T_B_END` 及所有 8 块 `B` 计数/断言）
   - `test_page_table_install.c`
   - `test_page_table_cleanup.c`
   - `test_aarch64_pt_root_publish.c`（将 RAM 区间移至 `0x41000000` 及以上）
   - `test_aarch64_arch_vmm_init.c`（`VALID_PA`）
   - `test_aarch64_boot_desc.c`（`slots_pa`）

### 4.2 QEMU 与静态验收脚本（`qemutests/`）
- `qemutests/aarch64_smp_test.py`：
  - `OVERSIZED_FIXTURE`（line 36）：从 `.space 0x170000` 扩至 `.space 0xF80000`（超过 15.5 MiB）以真实触发链接器上界断言；
  - `check_linker_guard()`（line 809）：断言错误消息改为 `"kernel exceeds AArch64 boot block"`；
  - `check_elf()`（lines 462, 474–475, 509）：将硬编码的 `handoff = boot_base + 0x1e0000` 改为 `boot_block_end = boot_base + 0x1000000`。
- `qemutests/aarch64_lma_layout.py`：`BLOCK_SIZE` 更新为 `0x1000000`，移除废弃的 `HANDOFF_OFFSET = 0x1e0000`。
- `qemutests/aarch64_m1_evidence.py`（lines 32, 416, 473, 476）：`_B_END` 更新为 `0x41000000`。
- `qemutests/aarch64_uefi_smp.py`（lines 929, 946, 953）：`lma_layout_evidence_ok()` 的 `B.end` 偏移从 `0x200000` 更新为 `0x1000000`。
- `qemutests/test_aarch64_harness.py`（lines 1840–1863）：同步更新 16 MiB `B` 夹具。

---

## 5. 风险、边界条件与回滚分析

| 风险点 | 影响 | 缓解措施 |
| :--- | :--- | :--- |
| **Post-EBS D-Cache 清理内存访问/栈溢出** | 盲扫 16 MiB 触碰未分配页，或 post-EBS 调 `malloc`/VLA 崩溃 | `arch_load_kernel()`（pre-EBS）预分配 `kernel_cache_spans[]`，`flush_handoff_caches()` 零分配逐段清理 |
| **动态 trampoline 落入 MMIO 或返回 0** | `br x2` 或关闭 MMU 时异常 | `alloc_handoff_pages_typed(1, EfiLoaderCode, ...)` 避开 `B` 且 `!= 0`；`prepare_trampoline()` 与 `arch_build_memory()` 均显式拒绝 `0` 并校验 `range_overlaps_mmio` |
| **RPi5 / Q8B 固件在 `[B.base, B.end)` 内存在保留区** | `ram_core.c` 排除整段 16 MiB，但 `arch_load_kernel()` 仅对实际 `PT_LOAD` 页（当前 ~1.5 MiB）调 `AllocateAddress` | 不预占未使用的后半段 14 MiB，不增加 UEFI `AllocateAddress` 冲突面；PMM 排除整段 `B` 属保守安全策略 |
| **遗漏单块 `B` 假设导致启动自检或 M1 校验失败** | `main.c` / `runtime_tree.c` / `early_mmu.c` / `head.S` | 全仓核验已定位全部 4 处单块逻辑并统一改为 `[B_BASE, B_END)` 半开区间 |
| **配对构建不一致（旧 `BOOTAA64.EFI` + 新 `kernel.elf`）** | 旧 loader 拒绝 >1.5 MiB 内核 | `mk/components/uefi.mk` 已监控 `boot_layout.h` 自动重编；不匹配时 fail-closed 打印 `UEFI-A64: bad ELF` |

---

## 6. 验证与验收标准

1. **Clang 14 `-O2` 默认构建通过（核心验收）**：
   - `make -j4 PROFILE=aarch64-clang kernel`（默认 `-O2`，不加 `-Os`）在 Clang 14.0.6 下编译链接零报错，`llvm-readelf -S` 确认 `_kernel_lma_end < AARCH64_BOOT_BLOCK_END`（`0x41000000`）且余量 >13 MiB。
   - 全三平台内核与 UEFI loader 编译通过：`AARCH64_PLATFORM=qemu-virt`、`rpi5`、`dragon-q8b` 的 `aarch64-uefi-kernel` 与 `BOOTAA64.EFI`。
2. **宿主测试全绿**：
   - `make PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4` 全量通过（含 §4.1 所列全部 15 个 AArch64 启动/arena/页表/缓存宿主测试）。
3. **链接器保护与重定位审计**：
   - `qemutests/aarch64_smp_test.py` 静态/链接器断言测试通过（16 MiB 越界被拒绝，默认 `-O2` 镜像合法）。
   - `qemutests/aarch64_lma_layout.py` 与 `qemutests/test_aarch64_harness.py` 通过。
4. **QEMU AArch64 端到端启动验证**：
   - 使用 `-O2` 构建的 `PROFILE=aarch64-clang` 内核与 `BOOTAA64.EFI` 在 QEMU `virt`（UEFI + SMP）下完整启动至 `aarch64_boot_map_selftest`（验证 8 块 `B` M0 属性）、M1 运行期页表切换与 `aarch64_uefi_smp.py` / `aarch64_systest.py` 通过。
