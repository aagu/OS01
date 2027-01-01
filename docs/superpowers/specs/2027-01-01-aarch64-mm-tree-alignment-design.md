# AArch64 内存管理去链表、复用页表树与跨架构共享层对齐设计 Spec

- **日期**：2027-01-01
- **状态**：已评审通过（Approved — Rev 3）
- **基线提交**：`master`（含 `d33f6f5d7` FIFO Ticket Spinlock + AArch64 VMM Batch 准入）
- **适用架构**：双架构协同（`kernel/memory/` 共享骨架 + `aarch64` / `x86_64` 薄架构适配）

---

## 1. 背景、实机基线与目标

在合入 FIFO Ticket Spinlock 与 AArch64 VMM Batch 准入（`d33f6f5d7`）后，Orange Pi 6 Plus（`8×Cortex-A720 + 4×Cortex-A520`，12 核 SMP）上的复现压测已完全消除 CPU hang：

| 指标 | 修复前 | 当前 `master` 基线 |
| --- | --- | --- |
| 单轮 `12t+15fork`（含 `sleep 1`） | 38～45s+（超时） | 1.62～1.97s |
| `[hang] CPU ... recovered` | 6～9+ 次 | 0 次 |
| 8 个大核 busy tick 均衡度 | `cpu8/9` 落后 ~30% | `1342..1379`（偏差 `< 2.7%`） |
| 4 个小核利用率 | 部分核长期 0 | 4 核均积极分担负载 |

上述修复解决了**并发饥饿与批次准入开销**，但从算法、数据结构与代码架构三个维度看，仍有两个显著改进空间：

1. **AArch64 仍有大量冗余链表与多趟整树遍历**：`exit()` 走 3 趟整树、`fork()` 每页 `kmalloc` 挂链表并重复下钻 4 级页表、`ttbr0`/`owns_root`/`root_publish` 依赖全局锁 + 线性扫描。
2. **双架构核心算法高度同构却分散在 `kernel/arch/`**：`x86_64`（PML4→PDPT→PD→PT）与 `aarch64`（4 KiB 粒度 L0→L1→L2→L3）的 4 级 512 叉页表树拓扑完全一致，OS01 也已在 `kernel/memory/` 建立了 `user_vm_range.c`、`user_vm_fault.c`、`user_vm_heap.c`、`user_vm_cow.c`、`user_resident.c` 的“共享核心 + `ops` 回调”架构模式。

本 Spec 分为 **M1 / M2 / M3** 三个独立可验证、可独立合入的里程碑，在不破坏任何 AArch64 VMM 门控（`test_vmm_gate_suite`）、锁序（`hosttests/cases/test_aarch64_pt_suite.c`）与双架构用户态 MM 生命周期及 selftest 契约的前提下，同步达成**去链表、复用页表树、双架构共享抽取**三大目标。

---

## 2. 跨架构复用边界：哪些抽入 `kernel/memory/`，哪些留在 `kernel/arch/`

沿用 OS01 现有 `kernel/memory/user_vm_*.c` 的抽象风格，**把拓扑与容器抽进共享层，把硬件位域与门控留在架构层**：

### 2.1 新抽出的 3 个跨架构共享模块

| 共享模块 | 路径 | 职责与替代的 `kernel/arch/` 重复逻辑 | 受益架构 | 落地阶段 |
| --- | --- | --- | --- | --- |
| **4 级页表树通用遍历器** | `kernel/memory/pt_tree.c`<br>`kernel/include/memory/pt_tree.h` | 提供 `pt_tree_teardown_user()`（单趟后序释放 4K/2M 叶子与空中间表）与 `pt_tree_walk_lockstep()`（父子双树同步 4 级遍历、2M 叶子回调与按需建表），通过薄 `struct pt_tree_ops` 解耦硬件 PTE 格式 | `aarch64` + `x86_64` | M1（teardown）<br>M2（lockstep） |
| **分块页日志** | `kernel/memory/page_log.c`<br>`kernel/include/memory/page_log.h` | 通用分块追加/正序提交/逆序回滚容器（支持默认 `alloc_4k_page` 与可选自定义块分配/释放回调以兼容 `x86_64` selftest 计数），替代 `x86_64/sched/fork.c` 的 `x86_fork_log_block`、AArch64 `user_vm_fork.c` 的 `clone_stage` 链表及 `user_vm_policy.c` 的 `copy_new_stage` 链表 | `aarch64` + `x86_64` | M2 |
| **PMM `subpage_pool` $O(1)$ 索引与通用 4K 元数据字** | `kernel/memory/pmm.c`<br>`kernel/include/memory/pmm.h`<br>`kernel/include/sched/task.h` | `PMMngr.lowest_ram` + `PG_SubpagePool`（`1UL << 5`）实现 `pmm_subpage_pool_lookup()` $O(1)$ 安全定位（含非连续 RAM 空洞校验）；Slot 0 暴露通用 `uint32_t page_meta[512]`（经 `__atomic_*` 访问，无 `<stdatomic.h>` 依赖）；`mm_t` 增加 `uint16_t arch_asid` | `aarch64` + `x86_64` | M3 |

### 2.2 明确留在 `kernel/arch/` 的内容

- **硬件 PTE 编解码与 TLB 同步原语**：`x86_pte_*`、`flush_tlb()`；AArch64 `page_table.c` / `vmm_backend.h` 提供的纯描述符编解码辅助函数（调用方不得手拼硬件位域）、`dsb_ishst()`、`aarch64_asid_tlbi()`。
- **AArch64 专属门控与锁序**：`vmm_gate.c`、`prepare_4k_root()`、`user_asid.c`、`user_mm_quiesce.c` 及 `page_table.c` 的 `pt_locks[64] -> pt_upper_lock -> tlb_sd_lock`。
- **各架构专属的 `fork()` 叶子与回滚策略**：`x86_64` 的 `VMA_IO` / `vm_shared_backing` / 2 MiB 深拷贝 / `x86_fork_rollback_mm()` 顺序，与 `aarch64` 的 `VM_NOCACHE` / `VM_BACKING` / `USER_VM_STASHED` / `VM_SHARED_REF` / `first_share` 两步不释放回滚。

### 2.3 明确不以页表树替代的结构

- **`mm->vma_list`（`kernel/memory/vm_area.c`，双架构共享）**：页表树只记录已驻留物理页，无法表达未触页区间、文件偏移 `vm_pgoff`、`VM_GROWSDOWN` 栈界与 `munmap`/`mprotect` 区间拆分。其红黑树/Maple Tree 升级独立排期。

---

## 3. M1：`pt_tree` 单趟后序回收 + AArch64 `walk_to_l3()`/`walk_to_l2()` 原子无锁快路径

### 3.1 共享层抽出：`pt_tree_teardown_user()`（`kernel/memory/pt_tree.c`）

```c
/* kernel/include/memory/pt_tree.h */
struct pt_tree_ops {
    /* 判断非叶层级（level = 0,1,2）表项是否为有效下级表描述符 */
    bool     (*is_table)(uint64_t pte, unsigned level);
    /* 判断 L2（level = 2）表项是否为 2 MiB 大页叶子（AArch64 用户态可为 NULL） */
    bool     (*is_l2_huge_leaf)(uint64_t pte);
    /* 提取非叶表项指向的下级表物理地址 */
    uint64_t (*table_pa)(uint64_t pte);
    /* 判断叶层级（level = 3）表项是否有效/需处理
     * 注意：AArch64 必须同时匹配 VALID=1 和 VALID=0 && AARCH64_PT_SOFTWARE_PROTNONE */
    bool     (*is_leaf_present)(uint64_t pte);
    /* 构造指向下级表的表项（M2 lockstep 建表使用，teardown 可为 NULL） */
    uint64_t (*make_table_pte)(uint64_t child_pa, unsigned level);
    /* 分配清零 / 释放 4 KiB 中间页表页 */
    uint64_t (*alloc_table)(void *ctx, unsigned level);
    void     (*free_table)(void *ctx, uint64_t table_pa, unsigned level);
    /* 可选：M2 lockstep 新建子中间表后的钩子（用于 x86_64 SCHED_FORK_TEST_CLONE_A） */
    int      (*on_child_table_created)(void *ctx, unsigned level, uint64_t child_pa);
    /* 批量写清零或建表后的内存屏障（AArch64: dsb_ishst; x86_64: compiler barrier） */
    void     (*sync_stores)(void *ctx);
    /* 用户空间顶层 L0/PML4 扫描上限（256 对应低半区 128 TiB） */
    uint16_t  user_l0_limit;
};

/* 回调接收槽位指针 *pte_slot，回调执行完后再由遍历器确保清零，
 * 以兼容 x86_mm_resident_take() 内部重读槽位的契约。 */
typedef void (*pt_tree_teardown_leaf_fn)(void *ctx, uint64_t va, uint64_t *pte_slot);

void pt_tree_teardown_user(uint64_t *root,
                           const struct pt_tree_ops *ops,
                           pt_tree_teardown_leaf_fn on_l3_leaf,
                           pt_tree_teardown_leaf_fn on_l2_huge_leaf,
                           void *ctx);
```

**核心算法与契约**：
1. 单趟后序遍历 `L0 (0..user_l0_limit-1) → L1 → L2 → L3`；
2. 在 L2 层：若 `ops->is_l2_huge_leaf && ops->is_l2_huge_leaf(l2[i2])`，调用 `on_l2_huge_leaf(ctx, va, &l2[i2])`，随后确保 `l2[i2] = 0`，不进入 L3；
3. 在 L3 层：若 `ops->is_leaf_present(l3[i3])`，**先调用 `on_l3_leaf(ctx, va, &l3[i3])`，回调返回后再确保 `l3[i3] = 0`**；
4. 扫完 L3 后置 `l2[i2] = 0` 并调用 `ops->free_table(ctx, l3_pa, 3)`；回溯时依次释放 L2（`level=2`）与 L1（`level=1`）并清零父槽位；
5. **不释放 `root` 自身**，整树结束后调用一次 `ops->sync_stores(ctx)`。

**双架构接入**：
- **AArch64（`user_vm_destroy`）**：
  - 入口调用一次 `arch_vmm_user_batch_begin(root, true, &batch)`；
  - `a64_pt_tree_ops.is_leaf_present(pte)` 必须同时匹配 `VALID=1` 及 `VALID=0 && AARCH64_PT_SOFTWARE_PROTNONE`（`USER_VM_STASHED`）；
  - `on_l3_leaf` 通过 `page_table.c`/`vmm_backend.h` 解码叶子后，**复用现有 `classify_leaf_owner()` + `user_resident_release()`**，确保 `VM_NOCACHE` 不扣减 `mm_rss`、`VM_BACKING` 不释放物理页但扣减 `mm_rss`、`USER_VM_STASHED` 与普通匿名页按独占/CoW 正确释放并累加 `freed_rss`；
  - 结束后一次性 `mm_rss_sub(mm, tctx.freed_rss)`、断言 `mm_rss_bytes(mm) == 0`、释放 `mm->vma_list`；
  - `aarch64_user_mm_destroy()` 保持不变：正常路径下 `user_mm_scan_no_leaves(root, 0)` 仅扫已清零的 L0（512 项，零下钻），直接通过；跳过 `user_vm_destroy()` 直接调用仍可靠返回 `-EBUSY`，100% 满足 `test_vmm_gate_suite.c` 的源码审计。
- **x86_64（`vmm_free_user_map_impl`）**：
  - 接入 `pt_tree_teardown_user(pgdir, &x86_pt_tree_ops, x86_on_l3_leaf, x86_on_l2_huge_leaf, &ctx)`：`on_l3_leaf` 在槽位清零前调用 `x86_mm_resident_take()`；`on_l2_huge_leaf` 处理 `pmde & PAGE_HUGE`；`free_table` 在 `level=1,2,3` 均扣减 `SCHED_FORK_RES_X86_CHILD_PT`；
  - 外层在 `pt_tree_teardown_user()` 返回后继续负责 `kfree(pgdir)` 与对应的 1 次 `SCHED_FORK_RES_X86_CHILD_PT` 扣减。

### 3.2 AArch64 `walk_to_l3()` / `walk_to_l2()` 原子无锁快路径（`kernel/arch/aarch64/memory/page_table.c`）

- **发布端配对**：`ensure_child_table()`（同时服务 `walk_to_l2()` 与 `walk_to_l3()`）在分配清零新表页并执行 `dsb_ishst()` 后，改用 `__atomic_store_n(&parent[index], encode_table_desc(pa), __ATOMIC_RELEASE)` 取代普通赋值；
- **读取端快路径**：`walk_to_l3()`（及 `walk_to_l2()`）先用 `__atomic_load_n(&l0[i0], __ATOMIC_ACQUIRE)` / `__atomic_load_n(&l1[i1], __ATOMIC_ACQUIRE)` 读取已有表项；命中有效表描述符时**不获取全局 `pt_upper_lock`**；仅当 `alloc == true` 且缺表时进入慢路径获取 `pt_upper_lock` 执行 double-check 与 `ensure_child_table()`；
- **静态扫描合规**：保留慢路径 `pt_lock_for(root, l2) -> pt_upper_lock -> tlb_sd_lock` 锁序；注意 `hosttests/cases/test_aarch64_pt_suite.c:1189-1255` 的源码扫描仅剥离 `/* ... */` 块注释，新增代码与 `//` 行注释均不引入禁用符号。

---

## 4. M2：`page_log` 共享分块日志 + `pt_tree_walk_lockstep` 双树同步 `fork()`

### 4.1 共享层抽出：`struct page_log`（`kernel/memory/page_log.c`）

```c
/* kernel/include/memory/page_log.h */
struct page_log_block {
    struct page_log_block *next;
    struct page_log_block *prev;
    uint32_t count;
    uint32_t _pad;
    uint8_t  data[];  /* 8 字节对齐 */
};

struct page_log_alloc_ops {
    void *(*alloc_block)(void *ctx, size_t *bytes_out);
    void  (*free_block)(void *ctx, void *blk);
};

struct page_log {
    struct page_log_block *head;
    struct page_log_block *tail;
    const struct page_log_alloc_ops *alloc_ops; /* NULL 时默认使用 alloc_4k_page/free_4k_page */
    void    *alloc_ctx;
    uint32_t entry_size;
    uint32_t cap_per_block;
    uint64_t total_count;
};

void  page_log_init(struct page_log *log, uint32_t entry_size,
                    const struct page_log_alloc_ops *alloc_ops, void *alloc_ctx);
void *page_log_push(struct page_log *log);
void  page_log_free(struct page_log *log);
/* 提供正序提交与逆序回滚遍历宏：PAGE_LOG_FOR_EACH / PAGE_LOG_FOR_EACH_REV */
```

- **AArch64 `user_vm_fork.c`**：默认 4 KiB 页分配器（每块 4096B 装 84 条 48B `a64_fork_log_entry`，**0 次 `kmalloc`**），删除 `clone_stage` 链表；
- **AArch64 `user_vm_policy.c`（`user_vm_prepare_copy`）**：删除 `copy_new_stage` 链表，改为 `struct page_log`（保持在 `instantiate_absent()` 成功后才 `page_log_push`）；
- **x86_64 `sched/fork.c`**：`shared` / `existing_cow` / `first_cow` 切换为 `struct page_log`，通过薄 `x86_fork_log_alloc_ops` 保留 `kmalloc(sizeof(blk) + 64 * elem_size)` 与 `SCHED_FORK_RES_X86_ROLLBACK_BLOCK` selftest 计数，删除私有 `x86_fork_log_block` 实现。

### 4.2 共享层抽出：`pt_tree_walk_lockstep()`（`kernel/memory/pt_tree.c`）

```c
typedef int (*pt_tree_lockstep_leaf_fn)(void *ctx, uint64_t va,
                                        uint64_t *parent_pte,
                                        uint64_t *child_pte);

int pt_tree_walk_lockstep(uint64_t *parent_root,
                          uint64_t *child_root,
                          const struct pt_tree_ops *ops,
                          pt_tree_lockstep_leaf_fn on_l3_leaf,
                          pt_tree_lockstep_leaf_fn on_l2_huge_leaf,
                          void *ctx);
```

- 父表项为空直接跳过；父子树非空时若子表项为空则调 `ops->alloc_table(ctx, level)`、`ops->make_table_pte()`，随后调用可选 `ops->on_child_table_created(ctx, level, child_pa)` 钩子（保留 `x86_64` `SCHED_FORK_TEST_CLONE_A`）；
- 在 L2 层支持 `on_l2_huge_leaf`（保留 `x86_64` 2 MiB 深拷贝及其后注入点）；
- 在 L3 层传入 `(va, &parent_l3[i3], &child_l3[i3])` 给 `on_l3_leaf`；任一回调返回负错误码即刻中止。

### 4.3 AArch64 `user_vm_fork.c` 接入与严格约束

1. **描述符编解码边界**：在 `page_table.c` / `vmm_backend.h` 提供纯编码/解码 helper（`aarch64_pt_decode_4k_leaf()`、`aarch64_pt_encode_4k_leaf()`），`user_vm_fork.c` 不直接手拼硬件 PTE 位域；
2. **准入**：入口对 `parent_root` 和 `child_root` 各做一次 `arch_vmm_user_batch_begin(root, true, &batch)`；
3. **Phase 1**：调用 `pt_tree_walk_lockstep()`，保持 `VM_NOCACHE` 跳过、`VM_BACKING` 直接复制、`USER_VM_STASHED` 与匿名页按 `VM_SHARED_REF` 判定 `first_share` 调 `pmm_cow_acquire()`、保留 `SCHED_FORK_TEST_CLONE_A`；末尾单次 `dsb_ishst()`；
4. **Phase 2**：`PAGE_LOG_FOR_EACH` 直接写 `*e->parent_pte = e->new_parent_pte`（**0 次 4 级重走**），末尾单次 `dsb_ishst()`；
5. **Phase 3（Publish & 两步不释放精确回滚）**：`PAGE_LOG_FOR_EACH_REV` 逆序恢复 `*e->parent_pte`、清零 `*e->child_pte`；对 `COW_ACQUIRED` 条目严格保留 `first_share == true` 两步不释放语义（`user_resident_release` `2 -> 1` 再 `user_resident_cow_keep` `1 -> 0`），随后 `dsb_ishst()`、`pt_tree_teardown_user(child_root, ...)` 与 `page_log_free()`。

### 4.4 x86_64 `sched/fork.c` 同步对齐

`kernel/arch/x86_64/sched/fork.c` 迁移至 `pt_tree_walk_lockstep()` + `struct page_log`，完整保留 `SCHED_FORK_TEST_CLONE_A` / `X86_EXISTING_COW` / `X86_FIRST_COW` / `X86_BEFORE_PUBLISH`，并且 `x86_fork_rollback_mm()` 严格保持五步顺序（恢复 `first_cow` → 单次 `flush_tlb()` → 释放 `first_cow` + `cow_keep` → 清理 `existing_cow` → `vma_free_all` + `vmm_free_user_map`）。

---

## 5. M3：根页表 $O(1)$ 无锁元数据（与共享 PMM `subpage_pool` $O(1)$ 索引协同）

### 5.1 共享层改造 1：`mm_t.arch_asid`（`kernel/include/sched/task.h`）

在 `mm_t` 的 `bool maps_edit_active` 与 `uint64_t resident_bytes` 之间的 7B 自然对齐空洞中插入 `uint16_t arch_asid;`（`sizeof(mm_t)` **零增长**，加 `_Static_assert` 验证），使 AArch64 `aarch64_user_ttbr0_value(mm)` 与 `aarch64_user_mm_quiesce(mm)` 变为 **$O(1)$ 无锁直读**。

### 5.2 共享层改造 2：PMM `subpage_pool` $O(1)$ 安全定位 + Slot 0 通用元数据（`kernel/memory/pmm.c`）

1. **`PMMngr.lowest_ram` 与 `PG_SubpagePool = (1UL << 5)`**：
   - 在 `struct Physical_Memory_Manager` 持久化保存 `uint64_t lowest_ram;`；
   - `alloc_4k_page_in_range()` 初始化新池后以 `__atomic_store_n(&pg->attribute, pg->attribute | PG_SubpagePool, __ATOMIC_RELEASE)` 标记；
   - `pmm_subpage_pool_lookup(uint64_t phys)` 依次执行：`PMMngr.pages_struct == NULL` 回退链表 → `base_pa >= PMMngr.lowest_ram` → `idx < PMMngr.pages_size` → `pg->zone_struct != NULL && pg->phy_address == base_pa` → `(__atomic_load_n(&pg->attribute, __ATOMIC_ACQUIRE) & PG_SubpagePool) != 0` → 返回 `(struct subpage_pool *)Phy_To_Virt(base_pa)`；
   - 双架构 `find_pool_locked()` / `free_4k_page()` / `pmm_cow_acquire()` / `pmm_cow_release()` 同步切到 $O(1)$ 定位。
2. **Slot 0 通用 4K 页元数据数组（无 `_Atomic`）**：
   - 在 `struct subpage_pool` 新增普通 `uint32_t page_meta[SUBPAGE_4K_COUNT];`（`3168 <= 4096` 字节，加 `_Static_assert`），在池初始化、分配、释放三处统一清零；
   - 提供 `uint32_t *pmm_4k_meta_ptr(uint64_t phys)`，所有并发读写均经 `__atomic_*` 内建原语完成。

### 5.3 AArch64 `user_mm.c` + `vmm_gate.c` 全量公开 API $O(1)$ 无锁映射

利用 `pmm_4k_meta_ptr(root_pa)` 编码 `A64_ROOT_OWNED (1u << 31) | refs (0x7FFFFFFFu)`，并维护 `static uint32_t published_pool_root_count;`（`0 -> >0` 加一、`>0 -> 0` 减一）：

| 公开 API | 状态字 CAS 语义 | 契约保证 |
| --- | --- | --- |
| `aarch64_user_mm_create()` | 初始化 `meta = A64_ROOT_OWNED`（`refs = 0`），写 `mm->arch_asid` | 取代 `user_mm_records` 插入 |
| `aarch64_user_mm_owns_root(root)` | `(__atomic_load_n(meta, ACQUIRE) & A64_ROOT_OWNED) != 0` | $O(1)$ 无锁 |
| `aarch64_user_mm_root_busy(root)` | `(__atomic_load_n(meta, ACQUIRE) & A64_ROOT_REF_MASK) != 0` | $O(1)$ 无锁 |
| `aarch64_pt_root_publish(root_pa)` | **幂等**：若 `(old & REF_MASK) != 0` 直接返回 `true`（不改 `refs`）；若 `== 0` 则 CAS 置 `refs = 1` 并 `published_pool_root_count++` | 严格满足 `test_aarch64_mm_quiesce.c:215-216` 幂等语义 |
| `aarch64_pt_root_acquire(root_pa)` | **引用计数**：CAS `refs++`（溢出检查 `REF_MASK`）；仅 `old_refs == 0` 时 `published_pool_root_count++` | 与原 `published_slots` 语义一致 |
| `aarch64_pt_root_release(root_pa)` | **引用计数**：若 `old_refs > 0` 则 CAS `refs--`；仅 `old_refs == 1` 时 `published_pool_root_count--` | 与原 `published_slots` 语义一致 |
| `aarch64_pt_root_unpublish_local(root_pa)` | 无条件 CAS 将 `refs` 清零；若 `old_refs > 0` 则 `published_pool_root_count--` | 保持本地撤销语义 |
| `aarch64_pt_root_is_published(root)` | `(__atomic_load_n(meta, ACQUIRE) & A64_ROOT_REF_MASK) != 0` | $O(1)$ 无锁 |
| `aarch64_pt_published_root_count()` | 返回 `static_fallback_published_count + __atomic_load_n(&published_pool_root_count, ACQUIRE)` | 100% 满足 9 个 selftest 活跃根数量断言 |
| `aarch64_user_mm_destroy(mm)` | 在 `aarch64_user_mm_runtime_check()` 后，CAS 将 `A64_ROOT_OWNED | 0` 跃迁为 `0`（`refs != 0` 返回 `-EBUSY`），杜绝 TOCTOU | 保留 `user_mm_scan_no_leaves`、`-EBUSY` 与 `test_vmm_gate_suite` 源码审计 |

非池根（静态内核根 `kernel_l0` 及 hosttest `aligned_alloc` mock 根）自动回退到极简静态槽位表。

---

## 6. 复杂度、内存开销与代码复用收益汇总

设进程常驻 4 KiB 页数为 $N$、活跃进程数为 $P$、CPU 核数为 $C$、已分配 2 MiB `subpage_pool` 数为 $M$：

| 热点操作 / 维度 | 当前 `master` | M1+M2+M3 优化后 | 共享层复用情况 |
| --- | --- | --- | --- |
| AArch64 `walk_to_l3`/`l2`（已有 L0/L1） | 全局 `pt_upper_lock` 串行 | 无锁原子读 | AArch64 `page_table.c` |
| `exit()` 进程销毁 | 3 趟整树 + $N$ 次 4 级重走 + $N$ 次 `dsb` | **1 趟后序整树** + 1 次 `dsb` | **双架构共用 `pt_tree_teardown_user()`** |
| `fork()` 地址空间复制 | $N$ 次 `kmalloc`/`kfree` + $3N$ 次 4 级下钻 + $2N$ 次 `dsb` | **0 次 `kmalloc`**（AArch64 $N/84$ 块 4K 日志）+ 1 趟双树同步遍历 + 2 次 `dsb` | **双架构共用 `pt_tree_walk_lockstep()` + `page_log`** |
| `ttbr0_value` / `quiesce` | 全局锁 + $O(P)$ 链表扫描 | **$O(1)$ 无锁**（`mm->arch_asid`） | 共享 `mm_t` 字段（未来 x86 PCID 复用） |
| `owns_root` / `root_busy` / `root_publish/acquire/release` | 全局锁 + $O(P)$ / $O(C)$ 线性扫描 | **$O(1)$ 无锁 CAS**（`subpage_pool` Slot 0） | 共享 `pmm_4k_meta_ptr()` |
| `pmm_cow_*` / `free_4k_page` 池查找 | `subpage_lock` 下 $O(M)$ 链表遍历 | **$O(1)$ 直接映射**（`PG_SubpagePool`） | **双架构共享 `kernel/memory/pmm.c`** |

---

## 7. 分阶段验证矩阵与合入策略

每个里程碑独立成 PR / Patch 集，必须全量通过后再推进下一阶段：

1. **新增共享层单元测试（Hosttests）**：`test_pt_tree`、`test_page_log`、`test_pmm_subpage_meta`；
2. **既有门控与回归 Hosttests（零回归）**：`test_vmm_gate_suite`、`hosttests/cases/test_aarch64_pt_suite.c`、`test_aarch64_backend_4k`、`test_aarch64_mm_quiesce`、`test_user_vm_stack_suite`、`test_user_mm`、`test_user_vm`、`test_aarch64_backing_invalidation`；
3. **双架构编译与 QEMU SMP 验证**：`make ARCH=x86_64` + `make ARCH=aarch64` 零新增 warning + 双架构 QEMU SMP `systest` 全量通过；
4. **OPI6P 真机对比压测（M1/M2/M3 逐阶段对比）**：复用 5 轮 `12t+15fork` + 3 轮 `16t+15fork` 压测，补充高 RSS（32 MiB / 64 MiB）`fork + exit` 延迟基准。

---

## 8. 非目标与风险边界

- **非目标**：不改动 `mm->vma_list` 链表结构、不引入用户态 2 MiB 透明大页、不重写 ASID epoch rollover。
- **核心风险与缓解**：已在 §3–§5 通过显式契约闭环。