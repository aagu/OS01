# 用户 VM 2 · 统一映射策略实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**目标**　两架构走相同的用户映射策略，保持既有提交时机、映射 ABI 和 VM 1 所有权契约。

**架构**　`kernel/memory/` 负责 VMA 编辑、页源、COW 方案和 heap 增缩事务。x86_64 的 active-root/CR3、aarch64 的 detached-root/TLBI 与稀疏驻留、以及设备和平台权限继续由架构后端实现。

**技术栈**　freestanding C、`vm_area`、`user_resident`、`shared_backing`、宿主生产链接夹具及双架构 QEMU。

**Spec**　[用户 VM 2 · 统一映射策略设计](../specs/2026-12-03-user-vm-mapping-policy-design.md)

## 全局约束

- 普通映射是 demand，x86_64 heap 是 eager，aarch64 heap 是 demand。映像、栈和设备保持已有 eager 路径。
- 4 KiB 为共同用户提交单位。VM 1 的 x86_64 2 MiB 叶子只在原支持入口按真实跨度处理。后端先完成撤销/替换与同步，再归还旧所有权。
- x86_64 heap VMA 记录字节 end，aarch64 heap VMA 记录页对齐 end。保留各自的 raw brk 返回值和 OOM 时机。
- 共用层不读硬件描述符或寄存器，不切换根或选择 TLB 协议。已有兼容性差异及 spec 明列的收紧进入各自验收。
- 所有测试从仓库顶层调用。新增宿主文件写 `@os01-test`，配置现有链接组并运行 `make regen-test-catalog`，生成物随改动提交。

## 重点复核

- Task 1　aarch64 跨页 brk 增长在已注入下一次 PA OOM 时仍成功，触页失败后旧 break 可查询并可重试。
- Task 2　aarch64 共享文件写后降成 RO/NONE，部分 munmap 即使另有对象引用也要写回被删页。
- Task 3　aarch64 私有文件 offset 低位历史取整继续有效，高位越界触页不读回绕的低偏移。
- Task 4　多页内核写准备的最后一个副本失败时，首项的唯一引用升级仍未发生。
- Task 5　x86_64 截断已经固定待扫描 mm，但还没撤销父页时发布的子进程不得继承旧后备 PA。

## Task 1 · 冻结 brk 基线

**文件**　`hosttests/cases/{test_brk_pages,test_sys_brk_dispatch,test_user_vm}.c`、`hosttests/mock/brk/` 和 `hosttests/mock/user_vm_runtime.{c,h}`。只扩展验证，生产代码保持原基线。

- [ ] 在 aarch64 加 `test_brk_demand_oom_after_publish`。从页对齐 break 增长到 `base + 4096 + 73`，预设下一次 4 KiB 分配失败。断言增量 PA/页表分配为零、`end_brk` 为字节值、heap VMA end 为 `base + 8192`、两个叶子缺失。触页返回 `-ENOMEM`，查询 break 不变，重试成功且新页全零。加 `test_brk_absent_tail_shrink_no_alloc`，缩小时未提交的尾页继续缺失。
- [ ] x86_64 复用 `test_brk_same_page_growth_no_new_pte`、`test_brk_oom_on_second_page_rolls_back`、`test_brk_log_alloc_fail_returns_enomem`、`test_grow_rejects_foreign_stash` 和 tail 同步用例。加字节 VMA end 与输出 sentinel 断言，分别注入记录、数据页和 map 失败。两架构共享尾页 OOM 验证后续整页仍可访问、内容和 PA/ref 全部不变。保留架构各自的 query 和上下界 errno。
- [ ] 在迁移前运行 `make test-host-case HOST_TEST_BINARIES='test_brk_pages test_sys_brk_dispatch test_user_vm'`，记录通过的已有契约。仅测试变化，提交 `test(mm): pin x86 and aarch64 brk commit semantics`。

## Task 2 · 共用 VMA 范围事务

**文件**　新建 `kernel/include/memory/user_vm_range.h`、`kernel/memory/user_vm_range.c`、`hosttests/cases/test_user_vm_range.c`。编辑 `kernel/arch/x86_64/memory/mmap.c`、`kernel/arch/aarch64/memory/user_vm_policy.c`，及 `kernel/Makefile`、`hosttests/mk/{memory,sched}.mk` 和相应 mocks。

**接口**　`enum user_vm_edit_kind` 含 `USER_VM_REMOVE`、`USER_VM_REPLACE`、`USER_VM_PROTECT`。调用者栈上持有 `struct user_vm_edit`，保存 mm、ops、ctx、范围、逻辑权限、类型和最多两个备用节点。check 成功后可在同一所有权下 prepare；prepare 失败或设备页表准备失败时 cancel 释放备用节点。commit 接管节点。范围回调收到半开区间，旧 VMA 对撤销和写回回调保持原值。

```c
struct user_vm_edit_ops {
    int (*check_range)(void *ctx, enum user_vm_edit_kind kind,
                       uint64_t start, uint64_t end);
    int (*check_vma)(void *ctx, enum user_vm_edit_kind kind,
                     const vma_t *vma, uint64_t prot);
    bool (*advance_split_offset)(void *ctx, const vma_t *vma);
    void (*withdraw)(void *ctx, const vma_t *old, uint64_t lo, uint64_t hi);
    void (*protect)(void *ctx, uint64_t start, uint64_t end, uint64_t prot);
    void (*removed)(void *ctx, enum user_vm_edit_kind kind,
                    const vma_t *old, uint64_t lo, uint64_t hi);
};
int user_vm_edit_check(mm_t *mm, uint64_t start, uint64_t end,
                       enum user_vm_edit_kind kind, uint64_t prot,
                       const struct user_vm_edit_ops *ops, void *ctx,
                       struct user_vm_edit *edit);
int user_vm_edit_prepare(struct user_vm_edit *edit);
void user_vm_edit_cancel(struct user_vm_edit *edit);
void user_vm_edit_commit(struct user_vm_edit *edit, list_t *retired);
void user_vm_retired_put(list_t *retired);
static inline int user_vm_vma_index(const vma_t *vma, uint64_t va,
                                    uint64_t *index);
```

- [ ] 新夹具链接真实事务和 VMA 代码。用三个片段检查中部挖洞只分配一个节点、跨 VMA 裁剪零节点、三段保护切分按原文件页号推进各片段。注入第二个保护节点失败和同对象 MAP_FIXED 新节点/保留片段失败，断言字节、PA、PTE、引用无变化且对象不析构。用入场回调断言空洞后仍检查设备 VMA。覆盖切分地址相等、最大页号和退休队列的恰好一次 put。新增元数据并生成 catalog 后运行新用例，确认缺失接口或断言失败。
- [ ] 扩展真实 x86 `test_user_protected_ranges` 的 PMD 与设备 prepare 故障场景及 `test_process_image_lifecycle` 的引用顺序。aarch64 的 `test_mmap_fixed_split_node_failure_changes_nothing` 改为 fail-after(0) 和 (1) 检查替换 VMA、右侧保留节点，移除原 fail-after(2) 假设。在 `test_mmap_fixed_guard_across_hole_rejects_device_overlap` 同时注入首个节点 OOM，断言 `-EINVAL` 且没有节点分配。加 `test_shared_munmap_downgraded_fragment_writeback`，由第二引用保住对象，先把脏页降权，再部分 munmap，直接记录后端写回的唯一对象区间及调用时仍持引用。加稀疏映射跨大空洞计数，断言 aarch64 访问的是驻留记录数量。
- [ ] 实现无写入的 check、节点预分配、取消、不可失败 commit 和锁外退休。节点切片及文件/对象取放集中在新的 `user_vm_range.c`，复用 `vm_area` 现有纯链表接口并保持 ELF、fork 等原链接边界。页号 helper 保持为无外部链接依赖的 checked 内联，允许 `va == vm_end` 的排他端索引，也允许 aarch64 私有页号暂不转换成字节地址。Task 3 在实际转换时拒绝溢出。
- [ ] 接入普通 MAP_FIXED、munmap、mprotect 和 x86 设备 MAP_FIXED 的共同事务。x86 的 root/VMA 锁持续到叶子与 VMA 提交，准备设备页表之后才调用 commit，退休 put 在设备回调和 mm 锁之后。aarch64 在入口已有 detach 下先检查全部重叠类型，分配替换节点后才分配保留节点；用可前推游标撤销每段交集，复用老的 present/stash 检查及区间保护扫描。aarch64 移除片段回调在原 VMA 元数据可用时做 MAYWRITE 写回，先于退休 put。保护更新继续保留 COW、cache、stash 与 I-cache 同步。和 doc 中单个区间的元数据发布一起完成。
- [ ] 更新 `test_user_protected_ranges.c` 的 `test_wiring_order_in_vma_c` 等源码接线断言，以真实运行断言为主，仍校验 protected-range guard 先于新 check 和设备回调。运行 `make test-host-case HOST_TEST_BINARIES='test_user_vm_range test_user_vm test_aarch64_backing_invalidation test_user_protected_ranges test_process_image_lifecycle test_x86_aslr_mmap test_fork_user_map test_vmm_prot_none test_fb_writers'` 和 `make check-test-catalog`，确认无失败或漂移。提交 `mm: share user VMA edit transactions`。

## Task 3 · 共用 demand 页源与共享映射入场

**文件**　新建 `kernel/include/memory/user_vm_fault.h`、`kernel/memory/user_vm_fault.c`。修改 `kernel/arch/x86_64/{intr/trap.c,memory/mmap.c,memory/vma.c,memory/uaccess.c}`、`kernel/arch/aarch64/memory/user_vm_policy.c`、`kernel/Makefile`、宿主链接组及 `hosttests/cases/{test_user_vm,test_x86_backing_residency,test_aarch64_backing_invalidation}.c`。

**接口**　`enum user_vm_commit_mode` 表示 `USER_VM_EAGER`、`USER_VM_DEMAND`。`enum user_vm_access` 取 `USER_VM_ACCESS_{READ,WRITE,EXEC}`。`enum user_vm_fill_source` 取 `USER_VM_FILL_{ZERO,FILE,OBJECT}`，只分类新候选，aarch64 原驻留记录的 `enum user_vm_page_source` 继续表达 ELF/栈/设备等来源。架构 wrapper 根据 VMA 和 heap 配置选择提交模式。候选 `struct user_vm_candidate` 持有 PA、对象页号和 VM 1 所有权。共享对象引用仍由临时持有者或活动 VMA 持有。

```c
int user_vm_demand_source(const vma_t *vma, uint64_t va,
                          enum user_vm_commit_mode mode,
                          enum user_resident_state state,
                          enum user_vm_access access,
                          enum user_vm_fill_source *source);
int user_vm_prepare_page(const vma_t *vma, uint64_t va,
                         enum user_vm_fill_source source,
                         struct user_vm_candidate *candidate);
void user_vm_cancel_page(struct user_vm_candidate *candidate);
int user_vm_open_backing(vfs_node_t *file, uint32_t fd_flags,
                         uint64_t offset, uint64_t length,
                         uint64_t *vma_flags, struct shared_backing **out);
```

- [ ] 先加 `test_private_fault_offset_alignment_and_overflow`，aarch64 用 `4096 + 17` 仍读从 4096 起的文件页，再从 `UINT64_MAX & ~4095ULL` 映射两页，访问第二页得到 `-EFAULT`、无 VFS 读、无新叶子。加 `test_readonly_backing_write_fault_refused`，RO/NONE 写缺页无页更新/dirty/COW put，RO 读填充不预标脏。验证 MAP_SHARED 初始 RO 的 O_RDONLY 与 O_RDWR 权限上限、fd close 后分片仍不越权、匿名不同 offset 合法性。沿用 VM 1 的共享 fault/truncate 及逐页 uaccess prefix 故障回归。跑本任务宿主用例并记录新断言的基线失败。
- [ ] 实现 demand 授权和候选准备。仅在缺失、覆盖范围为 demand 且逻辑权限允许时选页源。后备对象优先于文件、匿名标志，随后选 FILE 或 ZERO；拒绝无合法页源的 VMA。ZERO/FILE 分配并零整页。FILE 用 Task 2 的页号做 checked 左移，VFS 错误返回 `-EFAULT`，短读保留零尾。OBJECT 借用对象 PA，取消时无 PMM 释放。MAP_SHARED 的 admission helper 在入口完成 fd/设备与 raw offset 检查后调用，空 file 创建独立匿名对象，有 file 校验模式及最后一页起点后打开对象。成功才更新 cap flags 和输出引用。
- [ ] 接入 x86 fault、shared uaccess 及两架构普通 mmap。x86 保持 TSS task 入口、现有异常/权限/信号顺序，锁外候选加锁内 `(index, PA)` 复核与重试。uaccess 在原锁下仅对后备缺失页逐个准备并保留前缀，纯预检不安装。aarch64 同一候选入口供 fault 与 copy，单页安装后正式入链，copy 将成功叶子暂挂回滚链。后备写入判断使用 `VM_WRITE` 和有效叶子，原 PA 更新时只为对象当前 PA 标脏。适配器保留 PA/record 所有权移交和普通 errno 映射。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES='test_user_vm test_x86_backing_residency test_aarch64_backing_invalidation test_user_protected_ranges test_x86_aslr_mmap test_user_write_cow test_vmm_caller_audit'`。保留短读、共享权限、私有偏移和 truncate 证据。提交 `mm: share user page sources and backing admission`。

## Task 4 · 共用 COW 与 heap 编排

**文件**　新建 `kernel/include/memory/user_vm_{cow,heap}.h`、`kernel/memory/user_vm_{cow,heap}.c`。编辑 `kernel/arch/x86_64/{memory/brk.c,memory/uaccess.c,intr/trap.c}`、`kernel/arch/aarch64/memory/user_vm_policy.c`、`kernel/Makefile`、现有 brk、uaccess 与 aarch64 宿主夹具和链接组。

**接口**　`struct user_vm_cow` 持有 VM 1 旧快照及候选新 PA，`new_pa == 0` 表示同 PA 升级。各架构在自己的写授权与旧叶子预检之后调用。调用者负责 checked PTE 操作以及同步，并可为数组中的多项同时完成。普通异常路径的无 VMA COW 特例仍由 x86 wrapper 授权。

```c
int user_vm_cow_prepare(const struct user_resident_leaf *leaf,
                        struct user_vm_cow *staged);
void user_vm_cow_cancel(struct user_vm_cow *staged);
int user_vm_cow_finish(struct user_vm_cow *staged);
int user_vm_heap_resize(mm_t *mm, uint64_t requested, uint64_t *result,
                        const struct user_vm_heap_ops *ops, void *ctx);
```

`struct user_vm_heap_ops` 记录 commit mode、heap 上限、字节/对齐 end 规则，并提供预分配 eager 日志、安装/提交/撤回新增叶子、查询和 checked 更新保留尾页、同步撤销后缀及不变量失败入口。后端可以持有已取的锁或 detached root，使用统一策略且不改两架构 syscall wrapper 的结果转换和 query 前置条件。

- [ ] 扩展 `test_user_write_cow` 与 `test_user_vm`，覆盖批量第一项唯一引用、最后一项新页 OOM 的无副作用失败；单项写前失败只归还新副本；不同 PA 安装后 peer 先归还导致当前执行末次 free；原 PA 升级 put 一次且不 free。Task 1 的三套 brk 夹具先跑一遍。保留 aarch64 已有 copy 多源回滚、VM 1 写后不变量测试。
- [ ] 实现共用 COW 准备、取消、完成。旧快照须 PRESENT、4 KiB、COW，零引用是提交者的内核不变量错误，1 走同 PA，2+ 拷贝。完成调用共用 keep/release，一次性归还旧引用。接入 x86 两条故障分支及 uaccess，aarch64 fault 和 copy 共用同一准备逻辑。多页模式的所有检查、暂存和分配完成后才进入不可失败的 COW 阶段；从进入该阶段起后端错配走停机，失败分支不归还已经安装的副本。
- [ ] 实现共同 heap 事务。query、bounds、对齐、same-page、eager/demand 分流及最终 VMA/end_brk 发布在共用层，wrapper 保留 quiesce/锁、无 mm/无 heap 的 errno 和 x86 上限裁剪。Eager 增长保留原日志预分配及 OOM，从新范围起点逐页发现占用并用 Task 3 ZERO 准备与后端 map，错误时撤回已安装前缀、保留 break/out sentinel；aarch64 demand 增长没有这条分配路径。Shrink 先从后端读取实际尾页，必要时经共用 COW prepare/install/finish 私有化，清零有效保留尾页的未使用字节；撤销后缀、同步并归还，成功后更新字节 break 与各架构 VMA end。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES='test_brk_pages test_sys_brk_dispatch test_user_vm test_user_write_cow test_vmm_caller_audit test_process_image_lifecycle test_fork_user_map'`，确认基线行为和批量失败断言通过。提交 `mm: share private COW and heap resize policy`。

## Task 5 · 发布时复核共享页与双架构产品验收

**文件**　`kernel/arch/x86_64/{sched/fork.c,memory/vma.c}`、`kernel/include/selftest/fork.h`、`kernel/selftest/test_x86_fork_lifecycle.c`、`user/x86_fork_probe/x86_fork_probe.c`、`user/systest/{test_mem.c,systest.c,systest.h}`、`qemutests/aarch64_systest.py`、`hosttests/mock/arch_fork_validate/arch_fork_validate_stubs.c`。

- [ ] 扩充真实 `x86_fork_truncate` 与 `x86_fork_probe`，增设 `snapshot_first_present` 和 `snapshot_first_stash` 两个模式。探针在 READY 前写被截断的第二页，stash 模式再 mprotect 为 NONE。两模式的父子均复用 `PATH_PARENT_READY`、`PATH_CHILD_READY` 和 `PATH_TRUNC_DONE` 屏障，等待内核读取提交观察及完成失效，期间不触碰待删页。在最终 mm 快照已记录并释放锁、尚未扫描任何 mm 时暂停 truncate worker。放行正停在 publish 前的父任务，等 child commit 证据后恢复截断。断言提交采到的父旧叶子对应旧 PA 和预期状态，child 留空，保留索引仍共享。两处停点仅编入 `OS01_SELFTEST`，使用有界同步，超时先释放双方再清理，等待时无任务表或 mm 锁。先验证新场景确实能识别旧行为。
- [ ] 在 `arch_fork_commit_child` 用 Task 2 的页号 helper 从 child VMA 得到对象与 index，在任务发布锁内重读并确认 `shared_backing_confirm_page(..., false)` 后才写 child。保留旧的可写/只读/stash 位，已摘除的 PA 保持缺失。不加分配、不改变 fork 日志和对 KASAN/设备路径的处理。在同一多核自测中保留原有“先发布”和“先清父页”两种顺序。宿主 `test_arch_fork_validate` 的真实 fork TU 用新的 confirm 替身链接，确保原 gate 测试依旧通过。
- [ ] 在 systest 表注册双架构必测 `user_vm_mapping_policy` 和 `user_vm_shared_independent`，把这两个 case 加入 aarch64 runner 已有的独立 PASS 门。前者 mmap 三页、触页写哨兵、mprotect 中页为 NONE 并确认子进程读拒绝、恢复读写确认原字节、在子进程私有写验证父值不变，部分 munmap 后保留邻页，再用原始 brk 增长、缩小、再增长检查尾部零字节并恢复原 break。后者先 fork，再由父子各自 open 同一已建临时文件并 MAP_SHARED，用管道同步就绪、写后观察和退出，检查另一进程看到哨兵且双方均返回成功。x86 从全量 systest 归档核对两个 case 的独立 PASS，aarch64 保留 `test_map_shared` 独立产品回归。
- [ ] 运行 `make test-host-case HOST_TEST_BINARIES=test_arch_fork_validate`、`make test-host`、`make check-test-catalog`、下列静态与 QEMU 命令。宿主要求零失败，systest 要求零失败及两个新 case 的独立 PASS，x86 内核自测至少双核并包含 `x86_fork_truncate`、`x86_fork_rollback`、`x86_intr`，aarch64 运行时要求 map-shared PASS 和 migration 通过。保存失败注入与串口证据，提交 `mm: verify shared mapping policy across architectures`。

```sh
make PROFILE=x86_64-clang test-static CASE=mm-header-boundary
make PROFILE=aarch64-clang test-static CASE=mm-header-boundary
make OS01_SYSTEST=1 test-syscall
make KERNEL_SELFTEST=1 test-kernel-selftest
make PROFILE=aarch64-clang test-aarch64 MODE=systest
make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=map-shared
make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=migration
```
