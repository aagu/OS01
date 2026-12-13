# AArch64 启动内存布局与 UEFI Trampoline 对齐 x86_64 实施计划

> **依据规范**：`docs/superpowers/specs/2026-12-13-aarch64-boot-layout-x86-alignment-design.md`（Approved，基线 `cbdbb45`）
> **状态**：Approved（经 2 轮独立评审通过）
> **目标**：将 AArch64 启动块 `B` 从单块 2 MiB 扩展至 16 MiB（8 × 2 MiB L2 块），将 UEFI handoff trampoline 迁移为动态 `EfiLoaderCode` 分配，实现 post-EBS 零分配精准 D-Cache 清理，并同步迁移全部受影响内核自检、构建校验、宿主测试与 QEMU 门禁，使 `PROFILE=aarch64-clang` 在 Clang 14 `-O2` 下零错误通过并具备 >13 MiB 余量。

---

## 执行原则与可二分提交划分

1. **严格可二分（Bisectable）**：每个提交节点均保证双架构可编译、零未定义宏引用且 `make PROFILE=x86_64-clang check-test-catalog test-host` 全绿。为避免“先改宏大小、后改内核与测试”造成中间提交编译或测试断裂，先完成 **trampoline 动态化（保持 2 MiB）** 与 **内核多块 `B` 逻辑迁移（在 2 MiB 下等价）**，最后在单一原子提交中将 `AARCH64_BOOT_BLOCK_SIZE` 切换为 `0x1000000` 并同步更新全部 Profile 校验、宿主测试与 QEMU 脚本。
2. **严格遵守 Spec 非目标**：不修改 `x86_64` 布局、不降级内核 `-O2`、不暴露 `AARCH64_BOOT_BLOCK_SIZE` 为 Make 变量、不改动 `boot_context` v6 ABI 或 `.data.init_task` 32 KiB 对齐。
3. **前置环境要求**：构建 UEFI 产物前需确保 `thirdpart/posix-uefi` 子模块已初始化（`mk/components/uefi.mk:119` 强制校验）。
4. **提交序列（4 个逻辑提交，统一作者 `aagu <aaguisme@gmail.com>`）**：
   - **Commit 1**：`docs(aarch64): add approved boot layout x86 alignment spec and implementation plan`（Spec 与本 Plan 文档）
   - **Commit 2（Task 1–2）**：`boot(aarch64): allocate UEFI trampoline dynamically and clean exact kernel spans`（新增 `AARCH64_L2_BLOCK_SIZE 0x200000`，**暂保持 `AARCH64_BOOT_BLOCK_SIZE` 为 `0x200000`**；移除 `AARCH64_TRAMPOLINE_BASE`；同步更新 UEFI loader、`cache_handoff.h`、`linker.ld`、`kernel/Makefile`、`test_aarch64_handoff_cache.c`、`test_aarch64_boot_elf.c`（先对齐 2 MiB）与 `aarch64_smp_test.py:809`）
   - **Commit 3（Task 3–4）**：`kernel(aarch64): support multi-block boot region across M0/M1 page tables and selftests`（迁移 `early_mmu.c`、`main.c`、`head.S`、`runtime_tree.c` 至 `AARCH64_L2_BLOCK_SIZE` 与 `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)` 半开区间；2 MiB 下完全等价，零回归）
   - **Commit 4（Task 5–6）**：`aarch64: expand boot block to 16 MiB and migrate build/test gates`（原子切换 `AARCH64_BOOT_BLOCK_SIZE` 至 `0x1000000`，同步更新 `mk/profiles/aarch64-clang.mk`、全部 15 个 `hosttests/cases/*.c` 与全部 5 个 `qemutests/*.py`）

---

## Task 1：共享常量解耦（阶段一）与 UEFI 精准 D-Cache 清理契约（Commit 2）

**修改文件**：
- `shared/include/arch/aarch64/boot_layout.h`
- `shared/include/arch/aarch64/handoff_layout.h`
- `boot/uefi/arch/aarch64/cache_handoff.h`

**具体步骤**：
1. **`shared/include/arch/aarch64/boot_layout.h`**：
   - 新增固定常量 `#define AARCH64_L2_BLOCK_SIZE 0x200000`（2 MiB，不可覆盖）。
   - **本提交中暂保持 `#define AARCH64_BOOT_BLOCK_SIZE 0x200000`**（外层加上 `#ifndef AARCH64_BOOT_BLOCK_SIZE` 守卫，仅用于宿主测试 `-D` 覆写），确保 Commit 2/3 中内核与全部宿主测试完全可二分；Commit 4 再将其原子切换至 `0x1000000`。
   - 保持 `AARCH64_BOOT_BLOCK_END = (AARCH64_BOOT_BLOCK_BASE + AARCH64_BOOT_BLOCK_SIZE)` 与 `AARCH64_KERNEL_ENTRY = (AARCH64_BOOT_BLOCK_BASE + 0x80000)` 不变。
   - **删除** `#define AARCH64_TRAMPOLINE_BASE (AARCH64_BOOT_BLOCK_END - 0x1000)`（line 71）。
2. **`shared/include/arch/aarch64/handoff_layout.h`**：
   - 更新第 8–10 行注释，说明 trampoline 页已由 UEFI loader 动态分配（不再固定在 `B` 末尾）。
3. **`boot/uefi/arch/aarch64/cache_handoff.h`**：
   - 在 `struct aarch64_handoff_cache_regions` 之前定义：
     ```c
     struct aarch64_cache_span {
         uint64_t base;
         uint64_t size;
     };
     ```
   - 在 `struct aarch64_handoff_cache_regions` 中新增两个字段（保留既有 `boot_block_base`/`boot_block_size` 以向后兼容旧宿主测试用例）：
     ```c
     const struct aarch64_cache_span *kernel_spans;
     uint32_t kernel_span_count;
     ```
   - 更新 `aarch64_flush_handoff_caches()`：
     - 若 `r->kernel_span_count > 0u`：当 `r->kernel_spans != NULL` 时，循环 `i = 0 .. r->kernel_span_count - 1`，对每个 `r->kernel_spans[i].size != 0u` 的区间调用 `aarch64_clean_invalidate_dcache_range(r->kernel_spans[i].base, r->kernel_spans[i].size, line, ops, ctx)`；若 `r->kernel_spans == NULL` 则安全跳过。
     - 否则（`r->kernel_span_count == 0u`）：若 `r->boot_block_size != 0u`，回退调用 `aarch64_clean_invalidate_dcache_range(r->boot_block_base, r->boot_block_size, line, ops, ctx)`。
     - trampoline 清理增加非零守卫：`if (r->trampoline_base != 0u && r->page_size != 0u)` 再调用 `aarch64_clean_invalidate_dcache_range(r->trampoline_base, r->page_size, line, ops, ctx)`。
     - 遵循 `posix-uefi` LLP64 规则（纯 `uint64_t`/`uint32_t`，不使用 `UINT16_C` 或 `uintptr_t` 运算）。

---

## Task 2：UEFI Trampoline 动态分配、链接器上界与同步测试更新（Commit 2）

**修改文件**：
- `boot/uefi/arch/aarch64/loader.h`
- `boot/uefi/arch/aarch64/elf.c`
- `boot/uefi/arch/aarch64/boot.c`
- `boot/uefi/arch/aarch64/handoff.S`
- `kernel/arch/aarch64/linker.ld`
- `kernel/Makefile`（注释清理）
- `hosttests/cases/test_aarch64_handoff_cache.c`
- `hosttests/cases/test_aarch64_boot_elf.c`（先对齐 2 MiB 上界）
- `qemutests/aarch64_smp_test.py`（仅 line 809 错误文案）

**具体步骤**：
1. **`boot/uefi/arch/aarch64/loader.h`**：
   - 更新第 8–9 行注释，去除固定 `AARCH64_TRAMPOLINE_BASE` 描述。
   - 删除 `_Static_assert(AARCH64_TRAMPOLINE_BASE == ...)`（lines 20–22），替换为两条编译期不变量断言：
     ```c
     _Static_assert(AARCH64_BOOT_BLOCK_SIZE > 0 &&
                    (AARCH64_BOOT_BLOCK_SIZE % AARCH64_L2_BLOCK_SIZE) == 0,
                    "AARCH64_BOOT_BLOCK_SIZE must be a positive multiple of 2 MiB");
     _Static_assert(AARCH64_KERNEL_ENTRY >= AARCH64_BOOT_BLOCK_BASE &&
                    AARCH64_KERNEL_ENTRY < AARCH64_BOOT_BLOCK_END,
                    "AARCH64_KERNEL_ENTRY must lie within the boot block");
     ```
2. **`boot/uefi/arch/aarch64/elf.c`**：
   - 更新第 39 行注释与第 51 行边界检查：`if (rounded_end > AARCH64_BOOT_BLOCK_END) return AARCH64_ELF_ERR_RANGE;`。
3. **`boot/uefi/arch/aarch64/boot.c`**：
   - 更新头部注释（lines 8–9）移除固定 `AARCH64_TRAMPOLINE_BASE` 描述。
   - 将 `#include "cache_handoff.h"` 提至文件顶部，以便声明状态变量：
     - 删除 `static int aarch64_trampoline_reserved;`
     - 新增 `static efi_physical_address_t aarch64_trampoline_phys;`
     - 新增 `static struct aarch64_cache_span *kernel_cache_spans;`（与 `kernel_allocations` 同步生命周期）。
   - 重构 `alloc_handoff_pages()`：
     - 新增 `static EFI_STATUS alloc_handoff_pages_typed(uintn_t pages, efi_memory_type_t mem_type, efi_physical_address_t *addr_out)`，使用 `mem_type` 调用 `BS->AllocatePages(AllocateMaxAddress, mem_type, pages, &addr)`，完整保留既有两步尝试逻辑及 `AARCH64_BOOT_BLOCK_BASE >= bytes + AARCH64_PAGE_SIZE` 无下溢守卫。
     - `alloc_handoff_pages(pages, addr_out)` 转发至 `alloc_handoff_pages_typed(pages, EfiLoaderData, addr_out)`。
   - 更新 `arch_init_handoff()`：
     - 将固定 `AllocateAddress` 申请 `AARCH64_TRAMPOLINE_BASE` 替换为 `status = alloc_handoff_pages_typed(1, EfiLoaderCode, &aarch64_trampoline_phys);`，失败跳转 `fail:` 走幂等 `arch_release()`。
   - 更新 `prepare_trampoline()`：
     - 入口校验 `aarch64_trampoline_phys == 0`（fail-closed 返回 `EFI_UNSUPPORTED`），目标指针改为 `(void *)(uintptr_t)aarch64_trampoline_phys`。
   - 更新 `arch_load_kernel()` 与 `release_kernel_allocations()`（pre-EBS 预分配 `kernel_cache_spans`）：
     - 在 `arch_load_kernel()` 分配 `kernel_allocations` 后，紧接着 `kernel_cache_spans = malloc((size_t)ehdr->e_phnum * sizeof(*kernel_cache_spans));`，失败时调用 `release_kernel_allocations()` 并返回 `EFI_OUT_OF_RESOURCES`。
     - 每次 `AllocateAddress` 成功写入 `kernel_allocations[kernel_allocation_count]` 时，同步写入：
       ```c
       kernel_cache_spans[kernel_allocation_count].base = (uint64_t)allocation;
       kernel_cache_spans[kernel_allocation_count].size =
           (uint64_t)component_pages * (uint64_t)AARCH64_PAGE_SIZE;
       ```
     - 在 `release_kernel_allocations()` 中同步 `free(kernel_cache_spans); kernel_cache_spans = NULL;`。
   - 更新 `arch_build_memory()`（line 1537）：
     - 先校验 `aarch64_trampoline_phys == 0`，再校验 `range_overlaps_mmio((uint64_t)aarch64_trampoline_phys, (uint64_t)AARCH64_PAGE_SIZE, ctx)`，失败返回 `EFI_SECURITY_VIOLATION`。
   - 更新 `arch_release()`（lines 1578–1581）：
     - 若 `aarch64_trampoline_phys != 0`，调用 `(void)BS->FreePages(aarch64_trampoline_phys, 1); aarch64_trampoline_phys = 0;`。
   - 更新 `flush_handoff_caches()`（post-EBS，严禁 `malloc` 与 VLA）：
     - `regions` 中填入 `.kernel_spans = kernel_cache_spans`、`.kernel_span_count = (uint32_t)kernel_allocation_count`、`.trampoline_base = (uint64_t)aarch64_trampoline_phys`（`.boot_block_base = 0`、`.boot_block_size = 0`）。
   - 更新 `arch_enter_kernel()`：
     - 调用 `aarch64_enter_kernel(entry, context_phys, (uint64_t)aarch64_trampoline_phys);`。
4. **`boot/uefi/arch/aarch64/handoff.S`**：
   - 更新第 5 行注释，注明 `x2` 来自 UEFI loader 动态分配的 `EfiLoaderCode` trampoline 页。
5. **`kernel/arch/aarch64/linker.ld` 与 `kernel/Makefile`**：
   - `kernel/arch/aarch64/linker.ld:171` 断言改为：
     ```ld
     ASSERT(_kernel_lma_end <= AARCH64_BOOT_BLOCK_END, "kernel exceeds AArch64 boot block")
     ```
   - `kernel/Makefile:1070` 注释去除已废弃的 `"and UEFI trampoline"` 表述。
6. **Commit 2 同步测试迁移**：
   - `hosttests/cases/test_aarch64_handoff_cache.c`：保留既有 `kernel_span_count == 0` 回退测试，新增三项测试：多段不连续 `kernel_spans[]` 精准清理（验证中间空洞零 `dc civac` 调用）、`kernel_span_count > 0 && kernel_spans == NULL` 安全不崩溃、`trampoline_base == 0` 不触发 PA 0 清理。
   - `hosttests/cases/test_aarch64_boot_elf.c`：将 `trampoline = base + UINT64_C(0x1ff000)` 替换为 `boot_block_end = base + UINT64_C(0x200000)`（Commit 4 再切至 `0x1000000`），同步更新贴边与越界断言。
   - `qemutests/aarch64_smp_test.py:809`：`check_linker_guard()` 预期错误信息改为 `"kernel exceeds AArch64 boot block"`。

**Commit 2 单步验证**：
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p validate-uefi
done
```
确认 `test-host` 100% PASS，三平台 `BOOTAA64.EFI` 零 warning（无 LLP64 转换警告与未定义符号）。

---

## Task 3：内核早期 MMU、启动自检与汇编多块 `B` 支持（Commit 3）

**修改文件**：
- `kernel/arch/aarch64/boot/early_mmu.c`
- `kernel/arch/aarch64/boot/main.c`
- `kernel/arch/aarch64/head.S`

**具体步骤**：
1. **`kernel/arch/aarch64/boot/early_mmu.c`**：
   - `aarch64_build_boot_page_tables()`（lines 127–132）：
     - 循环步长 `pa += AARCH64_BOOT_BLOCK_SIZE` 改为 `pa += AARCH64_L2_BLOCK_SIZE`。
     - 可执行位判定 `uint64_t pxn = pa == boot_base ? 0 : AARCH64_PT_DESC_PXN;` 改为：
       ```c
       uint64_t pxn = (pa >= boot_base &&
                       pa < boot_base + (uint64_t)AARCH64_BOOT_BLOCK_SIZE)
           ? 0 : AARCH64_PT_DESC_PXN;
       ```
   - `aarch64_build_boot_window()`（line 151）：
     - `const uint64_t block = (uint64_t)AARCH64_L2_BLOCK_SIZE;`。
2. **`kernel/arch/aarch64/boot/main.c`**：
   - 修改 `boot_map_walk_pmd_table()`（lines 207–246）与 `aarch64_boot_map_selftest()`（lines 309–333）：
     - 移除 `table_index`、`b_table`、`b_slot` 单块参数，并同步更新 `main.c:315-328` 的两处调用点。
     - 在 `boot_map_walk_pmd_table()`（lines 235–240）中按物理地址 `pa` 判断：
       ```c
       if (device)
           expected_desc = pa | UINT64_C(0x60000000000401);
       else if (pa >= (uint64_t)AARCH64_BOOT_BLOCK_BASE &&
                pa < (uint64_t)AARCH64_BOOT_BLOCK_END)
           expected_desc = pa | UINT64_C(0x40000000000705);
       else
           expected_desc = pa | UINT64_C(0x40000000000705);
       ```
3. **`kernel/arch/aarch64/head.S`**：
   - **严格保留第 237 行 `b.hi 5f /* above the identity map */`**；仅替换第 **238–241 行** 单块 `B` 比较为半开区间检查并保留末尾 `b 3f`：
     ```asm
     ldr     x0, =AARCH64_BOOT_BLOCK_BASE
     cmp     x23, x0
     b.lo    3f
     ldr     x0, =AARCH64_BOOT_BLOCK_END
     cmp     x23, x0
     b.lo    .Ldev_window_bad
     b       3f
     ```

---

## Task 4：M1 运行期页表校验器多块 `B` 迭代修复与注释清理（Commit 3）

**修改文件**：
- `kernel/arch/aarch64/memory/runtime_tree.c`
- `kernel/arch/aarch64/memory/early_arena.c`（仅注释）
- `kernel/include/arch/aarch64/early_arena.h`（仅注释）
- `kernel/include/arch/aarch64/runtime_tree.h`（仅注释）

**具体步骤**：
1. **`kernel/arch/aarch64/memory/runtime_tree.c`**：
   - 更新 `rt_exp_iter` 注释与结构体定义（lines 808–825）：注释改为 `B: every 2 MiB block in [RT_B_BASE, RT_B_END), PA-ascending.`，结构体新增 `uint64_t b_pa;`。
   - 更新 `rt_exp_iter_init()`（lines 837–842）：
     ```c
     it->b_pa = (uint64_t)RT_B_BASE;
     it->b_done = ((uint64_t)RT_B_BASE >= (uint64_t)RT_B_END);
     ```
   - 更新 `rt_exp_iter_advance()`（lines 863–880）：
     - 候选比较改为 `if (it->b_pa < best_pa) { best_pa = it->b_pa; source = 1; perm = AARCH64_PT_KERNEL_RW | AARCH64_PT_EXEC; }`。
     - `case 1:` 改为：
       ```c
       it->b_pa += RT_PAGE_2M;
       if (it->b_pa >= (uint64_t)RT_B_END)
           it->b_done = 1;
       break;
       ```
   - 更新第 198 行注释：`[0x40000000, 0x40200000)` → `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)`。
2. **残留注释清理**：
   - 将 `kernel/arch/aarch64/memory/early_arena.c:10, 155`、`kernel/include/arch/aarch64/early_arena.h:7, 130`、`kernel/include/arch/aarch64/runtime_tree.h:8` 中的旧 `[0x40000000, 0x40200000)` 注释更新为 `[AARCH64_BOOT_BLOCK_BASE, AARCH64_BOOT_BLOCK_END)`。

**Commit 3 单步验证**：
```bash
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
```
（此时仍为 2 MiB 默认大小，全部既有宿主测试零改动即可全绿，验证多块循环逻辑在单块边界下完全等价。）

---

## Task 5：原子切换至 16 MiB 启动块并迁移全部 15 个宿主测试（Commit 4）

**修改文件**：
- `shared/include/arch/aarch64/boot_layout.h`
- `mk/profiles/aarch64-clang.mk`
- `hosttests/cases/` 下 15 个受影响用例

**具体步骤**：
1. **`shared/include/arch/aarch64/boot_layout.h`**：
   - 更新文件头注释（line 16）：`B = [0x40000000, 0x41000000)`（16 MiB = 8 × 2 MiB L2 blocks）。
   - 将 `#define AARCH64_BOOT_BLOCK_SIZE` 默认值从 `0x200000` 切换为 `0x1000000`。
2. **`mk/profiles/aarch64-clang.mk`（lines 53、55）**：
   - 保留 `n % 0x200000 != 0` 的 2 MiB 对齐检查；
   - 将启动块大小校验常量由 `0x200000` 更新为 `0x1000000`：
     - `dragon-q8b`：`n + 0x1000000 > 0xC0000000` 与 `0xC0000000 - n - 0x1000000 < 0x01400000`。
     - 默认 / QEMU / RPi5：`n < 0x0a000000 && n + 0x1000000 > 0x08000000`、`n + 0x1000000 > 0x80000000`、`0x80000000 - n - 0x1000000 < 0x01400000`。
3. **宿主测试迁移（`hosttests/cases/`，15 个文件）**：
   - **`test_aarch64_boot_elf.c`**：将 `boot_block_end` 从 `base + UINT64_C(0x200000)` 切至 `base + UINT64_C(0x1000000)`。
   - **`test_aarch64_handoff_cache.c`**：确认 16 MiB 默认常量下新旧用例均通过。
   - **`test_aarch64_boot_layout.c`**：
     - 更新独立期望常量：`FIX_B_END = UINT64_C(0x03000000)`、`FIX_ARENA_BASE = UINT64_C(0x03000000)`、`prod_b_end = UINT64_C(0x41000000)`；
     - 更新 lines 271–272 硬编码的 `UINT64_C(0x02200000)` 为 `FIX_B_END`（`0x03000000`）；
     - 更新 `fill_ranges()` 中 `r[1].phys_start = UINT64_C(0x03000000)`；
     - 更新 lines 336 与 365 的 M0/M1 页表断言：将 `pa == boot_base` 改为 `pa >= boot_base && pa < boot_end`，明确断言 `B` 内全部 8 个 2 MiB 块 `PXN=0, UXN=1`、`B` 外全为 `PXN=1`。
   - **需成对平移上界 / `table_base_pa` / `mmap` 的 5 个用例**（避免空区间、倒置区间或段错误）：
     - **`test_page_table_install.c`**（lines 11, 47–51, 96）：整体从 `0x40200000` 平移至 `0x41000000` —— `ram = {.phys_start = 0x41000000, .phys_end = 0x41e00000}`（保持 `pages_length = 7`）、`arena = {.base_pa = 0x41000000, .end_pa = 0x41200000, .table_base_pa = 0x41010000, .table_end_pa = 0x41014000}`、`mmap((void *)0x41000000, 0x200000, ...)`。
     - **`test_page_table_cleanup.c`**（line 11）：`arena = {.base_pa = 0x41000000, .end_pa = 0x41200000}`。
     - **`test_aarch64_pt_root_publish.c`**（lines 96, 134, 299）：同 `test_page_table_install.c`，将 `ram`、`arena`（含 `end_pa`、`table_base_pa`、`table_end_pa`）与 `mmap` 基址整体上移至 `0x41000000` 起始。
     - **`test_page_table_tree.c`**（lines 526–527, 716, 746, 827–843）：`T_B_END = 0x41000000`、8 块 `B` 预期计数；成对平移测试区间 `[0x40200000, 0x40400000)` → `[0x41000000, 0x41200000)`、`[0x40200000, 0x41200000)` → `[0x41000000, 0x42000000)`；核对 line 842 变异槽位索引确保落在 `R` 槽而非 `B` 槽。
     - **`test_arena_candidate_slab_bytes.c`**（lines 76, 101）：成对平移 `[0x40200000, 0x40400000)` → `[0x41000000, 0x41200000)`。
   - **其余 7 个 arena/描述符夹具**（起点 `0x40200000` → `0x41000000`，确保区段长度与既有断言一致）：
     - `test_early_arena.c`
     - `test_early_arena_exhaust.c`
     - `test_arena_2gib_boundary.c`
     - `test_arena_layout_chain.c`
     - `test_arena_table_base_shift.c`（`T_ARENA_BASE = 0x41000000`）
     - `test_aarch64_arch_vmm_init.c`（`VALID_PA = 0x41000000`）
     - `test_aarch64_boot_desc.c`（`slots_pa = 0x41000000`）

**单步验证**：
- Profile 解析期正/负例检查：
  ```bash
  for p in qemu-virt rpi5 dragon-q8b; do
    make -n PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel >/dev/null
  done
  make -n PROFILE=aarch64-clang AARCH64_BOOT_BLOCK_BASE=0x0 kernel >/dev/null
  make -n PROFILE=aarch64-clang AARCH64_BOOT_BLOCK_BASE=0x02000000 kernel >/dev/null
  ! make -n PROFILE=aarch64-clang AARCH64_BOOT_BLOCK_BASE=0x07200000 kernel 2>/dev/null
  ! make -n PROFILE=aarch64-clang AARCH64_BOOT_BLOCK_BASE=0x7E000000 kernel 2>/dev/null
  ```
- 宿主测试全量回归：
  ```bash
  TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
  ```

---

## Task 6：迁移全部 5 个 QEMU 与静态验收脚本 + 端到端回归（Commit 4）

**修改文件（均位于 `qemutests/`）**：
1. **`qemutests/aarch64_smp_test.py`**：
   - `OVERSIZED_FIXTURE`（line 36）：`.space 0x170000` → `.space 0xF80000`（超过 15.5 MiB，确保触发链接器上界断言）。
   - `check_elf()`（lines 462, 474–475, 509）：将 `handoff = boot_base + 0x1e0000` 替换为 `boot_block_end = boot_base + 0x1000000`，断言 `_kernel_lma_end <= boot_block_end`。
2. **`qemutests/aarch64_lma_layout.py`**：
   - `BLOCK_SIZE = 0x1000000`；移除未使用的废弃常量 `HANDOFF_OFFSET = 0x1e0000`（line 57）。
3. **`qemutests/aarch64_m1_evidence.py`**：
   - 更新 `_B_END = 0x41000000`（line 32）；
   - 同步更新 `actual_m1` 自检夹具与负例变异（确保 `self_test()` 全绿）：
     - line 468：`M1 EDGE PASS zone=0 first=0x41400000`（落在新 zone 0 `[0x41000000, 0x44000000)` 内）；
     - line 471：`M1 WALK PASS frames=229`（减少 7 个被 `B` 吸收的 2 MiB 块）；
     - line 473：`M1 ZONE id=0 start=0x41000000 end=0x44000000 frames=24`；
     - line 476：`M1 COVERAGE ...` 起点同步改为 `0x41000000`；
     - lines 479–480：`root=0x41006000`、`pa=0x41400000`；
     - lines 584–588、596–597：负例 `.replace(...)` 目标同步更新为 `root=0x41006000` 与 `pa=0x41400000`；
   - `_fixture()`（line 416）及配套行（420, 428, 499, 502–504）：保持合成最小 2 MiB 夹具与 `test_aarch64_harness.py:1844-1850` 同步一致——若将 `_fixture()` zone 0 切至 `[0x40000000, 0x41000000)`（8 frames），则必须同步更新 lines 416, 420, 428, 499, 502–504 与 `test_aarch64_harness.py:1844-1850`；推荐保持 `_fixture()` 为合成单帧最小解析器测试并仅更新 `test_aarch64_harness.py:1840-1863` 中引用真实 `_B_END` 的断言，由 `aarch64_m1_evidence.py --self-test` 与 `unittest qemutests/test_aarch64_harness.py` 双重锁定。
4. **`qemutests/aarch64_uefi_smp.py`**：
   - `lma_layout_evidence_ok()`（lines 929, 946, 953）：将 `base + 0x200000` 更新为 `base + 0x1000000`。
   - 清理过时 docstring/help 注释（lines 909, 912, 1364），移除 `context (base + 0x1e0000)` 与 `B = [base, base + 2 MiB)` 描述。
5. **`qemutests/test_aarch64_harness.py`**：
   - 同步更新 lines 1840–1863 中与 16 MiB `B` 及 `lma_layout_evidence_ok` 相关的夹具与预期。

**端到端验收命令（全部可直接复制执行）**：
1. **静态与单元门禁**：
   ```bash
   python3 qemutests/aarch64_m1_evidence.py --self-test
   python3 -m unittest qemutests/test_aarch64_harness.py
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
   ```
2. **双架构编译与 UEFI 校验（Clang 14 默认 `-O2`）**：
   ```bash
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
   for p in qemu-virt rpi5 dragon-q8b; do
     TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel validate-uefi
   done
   llvm-nm build/aarch64-clang/kernel/kernel.elf | grep -E '_kernel_lma_end$'
   ```
3. **链接器保护与重定位布局门禁**：
   ```bash
   python3 qemutests/aarch64_smp_test.py --layout-only --build-root /tmp/os01-layout-check
   python3 -c '
   import tempfile
   from pathlib import Path
   import qemutests.aarch64_smp_test as t
   with tempfile.TemporaryDirectory() as d:
       p = Path(d)
       t.generate_linker_script(p / "linker.generated.ld")
       t.check_linker_guard(p, "clang", p / "linker.generated.ld")
   print("check_linker_guard: PASS")
   '
   TMPDIR=/tmp make PROFILE=aarch64-clang test-aarch64 MODE=lma-layout
   ```
4. **QEMU AArch64 UEFI 实机启动回归**：
   ```bash
   TMPDIR=/tmp make PROFILE=aarch64-clang test-aarch64 MODE=smp
   TMPDIR=/tmp make PROFILE=aarch64-clang test-aarch64 MODE=m1-ram
   TMPDIR=/tmp make PROFILE=aarch64-clang test-aarch64 MODE=systest
   ```

---

## 完成定义（Definition of Done）

- 4 个提交严格可二分：Commit 2、Commit 3、Commit 4 任一节点均通过双架构构建与 `test-host`。
- Clang 14.0.6 下 `make PROFILE=aarch64-clang kernel`（默认 `-O2`）直接通过，`_kernel_lma_end` 位于 `0x40200xxx` 附近，距 `0x41000000` 余量 >13 MiB。
- `qemu-virt`、`rpi5`、`dragon-q8b` 三平台 `kernel` 与 `validate-uefi` 全部零报错通过。
- `x86_64-clang` 构建与全部 `test-host`、`aarch64_m1_evidence.py --self-test`、`test_aarch64_harness.py` 零回归。
- QEMU AArch64 UEFI `MODE=lma-layout`、`MODE=smp`、`MODE=m1-ram`、`MODE=systest` 全绿。
