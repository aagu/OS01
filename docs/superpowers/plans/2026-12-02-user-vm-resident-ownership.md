# 用户 VM 1 · 驻留页所有权实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**目标**　双架构用同一份叶子所有权契约归还用户驻留资源，覆盖实际跨度、保留态、安装失败和硬件同步。

**架构**　共用 `memory/user_resident` 消费已经由后端撤销并同步的叶子快照。x86_64 从旧描述符和仍在生效的 VMA 分类，aarch64 从驻留记录与 checked 叶子操作分类。各后端保留自己的锁、硬件同步和 VMA 事务。

**技术栈**　freestanding C、PMM、x86_64 CR3、aarch64 TTBR0/TLBI、宿主夹具与 QEMU。

**Spec**　[用户 VM 1 · 驻留页所有权设计](../specs/2026-12-02-user-vm-resident-ownership-design.md)

## 全局约束

- “有效叶子支持 4 KiB 与 x86_64 2 MiB，保留态使用既有 4 KiB 编码。”
- “当前仅支持 4 KiB COW 和后备，部分覆盖大页的区间操作在预检返回现有错误，保留整块。”
- “撤销、同步和释放阶段无需分配。” 公共头放 `kernel/include/memory/`，硬件描述符和 TLB 决策留在各后端。
- “x86_64 shared uaccess 保留现有逐页提交，后续页失败时先前已合法提交的后备叶子仍有效。”
- “栈粒度、位置、权限和入口 ABI 沿用现有契约。” 保留各架构当前 VMA 策略、逻辑权限、cache 属性、错误码和 root 生命周期。
- 宿主测试从仓库顶层调用。新增用例文件写 `@os01-test` 元数据，编辑对应现有链接规则并运行 `make regen-test-catalog`。将生成物随对应实现提交。

## 重点复核

- Task 2　活动批次中只有借用叶子时仍同步，否则对象 put 可能先于 TLB 同步。
- Task 2　`brk` 增长碰到保留态的外部叶子时保留旧 PA 和权限。
- Task 3　初始栈 PMD 映射成功后构造失败时，root 才是唯一归还者。
- Task 4　aarch64 写后发现旧叶子不一致时，可能已映射的新 PA 与旧引用都应保留到停机诊断。
- Task 5　x86_64 并发 truncate 扫到空槽时，仍可能是另一失效者已经清槽但尚未收到 TLB ack。

## Task 1 · 共用叶子值与一次性归还

**文件**　新增 `kernel/include/memory/user_resident.h`、`kernel/memory/user_resident.c`、`hosttests/cases/test_user_resident.c`。修改 `kernel/Makefile`、`hosttests/mk/memory.mk` 和生成目录。

**接口**

```c
enum user_resident_state { USER_RESIDENT_ABSENT = 0,
                           USER_RESIDENT_PRESENT, USER_RESIDENT_STASHED };
enum user_resident_owner { USER_RESIDENT_NO_OWNER = 0, USER_RESIDENT_EXCLUSIVE,
                           USER_RESIDENT_COW, USER_RESIDENT_BACKING,
                           USER_RESIDENT_DEVICE };
struct user_resident_leaf {
    uint64_t va, pa;
    uint32_t span;
    enum user_resident_state state;
    enum user_resident_owner owner;
};
int user_resident_validate(const struct user_resident_leaf *leaf);
int user_resident_release(struct user_resident_leaf *leaf,
                          void (*free_2m)(uint64_t pa));
int user_resident_cow_keep(uint64_t pa);
```

- [ ] 在 `test_user_resident.c` 写 `test_release_by_owner`、`test_invalid_snapshot_does_not_release`、`test_keep_last_cow_reference`。对测试 PA `0x800000` 分别断言独占 4 KiB 一次 free、独占 2 MiB 一次整块回调、COW 2→1 只有 put、1→0 为 put/free、设备和后备均零 PMM 动作。成功释放清空快照，重复调用没有动作。断言 stash 2 MiB、未对齐、未知状态/所有权及 COW/后备 2 MiB 返回 `-EINVAL` 且不调用 PMM；无整块回调时拒绝独占 2 MiB。PMM 拒绝时保持快照。原地升级 1→0 只 put；PMM 拒绝或返回非末引用时报告错误且禁止 free。
- [ ] 注册链接真实 `user_resident.c` 的夹具，PMM/整块释放只做事件记录。运行 `make regen-test-catalog`，再运行 `make test-host-case HOST_TEST_BINARIES=test_user_resident`，确认契约尚未实现时由缺失接口/符号或新断言失败。
- [ ] 实现接口。状态缺失用全零值，驻留值按实际跨度校验 VA/PA 对齐并拒绝不可表示的 VA 范围。release 只接受后端已完成同步的快照，返回 `0` 或负 errno，成功消费快照。COW 用 `pmm_cow_release` 的原子末引用结果，独占 4 KiB 用 `free_4k_page`，独占 2 MiB 调用提供的回调。cow_keep 只在调用者保证唯一持有、已完成同 PA 权限更新及同步时使用。各后端对提交期负值负责 fail-stop。aarch64 源表显式加入新 TU，x86_64 由 `memory/*.c` 收集。
- [ ] 重跑定向宿主用例及 `make check-test-catalog`，确认零失败、无生成物漂移，再提交 `mm: define user resident leaf ownership`。

## Task 2 · x86_64 实际跨度、撤销与保留态

**文件**　`kernel/arch/x86_64/memory/{vmm,vma,mmap,brk}.c`、`kernel/include/arch/x86_64/vmm.h`、`kernel/arch/x86_64/fs/elf.c`、`kernel/selftest/test_x86_intr.c`。扩展下列定向宿主用例及链接组 `hosttests/mk/{memory,sched,fs}.mk`。其中 ELF 夹具规则在 `fs.mk`，lifecycle 和 ASLR mmap 共用 `hosttests/mock/lifecycle/lifecycle_stubs.c`。一起迁移 `hosttests/mock/{brk,elf_load,fork_user_map,pranges,uwrite_cow}/` 下用到旧接口的替身，并把实际资源归还的断言链接到共用生产 TU。

**提供**　x86_64 私有头中前置声明 `struct vm_area_struct`。查询和撤销对非法叶子或 VMA 组合返回负 errno。提交者遇到这种错误时调用不可返回的不变量处理。查询和撤销可接收 NULL VMA，用于已确认由根直接持有的叶子，例如无 VMA 的映像或栈。

```c
int x86_user_resident_query(uint64_t *root, uint64_t va,
                           const struct vm_area_struct *vma,
                           struct user_resident_leaf *out);
int x86_user_resident_take(uint64_t *root, uint64_t va,
                          const struct vm_area_struct *vma,
                          struct user_resident_leaf *out, uint64_t *old_word);
void x86_user_resident_finish(struct user_resident_leaf *leaf);
_Noreturn void x86_user_resident_invariant(const char *reason);
```

- [ ] 新增 `test_user_resident_2m_span`、`test_retired_root_clears_before_release` 到真实 x86 VMM fixture。查询 PMD 基址及内部 `base + 0x1ff000` 得同一 `0x200000` 跨度。回收独占块时断言 PMD 已清且整块 free 为 1。对 VMA_IO 全块断言清后零 put/free。在 `test_user_protected_ranges.c` 通过真实区间入口测试设备/后备-only 批次有同步、相交 4 KiB 的部分大页操作为 `-EINVAL` 且无副作用、第二次撤销无释放，以及最后 VMA/对象 put 晚于同步。测试 4 KiB stash 的 restore、独占与 COW 撤销及缺失的 PROT_NONE 区域。在 `test_brk_pages.c` 加 `test_grow_rejects_foreign_stash`，断言 `-ENOMEM`、原 stash 与 break 不变、零旧页 put/free。
- [ ] 在 `pranges_stubs.c` 提供有状态的单个 PMD 模型和 fake FD device mmap 回调，由真实 `do_mmap()` 调用 commit。添加 `test_device_fixed_table_oom_preserves_owner`，让部分重叠的旧 VMA 及其后备叶子与后一段空页表共存，令 `x86_vmm_prepare_4k_range` 返回 `-ENOMEM`，断言旧 PTE、VMA 边界与对象引用不变，没有撤销、同步或 PMM 操作。再使用同一入口断言完整设备 PMD 也拒绝被 4 KiB 映射覆盖。
- [ ] 用顶层 `make test-host-case HOST_TEST_BINARIES='test_x86_vmm_backend test_user_protected_ranges test_brk_pages test_elf_load_4k test_fork_user_map test_vmm_prot_none test_process_image_lifecycle test_x86_aslr_mmap test_user_write_cow test_vmm_caller_audit'` 捕获新增断言或缺失接口的失败。
- [ ] 在 `vmm.c` 复用现有 PMD/PTE 遍历与编解码。查询归一到真实叶子基址，take 先验证后清槽并返回完整旧字（可选），缺失返回零值。用 VMA 区分设备/后备，先判冲突再按 COW 或独占分类。VMA 覆盖大页时须覆盖整个 PMD。finish 调共用 release 并提供 `page_clean` + `free_pages(..., 1)` 回调。已退休/未安装的根沿用 VMA 先清、剩余页表后清的顺序，残余 walker 从索引构造实际 VA 并清数据叶子槽后才归还，随后释放表页。保留 fork 回收计数，真实旧根匹配时才归账。
- [ ] 在 `prepare_unmap_locked` 用 query 得到对齐的真实跨度及覆盖 VMA，拒绝范围或单一 VMA 无法完整覆盖的 2 MiB 叶子。在 `mmap_dev_commit` 的表预分配前拒绝覆盖任何 2 MiB PMD。接入 `unmap_vma_leaves`、`vma_free_all`、brk 增长回滚/收缩及所有 ELF 构造回滚。活动路径按最多 32 个叶子清槽、同步、finish，尾批及仅借用批次同样同步。对旧 dirty 字按现有 VMA 页号收集，退役 VMA 引用在要求的同步后归还。brk 增长失败时用已安装的连续前缀长度计算真实 VA，沿用有界批次，避免将每页撤销快照扩成新的堆日志。增长拒绝原有 PRESENT 或 PROTNONE 叶子，保留既有失败返回值。ELF 暂存根免本地刷新。将 x86 SMP TLB 转移自测迁到新 take/finish，移除已无调用的 `x86_vmm_release_owned_4k`，同步修改其宿主替身与源码审计，保留仍有调用的底层 take 操作。
- [ ] 重跑定向宿主命令，确认所有叶子类型、错误返回及编解码通过，再提交 `x86/mm: classify and retire user resident leaves`。

## Task 3 · x86_64 安装移交与 COW 换页

**文件**　`kernel/arch/x86_64/{sched/exec.c,sched/fork.c,memory/vmm.c,memory/brk.c,memory/uaccess.c,intr/trap.c}`。扩展 `hosttests/cases/{test_x86_vmm_backend,test_x86_aslr_exec,test_fork_user_map,test_user_write_cow,test_brk_pages}.c` 及其链接夹具。沿用现有 `kernel/selftest/test_x86_fork_lifecycle.c` 回滚探针。

**消费**　Task 1 的 `user_resident_cow_keep`，Task 2 的 x86_64 resident 类型和 finish。不改 `x86_vmm_map_user_stack_2m(uint64_t *pgdir, uintptr_t pa, uintptr_t va)` 签名。

- [ ] 在真实 VMM fixture 补 `test_stack_2m_checked_failure` 和 `test_stack_2m_refuses_occupied_slot`。对 2 MiB 栈中间表分配注入 OOM，断言没有栈叶子且 caller 的块尚未释放。对占用的目标 PMD 断言 `-EEXIST` 和原页未改变。通过生产链接的 `test_x86_aslr_exec.c` 扩展 `test_spawn_stack_pmd_oom` 及已有 `test_spawn_at_random_fail_after_aslr`，分别在 checked mapper 与 AT_RANDOM 阶段注入失败。断言未发布任务、根析构调用一次、栈整块净分配为 0，并从生产构造器调用的释放路径区分未安装时 caller free、已安装时由根撤销后 free。保留 `test_exec_stack_pmd_oom_preserves_state`。
- [ ] 扩展真实 uaccess、brk 夹具并复用 QEMU fork rollback 断言。用 `test_replace_cow_order` 验证 `替换 → 本地同步 → put → 最后引用时 free`。同 PA 升级后引用 0、PTE 仍指原 PA，free 为 0。新页分配失败时旧 PTE、引用与权限保持。覆盖首次 COW 发布失败后父仍独占、已共享引用回滚减少一份、设备借用零 PMM 操作和 2 MiB 子栈独立归还。
- [ ] 跑 `make test-host-case HOST_TEST_BINARIES='test_x86_vmm_backend test_x86_aslr_exec test_elf_load_4k test_fork_user_map test_user_write_cow test_brk_pages'`，核对新增断言的预期失败。已有兼容性断言可继续通过。
- [ ] 在 checked 栈 mapper 检查对齐和用户范围，拒绝上层大页及已占用 PMD。spawn 复用该 mapper，失败显式归还未安装的块，随后走未发布根销毁。已安装后的失败只经根销毁归还。保留入口栈布局、KASAN 标记和 exec 现有回滚。
- [ ] 用旧 VA/PA 构造 COW 快照，两个 trap 分支、uaccess 的批提交和 brk 保留尾页均在原同步点后使用 finish 或 cow_keep。fork 回滚依日志区分真正取得的 child 引用、0→2 初次转共享和未拥有的暂存槽。0→2 撤销时恢复父 PTE、清 child 槽、同步父后依次将 child 引用减为非末、将父唯一引用转回独占，保留父 PA。已共享分支只清 child 槽和归还 child 一份引用。保留 fork 资源计数与共享后备发布重检。
- [ ] 重跑定向宿主用例及 `make KERNEL_SELFTEST=1 test-kernel-selftest`，验证整个自测摘要、`x86_intr` 和 `x86_fork_rollback`，再提交 `x86/mm: transfer stack and COW ownership at commit`。

## Task 4 · aarch64 驻留移除、暂存回滚和 checked COW

**文件**　`kernel/arch/aarch64/memory/{user_vm_policy,user_vm_fork,user_vm_leaf,vmm_backend}.c`、`kernel/include/arch/aarch64/{user_vm_leaf,user_vm_internal}.h`、`hosttests/cases/{test_user_vm,test_aarch64_backend_4k}.c`、`hosttests/mock/user_vm_runtime.{c,h}`、`hosttests/mk/memory.mk`。

**接口**　`struct user_vm_page` / `user_vm_page_t` 保留 source/share。架构内部提供 `struct user_resident_leaf aarch64_user_resident_take(uint64_t *root, const user_vm_page_t *rec)`。已提交记录不接受 ABSENT、PA 不一致或非法所有权组合。不具归还权的 fork 暂存叶子使用原始 leaf adapter 清槽并验 PA。checked replace 保持当前签名 `int aarch64_user_vm_replace_cow(uint64_t *pgdir, uint64_t virt, uint64_t old_pa, uint64_t new_pa)`。

- [ ] 在真实 `test_user_vm` fixture 加 `test_resident_retire_by_source`、`test_staged_copy_second_map_failure`，记录后端拆除、完成标记、PMM 动作及对象 put。在同 PA 测试池对独占、COW、后备与设备分别断言 remove 完成后归还规则，覆盖 stash、恢复、缺失、重复 munmap 和 VMA_IO fork 跳过。注入第二次安装失败，第一项按记录撤销，未安装的分配只由调用者释放，既有相邻叶子不动。沿用 `test_mmap_fixed_split_node_failure_changes_nothing` 和 `test_mmap_device_rejects_out_of_window_and_rolls_back`。复用 `test_cow_write_fault_concurrent_last_ref_frees_old_page`，断言 peer 刚放弃旧引用时完成替换后才归还最后引用。
- [ ] 在真实 `test_aarch64_backend_4k` 增加 `test_cow_replace_prewrite_failure` 和 `test_cow_replace_postwrite_mismatch`。用链接器 `--wrap=aarch64_pt_replace_4k` 注入写前失败，或委托真实函数写入后篡改返回的旧 PA/权限。invariant hook 以测试跳转捕获停机，断言没有正常返回和 PMM 动作。在策略夹具验证普通失败只归还未安装的新 PA，写后不变量失败不进入同一回滚。
- [ ] 跑 `make test-host-case HOST_TEST_BINARIES='test_user_vm test_aarch64_backend_4k'`，确认新增断言在旧实现上失败。
- [ ] 在策略和适配层统一已提交记录与 copy 暂存记录的撤回。用 source 判设备/后备，再用 share 判独占/COW，预检冲突后调用原有 checked remove，核对旧 PA/状态并转成 4096 字节的快照。由后端完成当前根撤销/同步后，调用共用 release，再摘除/释放对应记录。单纯借用且未获权的 fork 暂存叶子只清槽，日志记录实际取得引用；恢复父状态后按 first-share 或 existing-share 归还，禁止将还由父持有的 PA 当作末引用释放。后备失效走同一已提交记录路径。
- [ ] 替换 fault/copy COW 的重复 free/put，以后端同步点作为归还前置。copy 的替换与原地升级沿用先全部准备、再提交的边界。修正 `aarch64_user_vm_replace_cow`，replace 成功后的 prev PA、perm、sw 都须匹配预检，以 vmm gate violation 加 halt 保证违例不可返回。原始 leaf adapter 注释改为由调用者持有归还责任，借用类型继续由原所有者持有 PA。
- [ ] 重跑定向宿主命令及 `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=migration`。要求测试记录的一次性归还、正常 root/ASID 迁移及 COW 运行期证据均通过。提交 `aarch64/mm: retire user pages by resident ownership`。

## Task 5 · 共享后备安装与跨 mm 失效

**文件**　`kernel/{include/memory/shared_backing.h,memory/shared_backing.c}`、`kernel/arch/x86_64/{intr/trap.c,memory/vma.c}`、`kernel/include/arch/x86_64/vma.h`、`kernel/arch/aarch64/memory/user_vm.c`。新增 `hosttests/cases/{test_x86_backing_residency,test_aarch64_backing_invalidation}.c`，修改 `hosttests/mk/memory.mk`、对应 mock 及生成物。

**接口**

```c
bool shared_backing_confirm_page(struct shared_backing *backing,
                                 uint64_t index, uint64_t pa, bool mark_dirty);
int x86_map_shared_fault(mm_t *mm, uint64_t addr);
```

`x86_map_shared_fault` 仅在 fault 已通过现有访问授权时调用。返回 `0` 表示已安装或已有兼容的有效叶子，`-EAGAIN` 表示原指令可重试，其他负值沿用原 fault 失败路径。架构失效继续用 `bool arch_shared_backing_invalidate(struct shared_backing *backing, uint64_t first_dead_index)`。

- [ ] 写 `test_fault_stale_candidate_retry`、`test_invalidate_waits_for_fault_install`、`test_empty_scan_still_shoots_down`、`test_shared_uaccess_keeps_committed_prefix`。用锁与分配 mock 的停点控制先取旧 PA 后 truncate、先核验后 truncate，以及另一失效先清槽但未同步的三个窗口。以事件断言失败时无旧 PA 安装、锁后扫描看见已安装页、空槽路径也要完成 shootdown 才可回收、核验不误标脏同 index 的新版页。逐页 uaccess 在第 2 页失败后检查第 1 页仍为对象当前 PA 且零 PMM 归还。aarch64 夹具设置远端 `t->mm` 有 VMA 但 `auth_mm == NULL`，另测 `maps_edit_active` 时禁止遍历，两者都留存退休页至对象最终析构。
- [ ] 仅在两套专用宿主对象变体中定义 `OS01_BACKING_INVALIDATION_HOST_TEST`，让两个失效函数的条件编译允许产品构建或该专用变体。保留 `OS01_HOST_TEST` 以沿用现有硬件替身。分别链接真实 x86 VMA/fault 安装、uaccess 和后备模块，以及 aarch64 transaction/policy/leaf 和后备模块。模拟 `init_task_union`、`task_list_lock`、任务表链表和当前任务。aarch64 复用 user VM runtime 的 root/TLS hooks，由新夹具初始化任务与各 mm 锁。既有 `test_user_vm` 继续沿用普通对象和 weak invalidate hook。为新增文件写元数据并运行 `make regen-test-catalog`。跑 `make test-host-case HOST_TEST_BINARIES='test_x86_backing_residency test_aarch64_backing_invalidation test_user_vm'`，确认旧行为或缺少入口产生预期失败。
- [ ] 在 registry lock 下合并精确 `(index, PA)` 核验和可选标脏。x86_64 将共享缺页安装封装在 `vma.c`。锁外准备 PA，持 mm 锁复核 VMA/对象/页号和 PTE，禁止覆盖 stash。PA 已过期时返回 `-EAGAIN` 让 trap 重试原指令。同一 mm 锁覆盖核验至安装，截断扫描在同一锁上排序。shared uaccess 保留已持锁的取页及安装流程。保持 fork 在任务发布锁下重读父 PTE，避免复制截断后的旧快照。
- [ ] x86_64 的 truncate 扫描由 Task 2 的 take 撤销叶子并核对 BACKING/ABSENT。借用快照核对后即可丢弃。结束任务表与所有 mm 锁后，对每次含待回收页的请求调用一次 `tlb_shootdown`，包括无叶子撤销的一轮。只有正常返回才向持有待回收 PA 的对象报告成功。aarch64 当前 root 编辑成功后才从远端扫描排除该 mm。持任务表锁读取 `t->mm`，跳过 NULL 和 `init_mm`，再持 mm 锁检查 `maps_edit_active` 并扫描稳定 VMA，遇可能持有或无法安全编辑即返回 false。共用对象继续在 false 时保留退休页，最后引用归还仍晚于有效映射的撤销同步。
- [ ] 跑定向宿主测试、`make test-host` 和 `make check-test-catalog`，要求零失败。再执行以下顶层命令并保留各自独立日志。systest 要求零失败，内核自测要求 `x86_intr`、`x86_fork_rollback` 与至少双核的 `x86_fork_truncate` 均通过。aarch64 后备探针须有唯一的 `test_map_shared: PASS`。通过后提交 `mm: serialize shared backing installation with invalidation`。

```sh
make PROFILE=x86_64-clang test-static CASE=mm-header-boundary
make PROFILE=aarch64-clang test-static CASE=mm-header-boundary
make OS01_SYSTEST=1 test-syscall
make KERNEL_SELFTEST=1 test-kernel-selftest
make PROFILE=aarch64-clang test-aarch64 MODE=systest
make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=map-shared
```
