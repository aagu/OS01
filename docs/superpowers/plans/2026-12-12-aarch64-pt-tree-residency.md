# AArch64 页表树常驻态收敛（移除 `mm->resident_list`）实现计划

> **设计规格基准**：`docs/superpowers/specs/2026-12-12-aarch64-pt-tree-residency-design.md`（子代理评审 `APPROVE`）
> **架构与工程红线**：
>
> * `kernel/arch/aarch64/make.config` 强制 `-Wframe-larger-than=512`（`aarch64_pt_walk_4k` 严禁递归与大结构体上栈）；
>
> * 构建路径不可含 `=` 字符，所有 `make` 均带 `TMPDIR=/tmp`；
>
> * 保持 `x86_64` 与 `struct boot_context` ABI 零回归（仅删 `x86_64/sched/fork.c:317` 废弃初始化）；
>
> * 每个 Task 遵循 TDD 节奏（先补/更新失败单测 → 实现最小正确代码 → 跑通本步宿主测试与交叉编译门禁 → 独立提交），确保任意中间提交均可编译且对应测试通过。

## 任务总览与依赖顺序

| Task | 范围与主要产物 | 依赖 | 独立验收命令 | 
| ----- | ----- | ----- | ----- | 
| **Task 1** | M3 页表 4-bit 软件位（bit `[58:55]`）编码、统一 `validate_leaf_sw()`、`PROT_NONE` 透传修复与语义头校验 | 无 | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_pt_software_bits test_vmm_semantic_header"` | 
| **Task 2** | M3 层迭代式 4 级页表遍历器 `aarch64_pt_walk_4k` 与 `test_smp_starting_gate`（`k_page_table_entries[]`）登记 | Task 1 | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_pt_software_bits test_aarch64_pt_locks test_smp_starting_gate"` | 
| **Task 3** | `vmm_backend.c` & `user_vm_leaf.c` 4-bit 软件位透传、`arch_vmm_walk_4k`（`via_prepare = 1`）/ `arch_user_vm_walk`、`aarch64_user_vm_replace_cow` 契约更新与 `user_vm_runtime` Mock 适配 | Task 1, Task 2 | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_aarch64_backend_4k test_smp_starting_gate"` | 
| **Task 4** | 内核策略层原子切换：`user_vm_policy.c` + `user_vm_fork.c` 同步脱离 `resident_list`（`classify_leaf_owner`、`arch_user_vm_walk`、防下溢 `invalidate_backing`、`copy_new_stage`、6 处 COW 精确断言、`PROT_NONE → RX` I-cache 同步、强制空子根校验与 `st->child_mapped` / `mm_rss_add` 配对） | Task 3 | `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel`（零告警） | 
| **Task 5** | 宿主单测与内核 EL0 自测迁移（`test_user_vm`、`test_aarch64_user_image_stack`、`test_aarch64_backing_invalidation`、`kernel/selftest/test_aarch64_user_fork_cow.c`）与新边界用例补齐 | Task 4 | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_user_vm test_aarch64_user_image_stack test_aarch64_backing_invalidation"` | 
| **Task 6** | 彻底删除 `mm->resident_list`、`user_vm_page_t`、`enum user_vm_page_share`、`aarch64_user_resident_take`、`aarch64_user_vm_test_note_*` 与全仓残留引用（含 `x86_64/sched/fork.c`、`user_vm_runtime.h`、`arch_fork_validate`） | Task 5 | `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_arch_fork_validate test_user_vm test_aarch64_user_image_stack test_aarch64_backing_invalidation"` + 全仓 `grep` 为零 | 
| **Task 7** | 全量宿主测试、双架构全平台构建（`x86_64-clang` + `aarch64-clang` 三平台 `kernel validate-uefi`）、QEMU `MODE=systest` 与 `MODE=el0-selftest` 完整回归门禁 | Task 1–6 | 全量门禁退出码 0 | 

## Task 1：M3 页表 4-bit 软件位编码与 `PROT_NONE` 透传修复

**涉及文件**：

* 修改：`kernel/include/arch/aarch64/vmm_backend.h`

* 修改：`kernel/include/arch/aarch64/page_table.h`

* 修改：`kernel/arch/aarch64/memory/page_table.c`

* 修改：`hosttests/cases/test_aarch64_pt_software_bits.c`

* 修改：`hosttests/cases/test_vmm_semantic_header.c`

**具体步骤**：

1. **头文件常量定义**：

   * 在 `kernel/include/arch/aarch64/vmm_backend.h:34–36` 新增 `AARCH64_PT_SOFTWARE_SHARED (1UL << 57)` 与 `AARCH64_PT_SOFTWARE_BACKING (1UL << 58)`；

   * 在 `vmm_backend.h:56–58` 新增 `VM_SHARED_REF (1UL << 8)` 与 `VM_BACKING (1UL << 9)`；

   * 更新 `kernel/include/arch/aarch64/page_table.h:129–147` 软件位契约注释。

2. **先更新/补充宿主单测（TDD Red）**：

   * 在 `hosttests/cases/test_vmm_semantic_header.c:40–42, 99–101` 增加 `VM_SHARED_REF` / `VM_BACKING` 位唯一性断言；

   * 在 `hosttests/cases/test_aarch64_pt_software_bits.c:542–545` 将 `test_user_leaf_sets_ng_and_kernel_leaf_stays_global` 改为传入 `AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW`；

   * 新增 4-bit 软件位真值表用例：验证合法组合（`SHARED`、`SHARED|COW`、`PROTNONE|SHARED`、`BACKING`、`PROTNONE|BACKING`）的 `map/query/replace/unmap` 透传，验证非法组合（裸 `COW`、`COW|PROTNONE`、`COW|USER_RW`、`COW|EXEC`、`BACKING|SHARED`、`BACKING|KERNEL`、`DEVICE|sw`、`NORMAL_NC|sw`）全部返回 `AARCH64_PT_EINVAL`，验证 `RO/X → RO/X|SHARED` 与 `PROTNONE → PROTNONE|SHARED` 走原子替换（`atomic_replace` 计数递增、不走 BBM），验证 `VALID ↔ PROTNONE` 走 BBM。

3. **实现 `page_table.c` 统一校验与透传（TDD Green）**：

   * 扩展 `AARCH64_PT_SW_ALLOWED_MASK`（`page_table.c:128–129`）为 4 位掩码；

   * 抽取 `static int validate_leaf_sw(uint32_t perm, uint64_t sw)`：

     * `sw & ~AARCH64_PT_SW_ALLOWED_MASK` → `AARCH64_PT_EINVAL`；

     * `sw & AARCH64_PT_SOFTWARE_PROTNONE` 分支：仅允许 `sw ∈ {PROTNONE, PROTNONE|SHARED, PROTNONE|BACKING}`，跳过 `perm` 内核/用户态互斥检查；

     * `VALID = 1` 分支：严格执行 Spec §2.2 规则 3–5（含 `AARCH64_PT_NORMAL_NC` 要求 `sw == 0`）；

   * 在 `build_leaf_desc()`（`455–470` 行）、`decode_perm()`（`408–444` 行）、`read_leaf()`（`739–742` 行）统一调用 `validate_leaf_sw()`；

   * `build_leaf_desc()` 的 `PROTNONE` 分支输出 `(pa & AARCH64_PT_PA_MASK) | (sw & AARCH64_PT_SW_ALLOWED_MASK)`；

   * 修复 `aarch64_pt_query_4k_ext()`（`861` 行）、`aarch64_pt_unmap_4k_ext()`（`905` 行）、`aarch64_pt_replace_4k()`（`978` 行）提取并透传完整 `desc & AARCH64_PT_SW_ALLOWED_MASK`。

4. **验收**：

   ```
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_aarch64_pt_software_bits test_vmm_semantic_header"
   
   ```

## Task 2：M3 层迭代式 4 级页表遍历原语 `aarch64_pt_walk_4k`

**涉及文件**：

* 修改：`kernel/include/arch/aarch64/page_table.h`

* 修改：`kernel/arch/aarch64/memory/page_table.c`

* 修改：`hosttests/cases/test_smp_starting_gate.c`

* 修改：`hosttests/cases/test_aarch64_pt_software_bits.c`

**具体步骤**：

1. **声明 M3 遍历 API**：按 Spec §3.1 在 `page_table.h` 声明 `aarch64_pt_leaf_cb_t` 与 `aarch64_pt_walk_4k`。

2. **实现 `aarch64_pt_walk_4k()`（`page_table.c`）**：

   * 首条语句调用 `vmm_gate_check()`；

   * 校验 `root_valid(root)`、`cb != NULL`、`start_va`/`end_va` 4 KiB 对齐、`start_va <= end_va`、落在低半区 `[0, AARCH64_PT_VA_LIMIT_LO)`；`start_va == end_va` 返回 `AARCH64_PT_OK`；

   * 4 层显式迭代（`l0`/`l1`/`l2`/`l3`，总栈帧 < 160 B），空 L0/L1/L2 槽位直接跳过整个对齐子树，遇 L1/L2 块描述符返回 `AARCH64_PT_ECONFLICT`；

   * 读取每个 L3 槽位时短时持 `pt_lock_for(root_pa, l2)` 解码 `(pa, perm, sw, stashed)`，**释放锁后再调用 `cb(va, pa, perm, sw, stashed, ctx)`**；

   * `cb` 返回非 `0` 时立即停止并原样透传返回值（`< 0` 为错误，`> 0` 为早停信号）。

3. **登记静态审计与单测**：

   * 在 `hosttests/cases/test_smp_starting_gate.c:457–485` 的 `k_page_table_entries[]` 登记 `aarch64_pt_walk_4k`；

   * 在 `test_aarch64_pt_software_bits.c` 新增 `aarch64_pt_walk_4k` 单测：覆盖空树、跨 L2 稀疏子树剪枝、升序 VA 校验、`PROT_NONE | SHARED` / `PROT_NONE | BACKING` 叶子透传、回调内执行 `aarch64_pt_unmap_4k_ext` / `replace_4k` 重入安全、早停（返回正数）与错误中止（返回负数）。

4. **验收**：

   ```
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_aarch64_pt_software_bits test_aarch64_pt_locks test_smp_starting_gate"
   
   ```

## Task 3：`vmm_backend.c` / `user_vm_leaf.c` 契约闭环、`walk_4k` 封装与 Mock 适配

**涉及文件**：

* 修改：`kernel/include/arch/aarch64/vmm_backend.h`

* 修改：`kernel/arch/aarch64/memory/vmm_backend.c`

* 修改：`kernel/include/arch/aarch64/user_vm_leaf.h`

* 修改：`kernel/arch/aarch64/memory/user_vm_leaf.c`

* 修改：`hosttests/cases/test_smp_starting_gate.c`

* 修改：`hosttests/cases/test_aarch64_backend_4k.c`

* 修改：`hosttests/mock/user_vm_runtime.h`

* 修改：`hosttests/mock/user_vm_runtime.c`

**具体步骤**：

1. **更新 `vmm_backend.c` 全部权限编解码与门控**：

   * `check_vm_flags()`（`133–146` 行）：`known` 纳入 `VM_SHARED_REF | VM_BACKING`；移除原 `146` 行 `(vm & VM_COW) && !(vm & VM_WRITE)`，按 Spec §2.3.2 #1 实现精确校验；

   * `vm_to_sw()`（`115–130` 行）：增加 `VM_SHARED_REF` / `VM_BACKING` 映射；

   * `perm_to_vm()`（`154–182` 行）：**当 `sw & AARCH64_PT_SOFTWARE_PROTNONE` 时直接构造 `VM_PROTNONE | [VM_SHARED_REF | VM_BACKING]` 并提前 `return`**（避免落入第 `172` 行误置 `VM_NO_EXEC`）；常规路径映射 `SW_SHARED → VM_SHARED_REF`、`SW_BACKING → VM_BACKING`；

   * `user_perm_legal()`（`310–315` 行）与 `user_update_perm_legal()`（`321–324` 行）：拆分 `base` 与 `sw_vm` 按 Spec §2.3.2 #3 校验；

   * `user_map_4k()`（`354` 行）：改传 `vm_to_sw(vm)` 给 `aarch64_pt_map_4k_ext`；

   * `export_4k_result()`（`374` 行）：`AARCH64_PT_EPROT_NONE` 分支改为 `*vm_out = perm_to_vm(0, sw)`；

   * `user_update_4k()`（`400–430` 行）：`vm & VM_PROTNONE` 时传 `AARCH64_PT_USER_RO` 哨兵 `perm`；第 `425` 行直接使用 `aarch64_pt_replace_4k` 输出的 `prev_sw`：`*old_vm_out = was_stashed ? perm_to_vm(0, prev_sw) : perm_to_vm(prev_perm, prev_sw)`；

   * `aarch64_user_vm_replace_cow()`（`637, 650` 行）：前置与提交后校验更新为 `perm == AARCH64_PT_USER_RO && sw == (AARCH64_PT_SOFTWARE_SHARED | AARCH64_PT_SOFTWARE_COW)`。

2. **实现 `arch_vmm_walk_4k()`（`vmm_backend.h/c`）与 `arch_user_vm_walk()`（`user_vm_leaf.h/c`）**：

   * `arch_vmm_walk_4k` 调用 `prepare_4k_root(pgdir, true, &user)`，拒绝 `!user`（`kernel_map` 返回 `-EINVAL`），校验 `cb != NULL` 且 `[start_va, end_va) ⊆ [AARCH64_USER_MIN, AARCH64_USER_LIMIT)`，回调适配层调用已更新的 `perm_to_vm()`；

   * 在 `hosttests/cases/test_smp_starting_gate.c:494–508` 的 `k_vmm_backend_entries[]` 登记 `arch_vmm_walk_4k` 并显式设置 `via_prepare = 1`；

   * 更新 `user_vm_leaf.c:47–51` 的 `normalize_leaf()` 在 `AARCH64_PT_EPROT_NONE` 分支赋值 `out->flags = vm`，并实现 `arch_user_vm_walk()`。

3. **更新 `test_aarch64_backend_4k.c` 与 `user_vm_runtime` Mock**：

   * 更新 `test_aarch64_backend_4k.c:1121–1270` 3 个 `replace_cow` 用例，新增 `arch_vmm_walk_4k` 门控（busy root、`kernel_map` 拒绝、越界范围）与 `PROT_NONE | SHARED` / `PROT_NONE | BACKING` 往返用例；

   * 修复 `hosttests/mock/user_vm_runtime.c:399, 410, 474, 494` 的 `vm == VM_PROTNONE` 为 `(vm & VM_PROTNONE) != 0`，更新第 `439` 行 `replace_cow` 检查，新增 `arch_vmm_walk_4k` Mock 实现。

4. **验收**：

   ```
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_aarch64_backend_4k test_smp_starting_gate"
   
   ```

## Task 4：内核策略层原子切换（`user_vm_policy.c` + `user_vm_fork.c`）

> 将 `user_vm_policy.c` 与 `user_vm_fork.c` 在同一 Task 原子切换，消除 `aarch64_user_vm_resident_insert/unlink` 的中间链接断裂与“policy 停写 `resident_list` 而 fork 仍读 `resident_list`”的半迁移状态。

**涉及文件**：

* 修改：`kernel/arch/aarch64/memory/user_vm_policy.c`

* 修改：`kernel/arch/aarch64/memory/user_vm_fork.c`

**具体步骤**：

1. **重构 `user_vm_policy.c`（对照 Spec §4.1–§4.2）**：

   * 实现 `classify_leaf_owner(const struct user_vm_leaf *leaf)`、统一移除辅助函数 `leaf_remove_and_release(mm_t *mm, uint64_t *root, uint64_t va)`，以及 `user_vm_root_has_any_leaf(uint64_t *root)`（通过 `arch_user_vm_walk` 早停返回 `1`）；

   * `user_vm_init_heap()`（`594` 行）：改为校验 `mm_rss_bytes(mm) != 0 || user_vm_root_has_any_leaf(root)`；

   * `user_vm_map_image_page()`（`660–695` 行）：直接 `arch_vmm_map_4k_new` + `mm_rss_add`，删除 `user_vm_page_t` 分配；

   * `user_vm_map_io_page()`（`645–658` 行）：直接 `arch_vmm_map_user_io_4k` 并原样透传负错误码，不计 RSS；

   * `user_vm_mmap()` 设备映射回滚（`1111–1116` 行）：改为按 `[base, base + mapped * PAGE_4K_SIZE)` 调 `arch_vmm_unmap_4k`；

   * `user_vm_fault_ex()`（`1430–1490` 行）：`cand.source == USER_VM_FILL_OBJECT` 时 `map_vm |= VM_BACKING`，直接映射 + `mm_rss_add`；

   * `user_vm_cow_fault()`（`450–490` 行）：O(1) `arch_user_vm_query`；`VM_BACKING` 分支校验 `!(leaf.flags & VM_WRITE)` 与 `v->vm_shared_backing && (v->vm_flags & VMA_PROT_WRITE)`；COW 分支校验 `leaf.flags == (VM_USER_RO | VM_NO_EXEC | VM_SHARED_REF | VM_COW)`；

   * `a64_edit_protect()`（`937–982` 行）：改用 `arch_user_vm_walk`；删 `ectx.cursor`（`862, 1236, 1272, 1307, 1344, 1359` 行）与 `a64_edit_check_range` 链表扫描（`866–878` 行）；对 `VM_NOCACHE` 加 `arch_user_vm_invariant`；修复 `!(hw & VM_NO_EXEC) && ((old_vm & VM_NO_EXEC) || (old_vm & VM_PROTNONE))` I-cache 同步；

   * `a64_edit_withdraw()`、`user_vm_destroy()`、`user_vm_brk()` 收缩与尾页清零：全面改用 `arch_user_vm_walk` 与 O(1) `arch_user_vm_query`；

   * `user_vm_invalidate_backing()`（`1497–1520` 行）：遍历 `mm->vma_list` + 页单位防下溢/防溢出计算 `dead_start_va` + `arch_user_vm_walk` 移除；

   * `user_vm_range_accessible()` & `user_vm_prepare_copy()`（`1562–1810` 行）：更新全部 6 处 COW 精确匹配断言（`386, 410, 785, 1637, 1709, 1780` 行）；`struct copy_cow_stage` 改存 `(va, pa)`；Pass 3 用轻量 `struct copy_new_stage { struct copy_new_stage *next; uint64_t va; }` 精准回滚本次新建叶子与 RSS；

   * `user_vm_has_metadata()`（`703–709` 行）：返回 `!list_is_empty(&mm->vma_list) || mm_rss_bytes(mm) != 0`；

   * 移除 `resident_lookup`、`aarch64_user_vm_resident_insert`、`aarch64_user_vm_resident_unlink`、`resident_verify`、`aarch64_user_resident_take`（或保留无 `user_vm_page_t` 版本的内部辅助）。

2. **重构 `user_vm_fork.c`（对照 Spec §4.3）**：

   * 入口强制校验 `!list_is_empty(&child->vma_list) || mm_rss_bytes(child) != 0` 且强制 `arch_user_vm_walk(child_root, AARCH64_USER_MIN, AARCH64_USER_LIMIT, fail_if_any_leaf, NULL) == 0`；

   * `struct clone_stage` 移除 `user_vm_page_t *parent, *child`，改存 `va`、`pa`、`parent_leaf`、`parent_new_flags`、`is_backing`、`first_share`、`acquired`、`parent_updated`、`child_mapped`；

   * 阶段 1（Borrow）通过 `arch_user_vm_walk(parent_root, ...)` 收集，跳过 `VM_NOCACHE`，`arch_vmm_map_4k_new` 成功后**立即**执行 `st->child_mapped = true; mm_rss_add(child, PAGE_4K_SIZE);`（位于 `SCHED_FORK_TEST_CLONE_A` 与 `STASHED` 更新之前）；

   * 阶段 2（Commit）仅在 `st->parent_new_flags != st->parent_leaf.flags` 时调 `arch_vmm_update_4k` 校验并置 `st->parent_updated = true`；

   * `fail:` 回滚依次执行 `clone_unmap_children`（同步 `mm_rss_sub_checked`）→ `clone_release_refs` → `clone_restore_parent_leaves`（恢复 `st->parent_leaf.flags`）→ `clone_child_clear`（断言 `mm_rss_bytes(child) == 0`）。

3. **验收（真实 `kernel` 目标，含 `-Wframe-larger-than=512` 校验）**：

   ```
   TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=qemu-virt kernel
   
   ```

## Task 5：宿主单测与内核 EL0 自测迁移

**涉及文件**：

* 修改：`hosttests/cases/test_user_vm.c`

* 修改：`hosttests/cases/test_aarch64_user_image_stack.c`

* 修改：`kernel/selftest/test_aarch64_user_fork_cow.c`

* 修改：`hosttests/mock/user_vm_runtime.h` & `hosttests/mock/user_vm_runtime.c`

**具体步骤**：

1. 迁移 `hosttests/cases/test_user_vm.c`：

   * 将全部 143 处 `resident_list` / `user_vm_page_t` 断言与 3 处 `aarch64_user_resident_take` 调用（`3628, 3653, 3669` 行）迁移为 `arch_user_vm_query` / `arch_user_vm_walk` + `mm_rss_bytes` 校验；

   * 移除 `RESIDENT_NOTE_LOOKUP/INSERT` 用例与 `user_vm_runtime.{h,c}` 中对应 `aarch64_user_vm_test_note_*` 桩；

   * 新增边界测试用例：

     * `PROT_NONE ↔ COW` 往返（`RW → fork → PROT_NONE → RW` 必须恢复为 `RO/NX | SHARED | COW`，写缺页仍触发 COW）；

     * `PROT_NONE ↔ BACKING` 往返与 dirty 标记；

     * `PROT_NONE → RX` 触发 I-cache 同步；

     * `fork` 只读页（`.text` RO/X）首次共享与中途 OOM 回滚恢复 `sw = 0`；

     * `fork` 在 `SCHED_FORK_TEST_CLONE_A` 及 `STASHED` 更新失败时子 RSS 精确归零无下溢；

     * `fork` 与 `user_vm_init_heap` 拒绝仅含裸 IO 页（RSS = 0）的脏根；

     * `user_vm_invalidate_backing` 在 `first_dead_index < v->vm_pgoff` 与超范围时的防下溢/防溢出安全；

     * `user_vm_prepare_copy` Pass 3 中途 OOM 仅回滚本次新建页不误删已有页。

2. 迁移 `hosttests/cases/test_aarch64_user_image_stack.c`（17 处）与 `kernel/selftest/test_aarch64_user_fork_cow.c`（13 处）。

3. **验收（含 `test_aarch64_backing_invalidation`）**：

   ```
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_user_vm test_aarch64_user_image_stack test_aarch64_backing_invalidation"
   
   ```

## Task 6：彻底清理 `mm->resident_list`、`user_vm_page_t` 与全仓残留

**涉及文件**：

* 修改：`kernel/include/sched/task.h`

* 修改：`kernel/include/arch/aarch64/user_vm_policy.h`

* 修改：`kernel/include/arch/aarch64/user_vm_internal.h`

* 修改：`kernel/arch/x86_64/sched/fork.c`

* 修改：`hosttests/mock/user_vm_runtime.h`

* 修改：`hosttests/mock/arch_fork_validate/arch_fork_validate_stubs.c`

* 修改：`hosttests/cases/test_arch_fork_validate.c`

**具体步骤**：

1. 删除 `kernel/include/sched/task.h:108` 的 `list_t resident_list;` 及相关注释，并同步更新第 `121` 行注释中残留的 `USER_VM_PAGE_IO` 提及；

2. 在 `kernel/include/arch/aarch64/user_vm_policy.h` 中删除 `user_vm_page_t` 与 `enum user_vm_page_share`，精简 `enum user_vm_page_source` 仅保留 `USER_VM_PAGE_ELF` 与 `USER_VM_PAGE_STACK`；

3. 在 `kernel/include/arch/aarch64/user_vm_internal.h` 中删除 `user_vm_page_t` 前向声明、`aarch64_user_vm_resident_insert` / `aarch64_user_vm_resident_unlink`、`aarch64_user_resident_take`（`47–48` 行）以及 `aarch64_user_vm_test_note_lookup` / `aarch64_user_vm_test_note_insert`（`54–55` 行）；

4. 删除 `hosttests/mock/user_vm_runtime.h:147` 的 `list_t resident_list;`；

5. 删除 `kernel/arch/x86_64/sched/fork.c:317` 的 `list_init(&child_mm->resident_list);`；

6. 删除 `hosttests/mock/arch_fork_validate/arch_fork_validate_stubs.c:203` 的 `list_init(&mm->resident_list);` 并清理 `hosttests/cases/test_arch_fork_validate.c` 残留引用；

7. 全仓核验 `grep -rn "resident_list\|user_vm_page_t\|USER_VM_PAGE_SHARE\|aarch64_user_resident_take\|aarch64_user_vm_test_note_" kernel/ hosttests/` 输出为空。

8. **验收**：

   ```
   TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case \
     HOST_TEST_BINARIES="test_arch_fork_validate test_user_vm test_aarch64_user_image_stack test_aarch64_backing_invalidation"
   
   ```

## Task 7：全量双架构构建与 QEMU E2E 回归门禁

**验收命令（全部须退出码 0，均对齐仓库当前 `Makefile` 与 `mk/components/` 真实目标）**：

```
python3 scripts/audit_libc_api.py --audit
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang check-test-catalog test-host HOST_TEST_JOBS=4
TMPDIR=/tmp make -j4 PROFILE=x86_64-clang lib kernel.bin validate-uefi
for p in qemu-virt rpi5 dragon-q8b; do
  TMPDIR=/tmp make -j4 PROFILE=aarch64-clang AARCH64_PLATFORM=$p kernel validate-uefi
done
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=el0-selftest
TMPDIR=/tmp make -j4 PROFILE=aarch64-clang test-aarch64 MODE=systest

```

确认以下全部指标通过后方可交付：

* `test-host` 全量通过（零编译告警、零跳过异常）；

* `aarch64-clang` 三平台（`qemu-virt`、`rpi5`、`dragon-q8b`）在 `-Wframe-larger-than=512` 下零告警编译并通过 `validate-uefi`；

* `test-aarch64 MODE=el0-selftest` 实际编译并跑通迁移后的 `kernel/selftest/test_aarch64_user_fork_cow.c` 与全套 EL0 内核自测；

* `test-aarch64 MODE=systest`（`qemutests/aarch64_systest.py`）5 轮 SMP 压测全量通过。