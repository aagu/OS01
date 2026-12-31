# OSREF-5 ② 显式内核睡眠契约（`ASSERT_CAN_SLEEP`）设计规范

> **日期**：2026-12-31　**基准**：`master`（`a438738`）　**对应路线图**：[`docs/roadmap.md`](../../roadmap.md) `OSREF-5 ②`

## 1. 背景与目标

`OSREF-5 ①`（每核无锁事件追踪与 `/proc/trace` Chrome Trace 导出）已闭环。当前内核在 `CONFIG_KERNEL_LOCKDEP=1` 下已有 `lockdep_check_may_sleep()` 与 `lockdep_check_schedule()`，但源码审计发现 4 个结构性缺口：

1. **原子上下文判定仅看 `ctx->spin_depth > 0`**（`kernel/sync/lockdep.c:553, 794`）：
   - hard-IRQ 中未持 spinlock 直接调用 `mutex_lock()` / `wait_queue_sleep()` / `ksleep_ms()` / `schedule()` 时，`g_irq_ctx[cpu].spin_depth == 0`，全部静默漏报。
   - 不经 spinlock、直接 `preempt_disable()` 临界区内睡眠同样漏报（`schedule()` 在 `kernel/sched/core.c:911` 仅置 `need_resched = 1` 静默返回）。
   - `do_softirq()`（`kernel/intr/softirq.c:32-41`）无任何上下文深度标记，timer softirq 内误睡眠无法检出。
2. **`irq_depth` 三处分裂，缺乏 Per-CPU SSOT**：
   - `kernel/sync/lockdep.c:89` 维护静态数组 `g_irq_depth[LOCKDEP_MAX_CPUS]`（仅 lockdep 启用且硬编码 64 核上限）。
   - `kernel/arch/aarch64/memory/user_vm.c:68` 独立动态分配 `g_irq_depth` 数组。
   - `kernel/include/percpu/percpu.h:103` 已有闲置未引用的 4 字节槽位 `uint32_t vm_irq_depth`。
3. **阻塞原语覆盖不全且受 fast-path 遮蔽**：
   - `futex_wait_internal()`（`kernel/sync/futex.c:74`）与 `blocker_wait()`（`kernel/sched/core.c:786`）未在入口接入睡眠契约。
   - `ksem_down_timeout()`（`kernel/sync/semaphore.c:59`）的 `lockdep_check_may_sleep()` 位于 CAS fast-path 之后；当 `timeout_ms != 0` 且信号量未竞争时，原子上下文误调用会被 fast-path 掩盖（`timeout_ms == 0` 属非阻塞 try-acquire，合法允许在原子上下文调用）。
4. **`schedule()` 合法关中断边界需显式区分**：
   - `mutex_acquire()`（`kernel/sync/mutex.c:33-41`）与 `blocker_wait()`（`kernel/sched/core.c:863-871`）必须带着本地关中断（`arch_local_irq_save()`）调用 `schedule()` 防 lost-wakeup，因此 `schedule()` 入口不能把 `arch_irqs_disabled()` 视为违规。

### 锁定决策
- **非 `CONFIG_KERNEL_LOCKDEP` 构建**：`ASSERT_CAN_SLEEP()` 编译为 `((void)0)`（零热路径开销，仅 `KERNEL_LOCKDEP=1` 构建激活契约检查与违规上报）。
- **`aarch64/memory/user_vm.c` 同步收口**：内核构建中将 `aarch64_vm_irq_enter/leave` 与 `user_vm` 的 IRQ 深度校验统一收敛到 `percpu_t.irq_depth`，移除内核侧独立 `g_irq_depth` 堆分配，同时保留未初始化 / 越界 CPU 的 fail-closed（`-EBUSY`）语义；宿主机测试（`OS01_HOST_TEST`）保留多核合成隔离数组，确保 `test_user_vm` 与 `test_aarch64_backing_invalidation` 零回归。

---

## 2. Per-CPU 上下文深度 SSOT 设计

### 2.1 `percpu_t` 零膨胀布局复用
`kernel/include/percpu/percpu.h` 通过 `_Static_assert` 锁定 `PERCPU_DATA_SIZE == 232`、`PERCPU_SYSCALL_RSP0_OFFSET == 208`、`PERCPU_SYSCALL_USER_RSP_OFFSET == 216` 以及尾部 8 字节 `ipi_ready`/`tlb_ack_gen` 的 `memset` 豁免区。

将 line 103 闲置的 4 字节字段 `uint32_t vm_irq_depth;` 原地替换为两个 `uint16_t`：

```c
    uint16_t irq_depth;            // hard-IRQ 嵌套深度（x86_64/aarch64 统一入口维护）
    uint16_t softirq_depth;        // softirq 执行嵌套深度（do_softirq 维护）
```

- `sizeof(percpu_t)` 维持 `232` 字节不变，所有汇编偏移与 `aarch64/secondary_entry.S` stride 零变动。
- `percpu_init()` 对前 `sizeof(percpu_t) - 8` 字节清零时自动将 `irq_depth` 与 `softirq_depth` 归零；`percpu_alloc_table()` 通过 `kzalloc` 分配天然归零。
- 16 位计数支持最多 65535 层嵌套，远超内核栈上限；递减前执行 `ASSERT(depth != 0)` 防下溢回绕。

### 2.2 统一上下文原语（`kernel/include/sched/preempt.h` + `kernel/percpu/percpu.c`）

在 `<sched/preempt.h>` 中新增 `#include <stdbool.h>`（现有仅含 `<stdint.h>`），并声明以下跨架构接口：

```c
#include <stdbool.h>
#include <stdint.h>

void     irq_enter(void);
void     irq_exit(void);
uint32_t irq_depth(void);

void     softirq_enter(void);
void     softirq_exit(void);
uint32_t softirq_depth(void);

static inline bool in_hardirq(void)  { return irq_depth() != 0u; }
static inline bool in_softirq(void)  { return softirq_depth() != 0u; }
static inline bool in_atomic(void)   { return preempt_count() != 0u || in_hardirq() || in_softirq(); }
```

**内核态实现约束（`kernel/percpu/percpu.c`）**：
- 若 `!__atomic_load_n(&percpu_base_ready, __ATOMIC_ACQUIRE)`（极早期启动阶段，`GS`/`TPIDR_EL1` 尚未安装），`irq_depth()` / `softirq_depth()` 返回 `0`，`enter`/`exit` 直接返回，与现有 `preempt_disable()`/`preempt_count()` 保持完全一致。
- `irq_enter()` / `irq_exit()` 在本地 IRQ 已屏蔽的中断入口/出口执行，通过 `this_cpu()` 递增/递减 `cpu->irq_depth`（递减前 `ASSERT(cpu->irq_depth != 0)`）。
- `softirq_enter()` / `softirq_exit()` 在 `do_softirq()` 回调循环外围执行，使用与 `preempt_disable()` 相同的 `arch_local_irq_save()` / `arch_local_irq_restore()` 包裹 `this_cpu()` 读写，防止首层递增前跨核迁移。

**宿主机测试（`OS01_HOST_TEST`）链接零破坏策略**：
- 当 `!defined(CONFIG_KERNEL_LOCKDEP)` 且 `(defined(OS01_HOST_TEST) || __STDC_HOSTED__)` 时，`preempt_disable/enable/count`、`irq_enter/exit/depth`、`softirq_enter/exit/depth` 全部保持 `static inline` 空实现（返回 `0`），360+ 现有 hosttests 无需链接 `percpu.c` 或 `lockdep.c`。
- 当 `defined(CONFIG_KERNEL_LOCKDEP) && (defined(OS01_HOST_TEST) || __STDC_HOSTED__)` 时（所有 4 个 `CONFIG_KERNEL_LOCKDEP=1` 宿主机测试目标 `test_lockdep`、`udm_ld_*`、`test_conc_suite`、`test_conc_unix_socket` 均已链接 `lockdep.c`），由 `kernel/sync/lockdep.c` 提供 `preempt_disable/enable/count`、`irq_enter/exit/depth`、`softirq_enter/exit/depth` 的宿主机实现：
  - 在 `struct lockdep_ctx`（`kernel/include/sync/lockdep.h`）中以 `#ifdef OS01_HOST_TEST` 增加 `uint32_t host_preempt_count;`，使 `det_sched` 多协程宿主机测试（`test_conc_suite` / `test_conc_unix_socket`）随 `lockdep_host_set_ctx()` 实现每 fiber 独立抢占计数隔离；
  - 在 `lockdep.c:81-86` 的既有 `g_host_irq_depth` / `g_host_in_irq_override` 旁新增 `static uint32_t g_host_softirq_depth;`，并在 `lockdep_reset()` 中与 `g_default_ctx`、`g_host_irq_depth`、`g_host_in_irq_override` 一并清零。

### 2.3 双架构中断与 `user_vm`、`lockdep`、`softirq` 收口

1. **x86_64 中断入口**（`kernel/arch/x86_64/intr/dispatch.c:170-200`）：
   - 将 `lockdep_irq_enter()` / `lockdep_irq_exit()` 替换为 `irq_enter()` / `irq_exit()`（覆盖所有正常返回与 `arch_intr_bad_event` 异常退出路径）。
2. **aarch64 中断入口**（`kernel/arch/aarch64/intr/trap.c:86-90, 108-112`）：
   - `el1_irq()` 与 `aarch64_el0_irq()` 中原本并列的 `lockdep_irq_enter(); aarch64_vm_irq_enter(); ... aarch64_vm_irq_leave(); lockdep_irq_exit();` 收口为单一成对调用 `irq_enter(); ... irq_exit();`。
3. **`aarch64/memory/user_vm.c` 收口（保留 fail-closed 不变式）**：
   - 在非 `OS01_HOST_TEST` 内核构建下：
     - 移除动态分配的 `static unsigned *g_irq_depth;` 与 `kzalloc` 调用；
     - 保留 `static uint32_t g_irq_depth_capacity;` 标量（由 `aarch64_user_vm_percpu_init(ncpus)` 一次性设置，维持 `ncpus == 0 || ncpus == UINT32_MAX` 返回 `-EINVAL` 及重复调用校验）；
     - `aarch64_vm_irq_enter()` / `aarch64_vm_irq_leave()` 委托给 `irq_enter()` / `irq_exit()`；
     - `user_vm.c:185` 的检查收敛为 `if (cpu >= g_irq_depth_capacity || in_hardirq()) return -EBUSY;` —— 完整保留“未初始化或越界 CPU ID 时 fail-closed 返回 `-EBUSY`”以及“硬中断路径拒绝事务”的双重安全不变式。
   - 在 `OS01_HOST_TEST` 下：保留 `g_irq_depth` / `g_irq_depth_capacity` 数组用于 `test_user_vm.c` 与 `test_aarch64_backing_invalidation.c` 的多核合成 IRQ 深度测试。
4. **`kernel/intr/softirq.c`**：
   - `do_softirq()` 在回调循环外围成对包裹 `softirq_enter()` / `softirq_exit()`（当前内核仅在 `arch_context_run_deferred_work()` 即 `irq_exit()` 之后调用 `do_softirq()`，不与 hard-IRQ 嵌套）。
5. **`kernel/sync/lockdep.c`**：
   - 删除内核态 `static uint32_t g_irq_depth[LOCKDEP_MAX_CPUS]`。
   - `lockdep_current_ctx_locked()` 改为查询 `in_hardirq()`（宿主机态同时兼容 `g_host_in_irq_override`）。
   - `lockdep_irq_enter()` / `lockdep_irq_exit()` 保留为薄封装（委托 `irq_enter()` / `irq_exit()`），兼容 `hosttests/mock/udm_sandbox.c` 与既有 `test_lockdep.c`。

---

## 3. `ASSERT_CAN_SLEEP()` 显式契约与 `lockdep` 增强

### 3.1 宏定义（`kernel/include/sync/lockdep.h`）

```c
#ifdef CONFIG_KERNEL_LOCKDEP
#define ASSERT_CAN_SLEEP() lockdep_check_may_sleep(__FILE__, (uint32_t)__LINE__)
#else
#define ASSERT_CAN_SLEEP() ((void)0)
#endif
```

- 仅在 `CONFIG_KERNEL_LOCKDEP=1` 时生效；默认构建完全编译为空，满足零开销要求。
- 复用 `lockdep` 既有违规通道（`g_violation_count++`、`g_violation_cb`、串口日志、`lockdep_run_boot_selftest()` 门禁），既能在负向测试中无崩捕获，又能在双架构 `KERNEL_LOCKDEP=1` CI 中把任何误睡眠转化为启动/运行期违规失败。

### 3.2 `check_atomic_context()` 与 `lockdep_pre_acquire()` 增强

在 `kernel/sync/lockdep.c` 中，引入统一的原子上下文原因判定（按最具体优先）：

1. `ctx->spin_depth > 0` → `held_name = g_classes[held->class_id].name`（并填充 `lock_ptr`、`held_class`）
2. `in_irq`（`in_hardirq() || g_host_in_irq_override`）→ `held_name = "<hardirq>"`
3. `in_softirq()` → `held_name = "<softirq>"`
4. `preempt_count() > 0` → `held_name = "<preempt_disabled>"`

应用位置：
- **`check_atomic_context(err, file, line)`**（服务 `lockdep_check_may_sleep` 与 `lockdep_check_schedule`）：上述 4 项任一为真即报告违规（`LOCKDEP_ERR_SLEEP_IN_ATOMIC` 或 `LOCKDEP_ERR_SCHEDULE_IN_ATOMIC`）。注意：`lockdep_check_schedule()` 不检查 `arch_irqs_disabled()`，保留 `mutex_acquire()` 与 `blocker_wait()` 的合法关中断切换语义。
- **`lockdep_pre_acquire()`**（`lockdep.c:553`，`kind == LOCKDEP_KIND_MUTEX`）：将原条件 `ctx->spin_depth > 0` 扩展为上述 4 项任一为真，使在 hard-IRQ、softirq 或纯 `preempt_disable()` 区间调用 `mutex_lock()` / `mutex_lock_interruptible()` 立即触发 `LOCKDEP_ERR_SLEEP_IN_ATOMIC` 并标明具体上下文。

### 3.3 阻塞原语埋点清单

按 Linux `might_sleep()` 原则，**契约检查放在 fast-path 之前**——即使锁或条件当下未阻塞，在原子上下文调用可睡眠接口本身就是潜伏死锁：

| 文件与函数 | 埋点位置与说明 |
| :--- | :--- |
| `kernel/sync/mutex.c` (`__mutex_lock_lockdep`, `__mutex_lock_interruptible_lockdep`) | `lockdep_pre_acquire()` 已在 `mutex_acquire()` CAS fast-path 之前；增强 Check 1 后自动覆盖所有 4 类原子上下文 |
| `kernel/sync/semaphore.c` (`ksem_down_timeout`) | 当 `timeout_ms != 0` 时，在 CAS fast-path **之前**调用 `ASSERT_CAN_SLEEP()`；`timeout_ms == 0` 为非阻塞 try-acquire，不触发检查（删除原 line 76 避免重复） |
| `kernel/sync/wait.c` (`wait_queue_sleep`) | 将 line 41 的 `lockdep_check_may_sleep(...)` 替换为 `ASSERT_CAN_SLEEP()` |
| `kernel/time/sleep.c` (`ksleep_ms`) | 将 line 38 的 `lockdep_check_may_sleep(...)` 替换为 `ASSERT_CAN_SLEEP()`（保持在早期启动/idle 的 `mdelay()` 回退之后） |
| `kernel/sync/futex.c` (`futex_wait_internal`) | 在函数入口（未持任何锁、fast-path 之前）新增 `ASSERT_CAN_SLEEP()` |
| `kernel/sched/core.c` (`blocker_wait`) | 在 `if (!check) return -EINVAL;` 之后、`spin_lock_irqsave(&task_list_lock)` 之前新增 `ASSERT_CAN_SLEEP()`，覆盖条件已满足直接返回的 fast-path |
| `kernel/acpi/acpi_wq.c` (`acpi_wq_wait_for_completion`) | 将 line 187 的 `lockdep_check_may_sleep(...)` 替换为 `ASSERT_CAN_SLEEP()` |

> 注：`mutex_trylock()` 与 `ksem_down_timeout(..., 0)` 属于非阻塞原语，不调用 `ASSERT_CAN_SLEEP()`。

---

## 4. 风险与边界核查

1. **`do_softirq()` 内部是否合法调用阻塞原语**：当前内核仅注册了 `TIMER_SIRQ`（`do_timer` 触发 timer 回调），均要求非阻塞。若 `KERNEL_LOCKDEP=1` 启动验证暴露任何回调误调阻塞接口，属于真实内核 bug，将在实施阶段一并修复。
2. **`preempt_disable()` 与 `lockdep_spin.h` 顺序**：`__lockdep_spin_lock`（`lockdep_spin.h:90-94`）先 `lockdep_pre_acquire`，再 `preempt_disable()` + `raw_spin_lock`，再 `lockdep_post_acquire`；释放时先 `lockdep_release`，再 `raw_spin_unlock` + `preempt_enable()`。全链路严格配对；若外层另有纯 `preempt_disable()`，即使 `spin_depth == 0`，`preempt_count() > 0` 仍能准确拦截。
3. **重入与早期启动安全**：`irq_enter/exit` 与 `softirq_enter/exit` 在 `percpu_base_ready == false` 时为安全空操作；`lockdep_current_ctx_locked()` 在 `!num_cpus || !percpu_data || !percpu_data[0].online` 时返回 `&g_boot_ctx[0]`。
4. **`percpu_init()` 清理顺序**：`percpu_init()` 在 AP 上线前清零 `irq_depth` / `softirq_depth`；`percpu_alloc_table()` 用 `kzalloc` 分配天然清零。

---

## 5. 验收标准

1. **宿主机测试（`hosttests`）**：
   - `test_lockdep` 新增负向用例并全绿：
     - hard-IRQ 内调用 `ASSERT_CAN_SLEEP()` → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` (`held_name == "<hardirq>"`)
     - softirq 内调用 `ASSERT_CAN_SLEEP()` → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` (`held_name == "<softirq>"`)
     - 纯 `preempt_disable()` 区间调用 `ASSERT_CAN_SLEEP()` → `LOCKDEP_ERR_SLEEP_IN_ATOMIC` (`held_name == "<preempt_disabled>"`)
     - hard-IRQ / softirq / `preempt_disable()` 内调用 `mutex_lock()`（`LOCKDEP_KIND_MUTEX` pre-acquire）→ `LOCKDEP_ERR_SLEEP_IN_ATOMIC`
     - `lockdep_check_schedule()` 在 hard-IRQ / softirq / `preempt_disable()` 内触发 `LOCKDEP_ERR_SCHEDULE_IN_ATOMIC`，正常任务上下文不误报
   - `test_user_vm`、`test_aarch64_backing_invalidation`、`test_udm_driver_sandbox`、`test_percpu_dynamic` 及全量 `test-host` 通过。
2. **双架构编译与 `KERNEL_LOCKDEP=1` 验证**：
   - `x86_64-clang`（`KERNEL_LOCKDEP=0` 与 `KERNEL_LOCKDEP=1`）内核构建通过。
   - `aarch64-clang`（`qemu-virt` / `rpi5` / `opi6plus`，含 `KERNEL_LOCKDEP=1`）内核构建通过。
   - 双架构 `KERNEL_LOCKDEP=1` QEMU 启动自检确认 `boot_violations=0`，无误报、无溢出。
3. **文档与目录门禁**：
   - `check-test-catalog` / `scan_tests.py --check-drift` 通过；`docs/roadmap.md` 更新 `OSREF-5` 闭环状态。
