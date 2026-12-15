# DUP-13 + ABS-S11 收尾实施计划：AArch64 信号投递并入 `arch_do_signal_delivery()` 强契约

> **依据规格**：`docs/superpowers/specs/2026-12-15-dup-13-abs-s11-signal-delivery-design.md`（已通过规格评审 `VERDICT: APPROVE`）
> **目标分支**：`refactor/dup13-abs-s11-signal-delivery`

---

## 变更总览与提交切分

| Commit | 主题 | 涉及文件 |
|---|---|---|
| Commit 1 | 设计规格与实施计划文档 | `docs/superpowers/specs/2026-12-15-dup-13-abs-s11-signal-delivery-design.md`、`docs/superpowers/plans/2026-12-15-dup-13-abs-s11-signal-delivery.md` |
| Commit 2 | 跨架构 `arch_do_signal_delivery()` 强链接门面与 AArch64 语义对齐 | `kernel/include/arch/thread.h`、`kernel/include/arch/aarch64/syscall.h`、`kernel/arch/aarch64/intr/signal.c`、`kernel/arch/aarch64/intr/trap.c` |
| Commit 3 | 双架构 ELF 静态审计更新与 AArch64 生产 TU 宿主行为测试 | `qemutests/intr_dispatch_audit.py`、`qemutests/test_intr_dispatch_audit.py`、`hosttests/mock/aarch64_signal_delivery/*`、`hosttests/cases/test_aarch64_signal_delivery.c`、`hosttests/mk/intr.mk`、`mk/generated/test-registry.mk` |
| Commit 4 | 路线图、变更日志、信号文档与 AGENTS.md 同步 | `docs/roadmap.md`、`docs/changelog.md`、`docs/signal/signal.md`、`AGENTS.md` |

---

## Task 1：提交设计规格与实施计划（Commit 1）

1. 确认规格书与本计划均已评审通过（`VERDICT: APPROVE`）。
2. 提交：
   - `git add docs/superpowers/specs/2026-12-15-dup-13-abs-s11-signal-delivery-design.md docs/superpowers/plans/2026-12-15-dup-13-abs-s11-signal-delivery.md`
   - `git commit -m "docs: add DUP-13/ABS-S11 aarch64 signal delivery contract spec and plan"`

---

## Task 2：统一 `arch_do_signal_delivery()` 强链接契约与 AArch64 实现（Commit 2）

### 2.1 `kernel/include/arch/thread.h`
- 删除/重写第 9–15 行提及 `aarch64_do_signal_delivery()` 与内联空桩的旧注释（确保 `kernel/` 下无任何 `aarch64_do_signal_delivery` 残留引用）。
- 删除 `#ifdef __aarch64__` 内的 `static inline int arch_do_signal_delivery(pt_regs_t *regs) { (void)regs; return 0; }`（第 27 行）与 `#else` 内的重复声明（第 40 行）。
- 在 `#ifdef __aarch64__ ... #endif` 之外的架构中立区放置统一强声明与更新后的契约注释：
  ```c
  /*
   * Deliver one pending user signal on return to userspace, or clear ignored
   * pending signals when regs == NULL or represents a kernel-mode frame.
   * Returns 1 if a signal handler frame was installed, 0 otherwise; fatal
   * signals terminate the current task without returning.
   */
  int arch_do_signal_delivery(pt_regs_t *regs);
  ```

### 2.2 `kernel/include/arch/aarch64/syscall.h`
- 删除第 57 行 `void aarch64_do_signal_delivery(pt_regs_t *regs);`。
- 保持 `struct aarch64_sigframe` 及 `_Static_assert` 原样不变。

### 2.3 `kernel/arch/aarch64/intr/signal.c`
- 显式 `#include <arch/thread.h>`。
- 将 `void aarch64_do_signal_delivery(pt_regs_t *regs)` 改为 `int arch_do_signal_delivery(pt_regs_t *regs)`：
  1. 先执行非用户任务守卫：
     ```c
     task_t *cur = arch_current_task();
     if (!aarch64_user_task_is_user(cur))
         return 0;
     ```
  2. 再检查 `regs == NULL` 或非 `EL0t` 帧，调用共用 `signal_clear_ignored(cur)` 并返回 `0`：
     ```c
     if (!regs || (regs->spsr_el1 & AARCH64_SPSR_MODE_MASK) != AARCH64_SPSR_MODE_EL0T) {
         signal_clear_ignored(cur);
         return 0;
     }
     ```
  3. 用户态帧调用 `signal_dequeue_action(cur)`：
     - `SIGNAL_ACTION_NONE` → `return 0;`
     - `SIGNAL_ACTION_TERMINATE` / `SIGNAL_ACTION_NO_RESTORER` → 记录日志、`aarch64_vm_native_leave()`、`arch_syscall_exit((uint64_t)act.sig)`（`noreturn`）
     - `SIGNAL_ACTION_HANDLE` → `kmalloc` 失败返回 `0`；`copy_to_user_ft < 0` 释放 `frame` 返回 `0`；成功释放 `frame`、`signal_commit_handler(...)`、改写 `regs->{x0,x30,sp_el0,elr_el1,spsr_el1}` 后 `return 1;`。

### 2.4 `kernel/arch/aarch64/intr/trap.c`
- 显式 `#include <arch/thread.h>`。
- `arch_context_deliver_return_signals(struct pt_regs *frame, enum context_return_mode mode)` 中将 `aarch64_do_signal_delivery(frame);` 改为 `(void)arch_do_signal_delivery(frame);`。

### 2.5 本步验证
- `grep -rn "aarch64_do_signal_delivery" kernel/` 确认 0 命中。
- `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang validate-kernel`
- `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang validate-kernel`
- 提交 Commit 2。

---

## Task 3：更新双架构 ELF 静态审计与新增 AArch64 生产 TU 宿主测试（Commit 3）

### 3.1 `qemutests/intr_dispatch_audit.py`
1. `_A64_DISASM_SYMS`（第 583 行）：`"aarch64_do_signal_delivery"` → `"arch_do_signal_delivery"`。
2. `_audit_x86_context_facade`（第 1166–1172 行）：在 return-work `_check_unique_global_text` 元组中新增 `"arch_do_signal_delivery"`。
3. `_audit_aarch64_context_facade`（第 2112–2118 行）：在 return-work `_check_unique_global_text` 元组中新增 `"arch_do_signal_delivery"`。
4. `_audit_aarch64_context_facade`（第 2135–2136 行）：将 `arch_context_deliver_return_signals` 出边目标从 `"aarch64_do_signal_delivery"` 改为 `"arch_do_signal_delivery"`。

### 3.2 `qemutests/test_intr_dispatch_audit.py`
1. 同步夹具（第 445、530、664 行）：`aarch64_do_signal_delivery` → `arch_do_signal_delivery`。
2. `test_return_work_binding_types`（第 2075–2099 行）：双架构（`x86_64` 与 `aarch64`）弱符号退化检查列表均加入 `("arch_do_signal_delivery", "T", "W")`。
3. 新增负向单测（覆盖 AArch64 `arch_context_deliver_return_signals` 缺少到 `arch_do_signal_delivery` 的调用边时审计报错）。
4. 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang test-harness HARNESS_MODULE=qemutests.test_intr_dispatch_audit` 验证全绿。

### 3.3 AArch64 生产 TU 宿主行为测试（`test_aarch64_signal_delivery`）
1. 创建 `hosttests/mock/aarch64_signal_delivery/`：
   - `arch/cpu.h`：最小遮蔽头，不拉入 `<arch/x86_64/regs.h>` 或目标架构内联汇编。
   - `arch/context.h`：
     - 定义 `#define STACK_SIZE (32 * 1024)`（供 `<sched/task.h>` 中的 `union task_union` 使用）；
     - 前向声明 `struct task_struct; typedef struct task_struct task_t;` 与 `struct aarch64_user_task;`；
     - 定义包含 `struct aarch64_user_task *user_task;` 字段的 `typedef struct thread_struct { struct aarch64_user_task *user_task; } thread_t;`（避免拉入含 AArch64 汇编的生产 `<arch/aarch64/context.h>`）；
     - 声明 `extern task_t *host_test_current;` 并定义 `static inline task_t *arch_current_task(void) { return host_test_current; }`（无条件返回，允许 `NULL`）。
   - `arch/spinlock.h`：
     - 定义与生产布局同尺寸（8 字节）的 `typedef struct { unsigned long lock; } spinlock_T;`（满足 `percpu.h` 中 `_Static_assert(sizeof(percpu_t) == PERCPU_DATA_SIZE)`）；
     - 提供完整宿主安全空锁接口：`SPINLOCK_INIT`、`spin_init`、`spin_lock`、`spin_unlock`、`spin_trylock`、`spin_lock_irqsave`、`spin_unlock_irqrestore`。
   - `aarch64_signal_delivery_stubs.h` 与 `aarch64_signal_delivery_stubs.c`：
     - `host_test_current`、`g_log_level`、`_log_info_impl`、`_log_warn_impl`、`_log_err_impl`；
     - `aarch64_user_task_is_user(const struct task_struct *tsk)`（按生产语义 `return tsk && tsk->thread && tsk->thread->user_task != NULL;`）；
     - `aarch64_vm_native_enter` / `aarch64_vm_native_leave` 调用计数与顺序记录；
     - `aarch64_fp_save` / `aarch64_fp_restore` 调用计数与模式写入；
     - `_Noreturn void arch_syscall_exit(uint64_t status)`（记录调用、顺序与 `status` 后 `longjmp`）；
     - `kmalloc` / `kfree` 计数与失败注入（用于验证 `kmalloc` 失败与正常/失败路径 `kfree` 配对）；
     - `copy_to_user_ft_res` / `copy_from_user_ft_res`（与 `<memory/uaccess.h>` 中的 `static inline` 包装器 `copy_to_user_ft` / `copy_from_user_ft` 对接，记录目标地址、长度、载荷字节，支持失败注入）。
2. 创建 `hosttests/cases/test_aarch64_signal_delivery.c`：
   - 完整 `@os01-test` 块：`id: test_aarch64_signal_delivery`、`layer: host`、`subsystem: intr`、`tier: nightly`、`timing: strict`、`isolation: none`、`scenarios: []`。
   - 覆盖规格书 §2 全部必测用例（`cur == NULL`、内核线程 `user_task == NULL`、`regs == NULL` 三类清理/保留/PID 1、`EL1h` 帧、`EL0t` 无信号 / `SIGTERM` 退出与 `vm_native_leave` 顺序 / 缺 `sa_restorer` 退出 / 正常 handler 投递 816 B 帧与 `fp` & 16 B 对齐 & `vm_native_enter/leave` & `kfree` & `blocked` & `regs` 校验 / `kmalloc` 失败 / `copy_to_user_ft` 失败及 `kfree` 配对）。
3. 更新 `hosttests/mk/intr.mk`：
   - 定义共享 `AARCH64_SIGDELIV_CFLAGS`：
     ```makefile
     AARCH64_SIGDELIV_CFLAGS := $(HOST_CFLAGS) -DOS01_SELFTEST=1 \
         -I$(TEST_MOCK)/aarch64_signal_delivery \
         -I$(TEST_MOCK)/intr_dispatch/aarch64 \
         $(KERNEL_INC) $(LIBC_INC) -I$(TEST_INC) \
         -ffunction-sections -fdata-sections
     ```
   - 参照同文件 `test_arch_signal_delivery`（第 1118–1154 行）写法，补齐关键内核头与遮蔽头依赖，用同一套 `AARCH64_SIGDELIV_CFLAGS` 编译：
     - `hosttests/cases/test_aarch64_signal_delivery.c`
     - `kernel/arch/aarch64/intr/signal.c`
     - `kernel/sched/signal.c`
     - `hosttests/mock/aarch64_signal_delivery/aarch64_signal_delivery_stubs.c`
   - 使用 `-Wl,--gc-sections` 链接生成 `test_aarch64_signal_delivery.elf`。
4. 运行 `TMPDIR=/tmp make PROFILE=x86_64-clang regen-test-catalog` 更新 `mk/generated/test-registry.mk`。
5. 验证：
   - `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog check-scenarios`
   - `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host-case HOST_TEST_BINARIES="test_arch_signal_delivery test_aarch64_signal_delivery test_signal_wait_rules"`
   - 提交 Commit 3。

---

## Task 4：文档同步与全量门禁验收（Commit 4）

### 4.1 文档更新
- `docs/roadmap.md`：
  - 待办总览第 16 行 P2 架构治理未完成项由 `8` 更新为 `7`，移除「余第四轮收尾 1 项」。
  - 关闭 P2 治理收尾残留表中的 `DUP-13 + ABS-S11` 残留条目，并同步近期闭环索引。
- `docs/changelog.md`：在 `2026-12-15` 增加本收尾项闭环记录。
- `docs/signal/signal.md`：更新双架构统一入口 `arch_do_signal_delivery()` 及 `NULL`/非用户帧清理契约说明。
- `AGENTS.md`：第 45 行同步为双架构统一的 `arch_do_signal_delivery()` 描述。
- 提交 Commit 4。

### 4.2 最终全量验收矩阵
1. `grep -rn "aarch64_do_signal_delivery" kernel/ qemutests/ hosttests/` → 0 命中；`kernel/include/arch/thread.h` 无 `static inline int arch_do_signal_delivery`。
2. `TMPDIR=/tmp make PROFILE=x86_64-clang check-test-catalog check-scenarios` → 退出 0。
3. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` → 全部通过。
4. `TMPDIR=/tmp make PROFILE=x86_64-clang test-harness` → 全部通过。
5. `TMPDIR=/tmp make -j4 PROFILE=x86_64-clang validate-kernel test-static` → 全部通过。
6. `TMPDIR=/tmp make -j4 PROFILE=aarch64-clang validate-kernel test-aarch64-audit` → 全部通过。
7. 检查 `git status`（含所有子模块干净）并导出 `git format-patch` + `APPLY.md`。
