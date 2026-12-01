# 生命周期 1 · fork 与子任务发布统一实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**版本** v5 · **状态** 计划评审通过

**Goal:** 在 `kernel/sched/fork.c` 收敛双架构统一的 `sched_fork()` 事务编排与 `sched_alloc_and_publish_task()` 原子发布路径，消除 `x86_64` 提前插表窗口并补齐双架构构造/发布失败回滚及并发截断不变量。

**Architecture:** `sys_native_fork()` 调用公共 `sched_fork()`，后者通过 `kernel/include/arch/fork.h` 定义的六个 `arch_fork_*` 钩子驱动架构层完成校验、选核、地址空间克隆、状态准备、锁内提交与失败回滚。`sched_alloc_and_publish_task()` 新增可选 `commit` 回调，在 `task_list_lock -> rq_lock` 复核通过后、首次入表前执行不可失败的最终提交。两套后端均就绪后在单独的切换任务中统一切换 `sys_native_fork()` 入口，保证每个提交均可完整编译并链接双架构内核。

**Tech Stack:** C11 (x86_64 / aarch64 freestanding kernel), GNU Make, Clang/LLD, Host C unit tests, Python QEMU/static-audit harnesses.

**Spec:** [2026-12-02-lifecycle-1-fork-publish-design.md](../specs/2026-12-02-lifecycle-1-fork-publish-design.md)

## Global Constraints

- 所有可失败步骤必须发生在子任务对其他 CPU 可见之前；`sched_alloc_and_publish_task()` 传 `name = NULL`（在 `task_list_lock` 内继承 `comm`）、`out_task = NULL`、标志为 `PF_PROCESS | (parent->flags & PF_LINUX_ABI)`。
- 公共 fork 回调使用 `sched_fork_task_*` 前缀，符合 `test-aarch64-audit` 的符号规则。Task 2 只让 `sched/fork.c` 进入宿主测试和 `SCHED_COMMON_COMPILE_TUS`，显式从 x86_64 `sched/*.c` 产品扫描中排除。Task 5 撤销临时排除，并把它加入 aarch64 产品白名单。
- `arch_fork_commit_child()` 在 `task_list_lock -> rq_lock` 下执行，严禁失败、分配、阻塞或跨核等待；释放 `files_t`（`files_unpin`）必须发生在发布锁之外。
- `x86_64` 的新 clone 失败和发布失败回滚均在 VMA 元数据仍可用时撤销借用映射（`VMA_IO` 与 `vm_shared_backing != NULL`），并把独立的 `child_pgd` 内核虚拟地址传给 `vmm_free_user_map()`。
- 新增或修改的内核日志使用 `log_*` / `debug_*`，不引入 `serial_printk` / `color_printk`；新增宿主测试用 `@os01-test` 元数据并运行 `make regen-test-catalog`，将 `config/` 与 `mk/generated/` 生成物一并提交。
- 宿主测试从仓库根运行 `make test-host`。Task 1–5 各自在提交前执行 `make PROFILE=x86_64-clang kernel.bin` 与 `make PROFILE=aarch64-clang aarch64-uefi-kernel`，确认实际链接。单个调度 TU 编译检查额外运行。
- aarch64 单核 EL0 验收用下面各任务指定的 `run-aarch64-uefi` 命令保存串口输出。看到完整的 `[TEST] END suite=kernel-selftest` 后退出 QEMU。客体启动后 90 秒内缺完整摘要即失败。退出后对日志运行 `python3 qemutests/check_kernel_selftest.py <串口日志>`，并确认 `aarch64_user_fork_cow` 有独立 `PASS` 记录。

## Review Focus

- **父进程无 `files` 表（`parent->files == NULL`）**：`sched_fork_publish` 跳过 `files_dup`，`sched_fork_task_prepare` 保持 `tsk->files = NULL`，发布失败时不调用 `files_unpin(NULL)`（Task 2 宿主单测覆盖）。
- **Pass 1 中 `pmm_cow_acquire(pa, false)` 失败或已为 COW 的页在发布失败时回滚**：预存 COW 页保留父 PTE，发布失败只归还子侧的一份引用。Pass 1 获取失败后，只归还已成功取得的引用（Task 4 接入，Task 6 运行）。
- **Pass 2 已降级部分页后失败**：在任何可能进入回收的步骤前确立 `child_pgd` 独立所有权，只恢复已完成降级的父 PTE（未降级项保持原状），不回收父页表（Task 4 / Task 6 覆盖）。
- **VMA 之外的 ELF `.data`/`.bss` 与私有 `PROT_NONE` 保留页**：Pass 1 立即复制为私有页（保留权限/NX/`PAGE_PROTNONE`，清除 `PAGE_COW`），发布失败时由私有页回收释放，父进程保持独立物理页（Task 4 / Task 6 覆盖）。
- **Linux ABI（`PF_LINUX_ABI`）子进程继承**：x86_64 静态 Linux ABI ELF 内部执行 `SYS_fork -> 子 _exit -> 父 wait4`（而非原生进程先 fork 再 exec），直接验证 `PF_LINUX_ABI` 跨 `fork` 继承（Task 7 `test-syscall` 覆盖）。

---

### Task 1: 公共发布器 `commit` 回调、注入/观测钩子与 `fork` 头文件契约

**Files:**
- Create: `kernel/include/sched/fork.h`
- Create: `kernel/include/arch/fork.h`
- Modify: `kernel/include/sched/internal.h` (`sched_alloc_and_publish_task` 签名)
- Create: `kernel/include/selftest/fork.h`（跨架构自测的注入与事件记录契约，仅 `OS01_SELFTEST`）
- Modify: `kernel/sched/kthread.c` (`sched_alloc_and_publish_task` 增加可选 `commit` 参数，并在 `OS01_SELFTEST` 下于锁内复核分支接入注入 B、在 `list_add_to_before` / `enqueue_task` 处记录发布事件)
- Modify: `kernel/arch/aarch64/cpu/user_task.c`, `kernel/arch/aarch64/sched/exec.c`, 及调用 `sched_alloc_and_publish_task` 的宿主测试替身（补传 `NULL`）

**Interfaces:**
- Produces:
  - `int64_t sched_fork(void *arch_frame);` (`kernel/include/sched/fork.h`)
  - `typedef int (*sched_fork_publish_fn)(void *ctx, struct arch_fork_child *child);` (`kernel/include/arch/fork.h`)
  - `arch_fork_validate`, `arch_fork_pick_cpu`, `arch_fork_clone`, `arch_fork_prepare_child`, `arch_fork_commit_child`, `arch_fork_discard_child` (`kernel/include/arch/fork.h`)
  - `int sched_alloc_and_publish_task(unsigned cpu, const cpumask_t *allowed_cpus, uint64_t flags, const char *name, int (*prepare)(task_t *, void *), void (*commit)(task_t *, void *), void (*discard)(task_t *, void *), void *arg, task_t **out_task, int *out_pid);` (`kernel/include/sched/internal.h`)
  - `void sched_fork_test_arm(pid_t parent_pid, enum sched_fork_test_point point, unsigned nth);`、`bool sched_fork_test_hit(pid_t parent_pid, enum sched_fork_test_point point);`、`void sched_fork_test_record(pid_t parent_pid, enum sched_fork_test_event event, pid_t child_pid);`、`void sched_fork_test_disarm(struct sched_fork_test_observation *out);`（`kernel/include/selftest/fork.h`）。同一时刻只测试一个父任务，按父 PID 和单次调用记录。`nth` 从 1 起，`NONE` 只记录成功对照。注入点含 `CLONE_A`、`PUBLISH_B`、`X86_EXISTING_COW`、`X86_FIRST_COW`、`X86_BEFORE_PUBLISH`。事件含 `PUBLISH_ENTER`、`PID_ALLOCATED`、`COMMIT`、`LIST_INSERT`、`RQ_ENQUEUE`，快照提供各事件次数、实际子 PID 和注入命中次数。
  - `void sched_fork_test_resource_delta(pid_t parent_pid, enum sched_fork_test_resource kind, int delta);`。为本次 fork 记录各类已取得和已释放次数，`+1`、`-1` 分别发生在取得成功和实际回收处。Task 1 实现快照与构造器的 task 栈、thread、任务掩码计数，Task 2 记录调用方的临时掩码和复制的文件表。Task 4 增加 x86_64 FPU、回滚记录块、子页表、子私有 4 KiB/2 MiB 页，以及旧 COW 获取和首次降级次数。

- [ ] **Step 1: 定位仓库内所有 `sched_alloc_and_publish_task` 调用点与宿主替身**

先用 CodeGraph 定位定义，再用 `rg -n "sched_alloc_and_publish_task" kernel/ hosttests/` 清点所有生产和宿主调用。对实参和模拟签名一并迁移。

- [ ] **Step 2: 新增 `kernel/include/sched/fork.h` 与 `kernel/include/arch/fork.h`**

按 Spec §2.1 写入两个头文件，包含完整函数签名、注释与 include guards（`KERNEL_SCHED_FORK_H`、`KERNEL_ARCH_FORK_H`）。

- [ ] **Step 3: 扩展 `sched_alloc_and_publish_task()` 支持 `commit` 回调与 `OS01_SELFTEST` 注入 B/观测**

- 在 `kernel/include/sched/internal.h` 与 `kernel/sched/kthread.c` 增加 `void (*commit)(task_t *, void *)` 参数；在 `task_list_lock -> rq_lock` 复核通过后、`list_add_to_before` 前调用 `if (commit) commit(tsk, arg);`。
- 在 `kernel/sched/kthread.c` 的 `#ifdef OS01_SELFTEST` 中实现观测接口。按父 PID 武装，实际子 PID 从 `alloc_pid()` 后的 `tsk->pid` 捕获。只观察带 fork `commit` 回调的进程创建路径，防止捕获同一父任务启动的内核线程。用 release/acquire 发布武装和完成状态，等目标调用结束再提取快照。锁内通过有界标量更新记录事件，无分配、阻塞和跨核等待。
- 注入 B 在 `prepare` 成功后从锁内 CPU 复核进入现有拒绝分支，保留解锁、`discard`、回收和 `-EINVAL` 的处理。分别在首次分配 PID、调用 `commit`、实际 `list_add_to_before` 和初次 `enqueue_task` 的位置记录事件。
- 为 `kthread.c`、`user_task.c`、`exec.c` 及宿主替身现有调用点补传 `NULL`。

- [ ] **Step 4: 在 `hosttests/` 现有 `sched_alloc_and_publish_task` 测试中补 `commit` 锁内语义断言**

扩展 `hosttests/cases/test_kthread_ctor.c` 的真实构造器用例。成功时 `commit` 执行 1 次，回调内确认持有 `task_list_lock` 和目标 `rq_lock` 且子任务尚未入表或入队。复核拒绝时 `commit` 执行 0 次，`discard` 在锁外执行 1 次。

- [ ] **Step 5: 运行宿主测试并验证双架构内核仍可正常链接**

Run: `make test-host`
Run: `make PROFILE=x86_64-clang kernel.bin` 和 `make PROFILE=aarch64-clang aarch64-uefi-kernel`
Run: `make PROFILE=x86_64-clang KERNEL_SELFTEST=1 kernel.bin`
Expected: PASS。

- [ ] **Step 6: Commit**

```bash
git add kernel/include/sched/fork.h kernel/include/arch/fork.h kernel/include/sched/internal.h kernel/include/selftest/fork.h kernel/sched/kthread.c kernel/arch/aarch64/cpu/user_task.c kernel/arch/aarch64/sched/exec.c hosttests/
git commit -m "sched: add fork contracts, commit hook, and publish fault-injection"
```

---

### Task 2: 公共 `sched_fork()` 编排与宿主单元测试

**Files:**
- Create: `kernel/sched/fork.c`
- Create: `hosttests/cases/test_sched_fork.c`
- Modify: `hosttests/mk/sched.mk`（真实 `kernel/sched/fork.c` 的宿主对象规则、`LINK_CFLAGS_sched-fork` 和 `LINK_GROUP_sched-fork`）
- Modify: `kernel/Makefile`（加入 `SCHED_COMMON_COMPILE_TUS`，暂用 `$(filter-out sched/fork.c,$(wildcard sched/*.c))` 保持 x86_64 产品路径，保留 aarch64 产品白名单至 Task 5）
- Regenerate: `config/` 与 `mk/generated/` (`make regen-test-catalog`)

**Interfaces:**
- Consumes: Task 1 的 `arch_fork_*` 契约与 `sched_alloc_and_publish_task`
- Produces: `int64_t sched_fork(void *arch_frame);` 与 `sched_fork_task_{prepare,commit,discard}`（使用 `tsk->files` 与 `files_unpin` 计数管理所有权）

- [ ] **Step 1: 编写 `hosttests/cases/test_sched_fork.c`（含 `@os01-test` 元数据与链接配置）**

元数据使用 `id: test_sched_fork`、`layer: host`、`subsystem: sched`、`link: sched-fork`。在 `hosttests/mk/sched.mk` 用 `LINK_CFLAGS_sched-fork` 配置内核头和宿主替身，令 `LINK_GROUP_sched-fork` 链接从真实 `kernel/sched/fork.c` 编译的 `sched_fork_production.o`。架构钩子和构造器由测试文件提供替身。覆盖 Spec §4.1：
1. `test_sched_fork_success_native_and_linux_abi`：原生（`PF_PROCESS`）与 Linux ABI（`PF_PROCESS | PF_LINUX_ABI`）、捕获 PID、`task_nofile_inherit`、`tsk->files` 接管、`files_unpin` 0 次、`cpumask` 释放 1 次；`parent->files == NULL` 时不调 `files_dup`/`files_unpin`。
2. `test_sched_fork_validate_and_pre_publish_clone_fail`：校验失败透传错误码且不调 `arch_fork_clone`；clone 在回调前失败时不调 `publish`、`files_dup`、`sched_alloc_and_publish_task`。
3. `test_sched_fork_pick_cpu_files_dup_and_prepare_failures`：选核、`files_dup`、预分配及 `arch_fork_prepare_child` 失败均透传错误码；`prepare` 失败不进 `discard`/`commit`，且 `tsk->files` 为 `NULL`、`files_unpin` 精确 1 次。
4. `test_sched_fork_locked_reject_calls_discard_and_unpins_once`：锁内拒绝时，`sched_fork_task_discard` 清空 `tsk->files`、`arch_fork_discard_child` 与 `files_unpin` 各执行 1 次，`commit` 0 次。

- [ ] **Step 2: 用已接通的测试确认行为失败**

先创建文件与最小 `sched_fork()` 骨架，使测试可编译链接并返回 `-ENOSYS`。同时设置 `kernel/Makefile` 的临时 x86_64 排除和公共编译列表，保持两架构产品路径。

Run: `make regen-test-catalog && make test-host`
Expected: `test_sched_fork` 已运行并报行为断言失败。

- [ ] **Step 3: 实现公共事务**

实现 `sched_fork()`、`sched_fork_publish()` 和 `sched_fork_task_{prepare,commit,discard}()`。按 Spec §2.3 和 §3.1 在发布回调内选核和复制文件表，架构准备成功后挂载 `tsk->files`，拒绝发布时解除挂载并在锁外释放一次。在 `OS01_SELFTEST` 下记录 `PUBLISH_ENTER`，此时尚未分配子 PID。记录临时 CPU 掩码和复制的文件表各自的取得、释放事件。保留现有 `sys_native_fork()` 和两个架构的运行时入口。

- [ ] **Step 4: 运行宿主、目录检查与双架构构建**

Run: `make check-test-catalog test-host`
Run: `make PROFILE=aarch64-clang test-static CASE=sched-common-compile`
Run: `make PROFILE=x86_64-clang kernel.bin` 和 `make PROFILE=aarch64-clang aarch64-uefi-kernel`
Expected: 全部 PASS。

- [ ] **Step 5: Commit**

```bash
git add kernel/sched/fork.c kernel/Makefile hosttests/cases/test_sched_fork.c hosttests/mk/sched.mk config/ mk/generated/
git commit -m "sched: implement sched_fork orchestration and host unit tests"
```

---

### Task 3: `aarch64` 后端与实际 VM 注入点

**Files:**
- Modify: `kernel/arch/aarch64/cpu/user_task.c` (实现 `arch_fork_validate`, `arch_fork_pick_cpu`, `arch_fork_clone`, `arch_fork_prepare_child`, `arch_fork_commit_child`, `arch_fork_discard_child`，暂留 `arch_syscall_fork` 兼容入口直至 Task 5 切换)
- Modify: `kernel/arch/aarch64/memory/user_vm_fork.c`（`user_vm_clone_fork()` 的第一个实际子叶安装后接入注入 A）

**Interfaces:**
- Consumes: Task 1 的架构接口和 `sched_fork_test_hit()`
- Produces: `aarch64` 完整 `arch_fork_*` 后端和 `CLONE_A` 注入点。Task 5 切换 syscall 后启用 A/B 场景。

- [ ] **Step 1: 在实际 `user_vm_clone_fork()` 路径接入注入 A**

`arch_vmm_map_4k_new()` 成功、`st->child_mapped` 已置位后，在 `OS01_SELFTEST` 下调用 `sched_fork_test_hit(父 PID, CLONE_A)`。命中以 `-ENOMEM` 进入现有 `fail` 清理。该步骤在子叶真实存在后才可命中。

- [ ] **Step 2: 在 `kernel/arch/aarch64/cpu/user_task.c` 实现 `arch_fork_*` 六个后端函数**

按 Spec §3.3 实现，复用 `aarch64_vm_edit_begin/end`、`aarch64_user_image_fork_shell`、`user_vm_clone_fork` 和已有的架构准备逻辑，`arch_fork_commit_child()` 为空操作。保留旧 `arch_syscall_fork()` 的文件表、PID 和发布逻辑至 Task 5，避免提前依赖未链接的 `sched_fork()`。保留 spawn 和 exec 的原始语义。

- [ ] **Step 3: 编译并运行 aarch64 现有 EL0 自测验证无回归**

Run: `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 SMP=1 DISPLAY=none run-aarch64-uefi`
Run: `make PROFILE=x86_64-clang kernel.bin` 和 `make PROFILE=aarch64-clang aarch64-uefi-kernel`
Expected: 双架构产品内核链接，aarch64 原有 M4.1–M4.14 自测摘要通过。

- [ ] **Step 4: Commit**

```bash
git add kernel/arch/aarch64/cpu/user_task.c kernel/arch/aarch64/memory/user_vm_fork.c
git commit -m "aarch64: implement arch_fork backend and VM clone fault-injection hook"
```

---

### Task 4: `x86_64` `arch_fork_*` 后端与 3-step COW/借用页回滚

**Files:**
- Modify: `kernel/arch/x86_64/sched/fork.c`（实现 `arch_fork_*` 和独立的新 clone 助手 `x86_fork_clone_mm`，保留旧 `do_fork()` 及其 `fork_mm_copy()` 至 Task 5）
- Modify: `kernel/arch/x86_64/memory/vmm.c`（仅自测构建，为本次被回滚的独立子根记录真实的页表和私有页释放）
- Modify: `kernel/include/selftest/fork.h`（x86_64 暂停及共享叶观测接口）
- Modify: `hosttests/cases/test_fork_user_map.c`（增加新 helper 的静态所有权和发布检查，保留旧入口检查至 Task 5）

**Interfaces:**
- Consumes: Task 1 的 `arch_fork_*`、自测观测接口和 `pmm_cow_acquire()`（`kernel/include/memory/pmm.h`）
- Produces: `x86_64` 完整 `arch_fork_*` 后端。Task 6 可按阶段注入 Pass 1 或 Pass 2 失败，并在无锁区间安排截断排序。

- [ ] **Step 1: 为新路径增加源码检查**

限定在 `x86_fork_clone_mm` 和新的 `arch_fork_*` 路径，检查没有提前插入任务表，回收调用收到独立 `child_pgd`，且撤下借用页发生在销毁 VMA 之前。保留匹配旧 `do_fork` / `fork_mm_copy` 的检查。真实的 COW 局部回滚由 Task 6 的内核自测验证。

- [ ] **Step 2: 运行迁移后的测试确认预期失败**

Run: `make test-host`
Expected: `test_fork_user_map` 在新路径断言处失败，旧路径检查仍通过。

- [ ] **Step 3: 实现 `x86_64` `arch_fork_*` 后端（含独立 `child_pgd` 与注入 A）**

- 仅让 `arch_fork_clone()` 调用新 `x86_fork_clone_mm()`。旧 `do_fork()` 继续使用未改变的 `fork_mm_copy()`，直到 Task 5 同时删除。新助手在拷贝 `parent_mm` 后立即把 `child_mm->pgdir` 设置为 `Virt_To_Phy(child_pgd)`。回收助手始终接收独立 `child_pgd` 的内核虚拟地址。
- 严格按 Spec §3.3 实现 Pass 1（`VMA_IO`、`vm_shared_backing` under `mm->lock`、`pmm_cow_acquire(pa, false)`、待首次共享槽、私有页含 VMA 外 ELF `.data`/`.bss` 与私有 `PROT_NONE`）与 Pass 2（`pmm_cow_acquire(pa, true)`、区分已降级/未降级条目的回滚日志、`flush_tlb()`）。
- 在 `OS01_SELFTEST` 下接入三个分配或引用失败点。Pass 1 已构造子叶或已挂入子页表后触发 `CLONE_A`，以 `-ENOMEM` 走构造失败清理。`X86_EXISTING_COW` 在 Pass 1 对已有 COW 页获取子引用前触发，失败等同获取返回 `-EOVERFLOW`。`X86_FIRST_COW` 在 Pass 2 对待首次降级叶获取引用前触发，失败等同获取返回 `-EINVAL`。后两处从各自原有错误出口回滚，允许按第 N 次获取命中。
- 对单次测试目标，在子 FPU、记录块、页表和私有页的分配成功处记账。回滚释放记录由真实回收点生成。调用 `vmm_free_user_map()` 前把该独立子根登记为本次回滚的观测对象，回收循环仅为匹配的根记录页表和私有 4 KiB/2 MiB 页释放，返回后撤销登记。旧 COW 子引用和首次降级在实际成功后分别计数，回滚在归还引用和恢复 PTE 后记录对应完成事件。
- 实现 `arch_fork_commit_child()` 在 `task_list_lock` 下重读 `vm_shared_backing` 父槽并写入预留子槽。
- 在 `arch_fork_clone()` 完成 Pass 2、调用 `publish()` 前接入 `X86_BEFORE_PUBLISH` 暂停点。此时释放了 `mm->lock` 和发布锁，保持中断可响应。测试先用 release/acquire 标量握手报告已暂停，等待另一核完成截断并释放。等待有超时，超时进入实际 clone 回滚。暂停/释放接口通过 `kernel/include/selftest/fork.h` 暴露给 Task 6，仅在自测构建编入。
- 暂停点在父 CPU 上采集两个受测共享 VA 的子槽状态，向控制端交付快照。测试前记录被截断页和保留页的原 PA。`arch_fork_commit_child()` 在实际写入受测共享子 PTE 的位置记录 VA 和 PA，跳过空槽时记录未写入结果。仅按已武装的父任务和两个指定 VA 记录，避免在发布锁内扩展记录或等待。

- [ ] **Step 4: 运行宿主测试验证通过**

Run: `make test-host`
Run: `make PROFILE=x86_64-clang kernel.bin` 和 `make PROFILE=aarch64-clang aarch64-uefi-kernel`
Run: `make PROFILE=x86_64-clang KERNEL_SELFTEST=1 kernel.bin`
Expected: PASS。

- [ ] **Step 5: Commit**

```bash
git add kernel/arch/x86_64/sched/fork.c kernel/arch/x86_64/memory/vmm.c kernel/include/selftest/fork.h hosttests/cases/test_fork_user_map.c
git commit -m "x86_64: implement arch_fork backend with 3-step COW and safe rollback"
```

---

### Task 5: 原子切换入口、迁移审计并启用 aarch64 A/B 验收

**Files:**
- Modify: `kernel/syscall/sys_native.c` (`sys_native_fork()` 改为调用 `sched_fork(ctx ? ctx->arch_frame : NULL)`)
- Modify: `kernel/Makefile`（撤销 x86_64 对 `sched/fork.c` 的临时排除，加入 aarch64 产品白名单及 EL0 错误路径夹具的构建规则）
- Modify: `kernel/include/arch/syscall.h` (移除 `arch_syscall_fork`)
- Modify: `kernel/include/sched/task.h` (移除 `do_fork`)
- Modify: `kernel/arch/x86_64/intr/syscall_frame.c` (移除 `arch_syscall_fork`)
- Modify: `kernel/arch/x86_64/sched/fork.c`（移除旧 `do_fork()` 及其专用 `fork_mm_copy()`）
- Modify: `kernel/arch/aarch64/cpu/user_task.c` (移除旧 `arch_syscall_fork` 与 `user_task_fork_publish`)
- Modify: `hosttests/cases/test_waitpid.c` (将 `arch_syscall_fork` 替身改为 `sched_fork` 替身)
- Modify: `hosttests/cases/test_fork_user_map.c`（迁移所有旧函数、签名及失败标签检查）
- Modify: `qemutests/intr_dispatch_audit.py`、`qemutests/test_intr_dispatch_audit.py`、`qemutests/test_context_facade.py`（同步切换符号、调用边和返回帧断言）
- Modify: `kernel/selftest/fixtures/aarch64_user_fork_cow.S`、`kernel/selftest/test_aarch64_user_fork_cow.c`（新增真实 EL0 错误路径与前后状态观察）

**Interfaces:**
- Consumes: Task 2 `sched_fork`、Task 3 `aarch64` 后端、Task 4 `x86_64` 后端

- [ ] **Step 1: 在一个提交内切换入口、产品源码和依赖该入口的宿主检查**

按 Files 清单切换 `sys_native_fork()` 并保留返回码及日志处理。撤销 x86_64 临时排除，加入 aarch64 产品白名单，保留公共编译检查。删除旧声明、定义及专用助手。迁移 waitpid 链接替身及 `test_fork_user_map` 的全部旧检查，保留非法调用校验、无整 `mm` 回退、分配顺序和回滚所有权的断言。

- [ ] **Step 2: 同步更新符号和调用边审计**

在审计脚本、合成 ELF 夹具及上下文单测里同步切换边。x86_64 使用 `arch_fork_prepare_child -> arch_task_prepare_user_entry`，并验证返回帧先置 `rax = 0`。aarch64 使用 `sys_native_fork -> sched_fork`，保留原有 VM 和 COW 边。

- [ ] **Step 3: 启用 aarch64 EL0 的 A/B 与成功对照**

在 `aarch64_user_fork_cow.S` 增加错误路径模式和 `kernel/Makefile` 中对应 ELF/嵌入对象规则。夹具先建立可写、已有 COW 的基线，再用真实 `svc #0` 调用 fork。按测试轮次断言 A 返回 `-ENOMEM`、B 返回 `-EINVAL`，检查后继续写入并验证内容。用第一轮正常 fork 和保活的见证子进程建立已有 COW 页，确保基线中也保留一路首次共享的私有可写页。

错误路径 ELF 先轮询 `FC_SVC_STAGE`。`aarch64_user_fork_cow_test_stage_query()` 扩展为识别本场景已绑定的父 PID 和正常 fork 后的见证子 PID。未绑定的调用者仍在 EL0 收到 `-ENOSYS`。新模式的等待使用有符号比较（`cmp` 后 `b.ge`），负值或未达就绪阶段时通过 `FC_SVC_YIELD` 有界重试。正常对照同时观测到放行前的等待和放行后的就绪，防止提前执行 `SYS_open`。

`test_aarch64_user_fork_cow.c` 的 worker 在锁外 `files_alloc()`，持 `task_list_lock` 按 spawn 返回的 PID 找到仍在等待的任务，确认 `tsk->files == NULL` 后移交初始引用。只有安装成功且父 PID 已绑定才发布就绪阶段。安装失败时由 worker 在锁外 `files_unpin()`。已安装的表由任务退出路径释放。夹具获准继续后用原生 `SYS_open` 打开自测镜像已有的 `/etc/vfs-selftest.txt`，要求得到可用 fd。测试观察可额外 pin 该 `file_t` 直至退出后核对，最后归还这份观测引用。

在现有 syscall enter/ret 观察点按目标父任务和本次调用武装、采集并解除注入。进入 fork 时保存父 PA、权限、驻留标记和实际打开文件引用基线，返回观察点在首次写之前检查它们及父 TTBR0。A 命中一次，发布回调、PID 分配及实际插表/入队均为 0。B 命中一次并有内部子 PID，`commit`、插表与入队均为 0。正常对照各发生一次提交、插表和初次入队。完成测试后让父任务和见证子进程退出并等待回收，对照页表、任务资源和文件引用基线。

- [ ] **Step 4: 验证双架构内核、审计与 aarch64 EL0/SMP 门禁**

Run: `make PROFILE=x86_64-clang kernel.bin` 和 `make PROFILE=aarch64-clang aarch64-uefi-kernel`
Run: `make test-host`
Run: `python3 -m unittest qemutests.test_intr_dispatch_audit qemutests.test_context_facade`
Run: `make PROFILE=x86_64-clang test-intr-dispatch-audit` 和 `make PROFILE=aarch64-clang test-aarch64-audit`
Run: `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 SMP=1 DISPLAY=none run-aarch64-uefi`
Run: `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=smp`
Expected: 双架构内核实际链接，宿主和新调用边审计通过，`aarch64_user_fork_cow` 含 A/B 的完整摘要与 `smp` 通过。

- [ ] **Step 5: Commit**

```bash
git add kernel/ hosttests/cases/test_waitpid.c hosttests/cases/test_fork_user_map.c qemutests/intr_dispatch_audit.py qemutests/test_intr_dispatch_audit.py qemutests/test_context_facade.py
git commit -m "sched: switch sys_native_fork to unified sched_fork across x86_64 and aarch64"
```

---

### Task 6: `x86_64` 用户态夹具接线、故障注入与并发截断自测

**Files:**
- Create: `user/x86_fork_probe/x86_fork_probe.c` 与 `user/x86_fork_probe/app.mk`（真实用户态 ELF）
- Modify: `user/apps.mk`（仅在 x86_64 且 `KERNEL_SELFTEST=1` 时纳入 `x86_fork_probe/app.mk`，继承现有用户程序发布和镜像依赖规则）
- Create: `kernel/selftest/test_x86_fork_lifecycle.c` (`x86_fork_rollback` 与 `x86_fork_truncate`)
- Create: `kernel/include/selftest/x86_fork_lifecycle.h`（x86_64 自测的 syscall 进入和返回观察声明）
- Modify: `kernel/syscall/sys_native.c`（仅 x86_64 `OS01_SELFTEST` 调用进入/返回观察）
- Modify: `kernel/selftest/selftest.c` (注册 `x86_fork_rollback`，SMP >= 2 注册 `x86_fork_truncate`)
- Modify: `kernel/selftest/boot_late.c` (调度器启动后运行并报告结果)
- Modify: `kernel/include/arch/x86_64/boot.h` 和 `kernel/arch/x86_64/smp/boot.c`（常驻回滚 case 及按核数选择的截断 case 计数）
- Modify: `qemutests/test_kernel_selftest_result.py`（同步 late cases 的源检查与结果契约）

**Interfaces:**
- Consumes: Task 1/4/5 的 `CLONE_A`、`PUBLISH_B`、`X86_EXISTING_COW`、`X86_FIRST_COW`、`X86_BEFORE_PUBLISH`、事件记录与 `sched_fork()`
- Produces: `test-kernel-selftest` 的 `x86_fork_rollback` 以及 `x86_fork_truncate`

- [ ] **Step 1: 构建并接入仅 x86_64 自测镜像安装的 `/bin/x86_fork_probe`**

`app.mk` 设置 `APP_SOURCES := x86_fork_probe.c`。在 `user/apps.mk` 的程序发现阶段，只有 `KERNEL_SELFTEST=1` 且 `RUNTIME_TARGET_user=x86_64-unknown-none` 才保留该 manifest。由 `mk/components/user.mk` 发布 `$(USER_ARTIFACT_DIR)/x86_fork_probe.elf`，由 `config/rootfs.mk` 的通用规则安装为 `/bin/x86_fork_probe`，并通过 `USER_ARTIFACTS` 进入镜像依赖。夹具按参数选择回滚或截断场景，等测试控制端绑定 PID 后才进入目标 fork。启动、暂停和结束握手均有截止时间。

- [ ] **Step 2: 实现 `x86_fork_rollback` 与 `x86_fork_truncate` 并接入自测框架**

- 控制端通过 `spawn_user_task("/bin/x86_fork_probe", argv)` 启动父进程，绑定 PID 和测试场景。syscall 进入观察保存目标页、任务和文件引用基线并武装注入，返回观察在恢复用户态前检查快照。A/B 断言与 Spec §4.2 一致，运行真实用户态成功对照检查 PID、返回 0、2 MiB 私有副本、ELF 数据隔离、`PROT_NONE` 恢复、借用设备页和共享后备页归属。
- 对已有 COW 引用获取、首次共享引用获取分别在第 2 次命中前注入错误。每种场景先布置至少两个对应的 VMA 页，验证失败前已观测到一次实际的旧 COW 获取或首次降级。断言只有已完成的条目获得对应回滚事件。检查错误码、注入命中、父 PTE/PA/引用恢复及无发布事件。使用 Task 1/2/4 的逐次资源快照，按类型核对 task/thread/掩码/FPU/文件表/记录块/子页表/私有叶的取得与释放次数，借用页仍由原所有者持有。
- `x86_fork_truncate` 使用从文件偏移 0 开始的两页共享映射，截断目标为第二页。工作线程用 `kernel_thread_on_cpu()` 固定在与父 fork 暂停点记录的 CPU 不同的 CPU。持有该文件的 VFS 节点引用，实际执行 `vfs_truncate(node, PAGE_4K_SIZE)`，检查返回成功并在该调用返回后向父方报告完成。先截断的场景在暂停快照中确认两个子槽为空，等失效及 TLB shootdown 完成后释放 fork。实际 commit 写入事件只允许保留页的 VA/PA，随后核对已截断子槽仍为空。
- 先发布的场景让 commit 先写入两页。待插表/入队和父子就绪握手都出现后才截断。父子在检查完成前保持存活并避开目标页，工作线程完成截断后在 `task_list_lock` 下定位父子，按 `task_list_lock -> mm->lock` 分别核对两侧目标 PTE 已撤下，再放行父子验证保留页共享写入。两种顺序分别等待父子回收并释放控制端的 VFS 节点引用。
- `selftest.c`、`boot_late.c` 与 `arch_post_smp_selftest()` 使用一致条件。基础 late 数增加 `x86_fork_rollback`，`num_cpus >= 2` 时额外计入 `x86_fork_truncate`，保留既有 `num_cpus > 8` 的增加项。同步更新 `test_kernel_selftest_result.py` 的 late 名单、调用数和摘要检查。

- [ ] **Step 3: 运行 `make KERNEL_SELFTEST=1 test-kernel-selftest` 验证通过**

Run: `make KERNEL_SELFTEST=1 test-kernel-selftest`
Run: `make test-host`
Expected: 自测摘要包含两个新增 case 的 PASS，宿主协议与构建检查通过。核对普通与 `KERNEL_SELFTEST=1` 镜像的 `rootfs.manifest`，夹具只出现在自测镜像。

- [ ] **Step 4: Commit**

```bash
git add user/apps.mk user/x86_fork_probe/ kernel/selftest/ kernel/include/selftest/x86_fork_lifecycle.h kernel/syscall/sys_native.c kernel/include/arch/x86_64/boot.h kernel/arch/x86_64/smp/boot.c qemutests/test_kernel_selftest_result.py
git commit -m "selftest(x86_64): wire user fork probe and rollback/truncate selftests"
```

---

### Task 7: Linux ABI `fork` E2E 与全量门禁验收

**Files:**
- Modify: `user/systest/test_libc.c` (扩展 `test_linux_abi_compat`：让带 `GNU` `PT_NOTE` 的静态 Linux ABI ELF 内部自行执行 Linux `SYS_fork` -> 子进程 Linux `SYS_exit` -> 父进程 Linux `SYS_wait4` 回收并校验状态)

- [ ] **Step 1: 扩展 Linux ABI ELF 内部的 `fork -> _exit -> wait4` 端到端测试**

扩展 `test_linux_abi_compat` 中生成的带 Linux GNU ABI note 的静态 ELF，保留既有 Linux 号和 `arch_prctl` 检查。内部通过 OS01 的 `int $0x80` 入口传 Linux 编号。`rax=57` 触发 fork，子端只在返回 0 时以 `rax=60` 和退出码 42 退出，父端用 `rax=61` 等待实际子 PID，检查返回 PID 和编码状态 `42 << 8`，再以 Linux `_exit` 把探针结果返回给原生 systest。`wait4` 的 `rdi/rsi/rdx/r10` 分别为子 PID、状态地址、0、0。

- [ ] **Step 2: 运行全量静态审计、宿主测试与双架构端到端门禁**

Run: `python3 -m unittest qemutests.test_intr_dispatch_audit qemutests.test_context_facade`
Run: `make test-host`
Run: `make PROFILE=x86_64-clang test-static`
Run: `make PROFILE=aarch64-clang test-aarch64-audit`
Run: `make PROFILE=aarch64-clang test-static CASE=sched-common-compile`
Run: `make OS01_SYSTEST=1 test-syscall`
Run: `make KERNEL_SELFTEST=1 test-kernel-selftest`
Run: `make PROFILE=aarch64-clang KERNEL_SELFTEST=1 AARCH64_EL0_TEST=1 SMP=1 DISPLAY=none run-aarch64-uefi`
Run: `make PROFILE=aarch64-clang test-aarch64 MODE=user-runtime USER_RUNTIME_CASE=smp`
Run: `make PROFILE=aarch64-clang test-aarch64 MODE=systest`
Expected: 全部 PASS。

- [ ] **Step 3: Commit**

```bash
git add user/systest/test_libc.c
git commit -m "test: verify Linux ABI fork inheritance through int 0x80"
```
