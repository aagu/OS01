# OSREF-5 ② 显式内核睡眠契约（`ASSERT_CAN_SLEEP`）实施计划

> **日期**：2026-12-31　**基准**：`master`（`a438738`）　**关联规范**：[`docs/superpowers/specs/2026-12-31-osref-5-assert-can-sleep-design.md`](../specs/2026-12-31-osref-5-assert-can-sleep-design.md)

## 里程碑与垂直切片划分

按「单里程碑独立可编译、可验证、可独立提交」拆分为 3 个递进阶段，最终导出完整补丁序列：

### M1：Per-CPU 上下文深度 SSOT 与双架构中断 / `softirq` / `user_vm` 收口
- **目标**：消除 `irq_depth` 三处分裂，提供零 `percpu_t` 膨胀的 `irq_depth` + `softirq_depth` Per-CPU SSOT，并保证 `det_sched` 多协程宿主机测试每 fiber 隔离 `preempt_count`。
- **改动文件**：
  1. `kernel/include/percpu/percpu.h`：将 line 103 闲置的 `uint32_t vm_irq_depth;` 替换为 `uint16_t irq_depth; uint16_t softirq_depth;`（保持 `sizeof(percpu_t) == 232` 及所有 `_Static_assert`）。
  2. `kernel/include/sched/preempt.h`：新增 `#include <stdbool.h>`；在 `!defined(OS01_HOST_TEST) && !__STDC_HOSTED__` 与 `defined(CONFIG_KERNEL_LOCKDEP) && (defined(OS01_HOST_TEST) || __STDC_HOSTED__)` 下声明 `preempt_disable/enable/count`、`irq_enter/exit/depth`、`softirq_enter/exit/depth`，其余宿主机测试保持 `static inline` 空实现；提供通用 `static inline bool in_hardirq()` / `in_softirq()` / `in_atomic()`。
  3. `kernel/include/sync/lockdep.h`：在 `struct lockdep_ctx` 中加 `#ifdef OS01_HOST_TEST uint32_t host_preempt_count; #endif`，确保 `test_conc_suite` / `test_conc_unix_socket` 通过 `lockdep_host_set_ctx()` 切换 `ucontext` fiber 时，每个 fiber 拥有独立的 `preempt_count`，避免 Fiber A 持锁或争锁让出时污染 Fiber B。
  4. `kernel/percpu/percpu.c`：实现内核态 `irq_enter()`、`irq_exit()`、`irq_depth()`、`softirq_enter()`、`softirq_exit()`、`softirq_depth()`（均受 `percpu_base_ready` 保护，递减前 `ASSERT(depth != 0)`，`softirq_enter/exit` 用 `arch_local_irq_save/restore` 防跨核迁移）。
  5. `kernel/arch/x86_64/intr/dispatch.c`：补充 `#include <sched/preempt.h>`，将 `lockdep_irq_enter()` / `lockdep_irq_exit()` 替换为 `irq_enter()` / `irq_exit()`。
  6. `kernel/arch/aarch64/intr/trap.c`：补充 `#include <sched/preempt.h>`，将 `el1_irq()` 与 `aarch64_el0_irq()` 中并列的 `lockdep_irq_enter(); aarch64_vm_irq_enter(); ... aarch64_vm_irq_leave(); lockdep_irq_exit();` 收口为成对 `irq_enter(); ... irq_exit();`。
  7. `kernel/arch/aarch64/memory/user_vm.c`：补充 `#include <sched/preempt.h>`；内核态（`#ifndef OS01_HOST_TEST`）移除堆分配 `g_irq_depth` 数组，保留标量 `g_irq_depth_capacity` 维持 fail-closed 语义；`aarch64_vm_irq_enter/leave()` 委托 `irq_enter/exit()`；line 185 改为 `if (cpu >= g_irq_depth_capacity || in_hardirq()) return -EBUSY;`。`OS01_HOST_TEST` 下保留原数组实现。
  8. `kernel/intr/softirq.c`：补充 `#include <sched/preempt.h>`，`do_softirq()` 在 `for` 循环外围成对调用 `softirq_enter()` / `softirq_exit()`。
  9. `kernel/sync/lockdep.c`：补充 `#include <sched/preempt.h>`；删除内核态 `g_irq_depth[LOCKDEP_MAX_CPUS]`；在 `OS01_HOST_TEST` 下新增 `g_host_softirq_depth` 并实现 `preempt_disable/enable/count`（操作 `lockdep_host_get_ctx()->host_preempt_count`）、`irq_enter/exit/depth`（操作 `g_host_irq_depth`）、`softirq_enter/exit/depth`（操作 `g_host_softirq_depth`）；`lockdep_current_ctx_locked()` 统一读取 `in_hardirq()`（宿主机兼容 `g_host_in_irq_override`）；`lockdep_irq_enter/exit()` 委托 `irq_enter/exit()`；`lockdep_reset()` 清零 `g_default_ctx`、`g_host_irq_depth`、`g_host_softirq_depth`、`g_host_in_irq_override`。
- **M1 验收**：
  - `test_lockdep`、`test_conc_suite`、`test_conc_unix_socket`、`test_percpu_dynamic`、`test_user_vm`、`test_aarch64_backing_invalidation`、`test_udm_driver_sandbox` 全部通过。
  - 双架构内核（`x86_64-clang`、`aarch64-clang`）编译通过，`_Static_assert(sizeof(percpu_t) == 232)` 通过。

### M2：`ASSERT_CAN_SLEEP()` 契约宏、增强原子上下文判定与全量阻塞原语埋点
- **目标**：让 hard-IRQ、softirq、纯 `preempt_disable()` 与持 spinlock 全部进入 `ASSERT_CAN_SLEEP()` 与 `lockdep_pre_acquire()` / `lockdep_check_schedule()` 统一防线，且 `!CONFIG_KERNEL_LOCKDEP` 编译为零开销空操作。
- **改动文件**：
  1. `kernel/include/sync/lockdep.h`：定义 `ASSERT_CAN_SLEEP()`（`CONFIG_KERNEL_LOCKDEP` 下展开为 `lockdep_check_may_sleep(__FILE__, (uint32_t)__LINE__)`，否则 `((void)0)`）。
  2. `kernel/sync/lockdep.c`：提取静态辅助函数 `atomic_context_reason_locked(ctx, in_irq, &v)`，按优先级判定 `ctx->spin_depth > 0` → `in_irq` (`"<hardirq>"`) → `in_softirq()` (`"<softirq>"`) → `preempt_count() > 0` (`"<preempt_disabled>"`)；统一用于 `check_atomic_context()` 与 `lockdep_pre_acquire()`（`kind == LOCKDEP_KIND_MUTEX`）。
  3. 阻塞原语埋点（均位于 fast-path 之前，非阻塞接口除外）：
     - `kernel/sync/semaphore.c`：`ksem_down_timeout()` 当 `timeout_ms != 0` 时在 CAS fast-path 前调用 `ASSERT_CAN_SLEEP()`，移除原 line 76 重复调用。
     - `kernel/sync/wait.c`：`wait_queue_sleep()` line 41 改为 `ASSERT_CAN_SLEEP()`。
     - `kernel/time/sleep.c`：`ksleep_ms()` line 38 改为 `ASSERT_CAN_SLEEP()`（保持在 `mdelay()` 早期启动回退之后）。
     - `kernel/sync/futex.c`：补充 `#include <sync/lockdep.h>`，`futex_wait_internal()` 入口新增 `ASSERT_CAN_SLEEP()`。
     - `kernel/sched/core.c`：`blocker_wait()` 在 `if (!check) return -EINVAL;` 之后、`spin_lock_irqsave(&task_list_lock)` 之前新增 `ASSERT_CAN_SLEEP()`。
     - `kernel/acpi/acpi_wq.c`：`acpi_wq_wait_for_completion()` line 187 改为 `ASSERT_CAN_SLEEP()`。
- **M2 验收**：
  - `x86_64-clang`（`KERNEL_LOCKDEP=0` 与 `KERNEL_LOCKDEP=1`）内核构建通过。
  - `aarch64-clang`（`qemu-virt` / `rpi5` / `opi6plus`，`KERNEL_LOCKDEP=0` 与 `KERNEL_LOCKDEP=1`）内核构建通过。

### M3：负向用例、全量门禁与路线图收尾
- **目标**：在 `hosttests` 补齐所有负向契约测试，完成双架构构建与 `KERNEL_LOCKDEP=1` 回归验证，并更新文档状态。
- **改动文件**：
  1. `hosttests/cases/test_lockdep.c`：新增 6 组负向与边界测试用例：
     - hard-IRQ 内 `ASSERT_CAN_SLEEP()` → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` + `held_name == "<hardirq>"`
     - softirq 内 `ASSERT_CAN_SLEEP()` → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` + `held_name == "<softirq>"`
     - 纯 `preempt_disable()` 内 `ASSERT_CAN_SLEEP()` → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` + `held_name == "<preempt_disabled>"`
     - hard-IRQ / softirq / 纯 `preempt_disable()` 内 `LOCKDEP_KIND_MUTEX` pre-acquire → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` + 对应 `held_name`
     - `lockdep_check_schedule()` 在 hard-IRQ / softirq / 纯 `preempt_disable()` 内触发 `LOCKDEP_ERR_SCHEDULE_IN_ATOMIC` + 对应 `held_name`
     - 正常任务上下文（含嵌套 enter/exit 平衡归零后）调用 `ASSERT_CAN_SLEEP()` 与 `lockdep_check_schedule()` 零违规
  2. `docs/roadmap.md`：更新 `OSREF-5` 状态为已闭环（①② 全部完成），在「近期闭环索引」记录 `OSREF-5 ②`。
- **M3 验收**：
  - `python3 tools/tests/scan_tests.py --check-drift`（或 `check-test-catalog`）通过。
  - `make -j4 PROFILE=x86_64-clang test-host HOST_TEST_JOBS=4` 全量通过。
  - 双架构内核构建（含 `KERNEL_LOCKDEP=1` 与 `KERNEL_LOCKDEP=0`）通过，若环境满足 QEMU 启动条件则跑双架构 `KERNEL_LOCKDEP=1` 启动自检确认 `boot_violations=0`。

## 提交切片规划
1. `docs(osref-5): add ASSERT_CAN_SLEEP contract design spec and M1-M3 plan`
2. `feat(percpu,irq): unify per-CPU irq_depth/softirq_depth SSOT and consolidate user_vm`
3. `feat(lockdep,sync): add ASSERT_CAN_SLEEP contract and cover hardirq/softirq/preempt`
4. `test(lockdep): add negative ASSERT_CAN_SLEEP contract tests and close OSREF-5 in roadmap`
