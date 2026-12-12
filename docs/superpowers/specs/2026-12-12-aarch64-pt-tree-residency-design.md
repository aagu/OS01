# AArch64 页表树常驻态收敛（移除 `mm->resident_list`）设计规格

[路线图](../../roadmap.md) · [AArch64 M4 User MM](2026-11-11-aarch64-m4-user-mm-design.md) · [AArch64 M3 页表原语](2026-11-10-aarch64-m3-page-table-design.md) · [COW 设计](2026-07-10-cow-design.md)

## 1. 目标、背景与范围

### 1.1 问题背景

当前 OS01 的两个架构在追踪用户态已提交物理页（committed pages）上存在结构性分叉：

- **`x86_64`**：没有独立的常驻页链表（`mm->resident_list` 始终为空），直接把 **4 级硬件页表树（PML4→PDPT→PD→PT）** 与 PTE 软件位（`PAGE_PROTNONE` / `PAGE_COW`）作为唯一真相源，单页查改为 $O(1)$，零额外每页元数据。
- **`aarch64`**：在 4 级硬件页表树之外，额外维护了一条按 VA 升序排列的 `mm->resident_list` 链表（每提交 1 个 4 KiB 页分配 1 个 `user_vm_page_t` 节点，位于 `kernel/arch/aarch64/memory/user_vm_policy.c`）。虽然 `resident_lookup()` 与 `aarch64_user_vm_resident_insert()` 具备尾部快路径（`va >= tail->va`），但一旦高地址用户栈映射完成，栈页即成为 `tail`，后续几乎所有低地址堆（`brk`/`mmap`）缺页都会击穿快路径并退化为 $O(N)$ 线性扫描，使建堆复杂度退化为 $O(N^2)$，同时为即将到来的大堆语言运行时与多线程 `CLONE_VM`（共享 `mm` 持锁并发）埋下性能与锁竞争瓶颈。

### 1.2 核心目标

将 AArch64 用户态内存管理彻底收敛到**4 级硬件页表树 + PTE 软件位**的单一真相源模型，完全移除 `mm->resident_list` 与 `user_vm_page_t`：

1. **PTE 4-bit 软件位无损编码（Bit `[58:55]`）**：将原 `user_vm_page_t` 携带的 `share`、`logical`（COW 可写性）与 `source`（`BACKING` / `IO` / 自有 RAM）完整、无损地编码到 AArch64 Stage-1 L3 描述符的硬件忽略软件位 `[58:55]` 与硬件属性位中；
2. **迭代式 4 级页表叶子遍历器**：在 `page_table.c` → `vmm_backend.c` → `user_vm_leaf.c` 分层提供低栈帧（满足 `-Wframe-larger-than=512`）、空子树 $O(1)$ 剪枝、升序 VA 迭代的 `walk_4k` 原语，支撑 `munmap`/`mprotect`/`brk`/`destroy`/`fork`/`invalidate_backing`；
3. **全面移除 `resident_list` 与 `user_vm_page_t`**：消除每页 slab 分配与双份元数据同步开销，删除 `struct mm_struct::resident_list`，并完整迁移宿主单测、Mock 与 QEMU 回归测试；
4. **保持既有安全与生命周期契约零退化**：保持 AArch64 W^X 拒绝、可执行页 D-cache clean + I-cache sync（含 `PROT_NONE → RX` 恢复边界）、fork 两阶段提交与精确回滚、RSS 原子计数守恒、以及 `aarch64_user_mm_destroy()` 的全树零叶子校验。

### 1.3 不在本期范围内（Non-Goals）

- **不将 `mm->vma_list` 改为红黑树**：`x86_64` 与 `aarch64` 当前共用有序双向链表 `vma_list`，常规进程 VMA 数量在几十量级，不在本期改动；
- **不实现 `CLONE_VM` / 多线程共享 `mm`**：本期仍运行在 AArch64 现有 detached-root（`aarch64_vm_edit_begin/end`）事务契约下，但移除 `resident_list` 的 $O(N)$ 扫描为后续多线程 `mmap_lock` 铺平道路；
- **不实现 L3 中间页表按需回收**：空中间页表继续由 `aarch64_user_mm_destroy()` 统一回收，与现有 M3/M4 契约一致；
- **不修改 `x86_64` 页表路径与 `struct boot_context` ABI**（仅删除 `kernel/arch/x86_64/sched/fork.c` 中已废弃的 `list_init(&child_mm->resident_list)` 一行）。

---

## 2. AArch64 L3 PTE 软件位编码与状态机

### 2.1 Bit `[58:55]` 定义（ARMv8-A Stage-1 硬件忽略位）

依据 ARM ARM D8.3.1，Stage-1 4 KiB L3 页描述符的 `bits [58:55]` 保留给软件使用，硬件 MMU 完全忽略。本期扩展现有 2 个软件位（bit 55/56）至全部 4 位，并在 `kernel/include/arch/aarch64/vmm_backend.h` 统一定义：

| Bit | 硬件位宏（`vmm_backend.h`） | 语义位宏（`VM_*`） | 语义定义 |
| :--- | :--- | :--- | :--- |
| **55** | `AARCH64_PT_SOFTWARE_PROTNONE` (`1UL << 55`) | `VM_PROTNONE` (`1UL << 6`) | `VALID = 0`，PA 保留在 `[47:12]`，逻辑权限为 `PROT_NONE` |
| **56** | `AARCH64_PT_SOFTWARE_COW` (`1UL << 56`) | `VM_COW` (`1UL << 7`) | **逻辑可写**但因 fork COW 降权为硬件 `RO/NX`；写缺页可触发 COW 私有化 |
| **57** | `AARCH64_PT_SOFTWARE_SHARED` (`1UL << 57`) | `VM_SHARED_REF` (`1UL << 8`) | 持有 1 个 PMM COW 引用计数（对应原 `USER_VM_PAGE_SHARED`），覆盖所有经 fork 共享的自有 RAM 页（含 RW、RO、RX、`PROT_NONE`） |
| **58** | `AARCH64_PT_SOFTWARE_BACKING` (`1UL << 58`) | `VM_BACKING` (`1UL << 9`) | `shared_backing` 共享对象页（对应原 `USER_VM_PAGE_BACKING`）：PA 归对象所有，不由 mm 释放或计入 PMM COW |

> **设备页（原 `USER_VM_PAGE_IO`）识别**：设备窗口页始终使用 `AARCH64_PT_ATTR_DEVICE`（MAIR `AttrIdx = 0`，对应语义位 `VM_NOCACHE`），普通用户内存页均使用 `AARCH64_PT_ATTR_NORMAL`（`AttrIdx = 1`）。设备页不允许 `mprotect`（`a64_edit_check_vma` 拒绝 `VMA_IO`），也不参与 `fork` 和 RSS 统计，因此 `VM_NOCACHE` 唯一标识设备页，无需占用额外软件位。
>
> **前瞻兼容（`AARCH64_PT_NORMAL_NC`）**：当前 `AARCH64_PT_NORMAL_NC` 仅在内核态使用，但未来 `/dev/fb` 用户态 `mmap` 可能使用 `NORMAL_NC`。本规格同时拒绝 `(perm & AARCH64_PT_NORMAL_NC) && sw != 0`，防止未来扩展时误把非缓存帧缓冲页纳入 COW/backing。
>
> **保留 `enum user_vm_page_source` 名称**：`user_vm_map_image_page()` 仍保留 `enum user_vm_page_source`（收敛为仅 `USER_VM_PAGE_ELF` / `USER_VM_PAGE_STACK` 两个镜像入参枚举），避免对 `kernel/arch/aarch64/memory/user_image.c:170, 487` 做无谓改名；落盘页表后不再需要额外来源枚举位。

### 2.2 合法状态真值表与非法组合拒绝规则

`kernel/arch/aarch64/memory/page_table.c:128–129` 的软件位掩码扩展为：

```c
#define AARCH64_PT_SW_ALLOWED_MASK \
    (AARCH64_PT_SOFTWARE_PROTNONE | AARCH64_PT_SOFTWARE_COW | \
     AARCH64_PT_SOFTWARE_SHARED   | AARCH64_PT_SOFTWARE_BACKING)
```

所有 4 KiB 叶子（`page_table.c` 与 `vmm_backend.c` 共享同一套状态机）强制执行以下 8 类合法状态，**任何表外组合一律返回 `-EINVAL`**：

| 分类 | `VALID` | 硬件权限 / 内存类型 | `PROTNONE` (55) | `COW` (56) | `SHARED` (57) | `BACKING` (58) | 对应原 `user_vm_page_t` 语义 |
| :--- | :---: | :--- | :---: | :---: | :---: | :---: | :--- |
| **1. 独占常驻页** | 1 | `USER_RO`/`USER_RW` (±`EXEC`), Normal | 0 | 0 | 0 | 0 | `ANON/ELF/STACK` + `PRIVATE` |
| **2. 独占 `PROT_NONE`** | 0 | (stashed PA) | 1 | 0 | 0 | 0 | `ANON/ELF/STACK` + `PRIVATE` + `PROT_NONE` |
| **3. Fork 共享可写页 (COW)** | 1 | `USER_RO` + `NX`, Normal | 0 | **1** | **1** | 0 | `SHARED` + `logical = RW/NX` |
| **4. Fork 共享只读/执行页** | 1 | `USER_RO` (±`EXEC`), Normal | 0 | 0 | **1** | 0 | `SHARED` + `logical = RO/NX` 或 `RO/X` |
| **5. Fork 共享 `PROT_NONE`** | 0 | (stashed PA) | **1** | 0 | **1** | 0 | `SHARED` + `PROT_NONE` |
| **6. Backing 常驻页** | 1 | `USER_RO`/`USER_RW` (±`EXEC`), Normal | 0 | 0 | 0 | **1** | `USER_VM_PAGE_BACKING`（含只读初始态与写升级态） |
| **7. Backing `PROT_NONE`** | 0 | (stashed PA) | **1** | 0 | 0 | **1** | `USER_VM_PAGE_BACKING` + `PROT_NONE` |
| **8. 设备窗口页** | 1 | `USER_RO`/`USER_RW` + `NX`, Device | 0 | 0 | 0 | 0 | `USER_VM_PAGE_IO` |

**统一校验函数 `validate_leaf_sw(uint32_t perm, uint64_t sw)`（`page_table.c` 内供 `build_leaf_desc()`、`decode_perm()`、`read_leaf()` 共用）拒绝规则**：

1. **未知软件位**：`(sw & ~AARCH64_PT_SW_ALLOWED_MASK) != 0` → `AARCH64_PT_EINVAL`；
2. **`PROTNONE` 分支（`sw & AARCH64_PT_SOFTWARE_PROTNONE`）**：
   - `sw` 必须且仅能为 `PROTNONE`、`PROTNONE | SHARED` 或 `PROTNONE | BACKING`（禁止与 `COW` 同置）；
   - **`perm` 语义**：因 `VALID = 0`（描述符不承载硬件权限位），`validate_leaf_sw` 在 `PROTNONE` 分支**跳过 `perm` 的内核/用户态互斥检查**，仅校验上述软件位合法集合（同时在 `vmm_backend.c` 的 `user_update_4k()` 侧，当 `vm & VM_PROTNONE` 时传 `AARCH64_PT_USER_RO` 作为哨兵 `perm`，保证两层完全一致且永不触发 `KERNEL_RO | BACKING` 假冲突）；
3. **非 `PROTNONE` 分支（`VALID = 1`）**：
   - **`COW` 强绑定**：若 `sw & SW_COW`，必须满足 `(sw & SW_SHARED) != 0` 且 `perm == AARCH64_PT_USER_RO`（严格禁止 `USER_RW`、`EXEC`、`DEVICE`、`NORMAL_NC` 或内核权限）；
   - **`SHARED` 限制**：若 `sw & SW_SHARED`，必须为 `USER_RO`（允许 `EXEC`，禁止 `USER_RW`、`DEVICE`、`NORMAL_NC`、内核权限、`SW_BACKING`）；
   - **`BACKING` 限制**：若 `sw & SW_BACKING`，必须为用户态普通内存（`USER_RO` 或 `USER_RW`，允许 `RO | EXEC`，禁止 `USER_RW | EXEC`、`DEVICE`、`NORMAL_NC`、内核权限、`SW_SHARED`、`SW_COW`）；
   - **非普通内存限制**：若 `perm & (AARCH64_PT_DEVICE | AARCH64_PT_NORMAL_NC)`，要求 `sw == 0`；
   - **W^X 保持不变**：`USER_RW | EXEC` 与 `DEVICE | EXEC` 仍无条件拒绝。

### 2.3 `page_table.c`、`vmm_backend.c` 与 `user_vm_leaf.c` 精确契约闭环

#### 2.3.1 `page_table.c`（`kernel/arch/aarch64/memory/page_table.c`）

1. **`build_leaf_desc()`（`455–470` 行）**：
   - 用 `validate_leaf_sw(perm, sw)` 替换原 `462–463` 行的 `PROTNONE | COW` 双位检查；
   - `sw & AARCH64_PT_SOFTWARE_PROTNONE` 分支输出 `(pa & AARCH64_PT_PA_MASK) | (sw & AARCH64_PT_SW_ALLOWED_MASK)`（`VALID = 0`、`AttrIndx = 0`，完整保留 `bit 55 | 57` 或 `bit 55 | 58`）。
2. **`read_leaf()`（`739–742` 行）、`aarch64_pt_query_4k_ext()`（`861` 行）、`aarch64_pt_unmap_4k_ext()`（`905` 行）、`aarch64_pt_replace_4k()`（`978` 行）**：
   - 当检测到 `(desc & AARCH64_PT_DESC_VALID) == 0 && (desc & AARCH64_PT_SOFTWARE_PROTNONE) != 0` 时，提取 `sw = desc & AARCH64_PT_SW_ALLOWED_MASK` 并经 `validate_leaf_sw(0, sw)` 校验合法后，将完整 `sw` 透传到 `*sw_out` / `old_sw`（消除原硬编码 `*sw_out = AARCH64_PT_SOFTWARE_PROTNONE` 的截断）。
3. **`aarch64_pt_replace_4k()`（`998–1003` 行）原子替换 vs BBM 分类契约**：
   - 保持 `perm_only = same_pa && same_attr && same_valid` 判定：
     - **纯软件位更新（有效页）**：例如 fork 首次共享 `.text`/`.rodata`（`RO/X → RO/X | SHARED`、`RO/NX → RO/NX | SHARED`），硬件完全忽略 bit `[58:55]`，满足 `same_pa && same_attr && same_valid` → 走无 BBM 的原子 8 B 写 + `dsb ishst` + local TLBI（若 active）；
     - **纯软件位更新（`STASHED` 页）**：例如 fork 首次共享 `PROT_NONE` 页（`PROTNONE → PROTNONE | SHARED`）及其回滚，两端 `VALID = 0` 且 `AttrIndx = 0`（`same_pa && same_attr && same_valid == true`）→ 同样走无 BBM 的原子 8 B 写；
     - **`VALID ↔ PROTNONE` 转换**：`same_valid == false` → 强制走完整 BBM（`clear → dsb ishst → TLBI → set → dsb ishst → TLBI`）。

#### 2.3.2 `vmm_backend.c`（`kernel/arch/aarch64/memory/vmm_backend.c`）

1. **`check_vm_flags()`（`133–146` 行）**：
   - 将 `known` 掩码扩展为包含 `VM_SHARED_REF | VM_BACKING`；
   - **移除原 `146` 行 `if ((vm & VM_COW) && !(vm & VM_WRITE)) return -EINVAL;`**，替换为 §2.2 精确规则：`VM_COW` 要求 `(vm & VM_SHARED_REF) && (vm & VM_PRESENT) && (vm & VM_USER) && (vm & VM_NO_EXEC) && !(vm & VM_WRITE)`；并校验 `VM_PROTNONE` 仅允许组合 `VM_SHARED_REF` 或 `VM_BACKING`（禁止与 `VM_PRESENT`/`VM_WRITE`/`VM_COW`/`VM_NOCACHE` 共存）。
2. **`vm_to_sw()` 与 `perm_to_vm()`（`115–182` 行）**：
   - `vm_to_sw()` 新增 `VM_SHARED_REF → AARCH64_PT_SOFTWARE_SHARED`、`VM_BACKING → AARCH64_PT_SOFTWARE_BACKING`；
   - `perm_to_vm()`（`154` 行）新增 `AARCH64_PT_SOFTWARE_SHARED → VM_SHARED_REF`、`AARCH64_PT_SOFTWARE_BACKING → VM_BACKING`，并确保在 `sw & AARCH64_PT_SOFTWARE_PROTNONE` 时返回 `VM_PROTNONE | [VM_SHARED_REF | VM_BACKING]`。
3. **`user_perm_legal()`（`310–315` 行）与 `user_update_perm_legal()`（`321–324` 行）**：
   - 提取基础权限 `base = vm & ~(VM_SHARED_REF | VM_COW | VM_BACKING)` 与软件位 `sw_vm = vm & (VM_SHARED_REF | VM_COW | VM_BACKING)`：
     - `user_perm_legal(vm)`（新映射 `arch_vmm_map_4k_new`）：要求 `base ∈ {VM_USER_RW|VM_NO_EXEC, VM_USER_RO|VM_NO_EXEC, VM_USER_RO}` 且 `(vm & VM_PROTNONE) == 0`，并通过 `check_vm_flags(vm)`（允许新建带 `VM_BACKING`、`VM_SHARED_REF`、`VM_SHARED_REF | VM_COW` 的叶子，支撑 `user_vm_fault_ex` 与 `user_vm_clone_fork`）；
     - `user_update_perm_legal(vm)`（原地更新 `arch_vmm_update_4k`）：在 `user_perm_legal(vm)` 基础上额外允许 `(vm & VM_PROTNONE) != 0` 且 `vm ∈ {VM_PROTNONE, VM_PROTNONE|VM_SHARED_REF, VM_PROTNONE|VM_BACKING}`。
4. **`user_map_4k()`（`354` 行）**：
   - 将硬编码的 `0` 改为 `vm_to_sw(vm)`：`aarch64_pt_map_4k_ext(pgdir, virt, phys, perm, sw)`。
5. **`export_4k_result()`（`374` 行）与 `user_update_4k()`（`425` 行）**：
   - `export_4k_result()` 在 `rc == AARCH64_PT_EPROT_NONE` 时写 `*vm_out = perm_to_vm(0, sw)`（不再硬编码 `VM_PROTNONE`）；
   - `user_update_4k()` 在 `vm & VM_PROTNONE` 时传 `perm = AARCH64_PT_USER_RO` 哨兵给 `aarch64_pt_replace_4k`；并将 `425` 行改为 `*old_vm_out = was_stashed ? perm_to_vm(0, old_sw) : perm_to_vm(old_perm, old_sw)`，完整保留 `VM_SHARED_REF` / `VM_BACKING`。
6. **`aarch64_user_vm_replace_cow()`（`637, 650` 行）**：
   - 将前置与提交后校验从 `perm == AARCH64_PT_USER_RO && sw == 0` 更新为 `perm == AARCH64_PT_USER_RO && sw == (AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW)`；替换写入仍为 `(AARCH64_PT_USER_RW, 0)`（清除 `SW_SHARED | SW_COW`）。

#### 2.3.3 `user_vm_leaf.c`（`kernel/arch/aarch64/memory/user_vm_leaf.c`）

- `normalize_leaf()`（`47–51` 行）在 `rc == AARCH64_PT_EPROT_NONE` 分支改为 `out->flags = vm`（保留 `VM_PROTNONE | [VM_SHARED_REF | VM_BACKING]`）。

---

## 3. 迭代式 4 级页表叶子遍历原语

### 3.1 分层 API 设计

1. **M3 原语层（`kernel/include/arch/aarch64/page_table.h` & `page_table.c`）**：
   ```c
   typedef int (*aarch64_pt_leaf_cb_t)(uint64_t va, uint64_t pa,
                                       uint32_t perm, uint64_t sw,
                                       bool stashed, void *ctx);

   int aarch64_pt_walk_4k(uint64_t *root, uint64_t start_va, uint64_t end_va,
                          aarch64_pt_leaf_cb_t cb, void *ctx);
   ```
2. **Backend 层（`kernel/include/arch/aarch64/vmm_backend.h` & `vmm_backend.c`）**：
   ```c
   typedef int (*arch_vmm_leaf_cb_t)(uint64_t va, uint64_t pa,
                                     uint32_t vm_flags, bool stashed,
                                     void *ctx);

   int arch_vmm_walk_4k(uint64_t *pgdir, uint64_t start_va, uint64_t end_va,
                        arch_vmm_leaf_cb_t cb, void *ctx);
   ```
3. **Leaf Adapter 层（`kernel/include/arch/aarch64/user_vm_leaf.h` & `user_vm_leaf.c`）**：
   ```c
   typedef int (*user_vm_leaf_cb_t)(uint64_t va,
                                    const struct user_vm_leaf *leaf,
                                    void *ctx);

   int arch_user_vm_walk(uint64_t *root, uint64_t start_va, uint64_t end_va,
                         user_vm_leaf_cb_t cb, void *ctx);
   ```

### 3.2 门控、锁纪律与迭代安全契约

- **启动门控与源码静态审计**：`aarch64_pt_walk_4k()` 首条语句必须调用 `vmm_gate_check()`；`aarch64_pt_walk_4k` 与 `arch_vmm_walk_4k` 同步登记到 `hosttests/cases/test_smp_starting_gate.c:457–508` 的 `k_page_table_entries[]` 与 `k_vmm_backend_entries[]`。
- **Backend 入口门控（`arch_vmm_walk_4k`）**：
  - 调用 `prepare_4k_root(pgdir, true, &user)`（`write = true` 以强制检查 `aarch64_user_mm_root_busy()`），并拒绝 `!user`（对 `kernel_map` 返回 `-EINVAL`）；
  - 校验 `cb != NULL`、`start_va`/`end_va` 4 KiB 对齐、`start_va <= end_va`、`start_va >= AARCH64_USER_MIN && end_va <= AARCH64_USER_LIMIT`（`start_va == end_va` 直接返回 `0`）。
- **无递归低栈帧设计（满足 `-Wframe-larger-than=512`）**：使用显式 4 层迭代循环（`l0` → `l1` → `l2` → `l3`），栈上仅保存每层表指针与循环索引（栈帧 < 160 B），绝不递归。
- **空子树 $O(1)$ 剪枝**：L0/L1/L2 槽位为 `0` 时直接跳至下一个对齐边界（512 GiB / 1 GiB / 2 MiB），遍历复杂度严格为 $O(\text{区间内已分配 L3 页表数} + \text{常驻叶子数})$。遇到 L1/L2 块描述符返回 `AARCH64_PT_ECONFLICT`（经 `pt_err_to_linux` 映射）。
- **细粒度锁与回调重入安全**：
  - 遍历 L3 页表时，逐项读取 L3 槽位前后短时获取并释放 `pt_lock_for(root_pa, l2)`，在**不持有 `pt_lock_for` 且不持有 `pt_upper_lock`** 的状态下调用 `cb`；
  - 因此 `cb` 内部可安全调用 `arch_user_vm_remove(root, va, ...)` 或 `arch_vmm_update_4k(root, ...)`，既完全遵守 `test_aarch64_pt_locks.c` 锁序，又避免自死锁；
  - 遍历期间中间页表不回收（仅 `aarch64_user_mm_destroy` 回收），推进至下一 L3 槽位绝对安全。
- **回调返回语义**：`cb` 返回 `0` 继续；`< 0` 立即中止并原样透传负错误码；`> 0` 提前正常停止并返回该正值（供空根检查等早停场景使用）。

---

## 4. 各 VM 路径重构设计

### 4.1 叶子所有权分类与 RSS 守恒

在 `user_vm_policy.c` 中用单一无状态分类函数替代 `classify_resident_owner(user_vm_page_t *)`：

```c
static enum user_resident_owner classify_leaf_owner(const struct user_vm_leaf *leaf)
{
    if (!leaf || leaf->state == USER_VM_ABSENT)
        arch_user_vm_invariant("classify_leaf_owner: absent leaf");
    if (leaf->flags & VM_NOCACHE)
        return USER_RESIDENT_DEVICE;
    if (leaf->flags & VM_BACKING)
        return USER_RESIDENT_BACKING;
    if (leaf->flags & VM_SHARED_REF)
        return USER_RESIDENT_COW;
    return USER_RESIDENT_EXCLUSIVE;
}
```

RSS 守恒规则：

- 任一非 `VM_NOCACHE` 叶子映射成功（`user_vm_map_image_page`、`user_vm_fault_ex`、`user_vm_prepare_copy`、`user_vm_clone_fork` 子页映射），立即配对执行 `mm_rss_add(mm, PAGE_4K_SIZE)`；
- 任一非 `VM_NOCACHE` 叶子移除成功（`user_vm_destroy`、`a64_edit_withdraw`、`brk` 收缩、`user_vm_invalidate_backing`、任何失败回滚卸载），立即配对执行 `mm_rss_sub_checked(mm, PAGE_4K_SIZE)`（下溢触发 `arch_user_vm_invariant`）；
- `VM_NOCACHE` 设备页永不增减 `mm->resident_bytes`。

### 4.2 逐路径行为变更（全量覆盖 `user_vm_policy.c`）

| 路径 | 改造后设计（零 `resident_list`） |
| :--- | :--- |
| **`user_vm_init_heap`** (`594` 行) | 将 `mm->resident_list.next != NULL` 替换为 `mm_rss_bytes(mm) != 0` 且通过 `arch_user_vm_walk` 早停断言用户根零叶子（拦截裸 IO 页脏根） |
| **`user_vm_map_image_page`** (`660–695` 行) | 保留 `source ∈ {USER_VM_PAGE_ELF, USER_VM_PAGE_STACK}` 校验，直接 `arch_vmm_map_4k_new(root, pa, va, flags)` + `mm_rss_add(mm, PAGE_4K_SIZE)`，零 slab 分配 |
| **`user_vm_map_io_page`** (`645–658` 行) | 直接调用 `arch_vmm_map_user_io_4k(root, pa, va, vm_flags)`，**原样透传错误码**（不将 `-EEXIST` / `-ENOMEM` 折叠为 `-EINVAL`），不计 RSS |
| **`user_vm_mmap` 设备回滚** (`1111–1116` 行) | `device_map` 中途失败回滚不再依赖 `resident_lookup` + `io_remove_leaf`，直接按已映射区间 `[base, base + mapped * PAGE_4K_SIZE)` 逐页调 `arch_vmm_unmap_4k` 清理 |
| **`user_vm_fault_ex`** (`1430–1490` 行) | `arch_user_vm_query` O(1) 判空；若 `cand.source == USER_VM_FILL_OBJECT`，`map_vm |= VM_BACKING`；直接 `arch_vmm_map_4k_new` + `mm_rss_add` |
| **`user_vm_cow_fault`** (`450–490` 行) | 直接 `arch_user_vm_query(root, va, &leaf)` O(1)：<br>1. `leaf.state != USER_VM_PRESENT` → `-EFAULT`；<br>2. `leaf.flags & VM_BACKING`：显式校验 `!(leaf.flags & VM_WRITE)` 及 `v = vm_area_lookup(mm, va)` 满足 `v->vm_shared_backing && (v->vm_flags & VMA_PROT_WRITE)`，原地 `arch_vmm_update_4k(..., VM_USER_RW \| VM_NO_EXEC \| VM_BACKING)` 并 `shared_backing_confirm_page(..., true)`；<br>3. 否则校验 `leaf.flags == (VM_USER_RO \| VM_NO_EXEC \| VM_SHARED_REF \| VM_COW)`：单引用时 `user_resident_cow_keep(leaf.pa)` + `arch_vmm_update_4k(..., VM_USER_RW \| VM_NO_EXEC)`（清 `SHARED\|COW`）；多引用时分配新页拷贝 + `arch_user_vm_replace_cow` + `user_resident_release` |
| **`user_vm_mprotect` (`a64_edit_protect`)** (`937–982` 行) | 移除 `ectx.cursor`（`862, 1236, 1272, 1307, 1344, 1359` 行）与 `a64_edit_check_range` 的链表扫描（`866–878` 行），改用 `arch_user_vm_walk(root, start, end, ...)`：<br>• 若 `leaf->flags & VM_NOCACHE`，触发 `arch_user_vm_invariant("mprotect on IO leaf")`；<br>• `VM_BACKING`：`PROT_NONE` → `VM_PROTNONE \| VM_BACKING`；其余 → `logical \| VM_BACKING`（含 `PROT_WRITE` 时 `shared_backing_confirm_page(..., true)`）；<br>• `VM_SHARED_REF`：`PROT_NONE` → `VM_PROTNONE \| VM_SHARED_REF`；含 `PROT_WRITE` → `VM_USER_RO \| VM_NO_EXEC \| VM_SHARED_REF \| VM_COW`；其余（`RO` / `RX`）→ `logical \| VM_SHARED_REF`（清 `VM_COW`）；<br>• 独占页：直接写 `logical`；<br>• **I-cache 同步修复**：当 `!(hw & VM_NO_EXEC) && ((old_vm & VM_NO_EXEC) || (old_vm & VM_PROTNONE))` 时执行 `aarch64_elf_clean_code_page` + `need_icache_sync = true` |
| **`user_vm_munmap` (`a64_edit_withdraw`)** | 改用 `arch_user_vm_walk(root, start, end, ...)`，回调内 `arch_user_vm_remove` + `classify_leaf_owner` + `user_resident_release` + 非 IO 页 `mm_rss_sub_checked` |
| **`user_vm_brk` 收缩** (`755–825` 行) | 1. `[new_ceil, old_ceil)` 调 `arch_user_vm_walk` 移除、释放并减 RSS；<br>2. 尾页部分清零直接 `arch_user_vm_query(root, tail_va, &leaf)` O(1)：若 `leaf.flags == (VM_USER_RO \| VM_NO_EXEC \| VM_SHARED_REF \| VM_COW)` 先走 COW 私有化，再经 `Phy_To_Virt(pa)` 清零尾段 |
| **`user_vm_invalidate_backing`** (`1497–1520` 行) | 遍历 `mm->vma_list` 匹配 `v->vm_shared_backing == backing`，使用**防下溢/防溢出页算术**计算死区：<br>`uint64_t vma_pages = (v->vm_end - v->vm_start) >> PAGE_4K_SHIFT;`<br>若 `first_dead_index <= v->vm_pgoff` 则 `dead_start_va = v->vm_start`；否则 `delta = first_dead_index - v->vm_pgoff`，若 `delta >= vma_pages` 则跳过，否则 `dead_start_va = v->vm_start + (delta << PAGE_4K_SHIFT)`。<br>仅对 `[dead_start_va, v->vm_end)` 调 `arch_user_vm_walk` 移除 `VM_BACKING` 叶子并减 RSS |
| **`user_vm_range_accessible` & `user_vm_prepare_copy`** (`1562–1810` 行) | 1. 将 `user_vm_policy.c` 全部 6 处 COW 精确匹配断言（`386, 410, 785, 1637, 1709, 1780` 行）统一更新为 `VM_USER_RO \| VM_NO_EXEC \| VM_SHARED_REF \| VM_COW`；<br>2. `struct copy_cow_stage`（`1595` 行）将 `user_vm_page_t *rec` 替换为 `uint64_t va; uint64_t pa;`；<br>3. Pass 3 新增叶子暂存结构替换为轻量链表 `struct copy_new_stage { struct copy_new_stage *next; uint64_t va; }`（仅记录本次 Pass 3 新建的 VA），失败时精确卸载这批新建叶子并 `mm_rss_sub_checked`，绝不误伤原有叶子 |
| **`user_vm_destroy`** (`710–735` 行) | 调 `arch_user_vm_walk(root, AARCH64_USER_MIN, AARCH64_USER_LIMIT, ...)` 逐叶移除、释放并减 RSS，随后 `aarch64_user_vm_free_vmas(mm)` 并校验 `mm_rss_bytes(mm) == 0` |
| **`user_vm_has_metadata`** (`703–709` 行) | 返回 `!list_is_empty(&mm->vma_list) \|\| mm_rss_bytes(mm) != 0`（注：对于无 VMA 且仅含裸 IO 映射的异常 `mm` 返回 `false`，由 `aarch64_user_mm_destroy` 在 `user_mm.c:215` 先行的 `user_mm_scan_no_leaves(root, 0)` 兜底拒绝） |

### 4.3 `user_vm_clone_fork` 事务与精确回滚设计

`kernel/arch/aarch64/memory/user_vm_fork.c` 完全移除 `user_vm_page_t *parent, *child`：

1. **强制前置空子 `mm` 校验**：
   - 检查 `!list_is_empty(&child->vma_list) || mm_rss_bytes(child) != 0` → `-EINVAL`；
   - **强制执行** `arch_user_vm_walk(child_root, AARCH64_USER_MIN, AARCH64_USER_LIMIT, fail_if_any_leaf, NULL)`（回调返回 `1` 早停），若返回值非 `0` 则返回 `-EINVAL`，彻底拦截仅含裸 IO 叶子（RSS 为 0）的脏 `child_root`。
2. **`struct clone_stage` 精简**：
   ```c
   struct clone_stage {
       struct clone_stage *next;
       uint64_t            va;
       uint64_t            pa;
       struct user_vm_leaf parent_leaf;       /* state + pa + 完整旧 flags */
       uint32_t            parent_new_flags;  /* 提交后父叶子目标 flags */
       uint16_t            old_refs;
       bool                is_backing;
       bool                first_share;
       bool                acquired;
       bool                parent_updated;
       bool                child_mapped;
   };
   ```
3. **阶段 1（Borrow，借用）**：用 `arch_user_vm_walk(parent_root, AARCH64_USER_MIN, AARCH64_USER_LIMIT, ...)` 遍历父页表：
   - 跳过 `leaf.flags & VM_NOCACHE`（`USER_VM_PAGE_IO` 不继承）；
   - **`VM_BACKING` 叶子**：`is_backing = true`，子进程直接按相同 `leaf.flags` 映射（若 `USER_VM_STASHED`，先 `arch_vmm_map_4k_new(child_root, pa, va, VM_USER_RO | VM_NO_EXEC | VM_BACKING)`）；
   - **自有 RAM 叶子**：
     - 若 `!(leaf.flags & VM_SHARED_REF)`：校验 `page_cow_refs(pa) == 0`，标记 `first_share = true`；
     - 若 `leaf.flags & VM_SHARED_REF`：校验 `page_cow_refs(pa) > 0 && < UINT16_MAX`，且 `PRESENT` 时禁止 `leaf.flags & VM_WRITE`；
     - 计算共享目标 `shared_flags`：
       - `STASHED` → `VM_PROTNONE | VM_SHARED_REF`；
       - `PRESENT` 且 `(leaf.flags & (VM_WRITE | VM_COW))` → `VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW`；
       - `PRESENT` 且只读/可执行（`RO/NX`、`RO/X`）→ `leaf.flags | VM_SHARED_REF`（不置 `VM_COW`）。
     - 在 `child_root` 映射（`STASHED` 先 `arch_vmm_map_4k_new(child_root, pa, va, VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF)`）；
   - **强制 RSS 配对顺序（防回滚下溢）**：`arch_vmm_map_4k_new` 成功后**立即执行**：
     ```c
     st->child_mapped = true;
     mm_rss_add(child, PAGE_4K_SIZE);
     ```
     **然后**才执行 `SCHED_FORK_TEST_CLONE_A` 故障注入点与 `STASHED` 分支的 `arch_vmm_update_4k(child_root, pa, va, stashed_flags, ...)`，确保任何后续失败进入 `fail:` → `clone_unmap_children()` → `mm_rss_sub_checked()` 绝不会触发 RSS 下溢。
4. **阶段 2（Commit，提交）**：遍历 `stages`（跳过 `is_backing`）：
   - `pmm_cow_acquire(st->pa, st->first_share)` → `st->acquired = true`；
   - 若 `st->parent_new_flags != st->parent_leaf.flags`，调 `arch_vmm_update_4k(parent_root, st->pa, st->va, st->parent_new_flags, &old_pa, &old_vm)` 校验 `old_pa == st->pa && old_vm == st->parent_leaf.flags`，置 `st->parent_updated = true`。
5. **阶段 3（Publish）**：调用 `publish(arg)`。
6. **精确回滚（`fail:`）**：
   - `clone_unmap_children`：移除所有 `st->child_mapped` 的子叶子并 `mm_rss_sub_checked(child, PAGE_4K_SIZE)`；
   - `clone_release_refs`：对所有 `st->acquired` 按 `first_share` 精确释放 PMM COW 引用；
   - `clone_restore_parent_leaves`：对所有 `st->parent_updated` 调用 `arch_vmm_update_4k(parent_root, st->pa, st->va, st->parent_leaf.flags, &old_pa, &old_vm)`，无损恢复父叶子提交前的完整权限与软件位；
   - `clone_child_clear`：释放子 VMA、清零布局字段、校验 `mm_rss_bytes(child) == 0`。

---

## 5. 全仓库受影响文件与测试迁移

### 5.1 内核与头文件改动清单

| 文件 | 变更摘要 |
| :--- | :--- |
| `kernel/include/arch/aarch64/vmm_backend.h` | 新增 `AARCH64_PT_SOFTWARE_SHARED` (bit 57)、`AARCH64_PT_SOFTWARE_BACKING` (bit 58)、`VM_SHARED_REF`、`VM_BACKING` 及 `arch_vmm_walk_4k` 声明 |
| `kernel/include/arch/aarch64/page_table.h` | 更新软件位契约注释，新增 `aarch64_pt_walk_4k` 声明 |
| `kernel/arch/aarch64/memory/page_table.c` | 扩展 `AARCH64_PT_SW_ALLOWED_MASK`、抽取共享 `validate_leaf_sw()`、修复 `build_leaf_desc`/`read_leaf`/`query`/`unmap`/`replace` 的 `PROT_NONE` 软件位透传、实现迭代式 `aarch64_pt_walk_4k`（首行 `vmm_gate_check()`） |
| `kernel/arch/aarch64/memory/vmm_backend.c` | 更新 `check_vm_flags`、`vm_to_sw`、`perm_to_vm`、`user_perm_legal`、`user_update_perm_legal`、`user_map_4k`、`export_4k_result`、`user_update_4k`、`aarch64_user_vm_replace_cow`；实现 `arch_vmm_walk_4k` |
| `kernel/include/arch/aarch64/user_vm_leaf.h` & `user_vm_leaf.c` | `normalize_leaf` 在 `STASHED` 分支透传完整 `vm` 标志；新增 `arch_user_vm_walk` |
| `kernel/include/arch/aarch64/user_vm_policy.h` & `user_vm_internal.h` | 删除 `user_vm_page_t`、`enum user_vm_page_share`、`aarch64_user_vm_resident_insert/unlink`；保留 `enum user_vm_page_source`（`USER_VM_PAGE_ELF` / `USER_VM_PAGE_STACK`）供 `user_image.c` 入参校验 |
| `kernel/arch/aarch64/memory/user_vm_policy.c` | 按 §4.2 全面移除 `resident_list`、`ectx.cursor` 与 6 处旧 COW 断言，切换为 `arch_user_vm_query` + `arch_user_vm_walk` + `classify_leaf_owner` + `copy_new_stage` |
| `kernel/arch/aarch64/memory/user_vm_fork.c` | 按 §4.3 改用 `arch_user_vm_walk` 与新 `clone_stage` 实现无 `user_vm_page_t` 的两阶段提交、RSS 严格配对与精确回滚 |
| `kernel/include/sched/task.h` | 从 `struct mm_struct` 中删除 `list_t resident_list;` 并更新第 `121` 行注释中残留的 `USER_VM_PAGE_IO` 提及 |
| `kernel/arch/x86_64/sched/fork.c` | 删除第 `317` 行无用的 `list_init(&child_mm->resident_list);` |

### 5.2 宿主测试、Mock 与自测迁移清单

| 测试 / Mock 文件 | 迁移策略 |
| :--- | :--- |
| `hosttests/cases/test_aarch64_pt_software_bits.c` | 更新第 `542–545` 行（`test_user_leaf_sets_ng_and_kernel_leaf_stays_global`）同时传入 `AARCH64_PT_SOFTWARE_SHARED \| AARCH64_PT_SOFTWARE_COW`；新增 4-bit 软件位完整合法/非法矩阵测试（含 `PROTNONE \| SHARED`、`PROTNONE \| BACKING`、`NORMAL_NC` 拒绝、`replace_4k` 原子/BBM 分类）及 `aarch64_pt_walk_4k` 单测 |
| `hosttests/cases/test_vmm_semantic_header.c` | 第 `40–42, 99–101` 行补充 `VM_SHARED_REF` / `VM_BACKING` 位唯一性断言 |
| `hosttests/cases/test_aarch64_backend_4k.c` | 更新第 `1121–1270` 行 3 个 `replace_cow` 用例（`test_user_vm_replace_cow_contract`、`test_cow_replace_prewrite_failure`、`test_cow_replace_postwrite_mismatch`）适配 `VM_SHARED_REF \| VM_COW`；新增 `arch_vmm_walk_4k` 门控与范围校验单测 |
| `hosttests/cases/test_smp_starting_gate.c` | 在第 `457–508` 行 `k_page_table_entries[]` 与 `k_vmm_backend_entries[]` 登记 `aarch64_pt_walk_4k` 与 `arch_vmm_walk_4k` |
| `hosttests/mock/user_vm_runtime.h` & `user_vm_runtime.c` | 修复第 `399, 410, 474, 494` 行 `vm == VM_PROTNONE` → `(vm & VM_PROTNONE) != 0`；更新第 `439` 行 `replace_cow` 检查为含 `VM_SHARED_REF \| VM_COW`；补充 `arch_vmm_walk_4k` Mock；移除 `aarch64_user_vm_test_note_lookup/insert` |
| `hosttests/mock/arch_fork_validate/arch_fork_validate_stubs.c` | 删除第 `203` 行 `list_init(&mm->resident_list);` |
| `hosttests/cases/test_user_vm.c` | 143 处 `resident_list` / `user_vm_page_t` 断言改为 `arch_user_vm_query` / `arch_user_vm_walk` + `mm_rss_bytes(mm)`；移除 `RESIDENT_NOTE_LOOKUP/INSERT` 用例，新增稀疏剪枝、`PROT_NONE ↔ COW/BACKING` 往返与 `invalidate_backing` 下溢边界用例 |
| `hosttests/cases/test_aarch64_user_image_stack.c` | 17 处 `mm->resident_list` 断言改为 `arch_user_vm_query` / `arch_user_vm_walk` + RSS 校验 |
| `hosttests/cases/test_arch_fork_validate.c` | 清理 `resident_list` 引用 |
| `kernel/selftest/test_aarch64_user_fork_cow.c` | 13 处 `mm->resident_list` 断言改为 `arch_user_vm_query` / `arch_user_vm_walk` 校验父子页表 `VM_SHARED_REF`/`VM_COW` 状态 |

---

## 6. 风险、边界条件与验收标准

### 6.1 关键边界条件

1. **`PROT_NONE` ↔ `mprotect` 往返与 I-cache 同步**：
   - Fork 后的可写页（`RO/NX | SHARED | COW`）→ `mprotect(PROT_NONE)` → `PROTNONE | SHARED`（`COW` 清零）→ `mprotect(PROT_READ|PROT_WRITE)` 恢复为 `RO/NX | SHARED | COW`（不得绕过 COW 变 `RW/NX`）；
   - `PROT_NONE → PROT_READ | PROT_EXEC` 必须触发 `aarch64_elf_clean_code_page` + `aarch64_elf_sync_icache`；
   - `MAP_SHARED` backing 页经 `PROT_NONE` 往返必须保留 `VM_BACKING` 并在恢复可写时标记 dirty。
2. **Fork 只读页与中途 OOM 回滚**：
   - 父进程 `.text`（`RO/X, sw=0`）首次 fork 后父子双端均置 `SW_SHARED`（不置 `SW_COW`）；中途失败回滚必须将父端精确还原为 `sw=0`；
   - `SCHED_FORK_TEST_CLONE_A` 故障注入与 `STASHED` 更新失败时，子 `mm` 的 RSS 必须精确回到 `0` 且无下溢 panic。
3. **`brk` 收缩尾页部分清零遇 COW 页**：尾页带 `VM_SHARED_REF | VM_COW` 时必须先 COW 私有化再清零。
4. **`VMA_IO` 隔离**：`VM_NOCACHE` 叶子不计入 RSS、不参与 `fork`、`mprotect` 拒绝、仅解映射不释放 PA；仅含裸 IO 页的脏 `child_root` 必须被 `user_vm_clone_fork` 与 `user_vm_init_heap` 的强制 walk 检查拦截。
5. **AArch64 帧大小红线**：全量新增/修改函数必须通过 `-Wframe-larger-than=512` 零告警编译。

### 6.2 验收门禁（全部退出码为 0）

- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4`
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi`
- `for p in qemu-virt rpi5 dragon-q8b; do TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel validate-uefi; done`
- `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest`（编译并运行含 `test_aarch64_user_fork_cow.c` 的全套 EL0 内核自测）
- `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=systest`（运行 `qemutests/aarch64_systest.py` 全量通过，含 5 轮 SMP 压测与 fork/COW/mmap/mprotect/backing 用例）。
