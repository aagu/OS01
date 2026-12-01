# 生命周期 1 · fork 与子任务发布统一设计

> **版本**：v4 · **状态**：设计评审通过 · **路线图条目**：[P2 进程生命周期与用户 VM 统一 · 生命周期 1](../../roadmap.md#p2-进程生命周期与用户-vm-统一) · **日期**：2026-12-02

## 1. 背景与目标

当前两个架构的 `fork` 实现处于不对称状态：
- **`aarch64`**（[user_task.c](../../../kernel/arch/aarch64/cpu/user_task.c)）：`arch_syscall_fork()` 已在 `aarch64_vm_edit_begin/end` 事务内通过 `user_vm_clone_fork()` 构造子地址空间，并将“发布子任务”作为最后一步可失败操作回调给公共层 [sched_alloc_and_publish_task](../../../kernel/sched/kthread.c)。
- **`x86_64`**（[fork.c](../../../kernel/arch/x86_64/sched/fork.c)）：`do_fork()` 独立分配 `task_t` / `thread_t`，在 `fork_mm_copy()` 前插入 `task_list`，失败时手动移除。选核和提交未经过公共构造器，子进程标志沿用父进程标志后清除 `PF_KTHREAD`。

**设计目标**：
1. 在 `kernel/sched/fork.c` 收敛统一的 `sched_fork()` 事务编排，复用 `sched_alloc_and_publish_task()` 作为唯一任务发布入口，统一 PID、父子关系、`nofile`/`files`/信号/`comm` 继承、任务表与运行队列提交及失败回滚。
2. 在 `kernel/include/arch/fork.h` 定义命名与参数高度统一的 `arch_fork_*` 后端契约，保持 `x86_64` 与 `aarch64` 各自的地址空间事务（含 `aarch64_vm_edit_begin/end`）与用户帧/TLS/FPU 初始化。
3. 消除 `x86_64`“先插 `task_list` 再构造 `mm`”的中间可见窗口，确保**所有可失败步骤均发生在子任务对其他 CPU 可见之前**。
4. 建立双架构统一的子地址空间构造失败与发布失败注入点及验收测试。

---

## 2. 接口与数据结构

### 2.1 头文件职责
- **`kernel/include/sched/fork.h`**：公共子系统入口（供 `kernel/sched/fork.c` 与 `kernel/syscall/sys_native.c` 包含）：
  ```c
  #ifndef KERNEL_SCHED_FORK_H
  #define KERNEL_SCHED_FORK_H

  #include <stdint.h>

  int64_t sched_fork(void *arch_frame);

  #endif
  ```
- **`kernel/include/arch/fork.h`**：架构中立后端契约（由 `kernel/arch/x86_64/sched/fork.c` 与 `kernel/arch/aarch64/cpu/user_task.c` 实现）：
  ```c
  #ifndef KERNEL_ARCH_FORK_H
  #define KERNEL_ARCH_FORK_H

  #include <lib/cpumask.h>
  #include <sched/task.h>

  struct arch_fork_child; /* 架构不透明子任务载荷 */

  /* 公共发布回调：架构在构造完子地址空间（并处于必要的 VM 事务窗口内）后调用 */
  typedef int (*sched_fork_publish_fn)(void *ctx, struct arch_fork_child *child);

  /* 1. 校验调用者是否为合法用户态 fork 上下文（帧有效、用户态、有效 mm） */
  int arch_fork_validate(task_t *parent, void *arch_frame);

  /* 2. 为子进程选核并填充已清零的 allowed_out。
   *    调用方在所有返回路径释放掩码。返回合法 CPU 编号或负错误码。 */
  int arch_fork_pick_cpu(cpumask_t *allowed_out);

  /* 3. 构造子地址空间并在资源齐备后调用 publish(ctx, child)；
   *    若构造或 publish 失败，负责在返回前完整回滚子地址空间与父映射降级 */
  int arch_fork_clone(task_t *parent, void *arch_frame,
                      sched_fork_publish_fn publish, void *ctx);

  /* 4. 在 sched_alloc_and_publish_task 的 prepare 阶段挂载架构资源：
   *    设置 mm/cr3、初始化内核栈与用户返回帧（返回值置 0）、保存 FPU 与 FS/TLS */
  int arch_fork_prepare_child(task_t *tsk, task_t *parent,
                              void *arch_frame, struct arch_fork_child *child);

  /* 5. CPU 复核成功后、首次发布前，在 task_list_lock 和目标 rq_lock 下提交。
   *    此步不可失败、分配、阻塞或触发跨核等待。 */
  void arch_fork_commit_child(task_t *tsk, struct arch_fork_child *child);

  /* 6. 在锁内校验拒绝发布后，撤销 prepare 挂载的架构侧状态。 */
  void arch_fork_discard_child(task_t *tsk, struct arch_fork_child *child);

  #endif
  ```

### 2.2 系统调用入口收敛与既有检查迁移
- `kernel/syscall/sys_native.c` 的 `sys_native_fork()` 改为调用 `sched_fork(ctx ? ctx->arch_frame : NULL)`，保留现有返回码和日志的传递方式。删除 `kernel/include/arch/syscall.h` 的 `arch_syscall_fork()`、`kernel/include/sched/task.h` 的 `do_fork()` 声明及旧入口定义。
- 将 `sched/fork.c` 加入 [kernel/Makefile](../../../kernel/Makefile) 的 aarch64 产品源码白名单和 `SCHED_COMMON_COMPILE_TUS`。x86_64 沿用 `sched/*.c` 源码扫描。
- `sched_alloc_and_publish_task()` 增加可选的 `void (*commit)(task_t *, void *)` 回调。现有非 fork 调用点及宿主替身传 `NULL`。公共 fork 回调使用 `sched_fork_task_*` 前缀，符合 `test-aarch64-audit` 对 `fork_*` 的现有排除规则。
- 同步更新 [intr_dispatch_audit.py](../../../qemutests/intr_dispatch_audit.py) 的符号清单和调用边、[审计夹具](../../../qemutests/test_intr_dispatch_audit.py) 及 [test_context_facade.py](../../../qemutests/test_context_facade.py)。x86_64 审计验证 `arch_fork_prepare_child -> arch_task_prepare_user_entry` 和返回帧的 `rax = 0`。aarch64 验证 `sys_native_fork -> sched_fork`，保留原有 VM 与 COW 审计。
- 迁移 [test_fork_user_map.c](../../../hosttests/cases/test_fork_user_map.c) 中所有依赖旧 `do_fork`、旧 `fork_mm_copy` 签名和失败标签的断言，继续验证无地址空间回退、先构造后发布及页表所有权回滚。[test_waitpid.c](../../../hosttests/cases/test_waitpid.c) 随真实 `sys_native.c` 的新调用边改用 `sched_fork` 链接替身。

### 2.3 公共事务上下文（`kernel/sched/fork.c`）
外层上下文保存父任务、系统调用帧和发布成功后的 PID。发布回调的局部上下文保存架构载荷、临时 CPU 掩码和复制的文件表。`prepare` 完成架构初始化后才把文件表挂到未发布的任务。锁内复核失败时，`discard` 解除挂载并清理架构资源，发布回调在发布锁外 `files_unpin()` 一次。发布成功时，子任务接管挂载的文件表及架构载荷。此后调用方只使用预先捕获的 PID 和自己的临时数据，子任务可以在另一 CPU 上立即运行及退出。

---

## 3. 事务顺序与回滚/错误码契约

### 3.1 执行时序
```
sched_fork(arch_frame)
  ├─ arch_fork_validate(parent, arch_frame)，失败时直接返回错误码
  ├─ arch_fork_clone(parent, arch_frame, sched_fork_publish, &ctx)
  │    ├─ 构造子地址空间，失败时由架构层回滚并返回错误码
  │    └─ sched_fork_publish(&ctx, child)
  │         ├─ arch_fork_pick_cpu(&allowed)，失败则进入回调清理
  │         ├─ files_dup(parent->files)（若非空），失败则以 -ENOMEM 进入回调清理
  │         ├─ sched_alloc_and_publish_task（子进程标志见 §3.2，name = NULL，out_task = NULL）
  │         │    ├─ 初始化 task/thread 和任务持有的 affinity 掩码副本
  │         │    ├─ sched_fork_task_prepare：继承 nofile，初始化架构资源，挂载 files
  │         │    └─ 加锁 task_list_lock -> rq_lock，复核 CPU 的发布条件
  │         │         ├─ 拒绝：解锁，discard，回收 task/thread/掩码副本，返回 -EINVAL
  │         │         └─ 通过：commit，记录 PID，插入任务表和运行队列，解锁，通知目标 CPU
  │         └─ 始终释放 allowed，失败时释放复制的文件表并移交错误码给架构层回滚
  └─ 成功返回 PID，失败返回原错误码
```

`prepare` 出错时自行清理本次挂载的架构资源，公共构造器回收 task、thread 和任务持有的掩码副本。`discard` 仅在 `prepare` 成功且随后复核失败时执行。`commit` 在复核通过和第一次插表之间执行一次，此后发布路径没有可失败步骤。aarch64 的文件表复制与失败释放均发生在 VM 编辑窗口内，发布锁在释放文件表前已解开。

### 3.2 公共继承字段与 `sched_alloc_and_publish_task` 对齐
- **`name = NULL`**：传入 `sched_alloc_and_publish_task` 的 `name` 参数为 `NULL`，使其在 `task_list_lock` 保护下执行 `task_comm_inherit(tsk, current)`，满足 Monitor 并发快照契约。
- **子进程标志**取 `PF_PROCESS | (parent->flags & PF_LINUX_ABI)`。`PF_PROCESS` 适用两架构，`PF_LINUX_ABI` 保留 x86_64 子进程选择 Linux 兼容 syscall 表的能力。其余标志按新任务初始化。
- **`task_nofile_inherit(tsk, parent)`**：在 `sched_fork_task_prepare()` 中覆盖构造器的默认值，双架构继承父进程的 `RLIMIT_NOFILE`。
- **其余公共字段**：`pid`（`alloc_pid()`）、`birth_id`/`start_ns`、`parent = current`、`pgrp`/`session`/`ctty`、`blocked`/`sighand`、`signal = 0`、`vruntime`/`deadline`、`itimer_task_init` 均由 `sched_alloc_and_publish_task` 统一完成。

### 3.3 双架构后端实现要点

#### `x86_64`（`kernel/arch/x86_64/sched/fork.c`）
- `struct arch_fork_child` 保存子 `mm`、`cr3`，以及创建方持有的 COW 回滚记录和共享槽位记录。
- `arch_fork_validate`：检查 `regs != NULL`、`(regs->cs & 3) == 3`、`parent->mm && parent->mm->pgdir`。
- `arch_fork_pick_cpu`：分配并填充掩码，沿用 `sched_pick_cpu_mask()` 的运行期选点策略。未选中 CPU 时把 `num_cpus` 哨兵转换成 `-EAGAIN`。构造器仍负责在线、IPI 及调度就绪复核。
- `arch_fork_clone` 分三步完成：
  1. **Pass 1（可失败预留）**：复制 VMA 和后备对象引用，分配子页表，分块记录待处理的父子槽位。此阶段保持父 PTE 原状。叶项按以下顺序分类。
     - `VMA_IO` 的 4 KiB 和 2 MiB 叶项沿用设备映射的借用规则。其余 2 MiB 叶项立即复制为子进程自有页。
     - `vm_shared_backing` 的 4 KiB 叶项先辨认 VMA，再在父 `mm->lock` 保护下读取 present / `PROT_NONE` 状态。解锁后只记录驻留项的父子槽位，子槽留空，记录中没有后备物理地址。分配记录和调用发布回调时均已释放 `mm->lock`。
     - 其余 4 KiB 页沿用现有顺序。跳过空项，VMA 内已有 `PAGE_COW` 的页经 `pmm_cow_acquire(pa, false)` 成功取得一份子引用再复制叶项。有可写 VMA 且叶项 present、可写的私有页记录为待首次共享。其他叶项立即复制成私有页，保留原权限、NX 及 `PAGE_PROTNONE`，清除 `PAGE_COW`。这一分支包括无 VMA 的 ELF `.data` / `.bss` 和私有的非 COW `PROT_NONE` 保留页。
  2. **Pass 2（无分配）**：逐项保存原父 PTE，经 `pmm_cow_acquire(pa, true)` 一次取得首次共享所需的两份引用，再将对应父子叶项置为只读 COW。记录区分尚未降级和已完成降级的条目，已有 COW 的父 PTE 保持原状。逐项成功后统一同步本地 TLB。
  3. **调用 `publish(ctx, &child)`**。成功时子任务接管地址空间，创建方释放自己的记录块，之后只使用 PID。Pass 2 或发布失败时，恢复本次已降级的原父 PTE，清空对应子槽并撤销两份 COW 引用，保留该私有物理页给父进程，再刷新本地 TLB。Pass 1 失败时直接销毁半成品。
- **失败清理的所有权**：在 VMA 元数据仍可用时撤下借用的 4 KiB、2 MiB 叶项和任何未提交的占位项，保留借用物理页。已经是 COW 的子叶只归还一份引用。释放自有的私有叶项和子页表，再销毁 VMA 节点、`child_mm` 和记录块。使用 `vmm_free_user_map()` 时传入页表根的内核虚拟地址，确保借用项和占位项已撤下，剩余自有叶项由页表回收路径处理。
- `arch_fork_prepare_child` 分配 `fpu_save`。随后挂载子 `mm`，设置 `X86_USER_ADDR_LIMIT`、`thread->cr3` 和指向内核栈顶的 `thread->rsp0`。拷贝 `pt_regs` 到栈顶并置 `child_regs->rax = 0`，通过 `x86_snapshot_user_fs()` 保存父 FS selector 和 base，设置 `thread->gs = KERNEL_DS`，最后调用 `arch_task_prepare_user_entry()`。
- `arch_fork_commit_child`：在 `task_list_lock` 下重读每个已记录的 `vm_shared_backing` 父槽，把仍为 present 或 `PROT_NONE` 的 PTE 写入已预留的子槽。已撤下的映射保持缺页。父 `mm` 只有当前任务能安装或撤销普通映射，截断的跨任务路径只清除共享后备叶项，保留中间页表，故记录的槽位在这段路径中有效。
- **与 `truncate` 的顺序**：[x86_64 失效扫描](../../../kernel/arch/x86_64/memory/vma.c#L164) 持有同一把 `task_list_lock`，扫描后完成 TLB 同步，[共享后备对象](../../../kernel/memory/shared_backing.c#L618) 才能释放被截掉的页。若扫描先取得锁，提交时重读到已撤下的父 PTE。若 fork 先取得锁，子任务在解锁前已入表，扫描会同时撤下父子叶项。复核失败时跳过该回调，子页表从未借到这些物理页。
- `arch_fork_discard_child`：释放 `tsk->fpu_save`（若非空）并置空 `tsk->mm = NULL`（`child->mm` 由 `arch_fork_clone` 失败路径统一回滚并销毁）。

#### `aarch64`（`kernel/arch/aarch64/cpu/user_task.c`）
- `struct arch_fork_child { struct aarch64_user_task *owner; };`
- `arch_fork_validate`：检查 `regs != NULL`、`aarch64_user_frame_is_valid(regs)`、`aarch64_user_task_is_user(parent)` 及 `parent->thread->user_task/image/mm` 非空。
- `arch_fork_pick_cpu`：直接复用 `aarch64_user_pick_cpu(allowed_out)`。
- `arch_fork_clone`：分配 `child_image`（`aarch64_user_image_fork_shell`）与 `child_owner`，保留父任务的映像目录和索引。`aarch64_vm_edit_begin(parent_mm)` 成功后，在编辑窗口内通过 `user_vm_clone_fork()` 回调 `publish(ctx, &child)`。失败时该 VM 层先回滚父叶项、驻留记录和引用，再由架构层销毁仍未发布的子映像。每次成功 begin 恰好执行一次 end，恢复父 TTBR0、TLS 和入口 IRQ 状态。begin 自身失败时清理子映像和 owner，并直接返回错误码。发布成功后尊重子任务的映像所有权。
- `arch_fork_prepare_child` / `arch_fork_discard_child`：复用现有 `user_task_prepare` / `user_task_discard` 的架构侧逻辑，包括 FPU 分配与 `aarch64_fp_save`、`mm`、`addr_limit`、内核栈几何、`pt_regs` 复制与 `frame->x0 = 0`、`arch_task_prepare_user_entry` 和 `tpidr_el0`/`tpidrro_el0` 复制。编辑窗口内使用父 `owner->vm.edit_tpidr_*` 的原值。`discard` 清理 `fpu_save`、`mm` 和 `thread->user_task`，子映像及 owner 由 `arch_fork_clone` 回收。公共层处理 `files` 与通用 task 字段。
- `arch_fork_commit_child` 为空操作，子地址空间由 `user_vm_clone_fork()` 在调用 `publish()` 前准备完毕。

---

## 4. 失败注入与双架构验收方案

### 4.1 宿主单元测试（`hosttests/`）
在 `hosttests/cases/test_sched_fork.c` 用真实公共编排和架构替身验证以下路径，通过 `@os01-test` 元数据和 `make regen-test-catalog` 注册。公共构造器现有宿主测试同时覆盖 `commit` 在锁内且仅经成功路径执行。

1. 成功返回捕获的子 PID，子进程继承 `nofile` 并接管复制的 `files`，临时 CPU 掩码释放一次。父进程无文件表时，子进程对应字段为空。分别验证原生与 Linux ABI 的子进程标志。
2. 校验失败直接返回原错误码。clone 在回调前失败时，发布回调、文件表复制和任务构造器均未调用。
3. 选核失败、文件表复制失败、任务预分配失败和 `prepare` 失败均透传错误码，并释放已获取的资源。`prepare` 失败不进入 `discard` 或 `commit`。
4. 锁内 CPU 复核拒绝时，`discard`、架构回滚及文件表解除引用各执行一次，`commit` 未执行。

### 4.2 内核自测与故障注入（`KERNEL_SELFTEST=1`）
使用真实用户态父任务经系统调用入口触发 fork。故障注入和观测限定在 `OS01_SELFTEST` 构建，按目标父任务及本次调用一次性启用。

- **注入点 A · 构造失败**。在已有至少一个子叶或子页表分配后触发 `-ENOMEM`，复用架构构造失败清理。此时未经过 PID 分配，按父任务和本次调用标记断言未进入发布回调、未分配子 PID，也未出现任务插入事件。
- **注入点 B · 发布失败**。在 `prepare` 成功后用内部 `tsk->pid` 标识本次子任务，从锁内 CPU 复核进入同一拒绝分支并返回 `-EINVAL`。在实际任务表插入与 runqueue enqueue 位置记录事件，断言两个位置均无该子任务事件，且 `commit` 未执行。无注入的成功对照须分别观测到一次初次发布的插表事件和入队事件。
- **回滚观察**。父进程首次用户写入前，比较失败前后的 PA、硬件权限、架构侧 COW 状态和 `page_cow_refs()`。私有可写页恢复可写，已有 COW 的页保持原权限与引用数，aarch64 同时校验驻留记录的 `share` 和父 TTBR0 恢复。核对文件引用、分配的子页表和任务资源回到基线，随后让父继续访问并校验数据。x86_64 夹具还校验私有 2 MiB 副本、无 VMA 的可写 ELF 页、私有 `PROT_NONE` 保留页及借用设备映射和后备对象的所有权。成功对照要求 ELF 页的子端写入不影响父进程，私有 `PROT_NONE` 页在恢复权限后读回原数据且父子物理页不同。
- **x86_64 并发截断**。测试暂停点位于共享槽记录完成后、获取发布锁前，父 CPU 此时不持锁且可响应中断，第二 CPU 可以完成 TLB shootdown。第二 CPU 截断文件并等待失效完成，随后让 fork 发布。检查子 PTE 从未安装被截掉的 PA，未被截掉的共享页仍按原对象与偏移共享。对照顺序让 fork 先发布，再完成截断，核对父子 PTE 都被撤下。以实际父子访问验证未被截掉页的共享写入。
- **x86_64 自测接入**。在自测镜像布置可通过 `spawn_user_task()` 启动的用户态夹具。[selftest.c](../../../kernel/selftest/selftest.c) 注册 `x86_fork_rollback`，双核及以上再注册 `x86_fork_truncate`。[boot_late.c](../../../kernel/selftest/boot_late.c) 在调度器启动后运行并报告对应结果，同步调整 [x86_64 预期用例计数](../../../kernel/include/arch/x86_64/boot.h) 和统计它的调用方。测试夹具通过自测入口报告结果，纳入 `test-kernel-selftest` 的摘要门禁。

### 4.3 双架构 QEMU 端到端与静态审计回归
- **静态审计与宿主基线**：
  - `make test-host`（含迁移后的 `test_fork_user_map`、`test_waitpid` 和新增 `test_sched_fork`）
  - `python3 -m unittest qemutests.test_intr_dispatch_audit qemutests.test_context_facade`
  - `make PROFILE=x86_64-clang test-static`
  - `make PROFILE=aarch64-clang test-aarch64-audit`
  - `make PROFILE=aarch64-clang test-static CASE=sched-common-compile`
- **x86_64**：
  - `make OS01_SYSTEST=1 test-syscall`（除原生 syscall E2E 外，由带 Linux ABI note 的静态 ELF 经 Linux `fork` 验证子返回 0、子继续用 Linux `_exit` 退出、父用 Linux `wait4` 收到该 PID 和退出状态）
  - `make KERNEL_SELFTEST=1 test-kernel-selftest`（在自测镜像提供用户态夹具，完成注入 A/B 和双核截断排序后才报告通过）
- **aarch64**：
  - `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 SMP=1 DISPLAY=none run-aarch64-uefi`（`aarch64_user_fork_cow` 夹具接入 A/B，自测摘要须报告通过）
  - `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=smp`（2 核 SMP fork 与运行时回归）
  - `make PROFILE=aarch64-clang test-aarch64 MODE=systest`（用户态 syscall 回归）

`USER_RUNTIME_CASE=migration` 的 `cpumask_t` 观测接口编译故障由[路线图](../../roadmap.md)的验证与框架条目跟踪。当前双核 fork 由 `USER_RUNTIME_CASE=smp` 验收。
