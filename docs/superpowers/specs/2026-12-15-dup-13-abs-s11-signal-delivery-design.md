# DUP-13 + ABS-S11 收尾：AArch64 信号投递并入 `arch_do_signal_delivery()` 强契约

## 目标与边界

落实[路线图 P2 治理收尾残留](../../../docs/roadmap.md#p2-子系统与跨架构治理代码去重与抽象校准)（`DUP-13` + `ABS-S11` 主体已于 2026-12-13 闭环后的唯一残留项）。

**现状问题**：
1. `kernel/sched/signal.c` 已提供双架构共用的 `signal_dequeue_action()`、`signal_clear_ignored()`、`signal_commit_handler()` 与 `signal_pending_fatal()`，但 AArch64 的信号投递入口仍使用架构专名 `void aarch64_do_signal_delivery(pt_regs_t *regs)`（定义于 `kernel/arch/aarch64/intr/signal.c`，声明于 `kernel/include/arch/aarch64/syscall.h`）。
2. `kernel/include/arch/thread.h` 的 `#ifdef __aarch64__` 分支保留了 `static inline int arch_do_signal_delivery(pt_regs_t *regs) { (void)regs; return 0; }` 空桩，导致同一门面接口在 x86_64 上是强链接函数、在 AArch64 上是静态空桩。
3. `kernel/tty/tty.c` 阻塞唤醒后的 `arch_do_signal_delivery(NULL)` 清理路径在 x86_64 上通过 `signal_clear_ignored(current)` 清理 `SIG_IGN` / 默认忽略 `SIG_DFL` / PID 1 的挂起信号，而在 AArch64 上为空操作，形成双架构语义分叉。

**范围边界（不做）**：
- 不修改 `kernel/sched/signal.c` 的出队状态机语义、优先级（`SIGKILL` 优先，其余按低位号升序）或位编码约定（`task->signal` 使用 `1ULL << sig`，`task->blocked` 使用 `1ULL << (sig - 1)`）。
- 不修改 `kernel/arch/x86_64/intr/trap.c`、`kernel/arch/x86_64/intr/context_return.c` 与 x86_64 `sigreturn` 逻辑。
- 不修改 `struct aarch64_sigframe` 的 816 字节内存布局或 `arch_syscall_sigreturn()`。
- 不改变 AArch64 `arch_context_deliver_return_signals()` 的单次投递调用模式（维持 `2026-11-20-user-context-facade-design.md` 契约，不改为循环嵌套投递）。

## 统一门面与强链接契约

| 文件 | 变更 |
|---|---|
| `kernel/include/arch/thread.h` | 删除 `#ifdef __aarch64__` 内的 `static inline int arch_do_signal_delivery(pt_regs_t *regs)` 空桩；将 `int arch_do_signal_delivery(pt_regs_t *regs);` 上提至 `#ifdef __aarch64__ / #else` 块之外的架构中立区作为双架构统一强声明，并更新契约注释。 |
| `kernel/include/arch/aarch64/syscall.h` | 删除 `void aarch64_do_signal_delivery(pt_regs_t *regs);` 声明；`struct aarch64_sigframe` 及其 `_Static_assert` 保持不变。 |
| `kernel/include/arch/x86_64/trap.h` | 保留现有 `int arch_do_signal_delivery(pt_regs_t *regs);`（与 `<arch/thread.h>` 声明完全一致，避免影响仅含 `<arch/x86_64/trap.h>` 的 x86 内部文件）。 |
| `kernel/arch/aarch64/intr/signal.c` | 显式 `#include <arch/thread.h>`，将 `aarch64_do_signal_delivery()` 重命名为强定义 `int arch_do_signal_delivery(pt_regs_t *regs)`，补齐 NULL/非 EL0t 帧清理与返回值契约。 |
| `kernel/arch/aarch64/intr/trap.c` | 显式 `#include <arch/thread.h>`，`arch_context_deliver_return_signals()` 改调 `(void)arch_do_signal_delivery(frame);`。 |
| `kernel/tty/tty.c` | 无需修改调用代码；`arch_do_signal_delivery(NULL)` 自动解析至双架构各自的强实现。 |

### `arch_do_signal_delivery(pt_regs_t *regs)` 跨架构统一语义

1. **非用户任务守卫**：
   - AArch64 先取 `task_t *cur = arch_current_task();`，若 `!aarch64_user_task_is_user(cur)`（包含 `cur == NULL` 或内核线程 `user_task == NULL`），直接返回 `0`，不修改任何信号位或寄存器帧。
2. **`regs == NULL` 或非用户态帧**：
   - x86_64：`!regs || !(regs->cs & 3)`；
   - AArch64：`!regs || (regs->spsr_el1 & AARCH64_SPSR_MODE_MASK) != AARCH64_SPSR_MODE_EL0T`。
   - 两侧均调用 `signal_clear_ignored(cur)` 清除当前已就绪且应被忽略的信号（`SIG_IGN`、默认忽略 `SIG_DFL`、PID 1 的 `SIG_DFL`），保留致命信号和已注册 handler 的 pending 位不动，不修改 `regs`，不退出任务，返回 `0`。
   - 此分支同时覆盖 `kernel/tty/tty.c` 的 `arch_do_signal_delivery(NULL)` 清理路径与内核态（EL1h / CPL0）中断返回路径。
3. **用户态帧（EL0t / CPL3）**：
   - 调用 `struct signal_delivery_action act = signal_dequeue_action(cur);`。
   - `SIGNAL_ACTION_NONE` → 返回 `0`。
   - `SIGNAL_ACTION_TERMINATE` / `SIGNAL_ACTION_NO_RESTORER` → 记录日志，AArch64 执行 `aarch64_vm_native_leave()` 后调用 `__attribute__((noreturn)) arch_syscall_exit((uint64_t)act.sig)`（不返回）。
   - `SIGNAL_ACTION_HANDLE` → 堆分配并清零 816 字节 `struct aarch64_sigframe`，调用 `aarch64_fp_save(frame->fp)`，在 `aarch64_vm_native_enter(regs, SYS_sigreturn)` / `aarch64_vm_native_leave()` 保护下 `copy_to_user_ft()` 写往 16 字节对齐的 `new_sp`：
     - 若 `kmalloc()` 返回 `NULL` 或 `copy_to_user_ft() < 0`，释放已分配的 `frame`（无堆泄漏），保持信号 pending 位、`blocked` 与 `regs` 原样，返回 `0`（下次返回用户态重试）；
     - 若写入成功，释放 `frame`，调用 `signal_commit_handler(cur, act.sig, act.sa_mask)`，改写 `regs->x0`、`regs->x30`、`regs->sp_el0`、`regs->elr_el1`、`regs->spsr_el1`，返回 `1`。

## 静态审计、宿主测试与文档同步

### 1. ELF 静态审计更新（双架构对称）

- `qemutests/intr_dispatch_audit.py`：
  - AArch64 反汇编符号清单（`_A64_DISASM_SYMS`）中的 `"aarch64_do_signal_delivery"` 改为 `"arch_do_signal_delivery"`；
  - AArch64 return-work 强文本符号唯一性检查（`_check_unique_global_text`）纳入 `"arch_do_signal_delivery"`，且 x86_64 `_audit_x86_context_facade` 的 `_check_unique_global_text` 同步纳入 `"arch_do_signal_delivery"`，防止双架构任意一侧退回静态内联空桩或弱符号；
  - AArch64 `arch_context_deliver_return_signals` 的出边断言目标更新为 `"arch_do_signal_delivery"`。
- `qemutests/test_intr_dispatch_audit.py`：
  - 同步更新 AArch64 合成符号表与反汇编夹具中的函数名；
  - 补充 `arch_do_signal_delivery` 退化为弱符号（`W`）以及 AArch64 `arch_context_deliver_return_signals` 缺少调用边时的负向失败用例，保持自测全绿。

### 2. AArch64 生产 TU 宿主行为测试

新增 `hosttests/cases/test_aarch64_signal_delivery.c`（`@os01-test` 元数据：`id: test_aarch64_signal_delivery`，`layer: host`，`subsystem: intr`，`tier: nightly`，`timing: strict`，`isolation: none`，`scenarios: []`）及最小桩目录 `hosttests/mock/aarch64_signal_delivery/`，在 `hosttests/mk/intr.mk` 中直接编译链接生产 `kernel/arch/aarch64/intr/signal.c` 与 `kernel/sched/signal.c`（使用 `-ffunction-sections -fdata-sections` 与 `-Wl,--gc-sections`），并通过 `make regen-test-catalog` 更新 `mk/generated/test-registry.mk`。

**宿主头包含隔离方案**（避免 x86_64 宿主机编译 AArch64 生产 TU 时的头冲突与栈指针回落）：
- 在 `hosttests/mk/intr.mk` 中为测试驱动、生产 `kernel/arch/aarch64/intr/signal.c`、生产 `kernel/sched/signal.c` 与桩源文件使用**完全一致的 `-I` 与宏定义 `CFLAGS`**，确保 `task_t` 与 `pt_regs_t` 内存布局在所有 TU 间严格一致。
- 头搜索路径置于 `kernel/include` 之前：`-I$(TEST_MOCK)/aarch64_signal_delivery -I$(TEST_MOCK)/intr_dispatch/aarch64`。
  - `intr_dispatch/aarch64/arch/regs.h` 将 `<arch/regs.h>` 转发至生产 `<arch/aarch64/regs.h>`；
  - `aarch64_signal_delivery/` 提供最小遮蔽头：
    - `arch/cpu.h`：不引入 `<arch/x86_64/regs.h>` 或目标架构内联汇编，仅提供本 TU 所需最小类型/空桩；
    - `arch/context.h`：提供 `arch_current_task()`，**无条件返回**测试可控指针 `host_test_current`（允许设为 `NULL`，不回落执行 `movq %rsp`），并避免拉入目标架构汇编；
    - `arch/spinlock.h`：提供宿主机安全空锁桩（无目标架构原子指令汇编）；
    - `arch/thread.h` 不做遮蔽，直接包含生产 `kernel/include/arch/thread.h`（配合无冲突的 `arch/x86_64/fpu.h` 或最小 `thread_t` 字段依赖校验），从而在编译期真实校验生产强声明 `int arch_do_signal_delivery(pt_regs_t *regs);`。

**必测用例**：
1. 非用户任务（`cur == NULL` 及 `user_task == NULL` 内核线程）在 `regs == NULL` 和 `EL0t` 帧下均返回 `0`，不清除任何信号位、不调用退出；
2. `regs == NULL`（`tty.c` 清理路径）：
   - 清除 `SIG_IGN` 与默认忽略 `SIG_DFL`（`SIGCHLD`），返回 `0`；
   - 保留致命 `SIG_DFL`（`SIGTERM`）与已注册 handler（`SIGUSR1`），返回 `0` 且不退出；
   - PID 1 清除致命 `SIG_DFL`（`SIGTERM`），返回 `0`；
3. `EL1h` 非用户帧：清除被忽略信号、保留致命与已捕获信号，返回 `0`，`regs` 原样且不退出；
4. `EL0t` 用户帧：
   - 无可投递信号返回 `0`；
   - 致命 `SIGTERM` 依次调用 `aarch64_vm_native_leave()` 与 `arch_syscall_exit(SIGTERM)`；
   - 已注册 handler 缺少 `sa_restorer` 时调用 `aarch64_vm_native_leave()` 与 `arch_syscall_exit(sig)`；
   - 已注册 handler 正常投递：校验 `kmalloc` 816 B 零初始化帧内容（`regs`、`blocked`、`fp`）、`aarch64_fp_save` 调用、`new_sp` 16 字节对齐、`aarch64_vm_native_enter/leave` 配对、`kfree` 配对释放、`signal_commit_handler` 更新 `blocked` 与清除 pending 位、`regs->{x0,x30,sp_el0,elr_el1,spsr_el1}` 改写，返回值 `1`；
   - `kmalloc` 失败与 `copy_to_user_ft` 失败：均保留 pending 位、不改 `blocked` 与 `regs`，且 `copy_to_user_ft` 失败时配对调用 `kfree`（无堆泄漏），返回值 `0`。

### 3. 文档同步

- `docs/roadmap.md`：关闭 P2「治理收尾残留（1 项）」条目，更新待办总览 P2 架构治理未完成项计数（`8` → `7`，移除「余第四轮收尾 1 项」），同步 `DUP-13 + ABS-S11` 近期闭环索引。
- `docs/changelog.md`：在 `2026-12-15` 记录本收尾项闭环及验证结果。
- `docs/signal/signal.md`：同步双架构统一入口 `arch_do_signal_delivery()` 的说明。
- `AGENTS.md`：更新 Critical gotchas 中信号投递入口条目，由仅提 x86_64 改为涵盖双架构统一的 `arch_do_signal_delivery()` 语义。

## 验收标准

1. **符号与源码门禁**：`grep -rn "aarch64_do_signal_delivery" kernel/ qemutests/ hosttests/` 为 0 命中；`kernel/include/arch/thread.h` 无 `static inline int arch_do_signal_delivery` 空桩。
2. **目录、宿主与 Python 夹具门禁**：
   - `make PROFILE=x86_64-clang check-test-catalog` 与 `make PROFILE=x86_64-clang check-scenarios` 全绿；
   - `make PROFILE=x86_64-clang test-host`（含 `test_arch_signal_delivery`、`test_aarch64_signal_delivery`、`test_signal_wait_rules`）全绿；
   - `make PROFILE=x86_64-clang test-harness`（覆盖 `qemutests/test_intr_dispatch_audit.py`）全绿。
3. **双架构内核构建与真实 ELF 审计**：
   - `make PROFILE=x86_64-clang validate-kernel` 与 `make PROFILE=x86_64-clang test-static` 全绿；
   - `make PROFILE=aarch64-clang validate-kernel` 与 `make PROFILE=aarch64-clang test-aarch64-audit` 全绿（双架构真实 `kernel.elf` 均验证 `arch_do_signal_delivery` 为唯一强全局文本符号，且 AArch64 存在 `arch_context_deliver_return_signals -> arch_do_signal_delivery` 边）。
