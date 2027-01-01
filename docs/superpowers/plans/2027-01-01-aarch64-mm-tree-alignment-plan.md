# AArch64 内存管理去链表、复用页表树与跨架构共享层对齐实施计划（Plan）

* **日期**：2027-01-01

* **状态**：已评审通过（Approved — Rev 2）

* **依据 Spec**：`2027-01-01-aarch64-mm-tree-alignment-design.md`（Approved — Rev 3）

* **目标分支策略**：按里程碑拆分为 3 个可独立合入的分支/Patch 集（`feat/mm-tree-m1` → `feat/mm-tree-m2` → `feat/mm-tree-m3`），每个里程碑内再按细粒度原子提交推进。

* **构建与测试命令约定**：所有命令均在仓库根目录执行，统一使用 `make PROFILE=x86_64-clang ...` / `make PROFILE=aarch64-clang ...`；新增 hosttest 在测试源文件头添加 `@os01-test` 元数据并运行 `make PROFILE=x86_64-clang regen-test-catalog`（辅以 `check-test-catalog`），严禁直接 `make -C hosttests` 或手工修改 `hosttests/mk/registry.mk`（`HOST_TEST_BINARIES` 以 `mk/generated/test-registry.mk` 生成的二进制名为准）。

## 里程碑总览

| 里程碑 | 核心交付 | 提交数 | 关键验证门禁 | 
| ----- | ----- | ----- | ----- | 
| **M1** | 共享 `pt_tree_teardown_user()` + 双架构 `exit()` 单趟回收 + AArch64 `walk_to_l3()`/`walk_to_l2()` 原子无锁快路径 | 4 步（Task 1–4） | `test-pt-tree`、`aarch64-pt-suite`、`vmm-gate-suite`、`user-vm`、双架构 QEMU `systest` | 
| **M2** | 共享 `page_log` + `pt_tree_walk_lockstep()` + 双架构 `fork()` 迁移 + `copy_new_stage` 清理 | 5 步（Task 5–9） | `test-page-log`、`test-pt-tree`、`user-vm`（`SCHED_FORK_TEST_CLONE_A`）、双架构 QEMU `systest` | 
| **M3** | `mm_t.arch_asid` + PMM `PG_SubpagePool` $O(1)$ 定位与 Slot 0 `page_meta` + AArch64 `user_mm`/`vmm_gate` 无锁化 | 5 步（Task 10–14） | `test-pmm-subpage-meta`、`vmm-gate-suite`、`aarch64-mm-quiesce`、双架构 QEMU `systest` + OPI6P 真机对比 | 

## M1：单趟后序页表树回收 + AArch64 L0/L1 原子无锁快路径

### Task 1：新增共享模块 `pt_tree`（`pt_tree_teardown_user`）及 Hosttest

* **新增文件**：

  * `kernel/include/memory/pt_tree.h`

  * `kernel/memory/pt_tree.c`

  * `hosttests/cases/test_pt_tree.c`（含 `@os01-test` 注册元数据）

* **修改文件**：

  * `kernel/Makefile`（在 `NEUTRAL_KERNEL_C_SOURCES` 增加 `memory/pt_tree.c`）

  * `hosttests/mk/memory.mk`（定义 `test-pt-tree` 构建规则）

  * `hosttests/mk/generated/test-registry.mk`（通过 `make PROFILE=x86_64-clang regen-test-catalog` 自动生成）

* **实现要点**：

  1. 在 `pt_tree.h` 定义 `struct pt_tree_ops`（含 `is_table`、`is_l2_huge_leaf`、`table_pa`、`pa_to_va`（可选，默认 `Phy_To_Virt`）、`is_leaf_present`、`make_table_pte`、`alloc_table`、`free_table`、`on_child_table_created`、`sync_stores`、`user_l0_limit`）以及 `pt_tree_teardown_user()`。

  2. 在 `pt_tree.c` 实现单趟后序遍历 `L0 (0..user_l0_limit-1) → L1 → L2 → L3`：

     * L2 遇到 `is_l2_huge_leaf` 时先调 `on_l2_huge_leaf(ctx, va, &l2[i2])`，回调返回后确保 `l2[i2] = 0`；

     * L3 遇到 `is_leaf_present` 时先调 `on_l3_leaf(ctx, va, &l3[i3])`，回调返回后确保 `l3[i3] = 0`；

     * 回溯时清零父表项并调用 `ops->free_table(ctx, child_pa, level)`（`level = 3, 2, 1`），**不释放 `root`**；

     * 末尾调用一次 `ops->sync_stores(ctx)`。

  3. 编写 `test_pt_tree.c` 覆盖：空根、稀疏树、满 L3、L2 2 MiB 大页、`on_l3_leaf` 回调时槽位仍可读（模拟 `x86_mm_resident_take`）、回调后槽位必清零、`user_l0_limit` 上界保护。

* **验证命令**：

  * `make PROFILE=x86_64-clang regen-test-catalog check-test-catalog`

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test-pt-tree`

### Task 2：AArch64 `walk_to_l3()` / `walk_to_l2()` 原子无锁快路径

* **修改文件**：

  * `kernel/arch/aarch64/memory/page_table.c`

* **实现要点**：

  1. 修改 `ensure_child_table()`：分配清零表页后执行 `dsb_ishst()`，使用 `__atomic_store_n(&parent[index], encode_table_desc(pa), __ATOMIC_RELEASE)` 取代普通赋值。

  2. 修改 `walk_to_l2()` 与 `walk_to_l3()`：

     * 快路径先以 `__atomic_load_n(&l0[i0], __ATOMIC_ACQUIRE)` 读取 L0，若为有效表描述符再以 `__atomic_load_n(&l1[i1], __ATOMIC_ACQUIRE)` 读取 L1；命中时**不获取 `pt_upper_lock`** 直接返回；

     * 若任一层为空且 `!alloc`，无锁返回 `-ENOENT`；

     * 若 `alloc == true` 且缺表，进入慢路径获取 `pt_upper_lock`，执行 double-check 后调用 `ensure_child_table()`，释放 `pt_upper_lock`。

  3. 严格遵守 `hosttests/cases/test_aarch64_pt_suite.c:1189-1255` 源码扫描规则：保留 `pt_lock_for` / `pt_upper_lock` 锁序，且不在代码及 `//` 行注释中写入禁用词（`tlb_sd_lock`、`tlb_shootdown`、`spin_lock(&tlb_sd`）。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="aarch64-pt-suite aarch64-backend-4k"`

### Task 3：AArch64 `user_vm_destroy()` 接入 `pt_tree_teardown_user()`

* **修改文件**：

  * `kernel/arch/aarch64/memory/page_table.c`、`kernel/include/arch/aarch64/vmm_backend.h`（提供 `aarch64_pt_decode_4k_leaf()` 与 `aarch64_pt_is_leaf_present()` 纯辅助函数）

  * `kernel/arch/aarch64/memory/user_vm_policy.c`

  * `hosttests/mk/memory.mk`：为以下 3 个链接 `user_vm_policy.c` 的测试组追加 `pt_tree.o`：

    * `LINK_GROUP_user-vm`（`memory.mk:641`）

    * `LINK_GROUP_aarch64-backing-invalidation`（`memory.mk:1018`）

    * `LINK_GROUP_user-vm-stack-suite`（`memory.mk:1166`）

* **实现要点**：

  1. 在 `user_vm_policy.c` 实现 `a64_pt_tree_ops`（`user_l0_limit = 256`，`is_leaf_present` 同时匹配 `VALID=1` 及 `VALID=0 && AARCH64_PT_SOFTWARE_PROTNONE`，`sync_stores` 调用 `dsb_ishst()`，`free_table` 调用 `free_4k_page(pa)`）。

  2. 重写 `user_vm_destroy(mm)`：入口一次 `arch_vmm_user_batch_begin(root, true, &batch)` → `pt_tree_teardown_user(root, &a64_pt_tree_ops, a64_teardown_leaf_cb, NULL, &tctx)` → 复用 `classify_leaf_owner()` + `user_resident_validate()` + `user_resident_release()`（仅非 `USER_RESIDENT_DEVICE` 累加 `freed_rss`）→ 一次性 `mm_rss_sub(mm, tctx.freed_rss)`、断言 `mm_rss_bytes(mm) == 0`、释放 `mm->vma_list`、清零 `start_brk`/`end_brk`。

  3. 保持 `aarch64_user_mm_destroy()` 原样不变，验证 `user_mm_scan_no_leaves(root, 0)` 在正常路径零下钻、跳过 `user_vm_destroy()` 仍返回 `-EBUSY`。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="user-vm aarch64-backing-invalidation vmm-gate-suite user-vm-stack-suite"`

### Task 4：x86_64 `vmm_free_user_map_impl()` 接入 `pt_tree_teardown_user()` + M1 双架构全量回归

* **修改文件**：

  * `kernel/arch/x86_64/memory/vmm.c`

  * `hosttests/mk/memory.mk`：为以下 4 个编译 `vmm.c` 的测试组追加 `pt_tree.o`：

    * `LINK_GROUP_page-table-contract-suite`（`memory.mk:366,372`）

    * `LINK_GROUP_x86-vmm-backend`（`memory.mk:448,461`）

    * `LINK_GROUP_x86-user-stack`（`memory.mk:1082,1098`）

    * `LINK_GROUP_kasan-boundaries`（`memory.mk:1218,1249`）

* **实现要点**：

  1. 在 `vmm.c` 实现 `x86_pt_tree_ops`（`user_l0_limit = 256`，`is_table` 为 `(pte & PAGE_VALID) && !(pte & PAGE_HUGE)`，`is_l2_huge_leaf` 为 `(pte & PAGE_VALID) && (pte & PAGE_HUGE)`，`is_leaf_present` 为 `(pte & (PAGE_VALID | PAGE_PROTNONE)) != 0`）。

  2. **`x86_pt_tree_ops.free_table` 必须使用 `kfree((void *)Phy_To_Virt(table_pa))`**（对齐 `vmm.c:294,303,311,319` 现有的 `calloc`/`kfree` 分配器，**严禁调用 `free_4k_page()`**），并在 `OS01_SELFTEST` 下对 `level = 1, 2, 3` 扣减 `SCHED_FORK_RES_X86_CHILD_PT`。

  3. `vmm_free_user_map_impl(mm, pgdir)` 调用 `pt_tree_teardown_user(pgdir, &x86_pt_tree_ops, x86_on_l3_leaf, x86_on_l2_huge_leaf, &ctx)`，保留 `x86_mm_resident_take()` 与 2 MiB 大页回收逻辑；返回后外层继续执行 `kfree(pgdir)` 与 1 次 `SCHED_FORK_RES_X86_CHILD_PT` 扣减。

* **M1 门禁验证**：

  * `make PROFILE=x86_64-clang test-host`

  * `make PROFILE=x86_64-clang kernel` + `make PROFILE=aarch64-clang kernel`（零新增 warning）

  * 双架构 QEMU SMP `systest` 全量通过。

## M2：`page_log` 共享分块日志 + `pt_tree_walk_lockstep` 双树同步 `fork()`

### Task 5：新增共享模块 `page_log` 及 Hosttest

* **新增文件**：

  * `kernel/include/memory/page_log.h`

  * `kernel/memory/page_log.c`

  * `hosttests/cases/test_page_log.c`（含 `@os01-test` 注册元数据）

* **修改文件**：

  * `kernel/Makefile`（`NEUTRAL_KERNEL_C_SOURCES` 增加 `memory/page_log.c`）

  * `hosttests/mk/memory.mk`

  * `hosttests/mk/generated/test-registry.mk`（`regen-test-catalog` 自动生成）

* **实现要点**：

  1. 实现 `page_log_init()`、`page_log_push()`、`page_log_free()` 及 `PAGE_LOG_FOR_EACH` / `PAGE_LOG_FOR_EACH_REV`；

  2. 支持 `alloc_ops == NULL` 默认走 `alloc_4k_page()` / `free_4k_page()`（`Phy_To_Virt` 转换，4096B 块），以及自定义 `alloc_block`/`free_block`（供 `x86_64` 与 hosttest 使用）；

  3. 编写 `test_page_log.c` 覆盖空日志、单块/跨多块追加、正序与逆序一致性及 OOM 回滚释放。

* **验证命令**：

  * `make PROFILE=x86_64-clang regen-test-catalog check-test-catalog`

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test-page-log`

### Task 6：扩展 `pt_tree` 增加 `pt_tree_walk_lockstep()` 及 Hosttest

* **修改文件**：

  * `kernel/include/memory/pt_tree.h`

  * `kernel/memory/pt_tree.c`

  * `hosttests/cases/test_pt_tree.c`

* **实现要点**：

  1. 实现 `pt_tree_walk_lockstep(parent_root, child_root, ops, on_l3_leaf, on_l2_huge_leaf, ctx)`：父项空跳过、L2 2 MiB 叶子走 `on_l2_huge_leaf`、子表按需 `alloc_table` + `make_table_pte` + 可选 `on_child_table_created` 钩子、L3 传 `(va, &parent_l3[i3], &child_l3[i3])` 给 `on_l3_leaf`，负错误码立即中止；

  2. 扩展 `test_pt_tree.c` 覆盖按需建表、L2 2 MiB 叶子、`alloc_table` OOM、`on_child_table_created` 注入失败与失败后 `pt_tree_teardown_user` 零泄漏清理。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test-pt-tree`

### Task 7：AArch64 `user_vm_fork.c` 迁移至 `pt_tree_walk_lockstep()` + `page_log`

* **修改文件**：

  * `kernel/arch/aarch64/memory/page_table.c`、`kernel/include/arch/aarch64/vmm_backend.h`（补充 `aarch64_pt_encode_4k_leaf()` 纯编码 helper）

  * `kernel/arch/aarch64/memory/user_vm_fork.c`

  * `hosttests/mk/memory.mk`：为以下 3 个链接 `user_vm_fork.c` 的测试组追加 `page_log.o`：

    * `LINK_GROUP_user-vm`（`memory.mk:641`）

    * `LINK_GROUP_aarch64-backing-invalidation`（`memory.mk:1018`）

    * `LINK_GROUP_user-vm-stack-suite`（`memory.mk:1166`）

* **实现要点**：

  1. 删除 `struct clone_stage` 与所有 `kmalloc`/`kfree` 链表逻辑，改用 `struct page_log`（默认 4K 页分配器）存放 48B `struct a64_fork_log_entry`；

  2. 入口对 `parent_root` 和 `child_root` 各调一次 `arch_vmm_user_batch_begin(root, true, &batch)`；

  3. Phase 1 经 `pt_tree_walk_lockstep()` 直接写 `*child_pte`，经 `aarch64_pt_decode_4k_leaf()` / `aarch64_pt_encode_4k_leaf()` 处理 4 类叶子并保留 `SCHED_FORK_TEST_CLONE_A`，末尾单次 `dsb_ishst()`；

  4. Phase 2 经 `PAGE_LOG_FOR_EACH` 直接写 `*e->parent_pte = e->new_parent_pte`，末尾单次 `dsb_ishst()`；

  5. 回滚经 `PAGE_LOG_FOR_EACH_REV` 逆序恢复父 PTE、清零子 PTE，并严格保留 `first_share == true` 两步不释放语义（`user_resident_release` `2 -> 1` 再 `user_resident_cow_keep` `1 -> 0`），最后 `dsb_ishst()` + `pt_tree_teardown_user(child_root, ...)` + `page_log_free()`。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="user-vm aarch64-backing-invalidation user-vm-stack-suite vmm-gate-suite"`

### Task 8：AArch64 `user_vm_prepare_copy()` 消除 `copy_new_stage` 链表

* **修改文件**：

  * `kernel/arch/aarch64/memory/user_vm_policy.c`

* **实现要点**：

  1. 删除 `struct copy_new_stage`、`copy_new_stages_free()`、`copy_new_stages_rollback()`；

  2. Pass 3 改用 `struct page_log` 记录 `uint64_t va`（保持在 `instantiate_absent()` 成功后才 `page_log_push()`，若 push 失败立即对该 `va` 调 `leaf_remove_and_release()` 后跳转 `fail`）；

  3. `fail:` 用 `PAGE_LOG_FOR_EACH_REV` 回滚并 `page_log_free()`。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=user-vm`

### Task 9：x86_64 `sched/fork.c` 迁移至 `pt_tree_walk_lockstep()` + `page_log` + M2 双架构全量回归

* **修改文件**：

  * `kernel/arch/x86_64/sched/fork.c`

  * `hosttests/mk/sched.mk`（第 `1433` 行直接编译 `kernel/arch/x86_64/sched/fork.c` 的测试目标同步追加 `pt_tree.o` 与 `page_log.o`）

* **实现要点**：

  1. 用薄 `x86_fork_log_alloc_ops` 封装 `kmalloc(sizeof(blk) + 64 * elem_size)` + `SCHED_FORK_RES_X86_ROLLBACK_BLOCK` 计数，将 `shared`/`existing_cow`/`first_cow` 切换到 `struct page_log`，删除私有 `x86_fork_log_block` 实现；

  2. 将 4 层嵌套 `l4/l3/l2/l1` 循环切换为 `pt_tree_walk_lockstep()`，通过 `on_l2_huge_leaf` 与 `on_child_table_created` 精确保留 `SCHED_FORK_TEST_CLONE_A` 及全部 `SCHED_FORK_TEST_X86_*` 注入点；

  3. 保持 `x86_fork_rollback_mm()` 五步顺序不变。

* **M2 门禁验证**：

  * `make PROFILE=x86_64-clang test-host`

  * `make PROFILE=x86_64-clang kernel` + `make PROFILE=aarch64-clang kernel`

  * 双架构 QEMU SMP `systest` 全量通过。

## M3：根页表 $O(1)$ 无锁元数据 + PMM `subpage_pool` $O(1)$ 索引

### Task 10：共享 `mm_t` 增加 `arch_asid`

* **修改文件**：

  * `kernel/include/sched/task.h`

* **实现要点**：

  1. 在 `bool maps_edit_active;` 与 `uint64_t resident_bytes;` 之间的 7B 对齐空洞增加 `uint16_t arch_asid;`；

  2. 加 `_Static_assert` 确认 `sizeof(mm_t)` 与改造前一致（零增长）。

### Task 11：PMM `PMMngr.lowest_ram`、`PG_SubpagePool` $O(1)$ 定位与 Slot 0 `page_meta`

* **修改文件**：

  * `kernel/include/memory/pmm.h`

  * `kernel/memory/pmm.c`

  * `hosttests/cases/test_pmm_subpage_meta.c`（新增，含 `@os01-test` 注册元数据）

  * `hosttests/mk/memory.mk`

  * `hosttests/mk/generated/test-registry.mk`（`regen-test-catalog` 自动生成）

* **实现要点**：

  1. `pmm.h`：`struct Physical_Memory_Manager` 新增 `uint64_t lowest_ram;`；新增 `PG_SubpagePool (1UL << 5)`；声明 `uint32_t *pmm_4k_meta_ptr(uint64_t phys);`。

  2. `pmm.c`：

     * `pmm_init()` 将计算出的 `lowest_ram` 写入 `PMMngr.lowest_ram`；

     * `struct subpage_pool` 新增普通 `uint32_t page_meta[SUBPAGE_4K_COUNT];`（不使用 `_Atomic`），加 `_Static_assert(sizeof(struct subpage_pool) <= PAGE_4K_SIZE, ...)`；

     * 在池初始化、`alloc_4k_page_in_range()` 分配、`free_4k_page()` 释放三处清零 `page_meta[slot]`（同时清零 `cow_count[slot]`）；

     * **消除位图数据竞争**：在 `alloc_4k_page_in_range()` 与 `free_4k_page()`（均持有 `subpage_lock`）中，对 `pool->bitmap[word]` 的修改统一改为 `__atomic_store_n(&pool->bitmap[word], new_val, __ATOMIC_RELEASE)`；

     * 初始化新池后执行 `__atomic_store_n(&pg->attribute, pg->attribute | PG_SubpagePool, __ATOMIC_RELEASE)`；

     * 实现 `pmm_subpage_pool_lookup(uint64_t phys)`（五步空洞安全校验：`pages_struct == NULL` 回退链表、`base_pa >= lowest_ram`、`idx < pages_size`、`zone_struct != NULL && phy_address == base_pa`、`PG_SubpagePool` 原子读）；

     * `find_pool_locked()`、`free_4k_page()`、`pmm_cow_acquire()`、`pmm_cow_release()` 切到 `pmm_subpage_pool_lookup()`；

     * 实现 `pmm_4k_meta_ptr(uint64_t phys)`：校验 4K 对齐、`slot != 0`，并以 `__atomic_load_n(&pool->bitmap[slot / 64], __ATOMIC_ACQUIRE)` 无锁校验该槽位已分配（调用方须持有该页所有权/生命周期引用，确保不会与 `free_4k_page()` 清零 `page_meta[slot]` 并发），返回 `&pool->page_meta[slot]`，否则返回 `NULL`。

  3. 编写 `test_pmm_subpage_meta.c` 测试 $O(1)$ 定位、RAM 空洞拒绝、`pages_struct == NULL` 回退、`page_meta` 清零与非池地址返回 `NULL`。

* **验证命令**：

  * `make PROFILE=x86_64-clang regen-test-catalog check-test-catalog`

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES=test-pmm-subpage-meta`

### Task 12：AArch64 `vmm_gate.c` 切换至 `pmm_4k_meta_ptr()` 无锁 CAS 状态机

* **修改文件**：

  * `kernel/arch/aarch64/memory/vmm_gate.c`

  * `kernel/include/arch/aarch64/vmm_gate.h`（按需声明状态字位常量与内部辅助）

  * `hosttests/mock/vmm_gate_test_stubs.c` 及 `mm_quiesce` 测试桩（补充 `pmm_4k_meta_ptr()` 返回 `NULL` 走非池兜底，覆盖不链接 `pmm_production.o` 的 4 个测试组：`LINK_GROUP_page-table-install-suite`、`LINK_GROUP_aarch64-pt-suite`、`LINK_GROUP_aarch64-mmio-map-suite`、`LINK_GROUP_aarch64-mm-quiesce`）

* **实现要点**：

  1. 定义 `A64_ROOT_OWNED (1u << 31)` 与 `A64_ROOT_REF_MASK 0x7FFFFFFFu`，新增 `static uint32_t published_pool_root_count;`；

  2. 对 `pmm_4k_meta_ptr(root_pa) != NULL` 的池内根页表，按 Spec §5.3 实现全部 6 个公开 API 的无锁 CAS（`publish` 幂等返回 `true`、`acquire`/`release` 引用计数、`unpublish_local`、`is_published`、`published_root_count`）；

  3. 对 `pmm_4k_meta_ptr(root_pa) == NULL` 的非池根（`kernel_l0` 及 hosttest mock 根）保留极简静态槽位表兜底；

  4. 提供内部辅助给 `user_mm.c` 完成 `OWNED` 置位与 `A64_ROOT_OWNED | 0 -> 0` / 恢复 `0 -> A64_ROOT_OWNED` 原子 CAS。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="vmm-gate-suite aarch64-mm-quiesce aarch64-pt-suite page-table-install-suite aarch64-mmio-map-suite"`

### Task 13：AArch64 `user_mm.c` 移除 `user_mm_records` 全局链表与锁

* **修改文件**：

  * `kernel/arch/aarch64/memory/user_mm.c`

* **实现要点**：

  1. 删除 `user_mm_record_t`、`user_mm_records`、`user_mm_records_lock`；

  2. `aarch64_user_mm_create()`：写入 `mm->arch_asid = asid;`，对 `root_pa` 置 `A64_ROOT_OWNED`（非池根走静态兜底）；

  3. `aarch64_user_ttbr0_value(mm)` 与 `aarch64_user_mm_quiesce(mm)`：直接 $O(1)$ 无锁读取 `mm->pgdir` 与 `mm->arch_asid`；

  4. `aarch64_user_mm_owns_root(root)` 与 `aarch64_user_mm_root_busy(root)`：直接 $O(1)$ 无锁读状态字；

  5. **`aarch64_user_mm_destroy(mm)` 无 TOCTOU 销毁顺序**：

     1. 严格执行 `aarch64_user_mm_runtime_check()`（满足 `test_vmm_gate_suite.c:718-739` 源码审计）；

     2. **先**通过 CAS 将 `A64_ROOT_OWNED | 0` 原子跃迁为 `0`（若 `refs != 0` 直接返回 `-EBUSY`，立即阻断并发 `publish`/`acquire`/VMM 准入）；

     3. **再**执行 `user_mm_scan_no_leaves(root, 0)` 与 `user_vm_has_metadata(mm)`；若任一失败，立即 CAS 恢复 `0 -> A64_ROOT_OWNED` 并返回 `-EBUSY`；

     4. 校验全部通过后，执行 `aarch64_asid_tlbi(asid)`、`mm->arch_asid = 0`、`user_mm_free_tables(root, 0)`、`kfree(mm)`、`aarch64_asid_release_quiesced(asid)`。

* **验证命令**：

  * `make PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="vmm-gate-suite aarch64-mm-quiesce user-vm-stack-suite aarch64-backend-4k"`

### Task 14：M3 全量双架构回归 + OPI6P 真机压测对比

* **验证门禁**：

  1. `make PROFILE=x86_64-clang check-test-catalog test-host` 全量通过；

  2. `make PROFILE=x86_64-clang kernel` + `make PROFILE=aarch64-clang kernel` 零新增 warning；

  3. 双架构 QEMU SMP 启动 + `systest` 全量通过（含 `aarch64_pt_published_root_count()` 9 处断言）；

  4. OPI6P 实机热更新 `KERNEL.ELF`，跑 5 轮 `12t+15fork` + 3 轮 `16t+15fork` 与高 RSS（32 MiB / 64 MiB）`fork + exit` 基准，对比 `d33f6f5d7` 基线数据。